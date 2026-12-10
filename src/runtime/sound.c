/* Host sound layer for the statically linked XDK DirectSound library (DSOUND section, docs/runtime.md).
   The library drives the MCPX audio hardware directly (APU at 0xFE800000, AC97 at 0xFEC00000) from about
   45 functions, so the game-facing entry points (the C wrappers the game calls; the methods behind them are
   reached only through the library's own vtables) are host code.
   Buffers keep the hardware's clock: a playing buffer's cursor advances at its byte rate and wraps in a
   looping buffer. The game's software mixer (0x174f60) fills its ring up to that cursor, and the movie
   player follows the mixer.
   shortcut: nothing is heard. Upgrade path: the audio milestone plays the buffers' data on Windows audio
   and takes the cursor from there. */
#include <windows.h>
#include "kernel.h"

#define ARG(n) RD32(c->esp + 4 + 4 * (n))

/* buffer object: a zeroed guest block (a call through its null vtable faults visibly), our state behind it */
enum { B_RATE = 4, B_SIZE = 8, B_START = 12, B_POS = 16, B_FLAGS = 20, B_ALIGN = 24 };
enum { PLAYING = 1, LOOPING = 2, PAUSED = 4 };

static uint32_t token(void) { return mem_alloc(32, 16); }
static void put(uint32_t out, uint32_t v) { if (out) WR32(out, v); }

static uint32_t new_buffer(uint32_t desc) /* Xbox DSBUFFERDESC {size, flags, bufferBytes, wfx, mixBins, inputMixBin} */
{
    uint32_t b = token(), wfx = desc ? RD32(desc + 12) : 0;
    if (wfx) { WR32(b + B_RATE, RD32(wfx + 8)); WR32(b + B_ALIGN, RD16(wfx + 12)); } /* nAvgBytesPerSec, nBlockAlign */
    WR32(b + B_SIZE, RD32(desc + 8));
    return b;
}

/* the cursor now; a one-shot buffer stops at its end */
static uint32_t cursor(uint32_t b)
{
    uint32_t f = RD32(b + B_FLAGS), size = RD32(b + B_SIZE), pos = RD32(b + B_POS);
    if (!(f & PLAYING) || !size) return pos;
    uint64_t p = pos + (uint64_t)(GetTickCount() - RD32(b + B_START)) * RD32(b + B_RATE) / 1000;
    if (f & LOOPING) p %= size;
    else if (p >= size) { WR32(b + B_FLAGS, 0); WR32(b + B_POS, 0); return 0; }
    uint32_t align = RD32(b + B_ALIGN);
    return align ? (uint32_t)p - (uint32_t)p % align : (uint32_t)p;
}
static void stop(uint32_t b) { WR32(b + B_POS, cursor(b)); WR32(b + B_FLAGS, 0); }

void ds_create(struct cpu *c) { put(ARG(1), token()); c->eax = 0; }                       /* DirectSoundCreate(guid, &ds, unk) */
void ds_create_buffer(struct cpu *c) { put(ARG(1), new_buffer(ARG(0))); c->eax = 0; }      /* DirectSoundCreateBuffer(desc, &buf) */
void ds_create_sound_buffer(struct cpu *c) { put(ARG(2), new_buffer(ARG(1))); c->eax = 0; } /* IDirectSound_CreateSoundBuffer(ds, desc, &buf, unk) */
void ds_download_effects_image(struct cpu *c) { put(ARG(4), 0); c->eax = 0; }             /* (ds, image, size, loc, &desc) */
void ds_ok(struct cpu *c) { c->eax = 0; }

void ds_set_buffer_data(struct cpu *c) /* (buf, data, bytes) */
{
    stop(ARG(0)); WR32(ARG(0) + B_SIZE, ARG(2)); WR32(ARG(0) + B_POS, 0); c->eax = 0;
}
void ds_play(struct cpu *c) /* (buf, reserved, reserved, flags): DSBPLAY_LOOPING = 1 */
{
    uint32_t b = ARG(0);
    WR32(b + B_POS, cursor(b)); WR32(b + B_START, GetTickCount());
    WR32(b + B_FLAGS, PLAYING | (ARG(3) & 1 ? LOOPING : 0));
    c->eax = 0;
}
void ds_stop(struct cpu *c) { stop(ARG(0)); c->eax = 0; } /* Stop(buf), StopEx(buf, timestamp, flags) */
void ds_pause(struct cpu *c) /* (buf, pause): DSBPAUSE_RESUME = 0, DSBPAUSE_PAUSE = 1 */
{
    uint32_t b = ARG(0), f = RD32(b + B_FLAGS);
    WR32(b + B_POS, cursor(b)); WR32(b + B_START, GetTickCount());
    if (ARG(1) == 1 && (f & PLAYING)) WR32(b + B_FLAGS, (f & ~PLAYING) | PAUSED);
    if (ARG(1) == 0 && (f & PAUSED)) WR32(b + B_FLAGS, (f & ~PAUSED) | PLAYING);
    c->eax = 0;
}
void ds_set_current_position(struct cpu *c) /* (buf, offset) */
{
    uint32_t b = ARG(0);
    WR32(b + B_POS, ARG(1)); WR32(b + B_START, GetTickCount());
    c->eax = 0;
}
void ds_get_status(struct cpu *c) /* (buf, &status): DSBSTATUS_PLAYING 1, DSBSTATUS_LOOPING 4 */
{
    uint32_t b = ARG(0);
    cursor(b);
    uint32_t f = RD32(b + B_FLAGS);
    put(ARG(1), (f & PLAYING ? 1 : 0) | ((f & (PLAYING | LOOPING)) == (PLAYING | LOOPING) ? 4 : 0));
    c->eax = 0;
}
/* (buf, &play, &write). shortcut: the write cursor equals the play cursor; the hardware's lead is not
   known yet. */
void ds_get_current_position(struct cpu *c) { uint32_t p = cursor(ARG(0)); put(ARG(1), p); put(ARG(2), p); c->eax = 0; }
