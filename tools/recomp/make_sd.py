#!/usr/bin/env python3
"""Make the folder that goes to /switch/ on the SD card, from the build outputs and your own PEAK install.

usage: make_sd.py <SD card or folder> [--levels all | levels0-31 | none] [--playtest]
Writes <out>/switch/peak-nx: the .nro, lib/, base.apk (PEAK's data) and files/StreamingAssets/maps.
The few files that change with the game's code go to lib/code.apk and win over the ones in base.apk, so a new build
does not need the 1.8 GB again. Files that are already there are not copied again. A FAT32 card is fine: no file is over 4 GB.
"""
import argparse, os, shutil, subprocess, sys, zipfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import peak_paths

ap = argparse.ArgumentParser()
ap.add_argument("out", type=Path)
ap.add_argument("--levels", default="all")
ap.add_argument("--playtest", action="store_true", help="the game plays itself through Title, Airport and a level, and logs what it finds")
a = ap.parse_args()
work = ROOT / "scratch/recomp"
dest = a.out / "switch/peak-nx"
libs = work / "out/arm64-v8a"


def put(f: Path, to: Path):
    if not f.exists():
        sys.exit(f"{f} is missing: build it first (docs/true-recompilation.md)")
    to.parent.mkdir(parents=True, exist_ok=True)
    if to.exists() and to.stat().st_size == f.stat().st_size and abs(to.stat().st_mtime - f.stat().st_mtime) <= 2:   # FAT keeps even seconds
        return
    print("copy", to.relative_to(a.out), f"{f.stat().st_size >> 20} MB")
    part = to.with_name(to.name + ".part")
    shutil.copyfile(f, part)
    os.utime(part, (f.stat().st_mtime,) * 2)
    part.replace(to)


put(ROOT / "switch-loader/peak-nx-recomp.nro", dest / "peak-nx-recomp.nro")
for n in ("libmain.so", "libunity.so", "libil2cpp.so"):
    put(libs / n, dest / "lib" / n)
if (libs / "lib_burst_generated.so").exists():
    put(libs / "lib_burst_generated.so", dest / "lib/lib_burst_generated.so")

pkg = work / "pkg-sd"
subprocess.run([sys.executable, ROOT / "tools/recomp/package_data.py", pkg, "--levels", "none"] + ["--playtest"] * a.playtest, check=True)
apk = pkg / "base.apk"
CODE = [pkg / "assets/bin/Data" / n for n in ("Managed/Metadata/global-metadata.dat", "RuntimeInitializeOnLoads.json",
                                              "ScriptingAssemblies.json", "boot.config", "unity_app_guid")]
files = sorted(f for f in (pkg / "assets").rglob("*") if f.is_file())


def pack(to: Path, what: list[Path], newest: float):
    if to.exists() and to.stat().st_mtime >= newest:
        return
    print("packing", to.name)
    part = to.with_suffix(".part")
    with zipfile.ZipFile(part, "w", zipfile.ZIP_STORED) as z:     # stored: the engine reads its files in place
        for f in what:
            z.write(f, f.relative_to(pkg))
    part.replace(to)


pack(apk, files, max(f.stat().st_ctime for f in files if f not in CODE))
pack(pkg / "code.apk", CODE, max(f.stat().st_ctime for f in CODE))
put(apk, dest / "base.apk")
put(pkg / "code.apk", dest / "lib/code.apk")

if a.levels != "none":
    maps = Path(peak_paths.find_peak_data()) / "StreamingAssets/maps"
    picks = sorted(f for f in maps.glob("levels*.assetbundle") if a.levels in ("all", f.stem))
    if not picks:
        sys.exit(f"no level bundle named {a.levels} in {maps}")
    for f in picks:
        put(f, dest / "files/StreamingAssets/maps" / f.name)
print("ready:", dest)
