<img src="assets/icon.svg" width="64" height="64" alt="peak-nx icon">

# peak-nx

Reverse-engineering workspace, offline asset pipeline, and native **Nintendo Switch** (`libnx` + `deko3d`) homebrew port of **PEAK** (`LandCrab / PEAK`).

Targets modded **Nintendo Switch 1** hardware (Horizon OS, ARM64, ~3.2 GiB usable RAM).

> **Legal notice:** You must supply your own legally owned Steam installation of PEAK. This repository does **not** distribute game assets, packed binaries, keys, or DRM-bypass tools.

> **Changing course:** development has moved from the hand-written `switch-app/` below to a true recompilation of PEAK's own code and engine (`switch-loader/`, `tools/recomp/`). It has not run on a real Switch yet. See [docs/true-recompilation.md](docs/true-recompilation.md).

## Features

- **Native Switch homebrew (`switch-app/`)**: C++20 `libnx` + `deko3d` + `uam` renderer + 48 kHz stereo `audout` audio engine (`peak-nx.nro`).
- **Complete offline solo game loop**:
  - Pretitle (`level0`) → First-Time Setup → live 3D Title Screen (`title.pkscn`, with instant `[Y]` Continue Saved Climb) → Airport Terminal (`airport.pkscn`: Gate Kiosk Boarding Pass, Scout Passport & Badges customization, Timed Climbing Wall Challenge) → Island Climb (`level0`..`level31`, auto-discovered from SD card).
  - Real survival mechanics from PEAK's decompiled C#: Stamina + golden Extra Stamina, Injury, Hunger, Cold, Poison, Caldera Heat, Weight, Pass-Out & Campfire Checkpoint Respawn, Ascent `-1` (Tenderfoot) through `7`, Day/Night cycle + twinkling starfield, 5 Biome Zones (`SHORE`, `TROPICS`, `ALPINE`, `CALDERA`, `THE PEAK`), Marshmallow roasting, 3-slot Hotbar + 4-slot Backpack, 3D dropped items, climbable Rope Spools, Climbing Pitons, Signal Flares, Camp Lantern dynamic point light, real island hazards (Sea Urchins, Poison Thorns, Geysers), Quicksave/Continue, and Summit Rescue Victory.
- **100% real PEAK assets (read-only offline packers in `tools/`)**:
  - `ui.pkui` (`tools/pack_ui.py`): real Unity Canvas `RectTransform` trees, 46 sprites (9-slices, HUD/item icons, `Scouts/UI` SDF masks), `Localized_Text`, and `DarumaDropOne-Regular` SDF font.
  - `audio.pkau` (`tools/pack_audio.py`): 41 real PEAK music tracks, biome ambiences, and SFX clips (IMA-ADPCM + PCM16 @ 24 kHz → 48 kHz stereo mixer).
  - `items.pkit` (`tools/pack_items.py`): 18 real 3D PEAK item meshes & `Chubby Hand` climbing hands tinted with your Scout skin color.
  - `title.pkscn`, `airport.pkscn`, `level<N>.pkscn` (`tools/pack_scene.py`): 16/512-byte-aligned `PKSC` v2 binaries with linear colors, `_TopColor` sand/snow, `GD/Water-GD`, and LOD pruning.
  - `level<N>.pkwo` (`tools/pack_world.py`): exact Luggage, Biome Campfires, Hazards, Summit Peak, and Biome Palette metadata.
  - `tools/pack_all.py`: one-command packer & verifier for every SD card binary.
- **Switch-tuned rendering**: `64m × 64m` XZ spatial render grid, material-sorted opaque batching, configurable light-space texel-snapped sun shadows (`OFF` / `LOW 512` / `MED 1024` / `HIGH 1536`), stylized 3-stop sky dome, tropical foliage wind sway & rolling ocean waves, triplanar/micro-bump/rim shading, ACES filmic tone mapping, and configurable Render Distance (`150m–700m`) + sky-matched fog.

## Repository Layout

- `switch-app/` — C++20 Switch homebrew source (`src/`), GLSL 4.60 Maxwell shaders (`shaders/`), host unit tests (`tests/test_core.cpp`), and `CMakeLists.txt`
- `tools/` — Read-only `UnityPy` asset packers (`pack_all.py`, `pack_scene.py`, `pack_ui.py`, `pack_audio.py`, `pack_items.py`, `pack_world.py`, `peak_paths.py`)
- `docs/` — Static analysis, shader/scene audit, and Switch porting docs
- `inventory/` — Byte-size inventories of `PEAK_Data/Managed/` and `PEAK_Data/Plugins/`
- `decompiled/` *(gitignored, local only)* — Generate it from your own install with the command in `AGENTS.md`; it is never published
- `AGENTS.md` — Guidelines and workspace layout for AI coding agents

## Prerequisites

- A legally owned Steam install of **PEAK** (`AppID 3527290`, tested against version `3.2.0--logFile` / Unity `6000.3.15f1`) — automatically discovered via Steam's `libraryfolders.vdf` or `--peak-dir` / `PEAK_DIR`
- **devkitPro Switch toolchain**: `devkitA64`, `libnx`, `deko3d`, `uam`, `switch-cmake`, `switch-tools` (`DEVKITPRO=/opt/devkitpro`)
- **Build tools**: `cmake` (≥ 3.16), `ninja`
- **Python 3** (for offline asset packing): `UnityPy`, `Pillow`, and `TypeTreeGeneratorAPI`

## Packing Assets, Building & Testing

```bash
# 1. Pack & verify all SD card assets in one command (read-only on your Steam install)
python3 tools/pack_all.py --out scratch/packed --levels 0

# Optional: pack multiple islands (0..31) and copy straight to a Switch/Ryujinx SD folder
# python3 tools/pack_all.py --out scratch/packed --levels 0,1,2 --deploy-dir /path/to/sdcard/switch/peak-nx

# 2. Build Switch homebrew NRO (output: switch-app/build/peak-nx.nro)
export DEVKITPRO=/opt/devkitpro
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
cmake --build switch-app/build

# 3. Run host C++ self-tests (audio mixer, spatial grid, survival/hazards, quicksave & profile)
g++ -std=c++20 -O2 -Wall -Wextra -Iswitch-app/src switch-app/tests/test_core.cpp -o /tmp/test_core -lm && /tmp/test_core
```

## Deploying on Modded Switch

1. Copy the built NRO and packed assets to `sdmc:/switch/peak-nx/`:
   - `peak-nx.nro`, `ui.pkui`, `audio.pkau`, `items.pkit`, `title.pkscn`, `airport.pkscn`, `level0.pkscn`, `level0.pkwo`
   - *(Optional: add any extra `level1.pkscn`/`level1.pkwo` .. `level31` packs — they are auto-detected on the Boarding Pass!)*
2. Or stream `peak-nx.nro` over Wi-Fi from hbmenu (`Y`):
   ```bash
   /opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> switch-app/build/peak-nx.nro
   ```
3. Launch Homebrew Menu via **title takeover** (hold `R` while launching a game) so the app has access to the full ~3.2 GiB RAM instead of applet mode's restricted memory.

Settings, Scout Profile/Badges, Quicksaves, and perf telemetry are stored under `sdmc:/switch/peak-nx/` (`settings.cfg`, `profile.cfg`, `quicksave.dat`, `perf.log`).

## Controls

| Input | Action |
| --- | --- |
| **Left Stick** | Move / climb direction / menu navigation |
| **Right Stick** | Look camera |
| **B** | Jump / ledge mantle / menu back |
| **ZR (hold)** | Grab & climb rock walls, climbing wall, or deployed ropes |
| **L (hold)** | Sprint / climb-boost lunge |
| **ZL (hold)** | Crouch |
| **A** | Interact (Gate Kiosk, Scout Passport, Loot Luggage, Light Campfire, Roast Marshmallow, Rest on Piton, Summit Rescue) |
| **Y** | Use held item (Eat, Drink, Heal, Deploy Rope, Place Piton, Ignite Flare, Toggle Lantern) / Continue Saved Climb on Title |
| **X** | Drop active item in 3D world |
| **D-Pad Left / Right** | Cycle hotbar slots 1–3 |
| **D-Pad Down** | Open Slot 4 Scout Backpack (4 stow slots) |
| **R3** | Toggle free-fly debug camera (`ZL`/`ZR` down/up, `L`/`R` boost) |
| **`+`** | Pause menu (Scout Passport, Settings, Controls Guide, Save & Quit) |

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

PEAK and all associated game assets, code, and trademarks remain the property of their respective copyright holders (LandCrab / Landfall / Aggro Crab) and are excluded from this license.
