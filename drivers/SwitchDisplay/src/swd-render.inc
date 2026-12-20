/* swd-render.inc - step 2a (switchdisplay 1.13.0, 2026-12-18): the render half of the merged
 * WDDM driver. In GPU mode (FullWanted) switchdisplay registers with DxgkInitialize as a full
 * WDDM 1.3 display + render adapter; this file is switchrender.c 0.7.4 (GM20B work through
 * switchgpu's H3 interface, aperture segment, fences, UMD swrumd) with its names prefixed and
 * its adapter state hung off SWD_CONTEXT (Ctx->Render). Its debug values go to
 * Parameters\Render. Generated from drivers/SwitchRender/src/switchrender.c (lines 57-801 and
 * 993-1604) by renaming; the PnP part is at the end (SwrRenderAdd/Start/Stop/Free). */

typedef UINT32 uint32_t;
typedef UINT64 uint64_t;
#include "../../SwitchGpu/src/swgpu-uapi.h"
#define SWR_VERSION        0x00000740u      /* the swrumd interface: same as switchrender 0.7.4 */
#define SWR_TAG            'RwsS'
#define SWR_FMT_PRIMARY    0x80000000u      /* SWR_ALLOC_DATA.Format: a primary (scanout) allocation */
#define SWR_FMT_SRC1       0x40000000u      /* 1.13.17: ... of VidPn source 1 */
/* 1.13.7: the mapped shared primary (CDD draws into it with the CPU before DWM runs). Guarded by
 * gSwrScanLock: paging (unmap), DestroyAllocation and the scan thread's copy. */
static KGUARDED_MUTEX gSwrScanLock;
static struct _SWR_ALLOCATION *gSwrScanAlloc;
static volatile LONG gSwrPrimaries;
#define SWR_SEQ_FILE       L"\\DosDevices\\C:\\switchdisplay-render-seq.bin"
#define SWR_APERTURE_BASE  0x100000000ull   /* GPU logical base of the aperture segment */
#define SWR_APERTURE_SIZE  (512ull * 1024 * 1024)
static const GUID SWR_GPU_INTERFACE = { 0x2cc9cb4d, 0x6412, 0x4f31, { 0xa7, 0x81, 0x5d, 0x78, 0x1e, 0x09, 0x4b, 0x63 } };
#define SWR_GPU_MEM_SIZE   0x10000u         /* results (first page) + pushbuffer */
#define SWR_GPU_PUSH_OFF   0x1000u
#define SWR_GPU_IDLE_MS    5000u
#define SWR_GPU_WAIT_MS    2000u
#define SWR_SELF_RESET_MS  1500u          /* T2: below the TDR delay (2 s by default) */
#define SWR_QUEUE          256u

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

/* W5a: command buffer records (D3DKMTRender) and DMA buffer private data. */
#define SWR_CMD_MAGIC      0x31435753u      /* 'SWC1' */
#define SWR_OP_NOP         0u
#define SWR_OP_STORE       1u               /* remember Value when the fence completes */
#define SWR_OP_HANG        2u               /* never complete: TDR test */
typedef struct _SWR_CMD {
    ULONG Magic;
    ULONG Op;
    ULONG Value;
    ULONG Reserved;
} SWR_CMD;

#define SWR_PRIV_MAGIC     0x50524753u      /* 'SGRP' */
typedef struct _SWR_DMA_PRIV {
    ULONG Magic;
    ULONG Commands;                         /* SWR_CMD records in this Render call */
    ULONG Hang;                             /* a SWR_OP_HANG record was seen */
    ULONG Store;                            /* a SWR_OP_STORE record was seen */
    ULONG Value;                            /* last SWR_OP_STORE value */
    ULONG Reserved[3];
} SWR_DMA_PRIV;
#define SWR_DMAPRIV_SIZE   (4u * sizeof(SWR_DMA_PRIV))   /* per DMA buffer */

/* Escape 'SWRS' (W5a status), ULONG[0] = magic, filled from [1]. */
#define SWR_ESC_VERSION    0x56525753u      /* 'SWRV' */
#define SWR_ESC_STATUS     0x53525753u      /* 'SWRS' */
typedef struct _SWR_ESC_STATUS_DATA {
    ULONG Magic;
    ULONG Version;
    ULONG Submitted;
    ULONG Completed;
    ULONG Value;                            /* last stored value whose fence completed */
    ULONG Renders;
    ULONG Submits;
    ULONG Resets;
    ULONG Restarts;
    ULONG Hung;
    ULONG HangSubmits;
    ULONG GpuState;                         /* 0 closed, 1 open, 2 switchgpu unavailable */
    ULONG GpuStatus;                        /* last NTSTATUS from switchgpu */
    ULONG GpuExecs;                         /* jobs run on the GPU */
    ULONG GpuErrors;                        /* jobs whose GPU run failed */
    ULONG GpuMirror;                        /* last fence id the GPU wrote */
    /* 0.7.0 (T2), filled when the caller's buffer is big enough */
    ULONG SelfResets;                       /* hangs the driver cleaned up itself */
    ULONG LastHangMs;                       /* how long the last one waited */
} SWR_ESC_STATUS_DATA;
#define SWR_ESC_STATUS_V1  (16u * sizeof(ULONG))

typedef struct _SWR_JOB {
    ULONG Fence;
    ULONG Store;
    ULONG Value;
    ULONG Hang;
    ULONG NoGpu;                            /* 0.7.1: present packet, nothing for the GPU to do */
    ULONG Flags;                            /* 0.7.2: DXGK_SUBMITCOMMANDFLAGS.Value */
    LONG64 SubmitQpc;                       /* 0.7.3: when SubmitCommand queued it */
    ULONG Flip;                             /* 1.13.25: command-buffer flip: show FlipAddr on FlipSource */
    ULONG FlipSource;
    PHYSICAL_ADDRESS FlipAddr;
} SWR_JOB;

/* 1.13.25: private-data record of a command-buffer flip. Present writes it, Patch fills in the
 * address, SubmitCommand reads it. Same size as SWR_DMA_PRIV (4 fit in a DMA buffer). */
#define SWR_FLIP_MAGIC     0x4C465753u      /* 'SWFL' */
typedef struct _SWR_FLIP_PRIV {
    ULONG Magic;
    ULONG Patched;
    PHYSICAL_ADDRESS Addr;
    ULONG Reserved[4];
} SWR_FLIP_PRIV;
C_ASSERT(sizeof(SWR_FLIP_PRIV) == sizeof(SWR_DMA_PRIV));
static VOID SwdFlipShown(ULONG Source, PHYSICAL_ADDRESS Addr);   /* switchdisplay.c */

typedef struct _SWR_UMD_INFO {
    ULONG Version;
    ULONG KmdVersion;
    ULONG Reserved[6];
} SWR_UMD_INFO;

typedef struct _SWR_ALLOCATION {
    SWR_ALLOC_DATA Data;
    /* 1.13.6: the aperture mapping dxgkrnl gave us (BuildPagingBuffer MAP_APERTURE_SEGMENT),
     * so a CDD blt (boot animation, before DWM) can be copied to the panel by the CPU. */
    PMDL Mdl;
    ULONG MdlOffset;          /* pages */
    SIZE_T Pages;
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
    volatile LONG LastSubmitFence;          /* T1: newest SubmissionFenceId seen by SubmitCommand */
    volatile LONG FastPresents;             /* 0.7.1: presents completed without a GPU job */
    volatile LONG FlagsOr;                  /* 0.7.2: OR of all submit flags seen */
    volatile LONG Jobs;                     /* 0.7.2: jobs popped by the worker */
    volatile LONG PreemptFence;             /* pending preemption request, 0 = none */
    volatile LONG PreemptReport;            /* preemption fence being reported */
    volatile LONG NotifyFence;              /* value used by the sync callback */
    volatile LONG NotifyKind;               /* 0 = completed, 1 = preempted */
    volatile LONG Hung;                     /* W5a: a HANG submission is pending */
    volatile LONG PendingValue;             /* value stored by the newest submitted STORE */
    volatile LONG PendingValueFence;        /* its fence */
    volatile LONG Value;                    /* value whose fence completed */
    /* 0.6.0: job queue (SubmitCommand -> worker thread) */
    KSPIN_LOCK QLock;
    SWR_JOB Queue[SWR_QUEUE];
    ULONG QHead, QTail;
    KEVENT WorkEvent;
    volatile LONG StopWorker;
    PKTHREAD Worker;
    volatile LONG PreemptReady;             /* worker dropped the queue: DPC reports the preemption */
    volatile LONG QueueOverflow;
    volatile LONG Where;                    /* 1.13.42: SWR_AT_*: what the worker does, for the TDR dump */
    volatile LONG64 WhereAt;                /* since (interrupt time) */
    /* GPU link, worker thread only (except the counters) */
    HANDLE GpuFile;
    ULONG GpuCtx;
    ULONG GpuMem;
    volatile ULONG *GpuKva;
    ULONG64 GpuVa;
    ULONG64 GpuIdleSince;
    volatile LONG GpuState, GpuStatus, GpuExecs, GpuErrors, GpuMirror;
    /* T2: self-handled hang (worker thread) */
    ULONG HangFence;
    ULONG64 HangSince;
    volatile LONG SelfResets, LastHangMs;
    /* 0.7.3 (W8b3): packet timing, one window of 300 jobs (worker thread;
     * the gap is taken under QLock, the DPC delay in the DPC). Written to
     * the registry as Pkt* when a window is full. */
    LONG64 QpcFreq;
    LONG64 LastSubmitQpc;
    ULONG64 GapSum, GapMax;                 /* SubmitCommand to SubmitCommand */
    ULONG64 QueueSum, QueueMax;             /* SubmitCommand to the worker popping it */
    ULONG64 RunSum, RunMax;                 /* worker: popped to done */
    volatile LONG64 DpcQueuedQpc;
    ULONG64 DpcSum, DpcMax, DpcN;           /* DPC queued to DPC running */
    ULONG PktN, PktNoGpu, PktWindows;
} SWR_ADAPTER, *PSWR_ADAPTER;

/* ------------------------------------------------------------ debug counters */

enum {
    SWRC_Add, SWRC_Start, SWRC_Stop, SWRC_Remove, SWRC_Qai, SWRC_CreateDevice, SWRC_DestroyDevice,
    SWRC_CreateContext, SWRC_DestroyContext, SWRC_CreateAlloc, SWRC_DestroyAlloc, SWRC_StdAlloc,
    SWRC_OpenAlloc, SWRC_CloseAlloc, SWRC_Paging, SWRC_Submit, SWRC_Complete, SWRC_Preempt, SWRC_Render,
    SWRC_Present, SWRC_Patch, SWRC_Escape, SWRC_Reset, SWRC_Restart, SWRC_Power, SWRC_SyncFail, SWRC_HangSubmit, SWRC_RenderCmd, SWRC_Count
};
static const PCWSTR gSwrCountName[SWRC_Count] = {
    L"CntAdd", L"CntStart", L"CntStop", L"CntRemove", L"CntQai", L"CntCreateDevice", L"CntDestroyDevice",
    L"CntCreateContext", L"CntDestroyContext", L"CntCreateAlloc", L"CntDestroyAlloc", L"CntStdAlloc",
    L"CntOpenAlloc", L"CntCloseAlloc", L"CntPaging", L"CntSubmit", L"CntComplete", L"CntPreempt", L"CntRender",
    L"CntPresent", L"CntPatch", L"CntEscape", L"CntReset", L"CntRestart", L"CntPower", L"CntSyncFail",
    L"CntHangSubmit", L"CntRenderCmd"
};
static volatile LONG gSwrCount[SWRC_Count];
static volatile LONG gQaiMask;              /* bit n = QAI type n seen (n < 32) */
static volatile LONG gQaiUnsupported;       /* bit n = QAI type n answered NOT_SUPPORTED */
static volatile LONG gPagingMask;           /* bit n = paging operation n seen */
static volatile LONG gStdAllocMask;         /* bit n = standard allocation type n seen */
static volatile LONG gLastSyncStatus;
static volatile LONG gSwrStartStatus = -1;

static UCHAR gSwrQi[12 * 20];
static ULONG gSwrQiN;
static PSWR_ADAPTER gSwrAdapter;
static __forceinline PSWR_ADAPTER SwrOf(HANDLE h);               /* single adapter */
static WCHAR gSwrParamPathBuf[260];
static UNICODE_STRING gSwrParamPath;

static __forceinline VOID SwrCount(int i) { InterlockedIncrement(&gSwrCount[i]); }

/* 1.13.41: no registry or file write on a DDI, escape or worker any more. SwrTrace wrote the call
 * sequence, flushed the hive (ZwFlushKey) and rewrote a write-through file every 5 s until its 4096
 * entries were full, on whatever thread came by: DWM's frame sender sat 6.2 s in ZwFlushKey while the
 * SD card was busy (desk-0575), and 0.2-0.9 s every 5 s otherwise. Values now go to this table and the
 * guard thread writes them (SwrFlushNow, from FlushCounters and at the end).
 * Parameters\\Render SeqEager = 1: written at once again, to find a blue screen. */
#define SWR_REG_MAX 160
static struct { PCWSTR Name; ULONG Value; BOOLEAN Dirty; } gSwrReg[SWR_REG_MAX];   /* Name: string literals only */
static ULONG gSwrRegN;
static KSPIN_LOCK gSwrRegLock;      /* zero = free */
static BOOLEAN gSwrEager;

static VOID SwrRegWrite(PCWSTR Name, ULONG Value)
{
    if (gSwrParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gSwrParamPath.Buffer, Name, REG_DWORD, &Value, sizeof(Value));
}

static VOID SwrRegPut(PCWSTR Name, ULONG Value)
{
    KIRQL old;
    ULONG i;
    if (gSwrEager) { SwrRegWrite(Name, Value); return; }
    if (KeGetCurrentIrql() > DISPATCH_LEVEL) return;
    KeAcquireSpinLock(&gSwrRegLock, &old);
    for (i = 0; i < gSwrRegN && gSwrReg[i].Name != Name; i++) { }
    if (i < SWR_REG_MAX) {
        if (i == gSwrRegN) { gSwrReg[i].Name = Name; gSwrRegN++; }
        gSwrReg[i].Value = Value;
        gSwrReg[i].Dirty = TRUE;
    }
    KeReleaseSpinLock(&gSwrRegLock, old);
}

static VOID SwrRegDrain(VOID)
{
    KIRQL old;
    ULONG i;
    for (i = 0; ; i++) {
        PCWSTR name = NULL;
        ULONG value = 0;
        BOOLEAN end;
        KeAcquireSpinLock(&gSwrRegLock, &old);
        end = i >= gSwrRegN;
        if (!end && gSwrReg[i].Dirty) { name = gSwrReg[i].Name; value = gSwrReg[i].Value; gSwrReg[i].Dirty = FALSE; }
        KeReleaseSpinLock(&gSwrRegLock, old);
        if (end) break;
        if (name) SwrRegWrite(name, value);
    }
}

static ULONG SwrRegGet(PCWSTR Name, ULONG Default)
{
    OBJECT_ATTRIBUTES oa;
    HANDLE key;
    UNICODE_STRING name;
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + sizeof(ULONG)];
    PKEY_VALUE_PARTIAL_INFORMATION info = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
    ULONG len = 0, value = Default;

    if (gSwrParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return Default;
    InitializeObjectAttributes(&oa, &gSwrParamPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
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
#define SWR_SEQ_MAX 4096
static UCHAR gSwrSeq[SWR_SEQ_MAX];
static volatile LONG gSwrSeqN;
static volatile LONG gSwrSeqWritten;

/* The registry is written to disk lazily and is lost on a blue screen. */
static VOID SwrFlushParams(VOID)
{
    OBJECT_ATTRIBUTES ka;
    HANDLE hk;
    if (gSwrParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    InitializeObjectAttributes(&ka, &gSwrParamPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hk, KEY_WRITE, &ka))) { (VOID)ZwFlushKey(hk); ZwClose(hk); }
}

static VOID SwrSeqFlush(VOID)
{
    LONG n = gSwrSeqN;
    if (n > SWR_SEQ_MAX) n = SWR_SEQ_MAX;
    if (gSwrParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL || n == gSwrSeqWritten) return;
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gSwrParamPath.Buffer, L"Seq", REG_BINARY, gSwrSeq, (ULONG)n);
    SwrRegWrite(L"SeqCount", (ULONG)gSwrSeqN);
    gSwrSeqWritten = n;
    if (!gSwrEager) return;             /* 1.13.41: Windows writes the hive out by itself */
    SwrFlushParams();
    /* Also a file written through to disk: survives a blue screen. */
    {
        UNICODE_STRING name;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK io;
        HANDLE h;
        RtlInitUnicodeString(&name, SWR_SEQ_FILE);
        InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
        if (NT_SUCCESS(ZwCreateFile(&h, GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ,
                                    FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_WRITE_THROUGH | FILE_NON_DIRECTORY_FILE,
                                    NULL, 0))) {
            ULONG hdr[2];
            hdr[0] = SWR_VERSION;
            hdr[1] = (ULONG)n;
            (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, hdr, sizeof(hdr), NULL, NULL);
            (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, gSwrSeq, (ULONG)n, NULL, NULL);
            ZwClose(h);
        }
    }
}

/* 0.7.4 (W8b3 speed): SwrSeqFlush writes the registry, flushes the key and
 * rewrites a write-through file. Done on every call it cost DWM ~50 ms per
 * present (DescribeAllocation is in dxgkrnl's present path) until the 4096
 * entries were full, then presents took 0.2 ms: idd 10 -> 28 fps. Now only
 * the first SWR_SEQ_EAGER calls (bring-up and device start) are written at
 * once; after that at most once every 5 s. */
#define SWR_SEQ_EAGER 512
static volatile LONG64 gSwrSeqLastFlush;
static VOID SwrTrace(UCHAR Id)
{
    LONG i = InterlockedIncrement(&gSwrSeqN) - 1;
    if (i < SWR_SEQ_MAX) gSwrSeq[i] = Id;
    /* 1.13.4: no synchronous disk write per call any more (1.13.3 flushed the hive and a write-through
     * file on each of the first 512 calls, ~300 of them inside the mode negotiation): at most 4 a second. */
    if (gSwrEager && i < SWR_SEQ_MAX) {
        LONG64 now = (LONG64)KeQueryInterruptTime(), last = gSwrSeqLastFlush;
        if (now - last >= (i < SWR_SEQ_EAGER ? 2500000ll : 5ll * 10000000ll) &&
            InterlockedCompareExchange64(&gSwrSeqLastFlush, now, last) == last)
            SwrSeqFlush();
    }
}

/* Writes all counters. PASSIVE_LEVEL only. 1.13.41: never from a DDI that DWM or an app waits for. */
static VOID SwrFlushNow(VOID)
{
    int i;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    SwrRegDrain();
    SwrRegWrite(L"Version", SWR_VERSION);
    SwrRegWrite(L"StartStatus", (ULONG)gSwrStartStatus);
    SwrRegWrite(L"QaiMask", (ULONG)gQaiMask);
    SwrRegWrite(L"QaiUnsupported", (ULONG)gQaiUnsupported);
    SwrRegWrite(L"PagingMask", (ULONG)gPagingMask);
    SwrRegWrite(L"StdAllocMask", (ULONG)gStdAllocMask);
    SwrRegWrite(L"Primaries", (ULONG)gSwrPrimaries);
    SwrRegWrite(L"LastSyncStatus", (ULONG)gLastSyncStatus);
    for (i = 0; i < SWRC_Count; i++) SwrRegWrite(gSwrCountName[i], (ULONG)gSwrCount[i]);
    SwrSeqFlush();
}
static VOID SwrFlush(VOID) { if (gSwrEager) SwrFlushNow(); }

static __forceinline VOID SwrSetBit(volatile LONG *Mask, ULONG Bit)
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
        SwrCount(SWRC_SyncFail);
        InterlockedExchange(&gLastSyncStatus, (LONG)st);
        KeAcquireSpinLockAtDpcLevel(&gNotifyLock);   /* 1.13.28: not together with the soft vsync */
        (VOID)SwrNotifySync(a);
        KeReleaseSpinLockFromDpcLevel(&gNotifyLock);
    }
    KeReleaseSpinLock(&a->Lock, old);
}

/* 0.7.3: microseconds between two performance counter values. */
static ULONG64 SwrUs(PSWR_ADAPTER a, LONG64 From, LONG64 To)
{
    if (a->QpcFreq <= 0 || From == 0 || To <= From) return 0;
    return (ULONG64)(To - From) * 1000000ull / (ULONG64)a->QpcFreq;
}

static VOID SwrCompleteDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    PSWR_ADAPTER a = (PSWR_ADAPTER)Context;
    LONG sub, pre;
    LONG64 q;

    UNREFERENCED_PARAMETER(Dpc);
    UNREFERENCED_PARAMETER(A1);
    UNREFERENCED_PARAMETER(A2);

    q = InterlockedExchange64(&a->DpcQueuedQpc, 0);
    if (q != 0) {
        ULONG64 us = SwrUs(a, q, KeQueryPerformanceCounter(NULL).QuadPart);
        a->DpcSum += us; a->DpcN++;
        if (us > a->DpcMax) a->DpcMax = us;
    }

    /* Nothing is executed yet: everything submitted before a HANG is done. */
    sub = a->SubmittedFence;
    if (sub != a->CompletedFence) {
        InterlockedExchange(&a->CompletedFence, sub);
        if (a->PendingValueFence != 0 && (LONG)(sub - a->PendingValueFence) >= 0)
            InterlockedExchange(&a->Value, a->PendingValue);
        SwrCount(SWRC_Complete);
        SwrReport(a, 0, sub);
    }
    /* The worker answers preemption (after dropping the jobs it has not run). */
    pre = InterlockedExchange(&a->PreemptReady, 0);
    if (pre != 0) SwrReport(a, 1, a->CompletedFence);
}

/* ------------------------------------------------------------ GPU link (switchgpu H3) */

static ULONG SwrMethod(ULONG Subchannel, ULONG MethodBytes, ULONG Count)
{
    return 0x20000000u | (Count << 16) | (Subchannel << 13) | (MethodBytes >> 2);
}

static NTSTATUS SwrGpuIoctl(PSWR_ADAPTER a, ULONG Code, PVOID Buf, ULONG Len)
{
    IO_STATUS_BLOCK io;
    NTSTATUS st = ZwDeviceIoControlFile(a->GpuFile, NULL, NULL, NULL, &io, Code, Buf, Len, Buf, Len);
    /* The handle is synchronous (FILE_SYNCHRONOUS_IO_NONALERT): no STATUS_PENDING. */
    if (NT_SUCCESS(st)) st = io.Status;
    return st;
}

/* Closing the handle frees the context, the memory and the VM in switchgpu. */
static VOID SwrGpuClose(PSWR_ADAPTER a)
{
    if (a->GpuFile != NULL) ZwClose(a->GpuFile);
    a->GpuFile = NULL;
    a->GpuKva = NULL;
    a->GpuCtx = 0;
    a->GpuMem = 0;
}

static NTSTATUS SwrGpuOpen(PSWR_ADAPTER a)
{
    PWSTR list = NULL;
    UNICODE_STRING name;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    NTSTATUS st;
    struct swgpu_h3_info info;
    struct swgpu_h3_mem_alloc mem;
    struct swgpu_h3_vm_bind *bind;
    struct swgpu_h3_ctx_create ctx;
    ULONG tries;

    st = IoGetDeviceInterfaces(&SWR_GPU_INTERFACE, NULL, 0, &list);
    if (!NT_SUCCESS(st)) return st;
    if (list == NULL || list[0] == 0) { if (list) ExFreePool(list); return STATUS_DEVICE_DOES_NOT_EXIST; }
    RtlInitUnicodeString(&name, list);
    InitializeObjectAttributes(&oa, &name, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateFile(&a->GpuFile, GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, &oa, &io, NULL, 0,
                      FILE_SHARE_READ | FILE_SHARE_WRITE, FILE_OPEN,
                      FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE, NULL, 0);
    ExFreePool(list);
    if (!NT_SUCCESS(st)) { a->GpuFile = NULL; return st; }

    RtlZeroMemory(&info, sizeof(info));
    st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_INFO, &info, sizeof(info));
    if (NT_SUCCESS(st) && info.version != SWGPU_UAPI_VERSION) st = STATUS_REVISION_MISMATCH;
    if (!NT_SUCCESS(st)) goto fail;
    SwrRegPut(L"GpuDriverVersion", info.driver_version);

    RtlZeroMemory(&mem, sizeof(mem));
    mem.version = SWGPU_UAPI_VERSION;
    mem.size = SWR_GPU_MEM_SIZE;
    st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_MEM_ALLOC, &mem, sizeof(mem));
    if (NT_SUCCESS(st) && (mem.cpu_ptr == 0 || (LONG64)mem.cpu_ptr > 0)) st = STATUS_INVALID_ADDRESS;  /* must be a kernel VA */
    if (!NT_SUCCESS(st)) goto fail;
    a->GpuMem = mem.handle;
    a->GpuKva = (volatile ULONG *)(ULONG_PTR)mem.cpu_ptr;
    a->GpuVa = (info.va_start + 0xFFFFull) & ~0xFFFFull;

    bind = (struct swgpu_h3_vm_bind *)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*bind), SWR_TAG);
    if (bind == NULL) { st = STATUS_NO_MEMORY; goto fail; }
    bind->version = SWGPU_UAPI_VERSION;
    bind->count = 1;
    bind->ops[0].op = SWGPU_H3_BIND_MAP;
    bind->ops[0].mem_handle = a->GpuMem;
    bind->ops[0].va = a->GpuVa;
    bind->ops[0].size = SWR_GPU_MEM_SIZE;
    st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_VM_BIND, bind, sizeof(*bind));
    if (NT_SUCCESS(st) && (bind->result != 0 || bind->done != 1)) st = bind->result ? (NTSTATUS)bind->result : STATUS_UNSUCCESSFUL;
    ExFreePoolWithTag(bind, SWR_TAG);
    if (!NT_SUCCESS(st)) goto fail;

    /* The GPU is powered down while idle (switchgpu G1): CTX_CREATE asks it to
     * wake and returns STATUS_DEVICE_NOT_READY until it runs. Retry up to 1 s (1.13.42: 10 s
     * before, past the 2 s Windows allows). */
    for (tries = 0; ; tries++) {
        LARGE_INTEGER delay;
        RtlZeroMemory(&ctx, sizeof(ctx));
        ctx.version = SWGPU_UAPI_VERSION;
        st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_CTX_CREATE, &ctx, sizeof(ctx));
        if (NT_SUCCESS(st) && ctx.result != 0) st = (NTSTATUS)ctx.result;
        if ((st != STATUS_DEVICE_NOT_READY && st != STATUS_DEVICE_BUSY) || tries >= 10 || a->StopWorker) break;
        delay.QuadPart = -10ll * 1000 * 100;   /* 100 ms */
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    SwrRegPut(L"GpuCtxTries", tries);
    if (!NT_SUCCESS(st)) goto fail;
    a->GpuCtx = ctx.ctx;
    SwrRegPut(L"GpuCtx", ctx.ctx);
    return STATUS_SUCCESS;
fail:
    SwrGpuClose(a);
    return st;
}

/* One job on the GPU: semaphore releases of the fence id (+0) and the STORE
 * value (+16) into the result page, then WAIT for switchgpu's fence. */
static NTSTATUS SwrGpuRun(PSWR_ADAPTER a, const SWR_JOB *j, PULONG Value)
{
    volatile ULONG *res = a->GpuKva;
    volatile ULONG *push = (volatile ULONG *)((volatile UCHAR *)a->GpuKva + SWR_GPU_PUSH_OFF);
    ULONG64 rva = a->GpuVa;
    struct swgpu_h3_exec ex;
    struct swgpu_h3_wait w;
    ULONG n = 0;
    NTSTATUS st;

    res[0] = 0;
    res[4] = 0;
    push[n++] = SwrMethod(0, 0x0010u, 4u);
    push[n++] = (ULONG)(rva >> 32);
    push[n++] = (ULONG)rva;
    push[n++] = j->Fence;
    push[n++] = 0x01000002u;                /* release, WFI, 4 bytes */
    if (j->Store) {
        push[n++] = SwrMethod(0, 0x0010u, 4u);
        push[n++] = (ULONG)((rva + 16u) >> 32);
        push[n++] = (ULONG)(rva + 16u);
        push[n++] = j->Value;
        push[n++] = 0x01000002u;
    }
    KeMemoryBarrier();

    RtlZeroMemory(&ex, sizeof(ex));
    ex.version = SWGPU_UAPI_VERSION;
    ex.ctx = a->GpuCtx;
    ex.count = 1;
    ex.entries[0].va = rva + SWR_GPU_PUSH_OFF;
    ex.entries[0].size_dw = n;
    for (n = 0; ; n++) {
        st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_EXEC, &ex, sizeof(ex));
        if (NT_SUCCESS(st) && ex.result != 0) st = (NTSTATUS)ex.result;
        if ((st != STATUS_DEVICE_NOT_READY && st != STATUS_DEVICE_BUSY) || n >= 50) break;
        {
            LARGE_INTEGER delay;
            delay.QuadPart = -10ll * 1000 * 20;   /* 20 ms */
            (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
        }
    }
    if (!NT_SUCCESS(st)) return st;

    RtlZeroMemory(&w, sizeof(w));
    w.version = SWGPU_UAPI_VERSION;
    w.ctx = a->GpuCtx;
    w.fence = ex.fence;
    w.timeout_ms = SWR_GPU_WAIT_MS;
    st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_WAIT, &w, sizeof(w));
    if (NT_SUCCESS(st)) st = (NTSTATUS)w.result;   /* 0, TIMEOUT, LOST, FAULTED */
    if (st != STATUS_SUCCESS) return st == STATUS_TIMEOUT ? STATUS_IO_TIMEOUT : st;
    KeMemoryBarrier();
    InterlockedExchange(&a->GpuMirror, (LONG)res[0]);
    if (res[0] != j->Fence) return STATUS_DATA_ERROR;
    if (j->Store) *Value = res[4];
    return STATUS_SUCCESS;
}

static BOOLEAN SwrPopJob(PSWR_ADAPTER a, SWR_JOB *j)
{
    KIRQL old;
    BOOLEAN have;
    KeAcquireSpinLock(&a->QLock, &old);
    have = a->QHead != a->QTail;
    if (have) { *j = a->Queue[a->QHead % SWR_QUEUE]; a->QHead++; }
    KeReleaseSpinLock(&a->QLock, old);
    return have;
}

/* Preemption at a DMA buffer boundary: jobs not started yet are dropped
 * (dxgkrnl resubmits them), then the DPC reports the preemption. */
static VOID SwrCheckPreempt(PSWR_ADAPTER a)
{
    KIRQL old;
    LONG pre;
    if (a->Hung) return;                    /* a hung engine does not answer */
    pre = InterlockedExchange(&a->PreemptFence, 0);
    if (pre == 0) return;
    KeAcquireSpinLock(&a->QLock, &old);
    a->QHead = a->QTail;
    KeReleaseSpinLock(&a->QLock, old);
    a->PreemptReport = pre;
    InterlockedExchange(&a->PreemptReady, 1);
    KeInsertQueueDpc(&a->CompleteDpc, NULL, NULL);
}

/* T2: the driver handles a hang itself, before Windows' TDR fires (whose reset
 * path blue-screens inside dxgmms1). After SWR_SELF_RESET_MS the GPU link is
 * closed (switchgpu frees the context and recovers the channel), the hung
 * packet is reported complete, and the jobs queued behind it run normally.
 * Returns TRUE when the hang is over. */
static BOOLEAN SwrSelfReset(PSWR_ADAPTER a)
{
    ULONG64 waited = KeQueryInterruptTime() - a->HangSince;
    if (!a->Hung) return TRUE;              /* Windows reset it first */
    if (waited < SWR_SELF_RESET_MS * 10000ull) return FALSE;
    if (a->GpuFile != NULL) SwrGpuClose(a);
    InterlockedExchange(&a->GpuState, 0);   /* reopened by the next job */
    InterlockedExchange(&a->LastHangMs, (LONG)(waited / 10000ull));
    InterlockedIncrement(&a->SelfResets);
    InterlockedExchange(&a->SubmittedFence, (LONG)a->HangFence);
    InterlockedExchange(&a->Hung, 0);
    KeInsertQueueDpc(&a->CompleteDpc, NULL, NULL);
    SwrRegPut(L"SelfResets", (ULONG)a->SelfResets);
    SwrRegPut(L"SelfResetFence", a->HangFence);
    SwrRegPut(L"SelfResetMs", (ULONG)a->LastHangMs);
    return TRUE;
}

/* 0.7.3: queue the completion DPC and note when (DPC delay). */
static VOID SwrQueueComplete(PSWR_ADAPTER a)
{
    (VOID)InterlockedCompareExchange64(&a->DpcQueuedQpc, KeQueryPerformanceCounter(NULL).QuadPart, 0);
    KeInsertQueueDpc(&a->CompleteDpc, NULL, NULL);
}

/* 0.7.3: one job done by the worker; every 300 jobs the window goes to the
 * registry (averages and maxima in microseconds). */
static VOID SwrPktDone(PSWR_ADAPTER a, LONG64 PopQpc)
{
    ULONG64 us = SwrUs(a, PopQpc, KeQueryPerformanceCounter(NULL).QuadPart);
    a->RunSum += us;
    if (us > a->RunMax) a->RunMax = us;
    if (++a->PktN < 300u) return;
    {
        KIRQL old;
        ULONG64 gapSum, gapMax, dpcSum, dpcMax, dpcN;
        KeAcquireSpinLock(&a->QLock, &old);
        gapSum = a->GapSum; gapMax = a->GapMax; a->GapSum = 0; a->GapMax = 0;
        KeReleaseSpinLock(&a->QLock, old);
        dpcSum = a->DpcSum; dpcMax = a->DpcMax; dpcN = a->DpcN;
        a->DpcSum = 0; a->DpcMax = 0; a->DpcN = 0;
        SwrRegPut(L"PktWindows", ++a->PktWindows);
        SwrRegPut(L"PktNoGpu", a->PktNoGpu);
        SwrRegPut(L"PktGapAvgUs", (ULONG)(gapSum / a->PktN));
        SwrRegPut(L"PktGapMaxUs", (ULONG)gapMax);
        SwrRegPut(L"PktQueueAvgUs", (ULONG)(a->QueueSum / a->PktN));
        SwrRegPut(L"PktQueueMaxUs", (ULONG)a->QueueMax);
        SwrRegPut(L"PktRunAvgUs", (ULONG)(a->RunSum / a->PktN));
        SwrRegPut(L"PktRunMaxUs", (ULONG)a->RunMax);
        SwrRegPut(L"PktDpcAvgUs", dpcN ? (ULONG)(dpcSum / dpcN) : 0u);
        SwrRegPut(L"PktDpcMaxUs", (ULONG)dpcMax);
        SwrRegPut(L"PktFlagsOr", (ULONG)a->FlagsOr);
        a->PktN = 0; a->PktNoGpu = 0;
        a->QueueSum = 0; a->QueueMax = 0; a->RunSum = 0; a->RunMax = 0;
    }
}

/* 1.13.42: shown by SwrCollectDbgInfo */
#define SWR_AT_IDLE   0
#define SWR_AT_JOB    1
#define SWR_AT_OPEN   2
#define SWR_AT_RUN    3
#define SWR_AT_CLOSE  4
static __forceinline VOID SwrAt(PSWR_ADAPTER a, LONG Where)
{
    InterlockedExchange64(&a->WhereAt, (LONG64)KeQueryInterruptTime());
    InterlockedExchange(&a->Where, Where);
}

static VOID SwrWorker(PVOID Context)
{
    PSWR_ADAPTER a = (PSWR_ADAPTER)Context;
    LARGE_INTEGER timeout;
    SWR_JOB j;
    LONG64 popQpc;

    for (;;) {
        /* 100 ms while a hang is pending (T2), else 1 s */
        timeout.QuadPart = a->Hung ? -10ll * 1000 * 100 : -10ll * 1000 * 1000;
        (VOID)KeWaitForSingleObject(&a->WorkEvent, Executive, KernelMode, FALSE, &timeout);
        if (a->StopWorker) break;
        /* 1.13.42: the GPU is not opened ahead of time any more (0.6.2 did when a device was created).
         * This thread also completes every present and answers preemption, and opening waits up to
         * 10 s for switchgpu: while the GPU was still being set up at boot, csrss's device made it
         * wait, the boot screen's presents timed out and Windows stopped with VIDEO_TDR_FAILURE
         * (desk-0577). The desktop's GPU work does not come through here (NVK talks to switchgpu). */
        for (;;) {
            ULONG value;
            if (a->Hung && !SwrSelfReset(a)) break;   /* T2: jobs behind a hang wait */
            SwrCheckPreempt(a);
            if (!SwrPopJob(a, &j)) break;
            SwrAt(a, SWR_AT_JOB);
            if ((InterlockedIncrement(&a->Jobs) % 300) == 1) {
                SwrRegPut(L"Jobs", (ULONG)a->Jobs);
                SwrRegPut(L"SubmitFlagsOr", (ULONG)a->FlagsOr);
            }
            popQpc = KeQueryPerformanceCounter(NULL).QuadPart;
            {
                ULONG64 us = SwrUs(a, j.SubmitQpc, popQpc);
                a->QueueSum += us;
                if (us > a->QueueMax) a->QueueMax = us;
            }
            if (j.Hang) {
                a->HangFence = j.Fence;
                a->HangSince = KeQueryInterruptTime();
                InterlockedExchange(&a->Hung, 1);
                SwrCount(SWRC_HangSubmit);
                continue;
            }
            value = j.Value;
            if (j.NoGpu) {
                if ((a->FastPresents % 300) == 1) {
                    SwrRegPut(L"FastPresents", (ULONG)a->FastPresents);
                    SwrRegPut(L"FastFlags", j.Flags);
                }
                if (j.Flip) SwdFlipShown(j.FlipSource, j.FlipAddr);   /* 1.13.25: before the fence */
                a->PktNoGpu++;
                SwrPktDone(a, popQpc);
                InterlockedExchange(&a->SubmittedFence, (LONG)j.Fence);
                SwrQueueComplete(a);
                continue;
            }
            if (a->GpuState == 0) {
                NTSTATUS st;
                SwrAt(a, SWR_AT_OPEN);
                st = SwrGpuOpen(a);
                InterlockedExchange(&a->GpuStatus, st);
                /* not ready yet: the next job tries again */
                InterlockedExchange(&a->GpuState, NT_SUCCESS(st) ? 1 :
                                    (st == STATUS_DEVICE_NOT_READY || st == STATUS_DEVICE_BUSY) ? 0 : 2);
            }
            if (a->GpuState == 1) {
                NTSTATUS st;
                SwrAt(a, SWR_AT_RUN);
                st = SwrGpuRun(a, &j, &value);
                InterlockedIncrement(&a->GpuExecs);
                if (!NT_SUCCESS(st)) {
                    /* Left to switchgpu's recovery: reopen on the next job. */
                    InterlockedIncrement(&a->GpuErrors);
                    InterlockedExchange(&a->GpuStatus, st);
                    SwrGpuClose(a);
                    InterlockedExchange(&a->GpuState, 0);
                    value = 0;
                }
                a->GpuIdleSince = KeQueryInterruptTime();
            }
            if (j.Store) {
                InterlockedExchange(&a->PendingValue, (LONG)value);
                InterlockedExchange(&a->PendingValueFence, (LONG)j.Fence);
            }
            SwrPktDone(a, popQpc);
            InterlockedExchange(&a->SubmittedFence, (LONG)j.Fence);
            SwrQueueComplete(a);
        }
        if (a->GpuState == 1 && KeQueryInterruptTime() - a->GpuIdleSince > SWR_GPU_IDLE_MS * 10000ull) {
            SwrAt(a, SWR_AT_CLOSE);
            SwrGpuClose(a);                 /* let switchgpu power the GPU down */
            InterlockedExchange(&a->GpuState, 0);
        }
        SwrAt(a, SWR_AT_IDLE);
    }
    SwrGpuClose(a);
    InterlockedExchange(&a->GpuState, 0);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID SwrStopWorker(PSWR_ADAPTER a)
{
    if (a->Worker == NULL) return;
    InterlockedExchange(&a->StopWorker, 1);
    KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    (VOID)KeWaitForSingleObject(a->Worker, Executive, KernelMode, FALSE, NULL);
    ObDereferenceObject(a->Worker);
    a->Worker = NULL;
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
    ULONG mode = SwrRegGet(L"CapsMode", 0);

    SwrRegPut(L"CapsSize", Size);
    SwrRegPut(L"CapsSizeBuilt", (ULONG)sizeof(DXGK_DRIVERCAPS));
    SwrRegPut(L"CapsModeUsed", mode);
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
    /* 1.13.5: dxgkrnl (triage): "All segment specified in supported write segment set for a
     * shared primary must be CPU visible." Without this every shared primary was destroyed
     * right after creation and win32k saw no display paths at all. */
    Flags->CpuVisible = 1;
}

static DXGKDDI_QUERYADAPTERINFO SwrQueryAdapterInfo;
static NTSTATUS SwrQueryAdapterInfo(HANDLE hAdapter, const DXGKARG_QUERYADAPTERINFO *q)
{
    NTSTATUS st = STATUS_NOT_SUPPORTED;

    UNREFERENCED_PARAMETER(hAdapter);
    SwrCount(SWRC_Qai);
    SwrTrace((UCHAR)(0x80u | ((ULONG)q->Type & 0x7Fu)));
    SwrSetBit(&gQaiMask, (ULONG)q->Type);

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
    if (st == STATUS_NOT_SUPPORTED) SwrSetBit(&gQaiUnsupported, (ULONG)q->Type);
    SwrRegPut(L"QaiLastType", (ULONG)q->Type);
    SwrRegPut(L"QaiLastStatus", (ULONG)st);
    SwrFlush();
    SwrTrace(62);       /* QAI returned */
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
    SwrCount(SWRC_CreateDevice);
    d = (PSWR_DEVICE)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*d), SWR_TAG);
    if (d == NULL) return STATUS_NO_MEMORY;
    d->RuntimeHandle = c->hDevice;
    SwrRegPut(L"DevFlags", c->Flags.Value);
    c->hDevice = d;
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYDEVICE SwrDestroyDevice;
static NTSTATUS SwrDestroyDevice(HANDLE hDevice)
{ SwrTrace(20);
    SwrCount(SWRC_DestroyDevice);
    if (hDevice) ExFreePoolWithTag(hDevice, SWR_TAG);
    return STATUS_SUCCESS;
}

static DXGKDDI_CREATECONTEXT SwrCreateContext;
static NTSTATUS SwrCreateContext(HANDLE hDevice, DXGKARG_CREATECONTEXT *c)
{ SwrTrace(21);
    PSWR_CONTEXT x;
    UNREFERENCED_PARAMETER(hDevice);
    SwrCount(SWRC_CreateContext);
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
        ULONG cm = SwrRegGet(L"CtxMode", 0);
        BOOLEAN sys = (BOOLEAN)c->Flags.SystemContext;
        SwrRegPut(L"CtxFlags", c->Flags.Value);
        SwrRegPut(L"CtxNode", c->NodeOrdinal);
        SwrRegPut(L"CtxModeUsed", cm);
        c->ContextInfo.DmaBufferSize = SWR_DMA_SIZE;
        c->ContextInfo.DmaBufferSegmentSet = (cm & 4) ? 1 : 0;
        c->ContextInfo.DmaBufferPrivateDataSize = SWR_DMAPRIV_SIZE;   /* W5a: always */
        c->ContextInfo.AllocationListSize = ((cm & 1) && sys) ? 0 : SWR_LIST_SIZE;
        c->ContextInfo.PatchLocationListSize = ((cm & 1) && sys) ? 0 : SWR_LIST_SIZE;
    }
    c->hContext = x;
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYCONTEXT SwrDestroyContext;
static NTSTATUS SwrDestroyContext(HANDLE hContext)
{ SwrTrace(22);
    SwrCount(SWRC_DestroyContext);
    if (hContext) ExFreePoolWithTag(hContext, SWR_TAG);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ allocations */

static DXGKDDI_CREATEALLOCATION SwrCreateAllocation;
static NTSTATUS SwrCreateAllocation(HANDLE hAdapter, DXGKARG_CREATEALLOCATION *c)
{ SwrTrace(23);
    UINT i;

    UNREFERENCED_PARAMETER(hAdapter);
    SwrCount(SWRC_CreateAlloc);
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
        if (al->Data.Format & SWR_FMT_PRIMARY) { InterlockedIncrement(&gSwrPrimaries); SwrTrace(160); }   /* 1.13.3: count shared primaries */
        ai->pAllocationUsageHint = NULL;
        ai->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
        ai->hAllocation = al;
    }
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_DESTROYALLOCATION SwrDestroyAllocation;
static NTSTATUS SwrDestroyAllocation(HANDLE hAdapter, const DXGKARG_DESTROYALLOCATION *d)
{ SwrTrace(24);
    UINT i;
    UNREFERENCED_PARAMETER(hAdapter);
    SwrCount(SWRC_DestroyAlloc);
    KeAcquireGuardedMutex(&gSwrScanLock);
    for (i = 0; i < d->NumAllocations; i++) {
        if (d->pAllocationList[i] && d->pAllocationList[i] == (HANDLE)gSwrScanAlloc) gSwrScanAlloc = NULL;
    }
    KeReleaseGuardedMutex(&gSwrScanLock);
    for (i = 0; i < d->NumAllocations; i++) {
        if (d->pAllocationList[i]) ExFreePoolWithTag(d->pAllocationList[i], SWR_TAG);
    }
    return STATUS_SUCCESS;
}

/* 1.13.21: ETW 2026-12-19: every flip present of DWM fails with STATUS_GRAPHICS_PRESENT_MODE_CHANGED
 * (0xC01E0005) right after this call: dxgkrnl compares the answer with the source's mode, and 0/0 Hz
 * is not 60/1. DXGI then presents each frame twice, and after a topology change DWM skips rendering
 * for good (frozen screen). Parameters\\PrimDescLive, read every ~10 s, 0 again at every driver start:
 *   bits 0-1 refresh rate 1 = 60/1, 2 = 60000/1000; 4 = NumSamples 1; 8 = X8R8G8B8 instead of A8R8G8B8 */
static volatile LONG gSwrPrimDesc;

static DXGKDDI_DESCRIBEALLOCATION SwrDescribeAllocation;
static NTSTATUS SwrDescribeAllocation(HANDLE hAdapter, DXGKARG_DESCRIBEALLOCATION *d)
{ SwrTrace(25);
    PSWR_ALLOCATION al = (PSWR_ALLOCATION)d->hAllocation;
    UNREFERENCED_PARAMETER(hAdapter);
    if (al == NULL) return STATUS_INVALID_PARAMETER;
    d->Width = al->Data.Width;
    d->Height = al->Data.Height;
    d->Format = (D3DDDIFORMAT)(al->Data.Format & ~(SWR_FMT_PRIMARY | SWR_FMT_SRC1));
    d->MultisampleMethod.NumSamples = 0;
    d->MultisampleMethod.NumQualityLevels = 0;
    d->RefreshRate.Numerator = 0;
    d->RefreshRate.Denominator = 0;
    d->PrivateDriverFormatAttribute = 0;
    {
        LONG v = gSwrPrimDesc;      /* 1.13.21 */
        if ((v & 3) <= 1) {   /* 1.13.24: default (3 = the old 0/0): SetDisplayMode refuses 0/0 */
            d->RefreshRate.Numerator = 60; d->RefreshRate.Denominator = 1; }
        if ((v & 3) == 2) { d->RefreshRate.Numerator = 60000; d->RefreshRate.Denominator = 1000; }
        if (v & 4) d->MultisampleMethod.NumSamples = 1;
        if ((v & 8) && d->Format == D3DDDIFMT_A8R8G8B8) d->Format = D3DDDIFMT_X8R8G8B8;
    }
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
    SwrCount(SWRC_StdAlloc);
    SwrSetBit(&gStdAllocMask, (ULONG)s->StandardAllocationType);
    switch (s->StandardAllocationType) {
    case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
        SwrStdSurface(&d, s->pCreateSharedPrimarySurfaceData->Width, s->pCreateSharedPrimarySurfaceData->Height,
                      s->pCreateSharedPrimarySurfaceData->Format);
        d.Format |= SWR_FMT_PRIMARY;   /* 1.13.3: marker, counted in CreateAllocation */
        if (s->pCreateSharedPrimarySurfaceData->VidPnSourceId == 1) d.Format |= SWR_FMT_SRC1;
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
        SwrFlush();
        return STATUS_NOT_SUPPORTED;
    }
    if (s->pAllocationPrivateDriverData) RtlCopyMemory(s->pAllocationPrivateDriverData, &d, sizeof(d));
    s->AllocationPrivateDriverDataSize = sizeof(d);
    s->ResourcePrivateDriverDataSize = 0;
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_OPENALLOCATIONINFO SwrOpenAllocation;
static NTSTATUS SwrOpenAllocation(HANDLE hDevice, const DXGKARG_OPENALLOCATION *o)
{ SwrTrace(27);
    UINT i;
    PSWR_DEVICE d = (PSWR_DEVICE)hDevice;
    UNREFERENCED_PARAMETER(d);
    SwrCount(SWRC_OpenAlloc);
    for (i = 0; i < o->NumAllocations; i++) {
        /* The device-specific handle is the adapter allocation itself. */
        PVOID al = NULL;
        if (gSwrAdapter != NULL) {
            DXGKARGCB_GETHANDLEDATA g;
            RtlZeroMemory(&g, sizeof(g));
            g.hObject = o->pOpenAllocation[i].hAllocation;
            g.Type = DXGK_HANDLE_ALLOCATION;
            al = gSwrAdapter->Dxgk.DxgkCbGetHandleData(&g);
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
    SwrCount(SWRC_CloseAlloc);
    return STATUS_SUCCESS;
}

/* ------------------------------------------------------------ scheduling */

static DXGKDDI_BUILDPAGINGBUFFER SwrBuildPagingBuffer;
static NTSTATUS SwrBuildPagingBuffer(HANDLE hAdapter, DXGKARG_BUILDPAGINGBUFFER *p)
{ SwrTrace(29);
    UNREFERENCED_PARAMETER(hAdapter);
    SwrCount(SWRC_Paging);
    SwrSetBit(&gPagingMask, (ULONG)p->Operation);
    /* No GPU yet: nothing to map, transfer or fill. An empty paging buffer is fine. */
    if (p->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT && p->MapApertureSegment.hAllocation) {
        PSWR_ALLOCATION al = (PSWR_ALLOCATION)p->MapApertureSegment.hAllocation;
        KeAcquireGuardedMutex(&gSwrScanLock);
        al->MdlOffset = p->MapApertureSegment.MdlOffset;
        al->Pages = p->MapApertureSegment.NumberOfPages;
        al->Mdl = p->MapApertureSegment.pMdl;
        if (al->Data.Format & SWR_FMT_PRIMARY) gSwrScanAlloc = al;
        KeReleaseGuardedMutex(&gSwrScanLock);
    } else if (p->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT && p->UnmapApertureSegment.hAllocation) {
        KeAcquireGuardedMutex(&gSwrScanLock);
        ((PSWR_ALLOCATION)p->UnmapApertureSegment.hAllocation)->Mdl = NULL;
        KeReleaseGuardedMutex(&gSwrScanLock);
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_PATCH SwrPatch;
static volatile LONG gSwrFlipPresents;                /* 1.13.25 */
static VOID SwdPatchPresent(const DXGKARG_PATCH *p);   /* switchdisplay.c, 1.13.13 */
static NTSTATUS SwrPatch(HANDLE hAdapter, const DXGKARG_PATCH *p)
{ SwrTrace(30);
    UNREFERENCED_PARAMETER(hAdapter);
    SwrCount(SWRC_Patch);
    /* 1.13.25: the address a command-buffer flip has to show */
    if (p->pDmaBufferPrivateData && p->pAllocationList && p->AllocationListSize > DXGK_PRESENT_SOURCE_INDEX &&
        p->DmaBufferPrivateDataSubmissionEndOffset <= p->DmaBufferPrivateDataSize &&
        p->DmaBufferPrivateDataSubmissionStartOffset + sizeof(SWR_FLIP_PRIV) <= p->DmaBufferPrivateDataSubmissionEndOffset) {
        SWR_FLIP_PRIV *f = (SWR_FLIP_PRIV *)((PUCHAR)p->pDmaBufferPrivateData + p->DmaBufferPrivateDataSubmissionStartOffset);
        if (f->Magic == SWR_FLIP_MAGIC) {
            f->Addr = p->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].PhysicalAddress;
            f->Patched = 1;
            return STATUS_SUCCESS;
        }
    }
    SwdPatchPresent(p);
    return STATUS_SUCCESS;
}

static DXGKDDI_SUBMITCOMMAND SwrSubmitCommand;
static NTSTATUS SwrSubmitCommand(HANDLE hAdapter, const DXGKARG_SUBMITCOMMAND *s)
{ SwrTrace(31);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    BOOLEAN hang = FALSE, store = FALSE;
    ULONG value = 0, recs = 0;
    KIRQL old;
    const SWR_FLIP_PRIV *flip = NULL;
    SwrCount(SWRC_Submit);
    /* Walk the private data of this submission (one SWR_DMA_PRIV per Render call). */
    if (s->pDmaBufferPrivateData != NULL &&
        s->DmaBufferPrivateDataSubmissionEndOffset > s->DmaBufferPrivateDataSubmissionStartOffset &&
        s->DmaBufferPrivateDataSubmissionEndOffset <= s->DmaBufferPrivateDataSize) {
        const UCHAR *p = (const UCHAR *)s->pDmaBufferPrivateData + s->DmaBufferPrivateDataSubmissionStartOffset;
        const UCHAR *end = (const UCHAR *)s->pDmaBufferPrivateData + s->DmaBufferPrivateDataSubmissionEndOffset;
        for (; p + sizeof(SWR_DMA_PRIV) <= end; p += sizeof(SWR_DMA_PRIV)) {
            const SWR_DMA_PRIV *v = (const SWR_DMA_PRIV *)p;
            if (v->Magic == SWR_FLIP_MAGIC) { flip = (const SWR_FLIP_PRIV *)p; continue; }   /* 1.13.25 */
            if (v->Magic != SWR_PRIV_MAGIC) break;
            recs++;
            if (v->Hang) hang = TRUE;
            if (v->Store) { store = TRUE; value = v->Value; }
        }
    }
    /* 0.6.0: the worker thread runs it (in order) and completes the fence. */
    KeAcquireSpinLock(&a->QLock, &old);
    if (a->QTail - a->QHead < SWR_QUEUE) {
        SWR_JOB *j = &a->Queue[a->QTail % SWR_QUEUE];
        j->Fence = s->SubmissionFenceId;
        InterlockedExchange(&a->LastSubmitFence, (LONG)s->SubmissionFenceId);
        j->Store = store;
        j->Value = value;
        j->Hang = hang;
        /* 0.7.1 (W8b2): a present packet is empty (Present DDI writes nothing) and
         * DWM's UMD already waited for its GPU work. Running it as a GPU job cost
         * an EXEC plus switchgpu's 1 ms-sleep polling, i.e. 15.6 ms steps at the
         * default timer resolution: pfnPresentCb took 45-60 ms and DWM ran at
         * ~14 fps until some program raised the timer resolution. Complete it
         * in order on the worker without touching the GPU. */
        /* 0.7.2: 0.7.1 never saw Flags.Present set (FastPresents stayed 0). Any
         * packet without a Render record (our Present DDI writes none) has
         * nothing for the GPU, whatever its flags. */
        j->Flip = (flip != NULL && flip->Patched && s->VidPnSourceId <= 1) ? 1u : 0u;
        if (j->Flip) { j->FlipSource = s->VidPnSourceId; j->FlipAddr = flip->Addr; }
        j->Flags = s->Flags.Value;
        InterlockedOr(&a->FlagsOr, (LONG)s->Flags.Value);
        j->NoGpu = (recs == 0 && !hang && !store) ? 1u : 0u;
        j->SubmitQpc = KeQueryPerformanceCounter(NULL).QuadPart;
        {
            ULONG64 gap = SwrUs(a, a->LastSubmitQpc, j->SubmitQpc);
            a->LastSubmitQpc = j->SubmitQpc;
            a->GapSum += gap;
            if (gap > a->GapMax) a->GapMax = gap;
        }
        if (j->NoGpu) InterlockedIncrement(&a->FastPresents);
        a->QTail++;
    } else {
        InterlockedIncrement(&a->QueueOverflow);
    }
    KeReleaseSpinLock(&a->QLock, old);
    KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static DXGKDDI_PREEMPTCOMMAND SwrPreemptCommand;
static NTSTATUS SwrPreemptCommand(HANDLE hAdapter, const DXGKARG_PREEMPTCOMMAND *p)
{ SwrTrace(32);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    SwrCount(SWRC_Preempt);
    InterlockedExchange(&a->PreemptFence, (LONG)p->PreemptionFenceId);
    KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    return STATUS_SUCCESS;
}

static DXGKDDI_QUERYCURRENTFENCE SwrQueryCurrentFence;
static NTSTATUS SwrQueryCurrentFence(HANDLE hAdapter, DXGKARG_QUERYCURRENTFENCE *q)
{ SwrTrace(33);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    q->CurrentFence = (UINT)a->CompletedFence;
    return STATUS_SUCCESS;
}

static DXGKDDI_RESETFROMTIMEOUT SwrResetFromTimeout;
static NTSTATUS SwrResetFromTimeout(HANDLE hAdapter)
{ SwrTrace(34);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    SwrCount(SWRC_Reset);
    /* T1: what the driver knew when Windows reset it (read back after a blue screen). */
    SwrRegPut(L"ResetSubmitted", (ULONG)a->SubmittedFence);
    SwrRegPut(L"ResetCompleted", (ULONG)a->CompletedFence);
    SwrRegPut(L"ResetLastSubmit", (ULONG)a->LastSubmitFence);
    SwrRegPut(L"ResetHung", (ULONG)a->Hung);
    SwrRegPut(L"ResetQueued", a->QTail - a->QHead);
    KeRemoveQueueDpc(&a->CompleteDpc);
    InterlockedExchange(&a->PreemptFence, 0);
    InterlockedExchange(&a->Hung, 0);       /* the "engine" is reset */
    InterlockedExchange(&a->PendingValueFence, 0);
    {
        KIRQL old;
        KeAcquireSpinLock(&a->QLock, &old);
        a->QHead = a->QTail;                /* drop jobs that did not run */
        KeReleaseSpinLock(&a->QLock, old);
    }
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_RESTARTFROMTIMEOUT SwrRestartFromTimeout;
static NTSTATUS SwrRestartFromTimeout(HANDLE hAdapter)
{ SwrTrace(35);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    SwrCount(SWRC_Restart);
    /* T1: fence ids keep growing across a reset (W5a set them back to 0 here).
     * Packets dropped by the reset are not reported; the next job reports its
     * own (higher) fence. */
    SwrRegPut(L"RestartCompleted", (ULONG)a->CompletedFence);
    SwrFlush();
    return STATUS_SUCCESS;
}

static DXGKDDI_COLLECTDBGINFO SwrCollectDbgInfo;
static NTSTATUS SwrCollectDbgInfo(HANDLE hAdapter, const DXGKARG_COLLECTDBGINFO *c)
{ SwrTrace(36);
    /* 1.13.42: goes into the watchdog dump, which survives the blue screen (registry values do not).
     * Read it by searching the dump for "SWRDBG1". */
    PSWR_ADAPTER a = SwrOf(hAdapter);
    struct {
        CHAR Tag[8];
        ULONG Version, Reason, Where, WhereMs;
        ULONG Submitted, Completed, LastSubmit, Queued, Preempt, PreemptReady;
        ULONG Hung, GpuState, GpuStatus, Jobs, Overflow, Calls;
        ULONG Count[SWRC_Count];
        UCHAR Last[64];
    } d;
    ULONG i;
    LONG n = gSwrSeqN;
    if (a == NULL || c->pBuffer == NULL) return STATUS_SUCCESS;
    RtlZeroMemory(&d, sizeof(d));
    RtlCopyMemory(d.Tag, "SWRDBG1", 8);
    d.Version = SWR_VERSION;
    d.Reason = c->Reason;
    d.Where = (ULONG)a->Where;
    d.WhereMs = (ULONG)((KeQueryInterruptTime() - (ULONG64)a->WhereAt) / 10000ull);
    d.Submitted = (ULONG)a->SubmittedFence;
    d.Completed = (ULONG)a->CompletedFence;
    d.LastSubmit = (ULONG)a->LastSubmitFence;
    d.Queued = a->QTail - a->QHead;
    d.Preempt = (ULONG)a->PreemptFence;
    d.PreemptReady = (ULONG)a->PreemptReady;
    d.Hung = (ULONG)a->Hung;
    d.GpuState = (ULONG)a->GpuState;
    d.GpuStatus = (ULONG)a->GpuStatus;
    d.Jobs = (ULONG)a->Jobs;
    d.Overflow = (ULONG)a->QueueOverflow;
    d.Calls = (ULONG)n;
    for (i = 0; i < SWRC_Count; i++) d.Count[i] = (ULONG)gSwrCount[i];
    if (n > SWR_SEQ_MAX) n = SWR_SEQ_MAX;
    for (i = 0; i < 64 && (LONG)i < n; i++) d.Last[i] = gSwrSeq[n - 1 - (LONG)i];   /* newest first */
    RtlCopyMemory(c->pBuffer, &d, c->BufferSize < sizeof(d) ? c->BufferSize : sizeof(d));
    return STATUS_SUCCESS;
}

static DXGKDDI_RENDER SwrRender;
static NTSTATUS SwrRender(HANDLE hContext, DXGKARG_RENDER *r)
{ SwrTrace(37);
    SWR_DMA_PRIV priv;
    UINT n, i, bytes;
    UNREFERENCED_PARAMETER(hContext);
    SwrCount(SWRC_Render);
    if (r->CommandLength == 0) return STATUS_SUCCESS;
    if ((r->CommandLength % sizeof(SWR_CMD)) != 0 || r->pCommand == NULL) return STATUS_INVALID_PARAMETER;
    n = r->CommandLength / (UINT)sizeof(SWR_CMD);
    bytes = n * (UINT)sizeof(SWR_CMD);
    if (r->DmaBufferPrivateDataSize < sizeof(SWR_DMA_PRIV) || r->pDmaBufferPrivateData == NULL)
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    if (r->DmaSize < bytes) return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    RtlZeroMemory(&priv, sizeof(priv));
    priv.Magic = SWR_PRIV_MAGIC;
    /* The command buffer is mapped from the process: copy and check every record. */
    __try {
        for (i = 0; i < n; i++) {
            SWR_CMD c = ((const SWR_CMD *)r->pCommand)[i];
            if (c.Magic != SWR_CMD_MAGIC || c.Op > SWR_OP_HANG) return STATUS_INVALID_PARAMETER;
            if (c.Op == SWR_OP_HANG) priv.Hang = 1;
            if (c.Op == SWR_OP_STORE) { priv.Store = 1; priv.Value = c.Value; }
            ((SWR_CMD *)r->pDmaBuffer)[i] = c;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return STATUS_INVALID_PARAMETER;
    }
    priv.Commands = n;
    InterlockedExchangeAdd(&gSwrCount[SWRC_RenderCmd], (LONG)n);
    *(SWR_DMA_PRIV *)r->pDmaBufferPrivateData = priv;
    r->pDmaBuffer = (PUCHAR)r->pDmaBuffer + bytes;
    r->pDmaBufferPrivateData = (PUCHAR)r->pDmaBufferPrivateData + sizeof(SWR_DMA_PRIV);
    return STATUS_SUCCESS;
}

static DXGKDDI_PRESENT SwrPresent;
static volatile LONG gSwrPresentPatched;
static NTSTATUS SwrPresent(HANDLE hContext, DXGKARG_PRESENT *p)
{ SwrTrace(38);
    UNREFERENCED_PARAMETER(hContext);
    SwrCount(SWRC_Present);
    /* 1.13.25: command-buffer flip (FlipCaps.FlipOnVSyncWithNoWait). The adapter has no interrupt,
     * so dxgmms2 can never run an MMIO flip (it calls SetVidPnSourceAddress only through
     * DxgkCbSynchronizeExecution, which fails): it retried for ever and DWM restarted. */
    if (p->Flags.Flip) {
        SWR_FLIP_PRIV *f = (SWR_FLIP_PRIV *)p->pDmaBufferPrivateData;
        ULONG *cmd = (ULONG *)p->pDmaBuffer;
        D3DDDI_PATCHLOCATIONLIST *pl = p->pPatchLocationListOut;
        if (!f || p->DmaBufferPrivateDataSize < sizeof(*f) || !cmd || p->DmaSize < 4 * sizeof(ULONG) ||
            !pl || p->PatchLocationListOutSize < 1)
            return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
        RtlZeroMemory(f, sizeof(*f));
        f->Magic = SWR_FLIP_MAGIC;
        if (p->pAllocationList && p->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].SegmentId != 0) {
            f->Addr = p->pAllocationList[DXGK_PRESENT_SOURCE_INDEX].PhysicalAddress;   /* pre-patched */
            f->Patched = 1;
        }
        RtlZeroMemory(cmd, 4 * sizeof(ULONG));
        cmd[0] = SWR_FLIP_MAGIC;
        RtlZeroMemory(pl, sizeof(*pl));
        pl->AllocationIndex = DXGK_PRESENT_SOURCE_INDEX;
        pl->PatchOffset = 2 * sizeof(ULONG);
        p->pDmaBufferPrivateData = f + 1;
        p->pDmaBuffer = cmd + 4;
        p->pPatchLocationListOut = pl + 1;
        InterlockedIncrement(&gSwrFlipPresents);
        return STATUS_SUCCESS;
    }
    /* 1.13.14: name the source and destination in the patch-location list (and put a small
     * record in the DMA buffer) so that VidMm makes both resident: without it CDD's shadow
     * surface stayed in segment 0 and switchdisplay could not read the boot screen. */
    if (p->Flags.Blt && p->pDmaBuffer && p->DmaSize >= 2 * sizeof(ULONG) &&
        p->pPatchLocationListOut && p->PatchLocationListOutSize >= 2) {
        ULONG *cmd = (ULONG *)p->pDmaBuffer;
        D3DDDI_PATCHLOCATIONLIST *pl = p->pPatchLocationListOut;
        cmd[0] = 0x4C425753u;   /* 'SWBL' */
        cmd[1] = 0;
        RtlZeroMemory(pl, 2 * sizeof(*pl));
        pl[0].AllocationIndex = DXGK_PRESENT_SOURCE_INDEX;
        pl[0].SlotId = 0;
        pl[1].AllocationIndex = DXGK_PRESENT_DESTINATION_INDEX;
        pl[1].SlotId = 1;
        pl[1].PatchOffset = sizeof(ULONG);
        p->pDmaBuffer = (PUCHAR)p->pDmaBuffer + 2 * sizeof(ULONG);
        p->pPatchLocationListOut = pl + 2;
        InterlockedIncrement(&gSwrPresentPatched);
    }
    return STATUS_SUCCESS;
}

static DXGKDDI_ESCAPE SwrEscape;
static NTSTATUS SwrEscape(HANDLE hAdapter, const DXGKARG_ESCAPE *e)
{ SwrTrace(39);
    PSWR_ADAPTER a = SwrOf(hAdapter);
    SwrCount(SWRC_Escape);
    /* Escape 'SWRS' returns the W5a submission state (test tools). */
    if (e->pPrivateDriverData && e->PrivateDriverDataSize >= SWR_ESC_STATUS_V1 &&
        ((ULONG *)e->pPrivateDriverData)[0] == SWR_ESC_STATUS) {
        SWR_ESC_STATUS_DATA *d = (SWR_ESC_STATUS_DATA *)e->pPrivateDriverData;
        BOOLEAN v2 = e->PrivateDriverDataSize >= sizeof(SWR_ESC_STATUS_DATA);
        RtlZeroMemory(d, v2 ? sizeof(*d) : SWR_ESC_STATUS_V1);
        d->Magic = SWR_ESC_STATUS;
        d->Version = SWR_VERSION;
        d->Submitted = (ULONG)a->SubmittedFence;
        d->Completed = (ULONG)a->CompletedFence;
        d->Value = (ULONG)a->Value;
        d->Renders = (ULONG)gSwrCount[SWRC_Render];
        d->Submits = (ULONG)gSwrCount[SWRC_Submit];
        d->Resets = (ULONG)gSwrCount[SWRC_Reset];
        d->Restarts = (ULONG)gSwrCount[SWRC_Restart];
        d->Hung = (ULONG)a->Hung;
        d->HangSubmits = (ULONG)gSwrCount[SWRC_HangSubmit];
        d->GpuState = (ULONG)a->GpuState;
        d->GpuStatus = (ULONG)a->GpuStatus;
        d->GpuExecs = (ULONG)a->GpuExecs;
        d->GpuErrors = (ULONG)a->GpuErrors;
        d->GpuMirror = (ULONG)a->GpuMirror;
        if (v2) {
            d->SelfResets = (ULONG)a->SelfResets;
            d->LastHangMs = (ULONG)a->LastHangMs;
        }
        return STATUS_SUCCESS;
    }
    /* Escape 'SWRV' returns the driver version (test tools). */
    if (e->pPrivateDriverData && e->PrivateDriverDataSize >= 2 * sizeof(ULONG) &&
        ((ULONG *)e->pPrivateDriverData)[0] == SWR_ESC_VERSION) {
        ((ULONG *)e->pPrivateDriverData)[1] = SWR_VERSION;
        SwrFlush();
        return STATUS_SUCCESS;
    }
    SwrFlush();
    return STATUS_INVALID_PARAMETER;
}

/* ------------------------------------------------------------ PnP (merged adapter) */

static __forceinline PSWR_ADAPTER SwrOf(HANDLE h) { return h ? ((PSWD_CONTEXT)h)->Render : NULL; }

/* Debug values of the render half: Parameters\Render (DriverEntry, after gParamPath). */
static VOID SwrInitPath(VOID)
{
    static const WCHAR sub[] = L"\\Render";
    if (gParamPath.Length == 0 || gParamPath.Length + sizeof(sub) > sizeof(gSwrParamPathBuf)) return;
    RtlCopyMemory(gSwrParamPathBuf, gParamPath.Buffer, gParamPath.Length);
    RtlCopyMemory((PUCHAR)gSwrParamPathBuf + gParamPath.Length, sub, sizeof(sub));
    RtlInitUnicodeString(&gSwrParamPath, gSwrParamPathBuf);
    (VOID)RtlCreateRegistryKey(RTL_REGISTRY_ABSOLUTE, gSwrParamPathBuf);
    gSwrEager = SwrRegGet(L"SeqEager", 0) != 0;
}

/* switchrender's AddDevice. */
static NTSTATUS SwrRenderAdd(PDEVICE_OBJECT Pdo, PSWR_ADAPTER *Out)
{
    PSWR_ADAPTER a;
    SwrTrace(1);
    SwrCount(SWRC_Add);
    a = (PSWR_ADAPTER)ExAllocatePool2(POOL_FLAG_NON_PAGED, sizeof(*a), SWR_TAG);
    if (a == NULL) return STATUS_NO_MEMORY;
    a->Pdo = Pdo;
    KeInitializeSpinLock(&a->Lock);
    KeInitializeDpc(&a->CompleteDpc, SwrCompleteDpc, a);
    { LARGE_INTEGER f; (VOID)KeQueryPerformanceCounter(&f); a->QpcFreq = f.QuadPart; }
    KeInitializeSpinLock(&a->QLock);
    KeInitializeEvent(&a->WorkEvent, SynchronizationEvent, FALSE);
    *Out = a;
    gSwrAdapter = a;
    SwrFlush();
    return STATUS_SUCCESS;
}

/* switchrender's StartDevice, without the sources/children (the display half reports them). */
static VOID SwrRenderStart(PSWR_ADAPTER a, PDXGKRNL_INTERFACE DxgkInterface)
{
    SwrTrace(2);
    SwrCount(SWRC_Start);
    RtlCopyMemory(&a->Dxgk, DxgkInterface, sizeof(a->Dxgk));
    a->SubmittedFence = 0;
    a->CompletedFence = 0;
    a->PreemptFence = 0;
    a->Hung = 0;
    a->SelfResets = 0;
    a->PendingValueFence = 0;
    a->QHead = a->QTail = 0;
    a->StopWorker = 0;
    if (a->Worker == NULL) {
        HANDLE th;
        NTSTATUS st = PsCreateSystemThread(&th, THREAD_ALL_ACCESS, NULL, NULL, NULL, SwrWorker, a);
        if (NT_SUCCESS(st)) {
            (VOID)ObReferenceObjectByHandle(th, THREAD_ALL_ACCESS, *PsThreadType, KernelMode, (PVOID *)&a->Worker, NULL);
            ZwClose(th);
        }
        SwrRegPut(L"WorkerStatus", (ULONG)st);
    }
    a->Started = TRUE;
    gSwrStartStatus = 0;
    SwrFlush();
}

static VOID SwrRenderStop(PSWR_ADAPTER a)
{
    SwrTrace(3);
    SwrCount(SWRC_Stop);
    if (a == NULL) return;
    a->Started = FALSE;
    SwrStopWorker(a);
    KeRemoveQueueDpc(&a->CompleteDpc);
    KeFlushQueuedDpcs();
    SwrFlush();
}

static VOID SwrRenderFree(PSWR_ADAPTER a)
{
    SwrTrace(4);
    SwrCount(SWRC_Remove);
    SwrFlushNow();
    if (a == NULL) return;
    if (gSwrAdapter == a) gSwrAdapter = NULL;
    SwrStopWorker(a);
    ExFreePoolWithTag(a, SWR_TAG);
}
