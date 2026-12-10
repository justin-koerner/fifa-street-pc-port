/* The part of the PC Direct3D 8 interface (d3d8.dll, SDK version 220) the render layer uses. Written from
   the documented interface: COM methods are called through their vtable slot (slot numbers in the enums
   below, IUnknown included), structures and values as in the DirectX 8 SDK. d3d8.dll is loaded at run
   time, so no import library is needed. */
#pragma once
#include <windows.h>

typedef struct { void **vt; } D3D8OBJ;
/* call slot `slot` of COM object `o` (stdcall; `types` lists `this` first): D3D8CALL(dev, HRESULT, DEV_Clear, (void *, DWORD, ...), args) */
#define D3D8CALL(o, ret, slot, types, ...) (((ret(__stdcall *) types)((D3D8OBJ *)(o))->vt[slot])((void *)(o), __VA_ARGS__))
#define D3D8CALL0(o, ret, slot) (((ret(__stdcall *)(void *))((D3D8OBJ *)(o))->vt[slot])((void *)(o)))

enum { UNK_Release = 2 };
enum { D3D_GetDeviceCaps = 13, D3D_CreateDevice = 15 };
enum {
    DEV_GetAvailableTextureMem = 4, DEV_GetDeviceCaps = 7, DEV_Reset = 14, DEV_Present = 15, DEV_GetBackBuffer = 16,
    DEV_CreateTexture = 20, DEV_CreateRenderTarget = 25, DEV_CreateDepthStencilSurface = 26, DEV_CreateImageSurface = 27, DEV_CopyRects = 28,
    DEV_SetRenderTarget = 31, DEV_GetRenderTarget = 32, DEV_GetDepthStencilSurface = 33, DEV_BeginScene = 34,
    DEV_EndScene = 35, DEV_Clear = 36, DEV_SetViewport = 40, DEV_SetRenderState = 50, DEV_SetTexture = 61,
    DEV_SetTextureStageState = 63, DEV_DrawPrimitiveUP = 72, DEV_DrawIndexedPrimitiveUP = 73, DEV_CreateVertexShader = 75, DEV_SetVertexShader = 76,
    DEV_SetVertexShaderConstant = 79, DEV_CreatePixelShader = 87, DEV_SetPixelShader = 88,
    DEV_SetPixelShaderConstant = 91,
};
enum { TEX_GetSurfaceLevel = 15, TEX_LockRect = 16, TEX_UnlockRect = 17 };
enum { SURF_GetDesc = 8, SURF_LockRect = 9, SURF_UnlockRect = 10 };
typedef struct { DWORD Format, Type, Usage, Pool; UINT Size; DWORD MultiSampleType; UINT Width, Height; } D3DSURFACE_DESC8;

typedef struct {
    UINT BackBufferWidth, BackBufferHeight;
    DWORD BackBufferFormat;
    UINT BackBufferCount;
    DWORD MultiSampleType, SwapEffect;
    HWND hDeviceWindow;
    BOOL Windowed, EnableAutoDepthStencil;
    DWORD AutoDepthStencilFormat, Flags;
    UINT FullScreen_RefreshRateInHz, FullScreen_PresentationInterval;
} D3DPRESENT_PARAMETERS8;
typedef struct { DWORD X, Y, Width, Height; float MinZ, MaxZ; } D3DVIEWPORT8;
typedef struct { INT Pitch; void *pBits; } D3DLOCKED_RECT8;
typedef struct {
    DWORD DeviceType; UINT AdapterOrdinal;
    DWORD Caps, Caps2, Caps3, PresentationIntervals, CursorCaps, DevCaps, PrimitiveMiscCaps, RasterCaps, ZCmpCaps,
        SrcBlendCaps, DestBlendCaps, AlphaCmpCaps, ShadeCaps, TextureCaps, TextureFilterCaps, CubeTextureFilterCaps,
        VolumeTextureFilterCaps, TextureAddressCaps, VolumeTextureAddressCaps, LineCaps, MaxTextureWidth,
        MaxTextureHeight, MaxVolumeExtent, MaxTextureRepeat, MaxTextureAspectRatio, MaxAnisotropy;
    float MaxVertexW, GuardBandLeft, GuardBandTop, GuardBandRight, GuardBandBottom, ExtentsAdjust;
    DWORD StencilCaps, FVFCaps, TextureOpCaps, MaxTextureBlendStages, MaxSimultaneousTextures, VertexProcessingCaps,
        MaxActiveLights, MaxUserClipPlanes, MaxVertexBlendMatrices, MaxVertexBlendMatrixIndex;
    float MaxPointSize;
    DWORD MaxPrimitiveCount, MaxVertexIndex, MaxStreams, MaxStreamStride, VertexShaderVersion, MaxVertexShaderConst,
        PixelShaderVersion;
    float MaxPixelShaderValue;
} D3DCAPS8;

#define D3D_SDK_VERSION8 220
#define D3DDEVTYPE_HAL 1
#define D3DCREATE_FPU_PRESERVE 0x2
#define D3DCREATE_SOFTWARE_VERTEXPROCESSING 0x20
#define D3DCREATE_HARDWARE_VERTEXPROCESSING 0x40
#define D3DSWAPEFFECT_DISCARD 1
#define D3DFMT_A8R8G8B8 21
#define D3DFMT_X8R8G8B8 22
#define D3DFMT_D24S8 75
#define D3DFMT_INDEX16 101
#define D3DFMT_DXT1 0x31545844
#define D3DFMT_DXT3 0x33545844
#define D3DFMT_DXT5 0x35545844
#define D3DPOOL_DEFAULT 0
#define D3DPOOL_MANAGED 1
#define D3DUSAGE_RENDERTARGET 1
#define D3DCLEAR_TARGET 1
#define D3DCLEAR_ZBUFFER 2
#define D3DCLEAR_STENCIL 4
#define D3DPT_POINTLIST 1
#define D3DPT_LINELIST 2
#define D3DPT_TRIANGLELIST 4

/* render states and texture stage states used */
enum {
    D3DRS_ZENABLE = 7, D3DRS_ZWRITEENABLE = 14, D3DRS_ALPHATESTENABLE = 15, D3DRS_SRCBLEND = 19, D3DRS_DESTBLEND = 20,
    D3DRS_CULLMODE = 22, D3DRS_ZFUNC = 23, D3DRS_ALPHAREF = 24, D3DRS_ALPHAFUNC = 25, D3DRS_ALPHABLENDENABLE = 27,
    D3DRS_FOGENABLE = 28, D3DRS_STENCILENABLE = 52, D3DRS_STENCILFAIL = 53, D3DRS_STENCILZFAIL = 54,
    D3DRS_STENCILPASS = 55, D3DRS_STENCILFUNC = 56, D3DRS_STENCILREF = 57, D3DRS_STENCILMASK = 58, D3DRS_STENCILWRITEMASK = 59, D3DRS_CLIPPING = 136, D3DRS_LIGHTING = 137,
    D3DRS_COLORWRITEENABLE = 168, D3DRS_BLENDOP = 171,
};
enum { D3DTSS_COLOROP = 1, D3DTSS_COLORARG1 = 2, D3DTSS_ALPHAOP = 4, D3DTSS_ALPHAARG1 = 5, D3DTSS_ADDRESSU = 13, D3DTSS_ADDRESSV = 14, D3DTSS_MAGFILTER = 16, D3DTSS_MINFILTER = 17, D3DTSS_MIPFILTER = 18, D3DTSS_TEXTURETRANSFORMFLAGS = 24 };
enum { D3DTTFF_COUNT3 = 3, D3DTTFF_PROJECTED = 256 };
#define D3DTEXF_POINT 1
#define D3DTEXF_LINEAR 2
#define D3DTADDRESS_CLAMP 3
#define D3DTOP_DISABLE 1
#define D3DTOP_SELECTARG1 2
#define D3DTA_TEXTURE 2
#define D3DPT_TRIANGLESTRIP 5
#define D3DFVF_XYZRHW 0x004
#define D3DFVF_TEX1 0x100
#define D3DCULL_NONE 1
#define D3DCULL_CW 2
#define D3DCULL_CCW 3

/* shader tokens (d3d8types.h layout) */
#define D3DVS_VERSION8(a, b) (0xFFFE0000u | ((a) << 8) | (b))
#define D3DPS_VERSION8(a, b) (0xFFFF0000u | ((a) << 8) | (b))
#define D3DSHADER_END 0x0000FFFFu
#define D3DSI_COISSUE8 0x40000000u
enum {
    D3DSIO_MOV = 1, D3DSIO_ADD = 2, D3DSIO_SUB = 3, D3DSIO_MAD = 4, D3DSIO_MUL = 5, D3DSIO_RCP = 6, D3DSIO_RSQ = 7,
    D3DSIO_DP3 = 8, D3DSIO_DP4 = 9, D3DSIO_MIN = 10, D3DSIO_MAX = 11, D3DSIO_SLT = 12, D3DSIO_SGE = 13, D3DSIO_LIT = 16,
    D3DSIO_DST = 17, D3DSIO_LRP = 18, D3DSIO_TEX = 66, D3DSIO_EXPP = 78, D3DSIO_LOGP = 79, D3DSIO_CND = 80, D3DSIO_DEF = 81,
};
enum { D3DSPR_TEMP = 0, D3DSPR_INPUT = 1, D3DSPR_CONST = 2, D3DSPR_ADDR = 3, D3DSPR_TEXTURE = 3, D3DSPR_RASTOUT = 4,
       D3DSPR_ATTROUT = 5, D3DSPR_TEXCRDOUT = 6 };
#define D3DSP_PARAM 0x80000000u
#define D3DSP_REG(type, n) (D3DSP_PARAM | ((unsigned)(type) << 28) | (unsigned)(n))
#define D3DSP_NOSWIZZLE (0xE4u << 16)
#define D3DSPDM_SATURATE (1u << 20)
#define D3DVS_ADDRMODE_RELATIVE (1u << 13)
enum { D3DSPSM_NEG = 1, D3DSPSM_BIAS = 2, D3DSPSM_BIASNEG = 3, D3DSPSM_SIGN = 4, D3DSPSM_SIGNNEG = 5, D3DSPSM_COMP = 6 };
/* vertex declaration */
#define D3DVSD_STREAM8(n) (0x20000000u | (n))
#define D3DVSD_REG8(reg, type) (0x40000000u | ((unsigned)(type) << 16) | (reg))
#define D3DVSD_END8 0xFFFFFFFFu
#define D3DVSDT_FLOAT4 3
