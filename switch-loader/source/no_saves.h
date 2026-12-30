/* no_saves.h -- config.txt: bench = island. The benchmark starts a run of its own, and PEAK deletes the player's quicksave when a
 * run ends. So while it is on, nothing the game keeps may change: this refuses every write, rename and delete of those files.
 * It holds however the benchmark ends: a crash, HOME, a button. Settings (prefs.kv) stay in memory, see unity_jni.c. MIT. */
#pragma once
#include <errno.h>
#include <string.h>

extern int bp_no_saves;                  /* bp_config.c */

/* files/quicksave.peak and whatever is written next to it; files/platform/: progress, badges, statistics (OfflinePlatform.cs) */
static inline int is_save(const char *path) {
  if (!path) return 0;
  const char *b = strrchr(path, '/'); b = b ? b + 1 : path;
  return !strncasecmp(b, "quicksave.peak", 14) || !strncasecmp(b, "prefs.kv", 8) || strstr(path, "/files/platform/") != NULL;
}

/* Is this change refused? Then errno is set and the caller returns -1. */
static inline int save_refused(const char *what, const char *path) {
  if (!bp_no_saves || !is_save(path)) return 0;
  debugPrintf("[bench] %s of %s refused: the benchmark saves nothing\n", what, path);
  errno = EROFS;
  return 1;
}
