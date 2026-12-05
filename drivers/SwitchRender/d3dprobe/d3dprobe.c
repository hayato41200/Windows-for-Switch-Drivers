/* d3dprobe.c - W6a: list the DXGI adapters and try D3D11CreateDevice on the
 * switchrender adapter ("Nintendo Switch GPU (render-only, test)"), so the
 * calls into swrumd.dll get logged to C:\Users\Public\swrumd.log.
 * Usage: d3dprobe [-all] [-lists]
 *   -all  : try every adapter, not only ours
 *   -dxvk : (0.6.0, W6d) DXVK + NVK called directly, then the same work
 *   -work : (0.4.0, W6c) on a new device: texture + RTV + clear + flush
 *           (0.5.0 Map readback, 0.7.0 W6e: then a triangle, read back)
 *   -lists: (0.2.0, W6b) try our adapter once per swrumd version list
 *           (writes C:\Users\Public\swrumd.cfg = 0..4, deleted at the end)
 * Exit: 0 device created, 1 no device, 2 our adapter not found. */
#define COBJMACROS
#define INITGUID
#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <dxgi.h>
#include <d3d11.h>
#include "tri_vs.h"   /* gen-shaders.sh (fxc) */
#include "tri_ps.h"

static const char *FlName(D3D_FEATURE_LEVEL fl)
{
    switch (fl) {
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_9_3: return "9_3";
    default: return "?";
    }
}

static int TryDeviceFl(IDXGIAdapter1 *a, const char *tag, const D3D_FEATURE_LEVEL *fl, UINT nfl)
{
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL got = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                                   fl, nfl, D3D11_SDK_VERSION, &dev, &got, &ctx);
    printf("  D3D11CreateDevice(%s): hr=0x%08lX%s", tag, (unsigned long)hr, SUCCEEDED(hr) ? " OK" : "");
    if (SUCCEEDED(hr)) printf(" feature_level=%s", FlName(got));
    printf("\n");
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    return SUCCEEDED(hr);
}

/* W6c: a few calls on the new device (no Map: the W6c UMD stubs return nothing). */
static void Work(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *tex = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    static const float color[4] = { 1.0f, 0.5f, 0.25f, 1.0f };
    HRESULT hr;
    memset(&td, 0, sizeof td);
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
    printf("    work CreateTexture2D 64x64 RGBA8: hr=0x%08lX\n", (unsigned long)hr);
    fflush(stdout);
    if (SUCCEEDED(hr)) {
        hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &rtv);
        printf("    work CreateRenderTargetView: hr=0x%08lX\n", (unsigned long)hr);
        fflush(stdout);
    }
    if (rtv) {
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, color);
        printf("    work ClearRenderTargetView: done\n");
        fflush(stdout);
    }
    ID3D11DeviceContext_Flush(ctx);
    printf("    work Flush: done\n");
    /* 0.5.0 (W6d): copy to a staging texture and read the pixels back. */
    int readback = 0;
    if (rtv) {
        ID3D11Texture2D *st = NULL;
        D3D11_MAPPED_SUBRESOURCE m;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
        printf("    work CreateTexture2D staging: hr=0x%08lX\n", (unsigned long)hr);
        if (SUCCEEDED(hr)) {
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
            memset(&m, 0, sizeof m);
            hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
            printf("    work Map staging: hr=0x%08lX pData=%p RowPitch=%u\n", (unsigned long)hr, m.pData, m.RowPitch);
            fflush(stdout);
            if (SUCCEEDED(hr) && m.pData) {
                const unsigned char *p = (const unsigned char *)m.pData;
                int bad = 0;
                for (int y = 0; y < 64; y++)
                    for (int x = 0; x < 64; x++) {
                        const unsigned char *q = p + y * m.RowPitch + x * 4;
                        if (q[0] != 0xFF || q[1] < 0x7F || q[1] > 0x80 || q[2] < 0x3F || q[2] > 0x40 || q[3] != 0xFF) bad++;
                    }
                printf("    work pixel(0,0)=%02X %02X %02X %02X pixel(63,63)=%02X %02X %02X %02X, wrong pixels %d of 4096\n",
                       p[0], p[1], p[2], p[3], p[63 * m.RowPitch + 252], p[63 * m.RowPitch + 253], p[63 * m.RowPitch + 254],
                       p[63 * m.RowPitch + 255], bad);
                readback = bad == 0 ? 1 : -1;
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
        }
    }
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (tex) ID3D11Texture2D_Release(tex);
    printf("D3D WORK RESULT: %s\n", rtv ? "texture, view, clear and flush went through the UMD" : "stopped early");
    if (readback == 1) printf("D3D READBACK RESULT PASS (the GPU cleared the texture to FF 80 40 FF)\n");
    else if (readback == -1) printf("D3D READBACK RESULT FAIL (wrong pixels)\n");
    else printf("D3D READBACK RESULT FAIL (no pixels read back)\n");
    fflush(stdout);
}

/* 0.7.0 (W6e): one triangle with a vertex buffer, input layout, VS and PS on
 * a 64x64 target cleared to blue; read back: centre green, corners blue,
 * about 512 green pixels (the triangle covers x 16..48, y 16..48). */
static void Triangle(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
    static const float verts[] = {
        -0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f,
         0.0f,  0.5f, 0.0f, 1.0f, 0.0f, 1.0f,
         0.5f, -0.5f, 0.0f, 1.0f, 0.0f, 1.0f,
    };
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    static const float blue[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    D3D11_TEXTURE2D_DESC td;
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA init;
    D3D11_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    ID3D11Texture2D *tex = NULL, *st = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11Buffer *vb = NULL;
    ID3D11InputLayout *il = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *ps = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    UINT stride = 24, offset = 0;
    int result = 0;
    HRESULT hr;

    memset(&td, 0, sizeof td);
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &rtv);
    printf("    tri target: hr=0x%08lX\n", (unsigned long)hr);
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof verts; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    init.pSysMem = verts; init.SysMemPitch = 0; init.SysMemSlicePitch = 0;
    hr = ID3D11Device_CreateBuffer(dev, &bd, &init, &vb);
    printf("    tri CreateBuffer (vertices): hr=0x%08lX\n", (unsigned long)hr);
    hr = ID3D11Device_CreateVertexShader(dev, g_triVs, sizeof g_triVs, NULL, &vs);
    printf("    tri CreateVertexShader: hr=0x%08lX\n", (unsigned long)hr);
    hr = ID3D11Device_CreatePixelShader(dev, g_triPs, sizeof g_triPs, NULL, &ps);
    printf("    tri CreatePixelShader: hr=0x%08lX\n", (unsigned long)hr);
    hr = ID3D11Device_CreateInputLayout(dev, el, 2, g_triVs, sizeof g_triVs, &il);
    printf("    tri CreateInputLayout: hr=0x%08lX\n", (unsigned long)hr);
    fflush(stdout);
    if (rtv && vb && vs && ps && il) {
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, blue);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetInputLayout(ctx, il);
        ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &offset);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        printf("    tri Draw: done\n");
        fflush(stdout);
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
        if (SUCCEEDED(hr)) {
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
            memset(&m, 0, sizeof m);
            hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
            printf("    tri Map: hr=0x%08lX\n", (unsigned long)hr);
            if (SUCCEEDED(hr) && m.pData) {
                const unsigned char *p = (const unsigned char *)m.pData;
                int green = 0, blueN = 0, other = 0;
                for (int y = 0; y < 64; y++)
                    for (int x = 0; x < 64; x++) {
                        const unsigned char *q = p + y * m.RowPitch + x * 4;
                        if (q[0] == 0 && q[1] == 0xFF && q[2] == 0 && q[3] == 0xFF) green++;
                        else if (q[0] == 0 && q[1] == 0 && q[2] == 0xFF && q[3] == 0xFF) blueN++;
                        else other++;
                    }
                const unsigned char *c = p + 32 * m.RowPitch + 32 * 4, *k = p;
                printf("    tri centre=%02X %02X %02X %02X corner=%02X %02X %02X %02X; green %d, blue %d, other %d\n",
                       c[0], c[1], c[2], c[3], k[0], k[1], k[2], k[3], green, blueN, other);
                result = (c[1] == 0xFF && c[2] == 0 && k[2] == 0xFF && k[1] == 0 && green > 400 && green < 650 && other == 0) ? 1 : -1;
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
        }
        ID3D11DeviceContext_ClearState(ctx);
    }
    if (il) ID3D11InputLayout_Release(il);
    if (ps) ID3D11PixelShader_Release(ps);
    if (vs) ID3D11VertexShader_Release(vs);
    if (vb) ID3D11Buffer_Release(vb);
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (tex) ID3D11Texture2D_Release(tex);
    if (result == 1) printf("D3D TRIANGLE RESULT PASS (green triangle on blue, read back)\n");
    else if (result == -1) printf("D3D TRIANGLE RESULT FAIL (wrong pixels)\n");
    else printf("D3D TRIANGLE RESULT FAIL (not drawn or not read back)\n");
    fflush(stdout);
}

/* 0.6.0 (W6d): -dxvk = the same work on DXVK + NVK called directly (no D3D
 * runtime, no swrumd.dll), with the DLLs swrumd.dll uses in System32\swrdxvk.
 * Tells "DXVK/NVK fail in this process" apart from "fail inside the runtime". */
typedef HRESULT(WINAPI *PFN_CF1)(REFIID, void **);
typedef HRESULT(WINAPI *PFN_CD)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *, UINT, UINT,
                                ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);
static HMODULE LoadDx(const char *dir, const char *name)
{
    char path[MAX_PATH];
    snprintf(path, sizeof path, "%s\\%s", dir, name);
    HMODULE h = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    printf("  load %s -> %s (error %lu)\n", path, h ? "OK" : "FAILED", h ? 0ul : (unsigned long)GetLastError());
    fflush(stdout);
    return h;
}
static int DirectDxvk(void)
{
    char dir[MAX_PATH], icd[MAX_PATH];
    GetSystemDirectoryA(dir, sizeof dir - 16);
    lstrcatA(dir, "\\swrdxvk");
    snprintf(icd, sizeof icd, "%s\\nouveau_icd.json", dir);
    SetEnvironmentVariableA("VK_DRIVER_FILES", icd);
    SetEnvironmentVariableA("LOADER_USE_UNSAFE_FILE_SEARCH", "1");
    CreateDirectoryA("C:\\Users\\Public\\swrdirect", NULL);
    SetEnvironmentVariableA("DXVK_LOG_PATH", "C:\\Users\\Public\\swrdirect");
    SetEnvironmentVariableA("DXVK_LOG_LEVEL", "info");
    _putenv_s("SWGPU_TRACE", "C:\\Users\\Public\\swgpu-trace-direct.txt");   /* NVK uses the CRT getenv() */
    _putenv_s("MESA_LOG", "file");
    _putenv_s("MESA_LOG_FILE", "C:\\Users\\Public\\swgpu-mesa-direct.txt");
    printf("direct DXVK (no D3D runtime, no swrumd.dll):\n");
    if (!LoadDx(dir, "vulkan-1.dll")) return 0;
    HMODULE hx = LoadDx(dir, "swr_dxgi.dll"), hd = LoadDx(dir, "swr_d3d11.dll");
    if (!hx || !hd) return 0;
    PFN_CF1 cf = (PFN_CF1)(void *)GetProcAddress(hx, "CreateDXGIFactory1");
    PFN_CD cd = (PFN_CD)(void *)GetProcAddress(hd, "D3D11CreateDevice");
    if (!cf || !cd) { printf("  DXVK exports missing\n"); return 0; }
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    HRESULT hr = cf(&IID_IDXGIFactory1, (void **)&f);
    printf("  CreateDXGIFactory1: hr=0x%08lX\n", (unsigned long)hr);
    if (FAILED(hr)) return 0;
    hr = IDXGIFactory1_EnumAdapters1(f, 0, &a);
    printf("  EnumAdapters1(0): hr=0x%08lX\n", (unsigned long)hr);
    if (FAILED(hr)) return 0;
    static const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL got = 0;
    DWORD t0 = GetTickCount();
    fflush(stdout);
    hr = cd((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &dev, &got, &ctx);
    printf("  D3D11CreateDevice(DXVK direct): hr=0x%08lX feature_level=0x%X (%lu ms)\n", (unsigned long)hr, (UINT)got,
           (unsigned long)(GetTickCount() - t0));
    fflush(stdout);
    if (SUCCEEDED(hr)) { Work(dev, ctx); Triangle(dev, ctx); ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev); }
    IDXGIAdapter1_Release(a);
    IDXGIFactory1_Release(f);
    printf("DIRECT DXVK RESULT: %s\n", SUCCEEDED(hr) ? "device created" : "no device");
    return SUCCEEDED(hr);
}

static int g_work;

static int TryDevice(IDXGIAdapter1 *a, const char *tag)
{
    static const D3D_FEATURE_LEVEL want[] = {
        D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL got = 0;
    HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                                   want, 4, D3D11_SDK_VERSION, &dev, &got, &ctx);
    if (hr == E_INVALIDARG) {
        /* runtimes without 11_1 refuse the list; retry without it */
        hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0,
                               want + 1, 3, D3D11_SDK_VERSION, &dev, &got, &ctx);
    }
    printf("  D3D11CreateDevice(%s): hr=0x%08lX%s", tag, (unsigned long)hr, SUCCEEDED(hr) ? " OK" : "");
    if (SUCCEEDED(hr)) printf(" feature_level=%s", FlName(got));
    printf("\n");
    fflush(stdout);
    if (SUCCEEDED(hr) && g_work) { Work(dev, ctx); Triangle(dev, ctx); }
    if (ctx) ID3D11DeviceContext_Release(ctx);
    if (dev) ID3D11Device_Release(dev);
    if (SUCCEEDED(hr)) printf("    device released\n");
    return SUCCEEDED(hr);
}

int main(int argc, char **argv)
{
    int all = 0, lists = 0;
    for (int k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "-all")) all = 1;
        if (!strcmp(argv[k], "-lists")) lists = 1;
        if (!strcmp(argv[k], "-work")) g_work = 1;
        if (!strcmp(argv[k], "-dxvk")) return DirectDxvk() ? 0 : 1;
    }
    IDXGIFactory1 *f = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f);
    printf("d3dprobe 0.7.0 (W6e)\n");
    if (FAILED(hr)) { printf("CreateDXGIFactory1 failed hr=0x%08lX\n", (unsigned long)hr); return 1; }
    int found = 0, created = 0;
    for (UINT i = 0; ; i++) {
        IDXGIAdapter1 *a = NULL;
        if (IDXGIFactory1_EnumAdapters1(f, i, &a) != S_OK) break;
        DXGI_ADAPTER_DESC1 d;
        memset(&d, 0, sizeof d);
        IDXGIAdapter1_GetDesc1(a, &d);
        int ours = wcsstr(d.Description, L"Nintendo Switch GPU") != NULL;
        printf("adapter %u: \"%ls\" ven=0x%04X dev=0x%04X luid=%08lX:%08lX flags=0x%X vram=%llu sysmem=%llu shared=%llu%s\n",
               i, d.Description, d.VendorId, d.DeviceId, (unsigned long)d.AdapterLuid.HighPart,
               (unsigned long)d.AdapterLuid.LowPart, d.Flags, (unsigned long long)d.DedicatedVideoMemory, (unsigned long long)d.DedicatedSystemMemory, (unsigned long long)d.SharedSystemMemory,
               ours ? "  <- switchrender" : "");
        if (ours) found = 1;
        if (ours && lists) {
            for (int v = 0; v < 5; v++) {
                char tag[48];
                FILE *cf = fopen("C:\\Users\\Public\\swrumd.cfg", "w");
                if (cf) { fprintf(cf, "%d\n", v); fclose(cf); }
                snprintf(tag, sizeof tag, "adapter %u, list %d", i, v);
                if (TryDevice(a, tag)) created = 1;
            }
            DeleteFileA("C:\\Users\\Public\\swrumd.cfg");
            /* default variant (1, ROS-like caps) with single feature levels */
            static const D3D_FEATURE_LEVEL f110 = D3D_FEATURE_LEVEL_11_0, f100 = D3D_FEATURE_LEVEL_10_0,
                                           f91 = D3D_FEATURE_LEVEL_9_1;
            if (TryDeviceFl(a, "default variant, FL 11_0 only", &f110, 1)) created = 1;
            if (TryDeviceFl(a, "default variant, FL 10_0 only", &f100, 1)) created = 1;
            if (TryDeviceFl(a, "default variant, FL 9_1 only", &f91, 1)) created = 1;
        } else if (ours || all) {
            char tag[32];
            snprintf(tag, sizeof tag, "adapter %u", i);
            if (TryDevice(a, tag) && ours) created = 1;
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    if (!found) printf("D3D PROBE RESULT: switchrender adapter not listed by DXGI\n");
    else printf("D3D PROBE RESULT: %s\n", created ? "device created" : "no device");
    return !found ? 2 : created ? 0 : 1;
}
