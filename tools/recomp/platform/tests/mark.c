/* Stands in for the loader's peaknx_mark: keeps the last mark for the test. */
#include <string.h>
static char last[512];
void peaknx_mark(const char *what) { if (*what) strncpy(last, what, sizeof last - 1); }
const char *last_mark(void) { return last; }
