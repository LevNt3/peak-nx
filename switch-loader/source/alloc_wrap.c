/* alloc_wrap.c -- every allocation of the port and the engine passes here (ld --wrap), so that a failed
 * one is counted where the watchdog can report it; and the EGL names SDL's unused video part refers to. MIT. */
#include <stddef.h>
#include <stdint.h>
#include <switch.h>
#include "util.h"
#include "error.h"

void *__real_malloc(size_t); void *__real_calloc(size_t, size_t); void *__real_realloc(void *, size_t);
void *__real_memalign(size_t, size_t); void __real_free(void *); void __wrap_free(void *);

/* THE GRANULE ARENA. Graphics memory and the engine's page runs come in 64 KB units. As malloc blocks each of them was
 * followed by a hole of up to 64 KB (the next one's header and alignment), over 200 MB in a level. They are taken here
 * instead: 64 KB granules from the top of the heap downwards, while malloc grows from the bottom; fake_heap_end, where
 * libnx's sbrk stops, is the moving border. Guarded by newlib's allocator lock, which is recursive and covers sbrk. */
#include <string.h>
#include <reent.h>
#include <malloc.h>
#include <errno.h>
#include "heap_count.h"
#define GRAN      0x10000ull
#define GRANS_MAX (16ull << 30 >> 16)
extern char *fake_heap_start, *fake_heap_end;
void __malloc_lock(struct _reent *); void __malloc_unlock(struct _reent *);
void *_sbrk_r(struct _reent *, ptrdiff_t);
static uint32_t g_gran[GRANS_MAX];     /* length of the block that starts here; ~0 inside one; 0 free */
static char    *g_gbase, *g_gend;      /* granule 0, and the end of the heap */
static size_t   g_glo, g_gn, g_gused, g_gpeak;   /* the first granule that is the arena's; how many exist; in use; most */
/* Free runs on other cores. Publish the moving boundary independently of newlib's lock. */
static uintptr_t g_border;
static int in_arena(const void *p) {
  uintptr_t lo = __atomic_load_n(&g_border, __ATOMIC_ACQUIRE);
  return lo && (uintptr_t)p >= lo && (uintptr_t)p < (uintptr_t)g_gend;
}
/* every block of the malloc heap is counted when it is handed out and when it comes back */
static void *took(void *p) { if (p && !in_arena(p)) hc_add((int64_t)HC_CHUNK(p)); return p; }
static void  gave(void *p) { if (p) hc_add(-(int64_t)HC_CHUNK(p)); }
static void *gran_alloc(size_t size, size_t align) {
  const size_t need = (size + GRAN - 1) / GRAN, a = align > GRAN ? align / GRAN : 1;
  if (!need || need > GRANS_MAX || (align & (align - 1))) return NULL;
  void *p = NULL;
  __malloc_lock(_REENT);
  if (!g_gbase) {
    g_gbase = (char *)(((uintptr_t)fake_heap_start + (2u << 20) - 1) & ~(uintptr_t)((2u << 20) - 1));
    if (fake_heap_end <= g_gbase || (size_t)(fake_heap_end - g_gbase) / GRAN > GRANS_MAX) {
      g_gbase = NULL; __malloc_unlock(_REENT); return NULL;
    }
    g_gn = g_glo = (size_t)(fake_heap_end - g_gbase) / GRAN; g_gend = g_gbase + g_gn * GRAN;
  }
  size_t top = g_gn, at = SIZE_MAX;                      /* [i, top) is free */
  for (size_t i = g_gn; i > g_glo && at == SIZE_MAX; ) {
    i--;
    if (g_gran[i]) { top = i; continue; }
    if (top - i >= need) {
      size_t s = ((uintptr_t)(g_gbase + (top - need) * GRAN) / GRAN) & ~(a - 1);
      if (s >= (uintptr_t)g_gbase / GRAN + i) at = s - (uintptr_t)g_gbase / GRAN;
    }
  }
  if (at == SIZE_MAX && top >= need) {                   /* the border moves down */
    const uintptr_t start = (uintptr_t)(g_gbase + (top - need) * GRAN) & ~(uintptr_t)((a * GRAN) - 1);
    if (start >= (uintptr_t)g_gbase && start >= (uintptr_t)_sbrk_r(_REENT, 0)) {
      at = g_glo = (start - (uintptr_t)g_gbase) / GRAN;
      fake_heap_end = (char *)start;
      __atomic_store_n(&g_border, start, __ATOMIC_RELEASE);
    }
  }
  if (at != SIZE_MAX) {
    memset(g_gran + at, 0xff, need * sizeof *g_gran); g_gran[at] = (uint32_t)need;
    g_gused += need; if (g_gused > g_gpeak) g_gpeak = g_gused;
    p = g_gbase + at * GRAN;
  }
  __malloc_unlock(_REENT);
  return p;
}
static size_t gran_size(const void *p) { return g_gran[((const char *)p - g_gbase) / GRAN] * GRAN; }
size_t bp_usable_size(void *p) { return !p ? 0 : in_arena(p) ? gran_size(p) : malloc_usable_size(p); }
/* mmap users retain pointers into the prefix. Never use a moving realloc here. */
int bp_trim_granules(void *p, size_t keep) {
  if (!in_arena(p) || !keep) return 0;
  __malloc_lock(_REENT);
  const size_t at = ((char *)p - g_gbase) / GRAN, n = g_gran[at], left = (keep + GRAN - 1) / GRAN;
  if (left < n) {
    memset(g_gran + at + left, 0, (n - left) * sizeof *g_gran);
    g_gran[at] = left; g_gused -= n - left;
  }
  __malloc_unlock(_REENT);
  return 1;
}
static void gran_free(void *p) {
  __malloc_lock(_REENT);
  const size_t at = (size_t)((char *)p - g_gbase) / GRAN, n = g_gran[at];
  if (((char *)p - g_gbase) % GRAN || !n || n == UINT32_MAX) debugPrintf("[heap] *** free(%p): not a granule block\n", p);
  else {
    memset(g_gran + at, 0, n * sizeof *g_gran); g_gused -= n;
    while (g_glo < g_gn && !g_gran[g_glo]) g_glo++;
    fake_heap_end = g_gbase + g_glo * GRAN;
    __atomic_store_n(&g_border, (uintptr_t)fake_heap_end, __ATOMIC_RELEASE);
  }
  __malloc_unlock(_REENT);
}
void *page_alloc(size_t size) {                          /* the engine's commits */
  void *p = size >= GRAN && (size % GRAN == 0 || size >= 16 * GRAN) ? gran_alloc(size, GRAN) : NULL;
  return p || size >= 16 * GRAN ? p : took(__real_memalign(0x1000, size));
}
void page_free(void *p) { if (in_arena(p)) gran_free(p); else { gave(p); __real_free(p); } }

static unsigned g_failed;
static size_t   g_largest, g_last;
static void *checked(void *p, size_t size) {   /* no logging: it could allocate */
  if (!p && size) {
    __atomic_add_fetch(&g_failed, 1, __ATOMIC_RELAXED);
    __atomic_store_n(&g_last, size, __ATOMIC_RELAXED);
    if (size > __atomic_load_n(&g_largest, __ATOMIC_RELAXED)) __atomic_store_n(&g_largest, size, __ATOMIC_RELAXED);
  }
  return p;
}
void bp_alloc_fail_stats(unsigned *n, size_t *largest, size_t *last) {
  *n = __atomic_load_n(&g_failed, __ATOMIC_RELAXED); *largest = __atomic_load_n(&g_largest, __ATOMIC_RELAXED); *last = __atomic_load_n(&g_last, __ATOMIC_RELAXED);
}
/* HEAPWATCH=1: remember who allocated and freed what, and walk the whole heap every few ms, to catch the
 * first broken block close to the write that broke it. Debugging only. */
#ifndef HEAPWATCH
#define HEAPWATCH 0
#endif
#if HEAPWATCH
typedef struct { uintptr_t p; void *lr, *lr2; uint32_t size; uint32_t op; } HeapEv;
#define EVN (1u << 20)
static HeapEv g_ev[EVN]; static unsigned g_evn;
static void ev(void *p, size_t n, void *lr, int op) {
  void **fp = __builtin_frame_address(0), *lr2 = NULL;   /* this frame -> the wrapper -> its caller */
  #define NEAR(f, g) ((void **)(f) > (g) && (char *)(f) < (char *)(g) + 0x4000 && !((uintptr_t)(f) & 15))
  if (NEAR(fp[0], fp)) { void **f = fp[0]; if (NEAR(f[0], f)) lr2 = ((void **)f[0])[1]; }
  HeapEv *e = &g_ev[__atomic_fetch_add(&g_evn, 1, __ATOMIC_RELAXED) & (EVN - 1)];
  e->p = (uintptr_t)p; e->lr = lr; e->lr2 = lr2; e->size = (uint32_t)n; e->op = op;
}
extern size_t *__malloc_av_[]; extern char *__malloc_sbrk_base;
#include <reent.h>
void __malloc_lock(struct _reent *); void __malloc_unlock(struct _reent *);
static void history(uintptr_t a, uintptr_t b) {
  const unsigned end = g_evn; int shown = 0;
  for (unsigned k = 1; k < EVN && k <= end && shown < 24; k++) {
    HeapEv *e = &g_ev[(end - k) & (EVN - 1)];
    if (e->p < b && e->p + (e->size ? e->size : 1) > a) { shown++;
      debugPrintf("[hw]   -%u %s %p +%u from %p < %p\n", k, e->op ? "free " : "alloc", (void *)e->p, e->size, e->lr, e->lr2); }
  }
}
void heapwatch_walk(const char *why) {
  static unsigned pass; static int dead;
  for (int once = 1; once && !dead; once = 0) {
    __malloc_lock(_REENT);
    char *c = __malloc_sbrk_base, *prev = NULL; size_t *top = __malloc_av_[2]; int bad = 0; unsigned n = 0;
    while (c < (char *)top) {
      const size_t *h = (size_t *)c; const size_t sz = h[1] & ~(size_t)3;
      if (sz < 32 || (sz & 15) || c + sz > (char *)top) { bad = 1; break; }
      const size_t *nx = (size_t *)(c + sz);
      if (!(nx[1] & 1)) {                              /* this block is free */
        if (nx[0] != sz) { bad = 2; break; }
        const size_t *fd = (size_t *)h[2], *bk = (size_t *)h[3];
        if (!fd || !bk) { bad = 3; break; }
        if ((size_t *)fd[3] != h || (size_t *)bk[2] != h) { bad = 4; break; }
      }
      prev = c; c += sz; n++;
    }
    __malloc_unlock(_REENT);
    if (++pass % 100 == 1) debugPrintf("[hw] %s pass %u, %u blocks fine\n", why, pass, n);
    if (!bad) continue;
    dead = 1;
    const size_t *h = (size_t *)c, *q = (size_t *)prev;
    debugPrintf("[hw] *** BROKEN kind %d at %p: %zx %zx %zx %zx %zx %zx | previous %p: %zx %zx %zx %zx\n", bad, c, h[0], h[1], h[2], h[3], h[4], h[5], prev, q ? q[0] : 0, q ? q[1] : 0, q ? q[2] : 0, q ? q[3] : 0);
    size_t z = 0; while (c + z < (char *)top && z < 0x1000000 && !*(size_t *)(c + z)) z += 8;
    size_t zb = 0; while (c - zb > __malloc_sbrk_base && zb < 0x1000000 && !*(size_t *)(c - zb - 8)) zb += 8;
    debugPrintf("[hw] zeroes: %zu bytes before, %zu from it (%p..%p)\n", zb, z, c - zb, c + z);
    history((uintptr_t)c - (zb < 4096 ? zb : 4096), (uintptr_t)c + 64);
    debugPrintf("[hw] previous block's history\n"); if (prev) history((uintptr_t)prev, (uintptr_t)prev + 32);
    fatal_error("heap broken (%s), see debug.log", why);
  }
}
static int neighbours_bad(const size_t *p) {            /* what _free_r is about to unlink */
  const size_t *h = p - 2, *nx = (const size_t *)((const char *)h + (h[1] & ~(size_t)3));
  if (!(h[1] & 1)) { const size_t *b = (const size_t *)((const char *)h - h[0]); if (h[0] < 32 || !b[2] || !b[3]) return 1; }
  if (nx != __malloc_av_[2]) { const size_t *nn = (const size_t *)((const char *)nx + (nx[1] & ~(size_t)3)); if (!(nn[1] & 1) && (!nx[2] || !nx[3])) return 1; }
  return 0;
}
#define EV(p, n, op) ev(p, n, __builtin_return_address(0), op)
#elif MEMPROF
/* MEMPROF=1: who holds the big blocks of the C heap */
typedef struct { uintptr_t p; void *lr, *lr2; size_t size; } Big;
#define BIGN 65536
static Big g_big[BIGN]; static Mutex g_bigl;
static void ev(void *p, size_t n, void *lr, int op) {
  if (!p || (!op && n < 32768)) return;
  void **fp = __builtin_frame_address(0), *lr2 = NULL;
  #define NEAR(f, g) ((void **)(f) > (g) && (char *)(f) < (char *)(g) + 0x4000 && !((uintptr_t)(f) & 15))
  if (!op && NEAR(fp[0], fp)) { void **f = fp[0]; if (NEAR(f[0], f)) lr2 = ((void **)f[0])[1]; }
  mutexLock(&g_bigl);
  const unsigned h = (unsigned)((uintptr_t)p >> 4) * 2654435761u >> 16;
  for (unsigned k = 0; k < 64; k++) { Big *b = &g_big[(h + k) & (BIGN - 1)];
    if (op ? b->p == (uintptr_t)p : !b->p) { *b = op ? (Big){0} : (Big){ (uintptr_t)p, lr, lr2, n }; break; } }
  mutexUnlock(&g_bigl);
}
extern size_t *__malloc_av_[]; extern char *__malloc_sbrk_base;
#include <reent.h>
void __malloc_lock(struct _reent *); void __malloc_unlock(struct _reent *);
void heap_top(void) {
  static Big t[4096]; int n = 0; size_t used = 0, freed = 0, fbig = 0, small = 0;
  __malloc_lock(_REENT);
  for (char *c = __malloc_sbrk_base; c < (char *)__malloc_av_[2];) { const size_t z = ((size_t *)c)[1] & ~(size_t)3; if (z < 32) break;
    if (((size_t *)(c + z))[1] & 1) { used += z; if (z < 32768) small += z; } else { freed += z; if (z > fbig) fbig = z; } c += z; }
  __malloc_unlock(_REENT);
  mutexLock(&g_bigl);
  for (int i = 0; i < BIGN; i++) if (g_big[i].p) { int k = 0; while (k < n && (t[k].lr != g_big[i].lr || t[k].lr2 != g_big[i].lr2)) k++;
    if (k == n) { if (n == 4096) continue; t[n++] = (Big){ 0, g_big[i].lr, g_big[i].lr2, 0 }; } t[k].size += g_big[i].size; t[k].p++; }
  mutexUnlock(&g_bigl);
  extern char __start__;
  debugPrintf("[ctop] arena: used %zu MB (peak %zu) of %zu taken\n", g_gused >> 4, g_gpeak >> 4, (g_gn - g_glo) >> 4);
  debugPrintf("[ctop] C heap: used %zu MB (%zu in small blocks), free %zu (largest %zu)\n", used >> 20, small >> 20, freed >> 20, fbig >> 20);
  for (int r = 0; r < 24; r++) { int m = -1; for (int k = 0; k < n; k++) if (t[k].size && (m < 0 || t[k].size > t[m].size)) m = k; if (m < 0) break;
    debugPrintf("[ctop] %7zu KB %5zu x from 0x%zx < 0x%zx\n", t[m].size >> 10, (size_t)t[m].p, (char *)t[m].lr - &__start__, (char *)t[m].lr2 - &__start__); t[m].size = 0; }
}
#define EV(p, n, op) ev(p, n, __builtin_return_address(0), op)
#else
#define EV(p, n, op) ((void)0)
#endif
/* Between the border and malloc's top there may be too little left while the arena has holes: big blocks may use those. */
void *__wrap_malloc(size_t n) { void *p = took(__real_malloc(n)); if (!p && n >= GRAN / 2) p = gran_alloc(n, GRAN); checked(p, n); EV(p, n, 0); return p; }
void *__wrap_calloc(size_t n, size_t s) {
  if (s && n > SIZE_MAX / s) { errno = ENOMEM; return checked(NULL, SIZE_MAX); }
  const size_t z = n * s;
  void *p = took(__real_calloc(n, s));
  if (!p && z >= GRAN / 2 && z != SIZE_MAX && (p = gran_alloc(z, GRAN))) memset(p, 0, z);
  checked(p, z); EV(p, z, 0); return p;
}
void *__wrap_realloc(void *o, size_t n) {
  if (o && in_arena(o)) {
    const size_t old = gran_size(o);
    if (n && n <= old && n > old / 2) return o;
    void *p = n ? __wrap_malloc(n) : NULL;
    if (p) memcpy(p, o, n < old ? n : old);
    if (p || !n) __wrap_free(o);
    return p;
  }
  EV(o, 0, 1);
  const int64_t was = o ? (int64_t)HC_CHUNK(o) : 0;
  void *p = __real_realloc(o, n);
  if (p) hc_add((int64_t)HC_CHUNK(p) - was);
  else if (!n) hc_add(-was);                             /* it was a free */
  if (!p && o && n >= GRAN / 2 && (p = gran_alloc(n, GRAN))) {
    const size_t old = malloc_usable_size(o);
    memcpy(p, o, n < old ? n : old); gave(o); __real_free(o);
  }
  checked(p, n); EV(p, n, 0); return p;
}
void *__wrap_memalign(size_t a, size_t n) {
  void *p = checked(a >= GRAN ? gran_alloc(n, a) : took(__real_memalign(a ? a : 8, n)), n);
  EV(p, n, 0); return p;
}

/* A block given back must still look like one: its size is sane and the next block says it is in use.
 * Anything else is a double free or an overwritten header; freeing it would break the heap for every
 * later caller, so it is reported and kept instead. Two loads per free. */
static void bad_free(const size_t *p, void *from) {
  static int told;
  if (__atomic_add_fetch(&told, 1, __ATOMIC_RELAXED) > 20) return;
  debugPrintf("[heap] *** free(%p) from %p: not a live block; header %zx %zx data %zx %zx %zx %zx\n",
              (void *)p, from, p[-2], p[-1], p[0], p[1], p[2], p[3]);
  void **fp = __builtin_frame_address(0);
  for (int i = 0; i < 12 && fp && !((uintptr_t)fp & 15); i++, fp = fp[0]) debugPrintf("[heap]   %p\n", fp[1]);
}
/* nvMapClose returns void even if restoring the cache attribute failed.
 * Check full pages on the actual free, after any driver-side recycling.
 * Never hand borrowed or uncached storage back to either allocator. */
static int reusable(void *ptr, size_t size) {
  uintptr_t a = (uintptr_t)ptr, end = a + (size & ~(size_t)0xfff);
  while (a < end) {
    MemoryInfo mi = {0}; u32 pi;
    Result rc = svcQueryMemory(&mi, &pi, a);
    if (R_FAILED(rc) || mi.attr || mi.perm != Perm_Rw || mi.addr + mi.size <= a) {
      debugPrintf("[heap] quarantined %p +%zu at %p attr=%x perm=%x rc=%x\n",
                  ptr, size, (void *)a, mi.attr, mi.perm, rc);
      return 0;
    }
    a = mi.addr + mi.size;
  }
  return 1;
}
void  __wrap_free(void *ptr) {
  if (!ptr) return;
  if (in_arena(ptr)) {
    const size_t n = gran_size(ptr);
    if (n <= GRANS_MAX * GRAN && !reusable(ptr, n)) return;
    EV(ptr, 0, 1); gran_free(ptr); return;
  }
  const size_t *p = ptr;
  const size_t size = p[-1] & ~(size_t)3;
  if (((uintptr_t)p & 15) || size < 32 || (size & 15) || size > 0x100000000ull ||
      !(*(const size_t *)((const char *)p + size - 8) & 1)) { bad_free(p, __builtin_return_address(0)); return; }
#if HEAPWATCH
  __malloc_lock(_REENT); const int nb = neighbours_bad(p); __malloc_unlock(_REENT);
  if (nb) heapwatch_walk("free");
#endif
  if (!((uintptr_t)ptr & 0xfff) && !reusable(ptr, size - 8)) return;
  EV(ptr, size - 8, 1);
  hc_add(-(int64_t)size);
  __real_free(ptr);
}

/* memory the graphics driver holds (its cache of free buffers included) */
static size_t g_gpu, g_gpu_peak;
Result __real_nvMapCreate(NvMap *m, void *cpu, u32 size, u32 align, NvKind kind, bool cached);
void   __real_nvMapClose(NvMap *m);
Result __wrap_nvMapCreate(NvMap *m, void *cpu, u32 size, u32 align, NvKind kind, bool cached) {
  const Result rc = __real_nvMapCreate(m, cpu, size, align, kind, cached);
  if (R_SUCCEEDED(rc)) {
    const size_t now = __atomic_add_fetch(&g_gpu, size, __ATOMIC_RELAXED);
    size_t peak = __atomic_load_n(&g_gpu_peak, __ATOMIC_RELAXED);
    while (now > peak && !__atomic_compare_exchange_n(&g_gpu_peak, &peak, now, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
  }
  return rc;
}
void __wrap_nvMapClose(NvMap *m) {
  if (m->has_init && m->cpu_addr) __atomic_sub_fetch(&g_gpu, m->size, __ATOMIC_RELAXED);
  __real_nvMapClose(m);
}
extern size_t *__malloc_av_[];
void bp_heap_stats(size_t *reach, size_t *total, size_t *gpu, size_t *gpu_peak) {   /* no locks: the watchdog asks */
  *reach = (size_t)((char *)__malloc_av_[2] - fake_heap_start) + g_gused * GRAN;
  *total = (size_t)((g_gend ? g_gend : fake_heap_end) - fake_heap_start);
  *gpu = __atomic_load_n(&g_gpu, __ATOMIC_RELAXED); *gpu_peak = __atomic_load_n(&g_gpu_peak, __ATOMIC_RELAXED);
}

/* What the driver calls free memory (os_get_available_system_memory): the heap up to the border, less what malloc has
 * handed out. The same number as Mesa's, without its walk. Only the render thread asks. */
uint64_t bp_heap_free(void) {
  static uint64_t walked;
  const uint64_t now = armGetSystemTick();
  if (!walked || (hc_stale() && armTicksToNs(now - walked) > 5000000000ull)) {
    __malloc_lock(_REENT);
    const struct mallinfo m = mallinfo();
    const int64_t off = hc_set((uint64_t)m.uordblks);
    __malloc_unlock(_REENT);
    debugPrintf("[heap] walked in %llu ms: %llu MB in use, the count was off by %lld KB\n",
                (unsigned long long)(armTicksToNs(armGetSystemTick() - now) / 1000000), (unsigned long long)m.uordblks >> 20,
                walked ? (long long)(off / 1024) : 0ll);
    walked = now ? now : 1;
  }
  const uint64_t span = (uint64_t)(fake_heap_end - fake_heap_start);
  const uint64_t most = (uint64_t)((char *)__malloc_av_[2] - fake_heap_start);
  const uint64_t used = hc_used(most);
  return used < span ? span - used : 0;
}

/* newlib's allocator lock, with its owner visible: diag.c must not stop a thread that has it */
struct _reent;
void __real___malloc_lock(struct _reent *); void __real___malloc_unlock(struct _reent *);
/* Mark the whole operation, including the instructions just after acquire and just before release. */
extern void diag_malloc_depth(int delta);
void __wrap___malloc_lock(struct _reent *r) { diag_malloc_depth(1); __real___malloc_lock(r); }
void __wrap___malloc_unlock(struct _reent *r) { __real___malloc_unlock(r); diag_malloc_depth(-1); }

#define E(name) void *egl##name(void) { return NULL; }
E(SwapInterval) E(QueryString) E(GetProcAddress) E(GetError) E(CreatePbufferSurface) E(ChooseConfig) E(WaitNative) E(WaitGL)
E(Terminate) E(SwapBuffers) E(QueryAPI) E(MakeCurrent) E(Initialize) E(GetPlatformDisplay) E(GetDisplay) E(GetConfigAttrib)
E(DestroySurface) E(DestroyContext) E(CreateWindowSurface) E(CreateContext) E(BindAPI) E(SurfaceAttrib) E(GetCurrentSurface) E(GetCurrentContext)
