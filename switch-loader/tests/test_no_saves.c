/* gcc -std=gnu11 -Wall -fsanitize=undefined,address test_no_saves.c -o t && ./t
 * Which files bench = island protects, and that every way to change a file asks first (read from libc_shim.c and imports.c). */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <string.h>
static int said; static void debugPrintf(const char *f, ...) { (void)f; said++; }
#include "../source/no_saves.h"
int bp_no_saves;

static char *text(const char *p) { FILE *f = fopen(p, "rb"); assert(f); char *b = calloc(1, 1 << 20); assert(fread(b, 1, (1 << 20) - 1, f)); fclose(f); return b; }
/* the function that starts with `head` calls save_refused before it calls `act` */
static void asks(const char *src, const char *head, const char *act) {
  const char *f = strstr(src, head); assert(f); const char *end = strstr(f, "\n}\n"), *one = strchr(f + 1, '\n'); if (one[-1] == '}') end = one;
  const char *g = strstr(f, "save_refused("), *a = strstr(f, act); if (!(g && g < end && a && g < a)) { printf("%s: not guarded\n", head); exit(1); }
}
int main(void) {
  const char *yes[] = { "sdmc:/switch/peak-nx/files/quicksave.peak", "sdmc:/switch/peak-nx/files/quicksave.peak.bak", "sdmc:/switch/peak-nx/files/platform/stats.txt",
                        "sdmc:/switch/peak-nx/files/platform/GameProgress.sav.tmp", "sdmc:/switch/peak-nx/prefs.kv", "sdmc:/switch/peak-nx/prefs.kv.tmp", "/switch/peak-nx/files/QuickSave.peak" };
  const char *no[] = { "sdmc:/switch/peak-nx/debug.log", "sdmc:/switch/peak-nx/cache/pipelines.bin", "sdmc:/switch/peak-nx/files/il2cpp/code.ver", "sdmc:/switch/peak-nx/files/StreamingAssets/maps/levels0-31.assetbundle", "", NULL };
  for (unsigned i = 0; i < sizeof yes / sizeof *yes; i++) {
    bp_no_saves = 0; assert(!save_refused("x", yes[i]) && !said);
    bp_no_saves = 1; errno = 0; assert(save_refused("x", yes[i]) && errno == EROFS && said); said = 0;
  }
  for (unsigned i = 0; i < sizeof no / sizeof *no; i++) assert(!save_refused("x", no[i]) && !said);
  char *c = text("../source/libc_shim.c"), *m = text("../source/imports.c"), *j = text("../source/unity_jni.c");
  asks(c, "\nint open_fake(", " open(path"); asks(c, "\nFILE *fopen_fake(", " fopen(path"); asks(c, "\nint rename_fake(", "rename(oldp"); asks(c, "\nint truncate_fake(", "ftruncate(");
  asks(c, "\nint unlink_fake(", " unlink(path"); asks(c, "\nint remove_fake(", " remove(path");
  /* the engine gets no other function that changes a file by its name */
  const char *t[] = { "open", "openat", "fopen", "remove", "rename", "unlink", "unlinkat", "truncate" };
  for (unsigned i = 0; i < sizeof t / sizeof *t; i++) { char k[80]; snprintf(k, sizeof k, "{ \"%s\", (uintptr_t)&%s_fake }", t[i], t[i]); if (!strstr(m, k)) { printf("%s goes around the guard\n", t[i]); return 1; } }
  const char *others[] = { "\"open64\"", "\"fopen64\"", "\"creat\"", "\"renameat\"", "\"freopen\"", "\"truncate64\"", "\"mkstemp\"" };
  for (unsigned i = 0; i < sizeof others / sizeof *others; i++) if (strstr(m, others[i])) { printf("%s is given to the engine: guard it\n", others[i]); return 1; }
  const char *fl = strstr(j, "if(!g_kv_dirty) return;"), *g = strstr(fl, "bp_no_saves"), *w = strstr(fl, "fopen(tmp"); assert(fl && g && w && g < w);
  free(c); free(m); free(j); puts("ok"); return 0;
}
