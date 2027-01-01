/* main.c -- entry point: heap layout, module loading, engine patches, boot order. MIT (see LICENSE). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include <sys/stat.h>
#include <unistd.h>

#include <SDL2/SDL.h>

#include "android_native_unity.h"
#include "asset_pack.h"
#include "bench_guard.h"
#include "clocks.h"
#include "bp_config.h"
#include "bp_net.h"
#include "bp_root.h"
#include "config.h"
#include "diag.h"
#include "error.h"
#include "imports.h"
#include "jni_fake.h"
#include "libc_shim.h"
#include "opensles.h"
#include "sdt_port.h"
#include "so_util.h"
#include "util.h"

so_module main_mod, unity_mod, il2cpp_mod, burst_mod;

static uint32_t g_frame_count;
uint32_t port_frame_count(void) { return g_frame_count; }
void     port_frame_tick(void)  { g_frame_count++; }

/* The engine reads its stack guard through the thread pointer, so the main thread needs a
 * Bionic-shaped TLS block, installed again after anything in libnx that may have moved it. */
static uint8_t main_tls[BIONIC_TLS_SIZE] __attribute__((aligned(16)));
/* Static storage starts zeroed. Reinstalling the pointer must preserve live slots. */
void bp_reassert_main_tls(void) { armSetTlsRw(main_tls + BIONIC_TLS_TP_OFFSET); }

void unity_environment_init(const char *data_root);
int  bp_boot_and_run(void);
void peak_pad_init(void);
void sdt_prof_start(void);
int  oc_arena_init(void *window, size_t window_bytes, void *pool, size_t pool_bytes);
extern int oc_code_window;

/* names an address in a crash report */
int crash_resolve_module(uintptr_t addr, char *name, size_t cap, uintptr_t *base) {
  so_module *m = so_find_module_by_addr((const void *)addr);
  if (!m) return 0;
  snprintf(name, cap, "%s", m->name[0] ? m->name : "?");
  if (base) *base = (uintptr_t)m->load_virtbase;
  return 1;
}

/* ---- heap: newlib gets the front, the game's modules the tail ------------------------------ */
#define MB (1024u * 1024)
#define SO_REGION_BYTES (192u * MB)      /* libunity 29, libil2cpp 153, Burst 1 */
#define MIN_NEWLIB_MB   1024u            /* below this PEAK cannot get to its menu */
#define OC_WINDOW_GB    8u               /* address space for the engine's reservations (libc_shim.c) */

static void  *so_base;
static size_t so_room;
static size_t heap_granted, heap_newlib;

void  *g_mmap_arena_base;                /* read by libc_shim.c; zero selects its own arena */
size_t g_mmap_arena_size;
int    g_overcommit;

void __libnx_initheap(void) {
  void *addr = NULL; size_t size = 0;
  if (envHasHeapOverride()) {            /* hbmenu as an applet: too small, reported in main() */
    addr = envGetHeapOverrideAddr(); size = envGetHeapOverrideSize();
  } else {
    u64 total = 0, used = 0;
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    const u64 keep = (u64)GFX_RESERVE_MB * MB;
    size = total > used + keep ? (total - used - keep) & ~0x1FFFFFull : 0x20000000;
    if (R_FAILED(svcSetHeapSize(&addr, size))) diagAbortWithResult(MAKERESULT(Module_Libnx, LibnxError_HeapAllocFailed));
  }
  size_t zone = SO_REGION_BYTES;
  if (zone > size / 2) zone = size / 2;
  extern char *fake_heap_start, *fake_heap_end;
  fake_heap_start = addr;
  fake_heap_end = (char *)addr + (size - zone);
  so_base = (void *)ALIGN_MEM((uintptr_t)fake_heap_end, 0x1000);
  so_room = (size_t)((char *)addr + size - (char *)so_base) & ~(size_t)0xfff;
  heap_granted = size; heap_newlib = size - zone;
}

static void check_memory(void) {
  debugPrintf("[heap] %u MB: %u MB newlib, %u MB modules; applet type %d\n", (unsigned)(heap_granted / MB),
              (unsigned)(heap_newlib / MB), (unsigned)(so_room / MB), (int)appletGetAppletType());
  if (heap_newlib / MB < MIN_NEWLIB_MB)
    fatal_error("Only %u MB of memory is available; PEAK needs far more.\n\n"
                "Start it with title override: hold R while launching an\ninstalled game, not from the album.", (unsigned)(heap_newlib / MB));
}

/* The engine reserves address space in large blocks and commits a part of each. */
static void open_reservation_window(void) {
  const size_t A = 256u * MB;
  void *win = NULL; size_t size = 0;
  for (size_t want = (size_t)OC_WINDOW_GB << 30; want >= ((size_t)1 << 30) && !win; want >>= 1) {
    virtmemLock();
    uint8_t *w = virtmemFindCodeMemory(want + A, 0x200000);
    if (w && virtmemAddReservation(w, want + A)) { win = (void *)(((uintptr_t)w + A - 1) & ~(A - 1)); size = want; }
    virtmemUnlock();
  }
  oc_code_window = 1;
  const int ok = win && oc_arena_init(win, size, NULL, 0);
  debugPrintf("[oc] window %p +%zu MB: %s\n", win, size / MB, ok ? "ready" : "NOT available, reservations cost real memory");
}

/* ---- modules -------------------------------------------------------------------------------- */
static int load_module(so_module *mod, const char *name) {
  char path[768];
  snprintf(path, sizeof path, "%s/" SDT_LIB_DIR "/%s", bp_game_root(), name);
  const int rc = so_load(mod, path, so_base, so_room);
  if (rc < 0) {
    debugPrintf("[boot] %s: %s (%u MB needed, %u MB left)\n", path,
                rc == -1 ? "cannot be opened" : rc == -2 ? "out of memory" : rc == -3 ? "does not fit" : "bad ELF",
                (unsigned)(mod->load_size / MB), (unsigned)(so_room / MB));
    return -1;
  }
  const size_t used = ALIGN_MEM(mod->load_size, 0x1000);
  so_base = (char *)so_base + used; so_room -= used;
  crx_resolve_imports(mod);                 /* relocates first; once only, packed relocations add to what is there */
  debugPrintf("[boot] %s at %p, %u MB\n", name, mod->load_virtbase, (unsigned)(mod->load_size / MB));
  return 0;
}

void patch_engine(void);                    /* engine_patch.c */

/* compiler-rt's CPU probe can read the CPU's id registers, which only Linux allows a program to do. The probe
 * is told not to, but an emulator already gives up on seeing the instructions: read them as 0. */
static void drop_id_register_reads(so_module *mod) {
  int n = 0;
  for (int i = 0; i < mod->phnum; i++) {
    if (mod->phdr[i].p_type != PT_LOAD || !(mod->phdr[i].p_flags & PF_X)) continue;
    uint32_t *p = (uint32_t *)((char *)mod->load_base + mod->phdr[i].p_vaddr), *end = p + mod->phdr[i].p_filesz / 4;
    for (; p < end; p++) if ((*p & 0xfffff000u) == 0xd5380000u) { *p = 0xd2800000u | (*p & 31); n++; }
  }
  if (n) debugPrintf("[boot] %s: %d id register reads removed\n", mod->name, n);
}

static void on_load(so_module *mod, const char *name, int required) {
  int (*fn)(void *, void *) = (int (*)(void *, void *))so_try_find_addr_rx(mod, "JNI_OnLoad");
  if (!fn) { if (required) fatal_error("%s has no JNI_OnLoad", name); return; }
  const int v = fn(fake_vm, NULL);
  bp_reassert_main_tls();
  debugPrintf("[boot] %s JNI_OnLoad: %#x\n", name, v);
}

/* ---- HOME menu and sleep -------------------------------------------------------------------- */
static AppletHookCookie g_applet_cookie;
static volatile int g_focused = 1;
int sdt_focused(void) { return g_focused; }

static void applet_hook(AppletHookType hook, void *param) {
  (void)param;
  if (hook == AppletHookType_OnExitRequest) jni_quit_requested = 1;
  if (hook == AppletHookType_OnOperationMode)
    debugPrintf("[applet] mode %d, fixed render target %ux%u\n", appletGetOperationMode(), android_native_width(), android_native_height());
  if (hook == AppletHookType_OnFocusState || hook == AppletHookType_OnResume) {
    g_focused = appletGetFocusState() == AppletFocusState_InFocus;
    debugPrintf("[applet] focus %d\n", g_focused);
    debug_log_flush();                   /* the process may be frozen or closed right after this */
  }
}

/* Unity's FileSystemAndroidAPK opens base.apk directly (bypassing asset_pack.c), so when lib/code.apk overrides
 * global-metadata.dat, Unity's unity.ver check still sees base.apk's unity_app_guid and leaves the old
 * files/il2cpp/Metadata/global-metadata.dat on disk. Sync global-metadata.dat from code.apk whenever code.apk's
 * unity_app_guid differs from files/il2cpp/code.ver or the extracted size does not match.
 * shortcut: ScriptingAssemblies.json and RuntimeInitializeOnLoads.json still come from base.apk via
 * FileSystemAndroidAPK; mount code.apk ahead of base.apk if those change without recopying base.apk. */
static void sync_code_metadata(void) {
  char ver[768], cver[768], dst[768], tmp[776];
  struct stat st;
  snprintf(ver, sizeof ver, "%s/" SDT_FILES_DIR "/il2cpp/unity.ver", bp_game_root());
  if (stat(ver, &st) != 0) return;   /* fresh install: Unity will extract from base.apk on first boot */
  void *guid = NULL; size_t gn = 0; uint64_t want = 0;
  if (!asset_pack_read_all_relative("bin/Data/unity_app_guid", &guid, &gn) || !gn || gn > 64 ||
      !asset_pack_stat_relative("bin/Data/Managed/Metadata/global-metadata.dat", &want, NULL)) {
    free(guid);
    return;
  }
  snprintf(cver, sizeof cver, "%s/" SDT_FILES_DIR "/il2cpp/code.ver", bp_game_root());
  snprintf(dst, sizeof dst, "%s/" SDT_FILES_DIR "/il2cpp/Metadata/global-metadata.dat", bp_game_root());
  char have[64];
  FILE *f = fopen(cver, "rb");
  const size_t hn = f ? fread(have, 1, sizeof have, f) : 0;
  if (f) fclose(f);
  if (hn == gn && !memcmp(have, guid, gn) && stat(dst, &st) == 0 && (uint64_t)st.st_size == want) {
    free(guid);
    return;
  }
  void *meta = NULL; size_t mn = 0;
  if (!asset_pack_read_all_relative("bin/Data/Managed/Metadata/global-metadata.dat", &meta, &mn) || !meta || mn != want) {
    debugPrintf("[pack] failed to read global-metadata.dat from code.apk (%zu / %llu)\n", mn, (unsigned long long)want);
    free(meta); free(guid);
    return;
  }
  snprintf(tmp, sizeof tmp, "%s.part", dst);
  int ok = 0;
  if ((f = fopen(tmp, "wb"))) {
    const int w = fwrite(meta, 1, mn, f) == mn;
    ok = fclose(f) == 0 && w;
  }
  if (ok) { remove(dst); ok = rename(tmp, dst) == 0; }
  else remove(tmp);
  if (ok) {
    ok = 0;
    if ((f = fopen(cver, "wb"))) {
      const int w = fwrite(guid, 1, gn, f) == gn;
      ok = fclose(f) == 0 && w;
    }
  }
  debugPrintf("[pack] synced global-metadata.dat (%zu bytes) from code.apk%s\n", mn, ok ? "" : " FAILED");
  free(meta); free(guid);
}

int main(int argc, char *argv[]) {
  bp_resolve_game_root(argc, argv);      /* first: debug.log lives there */
  bp_config_load();
  crash_log_init(); wd_log_init(); io_log_init();
  if (bp_no_saves) bench_guard_start();
  if (bp_no_saves && bp_clocks) clocks_start();
  { void stderr_to_log(void); stderr_to_log(); }
  debugPrintf("[boot] === PEAK for Switch, Unity 6000.3.15f1, PEAK " CS_VERSION_NAME " ===\n");
  bp_root_report(argc, argv);
  sdt_env_init();
  sdt_main_thread_is_this();

  char apk[768], idx[768];
  struct stat st;
  snprintf(apk, sizeof apk, "%s/" SDT_APK_NAME, bp_game_root());
  snprintf(idx, sizeof idx, "%s/apk.idx", bp_game_root());
  if (stat(apk, &st) != 0) fatal_error("%s is missing.\n\nCopy the whole peak-nx folder made by make_sd.py to the SD card.", apk);
  if (!asset_pack_open_apk(apk, idx)) fatal_error("Could not read %s:\n%s", apk, asset_pack_error());
  snprintf(idx, sizeof idx, "%s/" SDT_LIB_DIR "/code.apk", bp_game_root());
  const int ov = asset_pack_override(idx);
  debugPrintf("[pack] %u files in %s, %d replaced by code.apk\n", (unsigned)asset_pack_entry_count(), apk, ov);
  if (ov > 0) sync_code_metadata();
  /* Up to December 2026 the engine copied base.apk in here (see findLibrary in jni_fake.c): give the 1.9 GB back. */
  snprintf(idx, sizeof idx, "%s/files/il2cpp/il2cpp.usym/base.apk", bp_game_root());
  if (remove(idx) == 0) debugPrintf("[boot] removed a stray copy of base.apk\n");

  bp_net_init();
  if (chdir(bp_game_root()) != 0) debugPrintf("[boot] chdir failed\n");
  check_memory();
  perf_init();
  perf_loading(1);          /* until the title screen is up: bp_boot.c */
  if (nx_process_handle() == INVALID_HANDLE) fatal_error("No process handle for code mappings");
  open_reservation_window();
  SDL_SetMainReady();

  if (load_module(&main_mod, BP_LIB_MAIN) < 0 || load_module(&unity_mod, BP_LIB_UNITY) < 0 || load_module(&il2cpp_mod, BP_LIB_IL2CPP) < 0)
    fatal_error("The game's libraries could not be loaded from\n%s/" SDT_LIB_DIR ". See debug.log.", bp_game_root());
  patch_engine();
  const int burst = load_module(&burst_mod, "lib_burst_generated.so") == 0;   /* optional: jobs run as plain IL2CPP code without it */
  if (!burst) memset(&burst_mod, 0, sizeof burst_mod);

  so_module *const mods[] = { &main_mod, &unity_mod, &il2cpp_mod, burst ? &burst_mod : NULL };
  for (int i = 0; i < 4; i++) if (mods[i]) { drop_id_register_reads(mods[i]); so_finalize(mods[i]); so_flush_caches(mods[i]); }
  bp_reassert_main_tls();
  for (int i = 0; i < 4; i++) if (mods[i]) { so_execute_init_array(mods[i]); so_free_temp(mods[i]); }
  debugPrintf("[boot] libraries initialised\n");

  jni_init();
  unity_environment_init(bp_game_root());
  screen_width = bp_res_w; screen_height = bp_res_h;
  android_native_update_mode();
  peak_pad_init();
  appletHook(&g_applet_cookie, applet_hook, NULL);
  g_focused = appletGetFocusState() == AppletFocusState_InFocus;
  bp_reassert_main_tls();

  on_load(&unity_mod, BP_LIB_UNITY, 1);
  on_load(&il2cpp_mod, BP_LIB_IL2CPP, 0);

  diag_thread_register(NULL, 1);
  diag_set_name(NULL, "UnityMain");
  diag_watchdog_start();
  sdt_prof_start();

  const int rc = bp_boot_and_run();
  if (rc) fatal_error("The engine did not start (%d). See debug.log.", rc);

  nx_sd_flush();
  debugPrintf("[boot] exit\n");
  debug_log_flush();
  android_vsync_stop();
  opensles_shutdown();
  /* Engine workers still execute NRO code. Returning to the loader would
   * unload that code and reuse its heap while the workers are live. */
  nx_quit();
}
