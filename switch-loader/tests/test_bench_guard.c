/* gcc -std=gnu11 -Wall -fsanitize=undefined,address test_bench_guard.c -o t && ./t
 * When the guard ends a benchmark, and that normal play never starts it (read from main.c). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../source/bench_guard.h"
static char *text(const char *p) { FILE *f = fopen(p, "rb"); assert(f); char *b = calloc(1, 1 << 20); assert(fread(b, 1, (1 << 20) - 1, f)); fclose(f); return b; }
static int count(const char *s, const char *w) { int n = 0; while ((s = strstr(s, w))) { n++; s += strlen(w); } return n; }
int main(void) {
  const uint64_t L = GUARD_TOTAL_S;
  assert(!guard_verdict(1, 0, 0, L) && !guard_verdict(370, 0, 0, L));               /* a first launch copies files */
  assert(guard_verdict(GUARD_FIRST_FRAME_S, 0, 0, L));
  assert(!guard_verdict(500, 0, 1, L) && !guard_verdict(500, 35, 1, L));            /* a loading screen */
  assert(guard_verdict(500, GUARD_STALL_S, 1, L) && !guard_verdict(500, GUARD_STALL_S - 1, 1, L));
  assert(!guard_verdict(L - 1, 0, 1, L) && guard_verdict(L, 0, 1, L) && guard_verdict(60, 0, 0, 60) && !guard_verdict(59, 0, 0, 60));
  char *m = text("../source/main.c"), *g = text("../source/bench_guard.c");
  assert(count(m, "bench_guard_start(") == 1 && strstr(m, "if (bp_no_saves) bench_guard_start();"));
  assert(strstr(m, "bp_config_load();") < strstr(m, "bench_guard_start("));
  const char *q = strstr(g, "spawn(&g_quitter"), *x = strstr(g, "svcExitProcess();"); assert(q && x && q < x);   /* asks, then ends */
  free(m); free(g); puts("ok"); return 0;
}
