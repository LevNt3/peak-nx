/* Stands in for the loader's peaknx_mark: keeps the marks for the test. */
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
