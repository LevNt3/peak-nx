/* gpu_fault.c -- when the GPU is lost ("submit returned -4"): what the driver says about it, and what went on just before. The driver
 * drops its own error lines in a release build, so they are taken where it writes them (-Wl,--wrap in the Makefile; the driver is unchanged).
 * late_free (config.txt, pictures, 0: off): memory leaves the GPU's address space that many pictures later. On Horizon it is gone at
 * once when the last user lets go, and a GPU that still reads it faults; on Linux the kernel waits by itself. MIT. */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "util.h"

uint64_t nouveau_horizon_va_get_addr(void *va), nouveau_horizon_va_get_size(void *va);
typedef struct { uint32_t id, value; } Fence;
typedef struct { int status; uint32_t native; uint64_t when; uint32_t note; uint16_t note_info, note_status; uint32_t type, info[31]; } Lost;   /* nouveau_horizon.h */
int  nouveau_horizon_channel_get_error(void *ch, Lost *out);
int  __real_nouveau_horizon_channel_submit(void *ch, int mode, Fence *fence);
int  __real_nouveau_horizon_va_create(void *dev, const void *info, void **out);
void __real_nouveau_horizon_va_put(void *va);
void gpu_under_way(void);                 /* gpu_prof.c: the passes the GPU had begun and not finished */

/* ---- the trail ---- */
enum { MAP, UNMAP, SUBMIT, PICTURE };
#define TRAIL 1024
static struct { uint64_t tick, a, b; int what; } g_trail[TRAIL];
static _Atomic uint32_t g_at, g_picture;
static void note(int what, uint64_t a, uint64_t b) {       /* any thread; a torn entry while it is printed does not matter */
  const uint32_t i = g_at++ % TRAIL;
  g_trail[i].tick = armGetSystemTick(); g_trail[i].a = a; g_trail[i].b = b; g_trail[i].what = what;
}
static void print_trail(uint64_t address) {
  static const char *const WHAT[] = { "map  ", "unmap", "submit", "picture" };
  static _Atomic int done;
  if (done++) return;
  const uint64_t now = armGetSystemTick();
  const uint32_t end = g_at;
  debugPrintf("[fault] in picture %u; the last things before, ms ago (addresses: on the GPU):\n", g_picture);
  for (uint32_t i = end > 300 ? end - 300 : 0; i != end; i++) {
    const uint32_t k = i % TRAIL;
    debugPrintf("[fault] %8.2f %s %lx %s%lx\n", (double)armTicksToNs(now - g_trail[k].tick) / 1e6, WHAT[g_trail[k].what], g_trail[k].a, g_trail[k].what < SUBMIT ? "+" : "", g_trail[k].b);
  }
  for (uint32_t i = end > TRAIL ? end - TRAIL : 0; address && i != end; i++) {
    const uint32_t k = i % TRAIL;
    if (g_trail[k].what == UNMAP && address - g_trail[k].a < g_trail[k].b)
      debugPrintf("[fault] %lx lies in memory that was released %.2f ms ago: %lx +%lx\n", address, (double)armTicksToNs(now - g_trail[k].tick) / 1e6, g_trail[k].a, g_trail[k].b);
  }
  gpu_under_way();
  debug_log_flush();
}

/* The driver calls this with its locks held: nothing here may submit or free. Levels: 0 debug, 1 info, 2 warning, 3 error. */
void __wrap_nouveau_horizon_log(void *dev, int level, const char *format, ...) {
  (void)dev;
  static _Atomic int told;
  if (level < 2 || told++ >= 60) return;
  char b[512]; va_list v;
  va_start(v, format); vsnprintf(b, sizeof b, format, v); va_end(v);
  debugPrintf("[fault] driver: %s\n", b);
  const char *lost = strstr(b, " lost: ");
  unsigned hi = 0, lo = 0;
  if (lost && (lost = strstr(lost, "error={")) && (lost = strstr(lost, "info=["))) sscanf(lost, "info=[%*x,%x,%x", &hi, &lo);      /* a memory fault: where */
  if (strstr(b, " lost: ")) print_trail((uint64_t)hi << 32 | lo);
}
int __wrap_nouveau_horizon_channel_submit(void *ch, int mode, Fence *fence) {
  const int r = __real_nouveau_horizon_channel_submit(ch, mode, fence);
  if (!r) { note(SUBMIT, fence ? fence->id : 0, fence ? fence->value : 0); return r; }
  static _Atomic int told;
  if (told++) return r;
  Lost e = { 0 }; char b[400]; int at = 0;
  nouveau_horizon_channel_get_error(ch, &e);
  for (int i = 0; i < 31; i++) at += snprintf(b + at, sizeof b - (size_t)at, " %x", e.info[i]);
  debugPrintf("[fault] submit failed, status %d: result %x, notification %u (31: memory fault, 8: time-out, 13: graphics, 32: command), error type %u:%s\n", r, e.native, e.note, e.type, b);
  print_trail((uint64_t)e.info[1] << 32 | e.info[2]);
  return r;
}

/* ---- late_free ---- */
int bp_late_free;
#define KEEP 1024
#define KEEP_BYTES (64ull << 20)          /* shortcut: memory that is kept is missing when the game is short of it; give it back on a failed allocation if this ever becomes the default */
static struct { void *va; uint64_t size; uint32_t picture; } g_keep[KEEP];
static uint32_t g_first, g_kept;
static uint64_t g_bytes;
static Mutex g_lock;
static void *oldest(void) {
  void *va = g_keep[g_first].va;
  g_bytes -= g_keep[g_first].size; g_first = (g_first + 1) % KEEP; g_kept--;
  return va;
}
int __wrap_nouveau_horizon_va_create(void *dev, const void *info, void **out) {
  const int r = __real_nouveau_horizon_va_create(dev, info, out);
  if (!r) note(MAP, nouveau_horizon_va_get_addr(*out), nouveau_horizon_va_get_size(*out));
  return r;
}
void __wrap_nouveau_horizon_va_put(void *va) {
  if (!va) return;
  const uint64_t size = nouveau_horizon_va_get_size(va);
  note(UNMAP, nouveau_horizon_va_get_addr(va), size);
  for (void *old = va; old; ) {
    old = NULL;
    mutexLock(&g_lock);
    if (g_kept && (!bp_late_free || g_kept == KEEP || g_bytes + size > KEEP_BYTES)) old = oldest();
    else if (bp_late_free && size <= KEEP_BYTES) {
      const uint32_t i = (g_first + g_kept++) % KEEP;
      g_keep[i].va = va; g_keep[i].size = size; g_keep[i].picture = g_picture; g_bytes += size; va = NULL;
    }
    mutexUnlock(&g_lock);
    if (old) __real_nouveau_horizon_va_put(old);
  }
  if (va) __real_nouveau_horizon_va_put(va);
}
void gpu_fault_picture(void) {            /* render thread, at present */
  note(PICTURE, ++g_picture, 0);
  for (void *old; ; __real_nouveau_horizon_va_put(old)) {
    mutexLock(&g_lock);
    old = g_kept && g_picture - g_keep[g_first].picture >= (uint32_t)bp_late_free ? oldest() : NULL;
    mutexUnlock(&g_lock);
    if (!old) return;
  }
}
