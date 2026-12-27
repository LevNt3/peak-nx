/* gcc -fsanitize=undefined -Wall test_heap_count.c -o t && GLIBC_TUNABLES=glibc.malloc.tcache_count=0 ./t
 * The count of heap_count.h against the C library's own, over random work. */
#define HC_CHUNK(p) (((const size_t *)(p))[-1] & ~(size_t)7)      /* glibc keeps three flag bits */
#include "../source/heap_count.h"
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define N 40000
static void *b[N];
static int64_t truth(void) { return (int64_t)mallinfo2().uordblks; }
int main(void) {
  mallopt(M_MXFAST, 0); mallopt(M_MMAP_THRESHOLD, 1 << 30); mallopt(M_TRIM_THRESHOLD, 1 << 30);
  void *foreign[500]; srand(1);
  int64_t worst = 0; hc_set((uint64_t)truth());
  int walks = 0;
  for (int i = 0; i < 2000000; i++) {
    const int k = rand() % N; const size_t n = (size_t)(rand() % 9000) + 1;
    switch (rand() % 3) {
      case 0: if (b[k]) { hc_add(-(int64_t)HC_CHUNK(b[k])); free(b[k]); }
              b[k] = malloc(n); hc_add((int64_t)HC_CHUNK(b[k])); break;
      case 1: { const int64_t old = b[k] ? (int64_t)HC_CHUNK(b[k]) : 0; b[k] = realloc(b[k], n); hc_add((int64_t)HC_CHUNK(b[k]) - old); break; }
      default: if (b[k]) { hc_add(-(int64_t)HC_CHUNK(b[k])); free(b[k]); b[k] = NULL; }
    }
    if (i % 1000 == 0) {
      if (hc_stale()) { hc_set((uint64_t)truth()); walks++; }
      const int64_t d = llabs((int64_t)hc_used(1ull << 40) - truth()); if (d > worst) worst = d;
    }
  }
  if (worst) { printf("FAIL: off by up to %lld bytes\n", (long long)worst); return 1; }
  for (int i = 0; i < 500; i++) foreign[i] = malloc(1000);         /* not counted, like strdup */
  for (int i = 0; i < 500; i++) { hc_add(-(int64_t)HC_CHUNK(foreign[i])); free(foreign[i]); }   /* freed, and counted */
  const int64_t off = (int64_t)hc_used(1ull << 40) - truth();
  hc_set((uint64_t)truth());
  if ((int64_t)hc_used(1ull << 40) != truth()) { puts("FAIL: a walk does not set it right"); return 1; }
  hc_add(-(1ll << 40)); if (hc_used(100) != 0) return 1;
  hc_add(2ll << 40);    if (hc_used(100) != 100 || !hc_stale()) return 1;
  printf("ok: exact over 2M operations, %d walks; 500 uncounted blocks put it off by %lld until the next walk\n", walks, (long long)off);
  return 0;
}
