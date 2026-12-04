/*
 * d3dh6w: H6 windowed Direct3D 11 test (DXGI swap chain) through DXVK.
 * A turning red/green/blue triangle (the angle comes from a constant buffer
 * updated every frame) in an 800x480 window for 600 frames, then it closes
 * itself and prints the frame rate. Prints "H6W RESULT PASS" when all
 * frames were presented without an error.
 * SPDX-License-Identifier: MIT
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#define WIDTH 800
#define HEIGHT 480
#define FRAMES 600

static const char *hlsl =
   "cbuffer Frame : register(b0) { float4 rot; };\n" /* x = cos, y = sin, z = aspect */
   "struct VO { float4 pos : SV_Position; float4 col : COLOR0; };\n"
   "VO vs_main(uint id : SV_VertexID) {\n"
   "   const float2 p[3] = { float2(0.0, 0.8), float2(0.7, -0.6), float2(-0.7, -0.6) };\n"
   "   const float4 c[3] = { float4(1,0,0,1), float4(0,1,0,1), float4(0,0,1,1) };\n"
   "   float2 q = float2(p[id].x * rot.x - p[id].y * rot.y, p[id].x * rot.y + p[id].y * rot.x);\n"
   "   VO o; o.pos = float4(q.x / rot.z, q.y, 0.0, 1.0); o.col = c[id]; return o;\n"
   "}\n"
   "float4 ps_main(VO i) : SV_Target { return i.col; }\n";

typedef HRESULT(WINAPI *PFN_D3DCOMPILE)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR,
                                        LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

static LRESULT CALLBACK wndproc(HWND h, UINT m, WPARAM w, LPARAM l)
{
   if (m == WM_CLOSE) {
      PostQuitMessage(0);
      return 0;
   }
   return DefWindowProcA(h, m, w, l);
}

#define FAIL(...) do { printf("H6W: " __VA_ARGS__); printf("\nH6W RESULT FAIL\n"); return 1; } while (0)

int main(void)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
   PFN_D3DCOMPILE compile = dc ? (PFN_D3DCOMPILE)(void *)GetProcAddress(dc, "D3DCompile") : NULL;
   if (!compile)
      FAIL("d3dcompiler_47.dll / D3DCompile not found");

   WNDCLASSA wc = { 0 };
   wc.lpfnWndProc = wndproc;
   wc.hInstance = GetModuleHandleA(NULL);
   wc.lpszClassName = "d3dh6w";
   wc.hCursor = LoadCursor(NULL, IDC_ARROW);
   RegisterClassA(&wc);
   RECT r = { 0, 0, WIDTH, HEIGHT };
   AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
   HWND hwnd = CreateWindowA("d3dh6w", "Direct3D 11 on GM20B (DXVK + NVK)", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                             40, 40, r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
   if (!hwnd)
      FAIL("CreateWindow failed");

   DXGI_SWAP_CHAIN_DESC sd = { 0 };
   sd.BufferDesc.Width = WIDTH;
   sd.BufferDesc.Height = HEIGHT;
   sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   sd.SampleDesc.Count = 1;
   sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
   sd.BufferCount = 2;
   sd.OutputWindow = hwnd;
   sd.Windowed = TRUE;
   sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
   ID3D11Device *dev;
   ID3D11DeviceContext *ctx;
   IDXGISwapChain *sc;
   D3D_FEATURE_LEVEL fl;
   const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0 };
   HRESULT hr = D3D11CreateDeviceAndSwapChain(NULL, D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 1, D3D11_SDK_VERSION,
                                              &sd, &sc, &dev, &fl, &ctx);
   if (FAILED(hr))
      FAIL("D3D11CreateDeviceAndSwapChain failed: 0x%08lX", (unsigned long)hr);

   IDXGIDevice *xd;
   if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd))) {
      IDXGIAdapter *ad;
      if (SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad))) {
         DXGI_ADAPTER_DESC desc;
         if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)))
            printf("H6W: adapter \"%ls\"\n", desc.Description);
         IDXGIAdapter_Release(ad);
      }
      IDXGIDevice_Release(xd);
   }

   ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
   if (FAILED(compile(hlsl, strlen(hlsl), "h6w", NULL, NULL, "vs_main", "vs_5_0", 0, 0, &vsb, &err)) ||
       FAILED(compile(hlsl, strlen(hlsl), "h6w", NULL, NULL, "ps_main", "ps_5_0", 0, 0, &psb, &err)))
      FAIL("shader compile failed: %s", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
   ID3D11VertexShader *vs;
   ID3D11PixelShader *ps;
   if (FAILED(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs)) ||
       FAILED(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps)))
      FAIL("CreateVertexShader/CreatePixelShader failed");

   ID3D11Texture2D *bb;
   ID3D11RenderTargetView *rtv;
   if (FAILED(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D11Texture2D, (void **)&bb)) ||
       FAILED(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)bb, NULL, &rtv)))
      FAIL("back buffer / render target view failed");

   D3D11_BUFFER_DESC bd = { 0 };
   bd.ByteWidth = 16;
   bd.Usage = D3D11_USAGE_DYNAMIC;
   bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
   bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
   ID3D11Buffer *cb;
   if (FAILED(ID3D11Device_CreateBuffer(dev, &bd, NULL, &cb)))
      FAIL("CreateBuffer (constant buffer) failed");

   LARGE_INTEGER f, t0, t1;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&t0);
   int frame = 0, ok = 1;
   MSG msg;
   while (frame < FRAMES) {
      while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
         if (msg.message == WM_QUIT)
            frame = FRAMES;
         TranslateMessage(&msg);
         DispatchMessageA(&msg);
      }
      if (frame >= FRAMES)
         break;
      float a = frame * 0.03f;
      D3D11_MAPPED_SUBRESOURCE m;
      if (SUCCEEDED(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
         float *v = m.pData;
         v[0] = cosf(a); v[1] = sinf(a); v[2] = (float)WIDTH / HEIGHT; v[3] = 0.0f;
         ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)cb, 0);
      }
      const float clear[4] = { 0.05f, 0.05f, 0.2f, 1.0f };
      ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
      ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
      D3D11_VIEWPORT vp = { 0, 0, WIDTH, HEIGHT, 0, 1 };
      ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
      ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
      ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
      ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
      ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
      ID3D11DeviceContext_Draw(ctx, 3, 0);
      hr = IDXGISwapChain_Present(sc, 1, 0);
      if (FAILED(hr)) {
         printf("H6W: Present failed at frame %d: 0x%08lX\n", frame, (unsigned long)hr);
         ok = 0;
         break;
      }
      frame++;
   }
   QueryPerformanceCounter(&t1);
   double sec = (double)(t1.QuadPart - t0.QuadPart) / (double)f.QuadPart;
   printf("H6W: %d frames in %.1f s = %.1f fps (%dx%d, FLIP_DISCARD, sync interval 1)\n", frame, sec,
          sec > 0 ? frame / sec : 0.0, WIDTH, HEIGHT);
   DestroyWindow(hwnd);
   ok = ok && frame == FRAMES;
   printf("H6W RESULT %s\n", ok ? "PASS" : "FAIL");
   return ok ? 0 : 1;
}
