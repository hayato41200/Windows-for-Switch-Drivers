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
 * Per present N (ring of 2, one frame of latency like W7d):
 *   D3D11: copy the back buffer into Copy[cur] (a DEFAULT texture we own),
 *          End(Query[cur]), Flush.
 *   Then the previous frame: wait for Query[rd] (DXVK's copy is done on the
 *   GPU), submit Cb[rd] (copy Copy[rd] -> Buf[rd], recorded once) on DXVK's
 *   queue under LockSubmissionQueue, wait for its fence, invalidate, read.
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
    ID3D11Query *Query[2];
    VkCommandBuffer Cb[2];
    VkFence Fence[2];
    VkBuffer Buf[2];
    VkDeviceMemory Mem[2];
    void *Map[2];
} SWR_VKRB;

#define VKRB_FN(x, name) (*(PFN_vkVoidFunction *)&(x) = v->GetDeviceProcAddr(v->Dev, name))

static void VkrbFreeSize(SWR_VKRB *v)
{
    int i;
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
        if (v->Query[i]) ID3D11Query_Release(v->Query[i]);
        v->Fence[i] = VK_NULL_HANDLE; v->Buf[i] = VK_NULL_HANDLE; v->Mem[i] = VK_NULL_HANDLE; v->Map[i] = NULL;
        v->Copy[i] = NULL; v->Query[i] = NULL; v->Cb[i] = VK_NULL_HANDLE;
    }
    if (v->Pool) v->DestroyCommandPool(v->Dev, v->Pool, NULL);   /* frees the command buffers */
    v->Pool = VK_NULL_HANDLE;
    v->W = v->H = v->Fmt = v->Frames = 0;
}

static void VkrbDestroy(SWR_VKRB *v)
{
    if (!v) return;
    if (v->State == 1) VkrbFreeSize(v);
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
    if (!v->CreateCommandPool || !v->AllocateCommandBuffers || !v->CmdCopyImageToBuffer || !v->QueueSubmit || !v->MapMemory ||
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
    D3D11_QUERY_DESC qd = { D3D11_QUERY_EVENT, 0 };
    VkCommandPoolCreateInfo pci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
    VkCommandBufferAllocateInfo cai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    VkResult vr;
    HRESULT hr;
    int i;
    VkDeviceSize size = (VkDeviceSize)src->Width * src->Height * 4;
    td.MipLevels = 1; td.ArraySize = 1; td.SampleDesc.Count = 1; td.SampleDesc.Quality = 0;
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
        VkImage img = VK_NULL_HANDLE;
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
        hr = ID3D11Device_CreateQuery(d->Dev, &qd, &v->Query[i]);
        if (FAILED(hr)) { Log("dxgi: vulkan readback: query 0x%08lX", (unsigned long)hr); return FALSE; }
        hr = ID3D11Texture2D_QueryInterface(v->Copy[i], &IID_SwrVkInteropSurface, (void **)&s);
        if (FAILED(hr) || !s) { Log("dxgi: vulkan readback: no interop surface 0x%08lX", (unsigned long)hr); return FALSE; }
        memset(&ici, 0, sizeof(ici));
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        hr = s->v->GetVulkanImageInfo(s, &img, &lay, &ici);
        s->v->Release(s);
        if (FAILED(hr) || !img) { Log("dxgi: vulkan readback: image info 0x%08lX", (unsigned long)hr); return FALSE; }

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
        memset(&rg, 0, sizeof(rg));
        rg.bufferRowLength = src->Width;
        rg.bufferImageHeight = src->Height;
        rg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        rg.imageSubresource.layerCount = 1;
        rg.imageExtent.width = src->Width;
        rg.imageExtent.height = src->Height;
        rg.imageExtent.depth = 1;
        v->CmdCopyImageToBuffer(v->Cb[i], img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, v->Buf[i], 1, &rg);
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
        Log("dxgi: vulkan readback: ring %d image %p layout %d -> buffer %llu bytes, memory type %u (%s)", i,
            (void *)img, (int)lay, (unsigned long long)size, type, coh ? "coherent" : "cached, invalidated");
    }
    v->W = src->Width; v->H = src->Height; v->Fmt = (UINT)src->Format; v->Frames = 0;
    return TRUE;
}

static void VkrbWaitQuery(SWR_DEV *d, ID3D11Query *q)
{
    BOOL done = FALSE;
    int spins = 0;
    while (ID3D11DeviceContext_GetData(d->Ctx, (ID3D11Asynchronous *)q, &done, sizeof(done), 0) != S_OK || !done) {
        if (++spins > 20000) { Log("dxgi: vulkan readback: query wait gave up"); break; }
        Sleep(0);
    }
}

/* Returns the pixels of the previous present (the first one returns its own),
 * tightly packed (pitch = width * 4), or FALSE to use the staging fallback. */
static BOOL VkrbRead(SWR_DEV *d, SWR_RES *r, UINT sub, const BYTE **pix, UINT *pitch, BOOL *prev)
{
    SWR_VKRB *v = d->Vk;
    D3D11_TEXTURE2D_DESC td;
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    VkResult vr;
    UINT cur, rd;
    if (!v) {
        v = d->Vk = (SWR_VKRB *)calloc(1, sizeof(SWR_VKRB));
        if (!v) return FALSE;
    }
    if (v->State < 0) return FALSE;
    if (v->State == 0) {
        if (!VkrbInit(d, v)) { v->State = -1; return FALSE; }
        v->State = 1;
    }
    ID3D11Texture2D_GetDesc((ID3D11Texture2D *)r->Res, &td);
    if (!v->Copy[0] || v->W != td.Width || v->H != td.Height || v->Fmt != (UINT)td.Format) {
        VkrbFreeSize(v);
        if (!VkrbSetupSize(d, v, &td)) { VkrbFreeSize(v); v->State = -1; Log("dxgi: vulkan readback off, staging fallback"); return FALSE; }
    }
    cur = v->Frames & 1;
    rd = v->Frames ? cur ^ 1 : cur;
    ID3D11DeviceContext_CopySubresourceRegion(d->Ctx, (ID3D11Resource *)v->Copy[cur], 0, 0, 0, 0, r->Res, sub, NULL);
    ID3D11DeviceContext_End(d->Ctx, (ID3D11Asynchronous *)v->Query[cur]);
    ID3D11DeviceContext_Flush(d->Ctx);
    v->Frames++;
    VkrbWaitQuery(d, v->Query[rd]);
    v->ResetFences(v->Dev, 1, &v->Fence[rd]);
    si.commandBufferCount = 1;
    si.pCommandBuffers = &v->Cb[rd];
    v->Interop->v->LockSubmissionQueue(v->Interop);
    vr = v->QueueSubmit(v->Queue, 1, &si, v->Fence[rd]);
    v->Interop->v->ReleaseSubmissionQueue(v->Interop);
    if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: submit %d, off", (int)vr); v->State = -1; return FALSE; }
    vr = v->WaitForFences(v->Dev, 1, &v->Fence[rd], VK_TRUE, 2000000000ull);
    if (vr != VK_SUCCESS) { Log("dxgi: vulkan readback: fence %d, off", (int)vr); v->State = -1; return FALSE; }
    if (!v->Coherent) {
        VkMappedMemoryRange mr = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE };
        mr.memory = v->Mem[rd];
        mr.offset = 0;
        mr.size = VK_WHOLE_SIZE;
        v->InvalidateMappedMemoryRanges(v->Dev, 1, &mr);
    }
    *pix = (const BYTE *)v->Map[rd];
    *pitch = v->W * 4;
    *prev = rd != cur;
    return TRUE;
}
