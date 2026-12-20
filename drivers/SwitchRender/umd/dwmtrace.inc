/* dwmtrace.inc - 0.42.0 (W8b3 flicker): what DWM drew in a frame that went back to old content.
 * swrumd-dwmtrace.txt (with swrumd-dwmrevert.txt): dwm.exe records per frame its scissor rects,
 * pixel shader texture (slot 0), draws, render target, UpdateSubresourceUP and CopyRegion,
 * 8 frames kept. When the revert catcher finds a revert, the draws over the reverted rectangle
 * in the last frames are logged with the textures they sampled and how those textures were
 * last written. Included by dxvkbridge.inc before drawbridge.inc. */

#define FT_FRAMES 8
#define FT_MAX 1024

typedef struct FT_E {
    char Op;            /* S scissor, P ps srv0, D draw, T render target, U update, C copy, V draw data (0.45.0) */
    void *Res;          /* texture (P, T, U dst, C dst) */
    void *Src;          /* C source */
    LONG L, Tp, R, B;   /* rect (S, U box, C box at dst) */
    UINT N;             /* D vertex/index count */
    USHORT W, H, SW, SH;  /* 0.42.1: sizes taken when recorded (the textures may be gone at dump time) */
    UCHAR F, SF;
} FT_E;

static struct {
    int On;
    ULONGLONG Frame;
    UINT Cnt[FT_FRAMES];
    FT_E E[FT_FRAMES][FT_MAX];
    UINT Dumps;
} g_ft = { -1 };

/* 0.45.0: what a draw read besides textures: vertex / index bytes and VS/PS constant buffers
 * (slots 0-1), hashed at draw time from the CPU copies DWM wrote. If DWM's menu draws read
 * different data in the frames that go back, DWM itself drew an older state (CPU side);
 * if the data is the same, the GPU read or drew it wrong. */
static struct SWR_RES *g_ftVb, *g_ftIb, *g_ftCb[2][2];
static USHORT g_ftPW, g_ftPH;
static char g_ftTex[260];   /* 0.45.2: GPU content hashes of the menu textures of this frame (presentbridge.inc) */   /* 0.45.1: size of the PS texture of the next draw */
static UINT g_ftVbStride, g_ftVbOff, g_ftIbSize, g_ftIbOff, g_ftCbFirst[2][2], g_ftCbNum[2][2];
static ULONG FtHashBytes(ULONG h, const UCHAR *p, UINT n)
{
    UINT i;
    for (i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
static ULONG FtBufHash(struct SWR_RES *r, UINT off, UINT bytes);
static void FtDrawData(BOOL indexed, UINT count, UINT start, INT base);

/* 0.42.3: what DWM's Present1 said about this frame, and the last PresentCb time */
static RECT g_ftDirty;
static UINT g_ftDirtyN, g_ftPFlags;
static LONGLONG g_ftCbUs;

static BOOL FtOn(void)
{
    if (g_ft.On < 0) {
        g_ft.On = lstrcmpiA(g_exe, "dwm.exe") == 0 &&
                  TestFile("C:\\Users\\Public\\swrumd-dwmtrace.txt") != INVALID_FILE_ATTRIBUTES;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("dwm trace %s (swrumd-dwmtrace.txt)", g_ft.On ? "on" : "off");
    }
    return g_ft.On == 1;
}

static void FtSize(void *res, USHORT *w, USHORT *h, UCHAR *f)
{
    D3D11_RESOURCE_DIMENSION dim;
    D3D11_TEXTURE2D_DESC td;
    *w = *h = 0; *f = 0;
    if (!res) return;
    ID3D11Resource_GetType((ID3D11Resource *)res, &dim);
    if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) { *f = 255; return; }
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)res, &td);
    *w = (USHORT)td.Width; *h = (USHORT)td.Height; *f = (UCHAR)td.Format;
}

static void FtAdd(char op, void *res, void *src, LONG l, LONG t, LONG r, LONG b, UINT n)
{
    UINT f, i;
    if (res && (op == 'T' || op == 'C' || op == 'K' || op == 'U')) MpTouch(res);   /* 0.53.1 */
    if (!FtOn()) return;
    f = (UINT)(g_ft.Frame % FT_FRAMES);
    i = g_ft.Cnt[f];
    if (i >= FT_MAX) return;
    g_ft.E[f][i].Op = op; g_ft.E[f][i].Res = res; g_ft.E[f][i].Src = src;
    FtSize(res, &g_ft.E[f][i].W, &g_ft.E[f][i].H, &g_ft.E[f][i].F);
    FtSize(src, &g_ft.E[f][i].SW, &g_ft.E[f][i].SH, &g_ft.E[f][i].SF);
    if (op == 'P') { g_ftPW = g_ft.E[f][i].W; g_ftPH = g_ft.E[f][i].H; }   /* 0.45.1 */
    g_ft.E[f][i].L = l; g_ft.E[f][i].Tp = t; g_ft.E[f][i].R = r; g_ft.E[f][i].B = b; g_ft.E[f][i].N = n;
    g_ft.Cnt[f] = i + 1;
}

static void FtTexDesc(void *res, USHORT w, USHORT h, UCHAR f, char *out, int cap)
{
    (void)cap;
    if (!res) { lstrcpyA(out, "none"); return; }
    wsprintfA(out, "%p(%ux%u f%u)", res, (UINT)w, (UINT)h, (UINT)f);
}

/* frame boundary (kernel present); revert rect in back-buffer pixels when rev */
static void FtFrameEnd(BOOL rev, LONG x0, LONG y0, LONG x1, LONG y1, UINT k)
{
    if (!FtOn()) return;
    if (rev && g_ft.Dumps < 6) {
        UINT back, f, i;
        g_ft.Dumps++;
        Log("dwm trace dump %u: revert (back %u frames) at x %ld..%ld y %ld..%ld; draws over it, oldest frame first", g_ft.Dumps, k, x0, x1, y0, y1);
        for (back = (UINT)(g_ft.Frame < FT_FRAMES - 1 ? g_ft.Frame : FT_FRAMES - 1) + 1; back-- > 0;) {
            void *srv = NULL, *rt = NULL;
            USHORT pw = 0, ph = 0, tw = 0, th = 0; UCHAR pf = 0, tf = 0;
            LONG sl = 0, st = 0, sr = 1 << 30, sb = 1 << 30;
            UINT draws = 0, shown = 0;
            f = (UINT)((g_ft.Frame - back) % FT_FRAMES);
            if (back > 4) continue;   /* the last 5 frames */
            for (i = 0; i < g_ft.Cnt[f]; i++) {
                FT_E *e = &g_ft.E[f][i];
                char a[64], b[64];
                switch (e->Op) {
                case 'S': sl = e->L; st = e->Tp; sr = e->R; sb = e->B; break;
                case 'P': srv = e->Res; pw = e->W; ph = e->H; pf = e->F; break;
                case 'T': rt = e->Res; tw = e->W; th = e->H; tf = e->F; break;
                case 'D':
                    draws++;
                    if (shown++ < 80) {
                        FtTexDesc(srv, pw, ph, pf, a, sizeof(a)); FtTexDesc(rt, tw, th, tf, b, sizeof(b));
                        Log("  f-%u #%u draw %u scissor %ld,%ld..%ld,%ld%s tex %s -> rt %s", back, i, e->N, sl, st, sr, sb,
                            (sl < x1 && sr > x0 && st < y1 && sb > y0) ? " OVER" : "", a, b);
                    }
                    break;
                case 'U':
                    if (shown++ < 80) { FtTexDesc(e->Res, e->W, e->H, e->F, a, sizeof(a)); Log("  f-%u #%u update %s box %ld,%ld..%ld,%ld", back, i, a, e->L, e->Tp, e->R, e->B); }
                    break;
                case 'C':
                    if (shown++ < 80) {
                        FtTexDesc(e->Res, e->W, e->H, e->F, a, sizeof(a)); FtTexDesc(e->Src, e->SW, e->SH, e->SF, b, sizeof(b));
                        Log("  f-%u #%u copy %s at %ld,%ld size %ldx%ld from %s", back, i, a, e->L, e->Tp, e->R, e->B, b);
                    }
                    break;
                }
            }
            Log("  f-%u: %u entries, %u draws", back, g_ft.Cnt[f], draws);
        }
    }

    /* 0.48.0 (W8b3 flicker): in menu frames, every DDI call in order (one line): what does DWM do
       between the draws where a Flush is needed? */
    {
        static ULONGLONG t0; static LONG lines;
        UINT f = (UINT)(g_ft.Frame % FT_FRAMES), i, menu = 0;
        if (!t0) t0 = GetTickCount64();
        for (i = 0; i < g_ft.Cnt[f]; i++) if (g_ft.E[f][i].Op == 'P' && g_ft.E[f][i].W == 960 && g_ft.E[f][i].H == 576) menu = 1;
        if (menu && GetTickCount64() - t0 > 60000 && lines < 6000) {
            char sq[1500]; int n = 0;
            for (i = 0; i < g_ft.Cnt[f] && n < 1440; i++) {
                FT_E *e = &g_ft.E[f][i];
                switch (e->Op) {
                case 'S': n += wsprintfA(sq + n, " S%ld,%ld", e->L, e->Tp); break;
                case 'D': n += wsprintfA(sq + n, " D%u", e->N); break;
                case 'P': n += wsprintfA(sq + n, " P%ux%u", e->W, e->H); break;
                case 'T': n += wsprintfA(sq + n, " T%u", e->W); break;
                case 'U': n += wsprintfA(sq + n, " U%ux%u", e->W, e->H); break;
                case 'C': n += wsprintfA(sq + n, " C%ux%u<%ux%u", e->W, e->H, e->SW, e->SH); break;
                case 'K': n += wsprintfA(sq + n, " K"); break;
                case 'B': n += wsprintfA(sq + n, " B%ld", e->L & 1); break;
                case 'M': n += wsprintfA(sq + n, " M%ld%c%ld.%04lX", e->L, e->Tp == 1 ? 'b' : 't', e->R, (ULONG)e->B); break;
                case 'u': n += wsprintfA(sq + n, " u%04lX:%ld-%ld", (ULONG)e->R, e->L, e->Tp); break;
                case 'c': n += wsprintfA(sq + n, " c%ld.%ld.%04lX+%u", e->L, e->Tp, (ULONG)e->B, e->N); break;
                case 'v': n += wsprintfA(sq + n, " v+%ld", e->R); break;
                case 's': n += wsprintfA(sq + n, " s%c%ld:%ld", (char)e->L, e->Tp, e->R); break;
                case 'F': n += wsprintfA(sq + n, " F"); break;
                case 'Q': n += wsprintfA(sq + n, " Q"); break;
                case 'X': n += wsprintfA(sq + n, " X%ld", e->L); break;
                case 'R': n += wsprintfA(sq + n, " R"); break;
                case 'W': n += wsprintfA(sq + n, " W"); break;
                }
            }
            sq[n] = 0;
            lines++;
            Log("ft seq %llu:%s", g_ft.Frame, sq);
        }
    }
    /* 0.46.0 (W8b3 flicker): in frames that draw the app menu popup (960x576 texture), one
       line per draw with the state it ran with: scissor, viewport, blend, rasterizer, render
       target and texture. Does the menu draw (and what is under it) cover the menu area? */
    {
        static ULONGLONG t0; static LONG lines;
        UINT f = (UINT)(g_ft.Frame % FT_FRAMES), i, menu = 0, k = 0;
        if (!t0) t0 = GetTickCount64();
        for (i = 0; i < g_ft.Cnt[f]; i++) if (g_ft.E[f][i].Op == 'P' && g_ft.E[f][i].W == 960 && g_ft.E[f][i].H == 576) menu = 1;
        if (menu && GetTickCount64() - t0 > 60000 && lines < 30000) {
            LONG sl = 0, st = 0, sr = -1, sb = -1, vx = 0, vy = 0, vw = 0, vh = 0, bl = -2, bm = 0, se = -2, cu = 0;
            UINT pw = 0, ph = 0, tw = 0, th = 0, smask = 0; void *pres = NULL, *rt = NULL;
            for (i = 0; i < g_ft.Cnt[f]; i++) {
                FT_E *e = &g_ft.E[f][i];
                switch (e->Op) {
                case 'S': sl = e->L; st = e->Tp; sr = e->R; sb = e->B; break;
                case 'W': vx = e->L; vy = e->Tp; vw = e->R; vh = e->B; break;
                case 'B': bl = e->L; bm = e->Tp; smask = e->N; break;
                case 'R': se = e->L; cu = e->Tp; break;
                case 'P': pw = e->W; ph = e->H; pres = e->Res; break;
                case 'T': tw = e->W; th = e->H; rt = e->Res; break;
                case 'D':
                    lines++;
                    Log("ft st %llu #%u n %u sc %ld,%ld..%ld,%ld se %ld vp %ld,%ld %ldx%ld bl %08lX wm %lX sm %X cull %ld tex %ux%u.%04X rt %ux%u.%04X",
                        g_ft.Frame, k++, e->N, sl, st, sr, sb, se, vx, vy, vw, vh, (ULONG)bl, (ULONG)bm, smask, cu,
                        pw, ph, (UINT)((ULONG_PTR)pres & 0xFFFF), tw, th, (UINT)((ULONG_PTR)rt & 0xFFFF));
                    break;
                }
            }
        }
    }
    /* 0.42.2: one line per frame from 60 s on: draws, a signature of the vertex counts and the
       draws that sample an atlas-sized texture (menus), to see DWM's scene alternate */
    {
        static ULONGLONG t0;
        static LONG lines;
        if (!t0) t0 = GetTickCount64();
        if (GetTickCount64() - t0 > 60000 && lines < 6000) {
            UINT f = (UINT)(g_ft.Frame % FT_FRAMES), i, draws = 0, pw = 0, ph = 0;
            ULONG sig = 2166136261u;
            char menu[360];
            int mlen = 0;
            void *rt = NULL, *pres = NULL;
            LARGE_INTEGER q;
            menu[0] = 0;
            for (i = 0; i < g_ft.Cnt[f]; i++) {
                FT_E *e = &g_ft.E[f][i];
                if (e->Op == 'P') { pw = e->W; ph = e->H; pres = e->Res; }
                else if (e->Op == 'T') rt = e->Res;
                else if ((e->Op == 'U' || e->Op == 'C') && e->F != 255 && !(e->Op == 'C' && e->W == 720) && mlen < 170)   /* 0.42.5: texture writes */
                    mlen += e->Op == 'U'
                        ? wsprintfA(menu + mlen, " U%ux%u.%04X#%08X", e->W, e->H, (UINT)((ULONG_PTR)e->Res & 0xFFFF), e->N)
                        : wsprintfA(menu + mlen, " C%ux%u@%ld,%ld<%ux%u", e->W, e->H, e->L, e->Tp, e->SW, e->SH);
                else if (e->Op == 'D') {
                    draws++;
                    sig = (sig ^ e->N) * 16777619u;
                    if (((pw == 608 && ph == 608) || (pw == 960 && ph == 576)) && mlen < 230) {
                        mlen += wsprintfA(menu + mlen, " %ux%u:%u", pw, ph, e->N);
                        if (i + 1 < g_ft.Cnt[f] && g_ft.E[f][i + 1].Op == 'V')   /* 0.45.0: v vertices+indices, c VS cb0/cb1, p PS cb0 */
                            mlen += wsprintfA(menu + mlen, "v%04Xc%04X.%04Xp%04X", (UINT)g_ft.E[f][i + 1].L & 0xFFFF,
                                              (UINT)g_ft.E[f][i + 1].Tp & 0xFFFF, (UINT)g_ft.E[f][i + 1].R & 0xFFFF, (UINT)g_ft.E[f][i + 1].B & 0xFFFF);
                    }
                    else if (pw == 1004 && mlen < 220)   /* 0.42.6: which upload texture the menu draw samples */
                        mlen += wsprintfA(menu + mlen, " d1004.%04X:%u", (UINT)((ULONG_PTR)pres & 0xFFFF), e->N);
                }
            }
            QueryPerformanceCounter(&q);
            lines++;
            Log("ft frame %llu qpc %I64d dirty %u [%ld,%ld..%ld,%ld] pflags 0x%X lastcb %I64d us draws %u sig %08lX%s%s%s", g_ft.Frame, q.QuadPart,
                g_ftDirtyN, g_ftDirty.left, g_ftDirty.top, g_ftDirty.right, g_ftDirty.bottom, g_ftPFlags, g_ftCbUs, draws, sig, rev ? " REVERT" : "", menu, g_ftTex);
        }
    }
    g_ft.Frame++;
    g_ft.Cnt[g_ft.Frame % FT_FRAMES] = 0;
    g_ftTex[0] = 0;
}

/* 0.45.0 */
static ULONG FtBufHash(struct SWR_RES *r, UINT off, UINT bytes)
{
    if (!r) return 0;
    if (!r->Cpu) return r->UpHash ? (r->UpHash ^ 0x5A5A0000u) : 0;
    if (off >= r->CpuSize) return 1;
    if (bytes > r->CpuSize - off) bytes = r->CpuSize - off;
    if (bytes > 65536) bytes = 65536;
    return FtHashBytes(2166136261u, r->Cpu + off, bytes);
}

static ULONG FtCbHash(int stage, int slot)
{
    struct SWR_RES *r = g_ftCb[stage][slot];
    UINT num = g_ftCbNum[stage][slot];
    if (num > 256) num = 256;   /* the first 4 KB of the bound range */
    return FtBufHash(r, g_ftCbFirst[stage][slot] * 16u, num * 16u);
}

static void FtDrawData(BOOL indexed, UINT count, UINT start, INT base)
{
    ULONG vh = 2166136261u;
    if (!FtOn()) return;
    if (count > 4096) count = 4096;
    if (indexed && g_ftIb && g_ftIb->Cpu && g_ftIbSize && g_ftVb && g_ftVbStride) {
        UINT off = g_ftIbOff + start * g_ftIbSize, i, mn = 0xFFFFFFFFu, mx = 0;
        if (off < g_ftIb->CpuSize && count * g_ftIbSize <= g_ftIb->CpuSize - off) {
            const UCHAR *p = g_ftIb->Cpu + off;
            vh = FtHashBytes(vh, p, count * g_ftIbSize);
            for (i = 0; i < count; i++) {
                UINT x = g_ftIbSize == 4 ? ((const UINT *)p)[i] : ((const USHORT *)p)[i];
                if (x < mn) mn = x;
                if (x > mx) mx = x;
            }
            if (count && (INT)mn + base >= 0)
                vh ^= FtBufHash(g_ftVb, g_ftVbOff + (UINT)((INT)mn + base) * g_ftVbStride, (mx - mn + 1) * g_ftVbStride);
            /* 0.45.1: the vertices of the menu popup draws, raw, to see the animation step */
            if (count && (INT)mn + base >= 0 && g_ftPW == 960 && g_ftPH == 576 && count <= 60 && g_ftVb->Cpu) {
                static ULONGLONG t0; static LONG lines;
                UINT vo = g_ftVbOff + (UINT)((INT)mn + base) * g_ftVbStride, nb = (mx - mn + 1) * g_ftVbStride, k;
                if (!t0) t0 = GetTickCount64();
                if (GetTickCount64() - t0 > 60000 && lines < 4000 && vo < g_ftVb->CpuSize && nb <= g_ftVb->CpuSize - vo) {
                    char hx[700]; int hl = 0;
                    const ULONG *dw = (const ULONG *)(g_ftVb->Cpu + vo);
                    UINT ndw = nb / 4;
                    if (ndw > 80) ndw = 80;
                    for (k = 0; k < ndw && hl < 690 - 9; k++) hl += wsprintfA(hx + hl, "%08lX%s", dw[k], ((k + 1) * 4) % g_ftVbStride ? " " : "|");
                    hx[hl] = 0;
                    lines++;
                    Log("ft vtx frame %llu n %u stride %u v %u..%u: %s", g_ft.Frame, count, g_ftVbStride, mn, mx, hx);
                }
            }
        } else vh = 2;
    } else if (indexed && g_ftIb && !g_ftIb->Cpu) {
        vh = g_ftIb->UpHash ^ FtBufHash(g_ftVb, g_ftVbOff, 65536);
    } else if (!indexed && g_ftVb && g_ftVbStride) {
        vh = FtBufHash(g_ftVb, g_ftVbOff + start * g_ftVbStride, count * g_ftVbStride);
    } else vh = 3;
    FtAdd('V', NULL, NULL, (LONG)(vh ^ (vh >> 16)), (LONG)FtCbHash(0, 0), (LONG)FtCbHash(0, 1), (LONG)FtCbHash(1, 0), 0);
}
