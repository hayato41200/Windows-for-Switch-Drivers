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

_Static_assert(sizeof(SWR_SRV) <= 96, "fits the Calc*Size answer");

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

/* 0.66.0: the runtime gives no signatures for geometry shaders (0 in / 0 out), and DXVK then lost every value that the
 * vertex shader passes on. The declarations in the code say the same: register, components, system name. The type is
 * not there: float, which moves the bits as they are. One entry for each register and system name. */
static void ShSigAdd(SH_SIG *e, UINT *n, UINT max, UINT reg, UINT mask, UINT sv)
{
    UINT i;
    for (i = 0; i < *n; i++) if (e[i].Register == reg && e[i].SystemValue == sv) { e[i].Mask |= mask; return; }
    if (*n >= max) return;
    e[i].Register = reg; e[i].Mask = mask; e[i].SystemValue = sv; e[i].Type = 3;
    (*n)++;
}

static void ShSigFromCode(const UINT *code, SH_SIG *in, UINT *nin, SH_SIG *out, UINT *nout, UINT max)
{
    UINT i = 2, end = code[1], len;
    for (; i < end; i += len) {
        UINT t = code[i], op = t & 0x7FF, k = i + 1, o, dim, reg, sv = 0;
        len = op == 53 ? code[i + 1] : (t >> 24) & 0x7F;   /* custom data has its length in the next dword */
        if (!len || len > end - i) return;
        if (op < 95 || op > 103) continue;                  /* dcl_input .. dcl_output_siv */
        while (t & 0x80000000u) t = code[k++];
        o = code[k++];
        if (o & 0x80000000u) k++;
        dim = (o >> 20) & 3;
        if ((o & 3) != 2 || (o & 0xC) || !dim || dim == 3) continue;   /* registers with a component mask only */
        if (((o >> 12) & 0xFF) != (op >= 101 ? 2u : 1u)) continue;
        k += dim - 1;                                       /* v[3][r]: the register is the last index */
        reg = code[k++];
        if (op != 95 && op != 98 && op != 101 && k < i + len) sv = code[k] & 0xFFFF;
        if (op >= 101) ShSigAdd(out, nout, max, reg, (o >> 4) & 0xF, sv);
        else ShSigAdd(in, nin, max, reg, (o >> 4) & 0xF, sv);
    }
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
    if (start == 0 && n) { g_ftVb = (SWR_RES *)res[0].pDrvPrivate; g_ftVbStride = strides[0]; g_ftVbOff = offsets[0]; }   /* 0.45.0 */
    FtAdd('v', NULL, NULL, (LONG)start, (LONG)n, n ? (LONG)offsets[0] : 0, 0, 0);   /* 0.48.0 */
    ID3D11DeviceContext_IASetVertexBuffers(DEV(h)->Ctx, start, n, b, strides, offsets);
}

static VOID APIENTRY BrIaSetIndexBuffer(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE res, DXGI_FORMAT fmt, UINT offset)
{
    g_ftIb = (SWR_RES *)res.pDrvPrivate; g_ftIbSize = fmt == DXGI_FORMAT_R32_UINT ? 4 : 2; g_ftIbOff = offset;   /* 0.45.0 */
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

/* 0.43.0 (W8b3 flicker): the D3D11.1 DDI passes constant buffer offsets (pFirstConstant /
 * pNumConstants) and the runtime tells every app it can use them (ConstantBufferOffsetting).
 * They were ignored, so a draw read its constants from the START of the buffer: DWM writes the
 * constants of many draws into one big buffer and binds each draw's part with an offset, so
 * draws used constants (transforms, clips) written by an older draw / frame: menus and the
 * Start menu went back to an older animation step. Now *SetConstantBuffers1 is used.
 * swrumd-cboffset-off.txt goes back to the old behaviour (A/B). */
static int g_cbOffOff = -1;
static volatile LONG g_cbOffUsed;
static void CbSet(D3D10DDI_HDEVICE h, int stage, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                  const UINT *first, const UINT *num)
{
    SWR_DEV *d = DEV(h);
    ID3D11Buffer *b[D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT];
    ID3D11DeviceContext1 *c1;
    UINT i;
    if (n > D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT) n = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
    CbArray(b, n, res);
    FtAdd('c', NULL, NULL, stage, (LONG)start, (LONG)n, n && res[0].pDrvPrivate ? (LONG)((ULONG_PTR)((SWR_RES *)res[0].pDrvPrivate)->Res & 0xFFFF) : 0, first ? first[0] : 0);   /* 0.48.0 */
    if ((stage == 0 || stage == 1) && start < 2) {   /* 0.45.0: VS/PS slots 0-1 for the dwm trace */
        UINT k;
        for (k = 0; k < n && start + k < 2; k++) {
            g_ftCb[stage][start + k] = (SWR_RES *)res[k].pDrvPrivate;
            g_ftCbFirst[stage][start + k] = first ? first[k] : 0;
            g_ftCbNum[stage][start + k] = num ? num[k] : 4096;
        }
    }
    if (g_cbOffOff < 0) {
        g_cbOffOff = TestFile("C:\\Users\\Public\\swrumd-cboffset-off.txt") != INVALID_FILE_ATTRIBUTES;
        Log("constant buffer offsets: %s (swrumd-cboffset-off.txt)", g_cbOffOff ? "IGNORED (old behaviour)" : "used");
    }
    if (!d->C1Tried) {
        d->C1Tried = 1;
        if (SUCCEEDED(ID3D11DeviceContext_QueryInterface(d->Ctx, &IID_ID3D11DeviceContext1, (void **)&d->C1)) && d->C1)
            ID3D11DeviceContext1_Release(d->C1);   /* same object as Ctx, which holds it */
        else { d->C1 = NULL; Log("constant buffer offsets: no ID3D11DeviceContext1"); }
    }
    c1 = d->C1;
    if (first && num && c1 && !g_cbOffOff) {
        for (i = 0; i < n; i++) if (b[i] && first[i]) {
            LONG k = InterlockedIncrement(&g_cbOffUsed);
            if (k <= 8 || k % 20000 == 0) Log("constant buffer offsets: stage %d slot %u first %u num %u (%ld binds with an offset so far)", stage, start + i, first[i], num[i], k);
            break;
        }
        switch (stage) {
        case 0: ID3D11DeviceContext1_VSSetConstantBuffers1(c1, start, n, b, first, num); return;
        case 1: ID3D11DeviceContext1_PSSetConstantBuffers1(c1, start, n, b, first, num); return;
        case 2: ID3D11DeviceContext1_GSSetConstantBuffers1(c1, start, n, b, first, num); return;
        case 3: ID3D11DeviceContext1_HSSetConstantBuffers1(c1, start, n, b, first, num); return;
        case 4: ID3D11DeviceContext1_DSSetConstantBuffers1(c1, start, n, b, first, num); return;
        case 5: ID3D11DeviceContext1_CSSetConstantBuffers1(c1, start, n, b, first, num); return;
        }
    }
    switch (stage) {
    case 0: ID3D11DeviceContext_VSSetConstantBuffers(d->Ctx, start, n, b); break;
    case 1: ID3D11DeviceContext_PSSetConstantBuffers(d->Ctx, start, n, b); break;
    case 2: ID3D11DeviceContext_GSSetConstantBuffers(d->Ctx, start, n, b); break;
    case 3: ID3D11DeviceContext_HSSetConstantBuffers(d->Ctx, start, n, b); break;
    case 4: ID3D11DeviceContext_DSSetConstantBuffers(d->Ctx, start, n, b); break;
    case 5: ID3D11DeviceContext_CSSetConstantBuffers(d->Ctx, start, n, b); break;
    }
}

static VOID APIENTRY BrVsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    CbSet(h, 0, start, n, res, first, num);
}

static VOID APIENTRY BrPsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    CbSet(h, 1, start, n, res, first, num);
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
    ID3D11BlendState *bs = OBJPTR(hb, ID3D11BlendState);
    if (FtOn()) {   /* 0.46.0: blend of the next draws (B: L = enable | src << 8 | dst << 16 | op << 24, Tp = write mask) */
        D3D11_BLEND_DESC bd; LONG l = -1, t = 0xF;
        if (bs) { ID3D11BlendState_GetDesc(bs, &bd); l = bd.RenderTarget[0].BlendEnable | (bd.RenderTarget[0].SrcBlend << 8) | (bd.RenderTarget[0].DestBlend << 16) | (bd.RenderTarget[0].BlendOp << 24); t = bd.RenderTarget[0].RenderTargetWriteMask; }
        FtAdd('B', NULL, NULL, l, t, 0, 0, mask);
    }
    ID3D11DeviceContext_OMSetBlendState(DEV(h)->Ctx, bs, factor, mask);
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
    ID3D11RasterizerState *rs = OBJPTR(hs, ID3D11RasterizerState);
    if (FtOn()) {   /* 0.46.0: R: L = scissor enable (-1 = default state), Tp = cull */
        D3D11_RASTERIZER_DESC rd; LONG l = -1, t = 0;
        if (rs) { ID3D11RasterizerState_GetDesc(rs, &rd); l = rd.ScissorEnable; t = rd.CullMode; }
        FtAdd('R', NULL, NULL, l, t, 0, 0, 0);
    }
    ID3D11DeviceContext_RSSetState(DEV(h)->Ctx, rs);
}

/* ---- output merger, viewports ---------------------------------------------- */

/* 0.40.0 (W8b3 flicker): the render targets last bound, per process (DWM has one device).
 * RotateResourceIdentities swaps the DXVK textures under the DDI resources, but the
 * DXVK context keeps the view of the OLD texture bound until the runtime binds again.
 * If DWM draws before that, the next frame goes into the buffer just presented and the
 * new back buffer keeps its content from 3 frames ago (the reverts the IDD sees). */
static void *g_rtDev;
static SWR_RTV *g_rtBound[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
static UINT g_rtN;
static ID3D11DepthStencilView *g_rtDsv;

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
    g_rtDev = h.pDrvPrivate;
    g_rtN = n;
    for (i = 0; i < n; i++) g_rtBound[i] = rtv[i].pDrvPrivate ? RTV(rtv[i]) : NULL;
    g_rtDsv = dsv.pDrvPrivate ? ((ID3D11DepthStencilView **)dsv.pDrvPrivate)[0] : NULL;
    FtAdd('T', (n && g_rtBound[0] && g_rtBound[0]->Res) ? (void *)g_rtBound[0]->Res->Res : NULL, NULL, 0, 0, 0, 0, 0);
    for (i = 1; i < n; i++) if (g_rtBound[i] && g_rtBound[i]->Res) MpTouch(g_rtBound[i]->Res->Res);
    if (nUav) MpTouch(NULL);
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
    if (n && vp) FtAdd('W', NULL, NULL, (LONG)vp[0].TopLeftX, (LONG)vp[0].TopLeftY, (LONG)vp[0].Width, (LONG)vp[0].Height, n);   /* 0.46.0 */
    ID3D11DeviceContext_RSSetViewports(DEV(h)->Ctx, n, (const D3D11_VIEWPORT *)vp);
}

static LONG g_dhSc[4];   /* 0.47.0: current scissor (DhSnap) */
static VOID APIENTRY BrSetScissorRects(D3D10DDI_HDEVICE h, UINT n, UINT clear, const D3D10_DDI_RECT *r)
{
    (void)clear;
    if (n && r) { g_dhSc[0] = r[0].left; g_dhSc[1] = r[0].top; g_dhSc[2] = r[0].right; g_dhSc[3] = r[0].bottom; }
    else { g_dhSc[0] = 0; g_dhSc[1] = 0; g_dhSc[2] = 1 << 30; g_dhSc[3] = 1 << 30; }
    if (n && r) FtAdd('S', NULL, NULL, r[0].left, r[0].top, r[0].right, r[0].bottom, 0);
    else FtAdd('S', NULL, NULL, 0, 0, 1 << 30, 1 << 30, 0);
    ID3D11DeviceContext_RSSetScissorRects(DEV(h)->Ctx, n, (const D3D11_RECT *)r);
}

/* ---- draws, updates -------------------------------------------------------- */

static LONG g_drawLogs;

/* 0.47.0 (W8b3 flicker): swrumd-dwmdrawhash.txt (with swrumd-dwmtrace.txt): after every DWM draw
 * whose scissor touches the menu area (x 341..512 y 448..768 of the 720x1280 back buffer), that
 * area is copied into its own small staging texture (no wait). At the kernel present (GPU idle)
 * they are hashed: "ft dh frame N: #draw=hash ...". Two frames with the same draws whose hashes
 * part at draw k: draw k (or what it read) made the difference. */
#define DH_MAX 24
static int g_dhOn = -1;
static ID3D11Texture2D *g_dhStg[DH_MAX];
static UINT g_dhN, g_dhDraw, g_dhNo[DH_MAX], g_dhFmt, g_dhQ;
static int g_dhMode;   /* 0.47.1: 0 copy after every menu draw, 1 Flush instead, 2 first menu draw only, 3 all but the first */
static LONG g_dhSc[4] = { 0, 0, 1 << 30, 1 << 30 };
static void DhSnap(D3D10DDI_HDEVICE h)
{
    SWR_DEV *d = DEV(h);
    ID3D11Resource *rt;
    D3D11_TEXTURE2D_DESC td;
    D3D11_BOX box = { 341, 448, 0, 512, 768, 1 };
    UINT no;
    if (g_dhOn < 0) {
        g_dhOn = FtOn() && TestFile("C:\\Users\\Public\\swrumd-dwmdrawhash.txt") != INVALID_FILE_ATTRIBUTES;
        if (TestFile("C:\\Users\\Public\\swrumd-dwmsnapflush.txt") != INVALID_FILE_ATTRIBUTES) g_dhMode = 1;
        else if (TestFile("C:\\Users\\Public\\swrumd-dwmsnapfirst.txt") != INVALID_FILE_ATTRIBUTES) g_dhMode = 2;
        else if (TestFile("C:\\Users\\Public\\swrumd-dwmsnaprest.txt") != INVALID_FILE_ATTRIBUTES) g_dhMode = 3;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("dwm trace: per-draw menu area hashes %s (swrumd-dwmdrawhash.txt) mode %d", g_dhOn ? "on" : "off", g_dhMode);
    }
    if (g_dhOn != 1) return;
    no = g_dhDraw++;
    if (g_dhN >= DH_MAX || g_rtN == 0 || !g_rtBound[0] || !g_rtBound[0]->Res || !g_rtBound[0]->Res->Res) return;
    if (g_dhSc[0] >= 512 || g_dhSc[2] <= 341 || g_dhSc[1] >= 768 || g_dhSc[3] <= 448) return;
    rt = g_rtBound[0]->Res->Res;
    {
        D3D11_RESOURCE_DIMENSION dim;
        ID3D11Resource_GetType(rt, &dim);
        if (dim != D3D11_RESOURCE_DIMENSION_TEXTURE2D) return;
    }
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)rt, &td);
    if (td.Width != 720 || td.Height != 1280 || td.SampleDesc.Count != 1) return;
    {
        UINT q = g_dhQ++;
        if (g_dhMode == 1) { ID3D11DeviceContext_Flush(d->Ctx); return; }
        if (g_dhMode == 2 && q != 0) return;
        if (g_dhMode == 3 && q == 0) return;
    }
    if (g_dhStg[g_dhN] && g_dhFmt != (UINT)td.Format) { ID3D11Texture2D_Release(g_dhStg[g_dhN]); g_dhStg[g_dhN] = NULL; }
    if (!g_dhStg[g_dhN]) {
        D3D11_TEXTURE2D_DESC sd;
        memset(&sd, 0, sizeof(sd));
        sd.Width = 171; sd.Height = 320; sd.MipLevels = 1; sd.ArraySize = 1; sd.Format = td.Format;
        sd.SampleDesc.Count = 1; sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateTexture2D(d->Dev, &sd, NULL, &g_dhStg[g_dhN]))) { g_dhStg[g_dhN] = NULL; return; }
        g_dhFmt = td.Format;
    }
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)g_dhStg[g_dhN], 0, 0, 0, 0, rt, 0, &box);
    g_dhNo[g_dhN++] = no;
}

/* 0.48.1 (W8b3 flicker): swrumd-dwmvbcheck.txt (with swrumd-dwmtrace.txt): does the GPU read the
 * vertices / indices DWM wrote? For each indexed draw over the menu area the index range and the
 * vertex range it uses are hashed from DWM's CPU copy at draw time; at the kernel present (GPU
 * idle) the same ranges are copied out by the GPU and hashed again. A difference = the GPU sees
 * other (older) bytes than the CPU wrote (stale cache / not yet written back). */
#define VC_MAX 32
typedef struct { ID3D11Resource *Buf; UINT Off, Len; ULONG Cpu; char Kind; UINT Draw; const UCHAR *Ptr; } VC_E;
static int g_vcOn = -1;
static VC_E g_vc[VC_MAX];
static UINT g_vcN;
static ID3D11Buffer *g_vcStg;
static void VcAdd(char kind, SWR_RES *r, UINT off, UINT len, UINT draw)
{
    if (g_vcN >= VC_MAX || !r || !r->Res || !r->Cpu || off >= r->CpuSize || len == 0 || len > r->CpuSize - off || len > 8192) return;
    g_vc[g_vcN].Buf = r->Res; g_vc[g_vcN].Off = off; g_vc[g_vcN].Len = len; g_vc[g_vcN].Kind = kind; g_vc[g_vcN].Draw = draw;
    g_vc[g_vcN].Cpu = FtHashBytes(2166136261u, r->Cpu + off, len);
    g_vc[g_vcN].Ptr = r->Cpu + off;   /* 0.48.2: the CPU bytes again at present */
    ID3D11Resource_AddRef(r->Res);
    g_vcN++;
}
static void VcDraw(UINT count, UINT start, INT base)
{
    UINT off, i, mn = 0xFFFFFFFFu, mx = 0;
    const UCHAR *p;
    if (g_vcOn < 0) {
        g_vcOn = FtOn() && TestFile("C:\\Users\\Public\\swrumd-dwmvbcheck.txt") != INVALID_FILE_ATTRIBUTES;
        if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("dwm trace: vertex/index GPU check %s (swrumd-dwmvbcheck.txt)", g_vcOn ? "on" : "off");
    }
    if (g_vcOn != 1 || !g_ftIb || !g_ftIb->Cpu || !g_ftIbSize || !g_ftVb || !g_ftVbStride || !count) return;
    if (g_dhSc[0] >= 512 || g_dhSc[2] <= 341 || g_dhSc[1] >= 768 || g_dhSc[3] <= 448) return;
    off = g_ftIbOff + start * g_ftIbSize;
    if (off >= g_ftIb->CpuSize || count * g_ftIbSize > g_ftIb->CpuSize - off) return;
    p = g_ftIb->Cpu + off;
    for (i = 0; i < count; i++) {
        UINT x = g_ftIbSize == 4 ? ((const UINT *)p)[i] : ((const USHORT *)p)[i];
        if (x < mn) mn = x;
        if (x > mx) mx = x;
    }
    VcAdd('i', g_ftIb, off, count * g_ftIbSize, g_dhDraw);
    if ((INT)mn + base >= 0) VcAdd('v', g_ftVb, g_ftVbOff + (UINT)((INT)mn + base) * g_ftVbStride, (mx - mn + 1) * g_ftVbStride, g_dhDraw);
}
static void VcFlush(SWR_DEV *d, ULONGLONG frame)
{
    static ULONGLONG t0; static LONG lines;
    char l[700]; int n = 0;
    UINT i, at = 0, bad = 0, stale = 0;
    D3D11_MAPPED_SUBRESOURCE m;
    if (!g_vcN) return;
    if (!t0) t0 = GetTickCount64();
    if (!g_vcStg) {
        D3D11_BUFFER_DESC bd;
        memset(&bd, 0, sizeof(bd));
        bd.ByteWidth = VC_MAX * 8192; bd.Usage = D3D11_USAGE_STAGING; bd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(ID3D11Device_CreateBuffer(d->Dev, &bd, NULL, &g_vcStg))) g_vcStg = NULL;
    }
    if (g_vcStg) {
        for (i = 0; i < g_vcN; i++) {
            D3D11_BOX b = { g_vc[i].Off, 0, 0, g_vc[i].Off + g_vc[i].Len, 1, 1 };
            ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)g_vcStg, 0, at, 0, 0, g_vc[i].Buf, 0, &b);
            at += 8192;
        }
        if (SUCCEEDED(ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)g_vcStg, 0, D3D11_MAP_READ, 0, &m))) {
            for (i = 0, at = 0; i < g_vcN; i++, at += 8192) {
                ULONG g = FtHashBytes(2166136261u, (const UCHAR *)m.pData + at, g_vc[i].Len);
                ULONG c = FtHashBytes(2166136261u, g_vc[i].Ptr, g_vc[i].Len);   /* the CPU copy now */
                if (g != g_vc[i].Cpu) {
                    /* G: GPU differs while the CPU bytes are still what the draw used = the GPU saw other bytes;
                       c: the CPU rewrote them after the draw (ring reuse) = no proof */
                    BOOL gpu = c == g_vc[i].Cpu;
                    bad++; if (gpu) stale++;
                    if (n < 640) n += wsprintfA(l + n, " %c%c%u+%u", gpu ? 'G' : 'c', g_vc[i].Kind, g_vc[i].Off, g_vc[i].Len);
                }
            }
            ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)g_vcStg, 0);
        }
    }
    l[n] = 0;
    if (GetTickCount64() - t0 > 60000 && lines < 8000) { lines++; Log("ft vb frame %llu: %u ranges, %u differ, %u GPU-only%s", frame, g_vcN, bad, stale, l); }
    for (i = 0; i < g_vcN; i++) ID3D11Resource_Release(g_vc[i].Buf);
    g_vcN = 0;
}
/* at the kernel present, after the GPU is idle (presentbridge.inc) */
static void DhFlush(SWR_DEV *d, ULONGLONG frame)
{
    static ULONGLONG t0; static LONG lines;
    char l[400]; int n = 0;
    UINT i, y;
    if (g_dhOn != 1) { g_dhN = g_dhDraw = g_dhQ = 0; return; }
    if (!t0) t0 = GetTickCount64();
    for (i = 0; i < g_dhN && n < 380; i++) {
        D3D11_MAPPED_SUBRESOURCE m;
        ULONG hv = 2166136261u;
        if (FAILED(ID3D11DeviceContext_Map(d->Ctx, (ID3D11Resource *)g_dhStg[i], 0, D3D11_MAP_READ, 0, &m))) { n += wsprintfA(l + n, " #%u=map", g_dhNo[i]); continue; }
        for (y = 0; y < 320; y++) hv = FtHashBytes(hv, (const UCHAR *)m.pData + (SIZE_T)y * m.RowPitch, 171 * 4);
        ID3D11DeviceContext_Unmap(d->Ctx, (ID3D11Resource *)g_dhStg[i], 0);
        n += wsprintfA(l + n, " #%u=%04lX", g_dhNo[i], (hv ^ (hv >> 16)) & 0xFFFF);
    }
    l[n] = 0;
    if (g_dhN && GetTickCount64() - t0 > 60000 && lines < 8000) { lines++; Log("ft dh frame %llu:%s", frame, l); }
    g_dhN = g_dhDraw = g_dhQ = 0;
}

static VOID APIENTRY BrDraw(D3D10DDI_HDEVICE h, UINT count, UINT start)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: Draw %u vertices from %u", count, start);
    FtAdd('D', NULL, NULL, 0, 0, 0, 0, count);
    FtDrawData(FALSE, count, start, 0);
    FsDwmWait(DEV(h));   /* 0.61.0 */
    ID3D11DeviceContext_Draw(DEV(h)->Ctx, count, start);
    DhSnap(h);
}

static VOID APIENTRY BrDrawIndexed(D3D10DDI_HDEVICE h, UINT count, UINT start, INT base)
{
    if (InterlockedIncrement(&g_drawLogs) <= 20) Log("bridge: DrawIndexed %u indices", count);
    FtAdd('D', NULL, NULL, 0, 0, 0, 0, count);
    FtDrawData(TRUE, count, start, base);
    VcDraw(count, start, base);   /* 0.48.1 */
    FsDwmWait(DEV(h));   /* 0.61.0 */
    ID3D11DeviceContext_DrawIndexed(DEV(h)->Ctx, count, start, base);
    DhSnap(h);
}

static VOID APIENTRY BrDrawInstanced(D3D10DDI_HDEVICE h, UINT count, UINT inst, UINT start, UINT startInst)
{
    FtAdd('D', NULL, NULL, 0, 0, 0, 0, count * inst);
    FsDwmWait(DEV(h));   /* 0.61.0 */
    ID3D11DeviceContext_DrawInstanced(DEV(h)->Ctx, count, inst, start, startInst);
    DhSnap(h);
}

static VOID APIENTRY BrDrawIndexedInstanced(D3D10DDI_HDEVICE h, UINT count, UINT inst, UINT start, INT base, UINT startInst)
{
    FtAdd('D', NULL, NULL, 0, 0, 0, 0, count * inst);
    FsDwmWait(DEV(h));   /* 0.61.0 */
    ID3D11DeviceContext_DrawIndexedInstanced(DEV(h)->Ctx, count, inst, start, base, startInst);
    DhSnap(h);
}

static VOID APIENTRY BrUpdateSubresourceUP(D3D10DDI_HDEVICE h, D3D10DDI_HRESOURCE hr_, UINT sub, const D3D10_DDI_BOX *box,
                                           const VOID *data, UINT row, UINT depth, UINT flags)
{
    SWR_RES *r = RES(hr_);
    _Static_assert(sizeof(D3D11_BOX) == sizeof(D3D10_DDI_BOX), "same layout");
    if (r->Drop && !TrSub(r, &sub)) return;   /* 0.65.0 */
    if (r->Keep) TkUpdate(r, sub, box, data, row);   /* 0.66.0 */
    if (r->Dim == D3D10DDIRESOURCE_BUFFER) FtAdd('u', NULL, NULL, box ? (LONG)box->left : -1, box ? (LONG)box->right : -1, (LONG)((ULONG_PTR)r->Res & 0xFFFF), 0, flags);   /* 0.48.0 */
    if (r->Dim == D3D10DDIRESOURCE_BUFFER && data && FtOn()) {   /* 0.45.0: hash of what a buffer got */
        UINT bytes = box ? box->right - box->left : 0, i;
        ULONG hh = 2166136261u ^ (box ? box->left : 0);
        if (!box) { D3D11_BUFFER_DESC bd; if (r->Res) { ID3D11Buffer_GetDesc((ID3D11Buffer *)r->Res, &bd); bytes = bd.ByteWidth; } }
        if (bytes > 65536) bytes = 65536;
        for (i = 0; i < bytes; i++) hh = (hh ^ ((const UCHAR *)data)[i]) * 16777619u;
        r->UpHash = box && box->left ? (r->UpHash * 31u) ^ hh : hh;
        r->Cpu = NULL;
    }
    /* 0.32.0 (W8b3 flicker): how do WARP apps' pixels reach DWM's textures? count uploads */
    {
        UINT w = box ? box->right - box->left : 0, ht = box ? box->bottom - box->top : 0;
        static volatile LONG q;
        InterlockedIncrement(&g_stUpd);
        InterlockedIncrement(&g_stUpdFlags[flags & 3]);
        if (box) InterlockedExchangeAdd(&g_stUpdKB, (LONG)(((ULONGLONG)row * ht) >> 10));
        if (r->Dim == D3D10DDIRESOURCE_TEXTURE2D && LogQuota(&q, 60))
            Log("bridge: UpdateSubresourceUP tex sub %u box %ux%u at %u,%u row %u flags 0x%X", sub, w, ht,
                box ? box->left : 0, box ? box->top : 0, row, flags);
    }
    {   /* 0.42.6: hash of the uploaded bytes (what DWM gives the texture) */
        UINT hsh = 0;
        if (FtOn() && data && box && r->Dim == D3D10DDIRESOURCE_TEXTURE2D) {
            /* 0.42.7: hash only the box's pixels (4-byte formats); 0.42.6 read whole rows and ran
               past the end of the caller's buffer on the last row -> DWM crashed */
            UINT y, x, ht = box->bottom - box->top, rb = (box->right - box->left) * 4;
            ULONG hv = 2166136261u;
            if (rb > row || rb > 16384) ht = 0;
            for (y = 0; y < ht; y++) {
                const ULONG *pp = (const ULONG *)((const BYTE *)data + (SIZE_T)y * row);
                for (x = 0; x < rb / 4; x++) hv = (hv ^ pp[x]) * 16777619u;
            }
            hsh = hv;
            /* 0.42.8: for big uploads also an 8x5 grid of cell hashes, to see whether the uploaded
               bytes themselves go back to older content (A, B, A) or only the screen does */
            if (ht >= 128 && rb >= 512) {
                static ULONGLONG t0; static LONG lines;
                if (!t0) t0 = GetTickCount64();
                if (GetTickCount64() - t0 > 60000 && lines < 4000) {
                    char g[8 * 5 * 5 + 8]; int gl = 0; UINT cx, cy, wpx = rb / 4;
                    for (cy = 0; cy < 5; cy++) {
                        for (cx = 0; cx < 8; cx++) {
                            UINT y0 = ht * cy / 5, y1 = ht * (cy + 1) / 5, x0 = wpx * cx / 8, x1 = wpx * (cx + 1) / 8;
                            ULONG c = 2166136261u;
                            for (y = y0; y < y1; y++) {
                                const ULONG *pp = (const ULONG *)((const BYTE *)data + (SIZE_T)y * row);
                                for (x = x0; x < x1; x++) c = (c ^ pp[x]) * 16777619u;
                            }
                            gl += wsprintfA(g + gl, "%04X", (UINT)((c ^ (c >> 16)) & 0xFFFF));
                        }
                        g[gl++] = cy < 4 ? '/' : 0;
                    }
                    lines++;
                    Log("ft upload %04X %ux%u #%08X grid %s", (UINT)((ULONG_PTR)r->Res & 0xFFFF), wpx, ht, hsh, g);
                }
            }
        }
        if (box) FtAdd('U', r->Res, NULL, box->left, box->top, box->right, box->bottom, hsh);
        else FtAdd('U', r->Res, NULL, 0, 0, -1, -1, hsh);
    }
    if (r->Res) ID3D11DeviceContext_UpdateSubresource(DEV(h)->Ctx, r->Res, sub, (const D3D11_BOX *)box, data, row, depth);
    /* 0.42.9 (flicker): swrumd-updwait.txt (dwm.exe) waits until the GPU has finished every
       texture upload before DWM records the draws that sample it. If the reverts go away, a
       draw sampled the texture before its upload (a copy-engine write) had landed. */
    {
        static int on = -1;
        static volatile LONG waits;
        if (on < 0) {
            on = lstrcmpiA(g_exe, "dwm.exe") == 0 &&
                 TestFile("C:\\Users\\Public\\swrumd-updwait.txt") != INVALID_FILE_ATTRIBUTES;
            if (lstrcmpiA(g_exe, "dwm.exe") == 0) Log("upload wait %s (swrumd-updwait.txt)", on ? "on" : "off");
        }
        if (on == 1 && r->Res && r->Dim == D3D10DDIRESOURCE_TEXTURE2D) {
            WaitDxvkIdle(DEV(h), 0x7FFFFFFF);
            if ((InterlockedIncrement(&waits) % 2000) == 1) Log("upload wait: %ld uploads waited for", waits);
        }
    }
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
    memset(o, 0, sizeof(SWR_SRV));   /* 0.66.0: destroy looks at the list members */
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
            if (r->Drop) TrView(r, &vd.Texture2DArray.MostDetailedMip, &vd.Texture2DArray.MipLevels);   /* 0.65.0 */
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
    if (r && r->Keep && vd.ViewDimension != D3D11_SRV_DIMENSION_UNKNOWN) {   /* 0.66.0: made when it is set for a shader */
        SWR_SRV *sv = (SWR_SRV *)o;
        sv->Res = r; sv->Made = NULL; sv->Desc = vd;
        TkAddView(sv);
        return;
    }
    if (r && r->Res && vd.ViewDimension != D3D11_SRV_DIMENSION_UNKNOWN)
        hr = ID3D11Device_CreateShaderResourceView(d->Dev, r->Res, &vd, (ID3D11ShaderResourceView **)&o->Obj);
    {   /* 0.44.0 */
        SWR_SRV *sv = (SWR_SRV *)o;
        sv->Res = SUCCEEDED(hr) ? r : NULL;
        sv->Made = SUCCEEDED(hr) && r ? r->Res : NULL;
        sv->Desc = vd;
        sv->Next = NULL;
    }
    static volatile LONG q;
    if (LogQuota(&q, 300)) Log("bridge: CreateShaderResourceView dim %u fmt %u -> 0x%08lX", (UINT)a->ResourceDimension, (UINT)a->Format,
        (unsigned long)hr);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateShaderResourceView"); }
}

/* 0.44.0: a view whose resource got another texture by a rotation is made again on it.
 * swrumd-srvstale.txt keeps the old (stale) view, to compare. */
static int g_srvKeep = -1;
static volatile LONG g_srvRemade, g_srvChecks;
static void SrvArray(ID3D11ShaderResourceView **v, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *hv)
{
    UINT i;
    for (i = 0; i < n; i++) {
        SWR_SRV *sv = (SWR_SRV *)hv[i].pDrvPrivate;
        if (sv && sv->Res && sv->Res->Keep) TkUse(sv);   /* 0.66.0 */
        if (sv && sv->Obj && sv->Res && sv->Res->Res && sv->Res->Res != sv->Made) {
            LONG k;
            if (g_srvKeep < 0) {
                g_srvKeep = TestFile("C:\\Users\\Public\\swrumd-srvstale.txt") != INVALID_FILE_ATTRIBUTES;
                Log("shader resource views made again after a rotation: %s (swrumd-srvstale.txt)", g_srvKeep ? "OFF (stale views kept)" : "on");
            }
            k = InterlockedIncrement(&g_srvRemade);
            if (k <= 10 || k % 2000 == 0) {
                USHORT w, h; UCHAR f;
                FtSize(sv->Res->Res, &w, &h, &f);
                Log("shader resource view of a rotated resource was stale (%ld so far): %ux%u fmt %u%s", k, w, h, f, g_srvKeep ? ", kept" : ", made again");
            }
            if (!g_srvKeep) {
                ID3D11Device *dev = NULL;
                ID3D11ShaderResourceView *nv = NULL;
                ID3D11Resource_GetDevice(sv->Res->Res, &dev);
                if (dev && SUCCEEDED(ID3D11Device_CreateShaderResourceView(dev, sv->Res->Res, &sv->Desc, &nv)) && nv) {
                    IUnknown_Release(sv->Obj);
                    sv->Obj = (IUnknown *)nv;
                }
                if (dev) ID3D11Device_Release(dev);
            }
            sv->Made = sv->Res->Res;
        }
        v[i] = OBJPTR(hv[i], ID3D11ShaderResourceView);
    }
}

static VOID APIENTRY BrDestroyShaderResourceView(D3D10DDI_HDEVICE h, D3D10DDI_HSHADERRESOURCEVIEW hv)
{
    SWR_SRV *v = (SWR_SRV *)hv.pDrvPrivate;
    (void)h;
    TkDropView(v);
    if (v->Obj) IUnknown_Release(v->Obj);
    v->Obj = NULL;
    v->Res = NULL;
}

#define SRV_SETTER(Name, Call)                                                                            \
    static VOID APIENTRY Name(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HSHADERRESOURCEVIEW *hv) \
    {                                                                                                     \
        ID3D11ShaderResourceView *v[D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT];                        \
        if (n > D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT) n = D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT; \
        TkBind(DEV(h), #Name[2], start, n, hv);   /* 0.66.0: before SrvArray */                            \
        SrvArray(v, n, hv);                                                                               \
        FtAdd('s', NULL, NULL, #Name[2], (LONG)start, (LONG)n, 0, 0);   /* 0.48.0 */                       \
        if (start == 0 && n && #Name[2] == 'P' && FtOn()) {                         \
            ID3D11Resource *fr = NULL;                                                                    \
            if (v[0]) { ID3D11View_GetResource((ID3D11View *)v[0], &fr); if (fr) ID3D11Resource_Release(fr); } \
            FtAdd('P', fr, NULL, 0, 0, 0, 0, 0);                                                          \
        }                                                                                                 \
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

/* 0.72.0: the bound views die with their device */
static void RtDevGone(void *dev) { if (dev == g_rtDev) { g_rtN = 0; g_rtDsv = NULL; g_rtDev = NULL; } }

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
    if (hr == S_FALSE && DevLostTell(d, "QueryGetData")) return;   /* 0.72.0: it would never be ready */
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
    BYTE *dxbc;
    HRESULT hr;
    (void)rt;
    if (!nin && !nout) ShSigFromCode(code, in, &nin, out, &nout, 64);   /* 0.66.0 */
    dxbc = ShBuildDxbc(code, in, nin, out, nout, &size);
    o->Kind = 2;
    o->Obj = NULL;
    hr = ID3D11Device_CreateGeometryShader(d->Dev, dxbc, size, NULL, (ID3D11GeometryShader **)&o->Obj);
    Log("bridge: CreateGeometryShader %u dwords, %u in / %u out -> 0x%08lX", code[1], nin, nout, (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateGeometryShader"); }
}

/* 0.66.0: stream output (Unity bends its characters with it). The code is a geometry shader, or a vertex (domain) shader
 * whose outputs go through as they are, or missing: then the declaration is all there is. DXVK finds an output by name and
 * number: one entry for each register, named by the register (ShSigChunk). */
static VOID APIENTRY BrCreateGeometryShaderSo(D3D10DDI_HDEVICE hDevice, const D3D11DDIARG_CREATEGEOMETRYSHADERWITHSTREAMOUTPUT *a,
                                              D3D10DDI_HSHADER hs, D3D10DDI_HRTSHADER rt, const D3D11_1DDIARG_STAGE_IO_SIGNATURES *sig)
{
    static const UINT nocode[3] = { 0x00010040, 3, 0x0100003E };   /* vs_4_0: ret */
    SWR_DEV *d = DEV(hDevice);
    SWR_OBJ *o = OBJ(hs);
    const UINT *code = a->pShaderCode ? a->pShaderCode : nocode;
    SH_SIG in[64], out[64], one[64];
    D3D11_SO_DECLARATION_ENTRY so[D3D11_SO_STREAM_COUNT * D3D11_SO_OUTPUT_COMPONENT_COUNT];
    UINT nin = 0, nout = 0, none = 0, size = 0, i, k, n = 0;
    BYTE *dxbc;
    HRESULT hr;
    (void)rt;
    ShSigFromCode(code, in, &nin, out, &nout, 64);
    if (!nout && sig) nout = ShSigFrom(out, 64, sig->pOutputSignature, sig->NumOutputSignatureEntries);
    for (i = 0; i < nout; i++) {   /* one entry for each register */
        for (k = 0; k < none && one[k].Register != out[i].Register; k++) ;
        if (k == none) one[none++] = out[i];
        else { one[k].Mask |= out[i].Mask; if (!one[k].SystemValue) one[k].SystemValue = out[i].SystemValue; }
    }
    if (!nout)
        for (i = 0; i < a->NumEntries; i++)
            if (a->pOutputStreamDecl[i].RegisterIndex < 32) ShSigAdd(one, &none, 64, a->pOutputStreamDecl[i].RegisterIndex, a->pOutputStreamDecl[i].RegisterMask & 0xF, 0);
    for (i = 0; i < a->NumEntries && n < sizeof(so) / sizeof(so[0]); i++) {
        const D3D11DDIARG_STREAM_OUTPUT_DECLARATION_ENTRY *e = &a->pOutputStreamDecl[i];
        UINT m = e->RegisterMask & 0xF, first = 0, count = 0, base = 0;
        while (m && !((m >> first) & 1)) first++;
        for (k = 0; k < 4; k++) count += (m >> k) & 1;
        if (!count) continue;
        for (k = 0; k < none && one[k].Register != e->RegisterIndex; k++) ;
        if (k < none) while (one[k].Mask && !((one[k].Mask >> base) & 1)) base++;
        so[n].Stream = e->Stream;
        so[n].SemanticName = k < none ? "TEXCOORD" : NULL;   /* NULL: a gap in the buffer */
        so[n].SemanticIndex = e->RegisterIndex;
        so[n].StartComponent = (BYTE)(k < none && first > base ? first - base : 0);
        so[n].ComponentCount = (BYTE)count;
        so[n].OutputSlot = (BYTE)e->OutputSlot;
        n++;
    }
    dxbc = ShBuildDxbc(code, in, nin, one, none, &size);
    o->Kind = 2;
    o->Obj = NULL;
    hr = ID3D11Device_CreateGeometryShaderWithStreamOutput(d->Dev, dxbc, size, so, n, a->BufferStridesInBytes, a->NumStrides,
                                                           a->RasterizedStream, NULL, (ID3D11GeometryShader **)&o->Obj);
    Log("bridge: CreateGeometryShaderWithStreamOutput %s version 0x%08X, %u in / %u out, %u entries, %u strides (%u), raster %d -> 0x%08lX",
        a->pShaderCode ? "code" : "no code", code[0], nin, none, n, a->NumStrides, a->NumStrides ? a->BufferStridesInBytes[0] : 0,
        (int)a->RasterizedStream, (unsigned long)hr);
    free(dxbc);
    if (FAILED(hr)) { o->Obj = NULL; DevError(d, hr, "CreateGeometryShaderWithStreamOutput"); }
}

static VOID APIENTRY BrDrawAuto(D3D10DDI_HDEVICE h)
{
    ID3D11DeviceContext_DrawAuto(DEV(h)->Ctx);
}

static VOID APIENTRY BrGsSetShader(D3D10DDI_HDEVICE h, D3D10DDI_HSHADER hs)
{
    ID3D11DeviceContext_GSSetShader(DEV(h)->Ctx, OBJPTR(hs, ID3D11GeometryShader), NULL, 0);
}

static VOID APIENTRY BrGsSetConstantBuffers(D3D10DDI_HDEVICE h, UINT start, UINT n, const D3D10DDI_HRESOURCE *res,
                                            const UINT *first, const UINT *num)
{
    CbSet(h, 2, start, n, res, first, num);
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
    f->pfnDestroyShaderResourceView = BrDestroyShaderResourceView;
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
    f->pfnCreateGeometryShaderWithStreamOutput = BrCreateGeometryShaderSo;
    f->pfnDrawAuto = BrDrawAuto;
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
