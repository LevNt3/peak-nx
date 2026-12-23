# Switch Setup, Asset Pipeline & Usage

Native `libnx` + `deko3d` + `uam` + `audout` C++20 Switch homebrew port (`peak-nx.nro`) paired with read-only `UnityPy` offline asset packers in `tools/`.

## Installed Toolchain (CachyOS / Arch)

| Tool / Package | Version |
| --- | --- |
| `cmake` | `4.5.2` |
| `ninja` | `1.13.2` |
| `aarch64-none-elf-g++` (`devkitA64`) | `16.1.0` |
| `libnx` | `4.12.0-1` |
| `deko3d` | `0.5.0-1` |
| `uam` | `1.1.0-1` |
| `switch-cmake` / `switch-tools` | `1.6.1-1` / `1.13.1-1` |

## Packed SD Card Assets (`sdmc:/switch/peak-nx/`)

Generated read-only into gitignored `scratch/packed/` using `tools/pack_all.py`:

| File | Packer | Format | Contents |
| --- | --- | --- | --- |
| `ui.pkui` | `tools/pack_ui.py` | `PKUI` v3 (~11.1 MiB) | Real Unity Canvas layouts (Pretitle, First-Time Setup, Title, Settings, Boarding Pass), 46 sprites (9-slices, HUD/item icons), `Localized_Text`, `DarumaDropOne-Regular` SDF font |
| `audio.pkau` | `tools/pack_audio.py` | `PKAU` v1 (~8.0 MiB) | 41 real PEAK music tracks, biome ambiences, and SFX clips (24 kHz IMA-ADPCM + PCM16 → 48 kHz stereo `audout`) |
| `items.pkit` | `tools/pack_items.py` | `PKIT` v1 (~741 KiB) | 18 real normalized 3D PEAK item meshes & `Chubby Hand` climbing hands |
| `title.pkscn` | `tools/pack_scene.py` | `PKSC` v2 (~11.8 MiB) | `level1` Title Beach scene (crashed BINGBONG plane, palms, ocean, cliff) |
| `airport.pkscn` | `tools/pack_scene.py` | `PKSC` v2 (~64 MiB) | `level3` Airport Terminal (Gate Kiosk, Passport/Photobooth, Climbing Wall, Basketball) |
| `level0.pkscn` | `tools/pack_scene.py` | `PKSC` v2 (~100 MiB) | `BuildPlayer-Level_0` full 5-biome island at `--lod 1` (also supports `level1`..`level31`) |
| `level0.pkwo` | `tools/pack_world.py` | `PKWO` v2 (~6 KiB) | Exact Luggage, Biome Campfires, Hazards (Urchins/Thorns/Geysers), Summit Peak, and Biome Palettes |

Runtime files created on SD card:
- `settings.cfg` — Look sensitivity, axis invert, FOV, Render Distance (`150m–700m`), Shadow Quality (`OFF`/`LOW`/`MED`/`HIGH`), Master Volume, Jump-to-Climb, Frustum Culling, Perf HUD, Max Unlocked Ascent.
- `profile.cfg` — Scout Skin Color (`0..7`), Total Summits, Best Summit Time, Airport Climbing Wall PB, Total Luggage/Campfires, and 6 Scout Badges.
- `quicksave.dat` — Binary `PKQS` v1 run snapshot created via Pause → `SAVE & RETURN TO TITLE` and resumed via `[Y]` on Title Screen.
- `perf.log` — Live boot, GPU memory, and per-second FPS/draw-call/triangle telemetry.

## Build & Pack Commands

```bash
# 1. Pack & verify all Switch assets in one command (auto-discovers Steam PEAK install read-only)
scratch/.venv/bin/python tools/pack_all.py --out scratch/packed --levels 0

# 2. Build Switch homebrew NRO (output: switch-app/build/peak-nx.nro)
export DEVKITPRO=/opt/devkitpro
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
cmake --build switch-app/build

# 3. Run host C++ self-tests (audio, spatial grid, gameplay/hazards, quicksave/profile)
g++ -std=c++20 -O2 -Wall -Wextra -Iswitch-app/src switch-app/tests/test_core.cpp -o /tmp/test_core -lm && /tmp/test_core
```

## Deploy & Run on Modded Switch / Ryujinx

1. Copy `switch-app/build/peak-nx.nro` and all packed files from `scratch/packed/` to `sdmc:/switch/peak-nx/` (or pass `--deploy-dir` to `tools/pack_all.py`).
2. Or stream `peak-nx.nro` over Wi-Fi via `nxlink` (`Y` in hbmenu):
   ```bash
   /opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> switch-app/build/peak-nx.nro
   ```
3. Always launch hbmenu via **title takeover** (hold `R` while launching a title) so Horizon grants full ~3.2 GiB RAM.
