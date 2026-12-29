/* vkreadback.inc - W7e (swrumd 0.17.0): read the presented back buffer through
 * cached memory.
 *
 * W7d measured the CPU present: 15-20 ms of ~17-22 ms went into reading the
 * DXVK staging texture. DXVK only maps HOST_COHERENT memory, which on NVK /
 * Tegra is write-combined (uncached) - CPU reads run at ~80 MB/s. NVK also has a
 * HOST_CACHED (non-coherent) type; with SWGPU_CACHED=all (set in DxInit) it is
 * a cached mapping that vkInvalidateMappedMemoryRanges keeps right (the W1 WSI
 * path). DXVK never picks that type, so only this file uses it.
 *
 * 0.67.0: per present N (ring of 2). Before, the program waited in every present until the GPU was done with the
 * frame it had just sent (the copy of the previous frame was queued behind it), and its thread swapped red and blue:
 * 85 of 168 ms in Human: Fall Flat. Now:
 *   D3D11: copy the back buffer into Copy[cur] (a DEFAULT texture we own), hand everything to the queue, and submit
 *          Cb[cur] right behind it (swap red and blue on the GPU: Copy -> Swz, then Swz -> Buf; recorded once).
 *   A thread waits for the fence and paints the window. The program goes on with its next frame; it only waits when
 *   two frames are not painted yet.
 * swrumd-paintsync.txt: the present waits until its own frame is painted (to compare).
 * Any failure turns this off for the device; CpuPresent then uses the W7d
 * staging textures. */

#define VK_NO_PROTOTYPES
#include <vulkan/vulkan_core.h>

typedef struct SWR_VKI_DEV SWR_VKI_DEV;
typedef struct SWR_VKI_SURF SWR_VKI_SURF;
typedef struct SWR_VKI_DEV_VTBL {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(SWR_VKI_DEV *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(SWR_VKI_DEV *);
    ULONG (STDMETHODCALLTYPE *Release)(SWR_VKI_DEV *);
    void (STDMETHODCALLTYPE *GetVulkanHandles)(SWR_VKI_DEV *, VkInstance *, VkPhysicalDevice *, VkDevice *);
    void (STDMETHODCALLTYPE *GetSubmissionQueue)(SWR_VKI_DEV *, VkQueue *, uint32_t *);
    void (STDMETHODCALLTYPE *TransitionSurfaceLayout)(SWR_VKI_DEV *, SWR_VKI_SURF *, const VkImageSubresourceRange *,
                                                      VkImageLayout, VkImageLayout);
    void (STDMETHODCALLTYPE *FlushRenderingCommands)(SWR_VKI_DEV *);
    void (STDMETHODCALLTYPE *LockSubmissionQueue)(SWR_VKI_DEV *);
    void (STDMETHODCALLTYPE *ReleaseSubmissionQueue)(SWR_VKI_DEV *);
} SWR_VKI_DEV_VTBL;
struct SWR_VKI_DEV { const SWR_VKI_DEV_VTBL *v; };
typedef struct SWR_VKI_SURF_VTBL {
    HRESULT (STDMETHODCALLTYPE *QueryInterface)(SWR_VKI_SURF *, REFIID, void **);
    ULONG (STDMETHODCALLTYPE *AddRef)(SWR_VKI_SURF *);
    ULONG (STDMETHODCALLTYPE *Release)(SWR_VKI_SURF *);
    HRESULT (STDMETHODCALLTYPE *GetDevice)(SWR_VKI_SURF *, SWR_VKI_DEV **);
    HRESULT (STDMETHODCALLTYPE *GetVulkanImageInfo)(SWR_VKI_SURF *, VkImage *, VkImageLayout *, VkImageCreateInfo *);
} SWR_VKI_SURF_VTBL;
struct SWR_VKI_SURF { const SWR_VKI_SURF_VTBL *v; };

static const GUID IID_SwrVkInteropDevice = { 0xe2ef5fa5, 0xdc21, 0x4af7, { 0x90, 0xc4, 0xf6, 0x7e, 0xf6, 0xa0, 0x93, 0x23 } };
static const GUID IID_SwrVkInteropSurface = { 0x5546cf8c, 0x77e7, 0x4341, { 0xb0, 0x5d, 0x8d, 0x4d, 0x50, 0x00, 0xe7, 0x7d } };

typedef struct SWR_VKRB {
    int State;                      /* 0 not set up, 1 ready, -1 off */
    SWR_VKI_DEV *Interop;
    VkInstance Inst;
    VkPhysicalDevice Phys;
    VkDevice Dev;
    VkQueue Queue;
    uint32_t Family;
    PFN_vkGetDeviceProcAddr GetDeviceProcAddr;
    PFN_vkCreateCommandPool CreateCommandPool;
    PFN_vkDestroyCommandPool DestroyCommandPool;
    PFN_vkAllocateCommandBuffers AllocateCommandBuffers;
    PFN_vkBeginCommandBuffer BeginCommandBuffer;
    PFN_vkEndCommandBuffer EndCommandBuffer;
    PFN_vkCmdPipelineBarrier CmdPipelineBarrier;
    PFN_vkCmdCopyImageToBuffer CmdCopyImageToBuffer;
    PFN_vkCmdBlitImage CmdBlitImage;
    PFN_vkCreateFence CreateFence;
    PFN_vkDestroyFence DestroyFence;
    PFN_vkResetFences ResetFences;
    PFN_vkWaitForFences WaitForFences;
    PFN_vkQueueSubmit QueueSubmit;
    PFN_vkCreateBuffer CreateBuffer;
    PFN_vkDestroyBuffer DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkAllocateMemory AllocateMemory;
    PFN_vkFreeMemory FreeMemory;
    PFN_vkBindBufferMemory BindBufferMemory;
    PFN_vkMapMemory MapMemory;
    PFN_vkInvalidateMappedMemoryRanges InvalidateMappedMemoryRanges;
    PFN_vkQueueWaitIdle QueueWaitIdle;
    VkCommandPool Pool;
    /* per size */
    UINT W, H, Fmt, Frames;
    BOOL Coherent;
    ID3D11Texture2D *Copy[2];
    ID3D11Texture2D *Swz[2];        /* 0.67.0: BGRA8, NULL = Copy already is */
    /* 0.67.0: the thread that paints */
    HANDLE Thread, Work, Done[2];   /* Done: that place of the ring is free */
    volatile LONG Stop, Bad;
    UINT Tail;                      /* next place to paint */
    HWND Wnd[2];
    LARGE_INTEGER Last;             /* sums since the last log line, ms */
    double Sync, Rec, Lock, Full, Gpu, Paint;
    volatile LONG Painted;
    VkCommandBuffer Cb[2];
    VkFence Fence[2];
    VkBuffer Buf[2];
    VkDeviceMemory Mem[2];
    void *Map[2];
} SWR_VKRB;

#define VKRB_FN(x, name) (*(PFN_vkVoidFunction *)&(x) = v->GetDeviceProcAddr(v->Dev, name))

/* all frames handed over are painted (or the thread is gone: at the end of a process Windows ends it first) */
static void VkrbIdle(SWR_VKRB *v)
{
    int i;
    for (i = 0; i < 2; i++) {
        HANDLE h[2] = { v->Done[i], v->Thread };
        if (h[0] && h[1]) WaitForMultipleObjects(2, h, FALSE, 5000);
    }
}

static void VkrbFreeSize(SWR_VKRB *v)
{
    int i;
    VkrbIdle(v);
    v->Tail = 0;
    if (v->Queue && v->QueueWaitIdle && v->Interop) {
        v->Interop->v->LockSubmissionQueue(v->Interop);
        v->QueueWaitIdle(v->Queue);
        v->Interop->v->ReleaseSubmissionQueue(v->Interop);
    }
    for (i = 0; i < 2; i++) {
        if (v->Fence[i]) v->DestroyFence(v->Dev, v->Fence[i], NULL);
        if (v->Buf[i]) v->DestroyBuffer(v->Dev, v->Buf[i], NULL);
        if (v->Mem[i]) v->FreeMemory(v->Dev, v->Mem[i], NULL);   /* unmaps */
        if (v->Copy[i]) ID3D11Texture2D_Release(v->Copy[i]);
        if (v->Swz[i]) ID3D11Texture2D_Release(v->Swz[i]);
        v->Fence[i] = VK_NULL_HANDLE; v->Buf[i] = VK_NULL_HANDLE; v->Mem[i] = VK_NULL_HANDLE; v->Map[i] = NULL;
        v->Copy[i] = NULL; v->Swz[i] = NULL; v->Cb[i] = VK_NULL_HANDLE;
    }
    if (v->Pool) v->DestroyCommandPool(v->Dev, v->Pool, NULL);   /* frees the command buffers */
    v->Pool = VK_NULL_HANDLE;
    v->W = v->H = v->Fmt = v->Frames = 0;
}

static void VkrbDestroy(SWR_VKRB *v)
{
    if (!v) return;
    if (v->Thread) {
        VkrbIdle(v);
        InterlockedExchange(&v->Stop, 1);
        ReleaseSemaphore(v->Work, 1, NULL);
        WaitForSingleObject(v->Thread, 3000);
        CloseHandle(v->Thread);
        v->Thread = NULL;
    }
    if (v->Copy[0]) VkrbFreeSize(v);
    if (v->Work) CloseHandle(v->Work);
    if (v->Done[0]) CloseHandle(v->Done[0]);
    if (v->Done[1]) CloseHandle(v->Done[1]);
    if (v->Interop) v->Interop->v->Release(v->Interop);
    free(v);
}

/* Device-level setup, once per SWR_DEV. */
static BOOL VkrbInit(SWR_DEV *d, SWR_VKRB *v)
{
    HMODULE vk = GetModuleHandleA("vulkan-1.dll");
    PFN_vkGetInstanceProcAddr gipa;
    HRESULT hr = ID3D11Device_QueryInterface(d->Dev, &IID_SwrVkInteropDevice, (void **)&v->Interop);
    if (FAILED(hr) || !v->Interop) { Log("dxgi: vulkan readback: no DXVK interop (0x%08lX)", (unsigned long)hr); return FALSE; }
    v->Interop->v->GetVulkanHandles(v->Interop, &v->Inst, &v->Phys, &v->Dev);
    v->Interop->v->GetSubmissionQueue(v->Interop, &v->Queue, &v->Family);
    gipa = vk ? (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(vk, "vkGetInstanceProcAddr") : NULL;
    if (!gipa || !v->Dev || !v->Queue) { Log("dxgi: vulkan readback: no loader / device / queue"); return FALSE; }
    v->GetDeviceProcAddr = (PFN_vkGetDeviceProcAddr)gipa(v->Inst, "vkGetDeviceProcAddr");
    if (!v->GetDeviceProcAddr) return FALSE;
    VKRB_FN(v->CreateCommandPool, "vkCreateCommandPool");
    VKRB_FN(v->DestroyCommandPool, "vkDestroyCommandPool");
    VKRB_FN(v->AllocateCommandBuffers, "vkAllocateCommandBuffers");
    VKRB_FN(v->BeginCommandBuffer, "vkBeginCommandBuffer");
    VKRB_FN(v->EndCommandBuffer, "vkEndCommandBuffer");
    VKRB_FN(v->CmdPipelineBarrier, "vkCmdPipelineBarrier");
    VKRB_FN(v->CmdCopyImageToBuffer, "vkCmdCopyImageToBuffer");
    VKRB_FN(v->CmdBlitImage, "vkCmdBlitImage");
    VKRB_FN(v->CreateFence, "vkCreateFence");
    VKRB_FN(v->DestroyFence, "vkDestroyFence");
    VKRB_FN(v->ResetFences, "vkResetFences");
    VKRB_FN(v->WaitForFences, "vkWaitForFences");
    VKRB_FN(v->QueueSubmit, "vkQueueSubmit");
    VKRB_FN(v->CreateBuffer, "vkCreateBuffer");
    VKRB_FN(v->DestroyBuffer, "vkDestroyBuffer");
    VKRB_FN(v->GetBufferMemoryRequirements, "vkGetBufferMemoryRequirements");
    VKRB_FN(v->AllocateMemory, "vkAllocateMemory");
    VKRB_FN(v->FreeMemory, "vkFreeMemory");
    VKRB_FN(v->BindBufferMemory, "vkBindBufferMemory");
    VKRB_FN(v->MapMemory, "vkMapMemory");
    VKRB_FN(v->InvalidateMappedMemoryRanges, "vkInvalidateMappedMemoryRanges");
    VKRB_FN(v->QueueWaitIdle, "vkQueueWaitIdle");
    if (!v->CreateCommandPool || !v->AllocateCommandBuffers || !v->CmdCopyImageToBuffer || !v->CmdBlitImage || !v->QueueSubmit || !v->MapMemory ||
        !v->InvalidateMappedMemoryRanges || !v->QueueWaitIdle || !v->WaitForFences) {
        Log("dxgi: vulkan readback: device functions missing");
        return FALSE;
    }
    {
        PFN_vkGetPhysicalDeviceMemoryProperties gmp =
            (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(v->Inst, "vkGetPhysicalDeviceMemoryProperties");
        if (!gmp) return FALSE;
        v->Coherent = TRUE;   /* decided per allocation below */
        (void)gmp;
    }
    Log("dxgi: vulkan readback: device %p queue %p family %u", (void *)v->Dev, (void *)v->Queue, v->Family);
    return TRUE;
}

static uint32_t VkrbPickType(SWR_VKRB *v, uint32_t bits, BOOL *coherent)
{
    PFN_vkGetInstanceProcAddr gipa =
        (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(GetModuleHandleA("vulkan-1.dll"), "vkGetInstanceProcAddr");
    PFN_vkGetPhysicalDeviceMemoryProperties gmp =
        (PFN_vkGetPhysicalDeviceMemoryProperties)gipa(v->Inst, "vkGetPhysicalDeviceMemoryProperties");
    VkPhysicalDeviceMemoryProperties mp;
    uint32_t i, best = UINT32_MAX;
    gmp(v->Phys, &mp);
    /* cached first, any host-visible type as a fallback */
    for (i = 0; i < mp.memoryTypeCount; i++) {
        VkMemoryPropertyFlags f = mp.memoryTypes[i].propertyFlags;
        if (!(bits & (1u << i)) || !(f & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)) continue;
        if (f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) { *coherent = !!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT); return i; }
        if (best == UINT32_MAX) { best = i; *coherent = !!(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT); }
    }
    return best;
}

/* Per-size setup: our copy textures, queries, buffers, recorded command buffers. */
static BOOL VkrbSetupSize(SWR_DEV *d, SWR_VKRB *v, const D3D11_TEXTURE2D_DESC *src)
{
    D3D11_TEXTURE2D_DESC td = *src;
    UINT srcFmt = (UINT)src->Format;
    BOOL bgra = srcFmt == 87 || srcFmt == 88 || srcFmt == 91 || srcFmt == 93;
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkResult vr;
    HRESULT hr;
    int i;
    VkDeviceSize size = (VkDeviceSize)src->Width * src->Height * 4;
    td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
    if (srcFmt == 29) td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;   /* the bytes as they are: no sRGB conversion in the blit */
    td.Usage = D3D11_USAGE_DEFAULT; td.BindFlags = D3D11_BIND_SHADER_RESOURCE; td.CPUAccessFlags = 0; td.MiscFlags = 0;
    pci.flags = 0;
    pci.queueFamilyIndex = v->Family;
    vr = v->CreateCommandPool(v->Dev, &pci, NULL, &v->Pool);
    if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: command pool %d", (int)vr); return FALSE; }
    cai.commandPool = v->Pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 2;
    vr = v->AllocateCommandBuffers(v->Dev, &cai, v->Cb);
    if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: command buffers %d", (int)vr); return FALSE; }
    for (i = 0; i < 2; i++) {
        SWR_VKI_SURF *s = NULL;
        VkImage img = VK_NULL_HANDLE, swz = VK_NULL_HANDLE, from;
        VkImageLayout lay = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageCreateInfo ici;
        VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
        VkMemoryRequirements mr;
        VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
        VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
        VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
        VkImageMemoryBarrier ib = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
        VkBufferMemoryBarrier bb = { VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER };
        VkBufferImageCopy rg;
        BOOL coh = TRUE;
        uint32_t type;

        hr = ID3D11Device_CreateTexture2D(d->Dev, &td, NULL, &v->Copy[i]);
        if (FAILED(hr)) { Log("dxgi: vulkan readback: copy texture 0x%08lX", (unsigned long)hr); return FALSE; }
        hr = ID3D11Texture2D_QueryInterface(v->Copy[i], &IID_SwrVkInteropSurface, (void **)&s);
        if (FAILED(hr) || !s) { Log("dxgi: vulkan readback: no interop surface 0x%08lX", (unsigned long)hr); return FALSE; }
        memset(&ici, 0, sizeof(ici));
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        hr = s->v->GetVulkanImageInfo(s, &img, &lay, &ici);
        s->v->Release(s);
        if (FAILED(hr) || !img) { Log("dxgi: vulkan readback: image info 0x%08lX", (unsigned long)hr); return FALSE; }
        from = img;
        if (!bgra) {
            D3D11_TEXTURE2D_DESC bd = td;
            VkImageLayout l2;
            bd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            bd.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
            hr = ID3D11Device_CreateTexture2D(d->Dev, &bd, NULL, &v->Swz[i]);
            if (SUCCEEDED(hr)) hr = ID3D11Texture2D_QueryInterface(v->Swz[i], &IID_SwrVkInteropSurface, (void **)&s);
            if (SUCCEEDED(hr)) {
                memset(&ici, 0, sizeof(ici));
                ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
                hr = s->v->GetVulkanImageInfo(s, &swz, &l2, &ici);
                s->v->Release(s);
            }
            if (FAILED(hr) || !swz) { Log("dxgi: vulkan readback: BGRA texture 0x%08lX", (unsigned long)hr); return FALSE; }
            from = swz;
        }

        bci.size = size;
        bci.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        vr = v->CreateBuffer(v->Dev, &bci, NULL, &v->Buf[i]);
        if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: buffer %d", (int)vr); return FALSE; }
        v->GetBufferMemoryRequirements(v->Dev, v->Buf[i], &mr);
        type = VkrbPickType(v, mr.memoryTypeBits, &coh);
        if (type == UINT32_MAX) { Log("dxgi: vulkan readback: no host-visible memory type"); return FALSE; }
        mai.allocationSize = mr.size;
        mai.memoryTypeIndex = type;
        vr = v->AllocateMemory(v->Dev, &mai, NULL, &v->Mem[i]);
        if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: memory %d", (int)vr); return FALSE; }
        vr = v->BindBufferMemory(v->Dev, v->Buf[i], v->Mem[i], 0);
        if (vr == VK_SUCCESS) vr = v->MapMemory(v->Dev, v->Mem[i], 0, VK_WHOLE_SIZE, 0, &v->Map[i]);
        if (vr != VK_SUCCESS || !v->Map[i]) { Log("dxgi: vulkan readback: bind/map %d", (int)vr); return FALSE; }
        v->Coherent = coh;
        vr = v->CreateFence(v->Dev, &fci, NULL, &v->Fence[i]);
        if (vr != VK_SUCCESS) return FALSE;

        /* recorded once: image (DXVK's layout) -> transfer src -> buffer -> back */
        bi.flags = 0;
        vr = v->BeginCommandBuffer(v->Cb[i], &bi);
        if (vr != VK_SUCCESS) return FALSE;
        ib.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
        ib.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        ib.oldLayout = lay;
        ib.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ib.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        ib.image = img;
        ib.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        ib.subresourceRange.levelCount = 1;
        ib.subresourceRange.layerCount = 1;
        v->CmdPipelineBarrier(v->Cb[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL,
                              1, &ib);
        if (swz) {
            VkImageMemoryBarrier sb = ib;
            VkImageBlit bl;
            sb.srcAccessMask = 0;
            sb.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            sb.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;       /* nothing else uses it: every frame starts new */
            sb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            sb.image = swz;
            v->CmdPipelineBarrier(v->Cb[i], VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &sb);
            memset(&bl, 0, sizeof(bl));
            bl.srcSubresource.aspectMask = bl.dstSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
            bl.srcSubresource.layerCount = bl.dstSubresource.layerCount = 1;
            bl.srcOffsets[1].x = bl.dstOffsets[1].x = (int32_t)src->Width;
            bl.srcOffsets[1].y = bl.dstOffsets[1].y = (int32_t)src->Height;
            bl.srcOffsets[1].z = bl.dstOffsets[1].z = 1;
            v->CmdBlitImage(v->Cb[i], img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, swz, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_NEAREST);
            sb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            sb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            sb.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            sb.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            v->CmdPipelineBarrier(v->Cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &sb);
        }
        memset(&rg, 0, sizeof(rg));
        rg.bufferRowLength = src->Width;
        rg.bufferImageHeight = src->Height;
        rg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rg.imageSubresource.layerCount = 1;
        rg.imageExtent.width = src->Width;
        rg.imageExtent.height = src->Height;
        rg.imageExtent.depth = 1;
        v->CmdCopyImageToBuffer(v->Cb[i], from, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v->Buf[i], 1, &rg);
        ib.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        ib.dstAccessMask = 0;
        ib.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        ib.newLayout = lay;
        bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        bb.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bb.buffer = v->Buf[i];
        bb.size = VK_WHOLE_SIZE;
        v->CmdPipelineBarrier(v->Cb[i], VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 1, &bb, 1, &ib);
        vr = v->EndCommandBuffer(v->Cb[i]);
        if (vr != VK_SUCCESS) return FALSE;
        Log("dxgi: vulkan readback: ring %d image %p layout %d -> buffer %llu bytes, memory type %u (%s)%s", i,
            (void *)img, (int)lay, (unsigned long long)size, type, coh ? "coherent" : "cached, invalidated", swz ? ", red and blue swapped by the GPU" : "");
    }
    v->W = src->Width; v->H = src->Height; v->Fmt = (UINT)src->Format; v->Frames = 0;
    return TRUE;
}

/* The DDI names no window; a cached DC, because the window's own one (CS_OWNDC) belongs to its thread. */
static void VkrbPaint(SWR_VKRB *v, HWND wnd, const void *bits)
{
    BITMAPINFO bi;
    RECT rc;
    HDC dc = GetDCEx(wnd, NULL, DCX_CACHE | DCX_CLIPSIBLINGS);
    if (!dc) return;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = (LONG)v->W;
    bi.bmiHeader.biHeight = -(LONG)v->H;   /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    if (GetClientRect(wnd, &rc)) {
        if ((UINT)rc.right == v->W && (UINT)rc.bottom == v->H) {
            SetDIBitsToDevice(dc, 0, 0, v->W, v->H, 0, 0, 0, v->H, bits, &bi, DIB_RGB_COLORS);
        } else {
            SetStretchBltMode(dc, COLORONCOLOR);
            StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, (int)v->W, (int)v->H, bits, &bi, DIB_RGB_COLORS, SRCCOPY);
        }
    }
    ReleaseDC(wnd, dc);
}

static DWORD WINAPI VkrbThread(LPVOID a)
{
    SWR_VKRB *v = (SWR_VKRB *)a;
    LARGE_INTEGER f, t0, t1, t2;
    QueryPerformanceFrequency(&f);
    for (;;) {
        UINT i;
        VkResult vr;
        WaitForSingleObject(v->Work, INFINITE);
        if (v->Stop) return 0;
        i = v->Tail & 1;
        v->Tail++;
        QueryPerformanceCounter(&t0);
        vr = v->WaitForFences(v->Dev, 1, &v->Fence[i], VK_TRUE, 5000000000ull);
        QueryPerformanceCounter(&t1);
        if (vr != VK_SUCCESS) {
            Log("dxgi: vulkan readback: fence %d, off", (int)vr);
            InterlockedExchange(&v->Bad, 1);
        } else {
            if (!v->Coherent) {
                VkMappedMemoryRange mr = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
                mr.memory = v->Mem[i];
                mr.size = VK_WHOLE_SIZE;
                v->InvalidateMappedMemoryRanges(v->Dev, 1, &mr);
            }
            VkrbPaint(v, v->Wnd[i], v->Map[i]);
        }
        QueryPerformanceCounter(&t2);
        v->Gpu += QpcMs(t0, t1, f);
        v->Paint += QpcMs(t1, t2, f);
        InterlockedIncrement(&v->Painted);
        SetEvent(v->Done[i]);
    }
}

static BOOL VkrbStart(SWR_VKRB *v)
{
    if (v->Thread) return TRUE;
    v->Work = CreateSemaphoreW(NULL, 0, 16, NULL);
    v->Done[0] = CreateEventW(NULL, TRUE, TRUE, NULL);
    v->Done[1] = CreateEventW(NULL, TRUE, TRUE, NULL);
    if (v->Work && v->Done[0] && v->Done[1]) v->Thread = CreateThread(NULL, 0, VkrbThread, v, 0, NULL);
    return v->Thread != NULL;
}

/* TRUE: this frame is on its way to the window. FALSE: use the staging textures. */
static BOOL VkrbShow(SWR_DEV *d, SWR_RES *r, UINT sub, HWND wnd, LONG n)
{
    static int sync = -1;
    SWR_VKRB *v = d->Vk;
    D3D11_TEXTURE2D_DESC td;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    LARGE_INTEGER f, t0, t1, t2, ta, tb;
    VkResult vr;
    UINT cur;
    if (!v) {
        v = d->Vk = (SWR_VKRB *)calloc(1, sizeof(SWR_VKRB));
        if (!v) return FALSE;
    }
    if (v->State < 0) return FALSE;
    if (sync < 0) {
        sync = TestFile("C:\\Users\\Public\\swrumd-paintsync.txt") != INVALID_FILE_ATTRIBUTES;
        Log("dxgi: window painted by %s (swrumd-paintsync.txt)", sync ? "the present itself (test)" : "a thread of its own");
    }
    if (v->State == 0) {
        if (!VkrbInit(d, v) || !VkrbStart(v)) { v->State = -1; return FALSE; }
        v->State = 1;
        QueryPerformanceCounter(&v->Last);
    }
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    if (!v->Copy[0] || v->W != td.Width || v->H != td.Height || v->Fmt != (UINT)td.Format) {
        VkrbFreeSize(v);
        if (!VkrbSetupSize(d, v, &td)) { VkrbFreeSize(v); v->State = -1; Log("dxgi: vulkan readback off, staging fallback"); return FALSE; }
    }
    cur = v->Frames & 1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    {
        HANDLE h[2] = { v->Done[cur], v->Thread };
        if (WaitForMultipleObjects(2, h, FALSE, 10000) != WAIT_OBJECT_0) InterlockedExchange(&v->Bad, 1);
    }
    if (v->Bad) { v->State = -1; Log("dxgi: vulkan readback off, staging fallback"); return FALSE; }
    QueryPerformanceCounter(&t1);
    if (td.SampleDesc.Count > 1) ID3D11DeviceContext_ResolveSubresource(d->Ctx, (ID3D11Resource *)v->Copy[cur], 0, r->Res, sub, td.Format);
    else ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)v->Copy[cur], 0, 0, 0, 0, r->Res, sub, NULL);
    v->Interop->v->FlushRenderingCommands(v->Interop);     /* recorded; LockSubmissionQueue waits until it is submitted */
    QueryPerformanceCounter(&ta);
    v->ResetFences(v->Dev, 1, &v->Fence[cur]);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &v->Cb[cur];
    v->Interop->v->LockSubmissionQueue(v->Interop);
    QueryPerformanceCounter(&tb);
    vr = v->QueueSubmit(v->Queue, 1, &si, v->Fence[cur]);
    v->Interop->v->ReleaseSubmissionQueue(v->Interop);
    if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: submit %d, off", (int)vr); v->State = -1; return FALSE; }
    v->Wnd[cur] = wnd;
    v->Frames++;
    ResetEvent(v->Done[cur]);
    ReleaseSemaphore(v->Work, 1, NULL);
    QueryPerformanceCounter(&t2);
    if (sync) VkrbIdle(v);
    v->Full += QpcMs(t0, t1, f);
    v->Sync += QpcMs(t1, t2, f);
    v->Rec += QpcMs(t1, ta, f);
    v->Lock += QpcMs(ta, tb, f);
    if (n % 100 == 0) {
        double k = v->Painted ? v->Painted : 1, ms = QpcMs(v->Last, t2, f);
        LogStat("dxgi: CPU present #%ld (vulkan, own thread): %.1f fps; program per frame: wait for a free place %.2f, hand over %.2f ms (record %.2f, earlier submits %.2f); thread: GPU wait %.2f, paint %.2f ms",
            n, ms > 0 ? 1000.0 * v->Painted / ms : 0.0, v->Full / k, v->Sync / k, v->Rec / k, v->Lock / k, v->Gpu / k, v->Paint / k);
        v->Full = v->Sync = v->Rec = v->Lock = v->Gpu = v->Paint = 0;
        InterlockedExchange(&v->Painted, 0);
        v->Last = t2;
    }
    return TRUE;
}
