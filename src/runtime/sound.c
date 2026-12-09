/* Host sound layer for the statically linked XDK DirectSound library (DSOUND section, docs/runtime.md).
   The library drives the MCPX audio hardware directly (APU at 0xFE800000, AC97 at 0xFEC00000) from about
   45 functions, so the game-facing entry points (the C wrappers the game calls; the methods behind them are
   reached only through the library's own vtables) are host code.
   shortcut: sound is off. Objects are inert tokens, every call succeeds, buffers report "not playing" and
   position 0. Upgrade path: the audio milestone mixes the game's buffers and its software ring on Windows
   audio. */
#include "kernel.h"

#define ARG(n) RD32(c->esp + 4 + 4 * (n))

/* a zeroed guest block: a call through its (null) vtable faults visibly instead of doing anything */
static uint32_t token(void) { return mem_alloc(16, 16); }
static void put(uint32_t out, uint32_t v) { if (out) WR32(out, v); }

void ds_create(struct cpu *c) { put(ARG(1), token()); c->eax = 0; }             /* DirectSoundCreate(guid, &ds, unk) */
void ds_create_buffer(struct cpu *c) { put(ARG(1), token()); c->eax = 0; }      /* DirectSoundCreateBuffer(desc, &buf) */
void ds_create_sound_buffer(struct cpu *c) { put(ARG(2), token()); c->eax = 0; } /* IDirectSound_CreateSoundBuffer(ds, desc, &buf, unk) */
void ds_download_effects_image(struct cpu *c) { put(ARG(4), 0); c->eax = 0; }   /* (ds, image, size, loc, &desc) */
void ds_get_status(struct cpu *c) { put(ARG(1), 0); c->eax = 0; }               /* (buf, &status): not playing */
void ds_get_current_position(struct cpu *c) { put(ARG(1), 0); put(ARG(2), 0); c->eax = 0; } /* (buf, &play, &write) */
void ds_ok(struct cpu *c) { c->eax = 0; }
