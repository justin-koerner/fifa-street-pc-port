/* NV2A draw translation to PC Direct3D 8: the Kelvin state the push-buffer reader (gpu.c) collected becomes
   D3D8 calls of the render layer (render.h). The transform program (NV2A microcode) becomes vs.1.1, the
   register combiners become ps.1.1, textures are decoded from guest memory, primitives become lists.
   Field layouts and semantics are xemu-derived (hw/xbox/nv2a: vsh.c, psh.c, pgraph.c), not verified on
   hardware; the vertex-program fields match tools/nv2avs.py, the combiner fields tools/xps.py. */
#include "gpu.h"
#include "kernel.h"
#include "render.h"
#include "d3d8_pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#define R(m) g_nv.reg[(m) >> 2]
#define PHYS(a) ((a) & 0x0fffffffu)

static float f32(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static uint32_t u32(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
static unsigned fld(uint32_t w, unsigned lo, unsigned n) { return (w >> lo) & ((1u << n) - 1); }

static uint32_t tok[1024];
static unsigned ntok;
static void put(uint32_t t)
{
    if (ntok == sizeof tok / sizeof *tok) { fprintf(stderr, "nv2a: shader too long\n"); exit(9); }
    tok[ntok++] = t;
}

/* ---- transform program -> vs.1.1 ------------------------------------------------------------------------
   NV2A temps r0..r12 (r12 = the position output, readable) become virtual registers 0..12, allocated onto the
   12 vs.1.1 temps by live range. The program leaves the position in screen space (the XDK appends the
   viewport scale c[58] and offset c[59]); a tail maps it back to clip space with two host constants,
   1 / scale and the offset (vs_cmap 192 and 193), keeping w for perspective-correct interpolation (xemu vsh.c does the same). */
enum { K_TEMP, K_IN, K_CONST, K_OUT, K_ADDR }; /* register kinds; K_OUT index = vs.1.1 output token register */
struct vop { unsigned op, kind, reg, mask, nsrc; struct { unsigned kind, reg, swz, neg, rel; } s[3]; };
static struct vop vops[512];
static unsigned nvops;
#define VPOS 12 /* virtual register of the position */
#define OP_ARL 0x10000
/* PC constants: D3D8 has 96 vertex shader constants (hardware here, and its software pipeline too), the Xbox
   192. Each program's static constants are copied to c0.. (vs_cmap: the original index, or 192/193 for the
   host constants 1/scale and offset, 195.. for the texture coordinate scales). Relative reads c[a0 + i]
   (i in rel_min..rel_min + rel_span - 1) are what skinning uses: a0 comes from one vertex input (the palette
   slot). gpu_draw gives every slot a draw uses its own window of rel_span constants behind the static ones and
   rewrites the input to the window's start, splitting the draw where the windows run out - as PC skinning
   splits by bone palette. */
unsigned vs_cmap[96], vs_ncmap;
static unsigned rel_min, rel_span, arl_in, arl_comp; /* rel_span 0: no relative reads */

static int vs_slot(unsigned orig)
{
    for (unsigned k = 0; k < vs_ncmap; k++) if (vs_cmap[k] == orig) return (int)k;
    if (vs_ncmap == 96) return -1;
    vs_cmap[vs_ncmap] = orig;
    return (int)vs_ncmap++;
}

static uint32_t swizzle_of(uint32_t w, unsigned lo) /* NV2A: x in the top pair at lo..lo+1, then y, z, w downwards */
{
    uint32_t s = 0;
    for (unsigned i = 0; i < 4; i++) s |= fld(w, lo - 2 * i, 2) << (2 * i);
    return s;
}

static unsigned mask_of(unsigned nv) { return (nv >> 3 & 1) | (nv >> 1 & 2) | (nv << 1 & 4) | (nv << 3 & 8); } /* NV2A x=8 .. w=1 -> D3D x=1 .. w=8 */

static int src_of(const uint32_t *w, unsigned which, unsigned rel, void *out)
{
    struct { unsigned kind, reg, swz, neg, rel; } *s = out;
    unsigned mux, reg;
    if (which == 0) { mux = fld(w[2], 26, 2); reg = fld(w[2], 28, 4); s->neg = fld(w[1], 8, 1); s->swz = swizzle_of(w[1], 6); }
    else if (which == 1) { mux = fld(w[2], 11, 2); reg = fld(w[2], 13, 4); s->neg = fld(w[2], 25, 1); s->swz = swizzle_of(w[2], 23); }
    else { mux = fld(w[3], 28, 2); reg = fld(w[2], 0, 2) << 2 | fld(w[3], 30, 2); s->neg = fld(w[2], 10, 1); s->swz = swizzle_of(w[2], 8); }
    s->rel = 0;
    if (mux == 1) { s->kind = K_TEMP; s->reg = reg; }
    else if (mux == 2) { s->kind = K_IN; s->reg = fld(w[1], 9, 4); }
    else if (mux == 3) { s->kind = K_CONST; s->reg = fld(w[1], 13, 8); s->rel = rel; }
    else return 0;
    return 1;
}

static int reads(const struct vop *o, unsigned vreg)
{
    for (unsigned i = 0; i < o->nsrc; i++) if (o->s[i].kind == K_TEMP && o->s[i].reg == vreg) return 1;
    return 0;
}

static void vop_add(unsigned op, unsigned kind, unsigned reg, unsigned mask, unsigned nsrc, const void *srcs, const unsigned *pick)
{
    if (nvops == sizeof vops / sizeof *vops) { fprintf(stderr, "nv2a: vertex program too long\n"); exit(9); }
    struct vop *o = &vops[nvops++];
    o->op = op; o->kind = kind; o->reg = reg; o->mask = mask; o->nsrc = nsrc;
    for (unsigned i = 0; i < nsrc; i++) memcpy(&o->s[i], (const char *)srcs + pick[i] * sizeof o->s[0], sizeof o->s[0]);
}

/* NV2A output register -> vs.1.1 output (kind K_OUT: type << 8 | number) or the position virtual register */
static int out_reg(unsigned r, unsigned *kind, unsigned *reg)
{
    *kind = K_OUT;
    switch (r) {
    case 0: *kind = K_TEMP; *reg = VPOS; return 1;
    case 3: case 4: *reg = D3DSPR_ATTROUT << 8 | (r - 3); return 1;
    case 5: *reg = D3DSPR_RASTOUT << 8 | 1; return 1;
    case 6: *reg = D3DSPR_RASTOUT << 8 | 2; return 1;
    case 9: case 10: case 11: case 12: *reg = D3DSPR_TEXCRDOUT << 8 | (r - 9); return 1;
    }
    return 0; /* back colours oB0/oB1: no D3D8 counterpart (two-sided lighting) */
}

static uint32_t src_token(unsigned kind, unsigned reg, unsigned swz, unsigned mod, unsigned rel, const unsigned *phys)
{
    unsigned type = kind == K_TEMP ? D3DSPR_TEMP : kind == K_IN ? D3DSPR_INPUT : D3DSPR_CONST;
    return D3DSP_REG(type, kind == K_TEMP ? phys[reg] : reg) | swz << 16 | mod << 24 | (rel ? D3DVS_ADDRMODE_RELATIVE : 0);
}

static unsigned linear_stages; /* bit n: texture stage n holds a linear texture this draw (set by gpu_draw) */
/* PROJECT2D stages (texture mode 1) look up (s/q, t/q). D3D8 projects by the third coordinate here (it does
   not divide by w with a vertex shader: the arena went black with D3DTTFF_COUNT4), so the program's q (oTn.w)
   is written to z as well, its own z writes are dropped (a 2D lookup does not use z) and q defaults to 1 */
static int texcoord_out(const struct vop *o, const unsigned *phys, int c_scale)
{
    unsigned n = o->reg & 0xff, proj = fld(R(0x1e70), 5 * n, 5) == 1, mask = proj ? o->mask & ~4u : o->mask;
    for (int pass = 0; pass < 2; pass++) {
        if (pass && !(proj && (o->mask & 8))) break;
        if (pass) mask = 4;
        if (!mask) continue;
        int scalar = o->op == D3DSIO_DP3 || o->op == D3DSIO_DP4 || o->op == D3DSIO_RCP || o->op == D3DSIO_RSQ ||
                     o->op == D3DSIO_EXPP || o->op == D3DSIO_LOGP;
        if (pass && !scalar && (o->op == D3DSIO_LIT || o->op == D3DSIO_DST)) { fprintf(stderr, "nv2a: projective q from op %u\n", o->op); return 0; }
        put(c_scale >= 0 ? D3DSIO_MUL : o->op);
        put(D3DSP_REG(D3DSPR_TEXCRDOUT, n) | mask << 16);
        for (unsigned k = 0; k < (c_scale >= 0 ? 1 : o->nsrc); k++) {
            unsigned swz = o->s[k].swz;
            if (pass && !scalar) swz = (swz & ~0x30u) | (swz >> 2 & 0x30u); /* z takes what w takes */
            put(src_token(o->s[k].kind, o->s[k].reg, swz, o->s[k].neg ? D3DSPSM_NEG : 0, o->s[k].rel, phys));
        }
        if (c_scale >= 0) put(D3DSP_REG(D3DSPR_CONST, (unsigned)c_scale) | D3DSP_NOSWIZZLE);
    }
    return 1;
}
static int linear_format(unsigned fmt) { return (fmt >= 0x10 && fmt <= 0x13) || (fmt >= 0x1b && fmt <= 0x20) || fmt == 0x24; }

/* oPos = (screen position - offset) * (1 / scale) * w, w: undoes the program's own screen mapping (c192/c193) */
static void pos_tail(unsigned p, int c_off, int c_inv)
{
    put(D3DSIO_ADD); put(D3DSP_REG(D3DSPR_TEMP, p) | 7u << 16);
    put(D3DSP_REG(D3DSPR_TEMP, p) | D3DSP_NOSWIZZLE); put(D3DSP_REG(D3DSPR_CONST, c_off) | D3DSP_NOSWIZZLE | (unsigned)D3DSPSM_NEG << 24);
    put(D3DSIO_MUL); put(D3DSP_REG(D3DSPR_TEMP, p) | 7u << 16);
    put(D3DSP_REG(D3DSPR_TEMP, p) | D3DSP_NOSWIZZLE); put(D3DSP_REG(D3DSPR_CONST, c_inv) | D3DSP_NOSWIZZLE);
    put(D3DSIO_MUL); put(D3DSP_REG(D3DSPR_RASTOUT, 0) | 7u << 16);
    put(D3DSP_REG(D3DSPR_TEMP, p) | D3DSP_NOSWIZZLE); put(D3DSP_REG(D3DSPR_TEMP, p) | 0xffu << 16);
    put(D3DSIO_MOV); put(D3DSP_REG(D3DSPR_RASTOUT, 0) | 8u << 16); put(D3DSP_REG(D3DSPR_TEMP, p) | 0xffu << 16);
}

static int vertex_shader(uint32_t *flags)
{
    static const unsigned MAC_OP[14] = {0, D3DSIO_MOV, D3DSIO_MUL, D3DSIO_ADD, D3DSIO_MAD, D3DSIO_DP3, 0 /* dph */, D3DSIO_DP4,
                                        D3DSIO_DST, D3DSIO_MIN, D3DSIO_MAX, D3DSIO_SLT, D3DSIO_SGE, D3DSIO_MOV /* arl */};
    static const unsigned ILU_OP[8] = {0, D3DSIO_MOV, D3DSIO_RCP, D3DSIO_RCP /* rcc: rcp without its clamp */, D3DSIO_RSQ,
                                       D3DSIO_EXPP, D3DSIO_LOGP, D3DSIO_LIT};
    nvops = 0;
    *flags = 0;
    for (unsigned slot = R(0x1ea0); slot < NV_PROG_SLOTS; slot++) {
        const uint32_t *w = &g_nv.prog[4 * slot];
        unsigned mac = fld(w[1], 21, 4), ilu = fld(w[1], 25, 3), rel = fld(w[3], 1, 1);
        struct { unsigned kind, reg, swz, neg, rel; } s[3];
        int ok[3];
        for (unsigned k = 0; k < 3; k++) ok[k] = src_of(w, k, rel, &s[k]);
        for (unsigned k = 0; k < 3; k++) if (ok[k] && s[k].kind == K_CONST && (s[k].reg == 58 || s[k].reg == 59)) *flags |= 1;
        unsigned out_mask = mask_of(fld(w[3], 12, 4)), out_ilu = fld(w[3], 2, 1), to_out = fld(w[3], 11, 1), ok_kind, ok_reg;
        int has_out = out_mask && out_reg(fld(w[3], 3, 8), &ok_kind, &ok_reg);
        if (out_mask && !to_out) { fprintf(stderr, "nv2a: vertex program writes a constant\n"); return 0; }
        unsigned first = nvops;
        if (mac) {
            static const unsigned PICK[14][3] = {{0}, {0}, {0, 1}, {0, 2}, {0, 1, 2}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0, 1}, {0}};
            static const unsigned NSRC[14] = {0, 1, 2, 2, 3, 2, 2, 2, 2, 2, 2, 2, 2, 1};
            if (mac > 13 || !MAC_OP[mac]) { fprintf(stderr, "nv2a: vertex op %u not handled\n", mac); return 0; }
            unsigned mm = mask_of(fld(w[3], 24, 4));
            if (mac == 13) vop_add(OP_ARL, K_ADDR, 0, 1, 1, s, PICK[13]);
            else {
                if (has_out && !out_ilu) vop_add(MAC_OP[mac], ok_kind, ok_reg, out_mask, NSRC[mac], s, PICK[mac]);
                if (mm) vop_add(MAC_OP[mac], K_TEMP, fld(w[3], 20, 4), mm, NSRC[mac], s, PICK[mac]);
            }
        }
        unsigned mac_end = nvops;
        if (ilu) {
            static const unsigned PICK2[1] = {2};
            s[2].swz = (s[2].swz & 3) * 0x55; /* the scalar ILU ops take the first component */
            if (ilu == 1 || ilu == 7) s[2].swz = swizzle_of(w[2], 8); /* mov and lit take the vector (an ILU mov
                writes the floor's texture coordinates: replicated, they read the texture at (s, s)) */
            unsigned im = mask_of(fld(w[3], 16, 4));
            if (has_out && out_ilu) vop_add(ILU_OP[ilu], ok_kind, ok_reg, out_mask, 1, s, PICK2);
            if (im) vop_add(ILU_OP[ilu], K_TEMP, mac ? 1 : fld(w[3], 20, 4), im, 1, s, PICK2); /* with both units busy the ILU writes r1 */
        }
        /* all units read before any writes: order the ops of this slot so that no write reaches a later read */
        unsigned n = nvops - first;
        struct vop slot_ops[4];
        memcpy(slot_ops, &vops[first], n * sizeof *slot_ops);
        int done[4] = {0};
        for (unsigned k = 0; k < n; k++) {
            unsigned pick = n;
            for (unsigned a = 0; a < n && pick == n; a++) {
                if (done[a]) continue;
                int clobbers = 0;
                for (unsigned b = 0; b < n; b++)
                    if (b != a && !done[b] && slot_ops[a].kind == K_TEMP && reads(&slot_ops[b], slot_ops[a].reg)) clobbers = 1;
                if (!clobbers) pick = a;
            }
            if (pick == n) { fprintf(stderr, "nv2a: vertex slot %u needs a scratch register\n", slot); return 0; }
            done[pick] = 1;
            vops[first + k] = slot_ops[pick];
        }
        (void)mac_end;
        if (w[3] & 1) break;
    }
    /* constants: static ones to c0.., relative ones through a window per palette slot (see above) */
    vs_ncmap = 0;
    rel_min = 192;
    unsigned rel_max = 0, narl = 0;
    for (unsigned i = 0; i < nvops; i++)
        if (vops[i].op == OP_ARL) { narl++; arl_in = vops[i].s[0].reg; arl_comp = vops[i].s[0].swz & 3; if (vops[i].s[0].kind != K_IN) narl = 99; }
    for (unsigned i = 0; i < nvops; i++)
        for (unsigned k = 0; k < vops[i].nsrc; k++)
            if (vops[i].s[k].kind == K_CONST && vops[i].s[k].rel) {
                if (vops[i].s[k].reg < rel_min) rel_min = vops[i].s[k].reg;
                if (vops[i].s[k].reg > rel_max) rel_max = vops[i].s[k].reg;
            }
    rel_span = rel_min <= rel_max ? rel_max - rel_min + 1 : 0;
    if (rel_span) {
        if (narl != 1) { fprintf(stderr, "nv2a: relative constants with %u address loads not from an input\n", narl); return 0; }
        for (unsigned i = 0; i < nvops; i++)
            for (unsigned k = 0; k < vops[i].nsrc; k++)
                if (vops[i].op != OP_ARL && vops[i].s[k].kind == K_IN && vops[i].s[k].reg == arl_in) {
                    fprintf(stderr, "nv2a: the palette slot input is read by other instructions\n"); return 0;
                }
    }
    for (unsigned i = 0; i < nvops; i++)
        for (unsigned k = 0; k < vops[i].nsrc; k++) {
            if (vops[i].s[k].kind != K_CONST) continue;
            if (vops[i].s[k].rel) { vops[i].s[k].reg -= rel_min; continue; }
            int c = vs_slot(vops[i].s[k].reg);
            if (c < 0) { fprintf(stderr, "nv2a: vertex program reads more than 96 constants\n"); return 0; }
            vops[i].s[k].reg = (unsigned)c;
        }
    int c_inv = vs_slot(192), c_off = vs_slot(193), c_tex[4];
    for (unsigned k = 0; k < 4; k++) c_tex[k] = vs_slot(195 + k);
    if (c_tex[3] < 0 || vs_ncmap + rel_span > 96) { fprintf(stderr, "nv2a: vertex program reads more than 96 constants\n"); return 0; }
    /* values of the 13 virtual temps: a write of all four components that does not read the register
       starts a new value, any other write continues the current one. Their live ranges are mapped first-fit
       onto the 12 physical temps of vs.1.1 */
    enum { MAXV = 4 * 512 };
    static int vstart[MAXV], vend[MAXV], vread[MAXV]; /* vread: the value begins with a read (undefined on entry) */
    static unsigned short dst_v[512], src_v[512][3];
    unsigned nv = 0, vp[MAXV];
    int cur[13];
    for (unsigned r = 0; r < 13; r++) cur[r] = -1;
    for (unsigned i = 0; i < nvops; i++) {
        const struct vop *o = &vops[i];
        int reads_dst = 0;
        for (unsigned k = 0; k < o->nsrc; k++) {
            if (o->s[k].kind != K_TEMP) continue;
            unsigned r = o->s[k].reg;
            if (cur[r] < 0) { cur[r] = (int)nv; vstart[nv] = (int)i; vread[nv] = 1; nv++; }
            vend[cur[r]] = (int)i; src_v[i][k] = (unsigned short)cur[r];
            reads_dst |= o->kind == K_TEMP && r == o->reg;
        }
        if (o->kind != K_TEMP) continue;
        unsigned r = o->reg;
        if (cur[r] < 0 || (o->mask == 15 && !reads_dst)) { cur[r] = (int)nv; vstart[nv] = (int)i; vread[nv] = 0; nv++; }
        vend[cur[r]] = (int)i; dst_v[i] = (unsigned short)cur[r];
    }
    /* the screen mapping of the position (pos_tail) follows the last op that touches it, which frees its
       temp for the rest of the program: vs.1.1 has 12 temps, the NV2A 12 plus the readable position */
    if (cur[VPOS] < 0) { cur[VPOS] = (int)nv; vstart[nv] = vend[nv] = (int)nvops - 1; vread[nv] = 1; nv++; } /* keeps start order */
    int tail_after = vend[cur[VPOS]];
    vend[cur[VPOS]] = tail_after + 1;
    int busy_until[12];
    for (unsigned p = 0; p < 12; p++) busy_until[p] = -1;
    for (unsigned v = 0; v < nv; v++) { /* values are numbered in start order */
        unsigned p = 0;
        /* a value written by an op may take the temp of one that op reads last; one that begins with a read may not */
        while (p < 12 && (busy_until[p] > vstart[v] || (vread[v] && busy_until[p] == vstart[v]))) p++;
        if (p == 12) { fprintf(stderr, "nv2a: vertex program needs more than 12 temporaries at once\n"); return 0; }
        vp[v] = p; busy_until[p] = vend[v];
    }
    unsigned phys[13] = {0};
    /* tokens */
    ntok = 0;
    put(D3DVS_VERSION8(1, 1));
    for (unsigned i = 0; i < nvops; i++) {
        if ((int)i == tail_after + 1) pos_tail(vp[cur[VPOS]], c_off, c_inv);
        const struct vop *o = &vops[i];
        for (unsigned k = 0; k < o->nsrc; k++) if (o->s[k].kind == K_TEMP) phys[o->s[k].reg] = vp[src_v[i][k]];
        if (o->op == OP_ARL) { /* the input holds the window start (gpu_draw), an integer */
            put(D3DSIO_MOV); put(D3DSP_REG(D3DSPR_ADDR, 0) | 1u << 16);
            put(src_token(K_IN, arl_in, arl_comp * 0x55, 0, 0, phys));
            continue;
        }
        /* texture coordinates of linear textures are texels: scaled by c<195 + n> (see gpu_draw) */
        if (o->kind == K_OUT && o->reg >> 8 == D3DSPR_TEXCRDOUT && (linear_stages >> (o->reg & 0xff) & 1)) {
            if (o->op != D3DSIO_MOV || o->s[0].kind == K_CONST) { fprintf(stderr, "nv2a: texture coordinate from op %u\n", o->op); return 0; }
            if (!texcoord_out(o, phys, c_tex[o->reg & 0xff])) return 0;
            continue;
        }
        if (o->kind == K_OUT && o->reg >> 8 == D3DSPR_TEXCRDOUT) { if (!texcoord_out(o, phys, -1)) return 0; continue; }
        put(o->op);
        if (o->kind == K_ADDR) put(D3DSP_REG(D3DSPR_ADDR, 0) | 1u << 16);
        else if (o->kind == K_TEMP) put(D3DSP_REG(D3DSPR_TEMP, vp[dst_v[i]]) | o->mask << 16);
        else put(D3DSP_REG(o->reg >> 8, o->reg & 0xff) | o->mask << 16);
        for (unsigned k = 0; k < o->nsrc; k++)
            put(src_token(o->s[k].kind, o->s[k].reg, o->s[k].swz, o->s[k].neg ? D3DSPSM_NEG : 0, o->s[k].rel, phys));
    }
    if (tail_after + 1 >= (int)nvops) pos_tail(vp[cur[VPOS]], c_off, c_inv);
    for (unsigned n = 0; n < 4; n++) { /* q = 1 where the program leaves it (outputs start as 0, 0, 0, 1: xemu) */
        int w = 0;
        for (unsigned i = 0; i < nvops; i++) w |= vops[i].kind == K_OUT && vops[i].reg == (D3DSPR_TEXCRDOUT << 8 | n) && (vops[i].mask & 8);
        if (!w && fld(R(0x1e70), 5 * n, 5) == 1) { put(D3DSIO_MOV); put(D3DSP_REG(D3DSPR_TEXCRDOUT, n) | 12u << 16); put(D3DSP_REG(D3DSPR_CONST, c_tex[n]) | 0xffu << 16); }
    }
    put(D3DSHADER_END);
    return 1;
}

/* translations by program: a program is translated once per texture-mode word and set of linear stages (its only
   other inputs); the cache keeps everything vertex_shader leaves behind */
struct vs_done { uint32_t *words, nwords, modes, linear, flags, ntok, ncmap, rel_min, rel_span, arl_in, arl_comp, cmap[96], *tok; };
static int vertex_shader_cached(uint32_t *flags)
{
    static struct vs_done c[1024];
    uint32_t start = R(0x1ea0), end = start, modes = R(0x1e70), h = 2166136261u;
    while (end < NV_PROG_SLOTS && !(g_nv.prog[4 * end + 3] & 1)) end++;
    if (end < NV_PROG_SLOTS) end++; /* the slot with the end flag is translated too */
    const uint32_t *w = g_nv.prog + 4 * start;
    uint32_t n = 4 * (end - start);
    for (uint32_t k = 0; k < n; k++) h = (h ^ w[k]) * 16777619u;
    h = (h ^ modes) * 16777619u; h = (h ^ linear_stages) * 16777619u;
    unsigned i = h & 1023, probes = 0;
    for (; c[i].words && probes < 1024; i = (i + 1) & 1023, probes++) {
        struct vs_done *e = &c[i];
        if (e->nwords != n || e->modes != modes || e->linear != linear_stages || memcmp(e->words, w, n * 4)) continue;
        memcpy(tok, e->tok, e->ntok * 4); ntok = e->ntok; *flags = e->flags;
        memcpy(vs_cmap, e->cmap, sizeof vs_cmap); vs_ncmap = e->ncmap;
        rel_min = e->rel_min; rel_span = e->rel_span; arl_in = e->arl_in; arl_comp = e->arl_comp;
        return 1;
    }
    if (!vertex_shader(flags)) return 0;
    if (probes == 1024) return 1; /* full: translate every time */
    struct vs_done *e = &c[i];
    e->words = malloc(n * 4); e->tok = malloc(ntok * 4);
    if (!e->words || !e->tok) { fprintf(stderr, "nv2a: out of memory\n"); exit(9); }
    memcpy(e->words, w, n * 4); memcpy(e->tok, tok, ntok * 4);
    e->nwords = n; e->modes = modes; e->linear = linear_stages; e->flags = *flags; e->ntok = ntok;
    memcpy(e->cmap, vs_cmap, sizeof vs_cmap); e->ncmap = vs_ncmap;
    e->rel_min = rel_min; e->rel_span = rel_span; e->arl_in = arl_in; e->arl_comp = arl_comp;
    return 1;
}

/* ---- register combiners -> ps.1.1 ------------------------------------------------------------------------
   ps.1.1 has r0/r1 (= spare0/spare1), t0..t3, v0/v1 and c0..c7. A combiner value is A*B, C*D (or dot
   products) and their sum or mux, each written to a register; inputs with their mappings become source
   modifiers. Constants are allocated per shader: const_src[i] says which NV2A factor c<i> holds (stage * 2
   + 0/1, final 16/17, 18 = zero). Shapes ps.1.1 cannot express are reported and the draw is skipped. */
static unsigned const_src[8], nconst;
static int ps_fail(const char *why) { fprintf(stderr, "nv2a: combiner %s not translated\n", why); return 0; }

static int ps_const(unsigned src)
{
    for (unsigned i = 0; i < nconst; i++) if (const_src[i] == src) return (int)i;
    if (nconst == 8) return -1;
    const_src[nconst] = src;
    return (int)nconst++;
}

/* input byte -> source token; *zero/*one for the constant register 0 with identity/invert mapping */
static int ps_src(unsigned byte, int rgb, unsigned stage, uint32_t *t, int *zero, int *one)
{
    unsigned reg = byte & 15, alpha = (byte >> 4) & 1, map = byte >> 5;
    *zero = *one = 0;
    *t = ~0u; /* the constant inputs read no register: same_reg matches no output against them */
    if (reg >= 8 && reg <= 11 && !fld(R(0x1e70), 5 * (reg - 8), 5)) reg = 0; /* a stage that is off reads 0 (xemu) */
    if (reg == 0) {
        if (map == 0) { *zero = 1; return 1; }
        if (map == 1) { *one = 1; return 1; }
    }
    static const unsigned MOD[8] = {0, D3DSPSM_COMP, D3DSPSM_SIGN, D3DSPSM_SIGNNEG, D3DSPSM_BIAS, D3DSPSM_BIASNEG, 0, D3DSPSM_NEG};
    if (reg == 0) { /* zero through a signed mapping: -1, 1, -0.5, 0.5 or 0, the zero constant with the same modifier */
        int c = ps_const(18);
        if (c < 0) return ps_fail("constants");
        *t = D3DSP_REG(D3DSPR_CONST, c) | D3DSP_NOSWIZZLE | MOD[map] << 24;
        return 1;
    }
    uint32_t r;
    switch (reg) {
    case 1: case 2: { int c = ps_const(stage == 8 ? 15 + reg : stage * 2 + reg - 1); if (c < 0) return ps_fail("constants"); r = D3DSP_REG(D3DSPR_CONST, c); break; }
    case 4: case 5: r = D3DSP_REG(D3DSPR_INPUT, reg - 4); break;
    case 8: case 9: case 10: case 11: r = D3DSP_REG(D3DSPR_TEXTURE, reg - 8); break;
    case 12: case 13: r = D3DSP_REG(D3DSPR_TEMP, reg - 12); break;
    default: return ps_fail("input register (fog/sum/ef)");
    }
    /* rgb portion: .rgb or alpha replicated; alpha portion: .a (blue would be .b, which ps.1.1 lacks) */
    if (!rgb && !alpha) return ps_fail("input: blue to alpha");
    *t = r | (alpha ? 0xffu << 16 : D3DSP_NOSWIZZLE) | MOD[map] << 24;
    return 1;
}

static uint32_t ps_dst(unsigned reg, int rgb, unsigned shift)
{
    uint32_t t = reg >= 12 ? D3DSP_REG(D3DSPR_TEMP, reg - 12) : D3DSP_REG(D3DSPR_TEXTURE, reg - 8);
    return t | (rgb ? 7u : 8u) << 16 | shift << 24;
}

static int zero_const(uint32_t *t)
{
    int c = ps_const(18);
    if (c < 0) return ps_fail("constants");
    *t = D3DSP_REG(D3DSPR_CONST, c) | D3DSP_NOSWIZZLE;
    return 1;
}

/* writes value X*Y (or dot) to dst; one == Y is 1 */
static int ps_product(uint32_t dst, uint32_t x, int x0, int x1, uint32_t y, int y0, int y1, int dot)
{
    if (x0 || y0) { uint32_t z; if (!zero_const(&z)) return 0; put(D3DSIO_MOV); put(dst); put(z); return 1; }
    if (dot) { put(D3DSIO_DP3); put(dst); put(x); put(y); return 1; }
    if (x1 && y1) { uint32_t z; if (!zero_const(&z)) return 0; put(D3DSIO_MOV); put(dst); put(z | (unsigned)D3DSPSM_COMP << 24); return 1; }
    if (y1) { put(D3DSIO_MOV); put(dst); put(x); return 1; }
    if (x1) { put(D3DSIO_MOV); put(dst); put(y); return 1; }
    put(D3DSIO_MUL); put(dst); put(x); put(y);
    return 1;
}

static int same_reg(uint32_t a, uint32_t b) { return (a & 0x70001fffu) == (b & 0x70001fffu); }

static int combiner_portion(unsigned stage, int rgb, uint32_t in, uint32_t o)
{
    uint32_t s[4];
    int z[4], one[4];
    for (unsigned k = 0; k < 4; k++) if (!ps_src((in >> (24 - 8 * k)) & 255, rgb, stage, &s[k], &z[k], &one[k])) return 0;
    unsigned cd = o & 15, ab = (o >> 4) & 15, sum = (o >> 8) & 15, op = (o >> 15) & 7;
    int dot_ab = rgb && (o >> 13) & 1, dot_cd = rgb && (o >> 12) & 1, mux = (o >> 14) & 1;
    static const int SHIFT[8] = {0, -1, 1, -1, 2, -1, 15, -1}; /* x1, bias, x2, bias x2, x4, -, /2 (D3D shift 15 = -1) */
    if (SHIFT[op] < 0) return ps_fail("output bias");
    unsigned sh = (unsigned)SHIFT[op];
    if ((ab && ab < 8) || (cd && cd < 8) || (sum && sum < 8)) return ps_fail("output register");
    /* the outputs are written one after another: none may feed a later computation of this portion */
    for (unsigned k = 0; k < 4; k++) {
        if (ab && (k >= 2 || sum) && same_reg(ps_dst(ab, rgb, 0), s[k])) return ps_fail("write order");
        if (cd && sum && same_reg(ps_dst(cd, rgb, 0), s[k])) return ps_fail("write order");
    }
    if (ab && !ps_product(ps_dst(ab, rgb, sh), s[0], z[0], one[0], s[1], z[1], one[1], dot_ab)) return 0;
    if (cd) { if (!ps_product(ps_dst(cd, rgb, sh), s[2], z[2], one[2], s[3], z[3], one[3], dot_cd)) return 0; }
    if (!sum) return 1;
    uint32_t d = ps_dst(sum, rgb, sh);
    int ab_zero = z[0] || z[1], cd_zero = z[2] || z[3];
    if (mux) { /* spare0.a >= 0.5 selects CD: cnd dst, r0.a, CD, AB (both must be plain registers) */
        if (dot_ab || dot_cd || z[1] || z[3] || !one[1] || !one[3]) return ps_fail("mux of products");
        put(D3DSIO_CND); put(d); put(D3DSP_REG(D3DSPR_TEMP, 0) | 0xffu << 16); put(s[2]); put(s[0]);
        return 1;
    }
    if (ab_zero) return ps_product(d, s[2], z[2], one[2], s[3], z[3], one[3], dot_cd);
    if (cd_zero) return ps_product(d, s[0], z[0], one[0], s[1], z[1], one[1], dot_ab);
    if (dot_ab || dot_cd) return ps_fail("sum of dot products");
    if (sh) return ps_fail("shifted sum"); /* the shift would apply twice through mul + mad */
    /* AB + CD: the first product into dst, then mad/add the second (dst must not feed the second) */
    int first = 0; /* product computed first: 0 = AB, 2 = CD */
    if (same_reg(d, s[2]) || same_reg(d, s[3])) first = 2;
    unsigned o2 = 2 - first;
    if (same_reg(d, s[o2]) || same_reg(d, s[o2 + 1])) return ps_fail("sum write order");
    if (!ps_product(d, s[first], 0, one[first], s[first + 1], 0, one[first + 1], 0)) return 0;
    uint32_t back = (d & 0x70001fffu) | D3DSP_PARAM | (rgb ? D3DSP_NOSWIZZLE : 0xffu << 16);
    if (one[o2 + 1]) { put(D3DSIO_ADD); put(d); put(s[o2]); put(back); }
    else if (one[o2]) { put(D3DSIO_ADD); put(d); put(s[o2 + 1]); put(back); }
    else { put(D3DSIO_MAD); put(d); put(s[o2]); put(s[o2 + 1]); put(back); }
    return 1;
}

static int pixel_shader(void)
{
    nconst = 0;
    ntok = 0;
    put(D3DPS_VERSION8(1, 1));
    uint32_t modes = R(0x1e70);
    for (unsigned t = 0; t < 4; t++) {
        unsigned m = fld(modes, 5 * t, 5);
        if (m == 0) continue;
        if (m == 1) { put(D3DSIO_TEX); put(D3DSP_REG(D3DSPR_TEXTURE, t) | 15u << 16); }
        else if (m == 4) { put(64 /* texcoord */); put(D3DSP_REG(D3DSPR_TEXTURE, t) | 15u << 16); }
        /* DOT_PRODUCT then DOT_ST: the 3x2 matrix lookup, from stage 0 with unsigned mapping (dot rgb
           mapping 0x1e74 and other-stage input 0x1e78 zero), which ps.1.1 has as texm3x2pad/texm3x2tex */
        else if (m == 17 && t < 3 && fld(modes, 5 * (t + 1), 5) == 9 && !R(0x1e74) && !R(0x1e78)) {
            put(0x47 /* texm3x2pad */); put(D3DSP_REG(D3DSPR_TEXTURE, t) | 15u << 16); put(D3DSP_REG(D3DSPR_TEXTURE, 0) | D3DSP_NOSWIZZLE);
            put(0x48 /* texm3x2tex */); put(D3DSP_REG(D3DSPR_TEXTURE, t + 1) | 15u << 16); put(D3DSP_REG(D3DSPR_TEXTURE, 0) | D3DSP_NOSWIZZLE);
            t++;
        }
        else { static char why[64]; snprintf(why, sizeof why, "texture modes %05x (rgb mapping %x, inputs %x)", modes & 0xfffff, R(0x1e74), R(0x1e78)); return ps_fail(why); }
    }
    unsigned n = R(0x1e60) & 0xff;
    for (unsigned s = 0; s < n && s < 8; s++) {
        if (!combiner_portion(s, 1, R(0xac0 + 4 * s), R(0x1e40 + 4 * s))) return 0;
        if (!combiner_portion(s, 0, R(0x260 + 4 * s), R(0xaa0 + 4 * s))) return 0;
    }
    /* final combiner: rgb = A*B + (1-A)*C + D, alpha = G, into r0 */
    uint32_t f0 = R(0x288), f1 = R(0x28c), a, b, c, d, g;
    int za, oa, zb, ob, zc, oc, zd, od, zg, og;
    if (!ps_src(f0 >> 24, 1, 8, &a, &za, &oa) || !ps_src(f0 >> 16 & 255, 1, 8, &b, &zb, &ob) ||
        !ps_src(f0 >> 8 & 255, 1, 8, &c, &zc, &oc) || !ps_src(f0 & 255, 1, 8, &d, &zd, &od) ||
        !ps_src(f1 >> 8 & 255, 0, 8, &g, &zg, &og)) return 0;
    uint32_t r0rgb = D3DSP_REG(D3DSPR_TEMP, 0) | 7u << 16, r0 = D3DSP_REG(D3DSPR_TEMP, 0) | D3DSP_NOSWIZZLE;
    if (za && zc) { /* rgb = D */
        if (od) { uint32_t zt; if (!zero_const(&zt)) return 0; put(D3DSIO_MOV); put(r0rgb); put(zt | (unsigned)D3DSPSM_COMP << 24); }
        else if (zd) { uint32_t zt; if (!zero_const(&zt)) return 0; put(D3DSIO_MOV); put(r0rgb); put(zt); }
        else if (!same_reg(d, r0) || (d & 0x0fff0000u) != D3DSP_NOSWIZZLE) { put(D3DSIO_MOV); put(r0rgb); put(d); }
    } else if (zd && !za && !oa && !zb && !zc) { /* rgb = lerp(C, B, A) */
        if (ob || oc) return ps_fail("final unit inputs");
        put(D3DSIO_LRP); put(r0rgb); put(a); put(b); put(c);
    } else if (za && !zd && !zc && !oc) { put(D3DSIO_ADD); put(r0rgb); put(c); put(d); }
    else return ps_fail("final combiner shape");
    if (zg || og) { uint32_t zt; if (!zero_const(&zt)) return 0; put(D3DSIO_MOV); put(D3DSP_REG(D3DSPR_TEMP, 0) | 8u << 16); put(og ? zt | (unsigned)D3DSPSM_COMP << 24 : zt); }
    else if (!same_reg(g, r0) || (g & 0x0fff0000u) != 0xffu << 16) { put(D3DSIO_MOV); put(D3DSP_REG(D3DSPR_TEMP, 0) | 8u << 16); put(g); }
    put(D3DSHADER_END);
    return 1;
}

/* ---- textures -------------------------------------------------------------------------------------------- */
static uint32_t swizzle(uint32_t x, uint32_t y, unsigned lw, unsigned lh)
{
    uint32_t o = 0;
    unsigned bit = 0;
    for (unsigned i = 0; i < 16 && (i < lw || i < lh); i++) {
        if (i < lw) o |= ((x >> i) & 1) << bit++;
        if (i < lh) o |= ((y >> i) & 1) << bit++;
    }
    return o;
}

static uint32_t argb_of(unsigned fmt, uint32_t v, uint32_t palette)
{
    uint32_t r, g, b, a;
    switch (fmt) {
    case 0x00: case 0x13: return 0xff000000u | (v & 0xff) * 0x010101u;                       /* Y8 */
    case 0x01: case 0x1b: return (v & 0xff) * 0x01010101u;                                    /* AY8 */
    case 0x02: case 0x10: case 0x03: case 0x1c:                                               /* A1R5G5B5 / X1R5G5B5 */
        r = (v >> 10) & 31; g = (v >> 5) & 31; b = v & 31; a = (fmt == 0x02 || fmt == 0x10) ? ((v >> 15) ? 255 : 0) : 255;
        return a << 24 | (r << 3 | r >> 2) << 16 | (g << 3 | g >> 2) << 8 | (b << 3 | b >> 2);
    case 0x04: case 0x1d:                                                                     /* A4R4G4B4 */
        return ((v >> 12) & 15) * 0x11u << 24 | ((v >> 8) & 15) * 0x11u << 16 | ((v >> 4) & 15) * 0x11u << 8 | (v & 15) * 0x11u;
    case 0x05: case 0x11:                                                                     /* R5G6B5 */
        r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31;
        return 0xff000000u | (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
    case 0x06: case 0x12: return v;                                                           /* A8R8G8B8 */
    case 0x07: case 0x1e: return v | 0xff000000u;                                             /* X8R8G8B8 */
    case 0x0b: return RD32(palette + 4 * (v & 0xff));                                         /* I8 + palette */
    case 0x19: case 0x1f: return (v & 0xff) << 24 | 0xffffffu;                                /* A8: rgb 1 (xemu) */
    case 0x1a: case 0x20: return (v >> 8 & 0xff) << 24 | (v & 0xff) * 0x010101u;             /* A8Y8 */
    }
    return 0xffff00ffu; /* unknown format: magenta */
}

/* 0x24 LC_IMAGE_CR8YB8CB8YA8 (YUY2, the movie frames): a pixel pair as bytes Y0 U Y1 V; BT.601 video range
   to RGB as xemu converts it (unverified against the hardware) */
static uint32_t yuy2_of(uint32_t pair, unsigned odd)
{
    int y = (int)(pair >> (odd ? 16 : 0) & 255) - 16, u = (int)(pair >> 8 & 255) - 128, v = (int)(pair >> 24) - 128;
    int r = (298 * y + 409 * v + 128) >> 8, g = (298 * y - 100 * u - 208 * v + 128) >> 8, b = (298 * y + 516 * u + 128) >> 8;
    r = r < 0 ? 0 : r > 255 ? 255 : r; g = g < 0 ? 0 : g > 255 ? 255 : g; b = b < 0 ? 0 : b > 255 ? 255 : b;
    return 0xff000000u | (uint32_t)r << 16 | (uint32_t)g << 8 | (uint32_t)b;
}

static unsigned bytes_of(unsigned fmt)
{
    switch (fmt) {
    case 0x00: case 0x13: case 0x01: case 0x1b: case 0x0b: case 0x19: case 0x1f: return 1;
    case 0x06: case 0x12: case 0x07: case 0x1e: return 4;
    default: return 2;
    }
}

/* content hash that tells a changed texture: FNV-style over 8-byte words in four independent lanes (byte-wise
   FNV was 39% of the match's CPU time) */
static uint32_t fnv(uint32_t a, size_t n)
{
    uint64_t h[4] = {0xcbf29ce484222325ull, 0x84222325cbf29ce4ull, 0x9ce484222325cbf2ull, 0x2325cbf29ce48422ull}, w;
    const uint8_t *p = g_mem + a;
    size_t i = 0;
    for (; i + 32 <= n; i += 32)
        for (int k = 0; k < 4; k++) { memcpy(&w, p + i + 8 * k, 8); h[k] = (h[k] ^ w) * 0x100000001b3ull; }
    for (; i < n; i++) h[0] = (h[0] ^ p[i]) * 0x100000001b3ull;
    uint64_t r = h[0] ^ h[1] * 3 ^ h[2] * 5 ^ h[3] * 7 ^ n;
    return (uint32_t)(r ^ r >> 32);
}

/* write tracking of texture memory: once hashed, a texture's pages are read-only in both views of guest memory
   (g_mem and the 0x80000000 mirror); the first write faults, stamps the page with a new epoch and makes it
   writable again. Win32 calls must not write into guest memory directly (they fail on a read-only page
   instead of faulting): NtReadFile goes through a host buffer. */
#define NPAGE (GUEST_MEM_SIZE / 4096)
static volatile uint32_t page_epoch[NPAGE], epoch;
static uint8_t page_ro[NPAGE];
static CRITICAL_SECTION wlock;

static void protect(uint32_t p, uint32_t n, DWORD prot)
{
    DWORD old;
    if (!VirtualProtect(g_mem + p * 4096, n * 4096, prot, &old) ||
        !VirtualProtect(g_mem + 0x80000000u + p * 4096, n * 4096, prot, &old)) {
        fprintf(stderr, "nv2a: VirtualProtect %x failed (%lu)\n", p * 4096, GetLastError()); exit(9);
    }
}

static LONG CALLBACK on_write(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *r = e->ExceptionRecord;
    if (r->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || r->ExceptionInformation[0] != 1) return EXCEPTION_CONTINUE_SEARCH;
    uintptr_t off = (uintptr_t)r->ExceptionInformation[1] - (uintptr_t)g_mem;
    if (off >= 0x80000000u) off -= 0x80000000u;
    if (off >= GUEST_MEM_SIZE) return EXCEPTION_CONTINUE_SEARCH;
    uint32_t p = (uint32_t)(off / 4096);
    EnterCriticalSection(&wlock);
    if (page_ro[p]) { protect(p, 1, PAGE_READWRITE); page_ro[p] = 0; page_epoch[p] = ++epoch; }
    LeaveCriticalSection(&wlock);
    return EXCEPTION_CONTINUE_EXECUTION; /* guest memory is writable unless tracked: another thread unprotected it */
}

/* a texture's hash, recomputed only after a write to one of its pages */
static uint32_t tex_hash(uint32_t addr, size_t n, uint32_t salt)
{
    static struct { uint32_t addr, salt, epoch, hash; size_t n; } c[4096];
    static int init;
    if (!init) { InitializeCriticalSection(&wlock); AddVectoredExceptionHandler(1, on_write); init = 1; }
    unsigned k = ((addr ^ salt * 0x9e3779b9u) * 0x9e3779b9u) >> 20; /* 4096 slots; one texture under two formats gets two */
    uint32_t p0 = addr / 4096, p1 = (uint32_t)((addr + (n ? n : 1) - 1) / 4096), p;
    if (p1 >= NPAGE) return fnv(addr, n) ^ salt;
    if (c[k].addr == addr && c[k].n == n && c[k].salt == salt) {
        for (p = p0; p <= p1 && page_epoch[p] <= c[k].epoch; p++) {}
        if (p > p1) return c[k].hash;
    }
    EnterCriticalSection(&wlock); /* protect first, then hash: a write after this faults and gets a newer epoch */
    for (p = p0; p <= p1; p++) {
        uint32_t q = p;
        while (q <= p1 && !page_ro[q]) page_ro[q++] = 1;
        if (q > p) protect(p, q - p, PAGE_READONLY);
        p = q;
    }
    c[k].epoch = epoch;
    LeaveCriticalSection(&wlock);
    c[k].addr = addr; c[k].n = n; c[k].salt = salt; c[k].hash = fnv(addr, n) ^ salt;
    return c[k].hash;
}

/* texture stage i; scale: factor for its coordinates (linear textures take texel coordinates) */
static void texture(unsigned i, struct render_tex *t, float scale[2])
{
    static uint32_t *texels[4];
    static size_t cap[4];
    uint32_t base = 0x1b00 + 0x40 * i, fmtw = R(base + 4), addr = PHYS(R(base)); /* DMA A/B base 0 (unverified) */
    unsigned fmt = fld(fmtw, 8, 8), lw = fld(fmtw, 20, 4), lh = fld(fmtw, 24, 4);
    int linear = linear_format(fmt);
    unsigned w = linear ? R(base + 0x1c) >> 16 : 1u << lw, h = linear ? R(base + 0x1c) & 0xffff : 1u << lh;
    uint32_t a = R(base + 8), filt = R(base + 0x14);
    memset(t, 0, sizeof *t);
    t->addr = addr ? addr : 1; t->w = w; t->h = h;
    t->projected = fld(R(0x1e70), 5 * i, 5) == 1;
    t->address_u = a & 15; t->address_v = (a >> 8) & 15; /* NV2A 1 wrap, 2 mirror, 3 clamp, 4 border = D3DTADDRESS_* */
    if (t->address_u > 4 || !t->address_u) t->address_u = D3DTADDRESS_CLAMP;
    if (t->address_v > 4 || !t->address_v) t->address_v = D3DTADDRESS_CLAMP;
    t->filter = fld(filt, 24, 4) == 1 ? D3DTEXF_POINT : D3DTEXF_LINEAR; /* magnification 1 = nearest */
    scale[0] = linear ? 1.0f / w : 1; scale[1] = linear ? 1.0f / h : 1;
    if (render_is_target(addr)) return;
    if (fmt == 0x0c || fmt == 0x0e || fmt == 0x0f) {
        size_t size = (size_t)((w + 3) / 4) * ((h + 3) / 4) * (fmt == 0x0c ? 8 : 16);
        t->format = fmt == 0x0c ? RENDER_DXT1 : fmt == 0x0e ? RENDER_DXT3 : RENDER_DXT5;
        t->hash = tex_hash(addr, size, fmtw);
        if (!render_texture_known(t->addr, t->hash)) t->data = g_mem + addr;
        return;
    }
    unsigned bpp = bytes_of(fmt), pitch = linear ? R(base + 0x10) >> 16 : w * bpp;
    uint32_t pal = PHYS(R(base + 0x20) & ~0x3fu);
    t->format = RENDER_ARGB8;
    t->hash = tex_hash(addr, (size_t)pitch * h, fmtw) ^ (fmt == 0x0b ? tex_hash(pal, 1024, 0) : 0);
    if (render_texture_known(t->addr, t->hash)) return;
    if (cap[i] < (size_t)w * h) { free(texels[i]); cap[i] = (size_t)w * h; texels[i] = malloc(cap[i] * 4); }
    for (unsigned y = 0; y < h; y++)
        for (unsigned x = 0; x < w; x++) {
            uint32_t p = addr + (linear ? y * pitch + x * bpp : swizzle(x, y, lw, lh) * bpp);
            uint32_t v = bpp == 4 ? RD32(p) : bpp == 2 ? RD16(p) : RD8(p);
            texels[i][(size_t)y * w + x] = fmt == 0x24 ? yuy2_of(RD32(p & ~3u), x & 1) : argb_of(fmt, v, pal);
        }
    t->data = texels[i];
}

/* ---- draws ----------------------------------------------------------------------------------------------- */
/* an anti-aliased surface (anti-aliasing field of SURFACE_FORMAT, bits 12..15 after xemu: 1 two samples side by
   side, 2 four in a square) is larger than its clip by that factor: the game's 640x576 back buffer has format
   0x1128 and pitch 0x1400 and is read back as a 1280x576 texture by the downsample to the 640-wide front buffer */
static void aa_scale(unsigned *sx, unsigned *sy)
{
    unsigned aa = (R(0x208) >> 12) & 15;
    *sx = aa ? 2 : 1; *sy = aa == 2 ? 2 : 1;
}

static void target(void)
{
    unsigned w = R(0x200) >> 16, h = R(0x204) >> 16, sx, sy;
    aa_scale(&sx, &sy);
    render_target(PHYS(R(0x210)), (R(0x208) >> 4) & 15 ? PHYS(R(0x214)) : 0, (R(0x200) & 0xffff) * sx, (R(0x204) & 0xffff) * sy,
                  (w ? w : 640) * sx, (h ? h : 480) * sy);
}

/* CLEAR_SURFACE: colour from COLOR_CLEAR_VALUE (A8R8G8B8 so far), depth and stencil from ZSTENCIL_CLEAR_VALUE
   (Z24S8: depth in the top 24 bits). The clear rectangle (0x1d98/0x1d9c, max << 16 | min, max inclusive after
   xemu) equalled the surface clip in every clear of a menu-to-replay run; another one is passed on, in samples.
   shortcut: a partial channel mask clears all channels (never seen), upgrade when one shows up */
void gpu_clear(uint32_t flags)
{
    uint32_t zs = R(0x1d8c), rx = R(0x1d98), ry = R(0x1d9c), cx = R(0x200), cy = R(0x204);
    unsigned sx, sy;
    aa_scale(&sx, &sy);
    int whole = (rx & 0xffff) == (cx & 0xffff) && (rx >> 16) + 1 == (cx & 0xffff) + (cx >> 16) &&
                (ry & 0xffff) == (cy & 0xffff) && (ry >> 16) + 1 == (cy & 0xffff) + (cy >> 16);
    unsigned rect[4] = {(rx & 0xffff) * sx, (ry & 0xffff) * sy, ((rx >> 16) + 1) * sx, ((ry >> 16) + 1) * sy};
    target();
    render_clear((flags >> 4) & 15, R(0x1d90), flags & 1, (float)(zs >> 8) / 0xffffff, (flags & 2) != 0, zs & 0xff,
                 whole ? NULL : rect);
}

/* the primitive as a D3D list of indices into g_nv.verts */
static uint16_t *ix;
static size_t list_cap;
static unsigned expand(int *prim)
{
    unsigned n = g_nv.nverts, k = 0, p = g_nv.prim;
    size_t need = (size_t)n * 3 + 6;
    if (list_cap < need) { free(ix); list_cap = need; ix = malloc(need * sizeof *ix); }
#define PUT(i) (ix[k++] = (uint16_t)(i))
    switch (p) { /* NV2A primitive = GL order + 1 */
    case 1: *prim = D3DPT_POINTLIST; for (unsigned i = 0; i < n; i++) PUT(i); break;
    case 2: *prim = D3DPT_LINELIST; for (unsigned i = 0; i + 1 < n; i += 2) { PUT(i); PUT(i + 1); } break;
    case 3: case 4: *prim = D3DPT_LINELIST;
        for (unsigned i = 0; i + 1 < n; i++) { PUT(i); PUT(i + 1); }
        if (p == 3 && n > 2) { PUT(n - 1); PUT(0); }
        break;
    case 5: *prim = D3DPT_TRIANGLELIST; for (unsigned i = 0; i + 2 < n; i += 3) { PUT(i); PUT(i + 1); PUT(i + 2); } break;
    case 6: *prim = D3DPT_TRIANGLELIST;
        for (unsigned i = 0; i + 2 < n; i++) { if (i & 1) { PUT(i + 1); PUT(i); } else { PUT(i); PUT(i + 1); } PUT(i + 2); }
        break;
    case 7: case 10: *prim = D3DPT_TRIANGLELIST; for (unsigned i = 1; i + 1 < n; i++) { PUT(0); PUT(i); PUT(i + 1); } break;
    case 8: *prim = D3DPT_TRIANGLELIST;
        for (unsigned i = 0; i + 3 < n; i += 4) { PUT(i); PUT(i + 1); PUT(i + 2); PUT(i); PUT(i + 2); PUT(i + 3); }
        break;
    case 9: *prim = D3DPT_TRIANGLELIST;
        for (unsigned i = 0; i + 3 < n; i += 2) { PUT(i); PUT(i + 1); PUT(i + 3); PUT(i); PUT(i + 3); PUT(i + 2); }
        break;
    }
#undef PUT
    return k;
}

/* NV2A takes GL enum values for blend factors and functions */
static uint32_t blend_factor(unsigned f)
{
    switch (f) {
    case 0: return 1; case 1: return 2;
    case 0x300: return 3; case 0x301: return 4; case 0x302: return 5; case 0x303: return 6;
    case 0x304: return 7; case 0x305: return 8; case 0x306: return 9; case 0x307: return 10; case 0x308: return 11;
    }
    fprintf(stderr, "nv2a: blend factor %x not handled\n", f); /* constant-colour factors need D3D9 */
    return 2;
}

static uint32_t blend_op(unsigned e)
{
    switch (e) { case 0x800a: return 2; case 0x800b: return 3; case 0x8007: return 4; case 0x8008: return 5; }
    return 1;
}

/* NV2A takes GL enum values for stencil operations: KEEP, ZERO, REPLACE, INCR, DECR, INVERT, INCR_WRAP, DECR_WRAP */
static uint32_t stencil_op(unsigned o)
{
    switch (o) {
    case 0x1e00: return 1; case 0: return 2; case 0x1e01: return 3; case 0x1e02: return 4; case 0x1e03: return 5;
    case 0x150a: return 6; case 0x8507: return 7; case 0x8508: return 8;
    }
    fprintf(stderr, "nv2a: stencil op %x not handled\n", o);
    return 1;
}

static float vsc[96 * 4], psc[8 * 4];

static void argb_float(uint32_t v, float *o)
{
    o[0] = ((v >> 16) & 255) / 255.0f; o[1] = ((v >> 8) & 255) / 255.0f; o[2] = (v & 255) / 255.0f; o[3] = (v >> 24) / 255.0f;
}

/* palette windows: window u holds the constants c[slot_of[u] + rel_min ...] of rel_span registers */
static void fill_windows(const int *slot_of, unsigned used)
{
    for (unsigned u = 0; u < used; u++)
        for (unsigned i = 0; i < rel_span; i++) {
            int hw = slot_of[u] + (int)(rel_min + i);
            float *c = vsc + 4 * (vs_ncmap + u * rel_span + i);
            if (hw >= 0 && hw < 192) for (unsigned q = 0; q < 4; q++) c[q] = f32(g_nv.consts[4 * hw + q]);
            else memset(c, 0, 16);
        }
}

void gpu_draw(void)
{
    static int log_draws = -1; /* FS_GPU_LOG=n: describe the first n draws */
    static unsigned ndraw;
    if (log_draws < 0) log_draws = getenv("FS_GPU_LOG") ? atoi(getenv("FS_GPU_LOG")) : 0;
    if ((R(0x1e94) & 3) != 2) { fprintf(stderr, "nv2a: fixed-function transform (mode %u) not handled\n", R(0x1e94) & 3); return; }
    static uint32_t vs[1024], ps[1024];
    uint32_t vflags;
    linear_stages = 0;
    for (unsigned i = 0; i < 4; i++)
        if ((R(0x1b0c + 0x40 * i) >> 30 & 1) && linear_format(fld(R(0x1b04 + 0x40 * i), 8, 8))) linear_stages |= 1u << i;
    if (!vertex_shader_cached(&vflags)) return;
    memcpy(vs, tok, ntok * 4);
    unsigned nvs = ntok;
    if (!pixel_shader()) return;
    memcpy(ps, tok, ntok * 4);
    target();
    struct render_tex tex[4];
    float tex_scale[4][2];
    for (unsigned i = 0; i < 4; i++) {
        tex_scale[i][0] = tex_scale[i][1] = 1;
        if (R(0x1b0c + 0x40 * i) >> 30 & 1) texture(i, &tex[i], tex_scale[i]);
        else memset(&tex[i], 0, sizeof tex[i]);
    }
    /* host constant 192 = 1 / scale, 193 = offset of the screen mapping the program applied: the viewport constants
       when it reads them, else the surface (a program that writes screen coordinates itself) */
    float w = (float)(R(0x200) >> 16), h = (float)(R(0x204) >> 16), zmax = f32(R(0x398)), inv[4], off[4];
    float cx = (float)(R(0x200) & 0xffff), cy = (float)(R(0x204) & 0xffff);
    if (!w) w = 640;
    if (!h) h = 480;
    if (zmax <= 0) zmax = 1;
    if (vflags & 1)
        for (unsigned k = 0; k < 3; k++) { float s = f32(g_nv.consts[58 * 4 + k]); inv[k] = s ? 1 / s : 0; off[k] = f32(g_nv.consts[59 * 4 + k]); }
    else { inv[0] = 2 / w; inv[1] = -2 / h; inv[2] = 1 / zmax; off[0] = cx + w / 2; off[1] = cy + h / 2; off[2] = 0; }
    inv[3] = 0; off[3] = 0;
    for (unsigned k = 0; k < vs_ncmap; k++) {
        unsigned o = vs_cmap[k];
        if (o == 192) memcpy(vsc + 4 * k, inv, 16);
        else if (o == 193) memcpy(vsc + 4 * k, off, 16);
        else if (o >= 195) { float *v = vsc + 4 * k; v[0] = tex_scale[o - 195][0]; v[1] = tex_scale[o - 195][1]; v[2] = v[3] = 1; }
        else memcpy(vsc + 4 * k, g_nv.consts + 4 * o, 16);
    }
    for (unsigned i = 0; i < nconst; i++) {
        unsigned s = const_src[i];
        uint32_t v = s == 18 ? 0 : s >= 16 ? R(0x1e20 + 4 * (s - 16)) :
                     R((s & 1 ? 0xa80 : 0xa60) + 4 * ((R(0x1e60) >> (s & 1 ? 16 : 12) & 1) ? s / 2 : 0));
        /* COMBINER_CONTROL bits 12/16 set: every stage has its own factor 0/1, else all use stage 0's
           (XDK PS_COMBINERCOUNT_UNIQUE_C0/C1, as in xemu) */
        argb_float(v, psc + 4 * i);
    }
    uint32_t mask = R(0x358);
    /* clockwise faces are culled when the front (0x404) is culled and is clockwise (0x900), or the back and CCW */
    unsigned cull = R(0x308) ? (R(0x39c) == 0x404) == (R(0x3a0) == 0x900) ? D3DCULL_CW : D3DCULL_CCW : D3DCULL_NONE;
    int cull_all = R(0x308) && R(0x39c) == 0x408; /* front and back culled: no face is drawn, points and lines are */
    if (cull_all) cull = D3DCULL_NONE;
    uint32_t states[] = {
        D3DRS_ALPHABLENDENABLE, R(0x304) != 0, D3DRS_SRCBLEND, blend_factor(R(0x344)), D3DRS_DESTBLEND, blend_factor(R(0x348)),
        D3DRS_BLENDOP, blend_op(R(0x350)), D3DRS_ZENABLE, R(0x30c) != 0, D3DRS_ZFUNC, (R(0x354) & 7) + 1,
        D3DRS_ZWRITEENABLE, R(0x35c) != 0, D3DRS_CULLMODE, cull, D3DRS_ALPHATESTENABLE, R(0x300) != 0,
        D3DRS_ALPHAFUNC, (R(0x33c) & 7) + 1, D3DRS_ALPHAREF, R(0x340) & 0xff, D3DRS_LIGHTING, 0, D3DRS_FOGENABLE, 0,
        /* stencil (method offsets after xemu): test 0x32c, write mask 0x360, func/ref/mask 0x364-0x36c (GL compare =
           0x200 + D3DCMP - 1), operations on fail / depth fail / pass 0x370-0x378 */
        D3DRS_STENCILENABLE, R(0x32c) != 0, D3DRS_STENCILFUNC, (R(0x364) & 7) + 1, D3DRS_STENCILREF, R(0x368) & 0xff,
        D3DRS_STENCILMASK, R(0x36c) & 0xff, D3DRS_STENCILWRITEMASK, R(0x360) & 0xff, D3DRS_STENCILFAIL, stencil_op(R(0x370)),
        D3DRS_STENCILZFAIL, stencil_op(R(0x374)), D3DRS_STENCILPASS, stencil_op(R(0x378)),
        D3DRS_COLORWRITEENABLE, (mask >> 16 & 1) | (mask >> 7 & 2) | (mask << 2 & 4) | (mask >> 21 & 8), 0};
    int prim = D3DPT_TRIANGLELIST;
    unsigned n = expand(&prim);
    if (cull_all && prim == D3DPT_TRIANGLELIST) return;
    if (ndraw++ < (unsigned)log_draws)
        fprintf(stderr, "draw %u: prim %u, %u vertices, program %u, %u vs tokens, %u ps tokens, %u ps constants, target %08x, tex0 %08x %ux%u nv2a format %02x, tex1-3 %08x %08x %08x, modes %05x\n",
                ndraw, g_nv.prim, g_nv.nverts, R(0x1ea0), nvs, ntok, nconst, R(0x210), tex[0].addr, tex[0].w, tex[0].h, fld(R(0x1b04), 8, 8),
                tex[1].addr, tex[2].addr, tex[3].addr, R(0x1e70) & 0xfffff);
    if (!rel_span) { render_draw(vs, ps, vsc, psc, tex, states, prim, g_nv.verts[0][0], g_nv.nverts, ix, n); return; }
    /* palette windows: one per distinct slot (floor of the address input) */
    unsigned per = prim == D3DPT_TRIANGLELIST ? 3 : prim == D3DPT_LINELIST ? 2 : 1, nwin = (96 - vs_ncmap) / rel_span, first = 0, used = 0;
    int slot_of[96];
    static int *vslot;
    static size_t vslot_cap;
    if (vslot_cap < g_nv.nverts) { free(vslot); vslot_cap = g_nv.nverts; vslot = malloc(vslot_cap * sizeof *vslot); }
    for (unsigned v = 0; v < g_nv.nverts; v++) vslot[v] = (int)floorf(g_nv.verts[v][arl_in][arl_comp]);
    if (nwin < per) { fprintf(stderr, "nv2a: no room for the palette windows of one primitive\n"); return; }
    /* batches of whole primitives, each with the windows it needs; the address input of the batch's vertices is
       rewritten before its draw (the UP draw copies the vertices, so the next batch may rewrite them again) */
    unsigned hi = 0;
    for (unsigned v = 0; v <= n; v += per) {
        unsigned fresh = 0;
        for (unsigned j = v; j < v + per && v < n; j++) {
            int s = vslot[ix[j]], known = 0;
            for (unsigned u = 0; u < used; u++) known |= slot_of[u] == s;
            for (unsigned i = v; i < j; i++) known |= vslot[ix[i]] == s; /* new in this primitive */
            fresh += !known;
        }
        if (v == n || used + fresh > nwin) { /* draw the batch first..v-1 */
            fill_windows(slot_of, used);
            if (v > first) render_draw(vs, ps, vsc, psc, tex, states, prim, g_nv.verts[0][0], hi + 1, ix + first, v - first);
            first = v; used = 0; hi = 0;
            if (v == n) break;
        }
        for (unsigned j = v; j < v + per; j++) {
            int s = vslot[ix[j]];
            unsigned u = 0;
            while (u < used && slot_of[u] != s) u++;
            if (u == used) slot_of[used++] = s;
            g_nv.verts[ix[j]][arl_in][arl_comp] = (float)(vs_ncmap + u * rel_span);
            if (ix[j] > hi) hi = ix[j];
        }
    }
    (void)u32;
}
