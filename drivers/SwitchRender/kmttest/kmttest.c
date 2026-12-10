#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * llvm-mingw does not ship d3dkmthk.h. These are the 64-bit ABI subsets of
 * SDK 10.0.26100.0 d3dkmthk.h and d3dukmdt.h. Unused flag words and union
 * arms are represented by their ABI storage and left zero.
 */
typedef UINT D3DKMT_HANDLE;

typedef struct {
    D3DKMT_HANDLE hAdapter;
    LUID AdapterLuid;
    ULONG NumOfSources;
    BOOL bPrecisePresentRegionsPreferred;
} D3DKMT_ADAPTERINFO;

typedef struct {
    ULONG NumAdapters;
    D3DKMT_ADAPTERINFO *pAdapters;
} D3DKMT_ENUMADAPTERS2;

typedef struct {
    D3DKMT_HANDLE hAdapter, hDevice;
    int Type;
    UINT Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    D3DKMT_HANDLE hContext;
} D3DKMT_ESCAPE;

typedef struct {
    D3DKMT_HANDLE hAdapter;
    int Type;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
} D3DKMT_QUERYADAPTERINFO;

typedef struct {
    union {
        D3DKMT_HANDLE hAdapter;
        void *pAdapter;
    };
    UINT Flags;
    D3DKMT_HANDLE hDevice;
    void *pCommandBuffer;
    UINT CommandBufferSize;
    void *pAllocationList;
    UINT AllocationListSize;
    void *pPatchLocationList;
    UINT PatchLocationListSize;
} D3DKMT_CREATEDEVICE;

typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT NodeOrdinal, EngineAffinity, Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    int ClientHint;
    D3DKMT_HANDLE hContext;
    void *pCommandBuffer;
    UINT CommandBufferSize;
    void *pAllocationList;
    UINT AllocationListSize;
    void *pPatchLocationList;
    UINT PatchLocationListSize;
    UINT64 CommandBuffer;
} D3DKMT_CREATECONTEXT;

typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT NodeOrdinal, EngineAffinity, Flags;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
    int ClientHint;
    D3DKMT_HANDLE hContext;
} D3DKMT_CREATECONTEXTVIRTUAL;

typedef struct {
    D3DKMT_HANDLE hDevice;
    int Priority;
    D3DKMT_HANDLE hPagingQueue, hSyncObject;
    void *FenceValueCPUVirtualAddress;
    UINT PhysicalAdapterIndex;
} D3DKMT_CREATEPAGINGQUEUE;

typedef struct {
    D3DKMT_HANDLE hAllocation;
    const void *pSystemMem;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize, VidPnSourceId, Flags;
} D3DDDI_ALLOCATIONINFO;

typedef struct {
    D3DKMT_HANDLE hAllocation;
    const void *pSystemMem;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize, VidPnSourceId, Flags;
    UINT64 GpuVirtualAddress;
    ULONG_PTR Reserved[6]; /* Includes the optional priority union. */
} D3DDDI_ALLOCATIONINFO2;

typedef struct {
    D3DKMT_HANDLE hDevice, hResource, hGlobalShare;
    const void *pPrivateRuntimeData;
    UINT PrivateRuntimeDataSize;
    const void *pPrivateDriverData;
    UINT PrivateDriverDataSize, NumAllocations;
    union {
        D3DDDI_ALLOCATIONINFO *pAllocationInfo;
        D3DDDI_ALLOCATIONINFO2 *pAllocationInfo2;
    };
    UINT Flags;
    HANDLE hPrivateRuntimeResourceHandle;
} D3DKMT_CREATEALLOCATION;

typedef struct {
    D3DKMT_HANDLE hPagingQueue;
    UINT NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    const UINT *PriorityList;
    UINT Flags;
    UINT64 PagingFenceValue, NumBytesToTrim;
} D3DDDI_MAKERESIDENT;

typedef struct {
    D3DKMT_HANDLE hPagingQueue;
    UINT64 BaseAddress, MinimumAddress, MaximumAddress;
    D3DKMT_HANDLE hAllocation;
    UINT64 OffsetInPages, SizeInPages, Protection, DriverProtection;
    UINT Reserved0;
    UINT64 Reserved1, VirtualAddress, PagingFenceValue;
} D3DDDI_MAPGPUVIRTUALADDRESS;

typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT ObjectCount;
    const D3DKMT_HANDLE *ObjectHandleArray;
    const UINT64 *FenceValueArray;
    HANDLE hAsyncEvent;
    UINT Flags;
} D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU;

typedef struct {
    int Type;
    UINT Flags;
    union {
        struct {
            UINT64 InitialFenceValue;
            void *FenceValueCPUVirtualAddress;
            UINT64 FenceValueGPUVirtualAddress;
            UINT EngineAffinity, Padding;
        } MonitoredFence;
        UINT64 Reserved[8];
    };
    D3DKMT_HANDLE SharedHandle;
} D3DDDI_SYNCHRONIZATIONOBJECTINFO2;

typedef struct {
    D3DKMT_HANDLE hDevice;
    D3DDDI_SYNCHRONIZATIONOBJECTINFO2 Info;
    D3DKMT_HANDLE hSyncObject;
} D3DKMT_CREATESYNCHRONIZATIONOBJECT2;

typedef struct {
    UINT64 Commands;
    UINT CommandLength, Flags;
    UINT64 PresentHistoryToken;
    UINT BroadcastContextCount;
    D3DKMT_HANDLE BroadcastContext[64];
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize, NumPrimaries;
    D3DKMT_HANDLE WrittenPrimaries[16];
    UINT NumHistoryBuffers;
    D3DKMT_HANDLE *HistoryBufferArray;
} D3DKMT_SUBMITCOMMAND;

typedef struct {
    UINT ObjectCount;
    const D3DKMT_HANDLE *ObjectHandleArray;
    UINT Flags;
    ULONG BroadcastContextCount;
    const D3DKMT_HANDLE *BroadcastContextArray;
    union {
        const UINT64 *MonitoredFenceValueArray;
        UINT64 Reserved[8];
    };
} D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2;

typedef struct {
    D3DKMT_HANDLE hAdapter;
    UINT64 BaseAddress, Size;
} D3DKMT_FREEGPUVIRTUALADDRESS;

typedef struct {
    D3DKMT_HANDLE hDevice;
    UINT NumAllocations;
    const D3DKMT_HANDLE *AllocationList;
    UINT Flags;
    UINT64 NumBytesToTrim;
} D3DKMT_EVICT;

typedef struct {
    D3DKMT_HANDLE hDevice, hResource;
    const D3DKMT_HANDLE *phAllocationList;
    UINT AllocationCount;
} D3DKMT_DESTROYALLOCATION;

typedef struct {
    D3DKMT_HANDLE hDevice, hResource;
    const D3DKMT_HANDLE *phAllocationList;
    UINT AllocationCount, Flags;
} D3DKMT_DESTROYALLOCATION2;

typedef struct { D3DKMT_HANDLE hAdapter; } D3DKMT_CLOSEADAPTER;
typedef struct { D3DKMT_HANDLE hDevice; } D3DKMT_DESTROYDEVICE;
typedef struct { D3DKMT_HANDLE hContext; } D3DKMT_DESTROYCONTEXT;
typedef struct { D3DKMT_HANDLE hPagingQueue; } D3DDDI_DESTROYPAGINGQUEUE;
typedef struct { D3DKMT_HANDLE hSyncObject; } D3DKMT_DESTROYSYNCHRONIZATIONOBJECT;

/* WDDM 1.x submission (d3dkmthk.h D3DKMT_RENDER, 64-bit layout). */
typedef struct {
    D3DKMT_HANDLE hContext;
    UINT CommandOffset, CommandLength, AllocationCount, PatchLocationCount;
    void *pNewCommandBuffer;
    UINT NewCommandBufferSize;
    void *pNewAllocationList;
    UINT NewAllocationListSize;
    void *pNewPatchLocationList;
    UINT NewPatchLocationListSize;
    UINT Flags;
    UINT64 PresentHistoryToken;
    ULONG BroadcastContextCount;
    D3DKMT_HANDLE BroadcastContext[64];
    ULONG QueuedBufferCount;
    UINT64 NewCommandBuffer;
    void *pPrivateDriverData;
    UINT PrivateDriverDataSize;
} D3DKMT_RENDER;

NTSTATUS APIENTRY D3DKMTRender(D3DKMT_RENDER *);
NTSTATUS APIENTRY D3DKMTEnumAdapters2(const D3DKMT_ENUMADAPTERS2 *);
NTSTATUS APIENTRY D3DKMTEscape(const D3DKMT_ESCAPE *);
NTSTATUS APIENTRY D3DKMTQueryAdapterInfo(const D3DKMT_QUERYADAPTERINFO *);
NTSTATUS APIENTRY D3DKMTCreateDevice(D3DKMT_CREATEDEVICE *);
NTSTATUS APIENTRY D3DKMTCreatePagingQueue(D3DKMT_CREATEPAGINGQUEUE *);
NTSTATUS APIENTRY D3DKMTCreateContext(D3DKMT_CREATECONTEXT *);
NTSTATUS APIENTRY D3DKMTCreateContextVirtual(D3DKMT_CREATECONTEXTVIRTUAL *);
NTSTATUS APIENTRY D3DKMTCreateAllocation(D3DKMT_CREATEALLOCATION *);
NTSTATUS APIENTRY D3DKMTCreateAllocation2(D3DKMT_CREATEALLOCATION *);
NTSTATUS APIENTRY D3DKMTMakeResident(D3DDDI_MAKERESIDENT *);
NTSTATUS APIENTRY D3DKMTMapGpuVirtualAddress(D3DDDI_MAPGPUVIRTUALADDRESS *);
NTSTATUS APIENTRY D3DKMTWaitForSynchronizationObjectFromCpu(
    const D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU *);
NTSTATUS APIENTRY D3DKMTCreateSynchronizationObject2(D3DKMT_CREATESYNCHRONIZATIONOBJECT2 *);
NTSTATUS APIENTRY D3DKMTSubmitCommand(const D3DKMT_SUBMITCOMMAND *);
NTSTATUS APIENTRY D3DKMTSignalSynchronizationObjectFromGpu2(
    const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 *);
NTSTATUS APIENTRY D3DKMTFreeGpuVirtualAddress(const D3DKMT_FREEGPUVIRTUALADDRESS *);
NTSTATUS APIENTRY D3DKMTEvict(D3DKMT_EVICT *);
NTSTATUS APIENTRY D3DKMTDestroyAllocation(const D3DKMT_DESTROYALLOCATION *);
NTSTATUS APIENTRY D3DKMTDestroyAllocation2(const D3DKMT_DESTROYALLOCATION2 *);
NTSTATUS APIENTRY D3DKMTDestroySynchronizationObject(const D3DKMT_DESTROYSYNCHRONIZATIONOBJECT *);
NTSTATUS APIENTRY D3DKMTDestroyContext(const D3DKMT_DESTROYCONTEXT *);
NTSTATUS APIENTRY D3DKMTDestroyPagingQueue(D3DDDI_DESTROYPAGINGQUEUE *);
NTSTATUS APIENTRY D3DKMTDestroyDevice(const D3DKMT_DESTROYDEVICE *);
NTSTATUS APIENTRY D3DKMTCloseAdapter(const D3DKMT_CLOSEADAPTER *);

typedef struct {
    ULONG Magic, Width, Height, Pitch, Format, Reserved;
    ULONGLONG Size;
} SWR_ALLOC_DATA;

_Static_assert(sizeof(void *) == 8, "64-bit KMT ABI required");
_Static_assert(sizeof(SWR_ALLOC_DATA) == 32, "SwitchRender allocation ABI");
_Static_assert(offsetof(D3DDDI_ALLOCATIONINFO2, GpuVirtualAddress) == 40,
               "AllocationInfo2 GPU VA offset");
_Static_assert(sizeof(D3DKMT_CREATEALLOCATION) == 72, "CreateAllocation ABI");
_Static_assert(sizeof(D3DDDI_MAPGPUVIRTUALADDRESS) == 104, "MapGpuVirtualAddress ABI");
_Static_assert(sizeof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2) == 96, "CreateSyncObject2 ABI");
_Static_assert(sizeof(D3DKMT_SUBMITCOMMAND) == 384, "SubmitCommand ABI");
_Static_assert(sizeof(D3DKMT_RENDER) == 368, "Render ABI");
_Static_assert(offsetof(D3DKMT_RENDER, pNewCommandBuffer) == 24, "Render ABI");
_Static_assert(offsetof(D3DKMT_RENDER, PresentHistoryToken) == 72, "Render ABI");
_Static_assert(offsetof(D3DKMT_RENDER, NewCommandBuffer) == 344, "Render ABI");

/* switchrender 0.5.0 (W5a) command records and status escape. */
#define SWR_CMD_MAGIC  0x31435753u /* 'SWC1' */
#define SWR_OP_STORE   1u
#define SWR_OP_HANG    2u
#define SWR_ESC_STATUS 0x53525753u /* 'SWRS' */
typedef struct { ULONG Magic, Op, Value, Reserved; } SWR_CMD;
typedef struct {
    ULONG Magic, Version, Submitted, Completed, Value, Renders, Submits, Resets, Restarts;
    ULONG Hung, HangSubmits, GpuState, GpuStatus, GpuExecs, GpuErrors, GpuMirror;
    ULONG SelfResets, LastHangMs;          /* switchrender 0.7.0 (T2) */
} SWR_ESC_STATUS_DATA;

#define KMT_PENDING             ((NTSTATUS)0x00000103)
#define KMT_TIMEOUT             ((NTSTATUS)0x00000102)
#define KMT_UNSUCCESSFUL        ((NTSTATUS)0xC0000001)
#define KMT_INVALID_PARAMETER   ((NTSTATUS)0xC000000D)
#define KMT_NO_MEMORY           ((NTSTATUS)0xC0000017)
#define KMT_INVALID_DATA        ((NTSTATUS)0xC000003E) /* STATUS_DATA_ERROR */
#define KMT_NOT_FOUND           ((NTSTATUS)0xC0000225)

enum {
    ALLOCATION_BYTES = 65536,
    GPU_PAGE_BYTES = 4096,
    FENCE_TIMEOUT_MS = 5000,
    D3DKMT_ESCAPE_DRIVERPRIVATE = 0,
    KMTQAITYPE_DRIVERVERSION = 13,
    KMTQAITYPE_ADAPTERTYPE = 15,
    KMT_DRIVERVERSION_WDDM_2_0 = 2000,
    D3DKMT_CLIENTHINT_DX11 = 11,
    D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL = 0,
    D3DDDI_MONITORED_FENCE = 5,
    GPU_VA_WRITE = 1, /* Read access is implicit with NoAccess clear. */
    SUBMIT_NULL_RENDERING = 1
};

static unsigned passed, attempted;
static BOOL verbose;

static BOOL step(const char *name, NTSTATUS status)
{
    ++attempted;
    if (status == 0) {
        ++passed;
        printf("STEP %s: PASS\n", name);
        return TRUE;
    }
    printf("STEP %s: FAIL 0x%08lX\n", name, (ULONG)status);
    return FALSE;
}

/* After a TDR the device may be gone: report cleanup without counting it. */
static BOOL after_tdr;
static BOOL cleanup_step(const char *name, NTSTATUS status)
{
    if (!after_tdr)
        return step(name, status);
    printf("INFO %s after TDR: 0x%08lX\n", name, (ULONG)status);
    return status == 0;
}

static void skip(const char *name, const char *reason)
{
    printf("STEP %s: SKIP (%s)\n", name, reason);
}

static int result(void)
{
    printf("KMTTEST RESULT %u/%u passed\n", passed, attempted);
    return passed == attempted ? 0 : 1;
}

static void print_handle(const char *name, D3DKMT_HANDLE handle)
{
    if (verbose)
        printf("INFO %s=0x%08X\n", name, handle);
}

static void print_sizes(void)
{
    printf("INFO sizes in bytes: adapter=%zu device=%zu context=%zu virtual_context=%zu"
           " paging_queue=%zu alloc=%zu alloc_info=%zu alloc_info2=%zu swr_data=%zu\n",
           sizeof(D3DKMT_ADAPTERINFO), sizeof(D3DKMT_CREATEDEVICE),
           sizeof(D3DKMT_CREATECONTEXT), sizeof(D3DKMT_CREATECONTEXTVIRTUAL),
           sizeof(D3DKMT_CREATEPAGINGQUEUE), sizeof(D3DKMT_CREATEALLOCATION),
           sizeof(D3DDDI_ALLOCATIONINFO), sizeof(D3DDDI_ALLOCATIONINFO2),
           sizeof(SWR_ALLOC_DATA));
    printf("INFO sizes in bytes: resident=%zu map=%zu sync=%zu submit=%zu signal=%zu wait=%zu\n",
           sizeof(D3DDDI_MAKERESIDENT), sizeof(D3DDDI_MAPGPUVIRTUALADDRESS),
           sizeof(D3DKMT_CREATESYNCHRONIZATIONOBJECT2), sizeof(D3DKMT_SUBMITCOMMAND),
           sizeof(D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2),
           sizeof(D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU));
}

/* Accept up to eight hex digits in each half, with optional 0x prefixes. */
static BOOL parse_luid_half(const char *text, char separator, const char **next, ULONG *value)
{
    if (text[0] == '0' && (text[1] == 'x' || text[1] == 'X'))
        text += 2;

    size_t digits = strspn(text, "0123456789abcdefABCDEF");
    if (digits == 0 || digits > 8 || text[digits] != separator)
        return FALSE;
    *value = strtoul(text, NULL, 16);
    if (next)
        *next = text + digits + 1;
    return TRUE;
}

static BOOL parse_luid(const char *text, LUID *luid)
{
    const char *low;
    ULONG high;
    if (!parse_luid_half(text, ':', &low, &high) ||
        !parse_luid_half(low, '\0', NULL, &luid->LowPart))
        return FALSE;
    luid->HighPart = (LONG)high;
    return TRUE;
}

static NTSTATUS probe_version(D3DKMT_HANDLE adapter, ULONG *version)
{
    ULONG data[2] = { 0x56525753u, 0 };
    D3DKMT_ESCAPE args = {
        .hAdapter = adapter, .Type = D3DKMT_ESCAPE_DRIVERPRIVATE,
        .pPrivateDriverData = data, .PrivateDriverDataSize = sizeof(data)
    };
    NTSTATUS status = D3DKMTEscape(&args);
    if (status == 0)
        *version = data[1];
    return status;
}

static NTSTATUS swr_status(D3DKMT_HANDLE adapter, SWR_ESC_STATUS_DATA *d)
{
    memset(d, 0, sizeof(*d));
    d->Magic = SWR_ESC_STATUS;
    D3DKMT_ESCAPE args = {
        .hAdapter = adapter, .Type = D3DKMT_ESCAPE_DRIVERPRIVATE,
        .pPrivateDriverData = d, .PrivateDriverDataSize = sizeof(*d)
    };
    return D3DKMTEscape(&args);
}

static void print_status(const char *when, const SWR_ESC_STATUS_DATA *d)
{
    printf("INFO %s: submitted=%lu completed=%lu value=0x%08lX renders=%lu submits=%lu"
           " resets=%lu restarts=%lu hung=%lu hang_submits=%lu\n", when,
           d->Submitted, d->Completed, d->Value, d->Renders, d->Submits,
           d->Resets, d->Restarts, d->Hung, d->HangSubmits);
    printf("INFO %s: gpu_state=%lu gpu_status=0x%08lX gpu_execs=%lu gpu_errors=%lu gpu_mirror=%lu\n",
           when, d->GpuState, d->GpuStatus, d->GpuExecs, d->GpuErrors, d->GpuMirror);
    if (d->Version >= 0x700u)
        printf("INFO %s: self_resets=%lu last_hang_ms=%lu\n", when, d->SelfResets, d->LastHangMs);
}

/* One D3DKMTRender with a single SWR_CMD; *cmd follows pNewCommandBuffer. */
static NTSTATUS render_one(D3DKMT_HANDLE context, void **cmd, UINT *cmd_size, ULONG op, ULONG value)
{
    if (!*cmd || *cmd_size < sizeof(SWR_CMD))
        return KMT_INVALID_DATA;
    SWR_CMD c = { SWR_CMD_MAGIC, op, value, 0 };
    memcpy(*cmd, &c, sizeof(c));
    D3DKMT_RENDER r = { .hContext = context, .CommandOffset = 0, .CommandLength = sizeof(c) };
    NTSTATUS status = D3DKMTRender(&r);
    if (status == 0 && r.pNewCommandBuffer) {
        *cmd = r.pNewCommandBuffer;
        *cmd_size = r.NewCommandBufferSize;
    }
    return status;
}

/* Wait until every submitted fence completed and the last stored value arrived. */
static NTSTATUS wait_value(D3DKMT_HANDLE adapter, ULONG value, ULONG timeout_ms, SWR_ESC_STATUS_DATA *d)
{
    for (ULONG t = 0;; t += 10) {
        NTSTATUS status = swr_status(adapter, d);
        if (status != 0)
            return status;
        if (d->Submitted != 0 && d->Completed == d->Submitted && d->Value == value)
            return 0;
        if (t >= timeout_ms)
            return KMT_TIMEOUT;
        Sleep(10);
    }
}

/* W5a: three STORE submissions through DxgkDdiRender/SubmitCommand. */
static void render_test(D3DKMT_HANDLE adapter, D3DKMT_HANDLE context, void **cmd, UINT *cmd_size)
{
    SWR_ESC_STATUS_DATA d;
    if (swr_status(adapter, &d) == 0)
        print_status("before render", &d);
    else {
        skip("render", "status escape unavailable (switchrender older than 0.5.0)");
        return;
    }
    /* 0.6.2+: creating the device wakes the GPU; wait for it before the first
     * job so the job cannot sit behind the wake long enough for a TDR. */
    if (d.Version >= 0x602u) {
        ULONG t = 0;
        while (d.GpuState != 1 && d.GpuState != 2 && t < 15000) {
            Sleep(50);
            t += 50;
            if (swr_status(adapter, &d) != 0)
                break;
        }
        printf("INFO gpu state %lu after %lu ms (status 0x%08lX)\n", d.GpuState, t, d.GpuStatus);
        step("gpu_ready", d.GpuState == 1 ? 0 : (d.GpuStatus ? (NTSTATUS)d.GpuStatus : KMT_TIMEOUT));
        if (d.GpuState == 0) {
            skip("render", "the GPU is still waking up (a job now could hit the TDR)");
            return;
        }
    }
    SWR_ESC_STATUS_DATA before = d;
    ULONG base = 0x5A000000u | (GetTickCount() & 0xFFF0u);
    BOOL ok = TRUE;
    for (ULONG i = 1; i <= 3 && ok; ++i) {
        char name[32];
        snprintf(name, sizeof(name), "render_store_%lu", i);
        ok = step(name, render_one(context, cmd, cmd_size, SWR_OP_STORE, base + i));
    }
    if (!ok)
        return;
    NTSTATUS status = wait_value(adapter, base + 3, 15000, &d); /* the first job may wake the GPU */
    print_status("after render", &d);
    step("render_fence_complete", status);
    /* 0.6.0+: the jobs ran on the GM20B and the GPU wrote the fence id and the value. */
    if (d.Version >= 0x600u) {
        NTSTATUS gpu = 0;
        if (d.GpuExecs < before.GpuExecs + 3 || d.GpuErrors != before.GpuErrors)
            gpu = d.GpuStatus ? (NTSTATUS)d.GpuStatus : KMT_UNSUCCESSFUL;
        else if (d.GpuMirror != d.Completed)
            gpu = KMT_INVALID_DATA;
        step("render_on_gpu", gpu);
    } else {
        skip("render_on_gpu", "switchrender older than 0.6.0");
    }
}

/* W5a TDR: a HANG submission never completes.
 * 0.7.0 (T2): the driver cleans it up itself before Windows' TDR fires, so the
 * context stays usable. Returns TRUE when Windows reset the adapter instead. */
static BOOL tdr_test(D3DKMT_HANDLE adapter, D3DKMT_HANDLE context, void **cmd, UINT *cmd_size)
{
    SWR_ESC_STATUS_DATA d0, d;
    BOOL windows_reset = FALSE, self_reset = FALSE;
    NTSTATUS status = swr_status(adapter, &d0);
    if (status != 0) {
        step("tdr_status", status);
        return FALSE;
    }
    print_status("before hang", &d0);
    printf("INFO self resets before: %lu\n", d0.SelfResets);
    status = render_one(context, cmd, cmd_size, SWR_OP_HANG, 0);
    if (!step("render_hang", status))
        return FALSE;
    status = KMT_TIMEOUT;
    for (ULONG t = 0; t < 20000; t += 100) {
        if (swr_status(adapter, &d) == 0) {
            if (d.Version >= 0x700u && d.SelfResets > d0.SelfResets && !d.Hung &&
                d.Completed == d.Submitted) {
                self_reset = TRUE;
                status = 0;
                printf("INFO self reset seen after about %lu ms (driver waited %lu ms)\n", t, d.LastHangMs);
                break;
            }
            if (d.Resets > d0.Resets && d.Restarts > d0.Restarts && !d.Hung) {
                windows_reset = TRUE;
                status = 0;
                printf("INFO TDR reset seen after about %lu ms\n", t);
                break;
            }
        }
        Sleep(100);
    }
    if (swr_status(adapter, &d) == 0)
        print_status("after hang", &d);
    if (d0.Version >= 0x700u) {
        step("self_reset", self_reset ? 0 : (windows_reset ? KMT_UNSUCCESSFUL : status));
        if (windows_reset)
            puts("INFO Windows reset the adapter before the driver did");
    } else {
        step("tdr_reset", status);
    }
    if (windows_reset || !self_reset) {
        /* The context that hung is expected to be lost now. */
        NTSTATUS after = render_one(context, cmd, cmd_size, SWR_OP_STORE, 1);
        printf("INFO render on the hung context after TDR: 0x%08lX\n", (ULONG)after);
        return TRUE;
    }
    /* T2: the same context keeps working and the GPU runs the next job. */
    ULONG value = 0x7A000000u | (GetTickCount() & 0xFFF0u);
    if (!step("render_after_hang", render_one(context, cmd, cmd_size, SWR_OP_STORE, value)))
        return FALSE;
    status = wait_value(adapter, value, 15000, &d);  /* the GPU link is reopened */
    print_status("after next job", &d);
    step("after_hang_fence_complete", status);
    if (status == 0 && d.Version >= 0x600u)
        step("after_hang_on_gpu", d.GpuMirror == d.Completed ? 0 :
             (d.GpuStatus ? (NTSTATUS)d.GpuStatus : KMT_INVALID_DATA));
    return FALSE;
}

static BOOL select_adapter(const LUID *forced, D3DKMT_ADAPTERINFO *selected)
{
    D3DKMT_ENUMADAPTERS2 enumeration = {0};
    ULONG selected_version = 0;
    NTSTATUS selected_escape = KMT_NOT_FOUND;
    NTSTATUS status = D3DKMTEnumAdapters2(&enumeration);
    if (status != 0)
        return step("adapter", status);
    if (!enumeration.NumAdapters) {
        puts("INFO No graphics adapters enumerated");
        return step("adapter", KMT_NOT_FOUND);
    }

    ULONG capacity = enumeration.NumAdapters;
    if ((size_t)capacity > SIZE_MAX / sizeof(*enumeration.pAdapters))
        return step("adapter", KMT_INVALID_DATA);
    enumeration.pAdapters = calloc(capacity, sizeof(*enumeration.pAdapters));
    if (!enumeration.pAdapters)
        return step("adapter", KMT_NO_MEMORY);

    status = D3DKMTEnumAdapters2(&enumeration);
    if (status != 0 || enumeration.NumAdapters > capacity) {
        free(enumeration.pAdapters);
        return step("adapter", status != 0 ? status : KMT_INVALID_DATA);
    }

    for (ULONG i = 0; i < enumeration.NumAdapters; ++i) {
        const D3DKMT_ADAPTERINFO *info = &enumeration.pAdapters[i];
        if (!info->hAdapter)
            continue;
        if (forced && (info->AdapterLuid.HighPart != forced->HighPart ||
                       info->AdapterLuid.LowPart != forced->LowPart))
            continue;

        ULONG version = 0;
        status = probe_version(info->hAdapter, &version);
        if (verbose)
            printf("INFO probe LUID=%08lX:%08lX handle=0x%08X escape=0x%08lX\n",
                   (ULONG)info->AdapterLuid.HighPart, info->AdapterLuid.LowPart,
                   info->hAdapter, (ULONG)status);
        if (!selected->hAdapter && (forced || (status == 0 && version != 0))) {
            *selected = *info;
            selected_version = version;
            selected_escape = status;
        }
    }

    if (selected->hAdapter) {
        step("adapter", 0);
        printf("INFO LUID=%08lX:%08lX\n",
               (ULONG)selected->AdapterLuid.HighPart, selected->AdapterLuid.LowPart);
        if (selected_escape == 0 && selected_version != 0) {
            printf("INFO SwitchRender version=%lu.%lu.%lu\n",
                   (selected_version >> 16) & 0xFF, (selected_version >> 8) & 0xFF,
                   selected_version & 0xFF);
        } else {
            printf("INFO SwitchRender version unavailable (escape=0x%08lX)\n",
                   (ULONG)selected_escape);
        }
        print_handle("adapter", selected->hAdapter);
    } else {
        puts(forced ? "INFO Requested LUID was not found"
                    : "INFO No adapter answered the SwitchRender version escape");
        step("adapter", KMT_NOT_FOUND);
    }

    for (ULONG i = 0; i < enumeration.NumAdapters; ++i) {
        D3DKMT_HANDLE handle = enumeration.pAdapters[i].hAdapter;
        if (handle && handle != selected->hAdapter) {
            status = D3DKMTCloseAdapter(&(D3DKMT_CLOSEADAPTER){ handle });
            if (selected->hAdapter) {
                print_handle("unselected adapter", handle);
                step("close_unselected_adapter", status);
            } else if (status != 0) {
                printf("INFO close unselected adapter 0x%08X failed 0x%08lX\n",
                       handle, (ULONG)status);
            }
        }
    }
    free(enumeration.pAdapters);
    return selected->hAdapter != 0;
}

static D3DKMT_HANDLE create_allocation(D3DKMT_HANDLE device, BOOL modern)
{
    SWR_ALLOC_DATA data = { .Magic = 0x52574153u, .Size = ALLOCATION_BYTES };
    D3DDDI_ALLOCATIONINFO legacy = {
        .pPrivateDriverData = &data, .PrivateDriverDataSize = sizeof(data)
    };
    D3DDDI_ALLOCATIONINFO2 gpu_mmu = {
        .pPrivateDriverData = &data, .PrivateDriverDataSize = sizeof(data)
    };
    D3DKMT_CREATEALLOCATION args = { .hDevice = device, .NumAllocations = 1 };
    NTSTATUS status;

    /* The miniport consumes private data on each allocation, not the resource. */
    if (modern) {
        args.pAllocationInfo2 = &gpu_mmu;
        status = D3DKMTCreateAllocation2(&args);
    } else {
        args.pAllocationInfo = &legacy;
        status = D3DKMTCreateAllocation(&args);
    }
    D3DKMT_HANDLE handle = modern ? gpu_mmu.hAllocation : legacy.hAllocation;
    if (!step("create_allocation", status == 0 && !handle ? KMT_INVALID_DATA : status))
        return 0;
    print_handle("allocation", handle);
    return handle;
}

static NTSTATUS wait_fence(D3DKMT_HANDLE device, D3DKMT_HANDLE object, UINT64 value)
{
    if (!object)
        return KMT_INVALID_DATA;
    HANDLE event = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!event) {
        printf("INFO CreateEventW error=%lu\n", GetLastError());
        return KMT_UNSUCCESSFUL;
    }
    D3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU args = {
        .hDevice = device, .ObjectCount = 1, .ObjectHandleArray = &object,
        .FenceValueArray = &value, .hAsyncEvent = event
    };
    NTSTATUS status = D3DKMTWaitForSynchronizationObjectFromCpu(&args);
    if (status == 0 || status == KMT_PENDING) {
        DWORD wait = WaitForSingleObject(event, FENCE_TIMEOUT_MS);
        if (wait == WAIT_OBJECT_0)
            status = 0;
        else if (wait == WAIT_TIMEOUT)
            status = KMT_TIMEOUT;
        else {
            printf("INFO WaitForSingleObject error=%lu\n", GetLastError());
            status = KMT_UNSUCCESSFUL;
        }
    }
    CloseHandle(event);
    return status;
}

static BOOL paging_step(const char *name, const char *wait_name, NTSTATUS status,
                       D3DKMT_HANDLE device, D3DKMT_HANDLE sync, UINT64 value)
{
    if (status != KMT_PENDING)
        return step(name, status);
    step(name, 0);
    if (verbose)
        printf("INFO %s pending, paging fence=%llu\n", name, (unsigned long long)value);
    return step(wait_name, value ? wait_fence(device, sync, value) : KMT_INVALID_DATA);
}

static void submit_and_signal(D3DKMT_HANDLE device, D3DKMT_HANDLE context,
                              D3DKMT_HANDLE fence, UINT64 va)
{
    if (!va || !context) {
        skip("submit", "mapped VA or context unavailable");
        return;
    }
    D3DKMT_SUBMITCOMMAND submit = {
        .Commands = va, .Flags = SUBMIT_NULL_RENDERING, .BroadcastContextCount = 1,
        .BroadcastContext = { context }
    };
    NTSTATUS status = D3DKMTSubmitCommand(&submit);
    if (status == KMT_INVALID_PARAMETER) {
        /* Keep NullRendering set if the OS requires a nonempty range. */
        printf("INFO zero-length submit rejected 0x%08lX, retrying with 4 bytes\n",
               (ULONG)status);
        submit.CommandLength = sizeof(UINT);
        status = D3DKMTSubmitCommand(&submit);
    }
    if (!step("submit", status))
        return;
    if (!fence) {
        skip("signal_fence", "monitored fence unavailable");
        return;
    }
    const UINT64 value = 1;
    const D3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMGPU2 signal = {
        .ObjectCount = 1, .ObjectHandleArray = &fence, .BroadcastContextCount = 1,
        .BroadcastContextArray = &context, .MonitoredFenceValueArray = &value
    };
    if (step("signal_fence", D3DKMTSignalSynchronizationObjectFromGpu2(&signal)))
        step("wait_fence", wait_fence(device, fence, value));
}

int main(int argc, char **argv)
{
    LUID luid = {0};
    BOOL forced = FALSE, tdr = FALSE;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-v") == 0) {
            verbose = TRUE;
        } else if (strcmp(argv[i], "-tdr") == 0) {
            tdr = TRUE;
        } else if (strcmp(argv[i], "-luid") == 0 && !forced &&
                   i + 1 < argc && parse_luid(argv[i + 1], &luid)) {
            forced = TRUE;
            ++i;
        } else {
            fputs("Usage: kmttest.exe [-v] [-tdr] [-luid HIGH:LOW]\n", stderr);
            return 2;
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0); /* Keep completed steps visible if a thunk stalls. */
    if (verbose)
        print_sizes();

    D3DKMT_ADAPTERINFO selected = {0};
    if (!select_adapter(forced ? &luid : NULL, &selected))
        return result();
    D3DKMT_HANDLE adapter = selected.hAdapter;

    UINT type = 0;
    int version = 0;
    D3DKMT_QUERYADAPTERINFO query = {
        .hAdapter = adapter, .Type = KMTQAITYPE_ADAPTERTYPE,
        .pPrivateDriverData = &type, .PrivateDriverDataSize = sizeof(type)
    };
    if (step("adapter_type", D3DKMTQueryAdapterInfo(&query)))
        printf("INFO adapter type flags=0x%08X\n", type);
    query.Type = KMTQAITYPE_DRIVERVERSION;
    query.pPrivateDriverData = &version;
    query.PrivateDriverDataSize = sizeof(version);
    BOOL version_known = step("driver_version", D3DKMTQueryAdapterInfo(&query));
    if (version_known)
        printf("INFO WDDM driver version=%d\n", version);
    BOOL modern = version_known && version >= KMT_DRIVERVERSION_WDDM_2_0;

    D3DKMT_HANDLE context = 0, allocation = 0, fence = 0;
    void *cmd = NULL;
    UINT cmd_size = 0;
    BOOL context_lost = FALSE;
    D3DKMT_CREATEDEVICE device = { .hAdapter = adapter };
    D3DKMT_CREATEPAGINGQUEUE queue = {0};
    UINT64 va = 0;
    BOOL residency_acquired = FALSE;
    NTSTATUS status = D3DKMTCreateDevice(&device);
    if (!step("create_device", status == 0 && !device.hDevice ? KMT_INVALID_DATA : status))
        goto close_adapter;
    print_handle("device", device.hDevice);

    if (!version_known) {
        skip("create_context", "WDDM version unavailable");
        skip("create_allocation", "WDDM version unavailable");
        skip("submit", "WDDM version unavailable");
        goto destroy_device;
    }
    if (modern) {
        queue.hDevice = device.hDevice;
        queue.Priority = D3DDDI_PAGINGQUEUE_PRIORITY_NORMAL;
        queue.PhysicalAdapterIndex = 0;
        status = D3DKMTCreatePagingQueue(&queue);
        if (status != 0) {
            queue.hPagingQueue = 0;
            queue.hSyncObject = 0;
        } else if (!queue.hPagingQueue || !queue.hSyncObject) {
            status = KMT_INVALID_DATA;
        }
        step("create_paging_queue", status);
        print_handle("paging queue", queue.hPagingQueue);
        print_handle("paging sync", queue.hSyncObject);

        D3DKMT_CREATECONTEXTVIRTUAL args = {
            .hDevice = device.hDevice, .NodeOrdinal = 0, .EngineAffinity = 1,
            .ClientHint = D3DKMT_CLIENTHINT_DX11
        };
        status = D3DKMTCreateContextVirtual(&args);
        if (status == 0)
            context = args.hContext;
        step("create_context_virtual", status == 0 && !context ? KMT_INVALID_DATA : status);
    } else {
        D3DKMT_CREATECONTEXT args = {
            .hDevice = device.hDevice, .NodeOrdinal = 0, .EngineAffinity = 1,
            .ClientHint = D3DKMT_CLIENTHINT_DX11
        };
        status = D3DKMTCreateContext(&args);
        if (status == 0) {
            context = args.hContext;
            cmd = args.pCommandBuffer;
            cmd_size = args.CommandBufferSize;
            printf("INFO command buffer bytes=%u, allocation list entries=%u,"
                   " patch list entries=%u\n", args.CommandBufferSize,
                   args.AllocationListSize, args.PatchLocationListSize);
            if (!context || (args.CommandBufferSize && !args.pCommandBuffer) ||
                (args.AllocationListSize && !args.pAllocationList) ||
                (args.PatchLocationListSize && !args.pPatchLocationList))
                status = KMT_INVALID_DATA;
        }
        step("create_context", status);
    }
    print_handle("context", context);
    allocation = create_allocation(device.hDevice, modern);

    if (modern) {
        BOOL resident_ready = FALSE;
        BOOL map_ready = FALSE;
        if (allocation && queue.hPagingQueue && queue.hSyncObject) {
            D3DDDI_MAKERESIDENT resident = {
                .hPagingQueue = queue.hPagingQueue, .NumAllocations = 1,
                .AllocationList = &allocation
            };
            status = D3DKMTMakeResident(&resident);
            residency_acquired = status == 0 || status == KMT_PENDING;
            if (status == 0 && resident.NumAllocations != 1) {
                printf("INFO make_resident returned %u allocations\n", resident.NumAllocations);
                residency_acquired = FALSE;
                status = KMT_INVALID_DATA;
            }
            resident_ready = paging_step("make_resident", "wait_residency",
                                         status, device.hDevice, queue.hSyncObject,
                                         resident.PagingFenceValue);
        } else {
            skip("make_resident", "allocation or paging queue unavailable");
        }

        if (resident_ready) {
            D3DDDI_MAPGPUVIRTUALADDRESS map = {
                .hPagingQueue = queue.hPagingQueue, .hAllocation = allocation,
                .SizeInPages = ALLOCATION_BYTES / GPU_PAGE_BYTES, .Protection = GPU_VA_WRITE
            };
            status = D3DKMTMapGpuVirtualAddress(&map);
            if (status == 0 || status == KMT_PENDING) {
                va = map.VirtualAddress;
                if (!va)
                    status = KMT_INVALID_DATA;
            }
            map_ready = paging_step("map_gpu_va", "wait_mapping", status, device.hDevice,
                                    queue.hSyncObject, map.PagingFenceValue);
            if (va)
                printf("INFO GPU VA=0x%016llX\n", (unsigned long long)va);
        } else {
            skip("map_gpu_va", "residency unavailable");
        }

        D3DKMT_CREATESYNCHRONIZATIONOBJECT2 sync = {
            .hDevice = device.hDevice, .Info.Type = D3DDDI_MONITORED_FENCE,
            .Info.MonitoredFence.EngineAffinity = 1
        };
        status = D3DKMTCreateSynchronizationObject2(&sync);
        if (status == 0)
            fence = sync.hSyncObject;
        step("create_fence", status == 0 && !fence ? KMT_INVALID_DATA : status);
        print_handle("monitored fence", fence);
        submit_and_signal(device.hDevice, context, fence, map_ready ? va : 0);
    } else if (context) {
        render_test(adapter, context, &cmd, &cmd_size);
        if (tdr) {
            if (tdr_test(adapter, context, &cmd, &cmd_size)) {
                context_lost = TRUE;
                after_tdr = TRUE;
            }
        }
    } else {
        skip("render", "no context");
    }

    /* Retain ownership of accepted paging operations even if a wait failed. */
    if (va) {
        const D3DKMT_FREEGPUVIRTUALADDRESS args = {
            .hAdapter = adapter, .BaseAddress = va, .Size = ALLOCATION_BYTES
        };
        step("free_gpu_va", D3DKMTFreeGpuVirtualAddress(&args));
    }
    if (residency_acquired) {
        D3DKMT_EVICT args = {
            .hDevice = device.hDevice, .NumAllocations = 1, .AllocationList = &allocation
        };
        step("evict", D3DKMTEvict(&args));
    }
    if (allocation) {
        if (modern) {
            const D3DKMT_DESTROYALLOCATION2 args = {
                .hDevice = device.hDevice, .phAllocationList = &allocation, .AllocationCount = 1
            };
            status = D3DKMTDestroyAllocation2(&args);
        } else {
            const D3DKMT_DESTROYALLOCATION args = {
                .hDevice = device.hDevice, .phAllocationList = &allocation, .AllocationCount = 1
            };
            status = D3DKMTDestroyAllocation(&args);
        }
        cleanup_step("destroy_allocation", status);
    }
    if (fence)
        step("destroy_fence", D3DKMTDestroySynchronizationObject(
                 &(D3DKMT_DESTROYSYNCHRONIZATIONOBJECT){ fence }));
    if (context && context_lost) {
        printf("INFO destroy_context after TDR: 0x%08lX\n",
               (ULONG)D3DKMTDestroyContext(&(D3DKMT_DESTROYCONTEXT){ context }));
    } else if (context) {
        step("destroy_context", D3DKMTDestroyContext(&(D3DKMT_DESTROYCONTEXT){ context }));
    }
    if (queue.hPagingQueue)
        step("destroy_paging_queue", D3DKMTDestroyPagingQueue(
                 &(D3DDDI_DESTROYPAGINGQUEUE){ queue.hPagingQueue }));

destroy_device:
    cleanup_step("destroy_device", D3DKMTDestroyDevice(&(D3DKMT_DESTROYDEVICE){ device.hDevice }));
close_adapter:
    cleanup_step("close_adapter", D3DKMTCloseAdapter(&(D3DKMT_CLOSEADAPTER){ adapter }));
    return result();
}
