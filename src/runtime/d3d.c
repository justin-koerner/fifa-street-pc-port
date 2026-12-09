/* Host render layer for the statically linked XDK Direct3D 8 library (docs/runtime.md).
   The recompiler routes every function of the D3D, DSOUND and XPP (input) sections here (lib_call;
   sound.c and input.c have the DSOUND and XPP host functions). Most of the library is
   plain bookkeeping (resource headers, render-state shadows, device fields) and runs as the translated
   original (o_XXXXXXXX). The host replaces what touches the NV2A GPU (registers, push-buffer kickoff,
   fences, interrupts) and the entry points that hand work to the GPU (draws, clears, swaps); the table
   lists those with the bytes each pops (checked against `ret N` in the binary). */
#include "kernel.h"
#include "gen.h"
#include "render.h"
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>

#define ARG(n) RD32(c->esp + 4 + 4 * (n))

extern const struct guest_func g_lib_orig[];
extern const unsigned g_nlib_orig;

static int trace = -1;

/* CMiniport (this = device + 0x1c28) keeps the NV2A register base at [this]; 0x259da1 sets it to
   0xFD000000 and enables PCI bus mastering and two interrupt sources. The host hands the miniport a
   block of guest memory instead: register and instance-memory writes made through the base land there
   and nothing reads them (the PC renderer works from the library's own state, not from NV2A objects). */
#define NV2A_WINDOW 0x01000000u
static void miniport_map_registers(struct cpu *c)
{
    static uint32_t sink;
    if (!sink) sink = mem_alloc(NV2A_WINDOW, 0x1000);
    WR32(c->ecx, sink);
    c->eax = 1;
}

/* CMiniport 0x25a0e1 (thiscall, 1 arg): waits until the NV2A graphics engine is idle with its FIFO
   stopped, hands back the old value of register 0x3220 and clears it. No GPU: idle at once. */
static void miniport_wait_idle(struct cpu *c) { WR32(ARG(0), 0); }

/* CDevice flag 0x2000 (device + 8) is the library's own no-hardware mode: CDevice_KickOff 0x251c50 then
   never touches the GPU, sets GET = PUT on a stand-in control block (0x260de0) and marks every fence as
   reached, so push-buffer space and fence waits resolve at once. The library sets it only in KickOff
   (when the never-written global 0x260e30 is set); the host sets it before the original CreateDevice. */
#define G_PDEVICE 0x002612d8u
#define DEVICE 0x002612e0u
/* Vertical blank: on the Xbox the GPU interrupt's DPC runs the miniport's handler 0x259430 (thiscall,
   miniport = device + 0x1c28) once per field: vblank count, due flips, the VerticalBlankEvent
   (device + 0x1dbc) the library's BlockUntilVerticalBlank waits on, and the game's vblank callback.
   The host calls that same handler from a timer thread at the display rate. */
#define MINIPORT (DEVICE + 0x1c28)
static DWORD WINAPI vblank_thread(void *arg)
{
    unsigned hz = (unsigned)(uintptr_t)arg;
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    LARGE_INTEGER freq, now, next;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&next);
    for (;;) {
        next.QuadPart += freq.QuadPart / hz;
        QueryPerformanceCounter(&now);
        if (now.QuadPart < next.QuadPart) {
            LARGE_INTEGER due = {.QuadPart = -(LONGLONG)((next.QuadPart - now.QuadPart) * 10000000 / freq.QuadPart)};
            SetWaitableTimer(timer, &due, 0, NULL, NULL, FALSE);
            WaitForSingleObject(timer, INFINITE);
        }
        kernel_dpc_call(0x00259430u, MINIPORT);
    }
}

static void create_device(struct cpu *c)
{
    /* D3DPRESENT_PARAMETERS: BackBufferWidth 0, BackBufferHeight 4, FullScreen_RefreshRateInHz 0x2c (the game
       passes 60 or 0 = the AV mode's default, which is 50 Hz in the PAL region the kernel shim reports) */
    uint32_t pp = ARG(4), hz = RD32(pp + 0x2c) ? RD32(pp + 0x2c) : 50;
    if (!render_init(RD32(pp), RD32(pp + 4))) exit(8);
    WR32(DEVICE + 8, RD32(DEVICE + 8) | 0x2000);
    o_0025d120(c);
    if ((int32_t)c->eax >= 0) CloseHandle(CreateThread(NULL, 0, vblank_thread, (void *)(uintptr_t)hz, 0, NULL));
}

/* Clear(Count, pRects, Flags, Color, Z, Stencil); Xbox flags: target 0xf0 (R, G, B, A), Z-buffer 1, stencil 2 */
static void clear(struct cpu *c)
{
    uint32_t flags = ARG(2), z = ARG(4);
    float zf;
    memcpy(&zf, &z, 4);
    /* shortcut: clears the whole target; Count/pRects (partial clears) are ignored until a caller needs them */
    render_clear((flags & 0xf0) != 0, ARG(3), flags & 1, zf, (flags & 2) != 0, ARG(5));
}

/* Swap: the original keeps its bookkeeping (frame-buffer rotation, swap count, callbacks), then the host presents */
static void swap(struct cpu *c)
{
    o_0025dc30(c);
    render_present();
}

void xpp_refresh_devices(void);
void xpp_init_devices(struct cpu *c);
void xpp_input_open(struct cpu *c);
void xpp_input_close(struct cpu *c);
void xpp_input_get_capabilities(struct cpu *c);
void xpp_input_get_state(struct cpu *c);
void xpp_input_set_state(struct cpu *c);
void ds_create(struct cpu *c);
void ds_create_buffer(struct cpu *c);
void ds_create_sound_buffer(struct cpu *c);
void ds_download_effects_image(struct cpu *c);
void ds_get_status(struct cpu *c);
void ds_get_current_position(struct cpu *c);
void ds_ok(struct cpu *c);
static void xpp_get_devices(struct cpu *c) { xpp_refresh_devices(); o_00270579(c); }
static void xpp_get_device_changes(struct cpu *c) { xpp_refresh_devices(); o_0027059b(c); }

/* fn == NULL: logging stub that returns 0 (ponytail: until the entry point is implemented);
   pop < 0: fn runs the original itself, which pops its arguments */
struct entry { uint32_t addr; const char *name; int pop; void (*fn)(struct cpu *c); };
static const struct entry entries[] = {
    {0x00252cc0, "BlockOnFence", 4},
    {0x00253320, "CopyRects", 20},
    {0x00258e10, "Clear", 24, clear},
    {0x0025b110, "RunPushBuffer", 8},
    {0x0025cb10, "DrawVertices", 12},
    {0x0025cbb0, "DrawIndexedVertices", 12},
    {0x0025ce10, "SetVertexData2f", 12},
    {0x0025ce50, "SetVertexData4f", 20},
    {0x0025ceb0, "SetVertexDataColor", 8},
    {0x0025cf00, "Begin", 4},
    {0x0025cf40, "End", 0},
    {0x0025dc30, "Swap", -1, swap},
    {0x00259da1, "CMiniport_MapRegisters", 0, miniport_map_registers},
    {0x0025d120, "Direct3D_CreateDevice", -1, create_device},
    {0x0025a0e1, "CMiniport_WaitIdle", 4, miniport_wait_idle},
    {0x0026614b, "IDirectSound_Release", 4, ds_ok},
    {0x00266161, "IDirectSoundBuffer_Release", 4, ds_ok},
    {0x00266d6f, "IDirectSound_DownloadEffectsImage", 20, ds_download_effects_image},
    {0x00266d96, "IDirectSound_SetEffectData", 24, ds_ok},
    {0x00266dc0, "IDirectSound_SetMixBinHeadroom", 12, ds_ok},
    {0x00266de0, "IDirectSoundBuffer_SetEG", 8, ds_ok},
    {0x00266dfc, "IDirectSoundBuffer_SetFilter", 8, ds_ok},
    {0x00266e18, "IDirectSoundBuffer_SetMixBinVolumes", 8, ds_ok},
    {0x00266e34, "IDirectSoundBuffer_Play", 16, ds_ok},
    {0x00266e58, "IDirectSoundBuffer_Stop", 4, ds_ok},
    {0x00266e70, "IDirectSoundBuffer_StopEx", 16, ds_ok},
    {0x00266e94, "IDirectSoundBuffer_Pause", 8, ds_ok},
    {0x00266eb0, "IDirectSoundBuffer_SetLoopRegion", 12, ds_ok},
    {0x00266ed0, "IDirectSoundBuffer_GetStatus", 8, ds_get_status},
    {0x00266eec, "IDirectSoundBuffer_GetCurrentPosition", 12, ds_get_current_position},
    {0x00266f0c, "IDirectSoundBuffer_SetCurrentPosition", 8, ds_ok},
    {0x00266f28, "DirectSoundDoWork", 0, ds_ok},
    {0x0026731a, "IDirectSoundBuffer_SetFrequency", 8, ds_ok},
    {0x00267336, "IDirectSoundBuffer_SetMixBins", 8, ds_ok},
    {0x00267868, "IDirectSoundBuffer_SetBufferData", 12, ds_ok},
    {0x00267dfe, "IDirectSound_CreateSoundBuffer", 16, ds_create_sound_buffer},
    {0x00267e22, "IDirectSound_SetI3DL2Listener", 12, ds_ok},
    {0x00267fe8, "DirectSoundCreate", 12, ds_create},
    {0x0026802f, "DirectSoundCreateBuffer", 8, ds_create_buffer},
    {0x00270574, "XInitDevices", 8, xpp_init_devices},
    {0x00270579, "XGetDevices", -1, xpp_get_devices},
    {0x0027059b, "XGetDeviceChanges", -1, xpp_get_device_changes},
    {0x00270272, "XInputOpen", 16, xpp_input_open},
    {0x002702c8, "XInputClose", 4, xpp_input_close},
    {0x002702d4, "XInputGetCapabilities", 8, xpp_input_get_capabilities},
    {0x002704ac, "XInputGetState", 8, xpp_input_get_state},
    {0x0027051f, "XInputSetState", 8, xpp_input_set_state},
};

void lib_call(struct cpu *c, uint32_t addr)
{
    if (trace < 0) trace = getenv("XBOX_TRACE") != NULL;
    for (unsigned i = 0; i < sizeof entries / sizeof *entries; i++) {
        const struct entry *e = &entries[i];
        if (e->addr != addr) continue;
        if (trace) {
            fprintf(stderr, "d3d %s(", e->name);
            for (int k = 0; k < e->pop / 4; k++) fprintf(stderr, "%s%x", k ? " " : "", ARG(k));
            fprintf(stderr, ") from %08x\n", RD32(c->esp));
        }
        if (e->pop < 0) { e->fn(c); return; }
        if (e->fn) e->fn(c);
        else c->eax = 0;
        c->esp += 4 + e->pop;
        return;
    }
    unsigned lo = 0, hi = g_nlib_orig;
    while (lo < hi) {
        unsigned mid = (lo + hi) / 2;
        if (g_lib_orig[mid].va < addr) lo = mid + 1; else hi = mid;
    }
    if (lo == g_nlib_orig || g_lib_orig[lo].va != addr) {
        fprintf(stderr, "library function 0x%08x not translated, called from 0x%08x\n", addr, RD32(c->esp));
        exit(6);
    }
    if (trace) fprintf(stderr, "d3d original %08x from %08x\n", addr, RD32(c->esp));
    g_lib_orig[lo].fn(c);
}
