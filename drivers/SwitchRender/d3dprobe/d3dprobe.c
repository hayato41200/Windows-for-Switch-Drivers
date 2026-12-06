/* d3dprobe.c - W6a: list the DXGI adapters and try D3D11CreateDevice on the
 * switchrender adapter ("Nintendo Switch GPU (render-only, test)"), so the
 * calls into swrumd.dll get logged to C:\Users\Public\swrumd.log.
 * Usage: d3dprobe [-all] [-lists]
 *   -all  : try every adapter, not only ours
 *   -dxvk : (0.6.0, W6d) DXVK + NVK called directly, then the same work
 *   -work : (0.4.0, W6c) on a new device: texture + RTV + clear + flush
 *           (0.5.0 Map readback, 0.7.0 W6e: then a triangle, 0.8.0 W6f: texture + depth, 0.9.0 W6g: compute + tessellation,
 *            0.10.0 W7g: ClearView, Discard, SO targets, offer/reclaim, shared textures,
 *            0.11.0 W8a: the shared texture's contents on a second device and in a child process)
 *   -open <handle> : (0.11.0, W8a) child mode: open that shared handle on our adapter and count green pixels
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
#include <d3d11_1.h>
#include <dxgi1_2.h>
#include "tri_vs.h"   /* gen-shaders.sh (fxc) */
#include "tri_ps.h"
#include "w6f_vs.h"
#include "w6f_pstex.h"
#include "w6f_pscol.h"
#include "w6g_csbuf.h"
#include "w6g_cstex.h"
#include "w6g_vs.h"
#include "w6g_hs.h"
#include "w6g_ds.h"
#include "w6g_ps.h"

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

/* 0.8.0 (W6f): texture (SRV + sampler), depth buffer, constant buffers
 * (UpdateSubresource and a dynamic one with Map DISCARD), rasterizer state
 * with scissor, depth-stencil state, event query. 64x64, three full-screen
 * passes: 2x2 texture [red green; blue white] at depth 0.5, yellow at 0.7
 * (behind: hidden), magenta at 0.3 scissored to the left half.
 * Expected: left half magenta (2048), top right green (1024), bottom right
 * white (1024), no yellow. */
static void TexDepth(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
    static const unsigned char texels[16] = { 0xFF, 0, 0, 0xFF, 0, 0xFF, 0, 0xFF, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    static const float black[4] = { 0, 0, 0, 1 };
    static const float pass1[8] = { 0, 0, 0, 1, 0.5f, 0, 0, 0 };
    static const float pass2[8] = { 1, 1, 0, 1, 0.7f, 0, 0, 0 };
    static const float pass3[8] = { 1, 0, 1, 1, 0.3f, 0, 0, 0 };
    D3D11_TEXTURE2D_DESC td;
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA init;
    D3D11_SAMPLER_DESC sd;
    D3D11_DEPTH_STENCIL_DESC dd;
    D3D11_RASTERIZER_DESC rd;
    D3D11_QUERY_DESC qd;
    D3D11_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    D3D11_RECT full = { 0, 0, 64, 64 }, left = { 0, 0, 32, 64 };
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Texture2D *rt = NULL, *ds = NULL, *tx = NULL, *st = NULL;
    ID3D11RenderTargetView *rtv = NULL;
    ID3D11DepthStencilView *dsv = NULL;
    ID3D11ShaderResourceView *srv = NULL;
    ID3D11SamplerState *smp = NULL;
    ID3D11Buffer *cb = NULL, *cbd = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11PixelShader *pst = NULL, *psc = NULL;
    ID3D11DepthStencilState *dss = NULL;
    ID3D11RasterizerState *rs = NULL;
    ID3D11Query *q = NULL;
    int result = 0, ok = 1;
    HRESULT hr;
#define STEP(what, call) do { hr = (call); printf("    w6f %s: hr=0x%08lX\n", what, (unsigned long)hr); if (FAILED(hr)) ok = 0; } while (0)

    memset(&td, 0, sizeof td);
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    STEP("target", ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt));
    if (rt) STEP("RTV", ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv));
    td.Format = DXGI_FORMAT_D32_FLOAT; td.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    STEP("depth texture D32_FLOAT", ID3D11Device_CreateTexture2D(dev, &td, NULL, &ds));
    if (ds) STEP("DSV", ID3D11Device_CreateDepthStencilView(dev, (ID3D11Resource *)ds, NULL, &dsv));
    td.Width = 2; td.Height = 2; td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    init.pSysMem = texels; init.SysMemPitch = 8; init.SysMemSlicePitch = 0;
    STEP("2x2 texture", ID3D11Device_CreateTexture2D(dev, &td, &init, &tx));
    if (tx) STEP("SRV", ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)tx, NULL, &srv));
    memset(&sd, 0, sizeof sd);
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.ComparisonFunc = D3D11_COMPARISON_NEVER; sd.MaxLOD = D3D11_FLOAT32_MAX;
    STEP("sampler", ID3D11Device_CreateSamplerState(dev, &sd, &smp));
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 32; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    STEP("constant buffer", ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb));
    bd.Usage = D3D11_USAGE_DYNAMIC; bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    STEP("dynamic constant buffer", ID3D11Device_CreateBuffer(dev, &bd, NULL, &cbd));
    STEP("VS (SV_VertexID)", ID3D11Device_CreateVertexShader(dev, g_w6fVs, sizeof g_w6fVs, NULL, &vs));
    STEP("PS textured", ID3D11Device_CreatePixelShader(dev, g_w6fPsTex, sizeof g_w6fPsTex, NULL, &pst));
    STEP("PS solid", ID3D11Device_CreatePixelShader(dev, g_w6fPsCol, sizeof g_w6fPsCol, NULL, &psc));
    memset(&dd, 0, sizeof dd);
    dd.DepthEnable = TRUE; dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dd.DepthFunc = D3D11_COMPARISON_LESS;
    STEP("depth state", ID3D11Device_CreateDepthStencilState(dev, &dd, &dss));
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE; rd.ScissorEnable = TRUE;
    STEP("rasterizer state", ID3D11Device_CreateRasterizerState(dev, &rd, &rs));
    qd.Query = D3D11_QUERY_EVENT; qd.MiscFlags = 0;
    STEP("event query", ID3D11Device_CreateQuery(dev, &qd, &q));
    fflush(stdout);
    if (ok) {
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, black);
        ID3D11DeviceContext_ClearDepthStencilView(ctx, dsv, D3D11_CLEAR_DEPTH, 1.0f, 0);
        ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, dsv);
        ID3D11DeviceContext_OMSetDepthStencilState(ctx, dss, 0);
        ID3D11DeviceContext_RSSetState(ctx, rs);
        ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
        ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
        ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_PSSetShaderResources(ctx, 0, 1, &srv);
        ID3D11DeviceContext_PSSetSamplers(ctx, 0, 1, &smp);
        /* pass 1: texture at 0.5 */
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &full);
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, pass1, 0, 0);
        ID3D11DeviceContext_PSSetShader(ctx, pst, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        /* pass 2: yellow at 0.7, behind */
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, pass2, 0, 0);
        ID3D11DeviceContext_PSSetShader(ctx, psc, NULL, 0);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        /* pass 3: magenta at 0.3, left half only, from a dynamic constant buffer */
        hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cbd, 0, D3D11_MAP_WRITE_DISCARD, 0, &m);
        printf("    w6f Map dynamic constant buffer (DISCARD): hr=0x%08lX\n", (unsigned long)hr);
        if (SUCCEEDED(hr)) { memcpy(m.pData, pass3, sizeof pass3); ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cbd, 0); }
        ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cbd);
        ID3D11DeviceContext_PSSetConstantBuffers(ctx, 0, 1, &cbd);
        ID3D11DeviceContext_RSSetScissorRects(ctx, 1, &left);
        ID3D11DeviceContext_Draw(ctx, 3, 0);
        ID3D11DeviceContext_End(ctx, (ID3D11Asynchronous *)q);
        ID3D11DeviceContext_Flush(ctx);
        {
            BOOL done = FALSE;
            DWORD t0 = GetTickCount();
            int polls = 0;
            do {
                hr = ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous *)q, &done, sizeof done, 0);
                polls++;
                if (hr != S_OK) Sleep(1);
            } while (hr == S_FALSE && GetTickCount() - t0 < 3000);
            printf("    w6f event query: hr=0x%08lX done=%d after %d polls, %lu ms\n", (unsigned long)hr, done, polls,
                   (unsigned long)(GetTickCount() - t0));
        }
        td.Width = 64; td.Height = 64; td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0;
        td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &st);
        if (SUCCEEDED(hr)) {
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
            memset(&m, 0, sizeof m);
            hr = ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m);
            if (SUCCEEDED(hr) && m.pData) {
                const unsigned char *p = (const unsigned char *)m.pData;
                int mag = 0, grn = 0, wht = 0, yel = 0, oth = 0;
                for (int y = 0; y < 64; y++)
                    for (int x = 0; x < 64; x++) {
                        const unsigned char *c = p + y * m.RowPitch + x * 4;
                        UINT v = c[0] | (c[1] << 8) | (c[2] << 16) | ((UINT)c[3] << 24);
                        if (v == 0xFFFF00FFu) mag++;
                        else if (v == 0xFF00FF00u) grn++;
                        else if (v == 0xFFFFFFFFu) wht++;
                        else if (v == 0xFF00FFFFu) yel++;
                        else oth++;
                    }
#define PX(x, y) p[(y) * m.RowPitch + (x) * 4], p[(y) * m.RowPitch + (x) * 4 + 1], p[(y) * m.RowPitch + (x) * 4 + 2]
                printf("    w6f (16,16)=%02X%02X%02X (16,48)=%02X%02X%02X (48,16)=%02X%02X%02X (48,48)=%02X%02X%02X\n",
                       PX(16, 16), PX(16, 48), PX(48, 16), PX(48, 48));
                printf("    w6f magenta %d (2048), green %d (1024), white %d (1024), yellow %d (0), other %d (0)\n",
                       mag, grn, wht, yel, oth);
                result = (mag == 2048 && grn == 1024 && wht == 1024 && yel == 0 && oth == 0) ? 1 : -1;
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
        }
        ID3D11DeviceContext_ClearState(ctx);
    }
#undef STEP
    if (q) ID3D11Query_Release(q);
    if (rs) ID3D11RasterizerState_Release(rs);
    if (dss) ID3D11DepthStencilState_Release(dss);
    if (psc) ID3D11PixelShader_Release(psc);
    if (pst) ID3D11PixelShader_Release(pst);
    if (vs) ID3D11VertexShader_Release(vs);
    if (cbd) ID3D11Buffer_Release(cbd);
    if (cb) ID3D11Buffer_Release(cb);
    if (smp) ID3D11SamplerState_Release(smp);
    if (srv) ID3D11ShaderResourceView_Release(srv);
    if (tx) ID3D11Texture2D_Release(tx);
    if (dsv) ID3D11DepthStencilView_Release(dsv);
    if (ds) ID3D11Texture2D_Release(ds);
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (rt) ID3D11Texture2D_Release(rt);
    if (result == 1) printf("D3D TEXDEPTH RESULT PASS (texture, depth test, scissor, constant buffers, query)\n");
    else if (result == -1) printf("D3D TEXDEPTH RESULT FAIL (wrong pixels)\n");
    else printf("D3D TEXDEPTH RESULT FAIL (not drawn or not read back)\n");
    fflush(stdout);
}

/* 0.9.0 (W6g): copy a buffer to a staging buffer and map it. */
static int ReadBuf(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Buffer *src, UINT bytes, void *out)
{
    D3D11_BUFFER_DESC bd;
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Buffer *st = NULL;
    int ok = 0;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = bytes; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &st))) return 0;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)src);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
        memcpy(out, m.pData, bytes);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        ok = 1;
    }
    ID3D11Buffer_Release(st);
    return ok;
}

/* 0.9.0 (W6g): compute, UAVs, tessellation, indirect draw, GenMips.
 *  1 buffer: structured in[i] = i, out (320 uints) cleared to 0xDEAD with
 *    ClearUnorderedAccessViewUint; Dispatch(2) for 0..127 and DispatchIndirect
 *    (2,1,1) for 128..255: out[i] = 3i + 7, out[256..319] stay 0xDEAD.
 *  2 texture: R32_UINT 64x64 UAV, Dispatch(8,8): texel = x + 64y + 1000.
 *  3 tessellation: the W6e triangle as a 3-control-point patch, factor 4,
 *    DrawInstancedIndirect; the PS counts its pixels into a UAV (u1, next to
 *    the render target): green about 512 and counter == green.
 *  4 GenMips: 4x4 RGBA8 cleared red, GenerateMips, mip 2 (1x1) copied with
 *    CopySubresourceRegion: red. */
static void Compute(ID3D11Device *dev, ID3D11DeviceContext *ctx)
{
    static const float tverts[] = { -0.5f, -0.5f, 0.0f, 0.5f, 0.5f, -0.5f };
    static const D3D11_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    static const float blue[4] = { 0, 0, 1, 1 }, red[4] = { 1, 0, 0, 1 };
    static const UINT dead[4] = { 0xDEAD, 0xDEAD, 0xDEAD, 0xDEAD }, zero[4] = { 0, 0, 0, 0 };
    static UINT inData[256], outData[320], texData[64 * 64];
    UINT cbData[4] = { 0, 7, 0, 0 }, dispArgs[3] = { 2, 1, 1 }, drawArgs[4] = { 3, 1, 0, 0 }, counter = 0;
    D3D11_BUFFER_DESC bd;
    D3D11_TEXTURE2D_DESC td;
    D3D11_SUBRESOURCE_DATA init;
    D3D11_RASTERIZER_DESC rd;
    D3D11_VIEWPORT vp = { 0.0f, 0.0f, 64.0f, 64.0f, 0.0f, 1.0f };
    D3D11_MAPPED_SUBRESOURCE m;
    ID3D11Buffer *inb = NULL, *outb = NULL, *cb = NULL, *dargs = NULL, *vb = NULL, *cnt = NULL, *iargs = NULL;
    ID3D11ShaderResourceView *insrv = NULL, *mipsrv = NULL;
    ID3D11UnorderedAccessView *outuav = NULL, *texuav = NULL, *cntuav = NULL;
    ID3D11Texture2D *ut = NULL, *rt = NULL, *mt = NULL, *st = NULL;
    ID3D11RenderTargetView *rtv = NULL, *mrtv = NULL;
    ID3D11ComputeShader *csb = NULL, *cst = NULL;
    ID3D11VertexShader *vs = NULL;
    ID3D11HullShader *hs = NULL;
    ID3D11DomainShader *ds = NULL;
    ID3D11PixelShader *ps = NULL;
    ID3D11InputLayout *il = NULL;
    ID3D11RasterizerState *rs = NULL;
    int ok = 1, rBuf = 0, rTex = 0, rTess = 0, rMips = 0, i, x, y;
    HRESULT hr;
#define STEP(what, call) do { hr = (call); printf("    w6g %s: hr=0x%08lX\n", what, (unsigned long)hr); if (FAILED(hr)) ok = 0; } while (0)

    for (i = 0; i < 256; i++) inData[i] = (UINT)i;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof inData; bd.Usage = D3D11_USAGE_IMMUTABLE; bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED; bd.StructureByteStride = 4;
    init.pSysMem = inData; init.SysMemPitch = 0; init.SysMemSlicePitch = 0;
    STEP("structured input buffer", ID3D11Device_CreateBuffer(dev, &bd, &init, &inb));
    if (inb) STEP("input SRV", ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)inb, NULL, &insrv));
    bd.ByteWidth = sizeof outData; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    STEP("structured output buffer", ID3D11Device_CreateBuffer(dev, &bd, NULL, &outb));
    if (outb) STEP("output UAV", ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)outb, NULL, &outuav));
    bd.ByteWidth = 4; bd.StructureByteStride = 4;
    STEP("counter buffer", ID3D11Device_CreateBuffer(dev, &bd, NULL, &cnt));
    if (cnt) STEP("counter UAV", ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)cnt, NULL, &cntuav));
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = 16; bd.Usage = D3D11_USAGE_DEFAULT; bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    init.pSysMem = cbData;
    STEP("constant buffer", ID3D11Device_CreateBuffer(dev, &bd, &init, &cb));
    bd.ByteWidth = sizeof dispArgs; bd.BindFlags = 0; bd.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS;
    init.pSysMem = dispArgs;
    STEP("dispatch args buffer", ID3D11Device_CreateBuffer(dev, &bd, &init, &dargs));
    bd.ByteWidth = sizeof drawArgs; init.pSysMem = drawArgs;
    STEP("draw args buffer", ID3D11Device_CreateBuffer(dev, &bd, &init, &iargs));
    bd.ByteWidth = sizeof tverts; bd.BindFlags = D3D11_BIND_VERTEX_BUFFER; bd.MiscFlags = 0; init.pSysMem = tverts;
    STEP("vertex buffer", ID3D11Device_CreateBuffer(dev, &bd, &init, &vb));
    memset(&td, 0, sizeof td);
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1;
    td.Format = DXGI_FORMAT_R32_UINT; td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
    STEP("R32_UINT texture", ID3D11Device_CreateTexture2D(dev, &td, NULL, &ut));
    if (ut) STEP("texture UAV", ID3D11Device_CreateUnorderedAccessView(dev, (ID3D11Resource *)ut, NULL, &texuav));
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.BindFlags = D3D11_BIND_RENDER_TARGET;
    STEP("render target", ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt));
    if (rt) STEP("RTV", ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv));
    td.Width = 4; td.Height = 4; td.MipLevels = 3; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    STEP("4x4 texture with mips", ID3D11Device_CreateTexture2D(dev, &td, NULL, &mt));
    if (mt) STEP("mips RTV", ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)mt, NULL, &mrtv));
    if (mt) STEP("mips SRV", ID3D11Device_CreateShaderResourceView(dev, (ID3D11Resource *)mt, NULL, &mipsrv));
    STEP("CS buffer", ID3D11Device_CreateComputeShader(dev, g_w6gCsBuf, sizeof g_w6gCsBuf, NULL, &csb));
    STEP("CS texture", ID3D11Device_CreateComputeShader(dev, g_w6gCsTex, sizeof g_w6gCsTex, NULL, &cst));
    STEP("VS", ID3D11Device_CreateVertexShader(dev, g_w6gVs, sizeof g_w6gVs, NULL, &vs));
    STEP("HS", ID3D11Device_CreateHullShader(dev, g_w6gHs, sizeof g_w6gHs, NULL, &hs));
    STEP("DS", ID3D11Device_CreateDomainShader(dev, g_w6gDs, sizeof g_w6gDs, NULL, &ds));
    STEP("PS (UAV counter)", ID3D11Device_CreatePixelShader(dev, g_w6gPs, sizeof g_w6gPs, NULL, &ps));
    STEP("input layout", ID3D11Device_CreateInputLayout(dev, el, 1, g_w6gVs, sizeof g_w6gVs, &il));
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    STEP("rasterizer state", ID3D11Device_CreateRasterizerState(dev, &rd, &rs));
    fflush(stdout);
    if (ok) {
        /* 1 buffer */
        ID3D11DeviceContext_ClearUnorderedAccessViewUint(ctx, outuav, dead);
        ID3D11DeviceContext_CSSetShader(ctx, csb, NULL, 0);
        ID3D11DeviceContext_CSSetConstantBuffers(ctx, 0, 1, &cb);
        ID3D11DeviceContext_CSSetShaderResources(ctx, 0, 1, &insrv);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &outuav, NULL);
        ID3D11DeviceContext_Dispatch(ctx, 2, 1, 1);
        cbData[0] = 128;
        ID3D11DeviceContext_UpdateSubresource(ctx, (ID3D11Resource *)cb, 0, NULL, cbData, 0, 0);
        ID3D11DeviceContext_DispatchIndirect(ctx, dargs, 0);
        printf("    w6g Dispatch + DispatchIndirect: done\n");
        if (ReadBuf(dev, ctx, outb, sizeof outData, outData)) {
            int bad = 0, badTail = 0;
            for (i = 0; i < 256; i++) if (outData[i] != 3u * i + 7u) bad++;
            for (i = 256; i < 320; i++) if (outData[i] != 0xDEAD) badTail++;
            printf("    w6g buffer out[0]=%u out[127]=%u out[128]=%u out[255]=%u out[256]=0x%X; wrong %d of 256, tail wrong %d of 64\n",
                   outData[0], outData[127], outData[128], outData[255], outData[256], bad, badTail);
            rBuf = (bad == 0 && badTail == 0) ? 1 : -1;
        }
        /* 2 texture */
        ID3D11DeviceContext_CSSetShader(ctx, cst, NULL, 0);
        ID3D11DeviceContext_CSSetUnorderedAccessViews(ctx, 0, 1, &texuav, NULL);
        ID3D11DeviceContext_Dispatch(ctx, 8, 8, 1);
        td.Width = 64; td.Height = 64; td.MipLevels = 1; td.Format = DXGI_FORMAT_R32_UINT; td.MiscFlags = 0;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) {
            ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)ut);
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                int bad = 0;
                for (y = 0; y < 64; y++)
                    for (x = 0; x < 64; x++) {
                        texData[y * 64 + x] = ((const UINT *)((const BYTE *)m.pData + y * m.RowPitch))[x];
                        if (texData[y * 64 + x] != (UINT)(x + y * 64 + 1000)) bad++;
                    }
                printf("    w6g texture (0,0)=%u (63,0)=%u (0,63)=%u (63,63)=%u; wrong %d of 4096\n", texData[0], texData[63],
                       texData[63 * 64], texData[4095], bad);
                rTex = bad == 0 ? 1 : -1;
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
            st = NULL;
        }
        ID3D11DeviceContext_ClearState(ctx);
        /* 3 tessellation + PS UAV counter + indirect draw */
        {
            UINT stride = 8, offset = 0, init0 = 0;
            ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, blue);
            ID3D11DeviceContext_ClearUnorderedAccessViewUint(ctx, cntuav, zero);
            ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(ctx, 1, &rtv, NULL, 1, 1, &cntuav, &init0);
            ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
            ID3D11DeviceContext_RSSetState(ctx, rs);
            ID3D11DeviceContext_IASetInputLayout(ctx, il);
            ID3D11DeviceContext_IASetVertexBuffers(ctx, 0, 1, &vb, &stride, &offset);
            ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);
            ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
            ID3D11DeviceContext_HSSetShader(ctx, hs, NULL, 0);
            ID3D11DeviceContext_DSSetShader(ctx, ds, NULL, 0);
            ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
            ID3D11DeviceContext_DrawInstancedIndirect(ctx, iargs, 0);
            printf("    w6g tessellated DrawInstancedIndirect: done\n");
            td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) {
                ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)rt);
                if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                    const unsigned char *p = (const unsigned char *)m.pData;
                    int green = 0, blueN = 0, other = 0;
                    for (y = 0; y < 64; y++)
                        for (x = 0; x < 64; x++) {
                            const unsigned char *q = p + y * m.RowPitch + x * 4;
                            if (q[0] == 0 && q[1] == 0xFF && q[2] == 0 && q[3] == 0xFF) green++;
                            else if (q[0] == 0 && q[1] == 0 && q[2] == 0xFF && q[3] == 0xFF) blueN++;
                            else other++;
                        }
                    ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
                    ReadBuf(dev, ctx, cnt, 4, &counter);
                    printf("    w6g tessellation green %d (about 512), blue %d, other %d; PS UAV counter %u (= green)\n", green,
                           blueN, other, counter);
                    rTess = (green > 400 && green < 650 && other == 0 && counter == (UINT)green) ? 1 : -1;
                }
                ID3D11Texture2D_Release(st);
                st = NULL;
            }
        }
        ID3D11DeviceContext_ClearState(ctx);
        /* 4 GenMips + CopySubresourceRegion */
        ID3D11DeviceContext_ClearRenderTargetView(ctx, mrtv, red);
        ID3D11DeviceContext_GenerateMips(ctx, mipsrv);
        td.Width = 1; td.Height = 1;
        if (SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) {
            ID3D11DeviceContext_CopySubresourceRegion(ctx, (ID3D11Resource *)st, 0, 0, 0, 0, (ID3D11Resource *)mt, 2, NULL);
            if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
                const unsigned char *p = (const unsigned char *)m.pData;
                printf("    w6g GenMips mip 2 = %02X %02X %02X %02X (FF 00 00 FF)\n", p[0], p[1], p[2], p[3]);
                rMips = (p[0] == 0xFF && p[1] == 0 && p[2] == 0 && p[3] == 0xFF) ? 1 : -1;
                ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
            }
            ID3D11Texture2D_Release(st);
        }
        ID3D11DeviceContext_ClearState(ctx);
    }
#undef STEP
#define REL(p, T) do { if (p) T##_Release(p); } while (0)
    REL(rs, ID3D11RasterizerState); REL(il, ID3D11InputLayout); REL(ps, ID3D11PixelShader); REL(ds, ID3D11DomainShader);
    REL(hs, ID3D11HullShader); REL(vs, ID3D11VertexShader); REL(cst, ID3D11ComputeShader); REL(csb, ID3D11ComputeShader);
    REL(mipsrv, ID3D11ShaderResourceView); REL(mrtv, ID3D11RenderTargetView); REL(mt, ID3D11Texture2D);
    REL(rtv, ID3D11RenderTargetView); REL(rt, ID3D11Texture2D); REL(texuav, ID3D11UnorderedAccessView); REL(ut, ID3D11Texture2D);
    REL(vb, ID3D11Buffer); REL(iargs, ID3D11Buffer); REL(dargs, ID3D11Buffer); REL(cb, ID3D11Buffer);
    REL(cntuav, ID3D11UnorderedAccessView); REL(cnt, ID3D11Buffer); REL(outuav, ID3D11UnorderedAccessView); REL(outb, ID3D11Buffer);
    REL(insrv, ID3D11ShaderResourceView); REL(inb, ID3D11Buffer);
#undef REL
    printf("    w6g parts: buffer %s, texture %s, tessellation %s, genmips %s\n", rBuf == 1 ? "PASS" : "FAIL",
           rTex == 1 ? "PASS" : "FAIL", rTess == 1 ? "PASS" : "FAIL", rMips == 1 ? "PASS" : "FAIL");
    if (rBuf == 1 && rTex == 1 && rTess == 1 && rMips == 1)
        printf("D3D COMPUTE RESULT PASS (compute, UAVs, tessellation, indirect, GenMips)\n");
    else if (!ok) printf("D3D COMPUTE RESULT FAIL (an object was not created)\n");
    else printf("D3D COMPUTE RESULT FAIL (wrong results)\n");
    fflush(stdout);
}

/* 0.6.0 (W6d): -dxvk = the same work on DXVK + NVK called directly (no D3D
 * runtime, no swrumd.dll), with the DLLs swrumd.dll uses in System32\swrdxvk.
 * Tells "DXVK/NVK fail in this process" apart from "fail inside the runtime". */
/* 0.10.0 (W7g): the calls real programs made in W7f. ClearView with a rect,
 * Discard, SOSetTargets, Offer/Reclaim, and a shared texture opened again on
 * the same device (shared for real) and on a second device (opens, contents
 * not shared). Pixels are read back as 32-bit words. */
static int ReadTex(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, UINT *px)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *st = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    int ok = 0;
    ID3D11Texture2D_GetDesc(tex, &td);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
    if (FAILED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &st))) return 0;
    ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)st, (ID3D11Resource *)tex);
    memset(&m, 0, sizeof m);
    if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)st, 0, D3D11_MAP_READ, 0, &m)) && m.pData) {
        for (UINT y = 0; y < 64; y++) memcpy(px + y * 64, (const unsigned char *)m.pData + y * m.RowPitch, 64 * 4);
        ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)st, 0);
        ok = 1;
    }
    ID3D11Texture2D_Release(st);
    return ok;
}

/* 0.11.0 (W8a): child process: open the parent's shared texture and count green. */
static int OpenInChild(HANDLE h)
{
    char exe[MAX_PATH], cmd[MAX_PATH + 64];
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;
    DWORD code = 99;
    GetModuleFileNameA(NULL, exe, sizeof exe);
    snprintf(cmd, sizeof cmd, "\"%s\" -open %llx", exe, (unsigned long long)(UINT_PTR)h);
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    fflush(stdout);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        printf("    w8a child process: CreateProcess failed (%lu)\n", (unsigned long)GetLastError());
        return -1;
    }
    if (WaitForSingleObject(pi.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 98);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    printf("    w8a child process exit %lu (0 = saw all 4096 green)\n", (unsigned long)code);
    return code == 0 ? 1 : -1;
}

static int ChildOpen(const char *arg)
{
    static UINT px[64 * 64];
    static const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    HANDLE h = (HANDLE)(UINT_PTR)_strtoui64(arg, NULL, 16);
    IDXGIFactory1 *f = NULL;
    int ret = 3;
    if (FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f))) return 2;
    for (UINT i = 0; ret == 3; i++) {
        IDXGIAdapter1 *a = NULL;
        DXGI_ADAPTER_DESC1 d;
        if (IDXGIFactory1_EnumAdapters1(f, i, &a) != S_OK) break;
        memset(&d, 0, sizeof d);
        IDXGIAdapter1_GetDesc1(a, &d);
        if (wcsstr(d.Description, L"Nintendo Switch GPU")) {
            ID3D11Device *dev = NULL;
            ID3D11DeviceContext *ctx = NULL;
            ID3D11Texture2D *t = NULL;
            HRESULT hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &fl, 1, D3D11_SDK_VERSION,
                                           &dev, NULL, &ctx);
            printf("    w8a child: device hr=0x%08lX\n", (unsigned long)hr);
            ret = 4;
            if (dev) {
                hr = ID3D11Device_OpenSharedResource(dev, h, &IID_ID3D11Texture2D, (void **)&t);
                printf("    w8a child: OpenSharedResource(%p) hr=0x%08lX\n", h, (unsigned long)hr);
                if (t && ReadTex(dev, ctx, t, px)) {
                    int g = 0;
                    for (int k = 0; k < 64 * 64; k++) if (px[k] == 0xFF00FF00u) g++;
                    printf("    w8a child: green %d of 4096\n", g);
                    ret = g == 4096 ? 0 : 1;
                }
                if (t) ID3D11Texture2D_Release(t);
                ID3D11DeviceContext_Release(ctx);
                ID3D11Device_Release(dev);
            }
        }
        IDXGIAdapter1_Release(a);
    }
    IDXGIFactory1_Release(f);
    fflush(stdout);
    return ret;
}

static void W7g(ID3D11Device *dev, ID3D11DeviceContext *ctx, IDXGIAdapter1 *a)
{
    static const float blue[4] = { 0, 0, 1, 1 }, red[4] = { 1, 0, 0, 1 }, green[4] = { 0, 1, 0, 1 };
    static UINT px[64 * 64];
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *tex = NULL, *sh = NULL, *op = NULL, *op2 = NULL;
    ID3D11RenderTargetView *rtv = NULL, *rtv2 = NULL;
    ID3D11DeviceContext1 *c1 = NULL;
    int clearview = 0, share = 0, share2 = 0, misc = 1, child = 0;
    HRESULT hr;

    memset(&td, 0, sizeof td);
    td.Width = 64; td.Height = 64; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    hr = ID3D11DeviceContext_QueryInterface(ctx, &IID_ID3D11DeviceContext1, (void **)&c1);
    printf("    w7g QueryInterface(ID3D11DeviceContext1): hr=0x%08lX\n", (unsigned long)hr);
    if (c1 && SUCCEEDED(ID3D11Device_CreateTexture2D(dev, &td, NULL, &tex)) &&
        SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)tex, NULL, &rtv))) {
        D3D11_RECT r = { 0, 0, 32, 64 };
        int nr = 0, nb = 0;
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, blue);
        ID3D11DeviceContext1_ClearView(c1, (ID3D11View *)rtv, red, &r, 1);
        if (ReadTex(dev, ctx, tex, px)) {
            for (int i = 0; i < 64 * 64; i++) { if (px[i] == 0xFF0000FFu) nr++; else if (px[i] == 0xFFFF0000u) nb++; }
            clearview = (nr == 2048 && nb == 2048) ? 1 : -1;
        }
        printf("    w7g ClearView: red %d blue %d (want 2048 / 2048)\n", nr, nb);
        ID3D11DeviceContext1_DiscardView(c1, (ID3D11View *)rtv);
        ID3D11DeviceContext1_DiscardResource(c1, (ID3D11Resource *)tex);
        printf("    w7g DiscardView / DiscardResource: done\n");
    }
    ID3D11DeviceContext_SOSetTargets(ctx, 0, NULL, NULL);
    printf("    w7g SOSetTargets(0): done\n");
    {
        IDXGIDevice2 *dd = NULL;
        IDXGIResource *res = NULL;
        hr = ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice2, (void **)&dd);
        if (SUCCEEDED(hr) && tex) hr = ID3D11Texture2D_QueryInterface(tex, &IID_IDXGIResource, (void **)&res);
        if (SUCCEEDED(hr) && dd && res) {
            BOOL disc = TRUE;
            HRESULT h1 = IDXGIDevice2_OfferResources(dd, 1, &res, DXGI_OFFER_RESOURCE_PRIORITY_NORMAL);
            HRESULT h2 = IDXGIDevice2_ReclaimResources(dd, 1, &res, &disc);
            printf("    w7g OfferResources: hr=0x%08lX ReclaimResources: hr=0x%08lX discarded %d\n", (unsigned long)h1,
                   (unsigned long)h2, disc);
            if (FAILED(h1) || FAILED(h2)) misc = 0;
        } else {
            printf("    w7g Offer/Reclaim: no IDXGIDevice2 (hr=0x%08lX)\n", (unsigned long)hr);
        }
        if (res) IDXGIResource_Release(res);
        if (dd) IDXGIDevice2_Release(dd);
    }
    /* shared texture: same device, then a second device */
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    hr = ID3D11Device_CreateTexture2D(dev, &td, NULL, &sh);
    printf("    w7g CreateTexture2D shared BGRA: hr=0x%08lX\n", (unsigned long)hr);
    if (sh && SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)sh, NULL, &rtv2))) {
        IDXGIResource *res = NULL;
        HANDLE h = NULL;
        ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv2, green);
        ID3D11DeviceContext_Flush(ctx);
        if (SUCCEEDED(ID3D11Texture2D_QueryInterface(sh, &IID_IDXGIResource, (void **)&res))) {
            hr = IDXGIResource_GetSharedHandle(res, &h);
            printf("    w7g GetSharedHandle: hr=0x%08lX handle %p\n", (unsigned long)hr, h);
            IDXGIResource_Release(res);
        }
        if (h) {
            int ng = 0;
            hr = ID3D11Device_OpenSharedResource(dev, h, &IID_ID3D11Texture2D, (void **)&op);
            printf("    w7g OpenSharedResource (same device): hr=0x%08lX\n", (unsigned long)hr);
            if (op && ReadTex(dev, ctx, op, px)) {
                for (int i = 0; i < 64 * 64; i++) if (px[i] == 0xFF00FF00u) ng++;
                share = ng == 4096 ? 1 : -1;
            }
            printf("    w7g opened texture: green %d of 4096\n", ng);
            {
                static const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
                ID3D11Device *dev2 = NULL;
                ID3D11DeviceContext *ctx2 = NULL;
                hr = D3D11CreateDevice((IDXGIAdapter *)a, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &dev2,
                                       NULL, &ctx2);
                printf("    w7g second device: hr=0x%08lX\n", (unsigned long)hr);
                if (dev2) {
                    hr = ID3D11Device_OpenSharedResource(dev2, h, &IID_ID3D11Texture2D, (void **)&op2);
                    printf("    w7g OpenSharedResource (second device): hr=0x%08lX\n", (unsigned long)hr);
                    share2 = -1;
                    if (op2 && ReadTex(dev2, ctx2, op2, px)) {
                        int g2 = 0;
                        for (int i = 0; i < 64 * 64; i++) if (px[i] == 0xFF00FF00u) g2++;
                        printf("    w8a second device sees green %d of 4096 (4096 = shared for real)\n", g2);
                        share2 = g2 == 4096 ? 1 : -1;
                    }
                    if (op2) ID3D11Texture2D_Release(op2);
                    ID3D11DeviceContext_Release(ctx2);
                    ID3D11Device_Release(dev2);
                }
            }
            child = OpenInChild(h);
        }
    }
    if (op) ID3D11Texture2D_Release(op);
    if (rtv2) ID3D11RenderTargetView_Release(rtv2);
    if (sh) ID3D11Texture2D_Release(sh);
    if (rtv) ID3D11RenderTargetView_Release(rtv);
    if (tex) ID3D11Texture2D_Release(tex);
    if (c1) ID3D11DeviceContext1_Release(c1);
    if (clearview == 1 && share == 1 && misc)
        printf("D3D W7G RESULT PASS (ClearView, Discard, SO targets, offer/reclaim, shared texture on the same device)\n");
    else
        printf("D3D W7G RESULT FAIL (clearview %d, same-device share %d, offer/reclaim %d)\n", clearview, share, misc);
    if (share2 == 1 && child == 1)
        printf("D3D W8A RESULT PASS (shared texture contents on a second device and in another process)\n");
    else
        printf("D3D W8A RESULT FAIL (second device %d, other process %d)\n", share2, child);
    fflush(stdout);
}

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
    if (SUCCEEDED(hr)) { Work(dev, ctx); Triangle(dev, ctx); TexDepth(dev, ctx); Compute(dev, ctx); ID3D11DeviceContext_Release(ctx); ID3D11Device_Release(dev); }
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
    if (SUCCEEDED(hr) && g_work) { Work(dev, ctx); Triangle(dev, ctx); TexDepth(dev, ctx); Compute(dev, ctx); W7g(dev, ctx, a); }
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
        if (!strcmp(argv[k], "-open") && k + 1 < argc) return ChildOpen(argv[k + 1]);
    }
    IDXGIFactory1 *f = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f);
    printf("d3dprobe 0.11.0 (W8a)\n");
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
