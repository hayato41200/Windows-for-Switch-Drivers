/* dwmrev.inc - 0.41.0 (W8b3 flicker): the IDD's revert catcher, run on DWM's own frames.
 * The IDD sees tiles go back to what they showed 3..6 frames earlier (the Paint menu loses
 * its lower half for a few frames). Is that in the frame DWM composed (DWM / its inputs),
 * or only in what reached the IDD (transport)? swrumd-dwmrevert.txt: in dwm.exe each kernel
 * present copies the back buffer to a staging texture (waited for with the present's GPU
 * wait), hashes 64x64 tiles and counts reverts exactly as SwitchIdd 0.1.25 does.
 * Included by presentbridge.inc. */

#define DR_TILE 64
#define DR_MAXT 512
#define DR_HIST 16

static struct {
    int On;
    UINT W, H, Tx, Ty, Fmt;
    ULONGLONG Frames, Reverts, RevK[8], Saved, T0;
    ULONG Hash[DR_HIST][DR_MAXT];
    ID3D11Texture2D *Stg;
    BOOL Pending;
    UCHAR *Prev;
} g_dr = { -1 };

static void DrLogSummary(void)
{
    Log("dwm revert catcher: %llu frames, %llu reverts (back after 3: %llu, 4: %llu, 5: %llu, 6: %llu frames), %llu saved",
        g_dr.Frames, g_dr.Reverts, g_dr.RevK[3], g_dr.RevK[4], g_dr.RevK[5], g_dr.RevK[6], g_dr.Saved);
}

/* before the GPU wait: queue the copy of the frame about to be presented */
static void DrQueue(SWR_DEV *d, ID3D11Resource *src)
{
    D3D11_TEXTURE2D_DESC td;
    if (g_dr.On < 0) {
        g_dr.On = lstrcmpiA(g_exe, "dwm.exe") == 0 &&
                  TestFile("C:\\Users\\Public\\swrumd-dwmrevert.txt") != INVALID_FILE_ATTRIBUTES;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("dwm revert catcher %s (swrumd-dwmrevert.txt)", g_dr.On ? "on" : "off");
    }
    g_dr.Pending = FALSE;
    if (g_dr.On != 1 || !src) return;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &td);
    if (td.Format != DXGI_FORMAT_B8G8R8A8_UNORM && td.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
        td.Format != DXGI_FORMAT_B8G8R8X8_UNORM && td.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
        Log("dwm revert catcher: format %u not 8-bit RGBA, off", (UINT)td.Format); g_dr.On = 0; return;
    }
    if (!g_dr.Stg || td.Width != g_dr.W || td.Height != g_dr.H) {
        if (g_dr.Stg) ID3D11Texture2D_Release(g_dr.Stg);
        g_dr.Stg = NULL;
        free(g_dr.Prev);
        g_dr.Prev = (UCHAR *)malloc((SIZE_T)td.Width * 4 * td.Height);
        g_dr.W = td.Width; g_dr.H = td.Height; g_dr.Fmt = (UINT)td.Format;
        g_dr.Tx = (td.Width + DR_TILE - 1) / DR_TILE;
        g_dr.Ty = (td.Height + DR_TILE - 1) / DR_TILE;
        g_dr.Frames = 0;
        if (!g_dr.Prev || g_dr.Tx * g_dr.Ty > DR_MAXT) { Log("dwm revert catcher: %ux%u too big, off", td.Width, td.Height); g_dr.On = 0; return; }
        td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
        td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; td.MiscFlags = 0;
        if (FAILED(ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, &g_dr.Stg))) { g_dr.Stg = NULL; g_dr.On = 0; Log("dwm revert catcher: staging failed, off"); return; }
        Log("dwm revert catcher: %ux%u fmt %u, %ux%u tiles", g_dr.W, g_dr.H, (UINT)td.Format, g_dr.Tx, g_dr.Ty);
    }
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)g_dr.Stg, 0, 0, 0, 0, src, 0, NULL);
    g_dr.Pending = TRUE;
}

/* after the GPU wait: hash and compare */
static void DrCheck(SWR_DEV *d)
{
    D3D11_MAPPED_SUBRESOURCE m;
    ULONG *cur;
    UINT w = g_dr.W, h = g_dr.H, t, y, x;
    if (!g_dr.Pending) return;
    g_dr.Pending = FALSE;
    if (FAILED(ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)g_dr.Stg, 0, D3D11_MAP_READ, 0, &m))) return;
    cur = g_dr.Hash[g_dr.Frames % DR_HIST];
    for (t = 0; t < g_dr.Tx * g_dr.Ty; t++) cur[t] = 2166136261u;
    for (y = 0; y < h; y += 2) {
        const ULONG *row = (const ULONG *)((const UCHAR *)m.pData + (SIZE_T)y * m.RowPitch);
        ULONG *hr = cur + (y / DR_TILE) * g_dr.Tx;
        for (x = 0; x < w; x++) hr[x / DR_TILE] = (hr[x / DR_TILE] ^ row[x]) * 16777619u;
    }
    BOOL ftRev = FALSE;
    LONG fx0 = 0, fy0 = 0, fx1 = 0, fy1 = 0;
    UINT fk = 0;
    if (!g_dr.T0) g_dr.T0 = GetTickCount64();
    if (g_dr.Frames >= 9) {
        UINT kmin = 99, n = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        for (t = 0; t < g_dr.Tx * g_dr.Ty; t++) {
            UINT busy = 1, j, k;
            for (j = 1; j <= 8 && busy; j++)
                if (g_dr.Hash[(g_dr.Frames - j) % DR_HIST][t] == g_dr.Hash[(g_dr.Frames - j - 1) % DR_HIST][t]) busy = 0;
            if (busy) continue;
            if (cur[t] == g_dr.Hash[(g_dr.Frames - 1) % DR_HIST][t]) continue;
            for (k = 3; k <= 6; k++) {
                if (cur[t] != g_dr.Hash[(g_dr.Frames - k) % DR_HIST][t]) continue;
                for (j = 1; j < k; j++) if (g_dr.Hash[(g_dr.Frames - j) % DR_HIST][t] == cur[t]) break;
                if (j < k) break;
                n++;
                if (k < kmin) kmin = k;
                if (t % g_dr.Tx < x0) x0 = t % g_dr.Tx; if (t % g_dr.Tx > x1) x1 = t % g_dr.Tx;
                if (t / g_dr.Tx < y0) y0 = t / g_dr.Tx; if (t / g_dr.Tx > y1) y1 = t / g_dr.Tx;
                break;
            }
        }
        if (n >= 4) {
            g_dr.Reverts++;
            g_dr.RevK[kmin < 8 ? kmin : 7]++;
            if (n >= 6 && GetTickCount64() - g_dr.T0 > 60000) {   /* not the load window's bouncing square */
                ftRev = TRUE; fk = kmin;
                fx0 = (LONG)(x0 * DR_TILE); fy0 = (LONG)(y0 * DR_TILE); fx1 = (LONG)((x1 + 1) * DR_TILE); fy1 = (LONG)((y1 + 1) * DR_TILE);
            }
            if (g_dr.Reverts <= 300)
                Log("dwm revert #%llu at dwm frame %llu: %u tiles back to %u frames ago, x %u..%u y %u..%u (px)", g_dr.Reverts, g_dr.Frames, n, kmin,
                    x0 * DR_TILE, (x1 + 1) * DR_TILE, y0 * DR_TILE, (y1 + 1) * DR_TILE);
            if (g_dr.Saved < 6 && ftRev) {
                char name[96];
                g_dr.Saved++;
                wsprintfA(name, "dwmrev-%02u-a", (UINT)g_dr.Saved);
                SpSaveBmp(name, g_dr.Prev, w * 4, w, h, g_dr.Fmt);
                wsprintfA(name, "dwmrev-%02u-b", (UINT)g_dr.Saved);
                SpSaveBmp(name, (const UCHAR *)m.pData, m.RowPitch, w, h, g_dr.Fmt);
            }
        }
    }
    for (y = 0; y < h; y++) memcpy(g_dr.Prev + (SIZE_T)y * w * 4, (const UCHAR *)m.pData + (SIZE_T)y * m.RowPitch, (SIZE_T)w * 4);
    ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)g_dr.Stg, 0);
    g_dr.Frames++;
    FtFrameEnd(ftRev, fx0, fy0, fx1, fy1, fk);
    if (g_dr.Frames % 300 == 0) DrLogSummary();
}
