/* Debug only (DEFINES=-DMEMPROF=1): who holds the engine's memory. Replaces Unity's three allocation entry points with
 * the same calls into its MemoryManager plus a table of live blocks, and prints the largest call sites. */
#include <stddef.h>
#include "util.h"
#if MEMPROF
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include "so_util.h"

extern so_module unity_mod;
#define U(off) ((uintptr_t)unity_mod.load_virtbase + (off))
#define MM (*(void **)U(0x1c1a900))
#define ALLOCATE   ((void *(*)(void *, size_t, size_t, u64, int, const char *, int))U(0x106ca64))
#define REALLOCATE ((void *(*)(void *, void *, size_t, size_t, u64, int, const char *, int))U(0x106ccf8))
#define DEALLOCATE ((void (*)(void *, void *, u64, const char *, int))U(0x106cf74))
#define LAZY       ((void (*)(void))U(0x106cfb4))

typedef struct { u64 p; u32 size; u32 site; } Block;
typedef struct { u32 pc, label; u64 live; u32 n; } Site;
#define BLOCKS (1u << 21)
#define SITES  (1u << 15)
static Block *g_b; static Site *g_s; static Mutex g_l; static u64 g_live, g_next = 256ull << 20; static u32 g_nb;

static u32 slot(u64 p) { return (u32)((p >> 4) * 0x9E3779B97F4A7C15ull >> 43); }
static void add(void *p, size_t size, u64 label, uintptr_t pc) {
  if (!p) return;
  mutexLock(&g_l);
  if (!g_b) { g_b = calloc(BLOCKS, sizeof *g_b); g_s = calloc(SITES, sizeof *g_s); }
  const u32 rel = (u32)(pc - (uintptr_t)unity_mod.load_virtbase), lab = (u32)label & 0xffff;
  u32 s = (rel * 2654435761u ^ lab * 40503u) & (SITES - 1);
  while (g_s[s].pc && (g_s[s].pc != rel || g_s[s].label != lab)) s = (s + 1) & (SITES - 1);
  g_s[s].pc = rel; g_s[s].label = lab; g_s[s].live += size; g_s[s].n++;
  u32 i = slot((u64)p); while (g_b[i].p && g_b[i].p != (u64)p) i = (i + 1) & (BLOCKS - 1);
  if (!g_b[i].p) g_nb++;
  g_b[i] = (Block){ (u64)p, (u32)size, s }; g_live += size;
  mutexUnlock(&g_l);
}
static void del(void *p) {
  if (!p) return;
  mutexLock(&g_l);
  u32 i = slot((u64)p); while (g_b && g_b[i].p && g_b[i].p != (u64)p) i = (i + 1) & (BLOCKS - 1);
  if (g_b && g_b[i].p) {
    g_s[g_b[i].site].live -= g_b[i].size; g_s[g_b[i].site].n--; g_live -= g_b[i].size; g_nb--;
    for (u32 j = i;;) {                      /* backward-shift deletion: no tombstones */
      j = (j + 1) & (BLOCKS - 1);
      if (!g_b[j].p) break;
      const u32 k = slot(g_b[j].p);
      if (i <= j ? (i < k && k <= j) : (i < k || k <= j)) continue;
      g_b[i] = g_b[j]; i = j;
    }
    g_b[i].p = 0;
  }
  mutexUnlock(&g_l);
}
void engine_mem_dump(const char *why) {
  static Site top[70];
  mutexLock(&g_l);
  int n = 0;
  for (u32 i = 0; g_s && i < SITES; i++) if (g_s[i].live) {
    int k = n < 70 ? n++ : 69; if (k == 69 && n == 70 && top[69].live >= g_s[i].live) continue;
    while (k && top[k - 1].live < g_s[i].live) { top[k] = top[k - 1]; k--; }
    top[k] = g_s[i];
  }
  const u64 live = g_live; const u32 nb = g_nb;
  mutexUnlock(&g_l);
  debugPrintf("[memprof] %s: %lu MB in %u blocks\n", why, live >> 20, nb);
  for (int i = 0; i < n; i++) debugPrintf("[memprof]  %7lu KB %8u  label %3u  0x%x\n", top[i].live >> 10, top[i].n, top[i].label, top[i].pc);
}
static void grown(void) { if (g_live > g_next) { g_next = g_live + (150ull << 20); engine_mem_dump("growing"); } }

/* vector<uint8_t>::reserve_impl says nothing: name its caller (saved lr at its sp + 0). */
static uintptr_t who(uintptr_t pc, const void *cfa) {
  return pc - (uintptr_t)unity_mod.load_virtbase == 0x7325fc ? *(const uintptr_t *)cfa : pc;
}
static void *h_malloc(size_t size, size_t align, u64 label, int opts, const char *file, int line) {
  if (!MM) LAZY();
  void *p = ALLOCATE(MM, size, align, label & 0xffff, opts, file, line);
  add(p, size, label, who((uintptr_t)__builtin_return_address(0), __builtin_dwarf_cfa())); grown();
  return p;
}
static void *h_realloc(void *old, size_t size, size_t align, u64 label, int opts, const char *file, int line) {
  if (!MM) LAZY();
  del(old);
  void *p = REALLOCATE(MM, old, size, align, label & 0xffff, opts, file, line);
  if (size) add(p, size, label, who((uintptr_t)__builtin_return_address(0) == U(0x7325d0) ? U(0x7325fc) : (uintptr_t)__builtin_return_address(0), __builtin_dwarf_cfa()));
  return p;
}
static void h_free(void *p, u64 label, const char *file, int line) {
  if (!MM) LAZY();
  del(p); DEALLOCATE(MM, p, label & 0xffff, file, line);
}
void engine_mem_install(void (*jump)(uint32_t off, void *fn)) {
  jump(0x106c810, h_malloc); jump(0x106cc78, h_realloc); jump(0x106c89c, h_free);
}
#endif
