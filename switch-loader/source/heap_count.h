/* heap_count.h -- how many bytes of the malloc heap are in use, without walking it.
 *
 * mallinfo() visits every block with the heap lock held: 27-40 ms on the Island, on the render thread. The wrappers in
 * alloc_wrap.c count instead. The C library also allocates behind their back (strdup and the like, whose blocks come
 * back through free), so a walk sets the count right: at the first question, and once the heap has moved by HC_MOVED
 * since the last one, which is while a level loads. tests/test_heap_count.c. MIT. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifndef HC_CHUNK                       /* size of a block, from the header in front of it (newlib) */
#define HC_CHUNK(p) (((const size_t *)(p))[-1] & ~(size_t)3)
#endif
#define HC_MOVED (64ll << 20)
static int64_t hc_n, hc_at, hc_bias;   /* counted now; at the last walk; what the count was off by then */

static inline void hc_add(int64_t n) { __atomic_add_fetch(&hc_n, n, __ATOMIC_RELAXED); }
static inline int hc_stale(void) {     /* has it moved enough to be worth a walk? */
  const int64_t d = __atomic_load_n(&hc_n, __ATOMIC_RELAXED) - hc_at;
  return d > HC_MOVED || d < -HC_MOVED;
}
/* the true number, from a walk; returns how far the answer was off */
static inline int64_t hc_set(uint64_t used) {
  const int64_t n = __atomic_load_n(&hc_n, __ATOMIC_RELAXED), off = (int64_t)used - (n + hc_bias);
  hc_at = n; hc_bias += off;
  return off;
}
static inline uint64_t hc_used(uint64_t most) {   /* never below 0 nor above what malloc has taken so far */
  const int64_t n = __atomic_load_n(&hc_n, __ATOMIC_RELAXED) + hc_bias;
  return n < 0 ? 0 : (uint64_t)n > most ? most : (uint64_t)n;
}
