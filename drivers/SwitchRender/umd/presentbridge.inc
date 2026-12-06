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
    g_kmT.Wait += w; if (w > g_kmT.WaitMax) g_kmT.WaitMax = w;
    g_kmT.Cb += c; if (c > g_kmT.CbMax) g_kmT.CbMax = c;
    if (++g_kmT.N < 300) return;
    {
        double gap = KmMs(g_kmT.Gap) / (g_kmT.N - 1);
        Log("dxgi: kernel present #%ld timing of the last %u: GPU wait %.2f ms (max %.2f), PresentCb %.2f ms (max %.2f), "
            "between presents %.2f ms (max %.2f) = %.1f presents/s",
            n, g_kmT.N, KmMs(g_kmT.Wait) / g_kmT.N, KmMs(g_kmT.WaitMax), KmMs(g_kmT.Cb) / g_kmT.N, KmMs(g_kmT.CbMax),
            gap, KmMs(g_kmT.GapMax), gap > 0 ? 1000.0 / gap : 0.0);
    }
    g_kmT.Wait = g_kmT.WaitMax = g_kmT.Cb = g_kmT.CbMax = g_kmT.Gap = g_kmT.GapMax = 0;
    g_kmT.N = 0;
    g_kmT.Last = 0;   /* the next gap starts a new window */
}

static LONGLONG KmNow(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

static HRESULT KmPresent(SWR_DEV *d, SWR_RES *r, void *dxgiCtx)
{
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
