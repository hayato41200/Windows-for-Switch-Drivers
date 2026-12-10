/* swd-idd.inc - W8b3a (switchdisplay 1.11.0): the indirect display (SwitchIdd) hands the
 * frames DWM composed on GM20B to the panel.
 *
 * The IDD host calls D3DKMTEscape on this adapter with SWD_IDD_ESCAPE:
 *   'SWDV'  version query: Version = SWD_VERSION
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
 * If the IDD host dies, the hold ends by itself after SWD_IDD_HOLD_MS.
 */
#define SWD_IDD_MAGIC_VER    0x56445753u   /* 'SWDV' */
#define SWD_IDD_MAGIC_FRAME  0x46445753u   /* 'SWDF' */
#define SWD_IDD_MAGIC_KEEP   0x4B445753u   /* 'SWDK' */
#define SWD_IDD_MAGIC_REL    0x52445753u   /* 'SWDR' */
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
static volatile LONG64 gIddLockUs, gIddRotUs, gIddFlipUs;   /* 1.11.3: where the escape time goes */         /* 1.11.2: the back buffer is a frame behind */

static BOOLEAN SwdIddOwnsPanel(VOID)
{
    LONG64 t = InterlockedCompareExchange64(&gIddLastTick, 0, 0);
    return t != 0 && (ULONG64)(KeQueryInterruptTime() - (ULONG64)t) < (ULONG64)SWD_IDD_HOLD_MS * 10000ull;
}

static VOID SwdIddFlushCounters(VOID)
{
    RegPutDword(L"IddFrames", (ULONG)gIddFrames);
    RegPutDword(L"IddSkipped", (ULONG)gIddSkipped);
    RegPutDword(L"IddErrors", (ULONG)gIddErrors);
    RegPutDword(L"IddLastStatus", (ULONG)gIddLastStatus);
    RegPutDword(L"IddCopyUsAvg", gIddFrames ? (ULONG)(gIddCopyUs / gIddFrames) : 0u);
    RegPutDword(L"IddLockUsAvg", gIddFrames ? (ULONG)(gIddLockUs / gIddFrames) : 0u);
    RegPutDword(L"IddRotUsAvg", gIddFrames ? (ULONG)(gIddRotUs / gIddFrames) : 0u);
    RegPutDword(L"IddFlipUsAvg", gIddFrames ? (ULONG)(gIddFlipUs / gIddFrames) : 0u);
    RegPutDword(L"IddGpuFrames", (ULONG)gIddGpuFrames);
    RegPutDword(L"IddGpuFails", (ULONG)gIddGpuFails);
    RegPutDword(L"IddGpuLastStatus", (ULONG)gIddGpuLast);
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
static BOOLEAN SwdIddGpu(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E, PMDL Src, LONG Index, PBOOLEAN KeepMdl)
{
    DXGKARG_PRESENT_DISPLAYONLY one;
    RECT rc;
    PMDL dst;
    NTSTATUS st;
    if (!Ctx->IddGpu || gGpuDisabled || Ctx->GpuTarget == NULL) return FALSE;
    if ((LONGLONG)KeQueryInterruptTime() < InterlockedCompareExchange64(&gGpuRetryAfter, 0, 0)) return FALSE;
    dst = Index ? Ctx->FbFlip.Mdl : SwdFlipMdl0(Ctx, FALSE);
    if (dst == NULL) { InterlockedIncrement(&gGpuNoDst); return FALSE; }
    RtlZeroMemory(&one, sizeof(one));
    rc.left = 0; rc.top = 0; rc.right = (LONG)E->Width; rc.bottom = (LONG)E->Height;
    one.Pitch = (LONG)E->Pitch;
    one.NumDirtyRects = 1;
    one.pDirtyRect = &rc;
    st = SwdGpuRects(Ctx, &one, Src, dst, 0, (LONG)E->Height, (LONG)E->Width, Ctx->FbPitch);
    InterlockedExchange(&gIddGpuLast, (LONG)st);
    if (NT_SUCCESS(st)) { InterlockedIncrement(&gIddGpuFrames); return TRUE; }
    InterlockedIncrement(&gIddGpuFails);
    if (st == STATUS_DEVICE_NOT_READY || st == STATUS_DEVICE_BUSY) {
        InterlockedExchange64(&gGpuRetryAfter, (LONGLONG)KeQueryInterruptTime() + 10000000LL);
        return FALSE;
    }
    if (st == SWGPU_BLIT_DMA_UNSAFE) {
        Ctx->FbDmaUnsafe = TRUE;
        *KeepMdl = TRUE;
        InterlockedExchange(&gGpuDisabled, 1);
        return TRUE;
    }
    return FALSE;
}

static NTSTATUS SwdIddFrame(PSWD_CONTEXT Ctx, SWD_IDD_ESCAPE *E)
{
    BOOLEAN keepMdl = FALSE;
    D3DKMDT_VIDPN_PRESENT_PATH_ROTATION rot;
    LONG ws = (LONG)E->Width, hs = (LONG)E->Height;
    SIZE_T len;
    PMDL mdl;
    PUCHAR src;
    RECT rc;
    NTSTATUS st = STATUS_SUCCESS;
    LARGE_INTEGER f, t0, tl, tr;

    if (ws <= 0 || hs <= 0 || ws > 4096 || hs > 4096 || E->Pitch < (ULONG)ws * 4u || E->Pitch > 65536u ||
        E->Pixels == 0 || E->Top >= E->Bottom || E->Bottom > E->Height)
        return STATUS_INVALID_PARAMETER;
    if (!Ctx->FbVa || Ctx->FbDmaUnsafe || Ctx->SystemDisplay || Ctx->MonitorOff) {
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
    src = (PUCHAR)MmGetSystemAddressForMdlSafe(mdl, NormalPagePriority | MdlMappingNoExecute);
    if (src) {
        BOOLEAN locked = Ctx->DoubleBuffer && SwdFlipLock(&Ctx->FbLock);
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
                SwdIddGpu(Ctx, E, mdl, index, &keepMdl)) {
                /* GPU copy done (or quarantined) */
            } else if (whole && rot != D3DKMDT_VPPR_IDENTITY) SwdIddRotate(Ctx, SwdFlipVa(Ctx, FALSE, index), src, (LONG)E->Pitch, ws, hs, rot);
            else BltRect(Ctx, SwdFlipVa(Ctx, FALSE, index), NULL, src, 0, (LONG)E->Pitch, rc, ws, hs, rot);
            tr = KeQueryPerformanceCounter(NULL);
            InterlockedAdd64(&gIddRotUs, SwdGpuUs(t0, f));
            if (whole && Ctx->FbFlip.Second && !Ctx->DcStopped) {
                /* The whole picture is new: flip, no forward copy. Without flipping
                 * (Enabled off) it was drawn into the front buffer already. */
                KeMemoryBarrier();
                if (Ctx->FbFlip.Enabled) {
                    SwdFlipComplete(Ctx, FALSE, index);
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
            InterlockedAdd64(&gIddFlipUs, SwdGpuUs(tr, f));
            InterlockedAdd64(&gIddCopyUs, SwdGpuUs(t0, f));
            InterlockedExchange64(&gIddLastTick, (LONG64)KeQueryInterruptTime());
            InterlockedIncrement(&gIddFrames);
            E->Result = 0;
        }
        if (locked) SwdFlipUnlock(&Ctx->FbLock);
    } else {
        st = STATUS_INSUFFICIENT_RESOURCES;
    }
    if (!keepMdl) {
        MmUnlockPages(mdl);
        IoFreeMdl(mdl);
    }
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
            LONG front = Ctx->FbFlip.Front;
            RtlCopyMemory(SwdFlipVa(Ctx, FALSE, 1 - front), SwdFlipVa(Ctx, FALSE, front), Ctx->FbFlip.Bytes);
            KeMemoryBarrier();
            if (Ctx->DoubleBuffer) SwdFlipUnlock(&Ctx->FbLock);
        }
        InterlockedExchange64(&gIddLastTick, 0);
        return STATUS_SUCCESS;
    }
    if (e->Magic != SWD_IDD_MAGIC_FRAME) return STATUS_NOT_SUPPORTED;
    e->Version = SWD_VERSION;
    st = SwdIddFrame(Ctx, e);
    if (!NT_SUCCESS(st)) {
        InterlockedIncrement(&gIddErrors);
        InterlockedExchange(&gIddLastStatus, (LONG)st);
    }
    return st;
}
