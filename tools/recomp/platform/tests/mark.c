/* Stands in for the loader's peaknx_mark: keeps the marks for the test. */
#include <stdio.h>
#include <string.h>
static char last[512], all[1 << 16];
void peaknx_mark(const char *what) {
  if (!*what) return;
  strncpy(last, what, sizeof last - 1);
  if (strlen(all) + strlen(what) + 2 < sizeof all) { strcat(all, what); strcat(all, "\n"); }
}
const char *last_mark(void) { return last; }
const char *all_marks(void) { return all; }
void forget_marks(void) { all[0] = 0; }
/* And for clocks.c: takes what it allows, and is ready after three questions. */
static int mhz[3], waits; static char asked[1 << 12];
int peaknx_clock(int which, int want) {
  if (want > (which == 0 ? 1785 : which == 1 ? 768 : 1600)) return 0;
  char t[32]; mhz[which] = want; waits = 3; sprintf(t, "%d:%d ", which, want); strncat(asked, t, sizeof asked - strlen(asked) - 1); return 1;
}
int peaknx_clocks_ready(void) { return waits ? !--waits : 1; }
void peaknx_clocks_off(void) { mhz[0] = mhz[1] = mhz[2] = 0; strncat(asked, "off ", sizeof asked - strlen(asked) - 1); }
const char *clocks_asked(void) { return asked; }
