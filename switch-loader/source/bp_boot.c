/* bp_boot.c -- what UnityPlayer.java does on a phone: drive the engine's lifecycle natives, which
 * libunity registers from JNI_OnLoad and jni_fake.c captures.
 *
 * Unity 6000.3: initJni(Context, int, String), then the attach (nativeRecreateGfxState carries the
 * Surface), then the change notification, running, resume and focus; then nativeRender per frame. MIT. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <switch.h>

#include "android_native_unity.h"
#include "bp_jni.h"
#include "config.h"
#include "diag.h"
#include "editbox.h"
#include "jni_fake.h"
#include "so_util.h"
#include "util.h"

extern so_module unity_mod;
extern void *fake_unityplayer_thiz, *fake_context_obj, *fake_surface_obj;
void port_frame_tick(void);
void bp_reassert_main_tls(void);
void bp_audio_stats(char *out, size_t cap);
void peak_gc_report(void);
int  sdt_focused(void);

static struct {
  void (*initJni)(void *, void *, void *ctx, int, void *str);
  void (*recreateGfxState)(void *, void *, int, void *surface);
  void (*sendSurfaceChanged)(void *, void *);
  unsigned char (*render)(void *, void *);
  void (*resume)(void *, void *);
  unsigned char (*pause)(void *, void *);
  unsigned char (*done)(void *, void *);
  void (*focusChanged)(void *, void *, int);
  void (*orientationChanged)(void *, void *, int orientation, int rotation);
  void (*setRunning)(void *, void *, int);
} U;


#define ENV fake_env, fake_unityplayer_thiz

static void *native(const char *name, int *missing) {
  void *p = jni_lookup_unity_native(name);
  if (p) debugPrintf("[boot]   %-32s -> +0x%lx\n", name, (unsigned long)((uintptr_t)p - (uintptr_t)unity_mod.load_virtbase));
  else { debugPrintf("[boot] native not registered: %s\n", name); if (missing) (*missing)++; }
  return p;
}

static int resolve_all(void) {
  int missing = 0;
  U.initJni            = native("initJni", &missing);
  U.recreateGfxState   = native("nativeRecreateGfxState", &missing);
  U.sendSurfaceChanged = native("nativeSendSurfaceChangedEvent", &missing);
  U.render             = native("nativeRender", &missing);
  U.resume             = native("nativeResume", &missing);
  U.pause              = native("nativePause", NULL);
  U.done               = native("nativeDone", NULL);
  U.focusChanged       = native("nativeFocusChanged", &missing);
  U.orientationChanged = native("nativeOrientationChanged", NULL);
  U.setRunning         = native("nativeUnityPlayerSetRunning", &missing);
  return missing ? -1 : 0;
}

/* Average rate and long frames, every 300 frames. */
static void fps_log(void) {
  static u64 prev, start; static unsigned n, over34, over50; static double worst;
  const u64 t = armGetSystemTick();
  if (!prev) { prev = start = t; return; }
  const double ms = (double)armTicksToNs(t - prev) / 1e6;
  prev = t;
  if (ms > worst) worst = ms;
  over34 += ms > 34.0; over50 += ms > 50.0;
  if (++n < 300) return;
  char audio[192] = "";
  bp_audio_stats(audio, sizeof audio);
  debugPrintf("[fps] %.1f fps over %u frames; worst %.0f ms; %u over 34 ms, %u over 50 ms | audio %s\n",
              n / ((double)armTicksToNs(t - start) / 1e9), n, worst, over34, over50, audio);
  n = over34 = over50 = 0; worst = 0; start = t;
}

int bp_boot_and_run(void) {
  if (resolve_all() != 0) return -1;
  if (!fake_unityplayer_thiz || !fake_context_obj || !fake_surface_obj) { debugPrintf("[boot] the fake activity is missing\n"); return -2; }
  bp_reassert_main_tls();

  debugPrintf("[boot] initJni\n");
  U.initJni(ENV, fake_context_obj, 0, jni_make_string(""));
  { extern int g_window_in_use; g_window_in_use = 1; }
  debugPrintf("[boot] attaching the window, %d x %d\n", screen_width, screen_height);
  U.recreateGfxState(ENV, 0, fake_surface_obj);
  U.sendSurfaceChanged(ENV);
  if (U.orientationChanged) U.orientationChanged(ENV, 2, 0);   /* Configuration.ORIENTATION_LANDSCAPE */
  U.setRunning(ENV, 1);
  U.resume(ENV);
  int focused = sdt_focused();
  U.focusChanged(ENV, focused);
  debug_log_flush();

  debugPrintf("[boot] entering the frame loop\n");
  unsigned frames = 0;
  u64 flushed = armGetSystemTick();
  while (appletMainLoop() && !jni_quit_requested) {
    if (focused != sdt_focused()) {
      focused = sdt_focused();
      U.focusChanged(ENV, focused);
    }
    if (!focused) { svcSleepThread(50000000ull); continue; }   /* the HOME menu has the screen */
    editbox_pump();
    const unsigned char alive = U.render(ENV);
    if (!alive && frames) { debugPrintf("[boot] nativeRender ended at frame %u\n", frames); break; }
    bp_jni_rumble_tick();
    port_frame_tick();
    diag_frame((int)frames);
    fps_log();
    peak_gc_report();
    frames++;
    if (frames == 30) perf_loading(0);        /* the title screen is up; later loads: peaknx_loading() */
    if (frames <= 5 || frames % 600 == 0) debugPrintf("[boot] frame %u done\n", frames);
    if (frames % 900 == 0) {
      void engine_patch_report(void); engine_patch_report();
#if MEMPROF
      void engine_mem_dump(const char *); engine_mem_dump("now");
      void engine_slack_report(void); engine_slack_report();
      void heap_top(void); heap_top();
#endif
#if VKMEM
      void vkmem_dump(const char *); vkmem_dump("now");
#endif
    }
    /* a crash that takes the process with it loses the log's buffer: at most a second of it */
    if (DEBUG_LOG && armTicksToNs(armGetSystemTick() - flushed) > 1000000000ull) { debug_log_flush(); flushed = armGetSystemTick(); }
  }
  debugPrintf("[boot] left the frame loop after %u frames (quit=%d)\n", frames, jni_quit_requested);
  debug_log_flush();
  if (U.pause) U.pause(ENV);
  if (U.done) U.done(ENV);
  return 0;
}
