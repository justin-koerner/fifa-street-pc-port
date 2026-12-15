/* Host program: maps default.xbe into guest memory like the Xbox loader, fills the kernel thunk
   table and runs the recompiled entry point (docs/runtime.md). The build embeds the user's
   default.xbe as resource 1 (RCDATA), so the exe needs neither the disc image nor the XBE.
   Usage: fifastreet [disc files dir, default: the exe's folder] [data dir for save\ and cache\, default: the exe's folder] */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#pragma comment(lib, "dbghelp.lib")

static uint32_t u32(const uint8_t *d, uint32_t off) { uint32_t v; memcpy(&v, d + off, 4); return v; }

/* names the recompiled functions on a host stack (f_XXXXXXXX = guest address), from the pdb */
static void print_stack(HANDLE thread, const CONTEXT *start)
{
    HANDLE proc = GetCurrentProcess();
    static int init;
    if (!init++) SymInitialize(proc, NULL, TRUE);
    STACKFRAME64 f = {0};
    CONTEXT ctx = *start;
    f.AddrPC.Offset = ctx.Eip; f.AddrFrame.Offset = ctx.Ebp; f.AddrStack.Offset = ctx.Esp;
    f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
    for (int k = 0; k < 24 && StackWalk64(IMAGE_FILE_MACHINE_I386, proc, thread, &f, &ctx, NULL,
                                           SymFunctionTableAccess64, SymGetModuleBase64, NULL); k++) {
        char buf[sizeof(SYMBOL_INFO) + 256];
        SYMBOL_INFO *s = (SYMBOL_INFO *)buf;
        s->SizeOfStruct = sizeof *s; s->MaxNameLen = 255;
        DWORD64 off = 0;
        if (SymFromAddr(proc, f.AddrPC.Offset, &off, s)) fprintf(stderr, "  %s+%llx (%08llx)\n", s->Name, off, f.AddrPC.Offset);
        else fprintf(stderr, "  %08llx\n", f.AddrPC.Offset);
    }
    fflush(stderr);
}

/* a crash prints its stack */
static LONG WINAPI on_crash(EXCEPTION_POINTERS *e)
{
    uintptr_t access = e->ExceptionRecord->NumberParameters > 1 ? e->ExceptionRecord->ExceptionInformation[1] : 0;
    fprintf(stderr, "host exception %08lx at %p, access address %p (guest %08x)\n", e->ExceptionRecord->ExceptionCode,
            e->ExceptionRecord->ExceptionAddress, (void *)access, (uint32_t)(access - (uintptr_t)g_mem));
    extern __declspec(thread) uint32_t g_last_indirect;
    fprintf(stderr, "last indirect call on this thread: %08x\n", g_last_indirect);
    print_stack(GetCurrentThread(), e->ContextRecord);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* FS_STACKS=n: after n seconds print every other thread's stack, 8 times 250 ms apart (where the game waits) */
static DWORD WINAPI stacks_later(void *seconds)
{
    Sleep((DWORD)(uintptr_t)seconds * 1000);
    for (int round = 0; round < 8; round++, Sleep(250)) {
    fprintf(stderr, "--- stacks, sample %d\n", round);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    THREADENTRY32 te = {sizeof te};
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
        HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!t) continue;
        CONTEXT ctx = {0};
        ctx.ContextFlags = CONTEXT_FULL;
        if (SuspendThread(t) != (DWORD)-1) {
            fprintf(stderr, "thread %lu:\n", te.th32ThreadID);
            if (GetThreadContext(t, &ctx)) print_stack(t, &ctx);
            ResumeThread(t);
        }
        CloseHandle(t);
    }
    CloseHandle(snap);
    }
    return 0;
}

/* FS_PROFILE=n: after n seconds sample every other thread 600 times, 5 ms apart, and print the busiest
   host functions (top of stack with its source line, and its caller) and guest functions (first f_ on the stack, so host helpers
   count for the guest code that called them); samples of threads that wait are only counted */
struct prof { char name[64]; unsigned n; };
static void prof_add(struct prof *t, unsigned *nt, const char *name)
{
    for (unsigned i = 0; i < *nt; i++) if (!strcmp(t[i].name, name)) { t[i].n++; return; }
    if (*nt < 4096) { strncpy(t[*nt].name, name, 63); t[(*nt)++].n = 1; }
}
static int prof_cmp(const void *a, const void *b) { return (int)((const struct prof *)b)->n - (int)((const struct prof *)a)->n; }
static DWORD WINAPI profile_later(void *seconds)
{
    static struct prof leaf[4096], guest[4096];
    unsigned nl = 0, ng = 0, total = 0, waiting = 0;
    Sleep((DWORD)(uintptr_t)seconds * 1000);
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SymGetOptions() | SYMOPT_LOAD_LINES);
    SymInitialize(proc, NULL, TRUE);
    for (int round = 0; round < 600; round++, Sleep(5)) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        THREADENTRY32 te = {sizeof te};
        for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
            if (te.th32OwnerProcessID != GetCurrentProcessId() || te.th32ThreadID == GetCurrentThreadId()) continue;
            HANDLE t = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!t) continue;
            CONTEXT ctx = {0};
            ctx.ContextFlags = CONTEXT_FULL;
            if (SuspendThread(t) != (DWORD)-1) {
                if (GetThreadContext(t, &ctx)) {
                    STACKFRAME64 f = {0};
                    f.AddrPC.Offset = ctx.Eip; f.AddrFrame.Offset = ctx.Ebp; f.AddrStack.Offset = ctx.Esp;
                    f.AddrPC.Mode = f.AddrFrame.Mode = f.AddrStack.Mode = AddrModeFlat;
                    char buf[sizeof(SYMBOL_INFO) + 64], first[64] = "?", g[64] = "", pair[64] = "";
                    SYMBOL_INFO *sy = (SYMBOL_INFO *)buf;
                    for (int k = 0; k < 32 && !g[0] && StackWalk64(IMAGE_FILE_MACHINE_I386, proc, t, &f, &ctx, NULL,
                                                                    SymFunctionTableAccess64, SymGetModuleBase64, NULL); k++) {
                        sy->SizeOfStruct = sizeof *sy; sy->MaxNameLen = 63;
                        DWORD64 off;
                        if (!SymFromAddr(proc, f.AddrPC.Offset, &off, sy)) continue;
                        if (!k) {
                            IMAGEHLP_LINE64 ln = {sizeof ln};
                            DWORD disp;
                            if (SymGetLineFromAddr64(proc, f.AddrPC.Offset, &disp, &ln)) snprintf(first, sizeof first, "%.40s:%lu", sy->Name, ln.LineNumber);
                            else snprintf(first, sizeof first, "%s", sy->Name);
                        }
                        if (k == 1) snprintf(pair, sizeof pair, "%.30s < %.30s", first, sy->Name);
                        if (!strncmp(sy->Name, "f_", 2)) snprintf(g, sizeof g, "%s", sy->Name);
                    }
                    if (strstr(first, "Wait") || strstr(first, "GetMessage") || strstr(first, "DelayExecution")) waiting++;
                    else { prof_add(leaf, &nl, pair[0] ? pair : first); prof_add(guest, &ng, g[0] ? g : "(no guest frame)"); total++; }
                }
                ResumeThread(t);
            }
            CloseHandle(t);
        }
        CloseHandle(snap);
    }
    qsort(leaf, nl, sizeof *leaf, prof_cmp);
    qsort(guest, ng, sizeof *guest, prof_cmp);
    fprintf(stderr, "--- profile, %u running samples (%u waiting): top of stack < caller\n", total, waiting);
    for (unsigned i = 0; i < nl && i < 40; i++) fprintf(stderr, "%6.2f%% %s\n", 100.0 * leaf[i].n / total, leaf[i].name);
    fprintf(stderr, "--- guest function\n");
    for (unsigned i = 0; i < ng && i < 40; i++) fprintf(stderr, "%6.2f%% %s\n", 100.0 * guest[i].n / total, guest[i].name);
    fflush(stderr);
    return 0;
}

int main(int argc, char **argv)
{
    SetUnhandledExceptionFilter(on_crash);
    setvbuf(stdout, NULL, _IONBF, 0);
    HRSRC res = FindResourceA(NULL, MAKEINTRESOURCEA(1), (LPCSTR)RT_RCDATA);
    HGLOBAL hres = res ? LoadResource(NULL, res) : NULL;
    const uint8_t *d = hres ? LockResource(hres) : NULL;
    if (!d || SizeofResource(NULL, res) < 0x180 || memcmp(d, "XBEH", 4)) { fprintf(stderr, "no game image in the exe; build it with scripts\\setup.cmd\n"); return 2; }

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

    char here[MAX_PATH], disc[MAX_PATH], data[MAX_PATH];
    DWORD n0 = GetModuleFileNameA(NULL, here, MAX_PATH);
    if (!n0 || n0 >= MAX_PATH) { fprintf(stderr, "cannot find the exe's folder\n"); return 2; }
    *strrchr(here, '\\') = 0;
    snprintf(disc, sizeof disc, "%s", argc > 1 ? argv[1] : here);
    snprintf(data, sizeof data, "%s", argc > 2 ? argv[2] : here); /* gets save\ and cache\ */
    /* fifastreet.ini next to the exe takes the place of the console's system settings; written with the
       defaults on the first start. Language auto = the Windows display language if the disc has it */
    char ini[MAX_PATH], lang[16];
    snprintf(ini, sizeof ini, "%s\\fifastreet.ini", here);
    if (GetFileAttributesA(ini) == INVALID_FILE_ATTRIBUTES) {
        WritePrivateProfileStringA("Display", "Widescreen", "0", ini);
        WritePrivateProfileStringA("Game", "Language", "auto", ini);
    }
    g_widescreen = GetPrivateProfileIntA("Display", "Widescreen", 0, ini) != 0;
    GetPrivateProfileStringA("Game", "Language", "auto", lang, sizeof lang, ini);
    LANGID ui = PRIMARYLANGID(GetUserDefaultUILanguage());
    g_language = !_stricmp(lang, "german") ? 3 : !_stricmp(lang, "french") ? 4 : !_stricmp(lang, "english") ? 1
               : ui == LANG_GERMAN ? 3 : ui == LANG_FRENCH ? 4 : 1;
    kernel_init(disc, data);
    int n = 0;
    for (uint32_t a = thunk; RD32(a); a += 4, n++) WR32(a, kernel_thunk_value(RD32(a) & 0x7fffffffu));
    printf("%u functions, %d kernel imports, entry %08x\n", g_nfuncs, n, entry);
    fflush(stdout);
    /* FS_DEBUG_TEXT: the game's debug_printf (0x228a10) prints when [0x3012d8] is set, through the hook
       at [0x2daf50]; the hook becomes the kernel's DbgPrint */
    if (getenv("FS_DEBUG_TEXT")) { g_mem[0x3012d8] = 1; WR32(0x2daf50, kernel_thunk_value(8)); }
    if (getenv("FS_PROFILE")) CloseHandle(CreateThread(NULL, 0, profile_later, (void *)(uintptr_t)atoi(getenv("FS_PROFILE")), 0, NULL));
    if (getenv("FS_STACKS")) CloseHandle(CreateThread(NULL, 0, stacks_later, (void *)(uintptr_t)atoi(getenv("FS_STACKS")), 0, NULL));
    kernel_boot(entry, stack);
    printf("entry point returned\n");
    return 0;
}
