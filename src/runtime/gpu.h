/* NV2A state as the push-buffer reader (gpu.c) leaves it, for the draw translation (nv2a.c) */
#pragma once
#include <stdint.h>

#define NV_PROG_SLOTS 136   /* transform program instructions (4 words each) */
#define NV_CONSTS 192       /* transform constants (4 floats each) */
#define NV_MAX_VERTS 65536

struct nv2a {
    uint32_t reg[0x800];                  /* last value written to each Kelvin method (index = method / 4) */
    uint32_t prog[NV_PROG_SLOTS * 4], prog_load;
    uint32_t consts[NV_CONSTS * 4], const_load;
    float attr[16][4];                    /* current vertex attributes */
    uint32_t prim, nverts;                /* primitive of the open BEGIN_END and its vertices */
    uint32_t frame;                       /* flips so far (FLIP_INCREMENT_WRITE) */
    float verts[NV_MAX_VERTS][16][4];
};
extern struct nv2a g_nv;

void gpu_draw(void);            /* BEGIN_END closed: draw g_nv.verts */
void gpu_clear(uint32_t flags); /* CLEAR_SURFACE */
void gpu_vblank(void);          /* the display's vertical blank: performs the queued flip */
