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
    extern __declspec(thread) uint32_t g_last_indirect;
    fprintf(stderr, "last indirect call on this thread: %08x\n", g_last_indirect);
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
        if (SymFromAddr(proc, f.AddrPC.Offset, &off, s)) fprintf(stderr, "  %s+%llx (%08llx)\n", s->Name, off, f.AddrPC.Offset);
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

    /* the Xbox also maps physical memory at 0x80000000 (contiguous memory, D3D resource locks return
       0x80000000 | physical): a second view of the same memory 2 GiB higher makes g_mem + a wrap onto it
       (needs /LARGEADDRESSAWARE) */
    HANDLE sec = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, GUEST_MEM_SIZE, NULL);
    /* the hardware registers at guest 0xFD000000-0xFFFFFFFF wrap to h - 0x03000000: keep that range
       inaccessible so a stray register access faults instead of hitting host memory */
    for (uintptr_t h = 0x10000000; sec && !g_mem && h < 0x70000000; h += 0x01000000) {
        void *guard = VirtualAlloc((void *)(h - 0x03000000u), 0x03000000u, MEM_RESERVE, PAGE_NOACCESS);
        uint8_t *lo = guard ? MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, GUEST_MEM_SIZE, (void *)h) : NULL;
        if (lo && MapViewOfFileEx(sec, FILE_MAP_ALL_ACCESS, 0, 0, GUEST_MEM_SIZE, (void *)(h + 0x80000000u))) { g_mem = lo; break; }
        if (lo) UnmapViewOfFile(lo);
        if (guard) VirtualFree(guard, 0, MEM_RELEASE);
    }
    if (!g_mem) { fprintf(stderr, "cannot map guest memory\n"); return 2; }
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
