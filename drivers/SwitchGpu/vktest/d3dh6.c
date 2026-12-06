/*
 * d3dh6: H6 Direct3D 11 test through DXVK -> Vulkan -> Mesa NVK -> GM20B.
 * Put DXVK's d3d11.dll and dxgi.dll next to this exe (and point the Vulkan
 * loader at NVK with VK_DRIVER_FILES). Offscreen, no window:
 *   1. a red/green/blue triangle (vertex positions from SV_VertexID)
 *   2. the same with a constant buffer that moves it off screen (cbuffer =
 *      Vulkan UBO in DXVK), proving the value was read
 * Shaders are compiled at run time with the system d3dcompiler_47.dll.
 * Writes C:\SwitchWOA-D3D.png and prints "H6 RESULT PASS" when both pass.
 * -swr: the switchrender adapter through the D3D11 runtime + swrumd.dll (W7a).
 * SPDX-License-Identifier: MIT
 */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define W 256
#define H 256

static const char *hlsl =
   "cbuffer Offs : register(b0) { float4 offs; };\n"
   "struct VO { float4 pos : SV_Position; float4 col : COLOR0; };\n"
   "VO vs_main(uint id : SV_VertexID) {\n"
   "   const float2 p[3] = { float2(0.0, 0.8), float2(0.8, -0.8), float2(-0.8, -0.8) };\n"
   "   const float4 c[3] = { float4(1,0,0,1), float4(0,1,0,1), float4(0,0,1,1) };\n"
   "   VO o; o.pos = float4(p[id], 0.0, 1.0) + offs; o.col = c[id]; return o;\n"
   "}\n"
   "float4 ps_main(VO i) : SV_Target { return i.col; }\n";

typedef HRESULT(WINAPI *PFN_D3DCOMPILE)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO *, ID3DInclude *, LPCSTR,
                                        LPCSTR, UINT, UINT, ID3DBlob **, ID3DBlob **);

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { \
   printf("H6: %s failed: 0x%08lX (line %d)\n", #x, (unsigned long)hr_, __LINE__); return 0; } } while (0)

static ID3D11Device *dev;
static ID3D11DeviceContext *ctx;

/* ---- PNG (stored deflate) ---- */
static uint32_t crc_table[256];
static void crc_init(void)
{
   for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++)
         c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      crc_table[n] = c;
   }
}
static uint32_t crc_update(uint32_t c, const uint8_t *p, size_t n)
{
   while (n--)
      c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
   return c;
}
static void put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
   uint8_t hdr[8];
   put32(hdr, len);
   memcpy(hdr + 4, type, 4);
   fwrite(hdr, 1, 8, f);
   if (len)
      fwrite(data, 1, len, f);
   uint32_t c = crc_update(0xFFFFFFFFu, hdr + 4, 4);
   c = crc_update(c, data, len) ^ 0xFFFFFFFFu;
   uint8_t t[4];
   put32(t, c);
   fwrite(t, 1, 4, f);
}
static void write_png(const char *path, const uint8_t *rgba, int w, int h)
{
   FILE *f = fopen(path, "wb");
   if (!f)
      return;
   static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 0x1A, 10 };
   fwrite(sig, 1, 8, f);
   uint8_t ihdr[13];
   put32(ihdr, w);
   put32(ihdr + 4, h);
   ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
   chunk(f, "IHDR", ihdr, 13);
   size_t raw_len = (size_t)h * (1 + w * 4);
   uint8_t *raw = malloc(raw_len);
   for (int y = 0; y < h; y++) {
      raw[y * (1 + w * 4)] = 0;
      memcpy(raw + y * (1 + w * 4) + 1, rgba + (size_t)y * w * 4, w * 4);
   }
   size_t blocks = (raw_len + 65534) / 65535;
   uint8_t *z = malloc(2 + raw_len + blocks * 5 + 4), *p = z;
   *p++ = 0x78; *p++ = 0x01;
   uint32_t a = 1, b = 0;
   for (size_t off = 0; off < raw_len;) {
      size_t n = raw_len - off > 65535 ? 65535 : raw_len - off;
      *p++ = (off + n == raw_len) ? 1 : 0;
      *p++ = (uint8_t)n; *p++ = (uint8_t)(n >> 8);
      *p++ = (uint8_t)~n; *p++ = (uint8_t)(~n >> 8);
      memcpy(p, raw + off, n);
      for (size_t i = 0; i < n; i++) {
         a = (a + raw[off + i]) % 65521;
         b = (b + a) % 65521;
      }
      p += n;
      off += n;
   }
   put32(p, (b << 16) | a);
   p += 4;
   chunk(f, "IDAT", z, (uint32_t)(p - z));
   chunk(f, "IEND", NULL, 0);
   fclose(f);
   free(raw);
   free(z);
}

static int draw(ID3D11VertexShader *vs, ID3D11PixelShader *ps, float offset_x, uint8_t *pix)
{
   D3D11_TEXTURE2D_DESC td = { 0 };
   td.Width = W;
   td.Height = H;
   td.MipLevels = 1;
   td.ArraySize = 1;
   td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
   td.SampleDesc.Count = 1;
   td.Usage = D3D11_USAGE_DEFAULT;
   td.BindFlags = D3D11_BIND_RENDER_TARGET;
   ID3D11Texture2D *rt, *staging;
   CHECK(ID3D11Device_CreateTexture2D(dev, &td, NULL, &rt));
   td.Usage = D3D11_USAGE_STAGING;
   td.BindFlags = 0;
   td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
   CHECK(ID3D11Device_CreateTexture2D(dev, &td, NULL, &staging));
   ID3D11RenderTargetView *rtv;
   CHECK(ID3D11Device_CreateRenderTargetView(dev, (ID3D11Resource *)rt, NULL, &rtv));

   float offs[4] = { offset_x, 0.0f, 0.0f, 0.0f };
   D3D11_BUFFER_DESC bd = { 0 };
   bd.ByteWidth = 16;
   bd.Usage = D3D11_USAGE_DEFAULT;
   bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
   D3D11_SUBRESOURCE_DATA init = { offs, 0, 0 };
   ID3D11Buffer *cb;
   CHECK(ID3D11Device_CreateBuffer(dev, &bd, &init, &cb));

   const float clear[4] = { 0.0f, 0.0f, 0.25f, 1.0f };
   ID3D11DeviceContext_OMSetRenderTargets(ctx, 1, &rtv, NULL);
   ID3D11DeviceContext_ClearRenderTargetView(ctx, rtv, clear);
   D3D11_VIEWPORT vp = { 0, 0, W, H, 0, 1 };
   ID3D11DeviceContext_RSSetViewports(ctx, 1, &vp);
   ID3D11DeviceContext_IASetPrimitiveTopology(ctx, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
   ID3D11DeviceContext_IASetInputLayout(ctx, NULL);
   ID3D11DeviceContext_VSSetShader(ctx, vs, NULL, 0);
   ID3D11DeviceContext_VSSetConstantBuffers(ctx, 0, 1, &cb);
   ID3D11DeviceContext_PSSetShader(ctx, ps, NULL, 0);
   ID3D11DeviceContext_Draw(ctx, 3, 0);
   ID3D11DeviceContext_CopyResource(ctx, (ID3D11Resource *)staging, (ID3D11Resource *)rt);

   D3D11_MAPPED_SUBRESOURCE m;
   DWORD t0 = GetTickCount();
   CHECK(ID3D11DeviceContext_Map(ctx, (ID3D11Resource *)staging, 0, D3D11_MAP_READ, 0, &m));
   printf("H6:   draw + copy + map in %lu ms\n", GetTickCount() - t0);
   for (int y = 0; y < H; y++)
      memcpy(pix + (size_t)y * W * 4, (uint8_t *)m.pData + (size_t)y * m.RowPitch, W * 4);
   ID3D11DeviceContext_Unmap(ctx, (ID3D11Resource *)staging, 0);
   ID3D11Buffer_Release(cb);
   ID3D11RenderTargetView_Release(rtv);
   ID3D11Texture2D_Release(staging);
   ID3D11Texture2D_Release(rt);
   return 1;
}

static int check(const uint8_t *pix, int moved)
{
   struct { int x, y, kind; } pts[] = {
      { 3, 3, 0 }, { 252, 3, 0 }, { 128, 250, 0 }, { 128, 36, 1 }, { 220, 224, 2 }, { 36, 224, 3 }, { 128, 150, 4 },
   };
   int ok = 1;
   for (unsigned i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
      const uint8_t *p = pix + ((size_t)pts[i].y * W + pts[i].x) * 4;
      int r = p[0], g = p[1], b = p[2], good;
      int kind = moved ? 0 : pts[i].kind;
      switch (kind) {
      case 0: good = r == 0 && g == 0 && b >= 62 && b <= 66; break;
      case 1: good = r > 180 && g < 60 && b < 60; break;
      case 2: good = g > 180 && r < 60 && b < 60; break;
      case 3: good = b > 180 && r < 60 && g < 60; break;
      default: good = r + g + b >= 250 && r + g + b <= 260 && r > 20 && g > 20 && b > 20; break;
      }
      printf("H6:   pixel (%3d,%3d) = %3d %3d %3d %s\n", pts[i].x, pts[i].y, r, g, b, good ? "OK" : "WRONG");
      ok &= good;
   }
   return ok;
}

/* -swr (W7a): use the switchrender adapter ("Nintendo Switch GPU") through the
 * Windows D3D11 runtime and swrumd.dll instead of the default adapter.
 * *wanted is set when -swr was given; NULL then means "not found". */
static IDXGIAdapter *swr_adapter(int argc, char **argv, int *wanted)
{
   IDXGIFactory1 *f = NULL;
   IDXGIAdapter1 *a = NULL;
   *wanted = 0;
   for (int i = 1; i < argc; i++)
      if (!strcmp(argv[i], "-swr"))
         *wanted = 1;
   if (!*wanted || FAILED(CreateDXGIFactory1(&IID_IDXGIFactory1, (void **)&f)))
      return NULL;
   for (UINT i = 0; IDXGIFactory1_EnumAdapters1(f, i, &a) == S_OK; i++) {
      DXGI_ADAPTER_DESC1 d;
      if (SUCCEEDED(IDXGIAdapter1_GetDesc1(a, &d)) && wcsstr(d.Description, L"Nintendo Switch GPU")) {
         IDXGIFactory1_Release(f);
         return (IDXGIAdapter *)a;
      }
      IDXGIAdapter1_Release(a);
   }
   IDXGIFactory1_Release(f);
   return NULL;
}

int main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   char path[MAX_PATH];
   GetModuleFileNameA(GetModuleHandleA("d3d11.dll") ? GetModuleHandleA("d3d11.dll") : NULL, path, sizeof(path));

   HMODULE dc = LoadLibraryA("d3dcompiler_47.dll");
   PFN_D3DCOMPILE compile = dc ? (PFN_D3DCOMPILE)(void *)GetProcAddress(dc, "D3DCompile") : NULL;
   if (!compile) {
      printf("H6: d3dcompiler_47.dll / D3DCompile not found\n");
      printf("H6 RESULT FAIL\n");
      return 1;
   }

   D3D_FEATURE_LEVEL fl = 0;
   const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0 };
   int swr = 0;
   IDXGIAdapter *adapter = swr_adapter(argc, argv, &swr);
   if (swr && !adapter) {
      printf("H6: -swr: switchrender adapter not found\n");
      printf("H6 RESULT FAIL\n");
      return 1;
   }
   HRESULT hr = D3D11CreateDevice(adapter, adapter ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, NULL, 0, want, 1,
                                  D3D11_SDK_VERSION, &dev, &fl, &ctx);
   if (FAILED(hr)) {
      printf("H6: D3D11CreateDevice failed: 0x%08lX\n", (unsigned long)hr);
      printf("H6 RESULT FAIL\n");
      return 1;
   }
   GetModuleFileNameA(GetModuleHandleA("d3d11.dll"), path, sizeof(path));
   printf("H6: d3d11.dll = %s\n", path);
   printf("H6: feature level 0x%x\n", (unsigned)fl);

   IDXGIDevice *xd;
   if (SUCCEEDED(ID3D11Device_QueryInterface(dev, &IID_IDXGIDevice, (void **)&xd))) {
      IDXGIAdapter *ad;
      if (SUCCEEDED(IDXGIDevice_GetAdapter(xd, &ad))) {
         DXGI_ADAPTER_DESC desc;
         if (SUCCEEDED(IDXGIAdapter_GetDesc(ad, &desc)))
            printf("H6: adapter \"%ls\" (vendor 0x%04x device 0x%04x)\n", desc.Description, desc.VendorId, desc.DeviceId);
         IDXGIAdapter_Release(ad);
      }
      IDXGIDevice_Release(xd);
   }

   ID3DBlob *vsb = NULL, *psb = NULL, *err = NULL;
   if (FAILED(compile(hlsl, strlen(hlsl), "h6", NULL, NULL, "vs_main", "vs_5_0", 0, 0, &vsb, &err)) ||
       FAILED(compile(hlsl, strlen(hlsl), "h6", NULL, NULL, "ps_main", "ps_5_0", 0, 0, &psb, &err))) {
      printf("H6: shader compile failed: %s\n", err ? (const char *)ID3D10Blob_GetBufferPointer(err) : "?");
      printf("H6 RESULT FAIL\n");
      return 1;
   }
   ID3D11VertexShader *vs;
   ID3D11PixelShader *ps;
   CHECK(ID3D11Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), NULL, &vs));
   CHECK(ID3D11Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), NULL, &ps));

   static uint8_t pix[W * H * 4];
   printf("H6: --- triangle ---\n");
   int ok1 = draw(vs, ps, 0.0f, pix) && check(pix, 0);
   crc_init();
   write_png("C:\\SwitchWOA-D3D.png", pix, W, H);
   printf("H6: triangle %s (image C:\\SwitchWOA-D3D.png)\n", ok1 ? "OK" : "FAILED");
   printf("H6: --- constant buffer moves it off screen ---\n");
   int ok2 = draw(vs, ps, 5.0f, pix) && check(pix, 1);
   printf("H6: constant buffer %s\n", ok2 ? "OK" : "FAILED");
   printf("H6 RESULT %s\n", ok1 && ok2 ? "PASS" : "FAIL");
   return ok1 && ok2 ? 0 : 1;
}
