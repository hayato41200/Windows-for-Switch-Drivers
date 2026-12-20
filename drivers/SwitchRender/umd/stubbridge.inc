/* stubbridge.inc - W7g (swrumd 0.18.0): the DDI calls real programs made that
 * were still logging stubs in W7f (Windows Terminal, Notepad, Paint):
 *   OpenResource                - a shared resource opened by another device
 *   ClearView, Discard          - D3D11.1 clears / discards
 *   SoSetTargets                - stream-output targets (mostly "unbind all")
 *   *ReadAfterWriteHazard       - hints only, nothing to do on DXVK
 *   DXGI OfferResources / ReclaimResources - memory hints, contents are kept
 *
 * OpenResource: each kernel allocation carries an id in
 * SWR_ALLOC_DATA.Reserved. W8a (swrumd 0.19.0): a 2D texture with a kernel
 * allocation is made as a DXVK shared texture, and the id is its KMT handle,
 * a switchgpu share token (bit 31 set): any device in any process opens the
 * same memory with OpenSharedResource (NVK OPAQUE_WIN32_KMT, switchgpu
 * 0.23.0). Otherwise the id is process id bits 30..22 + slot (bit 31 clear)
 * and only the creating device shares it for real; another device gets a
 * texture of the same size and format whose contents are not shared.
 * Included by dxvkbridge.inc after the RES/RTV/OBJ/DSV helpers. */

#include <d3d11_1.h>

#define SWR_SHARE_SLOTS 1024u

typedef struct SWR_SHARE {
    ID3D11Resource *Res;    /* not referenced: cleared by BrDestroyResource */
    UINT Id;
} SWR_SHARE;

static SWR_SHARE g_share[SWR_SHARE_SLOTS];
static SRWLOCK g_shareLock = SRWLOCK_INIT;
static LONG g_shareSeq;
static volatile LONG g_w7gLogs;

#define W7GLOG(...) do { if (InterlockedIncrement(&g_w7gLogs) <= 400) Log(__VA_ARGS__); } while (0)

#define SWR_SHARE_TOKEN 0x80000000u

/* Id (kept in SWR_ALLOC_DATA.Reserved) = the KMT token when there is one,
 * else pid bits 30..22, sequence 21..16, slot + 1 in 15..0. */
static UINT ShareRegister(ID3D11Resource *res, UINT token)
{
    UINT i, id = 0;
    AcquireSRWLockExclusive(&g_shareLock);
    for (i = 0; i < SWR_SHARE_SLOTS; i++) {
        if (g_share[i].Res == NULL) {
            UINT seq = (UINT)InterlockedIncrement(&g_shareSeq) & 0x3Fu;
            id = (token & SWR_SHARE_TOKEN) ? token : ((GetCurrentProcessId() & 0x1FFu) << 22) | (seq << 16) | (i + 1);
            g_share[i].Res = res;
            g_share[i].Id = id;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_shareLock);
    return id;
}

static void ShareForget(ID3D11Resource *res)
{
    UINT i;
    if (!res) return;
    AcquireSRWLockExclusive(&g_shareLock);
    for (i = 0; i < SWR_SHARE_SLOTS; i++) {
        if (g_share[i].Res == res) { g_share[i].Res = NULL; g_share[i].Id = 0; }
    }
    ReleaseSRWLockExclusive(&g_shareLock);
}

/* Returns the creator's resource with a reference, or NULL. */
static ID3D11Resource *ShareFind(UINT id)
{
    ID3D11Resource *res = NULL;
    UINT slot = id & 0xFFFFu, i;
    if (id & SWR_SHARE_TOKEN) {
        AcquireSRWLockShared(&g_shareLock);
        for (i = 0; i < SWR_SHARE_SLOTS && !res; i++) {
            if (g_share[i].Id == id && g_share[i].Res) {
                res = g_share[i].Res;
                ID3D11Resource_AddRef(res);
            }
        }
        ReleaseSRWLockShared(&g_shareLock);
        return res;
    }
    if (id == 0 || slot == 0 || slot > SWR_SHARE_SLOTS) return NULL;
    if ((id >> 22) != (GetCurrentProcessId() & 0x1FFu)) return NULL;
    AcquireSRWLockShared(&g_shareLock);
    if (g_share[slot - 1].Id == id && g_share[slot - 1].Res) {
        res = g_share[slot - 1].Res;
        ID3D11Resource_AddRef(res);
    }
    ReleaseSRWLockShared(&g_shareLock);
    return res;
}

static DXGI_FORMAT DdiToDxgiFormat(UINT f)
{
    switch (f) {
    case 32: return DXGI_FORMAT_R8G8B8A8_UNORM;
    case 22: return DXGI_FORMAT_B8G8R8X8_UNORM;
    default: return DXGI_FORMAT_B8G8R8A8_UNORM;   /* 21 and unknown */
    }
}

/* 0.28.0 (W8b3 blur): counters, written by BrStatsLog every 10 s (W7GLOG stops after 400 lines) */
static volatile LONG g_stOpen[5];      /* same device, other device (not shared), KMT ok, KMT failed, unknown creator */
static volatile LONG g_stDiscard[3];   /* resource, view whole, view with rects */
static volatile LONG g_stLast;
static int g_noDiscard = -1;

static void BrStatsLog(void)
{
    LONG now = (LONG)GetTickCount(), last = g_stLast;
    if (now - last < 10000 || InterlockedCompareExchange(&g_stLast, now, last) != last) return;
    Log("bridge stats: OpenResource same %ld, other device unshared %ld, KMT %ld, KMT failed %ld, unknown creator %ld; "
        "Discard resource %ld, view %ld, view+rects %ld%s; app sync at Flush %ld (avg %ld us); "
        "texture Map read %ld write %ld rw %ld discard %ld nooverwrite %ld, waited before Map %ld; "
        "UpdateSubresourceUP %ld (%ld KB; flags none %ld noovw %ld discard %ld), CopyResource %ld, CopyRegion %ld",
        g_stOpen[0], g_stOpen[1], g_stOpen[2], g_stOpen[3], g_stOpen[4], g_stDiscard[0], g_stDiscard[1], g_stDiscard[2],
        g_noDiscard == 1 ? " (Discard ignored: swrumd-nodiscard.txt)" : "", g_stSync, g_stSync ? g_stSyncUs / g_stSync : 0,
        g_stTexMap[1], g_stTexMap[2], g_stTexMap[3], g_stTexMap[4], g_stTexMap[5], g_stMapSync,
        g_stUpd, g_stUpdKB, g_stUpdFlags[0], g_stUpdFlags[1], g_stUpdFlags[2], g_stCopy, g_stCopyRgn);
}

static VOID APIENTRY BrOpenResource(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_OPENRESOURCE *a,
                                    D3D10DDI_HRESOURCE hResource, D3D10DDI_HRTRESOURCE hRt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_RES *r = RES(hResource);
    const SWR_ALLOC_DATA *pd = NULL;
    ID3D11Resource *src = NULL;
    ID3D11Device *srcDev = NULL;
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr = E_FAIL;
    const char *how = "none";
    (void)hRt;
    memset(r, 0, sizeof(*r));
    r->Dim = D3D10DDIRESOURCE_TEXTURE2D;
    r->Samples = 1;
    if (a->NumAllocations >= 1 && a->pOpenAllocationInfo && a->pOpenAllocationInfo[0].pPrivateDriverData &&
        a->pOpenAllocationInfo[0].PrivateDriverDataSize >= sizeof(SWR_ALLOC_DATA)) {
        pd = (const SWR_ALLOC_DATA *)a->pOpenAllocationInfo[0].pPrivateDriverData;
        if (pd->Magic != SWR_ALLOC_MAGIC) pd = NULL;
    }
    memset(&td, 0, sizeof(td));
    if (pd) src = ShareFind(pd->Reserved);
    if (src) {
        ID3D11Resource_GetDevice(src, &srcDev);
        if (srcDev == d->Dev) {
            D3D11_RESOURCE_DIMENSION dim;
            r->Res = src;           /* keeps the reference */
            ID3D11Resource_GetType(src, &dim);
            r->Dim = dim == D3D11_RESOURCE_DIMENSION_BUFFER ? D3D10DDIRESOURCE_BUFFER : D3D10DDIRESOURCE_TEXTURE2D;
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &td);
                r->Samples = td.SampleDesc.Count;
            }
            src = NULL;
            hr = S_OK;
            how = "same device (shared for real)";
            InterlockedIncrement(&g_stOpen[0]);
        } else if (!(pd->Reserved & SWR_SHARE_TOKEN)) {
            D3D11_RESOURCE_DIMENSION dim;
            ID3D11Resource_GetType(src, &dim);
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) ID3D11Texture2D_GetDesc((ID3D11Texture2D *)src, &td);
            how = "another device (copy of the description, contents not shared)";
            InterlockedIncrement(&g_stOpen[1]);
        }
        if (srcDev) ID3D11Device_Release(srcDev);
        if (src) ID3D11Resource_Release(src);
    }
    if (!r->Res && pd && (pd->Reserved & SWR_SHARE_TOKEN)) {
        /* W8a: the same memory through switchgpu, from any device / process. */
        hr = ID3D11Device_OpenSharedResource(d->Dev, (HANDLE)(UINT_PTR)pd->Reserved, &IID_ID3D11Resource, (void **)&r->Res);
        if (SUCCEEDED(hr)) {
            D3D11_RESOURCE_DIMENSION dim;
            ID3D11Resource_GetType(r->Res, &dim);
            if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
                ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
                r->Samples = td.SampleDesc.Count;
            }
            how = "KMT token (shared for real through switchgpu)";
            SpAdd(r->Res, pd->Reserved);   /* 0.38.0 */
            InterlockedIncrement(&g_stOpen[2]);
        } else {
            r->Res = NULL;
            how = "KMT token open failed, contents not shared";
            InterlockedIncrement(&g_stOpen[3]);
        }
    }
    if (!r->Res && !td.Width && pd) {
        td.Width = pd->Width ? pd->Width : 1;
        td.Height = pd->Height ? pd->Height : 1;
        td.Format = DdiToDxgiFormat(pd->Format);
        how = "unknown creator (from the allocation size and format)";
        InterlockedIncrement(&g_stOpen[4]);
    }
    if (!r->Res && td.Width) {
        td.MipLevels = td.MipLevels ? td.MipLevels : 1;
        td.ArraySize = td.ArraySize ? td.ArraySize : 1;
        if (!td.SampleDesc.Count) td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        if (!td.BindFlags) td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags = 0;
        td.MiscFlags &= (D3D11_RESOURCE_MISC_GENERATE_MIPS | D3D11_RESOURCE_MISC_TEXTURECUBE);
        hr = ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, (ID3D11Texture2D **)&r->Res);
        r->Samples = td.SampleDesc.Count;
    }
    if (strncmp(how, "same", 4) != 0 && strncmp(how, "KMT token (", 11) != 0) {
        static volatile LONG q;
        if (InterlockedIncrement(&q) <= 200) Log("bridge: OpenResource NOT SHARED: %s %ux%u fmt %u", how, td.Width, td.Height, (UINT)td.Format);
    }
    BrStatsLog();
    W7GLOG("bridge: OpenResource allocs %u id 0x%08X %ux%u fmt %u: %s -> 0x%08lX", a->NumAllocations,
           pd ? pd->Reserved : 0, td.Width, td.Height, (UINT)td.Format, how, (unsigned long)hr);
    if (FAILED(hr)) DevError(d, hr, "OpenResource");
}

/* View handle -> DXVK view (RTV / UAV / SRV / DSV), NULL for the others. */
static ID3D11View *ViewFromHandle(D3D11DDI_HANDLETYPE t, VOID *h)
{
    if (!h) return NULL;
    switch (t) {
    case D3D10DDI_HT_RENDERTARGETVIEW: return (ID3D11View *)RtvGet((SWR_RTV *)h);
    case D3D10DDI_HT_DEPTHSTENCILVIEW: return (ID3D11View *)((SWR_DSV *)h)->Dsv;
    case D3D10DDI_HT_SHADERRESOURCEVIEW:
    case D3D11DDI_HT_UNORDEREDACCESSVIEW: return (ID3D11View *)((SWR_OBJ *)h)->Obj;
    default: return NULL;
    }
}

static ID3D11DeviceContext1 *Ctx1(SWR_DEV *d)
{
    ID3D11DeviceContext1 *c1 = NULL;
    if (FAILED(ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext1, (void **)&c1))) return NULL;
    return c1;
}

static VOID APIENTRY BrClearView(D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE t, VOID *hView, const FLOAT c[4],
                                 const D3D10_DDI_RECT *rects, UINT n)
{
    SWR_DEV *d = DEV(hDevice);
    ID3D11View *v = (t == D3D10DDI_HT_RENDERTARGETVIEW || t == D3D11DDI_HT_UNORDEREDACCESSVIEW) ? ViewFromHandle(t, hView) : NULL;
    ID3D11DeviceContext1 *c1 = v ? Ctx1(d) : NULL;
    if (c1) {
        MpTouch(NULL);
        ID3D11DeviceContext1_ClearView(c1, v, c, (const D3D11_RECT *)rects, n);
        ID3D11DeviceContext1_Release(c1);
    }
    W7GLOG("bridge: ClearView type %u rects %u %.3f %.3f %.3f %.3f%s", (UINT)t, n, c[0], c[1], c[2], c[3],
           c1 ? "" : " (not done: no view)");
}

static VOID APIENTRY BrDiscard(D3D10DDI_HDEVICE hDevice, D3D11DDI_HANDLETYPE t, VOID *h, const D3D10_DDI_RECT *rects, UINT n)
{
    SWR_DEV *d = DEV(hDevice);
    ID3D11DeviceContext1 *c1;
    if (g_noDiscard < 0) g_noDiscard = TestFile("C:\\Users\\Public\\swrumd-nodiscard.txt") != INVALID_FILE_ATTRIBUTES;
    InterlockedIncrement(&g_stDiscard[t == D3D10DDI_HT_RESOURCE ? 0 : (n && rects) ? 2 : 1]);
    FtAdd('X', NULL, NULL, (LONG)t, (LONG)n, 0, 0, 0);   /* 0.48.0 */
    BrStatsLog();
    if (g_noDiscard == 1) return;   /* a hint only: ignoring it is always correct */
    c1 = Ctx1(d);
    if (!c1 || !h) { if (c1) ID3D11DeviceContext1_Release(c1); return; }
    if (t == D3D10DDI_HT_RESOURCE) {
        SWR_RES *r = (SWR_RES *)h;
        if (r->Res) ID3D11DeviceContext1_DiscardResource(c1, r->Res);
    } else {
        ID3D11View *v = ViewFromHandle(t, h);
        if (v) ID3D11DeviceContext1_DiscardView1(c1, v, (const D3D11_RECT *)rects, n);
    }
    ID3D11DeviceContext1_Release(c1);
    W7GLOG("bridge: Discard type %u rects %u", (UINT)t, n);
}

static VOID APIENTRY BrSoSetTargets(D3D10DDI_HDEVICE hDevice, UINT num, UINT clear, const D3D10DDI_HRESOURCE *res,
                                    const UINT *offs)
{
    SWR_DEV *d = DEV(hDevice);
    ID3D11Buffer *b[4] = { NULL, NULL, NULL, NULL };
    UINT o[4] = { 0, 0, 0, 0 }, i, total = num + clear;
    if (total > 4) total = 4;
    for (i = 0; i < num && i < 4; i++) {
        b[i] = res[i].pDrvPrivate ? (ID3D11Buffer *)RES(res[i])->Res : NULL;
        o[i] = offs ? offs[i] : 0;
    }
    ID3D11DeviceContext_SOSetTargets(d->Ctx, total, b, o);
    if (num) W7GLOG("bridge: SoSetTargets %u buffers (+%u cleared)", num, clear);
}

static VOID APIENTRY BrSrvHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HSHADERRESOURCEVIEW h, D3D10DDI_HRESOURCE r)
{
    (void)hDevice; (void)h; (void)r;
}

static VOID APIENTRY BrResHazard(D3D10DDI_HDEVICE hDevice, D3D10DDI_HRESOURCE r)
{
    (void)hDevice; (void)r;
}

static HRESULT APIENTRY BrDxgiOffer(DXGI_DDI_ARG_OFFERRESOURCES *a)
{
    W7GLOG("dxgi: OfferResources %u (kept)", a->Resources);
    return S_OK;
}

static HRESULT APIENTRY BrDxgiReclaim(DXGI_DDI_ARG_RECLAIMRESOURCES *a)
{
    UINT i;
    if (a->pDiscarded) for (i = 0; i < a->Resources; i++) a->pDiscarded[i] = FALSE;
    W7GLOG("dxgi: ReclaimResources %u (contents kept)", a->Resources);
    return S_OK;
}

static void StubBridgeInstall(D3DWDDM1_3DDI_DEVICEFUNCS *f, DXGI1_3_DDI_BASE_FUNCTIONS *x)
{
    f->pfnOpenResource = BrOpenResource;
    f->pfnClearView = BrClearView;
    f->pfnDiscard = BrDiscard;
    f->pfnSoSetTargets = BrSoSetTargets;
    f->pfnShaderResourceViewReadAfterWriteHazard = BrSrvHazard;
    f->pfnResourceReadAfterWriteHazard = BrResHazard;
    if (x) {
        x->pfnOfferResources = BrDxgiOffer;
        x->pfnReclaimResources = BrDxgiReclaim;
    }
}
