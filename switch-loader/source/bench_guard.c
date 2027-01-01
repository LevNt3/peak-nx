/* bench_guard.c -- with bench = island only: ends PEAK when it stands still or runs too long, so the Switch gets back to HOME
 * without anybody there. It asks the system first (nx_quit); if a stuck thread holds that up, the process ends itself 10 s later.
 * It cannot help when the system itself hangs. MIT. */
#include <switch.h>

#include "bench_guard.h"
#include "clocks.h"
#include "diag.h"
#include "util.h"

int bp_bench_limit = GUARD_TOTAL_S;
static Thread g_guard, g_quitter;

static void quitter(void *why) {
  wdPrintf("[guard] the benchmark is ended: %s\n", (const char *)why);
  nx_quit();
}
static int spawn(Thread *t, ThreadFunc f, void *arg) {      /* above the engine's threads where hbloader allows it, as in diag.c */
  static const int PRIOS[] = { 0x28, 0x2A, 0x2B, 0x2C };
  for (int i = 0; i < 8; i++)
    if (R_SUCCEEDED(threadCreate(t, f, arg, NULL, 0x4000, PRIOS[i / 2], i & 1 ? -2 : 2))) return R_SUCCEEDED(threadStart(t));
  return 0;
}
static void guard(void *arg) {
  (void)arg;
  const uint64_t start = armGetSystemTick(), hz = armGetSystemTickFreq();
  const char *why;
  for (;;) {
    svcSleepThread(1000000000ll);
    const uint64_t frame = diag_last_frame(), now = armGetSystemTick();
    if ((why = guard_verdict((now - start) / hz, frame ? (now - frame) / hz : 0, frame != 0, bp_bench_limit)) || (why = clocks_why())) break;
  }
  spawn(&g_quitter, quitter, (void *)why);
  svcSleepThread(10000000000ll);
  svcExitProcess();
}
void bench_guard_start(void) {
  if (!spawn(&g_guard, guard, NULL)) { debugPrintf("[guard] did not start, so the benchmark does not either\n"); debug_log_flush(); nx_quit(); }
  wdPrintf("[guard] ends the benchmark after %d s without a frame or %d s in all\n", GUARD_STALL_S, bp_bench_limit);
}
