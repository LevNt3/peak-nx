# PEAK Switch Feasibility Workspace

Reverse-engineering and porting/reimplementation feasibility workspace for the Steam build of **PEAK** (`LandCrab / PEAK`), targeting a modded **Nintendo Switch** (Horizon OS, ARM64, ~3.2 GB usable RAM).

## Source Build (Strictly Read-Only)

- **Install path**: Not fixed (do not assume `/mnt/sda1/...`). Use the path provided in the contributor's prompt if given; otherwise, search the machine for the PEAK install directory (`steamapps/common/PEAK` containing `PEAK_Data/`, e.g., via Steam's `libraryfolders.vdf` or common mount/library locations under `~`, `/mnt`, `/media`). If it cannot be found, ask the contributor for the path.
- **Steam AppID / BuildID**: `3527290` / `27441198`
- **Version (`version.txt`)**: `3.2.0--logFile` (`a65c90816`)
- **Unity version (`globalgamemanagers`)**: `6000.3.15f1` (Mono scripting backend)
- **Install size on disk**: `16,493,061,929` bytes (~15.36 GiB / 16.49 GB), dominated by `PEAK_Data/StreamingAssets/maps/` (14.53 GB across 7 UnityFS AssetBundles)

## Workspace Layout

`decompiled/` is gitignored and local only. Regenerate it with the command below if it is missing.

- `decompiled/Assembly-CSharp/` — Decompiled `Assembly-CSharp.dll` (1,165 `.cs` files)
- `decompiled/Assembly-CSharp-firstpass/` — Decompiled `Assembly-CSharp-firstpass.dll` (16 `.cs` files, DOTween modules + glue)
- `decompiled/<StudioAssembly>/` — All 19 custom studio/porting `.asmdef` DLLs (508 `.cs` files total):
  - Porting/platform (10): `Managers`, `Platforms`, `PlatformProviders`, `PortningsbolagetMemory`, `SteamCommon`, `SteamManagerAssembly`, `EpicCommon`, `Photon`, `User`, `Utilities`
  - Landfall/Zorro/world (9): `Zorro.AutoLOD`, `Zorro.ControllerSupport`, `Zorro.Core.Runtime`, `Zorro.JiggleBones`, `Zorro.PhotonUtility`, `Zorro.Settings.Runtime`, `Zorro.UI.Runtime`, `pworld`, `Ashley.MeshSplitter`
- `inventory/managed.txt` — Sorted byte-size inventory of all 223 files in `PEAK_Data/Managed/`
- `inventory/plugins.txt` — Sorted byte-size inventory of all 8 files in `PEAK_Data/Plugins/`
- `tools/pack_scene.py` — Read-only `UnityPy` scene packer exporting `Airport` (`level3`) and `Level_0` (`levels0-31.assetbundle`) into compact `PKSC` v1 binaries under `scratch/packed/`
- `switch-app/` — Minimal `libnx` + `deko3d` + `uam` C++20 Switch homebrew 3D viewer (`peak-nx.nro`, build output in gitignored `switch-app/build/`)
- `switch-loader/` — **Active route**: loader that runs PEAK's recompiled code and Unity's own ARM64 engine on Horizon (`peak-nx-recomp.nro`), see `docs/true-recompilation.md`
- `tools/recomp/` — Recompiles PEAK's IL with Unity's IL2CPP, packs the data and makes the SD card folder
- `docs/` — Static analysis and Switch porting assessment docs (`architecture.md`, `platform-blockers.md`, `engine-subsystems.md`, `scene-and-shader-audit.md`, `porting-options.md`, `vertical-slice-setup.md`)
- `scratch/` *(gitignored)* — Local Python 3.13 venv (`scratch/.venv` with `UnityPy 1.25.4`), analysis scripts/reports, and packed `.pkscn` test binaries

## Regenerating the Baseline

```bash
PEAK_DIR="<path-to-PEAK>"
for asm in Assembly-CSharp Assembly-CSharp-firstpass Managers Platforms PlatformProviders \
  PortningsbolagetMemory SteamCommon SteamManagerAssembly EpicCommon Photon User Utilities \
  Zorro.AutoLOD Zorro.ControllerSupport Zorro.Core.Runtime Zorro.JiggleBones \
  Zorro.PhotonUtility Zorro.Settings.Runtime Zorro.UI.Runtime pworld Ashley.MeshSplitter; do
  /home/skibidilevy/.dotnet/tools/ilspycmd --nested-directories --disable-updatecheck -p \
    -r "$PEAK_DIR/PEAK_Data/Managed" \
    -o "decompiled/$asm" \
    "$PEAK_DIR/PEAK_Data/Managed/$asm.dll"
done
```

All 21 assemblies decompiled cleanly (exit code 0, `ilspycmd 11.3.0.10298`).

## Building the Switch Vertical Slice

```bash
export DEVKITPRO=/opt/devkitpro
cmake -G Ninja -DCMAKE_TOOLCHAIN_FILE=/opt/devkitpro/cmake/Switch.cmake -B switch-app/build -S switch-app
cmake --build switch-app/build
```

## Rules

- Treat the located PEAK install directory (`$PEAK_DIR`) as strictly **read-only**.
- Do **not** decompile Unity, System, Mono, or third-party DLLs into this repository.
- Keep `scratch/`, `decompiled/` and virtualenvs gitignored; never commit extracted game assets, decompiled or generated game code, or Unity binaries.
- Keep analysis focused on **Nintendo Switch (Horizon OS, ARM64, ~3.2 GB usable RAM)** feasibility—do not assume Win32, x86_64, Steamworks, or Switch 2 hardware (even though the codebase references `RuntimePlatform.Switch2`).
- Document platform SDKs (Steamworks, EOS, GDK, Switch) purely as porting blockers and interface boundaries; do not add DRM-bypass tooling or emulators. One exception, approved by the maintainer: the recompiled build runs offline without Steam, through `tools/recomp/platform/OfflinePlatform.cs`. Users still need their own PEAK install.
