/* vk_tweaks.c -- small changes to what the engine asks of the driver, for speed. MIT.
 *
 * early_z (config.txt, on unless 0): motion vectors without depth writes.
 *   URP's motion vector pass first fills its own depth buffer with a copy of the finished scene depth (a full-screen
 *   triangle that writes gl_FragDepth) and then draws every moving object with "ZTest LEqual, ZWrite On". The depth is
 *   complete already, so those writes change nothing. But a shader that can discard (all of PEAK's foliage) and writes
 *   depth can only be tested after it ran, so every hidden leaf is shaded. Without the write the depth test comes first.
 *
 * keep_zcull (off unless 1, an experiment): the driver keeps the hardware's coarse depth between passes only for depth
 *   images that are never the target of a copy, and the engine asks for that right on all of its images without using it.
 *   This drops the right from depth images. Copies into one are counted and logged: there must be none. */
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <vulkan/vulkan.h>
#include "util.h"

int bp_early_z = 1, bp_keep_zcull = 0;
void *gpu_prof_override(const char *name);
#define NEXT(fn) ({ static PFN_##fn p_; if (!p_) { void *o_ = gpu_prof_override(#fn); p_ = o_ ? (PFN_##fn)o_ : fn; } p_; })

/* a set of handles; a handle that is made again is set again, so stale ones cannot matter */
typedef struct { Mutex lk; uint64_t h[1024]; uint32_t v[1024]; uint32_t n; } Set;
static Set g_passes, g_depth_fs, g_zimg;
static void set_put(Set *s, uint64_t h, uint32_t v) {
  mutexLock(&s->lk);
  uint32_t i = 0; while (i < s->n && s->h[i] != h) i++;
  if (v) { if (i < 1024) { s->h[i] = h; s->v[i] = v; if (i == s->n) s->n++; } }
  else if (i < s->n) { s->n--; s->h[i] = s->h[s->n]; s->v[i] = s->v[s->n]; }
  mutexUnlock(&s->lk);
}
static uint32_t set_get(Set *s, uint64_t h) {
  mutexLock(&s->lk);
  uint32_t v = 0; for (uint32_t i = 0; i < s->n; i++) if (s->h[i] == h) { v = s->v[i]; break; }
  mutexUnlock(&s->lk);
  return v;
}

/* ---- early_z ---- */
/* one bit per subpass that draws motion vectors: a single RG16F target (nothing else in URP uses one) and depth */
#define MV_SUBPASSES(ci) ({ uint32_t bits_ = 0; for (uint32_t s = 0; s < (ci)->subpassCount && s < 32; s++) { \
    const uint32_t c_ = (ci)->pSubpasses[s].colorAttachmentCount == 1 ? (ci)->pSubpasses[s].pColorAttachments[0].attachment : VK_ATTACHMENT_UNUSED; \
    const uint32_t d_ = (ci)->pSubpasses[s].pDepthStencilAttachment ? (ci)->pSubpasses[s].pDepthStencilAttachment->attachment : VK_ATTACHMENT_UNUSED; \
    if (c_ != VK_ATTACHMENT_UNUSED && d_ != VK_ATTACHMENT_UNUSED && (ci)->pAttachments[c_].format == VK_FORMAT_R16G16_SFLOAT) bits_ |= 1u << s; } bits_; })
static VkResult VKAPI_CALL t_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *c, const VkAllocationCallbacks *a, VkRenderPass *o) {
  const VkResult r = NEXT(vkCreateRenderPass)(d, c, a, o); if (!r) set_put(&g_passes, (uint64_t)*o, MV_SUBPASSES(c)); return r; }
static VkResult VKAPI_CALL t_CreateRenderPass2(VkDevice d, const VkRenderPassCreateInfo2 *c, const VkAllocationCallbacks *a, VkRenderPass *o) {
  const VkResult r = NEXT(vkCreateRenderPass2)(d, c, a, o); if (!r) set_put(&g_passes, (uint64_t)*o, MV_SUBPASSES(c)); return r; }

/* OpExecutionMode DepthReplacing: the shader computes its depth. Execution modes come before any name, decoration or type. */
int vk_spirv_writes_depth(const uint32_t *w, size_t words) {
  if (words < 5 || w[0] != 0x07230203) return 0;
  for (size_t i = 5; i < words;) {
    const uint32_t op = w[i] & 0xffff, n = w[i] >> 16;
    if (!n || i + n > words || (op >= 19 && op < 331)) return 0;
    if (op == 16 && n >= 3 && w[i + 2] == 12) return 1;
    i += n;
  }
  return 0;
}
static VkResult VKAPI_CALL t_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *c, const VkAllocationCallbacks *a, VkShaderModule *o) {
  const VkResult r = vkCreateShaderModule(d, c, a, o);
  if (!r) set_put(&g_depth_fs, (uint64_t)*o, (uint32_t)vk_spirv_writes_depth(c->pCode, c->codeSize / 4));
  return r;
}

static int redundant_depth_write(const VkGraphicsPipelineCreateInfo *p) {
  const VkPipelineDepthStencilStateCreateInfo *z = p->pDepthStencilState;
  if (!z || !z->depthTestEnable || !z->depthWriteEnable || z->stencilTestEnable) return 0;
  if (z->depthCompareOp != VK_COMPARE_OP_GREATER_OR_EQUAL && z->depthCompareOp != VK_COMPARE_OP_LESS_OR_EQUAL) return 0;
  if (p->subpass > 31 || !(set_get(&g_passes, (uint64_t)p->renderPass) >> p->subpass & 1)) return 0;
  if (p->pDynamicState) for (uint32_t i = 0; i < p->pDynamicState->dynamicStateCount; i++) if (p->pDynamicState->pDynamicStates[i] == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE) return 0;
  int fs = 0;
  for (uint32_t i = 0; i < p->stageCount; i++) if (p->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
    if (!p->pStages[i].module || set_get(&g_depth_fs, (uint64_t)p->pStages[i].module)) return 0;   /* the full-screen copy of the scene depth */
    fs = 1;
  }
  return fs;
}
static VkResult VKAPI_CALL t_CreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *in, const VkAllocationCallbacks *a, VkPipeline *o) {
  VkGraphicsPipelineCreateInfo one, *all = NULL; VkPipelineDepthStencilStateCreateInfo z1, *z = NULL;
  uint32_t hits = 0;
  for (uint32_t i = 0; i < n; i++) if (redundant_depth_write(&in[i])) {
    if (!all) {
      all = n == 1 ? &one : malloc(n * sizeof *all); z = n == 1 ? &z1 : malloc(n * sizeof *z);
      if (!all || !z) { if (n > 1) { free(all); free(z); } all = NULL; break; }
      memcpy(all, in, n * sizeof *all);
    }
    z[i] = *in[i].pDepthStencilState; z[i].depthWriteEnable = VK_FALSE; all[i].pDepthStencilState = &z[i];
    hits++;
  }
  static _Atomic uint32_t total;
  if (hits) { const uint32_t t = total += hits; if (t <= 3 || t % 50 == 0) debugPrintf("[vk] early_z: %u motion vector pipelines without depth writes\n", t); }
  const VkResult r = NEXT(vkCreateGraphicsPipelines)(d, c, n, all ? all : in, a, o);
  if (n > 1) { free(all); free(z); }
  return r;
}

/* ---- keep_zcull ---- */
VkImageUsageFlags vk_tweak_image_usage(const VkImageCreateInfo *c) {
  const VkImageUsageFlags u = c->usage;
  if (!(u & VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)) return u;
  static _Atomic int told;
  if (c->extent.width >= 320 && told++ < 40)
    debugPrintf("[vk] depth image %ux%u format %d usage %x mips %u layers %u samples %u flags %x\n", c->extent.width, c->extent.height, c->format, u, c->mipLevels, c->arrayLayers, c->samples, c->flags);
  if (!bp_keep_zcull || c->format != VK_FORMAT_D32_SFLOAT || c->mipLevels != 1 || c->arrayLayers != 1 || c->extent.width < 320) return u;
  return u & ~VK_IMAGE_USAGE_TRANSFER_DST_BIT;
}
void vk_tweak_image_made(const VkImageCreateInfo *c, VkImage i, VkImageUsageFlags used) { if (bp_keep_zcull) set_put(&g_zimg, (uint64_t)i, used != c->usage); }
static void dst(VkImage i, const char *call) {
  static _Atomic int n;
  if (set_get(&g_zimg, (uint64_t)i) && n++ < 20) debugPrintf("[vk] *** keep_zcull: %s writes a depth image, turn keep_zcull off\n", call);
}
static void VKAPI_CALL t_CopyImage(VkCommandBuffer b, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageCopy *r) { dst(d, "copy"); vkCmdCopyImage(b, s, sl, d, dl, n, r); }
static void VKAPI_CALL t_BlitImage(VkCommandBuffer b, VkImage s, VkImageLayout sl, VkImage d, VkImageLayout dl, uint32_t n, const VkImageBlit *r, VkFilter f) { dst(d, "blit"); vkCmdBlitImage(b, s, sl, d, dl, n, r, f); }
static void VKAPI_CALL t_CopyBufferToImage(VkCommandBuffer b, VkBuffer s, VkImage d, VkImageLayout l, uint32_t n, const VkBufferImageCopy *r) { dst(d, "upload"); vkCmdCopyBufferToImage(b, s, d, l, n, r); }
static void VKAPI_CALL t_ClearDepth(VkCommandBuffer b, VkImage d, VkImageLayout l, const VkClearDepthStencilValue *v, uint32_t n, const VkImageSubresourceRange *r) { dst(d, "clear"); vkCmdClearDepthStencilImage(b, d, l, v, n, r); }

void *vk_tweaks_override(const char *name) {
  static const struct { const char *n; void *f; int *on; } T[] = {
    { "vkCreateRenderPass", t_CreateRenderPass, &bp_early_z }, { "vkCreateRenderPass2", t_CreateRenderPass2, &bp_early_z }, { "vkCreateRenderPass2KHR", t_CreateRenderPass2, &bp_early_z },
    { "vkCreateShaderModule", t_CreateShaderModule, &bp_early_z }, { "vkCreateGraphicsPipelines", t_CreateGraphicsPipelines, &bp_early_z },
    { "vkCmdCopyImage", t_CopyImage, &bp_keep_zcull }, { "vkCmdBlitImage", t_BlitImage, &bp_keep_zcull }, { "vkCmdCopyBufferToImage", t_CopyBufferToImage, &bp_keep_zcull },
    { "vkCmdClearDepthStencilImage", t_ClearDepth, &bp_keep_zcull },
  };
  for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (*T[i].on && !strcmp(name, T[i].n)) return T[i].f;
  return NULL;
}
