#!/usr/bin/env python3
"""Lay out PEAK's data the way Unity's Android player expects it, from your own install (only read).

usage: package_data.py <out dir> [--levels levels0-31 | all | none] [--playtest]
Writes <out>/assets/bin/Data and <out>/StreamingAssets/maps. Files already copied are skipped.
"""
import hashlib
import argparse, json, shutil, struct, sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import peak_paths

ap = argparse.ArgumentParser()
ap.add_argument("out", type=Path)
ap.add_argument("--levels", default="levels0-31")
ap.add_argument("--playtest", action="store_true")
a = ap.parse_args()

src = Path(peak_paths.find_peak_data())
work = ROOT / "scratch/recomp"
data = a.out / "assets/bin/Data"
data.mkdir(parents=True, exist_ok=True)


def put(f: Path, to: Path):
    to.parent.mkdir(parents=True, exist_ok=True)
    if to.exists() and to.stat().st_size == f.stat().st_size and to.stat().st_mtime_ns == f.stat().st_mtime_ns:
        return
    shutil.copy2(f, to)


for f in src.iterdir():
    if f.is_file() and f.suffix != ".json" and f.name not in ("boot.config", "app.info", "globalgamemanagers"):
        put(f, data / f.name)
put(src / "Resources/unity_builtin_extra", data / "Resources/unity_builtin_extra")
# PEAK's graphics API list is D3D12, D3D11, Vulkan. This engine only has the last one.
ggm = (src / "globalgamemanagers").read_bytes()
apis = lambda *n: struct.pack("<4i", 3, *n)
assert ggm.count(apis(18, 2, 21)) == 1, "graphics API list not found: another version of PEAK?"
patched = ggm.replace(apis(18, 2, 21), apis(21, 21, 21))
if not (data / "globalgamemanagers").exists() or (data / "globalgamemanagers").read_bytes() != patched:
    (data / "globalgamemanagers").write_bytes(patched)
engine_res = work / "android/Data/Resources/unity default resources"
put(engine_res, data / "unity default resources")
put(engine_res, data / "Resources/unity default resources")
for f in (work / "data").rglob("*"):
    if f.is_file():
        put(f, data / "Managed" / f.relative_to(work / "data"))

# The engine extracts the metadata once and again when this id changes: an old copy with new code crashes at start.
guid = hashlib.md5((data / "Managed/Metadata/global-metadata.dat").read_bytes()).hexdigest()
(data / "unity_app_guid").write_text(guid)
# Horizon has three application cores. Keep the loader's foreground worker
# choice. Smaller TLSF and job blocks limit space pinned after scene loads.
# More 4 MiB bucket blocks let small allocations stay out of TLSF.
(data / "boot.config").write_text(f"""\
gfx-enable-gfx-jobs=1
gfx-enable-native-gfx-jobs=0
wait-for-native-debugger=0
hdr-display-enabled=0
gc-max-time-slice=3
background-job-worker-count=4
memorysetup-main-allocator-block-size=1048576
memorysetup-thread-allocator-block-size=1048576
memorysetup-gfx-main-allocator-block-size=1048576
memorysetup-gfx-thread-allocator-block-size=524288
memorysetup-cache-allocator-block-size=1048576
memorysetup-typetree-allocator-block-size=524288
memorysetup-job-temp-allocator-block-size=524288
memorysetup-job-temp-allocator-block-size-background=262144
memorysetup-bucket-allocator-block-count=8
androidStartInFullscreen=1
androidRenderOutsideSafeArea=1
build-guid={guid}
""")

asm = json.loads((src / "ScriptingAssemblies.json").read_text())
init = json.loads((src / "RuntimeInitializeOnLoads.json").read_text())
extra = ["PeakNx.Platform"] + (["PlayTest"] if a.playtest else [])
asm["names"] += [n + ".dll" for n in extra]
asm["types"] += [16] * len(extra)
init["root"].append(dict(assemblyName="PeakNx.Platform", nameSpace="PeakNx", className="ConsolePad", methodName="Boot", loadTypes=1, isUnityClass=False))
if a.playtest:
    init["root"].append(dict(assemblyName="PlayTest", nameSpace="", className="PlayTest", methodName="Boot", loadTypes=0, isUnityClass=False))
(data / "ScriptingAssemblies.json").write_text(json.dumps(asm))
(data / "RuntimeInitializeOnLoads.json").write_text(json.dumps(init))

if a.levels != "none":
    maps = src / "StreamingAssets/maps"
    picks = [f for f in maps.glob("levels*.assetbundle") if a.levels == "all" or f.stem == a.levels]
    if not picks:
        sys.exit(f"no level bundle named {a.levels} in {maps}")
    for f in picks:
        put(f, a.out / "StreamingAssets/maps" / f.name)
print("packaged", data)
