/* Milestone-2 smoke test: links every recompiled function with the runtime, maps the XBE
   sections into guest memory and calls hash_djb2 (0x229010) through the dispatch table. */
#include <stdio.h>
#include <stdlib.h>
#include "guest.h"

double sound_step(struct cpu *c, uint32_t hz);

static int test_f80(void)
{
    const uint64_t cases[] = {0, 0x8000000000000000ull, 1, 0x3ff0000000000000ull,
        0x7ff0000000000000ull, 0xfff0000000000000ull, 0x7ff8123456789abcull, 0xffffffffffffffffull};
    for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
        WR64(0x3f00000, cases[i]);
        wr_f80(0x3f00010, RDF64(0x3f00000));
        WRF64(0x3f00020, rd_f80(0x3f00010));
        if (RD64(0x3f00020) != cases[i]) {
            printf("x87 round trip mismatch at case %u\n", i);
            return 1;
        }
    }
    puts("x87 round trips: ok");
    return 0;
}

/* Compare against the disc's translated XAudioCalculatePitch, before hardware clamping. */
static int test_pitch(void)
{
    struct cpu c = {0};
    for (unsigned hz = 1000; hz <= 96000; hz++) {
        c.esp = 0x3ff0000;
        WR32(c.esp, 0);
        WR32(c.esp + 4, hz);
        call_guest(&c, 0x266177);
        int pitch = (int32_t)c.eax;
        double step = sound_step(&c, hz);
        if (fabs(4096.0 * log2(step) - pitch) > 1e-8) {
            printf("pitch mismatch at %u Hz: guest %d, mixer step %.12g\n", hz, pitch, step);
            return 1;
        }
    }
    puts("voice pitch: 1000-96000 Hz match");
    return 0;
}

static int load_xbe(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) { perror(path); return 0; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    uint8_t *d = malloc(size);
    fseek(f, 0, SEEK_SET);
    if (fread(d, 1, size, f) != (size_t)size) { fclose(f); return 0; }
    fclose(f);
    uint32_t base, n, sh;
    memcpy(&base, d + 0x104, 4); memcpy(&n, d + 0x11c, 4); memcpy(&sh, d + 0x120, 4);
    memcpy(g_mem + base, d, 0x1000); /* image header */
    for (uint32_t k = 0; k < n; k++) {
        uint32_t s[5];
        memcpy(s, d + sh - base + k * 56, sizeof s); /* flags, va, vsize, raw offset, raw size */
        memcpy(g_mem + s[1], d + s[3], s[4] < s[2] ? s[4] : s[2]);
    }
    free(d);
    return 1;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: recomp_link <default.xbe>\n"); return 2; }
    g_mem = calloc(1, 64u << 20);
    if (!g_mem || !load_xbe(argv[1])) return 2;
    printf("%u recompiled functions linked\n", g_nfuncs);

    const char *s = "locomotiontree.RunFwd";
    uint32_t want = 5381;
    for (const char *p = s; *p; p++) want = want * 33 + (uint8_t)*p;
    strcpy((char *)g_mem + 0x3f00000, s);
    struct cpu c = {0};
    c.esp = 0x3ff0000;
    c.esp -= 4; WR32(c.esp, (uint32_t)strlen(s));
    c.esp -= 4; WR32(c.esp, 0x3f00000);
    c.esp -= 4; WR32(c.esp, 0);
    call_guest(&c, 0x229010);
    printf("hash_djb2 via call_guest: %08x, expected %08x: %s\n", c.eax, want, c.eax == want ? "ok" : "MISMATCH");
    return c.eax != want || test_f80() || test_pitch();
}
