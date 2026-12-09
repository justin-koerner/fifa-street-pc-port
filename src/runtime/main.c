/* Host program: maps default.xbe into guest memory like the Xbox loader, fills the kernel thunk
   table and runs the recompiled entry point (docs/runtime.md).
   Usage: fifastreet <default.xbe> <extracted disc dir> [data dir] */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
#include <dbghelp.h>
#pragma comment(lib, "dbghelp.lib")

static uint32_t u32(const uint8_t *d, uint32_t off) { uint32_t v; memcpy(&v, d + off, 4); return v; }

/* a crash names the recompiled functions on the host stack (f_XXXXXXXX = guest address), from the pdb */
static LONG WINAPI on_crash(EXCEPTION_POINTERS *e)
{
    uintptr_t access = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    fprintf(stderr, "host exception %08lx at %p, access address %p (guest %08x)\n", e->ExceptionRecord->ExceptionCode,
            e->ExceptionRecord->ExceptionAddress, (void *)access, (uint32_t)(access - (uintptr_t)g_mem));
    HANDLE proc = GetCurrentProcess();
    SymInitialize(proc, NULL, TRUE);
    STACKFRAME64 f = {0};
    CONTEXT ctx = *e->ContextRecord;
    f.AddrPC.Offset = ctx.Eip; f.AddrFrame.Offset = ctx.Ebp; f.AddrStack.Offset = ctx.Esp;
    f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
    for (int k = 0; k < 24 && StackWalk64(IMAGE_FILE_MACHINE_I386, proc, GetCurrentThread(), &f, &ctx, NULL,
                                           SymFunctionTableAccess64, SymGetModuleBase64, NULL); k++) {
        char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO *s = (SYMBOL_INFO *)buf;
        s->SizeOfStruct = sizeof *s; s->MaxNameLen = 255;
        DWORD64 off = 0;
        if (SymFromAddr(proc, f.AddrPC.Offset, &off, s)) fprintf(stderr, "  %s+%llx\n", s->Name, off);
        else fprintf(stderr, "  %08llx\n", f.AddrPC.Offset);
    }
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: fifastreet <default.xbe> <extracted disc dir> [data dir]\n"); return 2; }
    SetUnhandledExceptionFilter(on_crash);
    setvbuf(stdout, NULL, _IONBF, 0);
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    uint8_t *d = malloc(size);
    fseek(f, 0, SEEK_SET);
    if (!d || fread(d, 1, size, f) != (size_t)size) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    fclose(f);
    if (memcmp(d, "XBEH", 4)) { fprintf(stderr, "%s is not an XBE\n", argv[1]); return 2; }

    g_mem = VirtualAlloc(NULL, GUEST_MEM_SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_mem) { fprintf(stderr, "cannot allocate guest memory\n"); return 2; }
    uint32_t base = u32(d, 0x104), headers = u32(d, 0x108), nsec = u32(d, 0x11c), sh = u32(d, 0x120);
    memcpy(g_mem + base, d, headers);
    for (uint32_t k = 0; k < nsec; k++) {
        const uint8_t *s = d + sh - base + k * 56; /* flags, va, vsize, raw offset, raw size */
        uint32_t va = u32(s, 4), vsize = u32(s, 8), raw = u32(s, 12), rsize = u32(s, 16);
        memcpy(g_mem + va, d + raw, rsize < vsize ? rsize : vsize);
    }
    /* retail XOR keys for entry point and kernel thunk address */
    uint32_t entry = u32(d, 0x128) ^ 0xA8FC57ABu, thunk = u32(d, 0x158) ^ 0x5B6D40B6u, stack = u32(d, 0x130);
    free(d);

    char data[MAX_PATH];
    snprintf(data, sizeof data, "%s", argc > 3 ? argv[3] : "xbox-data");
    kernel_init(argv[2], data);
    int n = 0;
    for (uint32_t a = thunk; RD32(a); a += 4, n++) WR32(a, kernel_thunk_value(RD32(a) & 0x7fffffffu));
    printf("%u functions, %d kernel imports, entry %08x\n", g_nfuncs, n, entry);
    fflush(stdout);
    kernel_boot(entry, stack);
    printf("entry point returned\n");
    return 0;
}
