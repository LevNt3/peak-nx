/* bench_flip = 1 (config.txt, for tests): one run compares lift_wind and sound_gap at the same spot. It goes with
 * ab = shadow=1024, whose rounds have four parts: plain, word, plain, plain. lift_wind is on in the two in the middle,
 * so they are: neither, both, lift_wind, neither. sound_gap changes from round to round (two views each).
 * With bench = pictures the three flights are: neither, both, lift_wind. */
#include <stdio.h>
#include <string.h>
#include "util.h"
int bp_bench_flip;
extern int bp_sound_gap;
_Atomic int bench_flip_lift;              /* wanted; vk_tweaks.c takes it over between two frames */
void bench_flip_part(void) {              /* a part of bench = island has ended */
  static unsigned n; if (!bp_bench_flip) return;
  void sound_report(void); sound_report();
  debugPrintf("[flip] that was part %u: lift_wind %d, sound_gap %d\n", n, bench_flip_lift, bp_sound_gap);
  n++; bench_flip_lift = n % 4 == 1 || n % 4 == 2; bp_sound_gap = n / 8 % 2;
}
void bench_flip_log(const char *line) {   /* the game logs a flight's name when it has ended */
  const char *p = bp_bench_flip ? strstr(line, "[peak-nx] pictures: ") : NULL;
  if (p && (p = strchr(p, '.'))) { bench_flip_lift = p[1] != '2'; debugPrintf("[flip] lift_wind %d from here\n", bench_flip_lift); }
}
