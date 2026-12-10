/*
 * swrumd.dll - user-mode driver of switchrender (Nintendo Switch GM20B,
 * WDDM 1.3 render-only adapter). W6 of the GPU WDDM plan.
 *
 * W6a (0.1.0, 2026-12-05): a probe. The D3D10/11 runtime loads the DLL named
 * by UserModeDriverName and calls OpenAdapter10_2. This version answers the
 * adapter calls, records every call and what the runtime asked for in
 * C:\Users\Public\swrumd.log, and fails CreateDevice, so D3D11CreateDevice on
 * this adapter fails cleanly. The goal is to see which DDI version and caps
 * the runtime wants before the device functions (DXVK + NVK) are written.
 *
 * W6b (0.2.0): W6a showed the runtime closing the adapter right after the
 * THREADING and SHADER caps, before CalcPrivateDeviceSize. The kernel driver is
 * WDDM 1.3, and the version list had no D3DWDDM1_3 entry. 0.2.0 lists it, and
 * lets d3dprobe pick other version lists through C:\Users\Public\swrumd.cfg
 * (one number, read at every OpenAdapter) so several tries fit one run.
 *
 * 0.3.0: every version list ended the same way, so the next unknown is outside
 * the UMD. kmthook.inc logs the D3DKMT calls of d3d11/dxgi after OpenAdapter.
 *
 * 0.4.0: 0.3.0 saw no D3DKMT call at all after OpenAdapter: the runtime decides
 * from the caps alone. Microsoft's render-only sample (ROS) UMD reports the
 * 9_1..9_3 pipeline levels too, real SHADER caps, and E_NOTIMPL for unknown
 * caps. swrumd.cfg now picks a variant (version list + caps style):
 *   0 list0 + caps 9_1..11_0, SHADER doubles|compute4x [default from 0.5.0]
 *   1 WDDM1_3 only + ROS caps (9_1..11_1, doubles|compute4x|debuggable, options)
 *   2 list0 + caps 9_1..11_0, SHADER 0
 *   3 list0 + caps 10_0..11_0, SHADER doubles|compute4x
 *   4 W6a list + W6a caps (baseline)
 *
 * 0.5.0 (W6c): CreateDevice succeeds when the interface is D3DWDDM1_3. The
 * device and DXGI tables are filled with logging stubs generated from the WDK
 * headers (gen-stubs.py -> devstubs.inc): each returns 0, the Calc*Size ones
 * return 64. A few Check* calls answer for real (format support, MSAA, counters,
 * deferred contexts). Nothing is drawn: the goal is the list of calls the
 * runtime makes on a new device. The default variant is now 0 (no 11_1).
 *
 * 0.6.0: 0.5.0 got a device, the runtime set the default state and then
 * destroyed it (0x887A0020) after 21 CheckFormatSupport calls answered
 * 0x7FFFFFFF. Format support is now answered per format class, MSAA 4x matches
 * the MULTISAMPLE_RENDERTARGET bit, and every format query is logged.
 *
 * 0.7.0: 0.6.0 answered quality 1 for 4x MSAA on R32G32B32A32_FLOAT and the
 * runtime destroyed the device at once. No MSAA (and no MSAA format bits).
 *
 * dwm.exe is refused unless a W8b test allows it (DwmAllowed below): a
 * half-done render adapter must not be used by the desktop compositor.
 *
 * Built with llvm-mingw (like DXVK) against the WDK d3d10umddi.h.
 */
#define COBJMACROS
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <d3d10umddi.h>
#include <stdio.h>
#include <stdarg.h>
#include <dbghelp.h>

#define SWRUMD_VERSION "0.27.0"

static CRITICAL_SECTION g_logLock;
static char g_exe[MAX_PATH];

static HANDLE g_logFile;
static ULONGLONG g_logOpened;

static void Log(const char *fmt, ...)
{
    char line[1024];
    int n;
    va_list ap;
    SYSTEMTIME st;
    HANDLE h;
    DWORD w;
    GetLocalTime(&st);
    n = snprintf(line, sizeof(line), "%02u:%02u:%02u.%03u %5lu %s: ", st.wHour, st.wMinute, st.wSecond,
                 st.wMilliseconds, GetCurrentProcessId(), g_exe);
    va_start(ap, fmt);
    n += vsnprintf(line + n, sizeof(line) - (size_t)n - 2, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
    line[n++] = '\r';
    line[n++] = '\n';
    /* 0.25.0 (W8b3 speed): the file stays open (0.24.1 profile: opening and closing it for
     * every line was ~20 % of DWM's present thread), and OutputDebugString only under a
     * debugger. */
    EnterCriticalSection(&g_logLock);
    /* closed again 500 ms after it was opened, so the kit can delete or clear the log */
    if (g_logFile && g_logFile != INVALID_HANDLE_VALUE && GetTickCount64() - g_logOpened > 500) { CloseHandle(g_logFile); g_logFile = NULL; }
    h = g_logFile;
    if (h == NULL || h == INVALID_HANDLE_VALUE) {
        g_logOpened = GetTickCount64();
        g_logFile = h = CreateFileA("C:\\Users\\Public\\swrumd.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    }
    if (h != INVALID_HANDLE_VALUE && !WriteFile(h, line, (DWORD)n, &w, NULL)) {
        CloseHandle(h);   /* the kit deleted or moved it: open it again next time */
        g_logFile = NULL;
    }
    LeaveCriticalSection(&g_logLock);
    if (IsDebuggerPresent()) OutputDebugStringA(line);
}

/* 0.25.0: per-call lines (Map, Flush, view creation, kmt calls) are logged the first
 * First times, then every 1000th. */
static BOOL LogQuota(volatile LONG *c, LONG first)
{
    LONG v = InterlockedIncrement(c);
    return v <= first || v % 1000 == 0;
}

#include "kmthook.inc"

static const char *CapsName(UINT t)
{
    switch (t) {
    case D3D11DDICAPS_THREADING: return "THREADING";
    case D3D11DDICAPS_SHADER: return "SHADER";
    case D3D11DDICAPS_3DPIPELINESUPPORT: return "3DPIPELINESUPPORT";
    case D3DDDICAPS_GETFORMATCOUNT: return "GETFORMATCOUNT(legacy)";
    case D3DWDDM1_3DDICAPS_D3D11_OPTIONS1: return "D3D11_OPTIONS1";
    case D3DWDDM1_3DDICAPS_MARKER: return "MARKER";
    case D3D11_1DDICAPS_D3D11_OPTIONS: return "D3D11_OPTIONS";
    case D3D11_1DDICAPS_ARCHITECTURE_INFO: return "ARCHITECTURE_INFO";
    case D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT: return "SHADER_MIN_PRECISION_SUPPORT";
    default: return "?";
    }
}

/* ---- adapter ------------------------------------------------------------ */

static UINT g_variant;   /* swrumd.cfg variant, read at OpenAdapter */

typedef struct SWRUMD_ADAPTER {
    D3D10DDI_HRTADAPTER RtAdapter;
    UINT Interface, Version;
} SWRUMD_ADAPTER;

static SIZE_T APIENTRY CalcPrivateDeviceSize(D3D10DDI_HADAPTER hAdapter, const D3D10DDIARG_CALCPRIVATEDEVICESIZE *a)
{
    (void)hAdapter;
    Log("CalcPrivateDeviceSize Interface 0x%08X Version 0x%08X Flags 0x%08X (variant %u)", a->Interface, a->Version, a->Flags, g_variant);
    return 256;
}

/* ---- device (W6c: logging stubs) ----------------------------------------- */

static volatile LONG g_hits[2][256];
static volatile LONG g_stubLines;
static const char *StubName(int table, int i);

static SIZE_T StubHit(int table, int i)
{
    const char *name = StubName(table, i);
    LONG n = InterlockedIncrement(&g_hits[table][i]);
    if ((n <= 3 || n % 1000 == 0) && InterlockedIncrement(&g_stubLines) < 2000)
        Log("%s %s #%ld", table ? "dxgi" : "dev", name, n);
    if (!table && strncmp(name, "Calc", 4) == 0) return 64;
    return 0;
}

#include "devstubs.inc"

static const char *StubName(int table, int i) { return table ? g_dxgiNames[i] : g_devNames[i]; }

/* 0.6.0: per-format answers. 0.5.0 answered 0x7FFFFFFF (undefined, video, tiled
 * and overlay bits too) and the runtime destroyed the device after 21 queries. */
static UINT FormatBits(UINT f)
{
    const UINT S = D3D10_DDI_FORMAT_SUPPORT_SHADER_SAMPLE, RT = D3D10_DDI_FORMAT_SUPPORT_RENDERTARGET,
               BL = D3D10_DDI_FORMAT_SUPPORT_BLENDABLE, MSRT = D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_RENDERTARGET,
               MSL = D3D10_DDI_FORMAT_SUPPORT_MULTISAMPLE_LOAD, VB = D3D11_1DDI_FORMAT_SUPPORT_VERTEX_BUFFER,
               UAV = D3D11_1DDI_FORMAT_SUPPORT_UAV_WRITES, BUF = D3D11_1DDI_FORMAT_SUPPORT_BUFFER,
               G = D3D11_1DDI_FORMAT_SUPPORT_SHADER_GATHER;
    const UINT color = S | RT | BL | VB | UAV | BUF | G;      /* 0.7.0: no MSAA bits (no MSAA reported) */
    const UINT integer = RT | VB | UAV | BUF | G;
    (void)MSRT; (void)MSL;
    switch (f) {
    /* typeless */
    case 1: case 5: case 9: case 15: case 19: case 23: case 27: case 33: case 39: case 44: case 48: case 53: case 60:
    case 70: case 73: case 76: case 79: case 82: case 90: case 92: case 94: case 97:
        return 0;
    /* depth / stencil formats and their stencil views */
    case 20: case 40: case 45: case 55: case 22: case 47:
        return 0;
    case 21: case 46:                           /* depth read as colour */
        return S | G;
    /* integer */
    case 3: case 4: case 12: case 14: case 17: case 18: case 25: case 30: case 32: case 36: case 38: case 42: case 43:
    case 50: case 52: case 57: case 59: case 62: case 64:
        return integer;
    case 6: return S | VB | BUF;                /* R32G32B32_FLOAT */
    case 7: case 8: return VB | BUF;            /* R32G32B32_UINT/SINT */
    /* sRGB: no UAV, no buffer, no vertex buffer */
    case 29: case 91: case 93:
        return S | RT | BL | G;
    case 88:                                    /* B8G8R8X8_UNORM */
        return S | RT | BL | G;
    case 66: case 67: case 68: case 69:         /* R1, shared exponent, packed 4:2:2 */
        return S;
    /* block compressed */
    case 71: case 72: case 74: case 75: case 77: case 78: case 80: case 81: case 83: case 84:
    case 95: case 96: case 98: case 99:
        return S;
    case 85: case 86: case 115:                 /* B5G6R5, B5G5R5A1, B4G4R4A4 */
        return S | RT | BL;
    case 89:                                    /* R10G10B10_XR_BIAS_A2_UNORM */
        return D3D10_DDI_FORMAT_SUPPORT_NOT_SUPPORTED;
    default:
        if (f >= 100) return 0;                 /* video formats */
        if (f == 0) return 0;
        return color;                           /* float / unorm / snorm colour */
    }
}

static VOID APIENTRY SwrCheckFormatSupport(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT *pFormatSupport)
{
    UINT b = FormatBits((UINT)Format);
    (void)hDevice;
    InterlockedIncrement(&g_hits[0][SWR_DEV_CHECKFORMATSUPPORT]);
    if (pFormatSupport) *pFormatSupport = b;
    { static volatile LONG q; if (LogQuota(&q, 200)) Log("dev CheckFormatSupport format %u -> 0x%08X", (UINT)Format, b); }
}

static VOID APIENTRY SwrCheckMultisampleQualityLevels(D3D10DDI_HDEVICE hDevice, DXGI_FORMAT Format, UINT SampleCount,
                                                      UINT Flags, UINT *pNumQualityLevels)
{
    (void)hDevice;
    InterlockedIncrement(&g_hits[0][SWR_DEV_CHECKMULTISAMPLEQUALITYLEVELS]);
    /* 0.7.0: no MSAA. 0.6.0 answered 1 for 4x and the runtime destroyed the device right after. */
    if (pNumQualityLevels) *pNumQualityLevels = SampleCount == 1 ? 1 : 0;
    if (g_hits[0][SWR_DEV_CHECKMULTISAMPLEQUALITYLEVELS] <= 40)
        Log("dev CheckMultisampleQualityLevels format %u count %u flags %u -> %u", (UINT)Format, SampleCount, Flags,
            pNumQualityLevels ? *pNumQualityLevels : 0);
}

static VOID APIENTRY SwrCheckCounterInfo(D3D10DDI_HDEVICE hDevice, D3D10DDI_COUNTER_INFO *pInfo)
{
    (void)hDevice;
    Log("dev CheckCounterInfo (answered: none)");
    if (pInfo) ZeroMemory(pInfo, sizeof(*pInfo));
}

static VOID APIENTRY SwrCheckDeferredContextHandleSizes(D3D10DDI_HDEVICE hDevice, UINT *pHSizes, D3D11DDI_HANDLESIZE *pHandleSize)
{
    (void)hDevice; (void)pHandleSize;
    Log("dev CheckDeferredContextHandleSizes (answered: 0)");
    if (pHSizes) *pHSizes = 0;
}

static VOID APIENTRY SwrDestroyDevice(D3D10DDI_HDEVICE hDevice)
{
    (void)hDevice;
    Log("dev DestroyDevice (CheckFormatSupport %ld calls, CheckMultisampleQualityLevels %ld calls)",
        g_hits[0][SWR_DEV_CHECKFORMATSUPPORT], g_hits[0][SWR_DEV_CHECKMULTISAMPLEQUALITYLEVELS]);
}

#include "dxvkbridge.inc"

static HRESULT APIENTRY CreateDevice(D3D10DDI_HADAPTER hAdapter, D3D10DDIARG_CREATEDEVICE *a)
{
    void **dev, **dxgi;
    int i;
    (void)hAdapter;
    Log("CreateDevice Interface 0x%08X Version 0x%08X Flags 0x%08X (variant %u)", a->Interface, a->Version, a->Flags, g_variant);
    if (a->Interface != D3DWDDM1_3_DDI_INTERFACE_VERSION || a->pWDDM1_3DeviceFuncs == NULL ||
        a->DXGIBaseDDI.pDXGIDDIBaseFunctions4 == NULL) {
        Log("CreateDevice -> E_NOTIMPL (only the D3DWDDM1_3 interface is filled)");
        return E_NOTIMPL;
    }
    dev = (void **)a->pWDDM1_3DeviceFuncs;
    dxgi = (void **)a->DXGIBaseDDI.pDXGIDDIBaseFunctions4;
    for (i = 0; i < SWR_NDEV; i++) dev[i] = g_devStubs[i];
    for (i = 0; i < SWR_NDXGI; i++) dxgi[i] = g_dxgiStubs[i];
    a->pWDDM1_3DeviceFuncs->pfnCheckFormatSupport = SwrCheckFormatSupport;
    a->pWDDM1_3DeviceFuncs->pfnCheckMultisampleQualityLevels = SwrCheckMultisampleQualityLevels;
    a->pWDDM1_3DeviceFuncs->pfnCheckCounterInfo = SwrCheckCounterInfo;
    a->pWDDM1_3DeviceFuncs->pfnCheckDeferredContextHandleSizes = SwrCheckDeferredContextHandleSizes;
    a->pWDDM1_3DeviceFuncs->pfnDestroyDevice = SwrDestroyDevice;
    {
        HRESULT hr = BridgeCreateDevice(a);
        Log("CreateDevice -> 0x%08lX (W6d: DXVK bridge over %d stub entries)", (unsigned long)hr, SWR_NDEV);
        return hr;
    }
}

static HRESULT APIENTRY CloseAdapter(D3D10DDI_HADAPTER hAdapter)
{
    Log("CloseAdapter");
    HeapFree(GetProcessHeap(), 0, hAdapter.pDrvPrivate);
    return S_OK;
}

/* Version lists, chosen by swrumd.cfg (default 0). */
static const UINT64 g_list0[] = {
    D3DWDDM1_3_DDI_SUPPORTED, D3D11_1_DDI_SUPPORTED, D3D11_0_7_DDI_SUPPORTED, D3D11_0_DDI_SUPPORTED,
    D3D10_1_7_DDI_SUPPORTED, D3D10_0_7_DDI_SUPPORTED,
};
static const UINT64 g_list1[] = { D3DWDDM1_3_DDI_SUPPORTED };
static const UINT64 g_list2[] = { D3D11_1_DDI_SUPPORTED };
static const UINT64 g_list3[] = { D3D11_0_DDI_SUPPORTED, D3D10_1_7_DDI_SUPPORTED, D3D10_0_7_DDI_SUPPORTED };
static const UINT64 g_list4[] = {   /* W6a list */
    D3D11_1_DDI_SUPPORTED, D3D11_0_7_DDI_SUPPORTED, D3D11_0_DDI_SUPPORTED,
    D3D10_1_7_DDI_SUPPORTED, D3D10_0_7_DDI_SUPPORTED,
};
static const struct { const UINT64 *v; UINT32 n; } g_lists[] = {
    { g_list0, ARRAYSIZE(g_list0) }, { g_list1, ARRAYSIZE(g_list1) }, { g_list2, ARRAYSIZE(g_list2) },
    { g_list3, ARRAYSIZE(g_list3) }, { g_list4, ARRAYSIZE(g_list4) },
};
/* g_variant: declared near the top (CalcPrivateDeviceSize logs it) */
/* variant -> version list */
static const UINT g_varList[5] = { 0, 1, 0, 0, 4 };

static void ReadVariant(void)
{
    char buf[16] = { 0 };
    DWORD got = 0;
    HANDLE h = CreateFileA("C:\\Users\\Public\\swrumd.cfg", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    g_variant = 0;
    if (h != INVALID_HANDLE_VALUE) {
        if (ReadFile(h, buf, sizeof(buf) - 1, &got, NULL) && got > 0) g_variant = (UINT)atoi(buf);
        CloseHandle(h);
    }
    if (g_variant >= ARRAYSIZE(g_varList)) g_variant = 0;
}

static HRESULT APIENTRY GetSupportedVersions(D3D10DDI_HADAPTER hAdapter, UINT32 *puEntries, UINT64 *pVersions)
{
    UINT32 n = g_lists[g_varList[g_variant]].n, i;
    (void)hAdapter;
    if (pVersions == NULL) {
        Log("GetSupportedVersions (count) -> %u (list %u)", n, g_variant);
        *puEntries = n;
        return S_OK;
    }
    if (*puEntries < n) n = *puEntries;
    for (i = 0; i < n; i++) {
        pVersions[i] = g_lists[g_varList[g_variant]].v[i];
        Log("  version %u: interface 0x%08X build %u", i, (UINT)(pVersions[i] >> 32), (UINT)((pVersions[i] >> 16) & 0xFFFF));
    }
    *puEntries = n;
    Log("GetSupportedVersions -> %u entries (list %u)", n, g_variant);
    return S_OK;
}

static HRESULT APIENTRY GetCaps(D3D10DDI_HADAPTER hAdapter, const D3D10_2DDIARG_GETCAPS *a)
{
    UINT v = g_variant;
    UINT lv10 = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_0) |
                D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_10_1) |
                D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11DDI_3DPIPELINELEVEL_11_0);
    UINT lv9 = D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_1) |
               D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_2) |
               D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_9_3);
    UINT sh = D3D11DDICAPS_SHADER_DOUBLES | D3D11DDICAPS_SHADER_COMPUTE_PLUS_RAW_AND_STRUCTURED_BUFFERS_IN_SHADER_4_X;
    HRESULT hr = S_OK;
    (void)hAdapter;
    if (a->pData != NULL && a->DataSize != 0) ZeroMemory(a->pData, a->DataSize);
    switch (a->Type) {
    case D3D11DDICAPS_3DPIPELINESUPPORT:
        if (a->DataSize >= sizeof(D3D11DDI_3DPIPELINESUPPORT_CAPS)) {
            UINT c = lv10;
            if (v == 0 || v == 1 || v == 2) c |= lv9;
            if (v == 1) c |= D3D11DDI_ENCODE_3DPIPELINESUPPORT_CAP(D3D11_1DDI_3DPIPELINELEVEL_11_1);
            ((D3D11DDI_3DPIPELINESUPPORT_CAPS *)a->pData)->Caps = c;
        }
        break;
    case D3D11DDICAPS_SHADER:
        if (a->DataSize >= sizeof(D3D11DDI_SHADER_CAPS)) {
            UINT c = (v == 0 || v == 1 || v == 3) ? sh : 0;
            if (v == 1) c |= D3D11DDICAPS_SHADER_DEBUGGABLE;
            ((D3D11DDI_SHADER_CAPS *)a->pData)->Caps = c;
        }
        break;
    case D3D11DDICAPS_THREADING:
        break;
    case D3D11_1DDICAPS_D3D11_OPTIONS:
        if (v == 1 && a->DataSize >= sizeof(D3D11_1DDI_D3D11_OPTIONS_DATA)) {
            ((D3D11_1DDI_D3D11_OPTIONS_DATA *)a->pData)->AssignDebugBinarySupport = TRUE;
            ((D3D11_1DDI_D3D11_OPTIONS_DATA *)a->pData)->OutputMergerLogicOp = TRUE;
        }
        break;
    case D3D11_1DDICAPS_ARCHITECTURE_INFO:
        break;
    case D3D11_1DDICAPS_SHADER_MIN_PRECISION_SUPPORT:
        break;
    default:
        if (v == 1) hr = E_NOTIMPL;
        break;
    }
    Log("GetCaps %s (%u) DataSize %u -> 0x%08lX first dword 0x%08X (variant %u)", CapsName((UINT)a->Type), (UINT)a->Type,
        a->DataSize, (unsigned long)hr, (a->pData && a->DataSize >= 4) ? *(const UINT *)a->pData : 0u, v);
    return hr;
}

/* ---- entry points ------------------------------------------------------- */

/* 0.8.0: only test programs may open the adapter. 0.7.0 created working
 * (stub) devices and Explorer, LogonUI, SearchHost, Terminal, ... started to
 * "draw" through it. Allowed: d3dprobe.exe, plus exe names listed one per line
 * in C:\Users\Public\swrumd-allow.txt (for later tests with real programs).
 * 0.13.0 (W7a): also d3dh6.exe and d3dh6w.exe (H6 tests, run with -swr).
 * dwm.exe: see DwmAllowed. */

/* 0.20.0 (W8b1): dwm.exe may open the adapter only while the kit's IDD test
 * runs: C:\Users\Public\swrumd-dwm.txt holds how many opens are left. Every
 * open by dwm.exe takes one, so a DWM that keeps failing and restarting runs
 * out and gets the old refusal (Windows then composes on another adapter).
 * The kit deletes the file when the test ends. */
#define SWR_DWM_FILE "C:\\Users\\Public\\swrumd-dwm.txt"
static BOOL DwmAllowed(void)
{
    char buf[32];
    DWORD got = 0, put = 0;
    long left;
    HANDLE h = CreateFileA(SWR_DWM_FILE, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &got, NULL)) got = 0;
    buf[got] = 0;
    left = strtol(buf, NULL, 10);
    if (left > 0) {
        int n = wsprintfA(buf, "%ld\r\n", left - 1);
        SetFilePointer(h, 0, NULL, FILE_BEGIN);
        WriteFile(h, buf, (DWORD)n, &put, NULL);
        SetEndOfFile(h);
    }
    CloseHandle(h);
    Log("dwm.exe open: %ld left before this one (%s)", left, left > 0 ? "allowed" : "refused");
    return left > 0;
}

/* 0.27.0 (W8b3 apps): can this process open switchgpu (the device ACL)? NVK needs it; an app
 * that cannot gets E_NOTIMPL at OpenAdapter and falls back to WARP instead of failing
 * CreateDevice (apps-0283: explorer.exe crash-looped on that). */
#include <cfgmgr32.h>
static BOOL GpuOpenable(void)
{
    static const GUID g = { 0x2cc9cb4d, 0x6412, 0x4f31, { 0xa7, 0x81, 0x5d, 0x78, 0x1e, 0x09, 0x4b, 0x63 } };
    GUID gg = g;
    ULONG len = 0;
    WCHAR *list;
    HANDLE h = INVALID_HANDLE_VALUE;
    DWORD err = 0;
    if (CM_Get_Device_Interface_List_SizeW(&len, &gg, NULL, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS || len < 2) {
        Log("switchgpu: no device interface");
        return FALSE;
    }
    list = (WCHAR *)calloc(len, sizeof(WCHAR));
    if (!list) return FALSE;
    if (CM_Get_Device_Interface_ListW(&gg, NULL, list, len, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) == CR_SUCCESS && list[0]) {
        h = CreateFileW(list, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE) err = GetLastError();
    }
    free(list);
    if (h == INVALID_HANDLE_VALUE) {
        Log("switchgpu: this process cannot open it (error %lu): refused, the app stays on WARP", err);
        return FALSE;
    }
    CloseHandle(h);
    return TRUE;
}

static BOOL AllowedList(void);
static BOOL Allowed(void)
{
    if (lstrcmpiA(g_exe, "dwm.exe") == 0) return AllowedList();
    return AllowedList() && GpuOpenable();
}

static BOOL AllowedList(void)
{
    char buf[1024];
    DWORD got = 0;
    HANDLE h;
    if (lstrcmpiA(g_exe, "dwm.exe") == 0) return DwmAllowed();
    if (lstrcmpiA(g_exe, "d3dprobe.exe") == 0) return TRUE;
    if (lstrcmpiA(g_exe, "d3dh6.exe") == 0 || lstrcmpiA(g_exe, "d3dh6w.exe") == 0) return TRUE;   /* 0.13.0 (W7a) */
    h = CreateFileA("C:\\Users\\Public\\swrumd-allow.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &got, NULL)) got = 0;
    CloseHandle(h);
    buf[got] = 0;
    for (char *line = strtok(buf, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        while (*line == ' ' || *line == '\t') line++;
        if (*line && lstrcmpiA(line, g_exe) == 0) return TRUE;
    }
    return FALSE;
}

static HRESULT OpenAdapterCommon(D3D10DDIARG_OPENADAPTER *a, const char *name)
{
    SWRUMD_ADAPTER *ad;
    if (!Allowed()) {
        static LONG once;
        if (InterlockedExchange(&once, 1) == 0) Log("%s refused (swrumd " SWRUMD_VERSION ": only test programs)", name);
        return E_FAIL;
    }
    ReadVariant();
    KhInstall();
    Log("%s Interface 0x%08X Version 0x%08X (swrumd " SWRUMD_VERSION ")", name, a->Interface, a->Version);
    ad = (SWRUMD_ADAPTER *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*ad));
    if (ad == NULL) return E_OUTOFMEMORY;
    ad->RtAdapter = a->hRTAdapter;
    ad->Interface = a->Interface;
    ad->Version = a->Version;
    a->hAdapter.pDrvPrivate = ad;
    a->pAdapterFuncs_2->pfnCalcPrivateDeviceSize = CalcPrivateDeviceSize;
    a->pAdapterFuncs_2->pfnCreateDevice = CreateDevice;
    a->pAdapterFuncs_2->pfnCloseAdapter = CloseAdapter;
    a->pAdapterFuncs_2->pfnGetSupportedVersions = GetSupportedVersions;
    a->pAdapterFuncs_2->pfnGetCaps = GetCaps;
    return S_OK;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter10_2(D3D10DDIARG_OPENADAPTER *a)
{
    return OpenAdapterCommon(a, "OpenAdapter10_2");
}

/* D3D10.0 runtime entry: not supported (no GetSupportedVersions table). */
__declspec(dllexport) HRESULT APIENTRY OpenAdapter10(D3D10DDIARG_OPENADAPTER *a)
{
    Log("OpenAdapter10 Interface 0x%08X Version 0x%08X -> E_NOTIMPL", a->Interface, a->Version);
    return E_NOTIMPL;
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved)
{
    (void)inst; (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        char path[MAX_PATH];
        const char *base;
        InitializeCriticalSection(&g_logLock);
        GetModuleFileNameA(NULL, path, sizeof(path));
        base = strrchr(path, '\\');
        lstrcpynA(g_exe, base ? base + 1 : path, sizeof(g_exe));
        if (lstrcmpiA(g_exe, "dwm.exe") != 0) Log("loaded");
    } else if (reason == DLL_PROCESS_DETACH) {
        DeleteCriticalSection(&g_logLock);
    }
    return TRUE;
}
