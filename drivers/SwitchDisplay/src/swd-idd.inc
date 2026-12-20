/* swd-idd.inc - W8b3a (switchdisplay 1.11.0): the indirect display (SwitchIdd) hands the
 * frames DWM composed on GM20B to the panel.
 *
 * The IDD host calls D3DKMTEscape on this adapter with SWD_IDD_ESCAPE:
 *   'SWDV'  version query: Version = SWD_VERSION. 1.11.7: Width bit 0 in = use the old
 *           1 ms delay while waiting for a flip (a test switch; also clears the counters)
 *   'SWDF'  frame: Pixels = user address of a BGRA image (Width x Height, Pitch bytes per row)
 *           in the calling process, rows [Top, Bottom) changed. The escape runs in the
 *           caller's thread, so the buffer is probed and locked here and copied (rotated
 *           like a DWM present) into the panel scanout buffer. With a second panel
 *           buffer (G2c, or DoubleBuffer) it draws into the back buffer and flips, like
 *           a present (1.11.1; 1.11.0 refused every frame there).
 *           1.11.2: a whole frame is rotated in 16x64 tiles (the source reads stay in
 *           cache) and flipped without the forward copy, which read the write-combined
 *           front buffer back (1.11.1: 61 ms of CPU per frame).
 * While IDD frames arrive (the last one under SWD_IDD_HOLD_MS ago) the panel ignores
 * DWM's own presents to it, so the two pictures do not fight.
 *   'SWDK'  keep-alive while the desktop is still (no new frame): keeps the panel held
 *   'SWDR'  release: DWM's own presents reach the panel again
 *   'SWDT'  (1.13.17, GPU mode) like 'SWDF', but Version (in) = the VidPn source the frame
 *           was composed for: it goes to the screens that source drives now (panel, TV, both)
 * If the IDD host dies, the hold ends by itself after SWD_IDD_HOLD_MS.
 */
#define SWD_IDD_MAGIC_VER    0x56445753u   /* 'SWDV' */
#define SWD_IDD_MAGIC_FRAME  0x46445753u   /* 'SWDF' */
#define SWD_IDD_MAGIC_KEEP   0x4B445753u   /* 'SWDK' */
#define SWD_IDD_MAGIC_REL    0x52445753u   /* 'SWDR' */
#define SWD_IDD_MAGIC_SRC    0x54445753u   /* 'SWDT' */
#define SWD_IDD_PANEL_ONLY   0xFFFFFFFFu   /* 'SWDF': no source given */
#define SWD_IDD_HOLD_MS      2000u

typedef struct _SWD_IDD_ESCAPE {
    ULONG   Magic;
    ULONG   Version;        /* out */
    ULONG   Width, Height, Pitch;
    ULONG   Top, Bottom;
    ULONG   Result;         /* out: 0 shown, 1 panel not active/asleep, 2 panel buffer busy */
    ULONG64 Pixels;
} SWD_IDD_ESCAPE;

static volatile LONG gIddFrames, gIddSkipped, gIddErrors, gIddLastStatus;
static volatile LONG64 gIddLastTick;    /* KeQueryInterruptTime of the last frame shown */
static volatile LONG64 gIddCopyUs;
static volatile LONG gIddStale;
static volatile LONG gIddGpuFrames, gIddGpuFails, gIddGpuLast;   /* 1.11.5 */
static volatile LONG gIddGpuBusyWaits, gIddGpuBusyLost;           /* 1.11.6: frames that waited for the GPU gate / gave up */
static volatile LONG64 gIddGpuBusyUs;                             /* 1.11.6: total time waited */
static volatile LONG64 gIddLockUs, gIddRotUs, gIddFlipUs;   /* 1.11.3: where the escape time goes */         /* 1.11.2: the back buffer is a frame behind */

/* 1.13.17: TV frames in GPU mode */
static volatile LONG gTvFrames, gTvGpuFrames, gTvBusy, gTvNoShow, gTvFrameShape;
static volatile LONG64 gTvFrameUs;

/* 1.13.36: where the slowest frame since start spent its time, and how many took over 200 ms.
 * Not counted: the wait for the previous flip of the panel (SwdFlipDrawIndex).
 * Phases: 0 lock pages, 1 map, 2 TV, 3 panel lock, 4 panel copy, 5 panel flip, 6 unlock pages. */
#define IDD_PH 7
static volatile LONG gIddSlowUs, gIddSlowCount;
static volatile LONG gIddSlowPh[IDD_PH];
static VOID SwdIddSlow(SWD_IDD_ESCAPE *E, BOOLEAN Out, const ULONG *Ph)
{
    ULONG i, total = 0u, top = 0u;
    for (i = 0; i < IDD_PH; i++) { total += Ph[i]; if (Ph[i] > Ph[top]) top = i; }
    if (total > 200000u) InterlockedIncrement(&gIddSlowCount);
    if (total > (ULONG)gIddSlowUs) {
        InterlockedExchange(&gIddSlowUs, (LONG)total);
        for (i = 0; i < IDD_PH; i++) InterlockedExchange(&gIddSlowPh[i], (LONG)Ph[i]);
    }
    /* to swrumd: total us in the driver, longest phase (bits 60..63) and its us (32..59) */
    if (Out) E->Pixels = (ULONG64)total | ((ULONG64)(Ph[top] & 0x0FFFFFFFu) << 32) | ((ULONG64)top << 60);
}

static BOOLEAN SwdIddOwnsPanel(VOID)
{
    LONG64 t = InterlockedCompareExchange64(&gIddLastTick, 0, 0);
    return t != 0 && (ULONG64)(KeQueryInterruptTime() - (ULONG64)t) < (ULONG64)SWD_IDD_HOLD_MS * 10000ull;
}

static VOID SwdIddFlushCounters(VOID)
{
    {
        static const PCWSTR ph[IDD_PH] = { L"IddSlow0LockUs", L"IddSlow1MapUs", L"IddSlow2TvUs", L"IddSlow3PanelLockUs",
                                           L"IddSlow4CopyUs", L"IddSlow5FlipUs", L"IddSlow6UnlockUs" };
        ULONG i;
        RegPutDword(L"FrameNoSync", (ULONG)gFrameNoSync);
        RegPutDword(L"FrameClosed", (ULONG)gFrameClosed);
        RegPutDword(L"IddSlowUs", (ULONG)gIddSlowUs);
        RegPutDword(L"IddSlowCount", (ULONG)gIddSlowCount);
        for (i = 0; i < IDD_PH; i++) RegPutDword(ph[i], (ULONG)gIddSlowPh[i]);
    }
    RegPutDword(L"IddFrames", (ULONG)gIddFrames);
    RegPutDword(L"IddSkipped", (ULONG)gIddSkipped);
    RegPutDword(L"IddErrors", (ULONG)gIddErrors);
    RegPutDword(L"IddLastStatus", (ULONG)gIddLastStatus);
    RegPutDword(L"IddCopyUsAvg", gIddFrames ? (ULONG)(gIddCopyUs / gIddFrames) : 0u);
    RegPutDword(L"IddLockUsAvg", gIddFrames ? (ULONG)(gIddLockUs / gIddFrames) : 0u);
    RegPutDword(L"IddRotUsAvg", gIddFrames ? (ULONG)(gIddRotUs / gIddFrames) : 0u);
    RegPutDword(L"IddFlipUsAvg", gIddFrames ? (ULONG)(gIddFlipUs / gIddFrames) : 0u);
    RegPutDword(L"FlipOldWait", (ULONG)gFlipOldWait);
    RegPutDword(L"FlipWaits", (ULONG)gFlipWaits);
    RegPutDword(L"FlipPauses", (ULONG)gFlipPauses);
    RegPutDword(L"FlipPauseUsAvg", gFlipPauses ? (ULONG)(gFlipPauseUs / gFlipPauses) : 0u);
    RegPutDword(L"TvFrames", (ULONG)gTvFrames);
    RegPutDword(L"TvGpuFrames", (ULONG)gTvGpuFrames);
    RegPutDword(L"TvFrameBusy", (ULONG)gTvBusy);
    RegPutDword(L"TvFrameUsAvg", gTvFrames ? (ULONG)(gTvFrameUs / gTvFrames) : 0u);
    RegPutDword(L"TvFrameShape", (ULONG)gTvFrameShape);
    RegPutDword(L"IddNoScreen", (ULONG)gTvNoShow);
    RegPutDword(L"IddGpuFrames", (ULONG)gIddGpuFrames);
    RegPutDword(L"IddGpuFails", (ULONG)gIddGpuFails);
    RegPutDword(L"IddGpuLastStatus", (ULONG)gIddGpuLast);
    RegPutDword(L"IddGpuBusyWaits", (ULONG)gIddGpuBusyWaits);
    RegPutDword(L"IddGpuBusyLost", (ULONG)gIddGpuBusyLost);
    RegPutDword(L"IddGpuBusyUsAvg", gIddGpuBusyWaits ? (ULONG)(gIddGpuBusyUs / gIddGpuBusyWaits) : 0u);
}

/* Whole-frame rotated copy, tile by tile: each tile writes 16 short destination rows
 * (write-combined, contiguous) and reads 64 source rows x 16 pixels (cached). */
static VOID SwdIddRotate(PSWD_CONTEXT Ctx, PUCHAR Dest, const UCHAR *Src, LONG Pitch, LONG Ws, LONG Hs,
                         D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Rot)
{
    LONG dw = Hs, dh = Ws, tx, ty, dx, dy, ex, ey;
    if (dw > (LONG)Ctx->FbWidth) dw = (LONG)Ctx->FbWidth;
    if (dh > (LONG)Ctx->FbHeight) dh = (LONG)Ctx->FbHeight;
#define IDDPX(x, y) (((const ULONG *)(Src + (SIZE_T)(y) * (SIZE_T)Pitch))[(x)])
    for (ty = 0; ty < dh; ty += 16) {
        ey = ty + 16 < dh ? ty + 16 : dh;
        for (tx = 0; tx < dw; tx += 64) {
            ex = tx + 64 < dw ? tx + 64 : dw;
            for (dy = ty; dy < ey; dy++) {
                ULONG *d = (ULONG *)(Dest + (SIZE_T)dy * Ctx->FbPitch);
                if (Rot == D3DKMDT_VPPR_ROTATE90) {
                    for (dx = tx; dx < ex; dx++) d[dx] = IDDPX(dy, Hs - 1 - dx);
                } else {
                    for (dx = tx; dx < ex; dx++) d[dx] = IDDPX(Ws - 1 - dy, dx);
                }
            }
        }
    }
#undef IDDPX
}

/* 1.11.5: an unrotated whole frame goes to the panel buffer through switchgpu's copy
 * engine (IOCTL_SWGPU_PRESENT_BLIT, ~5 GB/s) instead of the CPU (~5 ms into
 * write-combined memory). Returns TRUE when the GPU wrote it; *KeepMdl when the copy
 * may still be running (the source pages must stay locked for good). */
#define SWD_IDD_BUSY_MAX_US 6000u
static BOOLEAN SwdIddGpu(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E, PMDL Src, LONG Index, BOOLEAN Tv, PBOOLEAN KeepMdl)
{
    DXGKARG_PRESENT_DISPLAYONLY one;
    RECT rc;
    PMDL dst;
    NTSTATUS st;
    ULONG dstPitch = Tv ? Ctx->TvPitch : Ctx->FbPitch;
    if (!Ctx->IddGpu || gGpuDisabled || Ctx->GpuTarget == NULL) return FALSE;
    if ((LONGLONG)KeQueryInterruptTime() < InterlockedCompareExchange64(&gGpuRetryAfter, 0, 0)) return FALSE;
    dst = Index ? (Tv ? Ctx->TvFlip.Mdl : Ctx->FbFlip.Mdl) : SwdFlipMdl0(Ctx, Tv);
    if (dst == NULL) { InterlockedIncrement(&gGpuNoDst); return FALSE; }
    RtlZeroMemory(&one, sizeof(one));
    rc.left = 0; rc.top = 0; rc.right = (LONG)E->Width; rc.bottom = (LONG)E->Height;
    one.Pitch = (LONG)E->Pitch;
    one.NumDirtyRects = 1;
    one.pDirtyRect = &rc;
    st = SwdGpuRects(Ctx, &one, Src, dst, 0, (LONG)E->Height, (LONG)E->Width, dstPitch);
    /* 1.11.6: BUSY only means that another request (DWM's fence wait, its L2 flush, a submit)
     * holds switchgpu's gate right now, usually for well under 1 ms. 1.11.5 then left the GPU
     * alone for a whole second: ~30 frames copied by the CPU (~14 ms each instead of ~2 ms) per
     * refusal, 30-50 % of all frames. Try again for up to 6 ms; if it is still busy, only this
     * frame goes to the CPU. */
    if (st == STATUS_DEVICE_BUSY) {
        LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f);
        ULONG us = 0u;
        while (st == STATUS_DEVICE_BUSY && us < SWD_IDD_BUSY_MAX_US) {
            if (us < 1000u) KeStallExecutionProcessor(20u);
            else {
                LARGE_INTEGER d;
                d.QuadPart = -5000ll;
                KeDelayExecutionThread(KernelMode, FALSE, &d);
            }
            st = SwdGpuRects(Ctx, &one, Src, dst, 0, (LONG)E->Height, (LONG)E->Width, dstPitch);
            us = SwdGpuUs(t0, f);
        }
        InterlockedIncrement(&gIddGpuBusyWaits);
        InterlockedAdd64(&gIddGpuBusyUs, us);
    }
    InterlockedExchange(&gIddGpuLast, (LONG)st);
    if (NT_SUCCESS(st)) { InterlockedIncrement(&gIddGpuFrames); return TRUE; }
    InterlockedIncrement(&gIddGpuFails);
    if (st == STATUS_DEVICE_BUSY) { InterlockedIncrement(&gIddGpuBusyLost); return FALSE; }
    if (st == STATUS_DEVICE_NOT_READY) {
        InterlockedExchange64(&gGpuRetryAfter, (LONGLONG)KeQueryInterruptTime() + 10000000LL);
        return FALSE;
    }
    if (st == SWGPU_BLIT_DMA_UNSAFE) {
        if (Tv) Ctx->TvDmaUnsafe = TRUE;
        else Ctx->FbDmaUnsafe = TRUE;
        *KeepMdl = TRUE;
        InterlockedExchange(&gGpuDisabled, 1);
        return TRUE;
    }
    return FALSE;
}

/* 1.13.17: a whole frame to the TV buffer, upright. Mdl: the source pages for the GPU copy
 * (NULL = CPU only). Baked: the rotation already in the picture. */
static BOOLEAN SwdTvFrame(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E, PMDL Mdl, PUCHAR Src,
                          D3DKMDT_VIDPN_PRESENT_PATH_ROTATION Baked, PBOOLEAN KeepMdl)
{
    LONG ws = (LONG)E->Width, hs = (LONG)E->Height;
    LONG tw = IsRotated(Baked) ? hs : ws, th = IsRotated(Baked) ? ws : hs;
    LARGE_INTEGER f, t0 = KeQueryPerformanceCounter(&f);
    BOOLEAN shown = FALSE;
    if (Ctx->DoubleBuffer) {
        if (!SwdFlipLock(&Ctx->TvLock)) { InterlockedIncrement(&Ctx->F4LockTimeouts); InterlockedIncrement(&gTvBusy); return FALSE; }
    } else TvLock(Ctx);
    if (Ctx->TvVa && !Ctx->TvDmaUnsafe) {
        LONG index;
        RECT rc;
        if (tw != Ctx->TvLastW || th != Ctx->TvLastH || Baked != Ctx->TvLastBaked) {
            /* another shape: black borders in both buffers */
            if (Ctx->TvFlip.Second) SwdFlipClear(Ctx, TRUE);
            else TvClear(Ctx);
            Ctx->TvLastW = tw;
            Ctx->TvLastH = th;
            Ctx->TvLastBaked = Baked;
            InterlockedExchange(&gTvFrameShape, (LONG)(((ULONG)tw << 16) | (ULONG)th));
        }
        index = Ctx->TvFlip.Second ? SwdFlipDrawIndex(Ctx, TRUE) : 0;
        if (Mdl != NULL && Baked == D3DKMDT_VPPR_IDENTITY && ws == (LONG)Ctx->TvW && hs == (LONG)Ctx->TvH &&
            SwdIddGpu(Ctx, E, Mdl, index, TRUE, KeepMdl)) {
            InterlockedIncrement(&gTvGpuFrames);
        } else {
            rc.left = 0; rc.top = 0; rc.right = ws; rc.bottom = hs;
            TvBlt(Ctx, SwdFlipVa(Ctx, TRUE, index), NULL, Src, 0, (LONG)E->Pitch, rc, ws, hs, Baked);
        }
        KeMemoryBarrier();
        if (!Ctx->TvDmaUnsafe && Ctx->TvFlip.Second && Ctx->TvFlip.Enabled) SwdFlipPost(Ctx, TRUE, index);
        InterlockedIncrement(&Ctx->TvPresents);
        InterlockedIncrement(&gTvFrames);
        InterlockedAdd64(&gTvFrameUs, SwdGpuUs(t0, f));
        shown = TRUE;
    }
    TvUnlock(Ctx);
    return shown;
}

/* What the picture of a source already contains: DWM hands the panel's source over in the
 * panel's orientation (720x1280), a TV-only source and CDD's surface are upright. */
static D3DKMDT_VIDPN_PRESENT_PATH_ROTATION SwdBakedRotation(PSWD_CONTEXT Ctx, ULONG Sid, ULONG W, ULONG H)
{
    if (Sid <= 1 && Sid == Ctx->PanelSrc && W == Ctx->FbWidth && H == Ctx->FbHeight) return Ctx->Rotation;
    return D3DKMDT_VPPR_IDENTITY;
}

static NTSTATUS SwdIddFrame(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E, ULONG Sid)
{
    BOOLEAN toPanel = TRUE, toTv = FALSE, shown = FALSE;
    BOOLEAN keepMdl = FALSE;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot;
    LONG ws = (LONG)E->Width, hs = (LONG)E->Height;
    SIZE_T len;
    PMDL mdl;
    PUCHAR src;
    RECT rc;
    NTSTATUS st = STATUS_SUCCESS;
    LARGE_INTEGER f, t0, tl, tr, tp;
    ULONG ph[IDD_PH] = {0};

    if (ws <= 0 || hs <= 0 || ws > 4096 || hs > 4096 || E->Pitch < (ULONG)ws * 4u || E->Pitch > 65536u ||
        E->Pixels == 0 || E->Top >= E->Bottom || E->Bottom > E->Height)
        return STATUS_INVALID_PARAMETER;
    if (Sid != SWD_IDD_PANEL_ONLY) {
        if (Sid > MaxSource(Ctx)) return STATUS_INVALID_PARAMETER;
        toPanel = Ctx->Active && Ctx->PanelSrc == Sid;
        toTv = Ctx->TvSrc == Sid && Ctx->TvVa != NULL && !Ctx->SystemDisplay;
        if (!toPanel && !toTv) InterlockedIncrement(&gTvNoShow);
    }
    if (!Ctx->FbVa || Ctx->FbDmaUnsafe || Ctx->SystemDisplay || Ctx->MonitorOff) toPanel = FALSE;
    if (!toPanel && !toTv) {
        E->Result = 1;
        InterlockedIncrement(&gIddSkipped);
        return STATUS_SUCCESS;
    }
    /* The landscape IDD picture goes on the portrait panel with the panel's current
     * rotation (kept from the last commit even when Windows no longer uses the panel). */
    if ((ULONG)ws == Ctx->FbWidth && (ULONG)hs == Ctx->FbHeight) rot = D3DKMDT_VPPR_IDENTITY;
    else rot = IsRotated(Ctx->Rotation) ? Ctx->Rotation : D3DKMDT_VPPR_ROTATE90;

    tl = KeQueryPerformanceCounter(&f);
    len = (SIZE_T)E->Height * E->Pitch;
    mdl = IoAllocateMdl((PVOID)(ULONG_PTR)E->Pixels, (ULONG)len, FALSE, FALSE, NULL);
    if (!mdl) return STATUS_INSUFFICIENT_RESOURCES;
    __try {
        MmProbeAndLockPages(mdl, UserMode, IoReadAccess);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        st = GetExceptionCode();
    }
    if (!NT_SUCCESS(st)) { IoFreeMdl(mdl); return st; }
    ph[0] = SwdGpuUs(tl, f);
    tp = KeQueryPerformanceCounter(NULL);
    src = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    ph[1] = SwdGpuUs(tp, f);
    if (src && toTv) {
        tp = KeQueryPerformanceCounter(NULL);
        shown = SwdTvFrame(Ctx, E, mdl, src, SwdBakedRotation(Ctx, Sid, E->Width, E->Height), &keepMdl);
        ph[2] = SwdGpuUs(tp, f);
        E->Result = shown ? 0u : 2u;
        if (shown) {
            InterlockedExchange64(&gIddLastTick, (LONG64)KeQueryInterruptTime());
            if (!toPanel) InterlockedIncrement(&gIddFrames);
        } else if (!toPanel) InterlockedIncrement(&gIddSkipped);
    }
    if (src && toPanel) {
        BOOLEAN locked;
        tp = KeQueryPerformanceCounter(NULL);
        locked = Ctx->DoubleBuffer && SwdFlipLock(&Ctx->FbLock);
        ph[3] = SwdGpuUs(tp, f);
        if (Ctx->DoubleBuffer && !locked) {
            E->Result = 2;
            InterlockedIncrement(&gIddSkipped);
        } else if (Ctx->FbDmaUnsafe) {
            E->Result = 1;
            InterlockedIncrement(&gIddSkipped);
        } else {
            LONG index = Ctx->FbFlip.Second ? SwdFlipDrawIndex(Ctx, FALSE) : 0;
            /* 1.11.4: an unrotated whole frame (SwitchIdd portrait=1: Windows already
             * rotated it) is copied and flipped the same way, without the forward copy. */
            BOOLEAN whole = E->Top == 0 && E->Bottom == E->Height &&
                (rot == D3DKMDT_VPPR_ROTATE90 || rot == D3DKMDT_VPPR_ROTATE270 || rot == D3DKMDT_VPPR_IDENTITY);
            t0 = KeQueryPerformanceCounter(&f);
            InterlockedAdd64(&gIddLockUs, SwdGpuUs(tl, f));
            rc.left = 0; rc.right = ws; rc.top = (LONG)E->Top; rc.bottom = (LONG)E->Bottom;
            if (whole && rot == D3DKMDT_VPPR_IDENTITY && (LONG)E->Width <= (LONG)Ctx->FbWidth &&
                SwdIddGpu(Ctx, E, mdl, index, FALSE, &keepMdl)) {
                /* GPU copy done (or quarantined) */
            } else if (whole && rot != D3DKMDT_VPPR_IDENTITY) SwdIddRotate(Ctx, SwdFlipVa(Ctx, FALSE, index), src, (LONG)E->Pitch, ws, hs, rot);
            else BltRect(Ctx, SwdFlipVa(Ctx, FALSE, index), NULL, src, 0, (LONG)E->Pitch, rc, ws, hs, rot);
            tr = KeQueryPerformanceCounter(NULL);
            ph[4] = SwdGpuUs(t0, f);
            InterlockedAdd64(&gIddRotUs, ph[4]);
            if (whole && Ctx->FbFlip.Second && !Ctx->DcStopped) {
                /* The whole picture is new: flip, no forward copy. Without flipping
                 * (Enabled off) it was drawn into the front buffer already. */
                KeMemoryBarrier();
                if (Ctx->FbFlip.Enabled) {
                    SwdFlipPost(Ctx, FALSE, index);
                    InterlockedExchange(&gIddStale, 1);
                }
            } else if (Ctx->FbFlip.Second) {
                /* Flip to the new picture and bring the other buffer up to date, the way a
                 * present with one dirty rect does (CPU forward). */
                DXGKARG_PRESENT_DISPLAYONLY one;
                RtlZeroMemory(&one, sizeof(one));
                one.NumDirtyRects = 1;
                one.pDirtyRect = &rc;
                SwdPresentForward(Ctx, &one, FALSE, index, ws, hs, rot, FALSE, FALSE);
            }
            KeMemoryBarrier();
            ph[5] = SwdGpuUs(tr, f);
            InterlockedAdd64(&gIddFlipUs, ph[5]);
            InterlockedAdd64(&gIddCopyUs, SwdGpuUs(t0, f));
            InterlockedExchange64(&gIddLastTick, (LONG64)KeQueryInterruptTime());
            InterlockedIncrement(&gIddFrames);
            E->Result = 0;
        }
        if (locked) SwdFlipUnlock(&Ctx->FbLock);
    } else if (!src) {
        st = STATUS_INSUFFICIENT_RESOURCES;
    }
    tp = KeQueryPerformanceCounter(NULL);
    if (!keepMdl) {
        MmUnlockPages(mdl);
        IoFreeMdl(mdl);
    }
    ph[6] = SwdGpuUs(tp, f);
    SwdIddSlow(E, Sid != SWD_IDD_PANEL_ONLY, ph);
    return st;
}

/* 1.13.6: a whole BGRA frame already in kernel memory (CDD blt in GPU mode) to the panel. */
static VOID SwdKernelFrame(PSWD_CONTEXT Ctx, PUCHAR Src, LONG Ws, LONG Hs, LONG Pitch)
{
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot;
    RECT rc;
    BOOLEAN locked;
    LONG index;
    if (!Ctx->FbVa || Ctx->FbDmaUnsafe || Ctx->SystemDisplay || Ctx->MonitorOff || Ws <= 0 || Hs <= 0 || Ws > 4096 || Hs > 4096)
        return;
    if ((ULONG)Ws == Ctx->FbWidth && (ULONG)Hs == Ctx->FbHeight) rot = D3DKMDT_VPPR_IDENTITY;
    else rot = IsRotated(Ctx->Rotation) ? Ctx->Rotation : D3DKMDT_VPPR_ROTATE90;
    locked = Ctx->DoubleBuffer && SwdFlipLock(&Ctx->FbLock);
    if (Ctx->DoubleBuffer && !locked) return;
    index = Ctx->FbFlip.Second ? SwdFlipDrawIndex(Ctx, FALSE) : 0;
    rc.left = 0; rc.top = 0; rc.right = Ws; rc.bottom = Hs;
    if (rot != D3DKMDT_VPPR_IDENTITY) SwdIddRotate(Ctx, SwdFlipVa(Ctx, FALSE, index), Src, Pitch, Ws, Hs, rot);
    else BltRect(Ctx, SwdFlipVa(Ctx, FALSE, index), NULL, Src, 0, Pitch, rc, Ws, Hs, rot);
    if (Ctx->FbFlip.Second && !Ctx->DcStopped) {
        KeMemoryBarrier();
        if (Ctx->FbFlip.Enabled) { SwdFlipComplete(Ctx, FALSE, index); InterlockedExchange(&gIddStale, 1); }
    }
    KeMemoryBarrier();
    if (locked) SwdFlipUnlock(&Ctx->FbLock);
}

/* 1.13.37: swrumd sends its frames with NoAdapterSynchronization: the escape then does not wait for
 * dxgkrnl's adapter lock (one boot, 12 s each way: longest escape 96-119 ms with the lock, 18 ms
 * without; the usual ~15 ms is the wait for the last flip, see SwdFlipSettle). In return dxgkrnl no longer keeps a frame apart from a mode change, power change
 * or stop, so this gate does: frames hold it shared, those calls (GateEnter) exclusive. */
static NTSTATUS SwdIddFrameGated(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E, ULONG Sid)
{
    NTSTATUS st = STATUS_SUCCESS;
    KeEnterCriticalRegion();
    ExAcquirePushLockShared(&gFrameGate);
    if (gFrameOpen) st = SwdIddFrame(Ctx, E, Sid);
    else {
        E->Result = 1;
        InterlockedIncrement(&gFrameClosed);
    }
    ExReleasePushLockShared(&gFrameGate);
    KeLeaveCriticalRegion();
    return st;
}

static NTSTATUS SwdIddEscape(PSWD_CONTEXT Ctx, const DXGKARG_ESCAPE *Esc)
{
    SWD_IDD_ESCAPE *e;
    NTSTATUS st;
    if (!Esc->pPrivateDriverData || Esc->PrivateDriverDataSize < sizeof(SWD_IDD_ESCAPE)) return STATUS_NOT_SUPPORTED;
    e = (SWD_IDD_ESCAPE *)Esc->pPrivateDriverData;
    if (e->Magic == SWD_IDD_MAGIC_VER) {
        e->Version = SWD_VERSION;
        InterlockedExchange(&gFlipOldWait, (LONG)(e->Width & 1u));
        InterlockedExchange(&gFlipPauses, 0);
        InterlockedExchange(&gFlipWaits, 0);
        InterlockedExchange64(&gFlipPauseUs, 0);
        return STATUS_SUCCESS;
    }
    if (e->Magic == SWD_IDD_MAGIC_KEEP) {
        e->Version = SWD_VERSION;
        if (InterlockedCompareExchange64(&gIddLastTick, 0, 0) != 0)
            InterlockedExchange64(&gIddLastTick, (LONG64)KeQueryInterruptTime());
        return STATUS_SUCCESS;
    }
    if (e->Magic == SWD_IDD_MAGIC_REL) {
        e->Version = SWD_VERSION;
        /* DWM's own presents draw dirty rects into the back buffer: bring it up to date
         * once (1.11.2 skips the per-frame forward copy). */
        if (InterlockedExchange(&gIddStale, 0) && Ctx->FbVa && Ctx->FbFlip.Second && Ctx->FbFlip.Enabled &&
            !Ctx->FbDmaUnsafe && (!Ctx->DoubleBuffer || SwdFlipLock(&Ctx->FbLock))) {
            LONG front;
            SwdFlipSettle(Ctx, FALSE);
            front = Ctx->FbFlip.Front;
            RtlCopyMemory(SwdFlipVa(Ctx, FALSE, 1 - front), SwdFlipVa(Ctx, FALSE, front), Ctx->FbFlip.Bytes);
            KeMemoryBarrier();
            if (Ctx->DoubleBuffer) SwdFlipUnlock(&Ctx->FbLock);
        }
        InterlockedExchange64(&gIddLastTick, 0);
        return STATUS_SUCCESS;
    }
    if (e->Magic != SWD_IDD_MAGIC_FRAME && e->Magic != SWD_IDD_MAGIC_SRC) return STATUS_NOT_SUPPORTED;
    {
        ULONG sid = e->Magic == SWD_IDD_MAGIC_SRC ? e->Version : SWD_IDD_PANEL_ONLY;
        e->Version = SWD_VERSION;
        if (e->Magic == SWD_IDD_MAGIC_SRC && sid == SWD_IDD_PANEL_ONLY) return STATUS_INVALID_PARAMETER;
        if (Esc->Flags.Value & 8u) InterlockedIncrement(&gFrameNoSync);
        st = SwdIddFrameGated(Ctx, e, sid);
    }
    if (!NT_SUCCESS(st)) {
        InterlockedIncrement(&gIddErrors);
        InterlockedExchange(&gIddLastStatus, (LONG)st);
    }
    return st;
}
