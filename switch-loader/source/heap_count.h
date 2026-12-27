/* heap_count.h -- how many bytes of the malloc heap are in use, without walking it.
 *
 * mallinfo() visits every free block with the heap lock held: 27-40 ms on the Island, on the render thread. Here every
 * block is counted instead, in newlib's own four functions (ld --wrap): malloc, calloc, aligned_alloc, strdup, stdio and
 * the rest all end there, so nothing is allocated uncounted and freed counted. They call each other (memalign takes a
 * large block and frees both ends), so each one sets the count from what it was at the start and from the block it
 * returns. Always under the heap lock, which is recursive: a walk under the same lock sees the same moment.
 *
 * From newlib as built by devkitPro (checked in its machine code): the word in front of a block is its size and two
 * flags; realloc(p, 0) shrinks the block and does not free it; a realloc that fails leaves the old block alone.
 * tests/test_heap_count.c. MIT. */
#pragma once
#include <stddef.h>
#include <stdint.h>
struct _reent;
#ifndef HC_CHUNK
#define HC_CHUNK(p) ((int64_t)(((const size_t *)(p))[-1] & ~(size_t)3))
#endif
#define HC_MOVED (64ll << 20)
static int64_t hc_n, hc_at;            /* in use now; at the last walk. Written with the heap lock held */

static inline int64_t hc_get(void) { return __atomic_load_n(&hc_n, __ATOMIC_RELAXED); }
static inline void hc_put(int64_t n) { __atomic_store_n(&hc_n, n, __ATOMIC_RELAXED); }
/* has it moved enough to look again whether the count is still right? */
static inline int hc_stale(void) {
  const int64_t d = hc_get() - __atomic_load_n(&hc_at, __ATOMIC_RELAXED);
  return d > HC_MOVED || d < -HC_MOVED;
}
/* the number from a walk, heap lock held since before it; returns how far off the count was */
static inline int64_t hc_set(int64_t used) {
  const int64_t off = used - hc_get();
  hc_put(used); __atomic_store_n(&hc_at, used, __ATOMIC_RELAXED);
  return off;
}

void *__real__malloc_r(struct _reent *, size_t);           void *__wrap__malloc_r(struct _reent *, size_t);
void *__real__memalign_r(struct _reent *, size_t, size_t); void *__wrap__memalign_r(struct _reent *, size_t, size_t);
void *__real__realloc_r(struct _reent *, void *, size_t);  void *__wrap__realloc_r(struct _reent *, void *, size_t);
void  __real__free_r(struct _reent *, void *);             void  __wrap__free_r(struct _reent *, void *);

void *__wrap__malloc_r(struct _reent *r, size_t n) {
  HC_LOCK(r);
  const int64_t was = hc_get();
  void *p = __real__malloc_r(r, n);
  hc_put(was + (p ? HC_CHUNK(p) : 0));
  HC_UNLOCK(r);
  return p;
}
void *__wrap__memalign_r(struct _reent *r, size_t a, size_t n) {
  HC_LOCK(r);
  const int64_t was = hc_get();
  void *p = __real__memalign_r(r, a, n);
  hc_put(was + (p ? HC_CHUNK(p) : 0));
  HC_UNLOCK(r);
  return p;
}
void *__wrap__realloc_r(struct _reent *r, void *o, size_t n) {
  HC_LOCK(r);
  const int64_t was = hc_get(), old = o ? HC_CHUNK(o) : 0;
  void *p = __real__realloc_r(r, o, n);
  hc_put(p ? was - old + HC_CHUNK(p) : was);
  HC_UNLOCK(r);
  return p;
}
void __wrap__free_r(struct _reent *r, void *p) {
  if (!p) return;
  HC_LOCK(r);
  hc_put(hc_get() - HC_CHUNK(p));
  __real__free_r(r, p);
  HC_UNLOCK(r);
}
