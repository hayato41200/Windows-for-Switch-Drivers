/* texkeep.inc (0.66.0): shader textures are in GPU memory only while they are used.
 *
 * GPU memory of switchgpu is locked and all programs together get 1280 MB. Human: Fall Flat makes 1.1 GB of textures
 * at the start and draws with a few of them. When a program already holds TK_FROM_MB of plain shader textures, the
 * next ones (TK_MIN_BYTES and larger) are kept in a section of pageable memory instead. The DXVK texture is made when a
 * view of it is set for a shader, and released again when it was not set for a while and the budget is needed.
 *
 * The section always holds the whole picture: initial data and UpdateSubresource write it. A copy into the texture is
 * something only the GPU knows, so such a texture becomes a normal one for good (TkPin).
 * Views belong to a list of their texture: a released texture also needs its views released.
 * Threads: creating and destroying happens on any thread (g_tkLock); uses, uploads and copies come from the thread of
 * the immediate context. C:\Users\Public\swrumd-texkeepoff.txt turns it off (and so does swrumd-texfull.txt). */
#define TK_FROM_MB   128u
#define TK_MIN_BYTES (256u << 10)
#define TK_SOFT_MB   256u      /* more than this in GPU memory: textures not used for TK_IDLE_MS go out */
#define TK_HARD_MB   448u      /* more than this: the least recently used go out in any case */
#define TK_IDLE_MS   200u

typedef struct SWR_KEEP {
    struct SWR_KEEP *Next, *Prev;
    SWR_RES *Res;
    SWR_DEV *Dev;
    struct SWR_SRV *Views;
    HANDLE Sec;
    D3D11_TEXTURE2D_DESC Desc;   /* as made (Drop already applied) */
    UINT Bytes;
    DWORD Used;                  /* GetTickCount of the last use */
    LONG Bound;                  /* slots it is set in now: never released then */
} SWR_KEEP;

static SRWLOCK g_tkLock = SRWLOCK_INIT;
static SWR_KEEP *g_tkList;
static volatile LONG64 g_tkIn;                    /* bytes in GPU memory now (g_tkAll: bytes kept) */
static volatile LONG g_tkN, g_tkMade, g_tkOut, g_tkPins, g_tkFail;
static DWORD g_tkThread;                          /* the thread that sets views */

static UINT TkMipCount(SWR_KEEP *k) { return k->Desc.MipLevels; }

static UINT TkUnit(UINT f, UINT *px)   /* bytes of one block or pixel, *px = its width in pixels; 0 = not kept */
{
    UINT b = TrBlock(f);
    *px = b ? 4 : 1;
    if (b) return b;
    switch (f) {
    case 61: case 65: return 1;                                             /* R8, A8 */
    case 49: case 85: case 86: case 115: return 2;                          /* R8G8, 565, 5551, 4444 */
    case 24: case 28: case 29: case 87: case 88: case 91: case 93: return 4;
    case 10: case 11: return 8;
    }
    return 0;
}

static UINT TkMip(const D3D11_TEXTURE2D_DESC *t, UINT mip, UINT *row)   /* bytes of one mip */
{
    UINT px, u = TkUnit((UINT)t->Format, &px), w = t->Width >> mip, h = t->Height >> mip;
    if (!w) w = 1;
    if (!h) h = 1;
    *row = (w + px - 1) / px * u;
    return *row * ((h + px - 1) / px);
}

static UINT TkOffset(const D3D11_TEXTURE2D_DESC *t, UINT sub, UINT *row)
{
    UINT i, slice = 0, off = 0, mip = sub % t->MipLevels;
    for (i = 0; i < t->MipLevels; i++) { UINT n = TkMip(t, i, row); if (i < mip) off += n; slice += n; }
    (void)TkMip(t, mip, row);
    return off + sub / t->MipLevels * slice;
}

static BOOL TkOn(void)
{
    static int on = -1;
    if (on < 0) {
        int v = TrMode() && TestFile("C:\\Users\\Public\\swrumd-texkeepoff.txt") == INVALID_FILE_ATTRIBUTES;
        Log("texture store: %s", v ? "on" : "off");
        on = v;
    }
    return on;
}

/* TRUE: the texture is kept and nothing is made in DXVK now. pInit follows td. */
static BOOL TkCreate(SWR_DEV *d, SWR_RES *r, const D3D11DDIARG_CREATERESOURCE *a, const D3D11_TEXTURE2D_DESC *td,
                     const D3D11_SUBRESOURCE_DATA *pInit)
{
    UINT px, bytes, row, s, y, last;
    SWR_KEEP *k;
    BYTE *p;
    if (!TkOn() || a->BindFlags != D3D10_DDI_BIND_SHADER_RESOURCE || a->MiscFlags || a->MapFlags || a->pPrimaryDesc ||
        td->Usage > D3D11_USAGE_IMMUTABLE || td->SampleDesc.Count > 1 || !td->MipLevels || !td->ArraySize ||
        !TkUnit((UINT)td->Format, &px))
        return FALSE;
    if (TrMode() != 2 && (g_trBytes >> 20) < TK_FROM_MB) return FALSE;
    last = td->MipLevels * td->ArraySize - 1;
    bytes = TkOffset(td, last, &row);
    bytes += TkMip(td, td->MipLevels - 1, &row);
    if (bytes < TK_MIN_BYTES) return FALSE;
    k = (SWR_KEEP *)calloc(1, sizeof(*k));
    if (!k) return FALSE;
    k->Sec = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, bytes, NULL);
    p = k->Sec && pInit ? (BYTE *)MapViewOfFile(k->Sec, FILE_MAP_WRITE, 0, 0, 0) : NULL;
    if (!k->Sec || (pInit && !p)) { if (k->Sec) CloseHandle(k->Sec); free(k); return FALSE; }
    if (p) {
        BYTE *q = p;
        for (s = 0; s <= last; s++) {
            UINT n = TkMip(td, s % td->MipLevels, &row);
            for (y = 0; y * row < n; y++) memcpy(q + y * row, (const BYTE *)pInit[s].pSysMem + (SIZE_T)y * pInit[s].SysMemPitch, row);
            q += n;
        }
        UnmapViewOfFile(p);
    }
    k->Res = r; k->Dev = d; k->Desc = *td; k->Bytes = bytes; k->Used = GetTickCount();
    r->Keep = k;
    r->Counted = 0;
    AcquireSRWLockExclusive(&g_tkLock);
    k->Next = g_tkList;
    if (g_tkList) g_tkList->Prev = k;
    g_tkList = k;
    ReleaseSRWLockExclusive(&g_tkLock);
    InterlockedExchangeAdd64(&g_tkAll, bytes);
    if (InterlockedIncrement(&g_tkN) % 50 == 1)
        Log("texture store: %ld textures kept so far, %ld MB now, %ld MB of them in GPU memory", g_tkN, (LONG)(g_tkAll >> 20), (LONG)(g_tkIn >> 20));
    return TRUE;
}

/* Lock held. The picture stays in the section; draws already recorded keep the texture alive in DXVK. */
static void TkRelease(SWR_KEEP *k)
{
    SWR_SRV *v;
    if (!k->Res->Res) return;
    for (v = k->Views; v; v = v->Next) { if (v->Obj) IUnknown_Release(v->Obj); v->Obj = NULL; v->Made = NULL; }
    ID3D11Resource_Release(k->Res->Res);
    k->Res->Res = NULL;
    InterlockedExchangeAdd64(&g_tkIn, -(LONG64)k->Bytes);
    if (InterlockedIncrement(&g_tkOut) % 500 == 1)
        Log("texture store: %ld releases, %ld uploads, %ld MB in GPU memory", g_tkOut, g_tkMade, (LONG)(g_tkIn >> 20));
}

/* Lock held. Makes room for `need` bytes; not = the one that is about to be made. */
static void TkTrim(SWR_KEEP *not, LONG64 need, BOOL all)
{
    DWORD now = GetTickCount();
    for (;;) {
        SWR_KEEP *k, *old = NULL;
        LONG64 want = g_tkIn + need;
        if (!all && want <= ((LONG64)TK_SOFT_MB << 20)) return;
        for (k = g_tkList; k; k = k->Next)
            if (k != not && !k->Bound && k->Res->Res && (!old || (LONG)(k->Used - old->Used) < 0)) old = k;
        if (!old) return;
        if (!all && now - old->Used < TK_IDLE_MS && want <= ((LONG64)TK_HARD_MB << 20)) return;
        TkRelease(old);
    }
}

static void TkGpuIdle(SWR_DEV *d)   /* released memory is free again when the GPU is done with it */
{
    D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
    ID3D11Query *q = NULL;
    DWORD t0 = GetTickCount();
    BOOL done;
    if (FAILED(ID3D11Device_CreateQuery(d->Dev, &qd, &q))) return;
    ID3D11DeviceContext_End(d->Ctx, (ID3D11Asynchronous *)q);
    ID3D11DeviceContext_Flush(d->Ctx);
    while (ID3D11DeviceContext_GetData(d->Ctx, (ID3D11Asynchronous *)q, &done, sizeof(done), 0) == S_FALSE && GetTickCount() - t0 < 1000) Sleep(1);
    ID3D11Query_Release(q);
    Sleep(2);
}

/* Lock held, context thread. TRUE: Res is there. */
static BOOL TkMake(SWR_KEEP *k)
{
    D3D11_SUBRESOURCE_DATA few[64], *init = few;
    UINT n = k->Desc.MipLevels * k->Desc.ArraySize, s, row;
    HRESULT hr = E_OUTOFMEMORY;
    BYTE *p;
    int pass;
    if (k->Res->Res) return TRUE;
    TkTrim(k, k->Bytes, FALSE);
    if (n > 64) init = (D3D11_SUBRESOURCE_DATA *)malloc(n * sizeof(*init));
    p = init ? (BYTE *)MapViewOfFile(k->Sec, FILE_MAP_READ, 0, 0, 0) : NULL;
    if (p) {
        BYTE *q = p;
        for (s = 0; s < n; s++) {
            UINT b = TkMip(&k->Desc, s % k->Desc.MipLevels, &row);
            init[s].pSysMem = q; init[s].SysMemPitch = row; init[s].SysMemSlicePitch = b;
            q += b;
        }
        for (pass = 0; pass < 2; pass++) {
            hr = ID3D11Device_CreateTexture2D(k->Dev->Dev, &k->Desc, init, (ID3D11Texture2D **)&k->Res->Res);
            if (SUCCEEDED(hr) || pass) break;
            k->Res->Res = NULL;
            TkTrim(k, 0, TRUE);
            TkGpuIdle(k->Dev);
        }
        UnmapViewOfFile(p);
    }
    if (init != few) free(init);
    if (FAILED(hr)) {
        k->Res->Res = NULL;
        if (InterlockedIncrement(&g_tkFail) <= 20) Log("texture store: could not make %ux%u fmt %u: 0x%08lX (drawn black)", k->Desc.Width, k->Desc.Height, (UINT)k->Desc.Format, (unsigned long)hr);
        return FALSE;
    }
    InterlockedExchangeAdd64(&g_tkIn, k->Bytes);
    InterlockedIncrement(&g_tkMade);
    return TRUE;
}

static void TkView(SWR_SRV *v)   /* lock held, Res is there */
{
    SWR_KEEP *k = v->Res->Keep;
    if (v->Obj && v->Made == v->Res->Res) return;
    if (v->Obj) IUnknown_Release(v->Obj);
    v->Obj = NULL;
    v->Made = v->Res->Res;
    if (FAILED(ID3D11Device_CreateShaderResourceView(k->Dev->Dev, v->Res->Res, &v->Desc, (ID3D11ShaderResourceView **)&v->Obj))) v->Obj = NULL;
}

/* A view is set for a shader (context thread). */
static void TkUse(SWR_SRV *v)
{
    SWR_KEEP *k = v->Res->Keep;
    g_tkThread = GetCurrentThreadId();
    AcquireSRWLockExclusive(&g_tkLock);
    k->Used = GetTickCount();
    if (TkMake(k)) TkView(v);
    ReleaseSRWLockExclusive(&g_tkLock);
}

/* The slots of one stage change. All textures of the call count as bound before the first of them is made, so making one
 * never releases another one. */
static void TkBind(SWR_DEV *d, char stage, UINT start, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *hv)
{
    UINT s = stage == 'V' ? 0 : stage == 'P' ? 1 : stage == 'G' ? 2 : stage == 'H' ? 3 : stage == 'D' ? 4 : 5, i;
    SWR_KEEP **b;
    if (!d->Bound && !g_tkList) return;
    AcquireSRWLockExclusive(&g_tkLock);
    if (!d->Bound) d->Bound = (SWR_KEEP **)calloc(6 * 128, sizeof(*d->Bound));
    if (d->Bound) {
        b = d->Bound + s * 128 + start;
        for (i = 0; i < n && start + i < 128; i++) {
            SWR_SRV *v = (SWR_SRV *)hv[i].pDrvPrivate;
            SWR_KEEP *k = v && v->Res ? v->Res->Keep : NULL;
            if (k) k->Bound++;
            if (b[i]) { b[i]->Bound--; b[i]->Used = GetTickCount(); }
            b[i] = k;
        }
    }
    ReleaseSRWLockExclusive(&g_tkLock);
}

static void TkDevGone(SWR_DEV *d)
{
    UINT i;
    AcquireSRWLockExclusive(&g_tkLock);
    if (d->Bound) for (i = 0; i < 6 * 128; i++) if (d->Bound[i]) d->Bound[i]->Bound--;
    free(d->Bound);
    d->Bound = NULL;
    ReleaseSRWLockExclusive(&g_tkLock);
}

static void TkAddView(SWR_SRV *v)
{
    AcquireSRWLockExclusive(&g_tkLock);
    v->Kept = TRUE;
    v->Next = v->Res->Keep->Views;
    v->Res->Keep->Views = v;
    ReleaseSRWLockExclusive(&g_tkLock);
}

static void TkDropView(SWR_SRV *v)
{
    AcquireSRWLockExclusive(&g_tkLock);
    if (v->Kept) {
        SWR_SRV **p = &v->Res->Keep->Views;
        while (*p && *p != v) p = &(*p)->Next;
        if (*p) *p = v->Next;
        v->Kept = FALSE;
    }
    ReleaseSRWLockExclusive(&g_tkLock);
}

static void TkUnlink(SWR_KEEP *k)   /* lock held */
{
    UINT i;
    if (k->Bound && k->Dev->Bound) for (i = 0; i < 6 * 128; i++) if (k->Dev->Bound[i] == k) k->Dev->Bound[i] = NULL;
    if (k->Prev) k->Prev->Next = k->Next; else g_tkList = k->Next;
    if (k->Next) k->Next->Prev = k->Prev;
    InterlockedExchangeAdd64(&g_tkAll, -(LONG64)k->Bytes);
    if (k->Res->Res) InterlockedExchangeAdd64(&g_tkIn, -(LONG64)k->Bytes);
    k->Res->Keep = NULL;
    CloseHandle(k->Sec);
}

static void TkDestroy(SWR_RES *r)   /* Res itself is released by the caller */
{
    SWR_KEEP *k = r->Keep;
    SWR_SRV *v;
    AcquireSRWLockExclusive(&g_tkLock);
    for (v = k->Views; v; v = v->Next) { v->Res = NULL; v->Kept = FALSE; }   /* a view that outlives it keeps what it has */
    TkUnlink(k);
    ReleaseSRWLockExclusive(&g_tkLock);
    free(k);
}

/* For a copy from it (context thread). */
static void TkNeed(SWR_RES *r)
{
    AcquireSRWLockExclusive(&g_tkLock);
    r->Keep->Used = GetTickCount();
    (void)TkMake(r->Keep);
    ReleaseSRWLockExclusive(&g_tkLock);
}

/* The GPU is going to write it (context thread): a normal texture from now on. */
static void TkPin(SWR_RES *r)
{
    SWR_KEEP *k = r->Keep;
    SWR_SRV *v;
    AcquireSRWLockExclusive(&g_tkLock);
    if (TkMake(k)) {
        for (v = k->Views; v; v = v->Next) { TkView(v); v->Kept = FALSE; }
        TkUnlink(k);
        r->Counted = 1;
        TrCount(r);
        InterlockedIncrement(&g_tkPins);
        k->Res = NULL;
    }
    ReleaseSRWLockExclusive(&g_tkLock);
    if (!k->Res) free(k);
}

/* UpdateSubresource (sub already in the numbering of Res): into the section. The caller also updates Res when it is there. */
static void TkUpdate(SWR_RES *r, UINT sub, const D3D10_DDI_BOX *box, const void *data, UINT pitch)
{
    SWR_KEEP *k = r->Keep;
    UINT px, u = TkUnit((UINT)k->Desc.Format, &px), row, off = TkOffset(&k->Desc, sub, &row), n = TkMip(&k->Desc, sub % k->Desc.MipLevels, &row);
    UINT x0 = 0, x1 = row, y0 = 0, y1 = n / row, y;
    BYTE *p;
    if (sub >= k->Desc.MipLevels * k->Desc.ArraySize || !data) return;
    if (box) {
        if (box->right <= box->left || box->bottom <= box->top || box->back <= box->front) return;
        x0 = (UINT)box->left / px * u;
        x1 = ((UINT)box->right + px - 1) / px * u;
        y0 = (UINT)box->top / px;
        y1 = ((UINT)box->bottom + px - 1) / px;
        if (x1 > row) x1 = row;
        if (y1 > n / row) y1 = n / row;
        if (x0 >= x1 || y0 >= y1) return;
    }
    p = (BYTE *)MapViewOfFile(k->Sec, FILE_MAP_WRITE, 0, 0, 0);
    if (!p) { Log("texture store: update lost, no address space (%lu)", GetLastError()); return; }
    for (y = y0; y < y1; y++) memcpy(p + off + y * row + x0, (const BYTE *)data + (SIZE_T)(y - y0) * pitch, x1 - x0);
    UnmapViewOfFile(p);
}

/* Something else could not be made (out of GPU memory): give back what is not in use. TRUE = worth another try. */
static BOOL TkRoom(SWR_DEV *d)
{
    LONG64 before = g_tkIn;
    if (!g_tkList || GetCurrentThreadId() != g_tkThread) return FALSE;
    AcquireSRWLockExclusive(&g_tkLock);
    TkTrim(NULL, 0, TRUE);
    ReleaseSRWLockExclusive(&g_tkLock);
    if (g_tkIn == before) return FALSE;
    TkGpuIdle(d);
    Log("texture store: gave back %ld MB for another resource", (LONG)((before - g_tkIn) >> 20));
    return TRUE;
}
