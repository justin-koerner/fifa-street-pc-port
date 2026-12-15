/* Render layer: the PC Direct3D 8 side of the port (render_d3d8.c). The NV2A translation (nv2a.c) hands it
   D3D8 shader tokens, D3D8 render-state values and decoded textures. */
#pragma once
#include <stdint.h>

int render_init(unsigned w, unsigned h); /* opens the window and the device; 0 on failure */
void render_present(void);               /* shows the colour surface last drawn to */

/* Surfaces are named by their guest address; a surface later read as a texture is found by that address.
   x, y, w, h: the clip rectangle, which becomes the viewport; the surface covers x + w by y + h, and one already
   that large keeps its content. nv2a.c passes an anti-aliased surface at its sample size (clip times the factor). */
void render_target(uint32_t color, uint32_t zeta, unsigned x, unsigned y, unsigned w, unsigned h);
/* rect: x0, y0, x1, y1 (exclusive) in surface pixels, or NULL for the viewport */
void render_clear(int color, uint32_t argb, int z, float depth, int stencil, unsigned stencil_value, const unsigned *rect);
int render_is_target(uint32_t addr);
/* a texture at addr with this content hash is already uploaded: the caller may pass data NULL */
int render_texture_known(uint32_t addr, uint32_t hash);

enum { RENDER_ARGB8, RENDER_DXT1, RENDER_DXT3, RENDER_DXT5 };
struct render_tex {
    uint32_t addr;          /* 0: stage unused */
    unsigned w, h, format;  /* format: RENDER_* of `data` */
    const void *data;       /* A8R8G8B8 rows of w texels, or DXT blocks; NULL when known or a render target */
    uint32_t hash;          /* content hash of the guest data */
    unsigned address_u, address_v, filter; /* D3DTADDRESS_*, D3DTEXF_* */
    int projected;          /* 2D lookup at (s/q, t/q), q in the third coordinate */
};

/* vs, ps: D3D8 shader tokens (vs.1.1 over 16 float4 inputs v0..v15, ps.1.1), each ended by 0x0000ffff;
   vs_consts: 96 float4; ps_consts: 8 float4; states: (D3DRS_*, value) pairs ended by 0;
   verts: nverts vertices of 16 float4; index: point, line or triangle list (D3DPT_*) of nindex entries into
   verts, or NULL when verts is that list itself */
void render_draw(const uint32_t *vs, const uint32_t *ps, const float *vs_consts, const float *ps_consts,
                 const struct render_tex tex[4], const uint32_t *states, int d3d_primitive,
                 const float *verts, unsigned nverts, const uint16_t *index, unsigned nindex);
