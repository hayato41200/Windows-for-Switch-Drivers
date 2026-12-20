/* 1.13.32: "Duplicate" in GPU mode. SetDisplayConfig(clone) ends with 1610 although the driver
 * refuses nothing, so Windows itself finds no usable combination.
 * KNOWN LIMITATION (2026-12-20): still unsolved. Every CloneFix bit below was tried on hardware with
 * 1260 explicit configurations each (SDC_VALIDATE); all end with 1610. Extend and TV only work.
 *   CloneTrace = 1  IsSupportedVidPn / EnumVidPnCofuncModality are written to Parameters\CloneNN
 *   CloneFix        bits, read at every call, only used while one source drives both targets:
 *     1 no Identity scaling for the TV path when the source size is not the TV size
 *     2 Stretched scaling for the TV path
 *     4 the TV path reports Identity rotation only
 *     8 Offset0 (path-independent rotation, WDDM 1.3): the TV copy is upright whatever the panel does
 *   1.13.33, for SDC_VALIDATE experiments (CommitVidPn refuses the sizes the panel cannot show):
 *     16 1280x720, 32 1920x1080, 64 1024x768 + 800x600 also offered as source modes
 *     128 target refresh written as 60000/1000   256 panel path: all scalings   512 panel path: Identity rotation only
 *     1024 DriverCloning in QueryVidPnHWCapability */
#define SWD_CLONE_LINES 64
static volatile LONG gCloneLine;

static BOOLEAN SwdIsClone(PSWD_CONTEXT Ctx, D3DKMDT_HVIDPNTOPOLOGY Topo, const DXGK_VIDPNTOPOLOGY_INTERFACE *TopoIf)
{
    ULONG a, b;
    if (!Ctx->Extend) return FALSE;
    a = SourceOfTarget(Topo, TopoIf, 0);
    b = SourceOfTarget(Topo, TopoIf, 1);
    return a != SWD_NOSRC && a == b;
}

static VOID SwdCloneTrace(PSWD_CONTEXT Ctx, D3DKMDT_HVIDPN hVidPn, PCWSTR What, ULONG Pivot, ULONG PivSrc, ULONG PivTgt,
                          NTSTATUS Result, ULONG Ok)
{
    const DXGK_VIDPN_INTERFACE *vidpn;
    D3DKMDT_HVIDPNTOPOLOGY topo;
    const DXGK_VIDPNTOPOLOGY_INTERFACE *topoIf;
    WCHAR line[360], name[16];
    size_t used = 0;
    ULONG t;
    LONG n;

    if (KeGetCurrentIrql() != PASSIVE_LEVEL || !gParamPath.Length || !RegGetDword(L"CloneTrace", 0)) return;
    if (!NT_SUCCESS(Ctx->Dxgk.DxgkCbQueryVidPnInterface(hVidPn, DXGK_VIDPN_INTERFACE_VERSION_V1, &vidpn))) return;
    if (!NT_SUCCESS(vidpn->pfnGetTopology(hVidPn, &topo, &topoIf))) return;
    n = InterlockedIncrement(&gCloneLine) - 1;
    (VOID)RtlStringCchPrintfW(line, RTL_NUMBER_OF(line), L"#%d %s piv %u %x>%x st %08x ok %u", n, What, Pivot, PivSrc, PivTgt, Result, Ok);
    for (t = 0; t <= MaxSource(Ctx); t++) {
        const D3DKMDT_VIDPN_PRESENT_PATH *path = NULL;
        ULONG s = SourceOfTarget(topo, topoIf, t), sw = 0, sh = 0, sf = 0, tw = 0, th = 0, hz = 0;
        SIZE_T sn = 0, tn = 0;
        D3DKMDT_HVIDPNSOURCEMODESET hs = NULL;
        D3DKMDT_HVIDPNTARGETMODESET ht = NULL;
        const DXGK_VIDPNSOURCEMODESET_INTERFACE *si = NULL;
        const DXGK_VIDPNTARGETMODESET_INTERFACE *ti = NULL;
        const D3DKMDT_VIDPN_SOURCE_MODE *sm = NULL;
        const D3DKMDT_VIDPN_TARGET_MODE *tm = NULL;
        if (s == SWD_NOSRC) continue;
        if (NT_SUCCESS(vidpn->pfnAcquireSourceModeSet(hVidPn, s, &hs, &si)) && hs) {
            (VOID)si->pfnGetNumModes(hs, &sn);
            if (NT_SUCCESS(si->pfnAcquirePinnedModeInfo(hs, &sm)) && sm) {
                sw = sm->Format.Graphics.PrimSurfSize.cx; sh = sm->Format.Graphics.PrimSurfSize.cy;
                sf = (ULONG)sm->Format.Graphics.PixelFormat;
                si->pfnReleaseModeInfo(hs, sm);
            }
            vidpn->pfnReleaseSourceModeSet(hVidPn, hs);
        }
        if (NT_SUCCESS(vidpn->pfnAcquireTargetModeSet(hVidPn, t, &ht, &ti)) && ht) {
            (VOID)ti->pfnGetNumModes(ht, &tn);
            if (NT_SUCCESS(ti->pfnAcquirePinnedModeInfo(ht, &tm)) && tm) {
                tw = tm->VideoSignalInfo.ActiveSize.cx; th = tm->VideoSignalInfo.ActiveSize.cy;
                hz = tm->VideoSignalInfo.VSyncFreq.Numerator;
                ti->pfnReleaseModeInfo(ht, tm);
            }
            vidpn->pfnReleaseTargetModeSet(hVidPn, ht);
        }
        if (!NT_SUCCESS(topoIf->pfnAcquirePathInfo(topo, s, t, &path)) || !path) continue;
        if (NT_SUCCESS(RtlStringCchLengthW(line, RTL_NUMBER_OF(line), &used)))
            (VOID)RtlStringCchPrintfW(line + used, RTL_NUMBER_OF(line) - used,
                L" | %u>%u sc %u/%x rot %u/%x src n%u %ux%u f%u tgt n%u %ux%u@%u", s, t,
                (ULONG)path->ContentTransformation.Scaling, *(const ULONG *)&path->ContentTransformation.ScalingSupport,
                (ULONG)path->ContentTransformation.Rotation, *(const ULONG *)&path->ContentTransformation.RotationSupport,
                (ULONG)sn, sw, sh, sf, (ULONG)tn, tw, th, hz);
        topoIf->pfnReleasePathInfo(topo, path);
    }
    if (!NT_SUCCESS(RtlStringCchLengthW(line, RTL_NUMBER_OF(line), &used))) return;
    (VOID)RtlStringCchPrintfW(name, RTL_NUMBER_OF(name), L"Clone%02u", (ULONG)n % SWD_CLONE_LINES);
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, name, REG_SZ, line, (ULONG)((used + 1) * sizeof(WCHAR)));
}
