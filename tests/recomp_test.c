/* Differential test for tools/recomp.py (docs/recompiler.md, milestone 1).
   Runs the original machine code of hash_djb2 (0x229010) from the user's XBE and the
   recompiled C side by side. Build as 32-bit: the original code is executed directly. */
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include "guest.h"

void f_00229010(struct cpu *c);
uint8_t *g_mem;

/* This test runs one guest thread, so a lock handoff would be a bug. */
volatile long g_gil_waiting;
void kernel_preempt(void) { abort(); }

typedef uint32_t (__cdecl *djb2_fn)(const char *s, int len);

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: recomp_test <default.xbe>\n"); return 2; }
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    uint8_t code[84]; /* function size from symbols/functions.tsv; .text file offset = VA - 0x10000 */
    if (fseek(f, 0x229010 - 0x10000, SEEK_SET) || fread(code, 1, sizeof code, f) != sizeof code) { fprintf(stderr, "read failed\n"); return 2; }
    fclose(f);
    void *exec = VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    memcpy(exec, code, sizeof code);
    djb2_fn original = (djb2_fn)exec;

    g_mem = calloc(1, 1 << 20);
    const char *tests[] = { "", "a", "Idle", "locomotiontree.RunFwd", "cBeatStart", "\x80\xff\xe9t\xe9", "The quick brown fox" };
    int lens[] = { 0, 1, 3, 100 };
    int fails = 0, runs = 0;
    for (int t = 0; t < (int)(sizeof tests / sizeof *tests); t++)
        for (int l = 0; l < 4; l++) {
            uint32_t want = original(tests[t], lens[l]);
            strcpy((char *)g_mem + 0x1000, tests[t]);
            struct cpu c = {0};
            c.esp = 0x80000;
            c.esp -= 4; WR32(c.esp, (uint32_t)lens[l]);
            c.esp -= 4; WR32(c.esp, 0x1000);
            c.esp -= 4; WR32(c.esp, 0xdeadbeef); /* return address */
            f_00229010(&c);
            int ok = c.eax == want && c.esp == 0x80000 - 8;
            fails += !ok; runs++;
            if (!ok) printf("FAIL \"%s\" len %d: original %08x recompiled %08x (esp %x)\n", tests[t], lens[l], want, c.eax, c.esp);
        }
    printf("%d/%d match\n", runs - fails, runs);
    return fails != 0;
}
