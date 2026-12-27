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


def caller(f: Path):
    """What the instruction at an address calls: the target of a BL, 0 for a call through a register, None for no call."""
    d = f.read_bytes()
    phoff, n = struct.unpack_from("<Q", d, 32)[0], struct.unpack_from("<H", d, 56)[0]
    seg = [struct.unpack_from("<IIQQQQ", d, phoff + 56 * i) for i in range(n)]
    code = [(va, va + size, off) for t, flags, off, va, _, size in seg if t == 1 and flags & 1]

    def call(at: int):
        for lo, hi, off in code:
            if lo <= at < hi - 3:
                i = struct.unpack_from("<I", d, off + at - lo)[0]
                if i >> 26 == 0x25:
                    return at + ((i & 0x3FFFFFF ^ 0x2000000) - 0x2000000) * 4
                return 0 if i & 0xFFFFFC1F == 0xD63F0000 else None
        return None
    return call


info = dict(l.split(" ", 1) for l in (a.dir / "prof.map").read_text().splitlines() if " " in l)
own = lambda f: a.dir / f.name if (a.dir / f.name).exists() else f
nro = symbols(own(ROOT / "switch-loader/peak-nx-recomp.elf"))
slide = int(info["nro_anchor"], 16) - nro[0][nro[1].index("sdt_prof_anchor")]
mods = [("nro", slide, 1 << 28, nro, lambda at: 0)]
for name, f in (("libunity", WORK / "android/Variations/il2cpp/Release/Symbols/arm64-v8a/libunity.sym.so"),
                ("libil2cpp", WORK / "out/arm64-v8a/libil2cpp.sym.so"),
                ("libburst", WORK / "out/arm64-v8a/lib_burst_generated.so")):
    if name not in info:
        continue
    base, size = (int(x, 16) for x in info[name].split())
    so = own(f.with_name(f.name.replace(".sym.so", ".so")))
    if not so.exists():
        so = WORK / "out/arm64-v8a" / so.name
    mods.append((name, base, size, symbols(own(f)), caller(so)))


@functools.cache
def name(pc: int) -> str:
    for mod, base, size, (at, names), _ in mods:
        if base <= pc < base + size:
            i = bisect.bisect_right(at, pc - base) - 1
            return f"{names[i][:110] if i >= 0 else '?'} [{mod}]"
    return "outside the modules"


@functools.cache
def start(pc: int) -> int:
    """Where the function around this address begins."""
    for _, base, size, (at, _), _ in mods:
        if base <= pc < base + size:
            i = bisect.bisect_right(at, pc - base) - 1
            return base + at[i] if i >= 0 else 0
    return 0


@functools.cache
def target(pc: int):
    for _, base, size, _, call in mods:
        if base <= pc < base + size:
            t = call(pc - 4 - base)
            return t and base + t
    return None


def chain_of(pcs) -> list:
    """The sampler scans the stack, so besides the callers it picks up data, and return addresses that finished calls
    left behind. A caller has a call in front of the address, and it calls the function below it. Calls through a
    register can go anywhere: they count when no direct call fits. Anything after the last fit is dropped."""
    out, rest = [name(pcs[0])], [p for p in pcs[1:] if p and target(p) is not None]
    here = start(pcs[0])
    while rest:
        i = next((i for i, p in enumerate(rest) if target(p) == here), None)
        if i is None:
            i = next((i for i, p in enumerate(rest) if target(p) == 0), None)
        if i is None:
            break
        out.append(name(rest[i] - 4))
        here, rest = start(rest[i] - 4), rest[i + 1:]
    return out


depth = int(info["depth"])
rec = struct.Struct(f"<II{depth}Q")
blob = (a.dir / "prof.bin").read_bytes()
self_, total, n = collections.Counter(), collections.Counter(), 0
for thread, ms, *pcs in rec.iter_unpack(blob[:len(blob) // rec.size * rec.size]):
    if thread != a.thread or not a.t0 <= ms / 1000 <= a.t1:
        continue
    chain = chain_of(pcs)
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
