/* Claude 0.19.0 (H3a): the kernel side of Mesa NVK's nvkmd interface.
 *
 * Included after swgpu-h2.inc. Interface: swgpu-uapi.h.
 *
 * - One file handle = one VM: own page directory (64 KiB) and 4 KiB-page
 *   tables (256 KiB per 128 MiB PDE) made on demand for [H3_VA_START,
 *   H3_VA_END). PDE 3 (0x18000000) is the kernel window of every VM: the
 *   shared GR global buffers and priv map (privileged PTEs, the VAs the
 *   golden context names) and, per context, its GR context, patch, GPFIFO,
 *   trailer and fence pages.
 * - Memory objects and all VM tables live in pages reached through the
 *   Tegra SMMU at IOVA H3_IOVA_BASE..H3_IOVA_END (a page bitmap, outer SMMU
 *   tables made on demand and published again after every GPU restart).
 *   User memory is mapped write-combined into the caller.
 * - Contexts are channels (chid 5..7) on the GR runlist sharing the VM's
 *   page directory. EXEC puts the user's pushbuffers on the GPFIFO plus a
 *   WFI host-semaphore release of the 64-bit timeline's low word.
 * - A GPU restart (G1, ResidentStop, H2c recovery) loses every H3 context
 *   (SWGPU_H3_STATUS_LOST, Vulkan device lost). The context a fault or hang
 *   is blamed on gets SWGPU_H3_STATUS_FAULTED. Memory and bindings stay. */

#define H3_VA_START       0x20000000ull       /* below: kernel window (PDE 3) */
#define H3_VA_END         (1ull << 39)
#define H3_PDES           (unsigned)(H3_VA_END >> 27)   /* 4096 */
/* 0.23.20: was 0x50000000 (768 MB for all programs together: a game that needed 435 MB got no more).
 * The display windows and the H1 slots + meta table lie inside; H3Reserved keeps them out of the
 * bitmap and H3PublishOuter leaves their outer PDEs alone. */
#define H3_IOVA_BASE      0x02000000u
#define H3_IOVA_END       0x80000000u
#define H3_IOVA_PAGES     ((H3_IOVA_END - H3_IOVA_BASE) / PAGE_SIZE)
#define H3_HOLE1          GR_VM_BLIT_BASE                                     /* display present windows */
#define H3_HOLE1_END      (GR_VM_BLIT_BASE + GR_VM_BLIT_PDES * 0x400000u)
#define H3_HOLE2          H1_IOVA_BASE                                        /* H1 slots and meta table */
#define H3_HOLE2_END      0x50000000u
#define H3_MAX_PAGES      (0x50000000u / PAGE_SIZE)   /* 1280 MB locked at most, of 4 GB */
#define H3_OUTER_FIRST    (H3_IOVA_BASE >> 22)
#define H3_OUTER_COUNT    ((H3_IOVA_END - H3_IOVA_BASE) >> 22)
#define H3_MAX_MEMS       4096u
#define H3_CHID_FIRST     5u
#define H3_CHIDS          11u                 /* 0.20.0: 5..15 (two BAR1 USERD pages = chid 0..15) */
#define H3_CTX_WINDOWS    16u
#define H3_CTX_VA(w)      (GR_VM_GPU_VA + 0x400000u + (w) * 0x40000u)
#define H3_BLK_PAGES      37u                 /* inst, ctx 32, patch, gpfifo, trailer, fence */
#define H3_BLK_INST       0u
#define H3_BLK_CTX        1u
#define H3_BLK_PATCH      33u
#define H3_BLK_GPFIFO     34u
#define H3_BLK_TRAILER    35u
#define H3_BLK_FENCE      36u
#define H3_BLK_ZCULL      37u                 /* 0.23.21: Z cull save area, H3ZcullPages() pages */
#define H3_ZCULL_OFF      0x28000u            /* in the context window */
#define H3_ZCULL_MAX      24u
#define H3_CTX_PTES       64u                 /* PTEs of one context window */
#define H3_MAX_INFLIGHT   64u

C_ASSERT(H3_HOLE2_END >= H1_META_IOVA + 0x400000u);
C_ASSERT(H3_IOVA_BASE < H3_HOLE1 && H3_HOLE1_END < H3_HOLE2 && H3_HOLE2_END < H3_IOVA_END);
C_ASSERT(((H3_IOVA_BASE | H3_HOLE1 | H3_HOLE1_END | H3_HOLE2 | H3_HOLE2_END | H3_IOVA_END) & 0x3FFFFFu) == 0u);
C_ASSERT(H3_MAX_PAGES <= H3_IOVA_PAGES - (H3_HOLE1_END - H3_HOLE1 + H3_HOLE2_END - H3_HOLE2) / PAGE_SIZE);
C_ASSERT(H3_ZCULL_OFF + H3_ZCULL_MAX * PAGE_SIZE <= H3_CTX_PTES * PAGE_SIZE && H3_CTX_VA(1) - H3_CTX_VA(0) == H3_CTX_PTES * PAGE_SIZE);
C_ASSERT(H3_CTX_VA(H3_CTX_WINDOWS) <= GR_VM_GPU_VA + 0x8000000u);
C_ASSERT(H2_CTL_VA + 3u * PAGE_SIZE <= H3_CTX_VA(0));
C_ASSERT(H3_CHID_FIRST > H1_SLOTS);
C_ASSERT(H3_CHID_FIRST + H3_CHIDS <= 16u);   /* BAR1_D3_MAP_LEN covers two USERD pages */

typedef struct _H3_OBJ {
    PMDL Mdl;
    PUCHAR Kva;            /* kernel mapping (tables, channel blocks) */
    PVOID Uva;             /* user mapping (memory objects) */
    ULONG Pages, Iova;     /* untagged IOVA */
    BOOLEAN Cached;        /* W1: cacheable user mapping (SWGPU_H3_MEM_CACHED) */
} H3_OBJ;

/* W8a (0.23.0): pages shared between handles. Master owns the pages, the IOVA
 * and the cached kernel alias; each H3_MEM made from it only owns its user
 * mapping. Freed with the last H3_MEM (Refs). */
#define H3_MAX_SHARES 1024u
typedef struct _H3_SHARE {
    H3_OBJ Master;             /* Uva unused */
    ULONG Token, Gen, Refs, MetaSize;
    UCHAR Meta[SWGPU_H3_META_MAX];
} H3_SHARE;

typedef struct _H3_MEM { H3_OBJ Obj; ULONG Handle; H3_SHARE *Share; } H3_MEM;

typedef struct _H3_CTX {
    H3_OBJ Blk;
    ULONG Chid, Win, Gen, Put;
    ULONG64 Fence, Completed, LastCompleted;
    ULONG64 FlushedDone;       /* 0.23.7: completed value read BEFORE an L2 flush (its writes are in memory) */
    ULONGLONG LastProgress;
    ULONG LastGet;
    BOOLEAN Enabled, InRunlist, Bound, Faulted;
    LONGLONG ExecQpc[H3_MAX_INFLIGHT];   /* 0.23.10: submit time by fence, for the wait statistics */
} H3_CTX;

typedef struct _H3_VM {
    H3_OBJ Pgd;
    H3_OBJ *Pt[H3_PDES];
    H3_MEM *Mem[H3_MAX_MEMS];
    H3_CTX *Ctx[H3_CTX_WINDOWS];
    PEPROCESS Process;
    LIST_ENTRY Link;           /* g_H3.VmList: process-exit unmapping */
    BOOLEAN Ready;
    BOOLEAN FlushPending;      /* PTEs were cleared but the L2/TLB flush is still owed */
    BOOLEAN ProcessExited;     /* user mappings already removed at process exit */
    ULONG Aper;                /* 0.19.5: PTE aperture for user memory (registry H3PteAperture) */
    H3_OBJ NullPg;             /* 0.23.4: zero page behind GPU VA 0..128 MiB (registry H3NullPage) */
} H3_VM;

static struct {
    RTL_BITMAP Map;
    ULONG Bits[H3_IOVA_PAGES / 32u];
    PVOID OuterPt[H3_OUTER_COUNT];     /* 4 KiB NonCached, one per 4 MiB of IOVA */
    PHYSICAL_ADDRESS OuterPtPa[H3_OUTER_COUNT];
    H3_CTX *ByChid[H3_CHIDS];
    LIST_ENTRY VmList;
    PSWGPU_DEVICE Dev;         /* the one GPU device (generation checks) */
    BOOLEAN Ready, OuterDirty, NotifyRegistered;
    ULONG Vms, Mems, Ctxs, PagesUsed, Shares;
    H3_SHARE Share[H3_MAX_SHARES];     /* W8a */
} g_H3;

/* DeviceAdd (with H1Init). */
static VOID H3InitGlobals(PSWGPU_DEVICE Dev)
{
    g_H3.Dev = Dev;
    if (g_H3.Ready) return;
    RtlInitializeBitMap(&g_H3.Map, g_H3.Bits, H3_IOVA_PAGES);
    RtlClearAllBits(&g_H3.Map);
    RtlSetBits(&g_H3.Map, (H3_HOLE1 - H3_IOVA_BASE) / PAGE_SIZE, (H3_HOLE1_END - H3_HOLE1) / PAGE_SIZE);
    RtlSetBits(&g_H3.Map, (H3_HOLE2 - H3_IOVA_BASE) / PAGE_SIZE, (H3_HOLE2_END - H3_HOLE2) / PAGE_SIZE);
    InitializeListHead(&g_H3.VmList);
    g_H3.Ready = TRUE;
}

/* A context of the GPU generation now running (not lost by a restart). */
static BOOLEAN H3CurGen(const H3_CTX *C)
{
    return C != NULL && g_H3.Dev != NULL && C->Gen == g_H3.Dev->ResidentGen;
}

/* ---- H2 hooks (declared in swgpu-h2.inc) -------------------------------- */
static ULONG H3RunlistAppend(PULONG Runlist, ULONG N)
{
    ULONG i;
    for (i = 0u; i < H3_CHIDS; ++i) {
        H3_CTX *c = g_H3.ByChid[i];
        if (H3CurGen(c) && c->InRunlist) { Runlist[N * 2u] = c->Chid; Runlist[N * 2u + 1u] = 0u; ++N; }
    }
    return N;
}

static ULONG H3InstPage(const H3_CTX *C)
{
    return (ULONG)(((((ULONGLONG)C->Blk.Iova + H3_BLK_INST * PAGE_SIZE) | ACR_GM20B_IOMMU_TAG) >> 12) & 0x0FFFFFFFu);
}

static ULONG H3CulpritFromInst(ULONG Inst)
{
    ULONG i;
    for (i = 0u; i < H3_CHIDS; ++i)
        if (H3CurGen(g_H3.ByChid[i]) && (Inst & 0x0FFFFFFFu) == H3InstPage(g_H3.ByChid[i])) return g_H3.ByChid[i]->Chid;
    return 0u;
}

static BOOLEAN H3IsChid(ULONG Id)
{
    return Id >= H3_CHID_FIRST && Id < H3_CHID_FIRST + H3_CHIDS && H3CurGen(g_H3.ByChid[Id - H3_CHID_FIRST]);
}

static VOID H3MarkFaulted(ULONG Id)
{
    if (H3IsChid(Id)) g_H3.ByChid[Id - H3_CHID_FIRST]->Faulted = TRUE;
}

/* ---- IOVA and SMMU ---------------------------------------------------- */

static BOOLEAN H3Reserved(ULONG Iova)
{
    return (Iova >= H3_HOLE1 && Iova < H3_HOLE1_END) || (Iova >= H3_HOLE2 && Iova < H3_HOLE2_END);
}

/* Lock held. Outer SMMU PDEs for every H3 table made so far. Called before
 * any GPU use: the outer directory (ACR arena) is rebuilt by each restart. */
static VOID H3PublishOuter(PSWGPU_DEVICE Dev)
{
    volatile ULONG *outerPd = (volatile ULONG *)g_AcrVm.Arena;
    BOOLEAN changed = FALSE;
    ULONG i, v;
    if (outerPd == NULL) return;
    for (i = 0u; i < H3_OUTER_COUNT; ++i) {
        if (H3Reserved(H3_IOVA_BASE + (i << 22))) continue;   /* H1 and the display own these */
        v = g_H3.OuterPt[i] != NULL ? ((ULONG)(g_H3.OuterPtPa[i].QuadPart >> 12) | SMMU_ATTR_RWNS | SMMU_PDE_NEXT) : 0u;
        if (outerPd[H3_OUTER_FIRST + i] != v) { outerPd[H3_OUTER_FIRST + i] = v; changed = TRUE; }
    }
    KeMemoryBarrier();
    /* Also after new outer PTEs (OuterDirty): the PTC may hold the old zero entries. */
    if ((changed || g_H3.OuterDirty) && Dev->Mc != NULL) { F2FlushOuter(Dev); g_H3.OuterDirty = FALSE; }
}

static volatile ULONG *H3SmmuPte(ULONG Iova)
{
    ULONG idx = (Iova - H3_IOVA_BASE) >> 22;
    PHYSICAL_ADDRESS low, high, b;
    if (g_H3.OuterPt[idx] == NULL) {
        low.QuadPart = 0; high.QuadPart = 0xFFFFFFFFll; b.QuadPart = 0;
        g_H3.OuterPt[idx] = MmAllocateContiguousMemorySpecifyCache(PAGE_SIZE, low, high, b, MmNonCached);
        if (g_H3.OuterPt[idx] == NULL) return NULL;
        RtlZeroMemory(g_H3.OuterPt[idx], PAGE_SIZE);
        g_H3.OuterPtPa[idx] = MmGetPhysicalAddress(g_H3.OuterPt[idx]);
    }
    return (volatile ULONG *)g_H3.OuterPt[idx] + ((Iova >> 12) & 1023u);
}

/* Lock held. Pages + IOVA + SMMU PTEs (+ kernel or user mapping). */
static NTSTATUS H3ObjAlloc(H3_OBJ *O, ULONG Pages, BOOLEAN User, BOOLEAN Cached)
{
    MEMORY_CACHING_TYPE userType = Cached ? MmCached : MmWriteCombined;
    PHYSICAL_ADDRESS low, high, skip;
    PPFN_NUMBER pfns;
    ULONG first, i;
    RtlZeroMemory(O, sizeof(*O));
    if (Pages == 0u || Pages > H3_IOVA_PAGES) return STATUS_INVALID_PARAMETER;
    if (Pages > H3_MAX_PAGES || g_H3.PagesUsed > H3_MAX_PAGES - Pages) return STATUS_INSUFFICIENT_RESOURCES;
    low.QuadPart = 0; high.QuadPart = 0x3FFFFFFFFll; skip.QuadPart = 0;
    O->Mdl = MmAllocatePagesForMdlEx(low, high, skip, (SIZE_T)Pages * PAGE_SIZE,
                                     User ? userType : MmNonCached, MM_ALLOCATE_FULLY_REQUIRED);
    if (O->Mdl == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    if (MmGetMdlByteCount(O->Mdl) != (SIZE_T)Pages * PAGE_SIZE) goto fail;
    pfns = MmGetMdlPfnArray(O->Mdl);
    for (i = 0u; i < Pages; ++i) if (pfns[i] >= (1ull << 22)) goto fail;
    first = RtlFindClearBitsAndSet(&g_H3.Map, Pages, 0u);
    if (first == 0xFFFFFFFFu) goto fail;
    O->Pages = Pages;
    O->Iova = H3_IOVA_BASE + first * PAGE_SIZE;
    for (i = 0u; i < Pages; ++i) {
        volatile ULONG *pte = H3SmmuPte(O->Iova + i * PAGE_SIZE);
        if (pte == NULL) { RtlClearBits(&g_H3.Map, first, Pages); O->Pages = 0u; goto fail; }
        *pte = (ULONG)pfns[i] | SMMU_ATTR_RWNS;
    }
    KeMemoryBarrier();
    g_H3.OuterDirty = TRUE;
    if (User) {
        __try {
            O->Uva = MmMapLockedPagesSpecifyCache(O->Mdl, UserMode, userType, NULL, FALSE,
                                                  NormalPagePriority | MdlMappingNoExecute);
        } __except (EXCEPTION_EXECUTE_HANDLER) { O->Uva = NULL; }
        if (O->Uva == NULL) goto failMapped;
        O->Cached = Cached;
        if (Cached) {
            /* Kernel alias (cacheable too) for the cache maintenance. */
            O->Kva = (PUCHAR)MmMapLockedPagesSpecifyCache(O->Mdl, KernelMode, MmCached, NULL, FALSE,
                                                          NormalPagePriority | MdlMappingNoExecute);
            if (O->Kva == NULL) { MmUnmapLockedPages(O->Uva, O->Mdl); O->Uva = NULL; goto failMapped; }
        }
    } else {
        O->Kva = (PUCHAR)MmMapLockedPagesSpecifyCache(O->Mdl, KernelMode, MmNonCached, NULL, FALSE,
                                                      NormalPagePriority | MdlMappingNoExecute);
        if (O->Kva == NULL) goto failMapped;
        RtlZeroMemory(O->Kva, (SIZE_T)Pages * PAGE_SIZE);
    }
    g_H3.PagesUsed += Pages;
    return STATUS_SUCCESS;
failMapped:
    for (i = 0u; i < Pages; ++i) *H3SmmuPte(O->Iova + i * PAGE_SIZE) = 0u;
    RtlClearBits(&g_H3.Map, (O->Iova - H3_IOVA_BASE) / PAGE_SIZE, Pages);
    O->Pages = 0u;
fail:
    MmFreePagesFromMdl(O->Mdl);
    ExFreePool(O->Mdl);
    O->Mdl = NULL;
    return STATUS_INSUFFICIENT_RESOURCES;
}

/* Lock held. The caller made sure nothing on the GPU can still use it
 * (GMMU PTEs cleared + L2/TLB flushed, or the GPU was reset). User
 * mappings must be removed in the owning process. */
static VOID H3ObjFree(PSWGPU_DEVICE Dev, H3_OBJ *O)
{
    ULONG i;
    if (O->Mdl == NULL) return;
    if (O->Uva != NULL && O->Kva != NULL) { MmUnmapLockedPages(O->Kva, O->Mdl); O->Kva = NULL; }
    if (O->Uva != NULL) MmUnmapLockedPages(O->Uva, O->Mdl);
    O->Uva = NULL;
    if (g_H1.Quarantined) {
        /* A channel that could not be stopped may still walk or write this:
         * keep the pages, the SMMU PTEs and the IOVA reserved until reboot. */
        RtlZeroMemory(O, sizeof(*O));
        return;
    }
    if (O->Kva != NULL) MmUnmapLockedPages(O->Kva, O->Mdl);
    for (i = 0u; i < O->Pages; ++i) *H3SmmuPte(O->Iova + i * PAGE_SIZE) = 0u;
    KeMemoryBarrier();
    if (Dev != NULL && g_AcrVm.Arena != NULL && Dev->Mc != NULL) F2FlushOuter(Dev);   /* before the IOVA is reused */
    RtlClearBits(&g_H3.Map, (O->Iova - H3_IOVA_BASE) / PAGE_SIZE, O->Pages);
    g_H3.PagesUsed -= O->Pages;
    MmFreePagesFromMdl(O->Mdl);
    ExFreePool(O->Mdl);
    RtlZeroMemory(O, sizeof(*O));
}

/* ---- VM ------------------------------------------------------------------ */

static ULONGLONG H3Pte(ULONG Iova, ULONG Kind, BOOLEAN Priv)
{
    return (((ULONGLONG)Iova | ACR_GM20B_IOMMU_TAG) >> 8) | 1ull | (Priv ? PTE_PRIV : 0ull) | ((ULONGLONG)(Kind & 0xFFu) << 36);
}

static volatile ULONGLONG *H3Pgd(H3_VM *Vm) { return (volatile ULONGLONG *)Vm->Pgd.Kva; }

/* Lock held. */
static volatile ULONGLONG *H3PtFor(H3_VM *Vm, ULONG Pde, BOOLEAN Create)
{
    H3_OBJ *pt = Vm->Pt[Pde];
    if (pt == NULL) {
        if (!Create || g_H1.Quarantined) return NULL;
        pt = (H3_OBJ *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*pt), 'h3wS');
        if (pt == NULL) return NULL;
        if (!NT_SUCCESS(H3ObjAlloc(pt, 0x40000u / PAGE_SIZE, FALSE, FALSE))) { ExFreePoolWithTag(pt, 'h3wS'); return NULL; }
        Vm->Pt[Pde] = pt;
        H3Pgd(Vm)[Pde] = ((((ULONGLONG)pt->Iova) | ACR_GM20B_IOMMU_TAG) << 24) | (5ull << 32);
        KeMemoryBarrier();
    }
    return (volatile ULONGLONG *)pt->Kva;
}

/* Lock held, GPU on (GR arena present): the shared GR buffers the golden
 * context names, privileged. Done at every context create because a GPU
 * restart may give the GR arena another address. */
static VOID H3FillKernelWindow(H3_VM *Vm)
{
    volatile ULONGLONG *pt3 = (volatile ULONGLONG *)Vm->Pt[GR_VM_GPU_VA >> 27]->Kva;
    ULONG i, base = (GR_VM_GPU_VA >> 12) & 0x7FFFu;
    for (i = GR_VM_BUNDLE_OFF; i < GR_VM_ZCULL_OFF; i += PAGE_SIZE)
        pt3[base + (i >> 12)] = ((g_GrVm.Iova + i) >> 8) | 1ull | PTE_PRIV;
    for (i = GR_VM_PRIV_OFF; i < GR_VM_GPU_PGD_OFF; i += PAGE_SIZE)
        pt3[base + (i >> 12)] = ((g_GrVm.Iova + i) >> 8) | 1ull | PTE_PRIV;
    KeMemoryBarrier();
}

static NTSTATUS H3VmGet(PSWGPU_H1_FILE F, BOOLEAN Create, H3_VM **Out)
{
    H3_VM *vm = F->H3Vm;
    volatile ULONGLONG *pt3;
    *Out = vm;
    if (F->H3Closing) { *Out = NULL; return STATUS_DELETE_PENDING; }
    if (vm != NULL) return STATUS_SUCCESS;
    /* Create only from caller context (H1EvtIoInCallerContext): the VM is
     * bound to the calling process (its user mappings live there). */
    if (!Create) return STATUS_INVALID_DEVICE_STATE;
    if (F->HasSlot) return STATUS_INVALID_DEVICE_STATE;   /* H1/H2 and H3 do not mix on one handle */
    if (g_H1.Quarantined || !g_H3.Ready) return STATUS_DEVICE_NOT_READY;
    vm = (H3_VM *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*vm), 'h3wS');
    if (vm == NULL) return STATUS_INSUFFICIENT_RESOURCES;
    if (!NT_SUCCESS(H3ObjAlloc(&vm->Pgd, 0x10000u / PAGE_SIZE, FALSE, FALSE))) {
        ExFreePoolWithTag(vm, 'h3wS');
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pt3 = H3PtFor(vm, GR_VM_GPU_VA >> 27, TRUE);
    if (pt3 == NULL) { H3ObjFree(NULL, &vm->Pgd); ExFreePoolWithTag(vm, 'h3wS'); return STATUS_INSUFFICIENT_RESOURCES; }
    vm->Process = PsGetCurrentProcess();
    ObReferenceObject(vm->Process);
    /* 0.19.5: aperture of user PTEs. 0 = what nouveau's gk20a_vmm_aper() uses
     * (L2 treats it like video memory, so the system invalidate before each
     * EXEC does not drop stale lines of memory the CPU rewrote); 3 = sysmem
     * non-coherent like nvgpu. Read per VM so a test can switch it. */
    vm->Aper = ReadParam(L"H3PteAperture", 0u) & 3u;
    /* 0.23.4 (W8b3): DWM's channel faulted now and then on a T1 (texture /
     * global load) read of GPU VA 0: a shader got 0 as a descriptor or set
     * address. PDE 0 (below H3_VA_START, never given to user memory) points
     * at one zeroed page, read-only, so such reads return 0 (NVK's null
     * descriptor is index 0) instead of killing the channel. Writes still
     * fault. H3NullPage=0 turns it off. */
    if (ReadParam(L"H3NullPage", 1u) != 0u &&
        NT_SUCCESS(H3ObjAlloc(&vm->NullPg, 1u, FALSE, FALSE))) {
        volatile ULONGLONG *pt0 = H3PtFor(vm, 0u, TRUE);
        if (pt0 != NULL) {
            ULONGLONG pte = H3Pte(vm->NullPg.Iova, 0u, FALSE) | 4ull /* read-only */ | ((ULONGLONG)vm->Aper << 33);
            ULONG i;
            for (i = 0u; i < 0x40000u / sizeof(ULONGLONG); ++i) pt0[i] = pte;
            KeMemoryBarrier();
        }
    }
    InsertTailList(&g_H3.VmList, &vm->Link);
    vm->Ready = TRUE;
    F->H3Vm = vm;
    ++g_H3.Vms;
    *Out = vm;
    return STATUS_SUCCESS;
}

/* BlitGate held (or GPU off): flush L2 and this VM's TLB after PTE changes. */
static BOOLEAN H3FlushVm(PSWGPU_DEVICE Dev, H3_VM *Vm)
{
    volatile UCHAR *b = Dev->Bar0;
    ULONG writes[2][3], i, polls;
    ULONG pdb = (ULONG)(((((ULONGLONG)Vm->Pgd.Iova) | ACR_GM20B_IOMMU_TAG) >> 12) << 4);
    if (!Dev->ResidentActive || Dev->BlitReset || InterlockedCompareExchange(&Dev->BlitOnline, 0, 0) == 0) {
        Vm->FlushPending = FALSE;  /* nothing cached: the next start begins with empty L2/TLB */
        return TRUE;
    }
    H3PublishOuter(Dev);
    Vm->FlushPending = TRUE;
    if (!F2L2(Dev, writes, &polls)) return FALSE;
    for (i = 0; i < 4000u && !(Rd(b, 0x100C80u) & 0x00FF0000u); ++i) Us(5u);
    if (i == 4000u || !F2Write(Dev, b, 0x100CB8u, pdb, &writes[0]) ||
        !F2Write(Dev, b, 0x100CBCu, 0x80000001u, &writes[1])) return FALSE;
    for (i = 0; i < 4000u && !(Rd(b, 0x100C80u) & 0x00008000u); ++i) Us(5u);
    if (i == 4000u) return FALSE;
    Vm->FlushPending = FALSE;
    return TRUE;
}

/* ---- memory ---------------------------------------------------------------- */

/* Caller context. */
static NTSTATUS H3MemAlloc(PSWGPU_H1_FILE F, struct swgpu_h3_mem_alloc *A)
{
    H3_VM *vm;
    H3_MEM *m;
    NTSTATUS status;
    ULONG h, pages;
    if (A->version != SWGPU_UAPI_VERSION || A->size == 0u || A->size > (ULONGLONG)H3_IOVA_PAGES * PAGE_SIZE ||
        (A->flags & ~SWGPU_H3_MEM_CACHED) != 0u)
        return STATUS_INVALID_PARAMETER;
    pages = (ULONG)((A->size + PAGE_SIZE - 1u) / PAGE_SIZE);
    H1Lock();
    status = H3VmGet(F, TRUE, &vm);
    if (NT_SUCCESS(status) && vm->Process != PsGetCurrentProcess()) status = STATUS_ACCESS_DENIED;
    if (NT_SUCCESS(status) && g_H1.Quarantined) status = STATUS_DEVICE_NOT_READY;
    if (!NT_SUCCESS(status)) { H1Unlock(); return status; }
    for (h = 1u; h < H3_MAX_MEMS && vm->Mem[h] != NULL; ++h) { }
    if (h == H3_MAX_MEMS) { H1Unlock(); return STATUS_INSUFFICIENT_RESOURCES; }
    m = (H3_MEM *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*m), 'h3wS');
    if (m == NULL) { H1Unlock(); return STATUS_INSUFFICIENT_RESOURCES; }
    /* A kernel client gets a non-cached kernel mapping only (zeroed). */
    status = F->H3Kernel ? H3ObjAlloc(&m->Obj, pages, FALSE, FALSE) :
                           H3ObjAlloc(&m->Obj, pages, TRUE, (A->flags & SWGPU_H3_MEM_CACHED) != 0u);
    if (!NT_SUCCESS(status)) { ExFreePoolWithTag(m, 'h3wS'); H1Unlock(); return status; }
    m->Handle = h;
    vm->Mem[h] = m;
    ++g_H3.Mems;
    A->handle = h;
    A->size = (ULONGLONG)pages * PAGE_SIZE;
    A->cpu_ptr = (ULONGLONG)(ULONG_PTR)(F->H3Kernel ? (PVOID)m->Obj.Kva : m->Obj.Uva);
    H1Unlock();
    return STATUS_SUCCESS;
}

/* W1: data cache maintenance by VA to the point of coherency. On this
 * Windows KeFlushIoBuffers was not enough (stale lines stayed), and
 * EL0 may not run DC CIVAC, so the driver runs it on the caller's mapping
 * on its own cacheable kernel alias of the pages (the data cache is PIPT,
 * so that covers the user mapping too). Clean (DC CVAC) or clean + invalidate
 * (DC CIVAC), then DSB SY. */
static LONG g_H3CacheOpFaults;
static VOID H3CacheOp(PVOID Va, SIZE_T Bytes, BOOLEAN Invalidate)
{
    ULONG64 ctr, line;
    ULONG_PTR p, end;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    line = 4ull << ((ctr >> 16) & 0xFu);           /* DminLine, bytes */
    p = (ULONG_PTR)Va & ~(ULONG_PTR)(line - 1u);
    end = (ULONG_PTR)Va + Bytes;
    __try {
        if (Invalidate) {
            for (; p < end; p += line) __asm__ volatile("dc civac, %0" : : "r"(p) : "memory");
        } else {
            for (; p < end; p += line) __asm__ volatile("dc cvac, %0" : : "r"(p) : "memory");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (InterlockedIncrement(&g_H3CacheOpFaults) == 1) Trace(L"H3CacheOpFault", (ULONG)GetExceptionCode());
    }
    __asm__ volatile("dsb sy" : : : "memory");
}

/* Caller context. W1: cache maintenance on a CACHED memory object. The GPU
 * does not snoop the CPU caches (H3CacheOp). */
static NTSTATUS H3MemSync(PSWGPU_H1_FILE F, const struct swgpu_h3_mem_sync *A)
{
    H3_VM *vm;
    H3_MEM *m;
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (A->version != SWGPU_UAPI_VERSION ||
        (A->op != SWGPU_H3_SYNC_CLEAN && A->op != SWGPU_H3_SYNC_INVALIDATE)) return STATUS_INVALID_PARAMETER;
    H1Lock();
    vm = F->H3Vm;
    if (vm != NULL && vm->Process == PsGetCurrentProcess() && A->handle >= 1u && A->handle < H3_MAX_MEMS &&
        (m = vm->Mem[A->handle]) != NULL) {
        if (m->Obj.Cached) {
            LONG before = g_H3CacheOpFaults;
            H3CacheOp(m->Obj.Kva, (SIZE_T)m->Obj.Pages * PAGE_SIZE, A->op == SWGPU_H3_SYNC_INVALIDATE);
            status = g_H3CacheOpFaults != before ? STATUS_UNSUCCESSFUL : STATUS_SUCCESS;
        } else {
            status = STATUS_NOT_SUPPORTED;      /* not a CACHED object: nothing to do */
        }
    }
    H1Unlock();
    return status;
}

/* Lock held. Frees a memory object's pages, or for a shared one its user
 * mapping and one reference (the pages go with the last one). User mappings
 * must be removed in the owning process (or already be gone). */
static VOID H3MemRelease(PSWGPU_DEVICE Dev, H3_MEM *M)
{
    H3_SHARE *sh = M->Share;
    if (sh == NULL) { H3ObjFree(Dev, &M->Obj); return; }
    if (M->Obj.Uva != NULL) MmUnmapLockedPages(M->Obj.Uva, M->Obj.Mdl);
    RtlZeroMemory(&M->Obj, sizeof(M->Obj));
    M->Share = NULL;
    if (sh->Refs > 0u && --sh->Refs == 0u) {
        H3ObjFree(Dev, &sh->Master);
        sh->Token = 0u;
        sh->MetaSize = 0u;
        --g_H3.Shares;
    }
}

static H3_SHARE *H3ShareFind(ULONG Token)
{
    H3_SHARE *sh = &g_H3.Share[Token & (H3_MAX_SHARES - 1u)];
    return (Token != 0u && sh->Token == Token && sh->Refs > 0u) ? sh : NULL;
}

/* Caller context. The same pages always give the same token. */
static NTSTATUS H3MemExport(PSWGPU_H1_FILE F, struct swgpu_h3_mem_export *A)
{
    H3_VM *vm;
    H3_MEM *m;
    ULONG i;
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (A->version != SWGPU_UAPI_VERSION) return STATUS_INVALID_PARAMETER;
    A->token = 0u;
    H1Lock();
    vm = F->H3Vm;
    if (vm != NULL && !F->H3Kernel && vm->Process == PsGetCurrentProcess() && A->handle >= 1u &&
        A->handle < H3_MAX_MEMS && (m = vm->Mem[A->handle]) != NULL) {
        if (m->Share != NULL) {
            A->token = m->Share->Token;
            status = STATUS_SUCCESS;
        } else {
            status = STATUS_INSUFFICIENT_RESOURCES;
            for (i = 0u; i < H3_MAX_SHARES; ++i) {
                H3_SHARE *sh = &g_H3.Share[i];
                if (sh->Refs != 0u) continue;
                sh->Master = m->Obj;               /* pages, IOVA, cached kernel alias move here */
                sh->Master.Uva = NULL;
                m->Obj.Kva = sh->Master.Kva;       /* borrowed (H3MemSync) */
                sh->Gen = (sh->Gen + 1u) & 0x1FFFFu;
                sh->Token = 0x80000000u | (sh->Gen << 10) | i;
                sh->Refs = 1u;
                sh->MetaSize = 0u;
                m->Share = sh;
                ++g_H3.Shares;
                A->token = sh->Token;
                status = STATUS_SUCCESS;
                break;
            }
        }
    }
    H1Unlock();
    return status;
}

/* Caller context: a new memory object of this handle on the shared pages. */
static NTSTATUS H3MemImport(PSWGPU_H1_FILE F, struct swgpu_h3_mem_import *A)
{
    H3_VM *vm;
    H3_MEM *m;
    H3_SHARE *sh;
    NTSTATUS status;
    ULONG h, token = A->token;
    if (A->version != SWGPU_UAPI_VERSION) return STATUS_INVALID_PARAMETER;
    A->handle = 0u; A->flags = 0u; A->size = 0u; A->cpu_ptr = 0u;
    if (F->H3Kernel) return STATUS_NOT_SUPPORTED;
    H1Lock();
    status = H3VmGet(F, TRUE, &vm);
    if (NT_SUCCESS(status) && vm->Process != PsGetCurrentProcess()) status = STATUS_ACCESS_DENIED;
    if (NT_SUCCESS(status) && g_H1.Quarantined) status = STATUS_DEVICE_NOT_READY;
    if (NT_SUCCESS(status) && (sh = H3ShareFind(token)) == NULL) status = STATUS_OBJECT_NAME_NOT_FOUND;
    if (!NT_SUCCESS(status)) { H1Unlock(); return status; }
    for (h = 1u; h < H3_MAX_MEMS && vm->Mem[h] != NULL; ++h) { }
    if (h == H3_MAX_MEMS) { H1Unlock(); return STATUS_INSUFFICIENT_RESOURCES; }
    m = (H3_MEM *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*m), 'h3wS');
    if (m == NULL) { H1Unlock(); return STATUS_INSUFFICIENT_RESOURCES; }
    m->Obj = sh->Master;
    m->Obj.Uva = NULL;
    __try {
        m->Obj.Uva = MmMapLockedPagesSpecifyCache(sh->Master.Mdl, UserMode, sh->Master.Cached ? MmCached : MmWriteCombined,
                                                  NULL, FALSE, NormalPagePriority | MdlMappingNoExecute);
    } __except (EXCEPTION_EXECUTE_HANDLER) { m->Obj.Uva = NULL; }
    if (m->Obj.Uva == NULL) { ExFreePoolWithTag(m, 'h3wS'); H1Unlock(); return STATUS_INSUFFICIENT_RESOURCES; }
    m->Handle = h;
    m->Share = sh;
    ++sh->Refs;
    vm->Mem[h] = m;
    ++g_H3.Mems;
    A->handle = h;
    A->flags = sh->Master.Cached ? SWGPU_H3_MEM_CACHED : 0u;
    A->size = (ULONGLONG)sh->Master.Pages * PAGE_SIZE;
    A->cpu_ptr = (ULONGLONG)(ULONG_PTR)m->Obj.Uva;
    H1Unlock();
    return STATUS_SUCCESS;
}

/* Caller context: the description kept with a token. */
static NTSTATUS H3ShareMeta(PSWGPU_H1_FILE F, struct swgpu_h3_share_meta *A)
{
    H3_SHARE *sh;
    NTSTATUS status = STATUS_OBJECT_NAME_NOT_FOUND;
    if (A->version != SWGPU_UAPI_VERSION || (A->op != SWGPU_H3_META_SET && A->op != SWGPU_H3_META_GET) ||
        (A->op == SWGPU_H3_META_SET && A->size > SWGPU_H3_META_MAX)) return STATUS_INVALID_PARAMETER;
    if (F->H3Kernel) return STATUS_NOT_SUPPORTED;
    H1Lock();
    if ((sh = H3ShareFind(A->token)) != NULL) {
        if (A->op == SWGPU_H3_META_SET) {
            RtlCopyMemory(sh->Meta, A->data, A->size);
            sh->MetaSize = A->size;
        } else {
            RtlZeroMemory(A->data, sizeof(A->data));
            RtlCopyMemory(A->data, sh->Meta, sh->MetaSize);
            A->size = sh->MetaSize;
        }
        status = STATUS_SUCCESS;
    }
    H1Unlock();
    return status;
}

/* Lock held. Clear every PTE of this VM that points into the memory object. */
static ULONG H3UnbindMemEverywhere(H3_VM *Vm, const H3_MEM *M)
{
    const ULONGLONG lo = (((ULONGLONG)M->Obj.Iova | ACR_GM20B_IOMMU_TAG) >> 8);
    const ULONGLONG hi = (((ULONGLONG)(M->Obj.Iova + M->Obj.Pages * PAGE_SIZE) | ACR_GM20B_IOMMU_TAG) >> 8);
    ULONG pde, i, n = 0u;
    for (pde = H3_VA_START >> 27; pde < H3_PDES; ++pde) {
        volatile ULONGLONG *pt = Vm->Pt[pde] != NULL ? (volatile ULONGLONG *)Vm->Pt[pde]->Kva : NULL;
        if (pt == NULL) continue;
        for (i = 0u; i < 0x40000u / sizeof(ULONGLONG); ++i) {
            ULONGLONG a = pt[i] & 0x0000000FFFFFFFF0ull;   /* (IOVA | tag) >> 8, bits 35:4 */
            if ((pt[i] & 1ull) && a >= lo && a < hi) { pt[i] = 0u; ++n; }
        }
    }
    KeMemoryBarrier();
    return n;
}

/* Caller context (user unmap). Takes BlitGate for the TLB flush. */
static NTSTATUS H3MemFree(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, const struct swgpu_h3_mem_free *A)
{
    H3_VM *vm;
    H3_MEM *m;
    BOOLEAN gate = FALSE, flushed;
    ULONG i;
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (A->version != SWGPU_UAPI_VERSION) return STATUS_INVALID_PARAMETER;
    for (i = 0u; i < 10000u && !gate; ++i) {     /* presents hold it for well under 10 s */
        gate = InterlockedCompareExchange(&Dev->BlitGate, 1, 0) == 0;
        if (!gate) Ms(1u);
    }
    H1Lock();
    vm = F->H3Vm;
    if (vm != NULL && vm->Process == PsGetCurrentProcess() && A->handle >= 1u && A->handle < H3_MAX_MEMS &&
        (m = vm->Mem[A->handle]) != NULL) {
        if (H3UnbindMemEverywhere(vm, m) != 0u) vm->FlushPending = TRUE;
        if (vm->FlushPending) {
            flushed = gate ? H3FlushVm(Dev, vm) :
                (!Dev->ResidentActive || InterlockedCompareExchange(&Dev->BlitOnline, 0, 0) == 0);
            if (flushed) vm->FlushPending = FALSE;
            /* PTEs are cleared; a retry frees once the owed flush has run. */
            if (!flushed) { status = STATUS_DEVICE_BUSY; goto out; }
        }
        vm->Mem[A->handle] = NULL;
        H3MemRelease(Dev, m);
        ExFreePoolWithTag(m, 'h3wS');
        --g_H3.Mems;
        status = STATUS_SUCCESS;
    }
out:
    H1Unlock();
    if (gate) InterlockedExchange(&Dev->BlitGate, 0);
    return status;
}

/* Queue, BlitGate held. */
static NTSTATUS H3VmBind(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, struct swgpu_h3_vm_bind *A)
{
    H3_VM *vm;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG k;
    BOOLEAN touched = FALSE;
    A->done = 0u;
    if (A->version != SWGPU_UAPI_VERSION || A->count > SWGPU_H3_MAX_BINDS) {
        A->result = (ULONG)STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }
    H1Lock();
    status = H3VmGet(F, FALSE, &vm);
    for (k = 0u; NT_SUCCESS(status) && k < A->count; ++k) {
        const struct swgpu_h3_bind_op *op = &A->ops[k];
        ULONGLONG va = op->va, end = op->va + op->size, p;
        H3_MEM *m = NULL;
        if ((va | op->size | op->mem_offset) & (PAGE_SIZE - 1u) || op->size == 0u ||
            va < H3_VA_START || end > H3_VA_END || end < va) { status = STATUS_INVALID_PARAMETER; break; }
        if (op->op == SWGPU_H3_BIND_MAP) {
            ULONGLONG objBytes;
            if (op->mem_handle == 0u || op->mem_handle >= H3_MAX_MEMS || (m = vm->Mem[op->mem_handle]) == NULL) {
                status = STATUS_INVALID_HANDLE; break;
            }
            /* No wrap: both mem_offset and size come from user mode. */
            objBytes = (ULONGLONG)m->Obj.Pages * PAGE_SIZE;
            if (op->mem_offset >= objBytes || op->size > objBytes - op->mem_offset) {
                status = STATUS_INVALID_PARAMETER; break;
            }
        } else if (op->op != SWGPU_H3_BIND_UNMAP) { status = STATUS_INVALID_PARAMETER; break; }
        for (p = va; p < end; p += PAGE_SIZE) {
            volatile ULONGLONG *pt = H3PtFor(vm, (ULONG)(p >> 27), m != NULL);
            if (pt == NULL) {
                if (m == NULL) { p = ((p >> 27) + 1ull) << 27; p -= PAGE_SIZE; continue; }  /* nothing mapped here */
                status = STATUS_INSUFFICIENT_RESOURCES; break;
            }
            pt[(p >> 12) & 0x7FFFu] = m != NULL ?
                (H3Pte(m->Obj.Iova + (ULONG)(op->mem_offset + (p - va)), op->pte_kind, FALSE) |
                 ((op->pte_kind & SWGPU_H3_PTE_VOLATILE) ? (1ull << 32) : 0ull) |   /* 0.23.9: L2 uncached */
                 ((ULONGLONG)vm->Aper << 33)) : 0ull;
            touched = TRUE;
        }
        if (NT_SUCCESS(status)) ++A->done;
    }
    KeMemoryBarrier();
    if (vm != NULL && (touched || vm->FlushPending) && !H3FlushVm(Dev, vm) && NT_SUCCESS(status))
        status = STATUS_DEVICE_HARDWARE_ERROR;        /* FlushPending stays set */
    H1Unlock();
    A->result = (ULONG)status;
    return status;
}

/* ---- contexts --------------------------------------------------------------- */

static volatile ULONG *H3FencePtr(const H3_CTX *C) { return (volatile ULONG *)(C->Blk.Kva + H3_BLK_FENCE * PAGE_SIZE); }

/* Lock held: extend the 32-bit semaphore word to the 64-bit timeline. */
static ULONG64 H3Completed(H3_CTX *C)
{
    ULONG lo = H3FencePtr(C)[0];
    ULONG64 v = (C->Fence & ~0xFFFFFFFFull) | lo;
    if (v > C->Fence) v -= 0x100000000ull;
    if (v > C->Completed) C->Completed = v;
    return C->Completed;
}

static BOOLEAN H3Lost(PSWGPU_DEVICE Dev, const H3_CTX *C)
{
    return C->Gen != Dev->ResidentGen || Dev->BlitReset || !Dev->ResidentActive;
}

/* BlitGate + lock held, GPU online. */
static BOOLEAN H3CtxDetach(PSWGPU_DEVICE Dev, H3_CTX *C)
{
    volatile UCHAR *b = Dev->Bar0;
    ULONG i, n, polls;
    BOOLEAN ok = TRUE;
    if (C->Enabled) {
        Wr(b, 0x00800004u + C->Chid * 8u, Rd(b, 0x00800004u + C->Chid * 8u) | 0x00000800u);
        Wr(b, 0x00002634u, C->Chid);
        for (i = 0u; i < 2000u && (Rd(b, 0x00002634u) & 0x00100000u); ++i) Us(50u);
        if (i == 2000u) ok = FALSE;
        C->Enabled = FALSE;
    }
    if (C->InRunlist) { C->InRunlist = FALSE; if (!H2UpdateRunlist(Dev, &n, &polls)) ok = FALSE; }
    if (C->Bound) { Wr(b, 0x00800000u + C->Chid * 8u, 0u); C->Bound = FALSE; }
    return ok;
}

/* 0 = contexts run without Z cull switching (user mode is told not to use it). */
static ULONG H3ZcullPages(VOID)
{
    const ULONG n = (g_GrVm.ZcullBytes + PAGE_SIZE - 1u) / PAGE_SIZE;
    return g_ZcullOn != 0u && g_ZcullAliquots != 0u && n != 0u && n <= H3_ZCULL_MAX ? n : 0u;
}

/* Queue, BlitGate held. */
static NTSTATUS H3CtxCreate(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, struct swgpu_h3_ctx_create *A)
{
    volatile UCHAR *b = Dev->Bar0;
    H3_VM *vm;
    H3_CTX *c = NULL;
    NTSTATUS status;
    const ULONG zc = H3ZcullPages();
    ULONG i, w, slot, n = 0u, polls = 0u, l2[4] = { 0u };
    volatile ULONGLONG *pt3;
    PULONG inst, header;
    BOOLEAN ptes = FALSE;
    A->ctx = 0u;
    if (A->version != SWGPU_UAPI_VERSION) { A->result = (ULONG)STATUS_INVALID_PARAMETER; return STATUS_INVALID_PARAMETER; }
    H1Lock();
    status = H3VmGet(F, FALSE, &vm);
    if (!NT_SUCCESS(status)) goto out;
    if (g_H1.Quarantined) { status = STATUS_DEVICE_NOT_READY; goto out; }
    H2CheckRecover(Dev, 0u);
    if (InterlockedCompareExchange(&Dev->BlitOnline, 0, 0) == 0) { (VOID)G1RequestWake(Dev); status = STATUS_DEVICE_NOT_READY; goto out; }
    if (!F2CanRun(Dev) || g_GrVm.GoldenBytes == 0u || g_GrVm.GoldenBytes > 0x20000u) { status = STATUS_DEVICE_NOT_READY; goto out; }
    for (slot = 0u; slot < H3_CHIDS && g_H3.ByChid[slot] != NULL; ++slot) { }
    for (w = 0u; w < H3_CTX_WINDOWS && vm->Ctx[w] != NULL; ++w) { }
    if (slot == H3_CHIDS || w == H3_CTX_WINDOWS) { status = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    c = (H3_CTX *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*c), 'h3wS');
    if (c == NULL) { status = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    status = H3ObjAlloc(&c->Blk, H3_BLK_PAGES + zc, FALSE, FALSE)   /* zeroed */;
    if (!NT_SUCCESS(status)) goto out;
    c->Chid = H3_CHID_FIRST + slot;
    c->Win = w;
    c->Gen = Dev->ResidentGen;

    /* Kernel window: shared GR buffers, then this context's pages
     * (context + patch privileged, GPFIFO/trailer/fence not). */
    H3FillKernelWindow(vm);
    pt3 = (volatile ULONGLONG *)vm->Pt[GR_VM_GPU_VA >> 27]->Kva;
    for (i = 0u; i < 32u; ++i)
        pt3[((H3_CTX_VA(w) >> 12) + i) & 0x7FFFu] = H3Pte(c->Blk.Iova + (H3_BLK_CTX + i) * PAGE_SIZE, 0u, TRUE);
    pt3[((H3_CTX_VA(w) + 0x20000u) >> 12) & 0x7FFFu] = H3Pte(c->Blk.Iova + H3_BLK_PATCH * PAGE_SIZE, 0u, TRUE);
    for (i = 0u; i < 3u; ++i)
        pt3[((H3_CTX_VA(w) + 0x21000u + i * PAGE_SIZE) >> 12) & 0x7FFFu] =
            H3Pte(c->Blk.Iova + (H3_BLK_GPFIFO + i) * PAGE_SIZE, 0u, FALSE);
    for (i = 0u; i < zc; ++i)
        pt3[((H3_CTX_VA(w) + H3_ZCULL_OFF + i * PAGE_SIZE) >> 12) & 0x7FFFu] =
            H3Pte(c->Blk.Iova + (H3_BLK_ZCULL + i) * PAGE_SIZE, 0u, TRUE);
    ptes = TRUE;

    /* GR context: golden image + D4's header edits for this window. */
    header = (PULONG)(c->Blk.Kva + H3_BLK_CTX * PAGE_SIZE);
    RtlCopyMemory(header, (PUCHAR)g_GrVm.Arena + GR_VM_GLOBAL_OFF, g_GrVm.GoldenBytes);
    header[0x10u / 4u] = 0u;
    header[0x14u / 4u] = H3_CTX_VA(w) + 0x20000u;
    header[0x18u / 4u] = 0u;
    header[0x1Cu / 4u] = zc != 0u ? 2u : 1u;          /* ctxsw_prog_main_image_zcull: separate buffer / no ctxsw */
    header[0x20u / 4u] = zc != 0u ? (ULONG)((H3_CTX_VA(w) + H3_ZCULL_OFF) >> 8) : 0u;
    header[0x28u / 4u] &= ~0x7u;
    header[0x2Cu / 4u] = 0u;
    header[0x3Cu / 4u] &= ~0x8u;
    header[0xA0u / 4u] = 0u;
    header[0xA4u / 4u] = GR_VM_GPU_VA + GR_VM_PRIV_OFF;
    header[0xA8u / 4u] = 0u;
    header[0xF4u / 4u] = 0u;
    header[0xF8u / 4u] = 0u;

    /* RAMFC (as D2/H2) + page directory + context pointer. */
    inst = (PULONG)(c->Blk.Kva + H3_BLK_INST * PAGE_SIZE);
    {
        const ULONGLONG userdIova = g_GrVm.Iova + SWGPU_USERD_OFF(c->Chid);
        const ULONG userdTarget = *(volatile ULONG *)((PUCHAR)g_GrVm.Arena + GR_VM_INST_OFF + 0x008u) & 3u;
        inst[0x008u / 4u] = ((ULONG)userdIova & ~0x1FFu) | userdTarget;
        inst[0x00Cu / 4u] = (ULONG)(userdIova >> 32);
        inst[0x010u / 4u] = 0x0000FACEu;
        inst[0x030u / 4u] = 0x7FFFF902u;
        inst[0x048u / 4u] = H3_CTX_VA(w) + 0x21000u;
        inst[0x04Cu / 4u] = 9u << 16;
        inst[0x084u / 4u] = 0x20400000u;
        inst[0x094u / 4u] = 0x30000001u;
        inst[0x09Cu / 4u] = 0x00000100u;
        inst[0x0ACu / 4u] = 0x0000001Fu;
        inst[0x0E4u / 4u] = 0x00000020u;
        inst[0x0E8u / 4u] = c->Chid;
        inst[0x0B8u / 4u] = 0xF8000000u;
        inst[0x0F8u / 4u] = 0x10003080u;
        inst[0x0FCu / 4u] = 0x10000010u;
        *(volatile ULONGLONG *)((PUCHAR)inst + 0x200u) = ((((ULONGLONG)vm->Pgd.Iova) | ACR_GM20B_IOMMU_TAG) & ~0xFFFull) | 4u;
        *(volatile ULONGLONG *)((PUCHAR)inst + 0x208u) = 0xFFFFFFFFFFull;
        inst[132] = H3_CTX_VA(w) | 4u;
        inst[133] = 0u;
        RtlZeroMemory((PUCHAR)g_GrVm.Arena + SWGPU_USERD_OFF(c->Chid), 0x200u);
    }
    KeMemoryBarrier();
    H3PublishOuter(Dev);
    (VOID)H1PublishOuter();
    F2FlushOuter(Dev);
    if (!B3cC2eL2Flush(b, l2) || !H3FlushVm(Dev, vm)) { status = STATUS_DEVICE_HARDWARE_ERROR; goto out; }

    /* Bind, runlist id, enable, runlist (same steps as H2Attach). */
    {
        ULONG id = H2RunlistId(Dev);
        ULONG target = (Rd(b, 0x00800000u + Dev->ResidentChannelId * 8u) >> 28) & 3u;
        Wr(b, FIFO_INTR_0, Rd(b, FIFO_INTR_0) & 1u);
        Wr(b, 0x00800000u + c->Chid * 8u, H3InstPage(c) | (target << 28) | 0x80000000u);
        c->Bound = TRUE;
        if (Rd(b, FIFO_INTR_0) & 1u) { status = STATUS_DEVICE_HARDWARE_ERROR; goto teardown; }
        Wr(b, 0x00800004u + c->Chid * 8u, (Rd(b, 0x00800004u + c->Chid * 8u) & ~0x000F0000u) | (id << 16));
        Wr(b, 0x00800004u + c->Chid * 8u, Rd(b, 0x00800004u + c->Chid * 8u) | 0x00000400u);
        c->Enabled = TRUE;
        c->InRunlist = TRUE;
        g_H3.ByChid[slot] = c;
        if (!H2UpdateRunlist(Dev, &n, &polls)) { status = STATUS_DEVICE_HARDWARE_ERROR; goto teardown; }
    }
    c->LastProgress = KeQueryInterruptTime();
    c->LastCompleted = 0u;
    vm->Ctx[w] = c;
    ++g_H3.Ctxs;
    InterlockedIncrement(&Dev->H2Channels);
    InterlockedExchange64(&Dev->LastBlitTime, (LONG64)KeQueryInterruptTime());
    A->ctx = c->Chid;
    c = NULL;
    goto out;
teardown:
    g_H3.ByChid[slot] = NULL;
    if (!H3CtxDetach(Dev, c)) { F2_RUN run; RtlZeroMemory(&run, sizeof(run)); (VOID)F2Abort(Dev, &run); }
out:
    if (c != NULL) {
        BOOLEAN keep = Dev->BlitUnsafe;
        if (ptes) {
            /* Take this window's PTEs back out before the block can be reused. */
            pt3 = (volatile ULONGLONG *)vm->Pt[GR_VM_GPU_VA >> 27]->Kva;
            for (i = 0u; i < H3_CTX_PTES; ++i) pt3[((H3_CTX_VA(w) >> 12) + i) & 0x7FFFu] = 0u;
            KeMemoryBarrier();
            if (!H3FlushVm(Dev, vm)) keep = TRUE;
        }
        if (keep) g_H1.Quarantined = TRUE;            /* could not make the GPU forget it */
        else if (c->Blk.Mdl != NULL) H3ObjFree(Dev, &c->Blk);
        if (!keep) ExFreePoolWithTag(c, 'h3wS');
    }
    A->result = (ULONG)status;
    H1Unlock();
    Trace(L"H3LastCtxCreate", (ULONG)status);
    return status;
}

static H3_CTX *H3FindCtx(H3_VM *Vm, ULONG Chid)
{
    ULONG w;
    if (Vm == NULL) return NULL;
    for (w = 0u; w < H3_CTX_WINDOWS; ++w)
        if (Vm->Ctx[w] != NULL && Vm->Ctx[w]->Chid == Chid) return Vm->Ctx[w];
    return NULL;
}

/* Lock held; BlitGate held when HaveGate. */
static VOID H3CtxDestroyLocked(PSWGPU_DEVICE Dev, H3_VM *Vm, H3_CTX *C, BOOLEAN HaveGate)
{
    BOOLEAN quarantine = FALSE;
    volatile ULONGLONG *pt3 = (volatile ULONGLONG *)Vm->Pt[GR_VM_GPU_VA >> 27]->Kva;
    ULONG i;
    if (!H3Lost(Dev, C)) {
        if (!HaveGate || InterlockedCompareExchange(&Dev->BlitOnline, 0, 0) == 0 || !H3CtxDetach(Dev, C)) {
            if (HaveGate) { F2_RUN run; RtlZeroMemory(&run, sizeof(run)); quarantine = !F2Abort(Dev, &run); }
            else quarantine = TRUE;
        }
    }
    Vm->Ctx[C->Win] = NULL;
    if (quarantine) {
        /* Still on the hardware: keep its chid, block, PTEs and memory (and
         * everything else freed later, see H3ObjFree) until reboot. */
        g_H1.Quarantined = TRUE;
        C->Faulted = TRUE;
        Trace(L"H3Quarantined", C->Chid);
        return;
    }
    g_H3.ByChid[C->Chid - H3_CHID_FIRST] = NULL;
    for (i = 0u; i < H3_CTX_PTES; ++i) pt3[((H3_CTX_VA(C->Win) >> 12) + i) & 0x7FFFu] = 0u;
    KeMemoryBarrier();
    if (HaveGate && !H3FlushVm(Dev, Vm)) {
        g_H1.Quarantined = TRUE;                      /* stale TLB may still name the block */
        C->Faulted = TRUE;
        return;
    }
    H3ObjFree(Dev, &C->Blk);
    ExFreePoolWithTag(C, 'h3wS');
    --g_H3.Ctxs;
    InterlockedDecrement(&Dev->H2Channels);
}

/* Queue, BlitGate held. */
static NTSTATUS H3CtxDestroy(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, const struct swgpu_h3_ctx_destroy *A)
{
    H3_CTX *c;
    NTSTATUS status = STATUS_INVALID_HANDLE;
    if (A->version != SWGPU_UAPI_VERSION) return STATUS_INVALID_PARAMETER;
    H1Lock();
    c = H3FindCtx(F->H3Vm, A->ctx);
    if (c != NULL) { H3CtxDestroyLocked(Dev, F->H3Vm, c, TRUE); status = STATUS_SUCCESS; }
    H1Unlock();
    return status;
}

/* 0.23.10 (W8b3 speed): where the GPU waits go. Measurement only. Totals since
 * the driver loaded, written to Parameters\H3Stats (REG_BINARY, all ULONG)
 * every 5 s from H3Wait; Render.ps1 subtracts a "before" from an "after". */
#define H3S_MAGIC   0x53334831u
#define H3S_ROWS    16u
typedef struct _H3S_ROW {                /* by channel id; changed with the H1 lock held */
    ULONG Pid, Waits, WaitUs, Loops, LockUs, GateMiss, Flushes, FlushUs, FlushMaxUs, Flush2;
    ULONG Execs, ExecFlushUs, TurnCount, TurnUs, TurnMaxUs, DoneFirst;
} H3S_ROW;
typedef struct _H3S {
    ULONG Magic, Bytes, Version, UpMs;
    ULONG IoctlGateWaits, IoctlGateUs, IoctlGateMaxUs, Presents, PresentUs, PresentMaxUs, PresentRefused, PowerOffs;
    ULONG ClockReads, PllCfg, PllCoeff, SelVco, BypassCtrl, Gpc2Out, Slowdown, CntrCfg;
    ULONG GpcKhz, MeasuredKhz, GpcKhzMin, MeasuredKhzMin;
    H3S_ROW Row[H3S_ROWS];
    ULONG Sleeps, SleepUs, SleepMaxUs, SleepSetUs;   /* 0.23.11: pauses between two polls */
} H3S;
static H3S g_H3S;
static volatile LONG64 g_H3SNext;        /* interrupt time of the next publish */
static SWGPU_F2_RESULT g_H3SClock;       /* BlitGate held */

static ULONG H3SUs(LONGLONG From)
{
    LARGE_INTEGER f, n = KeQueryPerformanceCounter(&f);
    return (ULONG)((n.QuadPart - From) * 1000000ll / f.QuadPart);
}

static LONGLONG H3SNow(VOID) { return KeQueryPerformanceCounter(NULL).QuadPart; }

static VOID H3SMax(PULONG Max, ULONG Us) { if (Us > *Max) *Max = Us; }

/* Lock held: how long the fences From+1..To took from submit until a wait saw them done. */
static VOID H3STurn(const H3_CTX *C, H3S_ROW *R, ULONG64 From, ULONG64 To)
{
    ULONG n;
    for (n = 0u; n < H3_MAX_INFLIGHT && To > From; ++n, --To) {
        LONGLONG t = C->ExecQpc[To % H3_MAX_INFLIGHT];
        ULONG us;
        if (t == 0) continue;
        us = H3SUs(t);
        ++R->TurnCount; R->TurnUs += us; H3SMax(&R->TurnMaxUs, us);
    }
}

/* 0.23.11 (W8b3 speed): the pause between two polls of H3Wait. The 1 ms
 * KeDelayExecutionThread took about 4 ms on hardware (wait-0423), so every GPU
 * wait ended late. A high-resolution timer keeps to the time asked for.
 * Parameters\H3WaitUs: 0 = the old 1 ms delay, else 100..1000 (default 500);
 * read again every 5 s, so both ways can be compared without a restart. */
#define H3_WAIT_US_DEFAULT 500u
#define H3_WAIT_FINE_MS    50ll           /* longer waits go back to 1 ms delays */
static volatile LONG g_H3WaitUs = H3_WAIT_US_DEFAULT;

static VOID H3WaitPause(PEX_TIMER *Timer, LONGLONG ElapsedMs)
{
    ULONG us = (ULONG)InterlockedCompareExchange(&g_H3WaitUs, 0, 0), took;
    LONGLONG t = H3SNow();
    if (us != 0u && ElapsedMs < H3_WAIT_FINE_MS && *Timer == NULL)
        *Timer = ExAllocateTimer(NULL, NULL, EX_TIMER_HIGH_RESOLUTION);
    if (us != 0u && ElapsedMs < H3_WAIT_FINE_MS && *Timer != NULL) {
        (VOID)ExSetTimer(*Timer, -(LONGLONG)us * 10ll, 0, NULL);
        (VOID)KeWaitForSingleObject(*Timer, Executive, KernelMode, FALSE, NULL);
    } else Ms(1u);
    took = H3SUs(t);
    InterlockedIncrement((volatile LONG *)&g_H3S.Sleeps);
    InterlockedExchangeAdd((volatile LONG *)&g_H3S.SleepUs, (LONG)took);
    H3SMax(&g_H3S.SleepMaxUs, took);
}

static BOOLEAN H3SFlush(PSWGPU_DEVICE Dev, H3S_ROW *R)
{
    ULONG writes[2][3], polls, us;
    LONGLONG t = H3SNow();
    BOOLEAN ok = F2L2(Dev, writes, &polls);
    us = H3SUs(t);
    ++R->Flushes; R->FlushUs += us; H3SMax(&R->FlushMaxUs, us);
    return ok;
}

/* BlitGate held, GPU online; registers are only read (about 0.3 ms every 5 s). */
static VOID H3SReadClock(PSWGPU_DEVICE Dev)
{
    SWGPU_F2_RESULT *k = &g_H3SClock;
    RtlZeroMemory(k, sizeof(*k));
    F2ReadClock(Dev, k);
    ++g_H3S.ClockReads;
    g_H3S.PllCfg = k->PllCfg; g_H3S.PllCoeff = k->PllCoeff; g_H3S.SelVco = k->SelVco;
    g_H3S.BypassCtrl = k->BypassCtrl; g_H3S.Gpc2Out = k->Gpc2Out; g_H3S.Slowdown = k->Slowdown;
    g_H3S.CntrCfg = k->CntrCfg; g_H3S.GpcKhz = k->GpcKhz; g_H3S.MeasuredKhz = k->MeasuredKhz;
    if (g_H3S.ClockReads == 1u || k->GpcKhz < g_H3S.GpcKhzMin) g_H3S.GpcKhzMin = k->GpcKhz;
    if (k->MeasuredKhz != 0u && (g_H3S.MeasuredKhzMin == 0u || k->MeasuredKhz < g_H3S.MeasuredKhzMin))
        g_H3S.MeasuredKhzMin = k->MeasuredKhz;
}

/* PASSIVE_LEVEL, no lock and no gate held. */
static VOID H3SPublish(PSWGPU_DEVICE Dev)
{
    if (InterlockedExchange(&g_H3SPublishDue, 0) == 0) return;
    g_H3S.Magic = H3S_MAGIC;
    g_H3S.Bytes = sizeof(g_H3S);
    g_H3S.Version = SWGPU_VERSION;
    g_H3S.UpMs = (ULONG)(KeQueryInterruptTime() / 10000ull);
    g_H3S.PowerOffs = Dev->PowerOffs;
    {
        ULONG us = ReadParam(L"H3WaitUs", H3_WAIT_US_DEFAULT);
        if (us != 0u && us < 100u) us = 100u;
        if (us > 1000u) us = 1000u;
        InterlockedExchange(&g_H3WaitUs, (LONG)us);
        g_H3S.SleepSetUs = us;
    }
    if (SwGpuParamsPath[0] != L'\0' && KeGetCurrentIrql() == PASSIVE_LEVEL)
        (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, SwGpuParamsPath, L"H3Stats", REG_BINARY, &g_H3S, sizeof(g_H3S));
}

/* Queue, BlitGate held. */
static NTSTATUS H3Exec(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, struct swgpu_h3_exec *A)
{
    H3_CTX *c;
    NTSTATUS status = STATUS_SUCCESS;
    ULONG get, put, k, need, t, userd, writes[2][3], polls;
    ULONG64 fence;
    PULONG gp, tr;
    A->fence = 0u;
    if (A->version != SWGPU_UAPI_VERSION || A->count > SWGPU_H3_MAX_EXECS) {
        A->result = (ULONG)STATUS_INVALID_PARAMETER;
        return STATUS_INVALID_PARAMETER;
    }
    H1Lock();
    c = H3FindCtx(F->H3Vm, A->ctx);
    if (c == NULL) { status = STATUS_INVALID_HANDLE; goto out; }
    H2CheckRecover(Dev, c->Chid);
    if (c->Faulted) { status = (NTSTATUS)SWGPU_H3_STATUS_FAULTED; goto out; }
    if (H3Lost(Dev, c)) { status = (NTSTATUS)SWGPU_H3_STATUS_LOST; goto out; }
    for (k = 0u; k < A->count; ++k)
        if (A->entries[k].size_dw == 0u || A->entries[k].size_dw > 0x1FFFFFu || (A->entries[k].va & 3u) ||
            A->entries[k].va >= H3_VA_END) { status = STATUS_INVALID_PARAMETER; goto out; }
    if (c->Fence - H3Completed(c) >= H3_MAX_INFLIGHT) { status = STATUS_DEVICE_BUSY; goto out; }
    userd = BAR1_D3_LOW_VA + c->Chid * 0x200u;
    get = Rd(Dev->Bar1Cpu, userd + 0x88u);
    put = c->Put;
    need = A->count + 1u;
    if (((get - put - 1u) & (H2_GPFIFO_ENTRIES - 1u)) < need) { status = STATUS_DEVICE_BUSY; goto out; }
    H3PublishOuter(Dev);
    if (H1PublishOuter()) F2FlushOuter(Dev);
    gp = (PULONG)(c->Blk.Kva + H3_BLK_GPFIFO * PAGE_SIZE);
    for (k = 0u; k < A->count; ++k) {
        const struct swgpu_h3_exec_entry *e = &A->entries[k];
        gp[put * 2u] = (ULONG)e->va;
        gp[put * 2u + 1u] = ((ULONG)(e->va >> 32) & 0xFFu) | (e->size_dw << 10) |
                            ((e->flags & SWGPU_H3_EXEC_NO_PREFETCH) ? 0x80000000u : 0u);
        put = (put + 1u) & (H2_GPFIFO_ENTRIES - 1u);
    }
    fence = c->Fence + 1u;
    t = (ULONG)(fence % H2_TRAILERS);
    tr = (PULONG)(c->Blk.Kva + H3_BLK_TRAILER * PAGE_SIZE + t * 32u);
    tr[0] = F1Method(0u, 0x0010u, 4u);
    tr[1] = 0u; tr[2] = H3_CTX_VA(c->Win) + 0x23000u; tr[3] = (ULONG)fence;
    tr[4] = 0x01000002u;                    /* release, WFI enabled, 4 bytes */
    gp[put * 2u] = H3_CTX_VA(c->Win) + 0x22000u + t * 32u;
    gp[put * 2u + 1u] = H2_TRAILER_DWORDS << 10;
    put = (put + 1u) & (H2_GPFIFO_ENTRIES - 1u);
    KeMemoryBarrier();
    {
        LONGLONG tf = H3SNow();
        if (!F2L2(Dev, writes, &polls)) { status = STATUS_DEVICE_HARDWARE_ERROR; goto out; }
        ++g_H3S.Row[c->Chid % H3S_ROWS].Execs;
        g_H3S.Row[c->Chid % H3S_ROWS].ExecFlushUs += H3SUs(tf);
        c->ExecQpc[fence % H3_MAX_INFLIGHT] = H3SNow();
    }
    if (c->Fence == H3Completed(c)) c->LastProgress = KeQueryInterruptTime();
    Wr(Dev->Bar1Cpu, userd + 0x8Cu, put);
    c->Put = put;
    c->Fence = fence;
    A->fence = fence;
    InterlockedExchange64(&Dev->LastBlitTime, (LONG64)KeQueryInterruptTime());
out:
    A->result = (ULONG)status;
    H1Unlock();
    return status;
}

/* Caller context, like H2Wait: flushes, notices faults/hangs, recovers. */
static NTSTATUS H3Wait(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, struct swgpu_h3_wait *A)
{
    LARGE_INTEGER start, freq;
    ULONG loops = 0u, ms = A->timeout_ms > 60000u ? 60000u : A->timeout_ms;
    NTSTATUS status = (NTSTATUS)SWGPU_H3_STATUS_TIMEOUT;
    LONG64 due = InterlockedCompareExchange64(&g_H3SNext, 0, 0);
    BOOLEAN publish = (LONG64)KeQueryInterruptTime() >= due &&
        InterlockedCompareExchange64(&g_H3SNext, (LONG64)KeQueryInterruptTime() + 50000000ll, due) == due;
    BOOLEAN clock = publish;
    LONGLONG slice, elapsed;
    PEX_TIMER timer = NULL;
    start = KeQueryPerformanceCounter(&freq);
    slice = start.QuadPart;
    for (;;) {
        H3_CTX *c;
        BOOLEAN gate = InterlockedCompareExchange(&Dev->BlitGate, 1, 0) == 0;
        LONGLONG tl = H3SNow();
        H3S_ROW *row;
        H1Lock();
        c = H3FindCtx(F->H3Vm, A->ctx);
        if (c == NULL) status = STATUS_INVALID_HANDLE;
        else {
            ULONG64 before = c->FlushedDone;
            row = &g_H3S.Row[c->Chid % H3S_ROWS];
            row->Pid = HandleToULong(PsGetCurrentProcessId());
            row->LockUs += H3SUs(tl);
            ++row->Loops;
            if (loops++ == 0u) ++row->Waits;
            if (!gate) ++row->GateMiss;
            if (gate) {
                H2CheckRecover(Dev, c->Chid);
                if (!H3Lost(Dev, c) && InterlockedCompareExchange(&Dev->BlitOnline, 0, 0)) {
                    ULONG get;
                    /* 0.23.7 (W8b3 flicker): read the semaphore FIRST, then flush L2. Before,
                       work that completed between the flush and the read was reported done
                       while its last writes were still dirty in L2: the CPU (and the panel)
                       read the old contents of that memory (the IDD staging buffer of two
                       frames ago in the region that had just changed: the menu flicker). */
                    KeMemoryBarrier();
                    ULONG64 seen = H3Completed(c);
                    if (H3SFlush(Dev, row) && seen > c->FlushedDone) c->FlushedDone = seen;
                    KeMemoryBarrier();
                    get = Rd(Dev->Bar1Cpu, BAR1_D3_LOW_VA + c->Chid * 0x200u + 0x88u);
                    ULONG64 done = H3Completed(c);
                    /* the semaphore itself may only have reached memory with that flush:
                       flush once more for what became visible now (no 1 ms retry) */
                    if (done > c->FlushedDone) { ++row->Flush2; if (H3SFlush(Dev, row)) c->FlushedDone = done; }
                    if (get != c->LastGet || done != c->LastCompleted) {
                        c->LastGet = get;
                        c->LastCompleted = done;
                        c->LastProgress = KeQueryInterruptTime();
                    } else if (c->Fence > done &&
                               KeQueryInterruptTime() - c->LastProgress >= H2_HANG_MS * 10000ull) {
                        (VOID)H2RecoverGpu(Dev, c->Chid, H2_REASON_HANG);
                    }
                    if (clock && Dev->Car != NULL && !Dev->BlitReset && Dev->ResidentActive) { clock = FALSE; H3SReadClock(Dev); }
                }
            }
            KeMemoryBarrier();
            /* 0.23.7: only what was seen complete before an L2 flush counts as done; with the
               GPU off (idle power-off flushed everything) the semaphore is the truth */
            A->completed = InterlockedCompareExchange(&Dev->BlitOnline, 0, 0) ? c->FlushedDone : H3Completed(c);
            if (c->FlushedDone > before) H3STurn(c, row, before, c->FlushedDone);
            if (A->completed >= A->fence) { status = STATUS_SUCCESS; if (loops == 1u) ++row->DoneFirst; }
            else if (c->Faulted) status = (NTSTATUS)SWGPU_H3_STATUS_FAULTED;
            else if (H3Lost(Dev, c)) status = (NTSTATUS)SWGPU_H3_STATUS_LOST;
            row->WaitUs += H3SUs(slice);
            slice = H3SNow();
        }
        H1Unlock();
        if (gate) InterlockedExchange(&Dev->BlitGate, 0);
        if (status != (NTSTATUS)SWGPU_H3_STATUS_TIMEOUT) break;
        elapsed = (KeQueryPerformanceCounter(NULL).QuadPart - start.QuadPart) * 1000ll / freq.QuadPart;
        if (elapsed >= ms) break;
        H3WaitPause(&timer, elapsed);
    }
    if (timer != NULL) (VOID)ExDeleteTimer(timer, TRUE, FALSE, NULL);
    if (publish) InterlockedExchange(&g_H3SPublishDue, 1);   /* 0.23.12: G1Timer writes it, not this waiting thread */
    A->result = (ULONG)status;
    return status;
}

/* Caller context. */
static VOID H3Info(PSWGPU_DEVICE Dev, struct swgpu_h3_info *I)
{
    RtlZeroMemory(I, sizeof(*I));
    I->version = SWGPU_UAPI_VERSION;
    I->driver_version = SWGPU_VERSION;
    I->chipset = 0x12Bu;
    I->gpc_count = 1u; I->tpc_count = 2u; I->sm_arch = 53u;
    I->page_size = PAGE_SIZE;
    I->va_start = H3_VA_START; I->va_end = H3_VA_END;
    I->mem_total = (ULONGLONG)H3_MAX_PAGES * PAGE_SIZE;
    if (H3ZcullPages() != 0u) { I->zcull_aliquots = g_ZcullAliquots; I->zcull_ctx_bytes = g_GrVm.ZcullBytes; }
    I->cls_3d = 0xB197u; I->cls_compute = 0xB1C0u; I->cls_copy = 0xB0B5u; I->cls_2d = 0x902Du; I->cls_m2mf = 0xA140u;
    if (InterlockedCompareExchange(&Dev->BlitGate, 1, 0) == 0) {
        if (Dev->ResidentActive && !Dev->BlitReset && InterlockedCompareExchange(&Dev->BlitOnline, 0, 0)) {
            ULONG lo0 = Rd(Dev->Bar0, NV_PTIMER_TIME_0), hi = Rd(Dev->Bar0, NV_PTIMER_TIME_1), lo1 = Rd(Dev->Bar0, NV_PTIMER_TIME_0);
            if (lo1 < lo0) hi = Rd(Dev->Bar0, NV_PTIMER_TIME_1);
            I->timestamp = ((ULONGLONG)hi << 32) | lo1;
            I->resident = 1u;
        }
        InterlockedExchange(&Dev->BlitGate, 0);
    }
}

/* Caller context; no GPU access, no VM for the handle. */
static VOID H3Usage(struct swgpu_h3_usage *U)
{
    KIRQL irql;
    RtlZeroMemory(U, sizeof(*U));
    U->version = SWGPU_UAPI_VERSION;
    U->driver_version = SWGPU_VERSION;
    KeAcquireSpinLock(&g_Usage.Lock, &irql);
    g_Usage.Wanted = KeQueryInterruptTime();
    U->resident = g_Usage.Resident;
    U->percent = g_Usage.Percent;
    U->busy_us = g_Usage.BusyUs;
    U->sampled_us = g_Usage.SampledUs;
    U->samples = g_Usage.Samples;
    U->skipped = g_Usage.Skipped;
    KeReleaseSpinLock(&g_Usage.Lock, irql);
    if (U->resident != 0u) U->gpc_khz = g_H3S.GpcKhz;
}

/* File cleanup (owning process or attached): contexts first, then memory. */
static VOID H3CleanupFile(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F)
{
    H3_VM *vm;
    ULONG i;
    BOOLEAN gate = FALSE, attached = FALSE;
    DECLSPEC_ALIGN(16) ULONGLONG apc[8];
    H1Lock();
    F->H3Closing = TRUE;                              /* no new VM on this handle from now on */
    vm = F->H3Vm;
    H1Unlock();
    if (vm == NULL) return;
    if (vm->Process != PsGetCurrentProcess() && !vm->ProcessExited) {   /* user mappings live there */
        KeStackAttachProcess((PRKPROCESS)vm->Process, apc);
        attached = TRUE;
    }
    for (i = 0u; i < 3000u && !gate; ++i) {
        gate = InterlockedCompareExchange(&Dev->BlitGate, 1, 0) == 0;
        if (!gate) Ms(1u);
    }
    H1Lock();
    for (i = 0u; i < H3_CTX_WINDOWS; ++i)
        if (vm->Ctx[i] != NULL) H3CtxDestroyLocked(Dev, vm, vm->Ctx[i], gate);
    /* No context of this VM can run now: its tables and memory can go. */
    for (i = 1u; i < H3_MAX_MEMS; ++i)
        if (vm->Mem[i] != NULL) { H3MemRelease(Dev, vm->Mem[i]); ExFreePoolWithTag(vm->Mem[i], 'h3wS'); --g_H3.Mems; }
    for (i = 0u; i < H3_PDES; ++i)
        if (vm->Pt[i] != NULL) { H3ObjFree(Dev, vm->Pt[i]); ExFreePoolWithTag(vm->Pt[i], 'h3wS'); }
    if (vm->NullPg.Pages != 0u) H3ObjFree(Dev, &vm->NullPg);
    H3ObjFree(Dev, &vm->Pgd);
    RemoveEntryList(&vm->Link);
    ObDereferenceObject(vm->Process);
    ExFreePoolWithTag(vm, 'h3wS');
    F->H3Vm = NULL;
    --g_H3.Vms;
    H1Unlock();
    if (gate) InterlockedExchange(&Dev->BlitGate, 0);
    if (attached) KeUnstackDetachProcess(apc);
    Trace(L"H3Cleanups", ReadParam(L"H3Cleanups", 0u) + 1u);
}

/* Process exit (runs in the exiting process, address space still there):
 * remove the user mappings of its VMs now, so a handle duplicated into
 * another process cannot keep MDL mappings in a dead address space. The
 * pages stay until the handle closes (H3CleanupFile). */
static VOID H3ProcessNotify(HANDLE ParentId, HANDLE ProcessId, BOOLEAN Create)
{
    PEPROCESS proc = PsGetCurrentProcess();
    PLIST_ENTRY e;
    ULONG i;
    UNREFERENCED_PARAMETER(ParentId);
    if (Create || !g_H3.Ready || !g_H1.LockReady || PsGetProcessId(proc) != ProcessId) return;
    H1Lock();
    for (e = g_H3.VmList.Flink; e != &g_H3.VmList; e = e->Flink) {
        H3_VM *vm = CONTAINING_RECORD(e, H3_VM, Link);
        if (vm->Process != proc) continue;
        for (i = 1u; i < H3_MAX_MEMS; ++i) {
            H3_MEM *m = vm->Mem[i];
            if (m != NULL && m->Obj.Uva != NULL) { MmUnmapLockedPages(m->Obj.Uva, m->Obj.Mdl); m->Obj.Uva = NULL; }
        }
        vm->ProcessExited = TRUE;
    }
    H1Unlock();
}

static VOID H3RegisterProcessNotify(BOOLEAN Remove)
{
    if (Remove == !g_H3.NotifyRegistered) return;
    if (NT_SUCCESS(PsSetCreateProcessNotifyRoutine(H3ProcessNotify, Remove)))
        g_H3.NotifyRegistered = !Remove;
    Trace(L"H3ProcessNotify", g_H3.NotifyRegistered ? 1u : 0u);
}

/* Caller-context part (from H1EvtIoInCallerContext). TRUE if handled. */
static BOOLEAN H3CallerContext(PSWGPU_DEVICE Dev, PSWGPU_H1_FILE F, WDFREQUEST Request, ULONG Code)
{
    PVOID buf = NULL;
    NTSTATUS status;
    size_t need;
    switch (Code) {
    case SWGPU_IOCTL_H3_INFO:       need = sizeof(struct swgpu_h3_info); break;
    case SWGPU_IOCTL_H3_MEM_ALLOC:  need = sizeof(struct swgpu_h3_mem_alloc); break;
    case SWGPU_IOCTL_H3_MEM_FREE:   need = sizeof(struct swgpu_h3_mem_free); break;
    case SWGPU_IOCTL_H3_WAIT:       need = sizeof(struct swgpu_h3_wait); break;
    case SWGPU_IOCTL_H3_MEM_SYNC:   need = sizeof(struct swgpu_h3_mem_sync); break;
    case SWGPU_IOCTL_H3_MEM_EXPORT: need = sizeof(struct swgpu_h3_mem_export); break;
    case SWGPU_IOCTL_H3_MEM_IMPORT: need = sizeof(struct swgpu_h3_mem_import); break;
    case SWGPU_IOCTL_H3_SHARE_META: need = sizeof(struct swgpu_h3_share_meta); break;
    case SWGPU_IOCTL_H3_USAGE:      need = sizeof(struct swgpu_h3_usage); break;
    default: return FALSE;
    }
    status = Code == SWGPU_IOCTL_H3_INFO || Code == SWGPU_IOCTL_H3_USAGE ?
        WdfRequestRetrieveOutputBuffer(Request, need, &buf, NULL) :
        WdfRequestRetrieveInputBuffer(Request, need, &buf, NULL);
    if (NT_SUCCESS(status) && Code != SWGPU_IOCTL_H3_INFO && Code != SWGPU_IOCTL_H3_MEM_FREE &&
        Code != SWGPU_IOCTL_H3_MEM_SYNC && Code != SWGPU_IOCTL_H3_USAGE)
        status = WdfRequestRetrieveOutputBuffer(Request, need, &buf, NULL);   /* same system buffer */
    if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return TRUE; }
    switch (Code) {
    case SWGPU_IOCTL_H3_INFO:
        {
            H3_VM *vm;
            H1Lock();
            (VOID)H3VmGet(F, !F->HasSlot, &vm);      /* bind the VM to this process now */
            H1Unlock();
        }
        H3Info(Dev, (struct swgpu_h3_info *)buf);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, need);
        break;
    case SWGPU_IOCTL_H3_USAGE:
        H3Usage((struct swgpu_h3_usage *)buf);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, need);
        break;
    case SWGPU_IOCTL_H3_MEM_ALLOC:
        status = H3MemAlloc(F, (struct swgpu_h3_mem_alloc *)buf);
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? need : 0u);
        break;
    case SWGPU_IOCTL_H3_MEM_FREE:
        WdfRequestComplete(Request, H3MemFree(Dev, F, (const struct swgpu_h3_mem_free *)buf));
        break;
    case SWGPU_IOCTL_H3_MEM_SYNC:
        WdfRequestComplete(Request, H3MemSync(F, (const struct swgpu_h3_mem_sync *)buf));
        break;
    case SWGPU_IOCTL_H3_MEM_EXPORT:
        status = H3MemExport(F, (struct swgpu_h3_mem_export *)buf);
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? need : 0u);
        break;
    case SWGPU_IOCTL_H3_MEM_IMPORT:
        status = H3MemImport(F, (struct swgpu_h3_mem_import *)buf);
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? need : 0u);
        break;
    case SWGPU_IOCTL_H3_SHARE_META:
        status = H3ShareMeta(F, (struct swgpu_h3_share_meta *)buf);
        WdfRequestCompleteWithInformation(Request, status, NT_SUCCESS(status) ? need : 0u);
        break;
    default:
        (VOID)H3Wait(Dev, F, (struct swgpu_h3_wait *)buf);     /* result in the buffer */
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, need);
        break;
    }
    return TRUE;
}

/* Queue part (BlitGate held). TRUE if handled. */
static BOOLEAN H3Queue(PSWGPU_DEVICE Dev, WDFREQUEST Request, ULONG Code)
{
    WDFFILEOBJECT file = WdfRequestGetFileObject(Request);
    PVOID buf = NULL;
    NTSTATUS status;
    size_t need;
    switch (Code) {
    case SWGPU_IOCTL_H3_VM_BIND:     need = sizeof(struct swgpu_h3_vm_bind); break;
    case SWGPU_IOCTL_H3_CTX_CREATE:  need = sizeof(struct swgpu_h3_ctx_create); break;
    case SWGPU_IOCTL_H3_CTX_DESTROY: need = sizeof(struct swgpu_h3_ctx_destroy); break;
    case SWGPU_IOCTL_H3_EXEC:        need = sizeof(struct swgpu_h3_exec); break;
    default: return FALSE;
    }
    status = file == NULL ? STATUS_INVALID_DEVICE_REQUEST : WdfRequestRetrieveInputBuffer(Request, need, &buf, NULL);
    if (NT_SUCCESS(status) && Code != SWGPU_IOCTL_H3_CTX_DESTROY)
        status = WdfRequestRetrieveOutputBuffer(Request, need, &buf, NULL);
    if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return TRUE; }
    switch (Code) {
    case SWGPU_IOCTL_H3_VM_BIND:     (VOID)H3VmBind(Dev, SwGpuH1File(file), (struct swgpu_h3_vm_bind *)buf); break;
    case SWGPU_IOCTL_H3_CTX_CREATE:  (VOID)H3CtxCreate(Dev, SwGpuH1File(file), (struct swgpu_h3_ctx_create *)buf); break;
    case SWGPU_IOCTL_H3_CTX_DESTROY:
        WdfRequestComplete(Request, H3CtxDestroy(Dev, SwGpuH1File(file), (const struct swgpu_h3_ctx_destroy *)buf));
        return TRUE;
    default:                         (VOID)H3Exec(Dev, SwGpuH1File(file), (struct swgpu_h3_exec *)buf); break;
    }
    WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, need);   /* result in the struct */
    return TRUE;
}

/* 0.22.0 (W5b): switchrender sends H3 requests from a kernel handle in its
 * system thread (ZwDeviceIoControlFile, RequestorMode KernelMode). Only the
 * H3 calls are allowed that way; such a handle gets kernel-only memory
 * (cpu_ptr = non-cached kernel VA) and never mixes with user requests. */
static BOOLEAN H3IsCode(ULONG Code)
{
    return Code == SWGPU_IOCTL_H3_INFO || Code == SWGPU_IOCTL_H3_MEM_ALLOC || Code == SWGPU_IOCTL_H3_MEM_FREE ||
           Code == SWGPU_IOCTL_H3_VM_BIND || Code == SWGPU_IOCTL_H3_CTX_CREATE || Code == SWGPU_IOCTL_H3_CTX_DESTROY ||
           Code == SWGPU_IOCTL_H3_EXEC || Code == SWGPU_IOCTL_H3_WAIT;
}

static BOOLEAN H3RequestModeOk(WDFREQUEST Request, ULONG Code)
{
    WDFFILEOBJECT file = WdfRequestGetFileObject(Request);
    PSWGPU_H1_FILE f;
    if (file == NULL || KeGetCurrentIrql() != PASSIVE_LEVEL) return FALSE;
    f = SwGpuH1File(file);
    if (WdfRequestGetRequestorMode(Request) == UserMode) return !f->H3Kernel;
    if (!H3IsCode(Code)) return FALSE;
    if (!f->H3Kernel) {
        if (f->H3Vm != NULL || f->HasSlot) return FALSE;     /* already used from user mode */
        f->H3Kernel = TRUE;
    }
    return TRUE;
}

/* (moved from swgpu-h1.inc in 0.17.0) ALLOC / FREE / INFO / H2 WAIT run in the
 * caller's process (user mappings, long waits); COPY goes
 * through the power-managed sequential queue like the other GPU IOCTLs. */
static VOID H1EvtIoInCallerContext(WDFDEVICE Device, WDFREQUEST Request)
{
    PSWGPU_DEVICE dev = SwGpuGetDevice(Device);
    WDF_REQUEST_PARAMETERS params;
    PSWGPU_H1_FILE f;
    PVOID in = NULL, out = NULL;
    NTSTATUS status;
    ULONG code;
    WDF_REQUEST_PARAMETERS_INIT(&params);
    WdfRequestGetParameters(Request, &params);
    code = params.Type == WdfRequestTypeDeviceControl ? params.Parameters.DeviceIoControl.IoControlCode : 0u;
    if (code == SWGPU_IOCTL_H3_VM_BIND || code == SWGPU_IOCTL_H3_CTX_CREATE || code == SWGPU_IOCTL_H3_EXEC) {
        /* The queue may run these on any thread: make sure the handle's VM
         * exists and belongs to this process before they are queued. */
        H3_VM *vm = NULL;
        if (!H3RequestModeOk(Request, code)) {
            WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
            return;
        }
        f = SwGpuH1File(WdfRequestGetFileObject(Request));
        H1Lock();
        status = H3VmGet(f, code != SWGPU_IOCTL_H3_EXEC, &vm);
        if (NT_SUCCESS(status) && vm->Process != PsGetCurrentProcess()) status = STATUS_ACCESS_DENIED;
        H1Unlock();
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
    }
    if (code != IOCTL_SWGPU_H1_ALLOC && code != IOCTL_SWGPU_H1_FREE && code != IOCTL_SWGPU_H1_INFO &&
        code != IOCTL_SWGPU_H2_WAIT && code != SWGPU_IOCTL_H3_INFO && code != SWGPU_IOCTL_H3_MEM_ALLOC &&
        code != SWGPU_IOCTL_H3_MEM_FREE && code != SWGPU_IOCTL_H3_WAIT && code != SWGPU_IOCTL_H3_MEM_SYNC &&
        code != SWGPU_IOCTL_H3_MEM_EXPORT && code != SWGPU_IOCTL_H3_MEM_IMPORT && code != SWGPU_IOCTL_H3_SHARE_META &&
        code != SWGPU_IOCTL_H3_USAGE) {
        status = WdfDeviceEnqueueRequest(Device, Request);
        if (!NT_SUCCESS(status)) WdfRequestComplete(Request, status);
        return;
    }
    if (!H3RequestModeOk(Request, code)) {
        WdfRequestComplete(Request, STATUS_INVALID_DEVICE_REQUEST);
        return;
    }
    f = SwGpuH1File(WdfRequestGetFileObject(Request));
    if (H3CallerContext(dev, f, Request, code)) return;
    if (code == IOCTL_SWGPU_H1_ALLOC) {
        SWGPU_H1_ALLOC_IN copyIn;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SWGPU_H1_ALLOC_IN), &in, NULL);
        if (NT_SUCCESS(status))
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SWGPU_H1_ALLOC_OUT), &out, NULL);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        copyIn = *(SWGPU_H1_ALLOC_IN *)in;        /* in and out share the system buffer */
        status = H1Alloc(f, &copyIn, (SWGPU_H1_ALLOC_OUT *)out);
        WdfRequestCompleteWithInformation(Request, status,
            NT_SUCCESS(status) ? sizeof(SWGPU_H1_ALLOC_OUT) : 0u);
    } else if (code == IOCTL_SWGPU_H2_WAIT) {
        SWGPU_H2_WAIT_IN waitIn;
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SWGPU_H2_WAIT_IN), &in, NULL);
        if (NT_SUCCESS(status))
            status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SWGPU_H2_WAIT_OUT), &out, NULL);
        if (!NT_SUCCESS(status)) { WdfRequestComplete(Request, status); return; }
        waitIn = *(SWGPU_H2_WAIT_IN *)in;
        RtlZeroMemory(out, sizeof(SWGPU_H2_WAIT_OUT));
        ((SWGPU_H2_WAIT_OUT *)out)->Version = SWGPU_VERSION;
        (VOID)H2Wait(dev, f, &waitIn, (SWGPU_H2_WAIT_OUT *)out);
        WdfRequestCompleteWithInformation(Request, STATUS_SUCCESS, sizeof(SWGPU_H2_WAIT_OUT));
    } else if (code == IOCTL_SWGPU_H1_FREE) {
        status = WdfRequestRetrieveInputBuffer(Request, sizeof(SWGPU_H1_FREE_IN), &in, NULL);
        if (NT_SUCCESS(status)) status = H1Free(dev, f, (const SWGPU_H1_FREE_IN *)in);
        WdfRequestComplete(Request, status);
    } else {
        status = WdfRequestRetrieveOutputBuffer(Request, sizeof(SWGPU_H1_INFO_OUT), &out, NULL);
        if (NT_SUCCESS(status)) H1Info(dev, f, (SWGPU_H1_INFO_OUT *)out);
        WdfRequestCompleteWithInformation(Request, status,
            NT_SUCCESS(status) ? sizeof(SWGPU_H1_INFO_OUT) : 0u);
    }
}
