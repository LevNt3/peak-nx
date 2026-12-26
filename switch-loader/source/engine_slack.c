/* MEMPROF only. Mirror MemoryManager::GetTotal{Allocated,Reserved}Memory in
 * 6000.3.15f1 arm64, splitting dual heaps into their two underlying heaps. */
#if MEMPROF
#include <switch.h>
#include "so_util.h"
#include "util.h"
extern so_module unity_mod;
#define U(off) ((uintptr_t)unity_mod.load_virtbase + (off))
typedef size_t (*Counter)(void *);
/* TLSAllocator::GetReservedMemorySize walks a locked list of stack allocators.
 * Copy the sizes before logging, so worker startup never waits on the log. */
static void stacks(void **tls) {
  void *lock;
  size_t sizes[128], n = 0;
  ((void (*)(void **, void *))U(0x73242c))(&lock, tls + 34);
  for (void **node = tls[11]; node != tls + 10 && n < 128; node = node[1]) {
    size_t *stack = node[2];
    sizes[n++] = __atomic_load_n(stack + 20, __ATOMIC_ACQUIRE) >> 10;
  }
  ((void (*)(void **))U(0x732524))(&lock);
  for (size_t i = 0; i < n; i++) {
    size_t count = 1;
    for (size_t j = i + 1; j < n; )
      if (sizes[j] == sizes[i]) { count++; sizes[j] = sizes[--n]; }
      else j++;
    debugPrintf("[slack] TLS %zu x %zu KiB\n", count, sizes[i]);
  }
}
static void report(void *a) {
  if (!a) return;
  Counter *vt = *(Counter **)a;
  uintptr_t fn = (uintptr_t)vt[9] - (uintptr_t)unity_mod.load_virtbase;
  if (fn == 0x106b2f4) {
    report(((void **)a)[11]);
    report(((void **)a)[12]);
    return;
  }
  if (fn == 0x1068680) stacks(a);
  size_t block = fn == 0x10705f8 ? ((size_t *)a)[28] >> 10 : 0;
  debugPrintf("[slack] %.63s block=%zu used=%zu reserved=%zu KiB\n",
              (char *)a + 8, block, vt[9](a) >> 10, vt[10](a) >> 10);
}
void engine_slack_report(void) {
  void **mm = *(void ***)((uintptr_t)unity_mod.load_virtbase + 0x1c1a900);
  if (!mm) return;
  debugPrintf("[slack] IL2CPP GC used=%zu heap=%zu KiB\n",
              ((size_t (*)(void))U(0xa1ecdc))() >> 10, ((size_t (*)(void))U(0xa1ecec))() >> 10);
  report(mm[4]); report(mm[6]); report(mm[3]); report(mm[55]);
  for (int i = 0; i < *(int *)mm; i++) report(mm[7 + i]);
}
#endif
