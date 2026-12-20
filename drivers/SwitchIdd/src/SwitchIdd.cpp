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

#define SWIDD_VERSION "0.1.29"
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
/* 0.1.29 (GPU desktop from SwitchCenter): "desktop=1 boot=<s>" in config.txt is written at sign-in
   for this boot only (boot = UTC seconds since 1601 when Windows started). The root device stays
   after a restart; with a config of an earlier boot no monitor is reported, so the sign-in screen
   is never on a screen that nothing shows. Test configs (no desktop=1) are not checked. */
static bool g_cfgStale = false;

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
#define PANEL_STG 3                        /* 0.1.28: was 2 */
struct SWIDD_PANEL {
    D3DKMT_HANDLE Adapter;
    ULONG Version;
    ID3D11Texture2D *Stg[PANEL_STG];               /* 0.1.14: GPU copies of DWM frames, read by CopyThread */
    ID3D11Query *Done;                     /* 0.1.17: copy finished before DWM gets the buffer back */
    ULONGLONG CopyWaitUs, CopyWaits, CopyWaitTimeouts;
    ID3D11Texture2D *Chk;                  /* 0.1.18: race check copy (racecheck.txt) */
    ULONGLONG ChkFrames, ChkDiff, ChkRows, ChkSkip;
    LARGE_INTEGER StgT0[PANEL_STG];
    int StgBusy;                           /* staging index being sent or -1 (under Lock) */
    /* 0.1.28: finished copies waiting for the panel, oldest first (under Lock). One copy is
       busy for most of a panel refresh (the flip wait), so with two textures a second DWM frame
       in the same refresh overwrote the waiting one (~5 frames/s lost). Two may wait now. */
    int StgQ[PANEL_STG], StgQn, StgQmax;
    ULONGLONG QWaited;                     /* frames that found another one waiting */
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
#define FL_TILE 64
#define FL_MAXT 512
#define FL_HIST 16
static struct {
    int On;
    UINT W, H, Tx, Ty;
    ULONG Hash[FL_HIST][FL_MAXT];         /* ring: frame n % FL_HIST (0.1.23: 16 frames, was 3) */
    ULONGLONG Old, Later, Unique;         /* 0.1.23: odd frame = an older frame / shown again later / never seen */
    ULONGLONG PendFrame, PendId;          /* 0.1.23: odd frame waiting to be seen again (0 = none) */
    UINT PendN;
    USHORT PendT[FL_MAXT];
    ULONG PendH[FL_MAXT];
    UCHAR *Prev;                          /* pixels of frame n-1, tight rows */
    ULONGLONG Frames, Flashes, Saved, T0;
    ULONGLONG Reverts, RevSaved, RevK[8];   /* 0.1.25: short excursions (3..6 frames) that come back */
} g_fl = { -1 };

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
    g_panel.StgBusy = -1;
    g_panel.StgQn = 0;
    /* test switches: swidd-stg2.txt = one waiting frame as before, swidd-oldflip.txt = switchdisplay's old flip wait */
    g_panel.StgQmax = GetFileAttributesW(L"C:\\Users\\Public\\swidd-stg2.txt") != INVALID_FILE_ATTRIBUTES ? 1 : 2;
    ULONG oldFlip = GetFileAttributesW(L"C:\\Users\\Public\\swidd-oldflip.txt") != INVALID_FILE_ATTRIBUTES ? 1 : 0;
    Log("panel: up to %d waiting frames, %s flip wait", g_panel.StgQmax, oldFlip ? "old" : "new");
    D3DKMT_ENUMADAPTERS2 e = {};
    NTSTATUS st = D3DKMTEnumAdapters2(&e);
    if (st != 0 || e.NumAdapters == 0) { Log("panel: D3DKMTEnumAdapters2 0x%08lX", (unsigned long)st); return; }
    Log("panel: %lu adapters to ask", (unsigned long)e.NumAdapters);
    e.pAdapters = (D3DKMT_ADAPTERINFO *)calloc(e.NumAdapters, sizeof(D3DKMT_ADAPTERINFO));
    if (!e.pAdapters) return;
    st = D3DKMTEnumAdapters2(&e);
    for (ULONG i = 0; st == 0 && i < e.NumAdapters; i++) {
        SWD_IDD_ESCAPE v = {};
        v.Magic = SWD_IDD_MAGIC_VER;
        v.Width = oldFlip;
        NTSTATUS es = PanelEscape(e.pAdapters[i].hAdapter, &v);
        /* 0.1.26: say what each adapter answered, so a missing switchdisplay can be explained. */
        Log("panel: adapter %lu luid %08lX:%08lX escape 0x%08lX version 0x%06lX", i,
            (unsigned long)e.pAdapters[i].AdapterLuid.HighPart, (unsigned long)e.pAdapters[i].AdapterLuid.LowPart,
            (unsigned long)es, (unsigned long)v.Version);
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
    for (int k = 0; k < PANEL_STG; k++)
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
    if (g_panel.Done) g_panel.Done->Release();
    if (g_panel.Chk) g_panel.Chk->Release();
    if (g_fl.On > 0) Log("panel: flash catcher: %llu frames, %llu flashes, %llu saved; odd frame = older frame %llu, shown again later %llu, never seen %llu (" SWIDD_VERSION ")", g_fl.Frames, g_fl.Flashes, g_fl.Saved, g_fl.Old, g_fl.Later, g_fl.Unique);
    if (g_fl.On > 0) Log("panel: revert catcher: %llu reverts (back after 3: %llu, 4: %llu, 5: %llu, 6: %llu frames), %llu saved", g_fl.Reverts, g_fl.RevK[3], g_fl.RevK[4], g_fl.RevK[5], g_fl.RevK[6], g_fl.RevSaved);
    g_panel.Chk = NULL;
    Log("panel: race check: %llu frames checked, %llu changed while held (%llu rows), %llu skipped (0.1.18)",
        g_panel.ChkFrames, g_panel.ChkDiff, g_panel.ChkRows, g_panel.ChkSkip);
    Log("panel: copy waits %llu, avg %llu us, gave up %llu (0.1.17)", g_panel.CopyWaits,
        g_panel.CopyWaits ? g_panel.CopyWaitUs / g_panel.CopyWaits : 0ull, g_panel.CopyWaitTimeouts);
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
/* 0.1.18 (flicker): does DWM draw into a buffer while the IDD still holds it?
   With C:\Users\Public\swidd-racecheck.txt (0.1.19: outside swidd, the kit empties it), every 2nd frame is copied a second
   time 20 ms after the first copy and the two copies are compared. While the IDD
   holds the buffer nobody may change it, so any difference means DWM (or the GPU)
   wrote into a buffer it does not own: half-drawn frames on the panel. */
static BOOL PanelWaitQuery(ID3D11DeviceContext *ctx, ID3D11Query *q, int ms)
{
    LARGE_INTEGER a, b, f;
    BOOL done = FALSE;
    QueryPerformanceCounter(&a);
    QueryPerformanceFrequency(&f);
    ctx->End(q);
    ctx->Flush();
    for (int n = 0; n < 2000000; n++) {
        if (ctx->GetData(q, &done, sizeof(done), 0) == S_OK && done) return TRUE;
        if (n > 50) Sleep(0);
        QueryPerformanceCounter(&b);
        if ((b.QuadPart - a.QuadPart) * 1000 / f.QuadPart > ms) return FALSE;
    }
    return FALSE;
}

static void PanelRaceCheck(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex, ID3D11Texture2D *first)
{
    static int on = -1;
    static ULONG frame;
    if (on < 0) {
        on = GetFileAttributesW(L"C:\\Users\\Public\\swidd-racecheck.txt") != INVALID_FILE_ATTRIBUTES;
        Log("panel: race check %s (racecheck.txt)", on ? "on" : "off");
    }
    if (!on || !g_panel.Done || (++frame & 1)) return;
    D3D11_TEXTURE2D_DESC td;
    first->GetDesc(&td);
    if (g_panel.Chk) {
        D3D11_TEXTURE2D_DESC cd;
        g_panel.Chk->GetDesc(&cd);
        if (cd.Width != td.Width || cd.Height != td.Height || cd.Format != td.Format) { g_panel.Chk->Release(); g_panel.Chk = NULL; }
    }
    if (!g_panel.Chk && FAILED(dev->CreateTexture2D(&td, NULL, &g_panel.Chk))) { g_panel.Chk = NULL; g_panel.ChkSkip++; return; }
    Sleep(20);
    ctx->CopySubresourceRegion(g_panel.Chk, 0, 0, 0, 0, tex, 0, NULL);
    if (!PanelWaitQuery(ctx, g_panel.Done, 100)) { g_panel.ChkSkip++; return; }
    D3D11_MAPPED_SUBRESOURCE m1, m2;
    if (FAILED(ctx->Map(first, 0, D3D11_MAP_READ, 0, &m1))) { g_panel.ChkSkip++; return; }
    if (FAILED(ctx->Map(g_panel.Chk, 0, D3D11_MAP_READ, 0, &m2))) { ctx->Unmap(first, 0); g_panel.ChkSkip++; return; }
    ULONG rows = 0;
    for (UINT y = 0; y < td.Height; y++)
        if (memcmp((UCHAR *)m1.pData + (SIZE_T)y * m1.RowPitch, (UCHAR *)m2.pData + (SIZE_T)y * m2.RowPitch, (SIZE_T)td.Width * 4)) rows++;
    ctx->Unmap(g_panel.Chk, 0);
    ctx->Unmap(first, 0);
    g_panel.ChkFrames++;
    if (rows) {
        g_panel.ChkDiff++;
        g_panel.ChkRows += rows;
        if (g_panel.ChkDiff <= 20) Log("panel: race check: frame changed while held, %lu of %u rows differ", rows, td.Height);
    }
}

static void PanelFrame(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *tex)
{
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    EnterCriticalSection(&g_panel.Lock);
    int busy = g_panel.StgBusy, k = -1;
    if (g_panel.StgQn > 0) g_panel.QWaited++;
    if (g_panel.StgQn >= g_panel.StgQmax) {   /* too many waiting: the oldest is dropped and reused */
        k = g_panel.StgQ[0];
        for (int i = 1; i < g_panel.StgQn; i++) g_panel.StgQ[i - 1] = g_panel.StgQ[i];
        g_panel.StgQn--;
        g_panel.Dropped++;
    }
    /* else a texture that is neither busy nor waiting (3 textures, at most 1 + 1 in use here) */
    for (int t = 0; t < PANEL_STG && k < 0; t++) {
        int used = t == busy;
        for (int i = 0; i < g_panel.StgQn; i++) if (g_panel.StgQ[i] == t) used = 1;
        if (!used) k = t;
    }
    LeaveCriticalSection(&g_panel.Lock);
    if (!g_panel.Stg[0] || td.Width != g_panel.W || td.Height != g_panel.H) {
        EnterCriticalSection(&g_panel.Lock);
        g_panel.StgQn = 0;                    /* waiting frames of the old size are not shown */
        busy = g_panel.StgBusy;
        LeaveCriticalSection(&g_panel.Lock);
        if (busy >= 0) return;   /* the copy thread still reads the old size; next frame */
        for (int i = 0; i < PANEL_STG; i++) {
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
        k = 0;
    }
    if (k < 0) k = busy == 0 ? 1 : 0;       /* cannot happen */
    QueryPerformanceCounter(&g_panel.StgT0[k]);
    ctx->CopySubresourceRegion(g_panel.Stg[k], 0, 0, 0, 0, tex, 0, NULL);
    /* 0.1.17 (flicker): DWM gets this buffer back at IddCxSwapChainFinishedProcessingFrame
       and draws the next frame into it on its own GPU channel. switchgpu has no implicit
       sync between processes, so the copy could still be queued and read the half-drawn
       next frame (menus and Settings flickered). Wait until the GPU copy is done first.
       C:\Users\Public\swidd-nocopywait.txt turns this off (to compare). */
    static int noWait = -1;
    if (noWait < 0) noWait = GetFileAttributesW(L"C:\\Users\\Public\\swidd-nocopywait.txt") != INVALID_FILE_ATTRIBUTES;
    if (!noWait) {
        if (!g_panel.Done) {
            D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
            if (FAILED(dev->CreateQuery(&qd, &g_panel.Done))) g_panel.Done = NULL;
        }
        if (g_panel.Done) {
            LARGE_INTEGER a, b, f;
            QueryPerformanceCounter(&a);
            ctx->End(g_panel.Done);
            ctx->Flush();
            BOOL done = FALSE;
            for (int n = 0; n < 200000; n++) {
                if (ctx->GetData(g_panel.Done, &done, sizeof(done), 0) == S_OK && done) break;
                if (n > 50) Sleep(0);
                if ((n & 1023) == 1023) {
                    QueryPerformanceCounter(&b); QueryPerformanceFrequency(&f);
                    if ((b.QuadPart - a.QuadPart) * 1000 / f.QuadPart > 100) break;   /* give up after 100 ms */
                }
            }
            QueryPerformanceCounter(&b);
            QueryPerformanceFrequency(&f);
            g_panel.CopyWaitUs += (ULONGLONG)((b.QuadPart - a.QuadPart) * 1000000 / f.QuadPart);
            g_panel.CopyWaits++;
            if (!done) g_panel.CopyWaitTimeouts++;
            if (done) PanelRaceCheck(dev, ctx, tex, g_panel.Stg[k]);
        }
    } else {
        ctx->Flush();
    }
    if (!g_panel.CopyThread) { PanelFinish(k); return; }
    EnterCriticalSection(&g_panel.Lock);
    g_panel.StgQ[g_panel.StgQn++] = k;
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
        int k = -1;
        if (g_panel.StgQn > 0) {
            k = g_panel.StgQ[0];
            for (int i = 1; i < g_panel.StgQn; i++) g_panel.StgQ[i - 1] = g_panel.StgQ[i];
            g_panel.StgQn--;
        }
        g_panel.StgBusy = k;
        int more = g_panel.StgQn;
        LeaveCriticalSection(&g_panel.Lock);
        if (k >= 0 && !g_panel.Stop) PanelFinish(k);
        EnterCriticalSection(&g_panel.Lock);
        g_panel.StgBusy = -1;
        LeaveCriticalSection(&g_panel.Lock);
        if (more) SetEvent(g_panel.CopyWake);   /* auto-reset event: the next waiting frame */
    }
    if (av) AvRevertMmThreadCharacteristics(av);
    return 0;
}

/* 0.1.20 (flicker): catch the flicker frame. With C:\Users\Public\swidd-flash.txt every
   frame the panel gets is hashed in 64x64 tiles (every 2nd row). A tile that is the same
   in frames n-2 and n but different in n-1 is a one-frame flash: frame n-1 and frame n
   are saved as swidd\flash-NN-a.bmp (the odd frame) and flash-NN-b.bmp (the next one). */

static void FlashSave(const char *tag, ULONGLONG nr, const UCHAR *px, UINT w, UINT h, UINT pitch)
{
    char path[MAX_PATH];
    wsprintfA(path, "C:\\Users\\Public\\swidd\\flash-%02u-%s.bmp", (UINT)nr, tag);
    HANDLE f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return;
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    ZeroMemory(&fh, sizeof(fh));
    ZeroMemory(&ih, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + w * 4 * h;
    ih.biSize = sizeof(ih);
    ih.biWidth = (LONG)w;
    ih.biHeight = -(LONG)h;               /* top-down */
    ih.biPlanes = 1;
    ih.biBitCount = 32;
    ih.biCompression = BI_RGB;
    DWORD wr;
    WriteFile(f, &fh, sizeof(fh), &wr, NULL);
    WriteFile(f, &ih, sizeof(ih), &wr, NULL);
    for (UINT y = 0; y < h; y++) WriteFile(f, px + (SIZE_T)y * pitch, w * 4, &wr, NULL);
    CloseHandle(f);
}

static void FlashCheck(const UCHAR *px, UINT pitch, UINT w, UINT h)
{
    if (g_fl.On < 0) {
        g_fl.On = GetFileAttributesW(L"C:\\Users\\Public\\swidd-flash.txt") != INVALID_FILE_ATTRIBUTES;
        Log("panel: flash catcher %s (swidd-flash.txt)", g_fl.On ? "on" : "off");
    }
    if (!g_fl.On) return;
    if (!g_fl.T0) g_fl.T0 = GetTickCount64();
    if (w != g_fl.W || h != g_fl.H) {
        free(g_fl.Prev);
        g_fl.Prev = (UCHAR *)malloc((SIZE_T)w * 4 * h);
        g_fl.W = w; g_fl.H = h;
        g_fl.Tx = (w + FL_TILE - 1) / FL_TILE;
        g_fl.Ty = (h + FL_TILE - 1) / FL_TILE;
        g_fl.Frames = 0;
        if (!g_fl.Prev || g_fl.Tx * g_fl.Ty > FL_MAXT) { g_fl.On = 0; Log("panel: flash catcher off (%ux%u)", w, h); return; }
    }
    ULONG *cur = g_fl.Hash[g_fl.Frames % FL_HIST];
    for (UINT t = 0; t < g_fl.Tx * g_fl.Ty; t++) cur[t] = 2166136261u;
    for (UINT y = 0; y < h; y += 2) {
        const ULONG *row = (const ULONG *)(px + (SIZE_T)y * pitch);
        ULONG *hr = cur + (y / FL_TILE) * g_fl.Tx;
        for (UINT x = 0; x < w; x++) hr[x / FL_TILE] = (hr[x / FL_TILE] ^ row[x]) * 16777619u;
    }
    /* 0.1.23: does the odd frame of the last flash come back later (it was a NEW frame shown
       too early, and the frame after it an old one again)? */
    if (g_fl.PendFrame) {
        UINT m = 0;
        for (UINT i = 0; i < g_fl.PendN; i++) if (cur[g_fl.PendT[i]] == g_fl.PendH[i]) m++;
        if (m == g_fl.PendN) {
            g_fl.Later++;
            if (g_fl.PendId <= 5000) Log("panel: flash #%llu: its odd frame was shown again %llu frames later (a newer frame shown too early)", g_fl.PendId, g_fl.Frames - g_fl.PendFrame);
            g_fl.PendFrame = 0;
        } else if (g_fl.Frames - g_fl.PendFrame > 60) {
            g_fl.Unique++;
            if (g_fl.PendId <= 5000) Log("panel: flash #%llu: its odd frame was never shown before or after (content seen only once)", g_fl.PendId);
            g_fl.PendFrame = 0;
        }
    }
    if (g_fl.Frames >= 2) {
        const ULONG *p1 = g_fl.Hash[(g_fl.Frames - 1) % FL_HIST], *p2 = g_fl.Hash[(g_fl.Frames - 2) % FL_HIST];
        UINT n = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        for (UINT t = 0; t < g_fl.Tx * g_fl.Ty; t++) {
            if (cur[t] == p2[t] && cur[t] != p1[t]) {
                UINT tx = t % g_fl.Tx, ty = t / g_fl.Tx;
                n++;
                if (tx < x0) x0 = tx; if (tx > x1) x1 = tx;
                if (ty < y0) y0 = ty; if (ty > y1) y1 = ty;
            }
        }
        if (n) {
            g_fl.Flashes++;
            if (g_fl.Flashes <= 5000)
                Log("panel: flash #%llu at panel frame %llu: %u tiles, x %u..%u y %u..%u (px)", g_fl.Flashes, g_fl.Frames, n,
                    x0 * FL_TILE, (x1 + 1) * FL_TILE, y0 * FL_TILE, (y1 + 1) * FL_TILE);
            /* 0.1.23: the odd frame (n-1) on the changed tiles: equal to an older frame n-1-k? */
            {
                const ULONG *odd = p1;
                UINT kmax = (UINT)(g_fl.Frames - 1 < FL_HIST - 2 ? g_fl.Frames - 1 : FL_HIST - 2), kfound = 0;   /* slot n-1-k must not be n's */
                for (UINT k = 2; k <= kmax && !kfound; k++) {
                    const ULONG *old = g_fl.Hash[(g_fl.Frames - 1 - k) % FL_HIST];
                    UINT m = 0;
                    for (UINT t = 0; t < g_fl.Tx * g_fl.Ty; t++) if (cur[t] == p2[t] && cur[t] != p1[t] && old[t] == odd[t]) m++;
                    if (m == n) kfound = k;
                }
                if (g_fl.PendFrame) { g_fl.Unique++; g_fl.PendFrame = 0; }   /* overlapped by a new flash: count as unseen */
                if (kfound) {
                    g_fl.Old++;
                    if (g_fl.Flashes <= 5000) Log("panel: flash #%llu: odd frame = the frame %u frames before it (an OLD frame shown again)", g_fl.Flashes, kfound);
                } else {
                    g_fl.PendN = 0;
                    for (UINT t = 0; t < g_fl.Tx * g_fl.Ty; t++)
                        if (cur[t] == p2[t] && cur[t] != p1[t]) { g_fl.PendT[g_fl.PendN] = (USHORT)t; g_fl.PendH[g_fl.PendN] = odd[t]; g_fl.PendN++; }
                    g_fl.PendFrame = g_fl.Frames;
                    g_fl.PendId = g_fl.Flashes;
                }
            }
            /* 0.1.21: the kit's 30 s load window (a bouncing square) flashes too; save
               only from 60 s on, when the user is trying menus */
            /* 0.1.22: 1-2 tile flashes are the mouse pointer (drawn into the frame) after a tap */
            if (g_fl.Saved < 8 && n >= 6 && GetTickCount64() - g_fl.T0 > 60000) {
                g_fl.Saved++;
                FlashSave("a", g_fl.Saved, g_fl.Prev, w, h, w * 4);
                FlashSave("b", g_fl.Saved, px, w, h, pitch);
            }
        }
    }
    /* 0.1.25 (W8b3 menu flicker): the menu that loses its lower half for 2-3 frames (slow-motion
       video) is not A-B-A. A tile that now shows again what it showed k frames ago (k = 3..6, about
       50-100 ms) after k-1 frames of something else is a short excursion that came back. Tiles that
       changed in each of the last 8 frames (the ticker, animations) do not count. */
    if (g_fl.Frames >= 9) {
        UINT kmin = 99, n = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        for (UINT t = 0; t < g_fl.Tx * g_fl.Ty; t++) {
            UINT busy = 1, j, k;
            for (j = 1; j <= 8 && busy; j++)
                if (g_fl.Hash[(g_fl.Frames - j) % FL_HIST][t] == g_fl.Hash[(g_fl.Frames - j - 1) % FL_HIST][t]) busy = 0;
            if (busy) continue;
            if (cur[t] == g_fl.Hash[(g_fl.Frames - 1) % FL_HIST][t]) continue;   /* unchanged now */
            for (k = 3; k <= 6; k++) {
                if (cur[t] != g_fl.Hash[(g_fl.Frames - k) % FL_HIST][t]) continue;
                for (j = 1; j < k; j++) if (g_fl.Hash[(g_fl.Frames - j) % FL_HIST][t] == cur[t]) break;
                if (j < k) break;   /* seen within the excursion: not a clean return */
                UINT tx = t % g_fl.Tx, ty = t / g_fl.Tx;
                n++;
                if (k < kmin) kmin = k;
                if (tx < x0) x0 = tx; if (tx > x1) x1 = tx;
                if (ty < y0) y0 = ty; if (ty > y1) y1 = ty;
                break;
            }
        }
        if (n >= 4) {
            g_fl.Reverts++;
            g_fl.RevK[kmin < 8 ? kmin : 7]++;
            if (g_fl.Reverts <= 2000)
                Log("panel: revert #%llu at panel frame %llu: %u tiles back to %u frames ago, x %u..%u y %u..%u (px)", g_fl.Reverts, g_fl.Frames, n, kmin,
                    x0 * FL_TILE, (x1 + 1) * FL_TILE, y0 * FL_TILE, (y1 + 1) * FL_TILE);
            if (g_fl.RevSaved < 8 && n >= 6 && GetTickCount64() - g_fl.T0 > 60000) {
                g_fl.RevSaved++;
                FlashSave("rev-a", g_fl.RevSaved, g_fl.Prev, w, h, w * 4);   /* the last frame of the excursion */
                FlashSave("rev-b", g_fl.RevSaved, px, w, h, pitch);          /* back */
            }
        }
    }
    for (UINT y = 0; y < h; y++) memcpy(g_fl.Prev + (SIZE_T)y * w * 4, px + (SIZE_T)y * pitch, (SIZE_T)w * 4);
    g_fl.Frames++;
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
    /* 0.1.27: Sleep(1) sleeps a whole timer tick (~15.6 ms) in WUDFHost, which does not raise the
       timer resolution; poll with a high-resolution waitable timer every 0.5 ms instead
       (pointed out on X by mintian, 2026-12-14). Falls back to Sleep(1) without the timer. */
    static HANDLE s_hrTimer = (HANDLE)-1;
    if (s_hrTimer == (HANDLE)-1)
        s_hrTimer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                           TIMER_ALL_ACCESS);
    while ((hr = ctx->Map(stg, 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &m)) == DXGI_ERROR_WAS_STILL_DRAWING && !g_panel.Stop) {
        LARGE_INTEGER due;
        due.QuadPart = -5000;   /* 0.5 ms, relative, 100 ns units */
        if (s_hrTimer && SetWaitableTimer(s_hrTimer, &due, 0, NULL, NULL, FALSE))
            WaitForSingleObject(s_hrTimer, 5);
        else
            Sleep(1);
    }
    if (FAILED(hr)) {
        if (g_panel.Errors++ < 5) Log("panel: Map hr=0x%08lX", (unsigned long)hr);
        return;
    }
    QueryPerformanceCounter(&tm);
    FlashCheck((const UCHAR *)m.pData, m.RowPitch, td.Width, td.Height);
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
        Log("panel queue: %llu frames found another one waiting (up to %d may wait)", g_panel.QWaited, g_panel.StgQmax);
        Log("panel copy wait: %llu waits, avg %llu us, gave up %llu", g_panel.CopyWaits,
            g_panel.CopyWaits ? g_panel.CopyWaitUs / g_panel.CopyWaits : 0ull, g_panel.CopyWaitTimeouts);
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
    g_cfgStale = false;
    if (strstr(buf, "desktop=1") != NULL) {
        const char *bt = strstr(buf, "boot=");
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        ULONGLONG now = ((((ULONGLONG)ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000000ull;
        ULONGLONG boot = now - GetTickCount64() / 1000ull;
        ULONGLONG want = bt ? _strtoui64(bt + 5, NULL, 10) : 0ull;
        ULONGLONG diff = want > boot ? want - boot : boot - want;
        g_cfgStale = diff > 300ull;
        Log("config: desktop=1, written for boot %llu, this boot %llu (%s)", want, boot,
            g_cfgStale ? "an earlier boot: no monitor" : "this boot");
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
    if (g_cfgStale) return STATUS_SUCCESS;   /* 0.1.29: config of an earlier boot (see g_cfgStale) */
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
