/* Direct3D 11 backend of the render abstraction layer (render.h): the bootstrap backend; Vulkan comes later.
   The window lives on its own thread with its own message loop, because guest threads block in the game's
   own waits; drawing happens from the guest thread that owns the global lock. */
#define COBJMACROS
#include "render.h"
#include <windows.h>
#include <d3d11.h>
#include <stdio.h>

static HWND wnd;
static IDXGISwapChain *swap;
static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;
static ID3D11RenderTargetView *rtv;
static ID3D11DepthStencilView *dsv;

static LRESULT CALLBACK wnd_proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_CLOSE) ExitProcess(0); /* shortcut: no orderly shutdown of the guest, upgrade when saves can be pending */
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI window_thread(void *arg)
{
    unsigned *size = arg;
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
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

int render_init(unsigned width, unsigned height)
{
    static unsigned args[3];
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    args[0] = width; args[1] = height; args[2] = (unsigned)(uintptr_t)ready;
    CloseHandle(CreateThread(NULL, 0, window_thread, args, 0, NULL));
    WaitForSingleObject(ready, INFINITE);
    CloseHandle(ready);
    if (!wnd) return 0;

    DXGI_SWAP_CHAIN_DESC sd = {0};
    sd.BufferDesc.Width = width;
    sd.BufferDesc.Height = height;
    sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.OutputWindow = wnd;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, NULL, 0, D3D11_SDK_VERSION,
                                               &sd, &swap, &dev, NULL, &ctx);
    if (FAILED(hr)) { fprintf(stderr, "D3D11CreateDeviceAndSwapChain failed: %08lx\n", hr); return 0; }

    ID3D11Texture2D *back = NULL, *depth = NULL;
    IDXGISwapChain_GetBuffer(swap, 0, &IID_ID3D11Texture2D, (void **)&back);
    ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)back, NULL, &rtv);
    ID3D11Texture2D_Release(back);
    D3D11_TEXTURE2D_DESC dd = {0};
    dd.Width = width; dd.Height = height; dd.MipLevels = 1; dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT; dd.SampleDesc.Count = 1;
    dd.Usage = D3D11_USAGE_DEFAULT; dd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ID3D11Device_CreateTexture2D(dev, &dd, NULL, &depth);
    ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)depth, NULL, &dsv);
    ID3D11Texture2D_Release(depth);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
    return 1;
}

void render_clear(int target, uint32_t color, int zbuffer, float z, int stencil, unsigned stencil_value)
{
    if (!ctx) return;
    if (target) {
        float c[4] = {((color >> 16) & 0xff) / 255.0f, ((color >> 8) & 0xff) / 255.0f, (color & 0xff) / 255.0f, (color >> 24) / 255.0f};
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, c);
    }
    unsigned ds = (zbuffer ? D3D11_CLEAR_DEPTH : 0) | (stencil ? D3D11_CLEAR_STENCIL : 0);
    if (ds) ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, ds, z, (UINT8)stencil_value);
}

void render_present(void)
{
    if (!swap) return;
    IDXGISwapChain_Present(swap, 1, 0);
    ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv); /* flip model unbinds the back buffer */
}
