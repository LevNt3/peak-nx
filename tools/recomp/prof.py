#!/usr/bin/env python3
"""Where the console's CPU time goes, from the loader's sampler (config.txt: profile = 100, switch-loader/source/sdt_prof.c).

usage: prof.py <folder with prof.bin and prof.map> [--from S] [--to S] [--thread 0] [--top 40] [--under NAME]
Needs the symbols of the same build: libil2cpp.sym.so and peak-nx-recomp.elf in the folder, else those of the last build.
self: the thread was in this function. total: in it or in something it called. --under counts only samples below NAME.
"""
import argparse, bisect, collections, functools, struct, subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT / "scratch/recomp"
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("dir", type=Path)
ap.add_argument("--from", dest="t0", type=float, default=0, help="seconds after start")
ap.add_argument("--to", dest="t1", type=float, default=1e9)
ap.add_argument("--thread", type=int, default=0, help="0 game thread, 1 render thread")
ap.add_argument("--top", type=int, default=40)
ap.add_argument("--under", help="only samples with this text in a function name of the call chain")
a = ap.parse_args()


def symbols(f: Path):
    out = subprocess.run(["nm", "-nC", f], capture_output=True, text=True, check=True).stdout
    rows = [l.split(" ", 2) for l in out.splitlines() if l[0] != " "]
    rows = [(int(v, 16), n) for v, kind, n in rows if kind in "tTwWvV" and not n.startswith("$")]
    return [v for v, _ in rows], [n for _, n in rows]


info = dict(l.split(" ", 1) for l in (a.dir / "prof.map").read_text().splitlines() if " " in l)
own = lambda f: a.dir / f.name if (a.dir / f.name).exists() else f
nro = symbols(own(ROOT / "switch-loader/peak-nx-recomp.elf"))
slide = int(info["nro_anchor"], 16) - nro[0][nro[1].index("sdt_prof_anchor")]
mods = [("nro", slide, 1 << 28, nro)]
for name, f in (("libunity", WORK / "android/Variations/il2cpp/Release/Symbols/arm64-v8a/libunity.sym.so"),
                ("libil2cpp", WORK / "out/arm64-v8a/libil2cpp.sym.so"),
                ("libburst", WORK / "out/arm64-v8a/lib_burst_generated.so")):
    if name not in info:
        continue
    base, size = (int(x, 16) for x in info[name].split())
    mods.append((name, base, size, symbols(own(f))))


@functools.cache
def name(pc: int) -> str:
    for mod, base, size, (at, names) in mods:
        if base <= pc < base + size:
            i = bisect.bisect_right(at, pc - base) - 1
            return f"{names[i][:110] if i >= 0 else '?'} [{mod}]"
    return "outside the modules"


depth = int(info["depth"])
rec = struct.Struct(f"<II{depth}Q")
blob = (a.dir / "prof.bin").read_bytes()
self_, total, n = collections.Counter(), collections.Counter(), 0
for thread, ms, *pcs in rec.iter_unpack(blob[:len(blob) // rec.size * rec.size]):
    if thread != a.thread or not a.t0 <= ms / 1000 <= a.t1:
        continue
    chain = [name(p - (i > 0) * 4) for i, p in enumerate(pcs) if p]     # callers: the call, not the return address
    if not chain or a.under and not any(a.under in c for c in chain):
        continue
    n += 1
    self_[chain[0]] += 1
    total.update(set(chain))
print(f"{info.get(f'thread{a.thread}')}: {n} samples, {n / int(info['hz']):.0f} s")
for title, c in (("self", self_), ("total", total)):
    print(f"\n{title}")
    for k, v in c.most_common(a.top):
        print(f"{100 * v / n:6.1f}%  {k}")
