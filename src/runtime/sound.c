/* Host sound layer for the statically linked XDK DirectSound library (DSOUND section, docs/runtime.md).
   The library drives the MCPX audio hardware directly (APU at 0xFE800000, AC97 at 0xFEC00000) from about
   45 functions, so the game-facing entry points (the C wrappers the game calls; the methods behind them are
   reached only through the library's own vtables) are host code.
   Buffers keep the hardware's clock: a playing buffer's cursor advances at its byte rate and wraps in a
   looping buffer. The game's software mixer (0x174f60) fills its ring up to that cursor, and the movie
   player follows the mixer. The ring (created at 0x174e86) plays on Windows audio, whose progress is then
   the ring's cursor.
   shortcut: the hardware voices (Xbox ADPCM and PCM, snd_hal_create_hw_voice) keep only their clock and
   are not heard; upgrade by mixing them into the output. */
#include <windows.h>
#include <mmreg.h>
#include <stdio.h>
#include <stdlib.h>
#include "kernel.h"
#pragma comment(lib, "winmm.lib")

#define ARG(n) RD32(c->esp + 4 + 4 * (n))
#define RING_CALL 0x00174e8bu /* return address of the mixer ring's IDirectSound_CreateSoundBuffer */

/* buffer object: a zeroed guest block (a call through its null vtable faults visibly), our state behind it */
enum { B_RATE = 4, B_SIZE = 8, B_START = 12, B_POS = 16, B_FLAGS = 20, B_ALIGN = 24, B_DATA = 28 };
enum { PLAYING = 1, LOOPING = 2, PAUSED = 4 };

static CRITICAL_SECTION lock; /* buffer state: guest threads and the audio thread */
static uint32_t ring;         /* the ring while Windows audio plays it, else 0 */
static int log_sound = -1;

static uint32_t token(void) { return mem_alloc(32, 16); }
static void put(uint32_t out, uint32_t v) { if (out) WR32(out, v); }

/* the cursor now; a one-shot buffer stops at its end. The ring's cursor is where the audio thread reads */
static uint32_t cursor(uint32_t b)
{
    uint32_t f = RD32(b + B_FLAGS), size = RD32(b + B_SIZE), pos = RD32(b + B_POS);
    if (!(f & PLAYING) || !size || b == ring) return pos;
    uint64_t p = pos + (uint64_t)(GetTickCount() - RD32(b + B_START)) * RD32(b + B_RATE) / 1000;
    if (f & LOOPING) p %= size;
    else if (p >= size) { WR32(b + B_FLAGS, 0); WR32(b + B_POS, 0); return 0; }
    uint32_t align = RD32(b + B_ALIGN);
    return align ? (uint32_t)p - (uint32_t)p % align : (uint32_t)p;
}
static void stop(uint32_t b) { WR32(b + B_POS, cursor(b)); WR32(b + B_FLAGS, 0); }

/* ---- Windows audio for the ring ---- */
static WAVEFORMATEXTENSIBLE out_fmt;
static unsigned in_ch, out_ch, perm[8]; /* ring channel of each output channel */
static HWAVEOUT wo;
static HANDLE wo_done;
static FILE *dump; /* XBOX_SOUND_DUMP=file: the bytes sent to Windows audio */
static int mute;   /* XBOX_MUTE: Windows audio gets silence (it still clocks the ring) */

#define FRAMES_PER_BLOCK(rate) ((rate) / 100) /* 10 ms blocks, four in flight */
#define NBLOCKS 4

static void fill(WAVEHDR *h)
{
    int16_t *o = (int16_t *)h->lpData;
    unsigned frames = h->dwBufferLength / (2 * out_ch);
    EnterCriticalSection(&lock);
    uint32_t f = RD32(ring + B_FLAGS), size = RD32(ring + B_SIZE), data = RD32(ring + B_DATA), pos = RD32(ring + B_POS);
    if ((f & PLAYING) && size && data) {
        for (unsigned i = 0; i < frames; i++) {
            for (unsigned k = 0; k < out_ch; k++) o[i * out_ch + k] = (int16_t)RD16(data + pos + 2 * perm[k]);
            pos += 2 * in_ch;
            if (pos >= size) pos = 0;
        }
        WR32(ring + B_POS, pos);
    } else memset(o, 0, h->dwBufferLength);
    LeaveCriticalSection(&lock);
    if (dump) fwrite(o, 1, h->dwBufferLength, dump);
    if (mute) memset(o, 0, h->dwBufferLength);
}

static DWORD WINAPI audio_main(void *arg)
{
    (void)arg;
    static WAVEHDR hdr[NBLOCKS];
    DWORD bytes = FRAMES_PER_BLOCK(out_fmt.Format.nSamplesPerSec) * 2 * out_ch;
    for (int i = 0; i < NBLOCKS; i++) {
        hdr[i].lpData = malloc(bytes); hdr[i].dwBufferLength = bytes;
        waveOutPrepareHeader(wo, &hdr[i], sizeof hdr[i]);
        fill(&hdr[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]);
    }
    for (;;) {
        WaitForSingleObject(wo_done, INFINITE);
        for (int i = 0; i < NBLOCKS; i++)
            if (hdr[i].dwFlags & WHDR_DONE) { fill(&hdr[i]); waveOutWrite(wo, &hdr[i], sizeof hdr[i]); }
    }
}

/* Opens Windows audio in the ring's own format. Each channel goes to the speaker of its mix bin (XDK
   DSMIXBIN_FRONT_LEFT 0 .. BACK_RIGHT 5, from the XDK headers, unverified); bins above 5 are effect sends
   and are dropped. Windows mixes the speakers down to the device. On failure the ring keeps the tick clock. */
static void open_ring(uint32_t b, uint32_t wfx, uint32_t mixbins)
{
    in_ch = RD16(wfx + 2);
    if (RD16(wfx) != 1 || RD16(wfx + 14) != 16 || in_ch > 8) { fprintf(stderr, "sound: ring format not 16-bit PCM\n"); return; }
    unsigned n = mixbins ? RD32(mixbins) : 0, bins = mixbins ? RD32(mixbins + 4) : 0, mask = 0;
    out_ch = 0;
    for (unsigned bin = 0; bin < 6; bin++)
        for (unsigned i = 0; i < n && i < in_ch; i++)
            if (RD32(bins + 8 * i) == bin && !(mask >> bin & 1)) { mask |= 1u << bin; perm[out_ch++] = i; }
    if (!n) { /* no mix bins (the ring): channel i goes to speaker bin i, the XDK default (unverified) */
        for (unsigned i = 0; i < in_ch; i++) perm[i] = i;
        out_ch = in_ch; mask = in_ch <= 6 ? (1u << in_ch) - 1 : 0;
    }
    out_fmt.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    out_fmt.Format.nChannels = (WORD)out_ch;
    out_fmt.Format.nSamplesPerSec = RD32(wfx + 4);
    out_fmt.Format.wBitsPerSample = 16;
    out_fmt.Format.nBlockAlign = (WORD)(2 * out_ch);
    out_fmt.Format.nAvgBytesPerSec = out_fmt.Format.nSamplesPerSec * 2 * out_ch;
    out_fmt.Format.cbSize = 22;
    out_fmt.Samples.wValidBitsPerSample = 16;
    out_fmt.dwChannelMask = mask; /* SPEAKER_FRONT_LEFT 1 .. SPEAKER_BACK_RIGHT 0x20: the same order as the bins */
    static const GUID pcm = {0x00000001, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
    out_fmt.SubFormat = pcm;
    wo_done = CreateEventA(NULL, FALSE, FALSE, NULL);
    MMRESULT r = waveOutOpen(&wo, WAVE_MAPPER, &out_fmt.Format, (DWORD_PTR)wo_done, 0, CALLBACK_EVENT);
    if (r != MMSYSERR_NOERROR) { fprintf(stderr, "sound: waveOutOpen %u, the ring stays silent\n", r); return; }
    mute = getenv("XBOX_MUTE") != NULL;
    if (getenv("XBOX_SOUND_DUMP")) dump = fopen(getenv("XBOX_SOUND_DUMP"), "wb");
    if (log_sound) fprintf(stderr, "sound: ring %u Hz, %u of %u channels, speakers %02x\n", out_fmt.Format.nSamplesPerSec, out_ch, in_ch, mask);
    ring = b;
    CloseHandle(CreateThread(NULL, 0, audio_main, NULL, 0, NULL));
}

static uint32_t new_buffer(uint32_t desc, uint32_t caller) /* Xbox DSBUFFERDESC {size, flags, bufferBytes, wfx, mixBins, inputMixBin} */
{
    if (log_sound < 0) { log_sound = getenv("XBOX_SOUND_LOG") != NULL; InitializeCriticalSection(&lock); }
    uint32_t b = token(), wfx = desc ? RD32(desc + 12) : 0, mixbins = desc ? RD32(desc + 16) : 0;
    if (wfx) { WR32(b + B_RATE, RD32(wfx + 8)); WR32(b + B_ALIGN, RD16(wfx + 12)); } /* nAvgBytesPerSec, nBlockAlign */
    WR32(b + B_SIZE, desc ? RD32(desc + 8) : 0);
    if (log_sound) {
        fprintf(stderr, "sound: buffer %08x from %08x: bytes %u", b, caller, desc ? RD32(desc + 8) : 0);
        if (wfx) fprintf(stderr, ", tag %x, %u ch, %u Hz, %u bit, align %u", RD16(wfx), RD16(wfx + 2), RD32(wfx + 4), RD16(wfx + 14), RD16(wfx + 12));
        if (mixbins) for (uint32_t i = 0, n = RD32(mixbins); i < n && i < 16; i++)
            fprintf(stderr, "%s%u:%d", i ? " " : ", bins ", RD32(RD32(mixbins + 4) + 8 * i), (int32_t)RD32(RD32(mixbins + 4) + 8 * i + 4));
        fprintf(stderr, "\n");
    }
    if (caller == RING_CALL && wfx && !ring) open_ring(b, wfx, mixbins);
    return b;
}

void ds_create(struct cpu *c) { put(ARG(1), token()); c->eax = 0; }                       /* DirectSoundCreate(guid, &ds, unk) */
void ds_create_buffer(struct cpu *c) { put(ARG(1), new_buffer(ARG(0), RD32(c->esp))); c->eax = 0; }      /* DirectSoundCreateBuffer(desc, &buf) */
void ds_create_sound_buffer(struct cpu *c) { put(ARG(2), new_buffer(ARG(1), RD32(c->esp))); c->eax = 0; } /* IDirectSound_CreateSoundBuffer(ds, desc, &buf, unk) */
void ds_download_effects_image(struct cpu *c) { put(ARG(4), 0); c->eax = 0; }             /* (ds, image, size, loc, &desc) */
void ds_ok(struct cpu *c) { c->eax = 0; }

void ds_set_buffer_data(struct cpu *c) /* (buf, data, bytes) */
{
    EnterCriticalSection(&lock);
    stop(ARG(0)); WR32(ARG(0) + B_DATA, ARG(1)); WR32(ARG(0) + B_SIZE, ARG(2)); WR32(ARG(0) + B_POS, 0);
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_play(struct cpu *c) /* (buf, reserved, reserved, flags): DSBPLAY_LOOPING = 1 */
{
    uint32_t b = ARG(0);
    EnterCriticalSection(&lock);
    WR32(b + B_POS, cursor(b)); WR32(b + B_START, GetTickCount());
    WR32(b + B_FLAGS, PLAYING | (ARG(3) & 1 ? LOOPING : 0));
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_stop(struct cpu *c) { EnterCriticalSection(&lock); stop(ARG(0)); LeaveCriticalSection(&lock); c->eax = 0; } /* Stop(buf), StopEx(buf, timestamp, flags) */
void ds_pause(struct cpu *c) /* (buf, pause): DSBPAUSE_RESUME = 0, DSBPAUSE_PAUSE = 1 */
{
    uint32_t b = ARG(0);
    EnterCriticalSection(&lock);
    uint32_t f = RD32(b + B_FLAGS);
    WR32(b + B_POS, cursor(b)); WR32(b + B_START, GetTickCount());
    if (ARG(1) == 1 && (f & PLAYING)) WR32(b + B_FLAGS, (f & ~PLAYING) | PAUSED);
    if (ARG(1) == 0 && (f & PAUSED)) WR32(b + B_FLAGS, (f & ~PAUSED) | PLAYING);
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_set_current_position(struct cpu *c) /* (buf, offset) */
{
    uint32_t b = ARG(0);
    EnterCriticalSection(&lock);
    WR32(b + B_POS, ARG(1)); WR32(b + B_START, GetTickCount());
    LeaveCriticalSection(&lock);
    c->eax = 0;
}
void ds_get_status(struct cpu *c) /* (buf, &status): DSBSTATUS_PLAYING 1, DSBSTATUS_LOOPING 4 */
{
    uint32_t b = ARG(0);
    EnterCriticalSection(&lock);
    cursor(b);
    uint32_t f = RD32(b + B_FLAGS);
    LeaveCriticalSection(&lock);
    put(ARG(1), (f & PLAYING ? 1 : 0) | ((f & (PLAYING | LOOPING)) == (PLAYING | LOOPING) ? 4 : 0));
    c->eax = 0;
}
/* (buf, &play, &write). shortcut: the write cursor equals the play cursor; the hardware's lead is not
   known yet. */
void ds_get_current_position(struct cpu *c)
{
    EnterCriticalSection(&lock);
    uint32_t p = cursor(ARG(0));
    LeaveCriticalSection(&lock);
    put(ARG(1), p); put(ARG(2), p); c->eax = 0;
}
