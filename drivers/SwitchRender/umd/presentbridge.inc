/* presentbridge.inc - W7a (swrumd 0.13.0), W7b CPU present (0.14.0): what the runtime asks of the DXGI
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

static HRESULT CpuPresent(SWR_DEV *d, SWR_RES *r, UINT sub)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m;
    BITMAPINFO bi;
    RECT rc;
    HDC dc;
    HRESULT hr;
    LARGE_INTEGER f, t0, t1;
    UINT y, x;
    LONG n = InterlockedIncrement(&g_cpuPresents);
    if (!r || !r->Res || r->Dim != D3D10DDIRESOURCE_TEXTURE2D) return S_OK;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    if (!d->PresStage || d->PresW != td.Width || d->PresH != td.Height || d->PresFmt != (UINT)td.Format) {
        if (d->PresStage) ID3D11Texture2D_Release(d->PresStage);
        d->PresStage = NULL;
        td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        hr = ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, &d->PresStage);
        Log("dxgi: CPU present staging %ux%u fmt %u -> 0x%08lX", td.Width, td.Height, (UINT)td.Format, (unsigned long)hr);
        if (FAILED(hr)) return S_OK;
        d->PresW = td.Width; d->PresH = td.Height; d->PresFmt = (UINT)td.Format;
    }
    if (!d->PresWnd || !IsWindow(d->PresWnd)) {
        WND_PICK p = { NULL, 0 };
        EnumWindows(PickWnd, (LPARAM)&p);
        d->PresWnd = p.Best;
        { char cls[64] = ""; if (p.Best) GetClassNameA(p.Best, cls, sizeof(cls)); Log("dxgi: CPU present window %p class %s (client area %ld)", (void *)p.Best, cls, p.Area); }
    }
    if (!d->PresWnd) return S_OK;
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)d->PresStage, 0, 0, 0, 0, r->Res, sub, NULL);
    hr = ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)d->PresStage, 0, D3D11_MAP_READ, 0, &m);
    if (FAILED(hr) || !m.pData) { Log("dxgi: CPU present Map -> 0x%08lX", (unsigned long)hr); return S_OK; }
    if (d->PresBitsSize < d->PresW * d->PresH * 4) {
        free(d->PresBits);
        d->PresBitsSize = d->PresW * d->PresH * 4;
        d->PresBits = malloc(d->PresBitsSize);
    }
    if (d->PresBits) {
        BOOL swap = d->PresFmt == DXGI_FORMAT_R8G8B8A8_UNORM || d->PresFmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        for (y = 0; y < d->PresH; y++) {
            const UINT *src = (const UINT *)((const BYTE *)m.pData + (SIZE_T)y * m.RowPitch);
            UINT *dst = (UINT *)d->PresBits + (SIZE_T)y * d->PresW;
            if (!swap) memcpy(dst, src, d->PresW * 4);
            else for (x = 0; x < d->PresW; x++) { UINT v = src[x]; dst[x] = (v & 0xFF00FF00u) | ((v >> 16) & 0xFF) | ((v & 0xFF) << 16); }
        }
    }
    ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)d->PresStage, 0);
    if (!d->PresBits) return S_OK;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)d->PresW;
    bi.bmiHeader.biHeight = -(LONG)d->PresH;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    GetClientRect(d->PresWnd, &rc);
    dc = GetDC(d->PresWnd);
    if (dc) {
        SetStretchBltMode(dc, COLORONCOLOR);
        StretchDIBits(dc, 0, 0, rc.right - rc.left, rc.bottom - rc.top, 0, 0, (int)d->PresW, (int)d->PresH, d->PresBits, &bi,
                      DIB_RGB_COLORS, SRCCOPY);
        ReleaseDC(d->PresWnd, dc);
    }
    QueryPerformanceCounter(&t1);
    if (n <= 5 || n % 100 == 0)
        Log("dxgi: CPU present #%ld %ux%u fmt %u -> window %ldx%ld in %.2f ms", n, d->PresW, d->PresH, d->PresFmt,
            rc.right - rc.left, rc.bottom - rc.top, (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart);
    return S_OK;
}

static HRESULT APIENTRY BrDxgiPresent(DXGI_DDI_ARG_PRESENT *a)
{
    char s[160], t[160];
    if (InterlockedIncrement(&g_presentLogs) <= 20)
        Log("dxgi: Present src %s sub %u -> dst %s sub %u flags 0x%X interval %u ctx %p",
            ResDesc(a->hSurfaceToPresent, s, sizeof(s)), a->SrcSubResourceIndex, ResDesc(a->hDstResource, t, sizeof(t)),
            a->DstSubResourceIndex, a->Flags.Value, (UINT)a->FlipInterval, a->pDXGIContext);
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

static HRESULT APIENTRY BrDxgiRotate(DXGI_DDI_ARG_ROTATE_RESOURCE_IDENTITIES *a)
{
    if (InterlockedIncrement(&g_presentLogs) <= 20) Log("dxgi: RotateResourceIdentities %u resources", a->Resources);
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
