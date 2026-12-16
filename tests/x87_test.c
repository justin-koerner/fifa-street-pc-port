/* Exercise the translated x87 status helpers without an XBE or game assets. */
#include <assert.h>
#include <stdio.h>
#include <xmmintrin.h>
#include "guest.h"

const struct guest_func g_funcs[] = {{0}};
const unsigned g_nfuncs = 0;

/* Compare the complete result, including the sign and payload, with native x87. */
static void check_nan_pairs(void)
{
    const uint64_t values[] = {0xfff8000000000000ull, 0x7ff8000000000000ull,
                                0x7ff8000000000001ull, 0xfff8abcdef000000ull};
    struct cpu c = {0};
    c.fcw = 0x27f;
    for (unsigned i = 0; i < 4; i++) {
        for (unsigned j = 0; j < 4; j++) {
            double a, b, expected, actual;
            memcpy(&a, &values[i], sizeof a);
            memcpy(&b, &values[j], sizeof b);
#define CHECK_PAIR(fn, op) \
            __asm { fld a } \
            __asm { op b } \
            __asm { fstp expected } \
            actual = fn(&c, a, b); \
            assert(memcmp(&actual, &expected, sizeof actual) == 0)
            CHECK_PAIR(x87_add, fadd);
            CHECK_PAIR(x87_sub, fsub);
            CHECK_PAIR(x87_mul, fmul);
            CHECK_PAIR(x87_div, fdiv);
#undef CHECK_PAIR
            assert(!c.fsw);
        }
    }
}

int main(void)
{
    uint8_t memory[32] = {0};
    struct cpu c = {0};
    g_mem = memory;
    c.fcw = 0x27f;
    check_nan_pairs();
    unsigned saved = _mm_getcsr();
    _mm_setcsr(0x9fff); /* Dirty host flags and flush-to-zero must not affect the guest. */
    assert(x87_add(&c, 1, 2) == 3 && !c.fsw);
    assert(x87_div(&c, 1, 3) > 0 && c.fsw == FP_INEXACT);
    assert(_mm_getcsr() == 0x9fff);
    _mm_setcsr(saved);
    WR32(0, 1);
    assert(fld32(&c, 0) > 0 && c.fsw == (FP_INEXACT | FP_DENORMAL));
    fcom(&c, 1, 2, 0);
    assert(c.fsw == (0x100 | FP_INEXACT | FP_DENORMAL));
    c.fsw = 0;
    WR64(0, 1);
    assert(fld64(&c, 0) > 0 && c.fsw == FP_DENORMAL);
    c.fsw = 0;
    fst32(&c, 0, ldexp(1.0, -149));
    assert(RD32(0) == 1 && !c.fsw);
    fst32(&c, 0, ldexp(1.0, -150));
    assert(!RD32(0) && c.fsw == (FP_UNDERFLOW | FP_INEXACT));
    c.fsw = 0;
    fst32(&c, 0, ldexp(1.0, 128));
    assert(c.fsw == (FP_OVERFLOW | FP_INEXACT));
    c.fsw = 0;
    assert(isinf(x87_div(&c, 1, 0)) && c.fsw == FP_DIVZERO);
    assert(isnan(x87_sqrt(&c, -1)) && c.fsw == (FP_DIVZERO | FP_INVALID));
    c.fsw = 0;
    assert(fist(&c, INFINITY, 32) == INT32_MIN && c.fsw == FP_INVALID);
    c.fsw = 0;
    assert(x87_round(&c, 1.5) == 2 && c.fsw == FP_INEXACT);
    c.fsw = 0;
    assert(x87_rem(&c, 17, 3) == 2 && c.fsw == 0x300); /* quotient 5 sets C0 and C1 */
    c.fsw = 0;
    WR64(0, 0x8000000000000000ull);
    WR16(8, 16383 + 1024); /* finite extended value just beyond binary64 */
    x87_narrow(&c, 0, 16);
    assert(isinf(RDF64(16)) && c.fsw == (0x200 | FP_OVERFLOW | FP_INEXACT));
    c.fsw = 0;
    WR16(8, 16383 - 1075);
    x87_narrow(&c, 0, 16);
    assert(RD64(16) == 0 && c.fsw == (FP_UNDERFLOW | FP_INEXACT));
    puts("x87: exception bits, rounding, remainder and host isolation ok");
    return 0;
}
