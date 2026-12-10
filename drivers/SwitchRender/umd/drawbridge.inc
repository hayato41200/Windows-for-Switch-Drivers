/* drawbridge.inc - W6e (swrumd 0.10.0): what a triangle needs, on DXVK.
 *
 * Shaders: the runtime hands the UMD the bare token stream (the SHDR/SHEX
 * chunk body: version token, length in DWORDs, instructions) plus the input
 * and output signatures as register/mask/system-value entries without names.
 * DXVK wants a DXBC container, so ShBuildDxbc() wraps the tokens into one
 * with ISGN/OSGN chunks made from the entries. DXVK links stages and vertex
 * inputs by register, so every entry is named TEXCOORD<register>; the
 * element layout uses the same names (InputRegister -> SemanticIndex) and is
 * created against a container that only has an ISGN chunk.
 *
 * States (blend, depth-stencil, rasterizer, sampler), input assembler,
 * VS/PS, constant buffers, render targets, viewports, scissors, draws and
 * UpdateSubresourceUP go straight to the matching ID3D11 calls: the DDI
 * enums and structs use the D3D11 values. Included by dxvkbridge.inc. */

typedef struct SWR_OBJ {
    IUnknown *Obj;      /* the DXVK object (shader, layout, state) */
    UINT Kind;          /* shaders: 0 VS, 1 PS */
} SWR_OBJ;

#define OBJ(h) ((SWR_OBJ *)(h).pDrvPrivate)
#define OBJPTR(h, T) ((h).pDrvPrivate ? (T *)OBJ(h)->Obj : NULL)

/* ---- DXBC container ------------------------------------------------------ */

typedef struct SH_BUF {
    BYTE *p;
    UINT n, cap;
} SH_BUF;

static void ShPut(SH_BUF *b, const void *src, UINT len)
{
    if (b->n + len > b->cap) {
        UINT cap = b->cap ? b->cap * 2 : 1024;
        while (cap < b->n + len) cap *= 2;
        b->p = (BYTE *)realloc(b->p, cap);
        b->cap = cap;
    }
    memcpy(b->p + b->n, src, len);
    b->n += len;
}

static void ShPut32(SH_BUF *b, UINT v) { ShPut(b, &v, 4); }

/* One ISGN/OSGN chunk body. Entry: name offset, semantic index, system value,
 * component type, register, mask (byte 0) | read/write mask (byte 1). */
typedef struct SH_SIG {
    UINT SystemValue, Register, Mask, Type;
} SH_SIG;

static void ShSigChunk(SH_BUF *b, const SH_SIG *e, UINT n)
{
    static const char name[] = "TEXCOORD";
    UINT nameOff = 8 + n * 24, i;
    ShPut32(b, n);
    ShPut32(b, 8);
    for (i = 0; i < n; i++) {
        ShPut32(b, nameOff);
        ShPut32(b, e[i].Register);
        ShPut32(b, e[i].SystemValue);
        ShPut32(b, e[i].Type);
        ShPut32(b, e[i].Register);
        ShPut32(b, (e[i].Mask & 0xF) | ((e[i].Mask & 0xF) << 8));
    }
    ShPut(b, name, sizeof(name));
    while (b->n & 3) ShPut(b, "", 1);
}

static UINT ShSigFrom(SH_SIG *out, UINT max, const D3D11_1DDIARG_SIGNATURE_ENTRY2 *e, UINT n)
{
    UINT i, k = 0;
    for (i = 0; i < n && k < max; i++) {
        out[k].SystemValue = (UINT)e[i].SystemValue;
        out[k].Register = e[i].Register;
        out[k].Mask = e[i].Mask;
        out[k].Type = e[i].RegisterComponentType ? (UINT)e[i].RegisterComponentType : 3u;   /* unknown -> float */
        k++;
    }
    return k;
}

/* Container: header (32 bytes + chunk offsets), then each chunk (tag, size, body).
 * code == NULL: only the input signature (for CreateInputLayout). */
static BYTE *ShBuildDxbc(const UINT *code, const SH_SIG *in, UINT nin, const SH_SIG *out, UINT nout, UINT *size)
{
    SH_BUF chunk[3];
    const char *tag[3];
    UINT nchunk = 0, off, i;
    SH_BUF b;
    memset(chunk, 0, sizeof(chunk));
    memset(&b, 0, sizeof(b));
    tag[nchunk] = "ISGN"; ShSigChunk(&chunk[nchunk++], in, nin);
    if (code) {
        tag[nchunk] = "OSGN"; ShSigChunk(&chunk[nchunk++], out, nout);
        tag[nchunk] = ((code[0] >> 4) & 0xF) >= 5 ? "SHEX" : "SHDR";
        ShPut(&chunk[nchunk++], code, code[1] * 4);
    }
    off = 32 + nchunk * 4;
    for (i = 0; i < nchunk; i++) off += 8 + chunk[i].n;
    ShPut(&b, "DXBC", 4);
    for (i = 0; i < 4; i++) ShPut32(&b, 0);   /* checksum: DXVK does not check it */
    ShPut32(&b, 1);
    ShPut32(&b, off);
    ShPut32(&b, nchunk);
    off = 32 + nchunk * 4;
    for (i = 0; i < nchunk; i++) { ShPut32(&b, off); off += 8 + chunk[i].n; }
    for (i = 0; i < nchunk; i++) {
        ShPut(&b, tag[i], 4);
        ShPut32(&b, chunk[i].n);
        ShPut(&b, chunk[i].p, chunk[i].n);
        free(chunk[i].p);
    }
    *size = b.n;
    return b.p;
}

/* ---- shaders --------------------------------------------------------------- */

static void BrCreateShader(D3D10DDI_HDEVICE hDevice, const UINT *code, D3D10DDI_HSHADER hShader,
                           const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig, UINT kind)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hShader);
    SH_SIG in[64], out[64];
    UINT nin = sig ? ShSigFrom(in, 64, sig->pInputSignature, sig->NumInputSignatureEntries) : 0;
    UINT nout = sig ? ShSigFrom(out, 64, sig->pOutputSignature, sig->NumOutputSignatureEntries) : 0;
    UINT size = 0;
    BYTE *dxbc = ShBuildDxbc(code, in, nin, out, nout, &size);
    HRESULT hr;
    o->Obj = NULL;
    o->Kind = kind;
    if (kind == 0) hr = ID3D11Device_CreateVertexShader(d->Dev, dxbc, size, NULL, (ID3D11VertexShader **)&o->Obj);
    else hr = ID3D11Device_CreatePixelShader(d->Dev, dxbc, size, NULL, (ID3D11PixelShader **)&o->Obj);
    Log("bridge: Create%sShader version 0x%08X %u dwords, %u in / %u out -> 0x%08lX", kind ? "Pixel" : "Vertex", code[0],
        code[1], nin, nout, (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) DevError(d, hr, "CreateShader");
}

static VOID APIENTRY BrCreateVertexShader(D3D10DDI_HDEVICE h, const UINT *code, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt,
                                          const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    (void)rt;
    BrCreateShader(h, code, hs, sig, 0);
}

static VOID APIENTRY BrCreatePixelShader(D3D10DDI_HDEVICE h, const UINT *code, D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt,
                                         const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    (void)rt;
    BrCreateShader(h, code, hs, sig, 1);
}

/* Shaders, layouts and states: release the DXVK object. */
static VOID APIENTRY BrDestroyObj(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER ho)
{
    SWR_OBJ *o = OBJ(ho);
    (void)h;
    if (o->Obj) IUnknown_Release(o->Obj);
    o->Obj = NULL;
}

static VOID APIENTRY BrVsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_VSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11VertexShader), NULL, 0);
}

static VOID APIENTRY BrPsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_PSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11PixelShader), NULL, 0);
}

/* ---- input assembler ------------------------------------------------------- */

static VOID APIENTRY BrCreateElementLayout(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEELEMENTLAYOUT *a,
                                           D3D10DDI_HELEMENTLAYOUT hl, D3D10DDI_HRTELEMENTLAYOUT rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hl);
    D3D11_INPUT_ELEMENT_DESC el[32];
    SH_SIG sig[32];
    UINT n = a->NumElements < 32 ? a->NumElements : 32, nsig = 0, i, k, size = 0;
    BYTE *dxbc;
    HRESULT hr;
    (void)rt;
    o->Obj = NULL;
    for (i = 0; i < n; i++) {
        const D3D10DDIARG_INPUT_ELEMENT_DESC *e = &a->pVertexElements[i];
        el[i].SemanticName = "TEXCOORD";
        el[i].SemanticIndex = e->InputRegister;
        el[i].Format = e->Format;
        el[i].InputSlot = e->InputSlot;
        el[i].AlignedByteOffset = e->AlignedByteOffset;
        el[i].InputSlotClass = (D3D11_INPUT_CLASSIFICATION)e->InputSlotClass;
        el[i].InstanceDataStepRate = e->InstanceDataStepRate;
        for (k = 0; k < nsig && sig[k].Register != e->InputRegister; k++) {}
        if (k == nsig) { sig[nsig].SystemValue = 0; sig[nsig].Register = e->InputRegister; sig[nsig].Mask = 0xF; sig[nsig].Type = 3; nsig++; }
    }
    dxbc = ShBuildDxbc(NULL, sig, nsig, NULL, 0, &size);
    hr = ID3D11Device_CreateInputLayout(d->Dev, el, n, dxbc, size, (ID3D11InputLayout **)&o->Obj);
    free(dxbc);
    Log("bridge: CreateElementLayout %u elements -> 0x%08lX", n, (unsigned long)hr);
    if (FAILED(hr)) DevError(d, hr, "CreateElementLayout");
}

static VOID APIENTRY BrIaSetInputLayout(D3D10DDI_HDEVICE h, D3D10DDI_HELEMENTLAYOUT hl)
{
    ID3D11DeviceContext_IASetInputLayout(DEV(h)->Ctx, OBJPTR(hl, ID3D11InputLayout));
}

static VOID APIENTRY BrIaSetVertexBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                          const UINT *strides, const UINT *offsets)
{
    ID3D11Buffer *b[D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT];
    UINT i;
    if (n > D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT) n = D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;
    for (i = 0; i < n; i++) b[i] = res[i].pDrvPrivate ? (ID3D11Buffer *)RES(res[i])->Res : NULL;
    ID3D11DeviceContext_IASetVertexBuffers(DEV(h)->Ctx, start, n, b, strides, offsets);
}

static VOID APIENTRY BrIaSetIndexBuffer(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE res, DXGI_FORMAT fmt, UINT offset)
{
    ID3D11DeviceContext_IASetIndexBuffer(DEV(h)->Ctx, res.pDrvPrivate ? (ID3D11Buffer *)RES(res)->Res : NULL, fmt, offset);
}

static VOID APIENTRY BrIaSetTopology(D3D10DDI_HDEVICE h, D3D10_DDI_PRIMITIVE_TOPOLOGY t)
{
    ID3D11DeviceContext_IASetPrimitiveTopology(DEV(h)->Ctx, (D3D11_PRIMITIVE_TOPOLOGY)t);
}

/* ---- constant buffers, samplers -------------------------------------------- */

static void CbArray(ID3D11Buffer **b, UINT n, const D3D10DDI_HRESOURCE *res)
{
    UINT i;
    for (i = 0; i < n; i++) b[i] = res[i].pDrvPrivate ? (ID3D11Buffer *)RES(res[i])->Res : NULL;
}

static VOID APIENTRY BrVsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    ID3D11Buffer *b[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    (void)first; (void)num;   /* constant buffer offsets (11.1): not used yet */
    if (n > D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) n = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    CbArray(b, n, res);
    ID3D11DeviceContext_VSSetConstantBuffers(DEV(h)->Ctx, start, n, b);
}

static VOID APIENTRY BrPsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    ID3D11Buffer *b[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    (void)first; (void)num;
    if (n > D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) n = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    CbArray(b, n, res);
    ID3D11DeviceContext_PSSetConstantBuffers(DEV(h)->Ctx, start, n, b);
}

static VOID APIENTRY BrCreateSampler(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_SAMPLER_DESC *a, D3D10DDI_HSAMPLER hs,
                                     D3D10DDI_HRTSAMPLER rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    D3D11_SAMPLER_DESC sd;
    HRESULT hr;
    (void)rt;
    _Static_assert(sizeof(D3D11_SAMPLER_DESC) == sizeof(D3D10_DDI_SAMPLER_DESC), "same layout");
    memcpy(&sd, a, sizeof(sd));
    hr = ID3D11Device_CreateSamplerState(d->Dev, &sd, (ID3D11SamplerState **)&o->Obj);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateSampler"); }
}

static void SampArray(ID3D11SamplerState **s, UINT n, const D3D10DDI_HSAMPLER *hs)
{
    UINT i;
    for (i = 0; i < n; i++) s[i] = OBJPTR(hs[i], ID3D11SamplerState);
}

static VOID APIENTRY BrVsSetSamplers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSAMPLER *hs)
{
    ID3D11SamplerState *s[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    if (n > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) n = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
    SampArray(s, n, hs);
    ID3D11DeviceContext_VSSetSamplers(DEV(h)->Ctx, start, n, s);
}

static VOID APIENTRY BrPsSetSamplers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSAMPLER *hs)
{
    ID3D11SamplerState *s[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    if (n > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) n = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
    SampArray(s, n, hs);
    ID3D11DeviceContext_PSSetSamplers(DEV(h)->Ctx, start, n, s);
}

/* ---- states ---------------------------------------------------------------- */

static VOID APIENTRY BrCreateBlendState(D3D10DDI_HDEVICE hDevice, const D3D11_1_DDI_BLEND_DESC *a, D3D10DDI_HBLENDSTATE hb,
                                        D3D10DDI_HRTBLENDSTATE rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hb);
    D3D11_BLEND_DESC bd;
    HRESULT hr;
    UINT i;
    (void)rt;
    memset(&bd, 0, sizeof(bd));
    bd.AlphaToCoverageEnable = a->AlphaToCoverageEnable;
    bd.IndependentBlendEnable = a->IndependentBlendEnable;
    for (i = 0; i < 8; i++) {
        const D3D11_1_DDI_RENDER_TARGET_BLEND_DESC *s = &a->RenderTarget[i];
        bd.RenderTarget[i].BlendEnable = s->BlendEnable;
        bd.RenderTarget[i].SrcBlend = (D3D11_BLEND)s->SrcBlend;
        bd.RenderTarget[i].DestBlend = (D3D11_BLEND)s->DestBlend;
        bd.RenderTarget[i].BlendOp = (D3D11_BLEND_OP)s->BlendOp;
        bd.RenderTarget[i].SrcBlendAlpha = (D3D11_BLEND)s->SrcBlendAlpha;
        bd.RenderTarget[i].DestBlendAlpha = (D3D11_BLEND)s->DestBlendAlpha;
        bd.RenderTarget[i].BlendOpAlpha = (D3D11_BLEND_OP)s->BlendOpAlpha;
        bd.RenderTarget[i].RenderTargetWriteMask = s->RenderTargetWriteMask;   /* logic ops: not yet */
    }
    hr = ID3D11Device_CreateBlendState(d->Dev, &bd, (ID3D11BlendState **)&o->Obj);
    Log("bridge: CreateBlendState blend %d mask 0x%X -> 0x%08lX", a->RenderTarget[0].BlendEnable,
        a->RenderTarget[0].RenderTargetWriteMask, (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateBlendState"); }
}

static VOID APIENTRY BrSetBlendState(D3D10DDI_HDEVICE h, D3D10DDI_HBLENDSTATE hb, const FLOAT factor[4], UINT mask)
{
    ID3D11DeviceContext_OMSetBlendState(DEV(h)->Ctx, OBJPTR(hb, ID3D11BlendState), factor, mask);
}

static VOID APIENTRY BrCreateDepthStencilState(D3D10DDI_HDEVICE hDevice, const D3D10_DDI_DEPTH_STENCIL_DESC *a,
                                               D3D10DDI_HDEPTHSTENCILSTATE hs, D3D10DDI_HRTDEPTHSTENCILSTATE rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    D3D11_DEPTH_STENCIL_DESC dd;
    HRESULT hr;
    (void)rt;
    dd.DepthEnable = a->DepthEnable;
    dd.DepthWriteMask = (D3D11_DEPTH_WRITE_MASK)a->DepthWriteMask;
    dd.DepthFunc = (D3D11_COMPARISON_FUNC)a->DepthFunc;
    dd.StencilEnable = a->StencilEnable;
    dd.StencilReadMask = a->StencilReadMask;
    dd.StencilWriteMask = a->StencilWriteMask;
    _Static_assert(sizeof(D3D11_DEPTH_STENCILOP_DESC) == sizeof(D3D10_DDI_DEPTH_STENCILOP_DESC), "same layout");
    memcpy(&dd.FrontFace, &a->FrontFace, sizeof(dd.FrontFace));
    memcpy(&dd.BackFace, &a->BackFace, sizeof(dd.BackFace));
    hr = ID3D11Device_CreateDepthStencilState(d->Dev, &dd, (ID3D11DepthStencilState **)&o->Obj);
    Log("bridge: CreateDepthStencilState depth %d -> 0x%08lX", a->DepthEnable, (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateDepthStencilState"); }
}

static VOID APIENTRY BrSetDepthStencilState(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILSTATE hs, UINT ref)
{
    ID3D11DeviceContext_OMSetDepthStencilState(DEV(h)->Ctx, OBJPTR(hs, ID3D11DepthStencilState), ref);
}

static VOID APIENTRY BrCreateRasterizerState(D3D10DDI_HDEVICE hDevice, const D3D11_1_DDI_RASTERIZER_DESC *a,
                                             D3D10DDI_HRASTERIZERSTATE hs, D3D10DDI_HRTRASTERIZERSTATE rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    D3D11_RASTERIZER_DESC rd;
    HRESULT hr;
    (void)rt;
    rd.FillMode = (D3D11_FILL_MODE)a->FillMode;
    rd.CullMode = (D3D11_CULL_MODE)a->CullMode;
    rd.FrontCounterClockwise = a->FrontCounterClockwise;
    rd.DepthBias = a->DepthBias;
    rd.DepthBiasClamp = a->DepthBiasClamp;
    rd.SlopeScaledDepthBias = a->SlopeScaledDepthBias;
    rd.DepthClipEnable = a->DepthClipEnable;
    rd.ScissorEnable = a->ScissorEnable;
    rd.MultisampleEnable = a->MultisampleEnable;
    rd.AntialiasedLineEnable = a->AntialiasedLineEnable;
    hr = ID3D11Device_CreateRasterizerState(d->Dev, &rd, (ID3D11RasterizerState **)&o->Obj);
    Log("bridge: CreateRasterizerState fill %u cull %u -> 0x%08lX", (UINT)a->FillMode, (UINT)a->CullMode, (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateRasterizerState"); }
}

static VOID APIENTRY BrSetRasterizerState(D3D10DDI_HDEVICE h, D3D10DDI_HRASTERIZERSTATE hs)
{
    ID3D11DeviceContext_RSSetState(DEV(h)->Ctx, OBJPTR(hs, ID3D11RasterizerState));
}

/* ---- output merger, viewports ---------------------------------------------- */

static VOID APIENTRY BrSetRenderTargets(D3D10DDI_HDEVICE h, const D3D10DDI_HRENDERTARGETVIEW *rtv, UINT n, UINT clear,
                                        D3D10DDI_HDEPTHSTENCILVIEW dsv, const D3D11DDI_HUNORDEREDACCESSVIEW *uav,
                                        const UINT *uavInit, UINT uavStart, UINT nUav, UINT uavRangeStart, UINT uavRangeSize)
{
    ID3D11RenderTargetView *v[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
    ID3D11UnorderedAccessView *u[D3D11_1_UAV_SLOT_COUNT];
    UINT i;
    static LONG uavLogs;
    (void)clear;
    if (n > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) n = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    for (i = 0; i < n; i++) v[i] = rtv[i].pDrvPrivate ? RtvGet(RTV(rtv[i])) : NULL;
    if (nUav > D3D11_1_UAV_SLOT_COUNT) nUav = D3D11_1_UAV_SLOT_COUNT;
    for (i = 0; i < nUav; i++) u[i] = uav[i].pDrvPrivate ? (ID3D11UnorderedAccessView *)((SWR_OBJ *)uav[i].pDrvPrivate)->Obj : NULL;
    /* W6g: pixel shader UAVs. No UAV in the call and an empty changed range =
     * the UAVs did not change (D3D11 OMSetRenderTargets): keep them. DXVK binds
     * [uavStart, uavStart + nUav) and unbinds the rest, as D3D11 does. */
    if (InterlockedIncrement(&uavLogs) <= 10 && (nUav || uavRangeSize))
        Log("bridge: SetRenderTargets %u RTVs, UAVs start %u count %u range %u+%u", n, uavStart, nUav, uavRangeStart, uavRangeSize);
    ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews(DEV(h)->Ctx, n, v,
        dsv.pDrvPrivate ? ((ID3D11DepthStencilView **)dsv.pDrvPrivate)[0] : NULL,   /* SWR_DSV starts with the view */
        uavStart, (nUav || uavRangeSize) ? nUav : D3D11_KEEP_UNORDERED_ACCESS_VIEWS, u, uavInit);
}

static VOID APIENTRY BrSetViewports(D3D10DDI_HDEVICE h, UINT n, UINT clear, const D3D10_DDI_VIEWPORT *vp)
{
    _Static_assert(sizeof(D3D11_VIEWPORT) == sizeof(D3D10_DDI_VIEWPORT), "same layout");
    (void)clear;
    ID3D11DeviceContext_RSSetViewports(DEV(h)->Ctx, n, (const D3D11_VIEWPORT *)vp);
}

static VOID APIENTRY BrSetScissorRects(D3D10DDI_HDEVICE h, UINT n, UINT clear, const D3D10_DDI_RECT *r)
{
    (void)clear;
    ID3D11DeviceContext_RSSetScissorRects(DEV(h)->Ctx, n, (const D3D11_RECT *)r);
}

/* ---- draws, updates -------------------------------------------------------- */

static LONG g_drawLogs;

static VOID APIENTRY BrDraw(D3D10DDI_HDEVICE h, UINT count, UINT start)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: Draw %u vertices from %u", count, start);
    ID3D11DeviceContext_Draw(DEV(h)->Ctx, count, start);
}

static VOID APIENTRY BrDrawIndexed(D3D10DDI_HDEVICE h, UINT count, UINT start, INT base)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: DrawIndexed %u indices", count);
    ID3D11DeviceContext_DrawIndexed(DEV(h)->Ctx, count, start, base);
}

static VOID APIENTRY BrDrawInstanced(D3D10DDI_HDEVICE h, UINT count, UINT inst, UINT start, UINT startInst)
{
    ID3D11DeviceContext_DrawInstanced(DEV(h)->Ctx, count, inst, start, startInst);
}

static VOID APIENTRY BrDrawIndexedInstanced(D3D10DDI_HDEVICE h, UINT count, UINT inst, UINT start, INT base, UINT startInst)
{
    ID3D11DeviceContext_DrawIndexedInstanced(DEV(h)->Ctx, count, inst, start, base, startInst);
}

static VOID APIENTRY BrUpdateSubresourceUP(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hr_, UINT sub, const D3D10_DDI_BOX *box,
                                           const VOID *data, UINT row, UINT depth, UINT flags)
{
    SWR_RES *r = RES(hr_);
    _Static_assert(sizeof(D3D11_BOX) == sizeof(D3D10_DDI_BOX), "same layout");
    (void)flags;
    if (r->Res) ID3D11DeviceContext_UpdateSubresource(DEV(h)->Ctx, r->Res, sub, (const D3D11_BOX *)box, data, row, depth);
}

/* ---- W6f: shader resource views, depth-stencil views ---------------------- */

static VOID APIENTRY BrCreateShaderResourceView(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATESHADERRESOURCEVIEW *a,
                                                D3D10DDI_HSHADERRESOURCEVIEW hv, D3D10DDI_HRTSHADERRESOURCEVIEW rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hv);
    SWR_RES *r = RES(a->hDrvResource);
    D3D11_SHADER_RESOURCE_VIEW_DESC vd;
    HRESULT hr = E_NOTIMPL;
    (void)rt;
    o->Obj = NULL;
    memset(&vd, 0, sizeof(vd));
    vd.Format = a->Format;
    switch (a->ResourceDimension) {
    case D3D10DDIRESOURCE_BUFFER:
        vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        vd.Buffer.FirstElement = a->Buffer.FirstElement;
        vd.Buffer.NumElements = a->Buffer.NumElements;
        break;
    case D3D11DDIRESOURCE_BUFFEREX:
        vd.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
        vd.BufferEx.FirstElement = a->BufferEx.FirstElement;
        vd.BufferEx.NumElements = a->BufferEx.NumElements;
        vd.BufferEx.Flags = a->BufferEx.Flags;
        break;
    case D3D10DDIRESOURCE_TEXTURE1D:
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE1DARRAY;
        vd.Texture1DArray.MostDetailedMip = a->Tex1D.MostDetailedMip;
        vd.Texture1DArray.MipLevels = a->Tex1D.MipLevels;
        vd.Texture1DArray.FirstArraySlice = a->Tex1D.FirstArraySlice;
        vd.Texture1DArray.ArraySize = a->Tex1D.ArraySize;
        break;
    case D3D10DDIRESOURCE_TEXTURE2D:
        if (r->Samples > 1) {
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY;
            vd.Texture2DMSArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
            vd.Texture2DMSArray.ArraySize = a->Tex2D.ArraySize;
        } else {
            vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
            vd.Texture2DArray.MostDetailedMip = a->Tex2D.MostDetailedMip;
            vd.Texture2DArray.MipLevels = a->Tex2D.MipLevels;
            vd.Texture2DArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
            vd.Texture2DArray.ArraySize = a->Tex2D.ArraySize;
        }
        break;
    case D3D10DDIRESOURCE_TEXTURE3D:
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        vd.Texture3D.MostDetailedMip = a->Tex3D.MostDetailedMip;
        vd.Texture3D.MipLevels = a->Tex3D.MipLevels;
        break;
    case D3D10DDIRESOURCE_TEXTURECUBE:
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBEARRAY;
        vd.TextureCubeArray.MostDetailedMip = a->TexCube.MostDetailedMip;
        vd.TextureCubeArray.MipLevels = a->TexCube.MipLevels;
        vd.TextureCubeArray.First2DArrayFace = a->TexCube.First2DArrayFace;
        vd.TextureCubeArray.NumCubes = a->TexCube.NumCubes;
        break;
    default:
        vd.ViewDimension = D3D11_SRV_DIMENSION_UNKNOWN;
    }
    /* The DDI does not say whether the app asked for an array view. One slice
     * (one cube) -> the plain dimension, which is what most shaders declare.
     * The array members alias the plain ones (same offsets) except MS. */
    if (vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE1DARRAY && a->Tex1D.ArraySize == 1 && a->Tex1D.FirstArraySlice == 0)
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE1D;
    else if (vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY && a->Tex2D.ArraySize == 1 && a->Tex2D.FirstArraySlice == 0)
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    else if (vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DMSARRAY && a->Tex2D.ArraySize == 1 && a->Tex2D.FirstArraySlice == 0)
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DMS;
    else if (vd.ViewDimension == D3D11_SRV_DIMENSION_TEXTURECUBEARRAY && a->TexCube.NumCubes == 1 && a->TexCube.First2DArrayFace == 0)
        vd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
    if (r && r->Res && vd.ViewDimension != D3D11_SRV_DIMENSION_UNKNOWN)
        hr = ID3D11Device_CreateShaderResourceView(d->Dev, r->Res, &vd, (ID3D11ShaderResourceView **)&o->Obj);
    static volatile LONG q;
    if (LogQuota(&q, 300)) Log("bridge: CreateShaderResourceView dim %u fmt %u -> 0x%08lX", (UINT)a->ResourceDimension, (UINT)a->Format,
        (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateShaderResourceView"); }
}

static void SrvArray(ID3D11ShaderResourceView **v, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *hv)
{
    UINT i;
    for (i = 0; i < n; i++) v[i] = OBJPTR(hv[i], ID3D11ShaderResourceView);
}

#define SRV_SETTER(Name, Call)                                                                            \
    static VOID APIENTRY Name(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *hv) \
    {                                                                                                     \
        ID3D11ShaderResourceView *v[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];                        \
        if (n > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) n = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; \
        SrvArray(v, n, hv);                                                                               \
        Call(DEV(h)->Ctx, start, n, v);                                                                   \
    }
SRV_SETTER(BrVsSetShaderResources, ID3D11DeviceContext_VSSetShaderResources)
SRV_SETTER(BrPsSetShaderResources, ID3D11DeviceContext_PSSetShaderResources)
SRV_SETTER(BrGsSetShaderResources, ID3D11DeviceContext_GSSetShaderResources)

typedef struct SWR_DSV {
    ID3D11DepthStencilView *Dsv;
} SWR_DSV;
#define DSV(h) ((SWR_DSV *)(h).pDrvPrivate)

static VOID APIENTRY BrCreateDepthStencilView(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATEDEPTHSTENCILVIEW *a,
                                              D3D10DDI_HDEPTHSTENCILVIEW hv, D3D10DDI_HRTDEPTHSTENCILVIEW rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_DSV *v = DSV(hv);
    SWR_RES *r = RES(a->hDrvResource);
    D3D11_DEPTH_STENCIL_VIEW_DESC vd;
    HRESULT hr = E_NOTIMPL;
    (void)rt;
    v->Dsv = NULL;
    memset(&vd, 0, sizeof(vd));
    vd.Format = a->Format;
    vd.Flags = a->Flags & (D3D11_DSV_READ_ONLY_DEPTH | D3D11_DSV_READ_ONLY_STENCIL);
    if (a->ResourceDimension == D3D10DDIRESOURCE_TEXTURE1D) {
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE1DARRAY;
        vd.Texture1DArray.MipSlice = a->Tex1D.MipSlice;
        vd.Texture1DArray.FirstArraySlice = a->Tex1D.FirstArraySlice;
        vd.Texture1DArray.ArraySize = a->Tex1D.ArraySize;
    } else if (r && r->Samples > 1) {
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY;
        vd.Texture2DMSArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
        vd.Texture2DMSArray.ArraySize = a->Tex2D.ArraySize;
    } else {   /* 2D and cube faces */
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DARRAY;
        vd.Texture2DArray.MipSlice = a->Tex2D.MipSlice;
        vd.Texture2DArray.FirstArraySlice = a->Tex2D.FirstArraySlice;
        vd.Texture2DArray.ArraySize = a->Tex2D.ArraySize;
    }
    if (vd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DARRAY && a->Tex2D.ArraySize == 1 && a->Tex2D.FirstArraySlice == 0)
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    else if (vd.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2DMSARRAY && a->Tex2D.ArraySize == 1 && a->Tex2D.FirstArraySlice == 0)
        vd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2DMS;
    if (r && r->Res) hr = ID3D11Device_CreateDepthStencilView(d->Dev, r->Res, &vd, &v->Dsv);
    Log("bridge: CreateDepthStencilView dim %u fmt %u flags 0x%X -> 0x%08lX", (UINT)a->ResourceDimension, (UINT)a->Format,
        a->Flags, (unsigned long)hr);
    if (FAILED(hr)) { v->Dsv = NULL; DevError(d, hr, "CreateDepthStencilView"); }
}

static VOID APIENTRY BrDestroyDepthStencilView(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILVIEW hv)
{
    SWR_DSV *v = DSV(hv);
    (void)h;
    if (v->Dsv) ID3D11DepthStencilView_Release(v->Dsv);
    v->Dsv = NULL;
}

static VOID APIENTRY BrClearDepthStencilView(D3D10DDI_HDEVICE h, D3D10DDI_HDEPTHSTENCILVIEW hv, UINT flags, FLOAT depth,
                                             UINT8 stencil)
{
    SWR_DSV *v = DSV(hv);
    if (v->Dsv) ID3D11DeviceContext_ClearDepthStencilView(DEV(h)->Ctx, v->Dsv, flags & 3, depth, stencil);
    Log("bridge: ClearDepthStencilView flags %u depth %.3f stencil %u%s", flags, depth, stencil, v->Dsv ? "" : " (no view)");
}

/* ---- W6f: queries and predication ----------------------------------------- */

/* DDI query numbers: 0-7 as in D3D11, then the D3D11 pipeline statistics (8)
 * and the four streams' SO statistics (9-12) / overflow predicates (13-16),
 * which D3D11 numbers 4 and 8-15. DDI 4 is the shorter D3D10 statistics. */
static D3D11_QUERY QueryToD3D11(UINT q)
{
    if (q == 8) return D3D11_QUERY_PIPELINE_STATISTICS;
    if (q >= 9 && q <= 16) return (D3D11_QUERY)(q - 1);
    return (D3D11_QUERY)q;
}

static VOID APIENTRY BrCreateQuery(D3D10DDI_HDEVICE hDevice, const D3D10DDIARG_CREATEQUERY *a, D3D10DDI_HQUERY hq,
                                   D3D10DDI_HRTQUERY rt)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hq);
    D3D11_QUERY_DESC qd;
    HRESULT hr = E_NOTIMPL;
    (void)rt;
    o->Obj = NULL;
    o->Kind = (UINT)a->Query;
    qd.Query = QueryToD3D11((UINT)a->Query);
    qd.MiscFlags = a->MiscFlags & D3D11_QUERY_MISC_PREDICATEHINT;
    if ((UINT)a->Query <= 16) hr = ID3D11Device_CreateQuery(d->Dev, &qd, (ID3D11Query **)&o->Obj);
    Log("bridge: CreateQuery %u -> D3D11 %u -> 0x%08lX", (UINT)a->Query, (UINT)qd.Query, (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateQuery"); }
}

static VOID APIENTRY BrQueryBegin(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq)
{
    SWR_OBJ *o = OBJ(hq);
    if (o->Obj) ID3D11DeviceContext_Begin(DEV(h)->Ctx, (ID3D11Asynchronous *)o->Obj);
}

static VOID APIENTRY BrQueryEnd(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq)
{
    SWR_OBJ *o = OBJ(hq);
    if (o->Obj) ID3D11DeviceContext_End(DEV(h)->Ctx, (ID3D11Asynchronous *)o->Obj);
}

static LONG g_queryLogs;

static VOID APIENTRY BrQueryGetData(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq, VOID *data, UINT size, UINT flags)
{
    SWR_DEV *d = DEV(h);
    SWR_OBJ *o = OBJ(hq);
    D3D11_QUERY_DATA_PIPELINE_STATISTICS stats;
    HRESULT hr = E_FAIL;
    if (o->Obj) {
        if (o->Kind == 4 && data) {   /* D3D10 statistics: the first 8 counters of the D3D11 ones */
            hr = ID3D11DeviceContext_GetData(d->Ctx, (ID3D11Asynchronous *)o->Obj, &stats, sizeof(stats), flags & 1);
            if (hr == S_OK) memcpy(data, &stats, size < sizeof(stats) ? size : sizeof(stats));
        } else {
            hr = ID3D11DeviceContext_GetData(d->Ctx, (ID3D11Asynchronous *)o->Obj, data, data ? size : 0, flags & 1);
        }
    }
    if (InterlockedIncrement(&g_queryLogs) <= 10) Log("bridge: QueryGetData kind %u size %u -> 0x%08lX", o->Kind, size, (unsigned long)hr);
    if (hr == S_FALSE) d->Cb->pfnSetErrorCb(d->RtCore, DXGI_DDI_ERR_WASSTILLDRAWING);
    else if (FAILED(hr)) DevError(d, hr, "QueryGetData");
}

static VOID APIENTRY BrSetPredication(D3D10DDI_HDEVICE h, D3D10DDI_HQUERY hq, BOOL value)
{
    ID3D11DeviceContext_SetPredication(DEV(h)->Ctx, hq.pDrvPrivate ? (ID3D11Predicate *)OBJ(hq)->Obj : NULL, value);
}

/* ---- W6f: geometry shaders ------------------------------------------------- */

static VOID APIENTRY BrCreateGeometryShader(D3D10DDI_HDEVICE hDevice, const UINT *code, D3D10DDI_HSHADER hs,
                                            D3D10DDI_HRTSHADER rt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    SH_SIG in[64], out[64];
    UINT nin = sig ? ShSigFrom(in, 64, sig->pInputSignature, sig->NumInputSignatureEntries) : 0;
    UINT nout = sig ? ShSigFrom(out, 64, sig->pOutputSignature, sig->NumOutputSignatureEntries) : 0;
    UINT size = 0;
    BYTE *dxbc = ShBuildDxbc(code, in, nin, out, nout, &size);
    HRESULT hr;
    (void)rt;
    o->Kind = 2;
    o->Obj = NULL;
    hr = ID3D11Device_CreateGeometryShader(d->Dev, dxbc, size, NULL, (ID3D11GeometryShader **)&o->Obj);
    Log("bridge: CreateGeometryShader %u dwords, %u in / %u out -> 0x%08lX", code[1], nin, nout, (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateGeometryShader"); }
}

static VOID APIENTRY BrGsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_GSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11GeometryShader), NULL, 0);
}

static VOID APIENTRY BrGsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    ID3D11Buffer *b[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    (void)first; (void)num;
    if (n > D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) n = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    CbArray(b, n, res);
    ID3D11DeviceContext_GSSetConstantBuffers(DEV(h)->Ctx, start, n, b);
}

static VOID APIENTRY BrGsSetSamplers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSAMPLER *hs)
{
    ID3D11SamplerState *s[D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT];
    if (n > D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT) n = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
    SampArray(s, n, hs);
    ID3D11DeviceContext_GSSetSamplers(DEV(h)->Ctx, start, n, s);
}

static void ViewBridgeInstall(D3DWDDM1_3DDI_DEVICEFUNCS *f)
{
    f->pfnCreateShaderResourceView = BrCreateShaderResourceView;
    f->pfnDestroyShaderResourceView = (PFND3D10DDI_DESTROYSHADERRESOURCEVIEW)(void *)BrDestroyObj;
    f->pfnVsSetShaderResources = BrVsSetShaderResources;
    f->pfnPsSetShaderResources = BrPsSetShaderResources;
    f->pfnGsSetShaderResources = BrGsSetShaderResources;
    f->pfnCreateDepthStencilView = BrCreateDepthStencilView;
    f->pfnDestroyDepthStencilView = BrDestroyDepthStencilView;
    f->pfnClearDepthStencilView = BrClearDepthStencilView;
    f->pfnCreateQuery = BrCreateQuery;
    f->pfnDestroyQuery = (PFND3D10DDI_DESTROYQUERY)(void *)BrDestroyObj;
    f->pfnQueryBegin = BrQueryBegin;
    f->pfnQueryEnd = BrQueryEnd;
    f->pfnQueryGetData = BrQueryGetData;
    f->pfnSetPredication = BrSetPredication;
    f->pfnCreateGeometryShader = BrCreateGeometryShader;
    f->pfnGsSetShader = BrGsSetShader;
    f->pfnGsSetConstantBuffers = BrGsSetConstantBuffers;
    f->pfnGsSetSamplers = BrGsSetSamplers;
}

static void DrawBridgeInstall(D3DWDDM1_3DDI_DEVICEFUNCS *f)
{
    ViewBridgeInstall(f);
    f->pfnCreateVertexShader = BrCreateVertexShader;
    f->pfnCreatePixelShader = BrCreatePixelShader;
    f->pfnDestroyShader = (PFND3D10DDI_DESTROYSHADER)BrDestroyObj;
    f->pfnVsSetShader = BrVsSetShader;
    f->pfnPsSetShader = BrPsSetShader;
    f->pfnCreateElementLayout = BrCreateElementLayout;
    f->pfnDestroyElementLayout = (PFND3D10DDI_DESTROYELEMENTLAYOUT)(void *)BrDestroyObj;
    f->pfnIaSetInputLayout = BrIaSetInputLayout;
    f->pfnIaSetVertexBuffers = BrIaSetVertexBuffers;
    f->pfnIaSetIndexBuffer = BrIaSetIndexBuffer;
    f->pfnIaSetTopology = BrIaSetTopology;
    f->pfnVsSetConstantBuffers = BrVsSetConstantBuffers;
    f->pfnPsSetConstantBuffers = BrPsSetConstantBuffers;
    f->pfnCreateSampler = BrCreateSampler;
    f->pfnDestroySampler = (PFND3D10DDI_DESTROYSAMPLER)(void *)BrDestroyObj;
    f->pfnVsSetSamplers = BrVsSetSamplers;
    f->pfnPsSetSamplers = BrPsSetSamplers;
    f->pfnCreateBlendState = BrCreateBlendState;
    f->pfnDestroyBlendState = (PFND3D10DDI_DESTROYBLENDSTATE)(void *)BrDestroyObj;
    f->pfnSetBlendState = BrSetBlendState;
    f->pfnCreateDepthStencilState = BrCreateDepthStencilState;
    f->pfnDestroyDepthStencilState = (PFND3D10DDI_DESTROYDEPTHSTENCILSTATE)(void *)BrDestroyObj;
    f->pfnSetDepthStencilState = BrSetDepthStencilState;
    f->pfnCreateRasterizerState = BrCreateRasterizerState;
    f->pfnDestroyRasterizerState = (PFND3D10DDI_DESTROYRASTERIZERSTATE)(void *)BrDestroyObj;
    f->pfnSetRasterizerState = BrSetRasterizerState;
    f->pfnSetRenderTargets = BrSetRenderTargets;
    f->pfnSetViewports = BrSetViewports;
    f->pfnSetScissorRects = BrSetScissorRects;
    f->pfnDraw = BrDraw;
    f->pfnDrawIndexed = BrDrawIndexed;
    f->pfnDrawInstanced = BrDrawInstanced;
    f->pfnDrawIndexedInstanced = BrDrawIndexedInstanced;
    f->pfnResourceUpdateSubresourceUP = BrUpdateSubresourceUP;
    f->pfnDefaultConstantBufferUpdateSubresourceUP = BrUpdateSubresourceUP;
}
