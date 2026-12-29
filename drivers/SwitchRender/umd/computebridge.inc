/* computebridge.inc - W6g (swrumd 0.12.0): compute, UAVs, tessellation,
 * indirect draws and the remaining copies, on DXVK.
 *
 * Hull and domain shaders get a PCSG chunk (patch constant signature) next to
 * ISGN/OSGN: DXVK sizes the per-patch interface from it and places the
 * per-vertex one after it, so HS and DS must see the same PCSG register
 * count, which the runtime's full signatures give. Tess factor system values
 * come as D3D10_SB_NAME (one per edge) and are folded to the D3D_NAME values
 * the container uses.
 *
 * UAVs are SWR_OBJ (Obj = ID3D11UnorderedAccessView), so the output merger in
 * drawbridge.inc binds them with OBJPTR. Class linkage (SetShaderWithIfaces)
 * is not supported: the shader is set without class instances.
 * Included by dxvkbridge.inc after drawbridge.inc. */

/* ---- shaders --------------------------------------------------------------- */

static UINT SbNameToD3D(UINT sv)
{
    if (sv >= 11 && sv <= 14) return 11;   /* quad edge -> D3D_NAME_FINAL_QUAD_EDGE_TESSFACTOR */
    if (sv == 15 || sv == 16) return 12;   /* quad inside */
    if (sv >= 17 && sv <= 19) return 13;   /* tri edge */
    if (sv == 20) return 14;               /* tri inside */
    if (sv == 21) return 15;               /* line detail */
    if (sv == 22) return 16;               /* line density */
    return sv;
}

/* Container with a patch constant chunk: ISGN, OSGN, PCSG, SHEX. */
static BYTE *ShBuildDxbcTess(const UINT *code, const SH_SIG *in, UINT nin, const SH_SIG *out, UINT nout, const SH_SIG *pc,
                             UINT npc, UINT *size)
{
    SH_BUF chunk[4];
    static const char *tag[4] = { "ISGN", "OSGN", "PCSG", "SHEX" };
    UINT off, i;
    SH_BUF b;
    memset(chunk, 0, sizeof(chunk));
    memset(&b, 0, sizeof(b));
    ShSigChunk(&chunk[0], in, nin);
    ShSigChunk(&chunk[1], out, nout);
    ShSigChunk(&chunk[2], pc, npc);
    ShPut(&chunk[3], code, code[1] * 4);
    off = 32 + 4 * 4;
    for (i = 0; i < 4; i++) off += 8 + chunk[i].n;
    ShPut(&b, "DXBC", 4);
    for (i = 0; i < 4; i++) ShPut32(&b, 0);
    ShPut32(&b, 1);
    ShPut32(&b, off);
    ShPut32(&b, 4);
    off = 32 + 4 * 4;
    for (i = 0; i < 4; i++) { ShPut32(&b, off); off += 8 + chunk[i].n; }
    for (i = 0; i < 4; i++) {
        ShPut(&b, tag[i], 4);
        ShPut32(&b, chunk[i].n);
        ShPut(&b, chunk[i].p, chunk[i].n);
        free(chunk[i].p);
    }
    *size = b.n;
    return b.p;
}

static void BrCreateTessShader(D3D10DDI_HDEVICE hDevice, const UINT *code, D3D10DDI_HSHADER hs,
                               const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig, UINT kind)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    SH_SIG in[64], out[64], pc[64];
    UINT nin = 0, nout = 0, npc = 0, size = 0, i;
    BYTE *dxbc;
    HRESULT hr;
    if (sig) {
        nin = ShSigFrom(in, 64, sig->pInputSignature, sig->NumInputSignatureEntries);
        nout = ShSigFrom(out, 64, sig->pOutputSignature, sig->NumOutputSignatureEntries);
        npc = ShSigFrom(pc, 64, sig->pPatchConstantSignature, sig->NumPatchConstantSignatureEntries);
    }
    for (i = 0; i < npc; i++) pc[i].SystemValue = SbNameToD3D(pc[i].SystemValue);
    dxbc = ShBuildDxbcTess(code, in, nin, out, nout, pc, npc, &size);
    o->Kind = kind;
    o->Obj = NULL;
    if (kind == 3) hr = ID3D11Device_CreateHullShader(d->Dev, dxbc, size, NULL, (ID3D11HullShader **)&o->Obj);
    else hr = ID3D11Device_CreateDomainShader(d->Dev, dxbc, size, NULL, (ID3D11DomainShader **)&o->Obj);
    Log("bridge: Create%sShader %u dwords, %u in / %u out / %u patch -> 0x%08lX", kind == 3 ? "Hull" : "Domain", code[1], nin,
        nout, npc, (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, kind == 3 ? "CreateHullShader" : "CreateDomainShader"); }
}

static VOID APIENTRY BrCreateHullShader(D3D10DDI_HDEVICE h, const UINT *code, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt,
                                        const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig)
{
    (void)rt;
    BrCreateTessShader(h, code, hs, sig, 3);
}

static VOID APIENTRY BrCreateDomainShader(D3D10DDI_HDEVICE h, const UINT *code, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt,
                                          const D3D11_1DDIARG_TESSELLATION_IO_SIGNATURES *sig)
{
    (void)rt;
    BrCreateTessShader(h, code, hs, sig, 4);
}

static VOID APIENTRY BrCreateComputeShader(D3D10DDI_HDEVICE hDevice, const UINT *code, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    UINT size = 0;
    BYTE *dxbc = ShBuildDxbc(code, NULL, 0, NULL, 0, &size);
    HRESULT hr;
    (void)rt;
    o->Kind = 5;
    o->Obj = NULL;
    hr = ID3D11Device_CreateComputeShader(d->Dev, dxbc, size, NULL, (ID3D11ComputeShader **)&o->Obj);
    Log("bridge: CreateComputeShader %u dwords -> 0x%08lX", code[1], (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateComputeShader"); }
}

static VOID APIENTRY BrHsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_HSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11HullShader), NULL, 0);
}

static VOID APIENTRY BrDsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_DSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11DomainShader), NULL, 0);
}

static VOID APIENTRY BrCsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_CSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11ComputeShader), NULL, 0);
}

#define IFACE_SETTER(Name, Plain)                                                                          \
    static VOID APIENTRY Name(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs, UINT n, const UINT *slots,          \
                              const D3D11DDIARG_POINTERDATA *ptr)                                         \
    {                                                                                                     \
        (void)slots; (void)ptr;                                                                           \
        if (n) Log("bridge: " #Name ": %u class instances ignored", n);                                   \
        Plain(h, hs);                                                                                     \
    }
IFACE_SETTER(BrVsSetShaderWithIfaces, BrVsSetShader)
IFACE_SETTER(BrPsSetShaderWithIfaces, BrPsSetShader)
IFACE_SETTER(BrGsSetShaderWithIfaces, BrGsSetShader)
IFACE_SETTER(BrHsSetShaderWithIfaces, BrHsSetShader)
IFACE_SETTER(BrDsSetShaderWithIfaces, BrDsSetShader)
IFACE_SETTER(BrCsSetShaderWithIfaces, BrCsSetShader)

#define CB_SETTER(Name, Stage)                                                                                \
    static VOID APIENTRY Name(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,          \
                              const UINT *first, const UINT *num)                                            \
    {                                                                                                        \
        CbSet(h, Stage, start, n, res, first, num);   /* 0.43.0 */                                           \
    }
CB_SETTER(BrHsSetConstantBuffers, 3)
CB_SETTER(BrDsSetConstantBuffers, 4)
CB_SETTER(BrCsSetConstantBuffers, 5)

#define SAMP_SETTER(Name, Call)                                                                  \
    static VOID APIENTRY Name(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSAMPLER *hs) \
    {                                                                                            \
        ID3D11SamplerState *s[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];                            \
        if (n > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) n = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT; \
        SampArray(s, n, hs);                                                                     \
        Call(DEV(h)->Ctx, start, n, s);                                                          \
    }
SAMP_SETTER(BrHsSetSamplers, ID3D11DeviceContext_HSSetSamplers)
SAMP_SETTER(BrDsSetSamplers, ID3D11DeviceContext_DSSetSamplers)
SAMP_SETTER(BrCsSetSamplers, ID3D11DeviceContext_CSSetSamplers)

SRV_SETTER(BrHsSetShaderResources, ID3D11DeviceContext_HSSetShaderResources)
SRV_SETTER(BrDsSetShaderResources, ID3D11DeviceContext_DSSetShaderResources)
SRV_SETTER(BrCsSetShaderResources, ID3D11DeviceContext_CSSetShaderResources)

/* ---- unordered access views ----------------------------------------------- */

static VOID APIENTRY BrCreateUnorderedAccessView(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATEUNORDEREDACCESSVIEW *a,
                                                 D3D11DDI_HUNORDEREDACCESSVIEW hv, D3D11DDI_HRTUNORDEREDACCESSVIEW rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = (SWR_OBJ *)hv.pDrvPrivate;
    SWR_RES *r = RES(a->hDrvResource);
    D3D11_UNORDERED_ACCESS_VIEW_DESC vd;
    HRESULT hr = E_NOTIMPL;
    (void)rt;
    o->Obj = NULL;
    o->Kind = 6;
    memset(&vd, 0, sizeof(vd));
    vd.Format = a->Format;
    switch (a->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
    case D3D11DDIRESOURCE_BUFFEREX:
        vd.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
        vd.Buffer.FirstElement = a->Buffer.FirstElement;
        vd.Buffer.NumElements = a->Buffer.NumElements;
        vd.Buffer.Flags = a->Buffer.Flags & (D3D11_BUFFER_UAV_FLAG_RAW | D3D11_BUFFER_UAV_FLAG_APPEND | D3D11_BUFFER_UAV_FLAG_COUNTER);
        break;
    case D3D10DDIRESOURCE_TEXTURE1D:
        if (a->Tex1D.ArraySize == 1 && a->Tex1D.FirstArraySlice == 0) {
            vd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE1D;
            vd.Texture1D.MipSlice = a->Tex1D.MipSlice;
        } else {
            vd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE1DARRAY;
            vd.Texture1DArray.MipSlice = a->Tex1D.MipSlice;
            vd.Texture1DArray.FirstArraySlice = a->Tex1D.FirstArraySlice;
            vd.Texture1DArray.ArraySize = a->Tex1D.ArraySize;
        }
        break;
    case D3D10DDIRESOURCE_TEXTURE2D:
    case D3D10DDIRESOURCE_TEXTURECUBE:
        if (a->Tex2D.ArraySize == 1 && a->Tex2D.FirstArraySlice == 0 && r && r->Dim != D3D10DDIRESOURCE_TEXTURECUBE) {
            vd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
            vd.Texture2D.MipSlice = a->Tex2D.MipSlice;
        } else {
            vd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
            vd.Texture2DArray.MipSlice = a->Tex2D.MipSlice;
            vd.Texture2DArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
            vd.Texture2DArray.ArraySize = a->Tex2D.ArraySize;
        }
        break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        vd.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
        vd.Texture3D.MipSlice = a->Tex3D.MipSlice;
        vd.Texture3D.FirstWSlice = a->Tex3D.FirstW;
        vd.Texture3D.WSize = a->Tex3D.WSize;
        break;
    default:
        vd.ViewDimension = D3D11_UAV_DIMENSION_UNKNOWN;
    }
    if (r && r->Res && vd.ViewDimension != D3D11_UAV_DIMENSION_UNKNOWN)
        hr = ID3D11Device_CreateUnorderedAccessView(d->Dev, r->Res, &vd, (ID3D11UnorderedAccessView **)&o->Obj);
    Log("bridge: CreateUnorderedAccessView dim %u fmt %u -> view dim %u -> 0x%08lX", (UINT)a->ResourceDimension, (UINT)a->Format,
        (UINT)vd.ViewDimension, (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateUnorderedAccessView"); }
}

static VOID APIENTRY BrDestroyUnorderedAccessView(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hv)
{
    SWR_OBJ *o = (SWR_OBJ *)hv.pDrvPrivate;
    (void)h;
    if (o->Obj) IUnknown_Release(o->Obj);
    o->Obj = NULL;
}

#define UAVPTR(h) ((h).pDrvPrivate ? (ID3D11UnorderedAccessView *)((SWR_OBJ *)(h).pDrvPrivate)->Obj : NULL)

static VOID APIENTRY BrClearUavUint(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hv, const UINT v[4])
{
    ID3D11UnorderedAccessView *u = UAVPTR(hv);
    if (u) ID3D11DeviceContext_ClearUnorderedAccessViewUint(DEV(h)->Ctx, u, v);
    Log("bridge: ClearUnorderedAccessViewUint %u %u %u %u%s", v[0], v[1], v[2], v[3], u ? "" : " (no view)");
}

static VOID APIENTRY BrClearUavFloat(D3D10DDI_HDEVICE h, D3D11DDI_HUNORDEREDACCESSVIEW hv, const FLOAT v[4])
{
    ID3D11UnorderedAccessView *u = UAVPTR(hv);
    if (u) ID3D11DeviceContext_ClearUnorderedAccessViewFloat(DEV(h)->Ctx, u, v);
    Log("bridge: ClearUnorderedAccessViewFloat %.3f %.3f %.3f %.3f%s", v[0], v[1], v[2], v[3], u ? "" : " (no view)");
}

static VOID APIENTRY BrCsSetUnorderedAccessViews(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D11DDI_HUNORDEREDACCESSVIEW *hv,
                                                 const UINT *counts)
{
    ID3D11UnorderedAccessView *u[D3D11_1_UAV_SLOT_COUNT];
    UINT i;
    if (start >= D3D11_1_UAV_SLOT_COUNT) return;
    if (n > D3D11_1_UAV_SLOT_COUNT - start) n = D3D11_1_UAV_SLOT_COUNT - start;
    for (i = 0; i < n; i++) u[i] = UAVPTR(hv[i]);
    ID3D11DeviceContext_CSSetUnorderedAccessViews(DEV(h)->Ctx, start, n, u, counts);
}

/* ---- dispatch, indirect draws, copies -------------------------------------- */

static LONG g_dispatchLogs;

static VOID APIENTRY BrDispatch(D3D10DDI_HDEVICE h, UINT x, UINT y, UINT z)
{
    if (InterlockedIncrement(&g_dispatchLogs) <= 20) Log("bridge: Dispatch %u x %u x %u", x, y, z);
    ID3D11DeviceContext_Dispatch(DEV(h)->Ctx, x, y, z);
}

#define BUFPTR(h) ((h).pDrvPrivate ? (ID3D11Buffer *)RES(h)->Res : NULL)

static VOID APIENTRY BrDispatchIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE args, UINT off)
{
    if (InterlockedIncrement(&g_dispatchLogs) <= 20) Log("bridge: DispatchIndirect offset %u", off);
    if (BUFPTR(args)) ID3D11DeviceContext_DispatchIndirect(DEV(h)->Ctx, BUFPTR(args), off);
}

static VOID APIENTRY BrDrawInstancedIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE args, UINT off)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: DrawInstancedIndirect offset %u", off);
    if (BUFPTR(args)) ID3D11DeviceContext_DrawInstancedIndirect(DEV(h)->Ctx, BUFPTR(args), off);
}

static VOID APIENTRY BrDrawIndexedInstancedIndirect(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE args, UINT off)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: DrawIndexedInstancedIndirect offset %u", off);
    if (BUFPTR(args)) ID3D11DeviceContext_DrawIndexedInstancedIndirect(DEV(h)->Ctx, BUFPTR(args), off);
}

static VOID APIENTRY BrCopyStructureCount(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE dst, UINT off, D3D11DDI_HUNORDEREDACCESSVIEW hv)
{
    ID3D11UnorderedAccessView *u = UAVPTR(hv);
    if (BUFPTR(dst) && u) ID3D11DeviceContext_CopyStructureCount(DEV(h)->Ctx, BUFPTR(dst), off, u);
}

static VOID APIENTRY BrGenMips(D3D10DDI_HDEVICE h, D3D10DDI_HSHADERRESOURCEVIEW hv)
{
    ID3D11ShaderResourceView *v = OBJPTR(hv, ID3D11ShaderResourceView);
    if (v) ID3D11DeviceContext_GenerateMips(DEV(h)->Ctx, v);
    Log("bridge: GenMips%s", v ? "" : " (no view)");
}

static LONG g_copyLogs;

static VOID APIENTRY BrResourceCopyRegion(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hDst, UINT dstSub, UINT x, UINT y, UINT z,
                                          D3D10DDI_HRESOURCE hSrc, UINT srcSub, const D3D10_DDI_BOX *box, UINT flags)
{
    SWR_RES *dst = RES(hDst), *src = RES(hSrc);
    (void)flags;   /* 11.1 copy flags (no overwrite / discard): hints only */
    InterlockedIncrement(&g_stCopyRgn);
    if (InterlockedIncrement(&g_copyLogs) <= 20)
        Log("bridge: ResourceCopyRegion dst sub %u at %u,%u,%u src sub %u%s", dstSub, x, y, z, srcSub, box ? " (box)" : "");
    if (dst->Keep) TkPin(dst);   /* 0.66.0; first, it may push src out */
    if (src->Keep) TkNeed(src);
    FtAdd('C', dst->Res, src->Res, (LONG)x, (LONG)y, box ? (LONG)(box->right - box->left) : -1, box ? (LONG)(box->bottom - box->top) : -1, box ? ((box->left << 16) | (box->top & 0xFFFF)) : 0xFFFFFFFFu);   /* 0.46.4: N = source box origin */
    if ((dst->Drop && !TrSub(dst, &dstSub)) || (src->Drop && !TrSub(src, &srcSub))) {   /* 0.65.0 */
        if (dst->Drop == 0) TrLost("CopyRegion from a mip that is not there");
        return;
    }
    if (dst->Res && src->Res)
        ID3D11DeviceContext_CopySubresourceRegion(DEV(h)->Ctx, dst->Res, dstSub, x, y, z, src->Res, srcSub, (const D3D11_BOX *)box);
}

static VOID APIENTRY BrSetResourceMinLOD(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hr_, FLOAT lod)
{
    SWR_RES *r = RES(hr_);
    if (r->Keep) TkPin(r);   /* 0.66.0: DXVK holds the value */
    if (r->Res) ID3D11DeviceContext_SetResourceMinLOD(DEV(h)->Ctx, r->Res, lod > r->Drop ? lod - r->Drop : 0.0f);
}

static void ComputeBridgeInstall(D3DWDDM1_3DDI_DEVICEFUNCS *f)
{
    f->pfnCreateHullShader = BrCreateHullShader;
    f->pfnCreateDomainShader = BrCreateDomainShader;
    f->pfnCreateComputeShader = BrCreateComputeShader;
    f->pfnHsSetShader = BrHsSetShader;
    f->pfnDsSetShader = BrDsSetShader;
    f->pfnCsSetShader = BrCsSetShader;
    f->pfnVsSetShaderWithIfaces = BrVsSetShaderWithIfaces;
    f->pfnPsSetShaderWithIfaces = BrPsSetShaderWithIfaces;
    f->pfnGsSetShaderWithIfaces = BrGsSetShaderWithIfaces;
    f->pfnHsSetShaderWithIfaces = BrHsSetShaderWithIfaces;
    f->pfnDsSetShaderWithIfaces = BrDsSetShaderWithIfaces;
    f->pfnCsSetShaderWithIfaces = BrCsSetShaderWithIfaces;
    f->pfnHsSetConstantBuffers = BrHsSetConstantBuffers;
    f->pfnDsSetConstantBuffers = BrDsSetConstantBuffers;
    f->pfnCsSetConstantBuffers = BrCsSetConstantBuffers;
    f->pfnHsSetSamplers = BrHsSetSamplers;
    f->pfnDsSetSamplers = BrDsSetSamplers;
    f->pfnCsSetSamplers = BrCsSetSamplers;
    f->pfnHsSetShaderResources = BrHsSetShaderResources;
    f->pfnDsSetShaderResources = BrDsSetShaderResources;
    f->pfnCsSetShaderResources = BrCsSetShaderResources;
    f->pfnCreateUnorderedAccessView = BrCreateUnorderedAccessView;
    f->pfnDestroyUnorderedAccessView = BrDestroyUnorderedAccessView;
    f->pfnClearUnorderedAccessViewUint = BrClearUavUint;
    f->pfnClearUnorderedAccessViewFloat = BrClearUavFloat;
    f->pfnCsSetUnorderedAccessViews = BrCsSetUnorderedAccessViews;
    f->pfnDispatch = BrDispatch;
    f->pfnDispatchIndirect = BrDispatchIndirect;
    f->pfnDrawInstancedIndirect = BrDrawInstancedIndirect;
    f->pfnDrawIndexedInstancedIndirect = BrDrawIndexedInstancedIndirect;
    f->pfnCopyStructureCount = BrCopyStructureCount;
    f->pfnGenMips = BrGenMips;
    f->pfnResourceCopyRegion = BrResourceCopyRegion;
    f->pfnResourceConvertRegion = BrResourceCopyRegion;
    f->pfnResourceConvert = f->pfnResourceCopy;   /* set by BridgeCreateDevice first */
    f->pfnSetResourceMinLOD = BrSetResourceMinLOD;
}
