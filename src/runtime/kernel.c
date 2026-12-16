/* Xbox kernel (xboxkrnl.exe) shim: the 123 kernel imports of default.xbe, implemented on the host.
   Calling convention: the recompiled `call [thunk]` pushed a return address and calls kernel_call;
   arguments are at esp+4, the result goes to eax (edx:eax for 64-bit), stdcall pops the arguments.
   Guest threads run on host threads under one global lock (the Xbox has one CPU), released while
   a thread blocks in the kernel. Unimplemented imports stop the program with their name. */
#include "kernel.h"
#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <setjmp.h>
#include <windows.h>

#define ARG(n) RD32(c->esp + 4 + 4 * (n))
#undef STATUS_TIMEOUT
#undef STATUS_NO_MEMORY
#undef STATUS_INVALID_HANDLE
#undef STATUS_INVALID_PARAMETER
#define STATUS_SUCCESS 0
#define STATUS_TIMEOUT 0x102u
#define STATUS_END_OF_FILE 0xc0000011u
#define STATUS_NO_MEMORY 0xc0000017u
#define STATUS_INVALID_HANDLE 0xc0000008u
#define STATUS_INVALID_PARAMETER 0xc000000du
#define STATUS_OBJECT_NAME_NOT_FOUND 0xc0000034u
#define STATUS_OBJECT_NAME_COLLISION 0xc0000035u
#define STATUS_OBJECT_PATH_NOT_FOUND 0xc000003au
#define STATUS_NOT_IMPLEMENTED 0xc0000002u
#define STATUS_NO_SUCH_FILE 0xc000000fu
#define STATUS_NO_MORE_FILES_ 0x80000006u

static int trace;
static char disc_root[MAX_PATH], data_root[MAX_PATH];

/* ---- global lock: one guest thread runs at a time ----
   The highest-priority waiter runs next, in arrival order for ties. The running
   thread hands over while others wait (kernel_preempt) at kernel calls and at the backward jumps of the
   generated code (PREEMPT in guest.h). The Xbox scheduler preempts; without the hand-over a guest thread
   that never blocks starves timers, DPCs and every other thread (the frontend's message loop 0x1bfe3a
   waits for ticks that the timer thread delivers). */
#pragma comment(lib, "synchronization.lib")
struct waiter {
    struct waiter *next;
    uint32_t thread;
    CONDITION_VARIABLE turn;
    int ready;
};
static SRWLOCK queue_lock = SRWLOCK_INIT;
static struct waiter *waiting;
static int gil_busy;
static volatile LONG gil_recheck;
static uint32_t current_kthread(void);
volatile long g_gil_waiting;
static LONGLONG gil_since; /* when the running thread got the lock (performance counter) */
static LONGLONG now_qpc(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }
static void gil_enter(void)
{
    AcquireSRWLockExclusive(&queue_lock);
    if (gil_busy) {
        struct waiter w = {waiting, current_kthread(), CONDITION_VARIABLE_INIT, 0};
        waiting = &w;
        InterlockedIncrement(&g_gil_waiting);
        gil_recheck = 1;
        while (!w.ready) SleepConditionVariableSRW(&w.turn, &queue_lock, INFINITE, 0);
    }
    gil_busy = 1;
    ReleaseSRWLockExclusive(&queue_lock);
    gil_since = now_qpc();
}

/* Only the current owner reads guest priorities. Timer, DPC and quit callbacks have no
   guest thread and take precedence over ordinary threads. */
static int priority(uint32_t thread) { return thread ? (int32_t)RD32(thread + 0x100) : INT_MAX; }

static int gil_release(int higher_only)
{
    AcquireSRWLockExclusive(&queue_lock);
    gil_recheck = 0;
    struct waiter **best = &waiting;
    for (struct waiter **p = &waiting; *p; p = &(*p)->next)
        if (priority((*p)->thread) >= priority((*best)->thread)) best = p; /* oldest tie */
    struct waiter *w = *best;
    if (higher_only && (!w || priority(w->thread) <= priority(current_kthread()))) {
        ReleaseSRWLockExclusive(&queue_lock);
        return 0;
    }
    if (w) {
        *best = w->next;
        InterlockedDecrement(&g_gil_waiting);
        w->ready = 1;
        WakeConditionVariable(&w->turn);
    } else gil_busy = 0;
    ReleaseSRWLockExclusive(&queue_lock);
    return 1;
}
static void gil_leave(void) { gil_release(0); }

/* ---- guest memory: kernel area bump allocator, page allocator for the heap ---- */
static uint32_t kernel_next = KERNEL_AREA;
uint32_t kalloc(uint32_t size)
{
    uint32_t a = kernel_next;
    kernel_next = (kernel_next + size + 15) & ~15u;
    if (kernel_next > KERNEL_AREA_END) { fprintf(stderr, "kernel area full\n"); exit(3); }
    memset(g_mem + a, 0, size);
    return a;
}

#define NPAGES ((GUEST_MEM_SIZE - HEAP_BASE) / 4096)
static uint32_t page_len[NPAGES];  /* allocation length in pages at its first page, 0 elsewhere */
static uint8_t page_used[NPAGES];

static uint32_t alloc_at(uint32_t first, uint32_t n)
{
    for (uint32_t k = first; k < first + n; k++) page_used[k] = 1;
    page_len[first] = n;
    memset(g_mem + HEAP_BASE + first * 4096, 0, n * 4096);
    return HEAP_BASE + first * 4096;
}

uint32_t mem_alloc(uint32_t size, uint32_t align)
{
    uint32_t n = (size + 4095) / 4096, step = align > 4096 ? align / 4096 : 1;
    if (!n) n = 1;
    for (uint32_t k = 0; k + n <= NPAGES; k += step) {
        uint32_t j = 0;
        while (j < n && !page_used[k + j]) j++;
        if (j == n) return alloc_at(k, n);
        k += j / step * step; /* skip past the used page */
    }
    return 0;
}

static uint32_t mem_size(uint32_t a)
{
    a &= 0x0fffffffu; /* contiguous memory is handed out in the 0x80000000 view */
    if (a < HEAP_BASE || a >= GUEST_MEM_SIZE) return 0;
    return page_len[(a - HEAP_BASE) / 4096] * 4096;
}

static void mem_free(uint32_t a)
{
    a &= 0x0fffffffu; /* contiguous memory is handed out in the 0x80000000 view */
    if (a < HEAP_BASE || a >= GUEST_MEM_SIZE) return;
    uint32_t k = (a - HEAP_BASE) / 4096, n = page_len[k];
    for (uint32_t j = 0; j < n; j++) page_used[k + j] = 0;
    page_len[k] = 0;
}

/* ---- handles and objects ---- */
enum { O_FREE, O_EVENT, O_MUTANT, O_THREAD, O_FILE, O_SYMLINK };
struct obj {
    int type;
    HANDLE h;            /* host event, mutex, thread or file */
    HANDLE find;         /* directory: host search of NtQueryDirectoryFile */
    uint32_t body;       /* guest address of the object body (dispatcher header, KTHREAD) */
    char path[MAX_PATH]; /* file: host path; symlink: target */
    int writing;         /* file opened for writing: counted in open_writes */
};
int g_widescreen, g_language = 1;
static int open_writes; /* guest files open for writing (saves); read and changed under the GIL */
#define MAX_OBJ 4096
static struct obj objs[MAX_OBJ];

static uint32_t new_handle(int type, HANDLE h, uint32_t body)
{
    for (int k = 1; k < MAX_OBJ; k++)
        if (objs[k].type == O_FREE) {
            objs[k].type = type; objs[k].h = h; objs[k].body = body; objs[k].path[0] = 0; objs[k].find = NULL; objs[k].writing = 0;
            return (uint32_t)k * 4;
        }
    fprintf(stderr, "handle table full\n");
    exit(3);
}
static struct obj *get_obj(uint32_t handle)
{
    uint32_t k = handle / 4;
    return (handle & 3) || k == 0 || k >= MAX_OBJ || objs[k].type == O_FREE ? NULL : &objs[k];
}

/* objects the guest initialised itself (KEVENT etc.) get a host event, keyed by their address */
static struct obj *obj_by_body(uint32_t body)
{
    for (int k = 1; k < MAX_OBJ; k++)
        if (objs[k].type != O_FREE && objs[k].body == body) return &objs[k];
    uint8_t type = (uint8_t)RD8(body);  /* DISPATCHER_HEADER.Type: 0/1 notification/synchronization event, 8/9 timer */
    if (type != 0 && type != 1 && type != 8 && type != 9) { fprintf(stderr, "wait on dispatcher object type %u at %08x not implemented\n", type, body); exit(3); }
    HANDLE e = CreateEventA(NULL, !(type & 1), RD32(body + 4) != 0, NULL);
    return get_obj(new_handle(O_EVENT, e, body));
}

/* ---- threads ---- */
struct gthread {
    struct cpu c;
    uint32_t kpcr, kthread, start, context, system_routine;
    jmp_buf exit_jmp;
};
static __declspec(thread) struct gthread *self;
static uint32_t current_kthread(void) { return self ? self->kthread : 0; }
static struct gthread *dpc_thread; /* context DPC routines run in, under the global lock */
static volatile LONG live_threads; /* the host exits when the last guest thread ends */
static HANDLE all_ended;

static DWORD WINAPI thread_main(void *p)
{
    struct gthread *t = p;
    self = t;
    gil_enter();
    if (!setjmp(t->exit_jmp)) {
        struct cpu *c = &t->c;
        if (t->system_routine) { /* SystemRoutine(StartRoutine, StartContext) */
            c->esp -= 4; WR32(c->esp, t->context);
            c->esp -= 4; WR32(c->esp, t->start);
            c->esp -= 4; WR32(c->esp, 0);
            call_guest(c, t->system_routine);
        } else {
            c->esp -= 4; WR32(c->esp, t->context);
            c->esp -= 4; WR32(c->esp, 0);
            call_guest(c, t->start);
        }
    }
    gil_leave();
    if (!InterlockedDecrement(&live_threads)) SetEvent(all_ended);
    return 0;
}

/* KPCR (fs) and KTHREAD layout as the game reads them: fs:[0] SEH list, fs:[4] stack base with the
   TLS block directly below it, fs:[0x20] PRCB, fs:[0x24] IRQL, fs:[0x28] current thread */
static struct gthread *new_thread(uint32_t start, uint32_t context, uint32_t system_routine,
                                  uint32_t stack_size, uint32_t tls_size, uint32_t ext_size)
{
    struct gthread *t = calloc(1, sizeof *t);
    stack_size = (stack_size + 4095) & ~4095u;
    if (stack_size < 0x4000) stack_size = 0x4000;
    uint32_t stack = mem_alloc(stack_size + tls_size, 4096);
    if (!stack) { fprintf(stderr, "no memory for a thread stack\n"); exit(3); }
    uint32_t top = stack + stack_size + tls_size;
    t->kpcr = kalloc(0x300);
    t->kthread = kalloc(0x200 + ext_size);
    WR32(t->kpcr + 0x00, 0xffffffffu);
    WR32(t->kpcr + 0x04, top);
    WR32(t->kpcr + 0x08, stack);
    WR32(t->kpcr + 0x18, t->kpcr);
    WR32(t->kpcr + 0x1c, t->kpcr);
    WR32(t->kpcr + 0x20, t->kpcr + 0x28);
    WR32(t->kpcr + 0x28, t->kthread);
    WR32(t->kthread + 0x28, top - tls_size); /* KTHREAD.TlsData */
    t->c.fs_base = t->kpcr;
    t->c.esp = (top - tls_size) & ~3u;
    t->c.fcw = 0x37f;
    t->start = start; t->context = context; t->system_routine = system_routine;
    return t;
}

void kernel_boot(uint32_t entry, uint32_t stack_size)
{
    all_ended = CreateEventA(NULL, TRUE, FALSE, NULL);
    struct gthread *t = new_thread(entry, 0, 0, stack_size, 0, 0);
    dpc_thread = new_thread(0, 0, 0, 0x4000, 0, 0);
    WR8(dpc_thread->kpcr + 0x24, 2); /* DPCs run at DISPATCH_LEVEL */
    InterlockedIncrement(&live_threads);
    /* the entry point takes no argument: thread_main pushes a context word, which is harmless */
    CloseHandle(CreateThread(NULL, 8u << 20, thread_main, t, 0, NULL));
    WaitForSingleObject(all_ended, INFINITE);
}

/* ---- strings, names and paths ---- */
static void ansi(uint32_t str, char *out, size_t n) /* ANSI_STRING {u16 Length, u16 Max, char *Buffer} */
{
    uint32_t len = RD16(str), buf = RD32(str + 4);
    if (len >= n) len = (uint32_t)n - 1;
    memcpy(out, g_mem + buf, len);
    out[len] = 0;
}

static struct { char name[64], target[MAX_PATH]; } links[32];
static int nlinks;

/* object name -> host path: \??\X: drive links, \Device\CdRom0 = disc, \Device\Harddisk0\PartitionN = data dir */
static int host_path(uint32_t oa, char *out)
{
    char name[MAX_PATH], tmp[MAX_PATH];
    uint32_t root = RD32(oa);
    ansi(RD32(oa + 4), name, sizeof name);
    if (root == 0xfffffffdu) { /* the \?? directory: XAPI CreateFile (0x15c3d5) opens "t:\x" relative to it */
        snprintf(tmp, sizeof tmp, "\\??\\%s", name);
        strcpy(name, tmp);
    } else if (root) {
        struct obj *o = get_obj(root);
        if (!o || o->type != O_FILE) return 0;
        snprintf(tmp, sizeof tmp, "%s\\%s", o->path, name);
        strcpy(out, tmp);
        return 1;
    }
    for (int k = 0; k < nlinks; k++) {
        size_t l = strlen(links[k].name);
        if (!_strnicmp(name, links[k].name, l) && (name[l] == '\\' || !name[l])) {
            snprintf(tmp, sizeof tmp, "%s%s", links[k].target, name + l);
            strcpy(name, tmp);
            break;
        }
    }
    if (!_strnicmp(name, "\\Device\\CdRom0", 14)) snprintf(out, MAX_PATH, "%s%s", disc_root, name + 14);
    /* the title's save folder (U:, UDATA\<title id>) is <data>\save, which then holds only saves; the rest of
       the console's hard disk is <data>\cache */
    else if (!_strnicmp(name, "\\Device\\Harddisk0\\Partition1\\UDATA\\", 35) && strlen(name) >= 43 &&
             (name[43] == '\\' || !name[43])) snprintf(out, MAX_PATH, "%s\\save%s", data_root, name + 43);
    else if (!_stricmp(name, "\\Device\\Harddisk0\\Partition0")) snprintf(out, MAX_PATH, "%s\\cache\\disk.bin", data_root);
    else if (!_strnicmp(name, "\\Device\\Harddisk0\\Partition", 27)) {
        snprintf(tmp, sizeof tmp, "%s\\cache\\partition%c", data_root, name[27]);
        CreateDirectoryA(tmp, NULL);
        snprintf(out, MAX_PATH, "%s%s", tmp, name + 28);
    } else return 0;
    size_t l = strlen(out);
    if (l && out[l - 1] == '\\') out[l - 1] = 0;
    return 1;
}

static void filetime_to_guest(uint32_t a, const FILETIME *ft) { WR32(a, ft->dwLowDateTime); WR32(a + 4, ft->dwHighDateTime); }

static void network_open_info(uint32_t a, const WIN32_FILE_ATTRIBUTE_DATA *d)
{
    filetime_to_guest(a, &d->ftCreationTime);
    filetime_to_guest(a + 8, &d->ftLastAccessTime);
    filetime_to_guest(a + 16, &d->ftLastWriteTime);
    filetime_to_guest(a + 24, &d->ftLastWriteTime);
    uint64_t size = ((uint64_t)d->nFileSizeHigh << 32) | d->nFileSizeLow;
    WR64(a + 32, (size + 0x7ff) & ~0x7ffull);
    WR64(a + 40, size);
    WR32(a + 48, d->dwFileAttributes & 0x37);
}

/* ---- kernel data exports (written into the thunk table instead of the ordinal) ---- */
static uint32_t v_KeTickCount, v_XboxHardwareInfo, v_XboxKrnlVersion, v_LaunchDataPage, v_XeImageFileName,
                v_HalDiskCachePartitionCount, v_HalBootSMCVideoMode, v_ExEventObjectType, v_PsThreadObjectType,
                v_XboxHDKey, v_XboxSignatureKey, v_XboxAlternateSignatureKeys, v_IdexChannelObject;

uint32_t kernel_thunk_value(uint32_t ord)
{
    switch (ord) {
    case 156: return v_KeTickCount;
    case 322: return v_XboxHardwareInfo;
    case 324: return v_XboxKrnlVersion;
    case 164: return v_LaunchDataPage;
    case 326: return v_XeImageFileName;
    case 40: return v_HalDiskCachePartitionCount;
    case 356: return v_HalBootSMCVideoMode;
    case 16: return v_ExEventObjectType;
    case 259: return v_PsThreadObjectType;
    case 323: return v_XboxHDKey;
    case 325: return v_XboxSignatureKey;
    case 354: return v_XboxAlternateSignatureKeys;
    case 357: return v_IdexChannelObject;
    default: return 0x80000000u | ord;
    }
}

void kernel_init(const char *disc_dir, const char *data_dir)
{
    trace = getenv("FS_TRACE") != NULL;
    g_kernel = kernel_call;
    strcpy(disc_root, disc_dir);
    strcpy(data_root, data_dir);
    CreateDirectoryA(data_root, NULL);
    char disk[MAX_PATH];
    snprintf(disk, sizeof disk, "%s\\save", data_root); CreateDirectoryA(disk, NULL);
    snprintf(disk, sizeof disk, "%s\\cache", data_root); CreateDirectoryA(disk, NULL);
    /* Partition0 is the raw disk; XAPI only touches its 512 KiB config area (sector 4: cache partition table) */
    snprintf(disk, sizeof disk, "%s\\cache\\disk.bin", data_root);
    HANDLE h = CreateFileA(disk, GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        LARGE_INTEGER sz; sz.QuadPart = 0x80000;
        SetFilePointerEx(h, sz, NULL, FILE_BEGIN); SetEndOfFile(h); CloseHandle(h);
    }
    v_KeTickCount = kalloc(4);
    v_XboxHardwareInfo = kalloc(8);      /* Flags, GpuRevision, McpRevision: values not verified */
    v_XboxKrnlVersion = kalloc(8);
    WR16(v_XboxKrnlVersion, 1); WR16(v_XboxKrnlVersion + 2, 0); WR16(v_XboxKrnlVersion + 4, 5838); WR16(v_XboxKrnlVersion + 6, 1);
    v_LaunchDataPage = kalloc(4);        /* no launch data: the game was started from the dashboard */
    v_XeImageFileName = kalloc(8 + 64);
    const char *img = "\\Device\\CdRom0\\default.xbe";
    strcpy((char *)g_mem + v_XeImageFileName + 8, img);
    WR16(v_XeImageFileName, (uint32_t)strlen(img)); WR16(v_XeImageFileName + 2, (uint32_t)strlen(img) + 1);
    WR32(v_XeImageFileName + 4, v_XeImageFileName + 8);
    v_HalDiskCachePartitionCount = kalloc(4); WR32(v_HalDiskCachePartitionCount, 3);
    v_HalBootSMCVideoMode = kalloc(4);
    v_ExEventObjectType = kalloc(0x20);
    v_PsThreadObjectType = kalloc(0x20);
    v_XboxHDKey = kalloc(16);
    v_XboxSignatureKey = kalloc(16);
    v_XboxAlternateSignatureKeys = kalloc(16 * 16);
    v_IdexChannelObject = kalloc(0x40);
}

/* ---- the imports ---- */
typedef uint64_t (*kfn)(struct cpu *c);
static uint64_t wait_many(int n, const HANDLE *h, int all, uint32_t timeout_ptr) /* Xbox timeouts: 100 ns units, negative = relative */
{
    DWORD ms = INFINITE;
    if (timeout_ptr) {
        int64_t t = (int64_t)RD64(timeout_ptr);
        if (t < 0) ms = (DWORD)(-t / 10000);
        else { FILETIME now; GetSystemTimeAsFileTime(&now); int64_t n = ((int64_t)now.dwHighDateTime << 32) | now.dwLowDateTime; ms = t > n ? (DWORD)((t - n) / 10000) : 0; }
    }
    gil_leave();
    DWORD r = WaitForMultipleObjects(n, h, all, ms);
    gil_enter();
    return r == WAIT_TIMEOUT ? STATUS_TIMEOUT : r - WAIT_OBJECT_0; /* STATUS_WAIT_0 + index */
}
static uint64_t wait_host(HANDLE h, uint32_t timeout_ptr) { return wait_many(1, &h, 0, timeout_ptr); }

static uint64_t k_RtlInitAnsiString(struct cpu *c)
{
    uint32_t dst = ARG(0), src = ARG(1);
    uint32_t len = src ? (uint32_t)strlen((char *)g_mem + src) : 0;
    WR16(dst, len); WR16(dst + 2, src ? len + 1 : 0); WR32(dst + 4, src);
    return 0;
}
static uint64_t k_KeQuerySystemTime(struct cpu *c) { FILETIME ft; GetSystemTimeAsFileTime(&ft); filetime_to_guest(ARG(0), &ft); return 0; }
static uint64_t k_KeQueryInterruptTime(struct cpu *c) { (void)c; return (uint64_t)GetTickCount64() * 10000; }
static uint64_t k_KeRaiseIrqlToDpcLevel(struct cpu *c) { uint32_t old = RD8(c->fs_base + 0x24); WR8(c->fs_base + 0x24, 2); return old; }
static uint64_t k_KfRaiseIrql(struct cpu *c) { uint32_t old = RD8(c->fs_base + 0x24); WR8(c->fs_base + 0x24, c->ecx & 0xff); return old; }
static uint64_t k_KfLowerIrql(struct cpu *c) { WR8(c->fs_base + 0x24, c->ecx & 0xff); return c->eax; }
static uint64_t k_HalReturnToFirmware(struct cpu *c) { printf("HalReturnToFirmware(%u): the game asked to leave\n", ARG(0)); exit(0); }
static uint64_t k_KeStallExecutionProcessor(struct cpu *c) { (void)c; return 0; }

static uint64_t k_ExQueryNonVolatileSetting(struct cpu *c)
{
    uint32_t index = ARG(0), type = ARG(1), value = ARG(2), len = ARG(3), result_len = ARG(4), v;
    switch (index) {
    case 7: v = g_language; break;      /* XC_LANGUAGE: 1 English, 3 German, 4 French (the disc's languages) */
    case 8: v = g_widescreen ? 0x00010000u : 0; break; /* XC_VIDEO_FLAGS: XGetVideoFlags (0x15b60e) returns
                                           (v >> 16) & 0x5f; bit 0 = the dashboard's widescreen setting */
    case 0x103: v = 0x00800300; break;  /* XC_FACTORY_AV_REGION: PAL-I, 50 Hz (the disc is the PAL release) */
    case 0x104: v = 4; break;           /* XC_FACTORY_GAME_REGION: rest of world */
    default: v = 0; if (trace) fprintf(stderr, "ExQueryNonVolatileSetting %#x -> 0\n", index);
    }
    if (type) WR32(type, 4);  /* REG_DWORD */
    if (value && len >= 4) WR32(value, v);
    if (result_len) WR32(result_len, 4);
    return STATUS_SUCCESS;
}

static uint64_t k_NtAllocateVirtualMemory(struct cpu *c)
{
    uint32_t base_p = ARG(0), size_p = ARG(2), base = RD32(base_p), size = RD32(size_p);
    if (base) { /* commit inside an earlier reservation, or a fixed address */
        base &= ~0xfffu;
        if (base >= HEAP_BASE && base < GUEST_MEM_SIZE && page_used[(base - HEAP_BASE) / 4096]) {
            WR32(size_p, (size + 4095) & ~4095u);
            WR32(base_p, base);
            return STATUS_SUCCESS;
        }
        fprintf(stderr, "NtAllocateVirtualMemory at fixed address %08x not implemented\n", base);
        return STATUS_NO_MEMORY;
    }
    uint32_t a = mem_alloc(size, 0x10000);
    if (!a) return STATUS_NO_MEMORY;
    WR32(base_p, a);
    WR32(size_p, (size + 4095) & ~4095u);
    return STATUS_SUCCESS;
}
static uint64_t k_NtFreeVirtualMemory(struct cpu *c) { mem_free(RD32(ARG(0))); return STATUS_SUCCESS; }
static uint64_t k_NtQueryVirtualMemory(struct cpu *c)
{
    uint32_t a = ARG(0) & ~0xfffu, info = ARG(1); /* MEMORY_BASIC_INFORMATION */
    uint32_t sz = mem_size(a);
    WR32(info, a); WR32(info + 4, a); WR32(info + 8, 4); WR32(info + 12, sz ? sz : 4096);
    WR32(info + 16, sz ? 0x1000 : 0x10000); WR32(info + 20, 4); WR32(info + 24, 0x20000);
    return STATUS_SUCCESS;
}
/* the kernel returns contiguous memory as 0x80000000 | physical; the game tests for that range (texture setup
   at 0x195061 registers a texture in place when its record lies there and copies it once otherwise) */
static uint32_t contiguous(uint32_t a) { return a ? 0x80000000u | a : 0; }
static uint64_t k_MmAllocateContiguousMemory(struct cpu *c) { return contiguous(mem_alloc(ARG(0), 4096)); }
static uint64_t k_MmAllocateContiguousMemoryEx(struct cpu *c) { return contiguous(mem_alloc(ARG(0), ARG(3) ? ARG(3) : 4096)); }
static uint64_t k_MmFreeContiguousMemory(struct cpu *c) { mem_free(ARG(0)); return 0; }
static uint64_t k_MmQueryAllocationSize(struct cpu *c) { return mem_size(ARG(0)); }
static uint64_t k_MmPersistContiguousMemory(struct cpu *c) { (void)c; return 0; }
static uint64_t k_MmSetAddressProtect(struct cpu *c) { (void)c; return 0; }
static uint64_t k_MmQueryAddressProtect(struct cpu *c) { (void)c; return 4; /* PAGE_READWRITE */ }
static uint64_t k_MmGetPhysicalAddress(struct cpu *c) { return ARG(0) & 0x0fffffffu; /* low guest addresses double as physical; 0x80000000+ is the physical view */ }
static uint64_t k_MmClaimGpuInstanceMemory(struct cpu *c) { if (ARG(1)) WR32(ARG(1), 0); return GUEST_MEM_SIZE; }

/* One block size per small-pool page. The 16-byte header holds the next page, size,
   free list and live count. Only whole-page allocations return page-aligned pointers. */
static uint32_t pool_pages;
static uint64_t k_ExAllocatePoolWithTag(struct cpu *c)
{
    uint32_t size = ARG(0);
    if (size > GUEST_MEM_SIZE - HEAP_BASE) return 0;
    size = size ? (size + 15) & ~15u : 16;
    if (size >= 4096) return mem_alloc(size, 4096);
    uint32_t page = pool_pages;
    while (page && (RD32(page + 4) != size || !RD32(page + 8))) page = RD32(page);
    if (!page) {
        page = mem_alloc(4096, 4096);
        if (!page) return 0;
        WR32(page, pool_pages);
        pool_pages = page;
        WR32(page + 4, size);
        WR32(page + 8, page + 16);
        for (uint32_t a = page + 16; a + 2 * size <= page + 4096; a += size)
            WR32(a, a + size);
    }
    uint32_t block = RD32(page + 8);
    WR32(page + 8, RD32(block));
    WR32(page + 12, RD32(page + 12) + 1);
    memset(g_mem + block, 0, size);
    return block;
}
static uint64_t k_ExFreePool(struct cpu *c)
{
    uint32_t a = ARG(0), page = a & ~4095u;
    if (a == page) { mem_free(a); return 0; }
    uint32_t prev = 0, p = pool_pages;
    while (p && p != page) { prev = p; p = RD32(p); }
    if (!p) return STATUS_INVALID_PARAMETER;
    uint32_t size = RD32(page + 4), offset = a - page;
    if (offset < 16 || offset + size > 4096 || (offset - 16) % size) return STATUS_INVALID_PARAMETER;
    for (uint32_t free_block = RD32(page + 8); free_block; free_block = RD32(free_block))
        if (free_block == a) return STATUS_INVALID_PARAMETER;
    uint32_t live = RD32(page + 12) - 1;
    WR32(page + 12, live);
    if (live) {
        WR32(a, RD32(page + 8));
        WR32(page + 8, a);
    } else {
        if (prev) WR32(prev, RD32(page));
        else pool_pages = RD32(page);
        mem_free(page);
    }
    return 0;
}
static uint64_t k_ExQueryPoolBlockSize(struct cpu *c)
{
    uint32_t a = ARG(0);
    return (a & 4095) ? RD32((a & ~4095u) + 4) : mem_size(a);
}

static uint64_t k_RtlInitializeCriticalSection(struct cpu *c)
{
    uint32_t cs = ARG(0);
    memset(g_mem + cs, 0, 0x1c);
    WR8(cs, 1); WR8(cs + 2, 4);  /* synchronization event header */
    WR32(cs + 0x10, 0xffffffffu); /* LockCount */
    return 0;
}
static uint64_t k_RtlEnterCriticalSection(struct cpu *c)
{
    uint32_t cs = ARG(0), me = self->kthread;
    for (;;) {
        if (RD32(cs + 0x18) == 0 || RD32(cs + 0x18) == me) break;
        gil_leave(); Sleep(0); gil_enter(); /* owner runs until it leaves the section */
    }
    WR32(cs + 0x10, RD32(cs + 0x10) + 1);
    WR32(cs + 0x14, RD32(cs + 0x14) + 1);
    WR32(cs + 0x18, me);
    return 0;
}
static uint64_t k_RtlLeaveCriticalSection(struct cpu *c)
{
    uint32_t cs = ARG(0);
    WR32(cs + 0x10, RD32(cs + 0x10) - 1);
    uint32_t rec = RD32(cs + 0x14) - 1;
    WR32(cs + 0x14, rec);
    if (!rec) WR32(cs + 0x18, 0);
    return 0;
}

static uint64_t k_NtCreateEvent(struct cpu *c)
{
    uint32_t type = ARG(2), state = ARG(3);
    uint32_t body = kalloc(0x10);
    WR8(body, type ? 1 : 0); WR32(body + 4, state);
    WR32(ARG(0), new_handle(O_EVENT, CreateEventA(NULL, type == 0, state != 0, NULL), body));
    return STATUS_SUCCESS;
}
static uint64_t k_NtSetEvent(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; if (ARG(1)) WR32(ARG(1), 0); SetEvent(o->h); return 0; }
static uint64_t k_NtClearEvent(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; ResetEvent(o->h); return 0; }
static uint64_t k_NtPulseEvent(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; if (ARG(1)) WR32(ARG(1), 0); PulseEvent(o->h); return 0; }
static uint64_t k_NtCreateMutant(struct cpu *c)
{
    uint32_t body = kalloc(0x20);
    WR8(body, 2);
    WR32(ARG(0), new_handle(O_MUTANT, CreateMutexA(NULL, ARG(2) != 0, NULL), body));
    return STATUS_SUCCESS;
}
static uint64_t k_NtReleaseMutant(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; if (ARG(1)) WR32(ARG(1), 0); ReleaseMutex(o->h); return 0; }
static uint64_t k_NtWaitForSingleObject(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; return wait_host(o->h, ARG(2)); }
static uint64_t k_NtWaitForSingleObjectEx(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (!o) return STATUS_INVALID_HANDLE; return wait_host(o->h, ARG(3)); }
static uint64_t k_KeWaitForSingleObject(struct cpu *c) { return wait_host(obj_by_body(ARG(0))->h, ARG(4)); }
static uint64_t k_KeWaitForMultipleObjects(struct cpu *c) /* Count, Object[], WaitType (0 all, 1 any), ..., Timeout */
{
    HANDLE h[MAXIMUM_WAIT_OBJECTS];
    uint32_t n = ARG(0);
    if (n > MAXIMUM_WAIT_OBJECTS) { fprintf(stderr, "KeWaitForMultipleObjects with %u objects\n", n); exit(3); }
    for (uint32_t k = 0; k < n; k++) h[k] = obj_by_body(RD32(ARG(1) + 4 * k))->h;
    return wait_many(n, h, ARG(2) == 0, ARG(6));
}
static uint64_t k_KeSetEvent(struct cpu *c) { struct obj *o = obj_by_body(ARG(0)); uint32_t old = RD32(ARG(0) + 4); WR32(ARG(0) + 4, 1); SetEvent(o->h); return old; }
static uint64_t k_NtClose(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    if (!o) return STATUS_INVALID_HANDLE;
    if (o->h && o->type != O_SYMLINK) CloseHandle(o->h);
    if (o->find) FindClose(o->find);
    if (o->writing) open_writes--;
    o->type = O_FREE;
    return STATUS_SUCCESS;
}
static uint64_t k_KeDelayExecutionThread(struct cpu *c)
{
    int64_t t = (int64_t)RD64(ARG(2));
    gil_leave();
    Sleep(t < 0 ? (DWORD)(-t / 10000) : 0);
    gil_enter();
    return STATUS_SUCCESS;
}

static uint64_t k_PsCreateSystemThreadEx(struct cpu *c)
{
    uint32_t handle_p = ARG(0), ext = ARG(1), stack = ARG(2), tls = ARG(3), id_p = ARG(4), start = ARG(5),
             ctx = ARG(6), suspended = ARG(7), sysroutine = ARG(9);
    struct gthread *t = new_thread(start, ctx, sysroutine, stack, tls, ext);
    DWORD id;
    InterlockedIncrement(&live_threads);
    HANDLE h = CreateThread(NULL, 8u << 20, thread_main, t, suspended ? CREATE_SUSPENDED : 0, &id);
    if (handle_p) WR32(handle_p, new_handle(O_THREAD, h, t->kthread));
    if (id_p) WR32(id_p, id);
    return STATUS_SUCCESS;
}
static uint64_t k_PsTerminateSystemThread(struct cpu *c) { (void)c; longjmp(self->exit_jmp, 1); }
static uint64_t k_NtResumeThread(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    if (!o) return STATUS_INVALID_HANDLE;
    DWORD n = ResumeThread(o->h);
    if (ARG(1)) WR32(ARG(1), n);
    return STATUS_SUCCESS;
}
static uint64_t k_ObReferenceObjectByHandle(struct cpu *c)
{
    uint32_t h = ARG(0);
    if (h == 0xfffffffeu) { WR32(ARG(2), self->kthread); return STATUS_SUCCESS; } /* NtCurrentThread() */
    struct obj *o = get_obj(h);
    if (!o) return STATUS_INVALID_HANDLE;
    WR32(ARG(2), o->body);
    return STATUS_SUCCESS;
}
static uint64_t k_ObfDereferenceObject(struct cpu *c) { (void)c; return 0; }
static uint64_t k_KeSetBasePriorityThread(struct cpu *c)
{
    uint32_t old = RD32(ARG(0) + 0x100);
    WR32(ARG(0) + 0x100, ARG(1));
    gil_recheck = 1;
    return old;
}
static uint64_t k_KeQueryBasePriorityThread(struct cpu *c) { return RD32(ARG(0) + 0x100); }

static uint64_t k_IoCreateSymbolicLink(struct cpu *c)
{
    if (nlinks == 32) return STATUS_NO_MEMORY;
    ansi(ARG(0), links[nlinks].name, sizeof links[nlinks].name);
    ansi(ARG(1), links[nlinks].target, sizeof links[nlinks].target);
    if (trace) fprintf(stderr, "symlink %s -> %s\n", links[nlinks].name, links[nlinks].target);
    nlinks++;
    return STATUS_SUCCESS;
}
static uint64_t k_IoDeleteSymbolicLink(struct cpu *c)
{
    char name[64];
    ansi(ARG(0), name, sizeof name);
    for (int k = 0; k < nlinks; k++)
        if (!_stricmp(name, links[k].name)) { links[k] = links[--nlinks]; return STATUS_SUCCESS; }
    return STATUS_OBJECT_NAME_NOT_FOUND;
}

static uint64_t k_NtOpenSymbolicLinkObject(struct cpu *c)
{
    char name[MAX_PATH];
    ansi(RD32(ARG(1) + 4), name, sizeof name);
    for (int k = 0; k < nlinks; k++)
        if (!_stricmp(name, links[k].name)) {
            uint32_t h = new_handle(O_SYMLINK, NULL, 0);
            strcpy(get_obj(h)->path, links[k].target);
            WR32(ARG(0), h);
            return STATUS_SUCCESS;
        }
    if (trace) fprintf(stderr, "no symbolic link %s\n", name);
    return STATUS_OBJECT_NAME_NOT_FOUND;
}
static uint64_t k_NtQuerySymbolicLinkObject(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t str = ARG(1), len;
    if (!o || o->type != O_SYMLINK) return STATUS_INVALID_HANDLE;
    len = (uint32_t)strlen(o->path);
    if (ARG(2)) WR32(ARG(2), len);
    if (len > RD16(str + 2)) return 0xc0000023u; /* STATUS_BUFFER_TOO_SMALL */
    memcpy(g_mem + RD32(str + 4), o->path, len);
    WR16(str, len);
    return STATUS_SUCCESS;
}

static uint64_t open_file(struct cpu *c, uint32_t handle_p, uint32_t access, uint32_t oa, uint32_t iosb,
                          uint32_t disposition, uint32_t options)
{
    char path[MAX_PATH];
    if (!host_path(oa, path)) {
        char name[MAX_PATH]; ansi(RD32(oa + 4), name, sizeof name);
        fprintf(stderr, "open: no host path for %s\n", name);
        return STATUS_OBJECT_PATH_NOT_FOUND;
    }
    DWORD attr = GetFileAttributesA(path);
    int is_dir = attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
    if ((options & 1) && attr == INVALID_FILE_ATTRIBUTES && (disposition == 2 || disposition == 3)) {
        CreateDirectoryA(path, NULL); is_dir = 1;
    }
    static const DWORD host_disp[] = { CREATE_ALWAYS, OPEN_EXISTING, CREATE_NEW, OPEN_ALWAYS, TRUNCATE_EXISTING, CREATE_ALWAYS };
    DWORD acc = (access & 0x40000006u) ? GENERIC_READ | GENERIC_WRITE : GENERIC_READ;
    HANDLE h = CreateFileA(path, is_dir ? GENERIC_READ : acc, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           is_dir ? OPEN_EXISTING : host_disp[disposition > 5 ? 1 : disposition],
                           is_dir ? FILE_FLAG_BACKUP_SEMANTICS : 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD e = GetLastError();
        uint32_t st = e == ERROR_FILE_EXISTS ? STATUS_OBJECT_NAME_COLLISION : e == ERROR_PATH_NOT_FOUND ? STATUS_OBJECT_PATH_NOT_FOUND : STATUS_OBJECT_NAME_NOT_FOUND;
        if (trace) fprintf(stderr, "open %s failed (%lu)\n", path, e);
        if (iosb) { WR32(iosb, st); WR32(iosb + 4, 0); }
        return st;
    }
    uint32_t handle = new_handle(O_FILE, h, 0);
    strcpy(get_obj(handle)->path, path);
    if (!is_dir && (acc & GENERIC_WRITE)) { get_obj(handle)->writing = 1; open_writes++; }
    WR32(handle_p, handle);
    if (iosb) { WR32(iosb, 0); WR32(iosb + 4, attr == INVALID_FILE_ATTRIBUTES ? 2 : 1); } /* FILE_CREATED / FILE_OPENED */
    if (trace) fprintf(stderr, "open %s -> %x\n", path, handle);
    return STATUS_SUCCESS;
}
/* closing the window: wait (at most 5 s) until no guest file is open for writing, then end the process
   while holding the GIL, so no guest thread is inside a save. Runs on its own thread, not the window's. */
static DWORD WINAPI quit_thread(void *arg)
{
    (void)arg;
    for (int k = 0;; k++) {
        gil_enter();
        if (!open_writes || k >= 500) {
            if (open_writes) fprintf(stderr, "quit with %d files still open for writing\n", open_writes);
            ExitProcess(0);
        }
        gil_leave();
        Sleep(10);
    }
}
void kernel_quit(void)
{
    static LONG once;
    if (!InterlockedExchange(&once, 1)) CloseHandle(CreateThread(NULL, 0, quit_thread, NULL, 0, NULL));
}

static uint64_t k_NtCreateFile(struct cpu *c) { return open_file(c, ARG(0), ARG(1), ARG(2), ARG(3), ARG(7), ARG(8)); }
static uint64_t k_NtOpenFile(struct cpu *c) { return open_file(c, ARG(0), ARG(1), ARG(2), ARG(3), 1, ARG(5)); }

static uint64_t k_NtReadFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t event = ARG(1), iosb = ARG(4), buf = ARG(5), len = ARG(6), off = ARG(7);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    if (off) { LARGE_INTEGER li; li.QuadPart = (LONGLONG)RD64(off); SetFilePointerEx(o->h, li, NULL, FILE_BEGIN); }
    DWORD got = 0;
    uint8_t *tmp = malloc(len ? len : 1); /* not straight into guest memory: texture pages may be read-only (nv2a.c) */
    if (!tmp) return STATUS_NO_MEMORY;
    gil_leave();
    BOOL ok = ReadFile(o->h, tmp, len, &got, NULL);
    gil_enter();
    memcpy(g_mem + buf, tmp, got);
    free(tmp);
    uint32_t st = !ok ? STATUS_INVALID_PARAMETER : (len && !got) ? STATUS_END_OF_FILE : STATUS_SUCCESS;
    WR32(iosb, st); WR32(iosb + 4, got);
    if (event) { struct obj *e = get_obj(event); if (e) SetEvent(e->h); }
    return st;
}
static uint64_t k_NtWriteFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t event = ARG(1), iosb = ARG(4), buf = ARG(5), len = ARG(6), off = ARG(7);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    if (off && RD32(off + 4) != 0xffffffffu) { LARGE_INTEGER li; li.QuadPart = (LONGLONG)RD64(off); SetFilePointerEx(o->h, li, NULL, FILE_BEGIN); }
    DWORD put = 0;
    BOOL ok = WriteFile(o->h, g_mem + buf, len, &put, NULL);
    WR32(iosb, ok ? 0 : STATUS_INVALID_PARAMETER); WR32(iosb + 4, put);
    if (event) { struct obj *e = get_obj(event); if (e) SetEvent(e->h); }
    return ok ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}
static uint64_t k_NtFlushBuffersFile(struct cpu *c) { struct obj *o = get_obj(ARG(0)); if (o) FlushFileBuffers(o->h); WR32(ARG(1), 0); return 0; }

static uint64_t k_NtQueryInformationFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t iosb = ARG(1), info = ARG(2), cls = ARG(4);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    LARGE_INTEGER pos = {0}, zero = {0}, size = {0};
    GetFileSizeEx(o->h, &size);
    switch (cls) {
    case 14: SetFilePointerEx(o->h, zero, &pos, FILE_CURRENT); WR64(info, (uint64_t)pos.QuadPart); WR32(iosb + 4, 8); break; /* FilePositionInformation */
    case 5: /* FileStandardInformation */
        WR64(info, ((uint64_t)size.QuadPart + 0x7ff) & ~0x7ffull); WR64(info + 8, (uint64_t)size.QuadPart);
        WR32(info + 16, 1); WR8(info + 20, 0); WR8(info + 21, (GetFileAttributesA(o->path) & FILE_ATTRIBUTE_DIRECTORY) != 0);
        WR32(iosb + 4, 24); break;
    case 34: { WIN32_FILE_ATTRIBUTE_DATA d; GetFileAttributesExA(o->path, GetFileExInfoStandard, &d); network_open_info(info, &d); WR32(iosb + 4, 56); break; }
    default: fprintf(stderr, "NtQueryInformationFile class %u not implemented\n", cls); exit(3);
    }
    WR32(iosb, 0);
    return STATUS_SUCCESS;
}
static uint64_t k_NtSetInformationFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t iosb = ARG(1), info = ARG(2), cls = ARG(4);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    LARGE_INTEGER li;
    switch (cls) {
    case 14: li.QuadPart = (LONGLONG)RD64(info); SetFilePointerEx(o->h, li, NULL, FILE_BEGIN); break;
    case 20: li.QuadPart = (LONGLONG)RD64(info); SetFilePointerEx(o->h, li, NULL, FILE_BEGIN); SetEndOfFile(o->h); break; /* FileEndOfFileInformation */
    default: fprintf(stderr, "NtSetInformationFile class %u not implemented\n", cls); exit(3);
    }
    WR32(iosb, 0); WR32(iosb + 4, 0);
    return STATUS_SUCCESS;
}
/* NtQueryDirectoryFile(h, event, apc, apc ctx, iosb, info, length, class, mask, restart): XAPI's
   FindFirstFile/FindNextFile (0x2453e7) ask for one FileDirectoryInformation entry per call (class 1,
   0x148 bytes) with an ANSI_STRING mask (length 0 = all). Entry: times 8..0x27, end of file 0x28,
   allocation 0x30, attributes 0x38, name length 0x3c, ANSI name 0x40 (FATX has no "." and "..") */
static uint64_t k_NtQueryDirectoryFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t iosb = ARG(4), info = ARG(5), len = ARG(6), mask = ARG(8);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    if (ARG(7) != 1) { fprintf(stderr, "NtQueryDirectoryFile class %u not implemented\n", ARG(7)); exit(3); }
    WIN32_FIND_DATAA fd;
    int first = !o->find || ARG(9);
    BOOL ok;
    if (first) {
        char pat[MAX_PATH], m[MAX_PATH] = "*";
        if (mask && RD16(mask)) { uint32_t n = RD16(mask) < MAX_PATH ? RD16(mask) : MAX_PATH - 1; memcpy(m, g_mem + RD32(mask + 4), n); m[n] = 0; }
        snprintf(pat, sizeof pat, "%s\\%s", o->path, m);
        if (o->find) FindClose(o->find);
        o->find = FindFirstFileA(pat, &fd);
        ok = o->find != INVALID_HANDLE_VALUE;
        if (!ok) o->find = NULL;
    } else ok = FindNextFileA(o->find, &fd);
    while (ok && (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, ".."))) ok = FindNextFileA(o->find, &fd);
    uint32_t n = ok ? (uint32_t)strlen(fd.cFileName) : 0;
    uint32_t st = !ok ? (first ? STATUS_NO_SUCH_FILE : STATUS_NO_MORE_FILES_) : 0x40 + n > len ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
    if (st == STATUS_SUCCESS) {
        for (uint32_t i = 0; i < 0x40; i++) WR8(info + i, 0);
        filetime_to_guest(info + 8, &fd.ftCreationTime);
        filetime_to_guest(info + 0x10, &fd.ftLastAccessTime);
        filetime_to_guest(info + 0x18, &fd.ftLastWriteTime);
        filetime_to_guest(info + 0x20, &fd.ftLastWriteTime);
        uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        WR64(info + 0x28, size);
        WR64(info + 0x30, (size + 0x3fff) & ~0x3fffull);
        WR32(info + 0x38, fd.dwFileAttributes & 0x37);
        WR32(info + 0x3c, n);
        memcpy(g_mem + info + 0x40, fd.cFileName, n);
    }
    WR32(iosb, st); WR32(iosb + 4, st == STATUS_SUCCESS ? 0x40 + n : 0);
    if (trace) fprintf(stderr, "query dir %s -> %s (%x)\n", o->path, ok ? fd.cFileName : "-", st);
    return st;
}

static uint64_t k_NtQueryFullAttributesFile(struct cpu *c)
{
    char path[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!host_path(ARG(0), path)) return STATUS_OBJECT_PATH_NOT_FOUND;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &d)) return STATUS_OBJECT_NAME_NOT_FOUND;
    network_open_info(ARG(1), &d);
    return STATUS_SUCCESS;
}

static uint64_t k_NtQueryVolumeInformationFile(struct cpu *c)
{
    struct obj *o = get_obj(ARG(0));
    uint32_t iosb = ARG(1), info = ARG(2), cls = ARG(4);
    if (!o || o->type != O_FILE) return STATUS_INVALID_HANDLE;
    if (cls != 3) { fprintf(stderr, "NtQueryVolumeInformationFile class %u not implemented\n", cls); exit(3); }
    /* FileFsSizeInformation with FATX hard disk geometry: 16 KiB clusters of 32 sectors, which XAPI checks
       (0x15c9d2 expects 0x4000); sizes from the host drive */
    ULARGE_INTEGER avail = {0}, total = {0};
    GetDiskFreeSpaceExA(o->path, &avail, &total, NULL);
    WR64(info, total.QuadPart / 0x4000); WR64(info + 8, avail.QuadPart / 0x4000);
    WR32(info + 16, 32); WR32(info + 20, 512);
    WR32(iosb, 0); WR32(iosb + 4, 24);
    return STATUS_SUCCESS;
}

/* XcSHAInit/Update/Final(ctx, ...): SHA-1 for XAPI's save signatures (HMAC at 0x1606b8). The game only
   passes the context on, so its layout is the host's: state 0x00, byte count 0x14, block 0x1c (0x5c bytes,
   inside the kernel's larger A_SHA_CTX the caller sizes it for) */
static void sha1_block(uint32_t ctx)
{
    uint32_t w[80], h[5];
    for (int i = 0; i < 16; i++) w[i] = (uint32_t)RD8(ctx + 0x1c + 4 * i) << 24 | RD8(ctx + 0x1d + 4 * i) << 16 | RD8(ctx + 0x1e + 4 * i) << 8 | RD8(ctx + 0x1f + 4 * i);
    for (int i = 16; i < 80; i++) { uint32_t x = w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16]; w[i] = x << 1 | x >> 31; }
    for (int i = 0; i < 5; i++) h[i] = RD32(ctx + 4 * i);
    uint32_t a = h[0], b = h[1], cc = h[2], d = h[3], e = h[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f = i < 20 ? (b & cc) | (~b & d) : i < 40 ? b ^ cc ^ d : i < 60 ? (b & cc) | (b & d) | (cc & d) : b ^ cc ^ d;
        uint32_t k = i < 20 ? 0x5a827999u : i < 40 ? 0x6ed9eba1u : i < 60 ? 0x8f1bbcdcu : 0xca62c1d6u;
        uint32_t t = (a << 5 | a >> 27) + f + e + k + w[i];
        e = d; d = cc; cc = b << 30 | b >> 2; b = a; a = t;
    }
    WR32(ctx, h[0] + a); WR32(ctx + 4, h[1] + b); WR32(ctx + 8, h[2] + cc); WR32(ctx + 12, h[3] + d); WR32(ctx + 16, h[4] + e);
}
static void sha1_update(uint32_t ctx, uint32_t data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        uint64_t n = RD64(ctx + 0x14);
        WR8(ctx + 0x1c + (uint32_t)(n & 63), RD8(data + i));
        WR64(ctx + 0x14, n + 1);
        if ((n & 63) == 63) sha1_block(ctx);
    }
}
static uint64_t k_XcSHAInit(struct cpu *c)
{
    static const uint32_t h0[5] = {0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u, 0xc3d2e1f0u};
    for (int i = 0; i < 5; i++) WR32(ARG(0) + 4 * i, h0[i]);
    WR64(ARG(0) + 0x14, 0);
    return 0;
}
static uint64_t k_XcSHAUpdate(struct cpu *c) { sha1_update(ARG(0), ARG(1), ARG(2)); return 0; }
static uint64_t k_XcSHAFinal(struct cpu *c)
{
    uint32_t ctx = ARG(0), out = ARG(1);
    uint64_t bits = RD64(ctx + 0x14) * 8;
    static uint32_t pad;
    if (!pad) pad = kalloc(72);
    WR8(pad, 0x80);
    for (uint32_t i = 1; i < 64; i++) WR8(pad + i, 0);
    sha1_update(ctx, pad, 1 + (uint32_t)((119 - (RD64(ctx + 0x14) & 63)) & 63));
    for (int i = 0; i < 8; i++) WR8(pad + 64 + i, (uint8_t)(bits >> (56 - 8 * i)));
    sha1_update(ctx, pad + 64, 8);
    for (int i = 0; i < 20; i++) WR8(out + i, (uint8_t)(RD32(ctx + (i & ~3)) >> (24 - 8 * (i & 3))));
    return 0;
}

static uint64_t k_RtlEqualString(struct cpu *c)
{
    uint32_t a = ARG(0), b = ARG(1), n = RD16(a);
    if (n != RD16(b)) return 0;
    const char *x = (const char *)g_mem + RD32(a + 4), *y = (const char *)g_mem + RD32(b + 4);
    return ARG(2) ? !_strnicmp(x, y, n) : !memcmp(x, y, n);
}
static uint64_t k_RtlCompareMemoryUlong(struct cpu *c) /* bytes from the start that equal the pattern */
{
    uint32_t a = ARG(0), n = ARG(1) & ~3u, k = 0;
    while (k < n && RD32(a + k) == ARG(2)) k += 4;
    return k;
}

static uint64_t k_RtlNtStatusToDosError(struct cpu *c)
{
    switch (ARG(0)) {
    case 0: return 0;
    case STATUS_OBJECT_NAME_NOT_FOUND: return 2;
    case STATUS_OBJECT_PATH_NOT_FOUND: return 3;
    case STATUS_OBJECT_NAME_COLLISION: return 183;
    case STATUS_END_OF_FILE: return 38;
    case STATUS_INVALID_HANDLE: return 6;
    case STATUS_NO_MEMORY: return 8;
    case STATUS_TIMEOUT: return 1460;
    default: return 317; /* ERROR_MR_MID_NOT_FOUND */
    }
}

static uint64_t k_DbgPrint(struct cpu *c) /* cdecl: the caller pops */
{
    const char *f = (const char *)g_mem + ARG(0);
    int n = 1;
    fputs("DbgPrint: ", stderr);
    for (; *f; f++) {
        if (*f != '%') { fputc(*f, stderr); continue; }
        char spec[16] = "%"; int k = 1;
        while (f[1] && strchr("0123456789-+ #.l", f[1]) && k < 14) spec[k++] = *++f;
        spec[k++] = *++f; spec[k] = 0;
        if (*f == 's') fputs((const char *)g_mem + ARG(n++), stderr);
        else if (*f == '%') fputc('%', stderr);
        else fprintf(stderr, spec, ARG(n++));
        if (!*f) break;
    }
    return 0;
}

static uint64_t k_XeLoadSection(struct cpu *c) { WR32(ARG(0) + 0x1c, RD32(ARG(0) + 0x1c) + 1); return STATUS_SUCCESS; } /* every section is loaded at start */
static uint64_t k_XeUnloadSection(struct cpu *c) { WR32(ARG(0) + 0x1c, RD32(ARG(0) + 0x1c) - 1); return STATUS_SUCCESS; }

static uint64_t k_nothing(struct cpu *c) { (void)c; return 0; } /* no PC counterpart: shutdown notify, cache size, FPU state, dashboard framebuffer, display mode (the window shows the frames) */

/* Device interrupts (only the GPU's, from D3D CMiniport_InitHardware) never fire on the PC: the render
   layer delivers what they would signal. Vector = level + 0x30 and IRQL = 27 - level follow the Xbox
   kernel's convention (unverified here; nothing reads them back). KINTERRUPT: ServiceRoutine 0,
   ServiceContext 4, Connected 0x10. */
static uint64_t k_HalGetInterruptVector(struct cpu *c) { WR8(ARG(1), 27 - ARG(0)); return ARG(0) + 0x30; }
static uint64_t k_KeInitializeInterrupt(struct cpu *c) { WR32(ARG(0), ARG(1)); WR32(ARG(0) + 4, ARG(2)); WR8(ARG(0) + 0x10, 0); return 0; }
static uint64_t k_KeConnectInterrupt(struct cpu *c) { WR8(ARG(0) + 0x10, 1); return 1; }
static uint64_t k_KeDisconnectInterrupt(struct cpu *c) { WR8(ARG(0) + 0x10, 0); return 1; }
/* HalReadWritePCISpace(Bus, Slot, Register, Buffer, Length, Write): there is no Xbox PCI device behind it on
   the PC (the only caller programs the GPU, D3D CMiniport_InitHardware); reads give zeros, writes are dropped */
static uint64_t k_HalReadWritePCISpace(struct cpu *c) { if (!ARG(5)) memset(g_mem + ARG(3), 0, ARG(4)); return 0; }
/* AvSendTVEncoderOption(RegisterBase, Option, Param, Result): only option 6 (AV capabilities, from D3D
   0x258b05) has an answer: the cable type in the low byte plus the factory AV region (setting 0x103). The
   SCART pack value 3 follows the XDK's AV_PACK numbering (unverified here). Other options drive the TV
   encoder chip, which the PC does not have. */
static uint64_t k_AvSendTVEncoderOption(struct cpu *c)
{
    if (ARG(1) == 6 && ARG(3)) WR32(ARG(3), 0x00800300u | 3);
    else if (ARG(3)) WR32(ARG(3), 0);
    return 0;
}
static uint64_t k_KeSynchronizeExecution(struct cpu *c) /* SynchronizeRoutine(SynchronizeContext), stdcall */
{
    uint32_t esp = c->esp, routine = ARG(1), ctx = ARG(2);
    c->esp -= 4; WR32(c->esp, ctx);
    c->esp -= 4; WR32(c->esp, 0);
    call_guest(c, routine);
    c->esp = esp;
    return c->eax & 0xff;
}

/* KDPC: Type 0 (19), Inserted 2, DeferredRoutine 0xc, DeferredContext 0x10, SystemArgument1/2 0x14/0x18.
   KTIMER: DISPATCHER_HEADER (Type 8/9, SignalState 4), DueTime 0x10, Dpc 0x20, Period 0x24. */
static void run_dpc(uint32_t dpc, uint32_t arg1, uint32_t arg2)
{
    struct gthread *saved = self;
    self = dpc_thread;
    struct cpu *c = &dpc_thread->c;
    uint32_t esp = c->esp;
    WR8(dpc + 2, 0);
    c->esp -= 4; WR32(c->esp, arg2);
    c->esp -= 4; WR32(c->esp, arg1);
    c->esp -= 4; WR32(c->esp, RD32(dpc + 0x10));
    c->esp -= 4; WR32(c->esp, dpc);
    c->esp -= 4; WR32(c->esp, 0);
    call_guest(c, RD32(dpc + 0xc)); /* DeferredRoutine(Dpc, DeferredContext, SystemArgument1, SystemArgument2), stdcall */
    c->esp = esp;
    self = saved;
}
/* a host event (the render layer's vertical blank) runs a guest thiscall routine at DISPATCH_LEVEL, like the
   DPC of a device interrupt */
void kernel_dpc_call(uint32_t func, uint32_t this_ptr)
{
    gil_enter();
    struct gthread *saved = self;
    self = dpc_thread;
    struct cpu *c = &dpc_thread->c;
    uint32_t esp = c->esp;
    c->ecx = this_ptr;
    c->esp -= 4; WR32(c->esp, 0);
    call_guest(c, func);
    c->esp = esp;
    self = saved;
    gil_leave();
}
static void CALLBACK dpc_work(PTP_CALLBACK_INSTANCE inst, void *dpc)
{
    (void)inst;
    gil_enter();
    if (RD8((uint32_t)(uintptr_t)dpc + 2)) run_dpc((uint32_t)(uintptr_t)dpc, RD32((uint32_t)(uintptr_t)dpc + 0x14), RD32((uint32_t)(uintptr_t)dpc + 0x18));
    gil_leave();
}
static void CALLBACK timer_fired(PTP_CALLBACK_INSTANCE inst, void *timer, PTP_TIMER tp)
{
    (void)inst; (void)tp;
    uint32_t t = (uint32_t)(uintptr_t)timer;
    gil_enter();
    if (trace) fprintf(stderr, "[%lu] timer %08x fires\n", GetCurrentThreadId(), t);
    WR32(t + 4, 1);
    SetEvent(obj_by_body(t)->h);
    if (!RD32(t + 0x24)) WR8(t + 3, 0); /* one-shot timers leave the timer queue */
    uint32_t dpc = RD32(t + 0x20);
    if (dpc) run_dpc(dpc, RD32(t + 0x10), RD32(t + 0x14));
    gil_leave();
}
static uint64_t k_KeInitializeDpc(struct cpu *c)
{
    uint32_t d = ARG(0);
    memset(g_mem + d, 0, 0x1c);
    WR16(d, 19); WR32(d + 0xc, ARG(1)); WR32(d + 0x10, ARG(2));
    return 0;
}
static uint64_t k_KeInsertQueueDpc(struct cpu *c)
{
    uint32_t d = ARG(0);
    if (RD8(d + 2)) return 0;
    WR8(d + 2, 1); WR32(d + 0x14, ARG(1)); WR32(d + 0x18, ARG(2));
    TrySubmitThreadpoolCallback(dpc_work, (void *)(uintptr_t)d, NULL);
    return 1;
}
static uint64_t k_KeRemoveQueueDpc(struct cpu *c) { uint32_t was = RD8(ARG(0) + 2); WR8(ARG(0) + 2, 0); return was; }
static uint64_t k_KeInitializeTimerEx(struct cpu *c)
{
    uint32_t t = ARG(0);
    memset(g_mem + t, 0, 0x28);
    WR8(t, 8 + (ARG(1) & 1)); WR8(t + 2, 0x28 / 4);
    WR32(t + 8, t + 8); WR32(t + 12, t + 8); /* empty wait list */
    return 0;
}
static PTP_TIMER timers[MAX_OBJ];
static uint64_t set_timer(uint32_t t, uint64_t due, uint32_t period, uint32_t dpc)
{
    struct obj *o = obj_by_body(t);
    PTP_TIMER *tp = &timers[o - objs];
    if (!*tp) *tp = CreateThreadpoolTimer(timer_fired, (void *)(uintptr_t)t, NULL);
    uint32_t was = RD8(t + 3);
    WR64(t + 0x10, due); WR32(t + 0x20, dpc); WR32(t + 0x24, period);
    WR8(t + 3, 1); WR32(t + 4, 0); ResetEvent(o->h);
    FILETIME ft; ft.dwLowDateTime = (DWORD)due; ft.dwHighDateTime = (DWORD)(due >> 32); /* same units as Windows */
    SetThreadpoolTimer(*tp, &ft, period, 0);
    return was;
}
static uint64_t k_KeSetTimer(struct cpu *c) { return set_timer(ARG(0), RD64(c->esp + 8), 0, ARG(3)); }
static uint64_t k_KeSetTimerEx(struct cpu *c) { return set_timer(ARG(0), RD64(c->esp + 8), ARG(3), ARG(4)); }
static uint64_t k_KeCancelTimer(struct cpu *c)
{
    uint32_t t = ARG(0), was = RD8(t + 3);
    struct obj *o = obj_by_body(t);
    if (timers[o - objs]) SetThreadpoolTimer(timers[o - objs], NULL, 0, 0);
    WR8(t + 3, 0);
    return was;
}

#define K(ord, name, nargs, fn) { ord, nargs, #name, fn }
static const struct { uint16_t ord; int16_t nargs; const char *name; kfn fn; } table[] = {
    /* nargs: dwords stdcall pops; -1 cdecl; -2 fastcall (ecx/edx, nothing on the stack) */
    K(1, AvGetSavedDataAddress, 0, k_nothing), K(2, AvSendTVEncoderOption, 4, k_AvSendTVEncoderOption), K(3, AvSetDisplayMode, 6, k_nothing),
    K(4, AvSetSavedDataAddress, 1, k_nothing), K(8, DbgPrint, -1, k_DbgPrint), K(15, ExAllocatePoolWithTag, 2, k_ExAllocatePoolWithTag),
    K(17, ExFreePool, 1, k_ExFreePool), K(23, ExQueryPoolBlockSize, 1, k_ExQueryPoolBlockSize),
    K(24, ExQueryNonVolatileSetting, 5, k_ExQueryNonVolatileSetting), K(37, FscSetCacheSize, 1, k_nothing),
    K(44, HalGetInterruptVector, 2, k_HalGetInterruptVector), K(46, HalReadWritePCISpace, 6, k_HalReadWritePCISpace), K(47, HalRegisterShutdownNotification, 2, k_nothing),
    K(49, HalReturnToFirmware, 1, k_HalReturnToFirmware), K(65, IoCreateDevice, 6, NULL), K(67, IoCreateSymbolicLink, 2, k_IoCreateSymbolicLink),
    K(69, IoDeleteSymbolicLink, 1, k_IoDeleteSymbolicLink), K(74, IoInvalidDeviceRequest, 2, NULL), K(81, IoStartNextPacket, 1, NULL),
    K(83, IoStartPacket, 3, NULL), K(87, IofCompleteRequest, -2, NULL), K(91, IoDismountVolumeByName, 1, NULL),
    K(95, KeBugCheck, 1, NULL), K(97, KeCancelTimer, 1, k_KeCancelTimer), K(98, KeConnectInterrupt, 1, k_KeConnectInterrupt),
    K(99, KeDelayExecutionThread, 3, k_KeDelayExecutionThread), K(100, KeDisconnectInterrupt, 1, k_KeDisconnectInterrupt),
    K(107, KeInitializeDpc, 3, k_KeInitializeDpc), K(109, KeInitializeInterrupt, 7, k_KeInitializeInterrupt), K(113, KeInitializeTimerEx, 2, k_KeInitializeTimerEx),
    K(119, KeInsertQueueDpc, 3, k_KeInsertQueueDpc), K(124, KeQueryBasePriorityThread, 1, k_KeQueryBasePriorityThread),
    K(125, KeQueryInterruptTime, 0, k_KeQueryInterruptTime), K(128, KeQuerySystemTime, 1, k_KeQuerySystemTime),
    K(129, KeRaiseIrqlToDpcLevel, 0, k_KeRaiseIrqlToDpcLevel), K(137, KeRemoveQueueDpc, 1, k_KeRemoveQueueDpc),
    K(139, KeRestoreFloatingPointState, 1, k_nothing), K(142, KeSaveFloatingPointState, 1, k_nothing),
    K(143, KeSetBasePriorityThread, 2, k_KeSetBasePriorityThread), K(145, KeSetEvent, 3, k_KeSetEvent),
    K(149, KeSetTimer, 4, k_KeSetTimer), K(150, KeSetTimerEx, 5, k_KeSetTimerEx), K(151, KeStallExecutionProcessor, 1, k_KeStallExecutionProcessor),
    K(153, KeSynchronizeExecution, 3, k_KeSynchronizeExecution), K(158, KeWaitForMultipleObjects, 8, k_KeWaitForMultipleObjects),
    K(159, KeWaitForSingleObject, 5, k_KeWaitForSingleObject), K(160, KfRaiseIrql, -2, k_KfRaiseIrql), K(161, KfLowerIrql, -2, k_KfLowerIrql),
    K(165, MmAllocateContiguousMemory, 1, k_MmAllocateContiguousMemory), K(166, MmAllocateContiguousMemoryEx, 5, k_MmAllocateContiguousMemoryEx),
    K(168, MmClaimGpuInstanceMemory, 2, k_MmClaimGpuInstanceMemory), K(171, MmFreeContiguousMemory, 1, k_MmFreeContiguousMemory),
    K(173, MmGetPhysicalAddress, 1, k_MmGetPhysicalAddress), K(175, MmLockUnlockBufferPages, 3, NULL),
    K(176, MmLockUnlockPhysicalPage, 2, NULL), K(178, MmPersistContiguousMemory, 3, k_MmPersistContiguousMemory),
    K(179, MmQueryAddressProtect, 1, k_MmQueryAddressProtect), K(180, MmQueryAllocationSize, 1, k_MmQueryAllocationSize),
    K(182, MmSetAddressProtect, 3, k_MmSetAddressProtect), K(184, NtAllocateVirtualMemory, 5, k_NtAllocateVirtualMemory),
    K(186, NtClearEvent, 1, k_NtClearEvent), K(187, NtClose, 1, k_NtClose), K(189, NtCreateEvent, 4, k_NtCreateEvent),
    K(190, NtCreateFile, 9, k_NtCreateFile), K(192, NtCreateMutant, 3, k_NtCreateMutant), K(196, NtDeviceIoControlFile, 10, NULL),
    K(198, NtFlushBuffersFile, 2, k_NtFlushBuffersFile), K(199, NtFreeVirtualMemory, 3, k_NtFreeVirtualMemory),
    K(200, NtFsControlFile, 10, NULL), K(202, NtOpenFile, 6, k_NtOpenFile), K(203, NtOpenSymbolicLinkObject, 2, k_NtOpenSymbolicLinkObject),
    K(205, NtPulseEvent, 2, k_NtPulseEvent), K(207, NtQueryDirectoryFile, 10, k_NtQueryDirectoryFile),
    K(210, NtQueryFullAttributesFile, 2, k_NtQueryFullAttributesFile), K(211, NtQueryInformationFile, 5, k_NtQueryInformationFile),
    K(215, NtQuerySymbolicLinkObject, 3, k_NtQuerySymbolicLinkObject), K(217, NtQueryVirtualMemory, 2, k_NtQueryVirtualMemory),
    K(218, NtQueryVolumeInformationFile, 5, k_NtQueryVolumeInformationFile), K(219, NtReadFile, 8, k_NtReadFile), K(221, NtReleaseMutant, 2, k_NtReleaseMutant),
    K(224, NtResumeThread, 2, k_NtResumeThread), K(225, NtSetEvent, 2, k_NtSetEvent), K(226, NtSetInformationFile, 5, k_NtSetInformationFile),
    K(233, NtWaitForSingleObject, 3, k_NtWaitForSingleObject), K(234, NtWaitForSingleObjectEx, 4, k_NtWaitForSingleObjectEx),
    K(236, NtWriteFile, 8, k_NtWriteFile), K(246, ObReferenceObjectByHandle, 3, k_ObReferenceObjectByHandle),
    K(250, ObfDereferenceObject, -2, k_ObfDereferenceObject), K(255, PsCreateSystemThreadEx, 10, k_PsCreateSystemThreadEx),
    K(258, PsTerminateSystemThread, 1, k_PsTerminateSystemThread), K(269, RtlCompareMemoryUlong, 3, k_RtlCompareMemoryUlong),
    K(277, RtlEnterCriticalSection, 1, k_RtlEnterCriticalSection), K(279, RtlEqualString, 3, k_RtlEqualString),
    K(289, RtlInitAnsiString, 2, k_RtlInitAnsiString), K(291, RtlInitializeCriticalSection, 1, k_RtlInitializeCriticalSection),
    K(294, RtlLeaveCriticalSection, 1, k_RtlLeaveCriticalSection), K(301, RtlNtStatusToDosError, 1, k_RtlNtStatusToDosError),
    K(302, RtlRaiseException, 1, NULL), K(304, RtlTimeFieldsToTime, 2, NULL), K(305, RtlTimeToTimeFields, 2, NULL),
    K(312, RtlUnwind, 4, NULL), K(327, XeLoadSection, 1, k_XeLoadSection), K(328, XeUnloadSection, 1, k_XeUnloadSection),
    K(335, XcSHAInit, 1, k_XcSHAInit), K(336, XcSHAUpdate, 3, k_XcSHAUpdate), K(337, XcSHAFinal, 2, k_XcSHAFinal), K(340, XcHMAC, 7, NULL),
    K(358, HalIsResetOrShutdownPending, 0, k_nothing), K(359, IoMarkIrpMustComplete, 1, NULL), K(360, HalInitiateShutdown, 0, NULL),
};

void kernel_wait_change(volatile long *v, long seen)
{
    gil_leave();
    while (*v == seen) WaitOnAddress(v, &seen, sizeof seen, INFINITE);
    gil_enter();
}

/* hand over to waiting threads once the running one has had its time slice (handing over at every backward
   jump let a waiting thread's busy loop cost the main thread a thread switch per loop iteration: the match
   ran at 14 fps); not inside a DPC or at raised IRQL, which the game uses as a lock */
#define TIME_SLICE_US 1000 /* shortcut: retain the host fairness interval until the console quantum is measured */
void kernel_preempt(void)
{
    static LONGLONG slice;
    static unsigned checks; /* the clock is read every 64th check: reading it each time cost 8% in a match */
    if (++checks & 63) return;
    if (!slice) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); slice = f.QuadPart * TIME_SLICE_US / 1000000; }
    if (!self || self == dpc_thread || RD8(self->kpcr + 0x24)) return;
    int expired = now_qpc() - gil_since >= slice;
    if ((expired || gil_recheck) && gil_release(!expired)) gil_enter();
}

void kernel_call(struct cpu *c, uint32_t ord)
{
    WR32(v_KeTickCount, GetTickCount());
    if (g_gil_waiting) kernel_preempt();
    for (size_t k = 0; k < sizeof table / sizeof *table; k++) {
        if (table[k].ord != ord) continue;
        if (!table[k].fn) {
            fprintf(stderr, "unimplemented kernel import %u %s, called from %08x (eax %08x ecx %08x edx %08x esp %08x)\n",
                    ord, table[k].name, RD32(c->esp), c->eax, c->ecx, c->edx, c->esp);
            exit(4);
        }
        if (trace) fprintf(stderr, "[%lu] %s(%08x, %08x, %08x) from %08x\n", GetCurrentThreadId(), table[k].name, ARG(0), ARG(1), ARG(2), RD32(c->esp));
        uint64_t r = table[k].fn(c);
        c->eax = (uint32_t)r;
        c->edx = (uint32_t)(r >> 32);
        c->esp += 4 + (table[k].nargs > 0 ? 4 * table[k].nargs : 0);
        return;
    }
    fprintf(stderr, "call to kernel ordinal %u, which default.xbe does not import\n", ord);
    exit(4);
}

/* ---- guest functions the host provides instead of the recompiler (HOST_FUNCS in tools/recomp.py) ---- */

/* XAPI init: points GDT entry 1 at the kernel INIT section and saves the old entry at 0x308eb8,
   which the restore path (0x160664) skips while it is 0. A PC has no Xbox GDT: only `ret`. */
void f_0015cbd3(struct cpu *c) { c->esp += 4; }

static void delete_tree(const char *dir)
{
    char pat[MAX_PATH], sub[MAX_PATH];
    WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        snprintf(sub, sizeof sub, "%s\\%s", dir, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { delete_tree(sub); RemoveDirectoryA(sub); }
        else DeleteFileA(sub);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

/* XAPI FATX format: BOOL format(ANSI_STRING *volume, ULONG cluster_size), stdcall. The original writes
   a FATX superblock, FAT and root directory through the raw volume; a partition here is a host
   directory, so formatting empties it. */
void f_00160cdd(struct cpu *c)
{
    char name[MAX_PATH], path[MAX_PATH];
    ansi(ARG(0), name, sizeof name);
    uint32_t oa = kalloc(12), str = kalloc(8 + MAX_PATH); /* OBJECT_ATTRIBUTES {root, name} for host_path */
    WR32(str + 4, str + 8); WR16(str, (uint32_t)strlen(name)); strcpy((char *)g_mem + str + 8, name);
    WR32(oa + 4, str);
    int ok = host_path(oa, path);
    if (ok) delete_tree(path);
    if (trace) fprintf(stderr, "format %s -> %s\n", name, ok ? path : "(no host path)");
    c->eax = ok;
    c->esp += 4 + 8;
}
