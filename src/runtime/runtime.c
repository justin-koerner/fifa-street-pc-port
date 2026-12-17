/* Runtime support for recompiled code: dispatch, traps and instruction helpers (docs/recompiler.md). */
#include "guest.h"
#include <stdio.h>
#include <stdlib.h>
#include <intrin.h>

uint8_t *g_mem;
void (*g_kernel)(struct cpu *c, uint32_t ordinal); /* set by the kernel shim; tests run without it */

__declspec(thread) uint32_t g_last_indirect; /* last indirect call target of this thread, for crash reports */

void call_guest(struct cpu *c, uint32_t target)
{
    g_last_indirect = target;
    unsigned lo = 0, hi = g_nfuncs;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (g_funcs[mid].va < target) lo = mid + 1; else hi = mid;
    }
    if (lo < g_nfuncs && g_funcs[lo].va == target) { g_funcs[lo].fn(c); return; }
    if ((target & 0x80000000u) && g_kernel) { g_kernel(c, target & 0xffff); return; } /* kernel import thunk */
    fprintf(stderr, "call_guest: no function at %08x\n", target);
    if (g_kernel) exit(5); /* in the game a missing function corrupts the stack: stop here */
    c->esp += 4; /* behave like an immediate ret */
}

int g_host_traps;
void host_trap(struct cpu *c, uint32_t addr, const char *what)
{
    (void)c;
    g_host_traps++;
    fprintf(stderr, "host_trap at %08x: %s\n", addr, what);
    if (g_kernel) exit(7); /* the translation ends the function here: continuing would corrupt the caller */
}

uint64_t host_rdtsc(void) { return __rdtsc(); }

/* `in` from an Xbox hardware port. The one reached so far is 0x80c0 in the D3D vertical-blank handler
   (0x2594ad), whose bit 5 tells the interlaced field; the PC has no such port and reads 0 (unverified) */
uint32_t host_port_in(uint32_t port) { (void)port; return 0; }

/* Inspect the source format before widening. A subnormal float becomes a normal double. */
double fld32(struct cpu *c, uint32_t addr)
{
    uint32_t bits = RD32(addr) & 0x7fffffffu;
    if (bits && bits < 0x00800000u) c->fsw |= FP_DENORMAL;
    if (bits > 0x7f800000u && bits < 0x7fc00000u) c->fsw |= FP_INVALID;
    return RDF32(addr);
}

double fld64(struct cpu *c, uint32_t addr)
{
    uint64_t bits = RD64(addr) & 0x7fffffffffffffffull;
    if (bits && bits < 0x0010000000000000ull) c->fsw |= FP_DENORMAL;
    if (bits > 0x7ff0000000000000ull && bits < 0x7ff8000000000000ull) c->fsw |= FP_INVALID;
    return RDF64(addr);
}

/* SSE2 keeps the first quiet NaN. x87 takes the larger significand,
   preferring the positive sign when the significands are equal. */
static inline int prefer_second_nan(double a, double b)
{
    uint64_t x, y;
    const uint64_t quiet = 0x7ff8000000000000ull;
    memcpy(&x, &a, sizeof x);
    if ((x & quiet) != quiet) return 0;
    memcpy(&y, &b, sizeof y);
    if ((y & quiet) != quiet) return 0;
    return (y << 1) > (x << 1) || ((y << 1) == (x << 1) && y < x);
}

/* The six exception bits have the same positions in MXCSR and the x87 status word.
   Isolate one scalar operation so host rendering, mixing and guest SSE cannot contribute
   flags. Keep the existing binary64 precision and translate the guest rounding control. */
#define X87_BEGIN \
    unsigned saved, status, mode = 0x1f80u | ((c->fcw & 0xc00u) << 3); \
    __asm { stmxcsr saved } \
    __asm { ldmxcsr mode } \
    __asm { movsd xmm0, a }
#define X87_END \
    __asm { stmxcsr status } \
    __asm { ldmxcsr saved } \
    c->fsw |= status & 0x3f
#define X87_BINARY(name, op) \
    double name(struct cpu *c, double a, double b) { \
        if (prefer_second_nan(a, b)) return b; \
        X87_BEGIN \
        __asm { op xmm0, b } \
        __asm { movsd a, xmm0 } \
        X87_END; \
        return a; \
    }

X87_BINARY(x87_add, addsd)
X87_BINARY(x87_sub, subsd)
X87_BINARY(x87_mul, mulsd)
X87_BINARY(x87_div, divsd)

double x87_sqrt(struct cpu *c, double a)
{
    X87_BEGIN
    __asm { sqrtsd xmm0, xmm0 }
    __asm { movsd a, xmm0 }
    X87_END;
    return a;
}

void fst32(struct cpu *c, uint32_t addr, double a)
{
    uint32_t bits;
    X87_BEGIN
    __asm { cvtsd2ss xmm0, xmm0 }
    __asm { movd bits, xmm0 }
    X87_END;
    WR32(addr, bits);
}
#undef X87_BINARY
#undef X87_END
#undef X87_BEGIN

double x87_rem(struct cpu *c, double a, double b)
{
    /* FPREM can return a partial remainder. The guest tests C2 and repeats. */
    uint8_t env[28];
    uint16_t sw;
    __asm {
        fnstenv env
        fnclex
        fld b
        fld a
        fprem
        fnstsw sw
        fstp a
        fstp st(0)
        fldenv env
    }
    c->fsw = (c->fsw & ~0x4700) | (sw & 0x473f);
    return a;
}

void x87_narrow(struct cpu *c, uint32_t src, uint32_t dst)
{
    uint8_t env[28];
    uint16_t sw, cw = 0x37f | (c->fcw & 0xc00);
    uint8_t *from = g_mem + src, *to = g_mem + dst;
    __asm {
        mov eax, from
        mov edx, to
        fnstenv env
        fnclex
        fldcw cw
        fld tbyte ptr [eax]
        fstp qword ptr [edx]
        fnstsw sw
        fldenv env
    }
    c->fsw = (c->fsw & ~0x200) | (sw & 0x23f);
}

double rd_f80(uint32_t a)
{
    uint64_t mant = RD64(a);
    uint32_t se = RD16(a + 8), e = se & 0x7fff;
    double v;
    if (e == 0x7fff && (mant << 1)) {
        /* x87 has an explicit integer bit and 11 more fraction bits than binary64. */
        uint64_t bits = 0x7ff8000000000000ull | ((mant << 1) >> 12);
        memcpy(&v, &bits, sizeof v);
    }
    else if (e == 0x7fff) v = INFINITY;
    else if (e == 0 && mant == 0) v = 0.0;
    else v = ldexp((double)mant, (int)e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}

void wr_f80(uint32_t a, double v)
{
    uint64_t mant = 0;
    uint32_t se = signbit(v) ? 0x8000 : 0;
    double m = fabs(v);
    if (isnan(v)) {
        uint64_t bits;
        memcpy(&bits, &v, sizeof bits);
        mant = 0xc000000000000000ull | (bits << 11);
        se |= 0x7fff;
    }
    else if (isinf(v)) { mant = 0x8000000000000000ull; se |= 0x7fff; }
    else if (m != 0.0) {
        int e;
        double f = frexp(m, &e); /* m = f * 2^e, f in [0.5, 1) */
        mant = (uint64_t)ldexp(f, 64);
        se |= (uint32_t)(e - 1 + 16383);
    }
    WR64(a, mant);
    WR16(a + 8, se);
}

double fround(struct cpu *c, double v)
{
    switch ((c->fcw >> 10) & 3) {
    case 0: return nearbyint(v); /* host default is round to nearest even */
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

double fscale(double a, double b)
{
    double e = trunc(b);
    if (e != e) return e;
    return ldexp(a, e > 100000 ? 100000 : e < -100000 ? -100000 : (int)e); /* beyond double range either way */
}

double x87_round(struct cpu *c, double v)
{
    double r = fround(c, v);
    if (!isnan(v) && r != v) c->fsw |= FP_INEXACT;
    return r;
}

static int64_t store_int(struct cpu *c, double v, double r, int bits)
{
    double lim = ldexp(1.0, bits - 1);
    if (!(r >= -lim && r < lim)) {
        c->fsw |= FP_INVALID;
        return bits == 64 ? INT64_MIN : -(int64_t)lim;
    }
    if (r != v) c->fsw |= FP_INEXACT;
    return (int64_t)r;
}

int64_t fist(struct cpu *c, double v, int bits) { return store_int(c, v, fround(c, v), bits); }
int64_t ftrunc_int(struct cpu *c, double v, int bits) { return store_int(c, v, trunc(v), bits); }

void fxam(struct cpu *c)
{
    double v = ST(0);
    uint16_t cc;
    if (isnan(v)) cc = 0x0100;
    else if (isinf(v)) cc = 0x0500;
    else if (v == 0.0) cc = 0x4000;
    else if (fpclassify(v) == FP_SUBNORMAL) cc = 0x4400;
    else cc = 0x0400;
    c->fsw = (uint16_t)((c->fsw & ~0x4700) | cc | (signbit(v) ? 0x0200 : 0));
}

uint32_t cvt_f2i(float v, int truncate)
{
    double r = truncate ? trunc((double)v) : nearbyint((double)v);
    if (r != r || r >= 2147483648.0 || r < -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)r;
}

/* MMX: lanes of 8, 16 or 32 bits in a uint64_t */
#define LANE(x, bits, k) (((x) >> ((k) * (bits))) & ((1ull << (bits)) - 1))
static uint64_t lanes(uint64_t a, uint64_t b, int bits, int64_t (*op)(int64_t, int64_t, int))
{
    uint64_t r = 0;
    for (int k = 0; k < 64 / bits; k++)
        r |= ((uint64_t)op((int64_t)LANE(a, bits, k), (int64_t)LANE(b, bits, k), bits) & ((1ull << bits) - 1)) << (k * bits);
    return r;
}
static int64_t sx(int64_t v, int bits) { return (int64_t)(v << (64 - bits)) >> (64 - bits); }
static int64_t op_add(int64_t a, int64_t b, int bits) { (void)bits; return a + b; }
static int64_t op_sub(int64_t a, int64_t b, int bits) { (void)bits; return a - b; }
static int64_t op_addus(int64_t a, int64_t b, int bits) { int64_t r = a + b, m = (1ll << bits) - 1; return r > m ? m : r; }
static int64_t op_mulh(int64_t a, int64_t b, int bits) { return (sx(a, bits) * sx(b, bits)) >> bits; }

uint64_t mmx_paddb(uint64_t a, uint64_t b) { return lanes(a, b, 8, op_add); }
uint64_t mmx_paddw(uint64_t a, uint64_t b) { return lanes(a, b, 16, op_add); }
uint64_t mmx_paddd(uint64_t a, uint64_t b) { return lanes(a, b, 32, op_add); }
uint64_t mmx_paddusb(uint64_t a, uint64_t b) { return lanes(a, b, 8, op_addus); }
uint64_t mmx_psubw(uint64_t a, uint64_t b) { return lanes(a, b, 16, op_sub); }
uint64_t mmx_pmulhw(uint64_t a, uint64_t b) { return lanes(a, b, 16, op_mulh); }
uint64_t mmx_pand(uint64_t a, uint64_t b) { return a & b; }
uint64_t mmx_por(uint64_t a, uint64_t b) { return a | b; }
uint64_t mmx_pxor(uint64_t a, uint64_t b) { return a ^ b; }

uint64_t mmx_pmaddwd(uint64_t a, uint64_t b)
{
    uint64_t r = 0;
    for (int k = 0; k < 2; k++) {
        int64_t s = sx(LANE(a, 16, 2 * k), 16) * sx(LANE(b, 16, 2 * k), 16)
                  + sx(LANE(a, 16, 2 * k + 1), 16) * sx(LANE(b, 16, 2 * k + 1), 16);
        r |= ((uint64_t)s & 0xffffffffull) << (32 * k);
    }
    return r;
}

static uint64_t pack(uint64_t a, uint64_t b, int from, int to, int64_t lo, int64_t hi)
{
    uint64_t r = 0;
    int n = 64 / from;
    for (int k = 0; k < 2 * n; k++) {
        int64_t v = sx(LANE(k < n ? a : b, from, k % n), from);
        v = v < lo ? lo : v > hi ? hi : v;
        r |= ((uint64_t)v & ((1ull << to) - 1)) << (k * to);
    }
    return r;
}
uint64_t mmx_packssdw(uint64_t a, uint64_t b) { return pack(a, b, 32, 16, -32768, 32767); }
uint64_t mmx_packuswb(uint64_t a, uint64_t b) { return pack(a, b, 16, 8, 0, 255); }

static uint64_t unpack(uint64_t a, uint64_t b, int bits, int high)
{
    uint64_t r = 0;
    int n = 32 / bits, off = high ? n : 0;
    for (int k = 0; k < n; k++)
        r |= (LANE(a, bits, k + off) << (2 * k * bits)) | (LANE(b, bits, k + off) << ((2 * k + 1) * bits));
    return r;
}
uint64_t mmx_punpckldq(uint64_t a, uint64_t b) { return unpack(a, b, 32, 0); }
uint64_t mmx_punpckhdq(uint64_t a, uint64_t b) { return unpack(a, b, 32, 1); }
uint64_t mmx_punpcklwd(uint64_t a, uint64_t b) { return unpack(a, b, 16, 0); }
uint64_t mmx_punpckhwd(uint64_t a, uint64_t b) { return unpack(a, b, 16, 1); }

static uint64_t shift(uint64_t a, uint64_t n, int bits, int kind) /* kind 0 left, 1 logical right, 2 arithmetic right */
{
    uint64_t r = 0;
    if (n >= (uint64_t)bits && kind != 2) return 0;
    for (int k = 0; k < 64 / bits; k++) {
        int64_t v = (int64_t)LANE(a, bits, k);
        if (kind == 0) v = v << n;
        else if (kind == 1) v = (int64_t)((uint64_t)v >> n);
        else v = sx(v, bits) >> (n >= (uint64_t)bits ? bits - 1 : n);
        r |= ((uint64_t)v & (bits == 64 ? ~0ull : (1ull << bits) - 1)) << (k * bits);
    }
    return r;
}
uint64_t mmx_psrlq(uint64_t a, uint64_t n) { return n > 63 ? 0 : a >> n; }
uint64_t mmx_psllq(uint64_t a, uint64_t n) { return n > 63 ? 0 : a << n; }
uint64_t mmx_psrad(uint64_t a, uint64_t n) { return shift(a, n, 32, 2); }
uint64_t mmx_psrld(uint64_t a, uint64_t n) { return shift(a, n, 32, 1); }
uint64_t mmx_pslld(uint64_t a, uint64_t n) { return shift(a, n, 32, 0); }
uint64_t mmx_psraw(uint64_t a, uint64_t n) { return shift(a, n, 16, 2); }
uint64_t mmx_psrlw(uint64_t a, uint64_t n) { return shift(a, n, 16, 1); }
uint64_t mmx_psllw(uint64_t a, uint64_t n) { return shift(a, n, 16, 0); }

uint64_t mmx_pshufw(uint64_t a, uint32_t imm)
{
    uint64_t r = 0;
    for (int k = 0; k < 4; k++) r |= LANE(a, 16, (imm >> (2 * k)) & 3) << (16 * k);
    return r;
}
