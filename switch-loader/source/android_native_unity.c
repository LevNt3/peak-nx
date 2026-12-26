/* android_native_unity.c -- the libandroid functions the engine imports: the window, the event loop
 * (ALooper), the frame clock (AChoreographer) and sensors (none).
 *
 * The engine's NDK frame clock runs a thread of its own: it prepares a looper, registers a pipe with
 * ALooper_addFd for its messages, and asks AChoreographer for one callback per display refresh. Both are
 * implemented for real here, driven by the console's vsync event, so the engine's pacing code runs
 * unmodified. (main.c makes the engine choose this clock over its Java twin.) MIT. */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <switch.h>

#include "android_native_unity.h"
#include "config.h"
#include "diag.h"
#include "util.h"

#define AWINDOW_FORMAT_RGBA_8888 1

/* ---------------------------------------------------------------- window */
static u32 g_w = 1280, g_h = 720;

void android_native_update_mode(void) {
  if (screen_width > 0 && screen_height > 0) { g_w = (u32)screen_width; g_h = (u32)screen_height; }
}
uint32_t android_native_width(void)  { return g_w; }
uint32_t android_native_height(void) { return g_h; }
u32 android_native_window_width(void)  { return g_w; }
u32 android_native_window_height(void) { return g_h; }

static void set_geom(NWindow *w, u32 bw, u32 bh) {
  nwindowSetDimensions(w, bw, bh);
  nwindowSetCrop(w, 0, 0, bw, bh);
  nwindowSetTransform(w, 0u);
  static int nlog;
  if (nlog++ < 6) debugPrintf("[gfx] window buffers %ux%u\n", bw, bh);
}
ANativeWindow *android_native_window(void) {
  NWindow *w = nwindowGetDefault();
  set_geom(w, g_w, g_h);
  return (ANativeWindow *)w;
}
void     ANativeWindow_acquire(ANativeWindow *w) { (void)w; }
void     ANativeWindow_release(ANativeWindow *w) { (void)w; }
ANativeWindow *ANativeWindow_fromSurface(void *env, void *surface) { (void)env; (void)surface; return android_native_window(); }
int32_t  ANativeWindow_getWidth (ANativeWindow *w) { (void)w; return (int32_t)g_w; }
int32_t  ANativeWindow_getHeight(ANativeWindow *w) { (void)w; return (int32_t)g_h; }
int32_t  ANativeWindow_getFormat(ANativeWindow *w) { (void)w; return AWINDOW_FORMAT_RGBA_8888; }
int32_t  ANativeWindow_setBuffersGeometry(ANativeWindow *w, int32_t width, int32_t height, int32_t format) {
  (void)format;
  if (width > 0 && height > 0) set_geom((NWindow *)w, (u32)width, (u32)height);
  return 0;
}

/* ---------------------------------------------------------------- vsync */
static volatile uint64_t g_vsync_count;
static volatile int64_t  g_vsync_ns;
static Thread g_vsync_thread;
static _Atomic int g_vsync_run;
static Mutex g_vsync_lock;
static void loopers_wake_frames(void);

static int64_t mono_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (int64_t)t.tv_sec * 1000000000ll + t.tv_nsec; }

static void vsync_main(void *arg) {
  (void)arg;
  static uint8_t tls[BIONIC_TLS_SIZE] __attribute__((aligned(16)));
  install_bionic_tls(tls);
  ViDisplay disp; Event ev;
  Result rc = viOpenDefaultDisplay(&disp);
  const int opened = R_SUCCEEDED(rc);
  if (opened) rc = viGetDisplayVsyncEvent(&disp, &ev);
  const int have = R_SUCCEEDED(rc);
  debugPrintf("[vsync] %s (0x%x)\n", have ? "following the display" : "no display event: 60 Hz timer", rc);
  while (g_vsync_run) {
    if (have) eventWait(&ev, 20000000ull);
    else svcSleepThread(16666667);
    g_vsync_ns = mono_ns();
    g_vsync_count++;
    loopers_wake_frames();
  }
  if (have) eventClose(&ev);
  if (opened) viCloseDisplay(&disp);
}
int android_vsync_start(void) {
  mutexLock(&g_vsync_lock);
  if (g_vsync_run) { mutexUnlock(&g_vsync_lock); return 0; }
  g_vsync_run = 1;
  Result rc = threadCreate(&g_vsync_thread, vsync_main, NULL, NULL, 0x10000, 0x2B, -2);
  if (R_SUCCEEDED(rc)) {
    rc = threadStart(&g_vsync_thread);
    if (R_FAILED(rc)) threadClose(&g_vsync_thread);
  }
  if (R_FAILED(rc)) g_vsync_run = 0;
  mutexUnlock(&g_vsync_lock);
  if (R_FAILED(rc)) { debugPrintf("[vsync] thread failed: 0x%x\n", rc); return -1; }
  return 0;
}
void android_vsync_stop(void) {
  mutexLock(&g_vsync_lock);
  if (!g_vsync_run) { mutexUnlock(&g_vsync_lock); return; }
  g_vsync_run = 0;
  threadWaitForExit(&g_vsync_thread);
  threadClose(&g_vsync_thread);
  mutexUnlock(&g_vsync_lock);
}

/* ---------------------------------------------------------------- ALooper */
enum { POLL_WAKE = -1, POLL_CALLBACK = -2, POLL_TIMEOUT = -3 };
enum { EV_INPUT = 1 };
#define MAX_LOOPERS 32
#define MAX_FDS     8
#define MAX_FRAMES  8

typedef int  (*looper_cb)(int fd, int events, void *data);
typedef void (*frame_cb)(int64_t ns, void *data);
struct ALooper {
  int used, refs, wake;
  u32 owner;
  struct { int used, fd, ident, events; looper_cb cb; void *data; } fd[MAX_FDS];
  struct { frame_cb cb; void *data; uint64_t after; } frame[MAX_FRAMES];
  int frames;
};
static struct ALooper g_loopers[MAX_LOOPERS];
static Mutex   g_lock;                       /* zero-initialised is unlocked */
static CondVar g_cond;                       /* one for all: there are a handful of loopers */

int fakefd_poll_state(int fd, int *readable, int *writable);

static u32 cur_tid(void) { return threadGetCurHandle(); }
static struct ALooper *looper_locked(int create) {
  const u32 tid = cur_tid();
  struct ALooper *freeslot = NULL;
  for (int i = 0; i < MAX_LOOPERS; i++) {
    if (g_loopers[i].used && g_loopers[i].owner == tid) return &g_loopers[i];
    if (!g_loopers[i].used && !freeslot) freeslot = &g_loopers[i];
  }
  if (!create) return NULL;
  if (!freeslot) { debugPrintf("[looper] out of loopers\n"); return NULL; }
  memset(freeslot, 0, sizeof *freeslot);
  freeslot->used = 1; freeslot->refs = 1; freeslot->owner = tid;
  return freeslot;
}
ALooper *ALooper_prepare(int opts) {
  (void)opts;
  mutexLock(&g_lock); struct ALooper *l = looper_locked(1); mutexUnlock(&g_lock);
  return l;
}
/* The engine expects the thread that starts it to have a looper already: Android's UI thread does. */
ALooper *ALooper_forThread(void) { return ALooper_prepare(0); }
void ALooper_acquire(ALooper *l) { if (l) { mutexLock(&g_lock); l->refs++; mutexUnlock(&g_lock); } }
void ALooper_release(ALooper *l) { if (l) { mutexLock(&g_lock); if (l->refs > 1) l->refs--; mutexUnlock(&g_lock); } }  /* the thread keeps one */
void ALooper_wake(ALooper *l) { if (l) { mutexLock(&g_lock); l->wake = 1; condvarWakeAll(&g_cond); mutexUnlock(&g_lock); } }

/* fakefd.c calls this after every write to a pipe */
void looper_fd_written(void) { mutexLock(&g_lock); condvarWakeAll(&g_cond); mutexUnlock(&g_lock); }
static void loopers_wake_frames(void) {
  mutexLock(&g_lock);
  for (int i = 0; i < MAX_LOOPERS; i++)
    if (g_loopers[i].used && g_loopers[i].frames) { condvarWakeAll(&g_cond); break; }
  mutexUnlock(&g_lock);
}

int ALooper_addFd(ALooper *l, int fd, int ident, int events, void *cb, void *data) {
  if (!l) return -1;
  int r = -1;
  mutexLock(&g_lock);
  int slot = -1;
  for (int i = 0; i < MAX_FDS; i++) {
    if (l->fd[i].used && l->fd[i].fd == fd) { slot = i; break; }
    if (!l->fd[i].used && slot < 0) slot = i;
  }
  if (slot >= 0) {
    l->fd[slot].used = 1; l->fd[slot].fd = fd; l->fd[slot].ident = cb ? POLL_CALLBACK : ident;
    l->fd[slot].events = events; l->fd[slot].cb = (looper_cb)cb; l->fd[slot].data = data;
    r = 1;
    condvarWakeAll(&g_cond);
  }
  mutexUnlock(&g_lock);
  if (r < 0) debugPrintf("[looper] too many descriptors\n");
  return r;
}
int ALooper_removeFd(ALooper *l, int fd) {
  if (!l) return -1;
  int r = 0;
  mutexLock(&g_lock);
  for (int i = 0; i < MAX_FDS; i++) if (l->fd[i].used && l->fd[i].fd == fd) { l->fd[i].used = 0; r = 1; }
  mutexUnlock(&g_lock);
  return r;
}

int ALooper_pollOnce(int timeout_ms, int *out_fd, int *out_events, void **out_data) {
  if (out_fd) *out_fd = 0;
  if (out_events) *out_events = 0;
  if (out_data) *out_data = NULL;
  const u64 end = timeout_ms > 0 ? armGetSystemTick() + armNsToTicks((u64)timeout_ms * 1000000ull) : 0;
  mutexLock(&g_lock);
  struct ALooper *l = looper_locked(1);
  if (!l) { mutexUnlock(&g_lock); svcSleepThread(1000000); return POLL_TIMEOUT; }
  for (;;) {
    int ran = 0;
    /* frame callbacks fire once each, on the first refresh after they were posted */
    for (int i = 0; i < l->frames; ) {
      if (g_vsync_count <= l->frame[i].after) { i++; continue; }
      frame_cb cb = l->frame[i].cb; void *data = l->frame[i].data;
      l->frame[i] = l->frame[--l->frames];
      const int64_t ns = g_vsync_ns;
      mutexUnlock(&g_lock); cb(ns, data); mutexLock(&g_lock);     /* it usually posts itself again */
      ran = 1;
    }
    for (int i = 0; i < MAX_FDS; i++) {
      int rd = 0, wr = 0;
      if (!l->fd[i].used || !(l->fd[i].events & EV_INPUT) || fakefd_poll_state(l->fd[i].fd, &rd, &wr) != 0 || !rd) continue;
      const int fd = l->fd[i].fd;
      if (!l->fd[i].cb) {
        const int ident = l->fd[i].ident;
        if (out_fd) *out_fd = fd;
        if (out_events) *out_events = EV_INPUT;
        if (out_data) *out_data = l->fd[i].data;
        mutexUnlock(&g_lock);
        return ident;
      }
      looper_cb cb = l->fd[i].cb; void *data = l->fd[i].data;
      mutexUnlock(&g_lock); const int keep = cb(fd, EV_INPUT, data); mutexLock(&g_lock);
      if (!keep && l->fd[i].used && l->fd[i].fd == fd) l->fd[i].used = 0;
      ran = 1;
    }
    if (ran) { mutexUnlock(&g_lock); return POLL_CALLBACK; }
    if (l->wake) { l->wake = 0; mutexUnlock(&g_lock); return POLL_WAKE; }
    if (timeout_ms == 0) break;
    if (timeout_ms < 0) condvarWait(&g_cond, &g_lock);
    else {
      const u64 now = armGetSystemTick();
      if (now >= end) break;
      condvarWaitTimeout(&g_cond, &g_lock, armTicksToNs(end - now));
    }
  }
  mutexUnlock(&g_lock);
  return POLL_TIMEOUT;
}

/* ---------------------------------------------------------------- AChoreographer */
void *AChoreographer_getInstance(void) { static int c; android_vsync_start(); return &c; }
void AChoreographer_postFrameCallback64(void *c, void *cb, void *data) {
  (void)c;
  mutexLock(&g_lock);
  struct ALooper *l = looper_locked(1);
  if (l && l->frames < MAX_FRAMES) {
    l->frame[l->frames].cb = (frame_cb)cb; l->frame[l->frames].data = data;
    l->frame[l->frames++].after = g_vsync_count;
  } else debugPrintf("[looper] frame callback dropped\n");
  mutexUnlock(&g_lock);
}
/* long is 64 bits here, so both kinds of callback take the same arguments */
void AChoreographer_postFrameCallback(void *c, void *cb, void *data) { AChoreographer_postFrameCallback64(c, cb, data); }

/* ---------------------------------------------------------------- sensors: none */
void *ASensorManager_getInstance(void) { static int x; return &x; }
void *ASensorManager_getInstanceForPackage(const char *p) { (void)p; return ASensorManager_getInstance(); }
int   ASensorManager_getSensorList(void *m, void **list) { (void)m; if (list) *list = NULL; return 0; }
void *ASensorManager_getDefaultSensor(void *m, int type) { (void)m; (void)type; return NULL; }
void *ASensorManager_createEventQueue(void *m, void *looper, int ident, void *cb, void *data) {
  (void)m; (void)looper; (void)ident; (void)cb; (void)data; static int q; return &q; }
int   ASensorManager_destroyEventQueue(void *m, void *q) { (void)m; (void)q; return 0; }
int   ASensorEventQueue_enableSensor (void *q, const void *s) { (void)q; (void)s; return -1; }
int   ASensorEventQueue_disableSensor(void *q, const void *s) { (void)q; (void)s; return 0; }
int   ASensorEventQueue_setEventRate (void *q, const void *s, int32_t us) { (void)q; (void)s; (void)us; return 0; }
int   ASensorEventQueue_getEvents    (void *q, void *ev, size_t n) { (void)q; (void)ev; (void)n; return 0; }
int   ASensorEventQueue_hasEvents    (void *q) { (void)q; return 0; }
const char *ASensor_getName      (const void *s) { (void)s; return ""; }
const char *ASensor_getVendor    (const void *s) { (void)s; return ""; }
int         ASensor_getType      (const void *s) { (void)s; return 0; }
float       ASensor_getResolution(const void *s) { (void)s; return 0.0f; }
int         ASensor_getMinDelay  (const void *s) { (void)s; return 0; }
void android_get_orientation(float *x, float *y, float *z) { if (x) *x = 0; if (y) *y = 0; if (z) *z = 0; }
