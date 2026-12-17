/* Differential test (docs/recompiler.md, milestone 2): the XBE image is mapped at its real
   addresses inside this 32-bit process, so g_mem is 0 and the original machine code and the
   recompiled C run on the very same memory. For every self-contained function (testable.h from
   tools/recomp.py --all) it runs both with the same random registers, stack and data, then
   compares registers, stack pointer, x87 result and all memory they could have written.
   The recompiled side runs first and cases where it faults are skipped. Windows cannot deliver a
   fault out of the original code here, so a fault on the original side alone ends the run, as does
   a case that hangs; both name the function.
   Windows already uses the low addresses of a normal process, so this is a DLL loaded by
   tests/recomp_diff_host.c, an executable based at 0x10000 whose own image reserves the range. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <shellapi.h>
#include "guest.h"

static const uint32_t funcs[] = {
#include "testable.h"
};

#define IMG_LO 0x10000u
#define IMG_HI 0x320000u
#define DATA_LO 0x2bdfc0u /* .data up to the end of the image: an out-of-range index into a .data table */
#define DATA_HI IMG_HI    /* writes into DOLBY behind it (0x1a6760), which must be restored and compared too */
#define SCRATCH 0x20000u   /* bytes of random data the pointers point into */
#define SCRATCH_BASE 0x30000000u
#define STACK 0x10000u
#define MAX_REDRAWS 10     /* per requested case: random inputs drawn again after a fault in the recompiled code */
#define DATA_END 0x30925cu /* end of .data with its zero-filled tail */
#define LIB_LO 0x250000u   /* D3D, XGRPH, DSOUND, XPP: writable sections with globals (D3D state at 0x261140 and on), */
#define LIB_HI 0x278000u   /* the pages between read-only .text and .rdata: restored and compared like .data */
#define STATE (LIB_HI - LIB_LO + DATA_HI - DATA_LO)

static uint8_t *scratch, *stack_lo;
static uint8_t snap_data[STATE], snap_scr[SCRATCH], snap_stk[STACK];
static uint8_t rec_data[STATE], rec_scr[SCRATCH], rec_stk[STACK];
static uint8_t snap_img[IMG_HI - IMG_LO]; /* the image as loaded: every function starts from it */

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static int ptr_heavy; /* extra draws when no case got through: a pointer chain needs every link to be a pointer */
static int fill_globals; /* last round: zero words of .data, globals the game sets at run time, get random values too */

static uint32_t value(void) /* a plausible argument: pointer into scratch, small int, float or noise */
{
    uint32_t kind = rnd() % 5;
    if (ptr_heavy && kind != 2) kind = 0;
    switch (kind) {
    case 0: case 1: return (uint32_t)(uintptr_t)scratch + (rnd() % (SCRATCH - 0x1000) & ~15u); /* 16: movaps/movntps need it */
    case 2: return rnd() % 16;
    case 3: { float f = (float)((int)(rnd() % 2001) - 1000) / 37.0f; uint32_t u; memcpy(&u, &f, 4); return u; }
    default: return rnd();
    }
}

/* shared with the inline assembly: globals only, never ebp-relative */
static uint32_t in_r[8], out_r[8], target, saved_esp, out_esp;
static uint8_t fpu_out[108];
static uint16_t initial_fcw, host_fcw;
static int operands;
static uint32_t entry_sp, return_pc, recover_pc;
static double operand0, operand1;

static __declspec(naked) void native_call(void)
{
    __asm {
        cmp target, 0
        jne execute
        mov eax, offset returned
        mov return_pc, eax
        mov eax, offset recover
        mov recover_pc, eax
        ret
    recover: /* native_fault sends a fault of the original here during a fault check */
        mov esp, saved_esp
        fninit
        fldcw host_fcw
        cld
        popad
        ret
    execute:
        pushad
        mov saved_esp, esp
        fnstcw host_fcw
        fninit
        fldcw initial_fcw
        pushfd
        cmp operands, 2
        jb one_or_none
        fld operand1
    one_or_none:
        cmp operands, 0
        je ready
        fld operand0
    ready:
        popfd
        xorps xmm0, xmm0
        mov esp, in_r[16]
        mov eax, in_r[0]
        mov ecx, in_r[4]
        mov edx, in_r[8]
        mov ebx, in_r[12]
        mov esi, in_r[24]
        mov edi, in_r[28]
        mov ebp, in_r[20]
        call enter_guest
    returned:
        mov out_r[0], eax
        mov out_r[4], ecx
        mov out_r[8], edx
        mov out_r[12], ebx
        mov out_r[20], ebp
        mov out_r[24], esi
        mov out_r[28], edi
        mov out_esp, esp
        fnsave fpu_out
        fldcw host_fcw
        mov esp, saved_esp
        popad
        ret
    enter_guest:
        mov esp, entry_sp
        jmp dword ptr [target]
    }
}

static struct cpu cc;
static DWORD fault_code;
static uint32_t fault_addr; /* data address of an access violation, else 0 */
static int fault_filter(EXCEPTION_POINTERS *e)
{
    fault_code = e->ExceptionRecord->ExceptionCode;
    fault_addr = fault_code == EXCEPTION_ACCESS_VIOLATION ? (uint32_t)e->ExceptionRecord->ExceptionInformation[1] : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}
#define TRAP_CODE 0xe0000007u /* host_trap: the original faults there too (divide error, int3, privileged) */
static int run_recomp(void)
{
    g_host_traps = 0;
    __try { call_guest(&cc, target); }
    __except (fault_filter(GetExceptionInformation())) { return 0; }
    if (g_host_traps) { fault_code = TRAP_CODE; fault_addr = 0; return 0; }
    return 1;
}

/* a case that runs longer than 3 s ends the run and names the function */
static volatile DWORD case_start;
static const char *volatile phase = "";
static DWORD start_tick(void)
{
    /* Zero means idle. Rounding an even tick up makes unsigned elapsed time wrap. */
    DWORD now = GetTickCount();
    return now ? now : MAXDWORD;
}
static volatile int native_faulted;

/* a fault in the original code ends the process: name where it happened before it does. A vectored
   handler, because after random writes of some originals (0x137850) Windows skips the unhandled filter. */
static LONG WINAPI native_fault(EXCEPTION_POINTERS *e)
{
    EXCEPTION_RECORD *x = e->ExceptionRecord;
    if (!strcmp(phase, "fault check")) { /* not an SEH unwind: the guest stack lies above the frames that would catch it */
        native_faulted = 1;
        e->ContextRecord->Eip = recover_pc;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (strcmp(phase, "original")) return EXCEPTION_CONTINUE_SEARCH;
    char s[64];
    DWORD n = (DWORD)wsprintfA(s, "native fault %08lx at %08x addr %08x\n", x->ExceptionCode, (uint32_t)(uintptr_t)x->ExceptionAddress,
                               x->ExceptionCode == EXCEPTION_ACCESS_VIOLATION ? (uint32_t)x->ExceptionInformation[1] : 0);
    /* no CRT: random writes of the code under test may have broken its state */
    WriteFile(GetStdHandle(STD_ERROR_HANDLE), s, n, &n, NULL);
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI watchdog(void *arg)
{
    (void)arg;
    for (;;) {
        Sleep(500);
        DWORD t0 = case_start;
        if (t0 && GetTickCount() - t0 > 3000 && case_start == t0) {
            printf("HANG %08x in the %s code\n", target, phase);
            fflush(stdout);
            TerminateProcess(GetCurrentProcess(), 3);
        }
    }
}

static void save(uint8_t *d, uint8_t *s, uint8_t *k)
{
    memcpy(d, (void *)(uintptr_t)LIB_LO, LIB_HI - LIB_LO); memcpy(d + LIB_HI - LIB_LO, (void *)(uintptr_t)DATA_LO, DATA_HI - DATA_LO);
    memcpy(s, scratch, SCRATCH); memcpy(k, stack_lo, STACK);
}
static void restore(uint8_t *d, uint8_t *s, uint8_t *k)
{
    memcpy((void *)(uintptr_t)LIB_LO, d, LIB_HI - LIB_LO); memcpy((void *)(uintptr_t)DATA_LO, d + LIB_HI - LIB_LO, DATA_HI - DATA_LO);
    memcpy(scratch, s, SCRATCH); memcpy(stack_lo, k, STACK);
}

static double st0_native(void)
{
    uint64_t mant; uint16_t se;
    memcpy(&mant, fpu_out + 28, 8); memcpy(&se, fpu_out + 36, 2);
    uint32_t e = se & 0x7fff;
    double v = e == 0x7fff ? ((mant << 1) ? NAN : INFINITY)
                            : (e == 0 && mant == 0) ? 0.0 : ldexp((double)mant, (int)e - 16383 - 63);
    return (se & 0x8000) ? -v : v;
}

static int load_xbe(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 0; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    uint8_t *d = malloc(size);
    fseek(f, 0, SEEK_SET);
    if (!d || fread(d, 1, size, f) != (size_t)size) { fclose(f); return 0; }
    fclose(f);
    uint32_t base, n, sh;
    memcpy(&base, d + 0x104, 4); memcpy(&n, d + 0x11c, 4); memcpy(&sh, d + 0x120, 4);
    for (uint32_t k = 0; k < n; k++) {
        uint32_t s[5];
        memcpy(s, d + sh - base + k * 56, sizeof s); /* flags, va, vsize, raw offset, raw size */
        memcpy((void *)(uintptr_t)s[1], d + s[3], s[4] < s[2] ? s[4] : s[2]);
    }
    free(d);
    return 1;
}

/* Number of pointer arguments before any scalar arguments in the matrix wrappers. */
static int matrix_args(uint32_t va)
{
    switch (va) {
    case 0x18d970: case 0x18da20: case 0x18dd90: case 0x18de40:
    case 0x18e1e0: case 0x18e230: return 0;
    case 0x18b920: case 0x18dca0: case 0x18dfd0: return 1;
    case 0x18dad0: case 0x18dbb0: case 0x18dcf0: case 0x18dd40:
    case 0x18def0: case 0x18e020: return 2;
    default: return -1;
    }
}

/* .text and .rdata read-only, as the XBE flags them (whole pages inside the sections): the per-case restore
   does not cover them, so a random write there changed the code the original ran next (0x139e00) */
static void code_writable(int w)
{
    DWORD old;
    if (!VirtualProtect((void *)0x11000, 0x250000 - 0x11000, w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ, &old) ||
        !VirtualProtect((void *)0x278000, 0x2bd000 - 0x278000, w ? PAGE_EXECUTE_READWRITE : PAGE_READONLY, &old)) {
        fprintf(stderr, "cannot protect the code (error %lu)\n", GetLastError());
        TerminateProcess(GetCurrentProcess(), 2);
    }
}

static int run(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: recomp_diff <default.xbe> [cases per function] [first index]\n"); return 2; }
    int cases = argc > 2 ? atoi(argv[2]) : 20;
    DWORD old;
    if (!VirtualProtect((void *)(uintptr_t)IMG_LO, IMG_HI - IMG_LO, PAGE_EXECUTE_READWRITE, &old)) {
        fprintf(stderr, "host image does not cover %#x-%#x (error %lu)\n", IMG_LO, IMG_HI, GetLastError());
        return 2;
    }
    g_mem = 0; /* guest address == host address */
    if (!load_xbe(argv[1])) return 2;
    memcpy(snap_img, (void *)(uintptr_t)IMG_LO, sizeof snap_img);
    /* fixed address: the random pointers must be the same in every run, or results differ between runs */
    scratch = VirtualAlloc((void *)(uintptr_t)SCRATCH_BASE, SCRATCH, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!scratch) { fprintf(stderr, "cannot map scratch at %#x (error %lu)\n", SCRATCH_BASE, GetLastError()); return 2; }
    uint32_t stack_top = (uint32_t)(uintptr_t)stack_lo + STACK - 0x100;
    save(snap_data, snap_scr, snap_stk);
    CreateThread(NULL, 0, watchdog, NULL, 0, NULL);
    AddVectoredExceptionHandler(1, native_fault);

    int nf = (int)(sizeof funcs / sizeof *funcs), bad_funcs = 0, compared = 0, skipped = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    int from = argc > 3 ? atoi(argv[3]) : 0; /* resume after a function that ended the run */
    const char *filter = getenv("DIFF_ONLY");
    uint32_t only = 0;
    if (filter) {
        char *end;
        only = strtoul(filter, &end, 16);
        int i = 0;
        while (i < nf && funcs[i] != only) i++;
        if (*end || i == nf) { fprintf(stderr, "Invalid or untestable DIFF_ONLY: %s\n", filter); return 2; }
    }
    int bounded_xyz = getenv("DIFF_BOUNDED_XYZ") != NULL;
    /* Match double's 53-bit significand. Keep FNINIT precision available as a stress test. */
    initial_fcw = getenv("DIFF_EXTENDED") ? 0x37f : 0x27f;
    native_call(); /* Resolve the exact return PC for routines which read it as data. */
    for (int fi = from; fi < nf; fi++) {
        int bad = 0, compared_before = compared, redraws = 0;
        target = funcs[fi];
        if (only && target != only) continue;
        /* Same inputs and memory as a DIFF_ONLY run, whatever ran or restarted before: earlier
           functions may have written below .data, which the per-case restore does not cover. */
        rng = 12345;
        ptr_heavy = fill_globals = 0;
        code_writable(1);
        memcpy((void *)(uintptr_t)IMG_LO, snap_img, sizeof snap_img);
        code_writable(0);
        fprintf(stderr, "%d %08x %d %d\n", fi, target, compared, skipped); /* the last line names the function if the run ends */
        fflush(stderr);
        /* Prepend fixed cases without changing the random sequence. */
        int matrix = target == 0x11fae0;
        int extreme = target == 0x17e70 && !bounded_xyz;
        int pointers = matrix_args(target);
        int clamp = target == 0x2c110 || target == 0x2c160;
        int nan_pair = target == 0x23d011 || target == 0x23d013 || target == 0x23d03b;
        operands = nan_pair || target == 0x23c8f4 ? 2 : target == 0x23be61 ? 1 : 0;
        /* These entries restore an existing frame before returning (0x15320d, the tail of 0x153200 after
           its cmp, pops the ebx that 0x153200 pushed). */
        unsigned frame = target == 0x1a49ea ? 36 : target == 0x21e500 || target == 0x15320d ? 4 : 0;
        int bounded = matrix || operands || pointers >= 0 || frame || clamp || target == 0x17e70 ||
                      target == 0x18e0c0 || target == 0x18d540 ||
                      target == 0x1a6a10 || target == 0x1c03dd || target == 0x21ae70 ||
                      target == 0x23a220 || target == 0x23da7c || target == 0x243440 || target == 0x26411c;
        for (int k = (matrix || extreme) ? -1 : 0; k < cases && !bad; k++) {
            restore(snap_data, snap_scr, snap_stk);
            uint32_t sp = stack_top - 32;
            if (k < 0) {
                memset(in_r, 0, sizeof in_r);
                if (matrix) {
                    /* (1 - 2^-60) - 1 rounds to zero at 53 bits, -2^-60 at 64 bits. */
                    WRF32((uint32_t)(uintptr_t)scratch + 4, 1.0);
                    WRF32(sp + 4, ldexp(1.0, -60));
                } else {
                    /* Two perpendicular edges of length 2^64 overflow the float cross product. */
                    memset(scratch, 0, 48);
                    WRF32((uint32_t)(uintptr_t)scratch + 4, ldexp(1.0, 64));
                    WRF32((uint32_t)(uintptr_t)scratch + 16, ldexp(1.0, 64));
                    WR32(sp + 12, 0);
                    WR32(sp + 16, 0);
                }
            } else {
                for (uint32_t *p = (uint32_t *)scratch; p < (uint32_t *)(scratch + SCRATCH); p++) *p = value();
                for (int a = 7; a >= 0; a--) WR32(sp + 4 * a, value());
                for (int r = 0; r < 8; r++) in_r[r] = value();
                if (fill_globals)
                    for (uint32_t *p = (uint32_t *)(uintptr_t)DATA_LO; p < (uint32_t *)(uintptr_t)DATA_END; p++)
                        if (!*p) *p = value();
            }
            uint32_t base = (uint32_t)(uintptr_t)scratch;
            if (matrix) {
                /* Keep the input vector and output matrix inside the restored memory. */
                WR32(sp, (uint32_t)(uintptr_t)scratch);
                WR32(sp + 8, (uint32_t)(uintptr_t)scratch + 64);
            } else if (target == 0x17e70) {
                /* Three xyz inputs, two scalar words and a 72-byte destination in ECX. */
                for (int i = 0; i < 3; i++) WR32(sp + 4 * i, base + 16 * i);
                if (bounded_xyz) {
                    for (int i = 0; i < 3; i++)
                        for (int j = 0; j < 3; j++) {
                            uint32_t addr = base + 16 * i + 4 * j;
                            WRF32(addr, (int16_t)RD16(addr) / 256.0);
                        }
                }
                in_r[1] = base + 64;
            } else if (target == 0x1a6a10) {
                /* Keep both the indexed list head and the inserted node inside the snapshot. */
                WR32(sp, RD32(sp) & 15);
                WR32(sp + 4, base + 64);
            } else if (pointers >= 0 || target == 0x18e0c0 || target == 0x18d540) {
                /* The shared matrix multiply uses aligned 16-byte rows. */
                in_r[1] = base;
                for (int i = 0; i < 48; i++) WRF32(base + 4*i, (int16_t)RD16(base + 4*i) / 256.0);
                for (int i = 0; i < 4; i++) WRF32(sp + 4*i, (int16_t)RD16(sp + 4*i) / 256.0);
                for (int i = 0; i < pointers; i++) WR32(sp + 4*i, base + 64*(i + 1));
                if (target == 0x18dd40) {
                    WR32(sp + 8, 4 * (k % 3));
                    WR32(sp + 12, 4 * ((k + 1) % 3));
                } else if (target == 0x18e0c0) {
                    WR32(sp, base);
                    WR32(sp + 4, k % 4);
                    WR32(sp + 8, (k / 4) % 4);
                    WR32(sp + 12, 4);
                } else if (target == 0x18d540) {
                    WR32(sp, base);
                    WR32(sp + 4, 2 + k % 3);
                }
            } else if (clamp) {
                in_r[1] = base; /* ECX + 0x11fe8 must survive the restore. */
            } else if (target == 0x1a49ea) {
                in_r[7] = base;
                WR32(sp + 16, k & 1);
            } else if (target == 0x21e500) {
                in_r[2] = base;
            } else if (target == 0x15320d) {
                /* Object in ECX, flag byte target in EAX, 32-byte name source as the first argument. */
                in_r[1] = base;
                in_r[0] = base + 256;
                WR32(sp, base + 512);
            } else if (target == 0x1c03dd) {
                in_r[1] = base;
                WR32(0x2f1fa8, 1 + RD32(base + 32) % 1000000); /* initialized timer frequency */
            } else if (target == 0x21ae70) {
                /* One range of two points, separate coordinate arrays and nonzero scale divisors. */
                WR32(sp, base);
                WR32(sp + 4, 1 + RD16(base));
                WR32(sp + 8, 1 + RD16(base + 2));
                WR32(sp + 12, k & 1);
                WR16(base + 0x36, 1);
                for (int i = 0; i < 4; i++) WR32(base + 0x3c + 4*i, base + 80 + 4*i);
                WR16(base + 80, 0);
                WR16(base + 84, 1);
                WR16(base + 90, RD16(base + 88) + (k & 1));
            } else if (target == 0x23a220) {
                in_r[0] = 16 * (1 + k % 768); /* probe up to three pages inside the test stack */
            } else if (target == 0x23da7c) {
                WR32(sp, k & 63); /* exercise every combination of exception requests */
            } else if (target == 0x243440) {
                /* Unsigned 64-bit division requires a nonzero divisor. */
                if (!RD64(sp + 8)) WR64(sp + 8, 1);
            } else if (target == 0x26411c) {
                /* Aligned source and destination for 32-bit texture rows, 8 to 64 texels per axis. */
                WR32(sp, base);
                WR32(sp + 4, base + SCRATCH/2);
                WR32(sp + 8, 8u << (k & 3));
                WR32(sp + 12, 8u << ((k >> 2) & 3));
            } else if (target == 0x23be61) {
                operand0 = (int32_t)RD32(base) / (k & 1 ? 1.0 : 256.0);
            } else if (target == 0x23c8f4) {
                operand0 = 1.0 + RD16(base);
                operand1 = ldexp((double)(int32_t)RD32(base + 4), k % 100);
            } else if (nan_pair) {
                /* CRT helpers use the caller's frame and consume two live x87 registers.
                   Exercise both quiet NaNs with payloads and ordinary finite values. */
                in_r[5] = base + 256;
                uint64_t bits = 0x7ff8000000000000ull | (RD64(base) & 0x0007ffffffffffffull);
                memcpy(&operand0, &bits, sizeof bits);
                operand1 = (double)(int32_t)RD32(base + 4);
                if (k % 3 == 1) operand1 = -operand0;
                if (k % 3 == 2) operand0 = (double)(int32_t)RD32(base);
            }
            in_r[4] = sp; /* esp: points at the arguments; the call pushes the return address */
            static uint8_t dd0[sizeof snap_data], s0[SCRATCH], k0[STACK]; /* this case's start state */
            save(dd0, s0, k0);

            memset(&cc, 0, sizeof cc);
            cc.eax = in_r[0]; cc.ecx = in_r[1]; cc.edx = in_r[2]; cc.ebx = in_r[3];
            entry_sp = cc.esp = sp - 4 - frame;
            WR32(sp - 4, return_pc);
            cc.ebp = in_r[5]; cc.esi = in_r[6]; cc.edi = in_r[7];
            cc.fcw = initial_fcw;
            if (operands == 2) fpush(&cc, operand1);
            if (operands) fpush(&cc, operand0);
            phase = "recompiled";
            case_start = start_tick();
            int rec_ok = run_recomp();
            case_start = 0;
            if (!rec_ok) {
                if (bounded) { printf("MISMATCH %08x case %d: recompiled code faulted\n", target, k); bad = 1; }
                else {
                    skipped++;
                    /* does the original return where the recompiled code faulted? */
                    restore(dd0, s0, k0);
                    phase = "fault check";
                    case_start = start_tick();
                    native_faulted = 0;
                    native_call();
                    case_start = 0;
                    phase = "";
                    /* a guard page (a host thread's stack) loses its guard on the first touch, so the original passes */
                    if (!native_faulted && fault_code != STATUS_GUARD_PAGE_VIOLATION) {
                        printf("MISMATCH %08x case %d: recompiled code faulted (code %08lx addr %08x), the original returned\n",
                               target, k, fault_code, fault_addr);
                        bad = 1;
                        continue;
                    }
                    /* draw new random inputs for this case; while none got through, a second round pointer-heavy
                       and a third one with random globals as well */
                    if (k >= 0 && ++redraws < MAX_REDRAWS * cases * (compared == compared_before ? 3 : 1)) k--;
                    ptr_heavy = redraws >= MAX_REDRAWS * cases;
                    fill_globals = redraws >= 2 * MAX_REDRAWS * cases;
                }
                continue;
            }
            save(rec_data, rec_scr, rec_stk);            restore(dd0, s0, k0);
            phase = "original";
            case_start = start_tick();
            native_call(); /* a fault here ends the process: the recompiled code did not fault */
            case_start = 0;
            compared++;
            char why[160] = "";
            if (out_r[0] != cc.eax && !((out_r[0] ^ cc.eax) & ~0x3fu)) sprintf(why, "eax bits 0-5 only (x87 exception flags if eax holds fnstsw): %08x vs %08x", out_r[0], cc.eax);
            else if (out_r[0] != cc.eax) sprintf(why, "eax %08x vs %08x", out_r[0], cc.eax);
            else if (out_esp != cc.esp) sprintf(why, "esp delta %d vs %d", (int)(out_esp - sp), (int)(cc.esp - sp));
            else if (out_r[3] != cc.ebx || out_r[5] != cc.ebp || out_r[6] != cc.esi || out_r[7] != cc.edi) sprintf(why, "callee-saved register");
            else if (memcmp(rec_data, (void *)(uintptr_t)LIB_LO, LIB_HI - LIB_LO)) {
                int o = 0; while (rec_data[o] == ((uint8_t *)(uintptr_t)LIB_LO)[o]) o++;
                sprintf(why, "library section data differs at %08x", LIB_LO + o);
            }
            else if (memcmp(rec_data + LIB_HI - LIB_LO, (void *)(uintptr_t)DATA_LO, DATA_HI - DATA_LO)) sprintf(why, ".data differs");
            else if (memcmp(rec_scr, scratch, SCRATCH)) {
                int o = 0; while (rec_scr[o] == scratch[o]) o++;
                uint32_t wn, wr, a = o & ~3; /* the aligned word too: a float result shows its value */
                memcpy(&wn, scratch + a, 4); memcpy(&wr, rec_scr + a, 4);
                sprintf(why, "scratch differs at +%x (%02x vs %02x, word %08x vs %08x)", o, scratch[o], rec_scr[o], wn, wr);
            } else {
                uint16_t sw; memcpy(&sw, fpu_out + 4, 2);
                unsigned ntop = (sw >> 11) & 7;
                if (ntop != cc.top) sprintf(why, "x87 top %u vs %u", ntop, cc.top);
                else if (ntop == 7) {
                    double a = st0_native(), b = cc.st[7];
                    if (!(a == b || (a != a && b != b) || (isfinite(a) && fabs(a - b) <= 1e-6 * fabs(a))))
                        sprintf(why, "st0 %g vs %g", a, b);
                }
            }
            if (*why) {
                printf("MISMATCH %08x case %d: %s\n", target, k, why);
                bad = 1;
                if (only) { /* DIFF_ONLY: show the inputs */
                    if (target == 0x17e70) {
                        for (int i = 0; i < 3; i++)
                            printf("  xyz %08x %08x %08x\n", RD32(base + 16*i), RD32(base + 16*i + 4), RD32(base + 16*i + 8));
                        uint32_t output;
                        memcpy(&output, rec_scr + 64, sizeof output);
                        printf("  output %08x vs %08x\n", RD32(base + 64), output);
                    }
                    printf("  in  eax %08x ecx %08x edx %08x ebx %08x ebp %08x esi %08x edi %08x\n  args", in_r[0], in_r[1], in_r[2], in_r[3], in_r[5], in_r[6], in_r[7]);
                    /* The native code may reuse its argument slots. */
                    const uint8_t *args = k0 + (sp - (uint32_t)(uintptr_t)stack_lo);
                    for (int a = 0; a < 8; a++) {
                        uint32_t v; float f;
                        memcpy(&v, args + 4 * a, 4); memcpy(&f, &v, 4);
                        printf(" %08x(%g)", v, f);
                    }
                    printf("\n");
                }
            }
        }
        bad_funcs += bad;
        /* every case faulted in the recompiled code: name the last fault so coverage gaps can be grouped */
        if (!bad && compared == compared_before)
            printf("UNCOMPARED %08x code %08lx addr %08x\n", target, fault_code, fault_addr);
    }
    printf("%d functions, %d cases compared, %d skipped (recompiled code faulted), %d functions mismatched\n", nf, compared, skipped, bad_funcs);
    return bad_funcs != 0;
}

/* called by the host executable; never returns there, because loading the XBE overwrites the host's code */
__declspec(dllexport) void diff_main(void)
{
    int argc, rc;
    wchar_t **wargv = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = calloc(argc + 1, sizeof *argv);
    for (int k = 0; k < argc; k++) {
        int n = WideCharToMultiByte(CP_ACP, 0, wargv[k], -1, NULL, 0, NULL, NULL);
        argv[k] = malloc(n);
        WideCharToMultiByte(CP_ACP, 0, wargv[k], -1, argv[k], n, NULL, NULL);
    }
    uint8_t guest_stack[STACK]; /* on the thread stack: SEH refuses to unwind from a foreign stack */
    memset(guest_stack, 0, sizeof guest_stack); /* functions read past their 8 random arguments: no leftover host data */
    stack_lo = guest_stack;
    rc = run(argc, argv);
    fflush(stdout); fflush(stderr);
    TerminateProcess(GetCurrentProcess(), rc); /* ExitProcess would read the overwritten host headers */
}
