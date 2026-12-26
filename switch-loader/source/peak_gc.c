/* peak_gc.c -- stopping the game's threads for IL2CPP's garbage collector.
 *
 * On Linux the collector stops threads with signals, and each thread's signal handler saves its registers
 * on its own stack. Horizon has no signals, so tools/recomp/patch_gc.py makes the collector call these
 * two functions: the thread is paused by the kernel, and its registers are written just below its stack
 * pointer (free space on a stopped thread, where a signal frame would go), so that objects held only in
 * a register are found too. MIT. */
#include <pthread.h>
#include <stdint.h>
#include <switch.h>

#include "diag.h"
#include "util.h"

#define EMU_FRAMES    0x10000
#define REGSAVE_BYTES 0x120      /* 33 registers, 16-byte aligned */

static unsigned g_stops, g_misses;
void gc_paused_live_reset(void) {}

/* returns the address to scan the stopped thread's stack from, NULL if it could not be stopped */
void *nx_gc_suspend(pthread_t id) {
  ThreadContext c = {0}; /* svc.h: x0..x18 may be omitted in a syscall */
  const int r = diag_pause_pthread_ctx((void *)id, &c);
  g_stops++;
  if (r == 2) diagAbortWithResult(MAKERESULT(Module_Libnx, 7002));
  if (r != 1) { g_misses++; return NULL; }     /* no logging here: a stopped thread may hold the log's lock */
  uint64_t sp = c.sp;
  MemoryInfo mi; u32 pi;
  /* A failed query or a guard page leaves nowhere to save roots. NULL means
   * "thread gone" to the collector, so fail closed for a live thread. */
  if (!sp || R_FAILED(svcQueryMemory(&mi, &pi, sp - 1)) || (mi.perm & Perm_Rw) != Perm_Rw ||
      (sp & ~(uint64_t)15) < mi.addr + REGSAVE_BYTES)
    diagAbortWithResult(MAKERESULT(Module_Libnx, 7003));
  if (envGetOwnProcessHandle() == INVALID_HANDLE) {
    /* Ryujinx: a thread paused inside a loop reports the registers it entered the function with, so the stack below
     * this pointer is in use. Go well past any normal frame; the collector then scans from there. */
    if (sp - mi.addr > EMU_FRAMES + 0x1000) sp -= EMU_FRAMES;
    else if (sp - mi.addr > 0x2000) sp = mi.addr + 0x1000;
  }
  uint64_t *save = (uint64_t *)(uintptr_t)((sp - REGSAVE_BYTES) & ~(uint64_t)15);
  for (int i = 0; i < 29; i++) save[i] = c.cpu_gprs[i].x;
  save[29] = c.fp; save[30] = c.lr; save[31] = c.sp; save[32] = c.pc.x;
  return save;
}

void nx_gc_resume(pthread_t id) { diag_resume_pthread((void *)id); }

/* called from the frame loop */
void peak_gc_report(void) {
  static unsigned seen;
  if (g_misses != seen) { seen = g_misses; debugPrintf("[gc] %u of %u thread stops failed so far\n", g_misses, g_stops); }
}
