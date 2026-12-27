#!/usr/bin/env python3
"""Compare a new run on the console with earlier ones, from their debug.log: GPU time per pass at the same workload.

usage: compare_runs.py <folder with the new debug.log> [--base FOLDER ...] [--hitches]
       compare_runs.py --baseline [--base FOLDER ...]        what the earlier runs look like, and how far they scatter

The loader writes a line of times per pass every 300 frames. Only such windows are compared that
  - lie on an island, were not cut short by loading, and are not from the benchmark,
  - ran at the same GPU clock (the 720p pass always does the same work, so its time tells),
  - drew the same: draw calls and triangles of prepass and main pass within 10 %. No change that is on by default
    touches those.
Standing still gives many windows of one view: they count as one. Earlier runs are told apart by build (what the game
wrote about its graphics settings) and each build gets its own table, the newest first.
"noise" is how far 9 of 10 earlier views are from the others like them, same build and clock, where nothing changed. A
difference inside it says nothing. It comes from one or two runs, so the real scatter between runs can be larger.
--hitches also reads prof.bin (prof.py's needs apply: libil2cpp.sym.so and peak-nx-recomp.elf of that build in the
folder; a minute per folder).
The console appends to debug.log, so a new log starts with the old runs: they are recognised and left out.
"""
import argparse, collections, contextlib, copy, io, re, runpy, statistics, sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONSOLE = HERE.parents[1] / "scratch/recomp/console"
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("new", type=Path, nargs="?")
ap.add_argument("--base", type=Path, action="append", help="default: console/6, 7 and 8")
ap.add_argument("--baseline", action="store_true")
ap.add_argument("--hitches", action="store_true")

NEAR, SAME_CLOCK = 0.10, 0.04
ROW = re.compile(r"\[gpu\]\s+([\d.]+) ms\s+(\d+) x (\d+)\s+color (\d+) x(\d+) depth (\d+) samples \d+( COMPUTE)?: "
                 r"([\d.]+) passes, (\d+) draws, (\d+) k triangles(.*)")
PASSES = ["depth prepass + main", "shadow map", "motion vectors", "transparent", "upscaler 160x90", "upscaler 80x45",
          "720p effects", "interface", "everything else"]


def kind(w, h, color, n, depth, compute):                  # color 38: the prepass of builds before 17:30 on 27 Dec, a pass of its own
    if compute:
        return {(160, 90): "upscaler 160x90", (80, 45): "upscaler 80x45"}.get((w, h))
    if not color and depth and w == h:
        return "shadow map"
    if (w, h) == (640, 360) and depth:
        return "motion vectors" if color == 83 else "depth prepass + main" if n == 2 or color == 38 else "transparent" if color == 122 else None
    if (w, h) == (1280, 720):
        return "interface" if depth else "720p effects"
    return None


class Window:
    def __init__(self, fps, over50, where, line):
        self.fps, self.over50, self.where, self.line = fps, over50, where, line
        self.ms, self.passes = collections.Counter(), collections.Counter()
        self.draws = self.tris = self.shadow_tris = 0
        self.count, self.spread = 1, {}
        self.gpu = self.inside = self.ref2 = None
        self.stats = False

    def row(self, m):
        ms, w, h, color, n, depth = float(m[1]), *(int(m[i]) for i in range(2, 7))
        k = kind(w, h, color, n, depth, m[7])
        if not k:
            return
        self.ms[k] += ms
        if color != 38 and ", subpass" not in m[11]:                       # a new loader times subpasses one by one: add them up
            self.passes[k] += float(m[8])
        if k == "depth prepass + main":
            self.draws += int(m[9]); self.tris += int(m[10])
        if k == "shadow map": self.shadow_tris += int(m[10])
        if (w, h, color, n, depth) == (1280, 720, 122, 2, 0):
            self.ref2 = ms
        self.stats |= "shaded" in m[11]

    def close(self):
        if self.inside:
            self.ms["everything else"] = self.inside - sum(self.ms.values())

    def whole(self):                                       # every frame of the window drew the level
        return (self.where.startswith("Level_") and self.gpu and self.ref2 and self.tris
                and all(abs(self.passes[k] - 1) < 0.05 for k in ("depth prepass + main", "upscaler 160x90")))


def runs(text, name):
    """One entry per start of the game."""
    out, first = [], 1
    parts = re.split(r"(?m)^(?=\[boot\] === PEAK for Switch)", text)
    for i, part in enumerate(parts):
        lines = part.split("\n")
        if i:
            run = dict(name=f"{name}, start {i}", lines=lines, windows=[], first=first, bench="[bench] ==" in part, heap=[])
            where, w, gpu = "menu", None, False
            for j, l in enumerate(lines):
                if m := re.search(r"Loading Level: (Level_\d+)", l): where = m[1]
                elif "Ensuring Airport" in l: where = "Airport"
                elif m := re.match(r"\[fps\] ([\d.]+) fps over 300 frames; worst \d+ ms; \d+ over 34 ms, (\d+) over 50", l):
                    w = Window(float(m[1]), int(m[2]), where, first + j); run["windows"].append(w)
                elif m := re.match(r"\[gpu\] a frame: ([\d.]+) ms from first pass to last, ([\d.]+) ms inside", l):
                    if w and w.gpu is None: w.gpu, w.inside = float(m[1]), float(m[2]); gpu = True
                    else: gpu = False
                elif gpu and w and (m := ROW.match(l)): w.row(m)
                elif m := re.match(r"\[heap\] walked in (\d+) ms: (\d+) MB in use, the count was off by (-?\d+) (KB|bytes)", l):
                    run["heap"].append((int(m[1]), int(m[2]), int(m[3]), m[4], where, len(run["windows"])))
            for w in run["windows"]:
                w.close()
            out.append(run)
        first += len(lines) - 1
    return out


def read(folder):
    return (folder / "debug.log").read_text(errors="replace")


def near(a, b, t):
    return b and abs(a - b) <= t * b


def views(windows):
    """Neighbouring windows with the same picture become one, with the middle of their values and their spread."""
    out, group = [], []
    for w in windows + [None]:
        if group and not (w and w.whole() and near(w.draws, group[0].draws, 0.01) and near(w.tris, group[0].tris, 0.01)
                          and near(w.ref2, group[0].ref2, SAME_CLOCK)):
            v = copy.copy(group[len(group) // 2])
            v.ms = collections.Counter({k: statistics.median(x.ms[k] for x in group) for k in PASSES})
            for k in ("gpu", "fps", "ref2", "shadow_tris"): setattr(v, k, statistics.median(getattr(x, k) for x in group))
            v.count, v.spread = len(group), {k: max(abs(f(x) - f(v)) for x in group) for k, f in VALUES.items()}
            out.append(v); group = []
        if w and w.whole(): group.append(w)
    return out


def matches(w, pool):
    return [b for b in pool if b is not w and near(w.ref2, b.ref2, SAME_CLOCK)
            and near(w.draws, b.draws, NEAR) and near(w.tris, b.tris, NEAR)]


def clock(w):
    return "stock" if w.ref2 > 3.5 else "overclocked" if w.ref2 < 2.9 else "in between"


def view(w):
    return "1 heavy (2 M triangles and more)" if w.tris >= 2000 else "2 medium" if w.tris >= 1200 else "3 light (under 1.2 M)"


VALUES = {**{p: (lambda w, p=p: w.ms[p]) for p in PASSES},
          "main, per M triangles": lambda w: 1000 * w.ms["depth prepass + main"] / w.tris,
          "shadow, per M triangles": lambda w: 1000 * w.ms["shadow map"] / max(w.shadow_tris, 1),
          "GPU, first to last": lambda w: w.gpu, "frame time": lambda w: 1000 / w.fps}


def noise(pool):
    """Per clock and value: 9 of 10 views are closer than this to the middle of the others like them."""
    out = {}
    for c in {clock(w) for w in pool}:
        d, n = {k: [] for k in VALUES}, 0
        for w in pool:
            o = matches(w, pool) if clock(w) == c else []
            n += bool(o)
            for k, f in VALUES.items():
                if o: d[k].append(max(abs(f(w) - statistics.median(map(f, o))), w.spread[k]))
        out[c] = {k: sorted(v)[int(0.9 * (n - 1) + 0.5)] if n >= 4 else None for k, v in d.items()}
    return out


def table(new, build, pool):
    limit, groups = noise(pool), collections.defaultdict(list)
    for w in new:
        groups[clock(w), view(w)].append((w, matches(w, pool)))
    said = False
    for (c, v), g in sorted(groups.items()):
        ok = [(w, b) for w, b in g if b]
        print(f"\n{c}, {v[2:]}: {sum(w.count for w, _ in g)} new windows, {len(g)} views, {len(ok)} with a like one in build {build}")
        if not ok:
            print("  nothing comparable: no statement")
            continue
        used = {id(b): b for _, bs in ok for b in bs}.values()
        print(f"  against {len(used)} earlier views; levels {', '.join(sorted({w.where for w, _ in ok}))} against "
              f"{', '.join(sorted({b.where for b in used}))}")
        print(f"  {'ms per frame':24}{'before':>9}{'now':>9}{'change':>9}{'noise':>8}")
        for k, f in VALUES.items():
            before = statistics.median(statistics.median(map(f, bs)) for _, bs in ok)
            now = statistics.median(f(w) for w, _ in ok)
            ch = statistics.median(f(w) - statistics.median(map(f, bs)) for w, bs in ok)
            n = limit[c][k]
            word = "noise not known" if n is None else "" if abs(ch) <= max(n, 0.05, SAME_CLOCK * before) else (
                "less" if ch < 0 else "MORE") + (" (hint)" if len(ok) < 3 else "")
            print(f"  {k:24}{before:9.2f}{now:9.2f}{ch:+9.2f}{'?' if n is None else f'{n:.2f}':>8}  {word}")
        if len(ok) < 3:
            print("  fewer than 3 views: hints, not results")
        said = True
    return said


CHANGES = [("trim_shaders", r"\[vk\] trim_shaders: (\d+ depth.*)"), ("early_z", r"\[vk\] early_z: (\d+ .*)"),
           ("still objects skip motion", r"\[peak-nx\] (\d+ materials no longer.*)"), ("heap count", r"\[heap\] (walked .*)"),
           ("graphics", r"\[peak-nx\] (graphics set.*)")]
NOT_DEFAULT = [r"\[peak-nx\] render_test: (.*)", r"\[vk\] (shader_swap: .*)"]


def check(run):
    """What this run was, and what is missing or wrong in it."""
    text, warn = "\n".join(run["lines"]), []
    print("\nchanges seen in the log (last line of each)")
    for name, pat in CHANGES:
        f = re.findall(pat, text)
        print(f"  {name:28}{f[-1][:110] if f else 'NOT SEEN'}")
        if not f and name != "graphics":
            warn.append(f"{name}: no sign of it in the log, so this run says nothing about it")
    for pat in NOT_DEFAULT:
        for x in dict.fromkeys(re.findall(pat, text)):
            warn.append(f"test setting was on, this is not the default picture: {x[:90]}")
    if "decals cannot be counted" in text:
        warn.append("decals fell back to searching the scene: the 30 ms hitch every 30 frames is still there")
    if any(w.stats for w in run["windows"]):
        warn.append("gpu_profile = 2 was on: its counters cost time, do not compare speeds")
    h = run["heap"]
    print("\nheap walks (island4 and later; older loaders walked every 5 s without a line)")
    for i, (ms, mb, off, unit, where, n) in enumerate(h):
        print(f"  {ms:4} ms, {mb} MB in use, off by {off} {unit}, {where}, after {300 * n} frames")
        if i and unit == "bytes" and abs(off) > 4096:
            warn.append(f"heap count drifted by {off} bytes: go back to island2 and report the [heap] lines")
        if not i and unit == "bytes" and abs(off) > 1 << 20:
            warn.append(f"first heap walk off by {off} bytes, more than padding explains: report it")
    if not h: print("  none")
    if any(u == "KB" for *_, u, _, _ in h):
        warn.append("this is island3's loader (its count can drift): install island4's instead")
    play = [w for w in run["windows"] if w.where.startswith("Level_")]
    late = [x for x in h[1:] if x[4].startswith("Level_") and any(w.whole() for w in run["windows"][:x[5]] if w.where == x[4])]
    if late:
        warn.append(f"{len(late)} heap walks while playing (up to {max(x[0] for x in late)} ms each): these are hitches")
    if not play:
        warn.append("no island in this run")
    elif len({round(w.ref2, 1) for w in play if w.whole()}) and len({clock(w) for w in play if w.whole()}) > 1:
        warn.append("the clock changed during the run: the two parts are listed apart")
    for c in {clock(w) for w in play if w.whole()}:
        ratio = [w.ms["upscaler 160x90"] / w.ref2 for w in play if w.whole() and clock(w) == c]
        odd = sum(not near(x, statistics.median(ratio), 0.05) for x in ratio)
        if odd:
            warn.append(f"{c}: the two passes that never change disagree in {odd} of {len(ratio)} windows: the clock moved within them")
    return warn


def hitches(folder):
    if not (folder / "prof.bin").exists():
        print(f"  {folder.name}: no prof.bin")
        return
    argv, sys.argv = sys.argv, ["prof.py", str(folder), "--top", "0", "--from", "0", "--to", "5"]
    try:
        with contextlib.redirect_stdout(io.StringIO()):
            g = runpy.run_path(str(HERE / "prof.py"))
    except (Exception, SystemExit) as e:
        print(f"  {folder.name}: prof.py cannot read it ({type(e).__name__}: {e})")
        return
    finally:
        sys.argv = argv
    rec, blob, tick = g["rec"], g["blob"], 1000 // int(g["info"]["hz"])
    rows = [(th, ms, pcs) for th, ms, *pcs in rec.iter_unpack(blob[:len(blob) // rec.size * rec.size])]
    secs = (max(r[1] for r in rows) - min(r[1] for r in rows)) / 1000
    for name, key, thread in (("heap walk", "mallinfo", 1), ("decal search", "FindObjectsOfType", 0)):
        run, found = 0, []
        for th, ms, pcs in rows:
            if th != thread: continue
            if any(key in x for x in g["chain_of"](pcs)): run += 1
            elif run: found.append(run * tick); run = 0
        long = [x for x in found if x >= 20]
        print(f"  {folder.name}: {name}: {len(long)} of 20 ms and more in {secs:.0f} s" +
              (f", median {statistics.median(long):.0f} ms, longest {max(long)} ms" if long else "") + f" (sampled every {tick} ms)")


def main():
    a = ap.parse_args()
    base = a.base or [CONSOLE / n for n in "678"]
    if not a.new and not a.baseline:
        ap.error("a folder, or --baseline")
    for f in base + ([a.new] if a.new else []):
        if not (f / "debug.log").exists():
            sys.exit(f"{f}: no debug.log")
    old, seen = [], ""
    logs = sorted((read(f), f.name) for f in base)
    for text, name in sorted(logs, key=lambda x: len(x[0])):       # an appended log repeats the shorter one
        old += runs(text[len(seen):] if seen and text.startswith(seen) else text, name)
        seen = text
    for r in old:
        for w in r["windows"]: w.run = r["name"]
    builds = {}                                                    # what the game wrote about its settings: its runs
    print("earlier runs")
    for r in old:
        r["views"] = [] if r["bench"] else views(r["windows"])
        g = re.findall(r"\[peak-nx\] (graphics set.*)", "\n".join(r["lines"]))
        good = sum(v.count for v in r["views"])
        if good: builds.setdefault(g[-1] if g else "says nothing", []).append(r)
        print(f"  {r['name']:16}{len(r['windows']):4} windows, {good:3} usable" + (
            f", {len(r['views'])} views: {', '.join(f'{n} {c}' for c, n in collections.Counter(map(clock, r['views'])).items())}; "
            f"{', '.join(sorted({w.where for w in r['views']}))}" if good else ", benchmark" if r["bench"] else ""))
    pools = [(n, [v for r in rs for v in r["views"]]) for n, rs in reversed(builds.items())]
    print("\nbuilds with usable windows, the newest first")
    for i, (n, pool) in enumerate(pools): print(f"  {chr(65 + i)}: {', '.join(r['name'] for r in builds[n])}: {n}")
    for i, (n, pool) in enumerate(pools if a.baseline else []):
        g, limit = collections.defaultdict(list), noise(pool)
        for w in pool: g[clock(w), view(w)].append(w)
        keys = sorted(g)
        print(f"\nbuild {chr(65 + i)} (middle of the views)")
        for j, k in enumerate(keys): print(f"  [{j + 1}] {k[0]}, {k[1][2:]}: {len(g[k])} views, {sum(bool(matches(w, pool)) for w in g[k])} have a like one")
        print(f"  {'ms per frame':24}" + "".join(f"{f'[{j + 1}]':>9}" for j in range(len(keys))) + "".join(f"{'noise ' + c[:5]:>13}" for c in sorted(limit)))
        for k, f in VALUES.items():
            print(f"  {k:24}" + "".join(f"{statistics.median(map(f, g[x])):9.2f}" for x in keys)
                  + "".join(f"{'?' if limit[c][k] is None else f'{limit[c][k]:.2f}':>13}" for c in sorted(limit)))
    said = True
    if a.new:
        text = read(a.new)
        for t, _ in sorted(logs, key=lambda x: -len(x[0])):
            if text.startswith(t):
                text = text[len(t):]
                break
        new = runs(text, a.new.name)
        if not new:
            sys.exit(f"\n{a.new}: no new run in this log, it is the same as an earlier one")
        said = False
        for r in new:
            print(f"\n===== {r['name']} (line {r['first']} after the old part), {len(r['windows'])} windows of 300 frames")
            if not r["windows"]:
                print("no frame times: it stopped before the game ran, or the log was cut")
                continue
            warn = check(r)
            if r["bench"]:
                warn.append("benchmark run: not compared"); good = []
            else:
                good = views(r["windows"])
                if not good: warn.append("no whole window on an island with GPU times (gpu_profile = 1 is needed): nothing to compare")
            for i, (_, pool) in enumerate(pools if good else []): said |= table(good, chr(65 + i), pool)
            print("\nwarnings"); print("\n".join("  - " + w for w in warn) or "  none")
    if a.hitches:
        print("\nhitches in the profiles")
        for f in base + ([a.new] if a.new and a.new not in base else []): hitches(f)
    print("""
keep in mind
  - the first measurement of a new build is one run: a difference can still come from the spot, the weather or the time of day. Repeat a surprise.
  - the level follows the day's seed: the same workload is not the same view. Compare the same level where possible.
  - motion vectors cost more while the camera moves; the shadow map depends on the sun and what it sees.
  - the new loader times the prepass and the lit pass apart (added up here); the extra timestamps may add a little.
  - frame time also depends on the CPU and on waiting for the screen; the GPU rows are the cleaner evidence.""")
    if not said:
        sys.exit("\nno comparison was possible")


if __name__ == "__main__":
    main()
