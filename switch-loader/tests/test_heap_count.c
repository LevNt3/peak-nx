/* gcc -O1 -fsanitize=undefined -Wall -pthread test_heap_count.c -o t && GLIBC_TUNABLES=glibc.malloc.tcache_count=0 ./t
 * Runs the wrappers of heap_count.h over glibc's allocator, whose blocks have the same header, and compares the count
 * with the library's own number: at every step, and while other threads allocate. It does not run newlib; what was
 * checked there by reading is in heap_count.h. (ThreadSanitizer cannot run this: it brings its own malloc.) */
#define _GNU_SOURCE
#include <malloc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER_NP;
#define HC_LOCK(r)   pthread_mutex_lock(&lock)
#define HC_UNLOCK(r) pthread_mutex_unlock(&lock)
#define HC_CHUNK(p)  ((int64_t)(((const size_t *)(p))[-1] & ~(size_t)7))      /* glibc keeps three flag bits */
#include "../source/heap_count.h"
#define MALLOC(n) __wrap__malloc_r(NULL, n)
#define FREE(p) __wrap__free_r(NULL, p)
#define REALLOC(p, n) __wrap__realloc_r(NULL, p, n)
#define MEMALIGN(a, n) __wrap__memalign_r(NULL, a, n)

/* like newlib's: memalign and a moving realloc go through the counted malloc and free; realloc to 0 shrinks */
static int fail;
void *__real__malloc_r(struct _reent *r, size_t n) { return fail ? NULL : malloc(n); }
void  __real__free_r(struct _reent *r, void *p) { free(p); }
void *__real__memalign_r(struct _reent *r, size_t a, size_t n) {
  if (fail) return NULL;
  void *t = MALLOC(n / 2 + 1), *p = memalign(a, n);                           /* something inside comes and goes */
  FREE(t); return p;
}
void *__real__realloc_r(struct _reent *r, void *o, size_t n) {
  if (!o) return MALLOC(n);
  if (fail) return NULL;
  if (n > 5000) { void *p = MALLOC(n); const size_t k = malloc_usable_size(o); memcpy(p, o, k < n ? k : n); FREE(o); return p; }
  return realloc(o, n ? n : 1);
}

static int64_t off(void) {              /* the walk and the count of one moment */
  HC_LOCK(0); const int64_t d = (int64_t)mallinfo2().uordblks - hc_get(); HC_UNLOCK(0); return d;
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s (off by %lld)\n", __LINE__, #c, (long long)off()); exit(1); } } while (0)

static int stop;
static pthread_barrier_t go;           /* creating a thread allocates behind the count: first all of them, then a walk */
static void *worker(void *arg) {
  pthread_barrier_wait(&go); pthread_barrier_wait(&go);
  unsigned s = (unsigned)(uintptr_t)arg; enum { N = 2000 }; void **b = MALLOC(N * sizeof *b); memset(b, 0, N * sizeof *b);
  for (int i = 0; i < 150000; i++) {
    const int k = rand_r(&s) % N; const size_t n = (size_t)(rand_r(&s) % 9000);
    switch (rand_r(&s) % 5) {
      case 0: FREE(b[k]); b[k] = MALLOC(n); break;
      case 1: FREE(b[k]); b[k] = MEMALIGN((size_t)16 << rand_r(&s) % 9, n + 1); break;
      case 2: b[k] = REALLOC(b[k], n); break;
      case 3: b[k] = REALLOC(b[k], 0); break;
      default: FREE(b[k]); b[k] = NULL;
    }
    if (b[k]) memset(b[k], 1, 1);
  }
  for (int k = 0; k < N; k++) FREE(b[k]);
  FREE(b); return NULL;
}
static void *asker(void *arg) {         /* like bp_heap_free: reads without the lock, sometimes walks */
  int64_t *bad = arg; unsigned s = 7;
  pthread_barrier_wait(&go); pthread_barrier_wait(&go);
  while (!__atomic_load_n(&stop, __ATOMIC_RELAXED)) {
    if (hc_get() < 0) bad[0]++;
    if (hc_stale() || rand_r(&s) % 64 == 0) { HC_LOCK(0); if (hc_set((int64_t)mallinfo2().uordblks)) bad[1]++; HC_UNLOCK(0); }
  }
  return NULL;
}

int main(void) {
  mallopt(M_ARENA_MAX, 1); mallopt(M_MXFAST, 0); mallopt(M_MMAP_THRESHOLD, 1 << 30); mallopt(M_TRIM_THRESHOLD, 1 << 30);
  free(malloc(100000)); puts("one thread");
  hc_set((int64_t)mallinfo2().uordblks); CHECK(!off());
  void *p = MALLOC(0); CHECK(p && !off());                 p = REALLOC(p, 100); CHECK(p && !off());
  p = REALLOC(p, 6000); CHECK(p && !off());                p = REALLOC(p, 40);  CHECK(p && !off());
  int64_t n = hc_get(); fail = 1;
  CHECK(!REALLOC(p, 9000) && hc_get() == n && !off());     CHECK(!REALLOC(NULL, 9) && hc_get() == n);
  CHECK(!MALLOC(9) && !MEMALIGN(64, 9) && hc_get() == n);  fail = 0;
  void *q = REALLOC(p, 0); CHECK(q && hc_get() <= n && !off()); FREE(q); FREE(NULL); CHECK(!off());
  for (int a = 16; a <= 65536; a *= 2) { p = MEMALIGN((size_t)a, 777); CHECK((uintptr_t)p % (unsigned)a == 0 && !off()); FREE(p); CHECK(!off()); }
  hc_at = hc_get(); CHECK(!hc_stale()); hc_at -= HC_MOVED + 1; CHECK(hc_stale()); hc_at = hc_get();

  puts("three threads allocate, two ask"); pthread_t t[5]; int64_t bad[2][2] = {{0}};
  pthread_barrier_init(&go, NULL, 6);
  for (uintptr_t i = 0; i < 3; i++) pthread_create(&t[i], NULL, worker, (void *)(i + 1));
  for (int i = 0; i < 2; i++) pthread_create(&t[3 + i], NULL, asker, bad[i]);
  pthread_barrier_wait(&go); hc_set((int64_t)mallinfo2().uordblks); pthread_barrier_wait(&go);
  for (int i = 0; i < 3; i++) pthread_join(t[i], NULL);
  __atomic_store_n(&stop, 1, __ATOMIC_RELAXED); pthread_join(t[3], NULL); pthread_join(t[4], NULL);
  if (bad[0][0] + bad[1][0] + bad[0][1] + bad[1][1]) { puts("FAIL: a walk disagreed with the count"); return 1; }
  puts("ok"); return 0;
}
