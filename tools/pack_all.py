#!/usr/bin/env python3
"""One-command asset packer for PEAK-NX Switch SD card deployment.

Invokes the read-only PEAK asset packers to generate every binary needed under
sdmc:/switch/peak-nx/:
  - ui.pkui       (real Unity Canvas layouts, 46 sprites, DarumaDropOne SDF font)
  - audio.pkau    (41 real PEAK music, ambience, and SFX clips)
  - items.pkit    (18 real 3D PEAK item & scout hand meshes)
  - title.pkscn   (level1 Title Beach scene)
  - airport.pkscn (level3 Airport Terminal scene)
  - level<N>.pkscn + level<N>.pkwo (Island terrain + Luggage/Campfires/Hazards/Biomes)
"""

from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

from peak_paths import find_peak_data


def run_step(label: str, cmd: list[str], env: dict[str, str]) -> None:
    print(f"\n=== [{label}] ===")
    t0 = time.monotonic()
    subprocess.run(cmd, check=True, env=env)
    print(f"--- [{label}] done in {time.monotonic() - t0:.1f}s ---")


def main() -> None:
    ap = argparse.ArgumentParser(description="Pack all PEAK-NX Switch SD card assets in one command")
    ap.add_argument("--out", type=Path, default=Path("scratch/packed"), help="Output directory for packed assets")
    ap.add_argument("--peak-dir", type=Path, default=None, help="Path to Steam PEAK install or PEAK_Data (auto-detected if omitted)")
    ap.add_argument("--levels", type=str, default="0", help="Comma-separated island indices 0..31 to pack (default: 0)")
    ap.add_argument("--lod", type=int, default=1, help="Target LOD level for 3D scene packing (default: 1)")
    ap.add_argument("--skip-scenes", action="store_true", help="Only pack fast assets (ui, audio, items, world)")
    ap.add_argument("--deploy-dir", type=Path, default=None, help="Optional Switch/Ryujinx sdmc:/switch/peak-nx/ dir to copy outputs into")
    ap.add_argument("--nro", type=Path, default=Path("switch-app/build/peak-nx.nro"), help="Optional built NRO to copy when --deploy-dir is set")
    args = ap.parse_args()

    env = os.environ.copy()
    if args.peak_dir is not None:
        env["PEAK_DIR"] = str(args.peak_dir)
    peak_data = find_peak_data(args.peak_dir)
    print(f"Using read-only PEAK_Data: {peak_data}")

    tools_dir = Path(__file__).resolve().parent
    py = sys.executable
    out = args.out
    out.mkdir(parents=True, exist_ok=True)

    levels = [int(x.strip()) for x in args.levels.split(",") if x.strip()]
    for lvl in levels:
        if not (0 <= lvl <= 31):
            raise SystemExit(f"Invalid level index {lvl}; expected 0..31")

    t_all = time.monotonic()
    outputs: list[Path] = []

    ui_out = out / "ui.pkui"
    run_step("UI Pack", [py, str(tools_dir / "pack_ui.py"), "--out", str(ui_out), "--verify"], env)
    outputs.append(ui_out)

    audio_out = out / "audio.pkau"
    run_step("Audio Pack", [py, str(tools_dir / "pack_audio.py"), "--out", str(audio_out), "--verify"], env)
    outputs.append(audio_out)

    items_out = out / "items.pkit"
    run_step("3D Items Pack", [py, str(tools_dir / "pack_items.py"), "--out", str(items_out), "--verify"], env)
    outputs.append(items_out)

    if not args.skip_scenes:
        for sc in ("title", "airport"):
            sc_out = out / f"{sc}.pkscn"
            run_step(f"Scene {sc}", [py, str(tools_dir / "pack_scene.py"), "--scene", sc, "--lod", str(args.lod), "--out", str(sc_out), "--verify"], env)
            outputs.append(sc_out)

    for lvl in levels:
        wo_out = out / f"level{lvl}.pkwo"
        run_step(f"World Level_{lvl}", [py, str(tools_dir / "pack_world.py"), "--level", str(lvl), "--out", str(wo_out), "--verify"], env)
        outputs.append(wo_out)
        if not args.skip_scenes:
            sc_out = out / f"level{lvl}.pkscn"
            run_step(f"Scene Level_{lvl}", [py, str(tools_dir / "pack_scene.py"), "--scene", f"level{lvl}", "--lod", str(args.lod), "--out", str(sc_out), "--verify"], env)
            outputs.append(sc_out)

    if args.deploy_dir is not None:
        args.deploy_dir.mkdir(parents=True, exist_ok=True)
        for p in outputs:
            shutil.copy2(p, args.deploy_dir / p.name)
        if args.nro.is_file():
            shutil.copy2(args.nro, args.deploy_dir / args.nro.name)
        print(f"\nDeployed {len(outputs)} packs (+ NRO if present) to {args.deploy_dir}")

    total_mib = sum(p.stat().st_size for p in outputs) / (1024 * 1024)
    print(f"\nALL PACKS VERIFIED OK ({len(outputs)} files, {total_mib:.2f} MiB) in {time.monotonic() - t_all:.1f}s")


if __name__ == "__main__":
    main()
