/* presentbridge.inc - W7a (swrumd 0.13.0), W7b CPU present (0.14.0), W7d ring + timing (0.16.0), W7e vulkan readback (0.17.0): what the runtime asks of the DXGI
 * functions when a program presents a swap chain on the render-only adapter.
 * Present, Present1, Blt, Blt1 and RotateResourceIdentities log their
 * arguments (source / destination resources, flags, interval) and return
 * S_OK; nothing is shown yet. The resources are SWR_RES (DXGI_DDI_HRESOURCE
 * is the driver's resource handle). Included by dxvkbridge.inc. */

static LONG g_presentLogs;

static const char *ResDesc(DXGI_DDI_HRESOURCE h, char *buf, size_t n)
{
    SWR_RES *r = (SWR_RES *)h;
    if (!r) { snprintf(buf, n, "none"); return buf; }
    if (!r->Res) { snprintf(buf, n, "%p (no DXVK resource)", (void *)r); return buf; }
    if (r->Dim == D3D10DDIRESOURCE_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC td;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
        snprintf(buf, n, "%p tex2d %ux%u fmt %u bind 0x%X misc 0x%X kernel alloc 0x%X", (void *)r, td.Width, td.Height,
                 (UINT)td.Format, td.BindFlags, td.MiscFlags, r->KmAlloc);
    } else {
        snprintf(buf, n, "%p dim %u", (void *)r, r->Dim);
    }
    return buf;
}

/* ---- W7b: CPU present ------------------------------------------------------
 * A stopgap until real kernel allocations and cross-adapter present (W7/W8):
 * for a blt-model present without a destination, the back buffer is copied to
 * a staging texture, mapped, and drawn into the program's window with GDI.
 * The DDI does not name the window: it is the process's visible top-level
 * window with the largest client area. */

typedef struct WND_PICK { HWND Best; LONG Area; } WND_PICK;

static BOOL CALLBACK PickWnd(HWND h, LPARAM lp)
{
    WND_PICK *p = (WND_PICK *)lp;
    DWORD pid = 0;
    RECT rc;
    char cls[64];
    GetWindowThreadProcessId(h, &pid);
    /* 0.14.1: a console program's console window reports the program's process
     * id too (0.14.0 drew into the console of d3dh6w): skip console windows. */
    if (GetClassNameA(h, cls, sizeof(cls)) && (!lstrcmpiA(cls, "ConsoleWindowClass") || !lstrcmpiA(cls, "PseudoConsoleWindow")))
        return TRUE;
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && GetClientRect(h, &rc)) {
        LONG area = (rc.right - rc.left) * (rc.bottom - rc.top);
        if (area > p->Area) { p->Area = area; p->Best = h; }
    }
    return TRUE;
}

static LONG g_cpuPresents;

/* W7d: two staging textures. Each present copies the back buffer into one and
 * flushes, then reads the other (copied by the previous present, normally done
 * on the GPU by now): the CPU does not wait for the GPU, one frame of latency.
 * The first present after (re)creating the ring reads its own copy. Times are
 * summed per stage and logged as averages every 100 presents. */
static double QpcMs(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER f)
{
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)f.QuadPart;
}

static HRESULT CpuPresent(SWR_DEV *d, SWR_RES *r, UINT sub)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    BITMAPINFO bi;
    RECT rc;
    HDC dc;
    HRESULT hr;
    LARGE_INTEGER f, t0, t1, t2, t3, t4;
    UINT y, x, cur = 0, rd = 0, i, pitch = 0;
    const BYTE *pix = NULL;
    BOOL same = FALSE, prev = FALSE, vk = FALSE;
    LONG n = InterlockedIncrement(&g_cpuPresents);
    if (!r || !r->Res || r->Dim != D3D10DDIRESOURCE_TEXTURE2D) return S_OK;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    if (!d->PresWnd || !IsWindow(d->PresWnd)) {
        WND_PICK p = { NULL, 0 };
        EnumWindows(PickWnd, (LPARAM)&p);
        d->PresWnd = p.Best;
        { char cls[64] = ""; if (p.Best) GetClassNameA(p.Best, cls, sizeof(cls)); Log("dxgi: CPU present window %p class %s (client area %ld)", (void *)p.Best, cls, p.Area); }
    }
    if (!d->PresWnd) return S_OK;
    /* W7e: Vulkan copy into cached memory first */
    vk = VkrbRead(d, r, sub, &pix, &pitch, &prev);
    if (vk) {
        /* the staging ring below no longer matches: drop it */
        for (i = 0; i < 2; i++) { if (d->PresStage[i]) ID3D11Texture2D_Release(d->PresStage[i]); d->PresStage[i] = NULL; }
        d->PresW = td.Width; d->PresH = td.Height; d->PresFmt = (UINT)td.Format;
        QueryPerformanceCounter(&t1);
        t2 = t1;
    } else {
    if (!d->PresStage[0] || !d->PresStage[1] || d->PresW != td.Width || d->PresH != td.Height || d->PresFmt != (UINT)td.Format) {
        for (i = 0; i < 2; i++) { if (d->PresStage[i]) ID3D11Texture2D_Release(d->PresStage[i]); d->PresStage[i] = NULL; }
        d->PresCopies = 0;
        td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        hr = S_OK;
        for (i = 0; i < 2 && SUCCEEDED(hr); i++) hr = ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, &d->PresStage[i]);
        Log("dxgi: CPU present staging 2x %ux%u fmt %u -> 0x%08lX", td.Width, td.Height, (UINT)td.Format, (unsigned long)hr);
        if (FAILED(hr)) return S_OK;
        d->PresW = td.Width; d->PresH = td.Height; d->PresFmt = (UINT)td.Format;
    }
    cur = d->PresCopies & 1;
    rd = d->PresCopies ? cur ^ 1 : cur;
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)d->PresStage[cur], 0, 0, 0, 0, r->Res, sub, NULL);
    ID3D11DeviceContext_Flush(d->Ctx);
    d->PresCopies++;
    QueryPerformanceCounter(&t1);
    hr = ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)d->PresStage[rd], 0, D3D11_MAP_READ, 0, &m);
    QueryPerformanceCounter(&t2);
    if (FAILED(hr) || !m.pData) { Log("dxgi: CPU present Map -> 0x%08lX", (unsigned long)hr); return S_OK; }
    pix = (const BYTE *)m.pData;
    pitch = m.RowPitch;
    prev = rd != cur;
    }
    if (d->PresBitsSize < d->PresW * d->PresH * 4) {
        free(d->PresBits);
        d->PresBitsSize = d->PresW * d->PresH * 4;
        d->PresBits = malloc(d->PresBitsSize);
    }
    if (d->PresBits) {
        BOOL swap = d->PresFmt == DXGI_FORMAT_R8G8B8A8_UNORM || d->PresFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        for (y = 0; y < d->PresH; y++) {
            const UINT *src = (const UINT *)(pix + (SIZE_T)y * pitch);
            UINT *dst = (UINT *)d->PresBits + (SIZE_T)y * d->PresW;
            if (!swap) memcpy(dst, src, d->PresW * 4);
            else for (x = 0; x < d->PresW; x++) { UINT v = src[x]; dst[x] = (v & 0xFF00FF00u) | ((v >> 16) & 0xFF) | ((v & 0xFF) << 16); }
        }
    }
    if (!vk) ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)d->PresStage[rd], 0);
    QueryPerformanceCounter(&t3);
    if (!d->PresBits) return S_OK;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)d->PresW;
    bi.bmiHeader.biHeight = -(LONG)d->PresH;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    GetClientRect(d->PresWnd, &rc);
    same = (UINT)(rc.right - rc.left) == d->PresW && (UINT)(rc.bottom - rc.top) == d->PresH;
    dc = GetDC(d->PresWnd);
    if (dc) {
        if (same) {
            SetDIBitsToDevice(dc, 0, 0, d->PresW, d->PresH, 0, 0, 0, d->PresH, d->PresBits, &bi, DIB_RGB_COLORS);
        } else {
            SetStretchBltMode(dc, COLORONCOLOR);
            StretchDIBits(dc, 0, 0, rc.right - rc.left, rc.bottom - rc.top, 0, 0, (int)d->PresW, (int)d->PresH, d->PresBits, &bi,
                          DIB_RGB_COLORS, SRCCOPY);
        }
        ReleaseDC(d->PresWnd, dc);
    }
    QueryPerformanceCounter(&t4);
    d->PresT[0] += QpcMs(t0, t1, f);
    d->PresT[1] += QpcMs(t1, t2, f);
    d->PresT[2] += QpcMs(t2, t3, f);
    d->PresT[3] += QpcMs(t3, t4, f);
    d->PresT[4] += QpcMs(t0, t4, f);
    d->PresTN++;
    if (n <= 5)
        Log("dxgi: CPU present #%ld %ux%u fmt %u -> window %ldx%ld (%s, %s, read %s) in %.2f ms: copy %.2f, map wait %.2f, swizzle %.2f, gdi %.2f",
            n, d->PresW, d->PresH, d->PresFmt, rc.right - rc.left, rc.bottom - rc.top, vk ? "vulkan readback" : "staging",
            same ? "SetDIBitsToDevice" : "StretchDIBits", prev ? "previous frame" : "this frame", QpcMs(t0, t4, f), QpcMs(t0, t1, f), QpcMs(t1, t2, f), QpcMs(t2, t3, f),
            QpcMs(t3, t4, f));
    if (n % 100 == 0 && d->PresTN) {
        Log("dxgi: CPU present #%ld (%s) average of %u: total %.2f ms = copy %.2f + map wait %.2f + swizzle %.2f + gdi %.2f", n, vk ? "vulkan readback" : "staging", d->PresTN,
            d->PresT[4] / d->PresTN, d->PresT[0] / d->PresTN, d->PresT[1] / d->PresTN, d->PresT[2] / d->PresTN, d->PresT[3] / d->PresTN);
        memset(d->PresT, 0, sizeof(d->PresT));
        d->PresTN = 0;
    }
    return S_OK;
}

/* ---- 0.21.0 (W8b1): kernel present ---------------------------------------
 * dwm.exe presents its composed frame for the indirect display (SwitchIdd)
 * with no destination and no window of its own: the frame has to go to the
 * kernel (DXGI pfnPresentCb), which hands it to IddCx. The back buffer is
 * rendered by DXVK on switchgpu, so the GPU is waited for first (event query),
 * then the present is made on a switchrender context (created once with
 * CreateContextCb). */
static LONG g_kmPresents;

static BOOL KmPresentWanted(SWR_RES *r)
{
    return r && r->KmAlloc && lstrcmpiA(g_exe, "dwm.exe") == 0;
}

static void WaitDxvkIdle(SWR_DEV *d, LONG n)
{
    HRESULT hr;
    BOOL done = FALSE;
    DWORD t0 = GetTickCount(), spins = 0;
    if (!d->PresQuery) {
        D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
        hr = ID3D11Device_CreateQuery(d->Dev, &qd, &d->PresQuery);
        if (FAILED(hr)) { Log("dxgi: kernel present: CreateQuery -> 0x%08lX", (unsigned long)hr); d->PresQuery = NULL; }
    }
    if (!d->PresQuery) { ID3D11DeviceContext_Flush(d->Ctx); return; }
    ID3D11DeviceContext_End(d->Ctx, (ID3D11Asynchronous *)d->PresQuery);
    ID3D11DeviceContext_Flush(d->Ctx);
    for (;;) {
        hr = ID3D11DeviceContext_GetData(d->Ctx, (ID3D11Asynchronous *)d->PresQuery, &done, sizeof(done), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        if (hr == S_OK && done) break;
        if (FAILED(hr) || GetTickCount() - t0 > 2000) {
            Log("dxgi: kernel present #%ld: GPU wait gave up after %lu ms (0x%08lX)", n, GetTickCount() - t0, (unsigned long)hr);
            return;
        }
        if (++spins > 50) Sleep(1); else YieldProcessor();
    }
    if (n <= 5) Log("dxgi: kernel present #%ld: GPU idle after %lu ms", n, GetTickCount() - t0);
}

/* One switchrender context per device, made once. 0.21.2: also made at
 * CreateDevice for the IDD host: IddCx's ReleaseAndAcquireBuffer failed with
 * E_FAIL because dxgkrnl "failed to get context count" for the device given
 * to IddCxSwapChainSetDevice (it had none). */
static void KmContextEnsure(SWR_DEV *d, const char *why)
{
    D3DDDICB_CREATECONTEXT cc;
    HRESULT hr;
    if (d->KmCtx || d->KmCtxFailed) return;
    memset(&cc, 0, sizeof(cc));
    cc.NodeOrdinal = 0;
    cc.EngineAffinity = 0;
    hr = (d->Kt && d->Kt->pfnCreateContextCb) ? d->Kt->pfnCreateContextCb(d->RtDevice, &cc) : E_NOTIMPL;
    Log("bridge: CreateContextCb (%s) -> 0x%08lX context %p (dma %u bytes, %u allocs, %u patches)", why,
        (unsigned long)hr, cc.hContext, cc.CommandBufferSize, cc.AllocationListSize, cc.PatchLocationListSize);
    if (SUCCEEDED(hr) && cc.hContext) d->KmCtx = cc.hContext;
    else d->KmCtxFailed = TRUE;
}

/* 0.22.0 (W8b2): where a DWM present spends its time, averaged over 300 presents. */
static struct { LONGLONG Freq, Last, Wait, WaitMax, Cb, CbMax, Gap, GapMax; UINT N; } g_kmT;
/* 0.22.1 (W8b3 speed): CPU time per frame of the presenting thread and of all of dwm.exe
 * (GetThreadTimes / GetProcessTimes, 100 ns), to see whether DWM's ~25 ms frame is work
 * or waiting. */
static struct { ULONGLONG LastThr, LastProc, Thr, Proc; DWORD Tid; UINT TidChanges, Have; } g_kmC;

static ULONGLONG KmFt(FILETIME a, FILETIME b)
{
    return (((ULONGLONG)a.dwHighDateTime << 32) | a.dwLowDateTime) + (((ULONGLONG)b.dwHighDateTime << 32) | b.dwLowDateTime);
}

static void KmCpuSample(void)
{
    FILETIME c, e, k, u;
    ULONGLONG thr = 0, proc = 0;
    DWORD tid = GetCurrentThreadId();
    if (GetThreadTimes(GetCurrentThread(), &c, &e, &k, &u)) thr = KmFt(k, u);
    if (GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) proc = KmFt(k, u);
    if (g_kmC.Have && tid == g_kmC.Tid) g_kmC.Thr += thr - g_kmC.LastThr;
    else if (g_kmC.Have) g_kmC.TidChanges++;
    if (g_kmC.Have) g_kmC.Proc += proc - g_kmC.LastProc;
    g_kmC.LastThr = thr; g_kmC.LastProc = proc; g_kmC.Tid = tid; g_kmC.Have = 1;
}

static double KmMs(LONGLONG t) { return g_kmT.Freq ? t * 1000.0 / g_kmT.Freq : 0.0; }

static void KmTimes(LONG n, LONGLONG tStart, LONGLONG tWaited, LONGLONG tDone)
{
    LONGLONG w = tWaited - tStart, c = tDone - tWaited;
    if (!g_kmT.Freq) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); g_kmT.Freq = f.QuadPart; }
    if (g_kmT.Last) {
        LONGLONG g = tStart - g_kmT.Last;
        g_kmT.Gap += g; if (g > g_kmT.GapMax) g_kmT.GapMax = g;
    }
    g_kmT.Last = tStart;
    KmCpuSample();
    g_kmT.Wait += w; if (w > g_kmT.WaitMax) g_kmT.WaitMax = w;
    g_kmT.Cb += c; if (c > g_kmT.CbMax) g_kmT.CbMax = c;
    if (++g_kmT.N < 300) return;
    {
        double gap = KmMs(g_kmT.Gap) / (g_kmT.N - 1);
        Log("dxgi: kernel present #%ld timing of the last %u: GPU wait %.2f ms (max %.2f), PresentCb %.2f ms (max %.2f), "
            "between presents %.2f ms (max %.2f) = %.1f presents/s; CPU per frame: present thread %.2f ms, all dwm %.2f ms"
            " (thread changes %u)",
            n, g_kmT.N, KmMs(g_kmT.Wait) / g_kmT.N, KmMs(g_kmT.WaitMax), KmMs(g_kmT.Cb) / g_kmT.N, KmMs(g_kmT.CbMax),
            gap, KmMs(g_kmT.GapMax), gap > 0 ? 1000.0 / gap : 0.0,
            g_kmC.Thr / 10000.0 / (g_kmT.N - 1), g_kmC.Proc / 10000.0 / (g_kmT.N - 1), g_kmC.TidChanges);
    }
    g_kmT.Wait = g_kmT.WaitMax = g_kmT.Cb = g_kmT.CbMax = g_kmT.Gap = g_kmT.GapMax = 0;
    g_kmT.N = 0;
    g_kmT.Last = 0;
    g_kmC.Thr = g_kmC.Proc = 0; g_kmC.TidChanges = 0; g_kmC.Have = 0;   /* the next gap starts a new window */
}

static LONGLONG KmNow(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

/* ---- 0.23.0 (W8b3 speed): present thread -----------------------------------
 * 0.22.x waited on DWM's thread until the GPU finished the frame (4 ms of
 * every ~16 ms of work), then called pfnPresentCb. Now DWM's thread signals a
 * D3D11 fence and returns; this thread waits for the fence and makes the
 * kernel present, so the GPU draws frame N while DWM builds frame N+1. At most
 * one frame waits here (DWM's next present waits for the previous one).
 * Off (old path) if the fence cannot be made, or with SWRUMD_SYNC_PRESENT=1. */
#include <d3d11_4.h>

typedef struct SWR_KMA {
    ID3D11Fence *Fence;
    ID3D11DeviceContext4 *Ctx4;
    UINT64 Val;
    HANDLE Thread, Work, Done, FenceEv;
    volatile LONG Stop, Busy;
    D3DKMT_HANDLE Alloc;
    void *DxgiCtx;
    LONG N;
    UINT64 PendVal;
    LONGLONG Sum[3], Max[3];   /* fence wait, PresentCb, queue (signal -> present) */
    UINT Cnt;
    SWR_DEV *D;
} SWR_KMA;

static void KmaTimes(SWR_KMA *k, LONGLONG fw, LONGLONG cb, LONGLONG q)
{
    LONGLONG v[3] = { fw, cb, q };
    int i;
    for (i = 0; i < 3; i++) { k->Sum[i] += v[i]; if (v[i] > k->Max[i]) k->Max[i] = v[i]; }
    if (++k->Cnt < 300) return;
    Log("dxgi: present thread, last %u frames: fence wait %.2f ms (max %.2f), PresentCb %.2f ms (max %.2f), "
        "frame done -> on screen %.2f ms (max %.2f)", k->Cnt, KmMs(k->Sum[0]) / k->Cnt, KmMs(k->Max[0]),
        KmMs(k->Sum[1]) / k->Cnt, KmMs(k->Max[1]), KmMs(k->Sum[2]) / k->Cnt, KmMs(k->Max[2]));
    memset(k->Sum, 0, sizeof(k->Sum)); memset(k->Max, 0, sizeof(k->Max)); k->Cnt = 0;
}

static DWORD WINAPI KmaThread(LPVOID p)
{
    SWR_KMA *k = (SWR_KMA *)p;
    for (;;) {
        WaitForSingleObject(k->Work, INFINITE);
        if (k->Stop) break;
        {
            SWR_DEV *d = k->D;
            DXGIDDICB_PRESENT pr;
            HRESULT hr;
            LONGLONG t0 = KmNow(), t1, t2;
            if (SUCCEEDED(ID3D11Fence_SetEventOnCompletion(k->Fence, k->PendVal, k->FenceEv)))
                if (WaitForSingleObject(k->FenceEv, 2000) != WAIT_OBJECT_0)
                    Log("dxgi: present thread #%ld: fence %llu not reached in 2 s", k->N, (unsigned long long)k->PendVal);
            t1 = KmNow();
            memset(&pr, 0, sizeof(pr));
            pr.hSrcAllocation = k->Alloc;
            pr.pDXGIContext = k->DxgiCtx;
            pr.hContext = d->KmCtx;
            hr = d->DxgiCb->pfnPresentCb(d->RtDevice, &pr);
            t2 = KmNow();
            if (FAILED(hr) || k->N <= 5 || k->N % 300 == 0)
                Log("dxgi: present thread #%ld alloc 0x%X -> 0x%08lX", k->N, k->Alloc, (unsigned long)hr);
            KmaTimes(k, t1 - t0, t2 - t1, t2 - t0);
        }
        InterlockedExchange(&k->Busy, 0);
        SetEvent(k->Done);
    }
    return 0;
}

static SWR_KMA *KmaGet(SWR_DEV *d)
{
    SWR_KMA *k;
    ID3D11Device5 *d5 = NULL;
    static volatile LONG failed;
    char env[8];
    if (d->Kma) return d->Kma;
    if (failed) return NULL;
    /* 0.23.1: OFF unless SWRUMD_ASYNC_PRESENT=1. Hardware (async-0277): pfnPresentCb made after
     * DWM's Present returned failed with E_INVALIDARG and dwm.exe restarted 3 times; the DXGI
     * context is only valid inside the Present call. */
    if (!(GetEnvironmentVariableA("SWRUMD_ASYNC_PRESENT", env, sizeof(env)) && env[0] == '1')) { failed = 1; return NULL; }
    k = (SWR_KMA *)calloc(1, sizeof(*k));
    if (!k) return NULL;
    k->D = d;
    if (FAILED(ID3D11Device_QueryInterface(d->Dev, &IID_ID3D11Device5, (void **)&d5)) ||
        FAILED(ID3D11Device5_CreateFence(d5, 0, D3D11_FENCE_FLAG_NONE, &IID_ID3D11Fence, (void **)&k->Fence)) ||
        FAILED(ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext4, (void **)&k->Ctx4))) {
        Log("dxgi: present thread: no D3D11 fence (device5 %p fence %p ctx4 %p); waiting on DWM's thread as before",
            d5, k->Fence, k->Ctx4);
        if (d5) ID3D11Device5_Release(d5);
        if (k->Fence) ID3D11Fence_Release(k->Fence);
        if (k->Ctx4) ID3D11DeviceContext4_Release(k->Ctx4);
        free(k);
        failed = 1;
        return NULL;
    }
    ID3D11Device5_Release(d5);
    k->Work = CreateEventW(NULL, FALSE, FALSE, NULL);
    k->Done = CreateEventW(NULL, FALSE, TRUE, NULL);
    k->FenceEv = CreateEventW(NULL, FALSE, FALSE, NULL);
    k->Thread = CreateThread(NULL, 0, KmaThread, k, 0, NULL);
    if (k->Thread) SetThreadPriority(k->Thread, THREAD_PRIORITY_HIGHEST);
    Log("dxgi: present thread %s (fence %p)", k->Thread ? "started" : "FAILED", k->Fence);
    d->Kma = k;
    return k;
}

static void KmaDestroy(SWR_DEV *d)
{
    SWR_KMA *k = d->Kma;
    if (!k) return;
    d->Kma = NULL;
    if (k->Thread) {
        WaitForSingleObject(k->Done, 3000);
        k->Stop = 1;
        SetEvent(k->Work);
        WaitForSingleObject(k->Thread, 3000);
        CloseHandle(k->Thread);
    }
    if (k->Work) CloseHandle(k->Work);
    if (k->Done) CloseHandle(k->Done);
    if (k->FenceEv) CloseHandle(k->FenceEv);
    if (k->Fence) ID3D11Fence_Release(k->Fence);
    if (k->Ctx4) ID3D11DeviceContext4_Release(k->Ctx4);
    free(k);
}

/* ---- 0.24.0 (W8b3 speed): sampling profiler of DWM's present thread -------
 * From 20 s after the first kernel present, for 60 s, a thread stops DWM's present
 * thread about every 1 ms, reads its PC and lets it go (nothing else is done while it
 * is stopped: no locks). Then the PCs are grouped by module and by 16-byte address
 * and written to C:\Users\Public\swgpu-prof-dwm.txt (the kit's SendLogs copies it).
 * Samples in ntdll/win32u are mostly waits or kernel calls. */
#define PROF_MAX 400000
#define PROF_THREADS 8
/* 0.26.0 (W8b3 apps): also explorer.exe / mspaint.exe. Every thread that calls Flush, Map or
 * Present into the UMD is registered (up to 8) and all of them are sampled. dwm.exe: from 20 s
 * after the first present for 60 s. Apps: while C:\Users\Public\swgpu-prof-go.txt exists
 * (the kit makes it for the hands-on time), at most 240 s. */
static volatile LONG g_profTid[PROF_THREADS];
static UCHAR *g_profTh;
static int g_profApp = -1;   /* -1 unknown, 0 no, 1 dwm, 2 app */
static ULONG64 *g_profPc, *g_profLr;

/* 0.24.1: nearest exported name at or below Rva (in-process PE export table) */
static const char *ProfExp(HMODULE m, ULONG rva, ULONG *off)
{
    PUCHAR b = (PUCHAR)m;
    PIMAGE_NT_HEADERS nt;
    PIMAGE_EXPORT_DIRECTORY ed;
    ULONG *fn, *nm, best = 0, i;
    USHORT *ord;
    const char *name = NULL;
    if (!m || ((PIMAGE_DOS_HEADER)b)->e_magic != IMAGE_DOS_SIGNATURE) return NULL;
    nt = (PIMAGE_NT_HEADERS)(b + ((PIMAGE_DOS_HEADER)b)->e_lfanew);
    if (!nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress) return NULL;
    ed = (PIMAGE_EXPORT_DIRECTORY)(b + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress);
    fn = (ULONG *)(b + ed->AddressOfFunctions);
    nm = (ULONG *)(b + ed->AddressOfNames);
    ord = (USHORT *)(b + ed->AddressOfNameOrdinals);
    for (i = 0; i < ed->NumberOfNames; i++) {
        ULONG f = fn[ord[i]];
        if (f <= rva && f >= best) { best = f; name = (const char *)(b + nm[i]); }
    }
    if (off) *off = rva - best;
    return name;
}

static void ProfName(ULONG64 pc, char *out, size_t cap)
{
    HMODULE m = NULL;
    char path[MAX_PATH] = "?", *base;
    ULONG off = 0;
    const char *e;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)pc, &m);
    if (m) GetModuleFileNameA(m, path, sizeof(path));
    base = strrchr(path, '\\'); base = base ? base + 1 : path;
    e = m ? ProfExp(m, (ULONG)(pc - (ULONG64)(ULONG_PTR)m), &off) : NULL;
    if (e) _snprintf(out, cap, "%s!%s+0x%lX", base, e, off);
    else _snprintf(out, cap, "%s+0x%llX", base, m ? pc - (ULONG64)(ULONG_PTR)m : pc);
    out[cap - 1] = 0;
}
static volatile LONG g_profStarted;

typedef struct { ULONG64 Key; UINT Count; } PROF_BIN;

static int ProfCmp(const void *a, const void *b)
{
    const PROF_BIN *x = (const PROF_BIN *)a, *y = (const PROF_BIN *)b;
    return x->Count < y->Count ? 1 : x->Count > y->Count ? -1 : 0;
}

static DWORD WINAPI ProfThread(LPVOID p)
{
    HANDLE th[PROF_THREADS];
    UINT thCount[PROF_THREADS];
    UINT n = 0, i, nb = 0, nm = 0, t;
    BOOL app = g_profApp == 2;
    char exe[MAX_PATH], path[MAX_PATH], *dot;
    DWORD t0;
    HMODULE mods[64];
    UINT modCount[64];
    PROF_BIN *bins;
    HANDLE f;
    char line[512];
    DWORD wr;
    (void)p;
    memset(th, 0, sizeof(th));
    memset(thCount, 0, sizeof(thCount));
    g_profPc = (ULONG64 *)calloc(PROF_MAX, sizeof(ULONG64));
    g_profLr = (ULONG64 *)calloc(PROF_MAX, sizeof(ULONG64));
    g_profTh = (UCHAR *)calloc(PROF_MAX, 1);
    if (!g_profPc || !g_profLr || !g_profTh) return 0;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    if (app) {
        while (GetFileAttributesA("C:\\Users\\Public\\swgpu-prof-go.txt") == INVALID_FILE_ATTRIBUTES) Sleep(250);
    } else {
        Sleep(20000);
    }
    Log("prof: sampling %s threads for %u s", g_exe, app ? 240 : 60);
    t0 = GetTickCount();
    while (GetTickCount() - t0 < (app ? 240000u : 60000u) && n + PROF_THREADS < PROF_MAX) {
        if (app && GetFileAttributesA("C:\\Users\\Public\\swgpu-prof-go.txt") == INVALID_FILE_ATTRIBUTES) break;
        for (t = 0; t < PROF_THREADS; t++) {
            CONTEXT c;
            DWORD tid = (DWORD)g_profTid[t];
            if (!tid) break;
            if (!th[t]) th[t] = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, tid);
            if (!th[t] || th[t] == INVALID_HANDLE_VALUE) continue;
            memset(&c, 0, sizeof(c));
            c.ContextFlags = CONTEXT_CONTROL;
            if (SuspendThread(th[t]) != (DWORD)-1) {
                if (GetThreadContext(th[t], &c)) { g_profLr[n] = c.Lr; g_profTh[n] = (UCHAR)t; g_profPc[n++] = c.Pc; thCount[t]++; }
                ResumeThread(th[t]);
            }
        }
        Sleep(1);
    }
    for (t = 0; t < PROF_THREADS; t++) if (th[t] && th[t] != INVALID_HANDLE_VALUE) CloseHandle(th[t]);
    /* group: modules, then (module index << 40 | rva & ~15) */
    bins = (PROF_BIN *)calloc(n ? n : 1, sizeof(PROF_BIN));
    memset(modCount, 0, sizeof(modCount));
    for (i = 0; i < n && bins; i++) {
        HMODULE m = NULL;
        UINT k, j;
        ULONG64 key;
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(ULONG_PTR)g_profPc[i], &m);
        for (k = 0; k < nm && mods[k] != m; k++) ;
        if (k == nm && nm < 64) mods[nm++] = m;
        if (k >= 64) k = 63;
        modCount[k]++;
        key = ((ULONG64)k << 40) | (m ? ((g_profPc[i] - (ULONG64)(ULONG_PTR)m) & ~15ull) : (g_profPc[i] & 0xFFFFFFFFFFull));
        for (j = 0; j < nb && bins[j].Key != key; j++) ;
        if (j == nb) { bins[nb].Key = key; nb++; }
        bins[j].Count++;
    }
    lstrcpynA(exe, g_exe, sizeof(exe));
    dot = strrchr(exe, '.');
    if (dot) *dot = 0;
    _snprintf(path, sizeof(path), "C:\\Users\\Public\\swgpu-prof-%s.txt", exe);
    path[sizeof(path) - 1] = 0;
    f = CreateFileA(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    Log("prof: %u samples in %lu ms, %u modules, %u addresses", n, GetTickCount() - t0, nm, nb);
    for (t = 0; t < PROF_THREADS && g_profTid[t]; t++) {
        UINT mc[64], k2, j2;
        memset(mc, 0, sizeof(mc));
        for (j2 = 0; j2 < n; j2++) {
            HMODULE m2 = NULL;
            if (g_profTh[j2] != t) continue;
            GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)g_profPc[j2], &m2);
            for (k2 = 0; k2 < nm && mods[k2] != m2; k2++) ;
            if (k2 < 64) mc[k2]++;
        }
        _snprintf(line, sizeof(line), "thread %u tid %ld samples %u:", t, g_profTid[t], thCount[t]);
        line[sizeof(line) - 1] = 0;
        if (f != INVALID_HANDLE_VALUE) WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
        for (k2 = 0; k2 < nm && k2 < 64; k2++) {
            char nmm[MAX_PATH] = "?", *b2;
            if (!mc[k2]) continue;
            if (mods[k2]) GetModuleFileNameA(mods[k2], nmm, sizeof(nmm));
            b2 = strrchr(nmm, '\\'); b2 = b2 ? b2 + 1 : nmm;
            _snprintf(line, sizeof(line), " %s %.1f%%", b2, 100.0 * mc[k2] / (thCount[t] ? thCount[t] : 1));
            line[sizeof(line) - 1] = 0;
            if (f != INVALID_HANDLE_VALUE) WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
        }
        if (f != INVALID_HANDLE_VALUE) WriteFile(f, "\r\n", 2, &wr, NULL);
    }
    for (i = 0; i < nm; i++) {
        char name[MAX_PATH] = "?";
        if (mods[i]) GetModuleFileNameA(mods[i], name, sizeof(name));
        _snprintf(line, sizeof(line), "module %u %5.1f %% %u %s base %p\r\n", i, n ? 100.0 * modCount[i] / n : 0.0, modCount[i], name, (void *)mods[i]);
        line[sizeof(line) - 1] = 0;
        Log("prof: %s", line);
        if (f != INVALID_HANDLE_VALUE) WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
    }
    if (bins) {
        qsort(bins, nb, sizeof(PROF_BIN), ProfCmp);
        for (i = 0; i < nb && i < 3000; i++) {
            char nmb[200] = "";
            UINT k = (UINT)(bins[i].Key >> 40);
            ULONG64 rva = bins[i].Key & 0xFFFFFFFFFFull;
            if (i < 150 && k < nm && mods[k]) ProfName((ULONG64)(ULONG_PTR)mods[k] + rva, nmb, sizeof(nmb));
            _snprintf(line, sizeof(line), "pc %u 0x%llX %u %s\r\n", k, rva, bins[i].Count, nmb);
            line[sizeof(line) - 1] = 0;
            if (f != INVALID_HANDLE_VALUE) WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
            if (i < 40) {
                /* who called it: the top return addresses (LR) of the samples in this bin */
                PROF_BIN cb[16];
                UINT ncb = 0, j, q;
                memset(cb, 0, sizeof(cb));
                for (j = 0; j < n; j++) {
                    HMODULE m2 = NULL;
                    ULONG64 key2;
                    if (k >= nm || !mods[k]) break;
                    if (((g_profPc[j] - (ULONG64)(ULONG_PTR)mods[k]) & ~15ull) != rva) continue;
                    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)(ULONG_PTR)g_profPc[j], &m2);
                    if (m2 != mods[k]) continue;
                    key2 = g_profLr[j] & ~3ull;
                    for (q = 0; q < ncb && cb[q].Key != key2; q++) ;
                    if (q == ncb) { if (ncb == 16) continue; cb[ncb++].Key = key2; }
                    cb[q].Count++;
                }
                qsort(cb, ncb, sizeof(PROF_BIN), ProfCmp);
                for (q = 0; q < ncb && q < 6; q++) {
                    ProfName(cb[q].Key, nmb, sizeof(nmb));
                    _snprintf(line, sizeof(line), "    from %s %u\r\n", nmb, cb[q].Count);
                    line[sizeof(line) - 1] = 0;
                    if (f != INVALID_HANDLE_VALUE) WriteFile(f, line, (DWORD)strlen(line), &wr, NULL);
                }
            }
        }
    }
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    free(bins);
    return 0;
}

static void ProfNote(void)
{
    LONG tid = (LONG)GetCurrentThreadId();
    int i;
    HANDLE t;
    if (g_profApp < 0) {
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) g_profApp = 1;
        else if (lstrcmpiA(g_exe, "explorer.exe") == 0 || lstrcmpiA(g_exe, "mspaint.exe") == 0) g_profApp = 2;
        else g_profApp = 0;
    }
    if (g_profApp <= 0) return;
    for (i = 0; i < PROF_THREADS; i++) {
        LONG v = g_profTid[i];
        if (v == tid) break;
        if (v == 0) {
            if (InterlockedCompareExchange(&g_profTid[i], tid, 0) == 0) break;
            if (g_profTid[i] == tid) break;
        }
    }
    if (InterlockedExchange(&g_profStarted, 1)) return;
    t = CreateThread(NULL, 0, ProfThread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

static HRESULT KmPresent(SWR_DEV *d, SWR_RES *r, void *dxgiCtx)
{
    ProfNote();
    DXGIDDICB_PRESENT p;
    HRESULT hr;
    LONGLONG tStart = KmNow(), tWaited;
    LONG n = InterlockedIncrement(&g_kmPresents);
    if (!d->DxgiCb || !d->DxgiCb->pfnPresentCb) {
        if (n <= 3) Log("dxgi: kernel present: no pfnPresentCb");
        return S_OK;
    }
    KmContextEnsure(d, "kernel present");
    if (!d->KmCtx) return S_OK;
    {
        SWR_KMA *k = KmaGet(d);
        if (k && k->Thread) {
            /* the previous frame must be on its way first (one frame in flight) */
            WaitForSingleObject(k->Done, 2000);
            tWaited = KmNow();
            k->Val++;
            ID3D11DeviceContext4_Signal(k->Ctx4, k->Fence, k->Val);
            ID3D11DeviceContext_Flush(d->Ctx);
            k->PendVal = k->Val;
            k->Alloc = r->KmAlloc;
            k->DxgiCtx = dxgiCtx;
            k->N = n;
            InterlockedExchange(&k->Busy, 1);
            SetEvent(k->Work);
            KmTimes(n, tStart, tWaited, KmNow());
            return S_OK;
        }
    }
    WaitDxvkIdle(d, n);
    tWaited = KmNow();
    memset(&p, 0, sizeof(p));
    p.hSrcAllocation = r->KmAlloc;
    p.hDstAllocation = 0;
    p.pDXGIContext = dxgiCtx;
    p.hContext = d->KmCtx;
    hr = d->DxgiCb->pfnPresentCb(d->RtDevice, &p);
    KmTimes(n, tStart, tWaited, KmNow());
    if (n <= 10 || FAILED(hr) || n % 300 == 0)
        Log("dxgi: kernel present #%ld alloc 0x%X ctx %p -> 0x%08lX (composition %u)", n, r->KmAlloc, d->KmCtx,
            (unsigned long)hr, (UINT)p.bOptimizeForComposition);
    return hr;
}

static HRESULT APIENTRY BrDxgiPresent(DXGI_DDI_ARG_PRESENT *a)
{
    char s[160], t[160];
    if (InterlockedIncrement(&g_presentLogs) <= 20)
        Log("dxgi: Present src %s sub %u -> dst %s sub %u flags 0x%X interval %u ctx %p",
            ResDesc(a->hSurfaceToPresent, s, sizeof(s)), a->SrcSubResourceIndex, ResDesc(a->hDstResource, t, sizeof(t)),
            a->DstSubResourceIndex, a->Flags.Value, (UINT)a->FlipInterval, a->pDXGIContext);
    if (!a->hDstResource && KmPresentWanted((SWR_RES *)a->hSurfaceToPresent))
        return KmPresent((SWR_DEV *)a->hDevice, (SWR_RES *)a->hSurfaceToPresent, a->pDXGIContext);
    if (!a->hDstResource) return CpuPresent((SWR_DEV *)a->hDevice, (SWR_RES *)a->hSurfaceToPresent, a->SrcSubResourceIndex);
    return S_OK;
}

static HRESULT APIENTRY BrDxgiPresent1(DXGI_DDI_ARG_PRESENT1 *a)
{
    char s[160], t[160];
    if (InterlockedIncrement(&g_presentLogs) <= 20)
        Log("dxgi: Present1 %u surfaces, first %s -> dst %s flags 0x%X interval %u dirty %u",
            a->SurfacesToPresent, ResDesc(a->SurfacesToPresent ? a->phSurfacesToPresent[0].hSurface : 0, s, sizeof(s)),
            ResDesc(a->hDstResource, t, sizeof(t)), a->Flags.Value, (UINT)a->FlipInterval, a->DirtyRects);
    if (!a->hDstResource && a->SurfacesToPresent && KmPresentWanted((SWR_RES *)a->phSurfacesToPresent[0].hSurface))
        return KmPresent((SWR_DEV *)a->hDevice, (SWR_RES *)a->phSurfacesToPresent[0].hSurface, a->pDXGIContext);
    if (!a->hDstResource && a->SurfacesToPresent)
        return CpuPresent((SWR_DEV *)a->hDevice, (SWR_RES *)a->phSurfacesToPresent[0].hSurface,
                          a->phSurfacesToPresent[0].SubResourceIndex);
    return S_OK;
}

static HRESULT APIENTRY BrDxgiBlt(DXGI_DDI_ARG_BLT *a)
{
    char s[160], t[160];
    if (InterlockedIncrement(&g_presentLogs) <= 20)
        Log("dxgi: Blt src %s sub %u -> dst %s sub %u rect %u,%u-%u,%u flags 0x%X rotate %u",
            ResDesc(a->hSrcResource, s, sizeof(s)), a->SrcSubresource, ResDesc(a->hDstResource, t, sizeof(t)),
            a->DstSubresource, a->DstLeft, a->DstTop, a->DstRight, a->DstBottom, a->Flags.Value, (UINT)a->Rotate);
    return S_OK;
}

static HRESULT APIENTRY BrDxgiBlt1(DXGI_DDI_ARG_BLT1 *a)
{
    char s[160], t[160];
    if (InterlockedIncrement(&g_presentLogs) <= 20)
        Log("dxgi: Blt1 src %s -> dst %s flags 0x%X", ResDesc(a->hSrcResource, s, sizeof(s)),
            ResDesc(a->hDstResource, t, sizeof(t)), a->Flags.Value);
    return S_OK;
}

/* 0.21.1 (W8b1): flip-model swap chains (DWM's IDD swap chain) rotate after
 * each present: resource 0 takes the identity (texture + kernel allocation)
 * of resource 1, ..., the last takes resource 0's. 0.13.0-0.21.0 only logged
 * it, so DWM presented the same allocation every time. Views follow lazily
 * (RtvGet). */
static HRESULT APIENTRY BrDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *a)
{
    SWR_RES *first, *cur, *next;
    ID3D11Resource *res0;
    D3DKMT_HANDLE km0, kr0;
    UINT i;
    LONG n = InterlockedIncrement(&g_presentLogs);
    if (!a->pResources || a->Resources < 2) return S_OK;
    first = (SWR_RES *)a->pResources[0];
    if (!first) return S_OK;
    res0 = first->Res; km0 = first->KmAlloc; kr0 = first->KmRes;
    for (i = 0; i + 1 < a->Resources; i++) {
        cur = (SWR_RES *)a->pResources[i];
        next = (SWR_RES *)a->pResources[i + 1];
        if (!cur || !next) return S_OK;
        cur->Res = next->Res; cur->KmAlloc = next->KmAlloc; cur->KmRes = next->KmRes;
    }
    cur = (SWR_RES *)a->pResources[a->Resources - 1];
    cur->Res = res0; cur->KmAlloc = km0; cur->KmRes = kr0;
    if (n <= 20) Log("dxgi: RotateResourceIdentities %u resources: back buffer now kernel alloc 0x%X", a->Resources, first->KmAlloc);
    return S_OK;
}

static void PresentBridgeInstall(DXGI1_3_DDI_BASE_FUNCTIONS *x)
{
    if (!x) return;
    x->pfnPresent = BrDxgiPresent;
    x->pfnPresent1 = BrDxgiPresent1;
    x->pfnBlt = BrDxgiBlt;
    x->pfnBlt1 = BrDxgiBlt1;
    x->pfnRotateResourceIdentities = BrDxgiRotate;
}
