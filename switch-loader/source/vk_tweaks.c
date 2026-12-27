/* vk_tweaks.c -- small changes to what the engine asks of the driver, for speed. MIT.
 *
 * early_z (config.txt, on unless 0): motion vectors without depth writes.
 *   URP's motion vector pass first fills its own depth buffer with a copy of the finished scene depth (a full-screen
 *   triangle that writes gl_FragDepth) and then draws every moving object with "ZTest LEqual, ZWrite On". The depth is
 *   complete already, so those writes change nothing. But a shader that can discard (all of PEAK's foliage) and writes
 *   depth can only be tested after it ran, so every hidden leaf is shaded. Without the write the depth test comes first.
 *
 * trim_shaders (on unless 0): see spirv_trim.h. Pipelines that write no colour at all (depth prepass, shadow map) get
 *   their fragment shader without the colour. The vertex shader stays as it is, so positions stay bit for bit the same.
 *
 * foliage_motion (on unless 0, an experiment that changes the picture): PEAK's foliage shader writes its lit colour where
 *   the motion vectors belong, on a PC too. With 0 its draws are left out there and it gets the camera's motion like the rock below.
 *
 * shader_swap (off unless 1, an experiment that changes the picture): compute shaders are replaced by <root>/shaders/<sum of
 *   the original>.spv if there is such a file. tools/recomp/stp_mobile.py makes one for the upscaler.
 *
 * keep_zcull (off unless 1, an experiment): the driver keeps the hardware's coarse depth between passes only for depth
 *   images that are never the target of a copy, and the engine asks for that right on all of its images without using it.
 *   This drops the right from depth images. Copies into one are counted and logged: there must be none. */
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <vulkan/vulkan.h>
#include "util.h"
#include "bp_root.h"
#include "spirv_trim.h"

int bp_early_z = 1, bp_trim_shaders = 1, bp_foliage_motion = 1, bp_shader_swap = 0, bp_keep_zcull = 0;
void *gpu_prof_override(const char *name);
#define NEXT(fn) ({ static PFN_##fn p_; if (!p_) { void *o_ = gpu_prof_override(#fn); p_ = o_ ? (PFN_##fn)o_ : fn; } p_; })

/* a set of handles; a handle that is made again is set again, so stale ones cannot matter */
typedef struct { Mutex lk; uint64_t h[1024]; uint32_t v[1024]; uint32_t n; } Set;
static Set g_passes, g_depth_fs, g_zimg, g_unwanted;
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
/* The driver keeps a module's SPIR-V in the module itself (struct vk_shader_module: ..., uint32_t size, char data[]).
 * Finding it there saves a second copy of every shader. The place is looked up once and checked at every use. */
static _Atomic int g_code_at;                                             /* bytes from the handle's address, -1: not found */
static void find_code(VkShaderModule m, const VkShaderModuleCreateInfo *c) {
  const char *p = (const char *)(uintptr_t)m;
  for (int at = 48; at < 256; at += 4)
    if (*(const uint32_t *)(p + at) == 0x07230203 && *(const uint32_t *)(p + at - 4) == c->codeSize && !memcmp(p + at, c->pCode, c->codeSize < 64 ? c->codeSize : 64)) { g_code_at = at; return; }
  g_code_at = -1; debugPrintf("[vk] trim_shaders: this driver keeps its shaders somewhere else, nothing is trimmed\n");
}
static const uint32_t *code_of(VkShaderModule m, uint32_t *size) {
  if (g_code_at <= 0 || !m) return NULL;
  const uint32_t *code = (const uint32_t *)((const char *)(uintptr_t)m + g_code_at);
  *size = code[-1];
  return code[0] != 0x07230203 || *size & 3 || *size > 4u << 20 ? NULL : code;
}
/* The fragment shader without its colour, or null. */
static VkShaderModule trimmed(VkDevice d, VkShaderModule m) {
  uint32_t size; const uint32_t *code = code_of(m, &size);
  if (!code) return VK_NULL_HANDLE;
  uint32_t *w = malloc(size); VkShaderModule out = VK_NULL_HANDLE;
  if (!w) return out;
  memcpy(w, code, size);
  const size_t n = spirv_drop_colour(w, size / 4);
  if (n) {
    const VkShaderModuleCreateInfo c = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, NULL, 0, n * 4, w };
    if (vkCreateShaderModule(d, &c, NULL, &out) != VK_SUCCESS) out = VK_NULL_HANDLE;
  }
  free(w);
  return out;
}
/* The stage that shades a colour which is masked off everywhere, or -1. */
static int unseen_colour(const VkGraphicsPipelineCreateInfo *p) {
  const VkPipelineColorBlendStateCreateInfo *b = p->pColorBlendState;
  if (b) for (uint32_t i = 0; i < b->attachmentCount; i++) if (b->pAttachments[i].colorWriteMask) return -1;
  if (p->pMultisampleState && p->pMultisampleState->alphaToCoverageEnable) return -1;
  if (p->pDynamicState) for (uint32_t i = 0; i < p->pDynamicState->dynamicStateCount; i++) {
    const VkDynamicState s = p->pDynamicState->pDynamicStates[i];
    if (s == VK_DYNAMIC_STATE_COLOR_WRITE_MASK_EXT || s == VK_DYNAMIC_STATE_ALPHA_TO_COVERAGE_ENABLE_EXT) return -1;
  }
  for (uint32_t i = 0; i < p->stageCount; i++) if (p->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) return (int)i;
  return -1;
}
/* The replacement for a compute shader, or null. The caller frees it. */
static uint32_t *swapped(const VkShaderModuleCreateInfo *c, size_t *size) {
  const size_t n = c->codeSize / 4; size_t i = 5;
  while (i < n && (c->pCode[i] & 0xffff) != 15 && c->pCode[i] >> 16) i += c->pCode[i] >> 16;   /* the entry point */
  if (i + 1 >= n || c->pCode[i + 1] != 5) return NULL;
  uint64_t h = 0xcbf29ce484222325ull;
  for (i = 0; i < n; i++) h = (h ^ c->pCode[i]) * 0x100000001b3ull;
  char path[640]; snprintf(path, sizeof path, "%s/shaders/%016lx.spv", bp_game_root(), h);
  FILE *f = fopen(path, "rb");
  if (!f) return NULL;
  fseek(f, 0, SEEK_END); const long len = ftell(f); rewind(f);
  uint32_t *w = len > 20 && !(len & 3) && len < 4 << 20 ? malloc((size_t)len) : NULL;
  if (w && (fread(w, 1, (size_t)len, f) != (size_t)len || w[0] != 0x07230203)) { free(w); w = NULL; }
  fclose(f);
  debugPrintf("[vk] shader_swap: %s, %zu -> %ld bytes%s\n", path, c->codeSize, len, w ? "" : ": not usable, left alone");
  *size = (size_t)len;
  return w;
}
static VkResult VKAPI_CALL t_CreateShaderModule(VkDevice d, const VkShaderModuleCreateInfo *c, const VkAllocationCallbacks *a, VkShaderModule *o) {
  VkShaderModuleCreateInfo other = *c; uint32_t *w = bp_shader_swap ? swapped(c, &other.codeSize) : NULL;
  if (w) { other.pCode = w; c = &other; }
  const VkResult r = vkCreateShaderModule(d, c, a, o);
  if (!r && !g_code_at) find_code(*o, c);
  if (!r && bp_early_z) set_put(&g_depth_fs, (uint64_t)*o, (uint32_t)vk_spirv_writes_depth(c->pCode, c->codeSize / 4));
  free(w);
  return r;
}

static int in_mv_pass(const VkGraphicsPipelineCreateInfo *p) { return p->subpass < 32 && set_get(&g_passes, (uint64_t)p->renderPass) >> p->subpass & 1; }
/* A motion vector shader that looks into the shadow map (OpImageSampleDref...) works out a lit colour. */
static int lit_motion(const VkGraphicsPipelineCreateInfo *p) {
  if (!in_mv_pass(p)) return 0;
  for (uint32_t i = 0; i < p->stageCount; i++) if (p->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
    uint32_t size; const uint32_t *w = code_of(p->pStages[i].module, &size);
    if (w) for (uint32_t k = 5; k < size / 4 && w[k] >> 16; k += w[k] >> 16) if ((w[k] & 0xffff) == 89 || (w[k] & 0xffff) == 90) return 1;
  }
  return 0;
}
static int redundant_depth_write(const VkGraphicsPipelineCreateInfo *p) {
  const VkPipelineDepthStencilStateCreateInfo *z = p->pDepthStencilState;
  if (!z || !z->depthTestEnable || !z->depthWriteEnable || z->stencilTestEnable) return 0;
  if (z->depthCompareOp != VK_COMPARE_OP_GREATER_OR_EQUAL && z->depthCompareOp != VK_COMPARE_OP_LESS_OR_EQUAL) return 0;
  if (!in_mv_pass(p)) return 0;
  if (p->pDynamicState) for (uint32_t i = 0; i < p->pDynamicState->dynamicStateCount; i++) if (p->pDynamicState->pDynamicStates[i] == VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE) return 0;
  int fs = 0;
  for (uint32_t i = 0; i < p->stageCount; i++) if (p->pStages[i].stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
    if (!p->pStages[i].module || set_get(&g_depth_fs, (uint64_t)p->pStages[i].module)) return 0;   /* the full-screen copy of the scene depth */
    fs = 1;
  }
  return fs;
}
/* The engine makes its pipelines one at a time; a batch is made one at a time as well then. */
static VkResult VKAPI_CALL t_CreateGraphicsPipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *in, const VkAllocationCallbacks *a, VkPipeline *o) {
  VkResult worst = VK_SUCCESS;
  for (uint32_t i = 0; i < n; i++) {
    VkGraphicsPipelineCreateInfo p = in[i]; VkPipelineDepthStencilStateCreateInfo z; VkPipelineShaderStageCreateInfo st[8];
    VkShaderModule thin = VK_NULL_HANDLE;
    static _Atomic uint32_t early, trims;
    if (bp_early_z && redundant_depth_write(&p)) {
      z = *p.pDepthStencilState; z.depthWriteEnable = VK_FALSE; p.pDepthStencilState = &z;
      const uint32_t t = ++early; if (t == 1 || t % 50 == 0) debugPrintf("[vk] early_z: %u motion vector pipelines without depth writes\n", t);
    }
    const int unwanted = !bp_foliage_motion && lit_motion(&p);
    const int fs = bp_trim_shaders && p.stageCount <= 8 ? unseen_colour(&p) : -1;
    if (fs >= 0 && (thin = trimmed(d, p.pStages[fs].module))) {
      memcpy(st, p.pStages, p.stageCount * sizeof *st); st[fs].module = thin; p.pStages = st;
      const uint32_t t = ++trims; if (t == 1 || t % 50 == 0) debugPrintf("[vk] trim_shaders: %u depth and shadow pipelines without the colour\n", t);
    }
    const VkResult r = NEXT(vkCreateGraphicsPipelines)(d, c, 1, &p, a, &o[i]);
    if (thin) vkDestroyShaderModule(d, thin, NULL);
    if (!bp_foliage_motion && r >= 0) { set_put(&g_unwanted, (uint64_t)o[i], (uint32_t)unwanted); if (unwanted) debugPrintf("[vk] foliage_motion: pipeline %lx is not drawn\n", (uint64_t)o[i]); }
    if (r != VK_SUCCESS) { worst = r; if (r < 0) o[i] = VK_NULL_HANDLE; }
  }
  return worst;
}

/* ---- foliage_motion ---- */
/* what the command buffer that this thread records has bound: each is recorded by one thread at a time */
static _Thread_local struct { VkCommandBuffer cb; int skip; } t_bound;
#define SKIP(cb) (t_bound.skip && t_bound.cb == (cb))
static void VKAPI_CALL t_BindPipeline(VkCommandBuffer cb, VkPipelineBindPoint at, VkPipeline p) {
  if (at == VK_PIPELINE_BIND_POINT_GRAPHICS) { t_bound.cb = cb; t_bound.skip = (int)set_get(&g_unwanted, (uint64_t)p); }
  vkCmdBindPipeline(cb, at, p);
}
static void VKAPI_CALL t_DrawIndexed(VkCommandBuffer cb, uint32_t c, uint32_t n, uint32_t fi, int32_t vo, uint32_t fin) { if (!SKIP(cb)) NEXT(vkCmdDrawIndexed)(cb, c, n, fi, vo, fin); }
static void VKAPI_CALL t_DrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { if (!SKIP(cb)) NEXT(vkCmdDrawIndexedIndirect)(cb, b, o, n, s); }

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
  static int passes, pipelines, modules, skip; passes = bp_early_z || !bp_foliage_motion; pipelines = passes || bp_trim_shaders; modules = pipelines || bp_shader_swap; skip = !bp_foliage_motion;
  static const struct { const char *n; void *f; int *on; } T[] = {
    { "vkCreateRenderPass", t_CreateRenderPass, &passes }, { "vkCreateRenderPass2", t_CreateRenderPass2, &passes }, { "vkCreateRenderPass2KHR", t_CreateRenderPass2, &passes },
    { "vkCreateShaderModule", t_CreateShaderModule, &modules }, { "vkCreateGraphicsPipelines", t_CreateGraphicsPipelines, &pipelines },
    { "vkCmdBindPipeline", t_BindPipeline, &skip }, { "vkCmdDrawIndexed", t_DrawIndexed, &skip }, { "vkCmdDrawIndexedIndirect", t_DrawIndexedIndirect, &skip },
    { "vkCmdCopyImage", t_CopyImage, &bp_keep_zcull }, { "vkCmdBlitImage", t_BlitImage, &bp_keep_zcull }, { "vkCmdCopyBufferToImage", t_CopyBufferToImage, &bp_keep_zcull },
    { "vkCmdClearDepthStencilImage", t_ClearDepth, &bp_keep_zcull },
  };
  for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (*T[i].on && !strcmp(name, T[i].n)) return T[i].f;
  return NULL;
}
