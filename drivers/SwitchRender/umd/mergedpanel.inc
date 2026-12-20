/* mergedpanel.inc - step 2a (swrumd 0.50.0, 2026-12-18): one display driver.
 * In GPU mode switchdisplay 1.13.0 is the render adapter itself (it answers both
 * 'SWDV' and 'SWRV'), and there is no SwitchIdd: dwm.exe's composed frame goes to
 * the panel from here. At each kernel present the frame is copied to a staging
 * texture, mapped (the GPU work is done then) and handed to switchdisplay with
 * escape 'SWDF', like SwitchIdd did. With the old pair (switchdisplay display-only +
 * switchrender) no adapter answers both escapes and nothing changes. */
#include <d3dkmthk.h>
#include <d3d11_4.h>

#define MP_SWDV 0x56445753u   /* 'SWDV' */
#define MP_SWDF 0x46445753u   /* 'SWDF' */
#define MP_SWDT 0x54445753u   /* 'SWDT': Version (in) = VidPn source */
#define MP_SWRV 0x56525753u   /* 'SWRV' */
#define MP_RING 3
typedef struct { ULONG Magic, Version, Width, Height, Pitch, Top, Bottom, Result; ULONG64 Pixels; } MP_ESC;

typedef NTSTATUS(APIENTRY *MP_ENUM2)(D3DKMT_ENUMADAPTERS2 *);
typedef NTSTATUS(APIENTRY *MP_ESCFN)(const D3DKMT_ESCAPE *);
typedef NTSTATUS(APIENTRY *MP_CLOSE)(const D3DKMT_CLOSEADAPTER *);
static struct {
    int On;                       /* -1 not looked yet, 0 off, 1 on */
    D3DKMT_HANDLE Adapter;
    MP_ESCFN Esc;
    ULONG Version;                /* 0.52.0: of switchdisplay */
    LONG Errors;
    /* 0.53.0: one sender per VidPn source. DWM's thread copies the frame to a staging texture of
     * the ring, maps it (the GPU is done then) and goes on; the sender thread hands the mapped
     * picture to the driver. Before, DWM itself waited for the panel's and then the TV's flip,
     * one after the other: 12-15 frames/s with two screens. A slot stays mapped until DWM's
     * thread uses it again, so only that thread touches the D3D context. */
    struct MP_SRC {
        struct { ID3D11Texture2D *Tex; BOOL Mapped; MP_ESC E; void *Ptr; UINT Pitch; UINT64 Fence; } Slot[MP_RING];
        ID3D11Device *Dev;        /* the device the ring belongs to (compared only) */
        UINT W, H, Fmt, Next;
        HANDLE Thread, Work, Free;   /* Work: frames to send; Free: slots not in use (semaphores) */
        UINT Read;
        LONG Frames, Skipped;
        LONG Same;                /* frames with the same picture as the one before */
        ULONG Hash;
        double MsSum, MsMax, WaitSum, WaitMax;   /* DWM's thread; of it waiting for a free slot */
        double SendSum, SendMax;                 /* sender thread: the escape */
        /* 0.53.1: DWM presents both screens for every change on one of them, and each twice (dump
         * 2026-12-19: 4 presents per drawn frame): a frame nobody drew into is not sent again. */
        void *Last;               /* the draw texture sent last (compared only) */
        D3DKMT_HANDLE LastAlloc;
        LONGLONG LastAt;
        volatile LONG Force;      /* the last one did not reach the screen */
        LONG Idle;                /* presents skipped */
        HANDLE FenceEv;           /* 0.57.0: sender thread waits for the GPU */
        double GpuSum, GpuMax;    /* 0.57.0: sender thread: GPU wait */
    } S[2];
} g_mp = { -1 };

static NTSTATUS MpEscape(D3DKMT_HANDLE a, void *data, UINT size)
{
    D3DKMT_ESCAPE x;
    memset(&x, 0, sizeof(x));
    x.hAdapter = a;
    x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    x.pPrivateDriverData = data;
    x.PrivateDriverDataSize = size;
    return g_mp.Esc(&x);
}

/* 0.57.3: a frame. Flag 8 = NoAdapterSynchronization: no wait for dxgkrnl's adapter lock.
 * switchdisplay 1.13.37 keeps frames apart from mode and power changes itself.
 * C:\Users\Public\swrumd-escsync.txt = the old way while it exists (looked at every 64 frames). */
static volatile LONG g_escNoSync = -1, g_escPolls, g_escRefused;
/* 0.58.0: the test files are looked up once a second by a timer, not on the frame path (opening a
 * file can wait for seconds while the SD card is busy). */
static struct { INIT_ONCE Once; volatile LONG EscSync, AsyncOff, NoPresOff, Dump; } g_mpFlags = { INIT_ONCE_STATIC_INIT };
static LONG MpThere(const char *path) { return TestFile(path) != INVALID_FILE_ATTRIBUTES; }
static VOID CALLBACK MpFlagsRead(PTP_CALLBACK_INSTANCE i, PVOID c, PTP_TIMER t)
{
    (void)i; (void)c; (void)t;
    g_mpFlags.EscSync = MpThere("C:\\Users\\Public\\swrumd-escsync.txt");
    g_mpFlags.AsyncOff = MpThere("C:\\Users\\Public\\swrumd-asyncpanel-off.txt");
    g_mpFlags.NoPresOff = MpThere("C:\\Users\\Public\\swrumd-nopres-off.txt");
    g_mpFlags.Dump = MpThere("C:\\Users\\Public\\swrumd-dwmdump.txt");
}
static BOOL CALLBACK MpFlagsStart(PINIT_ONCE o, PVOID p, PVOID *c)
{
    HMODULE mod;
    PTP_TIMER t;
    ULARGE_INTEGER due;
    FILETIME ft;
    (void)o; (void)p; (void)c;
    if (!SwrDebug()) return TRUE;   /* 0.59.0 */
    MpFlagsRead(NULL, NULL, NULL);
    /* pinned: the timer runs as long as dwm.exe */
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN, (LPCSTR)(ULONG_PTR)MpFlagsRead, &mod)) return TRUE;
    t = CreateThreadpoolTimer(MpFlagsRead, NULL, NULL);
    if (!t) return TRUE;
    due.QuadPart = (ULONGLONG)-10000000LL;
    ft.dwLowDateTime = due.LowPart;
    ft.dwHighDateTime = due.HighPart;
    SetThreadpoolTimer(t, &ft, 1000, 300);
    return TRUE;
}
static void MpFlags(void) { InitOnceExecuteOnce(&g_mpFlags.Once, MpFlagsStart, NULL, NULL); }

static NTSTATUS MpFrameEscape(void *data, UINT size)
{
    D3DKMT_ESCAPE x;
    NTSTATUS st;
    if ((InterlockedIncrement(&g_escPolls) & 63) == 1) {
        LONG on;
        MpFlags();
        on = g_mp.Version >= 0x00010D25u && !g_escRefused && !g_mpFlags.EscSync;
        if (InterlockedExchange(&g_escNoSync, on) != on)
            Log("merged panel: frames %s the adapter lock", on ? "do not wait for" : "wait for");
    }
    if (g_escNoSync != 1) return MpEscape(g_mp.Adapter, data, size);
    memset(&x, 0, sizeof(x));
    x.hAdapter = g_mp.Adapter;
    x.Type = D3DKMT_ESCAPE_DRIVERPRIVATE;
    x.pPrivateDriverData = data;
    x.PrivateDriverDataSize = size;
    x.Flags.Value = 8;
    st = g_mp.Esc(&x);
    if (st == (NTSTATUS)0xC000000DL || st == (NTSTATUS)0xC00000BBL || st == (NTSTATUS)0xC0000022L) {
        InterlockedExchange(&g_escRefused, 1);
        InterlockedExchange(&g_escNoSync, 0);
        Log("merged panel: NoAdapterSynchronization refused (0x%08lX), back to the adapter lock", (unsigned long)st);
        return MpEscape(g_mp.Adapter, data, size);
    }
    return st;
}

static BOOL MergedPanelOn(void)
{
    HMODULE g;
    MP_ENUM2 en;
    MP_CLOSE cl;
    D3DKMT_ENUMADAPTERS2 e;
    ULONG i;
    if (g_mp.On >= 0) return g_mp.On == 1;
    g_mp.On = 0;
    if (lstrcmpiA(g_exe, "dwm.exe") != 0) return FALSE;
    if (TestFile("C:\\Users\\Public\\swrumd-nomergedpanel.txt") != INVALID_FILE_ATTRIBUTES) {
        Log("merged panel: off (swrumd-nomergedpanel.txt)");
        return FALSE;
    }
    g = GetModuleHandleA("gdi32.dll");
    if (!g) g = LoadLibraryA("gdi32.dll");
    en = g ? (MP_ENUM2)(void *)GetProcAddress(g, "D3DKMTEnumAdapters2") : NULL;
    g_mp.Esc = g ? (MP_ESCFN)(void *)GetProcAddress(g, "D3DKMTEscape") : NULL;
    cl = g ? (MP_CLOSE)(void *)GetProcAddress(g, "D3DKMTCloseAdapter") : NULL;
    if (!en || !g_mp.Esc || !cl) { Log("merged panel: no D3DKMT exports"); return FALSE; }
    memset(&e, 0, sizeof(e));
    if (en(&e) != 0 || e.NumAdapters == 0) { Log("merged panel: no adapters"); return FALSE; }
    e.pAdapters = (D3DKMT_ADAPTERINFO *)calloc(e.NumAdapters, sizeof(D3DKMT_ADAPTERINFO));
    if (!e.pAdapters) return FALSE;
    if (en(&e) == 0) {
        for (i = 0; i < e.NumAdapters; i++) {
            MP_ESC v;
            ULONG rv[2] = { MP_SWRV, 0 };
            NTSTATUS s1, s2;
            D3DKMT_CLOSEADAPTER c;
            memset(&v, 0, sizeof(v));
            v.Magic = MP_SWDV;
            s1 = MpEscape(e.pAdapters[i].hAdapter, &v, sizeof(v));
            s2 = MpEscape(e.pAdapters[i].hAdapter, rv, sizeof(rv));
            Log("merged panel: adapter %lu luid %08lX:%08lX SWDV 0x%08lX v 0x%06lX SWRV 0x%08lX v 0x%lX", i,
                (unsigned long)e.pAdapters[i].AdapterLuid.HighPart, (unsigned long)e.pAdapters[i].AdapterLuid.LowPart,
                (unsigned long)s1, (unsigned long)v.Version, (unsigned long)s2, (unsigned long)rv[1]);
            if (!g_mp.Adapter && s1 == 0 && v.Version >= 0x00010D00u && s2 == 0 && rv[1] != 0) {
                g_mp.Adapter = e.pAdapters[i].hAdapter;
                g_mp.Version = v.Version;
                continue;
            }
            c.hAdapter = e.pAdapters[i].hAdapter;
            cl(&c);
        }
    }
    free(e.pAdapters);
    g_mp.On = g_mp.Adapter ? 1 : 0;
    Log("merged panel: %s", g_mp.On ? "ON (switchdisplay GPU mode: frames go to the panel by escape)" : "off (no merged switchdisplay)");
    return g_mp.On == 1;
}

static LONGLONG MpNow(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

/* Textures drawn into since they were sent (touched). Small: only what MpNeed asked about. */
static struct { void *Res; volatile LONG Dirty; } g_mpT[8];
static void MpTouch(void *res)
{
    int i;
    for (i = 0; i < 8; i++)
        if (g_mpT[i].Res && (!res || g_mpT[i].Res == res)) g_mpT[i].Dirty = 1;
}

static double MpMs(LONGLONG a, LONGLONG b)
{
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    return (double)(b - a) * 1000.0 / (double)f.QuadPart;
}

/* 0.57.0 (step 2d): DWM's thread no longer waits for the GPU. It queues the copy to the staging
 * ring (mapped once, kept mapped), signals a fence and goes on with the next frame; the sender
 * thread waits for the fence and then hands the picture to the driver. One frame at a time is on
 * the GPU: DWM's next Flush waits for it. Measured before (TV): 15 ms of every 21.6 ms frame were
 * waits. pfnPresentCb needs nothing from the GPU here (flipemu finishes the flips).
 * 0.57.1: the default. Files that turn it off while they exist (looked at every 64 presents):
 *   C:\Users\Public\swrumd-asyncpanel-off.txt  DWM's thread waits for the GPU again
 *   C:\Users\Public\swrumd-nopres-off.txt      copy into the kernel allocation's texture first
 *                                                (otherwise the draw texture is sent) */
static struct {
    int On, NoPres;
    UINT Polls;
    BOOL Failed;
    ID3D11Device *Dev;
    ID3D11Fence *Fence;
    ID3D11DeviceContext4 *Ctx4;
    UINT64 Val;
    volatile LONG Pending;        /* frames on the GPU */
    HANDLE Idle;                  /* set while Pending is 0 (manual reset) */
    HANDLE GateEv;                /* 0.57.2: DWM's thread waits for the fence itself */
    LONG GateN;
    double GateSum;
} g_ap;

static BOOL ApWaitIdle(void)
{
    if (!g_ap.Idle || g_ap.Pending == 0) return TRUE;
    if (WaitForSingleObject(g_ap.Idle, 2500) == WAIT_OBJECT_0) return TRUE;
    Log("async panel: the GPU frame did not finish in 2.5 s (%ld pending)", g_ap.Pending);
    return FALSE;
}

/* 0.57.2: DWM's thread waits for the GPU only, not for the sender thread: one escape that hung for
 * seconds kept the next frame "pending" although the GPU had long finished it. */
static BOOL ApWaitGpu(void)
{
    HRESULT hr;
    if (!g_ap.Val || ID3D11Fence_GetCompletedValue(g_ap.Fence) >= g_ap.Val) return TRUE;
    if (!g_ap.GateEv) g_ap.GateEv = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_ap.GateEv) return ApWaitIdle();
    hr = ID3D11Fence_SetEventOnCompletion(g_ap.Fence, g_ap.Val, g_ap.GateEv);
    if (FAILED(hr)) return ApWaitIdle();
    while (ID3D11Fence_GetCompletedValue(g_ap.Fence) < g_ap.Val)   /* a late signal of an older wait is harmless */
        if (WaitForSingleObject(g_ap.GateEv, 2500) != WAIT_OBJECT_0) {
            Log("async panel: the GPU did not reach fence %llu in 2.5 s", (unsigned long long)g_ap.Val);
            return FALSE;
        }
    return TRUE;
}

static void ApDestroy(void *dev)
{
    if (!g_ap.Dev || (void *)g_ap.Dev != dev) return;
    (void)ApWaitIdle();
    if (g_ap.Ctx4) ID3D11DeviceContext4_Release(g_ap.Ctx4);
    if (g_ap.Fence) ID3D11Fence_Release(g_ap.Fence);
    g_ap.Ctx4 = NULL;
    g_ap.Fence = NULL;
    g_ap.Dev = NULL;
    g_ap.On = 0;
    g_ap.Polls = 0;
}

static BOOL ApMake(SWR_DEV *d)
{
    ID3D11Device5 *d5 = NULL;
    HRESULT h1, h2 = E_FAIL, h3 = E_FAIL;
    if (g_ap.Dev == d->Dev && g_ap.Fence) return TRUE;
    if (g_ap.Dev) return FALSE;           /* another device owns it */
    if (g_ap.Failed) return FALSE;
    if (!g_ap.Idle) g_ap.Idle = CreateEventW(NULL, TRUE, TRUE, NULL);
    h1 = ID3D11Device_QueryInterface(d->Dev, &IID_ID3D11Device5, (void **)&d5);
    if (SUCCEEDED(h1)) h2 = ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&g_ap.Fence);
    if (SUCCEEDED(h2)) h3 = ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext4, (void **)&g_ap.Ctx4);
    if (d5) ID3D11Device5_Release(d5);
    if (FAILED(h3) || !g_ap.Idle) {
        Log("async panel: no fence (0x%08lX 0x%08lX 0x%08lX), DWM's thread waits as before", (unsigned long)h1, (unsigned long)h2, (unsigned long)h3);
        if (g_ap.Fence) ID3D11Fence_Release(g_ap.Fence);
        g_ap.Fence = NULL;
        g_ap.Ctx4 = NULL;
        g_ap.Failed = TRUE;
        return FALSE;
    }
    g_ap.Dev = d->Dev;
    g_ap.Val = 0;
    return TRUE;
}

/* Called at the start of every merged present of dwm.exe. */
static void ApPoll(SWR_DEV *d)
{
    int on, np;
    if ((g_ap.Polls++ & 63) != 0) return;
    MpFlags();
    on = !g_mpFlags.AsyncOff;
    np = !g_mpFlags.NoPresOff;
    if (on && !ApMake(d)) on = 0;
    if (on == g_ap.On && np == g_ap.NoPres) return;
    (void)ApWaitIdle();
    g_ap.On = on;
    g_ap.NoPres = np;
    Log("async panel: %s, copy into the kernel allocation %s", on ? "ON (DWM does not wait for the GPU)" : "off", np ? "skipped" : "made");
}

static BOOL ApOn(SWR_DEV *d) { return g_ap.On == 1 && d && d->Dev == g_ap.Dev && g_ap.Fence != NULL; }

/* DWM's Flush: the previous frame must be done first (one frame on the GPU). */
static BOOL ApFlush(SWR_DEV *d)
{
    LONGLONG t0;
    if (!ApOn(d)) return FALSE;
    t0 = MpNow();
    (void)ApWaitGpu();
    g_ap.GateSum += MpMs(t0, MpNow());
    g_ap.GateN++;
    ID3D11DeviceContext_Flush(d->Ctx);
    return TRUE;
}

static void ApFrameDone(void)
{
    if (InterlockedDecrement(&g_ap.Pending) == 0) {
        SetEvent(g_ap.Idle);
        if (g_ap.Pending != 0) ResetEvent(g_ap.Idle);     /* a new frame came in between */
    }
}

/* 0.53.0: what DWM did in the next 6 frames, when swrumd-dwmdump.txt appears (checked every 32
 * frames, so DWM needs no restart): a panel that keeps an old picture while DWM presents. */
static int g_mpDumpLeft, g_mpDumpSeen;
static void MpDump(UINT sid, SWR_RES *r, ULONG hash)
{
    static UINT polls;
    UINT f, i, n = 0;
    char l[900];
    int c = 0;
    if ((polls++ & 31) == 0) {
        BOOL there;
        MpFlags();
        there = g_mpFlags.Dump;
        if (there && !g_mpDumpSeen) { (void)FtOn(); if (g_ft.On == 0) { g_ft.On = 1; g_mpDumpLeft = 7; } }
        g_mpDumpSeen = there;
        if (g_mpDumpLeft == 7) { Log("dwm dump: starts with the next frame"); g_mpDumpLeft = 6; return; }
    }
    if (g_mpDumpLeft <= 0) return;
    f = (UINT)(g_ft.Frame % FT_FRAMES);
    Log("dwm dump: frame %llu source %u alloc 0x%X res %p pres %p hash %08lX dirty %u (%ld,%ld..%ld,%ld) flags 0x%X, %u calls",
        g_ft.Frame, sid, r->KmAlloc, (void *)r->Res, (void *)r->Pres, hash, g_ftDirtyN, g_ftDirty.left, g_ftDirty.top,
        g_ftDirty.right, g_ftDirty.bottom, g_ftPFlags, g_ft.Cnt[f]);
    for (i = 0; i < g_ft.Cnt[f] && n < 60; i++) {
        FT_E *e = &g_ft.E[f][i];
        c += wsprintfA(l + c, " %c[%ld,%ld,%ld,%ld n%u %04X %ux%u<%04X %ux%u]", e->Op > 32 ? e->Op : '?', e->L, e->Tp, e->R, e->B, e->N,
                       (UINT)((ULONG_PTR)e->Res & 0xFFFFF) >> 4, (UINT)e->W, (UINT)e->H,
                       (UINT)((ULONG_PTR)e->Src & 0xFFFFF) >> 4, (UINT)e->SW, (UINT)e->SH);
        if (c > 760) { l[c] = 0; Log("dwm dump: %s", l); c = 0; n++; }
    }
    if (c) Log("dwm dump: %s", l);
    if (--g_mpDumpLeft == 0) { g_ft.On = 0; Log("dwm dump: done"); }
}

/* 1 = this present has a new picture (or it is time to send again), 0 = same as the last one. */
static BOOL MpNeed(SWR_RES *r)
{
    static int off = -1, next;
    struct MP_SRC *s = &g_mp.S[r->VidPn > 1 ? 0 : r->VidPn];
    int i, k = -1;
    UINT b;
    BOOL need;
    if (off < 0) {
        /* 0.53.2: off unless asked for: with 0.53.1 the desktop stopped being drawn twice on
         * hardware (2026-12-19, refused presents come back at once and DWM spins at ~200/s). */
        off = TestFile("C:\\Users\\Public\\swrumd-skipsame.txt") == INVALID_FILE_ATTRIBUTES;
        Log("merged panel: frames without new drawing are %s (swrumd-skipsame.txt)", off ? "sent" : "skipped");
    }
    for (i = 0; i < 8; i++) if (g_mpT[i].Res == (void *)r->Res) { k = i; break; }
    if (k < 0) {
        k = next; next = (next + 1) % 8;
        g_mpT[k].Res = r->Res;
        g_mpT[k].Dirty = 1;
    }
    need = off || g_mpT[k].Dirty || s->Force || s->Last != (void *)r->Res || MpMs(s->LastAt, MpNow()) > 250.0;
    if (!need) { s->Idle++; return FALSE; }
    g_mpT[k].Dirty = 0;
    /* still bound: DWM may go on drawing without binding it again */
    for (b = 0; b < g_rtN; b++) if (g_rtBound[b] && g_rtBound[b]->Res && g_rtBound[b]->Res->Res == r->Res) g_mpT[k].Dirty = 1;
    s->Force = 0;
    s->Last = r->Res;
    s->LastAt = MpNow();
    return TRUE;
}

static void MpSend(UINT sid, MP_ESC *e)
{
    struct MP_SRC *s = &g_mp.S[sid];
    LONGLONG t0 = MpNow();
    NTSTATUS st = MpFrameEscape(e, sizeof(*e));
    double ms = MpMs(t0, MpNow());
    if (ms > 150.0) {   /* 0.57.2 */
        static volatile LONG q;
        if (LogQuota(&q, 100))
            Log("merged panel: source %u SLOW escape %.0f ms; in the driver %lu us, longest phase %lu = %lu us", sid, ms,
                (unsigned long)(e->Pixels & 0xFFFFFFFFu), (unsigned long)(e->Pixels >> 60), (unsigned long)((e->Pixels >> 32) & 0x0FFFFFFFu));
    }
    if (st != 0 || e->Result != 0) s->Force = 1;
    if (st != 0) {
        if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("merged panel: escape 0x%08lX", (unsigned long)st);
        return;
    }
    if (e->Result != 0) {
        LONG k = InterlockedIncrement(&s->Skipped);
        if (k <= 5 || k % 300 == 0) Log("merged panel: source %u frame not shown, result %lu (#%ld)", sid, e->Result, k);
        return;
    }
    s->SendSum += ms;
    if (ms > s->SendMax) s->SendMax = ms;
    InterlockedIncrement(&s->Frames);
}

static DWORD WINAPI MpThread(LPVOID p)
{
    UINT sid = (UINT)(ULONG_PTR)p;
    struct MP_SRC *s = &g_mp.S[sid];
    for (;;) {
        WaitForSingleObject(s->Work, INFINITE);
        if (s->Slot[s->Read].Fence) {              /* 0.57.0 */
            LONGLONG t0 = MpNow();
            BOOL ok = FALSE;
            double ms;
            if (SUCCEEDED(ID3D11Fence_SetEventOnCompletion(g_ap.Fence, s->Slot[s->Read].Fence, s->FenceEv)))
                ok = WaitForSingleObject(s->FenceEv, 2000) == WAIT_OBJECT_0;
            ms = MpMs(t0, MpNow());
            s->GpuSum += ms;
            if (ms > s->GpuMax) s->GpuMax = ms;
            s->Slot[s->Read].Fence = 0;
            ApFrameDone();
            if (!ok) {
                s->Force = 1;
                if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("async panel: source %u fence not reached in 2 s", sid);
            } else MpSend(sid, &s->Slot[s->Read].E);
        } else
        MpSend(sid, &s->Slot[s->Read].E);
        s->Read = (s->Read + 1) % MP_RING;
        ReleaseSemaphore(s->Free, 1, NULL);
    }
    return 0;
}

/* Picture signature: every 16th row. */
static ULONG MpHash(const UCHAR *p, UINT pitch, UINT w, UINT h)
{
    ULONGLONG x = 1469598103934665603ull;
    UINT y, i;
    for (y = 0; y < h; y += 16) {
        const ULONGLONG *q = (const ULONGLONG *)(p + (SIZE_T)y * pitch);
        for (i = 0; i < w / 2; i++) x = (x ^ q[i]) * 1099511628211ull;
    }
    return (ULONG)(x ^ (x >> 32));
}

/* Waits until the sender has nothing left (all slots free again), then drops the ring. */
static BOOL MpRingDrop(struct MP_SRC *s)
{
    UINT i;
    for (i = 0; i < MP_RING; i++)
        if (WaitForSingleObject(s->Free, 3000) != WAIT_OBJECT_0) { while (i--) ReleaseSemaphore(s->Free, 1, NULL); return FALSE; }
    for (i = 0; i < MP_RING; i++) {
        if (s->Slot[i].Tex) ID3D11Texture2D_Release(s->Slot[i].Tex);
        s->Slot[i].Tex = NULL;
        s->Slot[i].Mapped = FALSE;
    }
    ReleaseSemaphore(s->Free, MP_RING, NULL);
    s->W = 0;
    return TRUE;
}

/* Copies the frame DWM just composed for source r->VidPn and queues it for its screens. The GPU
 * work of the frame is done when this returns (Map waits for it). */
static void MergedPanelSend(SWR_DEV *d, ID3D11Resource *src, SWR_RES *r)
{
    ID3D11Texture2D *t = NULL;
    ID3D11Resource *stg;
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    LONGLONG t0, t1;
    HRESULT hr;
    UINT sid = r->VidPn > 1 ? 0 : r->VidPn, k;
    struct MP_SRC *s = &g_mp.S[sid];
    double ms, wait;
    ULONG h;
    BOOL async;
    if (!src || !d || !d->Dev || !d->Ctx) return;
    t0 = MpNow();
    if (FAILED(ID3D11Resource_QueryInterface(src, &IID_ID3D11Texture2D, (void **)&t)) || !t) return;
    ID3D11Texture2D_GetDesc(t, &td);
    ID3D11Texture2D_Release(t);
    if (!s->Thread) {
        if (!s->Work) s->Work = CreateSemaphoreA(NULL, 0, MP_RING, NULL);
        if (!s->Free) s->Free = CreateSemaphoreA(NULL, MP_RING, MP_RING, NULL);
        if (!s->FenceEv) s->FenceEv = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (s->Work && s->Free && s->FenceEv) s->Thread = CreateThread(NULL, 0, MpThread, (LPVOID)(ULONG_PTR)sid, 0, NULL);
        Log("merged panel: source %u sender thread %s", sid, s->Thread ? "started" : "FAILED");
        if (!s->Thread) { g_mp.Errors++; s->Force = 1; return; }
        SetThreadPriority(s->Thread, THREAD_PRIORITY_HIGHEST);
    }
    if (!s->W || s->Dev != d->Dev || s->W != td.Width || s->H != td.Height || s->Fmt != (UINT)td.Format) {
        D3D11_TEXTURE2D_DESC sd;
        if (!MpRingDrop(s)) { s->Force = 1; if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("merged panel: source %u sender stuck", sid); return; }
        memset(&sd, 0, sizeof(sd));
        sd.Width = td.Width;
        sd.Height = td.Height;
        sd.MipLevels = 1;
        sd.ArraySize = 1;
        sd.Format = td.Format;
        sd.SampleDesc.Count = 1;
        sd.Usage = D3D11_USAGE_STAGING;
        sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        for (k = 0, hr = S_OK; k < MP_RING && SUCCEEDED(hr); k++) hr = ID3D11Device_CreateTexture2D(d->Dev, &sd, NULL, &s->Slot[k].Tex);
        Log("merged panel: source %u staging %ux%u format %u x%u -> 0x%08lX", sid, td.Width, td.Height, (UINT)td.Format, MP_RING, (unsigned long)hr);
        if (FAILED(hr)) { s->Slot[k - 1].Tex = NULL; (void)MpRingDrop(s); s->Force = 1; return; }
        s->Dev = d->Dev;
        s->W = td.Width; s->H = td.Height; s->Fmt = (UINT)td.Format;
    }
    t1 = MpNow();
    if (WaitForSingleObject(s->Free, 1000) != WAIT_OBJECT_0) {
        s->Force = 1;
        if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("merged panel: source %u no free slot for 1 s", sid);
        return;
    }
    wait = MpMs(t1, MpNow());
    k = s->Next;
    stg = (ID3D11Resource *)s->Slot[k].Tex;
    async = ApOn(d);
    s->Slot[k].Fence = 0;
    if (async) {
        if (!s->Slot[k].Mapped) {
            hr = ID3D11DeviceContext_Map(d->Ctx, stg, 0, D3D11_MAP_READ, 0, &m);
            if (FAILED(hr)) {
                ReleaseSemaphore(s->Free, 1, NULL);
                s->Force = 1;
                if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("async panel: Map 0x%08lX", (unsigned long)hr);
                return;
            }
            s->Slot[k].Mapped = TRUE;
            s->Slot[k].Ptr = m.pData;
            s->Slot[k].Pitch = m.RowPitch;
        }
        m.pData = s->Slot[k].Ptr;
        m.RowPitch = s->Slot[k].Pitch;
    } else if (s->Slot[k].Mapped) { ID3D11DeviceContext_Unmap(d->Ctx, stg, 0); s->Slot[k].Mapped = FALSE; }
    if (td.SampleDesc.Count > 1 || td.MipLevels > 1 || td.ArraySize > 1)
        ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, stg, 0, 0, 0, 0, src, 0, NULL);
    else
        ID3D11DeviceContext_CopyResource(d->Ctx, stg, src);
    if (async) {
        hr = ID3D11DeviceContext4_Signal(g_ap.Ctx4, g_ap.Fence, g_ap.Val + 1);
        if (SUCCEEDED(hr)) {
            s->Slot[k].Fence = ++g_ap.Val;
            InterlockedIncrement(&g_ap.Pending);   /* first, see ApFrameDone */
            ResetEvent(g_ap.Idle);
            ID3D11DeviceContext_Flush(d->Ctx);
        }
    } else
    hr = ID3D11DeviceContext_Map(d->Ctx, stg, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr)) {
        ReleaseSemaphore(s->Free, 1, NULL);
        s->Force = 1;
        if (InterlockedIncrement(&g_mp.Errors) <= 5) Log("merged panel: Map 0x%08lX", (unsigned long)hr);
        return;
    }
    s->Slot[k].Mapped = TRUE;
    s->Slot[k].Ptr = m.pData;
    s->Slot[k].Pitch = m.RowPitch;
    h = async ? s->Hash + 1 : MpHash((const UCHAR *)m.pData, m.RowPitch, td.Width, td.Height);
    if (h == s->Hash) s->Same++;
    s->Hash = h;
    MpDump(sid, r, h);
    {
        MP_ESC *e = &s->Slot[k].E;
        memset(e, 0, sizeof(*e));
        /* 0.52.0: switchdisplay 1.13.17 sends the frame to the screens this source drives */
        e->Magic = g_mp.Version >= 0x00010D11u ? MP_SWDT : MP_SWDF;
        if (e->Magic == MP_SWDT) e->Version = sid;
        e->Width = td.Width;
        e->Height = td.Height;
        e->Pitch = m.RowPitch;
        e->Bottom = td.Height;
        e->Pixels = (ULONG64)(ULONG_PTR)m.pData;
    }
    s->Next = (k + 1) % MP_RING;
    ReleaseSemaphore(s->Work, 1, NULL);
    ms = MpMs(t0, MpNow());
    s->MsSum += ms; if (ms > s->MsMax) s->MsMax = ms;
    s->WaitSum += wait; if (wait > s->WaitMax) s->WaitMax = wait;
    {
        static LONG n[2];
        static LONGLONG tl[2];
        LONG c = ++n[sid];
        if (c <= 3 || c % 300 == 0) {
            LONGLONG now = MpNow();
            LONG per = c <= 3 ? 1 : 300;
            Log("merged panel: source %u frame #%ld %ux%u pitch %u: %.1f frames/s, %ld same, %ld presents without drawing; DWM thread %.2f ms (max %.2f), of it slot wait %.2f (max %.2f); escape %.2f ms (max %.2f); shown %ld, skipped %ld, errors %ld; async %d GPU wait %.2f ms (max %.2f), flush gate %.2f ms x%ld",
                sid, c, td.Width, td.Height, m.RowPitch, tl[sid] ? per * 1000.0 / MpMs(tl[sid], now) : 0.0, s->Same, s->Idle,
                s->MsSum / per, s->MsMax, s->WaitSum / per, s->WaitMax, s->SendSum / per, s->SendMax, s->Frames, s->Skipped, g_mp.Errors, async, s->GpuSum / per, s->GpuMax, g_ap.GateN ? g_ap.GateSum / g_ap.GateN : 0.0, g_ap.GateN);
            s->GpuSum = s->GpuMax = 0;
            g_ap.GateSum = 0;
            g_ap.GateN = 0;
            tl[sid] = now;
            s->Same = 0;
            s->Idle = 0;
            s->MsSum = s->MsMax = s->WaitSum = s->WaitMax = s->SendSum = s->SendMax = 0;
        }
    }
}
