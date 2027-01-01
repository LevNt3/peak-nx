/* bp_config.c -- <root>/config.txt: the port's own settings. Everything else is in PEAK's menus. MIT. */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bench_guard.h"
#include "bp_config.h"
#include "bp_root.h"
#include "config.h"
#include "unity_jni.h"
#include "util.h"

int bp_res_w = 1280, bp_res_h = 720;
int peak_buttons_by_position = 0;
int bp_skip_draws = 0;                   /* not in the template: only for testing in an emulator */
int bp_no_saves = 0;                     /* no_saves.h */
int bp_mmap_arena_mb = 96;               /* file maps only: the engine's reservations go to the address window */

static const char TEMPLATE[] =
  "# PEAK for Switch: settings read at every launch.\n"
  "\n"
  "# Height of the picture the game draws, 540 to 1080. Lower is faster.\n"
  "resolution = 720\n"
  "\n"
  "# label:    the button marked A does what the game shows as A\n"
  "# position: buttons sit where they do on an Xbox controller (Switch B is A)\n"
  "buttons = label\n";

static char *trim(char *s) {
  while (isspace((unsigned char)*s)) s++;
  size_t n = strlen(s);
  while (n && isspace((unsigned char)s[n - 1])) s[--n] = 0;
  return s;
}

void bp_config_load(void) {
  char path[640], line[256];
  snprintf(path, sizeof path, "%s/config.txt", bp_game_root());
  FILE *f = fopen(path, "r");
  if (!f && (f = fopen(path, "w"))) { fputs(TEMPLATE, f); fclose(f); f = fopen(path, "r"); }
  while (f && fgets(line, sizeof line, f)) {
    line[strcspn(line, "#")] = 0;
    char *eq = strchr(line, '=');
    if (!eq) continue;
    *eq = 0;
    const char *key = trim(line), *val = trim(eq + 1);
    if (!strcmp(key, "resolution")) {
      int h = atoi(val);
      if (h < 540 || h > 1080) debugPrintf("[config] resolution must be 540 to 1080\n");
      h = h < 540 ? 540 : h > 1080 ? 1080 : h;
      bp_res_h = h & ~1;
      bp_res_w = (bp_res_h * 16 / 9 + 3) & ~7;
    } else if (!strcmp(key, "buttons")) peak_buttons_by_position = !strcmp(val, "position");
    else if (!strcmp(key, "bench")) {                                                        /* test builds: PlayTest.cs */
      if (!strcmp(val, "island")) { setenv("BENCH", "island", 1); bp_no_saves = 1; }        /* IslandRoute.cs */
      else if (!strcmp(val, "pictures")) { setenv("BENCH", "pictures", 1); bp_no_saves = 1; debugPrintf("[config] bench = pictures\n"); }
      else if (!strcmp(val, "turns")) { setenv("BENCH", "turns", 1); bp_no_saves = 1; debugPrintf("[config] bench = turns\n"); }
      else if (atoi(val)) setenv("BENCH", "1", 1);
    }
    else if (!strcmp(key, "bench_limit")) { const int s = atoi(val); if (s >= 30 && s < bp_bench_limit) bp_bench_limit = s; }
    else if (!strcmp(key, "hold")) { if (atoi(val) > 0) setenv("PEAKNX_HOLD", val, 1); }      /* IslandRoute.cs */
    else if (!strcmp(key, "fps")) { if (atoi(val)) setenv("PEAKNX_FPS", "1", 1); }        /* RenderTuning.cs */
    else if (!strcmp(key, "render_test")) setenv("PEAKNX_RENDER", val, 1);                 /* RenderTuning.cs, class Trial */
    else if (!strcmp(key, "far_mesh")) { extern int bp_far_mesh; if (atof(val) > 0) { bp_far_mesh = 1; setenv("PEAKNX_FARMESH", val, 1); } }   /* FarMesh.cs */
    else if (!strcmp(key, "early_prepass")) { if (atoi(val) == 1) setenv("PEAKNX_EARLY_PREPASS", "1", 1); }   /* EarlyPrepass.cs */
    else if (!strcmp(key, "ab")) { extern int bp_far_mesh; if (*val) setenv("PEAKNX_AB", val, 1); if (strstr(val, "far_mesh=")) bp_far_mesh = 1;
      extern int bp_clocks; if (strstr(val, "cpu=") || strstr(val, "gpu=") || strstr(val, "mem=")) bp_clocks = 1; }               /* AbTest.cs */
    else if (!strcmp(key, "profile")) setenv("SDT_PROFILE", val, 1);                       /* sdt_prof.c: samples a second */
    else if (!strcmp(key, "skip_draws")) bp_skip_draws = atoi(val);
    else if (!strcmp(key, "gpu_profile")) { extern int bp_gpu_profile; bp_gpu_profile = atoi(val); extern int bp_gpu_probe; if (bp_gpu_profile == 4) { bp_gpu_profile = 1; bp_gpu_probe = 1; } }
    else if (!strcmp(key, "early_z")) { extern int bp_early_z; bp_early_z = atoi(val); }           /* vk_tweaks.c */
    else if (!strcmp(key, "trim_shaders")) { extern int bp_trim_shaders; bp_trim_shaders = atoi(val); }
    else if (!strcmp(key, "no_empty_fs")) { extern int bp_no_empty_fs; bp_no_empty_fs = atoi(val); }
    else if (!strcmp(key, "shader_swap")) { extern int bp_shader_swap; bp_shader_swap = atoi(val); }
    else if (!strcmp(key, "lift_wind")) { extern int bp_lift_wind; bp_lift_wind = atoi(val); }
    else if (!strcmp(key, "spare_blocks")) { extern int bp_spare_blocks; bp_spare_blocks = atoi(val); }     /* oc_spare.h */
    else if (!strcmp(key, "early_submit")) { extern int bp_early_submit; bp_early_submit = atoi(val); }     /* engine_patch.c */
    else if (!strcmp(key, "late_free")) { extern int bp_late_free; const int n = atoi(val); bp_late_free = n < 0 ? 0 : n > 8 ? 8 : n; }       /* gpu_fault.c */
    else if (!strcmp(key, "keep_zcull")) { extern int bp_keep_zcull; bp_keep_zcull = atoi(val); }
    else debugPrintf("[config] unknown setting \"%s\"\n", key);
  }
  if (f) fclose(f);
  if (bp_no_saves) debugPrintf("[config] bench = island: the game plays by itself and saves nothing\n");
  debugPrintf("[config] the game draws %d x %d, buttons by %s\n", bp_res_w, bp_res_h, peak_buttons_by_position ? "position" : "label");
}

/* Unity remembers the last screen size; a stale one would win over config.txt. */
void bp_config_sync_prefs(void) {
  static const char *const K[2] = { "Screenmanager Resolution Width", "Screenmanager Resolution Height" };
  const int want[2] = { bp_res_w, bp_res_h };
  for (int i = 0; i < 2; i++) {
    char v[16];
    snprintf(v, sizeof v, "%d", want[i]);
    const char *cur = bp_prefs_has(K[i]) ? bp_prefs_get(K[i]) : NULL;
    if (cur && strcmp(cur, v)) bp_prefs_set('I', K[i], v);
  }
}
