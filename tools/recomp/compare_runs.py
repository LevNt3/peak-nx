#!/usr/bin/env python3
"""Compare a new run on the console with earlier ones, from their debug.log: GPU time per pass at the same workload.

usage: compare_runs.py <folder with the new debug.log> [--base FOLDER ...] [--hitches]
       compare_runs.py --baseline [--base FOLDER ...]        what the earlier runs look like, and how far they scatter
       compare_runs.py <folder> --views                      every view with its name, e.g. 9.2#3 (folder 9, start 2, view 3)
       compare_runs.py <folder> --same-spot 9.1#2=9.2#3 ...  compare views you know to be the same spot, before=after

The loader writes a line of times per pass every 300 frames. Only such windows are compared that
  - lie on an island, were not cut short by loading, and are not from the benchmark,
  - ran at the same GPU clock (the upscaler's 160x90 pass always does the same work, so its time tells),
  - drew the same: draw calls and triangles of prepass and main pass within 10 %. No change that is on by default
    touches those.
Standing still gives many windows of one view: they count as one. Earlier runs are told apart by build (what the game
wrote about its graphics settings) and each build gets its own table, the newest first.
"noise" is how far 9 of 10 earlier views are from the others like them, same build and clock, where nothing changed. A
difference inside it says nothing. It comes from one or two runs, so the real scatter between runs can be larger.
With occlusion culling (render_test = occlusion=1) Unity draws indirectly: the GPU decides how much, and the log's triangle
counts leave those draws out. Such windows are never matched by triangles. Nothing else in the log tells the view reliably
(the shadow map's workload paired different views in 10 of 19 cases of console/7), so only --same-spot compares them. It
refuses pairs of another level or clock, views without standing still, and shadow maps that differ by more than half. The
shadow map's work moves by up to 40 % while standing still, so where it differs there is no verdict on what contains it.
With gpu_profile = 2 in both runs it also shows what was really shaded.
A run with ab = <words> in config.txt (platform/AbTest.cs) needs no other run: the game switches each option on and off while
you stand still, and every part with it is compared with the parts without it right before and after.
With bench = island (platform/IslandRoute.cs) the game does that alone, at two fixed views. Two such runs of different builds
are compared view by view: compare_runs.py <new folder> --base <old folder>.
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
ap.add_argument("--views", action="store_true")
ap.add_argument("--same-spot", nargs="+", default=[], metavar="BEFORE=AFTER")

NEAR, SAME_CLOCK, CLOCK_NEAR = 0.10, 0.04, 0.08         # the pass that tells the clock varies by 4 % at one clock; stock and overclocked lie 30 % apart
ROW = re.compile(r"\[gpu\]\s+([\d.]+) ms\s+(\d+) x (\d+)\s+color (\d+) x(\d+) depth (\d+) samples \d+( COMPUTE)?: "
                 r"([\d.]+) passes, (\d+) draws, (\d+) k triangles(.*)")
PASSES = ["depth prepass + main", "shadow map", "motion vectors", "transparent", "upscaler 160x90", "upscaler 80x45",
          "720p effects", "interface", "other compute", "everything else"]
AB = re.compile(r"\[bench\] == ab (\S+): ([\d.]+) ms a frame, moved ([\d.]+) m ([\d.]+) deg, at (\S+) (\S+) (\S+) facing ([^\s,]+) ([^\s,]+)(?:, view (\S+))?")
SHADED = re.compile(r"shaded (\d+) k vertices, (\d+) k pixels; (\d+) k triangles on screen(?: of (\d+) k drawn)?")
COUNTS = ["k vertices shaded", "k pixels shaded", "k triangles on screen", "k triangles drawn"]        # drawn: from 29 Dec loaders on


def kind(w, h, color, n, depth, compute):                  # color 38: the prepass of builds before 17:30 on 27 Dec, a pass of its own
    if compute:
        return {(160, 90): "upscaler 160x90", (80, 45): "upscaler 80x45"}.get((w, h), "other compute")
    if not color and depth and w == h:
        return "shadow map"
    if (w, h) == (640, 360) and depth:                     # no colour: with occlusion culling the prepass is a pass of its own
        return "motion vectors" if color == 83 else "depth prepass + main" if n in (0, 2) or color == 38 else "transparent" if color == 122 else None
    if (w, h) == (1280, 720):
        return "interface" if depth else "720p effects"
    return None


SHADER = re.compile(r"\[shader\]\s+([\d.]+) ms\s+(\d+) x (\d+)\s+color (\d+) depth (\d+) subpass (\d+): (\w+) (\d+) words, (blend.*?): ([\d.]+) draws, (\d+) triangles, (\d+) vertices, (\d+) pixels")


class Window:
    def __init__(self, fps, over50, where, line):
        self.fps, self.over50, self.where, self.line = fps, over50, where, line
        self.ms, self.passes = collections.Counter(), collections.Counter()
        self.draws = self.tris = self.shadow_draws = self.shadow_tris = 0
        self.indirect = None                               # draws a frame whose size only the GPU knows; None: the log does not say
        self.shaded = collections.defaultdict(lambda: [0, 0, 0, 0])
        self.indirect_in = set()                           # the passes with indirect draws, if the loader says so (from 29 Dec on)
        self.count, self.spread = 1, {}
        self.each = {}                                     # every line on its own: ms, passes, draws, triangles, and what was shaded
        self.gpu = self.inside = self.ref = None
        self.stats = False
        self.shaders = {}                                  # gpu_profile = 3: (pass, shader, how it blends) -> ms, draws, triangles, vertices, pixels

    def row(self, m):
        ms, w, h, color, n, depth = float(m[1]), *(int(m[i]) for i in range(2, 7))
        k = kind(w, h, color, n, depth, m[7])
        if not k:
            return
        self.ms[k] += ms
        sub = re.search(r", subpass (\d+)", m[11]); c = SHADED.search(m[11])
        self.each[k, f"{w}x{h}", color, n, int(sub[1]) if sub else 0] = [ms, float(m[8]), int(m[9]), int(m[10])] + ([int(x or 0) for x in c.groups()] if c else [None] * 4)
        prepass = k == "depth prepass + main" and n != 2
        if not prepass and ", subpass" not in m[11]:       # a new loader times subpasses one by one: add them up
            self.passes[k] += float(m[8])
        if k == "depth prepass + main":
            self.draws += int(m[9]); self.tris += int(m[10])
        if k == "shadow map": self.shadow_draws += int(m[9]); self.shadow_tris += int(m[10])
        if k == "upscaler 160x90":                         # the same shader and size in every build, so it tells the clock. Not the
            self.ref = self.ms[k]                          # 720p pass: without haze it has one output less, and new loaders time it in parts
        if re.search(r", \d+ indirect", m[11]): self.indirect_in.add(k)
        if c := SHADED.search(m[11]):
            self.stats = True
            self.shaded[k] = [a + int(b or 0) for a, b in zip(self.shaded[k], c.groups())]

    def close(self):
        if self.inside:
            self.ms["everything else"] = self.inside - sum(self.ms.values())

    @property
    def hidden(self):                                      # its triangle count is not what was drawn
        return self.indirect != 0

    def whole(self):                                       # every frame of the window drew the level
        return (self.where.startswith("Level_") and self.gpu and self.ref and (self.tris or self.indirect)
                and all(abs(self.passes[k] - 1) < 0.05 for k in ("depth prepass + main", "upscaler 160x90")))


def runs(text, name):
    """One entry per start of the game."""
    out, first = [], 1
    parts = re.split(r"(?m)^(?=\[boot\] === PEAK for Switch)", text)
    for i, part in enumerate(parts):
        lines = part.split("\n")
        if i:
            run = dict(name=f"{name}, start {i}", id=f"{name}.{i}", lines=lines, windows=[], first=first, bench=bool(re.search(r"\[bench\] == (?!ab )", part)), heap=[], ab=[], route=(re.findall(r"\[PLAY\] route: Level_\d+, (.*)", part) or [""])[-1])
            where, w, gpu = "menu", None, False
            for j, l in enumerate(lines):
                if m := re.search(r"Loading Level: (Level_\d+)", l): where = m[1]
                elif "Ensuring Airport" in l: where = "Airport"
                elif m := re.match(r"\[fps\] ([\d.]+) fps over 300 frames; worst \d+ ms; \d+ over 34 ms, (\d+) over 50", l):
                    w = Window(float(m[1]), int(m[2]), where, first + j); run["windows"].append(w)
                elif m := AB.match(l):
                    w = Window(1000 / max(float(m[2]), 0.01), 0, where, first + j); run["ab"].append(w)
                    w.word, w.moved, w.at = m[1], (float(m[3]), float(m[4])), [float(m[i]) for i in range(5, 10)]; w.spot = m[10] or ""
                elif m := re.match(r"\[gpu\] a frame: ([\d.]+) ms from first pass to last, ([\d.]+) ms inside", l):
                    if w and w.gpu is None:
                        w.gpu, w.inside = float(m[1]), float(m[2]); gpu = True
                        if x := re.search(r"(\d+) indirect", l): w.indirect = int(x[1])
                    else: gpu = False
                elif gpu and w and (m := ROW.match(l)): w.row(m)
                elif gpu and w and (m := SHADER.match(l)): w.shaders[f"{m[2]}x{m[3]}", int(m[4]), int(m[6]), m[7], m[9]] = [float(m[i]) for i in (1, 10, 11, 12, 13)]
                elif m := re.match(r"\[heap\] walked in (\d+) ms: (\d+) MB in use, the count was off by (-?\d+) (KB|bytes)", l):
                    run["heap"].append((int(m[1]), int(m[2]), int(m[3]), m[4], where, len(run["windows"])))
            run["test"] = [x for pat in NOT_DEFAULT for x in dict.fromkeys(re.findall(pat, part))]
            for w in run["windows"] + run["ab"]:
                w.close()
                w.run, w.test = run["name"], run["test"]
            out.append(run)
        first += len(lines) - 1
    return out


def read(folder):
    return (folder / "debug.log").read_text(errors="replace")


def near(a, b, t):
    return b and abs(a - b) <= t * b


def same_picture(a, b):
    if a.hidden or b.hidden:                               # no triangle count: all that is known has to stay the same
        rest = lambda w: w.gpu - w.ms["shadow map"]
        return a.hidden and b.hidden and near(a.draws, b.draws, 0.01) and near(rest(a), rest(b), 0.05) and near(a.shadow_tris, b.shadow_tris, 0.5)
    return near(a.draws, b.draws, 0.01) and near(a.tris, b.tris, 0.01)


def views(windows):
    """Neighbouring windows with the same picture become one, with the middle of their values and their spread."""
    out, group = [], []
    for w in windows + [None]:
        if group and not (w and w.whole() and same_picture(w, group[0]) and near(w.ref, group[0].ref, CLOCK_NEAR)):
            v = copy.copy(group[len(group) // 2])
            v.ms = collections.Counter({k: statistics.median(x.ms[k] for x in group) for k in PASSES})
            for k in ("gpu", "inside", "fps", "ref", "shadow_draws", "shadow_tris"): setattr(v, k, statistics.median(getattr(x, k) for x in group))
            v.shaded = {k: [statistics.median(x.shaded[k][i] for x in group) for i in range(4)] for k in PASSES}
            v.count, v.spread = len(group), {k: max(abs(f(x) - f(v)) for x in group) for k, f in VALUES.items() if f(v) is not None}
            out.append(v); group = []
            v.id = len(out)
        if w and w.whole(): group.append(w)
    return out


def matches(w, pool):
    """The earlier views with the same workload. Only for windows whose triangles are all counted, with the counters off or on in both."""
    if w.hidden: return []
    return [b for b in pool if b is not w and not b.hidden and b.stats == w.stats and near(w.ref, b.ref, CLOCK_NEAR)
            and near(w.draws, b.draws, NEAR) and near(w.tris, b.tris, NEAR)]


def clock(w):
    return "stock" if w.ref > 7.2 else "overclocked" if w.ref < 6.3 else "in between"    # 7.9 to 8.2 ms and 5.3 to 5.6 ms on the console


def view(w):
    return "4 triangles not known (indirect draws)" if w.hidden else "1 heavy (2 M triangles and more)" if w.tris >= 2000 else "2 medium" if w.tris >= 1200 else "3 light (under 1.2 M)"


VALUES = {**{p: (lambda w, p=p: w.ms[p]) for p in PASSES},
          "main, per M triangles": lambda w: None if w.hidden else 1000 * w.ms["depth prepass + main"] / w.tris,
          "shadow, per M triangles": lambda w: 1000 * w.ms["shadow map"] / max(w.shadow_tris, 1),
          "outside of the passes": lambda w: w.gpu - w.inside, "GPU without shadow map": lambda w: w.gpu - w.ms["shadow map"],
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


WITH_SHADOWS = ("shadow map", "GPU, first to last", "frame time")


def rows(ok, limit, shadows=True):
    print(f"  {'ms per frame':24}{'before':>9}{'now':>9}{'change':>9}{'noise':>8}")
    for k, f in VALUES.items():
        if any(f(x) is None for w, bs in ok for x in [w, *bs]):
            print(f"  {k:24}        not known: the triangles of indirect draws are not counted")
            continue
        before = statistics.median(statistics.median(map(f, bs)) for _, bs in ok)
        now = statistics.median(f(w) for w, _ in ok)
        ch = statistics.median(f(w) - statistics.median(map(f, bs)) for w, bs in ok)
        n = limit[k]
        word = "noise not known" if n is None else "" if abs(ch) <= max(n, 0.05, SAME_CLOCK * before) else (
            "less" if ch < 0 else "MORE") + (" (hint)" if len(ok) < 3 else "")
        if not shadows and k in WITH_SHADOWS: word = "no verdict, the shadow map had other work"
        print(f"  {k:24}{before:9.2f}{now:9.2f}{ch:+9.2f}{'?' if n is None else f'{n:.2f}':>8}  {word}")


SHADOW_TESTS = ("lod=", "small=", "cascades=", "shadow=")          # these change the shadow map's workload themselves


def shadow_test(b, w):
    return any(t.startswith(SHADOW_TESTS) for t in b.test + w.test)


def same_shadows(b, w):
    return near(w.shadow_draws, b.shadow_draws, NEAR) and near(w.shadow_tris, b.shadow_tris, NEAR)


def refuse(b, w):
    """Why two views said to be the same spot cannot be compared, or None."""
    if b.where != w.where: return f"another level ({b.where}, {w.where})"
    if not near(w.ref, b.ref, CLOCK_NEAR): return f"another clock ({clock(b)}, {clock(w)}; the upscaler's 160x90 pass took {b.ref:.2f} and {w.ref:.2f} ms)"
    if b.stats != w.stats: return "gpu_profile = 2 in only one of them: its counters cost time"
    if b.count < 2 or w.count < 2: return "not standing still: a view needs 2 windows or more in both"
    if not shadow_test(b, w) and not (0.5 < w.shadow_tris / max(b.shadow_tris, 1) < 2):
        return f"the shadow maps differ far too much ({b.shadow_tris:.0f} k triangles, {w.shadow_tris:.0f} k): another spot, or another time of day"
    if not b.hidden and not w.hidden and not any(t.startswith(("lod=", "small=")) for t in b.test + w.test) and not (
            near(w.draws, b.draws, NEAR) and near(w.tris, b.tris, NEAR)):
        return f"the main pass drew something else ({b.tris} k triangles, {w.tris} k)"
    return None


def same_spot(pairs, known):
    print("\n===== the same spot, as you say; the log cannot confirm it")
    ok = []
    for p in pairs:
        names = p.split("=")
        if len(names) != 2 or not all(n in known for n in names):
            print(f"  {p}: no such view, --views lists them")
            continue
        b, w = (known[n] for n in names)
        if why := refuse(b, w):
            print(f"  {p}: NOT COMPARED, {why}")
            continue
        ok.append((w, [b]))
        print(f"  {p}: {b.where}, {clock(b)}, {b.count} and {w.count} windows; GPU {b.gpu:.1f} -> {w.gpu:.1f} ms" +
              (", a test setting changes the shadow map" if shadow_test(b, w) else "" if same_shadows(b, w) else
               f"; the shadow map had other work ({b.shadow_tris:.0f} k triangles, {w.shadow_tris:.0f} k)"))
        print(f"    before: {', '.join(b.test) or 'no test settings'}; after: {', '.join(w.test) or 'no test settings'}")
    for c in sorted({clock(w) for w, _ in ok}):
        g = [(w, bs) for w, bs in ok if clock(w) == c]
        print(f"\n{c}: {len(g)} pairs; noise is only how much the times moved while standing still")
        rows(g, {k: max((x.spread.get(k, 0) for w, bs in g for x in [w, *bs])) for k in VALUES},
             all(shadow_test(b, w) or same_shadows(b, w) for w, (b,) in g))
        if len(g) < 3: print("  fewer than 3 pairs: hints, not results")
        for i, (w, (b,)) in enumerate(g if all(w.stats for w, _ in g) else []):
            if not i: print("\n  counted by the GPU, indirect draws included")
            for k in ("depth prepass + main", "motion vectors", "shadow map"):
                print(f"  pair {i + 1}, {k:21}" + "; ".join(f"{n} {x:.0f} -> {y:.0f}" for n, x, y in zip(COUNTS, b.shaded[k], w.shaded[k]) if x and y))
    if ok and not all(w.stats for w, _ in ok):
        print("  how much was culled is not known: that takes gpu_profile = 2 in both runs")
    return bool(ok)


def high(xs):                                              # 9 of 10 are below
    xs = sorted(xs); return xs[int(0.9 * (len(xs) - 1) + 0.5)]


def usable(w): return bool(w.gpu and w.ref and w.moved[0] < 0.3 and w.moved[1] < 3)


def route_table(new, old):
    """bench = island (IslandRoute.cs) in two builds: the same views on the same level, without any option."""
    parts = lambda r: [w for w in r["ab"] if w.spot and w.word == "base" and usable(w)]
    said = False
    for r in old:
        for spot in sorted({w.spot for w in parts(new)} & {w.spot for w in parts(r)}, reverse=True):
            a, b = [w for w in parts(r) if w.spot == spot], [w for w in parts(new) if w.spot == spot]
            print(f"\nview {spot}: {r['name']} (before, {len(a)} parts) against {new['name']} (now, {len(b)} parts)")
            why = None
            if {w.where for w in a} != {w.where for w in b}: why = "another level"
            elif len({clock(w) for w in a + b}) > 1 or not near(a[0].ref, b[0].ref, CLOCK_NEAR): why = "another clock"
            elif {w.stats for w in a} != {w.stats for w in b}: why = "gpu_profile = 2 in only one of them"
            elif any(max(abs(x - y) for x, y in zip(a[0].at[:3], w.at[:3])) > 2 for w in a + b): why = "the camera stood more than 2 m away"
            elif r["test"] != new["test"]: why = f"render_test differs ({', '.join(r['test']) or 'none'}; {', '.join(new['test']) or 'none'})"
            elif r["route"] != new["route"]: why = f"other settings ({r['route']}; {new['route']})"
            elif min(len(a), len(b)) < 3: why = "fewer than 3 parts in one of them"
            if why: print(f"  not compared: {why}"); continue
            spread = {}
            for k, f in VALUES.items():
                if any(f(w) is None for w in a + b): spread[k] = None; continue
                spread[k] = max(high([abs(f(w) - statistics.median(map(f, g))) for w in g]) for g in (a, b))
            rows([(w, a) for w in b], spread); said = True
            print("  noise: how far the parts of one run lie apart. Two starts can differ by more: repeat a surprise.")
    return said


def view_table(run):
    """Every pass of the route's views, from the parts without an option: what it costs, and with gpu_profile = 2 what it shades."""
    for spot in sorted({w.spot for w in run["ab"] if w.spot}, reverse=True):
        g = [w for w in run["ab"] if w.spot == spot and w.word == "base" and usable(w)]
        if not g: continue
        med = lambda x: statistics.median(x)
        print(f"\nview {spot} by itself: {len(g)} parts, {clock(g[0])}; {1000 / med([1000 / w.fps for w in g]):.1f} fps, "
              f"{med([1000 / w.fps for w in g]):.1f} ms a frame, slowest part {max(1000 / w.fps for w in g):.1f}; GPU {med([w.gpu for w in g]):.1f} ms")
        print("  pass                                   ms   draws  k tris |  k vert.  on screen  k pixels  layers  ns/vertex  ns/pixel")
        keys = collections.Counter(k for w in g for k in w.each)
        lines = [(k, [med([w.each[k][i] for w in g if k in w.each and w.each[k][i] is not None] or [-1]) for i in range(8)]) for k, n in keys.items() if n * 2 > len(g)]
        for (name, size, color, n, sub), (ms, passes, draws, tris, vs, ps, seen, drawn) in sorted(lines, key=lambda x: -x[1][0]):
            if ms < 0.1: continue
            if name == "depth prepass + main": name = "main" if sub == 1 else "after main" if sub else "depth prepass"     # one render pass from 27 Dec on
            w, h = map(int, size.split("x"))
            more = ("" if vs < 0 else f" | {vs:8.0f} {seen:6.0f} {f'{100 * seen / drawn:3.0f}%' if drawn > 0 else '    '} {ps:9.0f} {ps * 1000 / (w * h):7.1f} "
                    f"{ms * 1000 / vs if vs else 0:10.1f} {ms * 1000 / ps if ps else 0:9.1f}")
            print(f"  {name:17}{size:>10}{f' part {sub + 1}' if sub else '':7}{ms:7.2f} {draws:7.0f} {tris:7.0f}{more}")
        if any(w.stats for w in g): print("  layers: how often each pixel of the pass is shaded. ns/vertex, ns/pixel: the whole time over one of them, so an upper limit.\n"
                                          "  A pass held up by pixels costs the same ns/pixel in both views; one held up by geometry the same ns/vertex.")


def shader_table(run):
    """gpu_profile = 3: which shader costs what inside a pass, view by view."""
    for spot in sorted({w.spot for w in run["ab"] if w.spot and w.shaders}, reverse=True):
        g = [w for w in run["ab"] if w.spot == spot and w.word == "base" and usable(w) and w.shaders]
        if not g: continue
        keys = collections.Counter(k for w in g for k in w.shaders); med = statistics.median
        lines = [(k, [med([w.shaders[k][i] for w in g if k in w.shaders]) for i in range(5)]) for k, n in keys.items() if n * 2 > len(g)]
        print(f"\nview {spot}, by shader ({len(g)} parts; the times overlap, so they only show the order):")
        print("  pass          part  shader               ms   draws    tris   k pixels  layers  how")
        for (size, color, part, code, how), (ms, draws, tris, vs, ps) in sorted(lines, key=lambda x: -x[1][0])[:25]:
            w, h = map(int, size.split("x"))
            print(f"  {size:12}{part + 1:6}  {code}{ms:7.2f} {draws:7.0f} {tris:7.0f} {ps / 1000:10.1f} {ps / (w * h):7.2f}  {how}")


def ab_table(run):
    """The options switched on and off in one run (AbTest.cs)."""
    parts = run["ab"]
    turned = lambda a, b: abs((a - b + 180) % 360 - 180)
    def same(a, b):                                        # the same picture but for the option
        return (a.where == b.where and near(a.ref, b.ref, CLOCK_NEAR) and max(abs(x - y) for x, y in zip(a.at[:3], b.at[:3])) < 0.5
                and turned(a.at[3], b.at[3]) < 3 and turned(a.at[4], b.at[4]) < 3)
    good = [usable(w) for w in parts]
    print(f"\nswitched on and off while standing still: {len(parts)} parts of 100 frames, {sum(good)} usable" +
          (f", {len(parts) - sum(good)} left out (the view moved, or no GPU times)" if not all(good) else ""))
    ok, drift = collections.defaultdict(list), collections.defaultdict(list)
    for i, w in enumerate(parts):
        if not good[i]: continue
        step = 2 if w.word == "base" else 1                # a part without it against the ones before and after says how much moves by itself
        around = [parts[j] for j in (i - step, i + step) if 0 <= j < len(parts) and good[j] and parts[j].word == "base" and same(w, parts[j])]
        if w.word != "base" and around: ok[clock(w), w.word, w.spot].append((w, around))
        if w.word == "base" and len(around) == 2:
            for k, f in VALUES.items():
                if all(f(x) is not None for x in (w, *around)): drift[clock(w), w.spot, k].append(abs(f(w) - statistics.mean(map(f, around))))
    for (c, word, spot), g in ok.items():
        spots = {tuple(round(x) for x in w.at[:3]) for w, _ in g}
        print(f"\n{c}, {word}: {len(g)} times, {f'view {spot}' if spot else f'about {len(spots)} spots'}; before = without it, now = with it, noise = the same without any switch")
        rows(g, {k: high(drift[c, spot, k]) if len(drift[c, spot, k]) >= 4 else None for k in VALUES})
        mid = lambda f, ws: statistics.median(map(f, ws)); before = [b for _, bs in g for b in bs]; now = [w for w, _ in g]
        for name, f in (("main pass and prepass", lambda w: w.draws), ("shadow map", lambda w: w.shadow_draws)):
            print(f"  draws, {name}: {mid(f, before):.0f} -> {mid(f, now):.0f}")
        if len(g) < 3: print("  fewer than 3 times: hints, not results")
        if any(w.hidden for w, _ in g): print("  it draws indirectly: only the times count here, and how much was culled takes gpu_profile = 2")
    if parts and not ok: print("  no part with an option has a usable one without it next to it: no statement")
    return bool(ok)


def list_views(r):
    print(f"\nviews of {r['name']}" + (f" ({', '.join(r['test'])})" if r["test"] else ""))
    print("  name        line windows  level      clock          GPU ms  fps  shadow map: draws, k triangles  main: draws, k triangles")
    for v in r["views"]:
        print(f"  {r['id']}#{v.id:<4}{v.line:8}{v.count:8}  {v.where:11}{clock(v):12}{v.gpu:9.1f}{v.fps:5.0f}{v.shadow_draws:19.0f}{v.shadow_tris:15.0f}"
              f"{v.draws:19}{'not known' if v.hidden else v.tris:>13}")


def table(new, build, pool):
    limit, groups = noise(pool), collections.defaultdict(list)
    for w in new:
        if not w.hidden: groups[clock(w), view(w)].append((w, matches(w, pool)))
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
        rows(ok, limit[c])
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
        warn.append("gpu_profile = 2 was on: its counters cost time, so it is only compared with runs that had them too")
    whole = [w for w in run["windows"] if w.whole()]
    ind, asked = [w for w in whole if w.hidden], any(t.startswith("occlusion=") and t != "occlusion=0" for t in run["test"])
    if ind:
        warn.append(f"{len(ind)} of {len(whole)} island windows hold indirect draws ({min(w.indirect or 0 for w in ind)} to {max(w.indirect or 0 for w in ind)} a frame"
                    + (f", in {', '.join(sorted(set().union(*(w.indirect_in for w in ind))))}" if any(w.indirect_in for w in ind) else "") + "), their triangles are not in the log: left out of the comparison by workload, use --same-spot")
    if ind and not asked:
        warn.append("indirect draws without occlusion=1 in the log: not expected, find out where they come from")
    if asked and len(ind) < len(whole):
        warn.append(f"occlusion=1 was set but {len(whole) - len(ind)} of {len(whole)} island windows have no indirect draws: it was not at work there")
    if any(t.startswith(("lod=", "small=")) for t in run["test"]):
        warn.append("lod or small changes how much is drawn, so an equal workload is another view: only --same-spot compares this run")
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
    elif len({round(w.ref, 1) for w in play if w.whole()}) and len({clock(w) for w in play if w.whole()}) > 1:
        warn.append("the clock changed during the run: the two parts are listed apart")
    for c in {clock(w) for w in play if w.whole()}:
        ratio = [w.ms["upscaler 80x45"] / w.ref for w in play if w.whole() and clock(w) == c]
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
    builds = {}                                                    # what the game wrote about its settings: its runs
    print("earlier runs")
    for r in old:
        r["views"] = [] if r["bench"] else views(r["windows"])
        text = "\n".join(r["lines"])
        g = re.findall(r"\[peak-nx\] (graphics set.*)", text)
        key = "; ".join([g[-1] if g else "says nothing", *(n for n, pat in CHANGES[:-1] if re.search(pat, text)),
                         *(f"TEST {t}" for t in r["test"]), *(["TEST gpu_profile = 2"] if any(w.stats for w in r["windows"]) else [])])
        good = sum(v.count for v in r["views"])
        if any(not v.hidden for v in r["views"]): builds.setdefault(key, []).append(r)
        print(f"  {r['name']:16}{len(r['windows']):4} windows, {good:3} usable" + (
            f", {len(r['views'])} views: {', '.join(f'{n} {c}' for c, n in collections.Counter(map(clock, r['views'])).items())}; "
            f"{', '.join(sorted({w.where for w in r['views']}))}" if good else ", benchmark" if r["bench"] else ""))
    pools = [(n, [v for r in rs for v in r["views"] if not v.hidden]) for n, rs in reversed(builds.items())]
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
    said, new = True, []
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
            if not r["windows"] and not r["ab"]:
                print("no frame times: it stopped before the game ran, or the log was cut"); r["views"] = []
                continue
            warn = check(r)
            if any(w.word != "base" for w in r["ab"]): said |= ab_table(r)
            if any(w.spot for w in r["ab"]): view_table(r); shader_table(r); said = True
            if any(w.spot for w in r["ab"]):
                said |= route_table(r, [o for o in old if any(w.spot for w in o["ab"])])
                end = re.findall(r"\[peak-nx\] route: (.*)", "\n".join(r["lines"]))
                if not end or end[-1] != "done": warn.append(f"the route did not finish: {end[-1] if end else 'the log just ends'}")
            if r["bench"]:
                warn.append("benchmark run: not compared"); good = r["views"] = []
            else:
                good = r["views"] = views(r["windows"])
                if not good and not r["ab"]: warn.append("no whole window on an island with GPU times (gpu_profile = 1 is needed): nothing to compare")
            by_load = any(not v.hidden for v in good) and not any(t.startswith(("lod=", "small=")) for t in r["test"])
            for i, (_, pool) in enumerate(pools if by_load else []): said |= table(good, chr(65 + i), pool)
            print("\nwarnings"); print("\n".join("  - " + w for w in warn) or "  none")
    for r in old + new:
        if r["views"] and (a.views or any(v.hidden for v in r["views"]) and not a.same_spot): list_views(r)
    if a.same_spot:
        said = same_spot(a.same_spot, {f"{r['id']}#{v.id}": v for r in old + new for v in r["views"]})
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
