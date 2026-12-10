/* SwitchIdd.cpp - W8b1: an indirect display (UMDF2 + IddCx 1.4) whose desktop
 * DWM composes on the switchrender adapter (D3D11 -> swrumd -> DXVK -> NVK).
 *
 * One monitor, 1280x720 at 60 Hz, without EDID (default modes). When the adapter
 * is ready, IddCxAdapterSetRenderAdapter asks the OS to render its swap chains
 * on the adapter named "Nintendo Switch GPU" (switchrender). The swap chain
 * thread counts the frames DWM delivers and saves one frame as a BMP, so the
 * kit can tell whether DWM really composed on our GPU. Nothing is shown on the
 * Switch's own screen yet (that is W8b2).
 *
 * Log: C:\Users\Public\swidd\swidd.log. Frame: C:\Users\Public\swidd\frame.bmp
 * (the kit makes that folder writable for the UMDF host, which runs as LOCAL SERVICE).
 * Built with MSVC (ARM64) against the WDK 10.0.26100 IddCx 1.4 / UMDF 2.25.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bugcodes.h>
#include <wudfwdm.h>
#include <wdf.h>
#include <iddcx.h>
#include <dxgi1_5.h>
#include <d3d11_4.h>
#include <avrt.h>
#include <d3dkmthk.h>
#include <stdio.h>
#include <stdarg.h>

#define SWIDD_VERSION "0.1.16"
/* 0.1.12 (W8b3 speed): portrait=1 in config.txt makes the monitor 720x1280 like the
   Switch panel. The kit then turns it to landscape (DMDO_90/270), Windows composes
   the desktop already rotated, and switchdisplay copies frames without rotating. */
static UINT g_w = 1280u, g_h = 720u;
static int g_cfgPortrait = 0;
#define SWIDD_WIDTH g_w
#define SWIDD_HEIGHT g_h
/* 0.1.16: hz=120 in config.txt (test whether DWM runs at half the refresh rate) */
static UINT g_hz = 60u;
#define SWIDD_HZ g_hz

/* 0.1.8 (W8b2 fault test): config "save=0" never saves a frame, "save=1" saves at 8 s
   and then every 15 s; without it, 8 s and then every 120 s (0.1.7). */
static int g_cfgSave = -1;
/* 0.1.9 (W8b3a): config "panel=1" copies every frame to the Switch's own screen through
   switchdisplay 1.11.0 (escape 'SWDF'). */
static int g_cfgPanel = 0;

/* ---- log --------------------------------------------------------------- */

static SRWLOCK g_logLock = SRWLOCK_INIT;

static void Log(const char *fmt, ...)
{
    char line[1024];
    SYSTEMTIME t;
    va_list ap;
    int n;
    GetLocalTime(&t);
    n = _snprintf_s(line, sizeof(line), _TRUNCATE, "%02u:%02u:%02u.%03u %5lu ", t.wHour, t.wMinute, t.wSecond,
                    t.wMilliseconds, GetCurrentThreadId());
    if (n < 0) n = 0;
    va_start(ap, fmt);
    int m = _vsnprintf_s(line + n, sizeof(line) - n - 2, _TRUNCATE, fmt, ap);
    va_end(ap);
    n = m < 0 ? (int)strlen(line) : n + m;
    line[n++] = '\r';
    line[n++] = '\n';
    AcquireSRWLockExclusive(&g_logLock);
    HANDLE h = CreateFileA("C:\\Users\\Public\\swidd\\swidd.log", FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, line, (DWORD)n, &w, NULL);
        CloseHandle(h);
    }
    ReleaseSRWLockExclusive(&g_logLock);
}

/* ---- render adapter ---------------------------------------------------- */

/* LUID of the switchrender adapter, from DXGI. */
static bool FindSwitchRender(LUID *luid)
{
    IDXGIFactory1 *f = NULL;
    bool found = false;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f))) return false;
    for (UINT i = 0; !found; i++) {
        IDXGIAdapter1 *a = NULL;
        DXGI_ADAPTER_DESC1 d;
        if (f->EnumAdapters1(i, &a) != S_OK) break;
        ZeroMemory(&d, sizeof(d));
        a->GetDesc1(&d);
        Log("adapter %u: \"%ls\" luid %08lX:%08lX flags 0x%X", i, d.Description, (unsigned long)d.AdapterLuid.HighPart,
            (unsigned long)d.AdapterLuid.LowPart, d.Flags);
        if (wcsstr(d.Description, L"Nintendo Switch GPU")) {
            *luid = d.AdapterLuid;
            found = true;
        }
        a->Release();
    }
    f->Release();
    return found;
}

/* ---- swap chain processing --------------------------------------------- */

struct SWIDD_SWAPCHAIN {
    IDDCX_SWAPCHAIN SwapChain;
    HANDLE NewFrame;
    HANDLE Stop;
    HANDLE Thread;
    LUID RenderLuid;
};

static void SaveBmp(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, UINT frame)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *st = NULL;
    D3D11_MAPPED_SUBRESOURCE m;
    tex->GetDesc(&td);
    Log("frame %u surface %ux%u fmt %u bind 0x%X misc 0x%X", frame, td.Width, td.Height, (UINT)td.Format, td.BindFlags,
        td.MiscFlags);
    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    td.MiscFlags = 0;
    td.MipLevels = 1;
    td.ArraySize = 1;
    HRESULT hr = dev->CreateTexture2D(&td, NULL, &st);
    if (FAILED(hr)) { Log("staging texture: hr=0x%08lX", (unsigned long)hr); return; }
    ctx->CopySubresourceRegion(st, 0, 0, 0, 0, tex, 0, NULL);
    hr = ctx->Map(st, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) { Log("Map: hr=0x%08lX", (unsigned long)hr); st->Release(); return; }
    /* 32-bit BGRA, bottom-up BMP; count distinct-looking pixels for the log */
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    DWORD rowBytes = td.Width * 4;
    ZeroMemory(&fh, sizeof(fh));
    ZeroMemory(&ih, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + rowBytes * td.Height;
    ih.biSize = sizeof(ih);
    ih.biWidth = (LONG)td.Width;
    ih.biHeight = (LONG)td.Height;
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    HANDLE h = CreateFileA("C:\\Users\\Public\\swidd\\frame.bmp", GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    UINT nonBlack = 0;
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, &fh, sizeof(fh), &w, NULL);
        WriteFile(h, &ih, sizeof(ih), &w, NULL);
        for (UINT y = td.Height; y-- > 0;) {
            const BYTE *row = (const BYTE *)m.pData + (SIZE_T)y * m.RowPitch;
            for (UINT x = 0; x < td.Width; x += 16)
                if ((*(const DWORD *)(row + x * 4) & 0x00FFFFFFu) != 0) nonBlack++;
            WriteFile(h, row, rowBytes, &w, NULL);
        }
        CloseHandle(h);
    }
    ctx->Unmap(st, 0);
    st->Release();
    Log("frame %u saved to C:\\Users\\Public\\swidd\\frame.bmp (%u of %u sampled pixels not black)", frame, nonBlack,
        (td.Width / 16) * td.Height);
}

/* ---- W8b3a: frames to the panel (switchdisplay escape) ------------------- */

struct SWD_IDD_ESCAPE {          /* same layout as switchdisplay swd-idd.inc */
    ULONG Magic, Version, Width, Height, Pitch, Top, Bottom, Result;
    ULONG64 Pixels;
};
#define SWD_IDD_MAGIC_VER   0x56445753u   /* 'SWDV' */
#define SWD_IDD_MAGIC_FRAME 0x46445753u   /* 'SWDF' */
#define SWD_IDD_MAGIC_KEEP  0x4B445753u   /* 'SWDK' */
#define SWD_IDD_MAGIC_REL   0x52445753u   /* 'SWDR' */

/* 0.1.11: the escape (switchdisplay rotates the frame into the panel buffer and flips,
   ~30 ms) runs on its own thread, so the swap chain loop gives the frame back to DWM
   right after the copy. Three cached buffers: the loop fills one that is neither being
   shown nor waiting; the newest waiting frame wins (older ones are dropped). */
#define PANEL_BUFS 3
struct SWIDD_PANEL_BUF {
    UCHAR *Mem;
    SIZE_T Bytes;
    UINT W, H, Pitch;
};
struct SWIDD_PANEL {
    D3DKMT_HANDLE Adapter;
    ULONG Version;
    ID3D11Texture2D *Stg[2];               /* 0.1.14: GPU copies of DWM frames, read by CopyThread */
    LARGE_INTEGER StgT0[2];
    int StgReady, StgBusy;                 /* staging index or -1 (under Lock) */
    ID3D11DeviceContext *Ctx;
    HANDLE CopyThread, CopyWake;
    UINT W, H;
    SWIDD_PANEL_BUF Buf[PANEL_BUFS];
    CRITICAL_SECTION Lock;
    HANDLE Thread, Wake;
    volatile LONG Stop;
    int Ready, Busy;                       /* buffer index or -1 (under Lock) */
    volatile UINT Given, Shown, Skipped, Errors, Dropped;
    volatile ULONGLONG MainUs, MapUs, CopyUs, EscUs, MaxEscUs;
    volatile NTSTATUS Last;
    volatile ULONG LastResult;
    volatile ULONGLONG LastEscape;         /* GetTickCount64 of the last escape */
};
static SWIDD_PANEL g_panel;

static NTSTATUS PanelEscape(D3DKMT_HANDLE a, SWD_IDD_ESCAPE *e)
{
    D3DKMT_ESCAPE x = {};
    x.hAdapter = a;
    x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    x.pPrivateDriverData = e;
    x.PrivateDriverDataSize = sizeof(*e);
    return D3DKMTEscape(&x);
}

static ULONGLONG PanelUs(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER f)
{
    return (ULONGLONG)((b.QuadPart - a.QuadPart) * 1000000ll / f.QuadPart);
}

/* One frame to switchdisplay; returns the escape status (0 = the call worked). */
static NTSTATUS PanelSend(UINT W, UINT H, UINT Pitch, const void *Pixels)
{
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    SWD_IDD_ESCAPE e = {};
    e.Magic = SWD_IDD_MAGIC_FRAME;
    e.Width = W;
    e.Height = H;
    e.Pitch = Pitch;
    e.Top = 0;
    e.Bottom = H;
    e.Pixels = (ULONG64)(ULONG_PTR)Pixels;
    QueryPerformanceCounter(&t0);
    NTSTATUS st = PanelEscape(g_panel.Adapter, &e);
    QueryPerformanceCounter(&t1);
    g_panel.LastEscape = GetTickCount64();
    ULONGLONG us = PanelUs(t0, t1, f);
    if (st != 0) {
        g_panel.Last = st;
        if (g_panel.Errors++ < 5) Log("panel: escape status 0x%08lX", (unsigned long)st);
        return st;
    }
    if (e.Result != 0) {
        if (g_panel.Skipped++ == 0 || e.Result != g_panel.LastResult)
            Log("panel: frame not shown, switchdisplay result %lu (1 = panel asleep/not ready, 2 = panel buffer busy)", e.Result);
        g_panel.LastResult = e.Result;
        return 0;
    }
    if (g_panel.Shown++ == 0) Log("panel: first frame shown (escape %llu us)", us);
    g_panel.LastResult = 0;
    g_panel.EscUs += us;
    if (us > g_panel.MaxEscUs) g_panel.MaxEscUs = us;
    return 0;
}

/* 0.1.15: with switchdisplay 1.11.5 (GPU copy engine) the mapped staging texture goes
   to the escape as it is, without the 11 ms memcpy; on an escape error it falls back. */
static volatile LONG g_zeroCopyOff;

static DWORD WINAPI PanelThread(LPVOID)
{
    for (;;) {
        WaitForSingleObject(g_panel.Wake, INFINITE);
        if (g_panel.Stop) break;
        EnterCriticalSection(&g_panel.Lock);
        int r = g_panel.Ready;
        g_panel.Ready = -1;
        g_panel.Busy = r;
        LeaveCriticalSection(&g_panel.Lock);
        if (r < 0) continue;
        SWIDD_PANEL_BUF *b = &g_panel.Buf[r];
        PanelSend(b->W, b->H, b->Pitch, b->Mem);
        EnterCriticalSection(&g_panel.Lock);
        g_panel.Busy = -1;
        LeaveCriticalSection(&g_panel.Lock);
    }
    return 0;
}

/* The switchdisplay adapter is the one that answers the 'SWDV' escape. */
static DWORD WINAPI PanelCopyThread(LPVOID);
static void PanelOpen(void)
{
    g_panel.Ready = g_panel.Busy = -1;
    g_panel.StgReady = g_panel.StgBusy = -1;
    D3DKMT_ENUMADAPTERS2 e = {};
    NTSTATUS st = D3DKMTEnumAdapters2(&e);
    if (st != 0 || e.NumAdapters == 0) { Log("panel: D3DKMTEnumAdapters2 0x%08lX", (unsigned long)st); return; }
    e.pAdapters = (D3DKMT_ADAPTERINFO *)calloc(e.NumAdapters, sizeof(D3DKMT_ADAPTERINFO));
    if (!e.pAdapters) return;
    st = D3DKMTEnumAdapters2(&e);
    for (ULONG i = 0; st == 0 && i < e.NumAdapters; i++) {
        SWD_IDD_ESCAPE v = {};
        v.Magic = SWD_IDD_MAGIC_VER;
        NTSTATUS es = PanelEscape(e.pAdapters[i].hAdapter, &v);
        if (!g_panel.Adapter && es == 0 && v.Version != 0) {
            g_panel.Adapter = e.pAdapters[i].hAdapter;
            g_panel.Version = v.Version;
            Log("panel: switchdisplay %lu.%lu.%lu on adapter luid %08lX:%08lX", (v.Version >> 16) & 0xFF,
                (v.Version >> 8) & 0xFF, v.Version & 0xFF, (unsigned long)e.pAdapters[i].AdapterLuid.HighPart,
                (unsigned long)e.pAdapters[i].AdapterLuid.LowPart);
            continue;
        }
        D3DKMT_CLOSEADAPTER c = {};
        c.hAdapter = e.pAdapters[i].hAdapter;
        D3DKMTCloseAdapter(&c);
    }
    free(e.pAdapters);
    if (!g_panel.Adapter) { Log("panel: no switchdisplay 1.11.0 or newer answered (frames stay off the panel)"); return; }
    InitializeCriticalSection(&g_panel.Lock);
    g_panel.Wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_panel.Thread = g_panel.Wake ? CreateThread(NULL, 0, PanelThread, NULL, 0, NULL) : NULL;
    if (g_panel.Thread) SetThreadPriority(g_panel.Thread, THREAD_PRIORITY_ABOVE_NORMAL);
    Log("panel: escape thread %s", g_panel.Thread ? "started" : "FAILED (frames stay off the panel)");
    if (g_panel.Thread) {
        g_panel.CopyWake = CreateEventW(NULL, FALSE, FALSE, NULL);
        g_panel.CopyThread = g_panel.CopyWake ? CreateThread(NULL, 0, PanelCopyThread, NULL, 0, NULL) : NULL;
        if (g_panel.CopyThread) SetThreadPriority(g_panel.CopyThread, THREAD_PRIORITY_ABOVE_NORMAL);
        Log("panel: copy thread %s", g_panel.CopyThread ? "started" : "FAILED (Map + memcpy in the swap chain thread)");
    }
    if (!g_panel.Thread) {
        D3DKMT_CLOSEADAPTER c = {};
        c.hAdapter = g_panel.Adapter;
        D3DKMTCloseAdapter(&c);
        g_panel.Adapter = 0;
    }
}

/* While no new frame comes (still desktop), tell switchdisplay every 500 ms that we
   are alive, so it keeps the panel for us. */
static void PanelKeepAlive(ULONGLONG now)
{
    if (!g_panel.Adapter || now - g_panel.LastEscape < 500) return;
    SWD_IDD_ESCAPE e = {};
    e.Magic = SWD_IDD_MAGIC_KEEP;
    PanelEscape(g_panel.Adapter, &e);
    g_panel.LastEscape = now;
}

static void PanelClose(void)
{
    if (g_panel.CopyThread) {
        g_panel.Stop = 1;
        SetEvent(g_panel.CopyWake);
        WaitForSingleObject(g_panel.CopyThread, 5000);
        CloseHandle(g_panel.CopyThread);
    }
    if (g_panel.CopyWake) CloseHandle(g_panel.CopyWake);
    if (g_panel.Thread) {
        g_panel.Stop = 1;
        SetEvent(g_panel.Wake);
        WaitForSingleObject(g_panel.Thread, 5000);
        CloseHandle(g_panel.Thread);
    }
    if (g_panel.Wake) { CloseHandle(g_panel.Wake); DeleteCriticalSection(&g_panel.Lock); }
    for (int k = 0; k < 2; k++)
        if (g_panel.Stg[k]) g_panel.Stg[k]->Release();
    for (int i = 0; i < PANEL_BUFS; i++)
        if (g_panel.Buf[i].Mem) VirtualFree(g_panel.Buf[i].Mem, 0, MEM_RELEASE);
    if (g_panel.Adapter) {
        SWD_IDD_ESCAPE r = {};
        r.Magic = SWD_IDD_MAGIC_REL;
        PanelEscape(g_panel.Adapter, &r);   /* DWM's own picture goes back to the panel */
        D3DKMT_CLOSEADAPTER c = {};
        c.hAdapter = g_panel.Adapter;
        D3DKMTCloseAdapter(&c);
    }
    Log("panel: closed: given %u, shown %u, dropped %u, skipped %u, errors %u (last 0x%08lX)", g_panel.Given,
        g_panel.Shown, g_panel.Dropped, g_panel.Skipped, g_panel.Errors, (unsigned long)g_panel.Last);
    g_panel = SWIDD_PANEL();
}

/* Copy the frame to a CPU-readable texture, then to a cached buffer, and hand that
   buffer to the escape thread.
   0.1.13 (W8b3 speed): split in two. PanelFrame only queues the GPU copy; the swap chain
   buffer goes back to DWM right after (IddCxSwapChainFinishedProcessingFrame), and
   PanelFinish (Map + memcpy, ~17 ms) runs while DWM composes the next frame.
   0.1.12 held DWM's buffer for all of it: DWM drew one frame per ~39 ms. */
static void PanelFinish(int k);

/* 0.1.14: the swap chain thread only queues the GPU copy into a free staging texture;
   CopyThread maps it and copies it out, so the next DWM frame is taken at once. */
static void PanelFrame(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex)
{
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    EnterCriticalSection(&g_panel.Lock);
    int busy = g_panel.StgBusy, k = g_panel.StgReady;
    if (k >= 0) { g_panel.StgReady = -1; g_panel.Dropped++; }   /* not read yet: reuse it */
    LeaveCriticalSection(&g_panel.Lock);
    if (!g_panel.Stg[0] || td.Width != g_panel.W || td.Height != g_panel.H) {
        if (busy >= 0) return;   /* the copy thread still reads the old size; next frame */
        for (int i = 0; i < 2; i++) {
            if (g_panel.Stg[i]) { g_panel.Stg[i]->Release(); g_panel.Stg[i] = NULL; }
            D3D11_TEXTURE2D_DESC sd = td;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.BindFlags = 0;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            sd.MiscFlags = 0;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            HRESULT hr = dev->CreateTexture2D(&sd, NULL, &g_panel.Stg[i]);
            Log("panel: staging %d %ux%u fmt %u: hr=0x%08lX", i, td.Width, td.Height, (UINT)td.Format, (unsigned long)hr);
            if (FAILED(hr)) { g_panel.Stg[i] = NULL; g_panel.Errors++; return; }
        }
        g_panel.W = td.Width;
        g_panel.H = td.Height;
        k = -1;
    }
    if (k < 0) k = busy == 0 ? 1 : 0;
    QueryPerformanceCounter(&g_panel.StgT0[k]);
    ctx->CopySubresourceRegion(g_panel.Stg[k], 0, 0, 0, 0, tex, 0, NULL);
    ctx->Flush();
    if (!g_panel.CopyThread) { PanelFinish(k); return; }
    EnterCriticalSection(&g_panel.Lock);
    g_panel.StgReady = k;
    LeaveCriticalSection(&g_panel.Lock);
    SetEvent(g_panel.CopyWake);
}

static DWORD WINAPI PanelCopyThread(LPVOID)
{
    DWORD avTask = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Distribution", &avTask);
    while (!g_panel.Stop) {
        WaitForSingleObject(g_panel.CopyWake, 100);
        EnterCriticalSection(&g_panel.Lock);
        int k = g_panel.StgReady;
        g_panel.StgReady = -1;
        g_panel.StgBusy = k;
        LeaveCriticalSection(&g_panel.Lock);
        if (k >= 0 && !g_panel.Stop) PanelFinish(k);
        EnterCriticalSection(&g_panel.Lock);
        g_panel.StgBusy = -1;
        LeaveCriticalSection(&g_panel.Lock);
    }
    if (av) AvRevertMmThreadCharacteristics(av);
    return 0;
}

static void PanelFinish(int k)
{
    ID3D11DeviceContext *ctx = g_panel.Ctx;
    ID3D11Texture2D *stg = g_panel.Stg[k];
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    LARGE_INTEGER f, t0 = g_panel.StgT0[k], tm, tc;
    QueryPerformanceFrequency(&f);
    stg->GetDesc(&td);
    /* DO_NOT_WAIT: the runtime lock is not held while the GPU copy is still running,
       so the swap chain thread can take the next frame meanwhile. */
    HRESULT hr;
    while ((hr = ctx->Map(stg, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)) == DXGI_ERROR_WAS_STILL_DRAWING && !g_panel.Stop)
        Sleep(1);
    if (FAILED(hr)) {
        if (g_panel.Errors++ < 5) Log("panel: Map hr=0x%08lX", (unsigned long)hr);
        return;
    }
    QueryPerformanceCounter(&tm);
    if (g_panel.Version >= 0x10B05u && !g_zeroCopyOff) {
        NTSTATUS est = PanelSend(td.Width, td.Height, m.RowPitch, m.pData);
        ctx->Unmap(stg, 0);
        QueryPerformanceCounter(&tc);
        if (est != 0) {
            g_zeroCopyOff = 1;
            Log("panel: escape from the mapped texture failed (0x%08lX); copying frames again", (unsigned long)est);
        } else if (g_panel.Given == 0) Log("panel: frames go to switchdisplay straight from the mapped texture (no memcpy)");
        g_panel.Given++;
        g_panel.MapUs += PanelUs(t0, tm, f);
        g_panel.MainUs += PanelUs(t0, tc, f);
        return;
    }
    /* a buffer that is neither on its way to the panel nor waiting */
    EnterCriticalSection(&g_panel.Lock);
    int w = 0;
    while (w == g_panel.Ready || w == g_panel.Busy) w++;
    LeaveCriticalSection(&g_panel.Lock);
    SWIDD_PANEL_BUF *b = &g_panel.Buf[w];
    SIZE_T bytes = (SIZE_T)m.RowPitch * td.Height;
    if (b->Bytes < bytes) {
        if (b->Mem) VirtualFree(b->Mem, 0, MEM_RELEASE);
        b->Mem = (UCHAR *)VirtualAlloc(NULL, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        b->Bytes = b->Mem ? bytes : 0;
    }
    if (!b->Mem) { ctx->Unmap(stg, 0); g_panel.Errors++; return; }
    memcpy(b->Mem, m.pData, bytes);
    ctx->Unmap(stg, 0);
    b->W = td.Width;
    b->H = td.Height;
    b->Pitch = m.RowPitch;
    QueryPerformanceCounter(&tc);
    EnterCriticalSection(&g_panel.Lock);
    if (g_panel.Ready >= 0) g_panel.Dropped++;
    g_panel.Ready = w;
    LeaveCriticalSection(&g_panel.Lock);
    SetEvent(g_panel.Wake);
    g_panel.Given++;
    g_panel.MapUs += PanelUs(t0, tm, f);
    g_panel.CopyUs += PanelUs(tm, tc, f);
    g_panel.MainUs += PanelUs(t0, tc, f);
}

/* 0.1.7 (W8b2): frame statistics, one "stat" line every 5 s (also while no frame comes). */
struct SWIDD_STAT {
    ULONGLONG T0, Win, Prev, MaxGap;
    UINT WinFrames;
    UINT64 DwmFirst, DwmLast;
};

static void StatTick(SWIDD_STAT *s, ULONGLONG now, UINT frames, UINT pending)
{
    if (now - s->Win < 5000) return;
    ULONGLONG ms = now - s->Win;
    ULONGLONG idle = s->Prev ? now - s->Prev : now - s->T0;   /* time since the last frame */
    if (idle > s->MaxGap) s->MaxGap = idle;
    Log("stat %llu s: frames %u total, %u in %llu ms = %u.%u fps, max gap %llu ms, dwm frame %llu (+%llu), pending waits %u",
        (now - s->T0) / 1000, frames, s->WinFrames, ms, (UINT)(s->WinFrames * 1000ull / ms),
        (UINT)((s->WinFrames * 10000ull / ms) % 10), s->MaxGap, (unsigned long long)s->DwmLast,
        (unsigned long long)(s->DwmLast - s->DwmFirst), pending);
    if (g_cfgPanel && g_panel.Adapter) {
        UINT g = g_panel.Given, sh = g_panel.Shown;
        Log("panel %llu s: given %u, shown %u, dropped %u, skipped %u, errors %u; loop avg %llu us (GPU copy + Map %llu,"
            " memcpy %llu), escape avg %llu us, max %llu us", (now - s->T0) / 1000, g, sh, g_panel.Dropped,
            g_panel.Skipped, g_panel.Errors, g ? g_panel.MainUs / g : 0ull, g ? g_panel.MapUs / g : 0ull,
            g ? g_panel.CopyUs / g : 0ull, sh ? g_panel.EscUs / sh : 0ull, g_panel.MaxEscUs);
        g_panel.MaxEscUs = 0;
    }
    s->Win = now; s->WinFrames = 0; s->MaxGap = 0; s->DwmFirst = s->DwmLast;
}

static DWORD WINAPI SwapChainThread(LPVOID p)
{
    SWIDD_SWAPCHAIN *sc = (SWIDD_SWAPCHAIN *)p;
    DWORD avTask = 0;
    HANDLE av = AvSetMmThreadCharacteristicsW(L"Distribution", &avTask);
    IDXGIFactory1 *f = NULL;
    IDXGIAdapter1 *a = NULL;
    ID3D11Device *dev = NULL;
    ID3D11DeviceContext *ctx = NULL;
    IDXGIDevice *dxgiDev = NULL;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f);
    for (UINT i = 0; SUCCEEDED(hr); i++) {
        DXGI_ADAPTER_DESC1 d;
        if (f->EnumAdapters1(i, &a) != S_OK) { a = NULL; hr = E_FAIL; break; }
        a->GetDesc1(&d);
        if (d.AdapterLuid.LowPart == sc->RenderLuid.LowPart && d.AdapterLuid.HighPart == sc->RenderLuid.HighPart) {
            Log("swap chain render adapter: \"%ls\"", d.Description);
            break;
        }
        a->Release();
    }
    if (a) {
        static const D3D_FEATURE_LEVEL fl[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
        hr = D3D11CreateDevice(a, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, fl, 3,
                               D3D11_SDK_VERSION, &dev, NULL, &ctx);
        Log("D3D11CreateDevice on the render adapter: hr=0x%08lX", (unsigned long)hr);
    }
    if (dev) hr = dev->QueryInterface(__uuidof(IDXGIDevice), (void **)&dxgiDev);
    if (dxgiDev) {
        IDARG_IN_SWAPCHAINSETDEVICE sd = {};
        sd.pDevice = dxgiDev;
        hr = IddCxSwapChainSetDevice(sc->SwapChain, &sd);
        Log("IddCxSwapChainSetDevice: hr=0x%08lX", (unsigned long)hr);
    }
    if (g_cfgPanel && dxgiDev) {
        /* 0.1.14: the copy thread uses the immediate context too */
        ID3D11Multithread *mt = NULL;
        if (SUCCEEDED(ctx->QueryInterface(__uuidof(ID3D11Multithread), (void **)&mt))) {
            mt->SetMultithreadProtected(TRUE);
            mt->Release();
        } else Log("panel: no ID3D11Multithread");
        g_panel.Ctx = ctx;
        PanelOpen();
    }
    UINT frames = 0, saved = 0, pending = 0;
    ULONGLONG t0 = GetTickCount64(), tLast = t0;
    /* 0.1.7 (W8b2): frames per 5 s, the longest gap between two frames, and how far
     * DWM's own frame number moved (DWM frames we did not get = dwm delta - frames). */
    SWIDD_STAT st = {};
    st.T0 = st.Win = t0;
    HANDLE waits[2] = { sc->NewFrame, sc->Stop };
    while (dxgiDev && SUCCEEDED(hr)) {
        IDARG_OUT_RELEASEANDACQUIREBUFFER buf = {};
        hr = IddCxSwapChainReleaseAndAcquireBuffer(sc->SwapChain, &buf);
        if (hr == E_PENDING) {
            pending++;
            DWORD w = WaitForMultipleObjects(2, waits, FALSE, 16);
            if (w == WAIT_OBJECT_0 + 1) break;
            if (g_cfgPanel) PanelKeepAlive(GetTickCount64());
            StatTick(&st, GetTickCount64(), frames, pending);
            hr = S_OK;
            continue;
        }
        if (FAILED(hr)) { Log("ReleaseAndAcquireBuffer: hr=0x%08lX", (unsigned long)hr); break; }
        frames++;
        ULONGLONG now = GetTickCount64();
        if (st.Prev && now - st.Prev > st.MaxGap) st.MaxGap = now - st.Prev;
        st.Prev = now;
        st.WinFrames++;
        if (!st.DwmFirst) st.DwmFirst = buf.MetaData.PresentationFrameNumber;
        st.DwmLast = buf.MetaData.PresentationFrameNumber;
        /* save one frame after 8 s (desktop drawn by then), then every 120 s (0.1.7: was 20 s) */
        ULONGLONG every = g_cfgSave == 1 ? 15000 : 120000;
        if (g_cfgSave != 0 && buf.MetaData.pSurface && ((saved == 0 && now - t0 > 8000) || (saved > 0 && now - tLast > every))) {
            ID3D11Texture2D *tex = NULL;
            if (SUCCEEDED(buf.MetaData.pSurface->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex))) {
                SaveBmp(dev, ctx, tex, buf.MetaData.PresentationFrameNumber);
                tex->Release();
                saved++;
                tLast = now;
            }
        }
        if (g_cfgPanel && g_panel.Adapter && buf.MetaData.pSurface) {
            ID3D11Texture2D *tex = NULL;
            if (SUCCEEDED(buf.MetaData.pSurface->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex))) {
                PanelFrame(dev, ctx, tex);
                tex->Release();
            }
        }
        if (buf.MetaData.pSurface) buf.MetaData.pSurface->Release();
        hr = IddCxSwapChainFinishedProcessingFrame(sc->SwapChain);
        if (frames == 1)
            Log("frames %u in %llu ms (dirty rects of the last %u), pending waits %u", frames, now - t0,
                buf.MetaData.DirtyRectCount, pending);
        StatTick(&st, now, frames, pending);
        if (WaitForSingleObject(sc->Stop, 0) == WAIT_OBJECT_0) break;
    }
    Log("swap chain thread ends: frames %u, saved %u, hr=0x%08lX", frames, saved, (unsigned long)hr);
    if (g_cfgPanel) PanelClose();
    if (dxgiDev) dxgiDev->Release();
    if (ctx) ctx->Release();
    if (dev) dev->Release();
    if (a) a->Release();
    if (f) f->Release();
    if (av) AvRevertMmThreadCharacteristics(av);
    WdfObjectDelete((WDFOBJECT)sc->SwapChain);   /* tells the OS we are done with it */
    return 0;
}

/* ---- context ----------------------------------------------------------- */

struct SWIDD_DEVICE_CONTEXT {
    IDDCX_ADAPTER Adapter;
    IDDCX_MONITOR Monitor;
    SWIDD_SWAPCHAIN *Sc;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SWIDD_DEVICE_CONTEXT, SwiddGetContext);

struct SWIDD_MONITOR_CONTEXT {
    WDFDEVICE Device;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SWIDD_MONITOR_CONTEXT, SwiddMonitorContext);

struct SWIDD_ADAPTER_CONTEXT {
    WDFDEVICE Device;
};
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(SWIDD_ADAPTER_CONTEXT, SwiddAdapterContext);

/* ---- test config (0.1.1) ------------------------------------------------
 * C:\Users\Public\swidd\config.txt, written by the kit for each phase:
 *   render=0|1  call IddCxAdapterSetRenderAdapter(switchrender) (default 1)
 *   edid=0|1    give the monitor a 1280x720 EDID (default 1) or none
 *   luid=HHHHHHHH:LLLLLLLL  switchrender LUID found by the kit with D3DKMT (0.1.5: DXGI in the
 *               IDD host lists the IDD adapter itself under the render adapter's name)
 *   type=hdmi|indirect  connector type reported (0.1.2, default hdmi; 0.1.1 used
 *               INDIRECT_WIRED and IddCxMonitorArrival failed with 0xC000000D)
 */
static int g_cfgRender = 1, g_cfgEdid = 1, g_cfgIndirect = 0;
static LUID g_cfgLuid;
static bool g_cfgHaveLuid;

static void ReadConfig(void)
{
    char buf[256];
    DWORD got = 0;
    HANDLE h = CreateFileA("C:\\Users\\Public\\swidd\\config.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        if (!ReadFile(h, buf, sizeof(buf) - 1, &got, NULL)) got = 0;
        CloseHandle(h);
    }
    buf[got] = 0;
    const char *r = strstr(buf, "render=");
    const char *e = strstr(buf, "edid=");
    if (r) g_cfgRender = r[7] == '1';
    if (e) g_cfgEdid = e[5] == '1';
    g_cfgIndirect = strstr(buf, "type=indirect") != NULL;
    {
        const char *sv = strstr(buf, "save=");
        g_cfgSave = sv ? (sv[5] == '1' ? 1 : 0) : -1;
        Log("config: save=%d (-1 = default: 8 s, then every 120 s)", g_cfgSave);
        g_cfgPanel = strstr(buf, "panel=1") != NULL;
        g_cfgPortrait = strstr(buf, "portrait=1") != NULL;
        g_w = g_cfgPortrait ? 720u : 1280u;
        g_h = g_cfgPortrait ? 1280u : 720u;
        Log("config: portrait=%d (monitor %ux%u)", g_cfgPortrait, g_w, g_h);
        g_hz = strstr(buf, "hz=120") != NULL ? 120u : 60u;
        Log("config: refresh %u Hz", g_hz);
        Log("config: panel=%d (1 = frames to the Switch's own screen)", g_cfgPanel);
    }
    const char *l = strstr(buf, "luid=");
    g_cfgHaveLuid = false;
    if (l) {
        char *end = NULL;
        unsigned long hi = strtoul(l + 5, &end, 16);
        if (end && *end == ':') {
            g_cfgLuid.HighPart = (LONG)hi;
            g_cfgLuid.LowPart = strtoul(end + 1, NULL, 16);
            g_cfgHaveLuid = g_cfgLuid.LowPart != 0;
        }
    }
    if (g_cfgHaveLuid) Log("config: switchrender luid %08lX:%08lX", (unsigned long)g_cfgLuid.HighPart, (unsigned long)g_cfgLuid.LowPart);
    Log("config: render=%d edid=%d type=%s (file %s)", g_cfgRender, g_cfgEdid, g_cfgIndirect ? "indirect" : "hdmi",
        got ? "read" : "missing, defaults");
}

/* EDID 1.3, digital, one detailed timing: CEA 1280x720 at 60 Hz (74.25 MHz). */
static void BuildEdid(BYTE e[128])
{
    static const BYTE head[] = { 0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00 };
    static const BYTE dtd[18] = { 0x01, 0x1D, 0x00, 0x72, 0x51, 0xD0, 0x1E, 0x20, 0x6E, 0x28,
                                  0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E };
    static const BYTE name[18] = { 0, 0, 0, 0xFC, 0, 'S', 'w', 'i', 't', 'c', 'h', 'I', 'd', 'd', '\n', ' ', ' ', ' ' };
    static const BYTE range[18] = { 0, 0, 0, 0xFD, 0, 50, 121, 30, 180, 15, 0, '\n', ' ', ' ', ' ', ' ', ' ', ' ' };
    ZeroMemory(e, 128);
    memcpy(e, head, 8);
    e[8] = 0x4E; e[9] = 0x6F;          /* manufacturer "SWO" */
    e[10] = 0x01; e[11] = 0x00;        /* product */
    e[12] = 1;                         /* serial */
    e[16] = 1; e[17] = 36;             /* week 1, 2026 */
    e[18] = 1; e[19] = 3;              /* EDID 1.3 */
    e[20] = 0x80;                      /* digital input */
    e[21] = 0; e[22] = 0;              /* size unknown */
    e[23] = 120;                       /* gamma 2.2 */
    e[24] = 0x0A;                      /* RGB, preferred timing in DTD 1 */
    for (int i = 38; i < 54; i++) e[i] = 0x01;   /* no standard timings */
    /* 0.1.12: 720x1280 at 60 Hz, 880x1320 total, 69.70 MHz */
    static const BYTE dtdPortrait[18] = { 0x3A, 0x1B, 0xD0, 0xA0, 0x20, 0x00, 0x28, 0x50, 0x10, 0x20,
                                          0x35, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1E };
    memcpy(e + 54, g_cfgPortrait ? dtdPortrait : dtd, 18);
    if (g_hz == 120u) {
        /* 0.1.16: same timing at twice the pixel clock = 120 Hz (148.50 / 139.40 MHz) */
        UINT clk = (UINT)e[54] | ((UINT)e[55] << 8);
        clk *= 2u;
        e[54] = (BYTE)clk; e[55] = (BYTE)(clk >> 8);
    }
    memcpy(e + 72, name, 18);
    memcpy(e + 90, range, 18);
    e[108 + 3] = 0x10;                 /* dummy descriptor */
    BYTE sum = 0;
    for (int i = 0; i < 127; i++) sum = (BYTE)(sum + e[i]);
    e[127] = (BYTE)(0x100 - sum);
}

/* ---- modes ------------------------------------------------------------- */

/* 0.1.4: a MONITOR mode must have vSyncFreqDivider 0 (target modes 1), as in the Microsoft
   IDD sample. 0.1.0-0.1.3 used 1 everywhere and IddCxMonitorArrival failed with 0xC000000D. */
static void FillSignal(DISPLAYCONFIG_VIDEO_SIGNAL_INFO *s, bool monitorMode)
{
    ZeroMemory(s, sizeof(*s));
    s->totalSize.cx = s->activeSize.cx = SWIDD_WIDTH;
    s->totalSize.cy = s->activeSize.cy = SWIDD_HEIGHT;
    s->AdditionalSignalInfo.vSyncFreqDivider = monitorMode ? 0 : 1;
    s->AdditionalSignalInfo.videoStandard = 255;
    s->vSyncFreq.Numerator = SWIDD_HZ;
    s->vSyncFreq.Denominator = 1;
    s->hSyncFreq.Numerator = SWIDD_HZ * SWIDD_HEIGHT;
    s->hSyncFreq.Denominator = 1;
    s->scanLineOrdering = DISPLAYCONFIG_SCANLINE_ORDERING_PROGRESSIVE;
    s->pixelRate = (UINT64)SWIDD_HZ * SWIDD_WIDTH * SWIDD_HEIGHT;
}

static NTSTATUS EvtParseMonitorDescription(const IDARG_IN_PARSEMONITORDESCRIPTION *in,
                                           IDARG_OUT_PARSEMONITORDESCRIPTION *out)
{
    Log("ParseMonitorDescription: %u bytes, buffer %u", in->MonitorDescription.DataSize, in->MonitorModeBufferInputCount);
    out->MonitorModeBufferOutputCount = 1;
    out->PreferredMonitorModeIdx = 0;
    if (in->MonitorModeBufferInputCount < 1) return in->MonitorModeBufferInputCount == 0 ? STATUS_SUCCESS : STATUS_BUFFER_TOO_SMALL;
    in->pMonitorModes[0].Size = sizeof(IDDCX_MONITOR_MODE);
    /* 0.1.3: ORIGIN_DRIVER like the Microsoft IDD sample. 0.1.0-0.1.2 said MONITORDESCRIPTOR
       for a mode whose timing is not the EDID one, and IddCxMonitorArrival failed (0xC000000D). */
    in->pMonitorModes[0].Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
    FillSignal(&in->pMonitorModes[0].MonitorVideoSignalInfo, true);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtGetDefaultModes(IDDCX_MONITOR mon, const IDARG_IN_GETDEFAULTDESCRIPTIONMODES *in,
                                   IDARG_OUT_GETDEFAULTDESCRIPTIONMODES *out)
{
    Log("GetDefaultDescriptionModes: buffer %u", in->DefaultMonitorModeBufferInputCount);
    out->DefaultMonitorModeBufferOutputCount = 1;
    out->PreferredMonitorModeIdx = 0;
    if (in->DefaultMonitorModeBufferInputCount == 0) return STATUS_SUCCESS;
    in->pDefaultMonitorModes[0].Size = sizeof(IDDCX_MONITOR_MODE);
    in->pDefaultMonitorModes[0].Origin = IDDCX_MONITOR_MODE_ORIGIN_DRIVER;
    FillSignal(&in->pDefaultMonitorModes[0].MonitorVideoSignalInfo, true);
    return STATUS_SUCCESS;
}

static NTSTATUS EvtQueryTargetModes(IDDCX_MONITOR mon, const IDARG_IN_QUERYTARGETMODES *in, IDARG_OUT_QUERYTARGETMODES *out)
{
    Log("QueryTargetModes: buffer %u", in->TargetModeBufferInputCount);
    out->TargetModeBufferOutputCount = 1;
    if (in->TargetModeBufferInputCount >= 1) {
        IDDCX_TARGET_MODE *t = &in->pTargetModes[0];
        t->Size = sizeof(*t);
        FillSignal(&t->TargetVideoSignalInfo.targetVideoSignalInfo, false);
        t->RequiredBandwidth = (UINT64)SWIDD_HZ * SWIDD_WIDTH * SWIDD_HEIGHT;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS EvtCommitModes(IDDCX_ADAPTER adapter, const IDARG_IN_COMMITMODES *in)
{
    Log("CommitModes: %u path(s)", in->PathCount);
    return STATUS_SUCCESS;
}

/* ---- swap chain assign / unassign -------------------------------------- */

static void StopSwapChain(SWIDD_DEVICE_CONTEXT *ctx)
{
    SWIDD_SWAPCHAIN *sc = ctx->Sc;
    if (!sc) return;
    ctx->Sc = NULL;
    SetEvent(sc->Stop);
    WaitForSingleObject(sc->Thread, INFINITE);
    CloseHandle(sc->Thread);
    CloseHandle(sc->Stop);
    HeapFree(GetProcessHeap(), 0, sc);
}

static NTSTATUS EvtAssignSwapChain(IDDCX_MONITOR mon, const IDARG_IN_SETSWAPCHAIN *in)
{
    SWIDD_DEVICE_CONTEXT *ctx = SwiddGetContext(SwiddMonitorContext(mon)->Device);
    LUID want = {};
    if (g_cfgHaveLuid) want = g_cfgLuid;
    bool ours = (g_cfgHaveLuid || FindSwitchRender(&want)) && want.LowPart == in->RenderAdapterLuid.LowPart &&
                want.HighPart == in->RenderAdapterLuid.HighPart;
    Log("AssignSwapChain: render adapter %08lX:%08lX (%s)", (unsigned long)in->RenderAdapterLuid.HighPart,
        (unsigned long)in->RenderAdapterLuid.LowPart, ours ? "switchrender" : "NOT switchrender");
    StopSwapChain(ctx);
    SWIDD_SWAPCHAIN *sc = (SWIDD_SWAPCHAIN *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*sc));
    if (!sc) return STATUS_NO_MEMORY;
    sc->SwapChain = in->hSwapChain;
    sc->NewFrame = in->hNextSurfaceAvailable;
    sc->RenderLuid = in->RenderAdapterLuid;
    sc->Stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    sc->Thread = CreateThread(NULL, 0, SwapChainThread, sc, 0, NULL);
    ctx->Sc = sc;
    return STATUS_SUCCESS;
}

static NTSTATUS EvtUnassignSwapChain(IDDCX_MONITOR mon)
{
    Log("UnassignSwapChain");
    StopSwapChain(SwiddGetContext(SwiddMonitorContext(mon)->Device));
    return STATUS_SUCCESS;
}

/* ---- adapter / monitor ------------------------------------------------- */

static NTSTATUS EvtAdapterInitFinished(IDDCX_ADAPTER adapter, const IDARG_IN_ADAPTER_INIT_FINISHED *in)
{
    WDFDEVICE device = SwiddAdapterContext(adapter)->Device;
    SWIDD_DEVICE_CONTEXT *ctx = SwiddGetContext(device);
    Log("AdapterInitFinished: 0x%08lX", (unsigned long)in->AdapterInitStatus);
    if (!NT_SUCCESS(in->AdapterInitStatus)) return STATUS_SUCCESS;

    ReadConfig();
    LUID luid = {};
    if (!g_cfgRender) {
        FindSwitchRender(&luid);
        Log("render=0: IddCxAdapterSetRenderAdapter not called, the OS picks the render adapter");
    } else if (g_cfgHaveLuid || FindSwitchRender(&luid)) {
        if (g_cfgHaveLuid) luid = g_cfgLuid;
        IDARG_IN_ADAPTERSETRENDERADAPTER ra = {};
        ra.PreferredRenderAdapter = luid;
        IddCxAdapterSetRenderAdapter(adapter, &ra);
        Log("IddCxAdapterSetRenderAdapter(switchrender %08lX:%08lX) called", (unsigned long)luid.HighPart,
            (unsigned long)luid.LowPart);
    } else {
        Log("switchrender adapter not found: the OS picks the render adapter");
    }

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SWIDD_MONITOR_CONTEXT);
    IDDCX_MONITOR_INFO info = {};
    info.Size = sizeof(info);
    info.MonitorType = g_cfgIndirect ? DISPLAYCONFIG_OUTPUT_TECHNOLOGY_INDIRECT_WIRED : DISPLAYCONFIG_OUTPUT_TECHNOLOGY_HDMI;
    info.ConnectorIndex = 0;
    info.MonitorDescription.Size = sizeof(info.MonitorDescription);
    info.MonitorDescription.Type = IDDCX_MONITOR_DESCRIPTION_TYPE_EDID;
    static BYTE edid[128];
    BuildEdid(edid);
    info.MonitorDescription.DataSize = g_cfgEdid ? sizeof(edid) : 0;   /* no EDID: default modes */
    info.MonitorDescription.pData = g_cfgEdid ? edid : NULL;
    /* {7D4A3B21-55C2-4E0B-9A3F-6B1E2C8D0F41} */
    static const GUID container = { 0x7d4a3b21, 0x55c2, 0x4e0b, { 0x9a, 0x3f, 0x6b, 0x1e, 0x2c, 0x8d, 0x0f, 0x41 } };
    info.MonitorContainerId = container;
    IDARG_IN_MONITORCREATE mc = {};
    mc.ObjectAttributes = &attr;
    mc.pMonitorInfo = &info;
    IDARG_OUT_MONITORCREATE mco = {};
    NTSTATUS st = IddCxMonitorCreate(adapter, &mc, &mco);
    Log("IddCxMonitorCreate: 0x%08lX", (unsigned long)st);
    if (!NT_SUCCESS(st)) return STATUS_SUCCESS;
    SwiddMonitorContext(mco.MonitorObject)->Device = device;
    ctx->Monitor = mco.MonitorObject;
    IDARG_OUT_MONITORARRIVAL ma = {};
    st = IddCxMonitorArrival(mco.MonitorObject, &ma);
    Log("IddCxMonitorArrival: 0x%08lX (OS adapter %08lX:%08lX target %u)", (unsigned long)st,
        (unsigned long)ma.OsAdapterLuid.HighPart, (unsigned long)ma.OsAdapterLuid.LowPart, ma.OsTargetId);
    /* 0.1.0: returning the failure made IddCx end the host (PnP restarted it 6 times, then problem 43). */
    return STATUS_SUCCESS;
}

static NTSTATUS EvtD0Entry(WDFDEVICE device, WDF_POWER_DEVICE_STATE prev)
{
    SWIDD_DEVICE_CONTEXT *ctx = SwiddGetContext(device);
    if (ctx->Adapter) return STATUS_SUCCESS;
    IDDCX_ADAPTER_CAPS caps = {};
    IDDCX_ENDPOINT_VERSION ver = {};
    ver.Size = sizeof(ver);
    ver.MajorVer = 0;
    ver.MinorVer = 1;
    caps.Size = sizeof(caps);
    caps.MaxMonitorsSupported = 1;
    /* 0.1.6: the sum of RequiredBandwidth of all active target modes may never exceed this
       (IddCx.h). 0.1.0-0.1.5 left it 0, so no mode fitted and Windows never turned the
       monitor on (SetDisplayConfig extend -> ERROR_GEN_FAILURE). */
    caps.MaxDisplayPipelineRate = (UINT64)SWIDD_HZ * SWIDD_WIDTH * SWIDD_HEIGHT * 4;
    caps.EndPointDiagnostics.Size = sizeof(caps.EndPointDiagnostics);
    caps.EndPointDiagnostics.GammaSupport = IDDCX_FEATURE_IMPLEMENTATION_NONE;
    caps.EndPointDiagnostics.TransmissionType = IDDCX_TRANSMISSION_TYPE_WIRED_OTHER;
    caps.EndPointDiagnostics.pEndPointFriendlyName = L"Switch GPU test display";
    caps.EndPointDiagnostics.pEndPointManufacturerName = L"SwitchWOA";
    caps.EndPointDiagnostics.pEndPointModelName = L"SwitchIdd";
    caps.EndPointDiagnostics.pFirmwareVersion = &ver;
    caps.EndPointDiagnostics.pHardwareVersion = &ver;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SWIDD_ADAPTER_CONTEXT);
    IDARG_IN_ADAPTER_INIT in = {};
    in.WdfDevice = device;
    in.pCaps = &caps;
    in.ObjectAttributes = &attr;
    IDARG_OUT_ADAPTER_INIT out = {};
    NTSTATUS st = IddCxAdapterInitAsync(&in, &out);
    Log("IddCxAdapterInitAsync: 0x%08lX", (unsigned long)st);
    if (NT_SUCCESS(st)) {
        SwiddAdapterContext(out.AdapterObject)->Device = device;
        ctx->Adapter = out.AdapterObject;
    }
    return st;
}

static void EvtDeviceCleanup(WDFOBJECT obj)
{
    StopSwapChain(SwiddGetContext((WDFDEVICE)obj));
}

static NTSTATUS EvtDeviceAdd(WDFDRIVER driver, PWDFDEVICE_INIT init)
{
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = EvtD0Entry;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);

    IDD_CX_CLIENT_CONFIG cfg;
    IDD_CX_CLIENT_CONFIG_INIT(&cfg);
    cfg.EvtIddCxAdapterInitFinished = EvtAdapterInitFinished;
    cfg.EvtIddCxAdapterCommitModes = EvtCommitModes;
    cfg.EvtIddCxParseMonitorDescription = EvtParseMonitorDescription;
    cfg.EvtIddCxMonitorGetDefaultDescriptionModes = EvtGetDefaultModes;
    cfg.EvtIddCxMonitorQueryTargetModes = EvtQueryTargetModes;
    cfg.EvtIddCxMonitorAssignSwapChain = EvtAssignSwapChain;
    cfg.EvtIddCxMonitorUnassignSwapChain = EvtUnassignSwapChain;
    NTSTATUS st = IddCxDeviceInitConfig(init, &cfg);
    if (!NT_SUCCESS(st)) { Log("IddCxDeviceInitConfig: 0x%08lX", (unsigned long)st); return st; }

    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attr, SWIDD_DEVICE_CONTEXT);
    attr.EvtCleanupCallback = EvtDeviceCleanup;
    WDFDEVICE device = NULL;
    st = WdfDeviceCreate(&init, &attr, &device);
    if (!NT_SUCCESS(st)) { Log("WdfDeviceCreate: 0x%08lX", (unsigned long)st); return st; }
    st = IddCxDeviceInitialize(device);
    Log("SwitchIdd " SWIDD_VERSION ": device added, IddCxDeviceInitialize 0x%08lX", (unsigned long)st);
    return st;
}

extern "C" NTSTATUS DriverEntry(PDRIVER_OBJECT driverObject, PUNICODE_STRING registryPath)
{
    WDF_DRIVER_CONFIG config;
    WDF_OBJECT_ATTRIBUTES attr;
    WDF_OBJECT_ATTRIBUTES_INIT(&attr);
    WDF_DRIVER_CONFIG_INIT(&config, EvtDeviceAdd);
    return WdfDriverCreate(driverObject, registryPath, &attr, &config, WDF_NO_HANDLE);
}
