#!/usr/bin/env python3
"""Teach IL2CPP's garbage collector to stop threads through the Switch loader.

Horizon has no POSIX signals, which is how the collector normally stops other threads. When the loader
exports nx_gc_suspend/nx_gc_resume the collector calls those; on ordinary Android nothing changes.
usage: patch_gc.py <il2cpp dir>
"""
import sys
from pathlib import Path

f = Path(sys.argv[1]) / "external/bdwgc/pthread_stop_world.c"
s = f.read_text()
if "nx_gc_suspend" in s:
    sys.exit(0)


def once(old, new):
    global s
    if s.count(old) != 1:
        sys.exit(f"{f}: expected one match, found {s.count(old)}: {old!r}")
    s = s.replace(old, new)


once("STATIC int GC_suspend_all(void)\n", """\
/* Provided by the Switch loader. suspend returns the stopped thread's stack pointer, below which its
   registers have been saved; the collector scans from there. */
extern __attribute__((weak, visibility("default"))) void *nx_gc_suspend(pthread_t id);
extern __attribute__((weak, visibility("default"))) void nx_gc_resume(pthread_t id);

STATIC int GC_suspend_all(void)
""")
once("              result = RAISE_SIGNAL(p, GC_sig_suspend);\n", """\
              if (nx_gc_suspend) {
                n_live_threads--; /* already stopped when this returns: nothing to wait for */
                void *sp = nx_gc_suspend(p->id);
                if (!sp) sp = (p->flags & MAIN_THREAD) ? GC_stackbottom : p->stack_end; /* gone: empty stack */
                AO_store((volatile AO_t *)&p->stop_info.stack_ptr, (AO_t)sp);
                AO_store_release(&p->stop_info.last_stop_count, GC_stop_count);
                continue;
              }
              result = RAISE_SIGNAL(p, GC_sig_suspend);
""")
once("            result = RAISE_SIGNAL(p, GC_sig_thr_restart);\n", """\
            if (nx_gc_resume) {
              n_live_threads--;
              nx_gc_resume(p->id);
              continue;
            }
            result = RAISE_SIGNAL(p, GC_sig_thr_restart);
""")
f.write_text(s)
print("patched", f)
