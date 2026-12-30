/* switchgpu user interface for H3 (0.19.0): the GM20B "kernel mode driver"
 * calls that Mesa NVK's nvkmd backend (nvkmd/swgpu) needs.
 *
 * SPDX-License-Identifier: MIT
 *
 * One open handle = one GPU VM (own page directory). User memory objects
 * are pages the driver allocates, maps write-combined into the caller and
 * reaches through the Tegra SMMU (global IOVA). VA ranges are chosen by the
 * caller inside [VaStart, VaEnd) and filled with VM_BIND. Contexts are GPU
 * channels on the GR runlist that share the handle's VM; each has a 64-bit
 * timeline fence that EXEC advances and WAIT checks.
 *
 * All IOCTLs are METHOD_BUFFERED on the switchgpu device interface
 * {2cc9cb4d-6412-4f31-a781-5d781e094b63}; administrators only (INF).
 * Usable from C in user mode (stdint only) and from the KMDF driver. */
#ifndef SWGPU_UAPI_H
#define SWGPU_UAPI_H

#ifndef CTL_CODE
#define CTL_CODE(DeviceType, Function, Method, Access) \
   (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))
#endif

#define SWGPU_UAPI_VERSION 1u

/* CTL_CODE(FILE_DEVICE_UNKNOWN 0x22, fn, METHOD_BUFFERED 0, READ|WRITE 3) */
#define SWGPU_IOCTL(fn)              CTL_CODE(0x22u, (fn), 0u, 3u)
#define SWGPU_IOCTL_H3_INFO          SWGPU_IOCTL(0x810)   /* 0x22E040 */
#define SWGPU_IOCTL_H3_MEM_ALLOC     SWGPU_IOCTL(0x811)   /* 0x22E044 */
#define SWGPU_IOCTL_H3_MEM_FREE      SWGPU_IOCTL(0x812)   /* 0x22E048 */
#define SWGPU_IOCTL_H3_VM_BIND       SWGPU_IOCTL(0x813)   /* 0x22E04C */
#define SWGPU_IOCTL_H3_CTX_CREATE    SWGPU_IOCTL(0x814)   /* 0x22E050 */
#define SWGPU_IOCTL_H3_CTX_DESTROY   SWGPU_IOCTL(0x815)   /* 0x22E054 */
#define SWGPU_IOCTL_H3_EXEC          SWGPU_IOCTL(0x816)   /* 0x22E058 */
#define SWGPU_IOCTL_H3_WAIT          SWGPU_IOCTL(0x817)   /* 0x22E05C */
#define SWGPU_IOCTL_H3_MEM_SYNC      SWGPU_IOCTL(0x818)   /* 0x22E060, driver 0.21.0 */
/* W8a (driver 0.23.0): memory shared between handles / processes. EXPORT
 * gives a memory object a global 32-bit token (like a D3DKMT "KMT" handle);
 * IMPORT maps the same pages into the caller as a new memory object of its
 * handle. The pages live until every object made from them is freed. A
 * token can carry up to SWGPU_H3_META_MAX bytes of description (DXVK keeps
 * the D3D11 texture description there). */
#define SWGPU_IOCTL_H3_MEM_EXPORT    SWGPU_IOCTL(0x819)   /* 0x22E064 */
#define SWGPU_IOCTL_H3_MEM_IMPORT    SWGPU_IOCTL(0x81A)   /* 0x22E068 */
#define SWGPU_IOCTL_H3_SHARE_META    SWGPU_IOCTL(0x81B)   /* 0x22E06C */
/* Driver 0.23.14: how busy the GPU is. Only copies counters the driver's
 * one-second timer keeps; never wakes a GPU that is powered off. */
#define SWGPU_IOCTL_H3_USAGE         SWGPU_IOCTL(0x81C)   /* 0x22E070 */
#define SWGPU_H3_META_MAX    256u
#define SWGPU_H3_META_SET    1u
#define SWGPU_H3_META_GET    2u

#define SWGPU_H3_STATUS_LOST     0xC00002B6u  /* STATUS_DEVICE_REMOVED: GPU restarted, context gone */
#define SWGPU_H3_STATUS_FAULTED  0xC0000185u  /* STATUS_IO_DEVICE_ERROR: this context faulted or hung */
#define SWGPU_H3_STATUS_TIMEOUT  0x00000102u  /* STATUS_TIMEOUT */

#define SWGPU_H3_MAX_BINDS   64u
#define SWGPU_H3_MAX_EXECS   32u

#pragma pack(push, 8)

struct swgpu_h3_info {             /* out */
   uint32_t version;               /* SWGPU_UAPI_VERSION */
   uint32_t driver_version;        /* e.g. 0x1300 = 0.19.0 */
   uint32_t chipset;               /* 0x12B (GM20B) */
   uint32_t gpc_count, tpc_count, sm_arch;   /* 1, 2, 53 */
   uint32_t resident;              /* GPU powered and running */
   uint32_t page_size;             /* 4096 */
   uint64_t va_start, va_end;      /* usable VA (kernel window below va_start) */
   uint64_t mem_total;             /* bytes the driver may hand out */
   uint64_t timestamp;             /* PTIMER ns, or 0 if the GPU is off */
   uint32_t cls_3d, cls_compute, cls_copy, cls_2d, cls_m2mf;
   uint32_t zcull_aliquots;        /* driver 0.23.21: Z cull RAM size; 0 = do not use Z cull */
   uint32_t zcull_ctx_bytes;
   uint32_t reserved[5];
};

/* Usage between two reads = delta busy_us / delta sampled_us. */
struct swgpu_h3_usage {            /* out */
   uint32_t version;
   uint32_t driver_version;
   uint32_t resident;              /* GPU powered and running */
   uint32_t percent;               /* the last one-second sample, 0-100 */
   uint64_t busy_us;               /* graphics or copy engine busy, since the driver started */
   uint64_t sampled_us;            /* time covered so far, powered-off time included */
   uint32_t gpc_khz;               /* 0 = powered off or not read yet */
   uint32_t samples;
   uint32_t skipped;               /* ticks without a usable sample */
   uint32_t reserved[5];
};

struct swgpu_h3_mem_alloc {        /* in/out */
   uint32_t version;
   uint32_t flags;                 /* SWGPU_H3_MEM_* */
   uint64_t size;                  /* in: bytes, out: rounded to pages */
   uint32_t handle;                /* out */
   uint32_t pad;
   uint64_t cpu_ptr;               /* out: write-combined mapping in the caller */
};

struct swgpu_h3_mem_free {         /* in */
   uint32_t version;
   uint32_t handle;
};

#define SWGPU_H3_BIND_MAP    1u
#define SWGPU_H3_BIND_UNMAP  2u
struct swgpu_h3_bind_op {
   uint32_t op;                    /* SWGPU_H3_BIND_* */
   uint32_t mem_handle;            /* MAP only */
   uint64_t va;                    /* page aligned */
   uint64_t size;                  /* page aligned */
   uint64_t mem_offset;            /* MAP only, page aligned */
   uint32_t pte_kind;              /* MAP only: 0 pitch, 0xFE generic 16Bx2, ... Bits 0-7 = kind */
#define SWGPU_H3_PTE_VOLATILE 0x100u  /* driver 0.23.9+: the GPU L2 does not cache the mapping */
   uint32_t pad;
};
struct swgpu_h3_vm_bind {          /* in; out: result, done */
   uint32_t version;
   uint32_t count;                 /* <= SWGPU_H3_MAX_BINDS */
   uint32_t result;                /* NTSTATUS of the first failure */
   uint32_t done;                  /* ops applied (all-or-nothing is not promised) */
   struct swgpu_h3_bind_op ops[SWGPU_H3_MAX_BINDS];
};

struct swgpu_h3_ctx_create {       /* in/out */
   uint32_t version;
   uint32_t engines;               /* nvkmd_engines bits, informational */
   uint32_t ctx;                   /* out: context id (= chid) */
   uint32_t result;
};

struct swgpu_h3_ctx_destroy {      /* in */
   uint32_t version;
   uint32_t ctx;
};

#define SWGPU_H3_EXEC_NO_PREFETCH 1u

/* swgpu_h3_mem_alloc.flags. CACHED (W1, driver 0.21.0): the CPU mapping is
 * cacheable. The GPU does not snoop the CPU caches, so the caller cleans and
 * invalidates (DC CIVAC) around GPU access. Without it: write-combined. */
#define SWGPU_H3_MEM_CACHED 1u

/* Cache maintenance for a CACHED memory object (EL0 cannot run DC CIVAC on
 * Windows). INVALIDATE before the CPU reads what the GPU wrote, CLEAN after
 * the CPU wrote and before the GPU reads. Whole object. */
#define SWGPU_H3_SYNC_CLEAN      1u
#define SWGPU_H3_SYNC_INVALIDATE 2u
struct swgpu_h3_mem_sync {         /* in */
   uint32_t version;
   uint32_t handle;
   uint32_t op;                    /* SWGPU_H3_SYNC_* */
   uint32_t pad;
};
struct swgpu_h3_mem_export {       /* in/out */
   uint32_t version;
   uint32_t handle;                /* in: memory object of this handle */
   uint32_t token;                 /* out: same token every time for the same pages */
   uint32_t pad;
};

struct swgpu_h3_mem_import {       /* in/out */
   uint32_t version;
   uint32_t token;                 /* in */
   uint32_t handle;                /* out: new memory object of this handle */
   uint32_t flags;                 /* out: SWGPU_H3_MEM_* of the pages */
   uint64_t size;                  /* out: bytes */
   uint64_t cpu_ptr;               /* out: mapping in the caller */
};

struct swgpu_h3_share_meta {       /* in/out */
   uint32_t version;
   uint32_t token;
   uint32_t op;                    /* SWGPU_H3_META_SET / _GET */
   uint32_t size;                  /* SET: in, GET: out (0 = none set) */
   uint8_t data[SWGPU_H3_META_MAX];
};

struct swgpu_h3_exec_entry {
   uint64_t va;
   uint32_t size_dw;               /* dwords */
   uint32_t flags;
};
struct swgpu_h3_exec {             /* in; out: result, fence */
   uint32_t version;
   uint32_t ctx;
   uint32_t count;                 /* 0 = only advance the fence */
   uint32_t result;
   uint64_t fence;                 /* out: value the context reaches after this submit */
   struct swgpu_h3_exec_entry entries[SWGPU_H3_MAX_EXECS];
};

struct swgpu_h3_wait {             /* in; out: result, completed */
   uint32_t version;
   uint32_t ctx;
   uint64_t fence;
   uint32_t timeout_ms;            /* 0 = poll */
   uint32_t result;                /* 0, SWGPU_H3_STATUS_TIMEOUT, _LOST, _FAULTED */
   uint64_t completed;
};

#pragma pack(pop)

#endif
