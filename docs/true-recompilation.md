# True Recompilation Route (Unity IL2CPP → Switch)

Status 2026-12-26. This is the active route; `switch-app/` (the hand-written viewer/reimplementation) is not developed
further. **It has not run on a real Switch yet.** In Ryujinx, with a real Switch's memory size, the game goes from the title
screen to the Airport, loads an island, walks around on it and quits cleanly, with no exceptions and no failed allocations.
Ryujinx cannot show the picture (its Vulkan path stops at the first draws) nor say anything about speed.

## The idea

| Part of PEAK | What runs on the Switch | Rewritten? |
| --- | --- | --- |
| Game code (`Managed/*.dll`, IL) | The same DLLs, compiled to ARM64 by Unity's IL2CPP + NDK clang | No |
| Burst jobs | The same methods, compiled by Unity's own Burst compiler (`tools/recomp/burst`) | No |
| Engine (`UnityPlayer.dll`) | Unity's own ARM64 Android engine, same version (`6000.3.15f1`) | No |
| Shaders | The Vulkan (SPIR-V) variants already in the Steam build | No |
| Scenes, textures, audio, levels | Original files from the user's install | No, see "Changes" |
| Android | A loader (`switch-loader/`): `.so` loading, libc, fake JNI, Vulkan through Mesa NVK | Glue |
| Steam / Epic / Xbox / voice DLLs | x86-64 binaries. An offline platform takes their place (`tools/recomp/platform`) | Glue |

The port is **offline only**: no lobbies, no voice. Achievements and stats are kept in a local file.

## Build

Everything generated stays in the gitignored `scratch/recomp/` (~25 GB). The PEAK install is only read.

```bash
tools/recomp/build_il2cpp.sh             # game code -> libil2cpp.so (downloads Unity + NDK the first time)
tools/recomp/burst/build_burst.sh        # Burst jobs -> lib_burst_generated.so; copy to scratch/recomp/out/arm64-v8a/
export DEVKITPRO=/opt/devkitpro
make -C switch-loader -j                 # loader -> peak-nx-recomp.nro (needs Mesa NVK in scratch/recomp/nvk)
tools/recomp/make_sd.py /path/to/sdcard  # everything -> <sdcard>/switch/peak-nx
```

`make_sd.py --levels levels0-31` copies one level bundle instead of all (14.5 GB). `PLAYTEST=1 build_il2cpp.sh` and
`make_sd.py --playtest` make a build that plays itself through title, Airport and an island and logs what it finds.

Start it with title override (hold R while opening a game), not from the album: it needs the memory of a full application.
Settings are in `switch/peak-nx/config.txt`; logs are `debug.log`, `wd.log` and `crash.log` in the same folder.

## Changes to the game

The game's rules, scenes and numbers are untouched. These are the differences:

- **Platform**: `OfflinePlatform.cs` answers where Steam would. `ConsolePad.cs` feeds the Switch controller into the game's
  own input system.
- **Handheld profile**: the game thinks it runs on a Steam Deck and picks its own settings for that.
- **Level switch** (`LevelSwitch.cs`): the old level is unloaded before the next one loads. PEAK keeps both for a moment.
- **Light maps** (`LightMap.cs`): loaded piece by piece, to stay under the memory limit.
- **Sky and sounds**: uncompressed cube maps of 1024 and up lose their top level. Long sounds stay compressed in memory.
- **Interface images**: those without mipmaps, 512 and up (300 if uncompressed), are halved when they are uploaded, for 720p.
- **Mirror and guidebook**: drawn at 1024x512 and 1200x600 (`Textures.cs`). Not opened in any test yet.
- **Garbage collector**: `patch_gc.py` stops threads through Horizon calls, as signals do not exist there.

Changes to Unity's engine are made in memory at start (`switch-loader/source/engine_patch.c`, each with its reason); the
file on the SD card is Unity's own. Offsets are for this exact version, and the loader refuses any other.

## Memory (4 GB Switch, 2,880 MB heap for an application)

| | MB |
| --- | --- |
| Heap in use on an island | ~2,350 |
| of which graphics | ~970 (peak 989) |
| of which engine and game objects | ~935 (peak 967) |

## Not proven

1. **Any picture through the loader.** NVK works on Switch hardware in other ports; here it has only run up to the draws.
2. **Speed.** Beach biome, 3 cores of a Ryzen 5700X: 3.8–6.4 ms per frame for rendering without game scripts. A Switch
   core is roughly 8–10x slower: 15–30 FPS before tuning is a guess, not a measurement.
3. **Hardware behaviour**: garbage collector stops, many small code mappings, HOME menu, sleep, docking, controllers, sound.

## Console versions

PEAK is on Switch 2, PS5 and Xbox Series; there is no Switch 1 version. None is a better source: PS5/Xbox code is x86-64 and
the Switch 2 build targets its own GPU API, all of them encrypted. The Steam build has portable IL and SPIR-V.
