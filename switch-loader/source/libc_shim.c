/* libc_shim.c -- bionic-compatible libc wrappers for libcrx.so + libc++_shared
 *
 * The Android engine and its C++ runtime are linked against bionic. Where the
 * bionic and newlib ABIs differ (struct layouts, flag values, missing
 * functions) we provide converting wrappers here; everything that matches is
 * passed straight through from imports.c. Online/IPC functionality (sockets,
 * fork/exec, dlopen of system libs) is dead on Switch and stubbed to fail
 * cleanly so the engine falls back to offline behaviour.
 *
 * This software may be modified and distributed under the terms
 * of the MIT license. See the LICENSE file for details.
 */

#define _GNU_SOURCE

#include <stdlib.h>
#include <stdio.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <math.h>
#include <errno.h>
#include <limits.h>
#include <ctype.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <malloc.h>
#include <wchar.h>
#include <wctype.h>
#include <time.h>
#include <sys/stat.h>
#include <switch.h>

#include "config.h"
#include "bp_root.h"
#include "bp_assets.h"
#include "util.h"
#include "error.h"
#include "imports.h"   /* dynlib_find_export (dlsym shim lookup) */
#include "sdt_port.h"
#include "so_util.h"
#include "libc_shim.h"
#include "no_saves.h"
#include "asset_pack.h"
#include "android_native_unity.h"
#include "diag.h"

// ---------------------------------------------------------------------------
// fortify (_chk) wrappers: ignore the object-size argument
// ---------------------------------------------------------------------------

void *__memcpy_chk_fake(void *dst, const void *src, size_t n, size_t dstlen) { (void)dstlen; return memcpy(dst, src, n); }
void *__memmove_chk_fake(void *dst, const void *src, size_t n, size_t dstlen) { (void)dstlen; return memmove(dst, src, n); }
void *__memset_chk_fake(void *dst, int c, size_t n, size_t dstlen) { (void)dstlen; return memset(dst, c, n); }
char *__strcat_chk_fake(char *dst, const char *src, size_t dstlen) { (void)dstlen; return strcat(dst, src); }
char *__strchr_chk_fake(const char *s, int c, size_t slen) { (void)slen; return strchr(s, c); }
char *__strcpy_chk_fake(char *dst, const char *src, size_t dstlen) { (void)dstlen; return strcpy(dst, src); }
size_t __strlen_chk_fake(const char *s, size_t slen) { (void)slen; return strlen(s); }
char *__strncat_chk_fake(char *dst, const char *src, size_t n, size_t dstlen) { (void)dstlen; return strncat(dst, src, n); }
char *__strncpy_chk_fake(char *dst, const char *src, size_t n, size_t dstlen) { (void)dstlen; return strncpy(dst, src, n); }
char *__strncpy_chk2_fake(char *dst, const char *src, size_t n, size_t dstlen, size_t srclen) { (void)dstlen; (void)srclen; return strncpy(dst, src, n); }
char *__strrchr_chk_fake(const char *s, int c, size_t slen) { (void)slen; return strrchr(s, c); }
int __vsnprintf_chk_fake(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, va_list va) { (void)flag; (void)slen; return vsnprintf(s, maxlen, fmt, va); }
int __vsprintf_chk_fake(char *s, int flag, size_t slen, const char *fmt, va_list va) { (void)flag; (void)slen; return vsprintf(s, fmt, va); }

int __snprintf_chk_fake(char *s, size_t maxlen, int flag, size_t slen, const char *fmt, ...) {
  (void)flag; (void)slen;
  va_list va; va_start(va, fmt);
  int r = vsnprintf(s, maxlen, fmt, va);
  va_end(va);
  return r;
}
int __sprintf_chk_fake(char *s, int flag, size_t slen, const char *fmt, ...) {
  (void)flag; (void)slen;
  va_list va; va_start(va, fmt);
  int r = vsprintf(s, fmt, va);
  va_end(va);
  return r;
}

// fortified read helpers ignore the buffer-size guard
int   __open_2_fake(const char *path, int flags) { return open_fake(path, flags); }
/* MUST go through read_fake, not read().
 *
 * __read_chk is the _FORTIFY_SOURCE form of read(), and bionic-built libraries
 * use it pervasively -- libunity included. Calling the real read() here bypasses
 * the read-ahead layer, and that layer keeps a VIRTUAL file position: it answers
 * lseek from its own bookkeeping and never moves the real descriptor. So a
 * fortified read returned bytes from wherever the real fd happened to be left,
 * which is usually offset 0.
 *
 * This was harmless for as long as the read-ahead cache never attached to
 * anything -- which, because of the `used` flag bug, was its entire history. The
 * moment that was fixed, every fortified read on a cached file started returning
 * the wrong bytes: AssetBundles read as corrupt, Unity re-fetched them and
 * evicted the cached copies, and offline mode looked like it was at fault. It
 * was not. This line was. */
long  __read_chk_fake(int fd, void *buf, size_t count, size_t buflen) {
  (void)buflen;
  return read_fake(fd, buf, count);
}
/* ======================================================= descriptor guard ===
 * A file must not be closed while another thread is still inside a call on it.
 *
 * newlib cannot survive that. Confirmed in the 1.1.8 binary: __get_handle()
 * takes __hndl_lock, loads handles[fd], RELEASES the lock and returns the raw
 * pointer -- no reference taken -- and close() -> __release_handle() takes the
 * same lock and frees the struct. A thread between those two points reads a
 * freed handle. On Android the same race is a harmless EBADF; here it is the
 * 1.1.8 crash: _lseek_r loaded devoptab_list[handle->device] from a freed
 * handle, got NULL, and faulted reading ->seek_r at +0x30.
 *
 * One atomic word per descriptor: the number of calls in flight, plus a CLOSING
 * bit. A call adds itself and tests the bit in ONE atomic step, so there is no
 * gap between "is it closing?" and "I am using it". close_fake() sets CLOSING,
 * waits for the count to drain, closes, clears CLOSING.
 *
 *  - close waits FIRST, holding no lock: close_fake() goes on to take the RAM
 *    cache's locks (ra_detach), and a read in flight needs those to finish.
 *  - A call that finds CLOSING set backs off and RETRIES rather than failing:
 *    once newlib has freed descriptor N another thread may reopen N before the
 *    bit is cleared, and failing that new file's first read would be a false
 *    error. If the bit stays set it gives up with EBADF -- the file is going.
 *  - Every wait is bounded. A call that never returns (a blocking socket read)
 *    cannot hang close forever. Keep a busy descriptor alive on timeout.
 *
 * FDG_MAX is newlib's own limit: __get_handle rejects fd > 0x3ff. The network
 * shim's socket pairs live at 0x40000000+ under their own lock, so a number
 * outside the table is simply not guarded. Guarded: read, write, lseek, fstat,
 * mmap, pread, pwrite, writev and __pread_chk (__read_chk goes through read). */
#define FDG_MAX            1024u
#define FDG_CLOSING        0x80000000u
#define FDG_ENTER_TRIES    500          /* x 100 us = 50 ms waiting for a close to finish */
#define FDG_CLOSE_TRIES    30000        /* x 100 us = 3 s waiting for calls to drain      */
#define FD_INO_MAX 4096
static _Atomic uint64_t g_fd_ino[FD_INO_MAX];
static volatile uint32_t g_fdg[FDG_MAX];
/* pread/pwrite save, seek and restore the cursor. Serialize that sequence
 * with reads and seeks on the same regular file, never a socket pair. */
static RMutex g_cursor[FDG_MAX];
static volatile uint32_t g_fdg_close_timeouts, g_fdg_enter_refused;

int fdg_enter(int fd) {
  if ((unsigned)fd >= FDG_MAX) return 1;
  for (int t = 0; ; t++) {
    const uint32_t s = __atomic_add_fetch(&g_fdg[fd], 1, __ATOMIC_SEQ_CST);
    if (!(s & FDG_CLOSING)) {
      if (g_fd_ino[fd]) rmutexLock(&g_cursor[fd]);
      return 1;
    }
    __atomic_sub_fetch(&g_fdg[fd], 1, __ATOMIC_SEQ_CST);
    if (t >= FDG_ENTER_TRIES) {
      __atomic_add_fetch(&g_fdg_enter_refused, 1, __ATOMIC_RELAXED);
      errno = EBADF;
      return 0;
    }
    svcSleepThread(100000ull);
  }
}
void fdg_leave(int fd) {
  if ((unsigned)fd >= FDG_MAX) return;
  if (mutexIsLockedByCurrentThread(&g_cursor[fd].lock)) rmutexUnlock(&g_cursor[fd]);
  __atomic_sub_fetch(&g_fdg[fd], 1, __ATOMIC_SEQ_CST);
}
static int fdg_close_begin(int fd) {
  if ((unsigned)fd >= FDG_MAX) return 1;
  if (__atomic_fetch_or(&g_fdg[fd], FDG_CLOSING, __ATOMIC_SEQ_CST) & FDG_CLOSING) {
    errno = EBADF; return 0;
  }
  for (int t = 0; (__atomic_load_n(&g_fdg[fd], __ATOMIC_SEQ_CST) & ~FDG_CLOSING) != 0; t++) {
    if (t >= FDG_CLOSE_TRIES) {
      if (__atomic_add_fetch(&g_fdg_close_timeouts, 1, __ATOMIC_RELAXED) == 1)
        debugPrintf("[io] close(fd=%d) waited 3 s for %u call(s) still inside it and "
                    "kept descriptor open\n",
                    fd, __atomic_load_n(&g_fdg[fd], __ATOMIC_SEQ_CST) & ~FDG_CLOSING);
      __atomic_and_fetch(&g_fdg[fd], ~FDG_CLOSING, __ATOMIC_SEQ_CST);
      errno = EBUSY; return 0;
    }
    svcSleepThread(100000ull);
  }
  return 1;
}
static void fdg_close_end(int fd) {
  if ((unsigned)fd < FDG_MAX) __atomic_and_fetch(&g_fdg[fd], ~FDG_CLOSING, __ATOMIC_SEQ_CST);
}

long  __pread_chk_fake_unguarded(int fd, void *buf, size_t count, long off, size_t buflen) {
  (void)buflen;
  long cur = lseek(fd, 0, SEEK_CUR);
  if (cur < 0 || lseek(fd, off, SEEK_SET) < 0) return -1;
  long r = read(fd, buf, count);
  lseek(fd, cur, SEEK_SET);
  return r;
}
long  __pread_chk_fake(int fd, void *buf, size_t count, long off, size_t buflen) {
  if (!fdg_enter(fd)) return -1;
  long r = __pread_chk_fake_unguarded(fd, buf, count, off, buflen);
  fdg_leave(fd);
  return r;
}
void  __FD_SET_chk_fake(int fd, void *set, size_t setlen) { (void)setlen; if (set && fd >= 0 && fd < 1024) ((unsigned long *)set)[fd / (8 * sizeof(long))] |= (1ul << (fd % (8 * sizeof(long)))); }
int   __FD_ISSET_chk_fake(int fd, const void *set, size_t setlen) { (void)setlen; if (set && fd >= 0 && fd < 1024) return (((const unsigned long *)set)[fd / (8 * sizeof(long))] >> (fd % (8 * sizeof(long)))) & 1; return 0; }

// ---------------------------------------------------------------------------
// misc bionic functions
// ---------------------------------------------------------------------------

// Native twin of the android.os.Build.* JNI fields. libunity calls this to
// detect API level / ABI / device; returning "" (the old stub) made it
// mis-detect the platform. Hand back Switch-sane values for the keys engines
// actually query; everything else stays empty (= property unset, the normal
// Android case). Return value is the value length, per bionic contract.
int __system_property_get_fake(const char *name, char *value) {
  if (!value) return 0;
  const char *v = "";
  if (name) {
    if      (!strcmp(name, "ro.build.version.sdk"))        v = "33";
    else if (!strcmp(name, "ro.build.version.release"))    v = "13";
    else if (!strcmp(name, "ro.build.version.codename"))   v = "REL";
    else if (!strcmp(name, "ro.product.cpu.abi"))          v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.cpu.abilist"))      v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.cpu.abilist64"))    v = "arm64-v8a";
    else if (!strcmp(name, "ro.product.cpu.abi2"))         v = "";
    else if (!strcmp(name, "ro.product.model"))            v = "Switch";
    else if (!strcmp(name, "ro.product.manufacturer"))     v = "Nintendo";
    else if (!strcmp(name, "ro.product.brand"))            v = "Nintendo";
    else if (!strcmp(name, "ro.product.name"))             v = "Switch";
    else if (!strcmp(name, "ro.product.device"))           v = "Switch";
    else if (!strcmp(name, "ro.product.board"))            v = "nx";
    else if (!strcmp(name, "ro.hardware"))                 v = "nx";
    else if (!strcmp(name, "ro.board.platform"))           v = "nx";
    else if (!strcmp(name, "ro.build.fingerprint"))        v = "Nintendo/Switch/Switch:13/REL/10007:user/release-keys";
    else if (!strcmp(name, "ro.build.characteristics"))    v = "default";
    else if (!strcmp(name, "ro.build.type"))               v = "user";
    else if (!strcmp(name, "ro.build.tags"))               v = "release-keys";
    else if (!strcmp(name, "ro.debuggable"))               v = "0";
    else if (!strcmp(name, "ro.secure"))                   v = "1";
    else if (!strcmp(name, "ro.kernel.qemu"))              v = "0";
    else if (!strcmp(name, "ro.opengles.version"))         v = "196610"; /* GLES 3.2 */
    else if (!strcmp(name, "dalvik.vm.heapsize"))          v = "512m";
    else if (!strcmp(name, "persist.sys.timezone"))        v = "UTC";
  }
  size_t n = strlen(v);
  if (n > 91) n = 91;            /* PROP_VALUE_MAX-1 */
  memcpy(value, v, n); value[n] = '\0';
  return (int)n;
}
unsigned long getauxval_fake(unsigned long type) { (void)type; return 0; }

int gettid_fake(void) {
  u64 tid = 1;
  if (R_SUCCEEDED(svcGetThreadId(&tid, CUR_THREAD_HANDLE)) && tid)
    return (int)(tid & 0x7fffffff);
  return 1;
}

#define ARM64_SYS_GETTID            178
#define ARM64_SYS_FUTEX             98
#define ARM64_SYS_SCHED_SETAFFINITY 122
#define ARM64_SYS_PROCESS_VM_READV  270
#define ARM64_SYS_PROCESS_VM_WRITEV 271

// futex(2) emulation over libnx mutex+condvar. The il2cpp runtime synchronizes
// its GC, thread pool and locks with raw futex; returning ENOSYS made every
// waiter spin forever (the syscall(98) -> ENOSYS flood) and threading never made
// progress. Wait queues are hashed by uaddr into a bucket array; FUTEX_WAKE wakes
// the whole bucket (waiters re-check *uaddr, so over-broad wakes are harmless).
// The bucket mutex serializes compare-and-sleep against wakers so no wake is lost.
// Infinite waits are capped at 16ms and return as if woken: under load a wake can
// be missed (the Unity Job System / GC otherwise deadlock), and a bounded re-poll
// recovers it safely since the waiter re-checks *uaddr before proceeding.
#define FUTEX_WAIT        0
#define FUTEX_WAKE        1
#define FUTEX_WAIT_BITSET 9
#define FUTEX_WAKE_BITSET 10
#define FUTEX_CMD_MASK    0x7f  // strip FUTEX_PRIVATE_FLAG(128)/CLOCK_REALTIME(256)
#define FUTEX_BUCKETS     256

/* Longest single condvarWaitTimeout inside a timed futex wait. A libnx condvar
 * wait cannot be interrupted, so one bad deadline would otherwise park a thread
 * indefinitely; slicing caps that exposure while still honouring the caller's
 * real deadline across iterations. */
#define FUTEX_SLICE_NS    50000000ULL   /* 50 ms */

static Mutex   futex_lock[FUTEX_BUCKETS];   // libnx Mutex/CondVar are u32; 0 == ready
static CondVar futex_cond[FUTEX_BUCKETS];

/* The default: the kernel's own wait-on-address (svcWaitForAddress /
 * svcSignalToAddress), which is futex(2) under another name: one kernel call a
 * wait and a wake, no bucket lock, and a wake releases exactly as many waiters
 * as asked. The bucket version above wakes every waiter of the bucket for each
 * wake, so each job handed to an idle worker wakes all of them. */
static struct { volatile u64 sleeps, ticks, longest, timeouts; } g_fx[3];   /* [1] the frame loop, [2] the job workers (summed, unlocked) */
/* since the last call: sleeps, time asleep (us), longest (us), sleeps that ran to the timeout */
void sdt_futex_stats(int cls, unsigned long long out[4]) {
  out[0] = g_fx[cls].sleeps; out[1] = armTicksToNs(g_fx[cls].ticks) / 1000; out[2] = armTicksToNs(g_fx[cls].longest) / 1000;
  out[3] = g_fx[cls].timeouts;
  g_fx[cls].sleeps = g_fx[cls].ticks = g_fx[cls].longest = g_fx[cls].timeouts = 0;
}
int diag_self_class(void);
static long futex_kernel(volatile int32_t *uaddr, int cmd, int op, int val, const struct timespec *to) {
  if (cmd == FUTEX_WAIT || cmd == FUTEX_WAIT_BITSET) {
    s64 rel = 16000000;                      /* no deadline: re-poll, as the bucket version does */
    if (to) {
      if (cmd == FUTEX_WAIT_BITSET) {        /* absolute; see the long note below */
        struct timespec now;
        clock_gettime((op & 256) ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now);
        rel = ((s64)to->tv_sec - (s64)now.tv_sec) * 1000000000LL + ((s64)to->tv_nsec - (s64)now.tv_nsec);
      } else rel = (s64)to->tv_sec * 1000000000LL + (s64)to->tv_nsec;
      if (rel < 0) rel = 0;
    }
    const int cls = diag_self_class();
    const u64 w0 = cls ? armGetSystemTick() : 0;
    const Result rc = svcWaitForAddress((void *)(uintptr_t)uaddr, ArbitrationType_WaitIfEqual, val, rel);
    if (cls) {                               /* the [fps] line reports these */
      const u64 d = armGetSystemTick() - w0;
      g_fx[cls].sleeps++; g_fx[cls].ticks += d;
      if (d > g_fx[cls].longest) g_fx[cls].longest = d;
      if (R_FAILED(rc) && R_DESCRIPTION(rc) == KernelError_TimedOut) g_fx[cls].timeouts++;
    }
    if (R_SUCCEEDED(rc)) return 0;
    if (R_DESCRIPTION(rc) == KernelError_TimedOut) {
      if (!to) return 0;                     /* the re-poll: the caller checks its word again */
      errno = ETIMEDOUT; return -1;
    }
    errno = EAGAIN; return -1;               /* the word was not `val` */
  }
  if (cmd == FUTEX_WAKE || cmd == FUTEX_WAKE_BITSET) {
    svcSignalToAddress((void *)(uintptr_t)uaddr, SignalType_Signal, 0, val > 0 ? val : 1);
    return val > 0 ? val : 0;
  }
  errno = ENOSYS;
  return -1;
}

static long futex_impl(volatile int32_t *uaddr, int op, int val, const struct timespec *to) {
  const int cmd = op & FUTEX_CMD_MASK;
  static int kernel = -1;
  if (kernel < 0) {
    const char *e = getenv("SDT_FUTEX");
    int k = !(e && !strcmp(e, "bucket"));    /* SDT_FUTEX=bucket: the mutex + condvar version below */
    if (k) {                                 /* is the call allowed for this process? */
      static int32_t probe;
      const Result rc = svcSignalToAddress(&probe, SignalType_Signal, 0, 1);
      debugPrintf("[futex] kernel wait-on-address: probe rc %x\n", rc);
      if (R_FAILED(rc)) k = 0;
    }
    kernel = k;
  }
  if (kernel) return futex_kernel(uaddr, cmd, op, val, to);
  const unsigned h = (unsigned)(((uintptr_t)uaddr >> 4) & (FUTEX_BUCKETS - 1));
  if (cmd == FUTEX_WAIT || cmd == FUTEX_WAIT_BITSET) {
    long ret = 0;
    mutexLock(&futex_lock[h]);
    if (*uaddr != val) {
      errno = EAGAIN; ret = -1;
    } else if (to) {
      /* RELATIVE vs ABSOLUTE. This is the whole bug.
       *
       * Linux futex timeouts are not uniform:
       *   FUTEX_WAIT        -> `to` is a RELATIVE duration
       *   FUTEX_WAIT_BITSET -> `to` is an ABSOLUTE deadline, against
       *                        CLOCK_MONOTONIC, or CLOCK_REALTIME when
       *                        FUTEX_CLOCK_REALTIME (256) is set in `op`
       *
       * This code used to compute tv_sec*1e9 + tv_nsec and pass that straight
       * to condvarWaitTimeout, which takes a RELATIVE nanosecond count. For a
       * BITSET wait with a CLOCK_REALTIME deadline that turns ~1.5e9 seconds of
       * absolute time into a 1.5e18 ns relative wait -- about 48 years.
       *
       * It was doing exactly that: Loading.PreloadManager sat in
       * svcWaitProcessWideKeyAtomic <- condvarWaitTimeout across all three
       * heartbeat dumps, 33 seconds apart, with zero wait/wake deltas, and the
       * watchdog reported its wait as 1537228672.7 seconds. That number IS the
       * absolute deadline being used as a duration. No preload work was ever
       * serviced, so SceneManager.LoadSceneAsync never completed and the
       * bootstrap never fired ApplicationLoadedSignal.
       *
       * The FUTEX_CMD_MASK comment above already noted that bit 256 is the
       * CLOCK_REALTIME flag -- it was stripped from the command but never used
       * to interpret the timeout.
       *
       * Waiting is also sliced. A single long condvarWaitTimeout cannot be
       * interrupted, so one mis-derived deadline parks a thread past any hope
       * of recovery. Slicing bounds the damage to FUTEX_SLICE_NS and lets each
       * iteration re-check *uaddr -- which a correct futex waiter has to
       * tolerate anyway, since spurious wakeups are part of the contract. */
      s64 rel;
      if (cmd == FUTEX_WAIT_BITSET) {
        struct timespec now;
        clock_gettime((op & 256) ? CLOCK_REALTIME : CLOCK_MONOTONIC, &now);
        rel = ((s64)to->tv_sec - (s64)now.tv_sec) * 1000000000LL
            + ((s64)to->tv_nsec - (s64)now.tv_nsec);
      } else {
        rel = (s64)to->tv_sec * 1000000000LL + (s64)to->tv_nsec;
      }
      if (rel < 0) rel = 0;

      u64 remaining = (u64)rel;
      int timed_out = 1;
      while (remaining > 0) {
        u64 slice = remaining > FUTEX_SLICE_NS ? FUTEX_SLICE_NS : remaining;
        if (R_SUCCEEDED(condvarWaitTimeout(&futex_cond[h], &futex_lock[h], slice))) {
          timed_out = 0; break;              /* genuinely woken */
        }
        if (*uaddr != val) { timed_out = 0; break; }  /* value moved under us */
        remaining -= slice;
      }
      if (timed_out) { errno = ETIMEDOUT; ret = -1; }
    } else {
      /* Cast away volatile deliberately: diag_futex_spin only uses the address
       * as an identity for the log, and never dereferences it. */
      diag_futex_spin((const void *)(uintptr_t)uaddr); // beacon: alive-but-spinning
      condvarWaitTimeout(&futex_cond[h], &futex_lock[h], 16000000ULL); // capped infinite wait
    }
    mutexUnlock(&futex_lock[h]);
    return ret;
  }
  if (cmd == FUTEX_WAKE || cmd == FUTEX_WAKE_BITSET) {
    mutexLock(&futex_lock[h]);
    condvarWakeAll(&futex_cond[h]);
    mutexUnlock(&futex_lock[h]);
    return val > 0 ? val : 0; // approximate count woken
  }
  errno = ENOSYS;
  return -1;
}

/* struct nx_iovec lives in libc_shim.h -- see the note there on why newlib
 * forces us to declare the layout ourselves. */

/* Validate that [addr, addr+len) is mapped and readable via svcQueryMemory, so a
 * self process_vm_readv can copy safely instead of risking a fault. */
static int nx_addr_readable(uintptr_t addr, size_t len) {
  uintptr_t a = addr, end = addr + len;
  while (a < end) {
    MemoryInfo mi; u32 pi;
    if (R_FAILED(svcQueryMemory(&mi, &pi, a))) return 0;
    if (mi.type == 0) return 0;                 /* MemType_Unmapped */
    if ((mi.perm & Perm_R) == 0) return 0;      /* not readable */
    uintptr_t be = (uintptr_t)mi.addr + mi.size;
    if (be <= a) return 0;
    a = be;
  }
  return 1;
}

long syscall_fake(long number, ...) {
  switch (number) {
    case ARM64_SYS_GETTID: return gettid_fake();
    case ARM64_SYS_FUTEX: {
      va_list va; va_start(va, number);
      volatile int32_t *uaddr = va_arg(va, volatile int32_t *);
      const int op  = va_arg(va, int);
      const int val = va_arg(va, int);
      const struct timespec *to = va_arg(va, const struct timespec *);
      va_end(va);
      return futex_impl(uaddr, op, val, to);
    }
    case ARM64_SYS_SCHED_SETAFFINITY:
      return 0; // affinity hints are advisory; pretend success
    case ARM64_SYS_PROCESS_VM_READV:
    case ARM64_SYS_PROCESS_VM_WRITEV: {
      /* Self memory copy used as a fault-safe read/write probe. Stubbing it to
       * ENOSYS made the caller spin once per frame (a process_vm_readv flood),
       * wedging the boot path. Implement it for the own-process case: validate
       * each remote range with svcQueryMemory, then copy the readable parts. */
      va_list va; va_start(va, number);
      long pid                   = va_arg(va, long); (void)pid;
      const struct nx_iovec *liov   = va_arg(va, const struct nx_iovec *);
      unsigned long lcnt         = va_arg(va, unsigned long);
      const struct nx_iovec *riov   = va_arg(va, const struct nx_iovec *);
      unsigned long rcnt         = va_arg(va, unsigned long);
      va_end(va);
      int writing = (number == ARM64_SYS_PROCESS_VM_WRITEV);
      static int dbg = 0;
      if (dbg < 5) {
        dbg++;
        debugPrintf("[sys%ld] %s lcnt=%lu rcnt=%lu remote0=%p rlen0=%zu caller=%p\n",
                    number, writing ? "vm_writev" : "vm_readv", lcnt, rcnt,
                    rcnt ? riov[0].iov_base : NULL, rcnt ? riov[0].iov_len : 0,
                    __builtin_return_address(0));
      }
      ssize_t total = 0;
      unsigned long li = 0, ri = 0; size_t lo = 0, ro = 0;
      while (li < lcnt && ri < rcnt) {
        char *lp = (char *)liov[li].iov_base + lo;
        char *rp = (char *)riov[ri].iov_base + ro;
        size_t lrem = liov[li].iov_len - lo, rrem = riov[ri].iov_len - ro;
        size_t n = lrem < rrem ? lrem : rrem;
        char *probe = writing ? lp : rp;   /* the side being read-from must be readable */
        if (!nx_addr_readable((uintptr_t)probe, n)) {
          if (total == 0) { errno = EFAULT; return -1; }
          return total;
        }
        if (writing) memcpy(rp, lp, n); else memcpy(lp, rp, n);
        total += (ssize_t)n; lo += n; ro += n;
        if (lo == liov[li].iov_len) { li++; lo = 0; }
        if (ro == riov[ri].iov_len) { ri++; ro = 0; }
      }
      return total;
    }
  }
  { va_list va; va_start(va, number);
    long a0 = va_arg(va, long), a1 = va_arg(va, long), a2 = va_arg(va, long),
         a3 = va_arg(va, long), a4 = va_arg(va, long), a5 = va_arg(va, long);
    va_end(va);
    int handled = 0;
    long r = sdt_syscall(number, a0, a1, a2, a3, a4, a5, &handled);
    if (handled) return r; }
  debugPrintf("libc: syscall(%ld) -> ENOSYS\n", number);
  errno = ENOSYS;
  return -1;
}

void sincosf_fake(float x, float *s, float *c) { *s = sinf(x); *c = cosf(x); }
int sched_get_priority_max_fake(int policy) { (void)policy; return 0; }
int sched_get_priority_min_fake(int policy) { (void)policy; return 0; }
void android_set_abort_message_fake(const char *msg) { debugPrintf("abort message: %s\n", msg ? msg : "(null)"); }
size_t __ctype_get_mb_cur_max_fake(void) { return 1; }
int __register_atfork_fake(void) { return 0; }
int __cxa_thread_atexit_impl_fake(void (*fn)(void *), void *arg, void *dso) { (void)fn; (void)arg; (void)dso; return 0; }

#define BIONIC_SC_PAGESIZE 39
#define BIONIC_SC_PAGE_SIZE 40
#define BIONIC_SC_NPROCESSORS_CONF 96
#define BIONIC_SC_NPROCESSORS_ONLN 97
#define BIONIC_SC_PHYS_PAGES 98

long sysconf_fake(int name) {
  switch (name) {
    case BIONIC_SC_PAGESIZE:
    case BIONIC_SC_PAGE_SIZE: return 0x1000;
    case BIONIC_SC_NPROCESSORS_CONF:
    case BIONIC_SC_NPROCESSORS_ONLN: return 3;
    // Report 512 MB (matches synthetic /proc/meminfo MemTotal) to make Unity's
    // DynamicHeap reserve fewer 256MB regions; real backing (arena/OC) holds more.
    case BIONIC_SC_PHYS_PAGES: return (512ll * 1024 * 1024) / 0x1000;
    default: return -1;
  }
}
long pathconf_fake(const char *path, int name) { (void)path; (void)name; return -1; }

// ---------------------------------------------------------------------------
// open() flag translation (bionic/linux -> newlib)
// ---------------------------------------------------------------------------

#define LINUX_O_CREAT  0100
#define LINUX_O_EXCL   0200
#define LINUX_O_TRUNC  01000
#define LINUX_O_APPEND 02000

static int convert_open_flags(int flags) {
  int out = flags & 3;
  if (flags & LINUX_O_CREAT)  out |= O_CREAT;
  if (flags & LINUX_O_EXCL)   out |= O_EXCL;
  if (flags & LINUX_O_TRUNC)  out |= O_TRUNC;
  if (flags & LINUX_O_APPEND) out |= O_APPEND;
  return out;
}

// The engine addresses asset packs as "<packdir>/<file>.mvgl" but we ship the
// data flat in the game dir. If a read path with a subdirectory is missing,
// fall back to just its basename in the cwd (the game dir). Reads only -- never
// redirect a write -- and only when the basename actually exists.
static int basename_fallback(const char *path, char *out, size_t outsz) {
  const char *slash = strrchr(path, '/');
  if (!slash || !slash[1]) return 0;   // no subdir component to strip
  struct stat st;
  snprintf(out, outsz, "%s", slash + 1); // basename, resolved against the cwd
  return stat(out, &st) == 0;
}

// Create one directory, skipping paths newlib's mkdir() can't handle safely.
// A bare "device:" path (e.g. "sdmc:") makes newlib resolve to a device root
// with an empty in-device path and dereference a NULL devoptab -- a Data Abort
// reading devoptab->mkdir_r at +0x68. Refuse those (and null/empty).
static int safe_mkdir(const char *p) {
  if (!p || !*p) { errno = EINVAL; return -1; }
  const char *colon = strchr(p, ':');
  if (colon) {                       // has a "device:" prefix
    const char *in = colon + 1;      // the path inside the device
    while (*in == '/') in++;
    if (!*in) { errno = EEXIST; return 0; }  // "sdmc:" / "sdmc:/" -> root, skip
    // A single top-level component ("sdmc:/switch") also null-derefs newlib's
    // devoptab. Such dirs (the homebrew mount point) always pre-exist already.
    if (!strchr(in, '/')) { errno = EEXIST; return 0; }
  }
  return mkdir(p, 0777);
}

// mkdir -p: create `dir` and every missing parent. Save data lives in subdirs
// the engine only mkdir()s one level at a time, so a deeper missing parent left
// the whole chain (and the save write) failing.
//
// We must NOT try to create the game root or any ancestor of it ("sdmc:",
// "sdmc:/switch", "sdmc:/switch/zookeeper"): they already exist, they aren't
// ours, and newlib's mkdir() of a *top-level* path (one component under the
// device, e.g. "sdmc:/switch") null-derefs its devoptab -> Data Abort at the
// mkdir_r slot (+0x68). So begin the parent walk *after* GAME_HOME.
static void mkdir_p_dir(const char *dir) {
  if (!dir || !*dir) return;
  char tmp[512];
  if (snprintf(tmp, sizeof(tmp), "%s", dir) <= 0) return;
  size_t skip;
  const char *root = bp_game_root();
  const size_t glen = strlen(root);
  if (strncmp(tmp, root, glen) == 0 && (tmp[glen] == '/' || tmp[glen] == '\0')) {
    skip = glen;                                  // only create *under* the game root
  } else {
    const char *colon = strchr(tmp, ':');         // unknown base: at least skip "device:"
    skip = colon ? (size_t)(colon + 1 - tmp) : 0;
  }
  for (char *p = tmp + skip + 1; *p; p++)
    if (*p == '/') { *p = '\0'; safe_mkdir(tmp); *p = '/'; }
  if (tmp[skip]) safe_mkdir(tmp);
}
// create the parent directory chain of a file path
static void mkdir_parents(const char *filepath) {
  char tmp[512];
  snprintf(tmp, sizeof(tmp), "%s", filepath);
  char *last = strrchr(tmp, '/');
  if (!last || last == tmp) return;
  *last = '\0';
  mkdir_p_dir(tmp);
}

// mkdir wrapper: create the full chain and treat "already exists" as success
int mkdir_fake(const char *path, unsigned mode) {
  (void)mode;
  if (!path || !*path) { errno = EINVAL; return -1; }
  mkdir_p_dir(path);
  int r = safe_mkdir(path);
  if (r != 0 && errno == EEXIST) r = 0;
  return r;
}

/* lseek for arm64: off_t is already 64-bit, so this also services lseek64.
 * lseek64 was previously stubbed to return 0 (no seek) -- that made libunity's
 * archive reader see data.unity3d as empty/mis-positioned ("Unable to read
 * header from archive file"), since it lseek64(SEEK_END)s to size the file. */
long z_lseek_unguarded(int fd, long off, int whence) {
  if (asset_pack_fd_is(fd)) return asset_pack_lseek_fd(fd, off, whence);
  return lseek(fd, off, whence);
}
long z_lseek(int fd, long off, int whence) {
  if (!fdg_enter(fd)) return -1;
  long r = z_lseek_unguarded(fd, off, whence);
  fdg_leave(fd);
  return r;
}

static const char *synthetic_proc(const char *path);  /* defined below */

// Serve /proc and /sys reads that arrive through raw open() (e.g.
// /proc/self/maps, which the engine opens to enumerate memory mappings).
// newlib's open() can't be memory-backed, so materialize the synthetic content
// into a small file under the game dir and hand back a real fd. Returns an fd,
// or -1 if `path` isn't a node we synthesize (caller proceeds normally).
static int synth_proc_open(const char *path) {
  if (!path) return -1;
  if (strncmp(path, "/proc/", 6) && strncmp(path, "/sys/", 5)) return -1;
  static char buf[16384];
  int len;
  if (!strcmp(path, "/proc/self/maps") || !strcmp(path, "/proc/self/smaps")) {
    len = so_dump_maps(buf, sizeof buf);
  } else {
    const char *s = synthetic_proc(path);
    if (!s) return -1;                                   // not /proc or /sys
    len = (int)strlen(s);
    if (len > (int)sizeof buf) len = (int)sizeof buf;
    memcpy(buf, s, (size_t)len);
  }
  char safe[160]; size_t j = 0;
  for (const char *p = path; *p && j < sizeof safe - 1; p++) safe[j++] = (*p == '/') ? '_' : *p;
  safe[j] = '\0';
  char tf[256];
  snprintf(tf, sizeof tf, "%s/.synth%s", bp_game_root(), safe);
  int wfd = open(tf, O_WRONLY | O_CREAT | O_TRUNC, 0644);
  if (wfd >= 0) { if (write(wfd, buf, (size_t)len) < 0) { /* best effort */ } close(wfd); }
  return open(tf, O_RDONLY);
}

// ---------------------------------------------------------------------------
// Synthetic inode numbers. libnx's fsdev returns st_ino==0 for EVERY file, but
// il2cpp's System.IO share layer keys its open-file table on (st_dev,st_ino):
// with every file colliding on inode 0 it treats UNRELATED files as the same
// one, so Easy Save's concurrent SaveData.es3.tmp (write) + SaveData.es3 (read)
// looks like an incompatible double-open of one file and throws "IOException:
// Sharing violation on path SaveData.es3" every frame on the menu -- and each of
// those exception backtraces mmaps libunity/libil2cpp, leaking us to OOM/exit.
// Give each distinct path a stable, non-zero inode (only when the real one is 0,
// so a genuine inode from a future fsdev is preserved). fstat() has no path, so a
// small fd->inode map is filled at open() time and mirrors stat(path)'s value.

static uint64_t path_ino(const char *path) {
  uint64_t h = 1469598103934665603ULL;               // FNV-1a 64 offset basis
  for (const unsigned char *p = (const unsigned char *)path; *p; p++) { h ^= *p; h *= 1099511628211ULL; }
  return h ? h : 1;                                   // 0 means "no inode" -- avoid it
}
static void fd_ino_set(int fd, const char *path) { if (fd >= 0 && fd < FD_INO_MAX) g_fd_ino[fd] = path_ino(path); }
static void fd_ino_clear(int fd) { if (fd >= 0 && fd < FD_INO_MAX) g_fd_ino[fd] = 0; }

/* The lowest fd we hold open on `path` (same key as fd_ino_set), or -1. No side
 * effects -- unlike the close-all helper below, which rename_fake needs. */
static int fd_open_on_path(const char *path) {
  const uint64_t ino = path_ino(path);
  if (!ino) return -1;
  for (int fd = 0; fd < FD_INO_MAX; fd++) if (g_fd_ino[fd] == ino) return fd;
  return -1;
}

/* Close every fd we know to be open on `path`, returning the LOWEST one we closed (or -1).
 * Used by rename_fake: Horizon refuses to rename, delete, or even open-for-write a file that
 * has a live handle, and il2cpp's ReplaceFile holds one on the very file we must replace.
 * g_fd_ino is a 64-bit FNV hash of the path, maintained by open_fake/close_fake, so a false
 * match would need a 64-bit hash collision against a path opened in this same process. */
int close_fake(int fd);          /* fwd: clears g_fd_ino and commits the SD card */
static int fd_close_by_path(const char *path) {
  const uint64_t ino = path_ino(path);
  int first = -1;
  for (int fd = 0; fd < FD_INO_MAX; fd++) {
    if (g_fd_ino[fd] != ino) continue;
    if (TRACE_IO) debugPrintf("[io] rename: closing caller's open handle fd=%d on %s\n", fd, path);
    close_fake(fd);
    if (first < 0) first = fd;
  }
  return first;
}

// libnx buffers sdmc: writes -- they reach the physical card only on fsdevCommitDevice() or a
// clean unmount. Exiting via HOME kills the process (title override), so that commit never runs
// and saves written this session vanish on reboot. Track fds opened for writing and commit the
// card when they close, so a save persists the moment the game finishes writing it.
#define WFD_MAX 4096
static unsigned char g_write_fd[WFD_MAX];
int nx_sd_dirty = 0;   /* a file has been opened for writing since the last commit */
static void mark_write_fd(int fd)   { nx_sd_dirty = 1; if (fd >= 0 && fd < WFD_MAX) g_write_fd[fd] = 1; }
static void commit_write_fd(int fd) { if (fd >= 0 && fd < WFD_MAX && g_write_fd[fd]) {
                                        g_write_fd[fd] = 0; nx_sd_dirty = 0; fsdevCommitDevice("sdmc"); } }

/* Commit any pending writes to the physical card. Called periodically from the render loop and
 * after the game's save (nx_save_prefs), so the save survives a HOME-kill / reboot. */
void nx_sd_flush(void) {
  debug_log_flush();   /* push our own buffered log before committing the FS */
  if (!nx_sd_dirty) return;
  nx_sd_dirty = 0;
  fsdevCommitDevice("sdmc");
}

/* Unity probes filesystem case-sensitivity on every boot: it creates
 * CASESENSITIVETEST<guid> (O_CREAT|O_EXCL) in the data root, re-opens it under a
 * different case, and never cleans up -- a fresh GUID name each launch, so junk
 * accumulates on the SD card. Redirect every such name (any case, any guid) onto ONE
 * fixed hidden scratch file. Different-case probes then hit the same file, which is
 * exactly the case-INSENSITIVE answer FAT/exFAT gives anyway, and main.c sweeps the
 * scratch (plus any strays from older builds) at boot. (Copied from zookeeperdx_nx.) */
static const char *casetest_redirect(const char *path) {
  if (!path) return path;
  const char *b = strrchr(path, '/');
  b = b ? b + 1 : path;
  if (strncasecmp(b, "CASESENSITIVETEST", 17) == 0) {
    /* Was a compile-time literal; now built from the runtime root, so it needs
     * storage that outlives the call. One probe path, one buffer. */
    static char casetest[560];
    if (!casetest[0])
      snprintf(casetest, sizeof casetest, "%s/.casetest", bp_game_root());
    return casetest;
  }
  return path;
}

/* Android APK asset root -> our asset dir on the SD card.
 *
 * The game builds ABSOLUTE "/assets/..." paths (on Android that is the APK's
 * asset root). On Switch a leading "/" makes newlib resolve against the DEFAULT
 * DEVICE ROOT -- sdmc:/assets/... , the root of the SD card -- which does not
 * exist. Our assets live under <game root>/assets/. Left unrewritten, every
 * absolute asset open returns -1 even though the file is present.
 *
 * Relative "assets/..." paths already work (they resolve against the cwd, which
 * main.c chdir()s to the game root), so only the absolute and URL forms need
 * rewriting. basename_fallback() cannot cover this: it drops the subdirectory,
 * so "/assets/aa/catalog.bin" would degrade to looking for "catalog.bin" in the
 * game root. The full subpath has to survive.
 *
 * The rewriting now lives in bp_assets.c, which additionally handles the
 * "jar:file://<apk>!/assets/..." and "file://jar:file://..." shapes Unity emits
 * on Android, and substitutes the indexed spelling of the file so a case
 * mismatch between what the engine asks for and what is on the SD card still
 * opens. See bp_assets.h.
 *
 * bp_assets_resolve() is safe to call before bp_assets_init(): with an empty
 * index it falls back to the plain <root>/assets/<rel> rewrite, which is
 * exactly what this function used to do on its own. */
static const char *asset_redirect(const char *path, char *buf, size_t bufsz) {
  return bp_assets_resolve(path, buf, bufsz);
}

int open_fake(const char *path, int flags, ...) {
  char _rbuf[512];
  path = casetest_redirect(path);
  path = asset_redirect(path, _rbuf, sizeof _rbuf);
  int mode = 0666;
  if (((flags & 3) || (flags & LINUX_O_CREAT)) && save_refused("writing", path)) return -1;
  if (flags & LINUX_O_CREAT) { va_list va; va_start(va, flags); mode = va_arg(va, int); va_end(va); }
  const int cvt = convert_open_flags(flags);
  const int writing = (flags & 3) != 0 || (flags & LINUX_O_CREAT);
  if (!writing) {
    /* Packed assets win over the filesystem: once the pack is built the loose
     * tree is deleted, so this is the only place the data exists. */
    int packed_fd = asset_pack_open_path(path);
    if (packed_fd >= 0) {
      if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d [pack]\n", path, flags, packed_fd);
      return packed_fd;
    }
    // /dev/urandom + /dev/random: Switch has no /dev node, but Mono/.NET (RNG
    // seeds, Guid.NewGuid, hashtable randomization) and asset crypto open these.
    // A failing open (-1) leaves those paths without entropy and can stall the
    // scene/asset load. The descriptor belongs to a small file of random bytes;
    // read_fake answers reads of it from libnx's generator. It used to read the
    // file: after 64 KB (a few minutes) every read returned nothing, and the
    // engine's thread-pool threads retried forever, one after the other.
    if (!strcmp(path, "/dev/urandom") || !strcmp(path, "/dev/random")) {
      char rbuf[4096];
      randomGet(rbuf, sizeof rbuf);
      char tf[256];
      snprintf(tf, sizeof tf, "%s/.synth_dev_random", bp_game_root());
      int wfd = open(tf, O_WRONLY | O_CREAT | O_TRUNC, 0644);
      if (wfd >= 0) { if (write(wfd, rbuf, sizeof rbuf) < 0) { /* best effort */ } close(wfd); }
      int rfd = open(tf, O_RDONLY);
      fd_ino_set(rfd, path);
      if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d [urandom]\n", path, flags, rfd);
      return rfd;
    }
    // synthetic /proc, /sys (incl. self/maps)
    int sfd = synth_proc_open(path);
    if (sfd >= 0) { fd_ino_set(sfd, path); if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d [synthetic]\n", path, flags, sfd); return sfd; }
  }
  int fd = open(path, cvt, mode);
  if (fd < 0 && writing) {
    // save files: the target subdir may not exist yet -- create it and retry
    mkdir_parents(path);
    fd = open(path, cvt, mode);
  }
  if (fd < 0 && (flags & 3) == 0 && !(flags & LINUX_O_CREAT)) {
    char alt[320];
    if (basename_fallback(path, alt, sizeof(alt)))
      fd = open(alt, cvt, mode);
  }
  if (fd >= 0) {
    fd_ino_set(fd, path);
    if (writing) mark_write_fd(fd);
    struct stat _st;
    if (fstat(fd, &_st) == 0) {
      if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d size=%lld\n", path, flags, fd, (long long)_st.st_size);
    } else {
      if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d size=?\n", path, flags, fd);
    }
  } else {
    if (TRACE_IO) debugPrintf("[io] open(%s,0x%x) -> %d\n", path, flags, fd);
  }
  static unsigned nmiss;
  if (fd < 0 && !writing && nmiss < 200) { nmiss++; debugPrintf("[miss] %s (errno %d)\n", path, errno); }
  return fd;
}
int openat_fake(int dirfd, const char *path, int flags, ...) {
  (void)dirfd;
  int mode = 0666;
  if (flags & LINUX_O_CREAT) { va_list va; va_start(va, flags); mode = va_arg(va, int); va_end(va); }
  // Delegate to open_fake so /dev/urandom, synthetic /proc + /sys, save-dir
  // creation and basename fallback all apply (some libc paths route open->openat).
  return open_fake(path, flags, mode);
}
int unlink_fake(const char *path) { return save_refused("deleting", path) ? -1 : unlink(path); }
int remove_fake(const char *path) { return save_refused("deleting", path) ? -1 : remove(path); }
int unlinkat_fake(int dirfd, const char *path, int flags) {
  (void)dirfd; (void)flags;
  return unlink_fake(path);
}

// ---------------------------------------------------------------------------
// struct stat conversion (bionic aarch64 layout)
// ---------------------------------------------------------------------------

struct bionic_timespec { int64_t tv_sec; int64_t tv_nsec; };
struct bionic_stat {
  uint64_t st_dev; uint64_t st_ino; uint32_t st_mode; uint32_t st_nlink;
  uint32_t st_uid; uint32_t st_gid; uint64_t st_rdev; uint64_t __pad1;
  int64_t st_size; int32_t st_blksize; int32_t __pad2; int64_t st_blocks;
  struct bionic_timespec st_atim; struct bionic_timespec st_mtim; struct bionic_timespec st_ctim;
  uint32_t __unused4; uint32_t __unused5;
};

static void convert_stat(const struct stat *in, struct bionic_stat *out) {
  memset(out, 0, sizeof(*out));
  out->st_dev = in->st_dev; out->st_ino = in->st_ino; out->st_mode = in->st_mode;
  out->st_nlink = in->st_nlink; out->st_uid = in->st_uid; out->st_gid = in->st_gid;
  out->st_rdev = in->st_rdev; out->st_size = in->st_size; out->st_blksize = in->st_blksize;
  out->st_blocks = in->st_blocks;
  out->st_atim.tv_sec = in->st_atime; out->st_mtim.tv_sec = in->st_mtime; out->st_ctim.tv_sec = in->st_ctime;
}

/* POSIX rename() REPLACES an existing destination. Horizon's fsFsRenameFile does NOT -- it
 * fails if the destination exists, and libnx's fsdev passes that straight through. Worse,
 * Horizon will not rename OR delete a file that currently has an open handle.
 *
 * Bad Piggies saves via SettingsData.TransactionalFileWrite:
 *     write Progress.dat.tmp
 *     if (File.Exists(Progress.dat)) File.Replace(tmp, Progress.dat, Progress.dat.bak);
 *     else                           File.Move   (tmp, Progress.dat);
 * and il2cpp's native ReplaceFile does:
 *     fd = open(backup, O_RDONLY);          <-- keeps .bak OPEN across the next call
 *     rename(dest -> backup);
 *     rename(source -> dest);
 *     close(fd);
 *
 * So on Switch that first rename hits a destination which (a) already exists and (b) is held
 * open by the caller itself. It cannot be renamed away and it cannot be deleted -- which is
 * why every save silently jammed, leaving the real save stranded in Progress.dat.tmp while
 * the game kept loading a stale Progress.dat. (The game try/catches its save, hence no
 * managed exception in the log.) Settings.xml goes down the identical path.
 *
 * The fix therefore must never touch the destination's DIRECTORY ENTRY -- only its CONTENTS.
 * We try, in order:
 *   1. plain rename                    (destination absent: nothing to do)
 *   2. park the destination aside, rename, drop the parked copy, roll back on failure
 *      (correct and near-atomic; works whenever the destination is not held open)
 *   3. copy the source's BYTES over the destination and unlink the source
 *      (the only thing that works when the destination has an open handle -- writing to an
 *       open file is allowed, renaming/deleting it is not)
 * Step 2 is kept ahead of step 3 because it is atomic and never leaves a half-written file;
 * step 3 is the fallback that actually rescues this game's save. We deliberately read the
 * source fully BEFORE truncating the destination, so a failure to read cannot destroy it. */
int rename_fake(const char *oldp, const char *newp) {
  char rb1[512], rb2[512];
  oldp = asset_redirect(oldp, rb1, sizeof rb1);
  newp = asset_redirect(newp, rb2, sizeof rb2);
  if (save_refused("moving", oldp) || save_refused("replacing", newp)) return -1;
  /* NEVER TOUCH THE DESTINATION IF THE SOURCE IS NOT THERE.
   *
   * POSIX rename() with a missing source is ENOENT and leaves the destination
   * alone. This did not: it went straight to the displace-and-swap dance below,
   * which moves the destination aside first. So a rename whose source did not
   * exist would park a good file at <dest>.rnold, fail, and -- if the rollback
   * also failed -- strand it there for the next call's remove() to delete.
   *
   * That is not hypothetical. Unity commits a downloaded bundle by writing
   * <hash>_tmp/__data_tmp and renaming it over <hash>/__data. With no network
   * the download fails and the _tmp source is cleaned up -- the log shows Unity
   * unlinking exactly those files -- and the commit rename then ran against a
   * source that was already gone. Three entries, about 41 MB, disappeared from
   * the card every session this way, and kept disappearing after each recopy. */

  struct stat sst;
  if (stat(oldp, &sst) != 0) {
    /* Report only when there was something to lose. The engine renames plenty
     * of paths that are served from the pack and have no real file behind them
     * -- 32 of those in one boot -- and a refusal there changes nothing, since
     * the destination does not exist either. The case worth seeing is a missing
     * source with a REAL destination: that is the one that used to displace a
     * good file and strand it. */
    struct stat dst;
    if (stat(newp, &dst) == 0)
      debugPrintf("[io] rename(%s -> %s) refused: the SOURCE does not exist and the "
             "destination DOES -- left untouched\n", oldp, newp);
    errno = ENOENT;
    return -1;
  }


  if (rename(oldp, newp) == 0) return 0;          /* 1. destination absent: plain rename */

  struct stat st;
  if (stat(newp, &st) != 0) {                     /* dest really is absent -> genuine error */
    if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) FAILED, dest absent (errno %d)\n", oldp, newp, errno);
    return -1;
  }

  /* 2. park the destination aside */
  char aside[576];
  snprintf(aside, sizeof aside, "%s.rnold", newp);
  /* A leftover .rnold is not litter -- it is a destination that was parked and
   * never restored, i.e. the only surviving copy. Deleting it was how the loss
   * became permanent. If the real path is missing, put it back. */
  {
    struct stat ast, nst;
    if (stat(aside, &ast) == 0) {
      if (stat(newp, &nst) != 0 && rename(aside, newp) == 0)
        debugPrintf("[io] recovered %s from an interrupted rename\n", newp);
      else
        remove(aside);
    }
  }
  if (rename(newp, aside) == 0) {
    if (rename(oldp, newp) == 0) {
      remove(aside);
      if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) ok (displaced existing)\n", oldp, newp);
      return 0;
    }
    if (rename(aside, newp) != 0)
      debugPrintf("[io] rename(%s -> %s) failed AND the original could not be put "
                  "back -- it is parked at %s\n", oldp, newp, aside);
    else if (TRACE_IO)
      debugPrintf("[io] rename(%s -> %s) FAILED, original restored (errno %d)\n", oldp, newp, errno);
    return -1;
  }

  /* 2b. The destination is held OPEN by the caller, and Horizon will not rename it, delete it,
   *     or even open it for writing (EIO) while a handle is live. il2cpp's native ReplaceFile is
   *     literally holding the file we have to replace:
   *         fd = open(backup, O_RDONLY);   rename(dest -> backup);   ... ;   close(fd);
   *     Nothing can be done to that file until the handle is gone -- so close it ourselves.
   *
   *     This is safe: the handle is a pure existence probe. ReplaceFile never reads a byte from
   *     it; its only other use is the close() afterwards, which on a stale fd returns EBADF and
   *     is ignored. To stop that fd NUMBER being handed to another thread in the gap, we re-open
   *     the destination right after the swap -- fds are allocated lowest-free, so we normally get
   *     the same number straight back and the caller's close() then closes our handle, which is
   *     exactly what it meant to do. */
  int victim = fd_close_by_path(newp);
  if (victim >= 0) {
    int ok = 0;
    if (rename(newp, aside) == 0) {
      if (rename(oldp, newp) == 0) { remove(aside); ok = 1; }
      else if (rename(aside, newp) != 0)
        debugPrintf("[io] rename(%s -> %s) failed AND the original could not be put "
                    "back -- it is parked at %s\n", oldp, newp, aside);
    }
    int re = open(newp, O_RDONLY);              /* re-occupy the fd number for the caller */
    if (re >= 0) {
      if (re == victim) fd_ino_set(re, newp);   /* caller's close() will close this */
      else close(re);
    }
    if (ok) {
      if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) ok (closed caller's handle, then displaced)\n", oldp, newp);
      return 0;
    }
  }

  /* 3. still stuck -> overwrite the destination's contents instead of its directory entry.
   *    Read the source completely first; only then truncate the destination. */
  int fsrc = open(oldp, O_RDONLY);
  if (fsrc < 0) {
    if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) FAILED, cannot read source (errno %d)\n", oldp, newp, errno);
    return -1;
  }
  struct stat ss;
  if (fstat(fsrc, &ss) != 0 || ss.st_size < 0) { close(fsrc); return -1; }
  size_t n = (size_t)ss.st_size;
  unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
  if (!buf) { close(fsrc); return -1; }
  size_t got = 0;
  while (got < n) {
    ssize_t r = read(fsrc, buf + got, n - got);
    if (r <= 0) break;
    got += (size_t)r;
  }
  close(fsrc);
  if (got != n) {
    free(buf);
    if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) FAILED, short read of source (%zu/%zu)\n", oldp, newp, got, n);
    return -1;                                    /* destination untouched */
  }

  int fdst = open(newp, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fdst < 0) {
    free(buf);
    if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) FAILED, cannot write dest (errno %d)\n", oldp, newp, errno);
    return -1;
  }
  size_t put = 0;
  while (put < n) {
    ssize_t w = write(fdst, buf + put, n - put);
    if (w <= 0) break;
    put += (size_t)w;
  }
  fsync(fdst);
  close(fdst);
  free(buf);
  if (put != n) {
    if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) FAILED, short write of dest (%zu/%zu)\n", oldp, newp, put, n);
    return -1;
  }

  /* The destination now holds the source's bytes; rename() also means the source is gone. */
  if (remove(oldp) != 0)
    if (TRACE_IO) debugPrintf("[io] rename: warning, could not unlink source %s (errno %d)\n", oldp, errno);
  if (TRACE_IO) debugPrintf("[io] rename(%s -> %s) ok (%zu bytes copied over open dest)\n", oldp, newp, n);
  return 0;
}

int stat_fake(const char *path, struct bionic_stat *st) {
  char _rbuf[512];
  path = asset_redirect(path, _rbuf, sizeof _rbuf);
  {
    uint64_t psz, pino; int pdir;
    if (asset_pack_stat_path_info(path, &psz, &pino, &pdir)) {
      struct stat pk; memset(&pk, 0, sizeof pk);
      pk.st_mode = pdir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
      pk.st_size = (off_t)psz;
      pk.st_ino  = (ino_t)pino;
      pk.st_nlink = 1;
      convert_stat(&pk, st);
      st->st_ino = pino;
      return 0;
    }
  }
  struct stat real; int r = stat(path, &real);
  if (r != 0) {
    /* Horizon will not open a file that is already open for WRITE, and libnx's
     * stat() works by opening the file -- so stat() of a file we are writing
     * fails. Unity's ArchiveStorageCreator::Finalize sizes its cache archive with
     * stat(path) while the archive is still open, reads the failure as size 0, and
     * throws the bundle away ("Mismatching archive size ... got 0"): every
     * downloaded AssetBundle, 68 of 68, in the eighth hardware run. Answer from the
     * handle we already hold; fstat works on it. */
    const int ofd = fd_open_on_path(path);
    if (ofd >= 0 && fstat(ofd, &real) == 0) r = 0;
  }
  if (r != 0) {
    char alt[320];
    if (basename_fallback(path, alt, sizeof(alt))) r = stat(alt, &real);
  }
  if (r == 0) {
    convert_stat(&real, st);
    if (st->st_ino == 0) st->st_ino = path_ino(path);   // fsdev gives 0 -> synth
  }
  return r;
}
int fstat_fake_unguarded(int fd, struct bionic_stat *st) {
  {
    uint64_t psz, pino; int pdir;
    if (asset_pack_fstat_fd(fd, &psz, &pino, &pdir)) {
      struct stat pk; memset(&pk, 0, sizeof pk);
      pk.st_mode = pdir ? (S_IFDIR | 0555) : (S_IFREG | 0444);
      pk.st_size = (off_t)psz;
      pk.st_ino  = (ino_t)pino;
      pk.st_nlink = 1;
      convert_stat(&pk, st);
      st->st_ino = pino;
      return 0;
    }
  }
  struct stat real; const int r = fstat(fd, &real);
  if (r == 0) {
    convert_stat(&real, st);
    if (st->st_ino == 0) {                               // mirror stat(path)'s inode
      uint64_t ino = (fd >= 0 && fd < FD_INO_MAX) ? g_fd_ino[fd] : 0;
      st->st_ino = ino ? ino : ((uint64_t)(fd + 1) * 2654435761ULL) | 1;
    }
  }
  return r;
}
int fstat_fake(int fd, struct bionic_stat *st) {
  if (!fdg_enter(fd)) return -1;
  int r = fstat_fake_unguarded(fd, st);
  fdg_leave(fd);
  return r;
}
int lstat_fake(const char *path, struct bionic_stat *st) { return stat_fake(path, st); }

/* truncate(path, len), for real (it was a silent no-op). A file we hold open cannot be
 * reopened on Horizon, so truncate through our own fd when there is one. */
int truncate_fake(const char *path, long len) {
  char rb[512];
  path = asset_redirect(path, rb, sizeof rb);
  if (save_refused("cutting", path)) return -1;
  const int ofd = fd_open_on_path(path);
  if (ofd >= 0) return ftruncate(ofd, (off_t)len);
  int fd = open(path, O_WRONLY);
  if (fd < 0) return -1;
  const int r = ftruncate(fd, (off_t)len);
  const int e = errno;
  close(fd);
  errno = e;
  return r;
}

/* access()/exists checks hit the same Horizon rule as stat(): true if we hold it open. */
int bp_path_is_open(const char *path) {
  char rb[512];
  path = asset_redirect(path, rb, sizeof rb);
  return fd_open_on_path(path) >= 0;
}

// ---------------------------------------------------------------------------
// dirent conversion (bionic dirent64 layout)
// ---------------------------------------------------------------------------

struct bionic_dirent {
  uint64_t d_ino; int64_t d_off; uint16_t d_reclen; uint8_t d_type; char d_name[256];
};

void *readdir_fake(void *dirp) {
  static struct bionic_dirent out; // not thread-safe (matches bionic readdir)
  if (asset_pack_dir_is(dirp)) {
    memset(&out, 0, sizeof(out));
    const char *nm = asset_pack_readdir_path(dirp, &out.d_type, &out.d_ino);
    if (!nm) return NULL;
    out.d_reclen = sizeof(out);
    snprintf(out.d_name, sizeof(out.d_name), "%s", nm);
    return &out;
  }
  struct dirent *e = readdir((DIR *)dirp);
  if (!e) return NULL;
  memset(&out, 0, sizeof(out));
  out.d_ino = e->d_ino;
  out.d_reclen = sizeof(out);
  out.d_type = e->d_type;
  snprintf(out.d_name, sizeof(out.d_name), "%s", e->d_name);
  return &out;
}

// ---------------------------------------------------------------------------
// locale: ignore the locale argument and use the C-locale versions
// ---------------------------------------------------------------------------

void *newlocale_fake(int mask, const char *locale, void *base) { (void)mask; (void)locale; (void)base; return (void *)1; }
void freelocale_fake(void *loc) { (void)loc; }
void *uselocale_fake(void *loc) { (void)loc; return (void *)1; }

#define WRAP_ISW_L(fn) int fn##_l_fake(int wc, void *loc) { (void)loc; return fn(wc); }
WRAP_ISW_L(iswalpha) WRAP_ISW_L(iswblank) WRAP_ISW_L(iswcntrl) WRAP_ISW_L(iswdigit)
WRAP_ISW_L(iswlower) WRAP_ISW_L(iswprint) WRAP_ISW_L(iswpunct) WRAP_ISW_L(iswspace)
WRAP_ISW_L(iswupper) WRAP_ISW_L(iswxdigit) WRAP_ISW_L(towlower) WRAP_ISW_L(towupper)

int strcoll_l_fake(const char *a, const char *b, void *loc) { (void)loc; return strcoll(a, b); }
size_t strxfrm_l_fake(char *dst, const char *src, size_t n, void *loc) { (void)loc; return strxfrm(dst, src, n); }
size_t strftime_l_fake(char *s, size_t max, const char *fmt, const void *tm, void *loc) { (void)loc; return strftime(s, max, fmt, (const struct tm *)tm); }
long double strtold_l_fake(const char *s, char **end, void *loc) { (void)loc; return strtold(s, end); }
long long strtoll_l_fake(const char *s, char **end, int base, void *loc) { (void)loc; return strtoll(s, end, base); }
unsigned long long strtoull_l_fake(const char *s, char **end, int base, void *loc) { (void)loc; return strtoull(s, end, base); }
int wcscoll_l_fake(const wchar_t *a, const wchar_t *b, void *loc) { (void)loc; return wcscoll(a, b); }
size_t wcsxfrm_l_fake(wchar_t *dst, const wchar_t *src, size_t n, void *loc) { (void)loc; return wcsxfrm(dst, src, n); }

size_t mbsnrtowcs_fake(wchar_t *dst, const char **src, size_t nms, size_t len, void *ps) {
  (void)ps;
  size_t i = 0; const char *s = *src;
  while (i < nms && s[i] && (!dst || i < len)) { if (dst) dst[i] = (unsigned char)s[i]; i++; }
  if (dst && i < len) { dst[i] = 0; *src = NULL; }
  return i;
}
size_t wcsnrtombs_fake(char *dst, const wchar_t **src, size_t nwc, size_t len, void *ps) {
  (void)ps;
  size_t i = 0; const wchar_t *s = *src;
  while (i < nwc && s[i] && (!dst || i < len)) { if (dst) dst[i] = (char)s[i]; i++; }
  if (dst && i < len) { dst[i] = 0; *src = NULL; }
  return i;
}

// ---------------------------------------------------------------------------
// memory
// ---------------------------------------------------------------------------

int posix_memalign_fake(void **out, size_t align, size_t size) {
  void *p = memalign(align, size);
  if (!p) return ENOMEM;
  *out = p;
  return 0;
}

// --- anonymous mmap arena (page-granular; supports sub-range munmap) ----------
//
// Switch has no mmap. Unity reserves big *256MB-aligned* pools by over-mmapping a
// larger region then munmapping the unaligned head/tail to keep an aligned middle.
// A plain malloc/free-per-mmap frees the WHOLE block when the head is trimmed (the
// trim's addr == the registered base) and the kept aligned middle is then reused
// out from under the engine -> the TLSF allocator's free block reads back zeroed
// (next_free == NULL) and faults. So we manage a dedicated arena (carved 256MB-
// aligned in __libnx_initheap) with a per-page used-bitmap: mmap = find a free run
// of pages and mark them; munmap = clear exactly the pages of the sub-range. Big
// requests are handed back 256MB-aligned so Unity only ever trims the tail.
// File-backed maps (Unity streams BGM/SE this way) are served from the same arena.
// ------------------------------------------------------------------------------
extern void  *g_mmap_arena_base;   // set by __libnx_initheap (main.c)
extern size_t g_mmap_arena_size;
extern int    g_overcommit;        // 1 = alias-region on-demand commit
extern u64    g_alias_base, g_alias_size;

#define BIONIC_MAP_ANONYMOUS 0x20
#define MMAP_PAGE       0x1000u
#define MMAP_BIG_ALIGN  MMAP_ARENA_ALIGN
#define OC_MIN_BYTES ((size_t)1024 * 1024)
#define OC_SLOT      ((size_t)32 * 1024 * 1024)
#ifndef TRACE_MAPS
#define TRACE_MAPS 0          /* one log line for each map and unmap of 256 KB or more */
#endif
#define MMAP_BIG_THRESH ((size_t)64 * 1024 * 1024)
#define BIONIC_PROT_NONE 0x0
#define BIONIC_PROT_WRITE 0x2
#define BIONIC_MADV_DONTNEED 4

static uint8_t *mmap_arena;    // 256MB-aligned usable base (published last)
static size_t   mmap_usable;   // usable bytes
static size_t   mmap_pages;    // usable / page
static uint8_t *mmap_used;     // 1 byte/page bitmap: reserved (address space)
static uint8_t *mmap_committed;// 1 byte/page bitmap: physically committed (overcommit only)
static size_t   g_committed_pages;   // running count of committed pages
static size_t   g_commit_peak;       // high-water mark (pages)
static Mutex    g_mmap_lock;   // zero-init == valid unlocked libnx mutex

// --- overcommit commit/decommit (caller holds g_mmap_lock) -------------------
// svcMapPhysicalMemory zero-fills and draws from the freed physical limit; it
// FAILS on already-mapped pages, so we only ever commit pages we track as
// uncommitted, in contiguous runs. Out-of-physical is logged, not fatal.
static void arena_commit_locked(size_t first, size_t cnt) {
  size_t i = 0;
  while (i < cnt) {
    if (mmap_committed[first + i]) { i++; continue; }
    size_t run = 0;
    while (i + run < cnt && !mmap_committed[first + i + run]) run++;
    u64 a = (u64)(uintptr_t)(mmap_arena + (first + i) * MMAP_PAGE);
    Result rc = svcMapPhysicalMemory((void *)a, (u64)run * MMAP_PAGE);
    if (R_SUCCEEDED(rc)) {
      for (size_t k = 0; k < run; k++) mmap_committed[first + i + k] = 1;
      g_committed_pages += run;
      if (g_committed_pages > g_commit_peak) {
        size_t prev = g_commit_peak;
        g_commit_peak = g_committed_pages;
        if ((g_commit_peak >> 16) != (prev >> 16))   // new 256MB high-water mark
          if (TRACE_MMAP) debugPrintf("[mmap] committed peak %u MB (live %u MB)\n",
                      (unsigned)((g_commit_peak * MMAP_PAGE) >> 20),
                      (unsigned)((g_committed_pages * MMAP_PAGE) >> 20));
      }
    } else {
      if (TRACE_MMAP) debugPrintf("[mmap] COMMIT FAIL %u KB @ 0x%lx rc=0x%x (committed %u MB peak %u MB)\n",
                  (unsigned)((run * MMAP_PAGE) >> 10), (unsigned long)a, rc,
                  (unsigned)((g_committed_pages * MMAP_PAGE) >> 20),
                  (unsigned)((g_commit_peak * MMAP_PAGE) >> 20));
    }
    i += run ? run : 1;
  }
}

static void arena_decommit_locked(size_t first, size_t cnt) {
  size_t i = 0;
  while (i < cnt) {
    if (!mmap_committed[first + i]) { i++; continue; }
    size_t run = 0;
    while (i + run < cnt && mmap_committed[first + i + run]) run++;
    u64 a = (u64)(uintptr_t)(mmap_arena + (first + i) * MMAP_PAGE);
    if (R_SUCCEEDED(svcUnmapPhysicalMemory((void *)a, (u64)run * MMAP_PAGE))) {
      for (size_t k = 0; k < run; k++) mmap_committed[first + i + k] = 0;
      g_committed_pages -= run;
    }
    i += run ? run : 1;
  }
}

// translate [addr,addr+len) to a clamped page range within the arena; returns 0 if
// outside the arena (e.g. a newlib-fallback pointer), else 1 with *first/*cnt set.
static int arena_page_range(void *addr, size_t len, size_t *first, size_t *cnt) {
  if (!mmap_arena || (uint8_t *)addr < mmap_arena) return 0;
  size_t off = (uint8_t *)addr - mmap_arena;
  if (off >= mmap_usable) return 0;
  size_t f = off / MMAP_PAGE;
  size_t c = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  if (f + c > mmap_pages) c = mmap_pages - f;
  *first = f; *cnt = c;
  return 1;
}

// commit [addr,len) on demand (mprotect RW / anon mmap). no-op if not overcommit.
static void arena_commit_range(void *addr, size_t len) {
  if (!g_overcommit) return;
  size_t first, cnt;
  mutexLock(&g_mmap_lock);
  if (arena_page_range(addr, len, &first, &cnt)) arena_commit_locked(first, cnt);
  mutexUnlock(&g_mmap_lock);
}

// decommit [addr,len) (mprotect PROT_NONE / munmap). reclaims physical. Safe
// because re-use of a decommitted page goes through mprotect(RW) -> recommit.
static void arena_decommit_range(void *addr, size_t len) {
  if (!g_overcommit) return;
  size_t first, cnt;
  mutexLock(&g_mmap_lock);
  if (arena_page_range(addr, len, &first, &cnt)) arena_decommit_locked(first, cnt);
  mutexUnlock(&g_mmap_lock);
}

// madvise(MADV_DONTNEED): zero the committed pages but KEEP them committed. The
// Switch has no fault handler, so decommitting here would crash if the engine
// re-touches without an intervening mprotect(RW) (allowed on Linux). Zeroing
// preserves the "reads back as zero after DONTNEED" contract safely.
static void arena_dontneed_range(void *addr, size_t len) {
  if (!g_overcommit) return;
  size_t first, cnt;
  mutexLock(&g_mmap_lock);
  if (arena_page_range(addr, len, &first, &cnt)) {
    for (size_t i = 0; i < cnt; ) {
      if (!mmap_committed[first + i]) { i++; continue; }
      size_t run = 0;
      while (i + run < cnt && mmap_committed[first + i + run]) run++;
      memset(mmap_arena + (first + i) * MMAP_PAGE, 0, run * MMAP_PAGE);
      i += run;
    }
  }
  mutexUnlock(&g_mmap_lock);
}

// ===========================================================================
// Stack-region overcommit (OC) arena.
// Boot probe established: svcMapMemory can alias heap pages into the STACK
// region (the alias region is rejected, kernel err 0xdc01), and Unity reserves
// ~2.8GB of PROT_NONE blocks while committing only ~80MB via mprotect(RW) with
// ZERO decommits. So we satisfy the big PROT_NONE reservations from a cheap
// stack-region address window and alias a small bump-allocated heap commit-pool
// in on mprotect(RW). Tried BEFORE the heap-backed arena for big anon PROT_NONE
// maps; anything else (and overflow when the window fills) falls through to the
// heap-backed arena, so if OC setup fails the engine runs exactly as before.
// Because decommits are never observed, the pool is a no-reclaim bump allocator.
// ===========================================================================
static uint8_t *oc_base;        // stack-region window base (256MB-aligned)
static size_t   oc_pages;       // window size in pages (0 => OC disabled)
static uint8_t *oc_used;        // 1/page: address space reserved by an mmap
static uint8_t *oc_committed;   // 1/page: physically backed via svcMapMemory
static uint8_t *oc_pool;        // commit-pool base (heap, page-aligned)
static size_t   oc_pool_pages;  // pool capacity in pages
static size_t   oc_pool_bump;   // next free pool page (bump; no reclaim)
static size_t   oc_live_pages;  // committed pages (diagnostic)
int             oc_code_window; // 1: the window is code-memory address space (set before oc_arena_init)

// Called once from main() after the newlib heap exists. window = a reserved
// stack-region range; pool = a heap buffer. Returns 1 if OC is armed.
int oc_arena_init(void *window, size_t window_bytes, void *pool, size_t pool_bytes) {
  if (!window || !window_bytes) return 0;        /* SDT: no pool; commits come from the heap */
  size_t wp = window_bytes / MMAP_PAGE;
  uint8_t *u = (uint8_t *)calloc(wp, 1);
  uint8_t *c = (uint8_t *)calloc(wp, 1);
  if (!u || !c) { free(u); free(c); return 0; }
  mutexLock(&g_mmap_lock);
  oc_base = (uint8_t *)window; oc_pages = wp; oc_used = u; oc_committed = c;
  oc_pool = (uint8_t *)pool; oc_pool_pages = pool_bytes / MMAP_PAGE;
  oc_pool_bump = 0; oc_live_pages = 0;
  mutexUnlock(&g_mmap_lock);
  return 1;
}

static int oc_contains(void *addr) {
  return oc_pages && (uint8_t *)addr >= oc_base &&
         (uint8_t *)addr < oc_base + oc_pages * MMAP_PAGE;
}

// A thread stack (e.g. an audio worker's) can get mapped by libnx INSIDE the OC
// window after arm time -- the boot hole-scan can't see stacks created later, and
// the virtmem reservation on the window doesn't reliably deflect them. Reserving
// such a range and later svcMapMemory'ing over it fails (0xd401 InvalidCurrentMemory)
// and leaves Unity's allocation unbacked -> the engine faults. So before handing out
// a candidate, confirm every page is still Unmapped; if a mapped span is found, mark
// its OC pages used so the scan permanently routes around it. caller holds g_mmap_lock.
static int oc_range_occupied(size_t i, size_t need) {
  uint64_t a   = (uint64_t)(uintptr_t)(oc_base + i * MMAP_PAGE);
  uint64_t end = a + (uint64_t)need * MMAP_PAGE;
  int occ = 0;
  while (a < end) {
    MemoryInfo mi; u32 pi;
    Result qrc = svcQueryMemory(&mi, &pi, a);
    if (R_FAILED(qrc)) { debugPrintf("[oc] svcQueryMemory(0x%llx) failed: 0x%x\n", (unsigned long long)a, qrc); occ = 1; break; }
    uint64_t span_end = mi.addr + mi.size;
    if (span_end <= a) { debugPrintf("[oc] query of 0x%llx gave block 0x%llx+0x%llx\n", (unsigned long long)a, (unsigned long long)mi.addr, (unsigned long long)mi.size); occ = 1; break; }
    if (mi.type != MemType_Unmapped) {
      occ = 1;
      uint64_t s = mi.addr > (uint64_t)(uintptr_t)oc_base ? mi.addr
                                                          : (uint64_t)(uintptr_t)oc_base;
      size_t p0 = (size_t)((s - (uint64_t)(uintptr_t)oc_base) / MMAP_PAGE);
      size_t p1 = (size_t)((span_end - (uint64_t)(uintptr_t)oc_base + MMAP_PAGE - 1) / MMAP_PAGE);
      for (size_t k = p0; k < p1 && k < oc_pages; k++) if (!oc_used[k]) oc_used[k] = 2;  /* foreign mapping, never ours to clear */
      debugPrintf("[oc] window range 0x%llx has mapped span 0x%llx..0x%llx (type=0x%x) -> routing around\n",
                  (unsigned long long)s, (unsigned long long)mi.addr,
                  (unsigned long long)span_end, mi.type);
    }
    a = span_end;
  }
  return occ;
}

// Reserve address space in the OC window: first fit. Unity over-reserves (64 MB - 4 KB to get 32 aligned
// MB) and unmaps the head and tail itself, so the step only decides how much it has to trim. 
// caller holds g_mmap_lock.
static void *oc_alloc_locked(size_t len, size_t *got) {
  *got = 0;
  if (!oc_pages || len > oc_pages * MMAP_PAGE) return NULL;
  size_t need = (len + MMAP_PAGE - 1) / MMAP_PAGE; if (!need) need = 1;
  const size_t step = (len >= OC_SLOT / 2 ? OC_SLOT : OC_MIN_BYTES) / MMAP_PAGE;
  for (size_t i = 0; i + need <= oc_pages; ) {
    size_t run = 0; while (run < need && !oc_used[i + run]) run++;
    if (run == need && !oc_range_occupied(i, need)) {      // a thread stack may have landed here
      memset(oc_used + i, 1, need);
      *got = need * MMAP_PAGE; return oc_base + i * MMAP_PAGE;
    }
    i += (run < need ? run / step + 1 : 1) * step;
  }
  return NULL;
}

// Commit [addr,len). Already-committed pages are skipped. caller holds g_mmap_lock.
//
// SDT: each run of new pages gets its own page-aligned heap chunk, mapped at the
// window address as code memory and made writable (sdt_codemem.c has the
// kernel's rules). Nothing is carved out up front, so the engine's commits and
// everything else share the one heap, and a run handed back whole (PROT_NONE or
// munmap) is unmapped and freed.
typedef struct { uint32_t first, count; void *src; } OcRun;
#define OC_RUNS_MAX 32768
static OcRun  *oc_runs;
static int     oc_runs_n;
static size_t  oc_peak_pages, oc_decommit_pages, oc_partial_pages;
extern void *page_alloc(size_t);          /* alloc_wrap.c */
extern void  page_free(void *);

#include "oc_spare.h"
int bp_spare_blocks = 1;                  /* config.txt: spare_blocks */
static Thread g_spare_thread;
static int    g_spare_ready;              /* 1: the clearing thread runs, -1: it could not start */
static void spare_main(void *unused) {
  (void)unused;
  mutexLock(&g_mmap_lock);
  for (;;) spare_clear_one(oc_base, &g_mmap_lock);
}
static void spare_start(void) {           /* not on core 0: the engine's main thread is there */
  g_spare_ready = -1;
  if (R_FAILED(threadCreate(&g_spare_thread, spare_main, NULL, NULL, 0x4000, 0x2C, 2))) return;
  if (R_FAILED(threadStart(&g_spare_thread))) { threadClose(&g_spare_thread); return; }
  g_spare_ready = 1;
}
/* Validate the full span before touching a single page. 2 marks a foreign mapping. */
static int oc_valid_locked(void *addr, size_t len, int holes) {
  size_t off = (uintptr_t)addr - (uintptr_t)oc_base;
  if (!len || off % MMAP_PAGE || off >= oc_pages * MMAP_PAGE || len > oc_pages * MMAP_PAGE - off) return 0;
  for (size_t i = off / MMAP_PAGE; i <= (off + len - 1) / MMAP_PAGE; i++)
    if (oc_used[i] == 2 || (!holes && oc_used[i] != 1)) return 0;
  return 1;
}

static int oc_decommit_locked(void *addr, size_t len);
static int spare_unmap_locked(size_t first, size_t end) {
  Spare s; int rc = 0;
  while (spare_pop(&g_mmap_lock, first, end, &s)) rc |= oc_decommit_locked(oc_base + s.first * MMAP_PAGE, s.count * MMAP_PAGE);
  return rc;
}
static int oc_commit_locked(void *addr, size_t len) {
  if ((uint8_t *)addr < oc_base) return 0;
  size_t first = ((uint8_t *)addr - oc_base) / MMAP_PAGE;
  size_t cnt   = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  if (first >= oc_pages) return 0;
  if (first + cnt > oc_pages) cnt = oc_pages - first;
  if (!oc_runs) oc_runs = calloc(OC_RUNS_MAX, sizeof *oc_runs);
  Spare s;
  while (spare_pop(&g_mmap_lock, first, first + cnt, &s)) {
    if (s.first != first || s.count != cnt) { oc_decommit_locked(oc_base + s.first * MMAP_PAGE, s.count * MMAP_PAGE); continue; }
    if (s.state == SPARE_DIRTY) memset(addr, 0, cnt * MMAP_PAGE);
    if (++g_spare_used == 100 || !(g_spare_used % 10000)) debugPrintf("[oc] spare blocks: %u kept, %u used again, now %zu KB\n", g_spare_kept, g_spare_used, cnt * MMAP_PAGE >> 10);
  }
  size_t i = 0;
  while (i < cnt) {
    if (oc_committed[first + i]) { i++; continue; }
    size_t run = 0;
    while (i + run < cnt && !oc_committed[first + i + run]) run++;
    void *dst = oc_base + (first + i) * MMAP_PAGE;
    void *src = NULL;                                       /* no hole that long: in pieces, down to 1 MB */
    while (oc_runs && oc_runs_n < OC_RUNS_MAX && !(src = page_alloc(run * MMAP_PAGE)) && run > 256) run = (run / 2 + 15) & ~(size_t)15;
    if (!src && (g_spare[0].state || g_spare[1].state)) { spare_unmap_locked(0, oc_pages); continue; }   /* the spares go first */
    if (!src) {
      debugPrintf("[oc] OUT OF MEMORY committing %zu KB (live %zu MB in %d runs)\n",
                  run * MMAP_PAGE >> 10, (oc_live_pages * MMAP_PAGE) >> 20, oc_runs_n);
      return -1;
    }
    memset(src, 0, run * MMAP_PAGE);   // freshly committed anon must read as zero
    Result rc = svcMapProcessCodeMemory(nx_process_handle(), (u64)(uintptr_t)dst, (u64)(uintptr_t)src, (u64)run * MMAP_PAGE);
    if (R_SUCCEEDED(rc)) {
      rc = svcSetProcessMemoryPermission(nx_process_handle(), (u64)(uintptr_t)dst, (u64)run * MMAP_PAGE, Perm_Rw);
      if (R_FAILED(rc)) {
        Result undo = svcUnmapProcessCodeMemory(nx_process_handle(), (u64)(uintptr_t)dst, (u64)(uintptr_t)src, (u64)run * MMAP_PAGE);
        if (R_FAILED(undo)) {
          /* The heap source is still borrowed. Quarantine both ends. */
          memset(oc_used + first + i, 2, run);
          debugPrintf("[oc] permission FAIL %x rollback FAIL %x dst=%p src=%p pages=%zu\n", rc, undo, dst, src, run);
          return -1;
        }
      }
    }
    if (R_FAILED(rc)) {
      debugPrintf("[oc] commit FAIL dst=%p run=%zu rc=0x%x\n", dst, run, rc);
      page_free(src);
      return -1;
    }
    oc_runs[oc_runs_n].first = (uint32_t)(first + i); oc_runs[oc_runs_n].count = (uint32_t)run; oc_runs[oc_runs_n].src = src;
    oc_runs_n++;
    for (size_t k = 0; k < run; k++) oc_committed[first + i + k] = 1;
    oc_live_pages += run;
    if (oc_live_pages > oc_peak_pages) oc_peak_pages = oc_live_pages;
    i += run;
  }
  return 0;
}

// Give back the committed runs that lie wholly inside [addr,len). A run only
// partly covered stays (the engine may still use the rest of it); counted.
static int oc_decommit_locked(void *addr, size_t len) {
  if (!oc_runs) return 0;
  int failed = 0;
  const size_t first = ((uint8_t *)addr - oc_base) / MMAP_PAGE;
  const size_t end   = first + (len + MMAP_PAGE - 1) / MMAP_PAGE;
  for (int r = 0; r < oc_runs_n; ) {
    OcRun *o = &oc_runs[r];
    const size_t rs = o->first, re = rs + o->count;
    if (re <= first || rs >= end) { r++; continue; }
    if (rs < first || re > end) {
      const size_t lo = rs > first ? rs : first, hi = re < end ? re : end;
      /* A sequence of partial munmaps can eventually release a whole run.
       * State 3 is logically gone but still backed by this run. */
      size_t k = rs;
      while (k < re && ((k >= lo && k < hi) || oc_used[k] == 3)) k++;
      if (k < re) { oc_partial_pages += hi - lo; r++; continue; }
    }
    void *dst = oc_base + rs * MMAP_PAGE;
    Result rc = svcUnmapProcessCodeMemory(nx_process_handle(), (u64)(uintptr_t)dst, (u64)(uintptr_t)o->src, (u64)o->count * MMAP_PAGE);
    if (R_FAILED(rc)) { debugPrintf("[oc] decommit FAIL dst=%p rc=0x%x\n", dst, rc); failed = -1; r++; continue; }
    page_free(o->src);
    for (size_t k = rs; k < re; k++) {
      oc_committed[k] = 0;
      if (oc_used[k] == 3) oc_used[k] = 0;
    }
    oc_live_pages -= o->count; oc_decommit_pages += o->count;
    *o = oc_runs[--oc_runs_n];        // unordered remove; re-examine this slot
  }
  return failed;
}

// PROT_NONE: a block that is exactly one run may stay as a spare (oc_spare.h).
static int oc_giveback_locked(void *addr, size_t len) {
  const size_t first = ((uint8_t *)addr - oc_base) / MMAP_PAGE, cnt = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  if (bp_spare_blocks && cnt >= SPARE_MIN && !g_spare_ready) spare_start();
  if (bp_spare_blocks && cnt >= SPARE_MIN && g_spare_ready > 0)
    for (int r = 0; r < oc_runs_n; r++)
      if (oc_runs[r].first == first && oc_runs[r].count == cnt) {
        Spare out;
        if (!spare_keep(first, cnt, &out)) break;
        return out.count ? oc_decommit_locked(oc_base + out.first * MMAP_PAGE, out.count * MMAP_PAGE) : 0;
      }
  return spare_unmap_locked(first, first + cnt) | oc_decommit_locked(addr, len);
}

void bp_oc_stats(size_t *live_mb, size_t *peak_mb, size_t *given_back_mb, size_t *partial_mb, int *runs) {
  *live_mb = (oc_live_pages * MMAP_PAGE) >> 20; *peak_mb = (oc_peak_pages * MMAP_PAGE) >> 20;
  *given_back_mb = (oc_decommit_pages * MMAP_PAGE) >> 20; *partial_mb = (oc_partial_pages * MMAP_PAGE) >> 20;
  *runs = oc_runs_n;
}

// munmap of an OC range: committed runs wholly inside go back to the heap, and
// the address space of every page no longer committed is reusable.
static int oc_free_locked(void *addr, size_t len) {
  if (!oc_valid_locked(addr, len, 1)) return -1;
  const size_t at = ((uint8_t *)addr - oc_base) / MMAP_PAGE;
  int rc = spare_unmap_locked(at, at + (len + MMAP_PAGE - 1) / MMAP_PAGE) | oc_decommit_locked(addr, len);
  size_t first = ((uint8_t *)addr - oc_base) / MMAP_PAGE;
  size_t cnt   = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  for (size_t i = 0; i < cnt; i++)
    if (!oc_committed[first + i]) oc_used[first + i] = 0;
    else if (!rc) oc_used[first + i] = 3;
  return rc;
}

// caller holds g_mmap_lock
static void mmap_arena_init_locked(void) {
  if (mmap_arena) return;
  uint8_t *base; size_t usable;
  if (g_mmap_arena_base) {
    base   = (uint8_t *)g_mmap_arena_base;   // dedicated, already 256MB-aligned
    usable = g_mmap_arena_size;
  } else {
    // fallback (small heap / applet): memalign a modest arena (< 2GB newlib limit)
    /* Ask the allocator for the big alignment directly: dlmalloc's memalign
     * returns the leading slack to the heap, where the old memalign(4 KB) +
     * manual align-up left up to MMAP_BIG_ALIGN (64 MB) dead inside the chunk.
     * The heap was at 2079 MB in use with 58 MB free before the game had
     * loaded a level; every megabyte here is one Unity gets back. Falls back
     * to the old path if the allocator cannot do the alignment. */
    usable = (size_t)bp_mmap_arena_mb * 1024 * 1024;
    uint8_t *raw = memalign(MMAP_BIG_ALIGN, usable);
    if (raw) base = raw;
    else {
      const size_t want = usable + MMAP_BIG_ALIGN;
      raw = memalign(MMAP_PAGE, want);
      if (!raw) fatal_error("mmap arena alloc (%u MB) failed", (unsigned)(want >> 20));
      base = (uint8_t *)(((uintptr_t)raw + (MMAP_BIG_ALIGN - 1)) & ~(MMAP_BIG_ALIGN - 1));
    }
  }
  size_t pages  = usable / MMAP_PAGE;
  uint8_t *used = (uint8_t *)calloc(pages, 1);
  if (!used) fatal_error("mmap bitmap alloc failed");
  if (g_overcommit) {
    mmap_committed = (uint8_t *)calloc(pages, 1);
    if (!mmap_committed) fatal_error("mmap commit-bitmap alloc failed");
  }
  mmap_usable = usable; mmap_pages = pages; mmap_used = used;
  mmap_arena  = base;   // publish last (alloc/free key off this)
  if (TRACE_MMAP) debugPrintf("[mmap] arena: %u MB %s at %p\n", (unsigned)(usable >> 20),
              g_overcommit ? "virtual (alias, on-demand commit)" : "256MB-aligned heap-backed",
              base);
}

// caller holds g_mmap_lock.
// Returns the mapped base and writes the number of bytes ACTUALLY reserved
// (in-arena) to *got. For big alignment over-maps (Unity reserves block+align,
// then munmaps the unaligned head/tail), the request is much larger than the
// ~256MB block Unity actually keeps. Normally we reserve the whole over-map and
// let the tail-munmap give it back. But for the LAST 256MB slot the full over-map
// runs past the arena end, so a plain "need contiguous pages" search fails even
// though the kept block fits. In that case we reserve only [slot, arena_end) -- the
// kept block lives there; Unity's tail-munmap targets addresses beyond our arena
// and is a harmless no-op. This removes the transient peak so each block costs
// exactly its 256MB slot (floor(arena/256MB) blocks fit, no 2x headroom needed).
static void *mmap_arena_alloc_locked(size_t len, size_t *got) {
  size_t need = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  if (!need) need = 1;
  if (len >= MMAP_BIG_THRESH) {
    const size_t step = MMAP_BIG_ALIGN / MMAP_PAGE;   // 256MB in pages
    size_t kept = need > step ? need - step : need;   // pages Unity actually keeps
    // pass 1: full over-map fits within the arena (normal case for all but the last slot)
    for (size_t i = 0; i + need <= mmap_pages; i += step) {
      size_t run = 0;
      while (run < need && !mmap_used[i + run]) run++;
      if (run == need) {
        for (size_t k = 0; k < need; k++) mmap_used[i + k] = 1;
        *got = need * MMAP_PAGE;
        return mmap_arena + i * MMAP_PAGE;
      }
    }
    // pass 2: tail slot -- the over-map would spill past the arena end, but the kept
    // block fits in [slot, arena_end). Reserve only that; the spill is trimmed away.
    for (size_t i = 0; i < mmap_pages; i += step) {
      if (i + need <= mmap_pages) continue;          // handled by pass 1
      size_t avail = mmap_pages - i;
      if (avail < kept) continue;                    // kept block wouldn't fit
      size_t run = 0;
      while (run < avail && !mmap_used[i + run]) run++;
      if (run == avail) {
        for (size_t k = 0; k < avail; k++) mmap_used[i + k] = 1;
        *got = avail * MMAP_PAGE;                     // only the in-arena portion
        return mmap_arena + i * MMAP_PAGE;
      }
    }
  } else {
    for (size_t i = 0; i + need <= mmap_pages; ) {
      size_t run = 0;
      while (run < need && !mmap_used[i + run]) run++;
      if (run == need) {
        for (size_t k = 0; k < need; k++) mmap_used[i + k] = 1;
        *got = need * MMAP_PAGE;
        return mmap_arena + i * MMAP_PAGE;
      }
      i += run + 1;
    }
  }
  *got = 0;
  return NULL;
}

/* Does Unity ever give arena space back? "now" has equalled "peak" in every
 * [mem] sample ever taken, which means the arena only ever grows. Either Unity
 * does not munmap these maps, or munmap is not reaching here. Counting both
 * separates those two, and they need completely different fixes. */
static size_t g_arena_freed_b; static unsigned g_arena_free_n, g_munmap_n;
void bp_munmap_stats(size_t *freed, unsigned *arena_calls, unsigned *all_calls) {
  if (freed)       *freed       = g_arena_freed_b;
  if (arena_calls) *arena_calls = g_arena_free_n;
  if (all_calls)   *all_calls   = g_munmap_n;
}
static void mmap_arena_free(void *addr, size_t len) {
  if (!mmap_arena || (uint8_t *)addr < mmap_arena) return;
  size_t off = (uint8_t *)addr - mmap_arena;
  if (off >= mmap_usable) return;
  size_t first = off / MMAP_PAGE;
  size_t cnt   = (len + MMAP_PAGE - 1) / MMAP_PAGE;
  mutexLock(&g_mmap_lock);
  g_arena_freed_b += len; g_arena_free_n++;       /* under the lock: were racy */
  for (size_t k = 0; k < cnt && first + k < mmap_pages; k++)
    mmap_used[first + k] = 0;
  mutexUnlock(&g_mmap_lock);
}

// Stopgap: when the 256MB-block arena is exhausted by Unity's 9 pools, small
// (sub-threshold) il2cpp/GC mmaps still need to land somewhere. Serve them from
// newlib's free heap via memalign and track each so munmap can free it. This is
// not real overcommit (it consumes physical newlib heap), but it unblocks the
// sub-1MB il2cpp allocations that were failing and surfaces il2cpp's true mmap
// appetite in the log to size the proper fix.
#define MMAP_FALLBACK_MAX 4096
/* Each spilled map remembers which byte ranges Unity has already unmapped
 * (offsets from ptr, sorted, merged). See mmap_fallback_free(). nrel < 0 means
 * the pattern got too fragmented to track, so the chunk is simply kept whole --
 * the old, safe behaviour. */
#define FB_IV 4
/* Return a released tail to the allocator at once, instead of when the whole
 * map has been given back. Saves ~64 MB per long-lived spill. The cost: once
 * returned, that range cannot be MAP_FIXED back, and the GC aborts if a fixed
 * remap is refused. Nothing that trims a tail remaps it -- Unity never does,
 * and the GC unmaps by remapping PROT_NONE and never calls munmap -- and a
 * refusal is logged ("MAP_FIXED ... is not memory this shim owns"). If that
 * line ever appears, set this to 0: interval tracking alone still fixes the
 * leak, it just holds the tail until the block is released. */
#define FB_SHRINK_TAILS 1
typedef struct { uint32_t lo, hi; } FbRange;
static struct { void *ptr; size_t len; int nrel; FbRange rel[FB_IV]; } g_fb[MMAP_FALLBACK_MAX];
static int   g_fb_n = 0;
static size_t g_fb_bytes = 0;
static size_t g_arena_peak_pages;   /* high-water mark of reserved arena pages */

/* UNITY'S COMMIT RATIO -- the one number nobody has measured.
 *
 * Every big map Unity asks for is PROT_NONE: address space it reserves and may
 * never touch. It commits pieces later with mprotect(RW). On Horizon there is
 * no reserve-without-commit, so the arena hands back real memory for all of it.
 * If Unity only ever writes to a fraction, the rest is dead weight -- and the
 * overcommit machinery in this file (oc_arena_init, arena_commit_locked,
 * svcMapPhysicalMemory) exists to reclaim exactly that, but has never been
 * armed because nobody knew whether the gap was 50 MB or 500.
 *
 * These count bytes mprotect()ed to RW versus back to PROT_NONE inside the
 * arena, so rw - none is Unity's live committed footprint. Reported on the
 * [mem] line next to the arena's reservation. */
static size_t rw_b = 0, none_b = 0;
static unsigned rw_n = 0, none_n = 0, oth_n = 0;
void bp_mmap_commit_stats(size_t *committed, size_t *decommitted, unsigned *n) {
  if (committed)   *committed   = rw_b;
  if (decommitted) *decommitted = none_b;
  if (n)           *n           = rw_n + none_n;
}
static size_t g_fb_leaked;          /* held by refused partial munmaps -- see mmap_fallback_free */
/* For the [mem] breakdown: what the mmap arena and the fallback path hold. */
void bp_mmap_stats(size_t *arena_reserved, size_t *arena_used, size_t *arena_peak, size_t *fallback) {
  size_t used = 0;
  if (mmap_used) for (size_t i = 0; i < mmap_pages; i++) used += mmap_used[i] ? 1 : 0;
  if (used > g_arena_peak_pages) g_arena_peak_pages = used;
  if (arena_reserved) *arena_reserved = mmap_pages * MMAP_PAGE;
  if (arena_used)     *arena_used     = used * MMAP_PAGE;
  if (arena_peak)     *arena_peak     = g_arena_peak_pages * MMAP_PAGE;
  if (fallback)       *fallback       = g_fb_bytes;
}
static Mutex g_fb_lock;
int mmap_locks_held_by(uint32_t handle) {
  return (*(volatile uint32_t *)&g_mmap_lock & ~0x40000000u) == handle || (*(volatile uint32_t *)&g_fb_lock & ~0x40000000u) == handle;
}

static void *mmap_fallback(size_t length, int flags, int fd, long offset) {
  /* Big anonymous reservations are Unity Dynamic-Heap pools: its allocator masks
   * pointers down to a large-aligned pool base to derive block indices, so a
   * 4KB-aligned block makes that math walk off into unmapped memory (the
   * libunity+0xdce75c Data Abort). Hand big anon maps a MMAP_BIG_ALIGN-aligned
   * base so the index math lands correctly even out here in the newlib overflow. */
  size_t align = (length >= MMAP_BIG_THRESH && (flags & BIONIC_MAP_ANONYMOUS))
                   ? MMAP_BIG_ALIGN : MMAP_PAGE;
  void *q = memalign(align, length);
  if (!q) return NULL;
  long got = 0;
  if (flags & BIONIC_MAP_ANONYMOUS) {
    memset(q, 0, length);
  } else {
    if (fd >= 0) {
      long cur = lseek(fd, 0, SEEK_CUR);
      if (lseek(fd, offset, SEEK_SET) >= 0)
        while ((size_t)got < length) { long r = read(fd, (char *)q + got, length - got); if (r <= 0) break; got += r; }
      if (cur >= 0) lseek(fd, cur, SEEK_SET);
    }
    if ((size_t)got < length) memset((char *)q + got, 0, length - got);
  }
  mutexLock(&g_fb_lock);
  int tracked = 0;
  if (g_fb_n < MMAP_FALLBACK_MAX) { g_fb[g_fb_n].ptr = q; g_fb[g_fb_n].len = length; g_fb[g_fb_n].nrel = 0; g_fb_n++; g_fb_bytes += length; tracked = 1; }
  const size_t total = g_fb_bytes;
  mutexUnlock(&g_fb_lock);
  /* An untracked map can never be freed: munmap finds it in neither the
   * registry nor the arena and does nothing. The old code handed it out anyway,
   * silently, and left it out of the [mem] fallback figure. Refuse instead --
   * an honest ENOMEM beats a leak nobody can see. */
  if (!tracked) {
    free(q);
    static int told;
    if (!told) { told = 1;
      debugPrintf("[mmap] fallback registry full (%d entries) -- refusing rather than "
                  "leaking an untracked %zu KB map\n", MMAP_FALLBACK_MAX, length >> 10); }
    return NULL;
  }
  if (TRACE_MMAP) debugPrintf("[mmap] fallback %u KB -> %p  anon=%d fd=%d off=0x%lx got=%ld (total %u MB)\n",
              (unsigned)(length >> 10), q, !!(flags & BIONIC_MAP_ANONYMOUS), fd, offset, got,
              (unsigned)(total >> 20));
  return q;
}

// returns 1 and frees if addr was a fallback allocation
/* Record [lo, hi) as given back. Returns 1 once the whole chunk is covered.
 * Touching ranges merge, so a head trim plus a tail trim plus the release of
 * the kept block in the middle collapse to [0, len). Called under g_fb_lock. */
static int fb_add_release(int i, size_t lo, size_t hi) {
  if (g_fb[i].nrel < 0) return 0;
  if (g_fb[i].len > UINT32_MAX || hi <= lo) { g_fb[i].nrel = -1; return 0; }
  uint64_t L = lo, H = hi;
  FbRange out[FB_IV + 1]; int m = 0, placed = 0;
  for (int k = 0; k < g_fb[i].nrel; k++) {
    const FbRange r = g_fb[i].rel[k];
    if (r.hi < L)            out[m++] = r;                 /* wholly before */
    else if (r.lo > H) {                                   /* wholly after  */
      if (!placed) { out[m].lo = (uint32_t)L; out[m].hi = (uint32_t)H; m++; placed = 1; }
      out[m++] = r;
    } else { if (r.lo < L) L = r.lo; if (r.hi > H) H = r.hi; }   /* overlap or touch: merge */
    if (m > FB_IV) break;
  }
  if (!placed && m <= FB_IV) { out[m].lo = (uint32_t)L; out[m].hi = (uint32_t)H; m++; }
  if (m > FB_IV) { g_fb[i].nrel = -1; return 0; }          /* too fragmented: keep whole */
  memcpy(g_fb[i].rel, out, (size_t)m * sizeof out[0]);
  g_fb[i].nrel = m;
  return m == 1 && g_fb[i].rel[0].lo == 0 && g_fb[i].rel[0].hi >= g_fb[i].len;
}
static void fb_drop(int i) {                               /* under g_fb_lock */
  free(g_fb[i].ptr);
  g_fb_bytes -= g_fb[i].len;
  g_fb[i] = g_fb[--g_fb_n];
}

/* UNMAPPING PART OF A SPILLED MAP.
 *
 * Unity reserves 128 MB - 4 KB, rounds up to the next 64 MB boundary, keeps
 * 64 MB from there and unmaps the rest; later it unmaps the 64 MB it kept. So
 * over its life every byte of a spilled map is given back -- in two or three
 * pieces, none of which is the whole map at its base.
 *
 * This used to accept only "base address, whole length". A tail trim at
 * base + 64 MB matched no entry and was ignored in silence; the release of the
 * kept block at the base was refused as "partial". Unity gave back all 128 MB
 * and the port freed none of it. On the 1.1.6 crash, Unity reserved and
 * released five in a burst at frame 1080 and they came back at 0x79c0..,
 * 0x79c8.., 0x79d0.., 0x79d8.., 0x79e0.. -- each 128 MB above the last,
 * because the previous one was never freed. That burst is what ran the heap
 * out, and the 64 MB NULL that crashed Unity was the next request.
 *
 * Refusing partial unmaps was not wrong: an earlier version freed the whole
 * chunk on one, while Unity still used the rest, and handed live memory to the
 * next malloc. So nothing here frees early. Released ranges are RECORDED, and
 * the chunk is freed only when every byte has been given back. The one
 * exception returns memory sooner without freeing anything in use: when the
 * TAIL is released and the front is not, the chunk is shrunk in place with
 * releasing whole trailing granules. Newlib spills stay until the last release. */
extern int bp_trim_granules(void *, size_t);
static int mmap_fallback_free(void *addr, size_t length) {
  uint8_t *a = (uint8_t *)addr;
  /* A zero length is an error that unmaps NOTHING (POSIX: EINVAL). This used to
   * mean "to the end": munmap(base, 0) freed the whole map (inherited), and
   * munmap(inside, 0) would have recorded [inside, end) as released -- and the
   * tail shrink would then have handed memory Unity still holds back to the
   * allocator. Found in the audit of 1.1.7, before it ever ran. */
  if (!length) return 0;
  /* A range that runs off the top of the address space is also EINVAL and
   * unmaps nothing. Clamping it to the end of the map instead would release
   * bytes the caller never asked to release. */
  if (length > UINTPTR_MAX - (uintptr_t)addr) return 0;
  mutexLock(&g_fb_lock);
  for (int i = 0; i < g_fb_n; i++) {
    uint8_t *p = (uint8_t *)g_fb[i].ptr;
    const size_t n = g_fb[i].len;
    if (a < p || a >= p + n) continue;
    if (a == p && length >= n) {                           /* the whole map at once */
      fb_drop(i);
      mutexUnlock(&g_fb_lock);
      return 1;
    }
    const size_t lo = (size_t)(a - p);
    const size_t hi = (length > n - lo) ? n : lo + length;   /* no wrap on a huge length */
    if (fb_add_release(i, lo, hi)) {                       /* last piece given back */
      fb_drop(i);
      mutexUnlock(&g_fb_lock);
      static unsigned told;
      if (told < 4) { told++;
        debugPrintf("[mmap] spilled map %p fully given back in pieces -- freed %zu MB\n",
                    (void *)p, n >> 20); }
      return 1;
    }
    /* Tail given back while the front is still in use: return it now. */
    size_t shrunk = 0;
    if (FB_SHRINK_TAILS && g_fb[i].nrel > 0) {
      const FbRange last = g_fb[i].rel[g_fb[i].nrel - 1];
      if (last.hi >= n && last.lo > 0 && bp_trim_granules(p, last.lo)) {
        shrunk = n - last.lo;
        g_fb[i].len = last.lo;
        g_fb[i].nrel--;
        g_fb_bytes -= shrunk;
      }
    }
    mutexUnlock(&g_fb_lock);
    if (shrunk) {
      static unsigned told2;
      if (told2 < 4) { told2++;
        debugPrintf("[mmap] tail of spilled map %p given back -- shrunk in place, %zu MB "
                    "returned now\n", (void *)p, shrunk >> 20); }
    }
    return 1;
  }
  mutexUnlock(&g_fb_lock);
  return 0;
}

size_t bp_mmap_leaked(void) {          /* given back by Unity, not yet freed */
  size_t held = 0;
  mutexLock(&g_fb_lock);
  for (int i = 0; i < g_fb_n; i++)
    for (int k = 0; k < g_fb[i].nrel; k++) held += g_fb[i].rel[k].hi - g_fb[i].rel[k].lo;
  mutexUnlock(&g_fb_lock);
  (void)g_fb_leaked;
  return held;
}

// ---- read-only file-map dedup cache ---------------------------------------
// il2cpp builds a stack trace for every thrown managed exception (even caught
// ones -- GPG login retries, etc.), and the symbolizer mmaps libil2cpp.so
// (~40MB) + libunity.so (~25MB) read-only EACH TIME, never munmapping. Over a
// play session that is dozens of fresh copies (~1.4GB) that exhaust newlib ->
// the "arena FULL / out of RAM" self-exit. Dedup: hand back one shared, pinned
// buffer per (file inode, offset, length). Safe -- these maps are read-only.
#define MAPC_N 24
static struct { uint64_t ino; long off; size_t len; void *ptr; } g_mapc[MAPC_N];
static int g_mapc_n = 0;
static void *mapcache_get(uint64_t ino, long off, size_t len) {
  void *r = NULL;
  mutexLock(&g_fb_lock);
  for (int i = 0; i < g_mapc_n; i++)
    if (g_mapc[i].ino == ino && g_mapc[i].off == off && g_mapc[i].len == len) { r = g_mapc[i].ptr; break; }
  mutexUnlock(&g_fb_lock);
  return r;
}
static void mapcache_put(uint64_t ino, long off, size_t len, void *ptr) {
  mutexLock(&g_fb_lock);
  /* Pin ONLY if it can actually be cached. This used to drop the pointer from
   * the fallback list first and check for room second -- so with the cache
   * full (MAPC_N entries) the map was neither freeable by munmap nor findable
   * by mapcache_get: leaked for the life of the process, on every read-only
   * file map past the 24th. Left in the fallback list it stays freeable. */
  if (g_mapc_n < MAPC_N) {
    for (int i = 0; i < g_fb_n; i++)
      if (g_fb[i].ptr == ptr) { g_fb_bytes -= g_fb[i].len; g_fb[i] = g_fb[--g_fb_n]; break; }
    g_mapc[g_mapc_n].ino = ino; g_mapc[g_mapc_n].off = off;
    g_mapc[g_mapc_n].len = len; g_mapc[g_mapc_n].ptr = ptr; g_mapc_n++;
  }
  mutexUnlock(&g_fb_lock);
}

#define BIONIC_MAP_FIXED 0x10
/* Anonymous MAP_FIXED over memory this shim handed out: replace the pages IN
 * PLACE and return the same address, as Linux does. Boehm's GC_unmap returns
 * idle heap to the OS with exactly
 *     mmap(start, len, PROT_NONE, MAP_PRIVATE|MAP_FIXED|MAP_ANONYMOUS, -1, 0)
 * and ABORTS unless it gets `start` back ("mmap(PROT_NONE) failed"). This shim
 * used to ignore addr, return fresh memory elsewhere (leaking it) and the
 * collector aborted -- the fifth hardware run, frame il2cpp+0x7d3b3c. Boehm then
 * re-enables such pages with mprotect(RW), which mprotect_fake already commits.
 * Contents need not survive (Linux zero-fills), and the collector clears what it
 * hands out, so PROT_NONE releases physical and RW commits + zeroes. */
static void *mmap_fixed_anon(void *addr, size_t len, int prot) {
  uint8_t *a = (uint8_t *)addr;
  /* mmap_arena / mmap_usable, NOT g_mmap_arena_base. That symbol is set to NULL
   * in main.c and never assigned -- it is the hook for a dedicated arena that
   * __libnx_initheap does not provide -- so this test was ALWAYS FALSE and the
   * branch below was dead. Boehm's MAP_FIXED remaps inside the arena therefore
   * fell through to the ownership check and were refused, and the comment above
   * records what Boehm does when it does not get `start` back: it aborts. */
  const int in_arena = mmap_arena && a >= mmap_arena &&
                       a + len <= mmap_arena + mmap_usable;
  if (in_arena) {
    if (prot == BIONIC_PROT_NONE) { if (g_overcommit) arena_decommit_range(addr, len); }
    else { if (g_overcommit) arena_commit_range(addr, len); memset(addr, 0, len); }
    return addr;
  }
  if (oc_contains(addr)) {
    mutexLock(&g_mmap_lock);
    int rc = -1;
    if (oc_valid_locked(addr, len, 0)) {
      rc = prot == BIONIC_PROT_NONE ? oc_giveback_locked(addr, len) : oc_commit_locked(addr, len);
      if (!rc && prot != BIONIC_PROT_NONE) memset(addr, 0, len);
    }
    mutexUnlock(&g_mmap_lock);
    return rc ? NULL : addr;
  }
  /* newlib-fallback allocations: ONLY ranges this shim actually handed out.
   *
   * This used to accept any address whose pages were mapped RW -- which is the
   * entire newlib heap, every RAM-cache blob included -- and memset it to zero.
   * The comment above it said "fallback allocations"; the check said "anything
   * writable". Consult the fallback list and the map cache instead, and refuse
   * the rest. A refusal is logged with the address so a caller that believed
   * it owned that memory shows up as exactly that. */
  { int owned = 0;
    mutexLock(&g_fb_lock);
    for (int i = 0; i < g_fb_n && !owned; i++)
      if (a >= (uint8_t *)g_fb[i].ptr && a + len <= (uint8_t *)g_fb[i].ptr + g_fb[i].len) {
        owned = 1;
        /* A fixed remap makes its range LIVE again. If part of it had been
         * unmapped earlier, the release record for this spill is now wrong, and
         * trusting it would free the chunk while this range is in use. Stop
         * tracking it piecewise: it goes back to the old rule, freed only by a
         * whole-map unmap -- a possible leak, never a use-after-free. */
        const size_t off = (size_t)(a - (uint8_t *)g_fb[i].ptr);
        for (int k = 0; k < g_fb[i].nrel; k++)
          if (g_fb[i].rel[k].lo < off + len && off < g_fb[i].rel[k].hi) { g_fb[i].nrel = -1; break; }
      }
    for (int i = 0; i < g_mapc_n && !owned; i++)
      if (a >= (uint8_t *)g_mapc[i].ptr && a + len <= (uint8_t *)g_mapc[i].ptr + g_mapc[i].len) owned = 1;
    mutexUnlock(&g_fb_lock);
    if (owned) { if (prot != BIONIC_PROT_NONE) memset(addr, 0, len); return addr; } }
  debugPrintf("[mmap] MAP_FIXED %p len=%zu prot=0x%x is not memory this shim owns -> ENOMEM\n", addr, len, prot);
  return NULL;
}

void *mmap_fake_unguarded(void *addr, size_t length, int prot, int flags, int fd, long offset) {
  if (!length || length > SIZE_MAX - (MMAP_PAGE - 1)) { errno = EINVAL; return (void *)-1; }
  /* A file mapped at a fixed address cannot be honoured (nothing here maps
   * files), and answering with memory somewhere else leaks it: the facade asks
   * for this for the image's __TEXT, checks the address, and copies instead. */
  if ((flags & BIONIC_MAP_FIXED) && !(flags & BIONIC_MAP_ANONYMOUS)) { errno = ENOMEM; return (void *)-1; }
  if ((flags & BIONIC_MAP_FIXED) && addr && (flags & BIONIC_MAP_ANONYMOUS)) {
    static int told;
    void *r = mmap_fixed_anon(addr, length, prot);
    if (r && !told) { told = 1; debugPrintf("[mmap] MAP_FIXED in-place remap honoured (%p, %zu KB, prot=0x%x) -- GC heap unmap/remap works\n", addr, length >> 10, prot); }
    if (r) return r;
    errno = ENOMEM; return (void *)-1;
  }

  /* Only the engine's stack unwinder maps ELF files (its own 28 MB library, never unmapped); told no, it reads
   * the loaded image instead. */
  if (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0 && length >= 1 << 20) {
    char magic[4] = {0}; long cur = lseek(fd, 0, SEEK_CUR);
    if (lseek(fd, 0, SEEK_SET) == 0) (void)!read(fd, magic, 4);
    lseek(fd, cur, SEEK_SET);
    if (!memcmp(magic, "\x7f" "ELF", 4)) { errno = ENODEV; return (void *)-1; }
  }

  // Big anonymous PROT_NONE reservations -> stack-region OC arena: cheap address
  // space now, physical aliased in on the later mprotect(RW). On a full window we
  // fall through to the heap-backed arena below (no behaviour change there).
  /* Every reservation, not only the 64 MB ones: Unity 6000.3's Dynamic Heap reserves its regions as
   * 64 MB - 4 KB each (23 of them before the title screen), and heap-backed they cost real memory in full. */
  if (oc_pages && length >= OC_MIN_BYTES &&
      (flags & BIONIC_MAP_ANONYMOUS) && prot == BIONIC_PROT_NONE) {
    size_t ocres = 0;
    mutexLock(&g_mmap_lock);
    void *op = oc_alloc_locked(length, &ocres);
    mutexUnlock(&g_mmap_lock);
    if (op) {
      debugPrintf("[mmap] %u MB (prot=0x0 anon=1) -> %p  [OC reserve %u MB]\n",
                  (unsigned)(length >> 20), op, (unsigned)(ocres >> 20));
      return op;   // reserved-only; committed lazily via mprotect_fake
    }
    debugPrintf("[mmap] OC window full for %u MB -> heap-backed arena (window %zu MB)\n",
                (unsigned)(length >> 20), (size_t)oc_pages * MMAP_PAGE >> 20);
  }

  size_t reserved = 0;
  mutexLock(&g_mmap_lock);
  mmap_arena_init_locked();
  void *p = mmap_arena_alloc_locked(length, &reserved);
  mutexUnlock(&g_mmap_lock);
  /* NOT behind TRACE_MMAP any more. These are >=64 MB maps -- a handful per
   * run -- and the arena has been sized by guesswork for want of exactly this
   * line. p==NULL here means the arena could not place it and the caller is
   * about to fall back to the newlib heap, which is the fragmentation the
   * arena exists to prevent: say so loudly, because undersizing
   * mmap_arena_mb shows up here first and nowhere else. */
  if (length >= MMAP_BIG_THRESH)
    debugPrintf("[mmap] %u MB request (prot=0x%x anon=%d) -> %s%p [arena reserved %u MB]%s\n",
                (unsigned)(length >> 20), prot, !!(flags & BIONIC_MAP_ANONYMOUS),
                p ? "" : "ARENA FULL, falling back to the heap ", p,
                (unsigned)(reserved >> 20),
                p ? "" : "  *** raise mmap_arena_mb ***");
  /* A file-backed map must be contiguous and fully readable. When the arena can
   * only give a tail-overflow reservation (reserved < length) we'd read just
   * `fill` bytes and leave the tail unfilled -- silently truncating the file in
   * RAM. For global-metadata.dat that nulls out System.Object (Class::Init NULL).
   * Hand any short-reserved file map to newlib, which backs the whole length. */
  if (p && !(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0 && reserved < length) {
    /* NO outer lock: mmap_arena_free() takes g_mmap_lock itself, and libnx's
     * Mutex is not recursive. The old code locked it here first, so this branch
     * -- a file map the arena could only half-fit -- blocked forever holding the
     * lock, and every later mmap/munmap/mprotect on any thread blocked behind
     * it. A whole-game freeze with no crash report, on a rare branch: exactly
     * what "the game hangs sometimes" looks like. tools/relock.py finds these. */
    mmap_arena_free(p, length);
    if (TRACE_MMAP) debugPrintf("[mmap] file fd=%d len=%zu: arena tail-overflow (reserved=%zu) -> newlib\n",
                fd, length, reserved);
    p = NULL;
  }
  if (!p) {
    // Arena exhausted (Unity's pools fill it). Route the request to newlib's free
    // heap regardless of size -- il2cpp's resource-extraction maps can exceed 64MB,
    // and rejecting them is what NULL-derefs the engine. Only a genuinely huge map
    // (> newlib free) will fail, and we log that distinctly.
    // Read-only file maps get deduped (backtrace .so symbolication leak, see above).
    int ro_file = fd >= 0 && !(flags & BIONIC_MAP_ANONYMOUS) && !(prot & BIONIC_PROT_WRITE);
    uint64_t mino = (ro_file && fd < FD_INO_MAX) ? g_fd_ino[fd] : 0;
    if (mino) { void *hit = mapcache_get(mino, offset, length); if (hit) return hit; }
    void *q = mmap_fallback(length, flags, fd, offset);
    if (q) { if (mino) mapcache_put(mino, offset, length, q); return q; }
    if (TRACE_MMAP) debugPrintf("[mmap] arena FULL and newlib fallback FAILED for %u MB (out of RAM)\n",
                (unsigned)(length >> 20));
    errno = ENOMEM; return (void *)-1;
  }

  // Never touch beyond what we actually reserved in-arena (tail over-maps reserve
  // less than the requested length; the spill lives past the arena and is trimmed).
  size_t fill = length < reserved ? length : reserved;

  if (g_overcommit) {
    // PROT_NONE reservation: address space only, no physical -- the whole point.
    // The engine commits the sub-ranges it uses later via mprotect(RW).
    if (prot == BIONIC_PROT_NONE) return p;
    // Otherwise commit now (anon RW, file maps): svcMapPhysicalMemory zero-fills,
    // so anon needs no memset; file maps read their contents over the zeros.
    arena_commit_range(p, fill);
    if (!(flags & BIONIC_MAP_ANONYMOUS) && fd >= 0) {
      long got = 0, cur = lseek(fd, 0, SEEK_CUR);
      if (lseek(fd, offset, SEEK_SET) >= 0)
        while ((size_t)got < fill) { long r = read(fd, (char *)p + got, fill - got); if (r <= 0) break; got += r; }
      if (cur >= 0) lseek(fd, cur, SEEK_SET);
    }
    return p;
  }

  if (flags & BIONIC_MAP_ANONYMOUS) {
    memset(p, 0, fill);   // anonymous memory must read back as zero
  } else {
    // File-backed mapping: pull [offset, offset+fill) into RAM (no real mmap).
    long got = 0;
    if (fd >= 0) {
      long cur = lseek(fd, 0, SEEK_CUR);
      if (lseek(fd, offset, SEEK_SET) >= 0) {
        while ((size_t)got < fill) {
          long r = read(fd, (char *)p + got, fill - (size_t)got);
          if (r <= 0) break;
          got += r;
        }
      }
      if (cur >= 0) lseek(fd, cur, SEEK_SET);
    }
    if ((size_t)got < fill) memset((char *)p + got, 0, fill - (size_t)got);
    if (fd >= 0)
      if (TRACE_MMAP) debugPrintf("[mmap] file map fd=%d len=%zu reserved=%zu fill=%zu got=%ld%s\n",
                  fd, length, reserved, fill, got,
                  ((size_t)got < length) ? "  *** TRUNCATED ***" : "");
  }
  return p;
}
void * mmap_fake(void *addr, size_t length, int prot, int flags, int fd, long offset) {
  if (!fdg_enter(fd)) return (void *)-1;
  void * r = mmap_fake_unguarded(addr, length, prot, flags, fd, offset);
  if (TRACE_MAPS && length >= 256 * 1024)
    debugPrintf("[maps] +%zu KB prot %x flags %x fd %d off %lx -> %p from %p\n", length >> 10, prot, flags, fd, offset, r, __builtin_return_address(0));
  fdg_leave(fd);
  return r;
}

int munmap_fake(void *addr, size_t length) {
  if (!length || length > SIZE_MAX - (MMAP_PAGE - 1)) { errno = EINVAL; return -1; }
  g_munmap_n++;
  if (TRACE_MAPS && length >= 256 * 1024) debugPrintf("[maps] -%zu KB %p\n", length >> 10, addr);
  if (mmap_fallback_free(addr, length)) return 0;   // newlib fallback allocation
  if (oc_contains(addr)) {                   // stack-region OC reservation
    mutexLock(&g_mmap_lock);
    int rc = oc_free_locked(addr, length);
    mutexUnlock(&g_mmap_lock);
    if (rc) errno = ENOMEM;
    return rc;
  }
  arena_decommit_range(addr, length);       // reclaim physical (overcommit only)
  mmap_arena_free(addr, length);            // unreserve address space
  return 0;
}

// In overcommit mode mprotect drives commit/decommit: RW/R commits physical at
// the alias address, PROT_NONE decommits it (safe -- reuse re-mprotects to RW).
// In heap-backed mode the arena is always RW so this is a no-op.
int mprotect_fake(void *addr, size_t len, int prot) {
  /* Diagnostic (fires even heap-backed): measure Unity's commit pattern so we can
   * confirm it commits PROT_NONE reservations via mprotect(RW) and size the
   * overcommit commit-pool. Tracks cumulative RW-commit vs PROT_NONE-decommit
   * bytes that fall inside the mmap arena (= Unity's live committed footprint). */
  {
    int in_arena = mmap_arena && (uint8_t *)addr >= mmap_arena &&
                   (uint8_t *)addr <  mmap_arena + mmap_usable;
    if (prot == BIONIC_PROT_NONE)       { none_n++; if (in_arena) none_b += len; }
    else if (prot & BIONIC_PROT_WRITE)  { rw_n++;   if (in_arena) rw_b   += len; }
    else                                  oth_n++;
    if (len >= 4u * 1024 * 1024 || ((rw_n + none_n) & 0x7F) == 0)
      if (TRACE_MMAP) debugPrintf("[mprot] addr=%p len=%zuKB prot=0x%x arena=%d | RW %u/%zuMB NONE %u/%zuMB oth %u  net=%zdMB\n",
                  addr, len >> 10, prot, in_arena, rw_n, rw_b >> 20, none_n, none_b >> 20, oth_n,
                  (ssize_t)(rw_b - none_b) >> 20);
  }
  if (oc_contains(addr)) {
    if (TRACE_MAPS) debugPrintf("[maps] commit %p %zu KB prot %x\n", addr, len >> 10, prot);
    if (prot & ~3) { errno = EACCES; return -1; }  /* never executable */
    mutexLock(&g_mmap_lock);
    int rc = -1;
    if (oc_valid_locked(addr, len, 0))
      rc = prot == BIONIC_PROT_NONE ? oc_giveback_locked(addr, len) : oc_commit_locked(addr, len);
    mutexUnlock(&g_mmap_lock);
    if (rc) errno = ENOMEM;             /* the engine handles a refused commit; it cannot handle a false yes */
    return rc;
  }
  if (!g_overcommit) return 0;
  if (prot == BIONIC_PROT_NONE) arena_decommit_range(addr, len);
  else                          arena_commit_range(addr, len);
  return 0;
}
// madvise(MADV_DONTNEED): overcommit zeroes-but-keeps (see arena_dontneed_range);
// heap-backed leaves pages as-is (always RW-backed).
int madvise_fake(void *addr, size_t len, int advice) {
  if (oc_contains(addr) && advice == BIONIC_MADV_DONTNEED) {
    mutexLock(&g_mmap_lock);
    int valid = oc_valid_locked(addr, len, 0);
    if (valid) {
      size_t first = ((uint8_t *)addr - oc_base) / MMAP_PAGE;
      for (size_t i = 0; i < len; i += MMAP_PAGE)
        if (oc_committed[first + i / MMAP_PAGE]) memset((uint8_t *)addr + i, 0, MMAP_PAGE);
    }
    mutexUnlock(&g_mmap_lock);
    if (!valid) { errno = ENOMEM; return -1; }
    return 0;
  }
  if (g_overcommit && advice == BIONIC_MADV_DONTNEED) arena_dontneed_range(addr, len);
  return 0;
}

// ---------------------------------------------------------------------------
// filesystem odds and ends
// ---------------------------------------------------------------------------

char *realpath_fake(const char *path, char *resolved) {
  if (!path) return NULL;          /* POSIX: realpath(NULL,..) is an error, not a crash */
  if (!resolved && !(resolved = malloc(0x1000))) { errno = ENOMEM; return NULL; }
  strcpy(resolved, path);
  return resolved;
}
int strerror_r_fake(int err, char *buf, size_t len) { snprintf(buf, len, "%s", strerror(err)); return 0; }
int statvfs_fake(const char *path, void *buf) { (void)path; memset(buf, 0, 0x70); return 0; }
int statfs_fake(const char *path, void *buf) { (void)path; memset(buf, 0, 0x78); return 0; }

// Synthetic /proc and /sys files. Unity reads /proc/meminfo (MemTotal) to size
// its allocator reservations and /proc/cpuinfo + /sys cpu range to count cores
// for the job system. We report ~1 GB (NOT the real ~3 GB) so the engine's big
// 256MB-block dynamic-heap reservations stay within our mmap arena -- the arena
// is the real backing and has headroom, but Unity must not try to reserve 3 GB
// of address space up front. 3 cores (homebrew gets 0-2).
static const char *synthetic_proc(const char *path) {
  if (!path) return NULL;
  if (!strcmp(path, "/proc/meminfo"))
{
      /* SDT: the facade rates the device from MemTotal (under about 3.4 GB is
       * its lowest class: half render scale). <root>/env.txt SDT_MEMTOTAL_MB
       * chooses what is reported (8192 = top class, 512 = lowest). */
      static char mi[256];
      const char *e = getenv("SDT_MEMTOTAL_MB");
      long mb = e ? atol(e) : 4096;                 /* class 1: 60 fps target, mid detail */
      if (mb < 256) mb = 4096;
      snprintf(mi, sizeof mi, "MemTotal:        %ld kB\nMemFree:         %ld kB\nMemAvailable:    %ld kB\n",
               mb * 1024, mb * 512, mb * 512);
      return mi;
    }
  if (!strcmp(path, "/proc/cpuinfo"))
    return "processor\t: 0\nprocessor\t: 1\nprocessor\t: 2\n"
           "Features\t: fp asimd aes pmull sha1 sha2 crc32\n"
           "CPU implementer\t: 0x41\nCPU architecture: 8\nCPU variant\t: 0x1\n"
           "CPU part\t: 0xd07\nCPU revision\t: 1\n";
  if (strstr(path, "cpu_capacity")) return "1024\n";
  if (strstr(path, "cpuinfo_max_freq") || strstr(path, "scaling_max_freq")) return "1785000\n";
  if (strstr(path, "cpuinfo_min_freq") || strstr(path, "scaling_min_freq")) return "1020000\n";
  if (strstr(path, "/cpu/possible") || strstr(path, "/cpu/present") || strstr(path, "/cpu/online"))
    return "0-2\n";
  if (!strncmp(path, "/proc/", 6) || !strncmp(path, "/sys/", 5)) return ""; // empty for the rest
  return NULL;
}

// a buffered fopen for the big .mvgl archives: the engine issues many small
// reads/seeks and the fsdev round-trips dominate without a large buffer.
FILE *fopen_fake(const char *path, const char *mode) {
  char _rbuf[512];
  path = asset_redirect(path, _rbuf, sizeof _rbuf);
  const char *synth = synthetic_proc(path);
  if (synth) {
    size_t n = strlen(synth);
    return fmemopen((void *)strdup(synth), n ? n : 1, "r");
  }
  const int writing = strpbrk(mode, "wa+") != NULL;
  if (writing && save_refused("writing", path)) return NULL;
  if (!writing) {
    void *data = NULL; size_t size = 0;
    if (asset_pack_read_all_path(path, &data, &size)) {
      FILE *pf = fmemopen(data, size ? size : 1, "r");
      if (pf) {
        if (TRACE_IO) debugPrintf("[io] fopen(%s,%s) -> %p [pack]\n", path, mode, (void *)pf);
        return pf;
      }
      free(data);
    }
  }
  FILE *f = fopen(path, mode);
  if (!f && writing) {            // save file: create the subdir and retry
    mkdir_parents(path);
    f = fopen(path, mode);
  }
  if (!f && !writing && strchr(mode, 'r')) {
    char alt[320];
    if (basename_fallback(path, alt, sizeof(alt)))
      f = fopen(alt, mode);
  }
  if (!f)
    return NULL;
  if (writing) mark_write_fd(fileno(f));
  if (TRACE_IO) debugPrintf("[io] fopen(%s,%s) -> %p\n", path, mode, (void *)f);
  if (strchr(mode, 'r')) {
    /* Large-sequential-read buffering.
     *
     * CHANGED FOR BOUNCEMASTERS: was keyed on ".mvgl", which is a Chaos Rings 3
     * archive extension. Bouncemasters has no .mvgl files at all, so this branch
     * never fired and every big asset read went unbuffered off the SD card.
     *
     * Bouncemasters's large sequential reads are:
     *     assets/bin/Data/data.unity3d                 67.8 MB
     *     assets/bin/Data/<name>.resource               streamed audio/texture
     *     assets/bin/Data/Managed/Metadata/global-metadata.dat   15.7 MB
     *
     * global-metadata.dat is read once at il2cpp init but it is read hard, and
     * data.unity3d is read throughout the session. */
    const char *ext = strrchr(path, '.');
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if ((ext && (strcasecmp(ext, ".unity3d")  == 0 ||
                 strcasecmp(ext, ".resource") == 0 ||
                 strcasecmp(ext, ".resS")     == 0)) ||
        strcasecmp(base, "global-metadata.dat") == 0)
      /* 1 MB, not 256 KB. data.unity3d is 67 MB and global-metadata.dat 15.7 MB,
       * read sequentially off an SD card during the load frames that measured
       * 1188 ms and 2987 ms on hardware. Larger buffers mean fewer fs IPC round
       * trips, which is the dominant cost on this path. */
      setvbuf(f, NULL, _IOFBF, 1024 * 1024);
  }
  return f;
}

// ---------------------------------------------------------------------------
// stdio over the fake bionic __sF (stdin/stdout/stderr). libc++_shared wires
// std::cout/cerr/cin to &__sF[1]/[2]/[0]; these wrappers absorb writes to those
// fake FILEs and forward everything else to newlib.
// ---------------------------------------------------------------------------

uint8_t fake_sF[3][0x100]; // referenced by imports.c (__sF / std{in,out,err})

static int is_fake_file(const void *f) {
  const uint8_t *p = f;
  const uint8_t *base = (const uint8_t *)fake_sF;
  return p >= base && p < base + sizeof(fake_sF);
}

size_t fwrite_fake(const void *ptr, size_t size, size_t n, FILE *f) {
  if (is_fake_file(f)) {
#if DEBUG_LOG
    static char buf[0x400];
    const size_t total = size * n < sizeof(buf) - 1 ? size * n : sizeof(buf) - 1;
    memcpy(buf, ptr, total); buf[total] = '\0';
    debugPrintf("stdio: %s", buf);
#endif
    return n;
  }
  const u64 t0 = armGetSystemTick();
  const size_t r = fwrite(ptr, size, n, f);
  io_note("write", t0, (long)(r * size));
  return r;
}
size_t fread_fake(void *ptr, size_t size, size_t n, FILE *f) {
  if (is_fake_file(f)) return 0;
  const u64 t0 = armGetSystemTick();
  const size_t r = fread(ptr, size, n, f);
  io_note("read", t0, (long)(r * size));
  return r;
}
int fputc_fake(int c, FILE *f) { if (is_fake_file(f)) return c; return fputc(c, f); }
int fputs_fake(const char *s, FILE *f) { if (is_fake_file(f)) { debugPrintf("stdio: %s", s); return 0; } return fputs(s, f); }
int fflush_fake(FILE *f) { if (is_fake_file(f) || f == NULL) return 0; return fflush(f); }
int fclose_fake(FILE *f) { if (is_fake_file(f)) return 0;
  int fd = fileno(f); fd_ino_clear(fd);   /* keep g_fd_ino free of stale entries: fd_close_by_path
                                             (rename_fake) closes fds by that table */
  int r = fclose(f); commit_write_fd(fd); return r; }
int ferror_fake(FILE *f) { if (is_fake_file(f)) return 0; return ferror(f); }
int feof_fake(FILE *f) { if (is_fake_file(f)) return 1; return feof(f); }
int fileno_fake(FILE *f) { if (is_fake_file(f)) return ((const uint8_t *)f - &fake_sF[0][0]) / 0x100; return fileno(f); }
int fseek_fake(FILE *f, long off, int whence) { if (is_fake_file(f)) return -1; return fseek(f, off, whence); }
long ftell_fake(FILE *f) { if (is_fake_file(f)) return -1; return ftell(f); }
int getc_fake(FILE *f) { if (is_fake_file(f)) return -1; return getc(f); }
int fgetc_fake(FILE *f) { if (is_fake_file(f)) return -1; return fgetc(f); }
char *fgets_fake(char *s, int n, FILE *f) { if (is_fake_file(f)) return NULL; return fgets(s, n, f); }
int ungetc_fake(int c, FILE *f) { if (is_fake_file(f)) return -1; return ungetc(c, f); }
void setbuf_fake(FILE *f, char *buf) { if (is_fake_file(f)) return; setbuf(f, buf); }

int fprintf_fake(FILE *f, const char *fmt, ...) {
  va_list va; va_start(va, fmt);
  int ret;
  if (is_fake_file(f)) {
#if DEBUG_LOG
    static char buf[0x400];
    ret = vsnprintf(buf, sizeof(buf), fmt, va);
    debugPrintf("stdio: %s", buf);
#else
    ret = 0;
#endif
  } else {
    ret = vfprintf(f, fmt, va);
  }
  va_end(va);
  return ret;
}
int vfprintf_fake(FILE *f, const char *fmt, va_list va) {
  if (is_fake_file(f)) {
#if DEBUG_LOG
    static char buf[0x400];
    int ret = vsnprintf(buf, sizeof(buf), fmt, va);
    debugPrintf("stdio: %s", buf);
    return ret;
#else
    return 0;
#endif
  }
  return vfprintf(f, fmt, va);
}

// ---------------------------------------------------------------------------
// fd routing: the native_app_glue command pipe lives in the fake-fd layer
// (android_native.c). Real files (small fds from open()) pass through to newlib.
// ---------------------------------------------------------------------------

long read_fake_unguarded(int fd, void *buf, size_t count) {
  if (asset_pack_fd_is(fd)) return asset_pack_read_fd(fd, buf, count);
  if (fakefd_is_fake(fd)) return fakefd_read(fd, buf, count);
  /* fsdev can return fewer bytes than requested for a large read; il2cpp's
   * global-metadata.dat loader (and others) assume a single read() fills the
   * buffer. Loop until `count` is satisfied or we hit EOF/error so the metadata
   * is never silently truncated (a short read leaves System.Object et al.
   * unresolvable -> Class::Init(NULL)). */
  if (fd >= 0 && fd < FD_INO_MAX && g_fd_ino[fd] && (g_fd_ino[fd] == path_ino("/dev/urandom") || g_fd_ino[fd] == path_ino("/dev/random"))) { randomGet(buf, count); return (long)count; }
  size_t total = 0;
  while (total < count) {
    long r = read(fd, (char *)buf + total, count - total);
    if (r < 0) { if (total) break; return -1; }
    if (r == 0) break; /* EOF */
    total += (size_t)r;
  }
  if (count >= (1u << 20))
    if (TRACE_IO) debugPrintf("[io] read(fd=%d, %zu) -> %zu%s\n", fd, count, total,
                total < count ? "  *** SHORT READ ***" : "");
  return (long)total;
}
/* A caller that takes "end of file" for "try again" reads the card thousands of times a second: name it, once. */
static void read_nothing(int fd, size_t count) {
  static _Atomic int n[FD_INO_MAX];
  if (fd < 0 || fd >= FD_INO_MAX || !count || n[fd]++ != 1000) return;
  char at[600]; int len = 0;
  uintptr_t *fp = __builtin_frame_address(0);
  for (int i = 0; i < 12 && fp && !((uintptr_t)fp & 7) && fp[0] > (uintptr_t)fp && fp[0] - (uintptr_t)fp < (1u << 20); i++, fp = (uintptr_t *)fp[0]) {
    so_module *m = so_find_module_by_addr((void *)fp[1]);
    len += snprintf(at + len, sizeof at - len, " %s+0x%lx", m ? m->name : "?", (unsigned long)(m ? fp[1] - (uintptr_t)m->load_virtbase : fp[1]));
  }
  debugPrintf("[io] *** 1000 empty reads of fd %d (%zu bytes wanted, file %lx, thread %s):%s\n", fd, count, (unsigned long)g_fd_ino[fd], diag_name_for_handle(threadGetCurHandle()), at);
}
long read_fake(int fd, void *buf, size_t count) {
  if (!fdg_enter(fd)) return -1;
  const u64 t0 = armGetSystemTick();
  long r = read_fake_unguarded(fd, buf, count);
  if (!fakefd_is_fake(fd)) io_note("read", t0, r);
  if (r == 0) read_nothing(fd, count);
  fdg_leave(fd);
  return r;
}
long write_fake_unguarded(int fd, const void *buf, size_t count) {
  if (fakefd_is_fake(fd)) return fakefd_write(fd, buf, count);
  /* stdout/stderr go nowhere on Switch. Boehm writes its ABORT text to stderr
   * just before calling abort(), and the fifth run's GC abort left no message
   * at all -- it had to be recovered from disassembly. Mirror them into
   * debug.log (bounded), and still report the bytes as written. */
  if ((fd == 1 || fd == 2) && buf && count) {
    const char *s = (const char *)buf;
    int n = count > 600 ? 600 : (int)count;
    debugPrintf("[%s] %.*s%s", fd == 2 ? "stderr" : "stdout", n, s, s[n - 1] == '\n' ? "" : "\n");
    return (long)count;
  }
  return write(fd, buf, count);
}
long write_fake(int fd, const void *buf, size_t count) {
  if (!fdg_enter(fd)) return -1;
  const u64 t0 = armGetSystemTick();
  long r = write_fake_unguarded(fd, buf, count);
  if (!fakefd_is_fake(fd)) io_note("write", t0, r);
  fdg_leave(fd);
  return r;
}
static int close_fake_unguarded(int fd) {
  if (asset_pack_fd_is(fd)) return asset_pack_close_fd(fd);
  { extern void bpn_untrack(int); bpn_untrack(fd); }
  fd_ino_clear(fd);
  if (fakefd_is_fake(fd)) return fakefd_close(fd);
  int r = close(fd);
  commit_write_fd(fd);   /* flush a just-written save to the physical SD */
  return r;
}
int close_fake(int fd) {
  if (!fdg_close_begin(fd)) return -1;          /* FIRST, holding nothing -- see the descriptor guard */
  int r = close_fake_unguarded(fd);
  fdg_close_end(fd);
  return r;
}
int pipe_fake(int fds[2]) { return fakefd_pipe(fds); }
int poll_fake(void *fds, unsigned long nfds, int timeout) { (void)fds; (void)nfds; (void)timeout; return 0; }
int select_fake(int n, void *r, void *w, void *e, void *t) { (void)n; (void)r; (void)w; (void)e; (void)t; return 0; }

// ---------------------------------------------------------------------------
// networking: online play (Mobage / Silicon Studio servers) is dead. Stub the
// socket layer so connections fail and the engine stays in offline mode.
// ---------------------------------------------------------------------------

int socket_fake(int d, int t, int p) { (void)d; (void)t; (void)p; errno = EAFNOSUPPORT; return -1; }
int connect_fake(int s, const void *a, unsigned l) { (void)s; (void)a; (void)l; errno = ECONNREFUSED; return -1; }
int bind_fake(int s, const void *a, unsigned l) { (void)s; (void)a; (void)l; errno = EACCES; return -1; }
int listen_fake(int s, int b) { (void)s; (void)b; return -1; }
int accept_fake(int s, void *a, void *l) { (void)s; (void)a; (void)l; errno = EINVAL; return -1; }
long send_fake(int s, const void *b, size_t l, int f) { (void)s; (void)b; (void)l; (void)f; errno = EPIPE; return -1; }
long recv_fake(int s, void *b, size_t l, int f) { (void)s; (void)b; (void)l; (void)f; return 0; }
long sendto_fake(int s, const void *b, size_t l, int f, const void *a, unsigned al) { (void)s; (void)b; (void)l; (void)f; (void)a; (void)al; errno = EPIPE; return -1; }
long recvfrom_fake(int s, void *b, size_t l, int f, void *a, void *al) { (void)s; (void)b; (void)l; (void)f; (void)a; (void)al; return 0; }
int shutdown_fake(int s, int how) { (void)s; (void)how; return 0; }
int setsockopt_fake(int s, int lv, int n, const void *v, unsigned l) { (void)s; (void)lv; (void)n; (void)v; (void)l; return 0; }
/* socketpair: the game only needs it for optional self-pipe/wakeup plumbing; sockets are
 * stubbed offline like the rest, so fail cleanly (callers treat -1 as "no pipe" and degrade). */
int socketpair_fake(int d, int t, int p, int sv[2]) { (void)d; (void)t; (void)p; (void)sv; errno = EAFNOSUPPORT; return -1; }

/* `environ`: libil2cpp imports the POSIX environment pointer (getenv-style reads). Give it an
 * empty, NULL-terminated vector -- reads see no variables, nothing faults. The resolver binds
 * the game's `environ` data symbol to &fake_environ (address of this char** variable). */
char  *g_env_empty[1] = { NULL };
char **fake_environ   = g_env_empty;
int getsockopt_fake(int s, int lv, int n, void *v, void *l) { (void)s; (void)lv; (void)n; (void)v; (void)l; return -1; }
int getsockname_fake(int s, void *a, void *l) { (void)s; (void)a; (void)l; return -1; }
int getpeername_fake(int s, void *a, void *l) { (void)s; (void)a; (void)l; return -1; }
int getaddrinfo_fake(const char *node, const char *svc, const void *hints, void **res) { (void)node; (void)svc; (void)hints; if (res) *res = NULL; return -2 /* EAI_NONAME */; }
void freeaddrinfo_fake(void *res) { (void)res; }
int getnameinfo_fake(const void *a, unsigned al, char *h, unsigned hl, char *s, unsigned sl, int f) { (void)a; (void)al; (void)f; if (h && hl) h[0] = 0; if (s && sl) s[0] = 0; return -1; }
int gethostname_fake(char *name, size_t len) { if (name && len) snprintf(name, len, "switch"); return 0; }
void *getservbyname_fake(const char *n, const char *p) { (void)n; (void)p; return NULL; }
unsigned if_nametoindex_fake(const char *n) { (void)n; return 0; }
char *if_indextoname_fake(unsigned i, char *buf) { (void)i; if (buf) buf[0] = 0; return buf; }
static volatile int g_h_errno = 0;
int *__get_h_errno_fake(void) { return (int *)&g_h_errno; }

// ---------------------------------------------------------------------------
// process control: fork/exec/etc. are unavailable; report failure.
// ---------------------------------------------------------------------------

int fork_fake(void) { errno = ENOSYS; return -1; }
int execvp_fake(const char *f, char *const argv[]) { (void)f; (void)argv; errno = ENOSYS; return -1; }
int waitpid_fake(int pid, int *status, int opts) { (void)pid; (void)opts; if (status) *status = 0; errno = ECHILD; return -1; }
int kill_fake(int pid, int sig) { (void)pid; (void)sig; return 0; }
int getpid_fake(void) { return 1; }
int sched_yield_fake(void) { svcSleepThread(0); return 0; }
// bionic struct passwd layout (pw_dir at +0x20, as the engine derefs).
struct bionic_passwd {
  char *pw_name;     /* 0x00 */
  char *pw_passwd;   /* 0x08 */
  uint32_t pw_uid;   /* 0x10 */
  uint32_t pw_gid;   /* 0x14 */
  char *pw_gecos;    /* 0x18 */
  char *pw_dir;      /* 0x20 */
  char *pw_shell;    /* 0x28 */
};
void *getpwuid_fake(int uid) {
  (void)uid;
  static struct bionic_passwd pw;
  static char nm[] = "switch", sh[] = "/bin/sh", empty[] = "";
  /* pw_dir was a compile-time array of GAME_HOME; the root is resolved at
   * runtime now, so fill it on first use. */
  static char dir[512];
  if (!dir[0]) snprintf(dir, sizeof dir, "%s", bp_game_root());
  pw.pw_name = nm; pw.pw_passwd = empty; pw.pw_uid = 0; pw.pw_gid = 0;
  pw.pw_gecos = empty; pw.pw_dir = dir; pw.pw_shell = sh;
  return &pw;
}

// Unity computes its home/cache dir via getenv("HOME") (then getpwuid fallback).
// Serve the writable game root for HOME/TMPDIR; delegate everything else to newlib.
const char *managed_path(const char *p) {
  if (!p) return p;
  const char *c = strchr(p, ':');
  return (c && c[1] == '/') ? c + 1 : p;     // "sdmc:/switch/.." -> "/switch/.."
}
char *getenv_fake(const char *name) {
  if (name) {
    /* Unity derives its home/cache dir from these. Must track the runtime root,
     * or it writes its cache next to a folder that does not exist. */
    if (!strcmp(name, "HOME") || !strcmp(name, "TMPDIR"))
      return (char *)managed_path(bp_game_root());
  }
  return getenv(name);
}
// Report a Unix-rooted cwd ("/switch/zookeeper", no "sdmc:") so managed Path
// APIs don't treat it as relative in Path.Combine. newlib's *internal* cwd is
// unchanged, so relative file resolution still works via the default device.
char *getcwd_fake(char *buf, size_t size) {
  char *r = getcwd(buf, size);
  if (!r) return r;
  const char *c = strchr(r, ':');
  if (c && c[1] == '/') memmove(r, c + 1, strlen(c + 1) + 1);  // drop "sdmc:"
  return r;
}
int getrusage_fake(int who, void *usage) { (void)who; if (usage) memset(usage, 0, 144); return 0; }

// ---------------------------------------------------------------------------
// dlopen/dlsym over the already-loaded modules (no real dynamic loading).
// dlsym lets the engine look up its own exports / our shims.
// ---------------------------------------------------------------------------

extern so_module burst_mod;                       /* main.c */
void *peak_native_dlsym(const char *name);        /* peak_pad.c */

/* system libraries whose functions the import tables answer for */
static int lib_known(const char *name) {
  static const char *const known[] = { "libc.so", "libm.so", "libdl.so", "liblog.so", "libz.so", "libandroid.so", "libvulkan.so",
                                       "libaaudio.so", "libOpenSLES.so", "libmediandk.so", "libnativewindow.so", "__Internal" };
  for (size_t i = 0; i < sizeof known / sizeof *known; i++) if (strstr(name, known[i])) return 1;
  return 0;
}

void *dlopen_fake(const char *name, int flags) {
  (void)flags; debugPrintf("dlopen(%s)\n", name ? name : "(self)");

  /* Not provided, so the engine takes its other path: Swappy paces frames for Android's compositor (the
   * engine's own clock is used, android_native_unity.c), and there is no OpenGL or OpenXR here. */
  static const char *const refuse[] = { "libswappywrapper.so", "libGLESv2.so", "libGLESv3.so", "libEGL.so", "openxr", "OculusXR" };
  for (size_t i = 0; name && i < sizeof(refuse) / sizeof(*refuse); i++)
    if (strstr(name, refuse[i])) { debugPrintf("dlopen(%s) -> not provided\n", name); return NULL; }
  /* Everything else lives in this program or in the game's own modules; dlsym searches them all, except
   * for these two, whose names must not be mixed up with the rest. */
  if (name && strstr(name, "peaknx")) return (void *)0x2;
  if (name && strstr(name, "lib_burst_generated")) {
    void *h = burst_mod.load_virtbase ? (void *)0x3 : NULL;
    debugPrintf("[burst] dlopen(%s) -> %p\n", name, h);
    return h;
  }
  if (name && name[0] && !strstr(name, "libunity") && !strstr(name, "libil2cpp") && !strstr(name, "libmain") && !lib_known(name)) {
    debugPrintf("dlopen(%s) -> not provided\n", name);
    return NULL;
  }
  return (void *)0x1;
}
int dlclose_fake(void *h) { (void)h; return 0; }
const char *dlerror_fake(void) { return NULL; }
void *dlsym_fake(void *handle, const char *symbol) {
  if (!symbol) return NULL;
  if (handle == (void *)0x2) return peak_native_dlsym(symbol);
  if (handle == (void *)0x3) {
    void *p = (void *)so_try_find_addr_rx(&burst_mod, symbol);
    if (!strcmp(symbol, "burst.initialize")) debugPrintf("[burst] dlsym(burst.initialize) -> %p\n", p);
    return p;
  }
  /* 0) Vulkan: the NVK driver's entry points (sdt_vulkan.c) */
  if (symbol[0] == 'v' && symbol[1] == 'k') { void *v = sdt_vk_dlsym(symbol); if (v) return v; }
  /* 1) a real export from a loaded module (il2cpp/unity/main) */
  void *p = so_resolve_external(symbol);
  if (p) return p;
  /* 2) one of our libc/GLES/EGL shims (the engine dlopen()s libGLESv2.so etc.
   *    and dlsym()s glGetString/glGetIntegerv, which are shims, not exports) */
  uintptr_t shim = dynlib_find_export(symbol);
  if (shim) { debugPrintf("dlsym(%s) -> %p [shim]\n", symbol, (void *)shim); return (void *)shim; }
  debugPrintf("dlsym(%s) -> NULL\n", symbol);
  return NULL;
}

// ---------------------------------------------------------------------------
// pthread extras: rwlocks, semaphores, timed locks
// ---------------------------------------------------------------------------

typedef struct { RwLock lock; } FakeRwLock;

static FakeRwLock *get_rwlock(void **storage) {
  /* Unchecked on purpose. Every caller dereferences the result at once
   * (&get_rwlock(rw)->lock) and a rdlock/wrlock has no way to report failure
   * the game would act on, so there is no honest value to return. A ~16 byte
   * calloc failing means the heap is already exhausted and the process is
   * going down regardless. See HANDOFF: "unchecked, by decision". */
  if (!*storage) { FakeRwLock *l = calloc(1, sizeof(*l)); rwlockInit(&l->lock); *storage = l; }
  return *storage;
}
int pthread_rwlock_rdlock_fake(void **rw) { RwLock *l=&get_rwlock(rw)->lock; diag_wait_enter(DIAG_W_RWLOCK,l); rwlockReadLock(l); diag_wait_exit(); return 0; }
int pthread_rwlock_wrlock_fake(void **rw) { RwLock *l=&get_rwlock(rw)->lock; diag_wait_enter(DIAG_W_RWLOCK,l); rwlockWriteLock(l); diag_wait_exit(); return 0; }
int pthread_rwlock_destroy_fake(void **rw) {   /* libil2cpp imports this */
  if (rw && *rw) { free(*rw); *rw = NULL; }
  return 0;
}
int pthread_rwlock_unlock_fake(void **rw) {
  FakeRwLock *l = get_rwlock(rw);
  if (rwlockIsWriteLockHeldByCurrentThread(&l->lock)) rwlockWriteUnlock(&l->lock);
  else rwlockReadUnlock(&l->lock);
  return 0;
}

typedef struct { Semaphore sem; } FakeSem;
int sem_init_fake(void **s, int pshared, unsigned int value) { (void)pshared; FakeSem *fs = calloc(1, sizeof(*fs)); if (!fs) { errno = ENOMEM; return -1; } semaphoreInit(&fs->sem, value); *s = fs; return 0; }
int sem_destroy_fake(void **s) { if (s && *s) { free(*s); *s = NULL; } return 0; }
int sem_post_fake(void **s) { if (s && *s) semaphoreSignal(&((FakeSem *)*s)->sem); return 0; }
int sem_wait_fake(void **s) { if (s && *s) { Semaphore *sm=&((FakeSem *)*s)->sem; diag_wait_enter(DIAG_W_SEM,sm); semaphoreWait(sm); diag_wait_exit(); } return 0; }
int sem_trywait_fake(void **s) { if (s && *s && semaphoreTryWait(&((FakeSem *)*s)->sem)) return 0; errno = EAGAIN; return -1; }
int sem_getvalue_fake(void **s, int *val) { if (s && *s) *val = (int)((FakeSem *)*s)->sem.count; else *val = 0; return 0; }
/* the deadline is absolute, on CLOCK_REALTIME */
int sem_timedwait_fake(void **s, const struct timespec *abs) {
  if (!s || !*s || !abs) { errno = EINVAL; return -1; }
  Semaphore *sm = &((FakeSem *)*s)->sem;
  int ok = 1;
  mutexLock(&sm->mutex);
  while (!sm->count) {
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    const s64 left = ((s64)abs->tv_sec - now.tv_sec) * 1000000000ll + (abs->tv_nsec - now.tv_nsec);
    if (left <= 0) { ok = 0; break; }
    condvarWaitTimeout(&sm->condvar, &sm->mutex, (u64)left);
  }
  if (ok) sm->count--;
  mutexUnlock(&sm->mutex);
  if (!ok) errno = ETIMEDOUT;
  return ok ? 0 : -1;
}

/* The collector stops threads through peak_gc.c; nothing else in the engine signals a thread. */
int pthread_kill_gc(pthread_t t, int sig) {
  (void)t;
  debugPrintf("[pthread] pthread_kill(%d) ignored\n", sig);
  return 0;
}
