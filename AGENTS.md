# PEAK Switch Feasibility Workspace

Reverse-engineering and porting/reimplementation feasibility workspace for the Steam build of **PEAK** (`LandCrab / PEAK`), targeting a modded **Nintendo Switch** (Horizon OS, ARM64, ~3.2 GB usable RAM).

## Source Build (Strictly Read-Only)

- **Install path**: `/mnt/sda1/SteamLibrary/steamapps/common/PEAK`
- **Steam AppID / BuildID**: `3527290` / `27441198`
- **Version (`version.txt`)**: `3.2.0--logFile` (`a65c90816`)
- **Unity version (`globalgamemanagers`)**: `6000.3.15f1` (Mono scripting backend)
- **Install size on disk**: `16,493,061,929` bytes (~15.36 GiB / 16.49 GB), dominated by `PEAK_Data/StreamingAssets/maps/` (14.53 GB across 7 UnityFS AssetBundles)

## Workspace Layout

- `decompiled/Assembly-CSharp/` — Decompiled `Assembly-CSharp.dll` (1,165 `.cs` files, `Assembly-CSharp.csproj`)
- `decompiled/Assembly-CSharp-firstpass/` — Decompiled `Assembly-CSharp-firstpass.dll` (16 `.cs` files, DOTween modules + glue)
- `inventory/managed.txt` — Sorted byte-size inventory of all 223 files in `PEAK_Data/Managed/`
- `inventory/plugins.txt` — Sorted byte-size inventory of all 8 files in `PEAK_Data/Plugins/`
- `docs/` — Static analysis and Switch porting assessment docs (`architecture.md`, `platform-blockers.md`, `engine-subsystems.md`)

## Regenerating the Baseline

```bash
/home/skibidilevy/.dotnet/tools/ilspycmd --nested-directories --disable-updatecheck -p \
  -r /mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data/Managed \
  -o decompiled/Assembly-CSharp \
  /mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data/Managed/Assembly-CSharp.dll

/home/skibidilevy/.dotnet/tools/ilspycmd --nested-directories --disable-updatecheck -p \
  -r /mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data/Managed \
  -o decompiled/Assembly-CSharp-firstpass \
  /mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data/Managed/Assembly-CSharp-firstpass.dll
```

Both assemblies decompiled cleanly (exit code 0, `ilspycmd 11.3.0.10298`).

> **Note on un-decompiled custom assemblies:** `PEAK_Data/Managed/` also ships custom studio/porting `.asmdef` DLLs (`Managers.dll`, `Platforms.dll`, `PlatformProviders.dll`, `PortningsbolagetMemory.dll`, `SteamCommon.dll`, `SteamManagerAssembly.dll`, `EpicCommon.dll`, `Photon.dll`, `User.dll`, `Utilities.dll`, `pworld.dll`, `Ashley.MeshSplitter.dll`, and `Zorro.*.dll`). They are listed in `inventory/managed.txt` and intentionally left un-decompiled in this baseline.

## Rules

- Treat `/mnt/sda1/SteamLibrary/steamapps/common/PEAK` as strictly **read-only**.
- Do **not** decompile Unity, System, Mono, or third-party DLLs into this repository.
- Keep analysis focused on **Nintendo Switch (Horizon OS, ARM64, ~3.2 GB usable RAM)** feasibility—do not assume Win32, x86_64, Steamworks, or Switch 2 hardware (even though the codebase references `RuntimePlatform.Switch2`).
- Document platform SDKs (Steamworks, EOS, GDK) purely as porting blockers and interface boundaries; do not add DRM-bypass tooling or emulators.
