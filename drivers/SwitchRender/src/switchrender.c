/*
 * switchrender.sys - Nintendo Switch GPU (GM20B), WDDM render-only adapter.
 *
 * W3 of the GPU WDDM plan. A separate root-enumerated device
 * (Root\SwitchWoaRender) so the working switchgpu driver stays untouched.
 *
 * Stage W3a (this file): the adapter only has to appear in Windows as a
 * render-only WDDM 1.3 adapter (D3DKMTEnumAdapters2, dxgkrnl scheduler and
 * memory manager running). There is no hardware access yet:
 *   - one aperture segment, nothing is really mapped;
 *   - DMA buffers are not executed; every submission is completed from a DPC;
 *   - no user-mode driver.
 * Later stages forward work to switchgpu (GM20B channels) instead.
 *
 * Debug values go to HKLM\SYSTEM\CurrentControlSet\Services\switchrender\Parameters
 * (written only at PASSIVE_LEVEL).
 */

#define DXGKDDI_INTERFACE_VERSION 0x4002    /* DXGKDDI_INTERFACE_VERSION_WDDM1_3 */

#include <ntddk.h>
#include <dispmprt.h>
#include <ntstrsafe.h>

#define SWR_VERSION        0x00000105u      /* 0.1.5 */
#define SWR_TAG            'RwsS'
#define SWR_APERTURE_BASE  0x100000000ull   /* GPU logical base of the aperture segment */
#define SWR_APERTURE_SIZE  (512ull * 1024 * 1024)
#define SWR_DMA_SIZE       (64u * 1024)
#define SWR_PAGING_SIZE    (64u * 1024)
#define SWR_LIST_SIZE      256u

/* Private data shared with a future user-mode driver. */
#define SWR_ALLOC_MAGIC    0x52574153u      /* 'SAWR' */
typedef struct _SWR_ALLOC_DATA {
    ULONG Magic;
    ULONG Width;
    ULONG Height;
    ULONG Pitch;
    ULONG Format;                           /* D3DDDIFORMAT */
    ULONG Reserved;
    ULONGLONG Size;
} SWR_ALLOC_DATA;

typedef struct _SWR_UMD_INFO {
    ULONG Version;
    ULONG KmdVersion;
    ULONG Reserved[6];
} SWR_UMD_INFO;

typedef struct _SWR_ALLOCATION {
    SWR_ALLOC_DATA Data;
} SWR_ALLOCATION, *PSWR_ALLOCATION;

typedef struct _SWR_DEVICE {
    HANDLE RuntimeHandle;
} SWR_DEVICE, *PSWR_DEVICE;

typedef struct _SWR_CONTEXT {
    HANDLE RuntimeHandle;
    UINT NodeOrdinal;
    BOOLEAN System;
} SWR_CONTEXT, *PSWR_CONTEXT;

typedef struct _SWR_ADAPTER {
    PDEVICE_OBJECT Pdo;
    DXGKRNL_INTERFACE Dxgk;
    BOOLEAN Started;
    KDPC CompleteDpc;
    KSPIN_LOCK Lock;
    volatile LONG SubmittedFence;           /* last fence handed to SubmitCommand */
    volatile LONG CompletedFence;           /* last fence reported as completed */
    volatile LONG PreemptFence;             /* pending preemption request, 0 = none */
    volatile LONG PreemptReport;            /* preemption fence being reported */
    volatile LONG NotifyFence;              /* value used by the sync callback */
    volatile LONG NotifyKind;               /* 0 = completed, 1 = preempted */
} SWR_ADAPTER, *PSWR_ADAPTER;

/* ------------------------------------------------------------ debug counters */

enum {
    C_Add, C_Start, C_Stop, C_Remove, C_Qai, C_CreateDevice, C_DestroyDevice,
    C_CreateContext, C_DestroyContext, C_CreateAlloc, C_DestroyAlloc, C_StdAlloc,
    C_OpenAlloc, C_CloseAlloc, C_Paging, C_Submit, C_Complete, C_Preempt, C_Render,
    C_Present, C_Patch, C_Escape, C_Reset, C_Restart, C_Power, C_SyncFail, C_Count
};
static const PCWSTR gCountName[C_Count] = {
    L"CntAdd", L"CntStart", L"CntStop", L"CntRemove", L"CntQai", L"CntCreateDevice", L"CntDestroyDevice",
    L"CntCreateContext", L"CntDestroyContext", L"CntCreateAlloc", L"CntDestroyAlloc", L"CntStdAlloc",
    L"CntOpenAlloc", L"CntCloseAlloc", L"CntPaging", L"CntSubmit", L"CntComplete", L"CntPreempt", L"CntRender",
    L"CntPresent", L"CntPatch", L"CntEscape", L"CntReset", L"CntRestart", L"CntPower", L"CntSyncFail"
};
static volatile LONG gCount[C_Count];
static volatile LONG gQaiMask;              /* bit n = QAI type n seen (n < 32) */
static volatile LONG gQaiUnsupported;       /* bit n = QAI type n answered NOT_SUPPORTED */
static volatile LONG gPagingMask;           /* bit n = paging operation n seen */
static volatile LONG gStdAllocMask;         /* bit n = standard allocation type n seen */
static volatile LONG gLastSyncStatus;
static volatile LONG gStartStatus = -1;

static UCHAR gQi[12 * 20];
static ULONG gQiN;
static PSWR_ADAPTER gAdapter;               /* single adapter */
static WCHAR gParamPathBuf[260];
static UNICODE_STRING gParamPath;

static __forceinline VOID Count(int i) { InterlockedIncrement(&gCount[i]); }

static VOID RegPutDword(PCWSTR Name, ULONG Value)
{
    if (gParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, Name, REG_DWORD, &Value, sizeof(Value));
}

static ULONG RegGetDword(PCWSTR Name, ULONG Default)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    UNICODE_STRING name;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG len = 0, value = Default;

    if (gParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return Default;
    InitializeObjectAttributes(&oa, &gParamPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (!NT_SUCCESS(ZwOpenKey(&key, KEY_READ, &oa))) return Default;
    RtlInitUnicodeString(&name, Name);
    if (NT_SUCCESS(ZwQueryValueKey(key, &name, KeyValuePartialInformation, info, sizeof(buf), &len)) &&
        info->Type == REG_DWORD && info->DataLength == sizeof(ULONG)) {
        value = *(ULONG UNALIGNED *)info->Data;
    }
    ZwClose(key);
    return value;
}

/* Call sequence: one byte per DDI call (ids in the kit's Render.ps1, QAI = 0x80 | type). */
#define SWR_SEQ_MAX 192
static UCHAR gSeq[SWR_SEQ_MAX];
static volatile LONG gSeqN;
static volatile LONG gSeqWritten;

static VOID SeqFlush(VOID)
{
    LONG n = gSeqN;
    if (n > SWR_SEQ_MAX) n = SWR_SEQ_MAX;
    if (gParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL || n == gSeqWritten) return;
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"Seq", REG_BINARY, gSeq, (ULONG)n);
    RegPutDword(L"SeqCount", (ULONG)gSeqN);
    gSeqWritten = n;
}

static VOID SwrTrace(UCHAR Id)
{
    LONG i = InterlockedIncrement(&gSeqN) - 1;
    if (i < SWR_SEQ_MAX) gSeq[i] = Id;
    SeqFlush();
}

/* Writes all counters. PASSIVE_LEVEL only (checked in RegPutDword). */
static VOID Flush(VOID)
{
    int i;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    RegPutDword(L"Version", SWR_VERSION);
    RegPutDword(L"StartStatus", (ULONG)gStartStatus);
    RegPutDword(L"QaiMask", (ULONG)gQaiMask);
    RegPutDword(L"QaiUnsupported", (ULONG)gQaiUnsupported);
    RegPutDword(L"PagingMask", (ULONG)gPagingMask);
    RegPutDword(L"StdAllocMask", (ULONG)gStdAllocMask);
    RegPutDword(L"LastSyncStatus", (ULONG)gLastSyncStatus);
    for (i = 0; i < C_Count; i++) RegPutDword(gCountName[i], (ULONG)gCount[i]);
    SeqFlush();
}

static __forceinline VOID SetBit(volatile LONG *Mask, ULONG Bit)
{
    if (Bit < 32) InterlockedOr(Mask, (LONG)(1u << Bit));
}

/* ------------------------------------------------------------ fence completion */

/* Runs synchronized with the (virtual) interrupt: reports one fence event. */
static BOOLEAN SwrNotifySync(PVOID Context)
{
    PSWR_ADAPTER a = (PSWR_ADAPTER)Context;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA n;

    RtlZeroMemory(&n, sizeof(n));
    if (a->NotifyKind == 1) {
        n.InterruptType = DXGK_INTERRUPT_DMA_PREEMPTED;
        n.DmaPreempted.PreemptionFenceId = (UINT)a->PreemptReport;
        n.DmaPreempted.LastCompletedFenceId = (UINT)a->NotifyFence;
        n.DmaPreempted.NodeOrdinal = 0;
        n.DmaPreempted.EngineOrdinal = 0;
    } else {
        n.InterruptType = DXGK_INTERRUPT_DMA_COMPLETED;
        n.DmaCompleted.SubmissionFenceId = (UINT)a->NotifyFence;
        n.DmaCompleted.NodeOrdinal = 0;
        n.DmaCompleted.EngineOrdinal = 0;
    }
    a->Dxgk.DxgkCbNotifyInterrupt(a->Dxgk.DeviceHandle, &n);
    a->Dxgk.DxgkCbQueueDpc(a->Dxgk.DeviceHandle);
    return TRUE;
}

static VOID SwrReport(PSWR_ADAPTER a, LONG Kind, LONG Fence)
{
    BOOLEAN ret = FALSE;
    NTSTATUS st;
    KIRQL old;

    /* NotifyFence/NotifyKind are shared with SwrNotifySync; serialize reporters. */
    KeAcquireSpinLock(&a->Lock, &old);
    a->NotifyKind = Kind;
    a->NotifyFence = Fence;
    st = a->Dxgk.DxgkCbSynchronizeExecution(a->Dxgk.DeviceHandle, SwrNotifySync, a, 0, &ret);
    if (!NT_SUCCESS(st)) {
        /* No interrupt resource on a root device: report directly. */
        Count(C_SyncFail);
        InterlockedExchange(&gLastSyncStatus, (LONG)st);
        (VOID)SwrNotifySync(a);
    }
    KeReleaseSpinLock(&a->Lock, old);
}

static VOID SwrCompleteDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    PSWR_ADAPTER a = (PSWR_ADAPTER)Context;
    LONG sub, pre;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);

    /* Nothing is executed yet: everything submitted is done. */
    sub = a->SubmittedFence;
    if (sub != a->CompletedFence) {
        InterlockedExchange(&a->CompletedFence, sub);
        Count(C_Complete);
        SwrReport(a, 0, sub);
    }
    pre = InterlockedExchange(&a->PreemptFence, 0);
    if (pre != 0) {
        a->PreemptReport = pre;
        SwrReport(a, 1, a->CompletedFence);
    }
}

/* ------------------------------------------------------------ PnP / adapter */

static DXGKDDI_ADD_DEVICE SwrAddDevice;
static NTSTATUS SwrAddDevice(PDEVICE_OBJECT Pdo, PVOID *MiniportDeviceContext)
{ SwrTrace(1);
    PSWR_ADAPTER a;

    Count(C_Add);
    if (Pdo == NULL || MiniportDeviceContext == NULL) return STATUS_INVALID_PARAMETER;
    a = (PSWR_ADAPTER)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), SWR_TAG);
    if (a == NULL) return STATUS_NO_MEMORY;
    a->Pdo = Pdo;
    KeInitializeSpinLock(&a->Lock);
    KeInitializeDpc(&a->CompleteDpc, SwrCompleteDpc, a);
    *MiniportDeviceContext = a;
    gAdapter = a;
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_START_DEVICE SwrStartDevice;
static NTSTATUS SwrStartDevice(PVOID MiniportDeviceContext, PDXGK_START_INFO DxgkStartInfo,
                               PDXGKRNL_INTERFACE DxgkInterface, PULONG NumberOfVideoPresentSources,
                               PULONG NumberOfChildren)
{ SwrTrace(2);
    PSWR_ADAPTER a = (PSWR_ADAPTER)MiniportDeviceContext;

    UNREFERENCED_PARAMETER(DxgkStartInfo);
    Count(C_Start);
    RtlCopyMemory(&a->Dxgk, DxgkInterface, sizeof(a->Dxgk));
    a->SubmittedFence = 0;
    a->CompletedFence = 0;
    a->PreemptFence = 0;
    /* Render-only: no video present sources and no children. */
    *NumberOfVideoPresentSources = 0;
    *NumberOfChildren = 0;
    a->Started = TRUE;
    gStartStatus = 0;
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_STOP_DEVICE SwrStopDevice;
static NTSTATUS SwrStopDevice(PVOID MiniportDeviceContext)
{ SwrTrace(3);
    PSWR_ADAPTER a = (PSWR_ADAPTER)MiniportDeviceContext;
    Count(C_Stop);
    a->Started = FALSE;
    KeRemoveQueueDpc(&a->CompleteDpc);
    KeFlushQueuedDpcs();
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_REMOVE_DEVICE SwrRemoveDevice;
static NTSTATUS SwrRemoveDevice(PVOID MiniportDeviceContext)
{ SwrTrace(4);
    Count(C_Remove);
    Flush();
    if (gAdapter == MiniportDeviceContext) gAdapter = NULL;
    if (MiniportDeviceContext) ExFreePoolWithTag(MiniportDeviceContext, SWR_TAG);
    return STATUS_SUCCESS;
}

static DXGKDDI_DISPATCH_IO_REQUEST SwrDispatchIoRequest;
static NTSTATUS SwrDispatchIoRequest(PVOID MiniportDeviceContext, ULONG VidPnSourceId, PVIDEO_REQUEST_PACKET VideoRequestPacket)
{ SwrTrace(5);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(VidPnSourceId);
    UNREFERENCED_PARAMETER(VideoRequestPacket);
    return STATUS_NOT_SUPPORTED;
}

static DXGKDDI_INTERRUPT_ROUTINE SwrInterruptRoutine;
static BOOLEAN SwrInterruptRoutine(PVOID MiniportDeviceContext, ULONG MessageNumber)
{
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(MessageNumber);
    return FALSE;
}

static DXGKDDI_DPC_ROUTINE SwrDpcRoutine;
static VOID SwrDpcRoutine(PVOID MiniportDeviceContext)
{
    PSWR_ADAPTER a = (PSWR_ADAPTER)MiniportDeviceContext;
    a->Dxgk.DxgkCbNotifyDpc(a->Dxgk.DeviceHandle);
}

static DXGKDDI_QUERY_CHILD_RELATIONS SwrQueryChildRelations;
static NTSTATUS SwrQueryChildRelations(PVOID MiniportDeviceContext, PDXGK_CHILD_DESCRIPTOR ChildRelations, ULONG ChildRelationsSize)
{ SwrTrace(8);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    if (ChildRelations && ChildRelationsSize) RtlZeroMemory(ChildRelations, ChildRelationsSize);
    return STATUS_SUCCESS;
}

static DXGKDDI_QUERY_CHILD_STATUS SwrQueryChildStatus;
static NTSTATUS SwrQueryChildStatus(PVOID MiniportDeviceContext, PDXGK_CHILD_STATUS ChildStatus, BOOLEAN NonDestructiveOnly)
{ SwrTrace(9);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(ChildStatus);
    UNREFERENCED_PARAMETER(NonDestructiveOnly);
    return STATUS_INVALID_PARAMETER;
}

static DXGKDDI_QUERY_DEVICE_DESCRIPTOR SwrQueryDeviceDescriptor;
static NTSTATUS SwrQueryDeviceDescriptor(PVOID MiniportDeviceContext, ULONG ChildUid, PDXGK_DEVICE_DESCRIPTOR DeviceDescriptor)
{ SwrTrace(10);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(ChildUid);
    UNREFERENCED_PARAMETER(DeviceDescriptor);
    return STATUS_MONITOR_NO_DESCRIPTOR;
}

static DXGKDDI_SET_POWER_STATE SwrSetPowerState;
static NTSTATUS SwrSetPowerState(PVOID MiniportDeviceContext, ULONG DeviceUid, DEVICE_POWER_STATE DevicePowerState, POWER_ACTION ActionType)
{ SwrTrace(11);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(DeviceUid);
    UNREFERENCED_PARAMETER(DevicePowerState);
    UNREFERENCED_PARAMETER(ActionType);
    Count(C_Power);
    return STATUS_SUCCESS;
}

static DXGKDDI_NOTIFY_ACPI_EVENT SwrNotifyAcpiEvent;
static NTSTATUS SwrNotifyAcpiEvent(PVOID MiniportDeviceContext, DXGK_EVENT_TYPE EventType, ULONG Event, PVOID Argument, PULONG AcpiFlags)
{ SwrTrace(12);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    UNREFERENCED_PARAMETER(EventType);
    UNREFERENCED_PARAMETER(Event);
    UNREFERENCED_PARAMETER(Argument);
    UNREFERENCED_PARAMETER(AcpiFlags);
    return STATUS_SUCCESS;
}

static DXGKDDI_RESET_DEVICE SwrResetDevice;
static VOID SwrResetDevice(PVOID MiniportDeviceContext)
{ SwrTrace(13);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
}

static DXGKDDI_UNLOAD SwrUnload;
static VOID SwrUnload(VOID)
{ SwrTrace(14);
}

static DXGKDDI_QUERY_INTERFACE SwrQueryInterface;
static NTSTATUS SwrQueryInterface(PVOID MiniportDeviceContext, PQUERY_INTERFACE QueryInterface)
{ SwrTrace(15);
    UNREFERENCED_PARAMETER(MiniportDeviceContext);
    /* Record which interfaces dxgkrnl asks for: GUID (16) + Size (2) + Version (2), up to 12. */
    if (QueryInterface && QueryInterface->InterfaceType && gQiN < 12) {
        UCHAR *e = &gQi[gQiN * 20];
        RtlCopyMemory(e, QueryInterface->InterfaceType, 16);
        RtlCopyMemory(e + 16, &QueryInterface->Size, 2);
        RtlCopyMemory(e + 18, &QueryInterface->Version, 2);
        gQiN++;
        if (KeGetCurrentIrql() == PASSIVE_LEVEL && gParamPath.Length)
            (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"QiList", REG_BINARY, gQi, gQiN * 20);
    }
    return STATUS_NOT_SUPPORTED;
}

static DXGKDDI_CONTROL_ETW_LOGGING SwrControlEtwLogging;
static VOID SwrControlEtwLogging(BOOLEAN Enable, ULONG Flags, UCHAR Level)
{ SwrTrace(16);
    UNREFERENCED_PARAMETER(Enable);
    UNREFERENCED_PARAMETER(Flags);
    UNREFERENCED_PARAMETER(Level);
}

/* ------------------------------------------------------------ adapter info */

/*
 * CapsMode (Parameters, DWORD) switches parts of DRIVERCAPS so the kit can find
 * which one dxgkrnl rejects (0.1.0 stopped with problem 43 right after DRIVERCAPS):
 *   bit0  MultiEngineAware = 0
 *   bit1  PreemptionCaps = NONE
 *   bit2  SupportNonVGA = FALSE
 *   bit3  HighestAcceptableAddress = 4 GB - 1 (dxgkrnl: "can't see all of available
 *         physical memory", RAM on the Switch ends at 0x17FFFFFFF)
 *   bit4  MaxAllocationListSlotId = 0xFFFF, no aperture commit limit
 *   bit5  report WDDMVersion 1.2 (interface stays 1.3)
 */
static NTSTATUS SwrDriverCaps(DXGK_DRIVERCAPS *c, UINT Size)
{
    ULONG mode = RegGetDword(L"CapsMode", 0);

    RegPutDword(L"CapsSize", Size);
    RegPutDword(L"CapsSizeBuilt", (ULONG)sizeof(DXGK_DRIVERCAPS));
    RegPutDword(L"CapsModeUsed", mode);
    if (Size < FIELD_OFFSET(DXGK_DRIVERCAPS, WDDMVersion) + sizeof(c->WDDMVersion)) return STATUS_BUFFER_TOO_SMALL;
    /* The structure grows with the interface version; clear what dxgkrnl passed. */
    RtlZeroMemory(c, Size);
    c->HighestAcceptableAddress.QuadPart = (mode & 8) ? 0xFFFFFFFFll : 0xFFFFFFFFFll;   /* 36-bit: must cover all RAM */
    c->MaxAllocationListSlotId = (mode & 16) ? 0xFFFF : SWR_LIST_SIZE;
    c->ApertureSegmentCommitLimit = (mode & 16) ? 0 : (SIZE_T)SWR_APERTURE_SIZE;
    c->PresentationCaps.NoScreenToScreenBlt = 1;
    c->PresentationCaps.NoOverlapScreenBlt = 1;
    c->SchedulingCaps.MultiEngineAware = (mode & 1) ? 0 : 1;
    c->MemoryManagementCaps.Value = 0;
    c->MemoryManagementCaps.PagingNode = 0;
    c->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
    c->WDDMVersion = (mode & 32) ? DXGKDDI_WDDMv1_2 : DXGKDDI_WDDMv1_3;
    if (Size >= FIELD_OFFSET(DXGK_DRIVERCAPS, SupportSmoothRotation)) {
        if (!(mode & 2)) {
            c->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_DMA_BUFFER_BOUNDARY;
            c->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_DMA_BUFFER_BOUNDARY;
        }
        c->SupportNonVGA = (mode & 4) ? FALSE : TRUE;
    }
    return STATUS_SUCCESS;
}

static VOID SwrFillSegment(PHYSICAL_ADDRESS *Base, PHYSICAL_ADDRESS *Cpu, SIZE_T *Size, SIZE_T *Commit, DXGK_SEGMENTFLAGS *Flags)
{
    Base->QuadPart = (LONGLONG)SWR_APERTURE_BASE;
    Cpu->QuadPart = 0;
    *Size = (SIZE_T)SWR_APERTURE_SIZE;
    *Commit = (SIZE_T)SWR_APERTURE_SIZE;
    Flags->Value = 0;
    Flags->Aperture = 1;
    Flags->CacheCoherent = 1;
}

static DXGKDDI_QUERYADAPTERINFO SwrQueryAdapterInfo;
static NTSTATUS SwrQueryAdapterInfo(HANDLE hAdapter, const DXGKARG_QUERYADAPTERINFO *q)
{
    NTSTATUS st = STATUS_NOT_SUPPORTED;

    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_Qai);
    SwrTrace((UCHAR)(0x80u | ((ULONG)q->Type & 0x7Fu)));
    SetBit(&gQaiMask, (ULONG)q->Type);

    switch (q->Type) {
    case DXGKQAITYPE_UMDRIVERPRIVATE:
        if (q->OutputDataSize < sizeof(SWR_UMD_INFO)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        {
            SWR_UMD_INFO *u = (SWR_UMD_INFO *)q->pOutputData;
            RtlZeroMemory(u, sizeof(*u));
            u->Version = 1;
            u->KmdVersion = SWR_VERSION;
        }
        st = STATUS_SUCCESS;
        break;

    case DXGKQAITYPE_DRIVERCAPS:
        st = SwrDriverCaps((DXGK_DRIVERCAPS *)q->pOutputData, q->OutputDataSize);
        break;

    case DXGKQAITYPE_QUERYSEGMENT:
        if (q->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        {
            DXGK_QUERYSEGMENTOUT *o = (DXGK_QUERYSEGMENTOUT *)q->pOutputData;
            if (o->pSegmentDescriptor != NULL) {
                DXGK_SEGMENTDESCRIPTOR *d = o->pSegmentDescriptor;
                RtlZeroMemory(d, sizeof(*d));
                SwrFillSegment(&d->BaseAddress, &d->CpuTranslatedAddress, &d->Size, &d->CommitLimit, &d->Flags);
            }
            o->NbSegment = 1;
            o->PagingBufferSegmentId = 0;
            o->PagingBufferSize = SWR_PAGING_SIZE;
            o->PagingBufferPrivateDataSize = 0;
        }
        st = STATUS_SUCCESS;
        break;

    case DXGKQAITYPE_QUERYSEGMENT3:
        if (q->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT3)) { st = STATUS_BUFFER_TOO_SMALL; break; }
        {
            DXGK_QUERYSEGMENTOUT3 *o = (DXGK_QUERYSEGMENTOUT3 *)q->pOutputData;
            if (o->pSegmentDescriptor != NULL) {
                DXGK_SEGMENTDESCRIPTOR3 *d = o->pSegmentDescriptor;
                RtlZeroMemory(d, sizeof(*d));
                SwrFillSegment(&d->BaseAddress, &d->CpuTranslatedAddress, &d->Size, &d->CommitLimit, &d->Flags);
            }
            o->NbSegment = 1;
            o->PagingBufferSegmentId = 0;
            o->PagingBufferSize = SWR_PAGING_SIZE;
            o->PagingBufferPrivateDataSize = 0;
        }
        st = STATUS_SUCCESS;
        break;

    case 47:    /* DXGKQAITYPE_64BITONLYCAPS: asked even of WDDM 1.3 drivers; NOT_SUPPORTED is
                 * logged by dxgkrnl as an invalid status. Answer "no capabilities". */
        if (q->pOutputData && q->OutputDataSize) RtlZeroMemory(q->pOutputData, q->OutputDataSize);
        st = STATUS_SUCCESS;
        break;

    default:
        break;
    }
    if (st == STATUS_NOT_SUPPORTED) SetBit(&gQaiUnsupported, (ULONG)q->Type);
    RegPutDword(L"QaiLastType", (ULONG)q->Type);
    RegPutDword(L"QaiLastStatus", (ULONG)st);
    Flush();
    return st;
}

static DXGKDDI_GETNODEMETADATA SwrGetNodeMetadata;
static NTSTATUS SwrGetNodeMetadata(HANDLE hAdapter, UINT NodeOrdinalAndAdapterIndex, DXGKARG_GETNODEMETADATA *m)
{ SwrTrace(18);
    UNREFERENCED_PARAMETER(hAdapter);
    if ((NodeOrdinalAndAdapterIndex & 0xFFFF) != 0) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(m, sizeof(*m));
    m->EngineType = DXGK_ENGINE_TYPE_3D;
    (VOID)RtlStringCchCopyW(m->FriendlyName, DXGK_MAX_METADATA_NAME_LENGTH, L"GM20B 3D");
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ devices / contexts */

static DXGKDDI_CREATEDEVICE SwrCreateDevice;
static NTSTATUS SwrCreateDevice(HANDLE hAdapter, DXGKARG_CREATEDEVICE *c)
{ SwrTrace(19);
    PSWR_DEVICE d;
    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_CreateDevice);
    d = (PSWR_DEVICE)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), SWR_TAG);
    if (d == NULL) return STATUS_NO_MEMORY;
    d->RuntimeHandle = c->hDevice;
    RegPutDword(L"DevFlags", c->Flags.Value);
    c->hDevice = d;
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYDEVICE SwrDestroyDevice;
static NTSTATUS SwrDestroyDevice(HANDLE hDevice)
{ SwrTrace(20);
    Count(C_DestroyDevice);
    if (hDevice) ExFreePoolWithTag(hDevice, SWR_TAG);
    return STATUS_SUCCESS;
}

static DXGKDDI_CREATECONTEXT SwrCreateContext;
static NTSTATUS SwrCreateContext(HANDLE hDevice, DXGKARG_CREATECONTEXT *c)
{ SwrTrace(21);
    PSWR_CONTEXT x;
    UNREFERENCED_PARAMETER(hDevice);
    Count(C_CreateContext);
    if (c->NodeOrdinal != 0) return STATUS_INVALID_PARAMETER;
    x = (PSWR_CONTEXT)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*x), SWR_TAG);
    if (x == NULL) return STATUS_NO_MEMORY;
    x->RuntimeHandle = c->hContext;
    x->NodeOrdinal = c->NodeOrdinal;
    x->System = (BOOLEAN)c->Flags.SystemContext;
    /* Field by field: DXGK_CONTEXTINFO is embedded and its size depends on the version. */
    /*
     * CtxMode (Parameters) for the W3 probe: 0.1.2 was stopped right after the
     * system CreateContext. bit0 system context without lists, bit1 16-byte DMA
     * private data, bit2 DMA buffers in the aperture segment.
     */
    {
        ULONG cm = RegGetDword(L"CtxMode", 0);
        BOOLEAN sys = (BOOLEAN)c->Flags.SystemContext;
        RegPutDword(L"CtxFlags", c->Flags.Value);
        RegPutDword(L"CtxNode", c->NodeOrdinal);
        RegPutDword(L"CtxModeUsed", cm);
        c->ContextInfo.DmaBufferSize = SWR_DMA_SIZE;
        c->ContextInfo.DmaBufferSegmentSet = (cm & 4) ? 1 : 0;
        c->ContextInfo.DmaBufferPrivateDataSize = (cm & 2) ? 16 : 0;
        c->ContextInfo.AllocationListSize = ((cm & 1) && sys) ? 0 : SWR_LIST_SIZE;
        c->ContextInfo.PatchLocationListSize = ((cm & 1) && sys) ? 0 : SWR_LIST_SIZE;
    }
    c->hContext = x;
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYCONTEXT SwrDestroyContext;
static NTSTATUS SwrDestroyContext(HANDLE hContext)
{ SwrTrace(22);
    Count(C_DestroyContext);
    if (hContext) ExFreePoolWithTag(hContext, SWR_TAG);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ allocations */

static DXGKDDI_CREATEALLOCATION SwrCreateAllocation;
static NTSTATUS SwrCreateAllocation(HANDLE hAdapter, DXGKARG_CREATEALLOCATION *c)
{ SwrTrace(23);
    UINT i;

    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_CreateAlloc);
    for (i = 0; i < c->NumAllocations; i++) {
        DXGK_ALLOCATIONINFO *ai = &c->pAllocationInfo[i];
        PSWR_ALLOCATION al;
        ULONGLONG size = PAGE_SIZE;

        al = (PSWR_ALLOCATION)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*al), SWR_TAG);
        if (al == NULL) {
            while (i-- > 0) { ExFreePoolWithTag(c->pAllocationInfo[i].hAllocation, SWR_TAG); c->pAllocationInfo[i].hAllocation = NULL; }
            return STATUS_NO_MEMORY;
        }
        if (ai->pPrivateDriverData && ai->PrivateDriverDataSize >= sizeof(SWR_ALLOC_DATA) &&
            ((SWR_ALLOC_DATA *)ai->pPrivateDriverData)->Magic == SWR_ALLOC_MAGIC) {
            al->Data = *(SWR_ALLOC_DATA *)ai->pPrivateDriverData;
            if (al->Data.Size) size = al->Data.Size;
        } else {
            RtlZeroMemory(&al->Data, sizeof(al->Data));
            al->Data.Magic = SWR_ALLOC_MAGIC;
        }
        size = (size + PAGE_SIZE - 1) & ~((ULONGLONG)PAGE_SIZE - 1);
        if (size > SWR_APERTURE_SIZE) { ExFreePoolWithTag(al, SWR_TAG); size = 0; }
        if (size == 0) {
            while (i-- > 0) { ExFreePoolWithTag(c->pAllocationInfo[i].hAllocation, SWR_TAG); c->pAllocationInfo[i].hAllocation = NULL; }
            return STATUS_INVALID_PARAMETER;
        }
        al->Data.Size = size;

        ai->Alignment = 0;
        ai->Size = (SIZE_T)size;
        ai->PitchAlignedSize = 0;
        ai->HintedBank.Value = 0;
        ai->PreferredSegment.Value = 0;
        ai->SupportedReadSegmentSet = 1;      /* segment 1 = aperture */
        ai->SupportedWriteSegmentSet = 1;
        ai->EvictionSegmentSet = 0;
        ai->MaximumRenamingListLength = 0;
        ai->Flags.Value = 0;
        ai->Flags.CpuVisible = 1;
        ai->pAllocationUsageHint = NULL;
        ai->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        ai->hAllocation = al;
    }
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYALLOCATION SwrDestroyAllocation;
static NTSTATUS SwrDestroyAllocation(HANDLE hAdapter, const DXGKARG_DESTROYALLOCATION *d)
{ SwrTrace(24);
    UINT i;
    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_DestroyAlloc);
    for (i = 0; i < d->NumAllocations; i++) {
        if (d->pAllocationList[i]) ExFreePoolWithTag(d->pAllocationList[i], SWR_TAG);
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_DESCRIBEALLOCATION SwrDescribeAllocation;
static NTSTATUS SwrDescribeAllocation(HANDLE hAdapter, DXGKARG_DESCRIBEALLOCATION *d)
{ SwrTrace(25);
    PSWR_ALLOCATION al = (PSWR_ALLOCATION)d->hAllocation;
    UNREFERENCED_PARAMETER(hAdapter);
    if (al == NULL) return STATUS_INVALID_PARAMETER;
    d->Width = al->Data.Width;
    d->Height = al->Data.Height;
    d->Format = (D3DDDIFORMAT)al->Data.Format;
    d->MultisampleMethod.NumSamples = 0;
    d->MultisampleMethod.NumQualityLevels = 0;
    d->RefreshRate.Numerator = 0;
    d->RefreshRate.Denominator = 0;
    d->PrivateDriverFormatAttribute = 0;
    return STATUS_SUCCESS;
}

static VOID SwrStdSurface(SWR_ALLOC_DATA *o, UINT Width, UINT Height, D3DDDIFORMAT Format)
{
    RtlZeroMemory(o, sizeof(*o));
    o->Magic = SWR_ALLOC_MAGIC;
    o->Width = Width;
    o->Height = Height;
    o->Pitch = Width * 4;
    o->Format = (ULONG)Format;
    o->Size = (ULONGLONG)o->Pitch * Height;
    if (o->Size == 0) o->Size = PAGE_SIZE;
}

static DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA SwrGetStandardAllocationDriverData;
static NTSTATUS SwrGetStandardAllocationDriverData(HANDLE hAdapter, DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *s)
{ SwrTrace(26);
    SWR_ALLOC_DATA d;

    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_StdAlloc);
    SetBit(&gStdAllocMask, (ULONG)s->StandardAllocationType);
    switch (s->StandardAllocationType) {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
        SwrStdSurface(&d, s->pCreateSharedPrimarySurfaceData->Width, s->pCreateSharedPrimarySurfaceData->Height,
                      s->pCreateSharedPrimarySurfaceData->Format);
        break;
    case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
        SwrStdSurface(&d, s->pCreateShadowSurfaceData->Width, s->pCreateShadowSurfaceData->Height,
                      s->pCreateShadowSurfaceData->Format);
        s->pCreateShadowSurfaceData->Pitch = d.Pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
        SwrStdSurface(&d, s->pCreateStagingSurfaceData->Width, s->pCreateStagingSurfaceData->Height, D3DDDIFMT_A8R8G8B8);
        s->pCreateStagingSurfaceData->Pitch = d.Pitch;
        break;
    case D3DKMDT_STANDARDALLOCATION_GDISURFACE:
        SwrStdSurface(&d, s->pCreateGdiSurfaceData->Width, s->pCreateGdiSurfaceData->Height,
                      s->pCreateGdiSurfaceData->Format);
        s->pCreateGdiSurfaceData->Pitch = d.Pitch;
        break;
    default:
        Flush();
        return STATUS_NOT_SUPPORTED;
    }
    if (s->pAllocationPrivateDriverData) RtlCopyMemory(s->pAllocationPrivateDriverData, &d, sizeof(d));
    s->AllocationPrivateDriverDataSize = sizeof(d);
    s->ResourcePrivateDriverDataSize = 0;
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_OPENALLOCATIONINFO SwrOpenAllocation;
static NTSTATUS SwrOpenAllocation(HANDLE hDevice, const DXGKARG_OPENALLOCATION *o)
{ SwrTrace(27);
    UINT i;
    PSWR_DEVICE d = (PSWR_DEVICE)hDevice;
    UNREFERENCED_PARAMETER(d);
    Count(C_OpenAlloc);
    for (i = 0; i < o->NumAllocations; i++) {
        /* The device-specific handle is the adapter allocation itself. */
        PVOID al = NULL;
        if (gAdapter != NULL) {
            DXGKARGCB_GETHANDLEDATA g;
            RtlZeroMemory(&g, sizeof(g));
            g.hObject = o->pOpenAllocation[i].hAllocation;
            g.Type = DXGK_HANDLE_ALLOCATION;
            al = gAdapter->Dxgk.DxgkCbGetHandleData(&g);
        }
        o->pOpenAllocation[i].hDeviceSpecificAllocation = al;
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_CLOSEALLOCATION SwrCloseAllocation;
static NTSTATUS SwrCloseAllocation(HANDLE hDevice, const DXGKARG_CLOSEALLOCATION *c)
{ SwrTrace(28);
    UNREFERENCED_PARAMETER(hDevice);
    UNREFERENCED_PARAMETER(c);
    Count(C_CloseAlloc);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ scheduling */

static DXGKDDI_BUILDPAGINGBUFFER SwrBuildPagingBuffer;
static NTSTATUS SwrBuildPagingBuffer(HANDLE hAdapter, DXGKARG_BUILDPAGINGBUFFER *p)
{ SwrTrace(29);
    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_Paging);
    SetBit(&gPagingMask, (ULONG)p->Operation);
    /* No GPU yet: nothing to map, transfer or fill. An empty paging buffer is fine. */
    return STATUS_SUCCESS;
}

static DXGKDDI_PATCH SwrPatch;
static NTSTATUS SwrPatch(HANDLE hAdapter, const DXGKARG_PATCH *p)
{ SwrTrace(30);
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(p);
    Count(C_Patch);
    return STATUS_SUCCESS;
}

static DXGKDDI_SUBMITCOMMAND SwrSubmitCommand;
static NTSTATUS SwrSubmitCommand(HANDLE hAdapter, const DXGKARG_SUBMITCOMMAND *s)
{ SwrTrace(31);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Submit);
    InterlockedExchange(&a->SubmittedFence, (LONG)s->SubmissionFenceId);
    KeInsertQueueDpc(&a->CompleteDpc, NULL, NULL);
    return STATUS_SUCCESS;
}

static DXGKDDI_PREEMPTCOMMAND SwrPreemptCommand;
static NTSTATUS SwrPreemptCommand(HANDLE hAdapter, const DXGKARG_PREEMPTCOMMAND *p)
{ SwrTrace(32);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Preempt);
    InterlockedExchange(&a->PreemptFence, (LONG)p->PreemptionFenceId);
    KeInsertQueueDpc(&a->CompleteDpc, NULL, NULL);
    return STATUS_SUCCESS;
}

static DXGKDDI_QUERYCURRENTFENCE SwrQueryCurrentFence;
static NTSTATUS SwrQueryCurrentFence(HANDLE hAdapter, DXGKARG_QUERYCURRENTFENCE *q)
{ SwrTrace(33);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    q->CurrentFence = (UINT)a->CompletedFence;
    return STATUS_SUCCESS;
}

static DXGKDDI_RESETFROMTIMEOUT SwrResetFromTimeout;
static NTSTATUS SwrResetFromTimeout(HANDLE hAdapter)
{ SwrTrace(34);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Reset);
    KeRemoveQueueDpc(&a->CompleteDpc);
    InterlockedExchange(&a->PreemptFence, 0);
    return STATUS_SUCCESS;
}

static DXGKDDI_RESTARTFROMTIMEOUT SwrRestartFromTimeout;
static NTSTATUS SwrRestartFromTimeout(HANDLE hAdapter)
{ SwrTrace(35);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Restart);
    InterlockedExchange(&a->SubmittedFence, 0);
    InterlockedExchange(&a->CompletedFence, 0);
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_COLLECTDBGINFO SwrCollectDbgInfo;
static NTSTATUS SwrCollectDbgInfo(HANDLE hAdapter, const DXGKARG_COLLECTDBGINFO *c)
{ SwrTrace(36);
    UNREFERENCED_PARAMETER(hAdapter);
    UNREFERENCED_PARAMETER(c);
    return STATUS_SUCCESS;
}

static DXGKDDI_RENDER SwrRender;
static NTSTATUS SwrRender(HANDLE hContext, DXGKARG_RENDER *r)
{ SwrTrace(37);
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(r);
    Count(C_Render);
    /* No user-mode driver yet: an empty DMA buffer. */
    return STATUS_SUCCESS;
}

static DXGKDDI_PRESENT SwrPresent;
static NTSTATUS SwrPresent(HANDLE hContext, DXGKARG_PRESENT *p)
{ SwrTrace(38);
    UNREFERENCED_PARAMETER(hContext);
    UNREFERENCED_PARAMETER(p);
    Count(C_Present);
    return STATUS_SUCCESS;
}

static DXGKDDI_ESCAPE SwrEscape;
static NTSTATUS SwrEscape(HANDLE hAdapter, const DXGKARG_ESCAPE *e)
{ SwrTrace(39);
    UNREFERENCED_PARAMETER(hAdapter);
    Count(C_Escape);
    /* Escape 'SWRV' returns the driver version (test tools). */
    if (e->pPrivateDriverData && e->PrivateDriverDataSize >= 2 * sizeof(ULONG) &&
        ((ULONG *)e->pPrivateDriverData)[0] == 0x56525753u) {
        ((ULONG *)e->pPrivateDriverData)[1] = SWR_VERSION;
        Flush();
        return STATUS_SUCCESS;
    }
    Flush();
    return STATUS_INVALID_PARAMETER;
}

/* ------------------------------------------------------------ display stubs (no sources) */

static DXGKDDI_SETPALETTE SwrSetPalette;
static NTSTATUS SwrSetPalette(HANDLE hAdapter, const DXGKARG_SETPALETTE *p)
{ SwrTrace(40); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_SETPOINTERPOSITION SwrSetPointerPosition;
static NTSTATUS SwrSetPointerPosition(HANDLE hAdapter, const DXGKARG_SETPOINTERPOSITION *p)
{ SwrTrace(41); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_SETPOINTERSHAPE SwrSetPointerShape;
static NTSTATUS SwrSetPointerShape(HANDLE hAdapter, const DXGKARG_SETPOINTERSHAPE *p)
{ SwrTrace(42); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_ISSUPPORTEDVIDPN SwrIsSupportedVidPn;
static NTSTATUS SwrIsSupportedVidPn(HANDLE hAdapter, DXGKARG_ISSUPPORTEDVIDPN *p)
{ SwrTrace(43); UNREFERENCED_PARAMETER(hAdapter); p->IsVidPnSupported = TRUE; return STATUS_SUCCESS; }

static DXGKDDI_RECOMMENDFUNCTIONALVIDPN SwrRecommendFunctionalVidPn;
static NTSTATUS SwrRecommendFunctionalVidPn(HANDLE hAdapter, const DXGKARG_RECOMMENDFUNCTIONALVIDPN *p)
{ SwrTrace(44); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_GRAPHICS_NO_RECOMMENDED_FUNCTIONAL_VIDPN; }

static DXGKDDI_ENUMVIDPNCOFUNCMODALITY SwrEnumVidPnCofuncModality;
static NTSTATUS SwrEnumVidPnCofuncModality(HANDLE hAdapter, const DXGKARG_ENUMVIDPNCOFUNCMODALITY *p)
{ SwrTrace(45); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_SUCCESS; }

static DXGKDDI_SETVIDPNSOURCEADDRESS SwrSetVidPnSourceAddress;
static NTSTATUS SwrSetVidPnSourceAddress(HANDLE hAdapter, const DXGKARG_SETVIDPNSOURCEADDRESS *p)
{ SwrTrace(46); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_SETVIDPNSOURCEVISIBILITY SwrSetVidPnSourceVisibility;
static NTSTATUS SwrSetVidPnSourceVisibility(HANDLE hAdapter, const DXGKARG_SETVIDPNSOURCEVISIBILITY *p)
{ SwrTrace(47); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_SUCCESS; }

static DXGKDDI_COMMITVIDPN SwrCommitVidPn;
static NTSTATUS SwrCommitVidPn(HANDLE hAdapter, const DXGKARG_COMMITVIDPN *p)
{ SwrTrace(48); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_SUCCESS; }

static DXGKDDI_UPDATEACTIVEVIDPNPRESENTPATH SwrUpdateActiveVidPnPresentPath;
static NTSTATUS SwrUpdateActiveVidPnPresentPath(HANDLE hAdapter, const DXGKARG_UPDATEACTIVEVIDPNPRESENTPATH *p)
{ SwrTrace(49); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_SUCCESS; }

static DXGKDDI_RECOMMENDMONITORMODES SwrRecommendMonitorModes;
static NTSTATUS SwrRecommendMonitorModes(HANDLE hAdapter, const DXGKARG_RECOMMENDMONITORMODES *p)
{ SwrTrace(50); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_SUCCESS; }

static DXGKDDI_RECOMMENDVIDPNTOPOLOGY SwrRecommendVidPnTopology;
static NTSTATUS SwrRecommendVidPnTopology(HANDLE hAdapter, const DXGKARG_RECOMMENDVIDPNTOPOLOGY *p)
{ SwrTrace(51); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_GRAPHICS_NO_RECOMMENDED_VIDPN_TOPOLOGY; }

static DXGKDDI_GETSCANLINE SwrGetScanLine;
static NTSTATUS SwrGetScanLine(HANDLE hAdapter, DXGKARG_GETSCANLINE *p)
{ SwrTrace(52); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_CONTROLINTERRUPT SwrControlInterrupt;
static NTSTATUS SwrControlInterrupt(HANDLE hAdapter, const DXGK_INTERRUPT_TYPE t, BOOLEAN Enable)
{ SwrTrace(53); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(Enable); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_QUERYVIDPNHWCAPABILITY SwrQueryVidPnHWCapability;
static NTSTATUS SwrQueryVidPnHWCapability(HANDLE hAdapter, DXGKARG_QUERYVIDPNHWCAPABILITY *p)
{ SwrTrace(54); UNREFERENCED_PARAMETER(hAdapter); UNREFERENCED_PARAMETER(p); return STATUS_NOT_SUPPORTED; }

static DXGKDDI_STOP_DEVICE_AND_RELEASE_POST_DISPLAY_OWNERSHIP SwrStopAndRelease;
static NTSTATUS SwrStopAndRelease(PVOID MiniportDeviceContext, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId, PDXGK_DISPLAY_INFORMATION DisplayInfo)
{ SwrTrace(55);
    UNREFERENCED_PARAMETER(TargetId);
    UNREFERENCED_PARAMETER(DisplayInfo);
    (VOID)SwrStopDevice(MiniportDeviceContext);
    return STATUS_NOT_SUPPORTED;
}

/* ------------------------------------------------------------ entry */

DRIVER_INITIALIZE DriverEntry;
NTSTATUS DriverEntry(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath)
{
    DRIVER_INITIALIZATION_DATA init;
    static const WCHAR suffix[] = L"\\Parameters";
    NTSTATUS st;

    if (RegistryPath && RegistryPath->Length + sizeof(suffix) <= sizeof(gParamPathBuf)) {
        RtlCopyMemory(gParamPathBuf, RegistryPath->Buffer, RegistryPath->Length);
        RtlCopyMemory((PUCHAR)gParamPathBuf + RegistryPath->Length, suffix, sizeof(suffix));
        RtlInitUnicodeString(&gParamPath, gParamPathBuf);
        (VOID)RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, gParamPathBuf);
    }

    RtlZeroMemory(&init, sizeof(init));
    init.Version = DXGKDDI_INTERFACE_VERSION;
    init.DxgkDdiAddDevice = SwrAddDevice;
    init.DxgkDdiStartDevice = SwrStartDevice;
    init.DxgkDdiStopDevice = SwrStopDevice;
    init.DxgkDdiRemoveDevice = SwrRemoveDevice;
    init.DxgkDdiDispatchIoRequest = SwrDispatchIoRequest;
    init.DxgkDdiInterruptRoutine = SwrInterruptRoutine;
    init.DxgkDdiDpcRoutine = SwrDpcRoutine;
    init.DxgkDdiQueryChildRelations = SwrQueryChildRelations;
    init.DxgkDdiQueryChildStatus = SwrQueryChildStatus;
    init.DxgkDdiQueryDeviceDescriptor = SwrQueryDeviceDescriptor;
    init.DxgkDdiSetPowerState = SwrSetPowerState;
    init.DxgkDdiNotifyAcpiEvent = SwrNotifyAcpiEvent;
    init.DxgkDdiResetDevice = SwrResetDevice;
    init.DxgkDdiUnload = SwrUnload;
    init.DxgkDdiQueryInterface = SwrQueryInterface;
    init.DxgkDdiControlEtwLogging = SwrControlEtwLogging;
    init.DxgkDdiQueryAdapterInfo = SwrQueryAdapterInfo;
    init.DxgkDdiCreateDevice = SwrCreateDevice;
    init.DxgkDdiCreateAllocation = SwrCreateAllocation;
    init.DxgkDdiDestroyAllocation = SwrDestroyAllocation;
    init.DxgkDdiDescribeAllocation = SwrDescribeAllocation;
    init.DxgkDdiGetStandardAllocationDriverData = SwrGetStandardAllocationDriverData;
    init.DxgkDdiPatch = SwrPatch;
    init.DxgkDdiSubmitCommand = SwrSubmitCommand;
    init.DxgkDdiPreemptCommand = SwrPreemptCommand;
    init.DxgkDdiBuildPagingBuffer = SwrBuildPagingBuffer;
    init.DxgkDdiSetPalette = SwrSetPalette;
    init.DxgkDdiSetPointerPosition = SwrSetPointerPosition;
    init.DxgkDdiSetPointerShape = SwrSetPointerShape;
    init.DxgkDdiResetFromTimeout = SwrResetFromTimeout;
    init.DxgkDdiRestartFromTimeout = SwrRestartFromTimeout;
    init.DxgkDdiEscape = SwrEscape;
    init.DxgkDdiCollectDbgInfo = SwrCollectDbgInfo;
    init.DxgkDdiQueryCurrentFence = SwrQueryCurrentFence;
    init.DxgkDdiIsSupportedVidPn = SwrIsSupportedVidPn;
    init.DxgkDdiRecommendFunctionalVidPn = SwrRecommendFunctionalVidPn;
    init.DxgkDdiEnumVidPnCofuncModality = SwrEnumVidPnCofuncModality;
    init.DxgkDdiSetVidPnSourceAddress = SwrSetVidPnSourceAddress;
    init.DxgkDdiSetVidPnSourceVisibility = SwrSetVidPnSourceVisibility;
    init.DxgkDdiCommitVidPn = SwrCommitVidPn;
    init.DxgkDdiUpdateActiveVidPnPresentPath = SwrUpdateActiveVidPnPresentPath;
    init.DxgkDdiRecommendMonitorModes = SwrRecommendMonitorModes;
    init.DxgkDdiRecommendVidPnTopology = SwrRecommendVidPnTopology;
    init.DxgkDdiGetScanLine = SwrGetScanLine;
    init.DxgkDdiControlInterrupt = SwrControlInterrupt;
    init.DxgkDdiDestroyDevice = SwrDestroyDevice;
    init.DxgkDdiOpenAllocation = SwrOpenAllocation;
    init.DxgkDdiCloseAllocation = SwrCloseAllocation;
    init.DxgkDdiRender = SwrRender;
    init.DxgkDdiPresent = SwrPresent;
    init.DxgkDdiCreateContext = SwrCreateContext;
    init.DxgkDdiDestroyContext = SwrDestroyContext;
    init.DxgkDdiQueryVidPnHWCapability = SwrQueryVidPnHWCapability;
    init.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = SwrStopAndRelease;
    init.DxgkDdiGetNodeMetadata = SwrGetNodeMetadata;

    st = DxgkInitialize(DriverObject, RegistryPath, &init);
    RegPutDword(L"InitStatus", (ULONG)st);
    RegPutDword(L"Version", SWR_VERSION);
    return st;
}
