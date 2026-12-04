/*
 * vkh4: H4 first-work test for Mesa NVK on switchgpu (GM20B).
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

/* ---- triangle ---- */
static int test_triangle(const char *png_path)
{
   VkImageCreateInfo ii = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
   ii.imageType = VK_IMAGE_TYPE_2D;
   ii.format = VK_FORMAT_R8G8B8A8_UNORM;
   ii.extent.width = W;
   ii.extent.height = H;
   ii.extent.depth = 1;
   ii.mipLevels = 1;
   ii.arrayLayers = 1;
   ii.samples = VK_SAMPLE_COUNT_1_BIT;
   ii.tiling = VK_IMAGE_TILING_OPTIMAL;
   ii.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
   ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   VkImage img;
   CHECK(vkCreateImage(dev, &ii, NULL, &img));
   VkMemoryRequirements mr;
   vkGetImageMemoryRequirements(dev, img, &mr);
   uint32_t type;
   if (!find_mem(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &type) &&
       !find_mem(mr.memoryTypeBits, 0, &type)) {
      printf("H4: no memory type for the image\n");
      return 0;
   }
   VkMemoryAllocateInfo ai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
   ai.allocationSize = mr.size;
   ai.memoryTypeIndex = type;
   VkDeviceMemory imem;
   CHECK(vkAllocateMemory(dev, &ai, NULL, &imem));
   CHECK(vkBindImageMemory(dev, img, imem, 0));

   VkImageViewCreateInfo vi = { VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO };
   vi.image = img;
   vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
   vi.format = ii.format;
   vi.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
   vi.subresourceRange.levelCount = 1;
   vi.subresourceRange.layerCount = 1;
   VkImageView view;
   CHECK(vkCreateImageView(dev, &vi, NULL, &view));

   VkAttachmentDescription att = { 0 };
   att.format = ii.format;
   att.samples = VK_SAMPLE_COUNT_1_BIT;
   att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
   att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
   att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
   att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
   att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
   att.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
   VkAttachmentReference ref = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
   VkSubpassDescription sub = { 0 };
   sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
   sub.colorAttachmentCount = 1;
   sub.pColorAttachments = &ref;
   VkSubpassDependency dep = { 0 };
   dep.srcSubpass = 0;
   dep.dstSubpass = VK_SUBPASS_EXTERNAL;
   dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
   dep.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
   dep.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
   dep.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
   VkRenderPassCreateInfo rpi = { VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
   rpi.attachmentCount = 1;
   rpi.pAttachments = &att;
   rpi.subpassCount = 1;
   rpi.pSubpasses = &sub;
   rpi.dependencyCount = 1;
   rpi.pDependencies = &dep;
   VkRenderPass rp;
   CHECK(vkCreateRenderPass(dev, &rpi, NULL, &rp));

   VkFramebufferCreateInfo fbi = { VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
   fbi.renderPass = rp;
   fbi.attachmentCount = 1;
   fbi.pAttachments = &view;
   fbi.width = W;
   fbi.height = H;
   fbi.layers = 1;
   VkFramebuffer fb;
   CHECK(vkCreateFramebuffer(dev, &fbi, NULL, &fb));

   VkShaderModule vs, fs;
   if (!make_shader(vert_spv, sizeof(vert_spv), &vs) || !make_shader(frag_spv, sizeof(frag_spv), &fs))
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
   VkPipelineColorBlendAttachmentState cba = { 0 };
   cba.colorWriteMask = 0xF;
   VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
   cb.attachmentCount = 1;
   cb.pAttachments = &cba;
   VkPipelineLayoutCreateInfo pli = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
   VkPipelineLayout pl;
   CHECK(vkCreatePipelineLayout(dev, &pli, NULL, &pl));
   VkGraphicsPipelineCreateInfo gpi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
   gpi.stageCount = 2;
   gpi.pStages = st;
   gpi.pVertexInputState = &vin;
   gpi.pInputAssemblyState = &ia;
   gpi.pViewportState = &vps;
   gpi.pRasterizationState = &rs;
   gpi.pMultisampleState = &ms;
   gpi.pColorBlendState = &cb;
   gpi.layout = pl;
   gpi.renderPass = rp;
   VkPipeline pipe;
   double t0 = now_ms();
   CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &gpi, NULL, &pipe));
   printf("H4: graphics pipeline compiled (NAK) in %.1f ms\n", now_ms() - t0);

   VkBuffer rb;
   VkDeviceMemory rmem;
   uint8_t *pix;
   if (!make_buffer(W * H * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, &rb, &rmem, (void **)&pix))
      return 0;
   memset(pix, 0xCD, W * H * 4);

   VkCommandBuffer cmd;
   if (!begin_cmd(&cmd))
      return 0;
   VkClearValue clear;
   clear.color.float32[0] = 0.0f;
   clear.color.float32[1] = 0.0f;
   clear.color.float32[2] = 0.25f;
   clear.color.float32[3] = 1.0f;
   VkRenderPassBeginInfo rbi = { VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO };
   rbi.renderPass = rp;
   rbi.framebuffer = fb;
   rbi.renderArea = sc;
   rbi.clearValueCount = 1;
   rbi.pClearValues = &clear;
   vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
   vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
   vkCmdDraw(cmd, 3, 1, 0, 0);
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
   if (!submit_wait(cmd, "triangle draw + copy"))
      return 0;

   crc_init();
   if (write_png(png_path, pix, W, H))
      printf("H4: image written to %s\n", png_path);
   else
      printf("H4: could not write %s\n", png_path);

   /* Checks: corners = clear colour, near each vertex = that colour, inside sums to ~255. */
   struct { int x, y; const char *what; } pts[] = {
      { 3, 3, "corner (clear)" }, { 252, 3, "corner (clear)" }, { 128, 250, "below (clear)" },
      { 128, 36, "top (red)" }, { 220, 224, "right (green)" }, { 36, 224, "left (blue)" },
      { 128, 150, "middle (mix)" },
   };
   int ok = 1;
   for (unsigned i = 0; i < sizeof(pts) / sizeof(pts[0]); i++) {
      const uint8_t *p = pix + ((size_t)pts[i].y * W + pts[i].x) * 4;
      int r = p[0], g = p[1], b = p[2], a = p[3], good;
      switch (i) {
      case 0: case 1: case 2: good = r == 0 && g == 0 && b >= 62 && b <= 66 && a == 255; break;
      case 3: good = r > 180 && g < 60 && b < 60 && a == 255; break;
      case 4: good = g > 180 && r < 60 && b < 60 && a == 255; break;
      case 5: good = b > 180 && r < 60 && g < 60 && a == 255; break;
      default: good = r + g + b >= 250 && r + g + b <= 260 && r > 20 && g > 20 && b > 20 && a == 255; break;
      }
      printf("H4:   pixel (%3d,%3d) %-15s = %3d %3d %3d %3d  %s\n", pts[i].x, pts[i].y, pts[i].what, r, g, b, a,
             good ? "OK" : "WRONG");
      ok &= good;
   }
   uint32_t lit = 0;
   for (int i = 0; i < W * H; i++)
      if (pix[i * 4] || pix[i * 4 + 1] || pix[i * 4 + 2] != 64)
         lit++;
   printf("H4: triangle covers %u pixels (about %u expected)\n", lit, (unsigned)(0.5 * 0.8 * W * 0.8 * H));
   if (lit < 18000 || lit > 24000)
      ok = 0;
   return ok;
}

static int setup(void)
{
   VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
   app.pApplicationName = "vkh4";
   app.apiVersion = VK_API_VERSION_1_1;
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
   CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
   vkGetDeviceQueue(dev, qfam, 0, &queue);
   VkCommandPoolCreateInfo cpi = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
   cpi.queueFamilyIndex = qfam;
   CHECK(vkCreateCommandPool(dev, &cpi, NULL, &pool));
   printf("H4: device and queue ready (family %u)\n", qfam);
   return 1;
}

int main(int argc, char **argv)
{
   const char *png = argc > 1 ? argv[1] : "vkh4.png";
   setvbuf(stdout, NULL, _IONBF, 0);
   int ok = setup();
   int c = 0, t = 0;
   if (ok) {
      c = test_compute();
      printf("H4: compute %s\n", c ? "OK" : "FAILED");
      t = test_triangle(png);
      printf("H4: triangle %s\n", t ? "OK" : "FAILED");
   }
   if (dev) {
      vkDeviceWaitIdle(dev);
      vkDestroyDevice(dev, NULL); /* the rest is reclaimed with the process */
   }
   if (inst)
      vkDestroyInstance(inst, NULL);
   printf("H4 RESULT %s\n", ok && c && t ? "PASS" : "FAIL");
   return ok && c && t ? 0 : 1;
}
