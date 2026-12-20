/* srcprobe.inc - 0.38.0 (W8b3 flicker): what DWM composed from.
 *
 * dwm.exe only, while C:\Users\Public\swrumd-dwmsrc.txt exists. Every texture
 * DWM opens from another process (OpenResource through a KMT token: app swap
 * chains, DirectComposition surfaces) is remembered. At each kernel present the
 * presented frame and every remembered texture are copied to staging textures
 * on DWM's own queue (so after the composition that read them), read back and
 * hashed:
 *   - the frame in 64x64 tiles (like SwitchIdd's flash catcher),
 *   - each source texture as a whole (subresource 0).
 * A flash in DWM's own output is tiles that go A, B, A over three presents.
 * For each one the log says which source textures also went A, B, A (the app
 * surface itself held the odd content) or changed at all. When no source did,
 * DWM's composition made the odd frame by itself.
 *
 * 0.38.1: the copies of present P are read back at present P+1 (two staging
 * slots), so DWM does not wait for the GPU at every present (0.38.0 ran DWM at
 * ~2.5 fps). Sources opened less than 2 frames ago are listed as "new". The
 * first 8 flashes of 6+ tiles are saved as C:\Users\Public\swidd\dwmflash-NN-a.bmp
 * (the odd frame) and -b.bmp (the frame after it), with the new / changed
 * sources as dwmflash-NN-sID.bmp.
 * 0.38.2: a frame that stays up for a whole present interval is not a flash:
 * DWM presents only when something changes, so a context menu that is open
 * for 1.2 s can be exactly one present (A, B, A). Each flash now says how long
 * its odd frame was the newest one; QUICK = under 150 ms (what the eye sees
 * as a flicker). Only QUICK flashes are saved. */

#define SP_MAX 64
#define SP_TILE 64
#define SP_MAXT 512
typedef struct SP_SRC {
    ID3D11Texture2D *Tex, *Stg[2];
    BOOL Valid[2];        /* a copy was issued into Stg[k] at the last present of that parity */
    UINT W, H, Fmt, Bpp, Tok, Id;
    ULONG Hash[3];        /* ring by analysed frame: [n % 3] */
    ULONG Since;          /* first analysed frame with a hash */
    const UCHAR *Px;      /* mapped pixels of the frame being analysed (valid inside SpFrame only) */
    UINT Pitch;
} SP_SRC;
static struct {
    int On;               /* -1 unknown */
    SRWLOCK Lock;
    SP_SRC Src[SP_MAX];
    UINT NextId;
    ID3D11Texture2D *OutStg[2];
    BOOL OutValid[2];
    UINT OutW, OutH, OutFmt, Tx, Ty;
    ULONG Tile[3][SP_MAXT];
    UCHAR *Prev;          /* pixels of analysed frame n-1 */
    ULONG P;              /* presents seen */
    ULONG N;              /* frames analysed */
    ULONG Flashes, WithAba, WithNew, WithChange, Alone, Dropped, Saved;
    ULONGLONG SlotT[2];   /* 0.38.2: tick of the present that filled the slot */
    ULONGLONG FT[3];      /* tick of analysed frame [n % 3] */
    ULONG Short, ShortAba, ShortNew, ShortChange, ShortAlone;   /* odd frame on screen < 150 ms */
    /* 0.38.3: idle windows (C:\Users\Public\swgpu-idle.txt exists = the kit holds the screen still) */
    BOOL InIdle;
    char IdleWhat[32];
    ULONG IdleWin, IdleN, IdleEv, IdleEvFrames, IdleTotEv, IdleTotFrames, IdleTotWinsWithEv, IdleSaved, IdleChecked;
    UCHAR Busy[SP_MAXT];          /* tiles that changed in the first frames of the window (the ticker) */
    USHORT PendT[SP_MAXT];        /* tiles of the last idle event, and their hash before it */
    ULONG PendH[SP_MAXT];
    UINT PendN;
    ULONG PendEv;
    /* 0.38.4: "mono:" windows - the kit only moves things one way (open, scroll down, close),
       so a tile that goes back to the content it had two frames ago (A, B, A) is an old frame
       shown again, unless the tile is one flat colour */
    BOOL Mono;
    UCHAR Uni[3][SP_MAXT];        /* 1 = tile is one flat colour */
    ULONG MonoEv, MonoEvBig, MonoTotEv, MonoTotBig, MonoFrames, MonoSaved;
    ULONG DipEv, DipTotEv, DipTotBig, DipSaved;   /* 0.38.5: tile flat for one frame between two textured ones */
    ULONG Fail;
} g_sp = { -1, SRWLOCK_INIT };

static BOOL SpOn(void)
{
    if (g_sp.On < 0) {
        g_sp.On = lstrcmpiA(g_exe, "dwm.exe") == 0 &&
                  TestFile("C:\\Users\\Public\\swrumd-dwmsrc.txt") != INVALID_FILE_ATTRIBUTES;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("dwmsrc: source probe %s (swrumd-dwmsrc.txt, 0.38.1)", g_sp.On ? "on" : "off");
    }
    return g_sp.On == 1;
}

static UINT SpBpp(UINT f)
{
    switch (f) {
    case DXGI_FORMAT_R16G16B16A16_FLOAT: case DXGI_FORMAT_R16G16B16A16_UNORM: case DXGI_FORMAT_R32G32_FLOAT: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    case DXGI_FORMAT_R8_UNORM: case DXGI_FORMAT_A8_UNORM: return 1;
    case DXGI_FORMAT_R8G8_UNORM: case DXGI_FORMAT_R16_FLOAT: case DXGI_FORMAT_R16_UNORM: case DXGI_FORMAT_B5G6R5_UNORM: return 2;
    case DXGI_FORMAT_BC1_UNORM: case DXGI_FORMAT_BC2_UNORM: case DXGI_FORMAT_BC3_UNORM: return 0;   /* skip block formats */
    default: return 4;
    }
}

static ID3D11Texture2D *SpStaging(SWR_DEV *d, UINT w, UINT h, UINT fmt)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D *t = NULL;
    memset(&td, 0, sizeof(td));
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1; td.Format = (DXGI_FORMAT)fmt;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, &t))) t = NULL;
    return t;
}

/* BrOpenResource (stubbridge.inc): a texture from another process */
static void SpAdd(ID3D11Resource *res, UINT tok)
{
    D3D11_RESOURCE_DIMENSION dim;
    D3D11_TEXTURE2D_DESC td;
    UINT i, bpp;
    if (!SpOn() || !res) return;
    ID3D11Resource_GetType(res, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)res, &td);
    bpp = SpBpp(td.Format);
    if (td.SampleDesc.Count != 1 || !bpp || td.Width < 16 || td.Height < 16) return;
    AcquireSRWLockExclusive(&g_sp.Lock);
    for (i = 0; i < SP_MAX && g_sp.Src[i].Tex; i++) ;
    if (i < SP_MAX) {
        SP_SRC *s = &g_sp.Src[i];
        memset(s, 0, sizeof(*s));
        s->Tex = (ID3D11Texture2D *)res;
        ID3D11Resource_AddRef(res);
        s->W = td.Width; s->H = td.Height; s->Fmt = td.Format; s->Bpp = bpp; s->Tok = tok;
        s->Id = ++g_sp.NextId;
        s->Since = 0xFFFFFFFF;
        Log("dwmsrc: s%u opened %ux%u fmt %u mips %u array %u tok 0x%08X (frame %lu)", s->Id, td.Width, td.Height,
            (UINT)td.Format, td.MipLevels, td.ArraySize, tok, g_sp.N);
    } else g_sp.Dropped++;
    ReleaseSRWLockExclusive(&g_sp.Lock);
}

/* BrDestroyResource (dxvkbridge.inc) */
static void SpForget(ID3D11Resource *res)
{
    UINT i;
    if (g_sp.On != 1 || !res) return;
    AcquireSRWLockExclusive(&g_sp.Lock);
    for (i = 0; i < SP_MAX; i++) {
        SP_SRC *s = &g_sp.Src[i];
        if (s->Tex && (ID3D11Resource *)s->Tex == res) {
            Log("dwmsrc: s%u closed (frame %lu)", s->Id, g_sp.N);
            ID3D11Texture2D_Release(s->Tex);
            if (s->Stg[0]) ID3D11Texture2D_Release(s->Stg[0]);
            if (s->Stg[1]) ID3D11Texture2D_Release(s->Stg[1]);
            memset(s, 0, sizeof(*s));
        }
    }
    ReleaseSRWLockExclusive(&g_sp.Lock);
}

static ULONG SpHashRows(const UCHAR *p, UINT pitch, UINT rowBytes, UINT h)
{
    ULONG x = 2166136261u;
    UINT y, i;
    for (y = 0; y < h; y += 2) {
        const ULONG *row = (const ULONG *)(p + (SIZE_T)y * pitch);
        for (i = 0; i < rowBytes / 4; i++) x = (x ^ row[i]) * 16777619u;
    }
    return x;
}

/* 32-bit top-down BMP; R8G8B8A8 has red and blue swapped to BGRA */
static void SpSaveBmp(const char *name, const UCHAR *px, UINT pitch, UINT w, UINT h, UINT fmt)
{
    char path[MAX_PATH];
    BITMAPFILEHEADER fh;
    BITMAPINFOHEADER ih;
    HANDLE f;
    DWORD wr;
    UCHAR *row;
    UINT y, x;
    BOOL swap = fmt == DXGI_FORMAT_R8G8B8A8_UNORM || fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_R8G8B8A8_TYPELESS;
    wsprintfA(path, "C:\\Users\\Public\\swidd\\%s.bmp", name);
    f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { Log("dwmsrc: cannot write %s (%lu)", path, GetLastError()); return; }
    memset(&fh, 0, sizeof(fh)); memset(&ih, 0, sizeof(ih));
    fh.bfType = 0x4D42;
    fh.bfOffBits = sizeof(fh) + sizeof(ih);
    fh.bfSize = fh.bfOffBits + w * 4 * h;
    ih.biSize = sizeof(ih); ih.biWidth = (LONG)w; ih.biHeight = -(LONG)h; ih.biPlanes = 1; ih.biBitCount = 32;
    WriteFile(f, &fh, sizeof(fh), &wr, NULL);
    WriteFile(f, &ih, sizeof(ih), &wr, NULL);
    row = (UCHAR *)malloc((SIZE_T)w * 4);
    for (y = 0; y < h && row; y++) {
        memcpy(row, px + (SIZE_T)y * pitch, (SIZE_T)w * 4);
        if (swap) for (x = 0; x < w; x++) { UCHAR t = row[x * 4]; row[x * 4] = row[x * 4 + 2]; row[x * 4 + 2] = t; }
        WriteFile(f, row, w * 4, &wr, NULL);
    }
    free(row);
    CloseHandle(f);
}

/* 0.38.3: idle windows. The kit creates swgpu-idle.txt while menus are held still and only
 * the ticker window (top right) moves. The first 12 frames of a window learn the tiles that
 * move anyway (the ticker); after that any other tile that changes is a flicker. Each event
 * says whether the tiles went back to their old content on the next frame (a one-frame flash)
 * and the first 8 are saved as dwmidle-NN-a.bmp (frame before) / -b.bmp (the changed frame). */
static void SpIdle(ULONG n, const ULONG *cur, const UCHAR *px, UINT pitch, ULONGLONG tick)
{
    UINT t, nt = g_sp.Tx * g_sp.Ty;
    const ULONG *p1 = n ? g_sp.Tile[(n - 1) % 3] : NULL;
    DWORD a;
    BOOL idle;
    char what[32];
    HANDLE f;
    what[0] = 0;
    a = TestFile("C:\\Users\\Public\\swgpu-idle.txt");
    idle = a != INVALID_FILE_ATTRIBUTES;
    if (idle && !g_sp.InIdle) {
        DWORD rd = 0;
        f = CreateFileA("C:\\Users\\Public\\swgpu-idle.txt", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (f != INVALID_HANDLE_VALUE) { ReadFile(f, what, sizeof(what) - 1, &rd, NULL); CloseHandle(f); }
        what[rd] = 0;
        for (t = 0; what[t]; t++) if (what[t] == '\r' || what[t] == '\n') { what[t] = 0; break; }
        g_sp.InIdle = TRUE;
        lstrcpynA(g_sp.IdleWhat, what, sizeof(g_sp.IdleWhat));
        g_sp.IdleWin++; g_sp.IdleN = 0; g_sp.IdleEv = 0; g_sp.IdleEvFrames = 0; g_sp.PendN = 0;
        g_sp.Mono = strncmp(what, "mono", 4) == 0;
        g_sp.MonoEv = 0; g_sp.MonoEvBig = 0; g_sp.DipEv = 0;
        memset(g_sp.Busy, 0, sizeof(g_sp.Busy));
    } else if (!idle && g_sp.InIdle) {
        UINT busy = 0;
        for (t = 0; t < nt; t++) busy += g_sp.Busy[t];
        g_sp.InIdle = FALSE;
        g_sp.IdleTotFrames += g_sp.IdleN > 12 ? g_sp.IdleN - 12 : 0;
        if (g_sp.IdleEv) g_sp.IdleTotWinsWithEv++;
        if (g_sp.Mono)
            Log("dwmsrc: MONO window %lu (%s): %lu frames, ticker tiles %u, old-content events %lu (%lu with 2+ tiles), missing-content events %lu",
                g_sp.IdleWin, g_sp.IdleWhat, g_sp.IdleN, busy, g_sp.MonoEv, g_sp.MonoEvBig, g_sp.DipEv);
        else
            Log("dwmsrc: IDLE window %lu (%s): %lu frames, ticker tiles %u, flicker events %lu (%lu frames)",
                g_sp.IdleWin, g_sp.IdleWhat, g_sp.IdleN, busy, g_sp.IdleEv, g_sp.IdleEvFrames);
    }
    if (!g_sp.InIdle || !p1) return;
    g_sp.IdleN++;
    if (g_sp.IdleN <= 12) {
        for (t = 0; t < nt; t++) if (cur[t] != p1[t]) g_sp.Busy[t] = 1;
        return;
    }
    g_sp.IdleChecked++;
    if (g_sp.Mono) {
        const ULONG *p2 = n >= 2 ? g_sp.Tile[(n - 2) % 3] : NULL;
        const UCHAR *un = g_sp.Uni[n % 3];
        UINT nf = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        if (!p2 || g_sp.IdleN < 14) return;
        g_sp.MonoFrames++;
        {   /* 0.38.5: missing content - flat in n-1, textured in n-2 and n */
            const UCHAR *u1 = g_sp.Uni[(n - 1) % 3], *u2 = g_sp.Uni[(n - 2) % 3];
            UINT nd = 0, dx0 = 999, dy0 = 999, dx1 = 0, dy1 = 0;
            for (t = 0; t < nt; t++) {
                if (u1[t] && !u2[t] && !un[t] && !g_sp.Busy[t]) {
                    UINT tx = t % g_sp.Tx, ty = t / g_sp.Tx;
                    nd++;
                    if (tx < dx0) dx0 = tx; if (tx > dx1) dx1 = tx;
                    if (ty < dy0) dy0 = ty; if (ty > dy1) dy1 = ty;
                }
            }
            if (nd) {
                char nm[48];
                BOOL save = g_sp.DipSaved < 8 && g_sp.Prev;
                g_sp.DipEv++; g_sp.DipTotEv++;
                if (nd >= 2) g_sp.DipTotBig++;
                if (g_sp.DipTotEv <= 3000)
                    Log("dwmsrc: MISSING CONTENT #%lu in window %lu (%s) frame %lu (odd frame %lu ms): %u tiles flat for one frame x %u..%u y %u..%u%s",
                        g_sp.DipTotEv, g_sp.IdleWin, g_sp.IdleWhat, g_sp.IdleN, (ULONG)(tick - g_sp.FT[(n - 1) % 3]), nd,
                        dx0 * SP_TILE, (dx1 + 1) * SP_TILE, dy0 * SP_TILE, (dy1 + 1) * SP_TILE, save ? " (saved)" : "");
                if (save) {
                    g_sp.DipSaved++;
                    wsprintfA(nm, "dwmdip-%02lu-a", g_sp.DipSaved);
                    SpSaveBmp(nm, g_sp.Prev, g_sp.OutW * 4, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
                    wsprintfA(nm, "dwmdip-%02lu-b", g_sp.DipSaved);
                    SpSaveBmp(nm, px, pitch, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
                }
            }
        }
        for (t = 0; t < nt; t++) {
            if (cur[t] == p2[t] && cur[t] != p1[t] && !un[t] && !g_sp.Busy[t]) {
                UINT tx = t % g_sp.Tx, ty = t / g_sp.Tx;
                nf++;
                if (tx < x0) x0 = tx; if (tx > x1) x1 = tx;
                if (ty < y0) y0 = ty; if (ty > y1) y1 = ty;
            }
        }
        if (nf) {
            char nm[48];
            BOOL save = nf >= 2 && g_sp.MonoSaved < 8 && g_sp.Prev;
            g_sp.MonoEv++; g_sp.MonoTotEv++;
            if (nf >= 2) { g_sp.MonoEvBig++; g_sp.MonoTotBig++; }
            if (g_sp.MonoTotEv <= 3000)
                Log("dwmsrc: OLD CONTENT #%lu in window %lu (%s) frame %lu (odd frame %lu ms): %u tiles x %u..%u y %u..%u%s",
                    g_sp.MonoTotEv, g_sp.IdleWin, g_sp.IdleWhat, g_sp.IdleN, (ULONG)(tick - g_sp.FT[(n - 1) % 3]), nf,
                    x0 * SP_TILE, (x1 + 1) * SP_TILE, y0 * SP_TILE, (y1 + 1) * SP_TILE, save ? " (saved)" : "");
            if (save) {
                g_sp.MonoSaved++;
                wsprintfA(nm, "dwmold-%02lu-a", g_sp.MonoSaved);
                SpSaveBmp(nm, g_sp.Prev, g_sp.OutW * 4, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
                wsprintfA(nm, "dwmold-%02lu-b", g_sp.MonoSaved);
                SpSaveBmp(nm, px, pitch, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
            }
        }
        return;
    }
    /* the last event: back to the old content now? */
    if (g_sp.PendN) {
        UINT back = 0;
        for (t = 0; t < g_sp.PendN; t++) if (cur[g_sp.PendT[t]] == g_sp.PendH[t]) back++;
        if (g_sp.PendEv <= 3000)
            Log("dwmsrc: idle flicker #%lu: next frame %u of %u tiles back to the old content%s", g_sp.PendEv, back, g_sp.PendN,
                back == g_sp.PendN ? " (ONE-FRAME FLASH)" : back ? " (partly)" : " (stayed)");
        g_sp.PendN = 0;
    }
    {
        UINT nf = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        for (t = 0; t < nt; t++) {
            if (cur[t] != p1[t] && !g_sp.Busy[t]) {
                UINT tx = t % g_sp.Tx, ty = t / g_sp.Tx;
                g_sp.PendT[nf] = (USHORT)t; g_sp.PendH[nf] = p1[t];
                nf++;
                if (tx < x0) x0 = tx; if (tx > x1) x1 = tx;
                if (ty < y0) y0 = ty; if (ty > y1) y1 = ty;
            }
        }
        if (nf) {
            char nm[48];
            g_sp.PendN = nf;
            g_sp.IdleEvFrames++;
            g_sp.IdleTotEv++;
            g_sp.PendEv = g_sp.IdleTotEv;
            g_sp.IdleEv++;
            if (g_sp.IdleTotEv <= 3000)
                Log("dwmsrc: idle flicker #%lu in window %lu (%s) frame %lu (+%lu ms): %u tiles x %u..%u y %u..%u%s", g_sp.IdleTotEv,
                    g_sp.IdleWin, g_sp.IdleWhat, g_sp.IdleN, (ULONG)(tick - g_sp.FT[(n - 1) % 3]), nf, x0 * SP_TILE, (x1 + 1) * SP_TILE,
                    y0 * SP_TILE, (y1 + 1) * SP_TILE, g_sp.IdleSaved < 8 && g_sp.Prev ? " (saved)" : "");
            if (g_sp.IdleSaved < 8 && g_sp.Prev) {
                g_sp.IdleSaved++;
                wsprintfA(nm, "dwmidle-%02lu-a", g_sp.IdleSaved);
                SpSaveBmp(nm, g_sp.Prev, g_sp.OutW * 4, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
                wsprintfA(nm, "dwmidle-%02lu-b", g_sp.IdleSaved);
                SpSaveBmp(nm, px, pitch, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
            }
        }
    }
}

/* analyse frame n: out pixels + every source with Px set */
static void SpAnalyse(const UCHAR *px, UINT pitch, ULONGLONG tick)
{
    ULONG n = g_sp.N, *cur = g_sp.Tile[n % 3], *p1, *p2;
    g_sp.FT[n % 3] = tick;
    UINT i, t, nt = g_sp.Tx * g_sp.Ty, y, x;
    {
        UCHAR *un = g_sp.Uni[n % 3];
        static ULONG first[SP_MAXT];
        for (t = 0; t < nt; t++) { cur[t] = 2166136261u; un[t] = 1; }
        for (y = 0; y < g_sp.OutH; y += 2) {
            const ULONG *row = (const ULONG *)(px + (SIZE_T)y * pitch);
            ULONG *hr = cur + (y / SP_TILE) * g_sp.Tx;
            ULONG *fr = first + (y / SP_TILE) * g_sp.Tx;
            UCHAR *ur = un + (y / SP_TILE) * g_sp.Tx;
            if (y % SP_TILE == 0) for (x = 0; x < g_sp.OutW; x += SP_TILE) fr[x / SP_TILE] = row[x];
            for (x = 0; x < g_sp.OutW; x++) {
                hr[x / SP_TILE] = (hr[x / SP_TILE] ^ row[x]) * 16777619u;
                if (row[x] != fr[x / SP_TILE]) ur[x / SP_TILE] = 0;
            }
        }
    }
    for (i = 0; i < SP_MAX; i++) {
        SP_SRC *s = &g_sp.Src[i];
        if (!s->Tex || !s->Px) continue;
        s->Hash[n % 3] = SpHashRows(s->Px, s->Pitch, (s->W * s->Bpp) & ~3u, s->H);
        if (s->Since == 0xFFFFFFFF) s->Since = n;
    }
    if (n >= 2) {
        UINT nf = 0, x0 = 999, y0 = 999, x1 = 0, y1 = 0;
        p1 = g_sp.Tile[(n - 1) % 3];
        p2 = g_sp.Tile[(n - 2) % 3];
        for (t = 0; t < nt; t++) {
            if (cur[t] == p2[t] && cur[t] != p1[t]) {
                UINT tx = t % g_sp.Tx, ty = t / g_sp.Tx;
                nf++;
                if (tx < x0) x0 = tx; if (tx > x1) x1 = tx;
                if (ty < y0) y0 = ty; if (ty > y1) y1 = ty;
            }
        }
        if (nf) {
            char aba[400], chg[400], nw[400], nm[64];
            int la = 0, lc = 0, ln = 0;
            ULONG odd = (ULONG)(g_sp.FT[n % 3] - g_sp.FT[(n - 1) % 3]);   /* ms the odd frame was the newest */
            BOOL quick = odd < 150;
            BOOL save = quick && nf >= 6 && g_sp.Saved < 8 && g_sp.Prev;
            aba[0] = chg[0] = nw[0] = 0;
            g_sp.Flashes++;
            if (save) g_sp.Saved++;
            for (i = 0; i < SP_MAX; i++) {
                SP_SRC *s = &g_sp.Src[i];
                ULONG a, b, c;
                BOOL shot = FALSE;
                if (!s->Tex || s->Since == 0xFFFFFFFF) continue;
                if (n - s->Since < 2) {
                    if (ln < 360) ln += wsprintfA(nw + ln, " s%u(%ux%u,%lu)", s->Id, s->W, s->H, n - s->Since);
                    shot = TRUE;
                } else {
                    a = s->Hash[(n - 2) % 3]; b = s->Hash[(n - 1) % 3]; c = s->Hash[n % 3];
                    if (a == c && b != a) {
                        if (la < 360) la += wsprintfA(aba + la, " s%u(%ux%u)", s->Id, s->W, s->H);
                        shot = TRUE;
                    } else if (a != b || b != c) {
                        if (lc < 360) lc += wsprintfA(chg + lc, " s%u(%ux%u)%s%s", s->Id, s->W, s->H, a != b ? " n-1" : "", b != c ? " n" : "");
                        shot = TRUE;
                    }
                }
                if (save && shot && s->Px && s->Bpp == 4) {
                    wsprintfA(nm, "dwmflash-%02lu-s%u", g_sp.Saved, s->Id);
                    SpSaveBmp(nm, s->Px, s->Pitch, s->W, s->H, s->Fmt);
                }
            }
            if (la) g_sp.WithAba++; else if (ln) g_sp.WithNew++; else if (lc) g_sp.WithChange++; else g_sp.Alone++;
            if (quick) {
                g_sp.Short++;
                if (la) g_sp.ShortAba++; else if (ln) g_sp.ShortNew++; else if (lc) g_sp.ShortChange++; else g_sp.ShortAlone++;
            }
            if (g_sp.Flashes <= 3000)
                Log("dwmsrc: flash #%lu at frame %lu (odd frame %lu ms%s): %u tiles x %u..%u y %u..%u; sources A-B-A:%s; new:%s; changed:%s%s",
                    g_sp.Flashes, n, odd, quick ? ", QUICK" : "", nf, x0 * SP_TILE, (x1 + 1) * SP_TILE, y0 * SP_TILE, (y1 + 1) * SP_TILE,
                    la ? aba : " none", ln ? nw : " none", lc ? chg : " none", save ? " (saved)" : "");
            if (save) {
                wsprintfA(nm, "dwmflash-%02lu-a", g_sp.Saved);
                SpSaveBmp(nm, g_sp.Prev, g_sp.OutW * 4, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
                wsprintfA(nm, "dwmflash-%02lu-b", g_sp.Saved);
                SpSaveBmp(nm, px, pitch, g_sp.OutW, g_sp.OutH, g_sp.OutFmt);
            }
        }
    }
    SpIdle(n, cur, px, pitch, tick);
    if (g_sp.Prev) for (y = 0; y < g_sp.OutH; y++) memcpy(g_sp.Prev + (SIZE_T)y * g_sp.OutW * 4, px + (SIZE_T)y * pitch, (SIZE_T)g_sp.OutW * 4);
    g_sp.N++;
}

/* KmPresent (presentbridge.inc): before the frame goes to the kernel */
static void SpFrame(SWR_DEV *d, ID3D11Resource *out)
{
    D3D11_TEXTURE2D_DESC td;
    D3D11_MAPPED_SUBRESOURCE m, ms[SP_MAX];
    D3D11_RESOURCE_DIMENSION dim;
    UINT i, k, r;
    if (!SpOn() || !out) return;
    ID3D11Resource_GetType(out, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)out, &td);
    if (!g_sp.OutStg[0] || td.Width != g_sp.OutW || td.Height != g_sp.OutH || td.Format != g_sp.OutFmt) {
        for (k = 0; k < 2; k++) {
            if (g_sp.OutStg[k]) ID3D11Texture2D_Release(g_sp.OutStg[k]);
            g_sp.OutStg[k] = SpStaging(d, td.Width, td.Height, td.Format);
            g_sp.OutValid[k] = FALSE;
        }
        g_sp.OutW = td.Width; g_sp.OutH = td.Height; g_sp.OutFmt = td.Format;
        g_sp.Tx = (td.Width + SP_TILE - 1) / SP_TILE;
        g_sp.Ty = (td.Height + SP_TILE - 1) / SP_TILE;
        g_sp.N = 0;
        free(g_sp.Prev);
        g_sp.Prev = SpBpp(td.Format) == 4 ? (UCHAR *)malloc((SIZE_T)td.Width * 4 * td.Height) : NULL;
        Log("dwmsrc: frame %ux%u fmt %u, %u tiles%s", td.Width, td.Height, (UINT)td.Format, g_sp.Tx * g_sp.Ty,
            g_sp.OutStg[0] && g_sp.OutStg[1] ? "" : " (staging FAILED)");
        if (!g_sp.OutStg[0] || !g_sp.OutStg[1] || g_sp.Tx * g_sp.Ty > SP_MAXT) { g_sp.On = 0; return; }
    }
    AcquireSRWLockExclusive(&g_sp.Lock);
    k = g_sp.P % 2;          /* slot for this present's copies */
    r = k ^ 1;               /* slot of the previous present: read now */
    /* 1. read back the previous present (its copies ran on the GPU meanwhile) */
    if (g_sp.OutValid[r]) {
        for (i = 0; i < SP_MAX; i++) {
            SP_SRC *s = &g_sp.Src[i];
            s->Px = NULL;
            if (s->Tex && s->Valid[r] && s->Stg[r] &&
                SUCCEEDED(ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)s->Stg[r], 0, D3D11_MAP_READ, 0, &ms[i]))) {
                s->Px = (const UCHAR *)ms[i].pData;
                s->Pitch = ms[i].RowPitch;
            }
        }
        if (SUCCEEDED(ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)g_sp.OutStg[r], 0, D3D11_MAP_READ, 0, &m))) {
            SpAnalyse((const UCHAR *)m.pData, m.RowPitch, g_sp.SlotT[r]);
            ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)g_sp.OutStg[r], 0);
        } else if (++g_sp.Fail <= 5) Log("dwmsrc: frame Map failed");
        for (i = 0; i < SP_MAX; i++) {
            SP_SRC *s = &g_sp.Src[i];
            if (s->Px) ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)s->Stg[r], 0);
            s->Px = NULL;
        }
    }
    /* 2. copies of this present, on DWM's queue: after the composition that read the sources */
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)g_sp.OutStg[k], 0, 0, 0, 0, out, 0, NULL);
    g_sp.OutValid[k] = TRUE;
    g_sp.SlotT[k] = GetTickCount64();
    for (i = 0; i < SP_MAX; i++) {
        SP_SRC *s = &g_sp.Src[i];
        if (!s->Tex) continue;
        if (!s->Stg[k]) s->Stg[k] = SpStaging(d, s->W, s->H, s->Fmt);
        s->Valid[k] = s->Stg[k] != NULL;
        if (s->Stg[k]) ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)s->Stg[k], 0, 0, 0, 0, (ID3D11Resource *)s->Tex, 0, NULL);
    }
    g_sp.P++;
    ReleaseSRWLockExclusive(&g_sp.Lock);
    if (g_sp.N && g_sp.N % 300 == 0 && g_sp.OutValid[r]) {
        UINT live = 0;
        for (i = 0; i < SP_MAX; i++) if (g_sp.Src[i].Tex) live++;
        Log("dwmsrc: summary %lu frames, %u sources (%u dropped), flashes %lu: source A-B-A %lu, new source %lu, source changed %lu, no source %lu; "
            "QUICK (odd frame < 150 ms) %lu: source A-B-A %lu, new source %lu, source changed %lu, no source %lu",
            g_sp.N, live, g_sp.Dropped, g_sp.Flashes, g_sp.WithAba, g_sp.WithNew, g_sp.WithChange, g_sp.Alone,
            g_sp.Short, g_sp.ShortAba, g_sp.ShortNew, g_sp.ShortChange, g_sp.ShortAlone);
        Log("dwmsrc: IDLE summary %lu windows, %lu frames checked, flicker events %lu in %lu windows; "
            "MONO %lu frames checked, old-content events %lu (%lu with 2+ tiles), missing-content events %lu (%lu with 2+ tiles)",
            g_sp.IdleWin, g_sp.IdleChecked, g_sp.IdleTotEv, g_sp.IdleTotWinsWithEv, g_sp.MonoFrames, g_sp.MonoTotEv, g_sp.MonoTotBig,
            g_sp.DipTotEv, g_sp.DipTotBig);
    }
}
