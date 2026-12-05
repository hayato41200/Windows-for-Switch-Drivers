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
    UINT i;
    (void)clear; (void)dsv; (void)uav; (void)uavInit; (void)uavStart; (void)uavRangeStart; (void)uavRangeSize;
    if (n > D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT) n = D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT;
    for (i = 0; i < n; i++) v[i] = rtv[i].pDrvPrivate ? RTV(rtv[i])->Rtv : NULL;
    ID3D11DeviceContext_OMSetRenderTargets(DEV(h)->Ctx, n, v, NULL);   /* depth views, UAVs: not yet */
    if (dsv.pDrvPrivate || nUav) Log("bridge: SetRenderTargets: depth view / %u UAVs ignored", nUav);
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

static void DrawBridgeInstall(D3DWDDM1_3DDI_DEVICEFUNCS *f)
{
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
