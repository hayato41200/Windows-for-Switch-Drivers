/* texreduce.inc (0.65.0): big textures without their largest mips.
 *
 * The Switch has 4 GB for everything. Human: Fall Flat loads ~1.1 GB of textures before its first frame and
 * ran into switchgpu's 1280 MB. The screen has 720 lines, so when a program already holds many textures the
 * following big ones are made without the largest mip (or two): the app keeps its own numbering, the mips
 * that are not there are left out of uploads and copies, views start one (two) lower.
 *
 * Only plain 2D shader textures: block compressed, with mips, DEFAULT / IMMUTABLE, no other bind, CPU or misc
 * flag. An app that asks for an explicit LOD or the size of the texture sees the smaller one.
 *   from TR_HALF_MB of such textures: 1024 and larger lose one mip
 *   from TR_QUARTER_MB:               2048 and larger lose two
 * C:\Users\Public\swrumd-texfull.txt keeps everything full size. swrumd-texsmall.txt (test) reduces from the
 * first texture on. Never in dwm.exe. */
#define TR_HALF_MB    192u
#define TR_QUARTER_MB 384u

static volatile LONG64 g_trBytes;                 /* counted textures of this process, as made */
static volatile LONG64 g_trSaved;                 /* bytes left out so far (not lowered at destroy) */
static volatile LONG g_trN, g_trLost;
static volatile LONG64 g_tkAll;                   /* texkeep.inc */
static UINT TkMipCount(struct SWR_KEEP *k);

static UINT TrBlock(UINT f)   /* bytes of a 4x4 block, 0 = not block compressed */
{
    if ((f >= 70 && f <= 72) || (f >= 79 && f <= 81)) return 8;            /* BC1, BC4 */
    if ((f >= 73 && f <= 78) || (f >= 82 && f <= 84) || (f >= 94 && f <= 99)) return 16;   /* BC2/3, BC5, BC6H/7 */
    return 0;
}

static LONG64 TrSize(UINT w, UINT h, UINT mips, UINT slices, UINT f)
{
    LONG64 n = 0;
    UINT i, b = TrBlock(f);
    for (i = 0; i < mips; i++) {
        UINT x = w >> i ? w >> i : 1, y = h >> i ? h >> i : 1;
        n += (LONG64)((x + 3) / 4) * ((y + 3) / 4) * b;
    }
    return n * slices;
}

static int TrMode(void)   /* 0 off, 1 by amount, 2 always (test) */
{
    static int m = -1;
    if (m < 0) {
        int v = 1;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0 || lstrcmpiA(g_exe, "WUDFHost.exe") == 0 ||
            TestFile("C:\\Users\\Public\\swrumd-texfull.txt") != INVALID_FILE_ATTRIBUTES) v = 0;
        else if (TestFile("C:\\Users\\Public\\swrumd-texsmall.txt") != INVALID_FILE_ATTRIBUTES) v = 2;
        Log("texture reduction: %s", v == 0 ? "off" : v == 1 ? "by amount" : "always (test)");
        m = v;
    }
    return m;
}

/* Changes td and the initial data when the texture gets smaller; returns the initial data to use.
 * init: the caller's array of 64, pInit points to it or is NULL. */
static D3D11_SUBRESOURCE_DATA *TrReduce(SWR_RES *r, const D3D11DDIARG_CREATERESOURCE *a, D3D11_TEXTURE2D_DESC *td,
                                        D3D11_SUBRESOURCE_DATA *pInit, D3D11_SUBRESOURCE_DATA *init)
{
    UINT big = td->Width > td->Height ? td->Width : td->Height, drop = 0, mips = td->MipLevels, s, i;
    LONG64 mb = (g_trBytes + g_tkAll) >> 20, full;
    int mode = TrMode();
    if (!mode || a->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE || a->MiscFlags || a->MapFlags || a->pPrimaryDesc ||
        td->Usage > D3D11_USAGE_IMMUTABLE || td->SampleDesc.Count > 1 || !TrBlock((UINT)td->Format))
        return pInit;
    r->Counted = 1;
    if (mips > 1 && big >= 1024 && (mode == 2 || mb >= TR_HALF_MB)) drop = 1;
    if (mips > 2 && big >= 2048 && (mode == 2 || mb >= TR_QUARTER_MB)) drop = 2;
    /* the new top mip must be a legal size for block compression */
    while (drop && (((td->Width >> drop) & 3) || ((td->Height >> drop) & 3) || !(td->Width >> drop) || !(td->Height >> drop) ||
                    (((td->Width >> drop) << drop) != td->Width) || (((td->Height >> drop) << drop) != td->Height))) drop--;
    if (!drop) return pInit;
    full = TrSize(td->Width, td->Height, mips, td->ArraySize, (UINT)td->Format);
    if (pInit)
        for (s = 0; s < td->ArraySize; s++)
            for (i = 0; i < mips - drop; i++) init[s * (mips - drop) + i] = init[s * mips + i + drop];   /* forward, never past the source */
    td->Width >>= drop;
    td->Height >>= drop;
    td->MipLevels -= drop;
    r->Drop = (UCHAR)drop;
    InterlockedExchangeAdd64(&g_trSaved, full - TrSize(td->Width, td->Height, td->MipLevels, td->ArraySize, (UINT)td->Format));
    if (InterlockedIncrement(&g_trN) % 50 == 1)
        Log("texture reduction: %ld textures, %ld MB left out, %ld MB made", g_trN, (LONG)(g_trSaved >> 20), (LONG)mb);
    return pInit;
}

static LONG64 TrResBytes(SWR_RES *r)
{
    D3D11_TEXTURE2D_DESC td;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    return TrSize(td.Width, td.Height, td.MipLevels, td.ArraySize, (UINT)td.Format);
}

static void TrCount(SWR_RES *r)
{
    if (r->Counted && r->Res) InterlockedExchangeAdd64(&g_trBytes, TrResBytes(r));
}

static void TrUncount(SWR_RES *r)
{
    if (r->Counted && r->Res) InterlockedExchangeAdd64(&g_trBytes, -TrResBytes(r));
    r->Counted = 0;
}

static void TrLost(const char *what)
{
    if (InterlockedIncrement(&g_trLost) <= 20) Log("texture reduction: %s", what);
}

static UINT TrMips(SWR_RES *r)   /* mips of Res (2D only: Drop is never set on others) */
{
    D3D11_TEXTURE2D_DESC td;
    if (r->Keep) return TkMipCount(r->Keep);   /* 0.66.0: Res may not be there */
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    return td.MipLevels;
}

/* The app's subresource -> the one in Res; FALSE = that mip is not there. */
static BOOL TrSub(SWR_RES *r, UINT *sub)
{
    UINT have, mips, mip;
    if (!r->Res && !r->Keep) return FALSE;
    have = TrMips(r);
    mips = have + r->Drop;
    mip = *sub % mips;
    if (mip < r->Drop) return FALSE;
    *sub = *sub / mips * have + mip - r->Drop;
    return TRUE;
}

static void TrView(SWR_RES *r, UINT *first, UINT *levels)
{
    UINT have = r->Res || r->Keep ? TrMips(r) : 1, end = *levels == (UINT)-1 ? have + r->Drop : *first + *levels;
    UINT f = *first > r->Drop ? *first - r->Drop : 0, e = end > r->Drop ? end - r->Drop : 0;
    if (e > have) e = have;
    if (e <= f) e = f + 1;                      /* only mips that are not there: the largest one we have */
    *first = f;
    *levels = e - f;
}

/* CopyResource where at least one side lacks mips. Both have the same description for the app. */
static void TrCopyAll(SWR_DEV *d, SWR_RES *dst, SWR_RES *src)
{
    D3D11_TEXTURE2D_DESC td;
    UINT i, n;
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)dst->Res, &td);
    n = (td.MipLevels + dst->Drop) * td.ArraySize;
    for (i = 0; i < n; i++) {
        UINT ds = i, ss = i;
        if (dst->Drop && !TrSub(dst, &ds)) continue;
        if (src->Drop && !TrSub(src, &ss)) { TrLost("CopyResource from a mip that is not there"); continue; }
        ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, dst->Res, ds, 0, 0, 0, src->Res, ss, NULL);
    }
}
