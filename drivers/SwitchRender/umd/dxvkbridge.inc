static void ProfNote(void);   /* presentbridge.inc (0.26.0 sampler) */
/* dxvkbridge.inc - W6d (swrumd 0.9.0): the D3D11 DDI calls go to DXVK.
 *
 * DXVK (d3d11 + dxgi, renamed swr_d3d11.dll / swr_dxgi.dll so they never clash
 * with the system d3d11.dll / dxgi.dll in the process), the Vulkan loader and
 * NVK live in System32\swrdxvk (installed by switchrender.inf). The UMD loads
 * them by full path, creates a DXVK DXGI factory, takes its first adapter (the
 * GM20B through NVK) and makes an ID3D11Device with D3D11CoreCreateDevice.
 *
 * First scope (W6d): Texture2D and Buffer resources, render target views,
 * ClearRenderTargetView, ResourceCopy, Map/Unmap, Flush and the Destroy calls.
 * Everything else stays a logging stub. Included by swrumd.c. */

#define COBJMACROS
#include <d3d11.h>
#include <dxgi.h>

typedef HRESULT(WINAPI *PFN_CREATEDXGIFACTORY1)(REFIID, void **);
/* DXVK's own D3D11CreateDevice (its D3D11CoreCreateDevice takes 10 arguments, not
 * the 6 of the Windows one: calling it with 6 crashed in 0.9.0). With an adapter
 * DXVK gets the factory from the adapter, so the system dxgi.dll is not used. */
typedef HRESULT(WINAPI *PFN_D3D11CREATEDEVICE)(IDXGIAdapter *, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL *,
                                               UINT, UINT, ID3D11Device **, D3D_FEATURE_LEVEL *, ID3D11DeviceContext **);

static IDXGIFactory1 *g_dxFactory;
static IDXGIAdapter1 *g_dxAdapter;
static PFN_D3D11CREATEDEVICE g_dxCreate;
static HRESULT g_dxInitHr = S_FALSE;    /* S_FALSE = not tried yet */
static char g_dxDir[MAX_PATH];

static HMODULE DxLoad(const char *name)
{
    char path[MAX_PATH];
    HMODULE h;
    snprintf(path, sizeof(path), "%s\\%s", g_dxDir, name);
    h = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    Log("bridge: load %s -> %p (error %lu)", path, (void *)h, h ? 0ul : (unsigned long)GetLastError());
    return h;
}

/* Once per process. The DLLs stay loaded. */
static HRESULT DxInit(void)
{
    char icd[MAX_PATH];
    HMODULE hDxgi, hD3d11;
    PFN_CREATEDXGIFACTORY1 createFactory;
    DXGI_ADAPTER_DESC1 d;
    HRESULT hr;

    if (g_dxInitHr != S_FALSE) return g_dxInitHr;
    g_dxInitHr = E_FAIL;
    GetSystemDirectoryA(g_dxDir, sizeof(g_dxDir) - 16);
    lstrcatA(g_dxDir, "\\swrdxvk");
    snprintf(icd, sizeof(icd), "%s\\nouveau_icd.json", g_dxDir);
    SetEnvironmentVariableA("VK_DRIVER_FILES", icd);
    SetEnvironmentVariableA("LOADER_USE_UNSAFE_FILE_SEARCH", "1");   /* the loader ignores VK_DRIVER_FILES when elevated otherwise */
    /* 0.20.1 (W8b1): dwm.exe and the IDD host log into C:\Users\Public\swidd (the kit
     * makes it writable for them), one NVK trace per process. */
    {
        BOOL idd = lstrcmpiA(g_exe, "dwm.exe") == 0 || lstrcmpiA(g_exe, "WUDFHost.exe") == 0;
        char tr[MAX_PATH];
        const char *dir = idd ? "C:\\Users\\Public\\swidd" : "C:\\Users\\Public";
        SetEnvironmentVariableA("DXVK_LOG_PATH", dir);
        SetEnvironmentVariableA("DXVK_LOG_LEVEL", "info");
        if (idd) {
            snprintf(tr, sizeof(tr), "%s\\swgpu-trace-%s-%lu.txt", dir, g_exe, GetCurrentProcessId());
            _putenv_s("SWGPU_TRACE", tr);
        }
    }
    /* NVK reads these with the CRT getenv(), which does not see SetEnvironmentVariable
     * (0.9.2 got no trace): _putenv_s updates the shared UCRT table and the process. */
    if (!getenv("SWGPU_TRACE"))
        _putenv_s("SWGPU_TRACE", "C:\\Users\\Public\\swgpu-trace-umd.txt");   /* NVK bring-up trace + vk_error messages */
    /* W7e: NVK caches HOST_CACHED (non-coherent) mappings only with this; DXVK
     * never uses that type, only vkreadback.inc does. */
    _putenv_s("SWGPU_CACHED", "all");
    _putenv_s("MESA_LOG", "file");
    _putenv_s("MESA_LOG_FILE", "C:\\Users\\Public\\swgpu-mesa-umd.txt");
    if (!DxLoad("vulkan-1.dll")) return g_dxInitHr;                  /* DXVK's LoadLibrary("vulkan-1.dll") gets this one */
    hDxgi = DxLoad("swr_dxgi.dll");
    hD3d11 = DxLoad("swr_d3d11.dll");
    if (!hDxgi || !hD3d11) return g_dxInitHr;
    createFactory = (PFN_CREATEDXGIFACTORY1)(void *)GetProcAddress(hDxgi, "CreateDXGIFactory1");
    g_dxCreate = (PFN_D3D11CREATEDEVICE)(void *)GetProcAddress(hD3d11, "D3D11CreateDevice");
    if (!createFactory || !g_dxCreate) { Log("bridge: DXVK exports missing"); return g_dxInitHr; }
    hr = createFactory(&IID_IDXGIFactory1, (void **)&g_dxFactory);
    Log("bridge: DXVK CreateDXGIFactory1 -> 0x%08lX", (unsigned long)hr);
    if (FAILED(hr)) return g_dxInitHr = hr;
    hr = IDXGIFactory1_EnumAdapters1(g_dxFactory, 0, &g_dxAdapter);
    Log("bridge: DXVK EnumAdapters1(0) -> 0x%08lX", (unsigned long)hr);
    if (FAILED(hr)) return g_dxInitHr = hr;
    memset(&d, 0, sizeof(d));
    IDXGIAdapter1_GetDesc1(g_dxAdapter, &d);
    Log("bridge: DXVK adapter \"%ls\" ven 0x%04X dev 0x%04X", d.Description, d.VendorId, d.DeviceId);
    return g_dxInitHr = S_OK;
}

/* ---- objects kept in the runtime's private memory (64 bytes each) ---------- */

typedef struct SWR_DEV {
    ID3D11Device *Dev;
    ID3D11DeviceContext *Ctx;
    D3D10DDI_HRTCORELAYER RtCore;
    const D3D10DDI_CORELAYER_DEVICECALLBACKS *Cb;
    /* W7b: CPU present (presentbridge.inc) */
    ID3D11Texture2D *PresStage[2];   /* W7d: ring of 2, the previous frame is read */
    UINT PresW, PresH, PresFmt;
    UINT PresCopies;                  /* frames copied into the ring */
    double PresT[5];                  /* W7d: summed ms: copy, map wait, swizzle, gdi, total */
    UINT PresTN;
    struct SWR_VKRB *Vk;              /* W7e: Vulkan readback into cached memory (vkreadback.inc) */
    HWND PresWnd;
    void *PresBits;
    UINT PresBitsSize;
    /* W7c: kernel allocations for shared / displayable resources */
    HANDLE RtDevice;
    const D3DDDI_DEVICECALLBACKS *Kt;
    /* 0.21.0 (W8b1): kernel present (DWM's IDD swap chain) */
    DXGI_DDI_BASE_CALLBACKS *DxgiCb;
    HANDLE KmCtx;                     /* switchrender context made with CreateContextCb, 0 = none yet */
    BOOL KmCtxFailed;
    ID3D11Query *PresQuery;           /* DXVK event query: GPU done before the kernel present */
    struct SWR_KMA *Kma;              /* 0.23.0: present thread (presentbridge.inc) */
} SWR_DEV;
_Static_assert(sizeof(SWR_DEV) <= 256, "fits CalcPrivateDeviceSize");

typedef struct SWR_RES {
    ID3D11Resource *Res;
    UINT Dim;
    UINT Samples;       /* W6f: >1 = multisampled (views pick the MS dimensions) */
    HANDLE RtRes;       /* W7c: runtime resource handle (for DeallocateCb) */
    D3DKMT_HANDLE KmRes, KmAlloc;   /* W7c: kernel resource / allocation, 0 = none */
} SWR_RES;

typedef struct SWR_RTV {
    ID3D11RenderTargetView *Rtv;
    /* 0.21.1: RotateResourceIdentities swaps the DXVK textures under the DDI
     * resources; the view is made again when its resource's texture changed. */
    struct SWR_RES *Res;
    ID3D11Resource *Made;             /* the texture Rtv was made from (not referenced) */
    D3D11_RENDER_TARGET_VIEW_DESC Desc;
} SWR_RTV;

static ID3D11RenderTargetView *RtvGet(SWR_RTV *v);

_Static_assert(sizeof(SWR_RES) <= 64 && sizeof(SWR_RTV) <= 64, "fits the Calc*Size answer");

#define DEV(h) ((SWR_DEV *)(h).pDrvPrivate)
#define RES(h) ((SWR_RES *)(h).pDrvPrivate)
#define RTV(h) ((SWR_RTV *)(h).pDrvPrivate)

static void DevError(SWR_DEV *d, HRESULT hr, const char *what)
{
    Log("bridge: %s failed 0x%08lX", what, (unsigned long)hr);
    if (d->Cb && d->Cb->pfnSetErrorCb) d->Cb->pfnSetErrorCb(d->RtCore, hr);
}

static UINT BindToD3D11(UINT b)
{
    return (b & 0x7F) | ((b & D3D11_DDI_BIND_UNORDERED_ACCESS) ? D3D11_BIND_UNORDERED_ACCESS : 0);
}

static UINT CpuToD3D11(UINT m)
{
    return ((m & D3D10_DDI_CPU_ACCESS_WRITE) ? D3D11_CPU_ACCESS_WRITE : 0) |
           ((m & D3D10_DDI_CPU_ACCESS_READ) ? D3D11_CPU_ACCESS_READ : 0);
}

/* DDI misc flags that mean the same in D3D11: generate mips, indirect args,
 * raw views, structured, resource clamp. (Cube is a resource dimension.) */
static UINT MiscToD3D11(UINT m)
{
    return m & (0x1 | 0x10 | 0x20 | 0x40 | 0x80);
}

/* W8a: SWRUMD_SHARE=0 makes kernel-allocated textures unshared again (W7g). */
static BOOL ShareEnabled(void)
{
    static LONG v = -1;
    if (v < 0) {
        char e[8];
        DWORD n = GetEnvironmentVariableA("SWRUMD_SHARE", e, sizeof(e));
        InterlockedExchange(&v, (n > 0 && n < sizeof(e) && e[0] == '0') ? 0 : 1);
    }
    return v != 0;
}

/* ---- W7c: kernel allocations --------------------------------------------------
 * Swap chain back buffers of a flip-model swap chain are created SHARED (+
 * DISPLAYABLE_SURFACE): the runtime then needs a kernel resource to share. The
 * pixels stay in the DXVK texture; the switchrender allocation (aperture segment)
 * is the kernel object that carries the size and format. Private data layout =
 * SWR_ALLOC_DATA in switchrender.c. */
#define SWR_ALLOC_MAGIC 0x52574153u
typedef struct SWR_ALLOC_DATA {
    UINT Magic, Width, Height, Pitch, Format, Reserved;
    UINT64 Size;
} SWR_ALLOC_DATA;
_Static_assert(sizeof(SWR_ALLOC_DATA) == 32, "SwitchRender allocation ABI");

#define SWR_MISC_KERNEL (0x2u | 0x2000u | 0x20000u)   /* SHARED, CROSS_ADAPTER, DISPLAYABLE_SURFACE */

static UINT DxgiToDdiFormat(UINT f)
{
    switch (f) {
    case 28: case 29: return 32;   /* R8G8B8A8 -> D3DDDIFMT_A8B8G8R8 */
    case 87: case 91: return 21;   /* B8G8R8A8 -> D3DDDIFMT_A8R8G8B8 */
    case 88: case 93: return 22;   /* B8G8R8X8 -> D3DDDIFMT_X8R8G8B8 */
    default: return 0;
    }
}

/* 0.21.3 (W8b1): hang watchdog. dwm.exe stops inside DXVK's shared texture
 * creation (often the 2nd one). If a watched call is still running after 5 s,
 * a minidump with every thread's stack is written once per process to
 * C:\Users\Public\swidd\hang-<exe>-<pid>.dmp (the kit collects it). */
typedef BOOL (WINAPI *PFN_MDWD)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);
static volatile LONG g_hangDumped;
typedef struct HANG_WATCH { HANDLE Ev; char What[96]; } HANG_WATCH;

static DWORD WINAPI HangWatchThread(LPVOID p)
{
    HANG_WATCH *w = (HANG_WATCH *)p;
    if (WaitForSingleObject(w->Ev, 5000) == WAIT_TIMEOUT) {
        Log("hang watchdog: %s still running after 5 s", w->What);
        if (!InterlockedExchange(&g_hangDumped, 1)) {
            char path[MAX_PATH];
            HMODULE dh = LoadLibraryA("dbghelp.dll");
            PFN_MDWD mdwd = dh ? (PFN_MDWD)(void *)GetProcAddress(dh, "MiniDumpWriteDump") : NULL;
            HANDLE f;
            BOOL ok = FALSE;
            snprintf(path, sizeof(path), "C:\\Users\\Public\\swidd\\hang-%s-%lu.dmp", g_exe, GetCurrentProcessId());
            f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
            if (f != INVALID_HANDLE_VALUE && mdwd) {
                ok = mdwd(GetCurrentProcess(), GetCurrentProcessId(), f,
                          (MINIDUMP_TYPE)(MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithUnloadedModules |
                                          MiniDumpWithIndirectlyReferencedMemory), NULL, NULL, NULL);
            }
            Log("hang watchdog: minidump %s -> %s (error %lu)", path, ok ? "written" : "FAILED", ok ? 0 : GetLastError());
            if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
        }
        WaitForSingleObject(w->Ev, INFINITE);
        Log("hang watchdog: %s finished after all", w->What);
    }
    CloseHandle(w->Ev);
    free(w);
    return 0;
}

/* Returns the event to signal when the call is done (NULL if no watch). */
static HANDLE HangWatchStart(const char *what)
{
    HANG_WATCH *w = (HANG_WATCH *)calloc(1, sizeof(*w));
    HANDLE ev, th;
    if (!w) return NULL;
    ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev || !DuplicateHandle(GetCurrentProcess(), ev, GetCurrentProcess(), &w->Ev, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        if (ev) CloseHandle(ev);
        free(w);
        return NULL;
    }
    lstrcpynA(w->What, what, sizeof(w->What));
    th = CreateThread(NULL, 0, HangWatchThread, w, 0, NULL);
    if (!th) { CloseHandle(w->Ev); free(w); CloseHandle(ev); return NULL; }
    CloseHandle(th);
    return ev;
}

static void HangWatchEnd(HANDLE ev)
{
    if (!ev) return;
    SetEvent(ev);
    CloseHandle(ev);
}

static UINT ShareRegister(ID3D11Resource *res, UINT token);   /* W7g: stubbridge.inc */
static void ShareForget(ID3D11Resource *res);

/* W8a: the KMT handle (switchgpu share token) of a DXVK shared texture, or 0. */
static UINT SharedToken(ID3D11Resource *res)
{
    IDXGIResource *dr = NULL;
    HANDLE h = NULL;
    if (!res || FAILED(ID3D11Resource_QueryInterface(res, &IID_IDXGIResource, (void **)&dr))) return 0;
    if (FAILED(IDXGIResource_GetSharedHandle(dr, &h))) h = NULL;
    IDXGIResource_Release(dr);
    return ((UINT)(UINT_PTR)h & 0x80000000u) ? (UINT)(UINT_PTR)h : 0;
}

static void KernelAllocate(SWR_DEV *d, SWR_RES *r, const D3D11DDIARG_CREATERESOURCE *a, HANDLE hRt)
{
    D3DDDICB_ALLOCATE cb;
    D3DDDI_ALLOCATIONINFO ai;
    SWR_ALLOC_DATA pd;
    HRESULT hr;
    UINT w = a->pMipInfoList[0].TexelWidth, h = a->pMipInfoList[0].TexelHeight;
    if (!d->Kt || !d->Kt->pfnAllocateCb) { Log("bridge: kernel allocation: no AllocateCb"); return; }
    memset(&pd, 0, sizeof(pd));
    pd.Magic = SWR_ALLOC_MAGIC;
    pd.Width = w;
    pd.Height = h ? h : 1;
    pd.Pitch = w * 4;
    pd.Format = DxgiToDdiFormat((UINT)a->Format);
    pd.Size = (UINT64)pd.Pitch * pd.Height;
    pd.Reserved = ShareRegister(r->Res, SharedToken(r->Res));   /* W7g/W8a: how OpenResource finds it */
    memset(&ai, 0, sizeof(ai));
    ai.pPrivateDriverData = &pd;
    ai.PrivateDriverDataSize = sizeof(pd);
    if (a->pPrimaryDesc) {
        ai.VidPnSourceId = a->pPrimaryDesc->VidPnSourceId;
        ai.Flags.Primary = 1;
    }
    memset(&cb, 0, sizeof(cb));
    cb.hResource = hRt;
    cb.NumAllocations = 1;
    cb.pAllocationInfo = &ai;
    hr = d->Kt->pfnAllocateCb(d->RtDevice, &cb);
    Log("bridge: kernel allocation %ux%u fmt %u (ddi %u) misc 0x%X%s -> 0x%08lX resource 0x%X allocation 0x%X", w, h,
        (UINT)a->Format, pd.Format, a->MiscFlags, a->pPrimaryDesc ? " primary" : "", (unsigned long)hr, cb.hKMResource,
        ai.hAllocation);
    if (FAILED(hr)) { DevError(d, hr, "AllocateCb"); return; }
    r->RtRes = hRt;
    r->KmRes = cb.hKMResource;
    r->KmAlloc = ai.hAllocation;
}

static VOID APIENTRY BrCreateResource(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATERESOURCE *a,
                                      D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *r = RES(hResource);
    D3D11_SUBRESOURCE_DATA init[64];
    D3D11_SUBRESOURCE_DATA *pInit = NULL;
    HRESULT hr = E_NOTIMPL;
    UINT n = a->MipLevels * (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE3D ? 1 : a->ArraySize) *
             (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE && a->ArraySize % 6 ? 6 : 1), i;
    (void)hRt;
    memset(r, 0, sizeof(*r));
    r->Dim = (UINT)a->ResourceDimension;
    if (a->pPrimaryDesc || (a->MiscFlags & ~(0x1u | 0x10u | 0x20u | 0x40u | 0x80u)))   /* W7a: swap chain / shared */
        Log("bridge: CreateResource dim %u misc 0x%X bind 0x%X primary %s (source %u, %ux%u)", (UINT)a->ResourceDimension,
            a->MiscFlags, a->BindFlags, a->pPrimaryDesc ? "yes" : "no", a->pPrimaryDesc ? (UINT)a->pPrimaryDesc->VidPnSourceId : 0,
            a->pPrimaryDesc ? a->pPrimaryDesc->ModeDesc.Width : 0, a->pPrimaryDesc ? a->pPrimaryDesc->ModeDesc.Height : 0);
    if (a->pInitialDataUP && n <= 64) {
        for (i = 0; i < n; i++) {
            init[i].pSysMem = a->pInitialDataUP[i].pSysMem;
            init[i].SysMemPitch = a->pInitialDataUP[i].SysMemPitch;
            init[i].SysMemSlicePitch = a->pInitialDataUP[i].SysMemSlicePitch;
        }
        pInit = init;
    }
    r->Samples = a->SampleDesc.Count;
    if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D || a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE) {
        D3D11_TEXTURE2D_DESC td;
        memset(&td, 0, sizeof(td));
        td.Width = a->pMipInfoList[0].TexelWidth;
        td.Height = a->pMipInfoList[0].TexelHeight;
        td.MipLevels = a->MipLevels;
        td.ArraySize = a->ArraySize;
        td.Format = a->Format;
        td.SampleDesc = a->SampleDesc;
        td.Usage = (D3D11_USAGE)a->Usage;
        td.BindFlags = BindToD3D11(a->BindFlags);
        td.CPUAccessFlags = CpuToD3D11(a->MapFlags);
        td.MiscFlags = MiscToD3D11(a->MiscFlags);
        if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE) {
            td.MiscFlags |= D3D11_RESOURCE_MISC_TEXTURECUBE;
            if (td.ArraySize % 6) td.ArraySize *= 6;    /* faces, whichever way the runtime counts */
        }
        if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && ((a->MiscFlags & SWR_MISC_KERNEL) || a->pPrimaryDesc) &&
            ShareEnabled()) {
            /* W8a: a DXVK shared texture, so that other devices / processes
             * open the same memory (KMT token in the kernel allocation). */
            D3D11_TEXTURE2D_DESC sd = td;
            sd.MiscFlags |= D3D11_RESOURCE_MISC_SHARED;
            /* 0.20.1: DXVK flushes and waits for the GPU here; dwm.exe stopped in this call. */
            Log("bridge: shared tex2d %ux%u fmt %u: DXVK create (flush + GPU wait) ...", sd.Width, sd.Height, (UINT)sd.Format);
            {
                HANDLE wd = HangWatchStart("shared tex2d create");
                hr = ID3D11Device_CreateTexture2D(d->Dev, &sd, pInit, (ID3D11Texture2D **)&r->Res);
                HangWatchEnd(wd);
            }
            if (FAILED(hr)) {
                Log("bridge: shared tex2d %ux%u fmt %u -> 0x%08lX, making it unshared", sd.Width, sd.Height,
                    (UINT)sd.Format, (unsigned long)hr);
                r->Res = NULL;
            } else {
                td = sd;
            }
        }
        if (!r->Res)
            hr = ID3D11Device_CreateTexture2D(d->Dev, &td, pInit, (ID3D11Texture2D **)&r->Res);
        Log("bridge: CreateResource tex2d%s %ux%u x%u mips %u fmt %u usage %u bind 0x%X cpu 0x%X misc 0x%X ms %u -> 0x%08lX",
            a->ResourceDimension == D3D10DDIRESOURCE_TEXTURECUBE ? " cube" : "", td.Width, td.Height, td.ArraySize,
            td.MipLevels, (UINT)td.Format, (UINT)td.Usage, td.BindFlags, td.CPUAccessFlags, td.MiscFlags,
            td.SampleDesc.Count, (unsigned long)hr);
    } else if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D) {
        D3D11_TEXTURE1D_DESC td;
        memset(&td, 0, sizeof(td));
        td.Width = a->pMipInfoList[0].TexelWidth;
        td.MipLevels = a->MipLevels;
        td.ArraySize = a->ArraySize;
        td.Format = a->Format;
        td.Usage = (D3D11_USAGE)a->Usage;
        td.BindFlags = BindToD3D11(a->BindFlags);
        td.CPUAccessFlags = CpuToD3D11(a->MapFlags);
        td.MiscFlags = MiscToD3D11(a->MiscFlags);
        hr = ID3D11Device_CreateTexture1D(d->Dev, &td, pInit, (ID3D11Texture1D **)&r->Res);
        Log("bridge: CreateResource tex1d %u x%u fmt %u -> 0x%08lX", td.Width, td.ArraySize, (UINT)td.Format, (unsigned long)hr);
    } else if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE3D) {
        D3D11_TEXTURE3D_DESC td;
        memset(&td, 0, sizeof(td));
        td.Width = a->pMipInfoList[0].TexelWidth;
        td.Height = a->pMipInfoList[0].TexelHeight;
        td.Depth = a->pMipInfoList[0].TexelDepth;
        td.MipLevels = a->MipLevels;
        td.Format = a->Format;
        td.Usage = (D3D11_USAGE)a->Usage;
        td.BindFlags = BindToD3D11(a->BindFlags);
        td.CPUAccessFlags = CpuToD3D11(a->MapFlags);
        td.MiscFlags = MiscToD3D11(a->MiscFlags);
        hr = ID3D11Device_CreateTexture3D(d->Dev, &td, pInit, (ID3D11Texture3D **)&r->Res);
        Log("bridge: CreateResource tex3d %ux%ux%u fmt %u -> 0x%08lX", td.Width, td.Height, td.Depth, (UINT)td.Format,
            (unsigned long)hr);
    } else if (a->ResourceDimension == D3D10DDIRESOURCE_BUFFER) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = a->pMipInfoList[0].TexelWidth;
        bd.Usage = (D3D11_USAGE)a->Usage;
        bd.BindFlags = BindToD3D11(a->BindFlags);
        bd.CPUAccessFlags = CpuToD3D11(a->MapFlags);
        bd.StructureByteStride = a->ByteStride;
        bd.MiscFlags = MiscToD3D11(a->MiscFlags);
        hr = ID3D11Device_CreateBuffer(d->Dev, &bd, pInit, (ID3D11Buffer **)&r->Res);
        Log("bridge: CreateResource buffer %u bytes usage %u bind 0x%X -> 0x%08lX", bd.ByteWidth, (UINT)bd.Usage,
            bd.BindFlags, (unsigned long)hr);
    } else {
        Log("bridge: CreateResource dimension %u not done yet", (UINT)a->ResourceDimension);
    }
    if (FAILED(hr)) { DevError(d, hr, "CreateResource"); return; }
    if ((a->MiscFlags & SWR_MISC_KERNEL) || a->pPrimaryDesc) {
        if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D) KernelAllocate(d, r, a, hRt.handle);
        else Log("bridge: kernel allocation for dimension %u not done", (UINT)a->ResourceDimension);
    }
}

static VOID APIENTRY BrDestroyResource(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *r = RES(hResource);
    if (r->KmAlloc) ShareForget(r->Res);
    if (r->Res) ID3D11Resource_Release(r->Res);
    r->Res = NULL;
    if (r->KmAlloc && d->Kt && d->Kt->pfnDeallocateCb) {
        D3DDDICB_DEALLOCATE cb;
        HRESULT hr;
        memset(&cb, 0, sizeof(cb));
        cb.hResource = r->RtRes;
        hr = d->Kt->pfnDeallocateCb(d->RtDevice, &cb);
        Log("bridge: kernel deallocation resource 0x%X -> 0x%08lX", r->KmRes, (unsigned long)hr);
    }
    r->KmAlloc = 0;
    r->KmRes = 0;
}

static VOID APIENTRY BrCreateRenderTargetView(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATERENDERTARGETVIEW *a,
                                              D3D10DDI_HRENDERTARGETVIEW hView, D3D10DDI_HRTRENDERTARGETVIEW hRt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RTV *v = RTV(hView);
    SWR_RES *r = RES(a->hDrvResource);
    D3D11_RENDER_TARGET_VIEW_DESC vd;
    HRESULT hr = E_NOTIMPL;
    (void)hRt;
    v->Rtv = NULL;
    memset(&vd, 0, sizeof(vd));
    vd.Format = a->Format;
    if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE2D && r->Res) {
        if (r->Samples > 1) {
            vd.ViewDimension = a->Tex2D.ArraySize > 1 ? D3D11_RTV_DIMENSION_TEXTURE2DMSARRAY : D3D11_RTV_DIMENSION_TEXTURE2DMS;
            vd.Texture2DMSArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
            vd.Texture2DMSArray.ArraySize = a->Tex2D.ArraySize;
        } else if (a->Tex2D.ArraySize > 1) {
            vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2DARRAY;
            vd.Texture2DArray.MipSlice = a->Tex2D.MipSlice;
            vd.Texture2DArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
            vd.Texture2DArray.ArraySize = a->Tex2D.ArraySize;
        } else {
            vd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
            vd.Texture2D.MipSlice = a->Tex2D.MipSlice;
        }
        hr = ID3D11Device_CreateRenderTargetView(d->Dev, r->Res, &vd, &v->Rtv);
        if (SUCCEEDED(hr)) { v->Res = r; v->Made = r->Res; v->Desc = vd; }
    }
    static volatile LONG q;
    if (LogQuota(&q, 300)) Log("bridge: CreateRenderTargetView dim %u fmt %u -> 0x%08lX", (UINT)a->ResourceDimension, (UINT)a->Format,
        (unsigned long)hr);
    if (FAILED(hr)) DevError(d, hr, "CreateRenderTargetView");
}

static VOID APIENTRY BrDestroyRenderTargetView(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView)
{
    SWR_RTV *v = RTV(hView);
    (void)hDevice;
    if (v->Rtv) ID3D11RenderTargetView_Release(v->Rtv);
    v->Rtv = NULL;
    v->Res = NULL;
    v->Made = NULL;
}

static ID3D11RenderTargetView *RtvGet(SWR_RTV *v)
{
    ID3D11Device *dev = NULL;
    ID3D11RenderTargetView *nv = NULL;
    static LONG remakes;
    if (!v) return NULL;
    if (!v->Res || !v->Res->Res || v->Res->Res == v->Made) return v->Rtv;
    ID3D11Resource_GetDevice(v->Res->Res, &dev);
    if (dev && SUCCEEDED(ID3D11Device_CreateRenderTargetView(dev, v->Res->Res, &v->Desc, &nv))) {
        if (v->Rtv) ID3D11RenderTargetView_Release(v->Rtv);
        v->Rtv = nv;
        v->Made = v->Res->Res;
        if (InterlockedIncrement(&remakes) <= 5) Log("bridge: render target view made again after a rotation");
    }
    if (dev) ID3D11Device_Release(dev);
    return v->Rtv;
}

static VOID APIENTRY BrClearRenderTargetView(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRENDERTARGETVIEW hView, FLOAT c[4])
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RTV *v = RTV(hView);
    RtvGet(v);
    if (v->Rtv) ID3D11DeviceContext_ClearRenderTargetView(d->Ctx, v->Rtv, c);
    Log("bridge: ClearRenderTargetView %.3f %.3f %.3f %.3f%s", c[0], c[1], c[2], c[3], v->Rtv ? "" : " (no view)");
}

static VOID APIENTRY BrResourceCopy(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hDst, D3D10DDI_HRESOURCE hSrc)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *dst = RES(hDst), *src = RES(hSrc);
    if (dst->Res && src->Res) ID3D11DeviceContext_CopyResource(d->Ctx, dst->Res, src->Res);
    Log("bridge: ResourceCopy%s", dst->Res && src->Res ? "" : " (missing resource)");
}

static VOID APIENTRY BrMap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT sub, D3D10_DDI_MAP type,
                           UINT flags, D3D10DDI_MAPPED_SUBRESOURCE *out)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *r = RES(hResource);
    D3D11_MAPPED_SUBRESOURCE m;
    HRESULT hr = E_INVALIDARG;
    memset(&m, 0, sizeof(m));
    ProfNote();
    if (r->Res) hr = ID3D11DeviceContext_Map(d->Ctx, r->Res, sub, (D3D11_MAP)type, flags, &m);
    out->pData = m.pData;
    out->RowPitch = m.RowPitch;
    out->DepthPitch = m.DepthPitch;
    static volatile LONG q;
    if (LogQuota(&q, 300)) Log("bridge: Map sub %u type %u flags 0x%X -> 0x%08lX pitch %u", sub, (UINT)type, flags, (unsigned long)hr, m.RowPitch);
    if (FAILED(hr)) DevError(d, hr == DXGI_ERROR_WAS_STILL_DRAWING ? DXGI_DDI_ERR_WASSTILLDRAWING : hr, "Map");
}

static VOID APIENTRY BrUnmap(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE hResource, UINT sub)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *r = RES(hResource);
    if (r->Res) ID3D11DeviceContext_Unmap(d->Ctx, r->Res, sub);
}

static BOOL APIENTRY BrFlush(D3D10DDI_HDEVICE hDevice, UINT flags)
{
    SWR_DEV *d = DEV(hDevice);
    (void)flags;
    ProfNote();
    ID3D11DeviceContext_Flush(d->Ctx);
    { static volatile LONG q; if (LogQuota(&q, 300)) Log("bridge: Flush"); }
    return TRUE;
}

#include "vkreadback.inc"   /* W7e: present readback through cached memory */

static void KmaDestroy(SWR_DEV *d);   /* presentbridge.inc */
static VOID APIENTRY BrDestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    SWR_DEV *d = DEV(hDevice);
    int i;
    Log("bridge: DestroyDevice");
    VkrbDestroy(d->Vk);
    d->Vk = NULL;
    KmaDestroy(d);
    if (d->PresQuery) ID3D11Query_Release(d->PresQuery);
    d->PresQuery = NULL;
    if (d->KmCtx && d->Kt && d->Kt->pfnDestroyContextCb) {
        D3DDDICB_DESTROYCONTEXT dc;
        dc.hContext = d->KmCtx;
        d->Kt->pfnDestroyContextCb(d->RtDevice, &dc);
    }
    d->KmCtx = NULL;
    for (i = 0; i < 2; i++) { if (d->PresStage[i]) ID3D11Texture2D_Release(d->PresStage[i]); d->PresStage[i] = NULL; }
    free(d->PresBits);
    d->PresBits = NULL;
    if (d->Ctx) ID3D11DeviceContext_Release(d->Ctx);
    if (d->Dev) ID3D11Device_Release(d->Dev);
    d->Ctx = NULL;
    d->Dev = NULL;
}

#include "drawbridge.inc"   /* W6e: shaders, input layout, states, draws */
#include "computebridge.inc"   /* W6g: compute, UAVs, tessellation, indirect */
#include "presentbridge.inc"   /* W7a: DXGI present / blt (logging) */
#include "stubbridge.inc"   /* W7g: OpenResource, ClearView, Discard, SO targets, offer/reclaim */

/* Called by CreateDevice after the stub tables are filled. */
static HRESULT BridgeCreateDevice(D3D10DDIARG_CREATEDEVICE *a)
{
    static const D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    SWR_DEV *d = DEV(a->hDrvDevice);
    D3DWDDM1_3DDI_DEVICEFUNCS *f = a->pWDDM1_3DeviceFuncs;
    HRESULT hr = DxInit();
    int i;
    memset(d, 0, sizeof(*d));
    if (FAILED(hr)) { Log("bridge: DXVK not available (0x%08lX)", (unsigned long)hr); return hr; }
    D3D_FEATURE_LEVEL got = 0;
    hr = g_dxCreate((IDXGIAdapter *)g_dxAdapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &fl, 1, D3D11_SDK_VERSION, &d->Dev, &got,
                    &d->Ctx);
    Log("bridge: DXVK D3D11CreateDevice -> 0x%08lX feature level 0x%X", (unsigned long)hr, (UINT)got);
    if (FAILED(hr)) return hr;
    d->RtCore = a->hRTCoreLayer;
    d->Cb = a->pUMCallbacks;
    d->RtDevice = a->hRTDevice.handle;
    d->Kt = a->pKTCallbacks;
    d->DxgiCb = a->DXGIBaseDDI.pDXGIBaseCallbacks;
    /* 0.21.2: the IDD host's device needs a kernel context (see KmContextEnsure) */
    if (lstrcmpiA(g_exe, "WUDFHost.exe") == 0 || lstrcmpiA(g_exe, "dwm.exe") == 0) KmContextEnsure(d, "CreateDevice");
    f->pfnCreateResource = BrCreateResource;
    f->pfnDestroyResource = BrDestroyResource;
    f->pfnCreateRenderTargetView = BrCreateRenderTargetView;
    f->pfnDestroyRenderTargetView = BrDestroyRenderTargetView;
    f->pfnClearRenderTargetView = BrClearRenderTargetView;
    f->pfnResourceCopy = BrResourceCopy;
    f->pfnFlush = BrFlush;
    f->pfnDestroyDevice = BrDestroyDevice;
    DrawBridgeInstall(f);
    ComputeBridgeInstall(f);
    PresentBridgeInstall(a->DXGIBaseDDI.pDXGIDDIBaseFunctions4);
    StubBridgeInstall(f, a->DXGIBaseDDI.pDXGIDDIBaseFunctions4);
    /* every Map slot (staging, dynamic, ...) and every Unmap slot */
    for (i = 0; i < SWR_NDEV; i++) {
        const char *n = g_devNames[i];
        if (strstr(n, "Tile")) continue;
        if (strstr(n, "Unmap")) ((void **)f)[i] = (void *)BrUnmap;
        else if (strstr(n, "Map")) ((void **)f)[i] = (void *)BrMap;
    }
    return S_OK;
}
