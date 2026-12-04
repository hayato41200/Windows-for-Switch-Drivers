/*
 * vkh5: H5 feature isolation (shares its helpers with vkh4.c).
 *   1. compute: buf[i] = i * 3 + 7 over 4096 uints, read back and check
 *   2. triangle: 256x256 RGBA8 offscreen, red/green/blue triangle on dark blue,
 *      copied to a buffer, written as PNG and checked at a few pixels
 * Prints "H4 RESULT PASS" when both pass. Plain C, Vulkan 1.1, no WSI.
 * SPDX-License-Identifier: MIT
 */
#include <vulkan/vulkan.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#include "shaders.h" /* comp_spv, vert_spv, frag_spv (generated) */

#define W 256
#define H 256
#define N 4096
#define TIMEOUT_NS 10000000000ull

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkCommandPool pool;
static VkPhysicalDeviceMemoryProperties memprops;

static double now_ms(void)
{
   LARGE_INTEGER f, c;
   QueryPerformanceFrequency(&f);
   QueryPerformanceCounter(&c);
   return (double)c.QuadPart * 1000.0 / (double)f.QuadPart;
}

#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
   printf("H4: %s failed: VkResult %d (line %d)\n", #x, (int)r_, __LINE__); return 0; } } while (0)

static int find_mem(uint32_t bits, VkMemoryPropertyFlags want, uint32_t *out)
{
   for (uint32_t i = 0; i < memprops.memoryTypeCount; i++) {
      if ((bits & (1u << i)) && (memprops.memoryTypes[i].propertyFlags & want) == want) {
         *out = i;
         return 1;
      }
   }
   return 0;
}

static int make_buffer(VkDeviceSize size, VkBufferUsageFlags usage, VkBuffer *buf, VkDeviceMemory *mem, void **map)
{
   VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
   bi.size = size;
   bi.usage = usage;
   CHECK(vkCreateBuffer(dev, &bi, NULL, buf));
   VkMemoryRequirements mr;
   vkGetBufferMemoryRequirements(dev, *buf, &mr);
   uint32_t type;
   if (!find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &type)) {
      printf("H4: no host-visible coherent memory type\n");
      return 0;
   }
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
   ai.allocationSize = mr.size;
   ai.memoryTypeIndex = type;
   CHECK(vkAllocateMemory(dev, &ai, NULL, mem));
   CHECK(vkBindBufferMemory(dev, *buf, *mem, 0));
   CHECK(vkMapMemory(dev, *mem, 0, VK_WHOLE_SIZE, 0, map));
   return 1;
}

static int make_shader(const uint32_t *code, size_t size, VkShaderModule *mod)
{
   VkShaderModuleCreateInfo si = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
   si.codeSize = size;
   si.pCode = code;
   CHECK(vkCreateShaderModule(dev, &si, NULL, mod));
   return 1;
}

static int begin_cmd(VkCommandBuffer *cb)
{
   VkCommandBufferAllocateInfo ai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
   ai.commandPool = pool;
   ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
   ai.commandBufferCount = 1;
   CHECK(vkAllocateCommandBuffers(dev, &ai, cb));
   VkCommandBufferBeginInfo bi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
   bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
   CHECK(vkBeginCommandBuffer(*cb, &bi));
   return 1;
}

static int submit_wait(VkCommandBuffer cb, const char *what)
{
   CHECK(vkEndCommandBuffer(cb));
   VkFenceCreateInfo fi = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
   VkFence fence;
   CHECK(vkCreateFence(dev, &fi, NULL, &fence));
   VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO };
   si.commandBufferCount = 1;
   si.pCommandBuffers = &cb;
   double t0 = now_ms();
   CHECK(vkQueueSubmit(queue, 1, &si, fence));
   VkResult r = vkWaitForFences(dev, 1, &fence, VK_TRUE, TIMEOUT_NS);
   double t1 = now_ms();
   vkDestroyFence(dev, fence, NULL);
   if (r != VK_SUCCESS) {
      printf("H4: %s: vkWaitForFences returned %d after %.0f ms\n", what, (int)r, t1 - t0);
      return 0;
   }
   printf("H4: %s: GPU done in %.2f ms\n", what, t1 - t0);
   return 1;
}

/* ---- compute ---- */
static int test_compute(void)
{
   VkBuffer buf;
   VkDeviceMemory mem;
   uint32_t *data;
   if (!make_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &buf, &mem, (void **)&data))
      return 0;
   for (uint32_t i = 0; i < N; i++)
      data[i] = 0xDEADBEEF;

   VkDescriptorSetLayoutBinding b = { 0 };
   b.binding = 0;
   b.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   b.descriptorCount = 1;
   b.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
   VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
   dli.bindingCount = 1;
   dli.pBindings = &b;
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
   pli.setLayoutCount = 1;
   pli.pSetLayouts = &dsl;
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));

   VkShaderModule mod;
   if (!make_shader(comp_spv, sizeof(comp_spv), &mod))
      return 0;
   VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
   ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   ci.stage.module = mod;
   ci.stage.pName = "main";
   ci.layout = pl;
   VkPipeline pipe;
   double t0 = now_ms();
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipe));
   printf("H4: compute pipeline compiled (NAK) in %.1f ms\n", now_ms() - t0);

   VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
   dpi.maxSets = 1;
   dpi.poolSizeCount = 1;
   dpi.pPoolSizes = &ps;
   VkDescriptorPool dp;
   CHECK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
   dai.descriptorPool = dp;
   dai.descriptorSetCount = 1;
   dai.pSetLayouts = &dsl;
   VkDescriptorSet ds;
   CHECK(vkAllocateDescriptorSets(dev, &dai, &ds));
   VkDescriptorBufferInfo dbi = { buf, 0, VK_WHOLE_SIZE };
   VkWriteDescriptorSet wr = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
   wr.dstSet = ds;
   wr.descriptorCount = 1;
   wr.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   wr.pBufferInfo = &dbi;
   vkUpdateDescriptorSets(dev, 1, &wr, 0, NULL);

   VkCommandBuffer cb;
   if (!begin_cmd(&cb))
      return 0;
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
   vkCmdDispatch(cb, N / 64, 1, 1);
   VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
   mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
   if (!submit_wait(cb, "compute dispatch"))
      return 0;

   uint32_t bad = 0, first = N;
   for (uint32_t i = 0; i < N; i++) {
      if (data[i] != i * 3 + 7) {
         if (first == N)
            first = i;
         bad++;
      }
   }
   if (bad) {
      printf("H4: compute: %u of %u values wrong, first at %u: 0x%08X (want 0x%08X)\n",
             bad, N, first, data[first], first * 3 + 7);
      return 0;
   }
   printf("H4: compute: %u of %u values correct (buf[i] = i*3+7)\n", N, N);
   return 1;
}

/* ---- PNG (stored deflate, no compression) ---- */
static uint32_t crc_table[256];
static void crc_init(void)
{
   for (uint32_t n = 0; n < 256; n++) {
      uint32_t c = n;
      for (int k = 0; k < 8; k++)
         c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
      crc_table[n] = c;
   }
}
static uint32_t crc_update(uint32_t c, const uint8_t *p, size_t n)
{
   while (n--)
      c = crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
   return c;
}
static void put32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v;
}
static void chunk(FILE *f, const char *type, const uint8_t *data, uint32_t len)
{
   uint8_t hdr[8];
   put32(hdr, len);
   memcpy(hdr + 4, type, 4);
   fwrite(hdr, 1, 8, f);
   if (len)
      fwrite(data, 1, len, f);
   uint32_t c = crc_update(0xFFFFFFFFu, hdr + 4, 4);
   c = crc_update(c, data, len) ^ 0xFFFFFFFFu;
   uint8_t t[4];
   put32(t, c);
   fwrite(t, 1, 4, f);
}
static int write_png(const char *path, const uint8_t *rgba, int w, int h)
{
   FILE *f = fopen(path, "wb");
   if (!f)
      return 0;
   static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
   fwrite(sig, 1, 8, f);
   uint8_t ihdr[13];
   put32(ihdr, w);
   put32(ihdr + 4, h);
   ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = 0; ihdr[11] = 0; ihdr[12] = 0;
   chunk(f, "IHDR", ihdr, 13);
   size_t raw_len = (size_t)h * (1 + w * 4);
   uint8_t *raw = malloc(raw_len);
   for (int y = 0; y < h; y++) {
      raw[y * (1 + w * 4)] = 0;
      memcpy(raw + y * (1 + w * 4) + 1, rgba + (size_t)y * w * 4, w * 4);
   }
   size_t blocks = (raw_len + 65534) / 65535;
   size_t z_len = 2 + raw_len + blocks * 5 + 4;
   uint8_t *z = malloc(z_len), *p = z;
   *p++ = 0x78; *p++ = 0x01;
   uint32_t a = 1, b = 0;
   for (size_t off = 0; off < raw_len;) {
      size_t n = raw_len - off > 65535 ? 65535 : raw_len - off;
      *p++ = (off + n == raw_len) ? 1 : 0;
      *p++ = (uint8_t)n; *p++ = (uint8_t)(n >> 8);
      *p++ = (uint8_t)~n; *p++ = (uint8_t)(~n >> 8);
      memcpy(p, raw + off, n);
      for (size_t i = 0; i < n; i++) {
         a = (a + raw[off + i]) % 65521;
         b = (b + a) % 65521;
      }
      p += n;
      off += n;
   }
   put32(p, (b << 16) | a);
   p += 4;
   chunk(f, "IDAT", z, (uint32_t)(p - z));
   chunk(f, "IEND", NULL, 0);
   fclose(f);
   free(raw);
   free(z);
   return 1;
}

/* ---- triangle ---- */static int setup(void)
{
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
   app.pApplicationName = "vkh4";
   app.apiVersion = VK_API_VERSION_1_2;
   VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
   ici.pApplicationInfo = &app;
   CHECK(vkCreateInstance(&ici, NULL, &inst));
   uint32_t n = 0;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, NULL));
   if (n == 0) {
      printf("H4: no Vulkan device\n");
      return 0;
   }
   VkPhysicalDevice pds[8];
   if (n > 8)
      n = 8;
   CHECK(vkEnumeratePhysicalDevices(inst, &n, pds));
   pd = pds[0];
   VkPhysicalDeviceProperties props;
   vkGetPhysicalDeviceProperties(pd, &props);
   printf("H4: device \"%s\", API %u.%u.%u, driver 0x%08X\n", props.deviceName, VK_API_VERSION_MAJOR(props.apiVersion),
          VK_API_VERSION_MINOR(props.apiVersion), VK_API_VERSION_PATCH(props.apiVersion), props.driverVersion);
   vkGetPhysicalDeviceMemoryProperties(pd, &memprops);

   uint32_t qn = 0;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, NULL);
   VkQueueFamilyProperties qp[8];
   if (qn > 8)
      qn = 8;
   vkGetPhysicalDeviceQueueFamilyProperties(pd, &qn, qp);
   qfam = UINT32_MAX;
   for (uint32_t i = 0; i < qn; i++) {
      if ((qp[i].queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) == (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT)) {
         qfam = i;
         break;
      }
   }
   if (qfam == UINT32_MAX) {
      printf("H4: no graphics+compute queue\n");
      return 0;
   }
   float prio = 1.0f;
   VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
   qci.queueFamilyIndex = qfam;
   qci.queueCount = 1;
   qci.pQueuePriorities = &prio;
   VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
   dci.queueCreateInfoCount = 1;
   dci.pQueueCreateInfos = &qci;
   VkPhysicalDeviceVulkan12Features f12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
   VkPhysicalDeviceFeatures2 f2 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12 };
   vkGetPhysicalDeviceFeatures2(pd, &f2);
   VkPhysicalDeviceVulkan12Features want12 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES };
   want12.bufferDeviceAddress = f12.bufferDeviceAddress;
   VkPhysicalDeviceVulkan11Features want11 = { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES };
   want11.shaderDrawParameters = VK_TRUE;
   want12.pNext = &want11;
   dci.pNext = &want12;
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   vkGetDeviceQueue(dev, qfam, 0, &queue);
   VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
   cpi.queueFamilyIndex = qfam;
   CHECK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
   printf("H4: device and queue ready (family %u)\n", qfam);
   return 1;
}

/* ---- H5 feature isolation: the triangle with one vkcube feature at a time ---- */

#define F_DEPTH   1u   /* D16 depth attachment, clear 1.0, test LESS */
#define F_TEXTURE 2u   /* fragment samples a linear 2x2 texture (all green) */
#define F_UBO     4u   /* vertex shader adds a vec4 from a uniform buffer */
#define F_BARRIER 8u   /* layout barrier as the first command (like vkcube) */
#define F_PUSH    16u  /* vertex shader adds a vec4 push constant (root table CB0) */
#define F_BDA     64u  /* vertex shader adds a vec4 read through a buffer device address (push constant) */
#define F_BDA2   128u  /* pointer chase: push -> P, *P = Q, *Q = vec4 (like a descriptor load) */
#define F_BI     256u  /* vertex shader adds BaseInstance (root CB0+0x4, DRAW macro); drawn with firstInstance 5 */
#define F_DYN     32u  /* with F_UBO: UNIFORM_BUFFER_DYNAMIC (descriptor lives in the root table) */

static uint32_t g_bda_off;
static int g_bda_ro;          /* use vert_bda3 (NonWritable -> constant loads) */   /* byte offset of the vec4 inside the BDA buffer */

static void teardown(void)
{
   if (dev) {
      vkDeviceWaitIdle(dev);
      vkDestroyDevice(dev, NULL);   /* children are reclaimed with the device */
      dev = VK_NULL_HANDLE;
   }
   if (inst) {
      vkDestroyInstance(inst, NULL);
      inst = VK_NULL_HANDLE;
   }
}

static int test_variant(const char *name, unsigned flags, const char *png_path)
{
   printf("H5: --- %s ---\n", name);
   const VkFormat cfmt = VK_FORMAT_R8G8B8A8_UNORM, dfmt = VK_FORMAT_D16_UNORM;

   /* colour target */
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = cfmt;
   ii.extent.width = W;
   ii.extent.height = H;
   ii.extent.depth = 1;
   ii.mipLevels = 1;
   ii.arrayLayers = 1;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.tiling = VK_IMAGE_TILING_OPTIMAL;
   ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   VkImage img;
   CHECK(vkCreateImage(dev, &ii, NULL, &img));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, img, &mr);
   uint32_t type = 0;
   if (!find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type))
      find_mem(mr.memoryTypeBits, 0, &type);
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
   ai.allocationSize = mr.size;
   ai.memoryTypeIndex = type;
   VkDeviceMemory imem;
   CHECK(vkAllocateMemory(dev, &ai, NULL, &imem));
   CHECK(vkBindImageMemory(dev, img, imem, 0));
   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
   vi.image = img;
   vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vi.format = cfmt;
   vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = 1;
   VkImageView views[2];
   CHECK(vkCreateImageView(dev, &vi, NULL, &views[0]));

   /* depth target */
   VkImage dimg = VK_NULL_HANDLE;
   if (flags & F_DEPTH) {
      VkImageCreateInfo di = ii;
      di.format = dfmt;
      di.usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
      CHECK(vkCreateImage(dev, &di, NULL, &dimg));
      vkGetImageMemoryRequirements(dev, dimg, &mr);
      if (!find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type))
         find_mem(mr.memoryTypeBits, 0, &type);
      ai.allocationSize = mr.size;
      ai.memoryTypeIndex = type;
      VkDeviceMemory dmem;
      CHECK(vkAllocateMemory(dev, &ai, NULL, &dmem));
      CHECK(vkBindImageMemory(dev, dimg, dmem, 0));
      VkImageViewCreateInfo dv = vi;
      dv.image = dimg;
      dv.format = dfmt;
      dv.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
      CHECK(vkCreateImageView(dev, &dv, NULL, &views[1]));
   }

   /* texture: linear 2x2, host written, like vkcube's linear path */
   VkImage timg = VK_NULL_HANDLE;
   VkImageView tview = VK_NULL_HANDLE;
   VkSampler sampler = VK_NULL_HANDLE;
   if (flags & F_TEXTURE) {
      VkImageCreateInfo ti = ii;
      ti.extent.width = 2;
      ti.extent.height = 2;
      ti.tiling = VK_IMAGE_TILING_LINEAR;
      ti.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
      ti.initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
      CHECK(vkCreateImage(dev, &ti, NULL, &timg));
      vkGetImageMemoryRequirements(dev, timg, &mr);
      if (!find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &type)) {
         printf("H5: no host-visible memory for a linear texture\n");
         return 0;
      }
      ai.allocationSize = mr.size;
      ai.memoryTypeIndex = type;
      VkDeviceMemory tmem;
      CHECK(vkAllocateMemory(dev, &ai, NULL, &tmem));
      CHECK(vkBindImageMemory(dev, timg, tmem, 0));
      VkImageSubresource sub = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0 };
      VkSubresourceLayout lay;
      vkGetImageSubresourceLayout(dev, timg, &sub, &lay);
      uint8_t *tp;
      CHECK(vkMapMemory(dev, tmem, 0, VK_WHOLE_SIZE, 0, (void **)&tp));
      for (int y = 0; y < 2; y++)
         for (int x = 0; x < 2; x++) {
            uint8_t *p = tp + lay.offset + y * lay.rowPitch + x * 4;
            p[0] = 0; p[1] = 255; p[2] = 0; p[3] = 255;
         }
      vkUnmapMemory(dev, tmem);
      VkImageViewCreateInfo tv = vi;
      tv.image = timg;
      CHECK(vkCreateImageView(dev, &tv, NULL, &tview));
      VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
      si.magFilter = VK_FILTER_NEAREST;
      si.minFilter = VK_FILTER_NEAREST;
      si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
      si.maxLod = 0.0f;
      CHECK(vkCreateSampler(dev, &si, NULL, &sampler));
   }

   /* uniform buffer: vec4 offset (0,0,0,0) so the picture stays the same */
   VkBuffer ubuf = VK_NULL_HANDLE;
   if (flags & F_UBO) {
      VkDeviceMemory umem;
      float *up;
      if (!make_buffer(256, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, &ubuf, &umem, (void **)&up))
         return 0;
      up[0] = 5.0f;   /* moves the triangle off screen: proves the value was read */
      up[1] = up[2] = up[3] = 0.0f;
   }

   /* descriptors */
   VkDescriptorSetLayoutBinding binds[2];
   uint32_t nb = 0;
   memset(binds, 0, sizeof(binds));
   if (flags & F_TEXTURE) {
      binds[nb].binding = 0;
      binds[nb].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
      binds[nb].descriptorCount = 1;
      binds[nb].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
      nb++;
   }
   if (flags & F_UBO) {
      binds[nb].binding = 1;
      binds[nb].descriptorType = (flags & F_DYN) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
      binds[nb].descriptorCount = 1;
      binds[nb].stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
      nb++;
   }
   VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
   VkDescriptorSet ds = VK_NULL_HANDLE;
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
   if (nb) {
      VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
      dli.bindingCount = nb;
      dli.pBindings = binds;
      CHECK(vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
      VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1 },
                                     { (flags & F_DYN) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 } };
      VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
      dpi.maxSets = 1;
      dpi.poolSizeCount = 2;
      dpi.pPoolSizes = ps;
      VkDescriptorPool dp;
      CHECK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
      VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
      dai.descriptorPool = dp;
      dai.descriptorSetCount = 1;
      dai.pSetLayouts = &dsl;
      CHECK(vkAllocateDescriptorSets(dev, &dai, &ds));
      VkWriteDescriptorSet wr[2];
      memset(wr, 0, sizeof(wr));
      VkDescriptorImageInfo dii = { sampler, tview, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
      VkDescriptorBufferInfo dbi = { ubuf, 0, 256 };
      uint32_t nw = 0;
      if (flags & F_TEXTURE) {
         wr[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
         wr[nw].dstSet = ds;
         wr[nw].dstBinding = 0;
         wr[nw].descriptorCount = 1;
         wr[nw].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
         wr[nw].pImageInfo = &dii;
         nw++;
      }
      if (flags & F_UBO) {
         wr[nw].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
         wr[nw].dstSet = ds;
         wr[nw].dstBinding = 1;
         wr[nw].descriptorCount = 1;
         wr[nw].descriptorType = (flags & F_DYN) ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
         wr[nw].pBufferInfo = &dbi;
         nw++;
      }
      vkUpdateDescriptorSets(dev, nw, wr, 0, NULL);
      pli.setLayoutCount = 1;
      pli.pSetLayouts = &dsl;
   }
   VkPushConstantRange pcr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
   uint64_t bda = 0;
   if (flags & (F_BDA | F_BDA2)) {
      VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      bci.size = 8192;
      bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
      VkBuffer bbuf;
      CHECK(vkCreateBuffer(dev, &bci, NULL, &bbuf));
      VkMemoryRequirements bmr;
      vkGetBufferMemoryRequirements(dev, bbuf, &bmr);
      uint32_t bt = 0;
      find_mem(bmr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &bt);
      VkMemoryAllocateFlagsInfo mfi = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
      mfi.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
      VkMemoryAllocateInfo bai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &mfi };
      bai.allocationSize = bmr.size;
      bai.memoryTypeIndex = bt;
      VkDeviceMemory bmem;
      CHECK(vkAllocateMemory(dev, &bai, NULL, &bmem));
      CHECK(vkBindBufferMemory(dev, bbuf, bmem, 0));
      float *bp;
      CHECK(vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, (void **)&bp));
      memset(bp, 0, 8192);
      bp += g_bda_off / 4;
      bp[0] = 5.0f; bp[1] = bp[2] = bp[3] = 0.0f;   /* moves the triangle off screen */
      VkBufferDeviceAddressInfo dai = { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
      dai.buffer = bbuf;
      bda = vkGetBufferDeviceAddress(dev, &dai) + g_bda_off;
      if (flags & F_BDA2) {
         /* P = base + 0xf00 holds Q = base + 0x1000, which holds the vec4 */
         uint64_t base = vkGetBufferDeviceAddress(dev, &dai);
         char *b0 = (char *)bp - g_bda_off;   /* bp was advanced by g_bda_off above */
         memset(b0, 0, 8192);
         uint64_t qa = base + 0x1000;
         memcpy(b0 + 0xf00, &qa, 8);
         float *v = (float *)(b0 + 0x1000);
         v[0] = 5.0f; v[1] = v[2] = v[3] = 0.0f;
         bda = base + 0xf00;
         printf("H5:   pointer P 0x%llx -> Q 0x%llx\n", (unsigned long long)bda, (unsigned long long)qa);
      }
      printf("H5:   buffer device address 0x%llx\n", (unsigned long long)bda);
   }
   if (flags & (F_PUSH | F_BDA | F_BDA2)) {
      pli.pushConstantRangeCount = 1;
      pli.pPushConstantRanges = &pcr;
   }
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));

   /* render pass */
   VkAttachmentDescription att[2];
   memset(att, 0, sizeof(att));
   att[0].format = cfmt;
   att[0].samples = VK_SAMPLE_COUNT_1_BIT;
   att[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   att[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   att[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   att[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   att[0].initialLayout = (flags & F_BARRIER) ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
   att[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   att[1] = att[0];
   att[1].format = dfmt;
   att[1].storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   att[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   att[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
   VkAttachmentReference cref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkAttachmentReference dref = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
   VkSubpassDescription sub = { 0 };
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sub.colorAttachmentCount = 1;
   sub.pColorAttachments = &cref;
   if (flags & F_DEPTH)
      sub.pDepthStencilAttachment = &dref;
   VkSubpassDependency dep = { 0 };
   dep.srcSubpass = 0;
   dep.dstSubpass = VK_SUBPASS_EXTERNAL;
   dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
   dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
   rpi.attachmentCount = (flags & F_DEPTH) ? 2 : 1;
   rpi.pAttachments = att;
   rpi.subpassCount = 1;
   rpi.pSubpasses = &sub;
   rpi.dependencyCount = 1;
   rpi.pDependencies = &dep;
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(dev, &rpi, NULL, &rp));
   VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
   fbi.renderPass = rp;
   fbi.attachmentCount = rpi.attachmentCount;
   fbi.pAttachments = views;
   fbi.width = W;
   fbi.height = H;
   fbi.layers = 1;
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(dev, &fbi, NULL, &fb));

   /* pipeline */
   VkShaderModule vs, fs;
   const uint32_t *vcode = (flags & F_BI) ? vert_bi_spv : (flags & F_UBO) ? vert_ubo_spv : (flags & F_PUSH) ? vert_pc_spv : (flags & F_BDA2) ? (g_bda_ro ? vert_bda3_spv : vert_bda2_spv) :
                           (flags & F_BDA) ? vert_bda_spv : vert_spv;
   const size_t vsize = (flags & F_BI) ? sizeof(vert_bi_spv) : (flags & F_UBO) ? sizeof(vert_ubo_spv) : (flags & F_PUSH) ? sizeof(vert_pc_spv) :
                        (flags & F_BDA2) ? (g_bda_ro ? sizeof(vert_bda3_spv) : sizeof(vert_bda2_spv)) : (flags & F_BDA) ? sizeof(vert_bda_spv) : sizeof(vert_spv);
   if (!make_shader(vcode, vsize, &vs) ||
       !make_shader((flags & F_TEXTURE) ? frag_tex_spv : frag_spv, (flags & F_TEXTURE) ? sizeof(frag_tex_spv) : sizeof(frag_spv), &fs))
      return 0;
   VkPipelineShaderStageCreateInfo st[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                             { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
   st[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
   st[0].module = vs;
   st[0].pName = "main";
   st[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
   st[1].module = fs;
   st[1].pName = "main";
   VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
   VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
   ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
   VkViewport vp = { 0, 0, W, H, 0, 1 };
   VkRect2D sc = { { 0, 0 }, { W, H } };
   VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
   vps.viewportCount = 1;
   vps.pViewports = &vp;
   vps.scissorCount = 1;
   vps.pScissors = &sc;
   VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
   rs.polygonMode = VK_POLYGON_MODE_FILL;
   rs.cullMode = VK_CULL_MODE_NONE;
   rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
   rs.lineWidth = 1.0f;
   VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
   ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
   VkPipelineDepthStencilStateCreateInfo dss = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
   dss.depthTestEnable = VK_TRUE;
   dss.depthWriteEnable = VK_TRUE;
   dss.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
   VkPipelineColorBlendAttachmentState cba = { 0 };
   cba.colorWriteMask = 0xF;
   VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
   cb.attachmentCount = 1;
   cb.pAttachments = &cba;
   VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
   gpi.stageCount = 2;
   gpi.pStages = st;
   gpi.pVertexInputState = &vin;
   gpi.pInputAssemblyState = &ia;
   gpi.pViewportState = &vps;
   gpi.pRasterizationState = &rs;
   gpi.pMultisampleState = &ms;
   gpi.pDepthStencilState = (flags & F_DEPTH) ? &dss : NULL;
   gpi.pColorBlendState = &cb;
   gpi.layout = pl;
   gpi.renderPass = rp;
   VkPipeline pipe;
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));

   VkBuffer rb;
   VkDeviceMemory rmem;
   uint8_t *pix;
   if (!make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb, &rmem, (void **)&pix))
      return 0;
   memset(pix, 0xCD, W * H * 4);

   VkCommandBuffer cmd;
   if (!begin_cmd(&cmd))
      return 0;
   if (flags & F_BARRIER) {
      /* vkcube starts each frame with UNDEFINED -> COLOR_ATTACHMENT */
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = 0;
      b.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      b.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = img;
      b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      b.subresourceRange.levelCount = 1;
      b.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           0, 0, NULL, 0, NULL, 1, &b);
   }
   if (flags & F_TEXTURE) {
      VkImageMemoryBarrier b = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
      b.srcAccessMask = VK_ACCESS_HOST_WRITE_BIT;
      b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
      b.oldLayout = VK_IMAGE_LAYOUT_PREINITIALIZED;
      b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
      b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      b.image = timg;
      b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
      b.subresourceRange.levelCount = 1;
      b.subresourceRange.layerCount = 1;
      vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                           0, 0, NULL, 0, NULL, 1, &b);
   }
   VkClearValue clear[2];
   clear[0].color.float32[0] = 0.0f;
   clear[0].color.float32[1] = 0.0f;
   clear[0].color.float32[2] = 0.25f;
   clear[0].color.float32[3] = 1.0f;
   clear[1].depthStencil.depth = 1.0f;
   clear[1].depthStencil.stencil = 0;
   VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
   rbi.renderPass = rp;
   rbi.framebuffer = fb;
   rbi.renderArea = sc;
   rbi.clearValueCount = rpi.attachmentCount;
   rbi.pClearValues = clear;
   vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   if (ds)
   {
      const uint32_t dyn_off = 0;
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &ds, (flags & F_DYN) ? 1 : 0, &dyn_off);
   }
   if (flags & (F_PUSH | F_BDA | F_BDA2)) {
      /* Moves the whole triangle off screen: the middle must stay clear.
       * If the shader read 0 from CB0 instead, the triangle would show. */
      const float push4[4] = { 5.0f, 0.0f, 0.0f, 0.0f };
      if (flags & (F_BDA | F_BDA2))
         vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 8, &bda);
      else
         vkCmdPushConstants(cmd, pl, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, push4);
   }
   vkCmdDraw(cmd, 3, 1, 0, (flags & F_BI) ? 5 : 0);
   vkCmdEndRenderPass(cmd);
   VkBufferImageCopy copy = { 0 };
   copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   copy.imageSubresource.layerCount = 1;
   copy.imageExtent.width = W;
   copy.imageExtent.height = H;
   copy.imageExtent.depth = 1;
   vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, rb, 1, &copy);
   VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
   mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
   if (!submit_wait(cmd, name))
      return 0;

   if (png_path) {
      crc_init();
      write_png(png_path, pix, W, H);
   }
   const uint8_t *c = pix + ((size_t)3 * W + 3) * 4;     /* corner: clear colour */
   const uint8_t *m = pix + ((size_t)150 * W + 128) * 4; /* middle of the triangle */
   int corner_ok = c[0] == 0 && c[1] == 0 && c[2] >= 62 && c[2] <= 66;
   int mid_ok = (flags & (F_PUSH | F_UBO | F_BDA | F_BDA2 | F_BI)) ? (m[0] == 0 && m[1] == 0 && m[2] >= 62 && m[2] <= 66) :
                (flags & F_TEXTURE) ? (m[0] < 10 && m[1] > 245 && m[2] < 10)
                                    : (m[0] + m[1] + m[2] >= 250 && m[0] + m[1] + m[2] <= 260 && m[0] > 20 && m[1] > 20 && m[2] > 20);
   printf("H5:   corner %3d %3d %3d %s, middle %3d %3d %3d %s\n", c[0], c[1], c[2], corner_ok ? "OK" : "WRONG",
          m[0], m[1], m[2], mid_ok ? "OK" : "WRONG");
   return corner_ok && mid_ok;
}

/* Compute: buf[i] = i*3 + k with k read from a UBO (constant load, LDG.CI on
 * SM50) or an SSBO (plain LDG). */
static int test_compute_read(const char *name, int use_ubo)
{
   printf("H5: --- %s ---\n", name);
   VkBuffer buf, src;
   VkDeviceMemory mem, smem;
   uint32_t *data, *sp;
   if (!make_buffer(N * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, &buf, &mem, (void **)&data) ||
       !make_buffer(256, use_ubo ? VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT : VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                    &src, &smem, (void **)&sp))
      return 0;
   for (uint32_t i = 0; i < N; i++)
      data[i] = 0xDEADBEEF;
   sp[0] = 7;
   const VkDescriptorType st = use_ubo ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
   VkDescriptorSetLayoutBinding b[2] = {
      { 0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
      { 1, st, 1, VK_SHADER_STAGE_COMPUTE_BIT, NULL },
   };
   VkDescriptorSetLayoutCreateInfo dli = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
   dli.bindingCount = 2;
   dli.pBindings = b;
   VkDescriptorSetLayout dsl;
   CHECK(vkCreateDescriptorSetLayout(dev, &dli, NULL, &dsl));
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
   pli.setLayoutCount = 1;
   pli.pSetLayouts = &dsl;
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));
   VkShaderModule mod;
   if (!make_shader(use_ubo ? comp_ubo_spv : comp_ssbo_spv, use_ubo ? sizeof(comp_ubo_spv) : sizeof(comp_ssbo_spv), &mod))
      return 0;
   VkComputePipelineCreateInfo ci = { VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
   ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
   ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
   ci.stage.module = mod;
   ci.stage.pName = "main";
   ci.layout = pl;
   VkPipeline pipe;
   CHECK(vkCreateComputePipelines(dev, VK_NULL_HANDLE, 1, &ci, NULL, &pipe));
   VkDescriptorPoolSize ps[2] = { { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2 }, { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1 } };
   VkDescriptorPoolCreateInfo dpi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
   dpi.maxSets = 1;
   dpi.poolSizeCount = 2;
   dpi.pPoolSizes = ps;
   VkDescriptorPool dp;
   CHECK(vkCreateDescriptorPool(dev, &dpi, NULL, &dp));
   VkDescriptorSetAllocateInfo dai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
   dai.descriptorPool = dp;
   dai.descriptorSetCount = 1;
   dai.pSetLayouts = &dsl;
   VkDescriptorSet ds;
   CHECK(vkAllocateDescriptorSets(dev, &dai, &ds));
   VkDescriptorBufferInfo bi[2] = { { buf, 0, VK_WHOLE_SIZE }, { src, 0, 256 } };
   VkWriteDescriptorSet wr[2];
   memset(wr, 0, sizeof(wr));
   for (int i = 0; i < 2; i++) {
      wr[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      wr[i].dstSet = ds;
      wr[i].dstBinding = i;
      wr[i].descriptorCount = 1;
      wr[i].descriptorType = i ? st : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      wr[i].pBufferInfo = &bi[i];
   }
   vkUpdateDescriptorSets(dev, 2, wr, 0, NULL);
   VkCommandBuffer cb;
   if (!begin_cmd(&cb))
      return 0;
   vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
   vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pl, 0, 1, &ds, 0, NULL);
   vkCmdDispatch(cb, N / 64, 1, 1);
   VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER };
   mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
   mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
   vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
   if (!submit_wait(cb, name))
      return 0;
   uint32_t bad = 0;
   for (uint32_t i = 0; i < N; i++)
      bad += data[i] != i * 3 + 7;
   printf("H5:   %u of %u values wrong (data[1] = 0x%08X)\n", bad, N, data[1]);
   return bad == 0;
}

/* W1: HOST_CACHED (non-coherent) memory. The GPU fills a 2 MB buffer with a
 * new value each round; the CPU has the old lines in its cache (it read
 * them), invalidates, and must see only the new value. Then the CPU writes,
 * flushes, the GPU copies into the first buffer, and the CPU checks again. */
static int test_cached(void)
{
   const VkDeviceSize size = 2u << 20;
   VkBuffer b[2];
   VkDeviceMemory m[2];
   uint32_t *p[2];
   uint32_t type = ~0u;
   for (uint32_t i = 0; i < memprops.memoryTypeCount; i++) {
      VkMemoryPropertyFlags f = memprops.memoryTypes[i].propertyFlags;
      if ((f & VK_MEMORY_PROPERTY_HOST_CACHED_BIT) && !(f & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) { type = i; break; }
   }
   if (type == ~0u) { printf("H5: no HOST_CACHED non-coherent memory type\n"); return 0; }
   for (int k = 0; k < 2; k++) {
      VkBufferCreateInfo bi = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
      bi.size = size;
      bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      CHECK(vkCreateBuffer(dev, &bi, NULL, &b[k]));
      VkMemoryRequirements mr;
      vkGetBufferMemoryRequirements(dev, b[k], &mr);
      VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
      ai.allocationSize = mr.size;
      ai.memoryTypeIndex = type;
      CHECK(vkAllocateMemory(dev, &ai, NULL, &m[k]));
      CHECK(vkBindBufferMemory(dev, b[k], m[k], 0));
      CHECK(vkMapMemory(dev, m[k], 0, VK_WHOLE_SIZE, 0, (void **)&p[k]));
   }
   const size_t n = size / 4;
   int bad = 0;
   double tinv = 0, tread = 0;
   for (int round = 0; round < 40; round++) {
      volatile uint32_t sum = 0;
      for (size_t i = 0; i < n; i += 16) sum += p[0][i];       /* old lines into the cache */
      uint32_t v = 0x1000u + round * 0x01010101u;
      VkCommandBuffer cb;
      if (!begin_cmd(&cb)) return 0;
      if (round & 1) {
         for (size_t i = 0; i < n; i++) p[1][i] = v ^ (uint32_t)i;
         VkMappedMemoryRange fr = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, m[1], 0, VK_WHOLE_SIZE };
         CHECK(vkFlushMappedMemoryRanges(dev, 1, &fr));
         VkBufferCopy c = { 0, 0, size };
         vkCmdCopyBuffer(cb, b[1], b[0], 1, &c);
      } else {
         vkCmdFillBuffer(cb, b[0], 0, size, v);
      }
      VkMemoryBarrier mb = { VK_STRUCTURE_TYPE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
      vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, NULL, 0, NULL);
      if (!submit_wait(cb, (round & 1) ? "cached: CPU write + GPU copy" : "cached: GPU fill")) return 0;
      vkFreeCommandBuffers(dev, pool, 1, &cb);
      double t0 = now_ms();
      VkMappedMemoryRange ir = { VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, NULL, m[0], 0, VK_WHOLE_SIZE };
      CHECK(vkInvalidateMappedMemoryRanges(dev, 1, &ir));
      double t1 = now_ms();
      size_t wrong = 0, first = 0;
      for (size_t i = 0; i < n; i++) {
         uint32_t want = (round & 1) ? (v ^ (uint32_t)i) : v;
         if (p[0][i] != want) { if (!wrong) first = i; wrong++; }
      }
      double t2 = now_ms();
      tinv += t1 - t0; tread += t2 - t1;
      if (wrong) {
         uint32_t seen = p[0][first];
         /* Late GPU writes or a stale line? Wait, invalidate again, recheck. */
         Sleep(2);
         CHECK(vkInvalidateMappedMemoryRanges(dev, 1, &ir));
         size_t wrong2 = 0;
         for (size_t i = 0; i < n; i++) {
            uint32_t want = (round & 1) ? (v ^ (uint32_t)i) : v;
            if (p[0][i] != want) wrong2++;
         }
         printf("H5: cached round %d (%s): %zu of %zu words wrong, first at byte 0x%zx, read 0x%08x want 0x%08x; "
                "after 2 ms + invalidate again: %zu wrong\n", round, (round & 1) ? "copy" : "fill", wrong, n, first * 4,
                seen, (round & 1) ? (v ^ (uint32_t)first) : v, wrong2);
         bad++;
      }
   }
   printf("H5: cached memory: %d of 40 rounds had wrong words\n", bad);
   printf("H5: cached memory: invalidate %.2f ms, read+check 2 MB %.2f ms (average)\n", tinv / 40, tread / 40);
   for (int k = 0; k < 2; k++) { vkDestroyBuffer(dev, b[k], NULL); vkFreeMemory(dev, m[k], NULL); }
   return !bad;
}

int main(int argc, char **argv)
{
   setvbuf(stdout, NULL, _IONBF, 0);
   if (argc > 1 && atoi(argv[1]) == 19) {
      int ok = setup() && test_cached();
      printf("H5: cached memory: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && atoi(argv[1]) == 18) {
      int ok = setup() && test_variant("BaseInstance 5 (root CB0+0x4)", F_BI, NULL);
      printf("H5: BaseInstance: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && (atoi(argv[1]) == 13 || atoi(argv[1]) == 14)) {
      g_bda_ro = atoi(argv[1]) == 14;
      printf("H5: pointer chase with %s loads\n", g_bda_ro ? "read-only (constant)" : "plain");
      int ok = setup() && test_variant("vertex pointer chase through buffer device addresses", F_BDA2, NULL);
      printf("H5: vertex pointer chase: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && (atoi(argv[1]) == 11 || atoi(argv[1]) == 12)) {
      g_bda_off = atoi(argv[1]) == 11 ? 0xf00 : 0x1f00;
      printf("H5: BDA pointer offset 0x%x\n", g_bda_off);
      int ok = setup() && test_variant("vertex buffer device address at an offset", F_BDA, NULL);
      printf("H5: vertex buffer device address at an offset: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && atoi(argv[1]) == 10) {
      int ok = setup() && test_variant("vertex buffer device address", F_BDA, NULL);
      printf("H5: vertex buffer device address: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && atoi(argv[1]) == 9) {
      int ok = setup() && test_variant("dynamic UBO", F_UBO | F_DYN, NULL);
      printf("H5: dynamic UBO: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && atoi(argv[1]) == 8) {
      int ok = setup() && test_variant("push constant", F_PUSH, NULL);
      printf("H5: push constant: %s\n", ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   if (argc > 1 && (atoi(argv[1]) == 6 || atoi(argv[1]) == 7)) {
      int ubo = atoi(argv[1]) == 6;
      const char *name = ubo ? "compute reads a UBO" : "compute reads an SSBO";
      int ok = setup() && test_compute_read(name, ubo);
      printf("H5: %s: %s\n", name, ok ? "OK" : "FAILED");
      teardown();
      printf("H5 RESULT %s (%d of 1 failed)\n", ok ? "PASS" : "FAIL", !ok);
      return ok ? 0 : 1;
   }
   static const struct { const char *name; unsigned flags; } tests[] = {
      { "plain triangle", 0 },
      { "barrier first", F_BARRIER },
      { "depth D16", F_DEPTH },
      { "uniform buffer", F_UBO },
      { "texture", F_TEXTURE },
      { "all (like vkcube)", F_BARRIER | F_DEPTH | F_UBO | F_TEXTURE },
   };
   const char *only = argc > 1 ? argv[1] : NULL;
   int failed = 0, run = 0;
   for (unsigned i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
      if (only && atoi(only) != (int)i)
         continue;
      int ok = setup() && test_variant(tests[i].name, tests[i].flags, NULL);
      printf("H5: %s: %s\n", tests[i].name, ok ? "OK" : "FAILED");
      failed += !ok;
      run++;
      teardown();
   }
   printf("H5 RESULT %s (%d of %d failed)\n", failed ? "FAIL" : "PASS", failed, run);
   return failed ? 1 : 0;
}
