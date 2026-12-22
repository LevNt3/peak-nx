# Switch Vertical Slice Setup & Usage

Minimal `libnx` + `deko3d` + `uam` homebrew viewer (`peak-nx.nro`) paired with a read-only `PKSC` v1 scene packer (`tools/pack_scene.py`) for `Airport` (`level3`) and `Level_0` (`levels0-31.assetbundle`).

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

## Packed Scene Stats (`PKSC` v1, Verified with `--verify`)

Generated read-only into gitignored `scratch/packed/` using `tools/pack_scene.py`:

| Scene | Original Source | Packed `.pkscn` | Meshes | Mats | Textures | Instances | Unique Tris | Instanced Tris |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| `airport` (`level3`) | `level3` (14.5 MiB) + `sharedassets3` (28.3 MiB idx / ~304 MB total) | **14.83 MiB** | 220 (1 fail) | 65 | 8 (BC1=6, BC3=1, RGBA8=1) | 527 (skipped: 310 inactive, 178 LOD) | 312,144 | 595,949 |
| `level0` (`--lod 1`) | `levels0-31.assetbundle` (2,086.7 MiB) | **44.07 MiB** | 3,457 (1 fail) | 549 | 10 (BC1=5, RGBA8=5) | 33,569 (skipped: 4,496 inactive, 35,751 LOD) | 770,875 | 27,162,970 |

Blobs:
- `airport.pkscn`: `vtx=7.42 MiB`, `idx=3.57 MiB`, `tex=3.78 MiB`.
- `level0.pkscn`: `vtx=24.50 MiB`, `idx=8.82 MiB`, `tex=7.50 MiB` (unnamed `192×276` `LightVolume` slices omitted; `--lod 1` prunes redundant LOD children).

> **Known v1 limit:** `tools/pack_scene.py` only probes standard albedo slot names (`_BaseMap`, `_MainTex`, `_AlbedoMap`, `_Albedo`, `_Diffuse`), so custom `W/Peak_*` / `GD/*` materials using other property names render with their material base color until mapped. `level0.pkscn` still holds **27.16M instanced triangles** at LOD 1 — `perf.log` will show real Tegra X1 draw-call/triangle pressure immediately.

## Build Commands

```bash
# 1. Pack Airport and Level_0 (read-only on Steam install; outputs to gitignored scratch/packed/)
scratch/.venv/bin/python tools/pack_scene.py --scene airport --out scratch/packed/airport.pkscn --verify
scratch/.venv/bin/python tools/pack_scene.py --scene level0 --out scratch/packed/level0.pkscn --lod 1 --verify

# 2. Build Switch homebrew NRO (output: switch-app/build/peak-nx.nro, ~337.6 KiB)
export DEVKITPRO=/opt/devkitpro
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
cmake --build switch-app/build
```

Verified build output:
- `switch-app/build/peak-nx.nro` (`345,717` bytes, `NRO0` magic at `0x10`)
- Embedded RomFS shaders: `shaders/basic_vsh.dksh` (`1,280` bytes, `DKSH`), `shaders/basic_fsh.dksh` (`1,536` bytes, `DKSH`)

## Deploy & Test on Modded Switch

1. Copy files to your Switch SD card:
   - `switch-app/build/peak-nx.nro` → `sdmc:/switch/peak-nx/peak-nx.nro`
   - `scratch/packed/airport.pkscn` → `sdmc:/switch/peak-nx/airport.pkscn`
   - `scratch/packed/level0.pkscn` → `sdmc:/switch/peak-nx/level0.pkscn`
   *(Optional: launch `peak-nx.nro` standalone first — it falls back to a built-in procedural 3D mountain mesh if no `.pkscn` files exist.)*
2. Or stream over Wi-Fi via `nxlink` from Homebrew Menu (`Y` in hbmenu):
   ```bash
   /opt/devkitpro/tools/bin/nxlink -s -a <SWITCH_IP> switch-app/build/peak-nx.nro
   ```
3. Launch via **title takeover** (hold `R` while launching a game to open hbmenu with full ~3.2 GiB RAM; applet mode has restricted memory).

## Controls & Telemetry

- **Left Stick:** move camera horizontally
- **Right Stick:** look (yaw/pitch)
- **ZL / ZR:** move down / up
- **L / R (hold):** speed boost (`80 m/s` vs `22 m/s`)
- **Y:** cycle scenes (`airport.pkscn` → `level0.pkscn` → built-in test mountain)
- **X:** toggle frustum culling on/off
- **`+`:** clean exit

Stats are printed live over `nxlink` and appended to `sdmc:/switch/peak-nx/perf.log`:
`[PERF] scene=<name> cull=<0|1> fps=<f> ms=<ms> drawn=<d>/<total> culled=<c> tris=<t> gpu_mib=<g> cpu_mib=<c> tex=<n>(fail=<f>)`
