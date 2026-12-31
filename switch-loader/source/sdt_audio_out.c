/* sdt_audio_out.c -- the port's sound output: one stereo 16-bit voice on the
 * system's audio renderer, fed by the mixer in opensles.c.
 *
 * It replaces SDL's audio device here. SDL's Switch driver, after handing a
 * buffer to the renderer, waits until that buffer is in the "playing" state.
 * If its thread does not get to run for longer than one buffer lasts (21 ms:
 * a level load does that), the buffer has gone from queued through playing to
 * done unseen, and the wait never ends: sound stops for good while the game
 * runs on. This loop asks a different question -- "is a buffer free?" -- whose
 * answer cannot be missed, and after a stall it simply carries on.
 * (`SDT_AUDIO=sdl` in env.txt selects SDL's device again.)
 * MIT.
 */
#include <malloc.h>
#include <stdint.h>
#include <string.h>
#include <switch.h>

#include "diag.h"
#include "sdt_port.h"
#include "util.h"

#define NBUF 8                   /* the most; A.nbuf are used, 85 ms together */

/* sound_gap = 1 (config.txt). The engine's sound update waits for a lock that FMOD holds while it mixes, 2 ms a frame. So the mixing
 * starts right after that update and fills the whole queue, instead of whenever a buffer gets free. It does not wait for the update when
 * less than 43 ms of sound are left, or when the game has not updated for 100 ms (loading). What is mixed stays the same. */
int bp_sound_gap;
static LEvent g_updated;
static _Atomic u64 g_updated_at;
static _Atomic u32 g_updates, g_fills; static _Atomic u64 g_update_ns, g_fill_ns, g_fill_worst, g_late;
void sdt_audio_game_updated(u64 took_ticks) {
  g_updates++; g_update_ns += armTicksToNs(took_ticks);
  g_updated_at = armGetSystemTick(); leventSignal(&g_updated);
}

static struct {
  AudioDriver drv;
  AudioDriverWaveBuf wb[NBUF];
  uint8_t *pool;
  int rate, channels, frames, bytes, nbuf;
  void (*fill)(void *ud, uint8_t *stream, int len);
  void *ud;
  Thread thread;
  _Atomic int run;
  volatile int xruns;
} A;

static void out_main(void *arg) {
  (void)arg;
  static uint8_t audio_tls[BIONIC_TLS_SIZE] __attribute__((aligned(16)));
  install_bionic_tls(audio_tls);
  diag_set_name(NULL, "sdt-audio");
  int started = 0, go = 0;                               /* go: after an update, until the queue is full */
  while (A.run) {
    int i, free_n = 0, pick = -1;
    audrvUpdate(&A.drv);
    for (i = 0; i < A.nbuf; i++) {
      if (A.wb[i].state == AudioDriverWaveBufState_Free || A.wb[i].state == AudioDriverWaveBufState_Done) {
        if (pick < 0) pick = i;
        free_n++;
      }
    }
    if (pick < 0) { if (go) { go = 0; leventClear(&g_updated); } audrenWaitFrame(); continue; }       /* all are waiting their turn */
    if (started && free_n == A.nbuf) A.xruns++;          /* voice drained all buffers */
    if (bp_sound_gap && started && !go && free_n * 2 <= A.nbuf && armTicksToNs(armGetSystemTick() - g_updated_at) < 100000000) { go = leventWait(&g_updated, 4000000); continue; }
    if (bp_sound_gap && !go) g_late++;
    const u64 t0 = armGetSystemTick();
    uint8_t *p = A.pool + (size_t)pick * A.bytes;
    A.fill(A.ud, p, A.bytes);
    { const u64 ns = armTicksToNs(armGetSystemTick() - t0); g_fills++; g_fill_ns += ns; if (ns > g_fill_worst) g_fill_worst = ns; }
    armDCacheFlush(p, A.bytes);
    memset(&A.wb[pick], 0, sizeof A.wb[pick]);
    A.wb[pick].data_raw = p; A.wb[pick].size = A.bytes; A.wb[pick].end_sample_offset = A.frames;
    audrvVoiceAddWaveBuf(&A.drv, 0, &A.wb[pick]);
    if (!audrvVoiceIsPlaying(&A.drv, 0)) audrvVoiceStart(&A.drv, 0);   /* it stops when it runs dry */
    audrvUpdate(&A.drv);
    started = 1;
  }
  diag_thread_unregister();
}

int sdt_audio_out_xruns(void) { return A.xruns; }
void sound_report(void) {                /* bench_flip.c */
  const u32 u = g_updates, f = g_fills;
  debugPrintf("[sound] %u updates of %.2f ms; %u buffers of %d frames mixed in %.2f ms each, worst %.1f, %u not after an update; dropouts so far %d\n",
              u, u ? g_update_ns / 1e6 / u : 0, f, A.frames, f ? g_fill_ns / 1e6 / f : 0, g_fill_worst / 1e6, (unsigned)g_late, A.xruns);
  g_updates = g_fills = 0; g_update_ns = g_fill_ns = g_fill_worst = g_late = 0;
}

/* 0 on success. `fill` is called on the output thread for `frames` S16 frames at a time. */
int sdt_audio_out_start_ex(void (*fill)(void *, uint8_t *, int), void *ud, int rate, int channels, int frames) {
  static const AudioRendererConfig cfg = {
    .output_rate = AudioRendererOutputRate_48kHz, .num_voices = 4, .num_effects = 0,
    .num_sinks = 1, .num_mix_objs = 1, .num_mix_buffers = 2,
  };
  static const u8 sink_ch[2] = { 0, 1 };
  if (A.run) return A.fill == fill && A.ud == ud ? 0 : -1;
  if (rate <= 0) rate = 48000;
  if (channels != 1) channels = 2;
  if (frames <= 0) frames = 1024;
  A.nbuf = frames <= 512 ? 8 : 4; leventInit(&g_updated, false, true);
  A.fill = fill; A.ud = ud; A.rate = rate; A.channels = channels;
  A.frames = frames; A.bytes = frames * channels * 2; A.xruns = 0;
  const size_t pool_sz = ((size_t)A.bytes * A.nbuf + 0xfff) & ~(size_t)0xfff;
  A.pool = memalign(AUDREN_MEMPOOL_ALIGNMENT, pool_sz);
  if (!A.pool) return -1;
  memset(A.pool, 0, pool_sz);
  Result rc = audrenInitialize(&cfg);
  if (R_FAILED(rc)) { debugPrintf("[audio-out] audrenInitialize: 0x%x\n", rc); free(A.pool); A.pool = NULL; return -1; }
  rc = audrvCreate(&A.drv, &cfg, 2);
  if (R_FAILED(rc)) { debugPrintf("[audio-out] audrvCreate: 0x%x\n", rc); audrenExit(); free(A.pool); A.pool = NULL; return -1; }
  const int mp = audrvMemPoolAdd(&A.drv, A.pool, pool_sz);
  audrvMemPoolAttach(&A.drv, mp);
  audrvDeviceSinkAdd(&A.drv, AUDREN_DEFAULT_DEVICE_NAME, 2, sink_ch);
  audrvUpdate(&A.drv);
  rc = audrenStartAudioRenderer();
  if (R_FAILED(rc)) { debugPrintf("[audio-out] start renderer: 0x%x\n", rc); audrvClose(&A.drv); audrenExit(); free(A.pool); A.pool = NULL; return -1; }
  audrvVoiceInit(&A.drv, 0, channels, PcmFormat_Int16, rate);
  audrvVoiceSetDestinationMix(&A.drv, 0, AUDREN_FINAL_MIX_ID);
  if (channels == 2) {
    audrvVoiceSetMixFactor(&A.drv, 0, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&A.drv, 0, 0.0f, 0, 1);
    audrvVoiceSetMixFactor(&A.drv, 0, 0.0f, 1, 0);
    audrvVoiceSetMixFactor(&A.drv, 0, 1.0f, 1, 1);
  } else {
    audrvVoiceSetMixFactor(&A.drv, 0, 1.0f, 0, 0);
    audrvVoiceSetMixFactor(&A.drv, 0, 1.0f, 0, 1);
  }
  audrvVoiceStart(&A.drv, 0);
  A.run = 1;
  /* above the engine's worker threads (0x3b): sound must not wait behind a level load;
   * prefer core 2 so FMOD's DSP/Vorbis mixer stays off UnityMain's core 0. */
  static const int PRIOS[] = { 0x30, 0x35, 0x3b };
  rc = 1;
  for (size_t i = 0; i < sizeof PRIOS / sizeof PRIOS[0] && R_FAILED(rc); i++) {
    rc = threadCreate(&A.thread, out_main, NULL, NULL, 0x80000, PRIOS[i], 2);
    if (R_FAILED(rc))
      rc = threadCreate(&A.thread, out_main, NULL, NULL, 0x80000, PRIOS[i], -2);
  }
  if (R_SUCCEEDED(rc)) {
    rc = threadStart(&A.thread);
    if (R_FAILED(rc)) threadClose(&A.thread);
  }
  if (R_FAILED(rc)) { debugPrintf("[audio-out] thread: 0x%x\n", rc); A.run = 0; audrvClose(&A.drv); audrenExit(); free(A.pool); A.pool = NULL; return -1; }
  debugPrintf("[fmod] [audio-out] renderer voice: %d Hz %d ch, %d frames a buffer, %d buffers\n", rate, channels, frames, A.nbuf);
  return 0;
}

int sdt_audio_out_start(void (*fill)(void *, uint8_t *, int), int frames) {
  return sdt_audio_out_start_ex(fill, NULL, 48000, 2, frames);
}

void sdt_audio_out_stop(void) {
  if (!A.run) return;
  A.run = 0;
  threadWaitForExit(&A.thread); threadClose(&A.thread);
  audrvClose(&A.drv); audrenExit();
  free(A.pool);
  memset(&A, 0, sizeof A);
}
