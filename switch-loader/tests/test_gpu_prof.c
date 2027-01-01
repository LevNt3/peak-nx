/* gcc -std=gnu11 -O1 -fsanitize=undefined,address -Wall -I<vulkan headers> -Itests/stub test_gpu_prof.c -o t && ./t
 * Runs gpu_prof.c with a driver that does nothing but keep the queries, and reads the lines it writes: draws, triangles and
 * indirect draws per pass and per frame, the order of the hardware counters, and a pass nobody ended. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
static uint64_t clock_ns, times[64][4096];
static uint64_t slot(VkQueryPool p) { return (uint64_t)p; }
#define FN(name) static void name
static VkResult vkCreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *c, const void *a, VkRenderPass *o) { static uint64_t n = 0x1000; *o = (VkRenderPass)(n += 64); return 0; }
static VkResult vkCreateRenderPass2(VkDevice d, const VkRenderPassCreateInfo2 *c, const void *a, VkRenderPass *o) { return VK_SUCCESS; }
static VkResult vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *c, const void *a, VkQueryPool *o) { static uint64_t n; *o = (VkQueryPool)(++n); return 0; }
FN(vkResetQueryPool)(VkDevice d, VkQueryPool p, uint32_t f, uint32_t n) { memset(&times[slot(p)][f], 0, n * 8); }
FN(vkCmdWriteTimestamp)(VkCommandBuffer cb, VkPipelineStageFlagBits s, VkQueryPool p, uint32_t q) { times[slot(p)][q] = clock_ns += 1000000; }
FN(vkCmdBeginQuery)(VkCommandBuffer cb, VkQueryPool p, uint32_t q, VkQueryControlFlags f) { }
FN(vkCmdEndQuery)(VkCommandBuffer cb, VkQueryPool p, uint32_t q) { times[slot(p)][q] = 1; }
/* the counters come in the order of their bits: triangles in, vertices shaded, triangles after clipping, pixels shaded */
static VkResult vkGetQueryPoolResults(VkDevice d, VkQueryPool p, uint32_t f, uint32_t n, size_t sz, void *out, VkDeviceSize st, VkQueryResultFlags fl) {
  uint64_t *o = out;
  if (n == 2) { for (int i = 0; i < 2; i++) { o[2 * i] = times[slot(p)][f + i]; o[2 * i + 1] = o[2 * i] != 0; } return 0; }
  if (n > 2 || sz == 16) { for (uint32_t i = 0; i < n; i++) { o[2 * i] = (f + i) % 3 ? 50 : 0; o[2 * i + 1] = times[slot(p)][f + i] != 0; } return 0; }     /* occlusion: every third draw is hidden */
  if (sz != 40) { printf("counters asked for with %zu bytes\n", sz); exit(1); }
  const uint64_t v[5] = { 9000, 7000, 5000, 3000, times[slot(p)][f] }; memcpy(o, v, 40); return 0; }
FN(vkGetPhysicalDeviceProperties)(VkPhysicalDevice d, VkPhysicalDeviceProperties *p) { memset(p, 0, sizeof *p); p->limits.timestampPeriod = 1; }
FN(vkCmdBeginRenderPass)(VkCommandBuffer c, const VkRenderPassBeginInfo *b, VkSubpassContents s) { }
FN(vkCmdBeginRenderPass2)(VkCommandBuffer c, const VkRenderPassBeginInfo *b, const VkSubpassBeginInfo *s) { }
FN(vkCmdEndRenderPass)(VkCommandBuffer c) { }
FN(vkCmdEndRenderPass2)(VkCommandBuffer c, const VkSubpassEndInfo *e) { }
FN(vkCmdNextSubpass)(VkCommandBuffer c, VkSubpassContents s) { }
FN(vkCmdNextSubpass2)(VkCommandBuffer c, const VkSubpassBeginInfo *b, const VkSubpassEndInfo *e) { }
FN(vkCmdDraw)(VkCommandBuffer c, uint32_t a, uint32_t b, uint32_t d, uint32_t e) { }
FN(vkCmdDrawIndexed)(VkCommandBuffer c, uint32_t a, uint32_t b, uint32_t d, int32_t e, uint32_t f) { }
FN(vkCmdDrawIndirect)(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { }
FN(vkCmdDrawIndexedIndirect)(VkCommandBuffer c, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { }
FN(vkCmdDispatch)(VkCommandBuffer c, uint32_t x, uint32_t y, uint32_t z) { }
static VkResult vkQueueSubmit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { return 0; }
static VkResult vkWaitForFences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 a, uint64_t t) { return 0; }
static VkResult vkDeviceWaitIdle(VkDevice d) { return 0; }
static VkResult vkQueueWaitIdle(VkQueue q) { return 0; }
static VkResult vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const void *a, VkPipeline *o) { static uint64_t h = 0x9000; for (uint32_t k = 0; k < n; k++) o[k] = (VkPipeline)(h += 64); return 0; }
static VkResult vkCreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *c, const void *a, VkShaderModule *o) { static uint64_t h = 0x5000; *o = (VkShaderModule)(h += 64); return 0; }
FN(vkCmdBindPipeline)(VkCommandBuffer c, VkPipelineBindPoint b, VkPipeline p) { }
static VkResult vkCreateComputePipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *i, const void *a, VkPipeline *o) { return 0; }
static PFN_vkVoidFunction vkGetDeviceProcAddr(VkDevice d, const char *n) { return NULL; }
static char log_[1 << 16]; static size_t at_;
int debugPrintf(char *f, ...) { va_list v; va_start(v, f); at_ += (size_t)vsnprintf(log_ + at_, sizeof log_ - at_, f, v); va_end(v); return 0; }
#include "../source/gpu_prof.c"

static int bad;
static void want(const char *what) { if (!strstr(log_, what)) { printf("MISSING: %s\n", what); bad = 1; } }
int main(int argc, char **argv) {
  for (int level = 1; level <= 3; level++) {
    bp_gpu_profile = level; at_ = 0; log_[0] = 0; memset(g_f, 0, sizeof g_f); g_now = 0;
    gpu_device(NULL, (VkDevice)(uintptr_t)64);
    const VkAttachmentDescription a[2] = { { .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32, .samples = 1 }, { .format = VK_FORMAT_D32_SFLOAT, .samples = 1 } };
    const VkRenderPassCreateInfo ci = { .attachmentCount = 2, .pAttachments = a }, di = { .attachmentCount = 1, .pAttachments = a + 1 };
    VkRenderPass scene, shadow; p_CreateRenderPass(NULL, &ci, NULL, &scene); p_CreateRenderPass(NULL, &di, NULL, &shadow);
    const VkRenderPassBeginInfo s = { .renderPass = shadow, .renderArea = { { 0, 0 }, { 1536, 1536 } } }, m = { .renderPass = scene, .renderArea = { { 0, 0 }, { 640, 360 } } };
    VkPipeline water = 0, rock = 0;
    if (level == 3) {
      const uint32_t code[2][3] = { { 1, 2, 3 }, { 1, 2, 4 } }; VkShaderModule mod[2];
      for (int i = 0; i < 2; i++) p_Module(NULL, &(VkShaderModuleCreateInfo){ .codeSize = 12, .pCode = code[i] }, NULL, &mod[i]);
      const VkPipelineShaderStageCreateInfo st[2] = { { .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mod[0] }, { .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = mod[1] } };
      const VkPipelineColorBlendAttachmentState at = { .blendEnable = 1, .srcColorBlendFactor = 6, .dstColorBlendFactor = 7 };
      const VkPipelineColorBlendStateCreateInfo bl = { .attachmentCount = 1, .pAttachments = &at }; const VkPipelineDepthStencilStateCreateInfo ds = { .depthTestEnable = 1, .depthCompareOp = 6 };
      const VkGraphicsPipelineCreateInfo gp[2] = { { .stageCount = 1, .pStages = &st[0], .pColorBlendState = &bl, .pDepthStencilState = &ds }, { .stageCount = 1, .pStages = &st[1] } };
      VkPipeline two[2]; p_Pipelines(NULL, 0, 2, gp, NULL, two); water = two[0]; rock = two[1];
      p_BindPipeline(NULL, VK_PIPELINE_BIND_POINT_GRAPHICS, rock);
    }
    for (int f = 0; f < 300 + FRAMES; f++) {
      p_Begin(NULL, &s, 0); for (int i = 0; i < 4; i++) p_DrawIndexed(NULL, 3000, 2, 0, 0, 0); p_End(NULL);                /* 4 draws, 8 k triangles */
      p_Begin(NULL, &m, 0); if (rock) p_BindPipeline(NULL, VK_PIPELINE_BIND_POINT_GRAPHICS, rock); p_Draw(NULL, 6000, 1, 0, 0); for (int i = 0; i < 7; i++) p_DrawIndexedIndirect(NULL, 0, 0, 1, 20);
      p_Next(NULL, 0); if (water) p_BindPipeline(NULL, VK_PIPELINE_BIND_POINT_GRAPHICS, water); p_DrawIndexed(NULL, 9000, 1, 0, 0, 0); if (water) p_BindPipeline(NULL, VK_PIPELINE_BIND_POINT_COMPUTE, rock); p_DrawIndirect(NULL, 0, 0, 1, 16); p_End(NULL);
      p_Dispatch(NULL, 160, 90, 1);
      p_Draw(NULL, 3000, 1, 0, 0);                                                                                  /* outside of any pass: only in the total */
      gpu_frame();
      if (f == FRAMES - 1) gpu_mark("");                                                                            /* the first frames have no results yet */
    }
    p_Begin(NULL, &m, 0); p_Draw(NULL, 3000000, 1, 0, 0);                                                           /* never ended: must not show up */
    gpu_mark("made up");
    times[slot(g_f[g_now % FRAMES].pool)][1] = 0; gpu_under_way();                                                  /* as if the GPU had been lost in this pass */
    want("[fault] under way: picture -0, pass 0 of 1: 640 x 360 color 122 x1 depth 126 subpass 0, 0 draws (not recorded to its end)\n[fault] picture -0: 0 passes finished, 0 not begun");
    want("[fault] picture -1: 4 passes finished, 0 not begun");
    want("15 draws, 14 k triangles, 8 indirect, 1 dispatches");
    want("color 0 x0 depth 126 samples 1: 1.0 passes, 4 draws, 8 k triangles");
    want("color 122 x1 depth 126 samples 1: 1.0 passes, 8 draws, 2 k triangles, 7 indirect");
    want("2 draws, 3 k triangles, subpass 1, 1 indirect");
    want("COMPUTE: 1.0 passes, 0 draws, 0 k triangles\n");
    if (level == 3) {                                                                                               /* the passes add up as on level 2, and every shader is named */
      want("subpass 1: "); want("blend 1 6>7, depth write 0 test 6, cull 0: 2.0 draws, 3000 triangles, 7000 vertices, 3000 pixels\n");
      want("3 words, blend 0 0>0, depth write 0 test 0, cull 0: 8.0 draws, 2000 triangles"); want("4.0 draws, 8000 triangles");
      if (g_splits || strstr(log_, "COMPUTE,")) bad = 1;
    } else if (strstr(log_, "[shader]")) { printf("by shader without being asked\n"); bad = 1; }
    if (level >= 2) want("7 indirect, shaded 7 k vertices, 3 k pixels; 5 k triangles on screen of 9 k drawn\n");
    else if (strstr(log_, "shaded")) { printf("counters without being asked for\n"); bad = 1; }
    if (bad || argc > 1) fputs(log_, stdout);
    t_pass.f = NULL;
  }
  /* gpu_profile = 4: 6 draws in the prepass (0 and 3 hidden), 3 in the lit pass (6 hidden), once in 32 frames */
  bp_gpu_profile = bp_gpu_probe = 1; at_ = 0; log_[0] = 0; memset(g_f, 0, sizeof g_f); g_now = 0; gpu_device(NULL, (VkDevice)(uintptr_t)64);
  const VkAttachmentDescription a3[3] = { { .format = VK_FORMAT_B10G11R11_UFLOAT_PACK32, .samples = 1 }, { .format = VK_FORMAT_R8G8B8A8_UNORM, .samples = 1 }, { .format = VK_FORMAT_D32_SFLOAT, .samples = 1 } };
  const VkRenderPassCreateInfo c3 = { .attachmentCount = 3, .pAttachments = a3 }; VkRenderPass lit; p_CreateRenderPass(NULL, &c3, NULL, &lit);
  const VkRenderPassBeginInfo l = { .renderPass = lit, .renderArea = { { 0, 0 }, { 640, 360 } } };
  for (int f = 0; f < 64; f++) {
    p_Begin(NULL, &l, 0); for (int i = 0; i < 6; i++) p_DrawIndexed(NULL, 3000 * (i + 1), 1, 0, 0, 0);
    p_Next(NULL, 0); for (int i = 0; i < 3; i++) p_DrawIndexed(NULL, 9000, 1, 0, 0, 0); p_End(NULL); gpu_frame();
  }
  want("[probe] without a pixel: prepass 2 of 6 draws, 5 of 21 k triangles; lit pass 1 of 3 draws, 3 of 9 k triangles; 0 unread\n");
  if (bad) fputs(log_, stdout);
  puts(bad ? "FAILED" : "ok");
  return bad;
}
