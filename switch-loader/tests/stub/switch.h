/* the few things of libnx that gpu_prof.c needs, for the tests on a PC */
#pragma once
#include <stdint.h>
typedef uint64_t u64;
static inline u64 armGetSystemTick(void) { return 0; }
static inline u64 armTicksToNs(u64 t) { return t; }
static inline void *threadGetSelf(void) { return 0; }
typedef int Mutex;
static inline void mutexLock(Mutex *m) { (void)m; }
static inline void mutexUnlock(Mutex *m) { (void)m; }
