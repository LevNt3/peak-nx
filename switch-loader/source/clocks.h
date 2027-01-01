/* clocks.h -- bench = island with cpu= or gpu= in ab: the benchmark tries higher clocks through sys-clk's own config file. MIT.
 * sys-clk keeps its limits (handheld: GPU 614 MHz on battery, 768 on a USB charger), and when PEAK ends, however it ends, the clocks
 * are the system's again, because the entry counts for this title only. Nothing here touches a clock, a voltage or the fan itself. */
#pragma once
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The speeds Nintendo uses itself: 1785 while loading, 768 and 1600 in the dock. Nothing above them without asking the player. */
enum { CLOCK_CPU, CLOCK_GPU, CLOCK_MEM, CLOCKS, CLOCK_TOO_HOT = 80, CLOCK_WRONG_S = 12 };
static const int CLOCK_MAX[CLOCKS] = { 1785, 768, 1600 }, CLOCK_STOCK[CLOCKS] = { 1020, 460, 1600 };       /* stock: what perf_init asks for, handheld */

static inline int clock_allowed(int which, int mhz) { return which >= 0 && which < CLOCKS && (!mhz || (mhz >= 300 && mhz <= CLOCK_MAX[which])); }

/* Are the clocks as asked? 0 in want: the system's own. */
static inline int clocks_match(const int want[CLOCKS], const unsigned hz[CLOCKS]) {
  for (int i = 0; i < CLOCKS; i++) { const int d = (int)(hz[i] / 1000000) - (want[i] ? want[i] : CLOCK_STOCK[i]); if (d < -2 || d > 2) return 0; }
  return 1;
}

/* Why the test must end now, or NULL. wrong: seconds since the clocks were last as asked. chip: degrees, below 1 if it cannot be read. */
static inline const char *clocks_verdict(float chip, int wrong) {
  return !(chip >= 1) ? "the chip's temperature cannot be read" : chip >= CLOCK_TOO_HOT ? "the chip is too hot" : wrong >= CLOCK_WRONG_S ? "the clocks are not as asked" : 0;
}

/* sys-clk's config.ini with this title's entry replaced; everything else stays byte for byte. The caller frees it. NULL: no memory. */
static inline char *clocks_ini(const char *old, uint64_t title, const int want[CLOCKS]) {
  static const char *const KEY[CLOCKS] = { "cpu", "gpu", "mem" };
  char me[32], *out = malloc(strlen(old) + 256), *o = out;
  if (!out) return NULL;
  snprintf(me, sizeof me, "[%016llX]", (unsigned long long)title);
  int skip = 0;
  for (const char *p = old; *p;) {
    const char *e = strchr(p, '\n'); e = e ? e + 1 : p + strlen(p);
    const char *s = p; while (s < e && isspace((unsigned char)*s)) s++;
    if (s < e && *s == '[') skip = !strncasecmp(s, me, strlen(me));
    if (!skip) { memcpy(o, p, (size_t)(e - p)); o += e - p; }
    p = e;
  }
  if (o > out && o[-1] != '\n') *o++ = '\n';
  o += sprintf(o, "%s\n", me);
  for (int i = 0; i < CLOCKS; i++) if (want[i]) o += sprintf(o, "handheld_%s=%d\n", KEY[i], want[i]);
  *o = 0;
  return out;
}

extern int bp_clocks;                       /* bp_config.c: ab asks for clocks */
void clocks_start(void);
const char *clocks_why(void);               /* for the guard: why the benchmark must end, or NULL */
int peaknx_clock(int which, int mhz);       /* AbTest.cs; 0 MHz: as the system wants it. Returns 0 if that is not allowed or cannot work */
int peaknx_clocks_ready(void);              /* the clocks are as asked */
void peaknx_clocks_off(void);               /* sys-clk's file as it was; returns when that is done */
