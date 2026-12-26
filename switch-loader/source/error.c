/* error.c -- error handler
 *
 * Copyright (C) 2021 fgsfds, Andy Nguyen
 *
 * This software may be modified and distributed under the terms
 * of the MIT license.  See the LICENSE file for details.
 */

#include <switch.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>

#include "util.h"
#include "error.h"
#include "sdt_port.h"

static int status_active;

void startup_status_update(const char *message) {
  if (!status_active) return;
  consoleClear();
  printf("\n  PEAK\n\n  %s ...\n", message ? message : "Working");
  consoleUpdate(NULL);
  debugPrintf("[boot] %s\n", message ? message : "(status)");
}

void startup_status_begin(const char *message) {
  if (!status_active) {
    consoleInit(NULL);
    status_active = 1;
  }
  startup_status_update(message);
}

void startup_status_end(void) {
  if (!status_active) return;
  consoleExit(NULL);
  status_active = 0;
}

int g_window_in_use;          /* set once the engine draws: libnx's console would then have no framebuffer */

void fatal_error(const char *fmt, ...) {
  va_list list;
  va_start(list, fmt);
  char text[1024];
  vsnprintf(text, sizeof text, fmt, list);
  va_end(list);
  debugPrintf("[fatal] %s\n", text);
  debug_log_flush();

  if (g_window_in_use) {
    ErrorApplicationConfig c;
    if (R_SUCCEEDED(errorApplicationCreate(&c, "PEAK has stopped.", text))) errorApplicationShow(&c);
    nx_quit();
  }

  PadState pad;
  padConfigureInput(1, HidNpadStyleSet_NpadStandard);
  padInitializeDefault(&pad);
  consoleInit(NULL);
  printf("%s\n\nPress A to exit.", text);
  consoleUpdate(NULL);
  while (appletMainLoop()) {
    padUpdate(&pad);
    const u64 keys = padGetButtonsDown(&pad);
    if (keys & HidNpadButton_A) break;
  }
  consoleExit(NULL);
  nx_quit();
}
