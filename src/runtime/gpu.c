/* NV2A push-buffer reader (docs/runtime.md). The XDK Direct3D library and the game's own code
   (imm_batch_*, BeginPush callers, prebuilt push buffers run by RunPushBuffer) describe every GPU
   operation as NV2A methods in the push buffer, in order; this is the one complete record of what the game
   asks the GPU to do. The library hands new work to the GPU in CDevice_KickOff (0x251c50, and 0x251d00);
   the host reads [last position, put) there before the original runs.
   Command words and method numbers are xemu-derived (hw/xbox/nv2a/nv2a_pfifo.c, nv2a_regs.h), not verified
   on hardware: (w & 0xe0000003) == 0x20000000 old jump, (w & 3) == 1 jump, (w & 3) == 2 call,
   w == 0x00020000 return, otherwise a method header: method w & 0x1ffc, subchannel (w >> 13) & 7,
   count (w >> 18) & 0x7ff, bit 30 = non-increasing. Subchannel 0 is the 3D object (class 0x97, Kelvin). */
#include "kernel.h"
#include "gen.h"
#include "gpu.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define PHYS(a) ((a) & 0x0fffffffu) /* push-buffer and GPU addresses are physical; low guest memory is identity-mapped */

struct nv2a g_nv;              /* Kelvin state as the methods left it */
static uint32_t get;           /* next unread command */
static unsigned hist[8][0x800], kickoffs;
static int stats = -1;         /* XBOX_GPU_STATS=n: print the method counts after n kickoffs */

static float f32(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }

/* the vertex in progress: immediate attribute writes update it, writing attribute 0 (position) emits it */
static void emit(void)
{
    if (g_nv.prim && g_nv.nverts < NV_MAX_VERTS) memcpy(g_nv.verts[g_nv.nverts++], g_nv.attr, sizeof g_nv.attr);
}

/* attribute `a` of vertex `i` from the vertex arrays (0x1720 offsets, 0x1760 formats) */
static void fetch(unsigned a, uint32_t i, float out[4])
{
    uint32_t fmt = g_nv.reg[(0x1760 >> 2) + a], type = fmt & 0xf, size = (fmt >> 4) & 0xf, stride = fmt >> 8;
    uint32_t p = PHYS(g_nv.reg[(0x1720 >> 2) + a] & 0x7fffffffu) + i * stride; /* bit 31 picks DMA_VERTEX_B (base 0 assumed) */
    out[0] = out[1] = out[2] = 0; out[3] = 1;
    for (uint32_t k = 0; k < size && k < 4; k++) {
        switch (type) {
        case 2: out[k] = f32(RD32(p + 4 * k)); break;                                   /* F */
        case 0: out[k] = RD8(p + (k < 3 ? 2 - k : 3)) / 255.0f; break;                  /* UB_D3D: B,G,R,A in memory */
        case 4: out[k] = RD8(p + k) / 255.0f; break;                                    /* UB_OGL */
        case 1: out[k] = (int16_t)RD16(p + 2 * k) / 32767.0f; break;                    /* S1 */
        case 5: out[k] = (int16_t)RD16(p + 2 * k); break;                               /* S32K */
        case 6: { uint32_t v = RD32(p); int32_t x = (int32_t)(v << 21) >> 21, y = (int32_t)(v << 10) >> 21, z = (int32_t)v >> 22;
                  out[0] = x / 1023.0f; out[1] = y / 1023.0f; out[2] = z / 511.0f; k = 3; break; } /* CMP 11:11:10 */
        }
    }
}

static void array_vertex(uint32_t i)
{
    for (unsigned a = 0; a < 16; a++)
        if ((g_nv.reg[(0x1760 >> 2) + a] >> 4) & 0xf) fetch(a, i, g_nv.attr[a]);
    emit();
}

/* INLINE_ARRAY: vertex data in the push buffer, the enabled attributes of each vertex in order */
static unsigned inline_attr, inline_comp; /* position in the enabled-attribute list of the current vertex */
static void inline_word(uint32_t v)
{
    unsigned en[16], n = 0;
    for (unsigned a = 0; a < 16; a++)
        if ((g_nv.reg[(0x1760 >> 2) + a] >> 4) & 0xf) en[n++] = a;
    if (!n) return;
    uint32_t fmt = g_nv.reg[(0x1760 >> 2) + en[inline_attr]], type = fmt & 0xf, size = (fmt >> 4) & 0xf;
    float *d = g_nv.attr[en[inline_attr]];
    if (type == 2) {
        d[inline_comp] = f32(v);
        if (++inline_comp < size) return;
    } else if (type == 0) { /* D3DCOLOR: B, G, R, A from the low byte */
        d[2] = (v & 0xff) / 255.0f; d[1] = (v >> 8 & 0xff) / 255.0f; d[0] = (v >> 16 & 0xff) / 255.0f; d[3] = (v >> 24) / 255.0f;
    } else { fprintf(stderr, "gpu: inline array type %u not handled\n", type); exit(9); }
    inline_comp = 0;
    if (++inline_attr == n) { inline_attr = 0; emit(); }
}

/* Flips: the library ends each Swap with FLIP_INCREMENT_WRITE (0x12c) and FLIP_STALL (0x130); the GPU stalls
   there until the vertical blank has performed the queued flip (one flip per vertical blank), and Swap's
   D3D_BlockOnTime on the previous frame's fence holds the CPU behind it, which paces the game at the display
   rate (D3DPRESENT_INTERVAL_DEFAULT) with the CPU one frame ahead. The host reads the push buffer at once, so
   the reader waits at frame n's FLIP_STALL, inside Swap n, until frame n-1's flip is done: the moment that
   fence would pass. */
static volatile long vblanks;
static long flip_due, prev_due; /* vertical blank count at which the last and the one before flip */
void gpu_vblank(void) { InterlockedIncrement(&vblanks); WakeByAddressAll((void *)&vblanks); }

static void method(unsigned sub, uint32_t m, uint32_t v)
{
    hist[sub][m >> 2]++;
    if (sub != 0) return; /* 2D objects: not reached by anything drawn yet */
    g_nv.reg[m >> 2] = v;
    if (m >= 0xb00 && m < 0xb80) { /* TRANSFORM_PROGRAM window: words at the load slot */
        if (g_nv.prog_load < NV_PROG_SLOTS * 4) g_nv.prog[g_nv.prog_load++] = v;
    } else if (m >= 0xb80 && m < 0xc00) { /* TRANSFORM_CONSTANT window */
        if (g_nv.const_load < NV_CONSTS * 4) g_nv.consts[g_nv.const_load++] = v;
    } else if (m >= 0xaf0 && m < 0xb00) g_nv.consts[58 * 4 + ((m - 0xaf0) >> 2)] = v; /* VIEWPORT_SCALE: c[-38] (xemu) */
    else if (m >= 0xa20 && m < 0xa30) g_nv.consts[59 * 4 + ((m - 0xa20) >> 2)] = v;  /* VIEWPORT_OFFSET: c[-37] (xemu) */
    else if (m == 0x1e9c) g_nv.prog_load = v * 4;
    else if (m == 0x1ea4) { static int log = -1; if (log < 0) log = getenv("XBOX_GPU_CONSTS") != NULL; g_nv.const_load = v * 4; if (log) fprintf(stderr, "const load %u\n", v); }
    else if (m >= 0x1880 && m < 0x1900) { /* VERTEX_DATA2F_M[16]: x, y */
        unsigned a = (m - 0x1880) >> 3, k = (m >> 2) & 1;
        g_nv.attr[a][k] = f32(v);
        if (k == 1) { g_nv.attr[a][2] = 0; g_nv.attr[a][3] = 1; if (a == 0) emit(); }
    } else if (m >= 0x1a00 && m < 0x1b00) { /* VERTEX_DATA4F_M[16] */
        unsigned a = (m - 0x1a00) >> 4, k = (m >> 2) & 3;
        g_nv.attr[a][k] = f32(v);
        if (k == 3 && a == 0) emit();
    } else if (m >= 0x1940 && m < 0x1980) { /* VERTEX_DATA4UB[16]: r, g, b, a bytes from the low end (xemu) */
        unsigned a = (m - 0x1940) >> 2;
        for (unsigned k = 0; k < 4; k++) g_nv.attr[a][k] = (v >> (8 * k) & 0xff) / 255.0f;
        if (a == 0) emit();
    } else if (m >= 0x1518 && m < 0x1528) { /* VERTEX4F */
        g_nv.attr[0][(m - 0x1518) >> 2] = f32(v);
        if (m == 0x1524) emit();
    } else if (m == 0x17fc) { /* BEGIN_END */
        if (v) { g_nv.prim = v; g_nv.nverts = 0; inline_attr = inline_comp = 0; }
        else if (g_nv.prim) { gpu_draw(); g_nv.prim = 0; }
    } else if (m == 0x1800) { array_vertex(v & 0xffff); array_vertex(v >> 16); } /* ARRAY_ELEMENT16 */
    else if (m == 0x1808) array_vertex(v);                                          /* ARRAY_ELEMENT32 */
    else if (m == 0x1810) { for (uint32_t i = 0; i <= v >> 24; i++) array_vertex((v & 0xffffff) + i); } /* DRAW_ARRAYS */
    else if (m == 0x1818) inline_word(v);
    else if (m == 0x1d94) gpu_clear(v);
    else if (m == 0x12c) { prev_due = flip_due; flip_due = vblanks + 1 > prev_due + 1 ? vblanks + 1 : prev_due + 1; g_nv.frame++; }
    else if (m == 0x130) { long seen; while ((seen = vblanks) < prev_due) kernel_wait_change(&vblanks, seen); }
}

static void dump(void)
{
    fprintf(stderr, "gpu methods over %u kickoffs (subchannel method: count)\n", kickoffs);
    for (unsigned s = 0; s < 8; s++)
        for (unsigned m = 0; m < 0x800; m++)
            if (hist[s][m]) fprintf(stderr, "  %u %04x: %u\n", s, m << 2, hist[s][m]);
}

static void parse(uint32_t put)
{
    uint32_t ret = 0;
    unsigned guard = 0;
    while (PHYS(get) != PHYS(put)) {
        if (++guard > 0x4000000) { fprintf(stderr, "gpu: runaway push buffer at %08x\n", get); exit(9); }
        uint32_t w = RD32(PHYS(get));
        if ((w & 0xe0000003u) == 0x20000000u) { get = w & 0x1ffffffcu; continue; }
        if ((w & 3) == 1) { get = w & 0xfffffffcu; continue; }
        if ((w & 3) == 2) { ret = get + 4; get = w & 0xfffffffcu; continue; }
        if (w == 0x00020000u) { get = ret; continue; }
        uint32_t m = w & 0x1ffc, sub = (w >> 13) & 7, n = (w >> 18) & 0x7ff, same = w & 0x40000000u;
        for (uint32_t i = 0; i < n; i++)
            method(sub, same ? m : m + 4 * i, RD32(PHYS(get + 4 + 4 * i)));
        get += 4 + 4 * n;
    }
}

/* CDevice_KickOff variants (thiscall, device in ecx): put is device+0, or device+0x770 while the device
   records into a separate buffer (flag 4), as the original reads it */
void gpu_kickoff(struct cpu *c, void (*orig)(struct cpu *c))
{
    uint32_t dev = c->ecx, put = RD32(dev + 8) & 4 ? RD32(dev + 0x770) : RD32(dev);
    if (stats < 0) stats = getenv("XBOX_GPU_STATS") ? atoi(getenv("XBOX_GPU_STATS")) : 0;
    if (!get) get = RD32(dev + 0x24); /* push-buffer base: the first kickoff includes the device's init state */
    if (!(RD32(dev + 8) & 4)) { parse(put); if (++kickoffs == (unsigned)stats) dump(); }
    orig(c);
}
