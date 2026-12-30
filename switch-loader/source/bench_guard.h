/* bench_guard.h -- a benchmark that plays by itself has nobody to close it when it hangs. MIT. */
#pragma once
#include <stdint.h>

/* The longest gap between two frames in 11 runs on a Switch was 10 s; copying files on a first launch took 370 s, before the first frame. */
enum { GUARD_STALL_S = 120, GUARD_FIRST_FRAME_S = 420, GUARD_TOTAL_S = 1200 };

/* Why the benchmark must end now, or NULL. Seconds since the start, since the last frame, and whether there was a frame at all. */
static inline const char *guard_verdict(uint64_t run, uint64_t still, int drawn, uint64_t limit) {
  if (run >= limit) return "it runs too long";
  if (!drawn) return run >= GUARD_FIRST_FRAME_S ? "there is no first frame" : 0;
  return still >= GUARD_STALL_S ? "no new frame" : 0;
}

extern int bp_no_saves;                     /* bp_config.c: set by bench = island */
extern int bp_bench_limit;                  /* seconds; bench_limit in config.txt can only shorten it */
void bench_guard_start(void);               /* only with bench = island; normal play has no such thread */
