/* PC Direct3D 8 render layer (render.h). The window lives on its own thread with its own message loop,
   because guest threads block in the game's own waits; the device is used only from the guest thread
   that owns the global lock. Guest surfaces become render-target textures; Present draws the surface
   last drawn to onto the back buffer. */
#include "render.h"
#include "kernel.h"
#include "d3d8_pc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static HWND wnd;
static void *dev; /* IDirect3DDevice8 */
static void *back, *back_depth;
#pragma comment(lib, "gdi32.lib")
static int in_scene;

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) { kernel_quit(); return 0; } /* the Xbox has no quit: the process ends between file writes */
    if (m == WM_SYSCOMMAND && (w & 0xfff0) == SC_KEYMENU) return 0; /* Left Alt is the right trigger: no window menu */
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI window_thread(void *arg)
{
    unsigned *size = arg;
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wnd_proc;
    wc.style = CS_HREDRAW | CS_VREDRAW; /* a resize erases the whole client area to the black background */
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); /* gdi32 */
    wc.lpszClassName = L"fifastreet";
    RegisterClassW(&wc);
    RECT r = {0, 0, (LONG)size[0], (LONG)size[1]};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    wnd = CreateWindowW(L"fifastreet", L"FIFA Street", WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT, CW_USEDEFAULT,
                        r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    SetEvent((HANDLE)(uintptr_t)size[2]);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    return 0;
}

static void check(HRESULT hr, const char *what)
{
    if (FAILED(hr)) { fprintf(stderr, "d3d8: %s failed: %08lx\n", what, (unsigned long)hr); exit(8); }
}

int render_init(unsigned width, unsigned height)
{
    static unsigned args[3];
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    /* the Xbox shows its 640x480 or 640x576 picture on a 4:3 screen, or with the dashboard's widescreen setting
       anamorphic on a 16:9 one: the window has that aspect and Present stretches the back buffer into it */
    args[0] = height * (g_widescreen ? 16 : 4) / (g_widescreen ? 9 : 3); args[1] = height; args[2] = (unsigned)(uintptr_t)ready;
    CloseHandle(CreateThread(NULL, 0, window_thread, args, 0, NULL));
    WaitForSingleObject(ready, INFINITE);
    CloseHandle(ready);
    if (!wnd) return 0;

    HMODULE lib = LoadLibraryW(L"d3d8.dll");
    void *(WINAPI *create)(UINT) = lib ? (void *(WINAPI *)(UINT))GetProcAddress(lib, "Direct3DCreate8") : NULL;
    void *d3d = create ? create(D3D_SDK_VERSION8) : NULL;
    if (!d3d) { fprintf(stderr, "d3d8: Direct3DCreate8 not available\n"); return 0; }
    D3DPRESENT_PARAMETERS8 pp = {0};
    pp.BackBufferWidth = width; pp.BackBufferHeight = height;
    pp.BackBufferFormat = D3DFMT_X8R8G8B8; pp.BackBufferCount = 1;
    pp.SwapEffect = D3DSWAPEFFECT_DISCARD; pp.hDeviceWindow = wnd; pp.Windowed = TRUE;
    pp.EnableAutoDepthStencil = TRUE; pp.AutoDepthStencilFormat = D3DFMT_D24S8;
    /* the guest's x87 code needs its own precision: D3D must not switch the FPU to single precision */
    HRESULT hr = D3D8CALL(d3d, HRESULT, D3D_CreateDevice, (void *, UINT, DWORD, HWND, DWORD, D3DPRESENT_PARAMETERS8 *, void **),
                          0, D3DDEVTYPE_HAL, wnd, D3DCREATE_FPU_PRESERVE | D3DCREATE_HARDWARE_VERTEXPROCESSING, &pp, &dev);
    check(hr, "CreateDevice");
    D3DCAPS8 caps;
    check(D3D8CALL(dev, HRESULT, DEV_GetDeviceCaps, (void *, D3DCAPS8 *), &caps), "GetDeviceCaps");
    fprintf(stderr, "d3d8: hardware vs %x with %lu constants, ps %x\n", (unsigned)(caps.VertexShaderVersion & 0xffff),
            (unsigned long)caps.MaxVertexShaderConst, (unsigned)(caps.PixelShaderVersion & 0xffff));
    if (caps.MaxVertexShaderConst < 96 || (caps.VertexShaderVersion & 0xffff) < 0x101) {
        /* no vs.1.1 with 96 constants in hardware: D3D8's software vertex pipeline has them */
        D3D8CALL0(dev, ULONG, UNK_Release);
        hr = D3D8CALL(d3d, HRESULT, D3D_CreateDevice, (void *, UINT, DWORD, HWND, DWORD, D3DPRESENT_PARAMETERS8 *, void **),
                      0, D3DDEVTYPE_HAL, wnd, D3DCREATE_FPU_PRESERVE | D3DCREATE_SOFTWARE_VERTEXPROCESSING, &pp, &dev);
        check(hr, "CreateDevice (software vertex processing)");
        fprintf(stderr, "d3d8: software vertex processing\n");
    }
    if ((caps.PixelShaderVersion & 0xffff) < 0x101) { fprintf(stderr, "d3d8: ps.1.1 is needed\n"); exit(8); }
    check(D3D8CALL(dev, HRESULT, DEV_GetRenderTarget, (void *, void **), &back), "GetRenderTarget");
    check(D3D8CALL(dev, HRESULT, DEV_GetDepthStencilSurface, (void *, void **), &back_depth), "GetDepthStencilSurface");
    return 1;
}

static void scene(void)
{
    if (!in_scene) { D3D8CALL0(dev, HRESULT, DEV_BeginScene); in_scene = 1; }
}

/* ---- render targets: guest surfaces by address ------------------------------------------------------------ */
struct target { uint32_t addr; unsigned w, h; void *tex, *surf; };
static struct target targets[64], zetas[16];
static struct target *cur, *cur_z, *shown;

static struct target *find(struct target *list, unsigned n, uint32_t addr, unsigned w, unsigned h, int depth)
{
    struct target *slot = NULL;
    for (unsigned i = 0; i < n; i++) {
        if (list[i].surf && list[i].addr == addr) {
            /* a smaller clip on the same surface (the player editor's head view clips the 1280x576 surface to
               1164x476 and back every frame; recreating it then cleared the scene) */
            if (list[i].w >= w && list[i].h >= h) return &list[i];
            D3D8CALL0(list[i].surf, ULONG, UNK_Release);
            if (list[i].tex) D3D8CALL0(list[i].tex, ULONG, UNK_Release);
            memset(&list[i], 0, sizeof list[i]);
        }
        if (!list[i].surf && !slot) slot = &list[i];
    }
    if (!slot) { fprintf(stderr, "d3d8: too many surfaces\n"); exit(9); }
    if (getenv("FS_GPU_LOG")) fprintf(stderr, "new surface %08x %ux%u%s\n", addr, w, h, depth ? " depth" : "");
    if (depth)
        check(D3D8CALL(dev, HRESULT, DEV_CreateDepthStencilSurface, (void *, UINT, UINT, DWORD, DWORD, void **),
                       w, h, D3DFMT_D24S8, 0, &slot->surf), "CreateDepthStencilSurface");
    else {
        check(D3D8CALL(dev, HRESULT, DEV_CreateTexture, (void *, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **),
                       w, h, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &slot->tex), "CreateTexture (target)");
        check(D3D8CALL(slot->tex, HRESULT, TEX_GetSurfaceLevel, (void *, UINT, void **), 0, &slot->surf), "GetSurfaceLevel");
    }
    slot->addr = addr; slot->w = w; slot->h = h;
    return slot;
}

void render_target(uint32_t color, uint32_t zeta, unsigned x, unsigned y, unsigned w, unsigned h)
{
    if (!dev) return;
    static D3DVIEWPORT8 last;
    D3DVIEWPORT8 vp = {x, y, w, h, 0, 1};
    struct target *t = find(targets, 64, color, x + w, y + h, 0), *z = zeta ? find(zetas, 16, zeta, x + w, y + h, 1) : NULL;
    if (t == cur && z == cur_z) {
        if (memcmp(&vp, &last, sizeof vp)) D3D8CALL(dev, HRESULT, DEV_SetViewport, (void *, const D3DVIEWPORT8 *), &vp);
        last = vp;
        return;
    }
    for (unsigned i = 0; i < 4; i++) D3D8CALL(dev, HRESULT, DEV_SetTexture, (void *, DWORD, void *), i, NULL); /* may be bound as a texture */
    check(D3D8CALL(dev, HRESULT, DEV_SetRenderTarget, (void *, void *, void *), t->surf, z ? z->surf : NULL), "SetRenderTarget");
    cur = t; cur_z = z;
    D3D8CALL(dev, HRESULT, DEV_SetViewport, (void *, const D3DVIEWPORT8 *), &vp);
    last = vp;
}

int render_is_target(uint32_t addr)
{
    for (unsigned i = 0; i < 64; i++) if (targets[i].surf && targets[i].addr == addr) return 1;
    return 0;
}

void render_clear(int color, uint32_t argb, int z, float depth, int stencil, unsigned stencil_value, const unsigned *rect)
{
    if (!cur) return;
    DWORD flags = (color ? D3DCLEAR_TARGET : 0) | (z && cur_z ? D3DCLEAR_ZBUFFER : 0) | (stencil && cur_z ? D3DCLEAR_STENCIL : 0);
    if (!flags) return;
    if (getenv("FS_GPU_LOG")) fprintf(stderr, "clear %08x flags %lx argb %08x\n", cur->addr, flags, argb);
    scene();
    LONG r[4] = {0};
    if (rect) { r[0] = (LONG)rect[0]; r[1] = (LONG)rect[1]; r[2] = (LONG)rect[2]; r[3] = (LONG)rect[3]; } /* D3DRECT */
    D3D8CALL(dev, HRESULT, DEV_Clear, (void *, DWORD, const void *, DWORD, DWORD, float, DWORD), rect ? 1 : 0, rect ? r : NULL, flags, argb, depth, stencil_value);
    if (color) shown = cur;
}

/* ---- textures: decoded guest textures by address and content hash ---------------------------------------- */
struct texture { uint32_t addr, hash; unsigned w, h, format; void *tex; };
static struct texture textures[1024];
static unsigned next_texture;

static struct texture *lookup(uint32_t addr)
{
    for (unsigned i = 0; i < 1024; i++) if (textures[i].tex && textures[i].addr == addr) return &textures[i];
    return NULL;
}

int render_texture_known(uint32_t addr, uint32_t hash)
{
    struct texture *t = lookup(addr);
    return t && t->hash == hash;
}

static void *texture(const struct render_tex *r)
{
    for (unsigned i = 0; i < 64; i++) if (targets[i].surf && targets[i].addr == r->addr) return targets[i].tex;
    struct texture *t = lookup(r->addr);
    if (t && t->hash == r->hash) return t->tex;
    if (!r->data) return t ? t->tex : NULL;
    static const DWORD FMT[4] = {D3DFMT_A8R8G8B8, D3DFMT_DXT1, D3DFMT_DXT3, D3DFMT_DXT5};
    if (t && (t->w != r->w || t->h != r->h || t->format != r->format)) { D3D8CALL0(t->tex, ULONG, UNK_Release); t->tex = NULL; }
    if (!t) { /* shortcut: round-robin eviction of 1024 slots, upgrade to LRU when textures thrash */
        t = &textures[next_texture++ & 1023];
        if (t->tex) D3D8CALL0(t->tex, ULONG, UNK_Release);
        memset(t, 0, sizeof *t);
    }
    if (!t->tex && FAILED(D3D8CALL(dev, HRESULT, DEV_CreateTexture, (void *, UINT, UINT, UINT, DWORD, DWORD, DWORD, void **),
                                   r->w, r->h, 1, 0, FMT[r->format], D3DPOOL_MANAGED, &t->tex))) {
        fprintf(stderr, "d3d8: texture %ux%u format %u failed\n", r->w, r->h, r->format);
        return NULL;
    }
    D3DLOCKED_RECT8 lr;
    check(D3D8CALL(t->tex, HRESULT, TEX_LockRect, (void *, UINT, D3DLOCKED_RECT8 *, const RECT *, DWORD), 0, &lr, NULL, 0), "LockRect");
    unsigned rows = r->format == RENDER_ARGB8 ? r->h : (r->h + 3) / 4;
    unsigned row = r->format == RENDER_ARGB8 ? r->w * 4 : (r->w + 3) / 4 * (r->format == RENDER_DXT1 ? 8 : 16);
    for (unsigned y = 0; y < rows; y++) memcpy((uint8_t *)lr.pBits + (size_t)y * lr.Pitch, (const uint8_t *)r->data + (size_t)y * row, row);
    D3D8CALL(t->tex, HRESULT, TEX_UnlockRect, (void *, UINT), 0);
    t->addr = r->addr; t->hash = r->hash; t->w = r->w; t->h = r->h; t->format = r->format;
    return t->tex;
}

/* ---- shaders: created once per distinct token stream ------------------------------------------------------ */
struct shader { uint32_t *tokens; DWORD handle; unsigned inputs; }; /* inputs: bit a = the vertex shader reads v[a] */
static struct shader shaders[2][4096];

static unsigned length(const uint32_t *t)
{
    unsigned n = 0;
    while (t[n] != D3DSHADER_END) n++;
    return n + 1;
}

static DWORD shader(const uint32_t *tokens, int pixel, unsigned *inputs)
{
    unsigned n = length(tokens);
    uint32_t h = 2166136261u;
    for (unsigned i = 0; i < n; i++) h = (h ^ tokens[i]) * 16777619u;
    struct shader *s = shaders[pixel];
    unsigned i = h & 4095;
    for (; s[i].tokens; i = (i + 1) & 4095)
        if (!memcmp(s[i].tokens, tokens, n * 4) && length(s[i].tokens) == n) { if (inputs) *inputs = s[i].inputs; return s[i].handle; }
    DWORD handle = 0;
    unsigned in = 0;
    HRESULT hr;
    if (pixel) hr = D3D8CALL(dev, HRESULT, DEV_CreatePixelShader, (void *, const DWORD *, DWORD *), (const DWORD *)tokens, &handle);
    else {
        /* the stream holds only the registers the program reads, in register order (vs.1.1 source parameters:
           bit 31 set, type in bits 28..30, register number in the low bits) */
        static DWORD decl[18];
        unsigned k = 0;
        for (unsigned j = 1; j + 1 < n; j++)
            if ((tokens[j] & D3DSP_PARAM) && (tokens[j] >> 28 & 7) == D3DSPR_INPUT) in |= 1u << (tokens[j] & 15);
        if (!in) in = 1;
        decl[k++] = D3DVSD_STREAM8(0);
        for (unsigned a = 0; a < 16; a++) if (in >> a & 1) decl[k++] = D3DVSD_REG8(a, D3DVSDT_FLOAT4);
        decl[k] = D3DVSD_END8;
        hr = D3D8CALL(dev, HRESULT, DEV_CreateVertexShader, (void *, const DWORD *, const DWORD *, DWORD *, DWORD), decl, (const DWORD *)tokens, &handle, 0);
    }
    if (FAILED(hr)) {
        fprintf(stderr, "d3d8: Create%sShader failed: %08lx; tokens:", pixel ? "Pixel" : "Vertex", (unsigned long)hr);
        for (unsigned k = 0; k < n; k++) fprintf(stderr, " %08x", tokens[k]);
        fprintf(stderr, "\n");
        exit(9);
    }
    s[i].tokens = malloc(n * 4);
    memcpy(s[i].tokens, tokens, n * 4);
    s[i].handle = handle;
    s[i].inputs = in;
    if (inputs) *inputs = in;
    return handle;
}

/* ---- draws ------------------------------------------------------------------------------------------------ */
static DWORD last_vs, last_ps; /* shaders and constants the device has; Present sets its own shaders */
static float last_vc[96 * 4], last_pc[8 * 4];
static int consts_set;
void render_draw(const uint32_t *vs, const uint32_t *ps, const float *vs_consts, const float *ps_consts,
                 const struct render_tex tex[4], const uint32_t *states, int d3d_primitive,
                 const float *verts, unsigned nverts, const uint16_t *index, unsigned nindex)
{
    if (!cur || !nverts) return;
    scene();
    /* the runtime validates every shader and constant call: repeat calls with the same values are skipped */
    unsigned in;
    DWORD hv = shader(vs, 0, &in), hp = shader(ps, 1, NULL);
    if (hv != last_vs) { D3D8CALL(dev, HRESULT, DEV_SetVertexShader, (void *, DWORD), hv); last_vs = hv; }
    if (hp != last_ps) { D3D8CALL(dev, HRESULT, DEV_SetPixelShader, (void *, DWORD), hp); last_ps = hp; }
    if (!consts_set || memcmp(last_vc, vs_consts, sizeof last_vc)) {
        D3D8CALL(dev, HRESULT, DEV_SetVertexShaderConstant, (void *, DWORD, const void *, DWORD), 0, vs_consts, 96);
        memcpy(last_vc, vs_consts, sizeof last_vc);
    }
    if (!consts_set || memcmp(last_pc, ps_consts, sizeof last_pc)) {
        D3D8CALL(dev, HRESULT, DEV_SetPixelShaderConstant, (void *, DWORD, const void *, DWORD), 0, ps_consts, 8);
        memcpy(last_pc, ps_consts, sizeof last_pc);
    }
    consts_set = 1;
    for (unsigned i = 0; i < 4; i++) {
        D3D8CALL(dev, HRESULT, DEV_SetTexture, (void *, DWORD, void *), i, tex[i].addr ? texture(&tex[i]) : NULL);
        if (!tex[i].addr) continue;
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), i, D3DTSS_ADDRESSU, tex[i].address_u);
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), i, D3DTSS_ADDRESSV, tex[i].address_v);
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), i, D3DTSS_MAGFILTER, tex[i].filter);
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), i, D3DTSS_MINFILTER, tex[i].filter);
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), i, D3DTSS_TEXTURETRANSFORMFLAGS,
                 tex[i].projected ? D3DTTFF_PROJECTED | D3DTTFF_COUNT3 : 0);
    }
    for (; states[0]; states += 2) D3D8CALL(dev, HRESULT, DEV_SetRenderState, (void *, DWORD, DWORD), states[0], states[1]);
    unsigned per = d3d_primitive == D3DPT_TRIANGLELIST ? 3 : d3d_primitive == D3DPT_LINELIST ? 2 : 1;
    /* the vertices the draw uses, with only the registers the program reads (the runtime copies the stream of a UP
       draw from MinVertexIndex on) */
    unsigned lo = 0, hi = nverts - 1, na = 0, attr[16];
    if (index) { lo = 0xffff; hi = 0; for (unsigned i = 0; i < nindex; i++) { if (index[i] < lo) lo = index[i]; if (index[i] > hi) hi = index[i]; } }
    if (lo > hi) return;
    for (unsigned a = 0; a < 16; a++) if (in >> a & 1) attr[na++] = a;
    static float *packed;
    static size_t cap;
    if (cap < (size_t)(hi + 1) * na * 4) { free(packed); cap = (size_t)(hi + 1) * na * 4; packed = malloc(cap * sizeof *packed); }
    if (!packed) { fprintf(stderr, "d3d8: out of memory for vertices\n"); exit(9); }
    for (unsigned v = lo; v <= hi; v++)
        for (unsigned k = 0; k < na; k++) memcpy(packed + ((size_t)v * na + k) * 4, verts + (size_t)v * 64 + attr[k] * 4, 16);
    HRESULT hr = index
        ? D3D8CALL(dev, HRESULT, DEV_DrawIndexedPrimitiveUP, (void *, DWORD, UINT, UINT, UINT, const void *, DWORD, const void *, UINT),
                   d3d_primitive, lo, hi - lo + 1, nindex / per, index, D3DFMT_INDEX16, packed, na * 16)
        : D3D8CALL(dev, HRESULT, DEV_DrawPrimitiveUP, (void *, DWORD, UINT, const void *, UINT),
                   d3d_primitive, nverts / per, packed, na * 16);
    if (FAILED(hr)) fprintf(stderr, "d3d8: DrawPrimitiveUP failed: %08lx\n", (unsigned long)hr);
    shown = cur;
}

/* Present: the surface last drawn to, as a screen quad on the back buffer (fixed function) */
/* FS_GRAB=n: the back buffer of every n-th frame as grab_<frame>.ppm, independent of how the desktop shows
   the window */
static void grab(void)
{
    static int frame, at = -1;
    if (at < 0) at = getenv("FS_GRAB") ? atoi(getenv("FS_GRAB")) : 0;
    if (!at || ++frame % at) return;
    void *img = NULL;
    D3DSURFACE_DESC8 d;
    D3DLOCKED_RECT8 lr;
    D3D8CALL(back, HRESULT, SURF_GetDesc, (void *, D3DSURFACE_DESC8 *), &d);
    if (FAILED(D3D8CALL(dev, HRESULT, DEV_CreateImageSurface, (void *, UINT, UINT, DWORD, void **), d.Width, d.Height, d.Format, &img)) ||
        FAILED(D3D8CALL(dev, HRESULT, DEV_CopyRects, (void *, void *, const RECT *, UINT, void *, const POINT *), back, NULL, 0, img, NULL)) ||
        FAILED(D3D8CALL(img, HRESULT, SURF_LockRect, (void *, D3DLOCKED_RECT8 *, const RECT *, DWORD), &lr, NULL, 0))) {
        fprintf(stderr, "d3d8: grab failed\n");
        if (img) D3D8CALL0(img, ULONG, UNK_Release);
        return;
    }
    char name[32];
    snprintf(name, sizeof name, "grab_%08d.ppm", frame);
    fprintf(stderr, "grab %d\n", frame); /* places the frame in the draw log */
    FILE *fp = fopen(name, "wb");
    if (fp) {
        fprintf(fp, "P6 %u %u 255\n", d.Width, d.Height);
        for (unsigned y = 0; y < d.Height; y++)
            for (unsigned x = 0; x < d.Width; x++) {
                uint32_t v = ((const uint32_t *)((const uint8_t *)lr.pBits + (size_t)y * lr.Pitch))[x]; /* X8R8G8B8 */
                fputc(v >> 16 & 255, fp); fputc(v >> 8 & 255, fp); fputc(v & 255, fp);
            }
        fclose(fp);
    }
    D3D8CALL0(img, HRESULT, SURF_UnlockRect);
    D3D8CALL0(img, ULONG, UNK_Release);
}

void render_present(void)
{
    if (!dev) return;
    if (shown) {
        scene();
        D3D8CALL(dev, HRESULT, DEV_SetRenderTarget, (void *, void *, void *), back, back_depth);
        cur = cur_z = NULL;
        D3DVIEWPORT8 vp = {0}, *pv = &vp;
        D3DSURFACE_DESC8 d;
        D3D8CALL(back, HRESULT, SURF_GetDesc, (void *, D3DSURFACE_DESC8 *), &d);
        vp.Width = d.Width; vp.Height = d.Height; vp.MaxZ = 1;
        D3D8CALL(dev, HRESULT, DEV_SetViewport, (void *, const D3DVIEWPORT8 *), pv);
        float w = (float)d.Width - 0.5f, h = (float)d.Height - 0.5f;
        float quad[4][6] = {{-0.5f, -0.5f, 0, 1, 0, 0}, {w, -0.5f, 0, 1, 1, 0}, {-0.5f, h, 0, 1, 0, 1}, {w, h, 0, 1, 1, 1}};
        D3D8CALL(dev, HRESULT, DEV_SetVertexShader, (void *, DWORD), D3DFVF_XYZRHW | D3DFVF_TEX1);
        D3D8CALL(dev, HRESULT, DEV_SetPixelShader, (void *, DWORD), 0);
        last_vs = last_ps = 0;
        D3D8CALL(dev, HRESULT, DEV_SetTexture, (void *, DWORD, void *), 0, shown->tex);
        for (unsigned i = 1; i < 4; i++) D3D8CALL(dev, HRESULT, DEV_SetTexture, (void *, DWORD, void *), i, NULL);
        static const DWORD tss[][2] = {{D3DTSS_COLOROP, D3DTOP_SELECTARG1}, {D3DTSS_COLORARG1, D3DTA_TEXTURE},
                                       {D3DTSS_ALPHAOP, D3DTOP_SELECTARG1}, {D3DTSS_ALPHAARG1, D3DTA_TEXTURE}, {D3DTSS_MAGFILTER, D3DTEXF_LINEAR},
                                       {D3DTSS_MINFILTER, D3DTEXF_LINEAR}, {D3DTSS_ADDRESSU, D3DTADDRESS_CLAMP},
                                       {D3DTSS_ADDRESSV, D3DTADDRESS_CLAMP}};
        for (unsigned i = 0; i < sizeof tss / sizeof *tss; i++)
            D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), 0, tss[i][0], tss[i][1]);
        D3D8CALL(dev, HRESULT, DEV_SetTextureStageState, (void *, DWORD, DWORD, DWORD), 1, D3DTSS_COLOROP, D3DTOP_DISABLE);
        static const DWORD rs[][2] = {{D3DRS_ZENABLE, 0}, {D3DRS_ALPHABLENDENABLE, 0}, {D3DRS_ALPHATESTENABLE, 0},
                                      {D3DRS_CULLMODE, D3DCULL_NONE}, {D3DRS_STENCILENABLE, 0}, {D3DRS_FOGENABLE, 0},
                                      {D3DRS_LIGHTING, 0}, {D3DRS_COLORWRITEENABLE, 15}};
        for (unsigned i = 0; i < sizeof rs / sizeof *rs; i++)
            D3D8CALL(dev, HRESULT, DEV_SetRenderState, (void *, DWORD, DWORD), rs[i][0], rs[i][1]);
        static int fails;
        HRESULT hq = D3D8CALL(dev, HRESULT, DEV_DrawPrimitiveUP, (void *, DWORD, UINT, const void *, UINT), D3DPT_TRIANGLESTRIP, 2, quad, sizeof quad[0]);
        if (FAILED(hq) && fails++ < 3) fprintf(stderr, "d3d8: present quad failed: %08lx\n", (unsigned long)hq);
    }
    if (in_scene) { D3D8CALL0(dev, HRESULT, DEV_EndScene); in_scene = 0; }
    grab();
    /* the picture keeps its 4:3 (16:9) shape in a resized window; the rest of the client area is the black background */
    RECT c, r;
    GetClientRect(wnd, &c);
    LONG ax = g_widescreen ? 16 : 4, ay = g_widescreen ? 9 : 3;
    LONG w = c.right, h = c.bottom, fw = h * ax / ay < w ? h * ax / ay : w, fh = fw * ay / ax;
    r.left = (w - fw) / 2; r.top = (h - fh) / 2; r.right = r.left + fw; r.bottom = r.top + fh;
    D3D8CALL(dev, HRESULT, DEV_Present, (void *, const RECT *, const RECT *, HWND, const void *), NULL, fw > 0 ? &r : NULL, NULL, NULL);
}
