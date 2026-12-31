/* gcc -std=gnu11 -Wall -Istub -fsanitize=undefined,address test_nx_quit.c -o t && for i in 0 1 2 3 4; do ./t $i || break; done
 * That nx_quit asks the system before the process ends. libnx is played by a few functions that do what its 4.12 code does
 * (read from the disassembly of applet.o): the last appletExit only stores the function that asks. */
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <switch.h>
typedef uint32_t u32; typedef uint32_t Handle;
typedef void (*LoaderReturnFn)(int);
#define INVALID_HANDLE 0u
#define __UTIL_H__
void nx_quit(void);
u32 __nx_applet_exit_mode;
static int refs, asked_system, slept, closed, refuse; static Handle own; static jmp_buf out;
static LoaderReturnFn way_back;
static void hbloader(int r) { (void)r; assert(!"went back to hbloader while threads run"); }
static void svcExitProcess(void) { longjmp(out, 1); }                      /* 1: ended itself */
static void ask(int r) { (void)r; asked_system++; if (!refuse) longjmp(out, 2); svcExitProcess(); }     /* 2: the system closes it */
static Handle envGetOwnProcessHandle(void) { return own; }
static LoaderReturnFn envGetExitFuncPtr(void) { return way_back; }
static void appletExit(void) { if (refs && !--refs) { closed++; if (__nx_applet_exit_mode == 1) way_back = ask; } }
static void svcSleepThread(long long ns) { assert(ns >= 10000000000ll); slept++; }
#ifndef SOURCE
#define SOURCE "../source/nx_quit.c"
#endif
#include SOURCE
static int quit(int r, Handle h, int no) {
  refs = r; own = h; refuse = no; way_back = hbloader; asked_system = slept = closed = __nx_applet_exit_mode = 0;
  const int how = setjmp(out); if (!how) nx_quit(); return how;
}
int main(int argc, char **argv) {
  (void)argv;
  const int c = argc > 1 ? argv[1][0] - '0' : 0;         /* nx_quit runs once in a process, so each case is a start of its own */
  switch (c) {
    case 0: assert(quit(1, 5, 0) == 2 && asked_system == 1 && closed == 1 && !slept); assert(quit(1, 5, 0) == 1 && slept == 1 && !asked_system); break;
    case 1: assert(quit(9, 5, 0) == 2 && asked_system == 1); break;         /* SDL and others hold it as well */
    case 2: assert(quit(1, 0, 0) == 1 && !asked_system); break;             /* Ryujinx */
    case 3: assert(quit(0, 5, 0) == 1 && !asked_system); break;             /* never opened: end, and not back into hbloader */
    case 4: assert(quit(1, 5, 1) == 1 && asked_system == 1); break;         /* the system refuses */
  }
  puts("ok"); return 0;
}
