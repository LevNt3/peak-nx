/* clocks.c -- see clocks.h. Once a second it reads clocks, heat, fan and battery, and logs them every other second. MIT. */
#include <malloc.h>
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>

#include "clocks.h"
#include "util.h"

#define INI "sdmc:/config/sys-clk/config.ini"
int bp_clocks;
static Mutex g_lock;                        /* want, the file and when they changed */
static int g_want[CLOCKS], g_dirty, g_ours; /* g_ours: the file holds our entry */
static uint64_t g_asked, g_written, g_title;
static char *g_old;                         /* the file as it was */
static long g_old_n = -1;                   /* -1: there was none */
static _Atomic int g_ready, g_ok;
static const char *volatile g_why;

static uint64_t ms(void) { return armTicksToNs(armGetSystemTick()) / 1000000; }

/* A new file next to it, then the name changes hands: sys-clk looks at the time of the file three times a second and must never see half of one. */
static int put(const char *text, size_t n) {
  while (g_written && ms() - g_written < 3000) svcSleepThread(100000000ll);       /* the card keeps times in steps of two seconds */
  FILE *f = fopen(INI ".peaknx", "wb");
  int ok = f && fwrite(text, 1, n, f) == n;
  if (f) ok = fclose(f) == 0 && ok;
  if (ok) { unlink(INI); ok = rename(INI ".peaknx", INI) == 0; }
  g_written = ms();
  if (!ok) debugPrintf("[clocks] cannot write " INI "\n");
  return ok;
}
static void apply(void) {                    /* g_lock held */
  g_dirty = 0;
  const int any = g_want[0] || g_want[1] || g_want[2];
  if (!any) { if (g_ours && (g_old_n < 0 ? unlink(INI) == 0 : put(g_old, (size_t)g_old_n))) g_ours = 0; return; }
  char *t = clocks_ini(g_old, g_title, g_want);
  if (t) { g_ours = 1; put(t, strlen(t)); free(t); }
}
int peaknx_clock(int which, int mhz) {
  if (!g_ok || !clock_allowed(which, mhz)) return 0;
  mutexLock(&g_lock); g_want[which] = mhz; g_dirty = 1; g_ready = 0; g_asked = ms(); mutexUnlock(&g_lock);
  return 1;
}
int peaknx_clocks_ready(void) { return !g_ok || g_ready; }
void peaknx_clocks_off(void) {
  if (!g_ok) return;
  mutexLock(&g_lock); memset(g_want, 0, sizeof g_want); g_ready = 0; g_asked = ms(); apply(); mutexUnlock(&g_lock);
}
const char *clocks_why(void) { return g_why; }

/* The CPU's real speed: additions that wait for each other take one cycle each. The best of five, as others may run in between. */
static unsigned cpu_real(void) {
  uint64_t best = ~0ull;
  for (int k = 0; k < 5; k++) {
    uint64_t x = 0, n = 10000; const uint64_t t = armGetSystemTick();
    __asm__ volatile("1: add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n add %0,%0,#1\n"
                     " add %0,%0,#1\n add %0,%0,#1\n subs %1,%1,#1\n b.ne 1b" : "+r"(x), "+r"(n) :: "cc");
    const uint64_t d = armGetSystemTick() - t; if (d && d < best) best = d;
  }
  return (unsigned)(100000ull * armGetSystemTickFreq() / best / 1000000);
}
static ClkrstSession g_clk[CLOCKS];
static TsSession g_ts[2];
static FanController g_fan;
static I2cSession g_gauge;
static int g_has_fan, g_has_gauge;

static int battery(int *ma, int *mv) {        /* the fuel gauge: voltage and current now; below zero the battery empties */
  uint16_t v[2] = { 0 };
  const uint8_t cmd[5] = { I2cTransactionOption_Start << 6, 1, 0x09, 1 | (I2cTransactionOption_All << 6), sizeof v };      /* send the register, receive */
  if (!g_has_gauge || R_FAILED(i2csessionExecuteCommandList(&g_gauge, v, sizeof v, cmd, sizeof cmd))) return 0;
  *mv = (v[0] >> 3) * 625 / 1000; *ma = (int16_t)v[1] * 15625 / 100000;
  return 1;
}
static void watch(void *arg) {
  (void)arg;
  uint64_t right = ms();
  for (unsigned n = 0;; n++) {
    mutexLock(&g_lock);
    if (g_dirty && ms() - g_asked >= 200) apply();
    int want[CLOCKS]; memcpy(want, g_want, sizeof want);
    const int settled = !g_dirty; const uint64_t asked = g_asked;
    mutexUnlock(&g_lock);
    unsigned hz[CLOCKS] = { 0 }; float chip = 0, board = 0, fan = -1;
    for (int i = 0; i < CLOCKS; i++) clkrstGetClockRate(&g_clk[i], &hz[i]);
    if (R_FAILED(tsSessionGetTemperature(&g_ts[0], &chip))) chip = 0;
    const int match = clocks_match(want, hz);
    extern int perf_is_loading;
    mutexLock(&g_lock); g_ready = match && settled && asked == g_asked; mutexUnlock(&g_lock);
    if (match || !settled || perf_is_loading || !asked) right = ms();         /* asked is 0 until the first word: before that the game loads */
    const char *why = clocks_verdict(chip, (int)((ms() - right) / 1000));
    if (why && !g_why) {
      debugPrintf("[clocks] stop: %s (chip %.1f C, clocks %u %u %u, asked %d %d %d)\n", why, chip, hz[0] / 1000000, hz[1] / 1000000, hz[2] / 1000000, want[0], want[1], want[2]);
      debug_log_flush(); peaknx_clocks_off(); g_why = why;                    /* stock first, then the guard closes PEAK */
    }
    if (n % 4 == 0) {
      u32 percent = 0; PsmChargerType charger = 0; int ma = 0, mv = 0;
      tsSessionGetTemperature(&g_ts[1], &board); if (g_has_fan) fanControllerGetRotationSpeedLevel(&g_fan, &fan);
      psmGetBatteryChargePercentage(&percent); psmGetChargerType(&charger); battery(&ma, &mv);
      debugPrintf("[clocks] %lu s: cpu %.1f (measured %u) gpu %.1f mem %.1f MHz, asked %d %d %d%s; chip %.1f C, board %.1f C, fan %.0f %%; battery %u %%, %d mA, %d mV, charger %d\n",
                  ms() / 1000, hz[0] / 1e6, cpu_real(), hz[1] / 1e6, hz[2] / 1e6, want[0], want[1], want[2], match ? "" : " NOT YET", chip, board, fan * 100, percent, ma, mv, charger);
    }
    svcSleepThread(500000000ll);
  }
}
void clocks_start(void) {
  static const PcvModuleId ID[CLOCKS] = { PcvModuleId_CpuBus, PcvModuleId_GPU, PcvModuleId_EMC };
  static Thread t; u64 title = 0; struct stat st; float chip = 0; const char *bad = NULL;
  Result rc = clkrstInitialize();
  for (int i = 0; i < CLOCKS && R_SUCCEEDED(rc); i++) rc = clkrstOpenSession(&g_clk[i], ID[i], 3);
  if (R_FAILED(rc)) bad = "the clocks cannot be read";
  else if (R_FAILED(rc = tsInitialize()) || R_FAILED(rc = tsOpenSession(&g_ts[0], TsDeviceCode_LocationExternal)) || R_FAILED(rc = tsSessionGetTemperature(&g_ts[0], &chip)) || chip < 1) bad = "no temperature";
  else if (R_FAILED(rc = svcGetInfo(&title, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)) || !title) bad = "no title";
  else if (stat("sdmc:/config/sys-clk", &st)) bad = "no folder of sys-clk";
  else if (stat(INI, &st)) g_old = calloc(1, 1);
  else {
    FILE *f = fopen(INI, "rb"); g_old = st.st_size > 65536 ? NULL : calloc(1, (size_t)st.st_size + 1);
    if (f && g_old && fread(g_old, 1, (size_t)st.st_size, f) == (size_t)st.st_size) g_old_n = st.st_size; else bad = "sys-clk's config.ini cannot be read";
    if (f) fclose(f);
  }
  if (!bad) {
    tsOpenSession(&g_ts[1], TsDeviceCode_LocationInternal); psmInitialize();
    g_has_fan = R_SUCCEEDED(fanInitialize()) && R_SUCCEEDED(fanOpenController(&g_fan, 0x3D000001));
    g_has_gauge = R_SUCCEEDED(i2cInitialize()) && R_SUCCEEDED(i2cOpenSession(&g_gauge, I2cDevice_Max17050));
    g_title = title; g_ok = 1;
    if (R_FAILED(rc = threadCreate(&t, watch, NULL, NULL, 0x8000, 0x2B, -2)) || R_FAILED(rc = threadStart(&t))) { g_ok = 0; bad = "no thread"; }
  }
  if (bad) { debugPrintf("[clocks] not possible: %s (%#x)\n", bad, rc); return; }
  debugPrintf("[clocks] through sys-clk for title %016lx, file of %ld bytes, stops at %d C\n", g_title, g_old_n, CLOCK_TOO_HOT);
}
