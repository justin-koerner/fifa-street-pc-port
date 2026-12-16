/* Host sound layer for the statically linked XDK DirectSound library (DSOUND section, docs/runtime.md).
   The library drives the MCPX audio hardware directly (APU at 0xFE800000, AC97 at 0xFEC00000) from about
   45 functions, so the game-facing entry points (the C wrappers the game calls; the methods behind them are
   reached only through the library's own vtables) are host code.
   One audio thread is the hardware: every 10 ms it takes the next block of the game's software mixer ring
   (created at 0x174e86, 6 channels) and mixes the playing hardware voices (created at 0x174bbd: Xbox ADPCM or
   16-bit PCM, mono) into it, each at its SetFrequency rate and with its mix-bin volumes, then sends the block
   to Windows audio. Buffer positions advance only there, so the mixer, the movies and the voices' end follow
   the sound card. Without an audio device the thread keeps the same clock with Sleep. */
#include <windows.h>
#include <mmreg.h>
#include <dsound.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel.h"
#pragma comment(lib, "winmm.lib")

#define ARG(n) RD32(c->esp + 4 + 4 * (n))
#define RING_CALL 0x00174e8bu /* return address of the mixer ring's IDirectSound_CreateSoundBuffer */
#define BINS 6                /* speaker mix bins: XDK DSMIXBIN_FRONT_LEFT 0 .. BACK_RIGHT 5 (XDK ids) */
#define RATE 48000            /* the APU's output rate */
#define BLOCK (RATE / 100)    /* frames per 10 ms block, four in flight */
#define NBLOCKS 4

enum { PLAYING = 1, LOOPING = 2, PAUSED = 4 };
struct buf {
    unsigned adpcm, ch, spb;  /* Xbox ADPCM (tag 0x69, 36-byte blocks of spb samples) or 16-bit PCM */
    uint32_t data, bytes, freq, format_rate, flags;
    unsigned loop_start, loop_end; /* frames, exclusive end, zero means full buffer */
    double step;              /* source frames per output frame, after pitch quantization */
    double pos;               /* in frames */
    float gain[BINS];         /* per speaker bin, from SetMixBins / SetMixBinVolumes */
    int cached;               /* ADPCM block decoded into dec, -1 none */
    int16_t dec[64];
};
static struct buf bufs[256];
static unsigned nbufs;
static CRITICAL_SECTION lock; /* buffer state: guest threads and the audio thread */
static uint32_t ring;         /* guest object of the mixer ring */
static int log_sound = -1, mute;
static FILE *dump;            /* FS_SOUND_DUMP=file: the bytes sent to Windows audio */

static void put(uint32_t out, uint32_t v) { if (out) WR32(out, v); }
/* buffer object: a zeroed guest block (a call through its null vtable faults visibly), our index at +4 */
static struct buf *B(uint32_t obj) { return &bufs[RD32(obj + 4)]; }
static unsigned byte_frame(const struct buf *b, uint32_t bytes) { return b->adpcm ? bytes / 36 * b->spb : bytes / (2 * b->ch); }
static unsigned frames(const struct buf *b) { return byte_frame(b, b->bytes); }
static uint32_t frame_bytes(const struct buf *b, uint32_t f) { return b->adpcm ? f / b->spb * 36 : f * 2 * b->ch; }

/* MCPX pitch has 4096 units per octave. XAudioCalculatePitch rounds the normalized
   rate to float before taking the logarithm, then rounds using the guest x87 mode. */
double sound_step(struct cpu *c, uint32_t hz)
{
    if (hz == RATE) return 1.0;
    float ratio = (float)((double)hz * (1.0f / RATE));
    double pitch = fround(c, 4096.0 * log2(ratio));
    /* Voice pitch limits applied before the hardware write (0x26a08f). */
    if (pitch < -32767) pitch = -32767;
    if (pitch > 8191) pitch = 8191;
    return exp2(pitch / 4096.0);
}

/* Xbox ADPCM block (mono): sample 0 (int16), step index, reserved, then 4-bit IMA codes, low nibble first.
   The header sample is the block's first sample and the codes give the next spb - 1 (64 per block from the
   format's wSamplesPerBlock; that the last code is unused is xemu/XDK-derived, unverified) */
static void adpcm_block(struct buf *b, int k)
{
    static const int16_t step[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
        50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408,
        449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499,
        2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635,
        13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
    static const int8_t index_step[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
    uint32_t a = b->data + 36u * (uint32_t)k;
    int s = (int16_t)RD16(a), idx = RD8(a + 2);
    if (idx > 88) idx = 88;
    b->dec[0] = (int16_t)s;
    for (unsigned i = 1; i < b->spb && i < 64; i++) {
        unsigned code = RD8(a + 4 + (i - 1) / 2) >> ((i - 1) & 1 ? 4 : 0) & 15;
        int st = step[idx], d = st >> 3;
        if (code & 1) d += st >> 2;
        if (code & 2) d += st >> 1;
        if (code & 4) d += st;
        s += code & 8 ? -d : d;
        s = s < -32768 ? -32768 : s > 32767 ? 32767 : s;
        idx += index_step[code & 7];
        idx = idx < 0 ? 0 : idx > 88 ? 88 : idx;
        b->dec[i] = (int16_t)s;
    }
    b->cached = k;
}
static int sample(struct buf *b, unsigned f)
{
    if (!b->adpcm) return (int16_t)RD16(b->data + 2 * f);
    if ((int)(f / b->spb) != b->cached) adpcm_block(b, (int)(f / b->spb));
    return b->dec[f % b->spb];
}

static void wrap_voice(struct buf *b, unsigned end)
{
    b->pos = b->loop_start + fmod(b->pos - end, end - b->loop_start);
}

/* one output block: the ring's frames (channel i on bin i, as SetMixBins at 0x174ee3 routes it), then every
   playing voice added. The one envelope the game sets (SetEG at 0x174c75: attack mode, sustain 0xff, all times
   0) changes nothing, so it needs no code. SetFilter (DLS2 low-pass, only from 0x178b88) got only cutoff 0xffff
   in a run through boot, menus and a match; clamped to 0x1fe0 its entry in the table at 0x2a5830 (0x1000 per
   octave) is one past the top, 0x10000 stored as 0: read as the filter fully open (the APU's meaning of 0 is
   unverified), so no code. shortcut: keep linear interpolation until an MCPX impulse response is available. */
static void mix(int16_t *o)
{
    static float acc[BLOCK][BINS];
    memset(acc, 0, sizeof acc);
    EnterCriticalSection(&lock);
    struct buf *r = ring ? B(ring) : NULL;
    if (r && (r->flags & PLAYING) && r->bytes && r->data) {
        unsigned n = frames(r), f = (unsigned)r->pos;
        for (unsigned i = 0; i < BLOCK; i++, f = f + 1 < n ? f + 1 : 0)
            for (unsigned k = 0; k < BINS && k < r->ch; k++) acc[i][k] = (int16_t)RD16(r->data + 2 * (f * r->ch + k));
        r->pos = f;
    }
    for (unsigned v = 0; v < nbufs; v++) {
        struct buf *b = &bufs[v];
        if (b == r || !(b->flags & PLAYING) || !b->data || b->ch != 1) continue;
        int loop = b->flags & LOOPING;
        unsigned n = loop && b->loop_end ? b->loop_end : frames(b);
        for (unsigned i = 0; i < BLOCK; i++) {
            unsigned f = (unsigned)b->pos;
            if (f >= n) {
                if (!loop || !n) { b->flags = 0; b->pos = 0; break; }
                wrap_voice(b, n);
                f = (unsigned)b->pos;
            }
            double t = b->pos - f;
            int first = sample(b, f);
            int next = f + 1 < n ? sample(b, f + 1) : loop ? sample(b, b->loop_start) : 0;
            float s = (float)(first * (1 - t) + next * t);
            for (unsigned k = 0; k < BINS; k++) acc[i][k] += s * b->gain[k];
            b->pos += b->step;
        }
        /* A cursor query between blocks must see the wrapped position too. */
        if (loop && n && b->pos >= n) wrap_voice(b, n);
    }
    LeaveCriticalSection(&lock);
    for (unsigned i = 0; i < BLOCK; i++)
        for (unsigned k = 0; k < BINS; k++) {
            float s = acc[i][k];
            o[i * BINS + k] = (int16_t)(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
        }
    if (dump) fwrite(o, 2 * BINS, BLOCK, dump);
    if (mute) memset(o, 0, 2 * BINS * BLOCK);
}

static DWORD WINAPI audio_main(void *arg)
{
    (void)arg;
    static WAVEHDR hdr[NBLOCKS];
    static int16_t pcm[NBLOCKS][BLOCK * BINS];
    WAVEFORMATEXTENSIBLE fmt = {{WAVE_FORMAT_EXTENSIBLE, BINS, RATE, RATE * 2 * BINS, 2 * BINS, 16, 22}};
    static const GUID pcm_guid = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
    fmt.Samples.wValidBitsPerSample = 16;
    fmt.dwChannelMask = 0x3f; /* SPEAKER_FRONT_LEFT .. SPEAKER_BACK_RIGHT: bins 0..5 in order; Windows mixes them down */
    fmt.SubFormat = pcm_guid;
    HWAVEOUT wo;
    HANDLE done = CreateEventA(NULL, FALSE, FALSE, NULL);
    MMRESULT e = waveOutOpen(&wo, WAVE_MAPPER, &fmt.Format, (DWORD_PTR)done, 0, CALLBACK_EVENT);
    if (e != MMSYSERR_NOERROR) { /* no device: the same clock, nothing heard */
        fprintf(stderr, "sound: waveOutOpen %u, nothing is heard\n", e);
        for (;;) { Sleep(10); mix(pcm[0]); }
    }
    for (int i = 0; i < NBLOCKS; i++) {
        hdr[i].lpData = (LPSTR)pcm[i]; hdr[i].dwBufferLength = sizeof pcm[i];
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        mix(pcm[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    for (;;) {
        WaitForSingleObject(done, INFINITE);
        for (int i = 0; i < NBLOCKS; i++)
            if (hdr[i].dwFlags & WHDR_DONE) { mix(pcm[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]); }
    }
}

/* DSMIXBINS {count, {bin, volume in 1/100 dB} pairs}: sets the listed bins (volume -10000 is silence) */
static void set_bins(struct buf *b, uint32_t m, int clear)
{
    if (clear) for (unsigned k = 0; k < BINS; k++) b->gain[k] = 0;
    if (!m) return;
    for (uint32_t i = 0, n = RD32(m), p = RD32(m + 4); i < n; i++) {
        uint32_t bin = RD32(p + 8 * i);
        int vol = (int)RD32(p + 8 * i + 4);
        if (bin < BINS) b->gain[bin] = vol <= -10000 ? 0 : powf(10, vol / 2000.0f); /* bins above 5 are effect sends: dropped */
    }
}

static uint32_t new_buffer(struct cpu *c, uint32_t desc, uint32_t caller) /* Xbox DSBUFFERDESC {size, flags, bufferBytes, wfx, mixBins, inputMixBin} */
{
    if (log_sound < 0) { log_sound = getenv("FS_SOUND_LOG") != NULL; mute = getenv("FS_MUTE") != NULL; InitializeCriticalSection(&lock); }
    if (nbufs == sizeof bufs / sizeof *bufs) { fprintf(stderr, "sound: too many buffers\n"); exit(3); }
    uint32_t obj = mem_alloc(32, 16), wfx = desc ? RD32(desc + 12) : 0;
    EnterCriticalSection(&lock);
    struct buf *b = &bufs[nbufs];
    WR32(obj + 4, nbufs++);
    b->ch = wfx ? RD16(wfx + 2) : 1;
    b->adpcm = wfx && RD16(wfx) == 0x69;
    b->spb = b->adpcm ? RD16(wfx + 18) : 1;
    b->format_rate = b->freq = wfx ? RD32(wfx + 4) : RATE;
    b->step = sound_step(c, b->freq);
    b->bytes = desc ? RD32(desc + 8) : 0;
    b->cached = -1;
    if (desc) set_bins(b, RD32(desc + 16), 1);
    LeaveCriticalSection(&lock);
    if (log_sound) {
        fprintf(stderr, "sound: buffer %08x from %08x: bytes %u", obj, caller, b->bytes);
        if (wfx) fprintf(stderr, ", tag %x, %u ch, %u Hz, %u bit, samples per block %u", RD16(wfx), b->ch, b->freq, RD16(wfx + 14), RD16(wfx + 18));
        fprintf(stderr, "\n");
    }
    if (wfx && !(RD16(wfx) == 1 && RD16(wfx + 14) == 16) && !(b->adpcm && b->spb && b->spb <= 64 && b->ch == 1))
        fprintf(stderr, "sound: buffer format %x not played\n", RD16(wfx));
    if (caller == RING_CALL && !ring) {
        if (b->ch > BINS) fprintf(stderr, "sound: ring has %u channels\n", b->ch);
        ring = obj;
        if (getenv("FS_SOUND_DUMP")) dump = fopen(getenv("FS_SOUND_DUMP"), "wb");
        CloseHandle(CreateThread(NULL, 0, audio_main, NULL, 0, NULL));
    }
    return obj;
}

void ds_create(struct cpu *c) { put(ARG(1), mem_alloc(32, 16)); c->eax = 0; }                 /* DirectSoundCreate(guid, &ds, unk) */
void ds_create_buffer(struct cpu *c) { put(ARG(1), new_buffer(c, ARG(0), RD32(c->esp))); c->eax = 0; }      /* DirectSoundCreateBuffer(desc, &buf) */
void ds_create_sound_buffer(struct cpu *c) { put(ARG(2), new_buffer(c, ARG(1), RD32(c->esp))); c->eax = 0; } /* IDirectSound_CreateSoundBuffer(ds, desc, &buf, unk) */
void ds_download_effects_image(struct cpu *c) { put(ARG(4), 0); c->eax = 0; }             /* (ds, image, size, loc, &desc) */
void ds_ok(struct cpu *c) { c->eax = 0; }

void ds_set_buffer_data(struct cpu *c) /* (buf, data, bytes) */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    b->flags = 0; b->data = ARG(1); b->bytes = ARG(2); b->pos = 0; b->cached = -1;
    b->loop_start = b->loop_end = 0;
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_loop_region(struct cpu *c) /* (buf, byte offset, byte length), zero length runs to the end */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    uint32_t start = ARG(1), len = ARG(2);
    c->eax = DSERR_INVALIDCALL;
    if (start < b->bytes && len <= b->bytes - start) {
        unsigned first = byte_frame(b, start), end = byte_frame(b, len ? start + len : b->bytes);
        if (first < end) {
            b->loop_start = first;
            b->loop_end = end;
            c->eax = 0;
        }
    }
    LeaveCriticalSection(&lock);
}
void ds_play(struct cpu *c) /* (buf, reserved, reserved, flags): DSBPLAY_LOOPING = 1 */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    b->flags = PLAYING | (ARG(3) & 1 ? LOOPING : 0);
    LeaveCriticalSection(&lock);
    if (log_sound) fprintf(stderr, "sound: play %u t %lu: %u frames at %u Hz%s\n", RD32(ARG(0) + 4), GetTickCount(), frames(b), b->freq, ARG(3) & 1 ? ", looping" : "");
    c->eax = 0;
}
/* Stop(buf), StopEx(buf, timestamp, flags): StopEx asks for the envelope release (flags 1), which is 0 in the
   game's envelope, so the voice ends at once */
void ds_stop(struct cpu *c)
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    if (log_sound && b->flags) fprintf(stderr, "sound: stop %u t %lu at frame %u\n", RD32(ARG(0) + 4), GetTickCount(), (unsigned)b->pos);
    b->flags = 0;
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_pause(struct cpu *c) /* (buf, pause): DSBPAUSE_RESUME = 0, DSBPAUSE_PAUSE = 1 */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    if (ARG(1) == 1 && (b->flags & PLAYING)) b->flags = (b->flags & ~PLAYING) | PAUSED;
    if (ARG(1) == 0 && (b->flags & PAUSED)) b->flags = (b->flags & ~PAUSED) | PLAYING;
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_current_position(struct cpu *c) /* (buf, byte offset) */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    b->pos = byte_frame(b, ARG(1));
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_frequency(struct cpu *c) /* (buf, Hz) */
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    b->freq = ARG(1) ? ARG(1) : b->format_rate;
    b->step = sound_step(c, b->freq);
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_mix_bins(struct cpu *c) /* (buf, DSMIXBINS): the bins it lists, the others silent */
{
    EnterCriticalSection(&lock); set_bins(B(ARG(0)), ARG(1), 1); LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_mix_bin_volumes(struct cpu *c) /* (buf, DSMIXBINS) */
{
    EnterCriticalSection(&lock); set_bins(B(ARG(0)), ARG(1), 0); LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_get_status(struct cpu *c) /* (buf, &status): DSBSTATUS_PLAYING 1, DSBSTATUS_LOOPING 4 */
{
    EnterCriticalSection(&lock);
    uint32_t f = B(ARG(0))->flags;
    LeaveCriticalSection(&lock);
    put(ARG(1), (f & PLAYING ? 1 : 0) | ((f & (PLAYING | LOOPING)) == (PLAYING | LOOPING) ? 4 : 0));
    c->eax = 0;
}
/* (buf, &play, &write). The write cursor is the first byte safe to write: the next frame mix() reads, which
   is the play cursor, as mix() reads a whole block at once. The game asks for the write cursor only for the
   software-mixed ring (0x174f73), the play cursor only at 0x179390 and 0x17c783. */
void ds_get_current_position(struct cpu *c)
{
    EnterCriticalSection(&lock);
    struct buf *b = B(ARG(0));
    uint32_t p = frame_bytes(b, (uint32_t)b->pos);
    LeaveCriticalSection(&lock);
    put(ARG(1), p); put(ARG(2), p); c->eax = 0;
}
