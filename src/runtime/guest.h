/* Guest memory and CPU state used by recompiled code (docs/recompiler.md). */
#pragma once
#include <stdint.h>
#include <string.h>
#include <math.h>

typedef union { float f[4]; uint32_t u[4]; } xmm_t;

struct cpu {
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t fs_base;          /* guest address of the thread block FS points to */
    double st[8];              /* x87 stack (double precision; the original keeps 80-bit temporaries) */
    unsigned top;              /* x87 TOP */
    uint16_t fsw, fcw;         /* x87 status and control word */
    xmm_t x[8];                /* SSE */
    uint64_t mm[8];            /* MMX */
};

extern uint8_t *g_mem; /* guest address a lives at g_mem + a */

static inline uint32_t RD8(uint32_t a) { return g_mem[a]; }
static inline uint32_t RD16(uint32_t a) { uint16_t v; memcpy(&v, g_mem + a, 2); return v; }
static inline uint32_t RD32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
static inline uint64_t RD64(uint32_t a) { uint64_t v; memcpy(&v, g_mem + a, 8); return v; }
static inline void WR8(uint32_t a, uint32_t v) { g_mem[a] = (uint8_t)v; }
static inline void WR16(uint32_t a, uint32_t v) { uint16_t w = (uint16_t)v; memcpy(g_mem + a, &w, 2); }
static inline void WR32(uint32_t a, uint32_t v) { memcpy(g_mem + a, &v, 4); }
static inline void WR64(uint32_t a, uint64_t v) { memcpy(g_mem + a, &v, 8); }
static inline float RDF32(uint32_t a) { float v; memcpy(&v, g_mem + a, 4); return v; }
static inline double RDF64(uint32_t a) { double v; memcpy(&v, g_mem + a, 8); return v; }
static inline void WRF32(uint32_t a, double v) { float f = (float)v; memcpy(g_mem + a, &f, 4); }
static inline void WRF64(uint32_t a, double v) { memcpy(g_mem + a, &v, 8); }
static inline xmm_t RDX(uint32_t a) { xmm_t v; memcpy(&v, g_mem + a, 16); return v; }
static inline void WRX(uint32_t a, xmm_t v) { memcpy(g_mem + a, &v, 16); }
double rd_f80(uint32_t a);
void wr_f80(uint32_t a, double v);

/* parity flag: 1 when the low byte has an even number of set bits */
#define PARITY(x) ((0x9669u >> (((x) ^ ((x) >> 4)) & 0xf)) & 1)

/* x87 stack */
#define ST(i) (c->st[(c->top + (i)) & 7])
static inline void fpush(struct cpu *c, double v) { c->top = (c->top - 1) & 7; c->st[c->top] = v; }
static inline void fpop(struct cpu *c) { c->top = (c->top + 1) & 7; }
enum { FP_INVALID = 1, FP_DENORMAL = 2, FP_DIVZERO = 4, FP_OVERFLOW = 8, FP_UNDERFLOW = 16, FP_INEXACT = 32 };
double fld32(struct cpu *c, uint32_t addr);
double fld64(struct cpu *c, uint32_t addr);
void fst32(struct cpu *c, uint32_t addr, double v);
double x87_add(struct cpu *c, double a, double b);
double x87_sub(struct cpu *c, double a, double b);
double x87_mul(struct cpu *c, double a, double b);
double x87_div(struct cpu *c, double a, double b);
double x87_sqrt(struct cpu *c, double a);
double x87_round(struct cpu *c, double v);
double x87_rem(struct cpu *c, double a, double b);
void x87_narrow(struct cpu *c, uint32_t src, uint32_t dst);
static inline void fcom(struct cpu *c, double a, double b, int unordered)
{
    c->fsw &= ~0x4700;
    if (a != a || b != b) c->fsw |= 0x4500 | (unordered ? 0 : FP_INVALID);
    else if (a < b) c->fsw |= 0x0100;
    else if (a == b) c->fsw |= 0x4000;
}
double fround(struct cpu *c, double v); /* round per FCW rounding control */

/* calls between translated code and the runtime */
void call_guest(struct cpu *c, uint32_t target);           /* indirect call/jump to guest code */
extern void (*g_kernel)(struct cpu *c, uint32_t ordinal);  /* kernel import handler (kernel.c) */
void host_trap(struct cpu *c, uint32_t addr, const char *what); /* privileged or unsupported instruction */
extern int g_host_traps; /* host_trap calls so far: without a kernel (tests) host_trap returns, so callers can check */
void lib_call(struct cpu *c, uint32_t addr);               /* function of the XDK D3D8 or input library: host layer (d3d.c) */
uint64_t host_rdtsc(void);
uint32_t host_port_in(uint32_t port);

/* preemption: generated code checks before every backward jump whether another guest thread waits for the
   global lock (kernel.c) and hands over then, as the Xbox scheduler would preempt a busy loop */
extern volatile long g_gil_waiting;
void kernel_preempt(void);
#define PREEMPT() (g_gil_waiting ? kernel_preempt() : (void)0)

#define LOAD() (eax = c->eax, ecx = c->ecx, edx = c->edx, ebx = c->ebx, esp = c->esp, ebp = c->ebp, esi = c->esi, edi = c->edi)
#define SAVE() (c->eax = eax, c->ecx = ecx, c->edx = edx, c->ebx = ebx, c->esp = esp, c->ebp = ebp, c->esi = esi, c->edi = edi)

/* runtime helpers (runtime.c) */
struct guest_func { uint32_t va; void (*fn)(struct cpu *c); };
extern const struct guest_func g_funcs[];
extern const unsigned g_nfuncs;
int64_t fist(struct cpu *c, double v, int bits);       /* FIST: round per FCW, out of range -> integer indefinite */
int64_t ftrunc_int(struct cpu *c, double v, int bits); /* FISTTP */
void fxam(struct cpu *c);
double fscale(double a, double b);                      /* FSCALE: a * 2^trunc(b) */
uint32_t cvt_f2i(float v, int truncate);                /* CVTSS2SI / CVTTSS2SI */
uint64_t mmx_pmaddwd(uint64_t a, uint64_t b); uint64_t mmx_paddd(uint64_t a, uint64_t b);
uint64_t mmx_paddb(uint64_t a, uint64_t b); uint64_t mmx_paddw(uint64_t a, uint64_t b); uint64_t mmx_paddusb(uint64_t a, uint64_t b);
uint64_t mmx_psubw(uint64_t a, uint64_t b); uint64_t mmx_pmulhw(uint64_t a, uint64_t b);
uint64_t mmx_pand(uint64_t a, uint64_t b); uint64_t mmx_por(uint64_t a, uint64_t b); uint64_t mmx_pxor(uint64_t a, uint64_t b);
uint64_t mmx_packssdw(uint64_t a, uint64_t b); uint64_t mmx_packuswb(uint64_t a, uint64_t b);
uint64_t mmx_punpckldq(uint64_t a, uint64_t b); uint64_t mmx_punpckhdq(uint64_t a, uint64_t b);
uint64_t mmx_punpcklwd(uint64_t a, uint64_t b); uint64_t mmx_punpckhwd(uint64_t a, uint64_t b);
uint64_t mmx_psrlq(uint64_t a, uint64_t n); uint64_t mmx_psllq(uint64_t a, uint64_t n);
uint64_t mmx_psrad(uint64_t a, uint64_t n); uint64_t mmx_psrld(uint64_t a, uint64_t n); uint64_t mmx_pslld(uint64_t a, uint64_t n);
uint64_t mmx_psraw(uint64_t a, uint64_t n); uint64_t mmx_psrlw(uint64_t a, uint64_t n); uint64_t mmx_psllw(uint64_t a, uint64_t n);
uint64_t mmx_pshufw(uint64_t a, uint32_t imm);
