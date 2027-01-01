/* peak_pad.c -- the controller, as the "peaknx" native library that PeakNx.ConsolePad (managed side,
 * tools/recomp/platform/ConsolePad.cs) reads once per input update. It appears to PEAK as an ordinary
 * gamepad, so the game's own bindings, menus and rumble apply. MIT. */
#include <math.h>
#include <string.h>
#include <switch.h>

#include "bp_config.h"
#include "sdt_port.h"
#include "util.h"

typedef struct { u32 buttons; float lx, ly, rx, ry, lt, rt; } PeakPad;   /* layout shared with ConsolePad.cs */
/* UnityEngine.InputSystem.LowLevel.GamepadButton */
enum { B_UP, B_DOWN, B_LEFT, B_RIGHT, B_NORTH, B_EAST, B_SOUTH, B_WEST, B_LSTICK, B_RSTICK, B_LB, B_RB, B_START, B_SELECT };

static PadState g_pad;
static Mutex    g_lock;
static HidVibrationDeviceHandle g_vib[3][2];   /* handheld, Joy-Con pair, Pro Controller */
static int      g_ready, g_vib_ok[3], g_was_connected;
static int      g_vib_active = -1;
static float    g_vib_low, g_vib_high;

void peak_pad_init(void) {
  padConfigureInput(1, HidNpadStyleSet_NpadFullCtrl);
  padInitializeDefault(&g_pad);
  g_vib_ok[0] = R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[0], 2, HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld));
  g_vib_ok[1] = R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[1], 2, HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual));
  g_vib_ok[2] = R_SUCCEEDED(hidInitializeVibrationDevices(g_vib[2], 2, HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey));
  g_ready = 1;
  debugPrintf("[pad] ready, buttons by %s\n", peak_buttons_by_position ? "position" : "label");
}

static float axis(s32 v) { const float f = (float)v / 32767.0f; return f < -1.0f ? -1.0f : f > 1.0f ? 1.0f : f; }

static void vib_send(int w, float low, float high) {
  if (w < 0 || w >= 3 || !g_vib_ok[w]) return;
  HidVibrationValue v[2];
  for (int i = 0; i < 2; i++)
    v[i] = (HidVibrationValue){ .amp_low = low, .freq_low = 160.0f, .amp_high = high, .freq_high = 320.0f };
  hidSendVibrationValues(g_vib[w], v, 2);
}

int peaknx_pad(PeakPad *out) {
  memset(out, 0, sizeof *out);
  if (!g_ready) return 0;
  mutexLock(&g_lock);
  padUpdate(&g_pad);
  const u64 k = padGetButtons(&g_pad);
  const HidAnalogStickState l = padGetStickPos(&g_pad, 0), r = padGetStickPos(&g_pad, 1);
  const int connected = padIsConnected(&g_pad);
  const int dropped = g_was_connected && !connected;
  g_was_connected = connected;
  if (dropped && g_vib_active >= 0) {
    vib_send(g_vib_active, 0.0f, 0.0f);
    g_vib_active = -1; g_vib_low = g_vib_high = 0.0f;
  }
  mutexUnlock(&g_lock);
#ifdef PEAK_PAD_TEST
  {
    /* Scripted pad test for the off-screen emulator: once Airport loads (~frame 950+), walk forward,
     * turn camera, jump (South/A), and press ZL/ZR to prove ConsolePad drives PEAK's Input System. */
    extern uint32_t port_frame_count(void);
    const uint32_t f = port_frame_count();
    if (f >= 920 && f < 1300) {
      out->ly = 1.0f; out->rx = 0.35f;
      if (f >= 1020 && f < 1050) out->buttons |= 1u << (peak_buttons_by_position ? B_EAST : B_SOUTH);
      if (f >= 1060 && f < 1090) { out->lt = 1.0f; out->rt = 1.0f; }
      static int logged;
      if (!logged) { logged = 1; debugPrintf("[pad] PEAK_PAD_TEST: injecting stick+jump+triggers from frame %u\n", f); }
      return 1;
    }
  }
#endif
  if (!connected) return dropped ? 1 : 0;   /* send one zeroed frame on disconnect so no button stays stuck */
  /* PEAK shows Xbox button names. By label the Switch's A is the one shown as A; by position it is B. */
  const struct { u64 key; int bit; } map[] = {
    { HidNpadButton_Up, B_UP }, { HidNpadButton_Down, B_DOWN }, { HidNpadButton_Left, B_LEFT }, { HidNpadButton_Right, B_RIGHT },
    { HidNpadButton_A, peak_buttons_by_position ? B_EAST : B_SOUTH }, { HidNpadButton_B, peak_buttons_by_position ? B_SOUTH : B_EAST },
    { HidNpadButton_X, peak_buttons_by_position ? B_NORTH : B_WEST }, { HidNpadButton_Y, peak_buttons_by_position ? B_WEST : B_NORTH },
    { HidNpadButton_StickL, B_LSTICK }, { HidNpadButton_StickR, B_RSTICK }, { HidNpadButton_L, B_LB }, { HidNpadButton_R, B_RB },
    { HidNpadButton_Plus, B_START }, { HidNpadButton_Minus, B_SELECT },
  };
  for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) if (k & map[i].key) out->buttons |= 1u << map[i].bit;
  out->lx = axis(l.x); out->ly = axis(l.y); out->rx = axis(r.x); out->ry = axis(r.y);
  out->lt = (k & HidNpadButton_ZL) ? 1.0f : 0.0f;
  out->rt = (k & HidNpadButton_ZR) ? 1.0f : 0.0f;
  return 1;
}

void peaknx_rumble(float low, float high) {
  if (!g_ready) return;
  low = fminf(fmaxf(low, 0.0f), 1.0f);
  high = fminf(fmaxf(high, 0.0f), 1.0f);
  mutexLock(&g_lock);
  const int w = padIsHandheld(&g_pad) ? 0 : (padGetStyleSet(&g_pad) & HidNpadStyleTag_NpadJoyDual) ? 1 : 2;
  if (g_vib_active >= 0 && g_vib_active != w) vib_send(g_vib_active, 0.0f, 0.0f);
  if (low == 0.0f && high == 0.0f) {
    if (g_vib_active >= 0) { vib_send(w, 0.0f, 0.0f); g_vib_active = -1; g_vib_low = g_vib_high = 0.0f; }
  } else if (w != g_vib_active || fabsf(low - g_vib_low) > 0.005f || fabsf(high - g_vib_high) > 0.005f) {
    vib_send(w, low, high);
    g_vib_active = w; g_vib_low = low; g_vib_high = high;
  }
  mutexUnlock(&g_lock);
}

void peaknx_loading(int on) { perf_loading(on); }
/* benchmark (PlayTest.cs): report what was drawn since the last mark */
void peaknx_mark(const char *what) { void gpu_mark(const char *); gpu_mark(what); appletSetAutoSleepDisabled(true); }

int peaknx_clock(int which, int mhz); int peaknx_clocks_ready(void); void peaknx_clocks_off(void);
int peaknx_mesh_kept(int id);                                        /* engine_patch.c */
int peaknx_simplify(const float *, const float *, int, const uint32_t *, int, float, float, uint32_t *);      /* far_mesh.cpp */

/* dlsym for DllImport("peaknx") */
void *peak_native_dlsym(const char *name) {
  if (!strcmp(name, "peaknx_pad")) return (void *)peaknx_pad;
  if (!strcmp(name, "peaknx_rumble")) return (void *)peaknx_rumble;
  if (!strcmp(name, "peaknx_mark")) return (void *)peaknx_mark;
  if (!strcmp(name, "peaknx_loading")) return (void *)peaknx_loading;
  if (!strcmp(name, "peaknx_mesh_kept")) return (void *)peaknx_mesh_kept;
  if (!strcmp(name, "peaknx_clock")) return (void *)peaknx_clock;              /* clocks.c */
  if (!strcmp(name, "peaknx_clocks_ready")) return (void *)peaknx_clocks_ready;
  if (!strcmp(name, "peaknx_clocks_off")) return (void *)peaknx_clocks_off;
  if (!strcmp(name, "peaknx_simplify")) return (void *)peaknx_simplify;
  return NULL;
}
