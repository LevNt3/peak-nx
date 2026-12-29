/* gpu_prof.c -- where the graphics time goes. Every render pass gets a pair of GPU timestamps; every 300 frames the log
 * says how long each kind of pass took and how many draws it had, and how long the CPU sat in the calls that can block
 * (submit, fences, acquire, present) and in building pipelines. config.txt gpu_profile = 0 turns it off; 2 also counts
 * the vertices and pixels that were shaded in each pass (says what a pass waits for, costs a little). MIT. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <vulkan/vulkan.h>
#include "util.h"

int bp_gpu_profile = 1;
#define FRAMES 5            /* a frame's timestamps are read when its slot comes round again */
#define PASSES 256
#define KINDS  96

typedef struct { uint32_t w, h, color, depth, ncolor, samples, sub; } Kind;   /* sub: subpass */
typedef struct { Kind k; uint64_t ns; uint32_t passes, draws, indirect; uint64_t tris, ia, vs, clip, ps; } Sum;
typedef struct { VkQueryPool pool, stats; _Atomic uint32_t n; struct { Kind k; uint32_t draws, indirect; uint64_t tris; _Atomic int ended; } p[PASSES]; } Frame;
static Frame g_f[FRAMES];
static _Atomic uint32_t g_now;
static VkDevice g_dev;
static double g_period;
static Sum g_sum[KINDS]; static uint32_t g_kinds;
static uint64_t g_span, g_busy; static uint32_t g_frames;
static _Thread_local struct { Frame *f; uint32_t i, draws, indirect; uint64_t tris; } t_pass;   /* one thread records a pass: counted without atomics */
static _Atomic uint64_t g_draws, g_tris, g_indirect, g_dispatches;

/* render passes by handle: what they draw into */
static struct { _Atomic uint64_t h; Kind k; } g_rp[4096];
static void rp_put(uint64_t h, Kind k) { uint32_t i = (uint32_t)(h >> 4) * 2654435761u >> 20; for (int n = 0; n < 4096; n++, i = (i + 1) & 4095) if (!g_rp[i].h || g_rp[i].h == h) { g_rp[i].k = k; g_rp[i].h = h; return; } }
static Kind rp_get(uint64_t h) { uint32_t i = (uint32_t)(h >> 4) * 2654435761u >> 20; for (int n = 0; n < 4096 && g_rp[i].h; n++, i = (i + 1) & 4095) if (g_rp[i].h == h) return g_rp[i].k; return (Kind){0}; }
static int is_depth(VkFormat f) { return f >= VK_FORMAT_D16_UNORM && f <= VK_FORMAT_D32_SFLOAT_S8_UINT; }
#define KIND_OF(ci) ({ Kind k = {0}; for (uint32_t i = 0; i < (ci)->attachmentCount; i++) { const VkFormat f = (ci)->pAttachments[i].format; \
  if (is_depth(f)) k.depth = f; else { if (!k.ncolor) k.color = f; k.ncolor++; } k.samples = (ci)->pAttachments[i].samples; } k; })
static VkResult VKAPI_CALL p_CreateRenderPass(VkDevice d, const VkRenderPassCreateInfo *c, const VkAllocationCallbacks *a, VkRenderPass *o) { VkResult r = vkCreateRenderPass(d, c, a, o); if (!r) rp_put((uint64_t)*o, KIND_OF(c)); return r; }
static VkResult VKAPI_CALL p_CreateRenderPass2(VkDevice d, const VkRenderPassCreateInfo2 *c, const VkAllocationCallbacks *a, VkRenderPass *o) { VkResult r = vkCreateRenderPass2(d, c, a, o); if (!r) rp_put((uint64_t)*o, KIND_OF(c)); return r; }

static void begin_kind(VkCommandBuffer cb, Kind k) {
  t_pass.f = NULL;
  Frame *f = &g_f[g_now % FRAMES];
  if (!f->pool) return;
  const uint32_t i = f->n++;
  if (i >= PASSES) return;
  f->p[i].k = k; f->p[i].ended = 0;
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f->pool, 2 * i);
  if (f->stats && (k.color || k.depth)) vkCmdBeginQuery(cb, f->stats, i, 0);
  t_pass.f = f; t_pass.i = i; t_pass.draws = t_pass.indirect = 0; t_pass.tris = 0;
}
static void pass_begin(VkCommandBuffer cb, const VkRenderPassBeginInfo *b) {
  Kind k = rp_get((uint64_t)b->renderPass); k.w = b->renderArea.extent.width; k.h = b->renderArea.extent.height;
  begin_kind(cb, k);
}
static void pass_end(VkCommandBuffer cb) {
  if (!t_pass.f) return;
  const Kind *k = &t_pass.f->p[t_pass.i].k;
  if (t_pass.f->stats && (k->color || k->depth)) vkCmdEndQuery(cb, t_pass.f->stats, t_pass.i);
  vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, t_pass.f->pool, 2 * t_pass.i + 1);
  t_pass.f->p[t_pass.i].draws = t_pass.draws; t_pass.f->p[t_pass.i].indirect = t_pass.indirect; t_pass.f->p[t_pass.i].tris = t_pass.tris;
  if (t_pass.draws) { g_draws += t_pass.draws; g_tris += t_pass.tris; g_indirect += t_pass.indirect; }
  t_pass.f->p[t_pass.i].ended = 1; t_pass.f = NULL;
}
static void VKAPI_CALL p_Begin(VkCommandBuffer cb, const VkRenderPassBeginInfo *b, VkSubpassContents c) { pass_begin(cb, b); vkCmdBeginRenderPass(cb, b, c); }
static void VKAPI_CALL p_Begin2(VkCommandBuffer cb, const VkRenderPassBeginInfo *b, const VkSubpassBeginInfo *s) { pass_begin(cb, b); vkCmdBeginRenderPass2(cb, b, s); }
static void VKAPI_CALL p_End(VkCommandBuffer cb) { vkCmdEndRenderPass(cb); pass_end(cb); }
static void VKAPI_CALL p_End2(VkCommandBuffer cb, const VkSubpassEndInfo *e) { vkCmdEndRenderPass2(cb, e); pass_end(cb); }

/* a subpass counts as a pass of its own: the depth prepass and the lit pass share one render pass */
static Kind next_sub(VkCommandBuffer cb) { Kind k = {0}; if (t_pass.f) { k = t_pass.f->p[t_pass.i].k; k.sub++; } pass_end(cb); return k; }
static void VKAPI_CALL p_Next(VkCommandBuffer cb, VkSubpassContents c) { const Kind k = next_sub(cb); vkCmdNextSubpass(cb, c); if (k.sub) begin_kind(cb, k); }
static void VKAPI_CALL p_Next2(VkCommandBuffer cb, const VkSubpassBeginInfo *b, const VkSubpassEndInfo *e) { const Kind k = next_sub(cb); vkCmdNextSubpass2(cb, b, e); if (k.sub) begin_kind(cb, k); }

/* draws: secondary command buffers are recorded elsewhere, so the frame's total is kept as well */
static inline void drew(uint64_t tris, uint32_t indirect) {
  if (t_pass.f) { t_pass.draws++; t_pass.tris += tris; t_pass.indirect += indirect; }
  else { g_draws++; g_tris += tris; g_indirect += indirect; }
}
static void VKAPI_CALL p_Draw(VkCommandBuffer cb, uint32_t v, uint32_t n, uint32_t fv, uint32_t fi) { drew((uint64_t)v / 3 * n, 0); vkCmdDraw(cb, v, n, fv, fi); }
static void VKAPI_CALL p_DrawIndexed(VkCommandBuffer cb, uint32_t c, uint32_t n, uint32_t fi, int32_t vo, uint32_t fin) { drew((uint64_t)c / 3 * n, 0); vkCmdDrawIndexed(cb, c, n, fi, vo, fin); }
static void VKAPI_CALL p_DrawIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { drew(0, 1); vkCmdDrawIndirect(cb, b, o, n, s); }
static void VKAPI_CALL p_DrawIndexedIndirect(VkCommandBuffer cb, VkBuffer b, VkDeviceSize o, uint32_t n, uint32_t s) { drew(0, 1); vkCmdDrawIndexedIndirect(cb, b, o, n, s); }
static void VKAPI_CALL p_Dispatch(VkCommandBuffer cb, uint32_t x, uint32_t y, uint32_t z) { g_dispatches++; begin_kind(cb, (Kind){ .w = x, .h = y, .samples = z }); vkCmdDispatch(cb, x, y, z); pass_end(cb); }

/* ---- calls that can block ---- */
enum { SUBMIT, FENCES, ACQUIRE, PRESENT, PIPELINE, COMPUTE, IDLE, CALLS };
static const char *const CALL[CALLS] = { "submit", "wait for fences", "acquire", "present", "pipeline", "compute pipeline", "wait idle" };
static struct { _Atomic uint32_t n; _Atomic uint64_t ns; _Atomic uint64_t worst; } g_call[CALLS];
void gpu_note(int what, uint64_t t0, int result) {
  const uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
  g_call[what].n++; g_call[what].ns += ns; if (ns > g_call[what].worst) g_call[what].worst = ns;
  if (ns > 400000000ull) debugPrintf("[gpu] slow %s: %lu ms (result %d)\n", CALL[what], ns / 1000000, result);
  static _Atomic int bad;
  if (result < 0 && bad++ < 20) debugPrintf("[gpu] *** %s returned %d\n", CALL[what], result);
}
#define TIMED(what, call) ({ const u64 t0 = armGetSystemTick(); const VkResult r_ = call; gpu_note(what, t0, r_); r_; })
static VkResult VKAPI_CALL p_Submit(VkQueue q, uint32_t n, const VkSubmitInfo *s, VkFence f) { return TIMED(SUBMIT, vkQueueSubmit(q, n, s, f)); }
static VkResult VKAPI_CALL p_Fences(VkDevice d, uint32_t n, const VkFence *f, VkBool32 all, uint64_t t) { return TIMED(FENCES, vkWaitForFences(d, n, f, all, t)); }
static VkResult VKAPI_CALL p_DeviceIdle(VkDevice d) { return TIMED(IDLE, vkDeviceWaitIdle(d)); }
static VkResult VKAPI_CALL p_QueueIdle(VkQueue q) { return TIMED(IDLE, vkQueueWaitIdle(q)); }
static VkResult VKAPI_CALL p_Pipelines(VkDevice d, VkPipelineCache c, uint32_t n, const VkGraphicsPipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *o) {
  const u64 t0 = armGetSystemTick(); const VkResult r = vkCreateGraphicsPipelines(d, c, n, i, a, o); gpu_note(PIPELINE, t0, r);
  const uint64_t ms = armTicksToNs(armGetSystemTick() - t0) / 1000000;
  static _Atomic int told;
  if (ms >= 20 && told++ < 300) debugPrintf("[gpu] pipeline built in %lu ms: %u stages, module %lx/%lx, pass %lx, cache %lx, thread %p\n", ms, i->stageCount, (uint64_t)i->pStages[0].module, i->stageCount > 1 ? (uint64_t)i->pStages[1].module : 0, (uint64_t)i->renderPass, (uint64_t)c, (void *)threadGetSelf());
  return r;
}
static VkResult VKAPI_CALL p_Compute(VkDevice d, VkPipelineCache c, uint32_t n, const VkComputePipelineCreateInfo *i, const VkAllocationCallbacks *a, VkPipeline *o) { return TIMED(COMPUTE, vkCreateComputePipelines(d, c, n, i, a, o)); }
static VkResult VKAPI_CALL p_Acquire(VkDevice d, VkSwapchainKHR s, uint64_t t, VkSemaphore sem, VkFence f, uint32_t *i) {
  PFN_vkAcquireNextImageKHR real = (PFN_vkAcquireNextImageKHR)vkGetDeviceProcAddr(d, "vkAcquireNextImageKHR"); return TIMED(ACQUIRE, real(d, s, t, sem, f, i)); }

/* ---- frames ---- */
void gpu_device(VkPhysicalDevice pd, VkDevice d) {
  if (!bp_gpu_profile) return;
  VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(pd, &p); g_period = p.limits.timestampPeriod;
  const VkQueryPoolCreateInfo qi = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_TIMESTAMP, 2 * PASSES, 0 };
  for (int i = 0; i < FRAMES; i++) if (vkCreateQueryPool(d, &qi, NULL, &g_f[i].pool) != VK_SUCCESS) { g_f[i].pool = VK_NULL_HANDLE; debugPrintf("[gpu] no timestamps\n"); } else vkResetQueryPool(d, g_f[i].pool, 0, 2 * PASSES);
  const VkQueryPoolCreateInfo si = { VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, NULL, 0, VK_QUERY_TYPE_PIPELINE_STATISTICS, PASSES,
    VK_QUERY_PIPELINE_STATISTIC_INPUT_ASSEMBLY_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_VERTEX_SHADER_INVOCATIONS_BIT | VK_QUERY_PIPELINE_STATISTIC_CLIPPING_PRIMITIVES_BIT | VK_QUERY_PIPELINE_STATISTIC_FRAGMENT_SHADER_INVOCATIONS_BIT };
  if (bp_gpu_profile > 1) for (int i = 0; i < FRAMES; i++) { if (vkCreateQueryPool(d, &si, NULL, &g_f[i].stats) != VK_SUCCESS) { g_f[i].stats = VK_NULL_HANDLE; debugPrintf("[gpu] no statistics\n"); } else vkResetQueryPool(d, g_f[i].stats, 0, PASSES); }
  g_dev = d;
}
void gpu_frame(void) {                     /* render thread, at present */
  if (!g_dev) return;
  Frame *f = &g_f[(g_now + 1) % FRAMES];
  uint32_t n = f->n; if (n > PASSES) n = PASSES;
  uint64_t first = UINT64_MAX, last = 0;
  for (uint32_t i = 0; i < n; i++) {
    uint64_t q[4];
    if (!f->p[i].ended || vkGetQueryPoolResults(g_dev, f->pool, 2 * i, 2, sizeof q, q, 16, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) != VK_SUCCESS || !q[1] || !q[3] || q[2] < q[0]) continue;
    const uint64_t ns = (uint64_t)((double)(q[2] - q[0]) * g_period);
    if (q[0] < first) first = q[0];
    if (q[2] > last) last = q[2];
    uint32_t k = 0; while (k < g_kinds && memcmp(&g_sum[k].k, &f->p[i].k, sizeof(Kind))) k++;
    if (k == g_kinds) { if (k == KINDS) continue; memset(&g_sum[g_kinds++], 0, sizeof(Sum)); g_sum[k].k = f->p[i].k; }
    g_sum[k].ns += ns; g_sum[k].passes++; g_sum[k].draws += f->p[i].draws; g_sum[k].tris += f->p[i].tris; g_sum[k].indirect += f->p[i].indirect; g_busy += ns;
    uint64_t c[5];
    if (f->stats && (f->p[i].k.color || f->p[i].k.depth) && vkGetQueryPoolResults(g_dev, f->stats, i, 1, sizeof c, c, sizeof c, VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WITH_AVAILABILITY_BIT) == VK_SUCCESS && c[4]) { g_sum[k].ia += c[0]; g_sum[k].vs += c[1]; g_sum[k].clip += c[2]; g_sum[k].ps += c[3]; }
  }
  if (n) { g_span += last > first ? (uint64_t)((double)(last - first) * g_period) : 0; g_frames++; }
  vkResetQueryPool(g_dev, f->pool, 0, 2 * PASSES);   /* from here: in the command stream it would cost a switch to the copy engine per pass */
  if (f->stats) vkResetQueryPool(g_dev, f->stats, 0, PASSES);
  f->n = 0;
  g_now++;
}
static int g_marks;
static void report(void) {                    /* main thread, every 300 frames; the odd torn number does not matter */
  char b[400]; int at = 0;
  for (int i = 0; i < CALLS; i++) if (g_call[i].n) {
    at += snprintf(b + at, sizeof b - at, "%s %u x %.1f ms (worst %lu); ", CALL[i], g_call[i].n, (double)g_call[i].ns / 1e6 / g_call[i].n, (uint64_t)g_call[i].worst / 1000000);
    g_call[i].n = 0; g_call[i].ns = 0; g_call[i].worst = 0;
  }
  if (at) debugPrintf("[gpu] calls: %s\n", b);
  const uint32_t n = g_frames; if (!n) return;
  debugPrintf("[gpu] a frame: %.1f ms from first pass to last, %.1f ms inside passes, %lu draws, %lu k triangles, %lu indirect, %lu dispatches\n",
              g_span / 1e6 / n, g_busy / 1e6 / n, (uint64_t)g_draws / n, (uint64_t)g_tris / n / 1000, (uint64_t)g_indirect / n, (uint64_t)g_dispatches / n);
  for (int t = 0; t < 24; t++) {
    int m = -1; for (uint32_t k = 0; k < g_kinds; k++) if (g_sum[k].passes && (m < 0 || g_sum[k].ns > g_sum[m].ns)) m = (int)k;
    if (m < 0) break;
    const Sum *s = &g_sum[m];
    char more[200] = ""; int o = 0;
    if (s->k.sub) o = snprintf(more, sizeof more, ", subpass %u", s->k.sub);
    if (s->indirect) o += snprintf(more + o, sizeof more - (size_t)o, ", %.0f indirect", (double)s->indirect / n);   /* their triangles are not in the count before */
    if (s->vs) snprintf(more + o, sizeof more - (size_t)o, ", shaded %.0f k vertices, %.0f k pixels; %.0f k triangles on screen of %.0f k drawn", (double)s->vs / n / 1000, (double)s->ps / n / 1000, (double)s->clip / n / 1000, (double)s->ia / n / 1000);
    debugPrintf("[gpu]   %6.2f ms  %4u x %-4u color %u x%u depth %u samples %u%s: %.1f passes, %.0f draws, %.0f k triangles%s\n", s->ns / 1e6 / n, s->k.w, s->k.h, s->k.color, s->k.ncolor, s->k.depth, s->k.samples, s->k.color || s->k.depth ? "" : " COMPUTE",
                (double)s->passes / n, (double)s->draws / n, (double)s->tris / n / 1000, more);
    g_sum[m].ns = 0; g_sum[m].passes = 0;
  }
  g_kinds = 0; g_span = g_busy = 0; g_frames = 0; g_draws = 0; g_tris = 0; g_indirect = 0; g_dispatches = 0;
}

void gpu_report(void) { if (!g_marks) report(); }
void gpu_mark(const char *what) {          /* "" only starts over */
  g_marks = 1;
  if (what && *what) { debugPrintf("[bench] == %s\n", what); report(); return; }
  for (int i = 0; i < CALLS; i++) { g_call[i].n = 0; g_call[i].ns = 0; g_call[i].worst = 0; }
  g_kinds = 0; g_span = g_busy = 0; g_frames = 0; g_draws = 0; g_tris = 0; g_indirect = 0; g_dispatches = 0;
}

void *gpu_prof_override(const char *name) {
  static const struct { const char *n; void *f; } T[] = {
    { "vkCreateRenderPass", p_CreateRenderPass }, { "vkCreateRenderPass2", p_CreateRenderPass2 }, { "vkCreateRenderPass2KHR", p_CreateRenderPass2 },
    { "vkCmdBeginRenderPass", p_Begin }, { "vkCmdBeginRenderPass2", p_Begin2 }, { "vkCmdBeginRenderPass2KHR", p_Begin2 },
    { "vkCmdEndRenderPass", p_End }, { "vkCmdEndRenderPass2", p_End2 }, { "vkCmdEndRenderPass2KHR", p_End2 },
    { "vkCmdNextSubpass", p_Next }, { "vkCmdNextSubpass2", p_Next2 }, { "vkCmdNextSubpass2KHR", p_Next2 },
    { "vkCmdDraw", p_Draw }, { "vkCmdDrawIndexed", p_DrawIndexed }, { "vkCmdDrawIndirect", p_DrawIndirect },
    { "vkCmdDrawIndexedIndirect", p_DrawIndexedIndirect }, { "vkCmdDispatch", p_Dispatch },
    { "vkQueueSubmit", p_Submit }, { "vkWaitForFences", p_Fences }, { "vkDeviceWaitIdle", p_DeviceIdle }, { "vkQueueWaitIdle", p_QueueIdle },
    { "vkCreateGraphicsPipelines", p_Pipelines }, { "vkCreateComputePipelines", p_Compute }, { "vkAcquireNextImageKHR", p_Acquire },
  };
  if (bp_gpu_profile) for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (!strcmp(name, T[i].n)) return T[i].f;
  return NULL;
}
