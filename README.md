<img src="assets/icon.svg" width="64" height="64" alt="peak-nx icon">

# peak-nx

Reverse-engineering workspace, offline asset pipeline, and native **Nintendo Switch** (`libnx` + `deko3d`) homebrew vertical slice for the Steam build of **PEAK** (`LandCrab / PEAK`).

Targets modded **Nintendo Switch 1** hardware (Horizon OS, ARM64, ~3.2 GiB usable RAM).

> **Legal notice:** You must supply your own legally owned Steam installation of PEAK. This repository does **not** distribute game assets, packed binaries, keys, or DRM-bypass tools.

## Features

- **Native Switch homebrew (`switch-app/`)**: C++20 `libnx` + `deko3d` + `uam` renderer (`peak-nx.nro`).
- **Playable vertical slice flow**: Pretitle → First-Time Setup → live 3D Title Screen → Airport + Boarding Pass Kiosk → `Level_0` climbing with mesh collision and stamina.
- **Data-driven Unity UI (`tools/pack_ui.py`)**: Exports real Unity Canvas `RectTransform` hierarchies, 9-slice sprites, localized text, and SDF font atlases into `ui.pkui` (`PKUI` v3).
- **Compact Switch scene packs (`tools/pack_scene.py`)**: Packs `title`, `airport`, and `level0` read-only from `PEAK_Data` into 16/512-byte-aligned `.pkscn` (`PKSC` v2) binaries.
- **Switch-tuned rendering**: 2048 px texel-snapped sun shadows, stylized sky dome, triplanar/micro-bump/rim shading, ACES filmic tone mapping + vignette, and frustum/distance culling (~45–60 FPS on Tegra X1).

## Repository Layout

- `switch-app/` — C++20 Switch homebrew source (`src/`), GLSL 4.60 Maxwell shaders (`shaders/`), and `CMakeLists.txt`
- `tools/` — Read-only `UnityPy` asset packers (`pack_scene.py`, `pack_ui.py`)
- `docs/` — Static analysis, shader/scene audit, and Switch porting docs
- `inventory/` — Byte-size inventories of `PEAK_Data/Managed/` and `PEAK_Data/Plugins/`
- `decompiled/` — Decompiled `Assembly-CSharp` and 19 studio/porting `.asmdef` assemblies (reference baseline; no Unity/System/third-party DLLs)
- `AGENTS.md` — Guidelines and workspace layout for AI coding agents

## Prerequisites

- A legally owned Steam install of **PEAK** (`AppID 3527290`, tested against version `3.2.0--logFile` / Unity `6000.3.15f1`)
- **devkitPro Switch toolchain**: `devkitA64`, `libnx`, `deko3d`, `uam`, `switch-cmake`, `switch-tools` (`DEVKITPRO=/opt/devkitpro`)
- **Build tools**: `cmake` (≥ 3.16), `ninja`
- **Python 3** (for offline asset packing): `UnityPy`, `Pillow`, and `TypeTreeGeneratorAPI` (used by `tools/pack_ui.py`)

## Packing Assets & Building

> **Note:** `tools/pack_scene.py` and `tools/pack_ui.py` currently define `PEAK_DATA` at line 26; adjust it to point at your local `PEAK/PEAK_Data` directory before running them.

```bash
# 1. Pack scenes and UI read-only into gitignored scratch/packed/
python3 tools/pack_scene.py --scene title   --out scratch/packed/title.pkscn   --verify
python3 tools/pack_scene.py --scene airport --out scratch/packed/airport.pkscn --verify
python3 tools/pack_scene.py --scene level0  --out scratch/packed/level0.pkscn  --lod 1 --verify
python3 tools/pack_ui.py                    --out scratch/packed/ui.pkui       --verify

# 2. Build Switch homebrew NRO (output: switch-app/build/peak-nx.nro)
export DEVKITPRO=/opt/devkitpro
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
cmake --build switch-app/build
```

## Deploying on Modded Switch

1. Copy the built binary and your locally packed assets to the SD card:
   - `switch-app/build/peak-nx.nro` → `sdmc:/switch/peak-nx/peak-nx.nro`
   - `scratch/packed/ui.pkui` → `sdmc:/switch/peak-nx/ui.pkui`
   - `scratch/packed/title.pkscn` → `sdmc:/switch/peak-nx/title.pkscn`
   - `scratch/packed/airport.pkscn` → `sdmc:/switch/peak-nx/airport.pkscn`
   - `scratch/packed/level0.pkscn` → `sdmc:/switch/peak-nx/level0.pkscn`
2. Or stream `peak-nx.nro` over Wi-Fi from hbmenu (`Y`):
   ```bash
   /opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> switch-app/build/peak-nx.nro
   ```
3. Launch Homebrew Menu via **title takeover** (hold `R` while launching a game) so the app has access to the full ~3.2 GiB RAM instead of applet mode's restricted memory.

Logs and frame telemetry are printed over `nxlink` and written to `sdmc:/switch/peak-nx/perf.log`.

## Controls

| Input | Action |
| --- | --- |
| **Left Stick** | Move / menu navigation |
| **Right Stick** | Look |
| **A / B** | Jump / interact (Boarding Pass kiosk in Airport) / confirm & back in menus |
| **ZR / R** | Climb (hold) |
| **L / L3** | Sprint (or climb-jump with `L`) |
| **R3** | Toggle free-fly debug camera (`ZL`/`ZR` down/up, `L`/`R` boost) |
| **`+`** | Pause menu |

## Documentation

- [Architecture Overview](docs/architecture.md)
- [Platform Blockers](docs/platform-blockers.md)
- [Engine Subsystems](docs/engine-subsystems.md)
- [Scene & Shader Audit](docs/scene-and-shader-audit.md)
- [Porting Options](docs/porting-options.md)
- [Vertical Slice Setup](docs/vertical-slice-setup.md)

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for guidelines, rules, and build/test expectations.

## License

Original source code, build scripts, tools, shaders, and documentation authored for `peak-nx` are licensed under the [MIT License](LICENSE).

### Third-Party Notice

PEAK and all associated game assets, trademarks, and decompiled third-party code in `decompiled/` remain the property of their respective copyright holders (LandCrab / Landfall / Aggro Crab) and are excluded from this license.
