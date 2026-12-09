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
 * 0.4.0 (W4, 2026-12-05): back to WDDM 1.3 after the WDDM 2.0 GpuMmu attempt
 * (0.2.x-0.3.4, kept in attic/) blue-screened inside dxgkrnl right after
 * QUERYSEGMENT4 with no dump on the Switch. GPU virtual addresses stay with
 * switchgpu (per-process GM20B VA spaces, as NVK uses today). Kept from that
 * work: the boot guard (LoadsLeft) and the call-order trace that is forced to
 * disk (hive flush + C:\switchrender-seq.bin).
 *
 * 0.5.0 (W5a, 2026-12-05): the WDDM 1.3 submission path without the GPU.
 * D3DKMTRender hands the driver a command buffer of SWR_CMD records; Render
 * copies them into the DMA buffer and puts one SWR_DMA_PRIV per call in the
 * DMA buffer private data, because SubmitCommand only gets the physical
 * address of the DMA buffer. SWR_OP_STORE records a value that escape 'SWRS'
 * returns after the fence completed; SWR_OP_HANG never completes, so dxgkrnl
 * times out and runs the TDR path (ResetFromTimeout/RestartFromTimeout).
 *
 * 0.6.0 (W5b, 2026-12-05): submissions run on the GM20B. SubmitCommand only
 * queues a job; a system thread hands each job to switchgpu through its H3
 * interface (the one NVK uses), from a kernel handle (switchgpu 0.22.0+):
 * one VM, one 64 KiB memory object (results + pushbuffer) and one GPU
 * context, opened on the first job and closed after 5 s without work so the
 * GPU can power down. Each job is a pushbuffer of host semaphore releases
 * (the fence id, and the STORE value); the job completes when switchgpu's
 * WAIT says so, and the value reported back is the one the GPU wrote. If
 * switchgpu is missing, jobs complete without the GPU as in 0.5.0. GPU hangs
 * and faults are left to switchgpu's recovery (the job is completed anyway),
 * so Windows does not run its TDR (which blue-screened in 0.5.0).
 *
 * Debug values go to HKLM\SYSTEM\CurrentControlSet\Services\switchrender\Parameters
 * (written only at PASSIVE_LEVEL).
 */

#define DXGKDDI_INTERFACE_VERSION 0x4002    /* DXGKDDI_INTERFACE_VERSION_WDDM1_3 */

#include <ntddk.h>
#include <dispmprt.h>
#include <ntstrsafe.h>

/* switchgpu H3 interface (shared header, stdint types). */
typedef UINT32 uint32_t;
typedef UINT64 uint64_t;
#include "../../SwitchGpu/src/swgpu-uapi.h"
/* {2cc9cb4d-6412-4f31-a781-5d781e094b63} */
static const GUID SWR_GPU_INTERFACE = { 0x2cc9cb4d, 0x6412, 0x4f31, { 0xa7, 0x81, 0x5d, 0x78, 0x1e, 0x09, 0x4b, 0x63 } };
#define SWR_GPU_MEM_SIZE   0x10000u         /* results (first page) + pushbuffer */
#define SWR_GPU_PUSH_OFF   0x1000u
#define SWR_GPU_IDLE_MS    5000u
#define SWR_GPU_WAIT_MS    2000u
#define SWR_SELF_RESET_MS  1500u          /* T2: below the TDR delay (2 s by default) */
#define SWR_QUEUE          256u

#define SWR_VERSION        0x00000740u      /* 0.7.4 (W8b3: Seq trace no longer flushed on every DDI call) */
#define SWR_TAG            'RwsS'
#define SWR_SEQ_FILE       L"\\DosDevices\\C:\\switchrender-seq.bin"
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
} SWR_JOB;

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
    volatile LONG WarmRequest;              /* 0.6.2: an app device was created: wake the GPU now */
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
    C_Add, C_Start, C_Stop, C_Remove, C_Qai, C_CreateDevice, C_DestroyDevice,
    C_CreateContext, C_DestroyContext, C_CreateAlloc, C_DestroyAlloc, C_StdAlloc,
    C_OpenAlloc, C_CloseAlloc, C_Paging, C_Submit, C_Complete, C_Preempt, C_Render,
    C_Present, C_Patch, C_Escape, C_Reset, C_Restart, C_Power, C_SyncFail, C_HangSubmit, C_RenderCmd, C_Count
};
static const PCWSTR gCountName[C_Count] = {
    L"CntAdd", L"CntStart", L"CntStop", L"CntRemove", L"CntQai", L"CntCreateDevice", L"CntDestroyDevice",
    L"CntCreateContext", L"CntDestroyContext", L"CntCreateAlloc", L"CntDestroyAlloc", L"CntStdAlloc",
    L"CntOpenAlloc", L"CntCloseAlloc", L"CntPaging", L"CntSubmit", L"CntComplete", L"CntPreempt", L"CntRender",
    L"CntPresent", L"CntPatch", L"CntEscape", L"CntReset", L"CntRestart", L"CntPower", L"CntSyncFail",
    L"CntHangSubmit", L"CntRenderCmd"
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
#define SWR_SEQ_MAX 4096
static UCHAR gSeq[SWR_SEQ_MAX];
static volatile LONG gSeqN;
static volatile LONG gSeqWritten;

/* The registry is written to disk lazily and is lost on a blue screen. */
static VOID SwrFlushParams(VOID)
{
    OBJECT_ATTRIBUTES ka;
    HANDLE hk;
    if (gParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    InitializeObjectAttributes(&ka, &gParamPath, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&hk, KEY_WRITE, &ka))) { (VOID)ZwFlushKey(hk); ZwClose(hk); }
}

static VOID SeqFlush(VOID)
{
    LONG n = gSeqN;
    if (n > SWR_SEQ_MAX) n = SWR_SEQ_MAX;
    if (gParamPath.Length == 0 || KeGetCurrentIrql() != PASSIVE_LEVEL || n == gSeqWritten) return;
    (VOID)RtlWriteRegistryValue(RTL_REGISTRY_ABSOLUTE, gParamPath.Buffer, L"Seq", REG_BINARY, gSeq, (ULONG)n);
    RegPutDword(L"SeqCount", (ULONG)gSeqN);
    gSeqWritten = n;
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
            (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, gSeq, (ULONG)n, NULL, NULL);
            ZwClose(h);
        }
    }
}

/* 0.7.4 (W8b3 speed): SeqFlush writes the registry, flushes the key and
 * rewrites a write-through file. Done on every call it cost DWM ~50 ms per
 * present (DescribeAllocation is in dxgkrnl's present path) until the 4096
 * entries were full, then presents took 0.2 ms: idd 10 -> 28 fps. Now only
 * the first SWR_SEQ_EAGER calls (bring-up and device start) are written at
 * once; after that at most once every 5 s. */
#define SWR_SEQ_EAGER 512
static volatile LONG64 gSeqLastFlush;
static VOID SwrTrace(UCHAR Id)
{
    LONG i = InterlockedIncrement(&gSeqN) - 1;
    if (i < SWR_SEQ_MAX) gSeq[i] = Id;
    if (i < SWR_SEQ_EAGER) { SeqFlush(); return; }
    if (i < SWR_SEQ_MAX) {
        LONG64 now = (LONG64)KeQueryInterruptTime(), last = gSeqLastFlush;
        if (now - last >= 5ll * 10000000ll &&
            InterlockedCompareExchange64(&gSeqLastFlush, now, last) == last)
            SeqFlush();
    }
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
        Count(C_Complete);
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
    RegPutDword(L"GpuDriverVersion", info.driver_version);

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
     * wake and returns STATUS_DEVICE_NOT_READY until it runs. Retry up to 10 s. */
    for (tries = 0; ; tries++) {
        LARGE_INTEGER delay;
        RtlZeroMemory(&ctx, sizeof(ctx));
        ctx.version = SWGPU_UAPI_VERSION;
        st = SwrGpuIoctl(a, SWGPU_IOCTL_H3_CTX_CREATE, &ctx, sizeof(ctx));
        if (NT_SUCCESS(st) && ctx.result != 0) st = (NTSTATUS)ctx.result;
        if ((st != STATUS_DEVICE_NOT_READY && st != STATUS_DEVICE_BUSY) || tries >= 100 || a->StopWorker) break;
        delay.QuadPart = -10ll * 1000 * 100;   /* 100 ms */
        (VOID)KeDelayExecutionThread(KernelMode, FALSE, &delay);
    }
    RegPutDword(L"GpuCtxTries", tries);
    if (!NT_SUCCESS(st)) goto fail;
    a->GpuCtx = ctx.ctx;
    RegPutDword(L"GpuCtx", ctx.ctx);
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
    RegPutDword(L"SelfResets", (ULONG)a->SelfResets);
    RegPutDword(L"SelfResetFence", a->HangFence);
    RegPutDword(L"SelfResetMs", (ULONG)a->LastHangMs);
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
        RegPutDword(L"PktWindows", ++a->PktWindows);
        RegPutDword(L"PktNoGpu", a->PktNoGpu);
        RegPutDword(L"PktGapAvgUs", (ULONG)(gapSum / a->PktN));
        RegPutDword(L"PktGapMaxUs", (ULONG)gapMax);
        RegPutDword(L"PktQueueAvgUs", (ULONG)(a->QueueSum / a->PktN));
        RegPutDword(L"PktQueueMaxUs", (ULONG)a->QueueMax);
        RegPutDword(L"PktRunAvgUs", (ULONG)(a->RunSum / a->PktN));
        RegPutDword(L"PktRunMaxUs", (ULONG)a->RunMax);
        RegPutDword(L"PktDpcAvgUs", dpcN ? (ULONG)(dpcSum / dpcN) : 0u);
        RegPutDword(L"PktDpcMaxUs", (ULONG)dpcMax);
        RegPutDword(L"PktFlagsOr", (ULONG)a->FlagsOr);
        a->PktN = 0; a->PktNoGpu = 0;
        a->QueueSum = 0; a->QueueMax = 0; a->RunSum = 0; a->RunMax = 0;
    }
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
        /* 0.6.2: wake the GPU when an app creates a device, before its first job:
         * the wake can take seconds and a job waiting for it can hit the TDR. */
        if (InterlockedExchange(&a->WarmRequest, 0) && a->GpuState != 1) {
            NTSTATUS st = SwrGpuOpen(a);
            InterlockedExchange(&a->GpuStatus, st);
            InterlockedExchange(&a->GpuState, NT_SUCCESS(st) ? 1 : 2);
            a->GpuIdleSince = KeQueryInterruptTime();
        }
        for (;;) {
            ULONG value;
            if (a->Hung && !SwrSelfReset(a)) break;   /* T2: jobs behind a hang wait */
            SwrCheckPreempt(a);
            if (!SwrPopJob(a, &j)) break;
            if ((InterlockedIncrement(&a->Jobs) % 300) == 1) {
                RegPutDword(L"Jobs", (ULONG)a->Jobs);
                RegPutDword(L"SubmitFlagsOr", (ULONG)a->FlagsOr);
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
                Count(C_HangSubmit);
                continue;
            }
            value = j.Value;
            if (j.NoGpu) {
                if ((a->FastPresents % 300) == 1) {
                    RegPutDword(L"FastPresents", (ULONG)a->FastPresents);
                    RegPutDword(L"FastFlags", j.Flags);
                }
                a->PktNoGpu++;
                SwrPktDone(a, popQpc);
                InterlockedExchange(&a->SubmittedFence, (LONG)j.Fence);
                SwrQueueComplete(a);
                continue;
            }
            if (a->GpuState == 0) {
                NTSTATUS st = SwrGpuOpen(a);
                InterlockedExchange(&a->GpuStatus, st);
                InterlockedExchange(&a->GpuState, NT_SUCCESS(st) ? 1 : 2);
            }
            if (a->GpuState == 1) {
                NTSTATUS st = SwrGpuRun(a, &j, &value);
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
            SwrGpuClose(a);                 /* let switchgpu power the GPU down */
            InterlockedExchange(&a->GpuState, 0);
        }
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
    { LARGE_INTEGER f; (VOID)KeQueryPerformanceCounter(&f); a->QpcFreq = f.QuadPart; }   /* 0.7.3 */
    KeInitializeSpinLock(&a->QLock);
    KeInitializeEvent(&a->WorkEvent, SynchronizationEvent, FALSE);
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
        RegPutDword(L"WorkerStatus", (ULONG)st);
    }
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
    SwrStopWorker(a);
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
    if (MiniportDeviceContext) SwrStopWorker((PSWR_ADAPTER)MiniportDeviceContext);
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
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_CreateDevice);
    if (!c->Flags.SystemDevice && a != NULL && a->Worker != NULL) {
        InterlockedExchange(&a->WarmRequest, 1);
        KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
    }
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
        c->ContextInfo.DmaBufferPrivateDataSize = SWR_DMAPRIV_SIZE;   /* W5a: always */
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
    BOOLEAN hang = FALSE, store = FALSE;
    ULONG value = 0, recs = 0;
    KIRQL old;
    Count(C_Submit);
    /* Walk the private data of this submission (one SWR_DMA_PRIV per Render call). */
    if (s->pDmaBufferPrivateData != NULL &&
        s->DmaBufferPrivateDataSubmissionEndOffset > s->DmaBufferPrivateDataSubmissionStartOffset &&
        s->DmaBufferPrivateDataSubmissionEndOffset <= s->DmaBufferPrivateDataSize) {
        const UCHAR *p = (const UCHAR *)s->pDmaBufferPrivateData + s->DmaBufferPrivateDataSubmissionStartOffset;
        const UCHAR *end = (const UCHAR *)s->pDmaBufferPrivateData + s->DmaBufferPrivateDataSubmissionEndOffset;
        for (; p + sizeof(SWR_DMA_PRIV) <= end; p += sizeof(SWR_DMA_PRIV)) {
            const SWR_DMA_PRIV *v = (const SWR_DMA_PRIV *)p;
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
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Preempt);
    InterlockedExchange(&a->PreemptFence, (LONG)p->PreemptionFenceId);
    KeSetEvent(&a->WorkEvent, IO_NO_INCREMENT, FALSE);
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
    /* T1: what the driver knew when Windows reset it (read back after a blue screen). */
    RegPutDword(L"ResetSubmitted", (ULONG)a->SubmittedFence);
    RegPutDword(L"ResetCompleted", (ULONG)a->CompletedFence);
    RegPutDword(L"ResetLastSubmit", (ULONG)a->LastSubmitFence);
    RegPutDword(L"ResetHung", (ULONG)a->Hung);
    RegPutDword(L"ResetQueued", a->QTail - a->QHead);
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
    Flush();
    return STATUS_SUCCESS;
}

static DXGKDDI_RESTARTFROMTIMEOUT SwrRestartFromTimeout;
static NTSTATUS SwrRestartFromTimeout(HANDLE hAdapter)
{ SwrTrace(35);
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Restart);
    /* T1: fence ids keep growing across a reset (W5a set them back to 0 here).
     * Packets dropped by the reset are not reported; the next job reports its
     * own (higher) fence. */
    RegPutDword(L"RestartCompleted", (ULONG)a->CompletedFence);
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
    SWR_DMA_PRIV priv;
    UINT n, i, bytes;
    UNREFERENCED_PARAMETER(hContext);
    Count(C_Render);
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
    InterlockedExchangeAdd(&gCount[C_RenderCmd], (LONG)n);
    *(SWR_DMA_PRIV *)r->pDmaBufferPrivateData = priv;
    r->pDmaBuffer = (PUCHAR)r->pDmaBuffer + bytes;
    r->pDmaBufferPrivateData = (PUCHAR)r->pDmaBufferPrivateData + sizeof(SWR_DMA_PRIV);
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
    PSWR_ADAPTER a = (PSWR_ADAPTER)hAdapter;
    Count(C_Escape);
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
        d->Renders = (ULONG)gCount[C_Render];
        d->Submits = (ULONG)gCount[C_Submit];
        d->Resets = (ULONG)gCount[C_Reset];
        d->Restarts = (ULONG)gCount[C_Restart];
        d->Hung = (ULONG)a->Hung;
        d->HangSubmits = (ULONG)gCount[C_HangSubmit];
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

    /*
     * Boot guard: the kit writes LoadsLeft = 1 right before it installs or
     * restarts the device; each load uses one, so after a blue screen the next
     * boot does not load the driver (0.3.2 could only be repaired offline).
     */
    {
        ULONG left = RegGetDword(L"LoadsLeft", 0);
        if (left == 0) {
            RegPutDword(L"GuardBlocked", RegGetDword(L"GuardBlocked", 0) + 1);
            SwrFlushParams();
            return STATUS_UNSUCCESSFUL;
        }
        RegPutDword(L"LoadsLeft", left - 1);
        SwrFlushParams();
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
