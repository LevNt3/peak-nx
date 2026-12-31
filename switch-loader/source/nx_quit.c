/* nx_quit.c -- ends PEAK the way a game does: the system is asked to close it. MIT. */
#include <switch.h>

#include "util.h"

extern u32 __nx_applet_exit_mode;

/* The engine leaves threads running, so nothing may be torn down under them, and returning to hbloader would unload code they
 * still run. appletExit() does not ask by itself: its last call (it is counted) only leaves a function that asks in the place of the
 * way back to hbloader, for libnx's own exit. We never get there, so we call it. A process that just ends itself instead makes the
 * system say "The software was closed because an error occurred".
 * Ryujinx answers the request and does nothing, so there (no process handle) the process does end itself. */
void nx_quit(void) {
  static int asked;
  if (__atomic_exchange_n(&asked, 1, __ATOMIC_ACQ_REL)) svcSleepThread(10000000000ll);   /* another thread is asking: let it */
  else if (envGetOwnProcessHandle() != INVALID_HANDLE) {
    const LoaderReturnFn back = envGetExitFuncPtr();
    __nx_applet_exit_mode = 1;
    for (int i = 0; i < 64 && envGetExitFuncPtr() == back; i++) appletExit();
    if (envGetExitFuncPtr() != back) envGetExitFuncPtr()(0);      /* does not come back */
  }
  svcExitProcess();
}
