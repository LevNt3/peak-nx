/* sdt_shim.c -- what the engine expects of Android and Linux beyond the base's
 * tables: AAudio over SDL, thread names, a few libc calls, env.txt.
 * MIT.
 */
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <switch.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "bp_root.h"
#include "config.h"
#include "diag.h"
#include "imports.h"
#include "libc_shim.h"
#include "sdt_port.h"
#include "so_util.h"
#include "util.h"

int diag_pthread_tid(void *target_pthread);

/* ------------------------------------------------------------ environment -- */

static char g_apk[512], g_files[512];
const char *sdt_apk_path(void)   { return g_apk; }
const char *sdt_files_path(void) { return g_files; }

static void mkdirs(const char *path) {
  char b[512]; snprintf(b, sizeof b, "%s", path);
  for (char *p = b + 1; *p; p++)
    if (*p == '/') { *p = 0; mkdir(b, 0777); *p = '/'; }
  mkdir(b, 0777);
}

/* Paths carry no "sdmc:": the engine treats them as absolute Unix paths, and the
 * default device resolves them. */
void sdt_env_init(void) {
  const char *root = managed_path(bp_game_root());
  char tmp[512];
  snprintf(g_apk, sizeof g_apk, "%s/%s", root, SDT_APK_NAME);
  snprintf(g_files, sizeof g_files, "%s/%s", root, SDT_FILES_DIR);
  snprintf(tmp, sizeof tmp, "%s/tmp", root);
  mkdirs(g_files); mkdirs(tmp);
  debugPrintf("[peak] files %s, apk %s\n", g_files, g_apk);
  /* The driver keeps freed GPU buffers for reuse, 128 MB of them by default: too much here. */
  setenv("NOUVEAU_HORIZON_BO_CACHE_MB", "32", 0);
  /* <root>/env.txt: extra KEY=VALUE lines, switches without a rebuild. */
  char ep[512]; snprintf(ep, sizeof ep, "%s/env.txt", bp_game_root());
  FILE *ef = fopen(ep, "r");
  if (ef) {
    char line[512];
    while (fgets(line, sizeof line, ef)) {
      line[strcspn(line, "\r\n")] = 0;
      char *eq = strchr(line, '=');
      if (!eq || line[0] == '#') continue;
      *eq = 0; setenv(line, eq + 1, 1);
      debugPrintf("[peak] env.txt: %s=%s\n", line, eq + 1);
    }
    fclose(ef);
  }
}

/* ------------------------------------------------------------------ AAudio -- */
/* Unity 6000.3 selects FMOD::OutputAAudio on API > 26 (we report API 33) and pulls PCM through
 * AAudio's data callback in 32-bit float. Back it directly with sdt_audio_out.c (libnx audren),
 * falling back to SDL only when SDT_AUDIO=sdl. */

extern int  sdt_audio_out_start_ex(void (*fill)(void *, uint8_t *, int), void *ud, int rate, int channels, int frames);
extern void sdt_audio_out_stop(void);
extern int  sdt_audio_out_xruns(void);
extern void bp_audio_note_block(int32_t peak_in, int32_t peak_out, uint32_t n_cb);
extern void bp_audio_note_active(int active);

typedef int32_t (*aaudio_data_cb)(void *stream, void *user, void *audio, int32_t frames);
typedef struct {
  int direction, device_id, rate, channels, format, cb_frames, capacity, session_id;
  aaudio_data_cb cb; void *user;
} ABuilder;
typedef struct {
  int rate, channels, format, burst, cb_frames, buf_size, capacity, device_id, session_id;
  volatile int state;
  aaudio_data_cb cb; void *user;
  float *fbuf;
  int own_out;
  SDL_AudioDeviceID dev;
  int tls_set; _Alignas(16) uint8_t tls[BIONIC_TLS_SIZE];
} AStream;
enum { AA_OPEN = 2, AA_STARTING = 3, AA_STARTED = 4, AA_PAUSING = 5, AA_PAUSED = 6, AA_STOPPING = 9, AA_STOPPED = 10, AA_CLOSED = 12 };
#define AA_ERR_UNAVAILABLE (-889)

static void aa_fill_s16(void *ud, uint8_t *out, int bytes) {
  AStream *s = ud;
  const int ch = s->channels > 0 ? s->channels : 2;
  const int frames = bytes / (ch * 2);
  if (!s->cb || s->state != AA_STARTED || frames <= 0) {
    memset(out, 0, (size_t)bytes);
    return;
  }
  int16_t *dst = (int16_t *)out;
  int32_t peak_in = 0, peak_out = 0;
  uint32_t n_cb = 0;
  if (s->format == 2 && s->fbuf) {
    int done = 0;
    while (done < frames) {
      int chunk = frames - done;
      if (chunk > s->cb_frames) chunk = s->cb_frames;
      memset(s->fbuf, 0, (size_t)chunk * ch * sizeof(float));
      s->cb(s, s->user, s->fbuf, chunk);
      n_cb++;
      for (int i = 0; i < chunk * ch; i++) {
        float f = s->fbuf[i];
        int32_t raw = (int32_t)(f * 32767.0f);
        int32_t a = raw < 0 ? -raw : raw;
        if (a > peak_in) peak_in = a;
        int32_t v = raw > 32767 ? 32767 : raw < -32768 ? -32768 : raw;
        dst[done * ch + i] = (int16_t)v;
        int32_t ao = v < 0 ? -v : v;
        if (ao > peak_out) peak_out = ao;
      }
      done += chunk;
    }
  } else {
    memset(out, 0, (size_t)bytes);
    s->cb(s, s->user, out, frames);
    n_cb = 1;
    for (int i = 0; i < frames * ch; i++) {
      int32_t a = dst[i] < 0 ? -dst[i] : dst[i];
      if (a > peak_in) peak_in = a;
    }
    peak_out = peak_in;
  }
  bp_audio_note_block(peak_in, peak_out, n_cb);
  if (peak_out > 64) {
    static int once;
    if (!once) { once = 1; debugPrintf("[fmod] AAudio: first non-silent audio to device (peak=%d) -- SOUND IS ON\n", (int)peak_out); }
  }
}

static void aa_sdl_cb(void *ud, Uint8 *out, int len) {
  AStream *s = ud;
  if (!s->tls_set) { install_bionic_tls(s->tls); s->tls_set = 1; }
  aa_fill_s16(s, out, len);
}

static int aa_createStreamBuilder(ABuilder **out) {
  ABuilder *b = calloc(1, sizeof *b);
  if (!b) return AA_ERR_UNAVAILABLE;
  b->rate = BP_AUDIO_DEVICE_RATE; b->channels = 2; b->format = 1;
  b->cb_frames = BP_AUDIO_CALLBACK_FRAMES; b->capacity = 8192; b->session_id = -1;
  *out = b; return 0;
}
static void aa_setDirection(ABuilder *b, int d)      { if (b) b->direction = d; }
static void aa_setDeviceId(ABuilder *b, int id)      { if (b) b->device_id = id; }
static void aa_setFormat(ABuilder *b, int f)         { if (b) b->format = f; }
static void aa_setChannelCount(ABuilder *b, int c)   { if (b && c > 0) b->channels = c; }
static void aa_setSampleRate(ABuilder *b, int r)     { if (b && r > 0) b->rate = r; }
static void aa_setFramesPerCb(ABuilder *b, int n)    { if (b && n > 0) b->cb_frames = n; }
static void aa_setCapacity(ABuilder *b, int n)       { if (b && n > 0) b->capacity = n; }
static void aa_setSessionId(ABuilder *b, int id)     { if (b) b->session_id = id; }
static void aa_setIgnored(ABuilder *b, int v)        { (void)b; (void)v; }
static void aa_setDataCallback(ABuilder *b, aaudio_data_cb cb, void *user) { if (b) { b->cb = cb; b->user = user; } }
static void aa_setErrorCallback(ABuilder *b, void *cb, void *user) { (void)b; (void)cb; (void)user; }
static int aa_openStream(ABuilder *b, AStream **out) {
  if (!b || !out || b->direction != 0) return AA_ERR_UNAVAILABLE;  /* output only: no microphone */
  AStream *s = calloc(1, sizeof *s);
  if (!s) return AA_ERR_UNAVAILABLE;
  s->rate = b->rate > 0 ? b->rate : BP_AUDIO_DEVICE_RATE;
  s->channels = b->channels == 1 ? 1 : 2;
  s->format = b->format;
  s->cb_frames = b->cb_frames > 0 ? b->cb_frames : BP_AUDIO_CALLBACK_FRAMES;
  s->burst = BP_AUDIO_PERIOD_FRAMES;
  s->capacity = b->capacity >= s->cb_frames * 4 ? b->capacity : s->cb_frames * 4;
  s->buf_size = s->cb_frames * 4;
  s->device_id = b->device_id ? b->device_id : 1;
  s->session_id = b->session_id;
  s->cb = b->cb; s->user = b->user;
  if (s->format == 2) {
    s->fbuf = calloc((size_t)s->cb_frames * s->channels, sizeof(float));
    if (!s->fbuf) { free(s); return AA_ERR_UNAVAILABLE; }
  }
  /* Use at least BP_AUDIO_CALLBACK_FRAMES (1024 = 21.3 ms @ 48 kHz) per audren wavebuf for
   * 85 ms total headroom across 4 buffers; aa_fill_s16 chunks calls at exact s->cb_frames. */
  int out_frames = s->cb_frames;
  extern int bp_sound_gap, bp_bench_flip;                       /* sound_gap: the same 85 ms in 8 buffers */
  while (out_frames < (bp_sound_gap || bp_bench_flip ? BP_AUDIO_CALLBACK_FRAMES / 2 : BP_AUDIO_CALLBACK_FRAMES)) out_frames += s->cb_frames;
  const char *sel = getenv("SDT_AUDIO");
  if (!(sel && !strcmp(sel, "sdl")) && sdt_audio_out_start_ex(aa_fill_s16, s, s->rate, s->channels, out_frames) == 0) {
    s->own_out = 1;
  } else {
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) < 0) {
      debugPrintf("[fmod] AAudio SDL init failed: %s\n", SDL_GetError());
      free(s->fbuf); free(s); return AA_ERR_UNAVAILABLE;
    }
    SDL_AudioSpec want, have; SDL_zero(want);
    want.freq = s->rate; want.channels = (Uint8)s->channels; want.format = AUDIO_S16SYS;
    want.samples = (Uint16)out_frames; want.callback = aa_sdl_cb; want.userdata = s;
    s->dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!s->dev) {
      debugPrintf("[fmod] AAudio SDL open failed: %s\n", SDL_GetError());
      free(s->fbuf); free(s); return AA_ERR_UNAVAILABLE;
    }
    SDL_PauseAudioDevice(s->dev, 0);
  }
  s->state = AA_OPEN;
  debugPrintf("[fmod] AAudio stream open: %d Hz, %d ch, %s, %d frames/cb, burst=%d (%s)\n",
              s->rate, s->channels, s->format == 2 ? "float" : "s16",
              s->cb_frames, s->burst, s->own_out ? "audren" : "sdl");
  *out = s; return 0;
}
static int aa_builderDelete(ABuilder *b) { free(b); return 0; }
static int aa_requestStart(AStream *s) {
  if (!s) return AA_ERR_UNAVAILABLE;
  s->state = AA_STARTED;
  bp_audio_note_active(1);
  if (s->dev) SDL_PauseAudioDevice(s->dev, 0);
  return 0;
}
static int aa_requestPause(AStream *s) {
  if (!s) return AA_ERR_UNAVAILABLE;
  s->state = AA_PAUSED;
  bp_audio_note_active(0);
  if (s->dev) SDL_PauseAudioDevice(s->dev, 1);
  return 0;
}
static int aa_requestStop(AStream *s) {
  if (!s) return AA_ERR_UNAVAILABLE;
  s->state = AA_STOPPED;
  bp_audio_note_active(0);
  if (s->dev) SDL_PauseAudioDevice(s->dev, 1);
  return 0;
}
static int aa_requestFlush(AStream *s) { (void)s; return 0; }
static int aa_close(AStream *s) {
  if (!s) return 0;
  s->state = AA_CLOSED;
  bp_audio_note_active(0);
  if (s->own_out) sdt_audio_out_stop();
  else if (s->dev) SDL_CloseAudioDevice(s->dev);
  free(s->fbuf);
  free(s);
  return 0;
}
static int aa_getSampleRate(AStream *s)        { return s ? s->rate : BP_AUDIO_DEVICE_RATE; }
static int aa_getFramesPerBurst(AStream *s)    { return s && s->burst > 0 ? s->burst : BP_AUDIO_PERIOD_FRAMES; }
static int aa_getBufferSize(AStream *s)        { return s ? s->buf_size : BP_AUDIO_CALLBACK_FRAMES * 4; }
static int aa_getBufferCapacity(AStream *s)    { return s ? s->capacity : 8192; }
static int aa_setBufferSize(AStream *s, int n) {
  if (!s) return AA_ERR_UNAVAILABLE;
  if (n < s->burst) n = s->burst;
  if (n > s->capacity) n = s->capacity;
  s->buf_size = n;
  return n;
}
static int aa_getXRunCount(AStream *s)         { return (s && s->own_out) ? sdt_audio_out_xruns() : 0; }
static int aa_getDeviceId(AStream *s)          { return s ? s->device_id : 1; }
static int aa_getSessionId(AStream *s)         { return s ? s->session_id : -1; }
static int aa_isMMapUsed(AStream *s)           { (void)s; return 0; }
static int aa_getState(AStream *s)             { return s ? s->state : AA_CLOSED; }
static int aa_waitForStateChange(AStream *s, int from, int *next, int64_t timeout_ns) {
  (void)from; (void)timeout_ns; if (next) *next = s ? s->state : AA_CLOSED; return 0;
}
static const char *aa_resultText(int r) { return r == 0 ? "AAUDIO_OK" : "AAUDIO_ERROR_UNAVAILABLE"; }

/* ------------------------------------------------------------- small libc -- */

static int   x_sigrtmin(void) { return 34; }
static long  x_write_chk(int fd, const void *buf, size_t n, size_t cap) {
  (void)cap; return ((long (*)(int, const void *, size_t))dynlib_find_export("write"))(fd, buf, n);
}
static long  x_pwrite_chk(int fd, const void *buf, size_t n, long off, size_t cap) {
  (void)cap; return ((long (*)(int, const void *, size_t, long))dynlib_find_export("pwrite"))(fd, buf, n, off);
}
static int   x_dirfd(void *d) { (void)d; errno = ENOTSUP; return -1; }
struct x_rlimit { uint64_t cur, max; };
static int   x_getrlimit(int res, struct x_rlimit *r) {
  (void)res; if (r) { r->cur = 8u << 20; r->max = ~0ull; } return 0;
}
struct x_mallinfo { size_t f[10]; };
static struct x_mallinfo x_mallinfo(void) {
  struct x_mallinfo m; memset(&m, 0, sizeof m);
  struct mallinfo n = mallinfo();
  m.f[0] = (size_t)n.arena; m.f[7] = (size_t)n.uordblks; m.f[8] = (size_t)n.fordblks;
  return m;
}
extern size_t bp_usable_size(void *p);
static int   x_pthread_gettid_np(pthread_t t) {
  if (pthread_equal(t, pthread_self())) return gettid_fake();
  return diag_pthread_tid((void *)t);
}
static int   x_sched_getcpu(void) { return (int)svcGetCurrentProcessorNumber(); }
static unsigned x_sleep(unsigned s) { svcSleepThread((s64)s * 1000000000ll); return 0; }

/* ----------------------------------------------------------- thread names -- */
/* On Android UnityPlayer.java names the frame-loop thread "UnityMain". */
#define TN_MAX 96
static struct { u64 tid; char name[16]; } g_tn[TN_MAX];
static Mutex g_tn_lock;
static u64 g_main_tid;
static u64 cur_tid(void) { u64 t = 0; svcGetThreadId(&t, CUR_THREAD_HANDLE); return t; }
void sdt_main_thread_is_this(void) { g_main_tid = cur_tid(); }
static void tn_set(const char *name) {
  const u64 t = cur_tid();
  mutexLock(&g_tn_lock);
  int slot = -1;
  for (int i = 0; i < TN_MAX; i++) {
    if (g_tn[i].tid == t) { slot = i; break; }
    if (slot < 0 && !g_tn[i].tid) slot = i;
  }
  if (slot >= 0) { g_tn[slot].tid = t; snprintf(g_tn[slot].name, sizeof g_tn[slot].name, "%s", name); }
  mutexUnlock(&g_tn_lock);
}
static void tn_get(char *out) {
  const u64 t = cur_tid();
  const char *n = t == g_main_tid ? "UnityMain" : "Thread";
  mutexLock(&g_tn_lock);
  for (int i = 0; i < TN_MAX; i++) if (g_tn[i].tid == t) { n = g_tn[i].name; break; }
  snprintf(out, 16, "%s", n);
  mutexUnlock(&g_tn_lock);
}
int sdt_prctl(int option, unsigned long a2, unsigned long a3, unsigned long a4, unsigned long a5) {
  (void)a3; (void)a4; (void)a5;
  if (option == 15 && a2) {                                                                      /* PR_SET_NAME */
    diag_set_name(NULL, (const char *)a2);          /* the watchdog and the profiler know threads by name */
    if (cur_tid() != g_main_tid) tn_set((const char *)a2);
    return 0;
  }
  if (option == 16 && a2) { tn_get((char *)a2); return 0; }                                      /* PR_GET_NAME */
  return 0;
}
int sdt_pthread_setname_np(pthread_t t, const char *name) {
  if (name && pthread_equal(t, pthread_self()) && cur_tid() != g_main_tid) tn_set(name);
  return 0;
}

DynLibFunction sdt_imports[] = {
  { "AAudio_createStreamBuilder", (uintptr_t)&aa_createStreamBuilder },
  { "AAudioStreamBuilder_setDirection", (uintptr_t)&aa_setDirection },
  { "AAudioStreamBuilder_setDeviceId", (uintptr_t)&aa_setDeviceId },
  { "AAudioStreamBuilder_setFormat", (uintptr_t)&aa_setFormat },
  { "AAudioStreamBuilder_setChannelCount", (uintptr_t)&aa_setChannelCount },
  { "AAudioStreamBuilder_setSampleRate", (uintptr_t)&aa_setSampleRate },
  { "AAudioStreamBuilder_setPerformanceMode", (uintptr_t)&aa_setIgnored },
  { "AAudioStreamBuilder_setSharingMode", (uintptr_t)&aa_setIgnored },
  { "AAudioStreamBuilder_setDataCallback", (uintptr_t)&aa_setDataCallback },
  { "AAudioStreamBuilder_setFramesPerDataCallback", (uintptr_t)&aa_setFramesPerCb },
  { "AAudioStreamBuilder_setBufferCapacityInFrames", (uintptr_t)&aa_setCapacity },
  { "AAudioStreamBuilder_setSessionId", (uintptr_t)&aa_setSessionId },
  { "AAudioStreamBuilder_setErrorCallback", (uintptr_t)&aa_setErrorCallback },
  { "AAudioStreamBuilder_openStream", (uintptr_t)&aa_openStream },
  { "AAudioStreamBuilder_delete", (uintptr_t)&aa_builderDelete },
  { "AAudioStream_requestStart", (uintptr_t)&aa_requestStart },
  { "AAudioStream_requestPause", (uintptr_t)&aa_requestPause },
  { "AAudioStream_requestStop", (uintptr_t)&aa_requestStop },
  { "AAudioStream_requestFlush", (uintptr_t)&aa_requestFlush },
  { "AAudioStream_close", (uintptr_t)&aa_close },
  { "AAudioStream_getSampleRate", (uintptr_t)&aa_getSampleRate },
  { "AAudioStream_getFramesPerBurst", (uintptr_t)&aa_getFramesPerBurst },
  { "AAudioStream_getBufferSizeInFrames", (uintptr_t)&aa_getBufferSize },
  { "AAudioStream_setBufferSizeInFrames", (uintptr_t)&aa_setBufferSize },
  { "AAudioStream_getBufferCapacityInFrames", (uintptr_t)&aa_getBufferCapacity },
  { "AAudioStream_getXRunCount", (uintptr_t)&aa_getXRunCount },
  { "AAudioStream_getDeviceId", (uintptr_t)&aa_getDeviceId },
  { "AAudioStream_getSessionId", (uintptr_t)&aa_getSessionId },
  { "AAudioStream_isMMapUsed", (uintptr_t)&aa_isMMapUsed },
  { "AAudioStream_getState", (uintptr_t)&aa_getState },
  { "AAudioStream_waitForStateChange", (uintptr_t)&aa_waitForStateChange },
  { "AAudio_convertResultToText", (uintptr_t)&aa_resultText },
  { "__libc_current_sigrtmin", (uintptr_t)&x_sigrtmin },
  { "__write_chk", (uintptr_t)&x_write_chk },
  { "__pwrite_chk", (uintptr_t)&x_pwrite_chk },
  { "atof", (uintptr_t)&atof },
  { "dirfd", (uintptr_t)&x_dirfd },
  { "funopen", (uintptr_t)&funopen },
  { "getrlimit", (uintptr_t)&x_getrlimit },
  { "mallinfo", (uintptr_t)&x_mallinfo },
  { "malloc_usable_size", (uintptr_t)&bp_usable_size },
  { "pthread_gettid_np", (uintptr_t)&x_pthread_gettid_np },
  { "sched_getcpu", (uintptr_t)&x_sched_getcpu },
  { "sigsetjmp", (uintptr_t)&setjmp },          /* (env, savemask): there is no mask to save */
  { "sleep", (uintptr_t)&x_sleep },
  { "strndup", (uintptr_t)&strndup },
  { "strtok", (uintptr_t)&strtok },
};
size_t sdt_imports_num = sizeof sdt_imports / sizeof sdt_imports[0];

/* ------------------------------------------------------------- syscall() -- */

#define SYS_TGKILL        131
#define SYS_MEMFD_CREATE  279

long sdt_syscall(long number, long a, long b, long c, long d, long e, long f, int *handled) {
  (void)d; (void)e; (void)f;
  *handled = 1;
  switch (number) {
    case SYS_TGKILL: {
      const int tid = (int)b, sig = (int)c;
      static int told;
      if (told < 8) { told++; debugPrintf("[peak] tgkill(tid %d, signal %d): no signals here, ignored\n", tid, sig); }
      return 0;
    }
    case SYS_MEMFD_CREATE: {
      /* an anonymous file */
      static int seq;
      char path[512];
      snprintf(path, sizeof path, "%s/tmp/mfd%04d", managed_path(bp_game_root()),
               __atomic_fetch_add(&seq, 1, __ATOMIC_SEQ_CST) & 0x1fff);
      int fd = ((int (*)(const char *, int, int))dynlib_find_export("open"))(path, 01102 /* O_RDWR|O_CREAT|O_TRUNC */, 0666);
      static int told;
      if (told < 4) { told++; debugPrintf("[peak] memfd_create(%s) -> fd %d (%s)\n", (const char *)a, fd, path); }
      return fd;
    }
  }
  *handled = 0;
  return -1;
}
