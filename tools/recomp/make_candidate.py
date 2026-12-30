#!/usr/bin/env python3
"""Makes an install candidate from the last build: make_candidate.py <new folder> <title> --like <earlier candidate>

The folder gets switch/peak-nx (without base.apk and levels, which are on the card), the symbol files for the profile, MANIFEST.txt and
SHA256SUMS. What it replaces on the card is taken from the earlier candidate's manifest: as long as nothing was installed, that is
the same. Local files only; it never writes into a folder that exists. Check it with check_install.py."""
import argparse, shutil, subprocess, sys, tempfile
from pathlib import Path
import check_install as c

ROOT = Path(__file__).resolve().parents[2]
ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("out", type=Path); ap.add_argument("title"); ap.add_argument("--like", type=Path, required=True)
a = ap.parse_args(); out = a.out.absolute()
git = lambda *x: subprocess.run(["git", "-C", ROOT, *x], capture_output=True, text=True, check=True).stdout.strip()
if git("status", "--short", "--untracked-files=no"): sys.exit("uncommitted changes: the manifest could not say what this is")
commit = git("rev-parse", "--short", "HEAD")
before = {i.target: i for i in c.manifest(a.like)[0]}
out.mkdir()                                                     # fails if it is there
with tempfile.TemporaryDirectory(dir=ROOT / "scratch/recomp") as d:
    subprocess.run([sys.executable, ROOT / "tools/recomp/make_sd.py", d, "--levels", "none", "--playtest"], check=True, stdout=subprocess.DEVNULL)
    pack = Path(d) / "switch/peak-nx"
    (pack / "base.apk").unlink(); shutil.move(pack, out / "switch/peak-nx")
shutil.copy2(ROOT / "scratch/recomp/out/arm64-v8a/libil2cpp.sym.so", out); shutil.copy2(ROOT / "switch-loader/peak-nx-recomp.elf", out)

lines = [f"{a.title}", f"Commit {commit}. Not run on a Switch yet, and never measured.", "",
         "HOW TO INSTALL: tools/recomp/check_install.py --help. It needs the card's state first (--ask, --card) and gives the steps.",
         "The files below marked COPY and config.txt are swapped TOGETHER, never one by one. Nothing is overwritten or deleted.",
         "Never install the loader of ../island3:", "  forbidden loader (island3): sha256 6be0adf2120d60cc9ebefbb971bdb0b3f5ec0723300088a3b2e75d4c6e172a8c", ""]
for kind, names in (("COPY", (c.LIB, c.CODE, c.NRO)), ("CHECK", [c.ROOT + "lib/" + n for n in ("libunity.so", "libmain.so", "lib_burst_generated.so")])):
    lines += ["CHECK ONLY: must be on the card already, with this hash. They are not copied.", ""] if kind == "CHECK" else []
    for t in names:
        p, old = out / t[1:], before[t]
        lines += [f"{kind}  {t}", f"  source    {p}", f"  size      {p.stat().st_size}", f"  sha256    {c.sha(p)}"]
        lines += [f"  replaces  {old.old}  (last known)", f"  backup    {old.backup}"] if kind == "COPY" else []
        lines += [""]
        if kind == "CHECK" and old.sha != c.sha(p): sys.exit(f"{t} differs from {a.like.name}: it would have to be copied as well")
lines += [f"base.apk stays on the card ({c.BASE_SIZE} bytes).", "", """CONFIG  /switch/peak-nx/config.txt, made from the card's own: check_install.py <this folder> --config pulled.txt --start route --out new.txt
  bench = island
  ab = haze=1 still=1 occlusion=1
  gpu_profile = 1
  fps = 1

RUN IT (about 10 minutes, nobody plays)
  Hold R while opening a game, start PEAK, put the console down. It goes through the menu and the airport by itself, stands on the
  beach and looks at the mountain and at the sea in turn. At the end PEAK closes.
  It saves nothing: quicksave, progress and settings cannot change while the line is in config.txt.
CANCEL
  Press any button: it stops measuring, puts everything back and PEAK closes. HOME works too.
TO PLAY AGAIN
  Take the line bench = island out (--start 2 makes such a file), or put config.txt.pre-island back. With the line, PEAK plays by itself.

AFTERWARDS
  Pull debug.log into a new folder, e.g. scratch/recomp/console/9, then: python3 tools/recomp/compare_runs.py scratch/recomp/console/9
  Finished: the log has "route: done". Symbols for a profile: libil2cpp.sym.so and peak-nx-recomp.elf in this folder.

ROLL BACK
  check_install.py <this folder> --card card.json --rollback, after reading the card again. It gives back the three .pre-island files and
  config.txt.pre-island, and moves this build aside as *.replaced."""]
(out / "MANIFEST.txt").write_text("\n".join(lines) + "\n")
(out / "SHA256SUMS").write_text("".join(f"{c.sha(p)}  {p.relative_to(out)}\n" for p in sorted(out.rglob("*")) if p.is_file() and p.name != "SHA256SUMS"))
bad = c.check_package(out); print("\n".join(bad) or f"{out}: ready, {sum(i.size for i in c.targets(c.manifest(out)[0])) / 1e6:.0f} MB to copy"); sys.exit(bool(bad))
