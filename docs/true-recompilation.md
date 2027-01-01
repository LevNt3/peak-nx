# True Recompilation Route (Unity IL2CPP → Switch)

Status 2026-12-27. This is the active route; `switch-app/` (the hand-written viewer/reimplementation) is not developed
further. **It runs, renders, and plays cleanly on a real Switch.** A 9,428-frame benchmark (`bench = 1`), a 6,348-frame
stock-clock manual playtest, and a 15,000-frame (~12-minute, sys-clk overclocked) playtest all ran without crashes,
confirming `/dev/urandom`, `lib/code.apk` + `sync_code_metadata()`, the `il2cpp.usym` fix, `RenderTuning.cs`,
`fps = 1`, `profile = 100`, and the `madvise(MADV_DONTNEED)` decommit patch (`0.0%` in profile). The follow-up Burst fix
(`UnityPlayer.loadLibrary` moved ahead of `unity_owns_class` in `dispatch_int`) is built locally in `peak-nx-recomp.nro`
and has not run on the Switch yet.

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

`make_sd.py --levels levels0-31` copies one level bundle instead of all (14.5 GB). The 5 code-dependent metadata/config
files (~25 MB) are also packed into `lib/code.apk`, which the loader overlays on top of the 1.8 GB `base.apk` so code
updates do not need to recopy `base.apk`. `PLAYTEST=1 build_il2cpp.sh` and `make_sd.py --playtest` include `PlayTest.cs`,
which stays asleep unless enabled in `config.txt` or `env.txt` so the same build can be played normally.

Start it with title override (hold R while opening a game), not from the album: it needs the memory of a full application.
Logs are `debug.log`, `wd.log` and `crash.log` in `switch/peak-nx/`.

### `config.txt` settings (`switch/peak-nx/config.txt`)

- `resolution = 720` — render height, `540` to `1080`.
- `buttons = label` — `label` (Switch A acts as A) or `position` (Xbox layout).
- `fps = 1` — show an on-screen FPS counter (`RenderTuning.cs`).
- `profile = <hz>` — sample `UnityMain` and `UnityGfxDeviceWorker` (including `libil2cpp.so`) into `cache/prof.bin` and
  `cache/prof.map`, formatted on PC with `tools/recomp/prof.py <dir> --from S --to S`. `SDT_PROFILE_THREADS=UnityMain,UnityGfxDeviceWorker,sdt-audio`
  in `env.txt` samples the sound thread too (`--thread 2`).
- `gpu_profile = 1` — GPU time per pass in `debug.log`; `2` also counts the vertices, pixels and triangles each pass shades
  (slows the game a little). `4` is `1` and also counts, on one frame in 32, the draws of the prepass and of the lit pass that leave no pixel.
- `early_z = 0`, `trim_shaders = 0` — turn off two savings that are on by default, to compare (see "Island pass").
- `render_test = <words>` — picture trade-offs, all off by default: `lod=0.6` (level of detail), `occlusion=1`, `small=1`
  (tiny objects), `cascades=2`, `shadow=1024`, `upscaler=fsr`, `foliage=1` (foliage and ropes also skip the motion pass).
  `lowwater=0` leaves out the second water plane under the sea.
  `haze=1` changes nothing you can see: it draws the heat haze at strength 0 again, to compare.
  `fade=1` brings back the cross-fade of PEAK's level of detail groups. It is off by default since 31 December 2026 (the maintainer's
  decision): that saves about 7.5 ms a frame at the mountain, and no difference was found in pictures (see "What the offline scene shows").
  Builds up to island10 have it on by default instead and need the line `render_test = fade=0`, which later builds accept too.
- `lift_wind = 1` — the wind of the foliage is worked out per vertex instead of per pixel (`spirv_lift.h`): about 8 ms less GPU time at the mountain.
  Off by default, because the picture is not bit for bit the same.
- `far_mesh = 1` — things far away are drawn with fewer triangles, moved by at most about that many pixels of a 720p picture (see "Simplified far
  meshes"). Off by default: not run on a Switch yet. 2 is visibly too much.
- `early_prepass = 1` — the GPU gets the depth prepass before the lit pass has been recorded (see "Frame pacing"). Needs `early_submit`. The picture stays the same.
  Off by default: not run on a Switch yet.
- `early_submit = 0`, `spare_blocks = 0` — turn off two savings that are on by default and change nothing in the picture (see "Frame pacing").
- `late_free = 4` — memory leaves the GPU's address space that many pictures later instead of at once (0 to 8, at most 64 MB kept). Off by default: it avoided the lost GPU
  (see "The lost GPU") before the cause was known.
- `cpu=`, `gpu=`, `mem=` in `ab`, only together with `bench = island` — tries higher clocks (MHz) through an installed sys-clk (`clocks.h`, not run on a Switch yet). At most
  CPU 1785, GPU 768 and memory 1600, speeds that Nintendo uses itself; anything above is refused, and sys-clk's own limits stay. The entry in sys-clk's `config.ini` is for the title that PEAK
  runs under and is taken out again at the end. That title is the game started to open the homebrew menu, so an entry that stays would speed up that game as well. It ends by itself at 80 °C, or when
  the clocks are not as asked for 12 s, and logs real clocks, temperature, fan and battery. `hold = <seconds>`: the first word for so long at the mountain.
- `bench = turns` — the game plays by itself and turns 60 times from the sea to the mountain, where the GPU was lost twice; nothing is saved.
- `ab = <words>` — while playing on an island, switches each word on and off in turn and measures it (see "Island pass"):
  `haze=1`, `still=1` (still objects draw the motion pass again), `foliage=1`, `occlusion=1`, `lod=`, `small=`, `cascades=`, `shadow=`, `fade=1`, `far_mesh=1`, `early_prepass=1`.
  Words joined with `+` are switched on together: `fade=1+occlusion=1`. To compare the cross-fade: `ab = fade=1` (up to island10: `ab = fade=0`).
  A word whose name is also in `render_test`, or that is on already, is left out, with a line in the log.
- `no_empty_fs = 1` — depth-only passes without a pixel program where it does nothing (see "Pixel programs that do nothing").
- `shader_swap = 1` — use the compute shaders in `switch/peak-nx/shaders/`, made by `tools/recomp/stp_mobile.py`.
- `bench = 1` — run the self-playing graphics benchmark (`PlayTest.cs`, playtest builds only).
- `bench = island` — the game measures the island by itself and closes, about 10 minutes (see "Island pass"). It saves nothing. Take
  the line out again to play.
- `bench = pictures` with `ab = fade=1` — for looking instead of measuring: the camera flies the same way without the word, with it and
  without it again (same spot and same time on the game's clock in every start, so films of two starts can be compared too; `early_prepass=1` gets
  still pictures with the clock stopped instead, which have to be the same), and the game keeps every frame in `files/pictures/` (JPEGs one after another, each after its length in 4 bytes). Saves nothing either.

## Changes to the game

The game's rules, scenes and numbers are untouched (physics stays at 60 Hz and `maxQueuedFrames = 1`). These are the
differences:

- **Platform**: `OfflinePlatform.cs` answers where Steam would. `ConsolePad.cs` feeds the Switch controller into the game's
  own input system.
- **Handheld profile**: the game thinks it runs on a Steam Deck and picks its own settings for that.
- **Level switch** (`LevelSwitch.cs`): the old level is unloaded before the next one loads. PEAK keeps both for a moment.
- **Light maps** (`LightMap.cs`): loaded piece by piece, to stay under the memory limit.
- **Sky and sounds**: uncompressed cube maps of 1024 and up lose their top level. Long sounds stay compressed in memory.
- **Interface images**: those without mipmaps, 512 and up (300 if uncompressed), are halved when they are uploaded, for 720p.
- **Mirror and guidebook**: drawn at 1024x512 and 1200x600 (`Textures.cs`).
- **Graphics tuning** (`RenderTuning.cs`, `Patcher.cs`): verified on Switch — forces URP depth priming, sets main
  shadow map resolution to `1536` (was `2048`), skips the "Scary" full-screen pass when its strength is 0 (~2–3 ms),
  throttles the Airport mirror to visible frames (every 2nd frame within 6 m, every 4th further away), and raises Medium
  render scale from `0.4` to `0.5` while keeping STP upscaling and High soft shadows. Built locally (not run on Switch
  yet, zero visual loss): sets `Shader Graphs_FogFeature` `requirements` from `-1` (Depth|Normal|Color|Motion) to
  `Depth` only, gates `DecalRendererFeature` on demand when active `DecalProjector`s exist (clearing `_DBUFFER_MRT1/2/3`
  so 0-decal scenes switch the `7.1–9.0 ms` `DepthNormals` prepass to `DepthOnly` and drop the 3-texture DBuffer fetches
  in the `12.6 ms` main pass), and sets `depthAttachmentFormat = Depth_32` (`D32_SFLOAT`, 4 B/px vs 8 B/px uncompressed
  `D32_SFLOAT_S8_UINT`; 0 non-UI stencil shaders).
- **Loader fixes**: `lib/code.apk` overrides code-dependent metadata and `sync_code_metadata()` updates
  `files/il2cpp/Metadata/global-metadata.dat` at boot (verified on Switch); `ClassLoader.findLibrary("il2cpp.usym")`
  returns `NULL` and startup deletes any stray `files/il2cpp/il2cpp.usym/base.apk` (verified on Switch); `/dev/urandom`
  reads directly from Horizon RNG (verified on Switch); `engine_patch.c` skips `madvise(MADV_DONTNEED)` in
  `Baselib_Memory_SetPageStateEx(NoAccess)` right before `mprotect(PROT_NONE)` unmaps the pages (verified on Switch:
  `madvise_fake` dropped from `1.8%` to `0.0%`). Built locally (not run on Switch yet): `UnityPlayer.loadLibrary`
  handled before `unity_owns_class` in `jni_fake.c:dispatch_int` so `DVMLoadLibrary` completes and activates
  `lib_burst_generated.so` (172 Burst jobs); `sdt_vulkan.c` promotes `512 KiB..1 MiB` private 2D render targets to
  `prefersDedicatedAllocation = VK_TRUE` so NVK binds Maxwell lossless hardware compression (`C32_2C` / `ZF32_2CZ`) on
  `640×360` render targets (`960 KiB`, previously below NVK's `1 MiB` threshold).
- **Garbage collector**: `patch_gc.py` stops threads through Horizon calls, as signals do not exist there.

Changes to Unity's engine are made in memory at start (`switch-loader/source/engine_patch.c`, each with its reason); the
file on the SD card is Unity's own. Offsets are for this exact version, and the loader refuses any other.

## Measured Switch performance (handheld, 720p, Medium = 0.4 scale, STP)

Measured on real hardware before `RenderTuning.cs` (`ms/frame`; "Combo" = depth priming + low soft shadows + no mirrors):

| Area | Before | Priming only | Combo | Combo at 0.6 scale |
| --- | ---: | ---: | ---: | ---: |
| Airport | 75.0 | 60.1 | 48.9 | 55.0 |
| Beach | ~186 | 121.5 | 100.2 | 109.6 |
| Tropics | 202.5 | 140.3 | 139.8 | 147.9 |
| Alpine | 171.6 | 106.9 | 105.7 | 112.9 |
| Caldera | 163.8 | 157.8 | 155.8 | 163.7 |

Key findings from the run:

- **Depth priming** dropped the Beach main pass from ~119 ms to 16 ms with no visible defects.
- **Upscaling & shadows**: FSR and linear upscaling looked noticeably blurrier than STP; after depth priming, lowering soft
  shadows saved nothing on Beach (16.07 vs 16.06 ms), so High soft shadows and STP are kept. Shadow map `2048` cost 21 ms
  on Beach vs 7.5 ms at `1024` (`1536` is set in `RenderTuning.cs` and not measured yet).
- **Manual playtest with `RenderTuning.cs` (`0.5` scale, 1536 shadows, throttled mirror, handheld stock clocks)**:
  - **Airport**: `16.7–23.3 fps` (`42.9–59.9 ms/f`, avg `20.3 fps` / `49.2 ms/f`; GPU `40.0–46.3 ms`, `UnityMain` 43.5% idle waiting on GPU fences) — **GPU-bound**.
  - **Island (steady, after lightmap load)**: `10.1–12.3 fps` (`81.3–99.0 ms/f`, avg `11.4 fps` / `87.9 ms/f`; GPU `63.6–80.7 ms` avg `70.8 ms`, `UnityMain` 18.8% fence wait / ~71 ms active CPU) — **co-bottlenecked by both CPU and GPU**.
  - The 91,163-sample CPU profile proved two zero-quality-loss CPU bugs: `lib_burst_generated.so` had 0 samples (`findLibrary("_burst_generated")` returned `""`), and `Baselib_Memory_SetPageStateEx` spent 1.7% of `UnityMain` zeroing pages in `madvise_fake` right before `mprotect(PROT_NONE)` unmapped them.
- **Manual playtest with sys-clk overclock + `madvise` patch (`15,000` frames, `145,798` profile samples)**:
  - Fixed full-screen GPU passes (`STP1 160x90`, `1280x720` post) show the overclock turned on mid-Airport around ~145 s (`STP1` dropped `8.15 → 5.45 ms`, `1.49×`); **all 34 island windows ran overclocked** (none at stock).
  - **Airport**: `25.4–26.3 fps` steady at stock (`38.0–39.4 ms/f`, GPU `36.1–37.0 ms`); `36.4 fps` overclocked.
  - **Island turned away (W21)**: `28.9 fps` (`34.6 ms/f`, GPU `28.2 ms`, `905` draws / `832k` tris, `UnityMain` `17.7%` / `6.1 ms` GPU fence wait).
  - **Island facing mountain (W18–19 dense foliage, W42–50 steady mountain)**: `16.6–18.5 fps` (`54.1–60.2 ms/f`, GPU `47.0–55.2 ms`, `3,012–3,849` draws / `2.67–2.96M` tris, `UnityMain` `25.9–33.4%` / `14.2–19.6 ms` idle at GPU fence, `UnityGfxDeviceWorker` `56%` idle) — **solidly GPU-bound**.
  - `madvise_fake` dropped to **`0.0%`** (0 samples), proving the patch worked. `lib_burst_generated.so` still had **`0 / 145,798` samples** because `UnityPlayer` is owned by `unity_jni.c`, so `unity_dispatch_int` intercepted `UnityPlayer.loadLibrary` and returned `0` before `jni_fake.c`'s `act_int` check ran (now fixed in `dispatch_int`, pending hardware verification).
- **Airport mirror flicker while moving away from the glass: likely the redraw rate, not proven, not fixed** (handheld, stock clocks, ~20 fps):
  - Test build B (NVK compression hint from 768 KiB up): still flickers while moving, fine standing still.
  - Test build A (redraw every frame within 10 m, every 4th beyond): the player confirmed no flicker moving sideways right
    next to the mirror, and flicker moving further away. That fits the redraw rate, but distance changes other things too.
  - The logs (stock clocks; 300-frame averages, no distances): build A drew the mirror in up to 0.7 of the frames, so the
    every-frame rule ran for at least 160, 80 and 120 frames of three windows. Build B and the run before never went over
    0.2: they were watched from beyond 6 m at every 4th frame, so there is no close-up comparison at the slow rate.
    With the mirror in view both ran at 19-22 fps (GPU 38-45 ms).
  - From the scene and the code: the mirror camera draws before the main one, in the same frame. `useCameraRot = 0`, so the
    reflection depends on where the camera is, not on where it looks. Distance is measured from the main camera to the
    nearest point of the glass (15 x 7 m), not to its pivot.
  - Next test: compare every 4th frame with a redraw whenever the camera has moved, near and far, in one run.
  - If that still flickers: from about 7 m the 512x256 reflection (PEAK's own texture is 3000x1500, no anti-aliasing here)
    has more detail than the 640x360 picture can show and may shimmer. Less likely, as they should show up close too: the
    mirror's own shadow map, STP following the glass, depth priming in the mirror camera.
  - A redraw costs about 5 ms of GPU time overclocked (7.8 stock), plus its own shadow pass (2.7 ms stock at `2048`).

## Island pass (December 2026, not run on Switch yet)

Where the time goes, measured on the console before these changes (overclocked, facing the mountain, 640x360 to 720p).
The GPU needs 48-61 ms, the game thread about 30 ms, so the GPU sets the speed (16-17 fps). Turned away it is still the
GPU: 28 ms, against 22.5 ms of work on the game thread (71 % of a 31.6 ms frame; it waits for the GPU in the rest). So the
CPU's limit there is about 44 fps, not 30 as written here before. At the mountain the game thread does more per frame
because each longer frame holds more physics steps.

| Pass (best mountain window, 48.4 ms) | ms | Draws | Triangles |
| --- | ---: | ---: | ---: |
| Depth prepass + main | 18.1 | 2,653 | 2.49M |
| Shadow map 1536 | 9.1 | 195 | 0.35M |
| STP upscaler (two parts) | 7.2 | | |
| Motion vectors (up to 10.5 in other windows) | 4.4 | 549 | 0.28M |
| Transparent objects | 3.6 | | |
| 720p effects, interface | 4.5 | | |

On by default, meant to leave the picture as it is:

| Change | Expected (a projection, not a measurement) |
| --- | --- |
| `trim_shaders`: depth-only and shadow shaders lose the colour work whose result is thrown away (foliage shadow shader 1562 to 353 instructions) | shadow map about 9 to 4 ms; prepass less |
| Objects that stand still skip the motion vector pass. Unity works out the same motion from depth; checked in all 87 shaders with this pass: none adds motion of its own (wind included). `GD/FoliageGD` and `W/Peak_Rope` stay, as PEAK's pass for them writes a colour instead of a motion | most of the pass outside foliage |
| `early_z` for motion vector pipelines that do not write depth | small |
| The heat haze pass runs only while there is haze: only the Mesa and Caldera weather has any, elsewhere it copied the 720p picture to itself. Off below half a pixel of movement | about 2 ms at stock clocks (27 December benchmark: a full-screen pass from 5.84 to 3.95 ms), about 1.3 overclocked |
| Decals report themselves; our own search took ~30 ms of the game thread every 30 frames | fewer regular hitches; 0.8 ms per frame on average |
| The driver's "how much memory is free" is counted (`heap_count.h`), no longer found by walking the heap: 27-40 ms on the render thread every 5 seconds, with the heap locked | the other regular hitch gone |

The count is made in newlib's own `_malloc_r`, `_memalign_r`, `_realloc_r` and `_free_r`, under the heap lock; in the
finished loader nothing else calls them. It matters because Unity stops using a memory type when over 92 % of its budget is
used and starts again below 90 %: here, when less than about 98 MB is free (the Island had 305 MB or more). A count that
drifts would move that point. Checked by reading newlib's machine code and with `tests/test_heap_count.c` on a PC, not by
running newlib; `[heap] walked ... the count was off by N bytes` in `debug.log` says how well it holds on the console. The
first N may be a small constant (newlib's own padding), later ones should be about 0. Each allocation takes the heap lock
once more than before; that cost is not measured.

Those two were the only hitches that came back regularly in 172 s of Island profile: 81 and 28 of 30 ms or more. A garbage
collection stopped the game once, for 40 ms.

These add up to maybe 6-11 ms of 48-61 at the mountain, if the projections hold. That is about 2-4 fps.

Tests that change the picture (off by default): `foliage=1` removes the rest of the motion pass. `shader_swap = 1` uses
Unity's own mobile version of STP (15 texture reads instead of 23, projected 2 ms). `lod=0.6` saves only about 6 % of the
triangles in view and `lod=0.5` about 14 % (computed from the real level), because most of them belong to rocks and vines
without levels of detail. `occlusion=1` is the one that could hide those rocks; its own cost is unknown.

Looked at and closed: soft shadow quality, probe blending and small lights (0-2 ms in the benchmark), unused vertex outputs
(NVK drops them), image compression (already on), bounds checks in the driver, compiler flags (`-O2` for Cortex-A57 already;
no stack trace code), scene searches in the game's own code (none per frame).

Also looked at for the CPU, turned away, per frame: garbage collection 0.2 ms, allocation 0.04, logging 0, the fps display and
other IMGUI 0.14, the largest single C# entry point 0.6 (the render pipeline). Physics 3.8 ms, animation 2.1, transform
tracking 1.4, sound 1.0 are Unity's own. Letting resting animators sleep (about 540 in a level, most of them closed luggage,
used spikes and mushrooms) is not worth the risk: 45 on the Beach cost about 0.1 ms more than 20 in the Airport.

Objects standing still, checked again: the engine draws a moving or skinned object in the motion pass even when its material
has the pass off (`FindPasses`, `NodeHasMotion` in libunity), and the GPU Resident Drawer keeps a "moved" flag per object, set
before the same frame is drawn, and regroups objects when a material changes. So shared materials, characters and carried
items keep their real motion. PEAK's nine particle effects and few meshes set to "no motion" are transparent and never were in
this pass. `tools/recomp/check_motion.py` repeats the check after a PEAK update.

### What the offline scene shows (30 December 2026, no console run)

The level's scene file, seen from the benchmark's own spot, was rebuilt on a PC and compared with the console logs. It agrees: 1,551
draws predicted for the main pass at the mountain, 1,551-1,557 measured; 1.12 M solid triangles against 1.16-1.18 M; 65 % of the screen
covered against 62 %. Everything below is one level, one spot.

**Why occlusion culling saved so little.** 81 % of the triangles at the mountain are completely hidden (foliage counted as solid, so a
little too high), yet with `occlusion=1` 694 k were still drawn directly. They fit one group: objects in level of detail groups with an
animated cross-fade, 931 objects with 642 k triangles, against 944 direct draws with 694 k in the log. All the rest gives about 620 draws
(606 indirect in the log). The engine's code says why: the GPU Resident Drawer refuses an object whose level of detail group has
`animateCrossFading` set (`ParallelFilterRenderersAndCollectMaterials` in libunity). Each is a draw of its own, and occlusion culling
cannot reach it. Drawn together they would be 42 draws, 662 instead of 1,551 for the pass. Everything else about PEAK's materials is
fine for it: "supports indirect" there only means a shader without tessellation.

PEAK gains nothing from the fade: of about 41,600 uses of a material in those groups all but 120 (`URP/Lit`) have a shader without one.
The port takes the animated cross-fade off these groups (`NoFade` in `RenderTuning.cs`; `render_test = fade=1` leaves it on). Measured on 31 December (see
"Third run"): 663 draws a pass, as predicted, and 7.5 ms less a frame at the mountain. With `occlusion=1` it is slower. The levels switch in one step
instead of being drawn both for a moment; no difference was found in pictures of two flights (see "Pictures" below).

**Simplified far meshes** (prototype, nothing in the game changed). Unity 6 can keep coarser index lists inside a mesh ("Mesh LOD"); the
engine in this port supports it and PEAK does not use it. Lists that use only existing vertices, so that UVs, normals and materials
stay as they are, were made for 41-44 of the meshes that cost most, each accepted only up to the size on screen where a drawing of it still matches:

| | checked offline |
|---|---|
| triangles at the mountain | 1,237 k -> 835 k (-32 %); other views -14 to -31 % |
| without the meshes that also have colliders | -27 % |
| only those a script may change at run time | -12 % |
| pixels at 640x360 that change by more than 10 % | 0.04 % (turning the camera by 0.05 degrees: about 1 %) |
| full detail after writing and reading the mesh back | identical |
| size | +11 % for those meshes, about 425 KB in all |

By the cost per vertex measured on the console that would be 6-7 ms of GPU time at the mountain: a projection. The drawing has flat
shading and no textures. Open: whether a collider made from such a mesh picks up the coarse lists, whether the GPU Resident Drawer
notices a mesh changed at run time, and how to ship it (the bundles are 14.5 GB). `fade=0` is much less work and comes first.

**Transparent pass.** At sea it is mostly PEAK's water, cut into about 400 small tiles in view. At the mountain there are also 38 jellies of 2,584
triangles each, about 5 pixels big. Why about 2.7 layers are drawn over the sea is not explained by the scene file.

Still open: whether vertex work or triangle setup holds up the geometry (the second benchmark cannot tell) and the shadow map
update rate. PEAK's other full-screen effects were checked for passes that do nothing; none is left. Writing the final picture
straight to the screen after STP could save about 0.7 ms at stock clocks, but means patching URP; not done.

Measuring costs little: `gpu_profile = 1` takes about 0.5 % of the render thread, which is idle more than half of the time.

**Without anybody playing** (builds after island5): `bench = island` with `ab = haze=1 still=1 occlusion=1`, `fps = 1`,
`gpu_profile = 1`. Start PEAK and put the console down. It starts an offline run on Level_144, the level of all earlier console
measurements, looks from the beach at the mountain and out to sea in turn, four times each, with camera and sun standing still, and
measures every word in both views. Any button ends it. It covers the beach only: no climbing, no other biome, no moving camera.

- Nothing is saved: the loader refuses to write, move or delete the quicksave, progress and settings (`no_saves.h`), so it also
  holds after a crash or HOME. It goes on only while the game is offline and alone.
- `compare_runs.py <folder>` prints a table per word and view. For two builds, one run each: `compare_runs.py <new> --base <old>`
  compares the views. It refuses another level, clock, position or other graphics settings.
- `check_install.py ... --config pulled.txt --start route --out new.txt` makes the `config.txt`.
- Nobody is there to close a benchmark that hangs, so the loader does (`bench_guard.c`, only with `bench = island`): 120 s without a
  new frame, 420 s without a first one, or 20 minutes in all (`bench_limit = seconds` shortens that) end PEAK. It asks the system
  first; 10 s later the process ends itself. It cannot help when the Switch's own system hangs. Tried on the
  Switch with `bench_limit = 90`: PEAK ended after 92 s. The Switch then says "The software was closed because an error occurred"; it says
  so after a benchmark that ends by itself too. The guard was not the cause, see "The message after closing".
- Without `ab` it measures only the plain picture: 24 parts, about 4 minutes on the island. With `gpu_profile = 2` the log also has the
  vertices and pixels each pass shades. `compare_runs.py` prints every pass of both views with them, to tell geometry from pixels.
- `gpu_profile = 3` (`--start shaders`) also splits every pass by shader on one frame in 32: `[shader]` lines with the time, draws,
  triangles and pixels of each pixel shader, its SPIR-V hash and how it blends. For the question what covers the sea view.

First run on the console (30 Dec, island6, stock clocks, Medium render scale, Level_144): it finished, 56 of 56 parts count.
Mountain 82.6 ms a frame (12.1 fps; GPU about 71 ms), sea 42.2 ms (23.7 fps; GPU about 33 ms). What each word costs, view by view:

| Word | GPU, mountain | GPU, sea | Frame, mountain | Frame, sea | So |
|---|---|---|---|---|---|
| `haze=1` (haze always drawn, as before) | +2.0 ms in its pass | +2.0 ms | within the noise | +0.6 ms, about the noise | leaving it out stays; the gain in fps is too small to see |
| `still=1` (still objects draw motion vectors, as before) | +2.6 ms in its pass | +0.4 ms | +5.0 ms | within the noise | leaving them out stays: about 0.7 fps at the mountain |
| `occlusion=1` | -1.7 ms in the main pass, +1.1 ms of compute | +1.4 ms | +7.0 ms | +1.2 ms | stays off: it costs 1 fps at the mountain |

Without switching, no frame after loading took longer than 185 ms; frames of 440 to 530 ms (and one of 2.5 s, four pipelines being
built) come only in the windows where `occlusion` was switched. At the mountain the main pass takes 28 ms, the shadow map 12.5 ms.

Second run (30 Dec, same build, clocks and spot, `gpu_profile = 2`, no `ab`): finished, 24 of 24 parts. Mountain 12.0 fps, sea 23.9 fps;
the counters cost under 1 ms. The slowest frame after loading was 176 ms, then 129 ms: the hitches of the first run did come from `occlusion`.

| Pass at the mountain | ms | Vertices | Pixels shaded | Held up by |
|---|---|---|---|---|
| Lit pass | 16.6 | 1.44 M | 0.14 M | geometry about 9.7 ms, pixels about 7 ms |
| Depth prepass | 10.6 | 1.44 M | 2.19 M | geometry, about 9.8 ms |
| Shadow map | 12.5 | 0.23 M | 10.1 M (each pixel 4.3 times) | probably pixels: geometry explains about 1.6 ms |
| Transparent | 9.1 | 0.09 M | 0.95 M (each pixel 4.1 times) | pixels: about 10 ns each in both views |

The sea view shades 0.57 to 0.69 M transparent pixels, but water covers only half the screen (0.115 M). One reason is in PEAK's scene: under
the 1600 visible water pieces (`Misc/WaterMesh`, height 0) lies one more plane with the same see-through material (`Misc/Water/Collision`,
-1 m), and it is drawn too. `lowwater=0` (in `render_test` or `ab`, off by default, in builds after island7) leaves out its picture. The water may look slightly
lighter or clearer without it; nobody has looked at that yet. It saves 1.1 ms of GPU time at the sea (third run). The rest is named below.

Third run (31 Dec, island8, stock handheld clocks, same spot, `gpu_profile = 1`): finished, 72 of 72 parts. Without a switch: mountain 12.0 fps
(83.3 ms, GPU 71.2 ms), sea 23.8 fps (42.1 ms, GPU 33.0 ms). Change against the parts right before and after:

| Word | Frame, mountain | GPU, mountain | Frame, sea | GPU, sea | So |
|---|---|---|---|---|---|
| `fade=0` | -7.5 ms (83.4 to 75.7, about 13.2 fps) | within the noise; shadow map +0.7 ms | within the noise | within the noise | worth having; the default since then |
| `fade=0+occlusion=1` | +11.2 ms | within the noise | +1.7 ms | +1.4 ms | `occlusion` stays off |
| `shadow=1024` | within the noise | -6.2 ms (shadow map 12.5 to 6.9 ms) | within the noise | shadow map -0.3 ms | no fps alone; may count once the CPU is faster. Coarser shadows |
| `lowwater=0` | within the noise | within the noise | -0.8 ms | -1.1 ms | small gain at the sea |

Noise (9 of 10 parts without a switch): frame 1.4 ms and GPU 2.0 ms at the mountain, 0.5 and 0.4 ms at the sea. `fade=0` saves CPU time: the GPU does
the same work, and with 72 ms it is then almost the limit.

Fifth run (31 Dec, island10, same clocks and spot): finished, 40 of 40 parts; mountain without a switch 12.0 fps (83.4 ms, GPU 70.8 ms), sea 24.1 fps.
`fade=0` again saves 7.9 ms at the mountain (83.3 to 75.5 ms, 13.2 fps). `fade=0+shadow=1024` saves 10.9 ms (83.4 to 72.7 ms, **13.8 fps**; GPU -5.2 ms):
together they gain more than each alone. At the sea neither changes the frame time beyond the noise (0.9 ms).

Pictures (31 Dec, island10, `bench = pictures`, `ab = fade=0`): 60 m towards the mountain and 35 m along the beach, 190 frames with the fade, without and
with it again. By the scene data about 400 objects in view change their level of detail on the way, the largest over 300 pixels high. Outside of smoke, fire,
sky and interface the flight without the fade has 25 sudden changes of a 16 x 16 block, the two normal ones 27 and 22. Looked at in detail at the
largest switches: only leaves in the wind and clouds differ. Seen on one beach at one time of day; other biomes were not looked at.

Check of the new default (31 Dec, island10, `render_test = fade=0` in `config.txt`, `bench = island` without `ab`): the setting is read before the first
scene and takes the fade off 1,410, 83 and 11,671 groups as the scenes load. 13.0 fps at the mountain (76.8 ms, 664 draws in the prepass and in the lit pass),
23.6 fps towards the sea. The first of the 12 parts at the mountain took 87.0 ms, the others 74.6 to 77.3 ms. PEAK closed to HOME by itself.

Sixth run (31 Dec, island11 = commit edaa459, the first package built on another computer; no `render_test` line, `ab = fade=1`, same clocks and spot):
finished. The fade is off by itself, again 1,410, 83 and 11,671 groups. Mountain 13.0 fps (77.0 ms, 12 parts of 74.8 to 86.7 ms), with `fade=1` 12.1 fps
(82.9 ms, 4 parts); sea 23.9 fps (41.9 ms), with `fade=1` 24.4 fps (40.9 ms). So the default saves 5.9 ms at the mountain; the 1.0 ms it loses at the sea is close to the noise.
The loader, now compiled with GCC 16.2.0 only, closed PEAK to HOME without an error message, and the saves stayed the same.

### Frame pacing

Unity handed a whole frame to the GPU in one piece, once the render thread had recorded all of it, and the main thread starts a frame when the one
two before it is finished. So a frame took max(GPU, (C + G) / 2, main thread), with G the GPU time and C the time from that start until the
frame was handed over, about 80 ms at the mountain. Three changes (31 Dec, one start each, `bench = island`, `gpu_profile = 1`, stock clocks, medians of 12 parts):

| build and settings | mountain | GPU busy there | sea |
|---|---|---|---|
| island11 | 76.0 ms, 13.2 fps | 70.9 ms | 42.5 ms, 23.5 fps |
| `lift_wind` | 72.4 ms, 13.8 fps | 63.0 ms | 41.7 ms, 24.0 fps |
| `lift_wind`, `early_submit` | 70.0 ms, 14.3 fps | 63.0 ms | 39.6 ms, 25.2 fps |
| `early_submit`, `spare_blocks` (the default now) | 74.7 ms, 13.4 fps | 73.3 ms | 37.0 ms, 27.0 fps |

- `lift_wind`: shadow map 13.0 to 7.1 ms, prepass 11.5 to 9.2, motion vectors 3.0 to 2.4. All three together: see the second table.
- `early_submit = <ms>`: the loader hands over the recorded passes after a pass ends, at most once every so many ms. The GPU starts sooner, but then waits
  about 7 ms in the middle of a frame at the mountain with `lift_wind` on.
- `spare_blocks`: Unity takes and gives back one block of 4.9 MB in every frame. Clearing and mapping it took 4.7 % of the main thread's time, now 0.15 % (`oc_spare.h`).
- `early_prepass = 1` (1 Jan 2027, first tested on a PC; measured on the Switch below): Unity joins prepass and lit pass into one render pass, and the loader can hand work over only
  between two. An empty pass between them (`EarlyPrepass.cs`) keeps them apart, so the GPU can draw the depths while the lit pass is still being recorded. Estimated
  1.5 to 4 ms with `lift_wind`. Checked in Unity's own Linux player with Level_144, the port's graphics settings and the engine's own `GfxDeviceVK::Flush` after every render pass:
  five render passes become six; pictures at four places are the same to the last bit, with it, without it and without any early submit. A stress run under the Vulkan
  validation layer (submit at every chance, the option switched every five frames, sizes and shadow map changed, 400 objects destroyed, the level unloaded and loaded again, three
  rounds) found nothing used after it was freed or reset and lost no device. Unity's own synchronisation reports are there without it too; between prepass and lit pass
  it has no barrier at all when they are joined, and one when they are apart. The engine gives every submit its own fence and frees memory by it.
  One more submit a frame, about 6, is far from the driver's limit of 256 under way. The driver reports a lost device only after a fault of the GPU or 10 s of waiting.
- At the mountain the GPU now limits the frame, at the sea the main thread. Left there: about 2.2 ms a frame waiting for a lock of the sound system
  (`FMOD::SystemI::flushDSPConnectionRequests`). The benchmark's airport windows were not slower, but they are not a fixed measurement.

A later run compared settings within one start (31 Dec, medians of one part each; the first part after the start, 82.5 ms, does not count):

| settings on top of `early_submit`, `spare_blocks` | mountain | GPU busy there | sea |
|---|---|---|---|
| none (the default) | 71.9 ms, 13.9 fps | 70.5 ms | 37.0 and 37.3 ms |
| `lift_wind` | 68.8 ms, 14.5 fps | 61.6 ms | 37.2 ms |
| `lift_wind`, `shadow=1024` | 68.6 ms, 14.6 fps | 58.8 ms | 37.3 ms |

With `lift_wind` on, `shadow=1024` makes the shadow map faster (7.1 to 4.3 ms) but hardly the frame: the GPU then waits longer in the middle of a frame.

**Run of 1 January** (island14 = e996f5a, stock clocks, same spot; changes are against the parts without the option right before and after, in the same start, 3 rounds):

| start | setting | mountain | change | sea |
|---|---|---|---|---|
| 1 | the default | 71.6 ms, 14.0 fps | | 41.4 ms, 24.2 fps |
| 1 | `far_mesh` | 69.1 ms, 14.5 fps | -2.1 (-3.2 to -1.3) | no change |
| 1 | `early_prepass` | 71.1 ms, 14.1 fps | -0.1 (-0.4 to +0.1) | no change |
| 1 | both | 68.4 ms, 14.6 fps | -3.3 (-3.7 to -2.7) | no change |
| 2 | `lift_wind` | 68.3 ms, 14.6 fps | -3.3 against start 1, -4.4 against start 5 | 41.2 ms, 24.2 fps |
| 2 | `lift_wind`, `far_mesh` | 66.1 ms, 15.1 fps | -1.7 (-2.8 to -0.9) | no change |
| 2 | `lift_wind`, `early_prepass` | 63.5 ms, 15.7 fps | **-5.4** (-5.8 to -5.0) | no change |
| 2 | all three | 61.8 ms, 16.2 fps | -7.1 (-7.2 to -7.0) | no change |
| 5 | the default again (2 rounds, then a lost GPU) | 72.7 ms, 13.8 fps | | 40.4 ms, 24.8 fps |

- Two equal starts (1 and 5) differ by 1.0 ms at both views. At the sea every change is within the noise: the GPU does not limit it.
- Why `early_prepass` needs `lift_wind`: with it the GPU stood idle for 6.6 ms in the middle of a frame, waiting for the lit pass; `early_prepass` leaves 0.9 ms. Without `lift_wind` there is hardly a gap to fill.
- Pictures, `early_prepass`: with the clock stopped two pictures with the same setting already differ by 1.23 to 1.34 of 255 on average (not so on a PC), pictures with and without it by 1.20 to 1.33.
  So no change can be seen or measured, but "the same to the last bit" is only shown on the PC.
- Pictures, `lift_wind`: films of two starts at the same clock; no difference found in scenery, leaves and shadows. Fruit in the trees is placed anew in each start.
- Pictures, `far_mesh`: an orange-brown streak about 40 pixels long next to a white pillar on the mountain, in both starts, never without it: a fault, probably a bridge or rope that is
  simplified too far. The pictures on the PC did not show it. It stays off until that is fixed.
- **The GPU was lost again** (`submit returned -4`) in start 5, with no option on, after 400 s. Both losses, this one and the one below, came right after the last part at the sea, when the camera
  turns to the mountain and the work jumps from about 470 to 1,800 draws. Common to both builds: `early_submit` and `spare_blocks`, which are on by default since 31 December, and `gpu_profile = 1`. The same
  turn went well in all other runs. Which of them is to blame, if any, is not known. It does not speak against `early_prepass` by itself, which was off at that moment, but had been used in that start.

**The lost GPU** (1 January 2027: cause found; the fix has not run on a Switch yet).

The run (island15, `bench = turns`, stock clocks): from the sea to the mountain up to 60 times a start, one thing changed each.

| start | turns without a loss | lost |
|---|---|---|
| as installed | 15 | yes |
| `late_free = 4` | 60 | no |
| `early_submit = 0` | 60 | no |
| `spare_blocks = 0` | 2 | yes |
| `gpu_profile = 0` | 10 | yes |

- Proven: all three losses are memory faults of the GPU, and each address lies in a block that had been released 44 to 46 ms before, in the middle of the picture that was being drawn
  (`gpu_fault.c` records this; silent without a loss). `spare_blocks` and the GPU timer are not needed for it, `early_submit` is: with it 5 losses in 46 turns over all runs, without it none in 87
  (by chance: 0.4 %). Memory that goes away four pictures later (`late_free`) avoids it.
- Explanation, from reading the engine, which fits all of that: Unity numbers its submits and marks what a command uses with the number. After a submit its submit thread frees deleted objects whose
  number the GPU has finished. Render jobs mark late, while they record. With one submit a picture that is safe. `early_submit` added submits in the middle, so an object deleted in this picture,
  whose mark was still that of the picture before, was freed while a job recorded its last use. Which objects they were (blocks of 0.6 to 1.6 MB, replaced when the view changes) is not known.
- Fix: an early part carries the number of the picture before, the number goes up only when the picture is complete, and nothing is freed before that, which are the engine's own rules again
  (`submit_part`, `free_finished` in `engine_patch.c`).
- Until that is confirmed `early_submit = 0` in config.txt avoids it. The same 18,000 pictures took 1,052 s with it instead of 992 s (the start with `late_free`), loading included: about 3 ms a picture, or 6 %.
- To confirm: at 5 losses in 46 turns, 27 turns without one speak for the fix with 95 % and 41 with 99 %. 180 would rule out anything above 1.7 %.

The earlier run ended early with a lost GPU device (`submit returned -4`), then a crash in Unity's swap chain. It used two experiments that were
taken out of the code again: switching `lift_wind` during a run, and letting FMOD mix right after the game's sound update. The cause is not proven.
It stopped within about a second of the second one being switched on for the first time; the first one had a real fault as well (it kept
pairs of pipelines by handle and did not forget destroyed ones, so a handle that was used again could bind the wrong pipeline). The defaults do not use either.
Read again later: `lift_wind` did not change at that moment, it was off before and after, and the lost device came before the crash in the swap chain. Nothing in the sound code touches the GPU,
and no write outside its buffers was found. So the log speaks for the sound switch and the code for the pipelines. Mixing in one go could not have worked anyway: a buffer of 10.7 ms takes 8.9 ms
to mix, so there is no gap long enough, and the mixing thread, which runs above the engine's threads, would hardly leave core 2.

The defaults once more (31 Dec, a third start, `gpu_profile = 4`, closed cleanly, 12 parts a view, the first left out): 71.7 ms, 14.0 fps at the mountain and 37.5 ms,
26.7 fps at the sea. The same evaluation gives 75.8 and 76.3 ms for two starts of island11 and 74.4 ms for the other full start with the defaults. So the
defaults save 1.4 to 4.6 ms at the mountain; starts differ by up to 2.7 ms.

**Skipping hidden objects in the lit pass: not worth building.** The idea: the prepass already shows which draws leave no pixel, and since the lit pass only
draws where the depth is equal, such a draw can be left out without changing the picture. Unity's own occlusion adds compute passes and more draws first; this would not.
Measured at the mountain (65 frames, medians): 544 of 662 prepass draws leave no pixel, but they hold only 226 k of 1,153 k triangles (20 %). In the
lit pass it is 580 draws with 371 k (32 %), but which ones is known only after they were drawn. The 81 % of hidden triangles found offline mostly sit in
draws where something else is visible. The lit pass takes 16.8 ms, so even if all of it were vertex work the most to gain is about 3.3 ms, and asking the GPU before each
of 662 draws would cost an estimated 2 to 3 ms (NVK does it with a copy each time). It would also need the results copied inside a render pass, which Vulkan does not allow.
Splitting the big draws needs culling of single objects, which is what Unity's occlusion does and what was slower. Fewer triangles far away
(next) is the better lead.

**Simplified far meshes** (`far_mesh`, 31 Dec, built and tested on a PC; on the Switch it has a visible fault, see "Run of 1 January"). While a level loads, `FarMesh.cs` makes coarser triangle lists from the user's
own meshes with meshoptimizer (`switch-loader/source/far_mesh.cpp`) and adds them to the same mesh as Unity 6 "Mesh LOD"; the engine picks one by size on screen.
Vertices never change, and meshes used by a collider are left alone. Only meshes that a level has at least 40 of are worth the loading time.

- Checked against the costs measured per shader: at 1 pixel about 3.3 to 3.9 ms less GPU time in prepass and lit pass at the mountain, at 0.5 pixel 2.4 to 2.8 ms.
  The earlier estimate of 6 to 7 ms was too high. Expected per frame: about 3 to 3.8 ms on the defaults, about 1.5 to 2.2 ms on top of `lift_wind`.
- Memory: 1.7 MB more in Level_144 (148 meshes), and for a moment while loading up to about 22 MB. Loading: 1.1 s on the laptop, an estimated 4 to 5 s on the Switch.
- Pictures from Unity's own Linux player, clock stopped, seven places on a walk towards the mountain: without `far_mesh` two pictures are identical. With 1 pixel the engine
  draws 20 % fewer triangles over all passes and 0.01 to 0.08 % of the pixels change by more than a tenth; no holes seen between rocks. What can be found: very distant ropes, thinner than
  a pixel, show as a dotted line. With 2 pixels (29 % fewer) they become clear brown streaks. A walk of 25 m in steps of 25 cm,
  with all lists switching at once: as many blocks of the picture change suddenly as without (14,892 and 14,895 of 349,200).
- `check_install.py --start speed0`, `speed1`, `film0`, `film1` make the settings for one comparison with `early_prepass`: measured and filmed, without and with `lift_wind`.

**Zcull** already works in the prepass and not in the lit pass, which loads its depth. `keep_zcull = 1` forces it on there from the loader: at most 1 ms, inside the noise.

**Sound.** The sound thread is busy 83 % of the time on core 2: 57 % of that is decoding compressed (Vorbis) sounds while they play, 13 % a pitch shifter, 8 % reverb. While it
mixes, it holds the lock that the main thread waits for (3.7 % of its time). No gaps on the island. Long sounds are decoded while playing because that saves 237 MB in a level
(`clip_loaded`). Next idea, not built: decode ahead on another core into small buffers, the same samples without the memory. Estimated 1 to 1.5 ms at the sea, nothing at
the mountain, where the GPU is the limit. Plan: Unity's FMOD reaches the decoder only through the callbacks of `FMOD::CodecVorbis` (read, set position, reset, close). The loader can stand in front of
them with a small ring and a lock for each open decoder; a thread below the engine's priority on core 1 fills the rings, a read takes what is there and decodes the rest itself, and a new position,
reset or close empties the ring under the lock. To settle first: whether a decoder shares its file position with others, and what loops ask for. No waiting for the game's update, no change to
buffers or to the mixing thread, so nothing of `sound_gap` comes back.

Pictures of the same flight (`bench = pictures`, `ab = shadow=1024`, `lift_wind = 1`): foliage without holes or missing leaves next to the film of island10,
whose camera stood slightly differently. With `shadow=1024` the shadows of palm leaves are a little softer and small spots of sun on trunks disappear.

Fourth run (31 Dec, `gpu_profile = 3`, `no_empty_fs = 1`): finished. What the shader lines say (times of shaders overlap, so they only
give the order; names come from the length of the program, so a few are guesses):

- Shadow map at the mountain, with `no_empty_fs`: the largest entry is one shader with 5 draws, 56 k triangles and 0.87 M pixels, 6.3 ms.
  It is also the largest in the prepass (4.4 ms). Its length lies between variants of `GD/FoliageGD`: probably the foliage, which can discard.
- Lit pass: `W/Peak_Rock` is first in both views, 10.7 ms at the mountain and 5.4 ms at the sea, there with only 0.10 M pixels.
- Transparent at the sea: water 2.5 ms (0.07 M pixels), `GD/ScreenFog` 1.4 ms and probably `GD/SphereFog` 0.9 ms, both over the whole
  screen. The two fogs are most of the pixels nobody could explain.

1.1 million triangles land on 230,400 pixels, almost five each. The split solves time = a x vertices + b x pixels from the two views; the prepass
and the lit pass give the same a on their own (6.8 and 6.7 ns), which speaks for it. It cannot tell vertex work from triangle setup, and
it does not work for the shadow map (the sea casts other shadows). STP takes a fixed 14 ms in both views.

Test plan by hand, with `fps = 1` and `gpu_profile = 1`:

1. One start with `ab = haze=1 still=1 occlusion=1`. Stand still for 90 seconds facing the mountain, again at two other spots and
   once looking away. Each part takes about 8 seconds at 18 fps; the fps counter shows which one is on. `haze` and `still`
   bring back what this build saves, so for them "more" means the change works. `occlusion` should be "less" to be worth it.
2. One start without `ab`, for the real frame rate: look for ghosting on moving objects, wrong shadows on foliage, and
   haze in a desert.
3. `shader_swap = 1` alone, and `foliage=1`: is the picture as sharp, are leaves steadier or do they smear?
4. If `occlusion` helps: play with it, does anything pop in? And `gpu_profile = 2` once, for what limits the main pass.

`compare_runs.py` prints a table per word of the `ab` run. Each part is compared only with the parts without the word right before
and after it, so sun, clock and spot are the same; parts where the view moved are left out. The noise column is how much
the parts without any word differ from each other. `early_z` and `trim_shaders` are set at the start and cannot be switched this way.

`dotnet run -c Release` in `tools/recomp/platform/tests/` checks on a PC, with stand-ins for Unity, that the haze pass follows the
weather and that every word puts the old state back: at the end, when the view moves, and when the level changes halfway.

`tools/recomp/compare_runs.py <folder with the new debug.log>` compares a run with the earlier ones: GPU time per pass, only
between views with the same clock, draws and triangles, next to how far earlier views scatter without any change. It also
warns about a drifting heap count, heap walks while playing, test settings and changes that left no trace in the log. In
heavy views of the last measured build that scatter is large (GPU 8.8 ms, motion vectors 4.7, main pass 4.3), probably from
moving the camera, so stand still and use at least three spots.

Occlusion culling draws indirectly: the GPU decides how much, and the loader's triangle counts leave those draws out. Such
windows are never matched by triangles. The shadow map's workload is no substitute (it paired different views in 10 of 19
cases of console/7), so the same spots have to be visited in both runs, on the same day (the level changes daily) and at the
same clock. `--views` names every view and `--same-spot 9.1#2=9.2#3` compares two of them. The script refuses another level,
another clock, views without standing still and clearly different shadow maps. At one spot the GPU time without the shadow
map moves by only ~0.1 ms, so small differences show, but coming back to a spot is less exact: visit one twice in the first
run as a control. How much was culled takes `gpu_profile = 2` in both runs (vertices and pixels shaded, triangles left after
clipping; hidden triangles inside the view still count unless they were culled). Tests: `tools/recomp/test_compare_runs.py`.

Before installing a candidate: `tools/recomp/check_install.py <folder>` checks its hashes, that `libil2cpp.so` and `code.apk`
belong together (both hold the same number of methods), and that the loader fits the test. It rehearses the update, breaks it off
after every step and goes back. With `--ask` it lists what to read from the card, with `--card` it says whether that card may be
updated, with `--rollback` how to go back, with `--config` it makes the test's `config.txt` from the card's own. It works on local
files only.

**Do not follow the copy order in the MANIFEST.txt of island4 and island5.** File by file, a break leaves two builds mixed. Their files
and hashes are right; the safe procedure is in `check_install.py --help`:

- `libil2cpp.so`, `code.apk`, the `.nro` and `config.txt` are swapped together: `nx-connect replace-set` if its `status` reports
  `replace_set` and `file_hash` (protocol 11). With an older version upload everything as `.new`, check it, then rename.
- The shader stays out: `replace-set` refuses a set with a file that is not on the card yet, and the test does not read it.
- `config.txt` is made from the card's own. Its backup is `config.txt.pre-island` (`config.txt.old` is taken); if that name is
  taken too, `--config-backup .pre-island2`. Backups are never overwritten or deleted.

Done this way for island6 on 30 December 2026: one `replace-set` of four files, checked by hash afterwards.

**Homebrew list.** sphaira looks for `<folder>/<folder>.nro` first and then skips the rest of that folder, so `peak-nx.nro` (the older
viewer) hid `peak-nx-recomp.nro`. `make_candidate.py` therefore adds the same loader as `/switch/peak-nx-recomp/peak-nx-recomp.nro`, listed
as "PEAK Recompiled". It finds the game in `/switch/peak-nx`, and the two loaders must always be of the same build:
`--listed <sha256 on the card>` puts the copy into the swap.

### The message after closing (31 December 2026)

Whenever PEAK closed by itself, the Switch said "The software was closed because an error occurred". Nothing had crashed: `nx_quit` ended the process
without asking the system. It called `appletExit()` until the last one and expected that to ask. In libnx 4.12 (read from the
code of `libnx.a`) that call only stores a function that asks, for libnx's own exit, which this loader never reaches because the
engine's threads are still running. The next line was `svcExitProcess()`. Now `nx_quit.c` calls the stored function. If the system refuses, or nothing was stored, the
process ends itself as before. A second thread that wants to quit waits 10 s, so that it does not cut the first one off.
`switch-loader/tests/test_nx_quit.c` plays libnx on the PC: the old code fails it, the new one passes. On the Switch (island10) PEAK then
closed by itself straight to HOME, without the message. The game's own Quit button makes the same call (`Application.Quit`); it was not pressed.

### Pixel programs that do nothing (30 December 2026)

`trim_shaders` takes the colour out of the depth prepass and the shadow map, but the empty pixel program stays, and NVK runs it for every
pixel of every solid object: 10 M in the shadow map at the mountain. Worse, PEAK's rock shader (`W/Peak_Rock`) contains a cut-out test, so the GPU
has to run the program before it may write the depth. Its opacity is the constant 1 and the test asks whether that is below a material value,
which is between 0 and 1 in every material, and no script writes a larger one: it never discards.

`no_empty_fs = 1` (off by default) leaves the pixel stage out of depth-only pipelines when it has no effect:

- `spirv_does_nothing` finds shaders without a discard and without writes; test: `switch-loader/tests/test_spirv_empty.sh`.
- `shaders/solid.txt` on the card lists shaders whose discard never happens. To make it, each depth shader was run on the PC with thousands of random
  values from 0 to 1, textures included; one discard and it is not on the list. 19 of 189 are solid, with all of the rock's. 139 can discard
  (foliage, vines, `W/Peak_Standard`, characters), 31 could not be judged. The script is not part of the tools yet.

The depth that gets written is the same, so the picture should be too; nobody has compared it yet.

Measured on 31 December against the run of 30 December with the same view and clocks (two runs of two builds, one with `gpu_profile = 2` and
one with 3, so less certain than a switch within a run): at the mountain the shadow map shades 1.6 M pixels instead of 10.1 M and takes 11.8
instead of 12.5 ms; the prepass shades 0.8 M instead of 2.2 M and takes as long as before (10.7 and 10.6 ms). So the empty programs were
cheap: the estimate that pixels hold up the shadow map holds only for the foliage's cut-out, not for the solid rocks. The frame rate did not change
at the mountain (12.1 and 12.0 fps).

## Memory (4 GB Switch, 2,880 MB heap for an application)

| | MB |
| --- | --- |
| Heap in use on an island | ~2,350 |
| of which graphics | ~970 (peak 989) |
| of which engine and game objects | ~935 (peak 967) |

## Still unverified

1. **Latest build on hardware**: `UnityPlayer.loadLibrary` Burst fix (already copied to Switch), plus the three new zero-visual-loss GPU commits (`sdt_vulkan.c` `512 KiB..1 MiB` Maxwell RT compression, `RenderTuning.cs` `DepthNormals → DepthOnly` + on-demand DBuffer decals, and `D32_SFLOAT` depth attachment).
2. **Optional GPU/quality trade-offs (not applied)**: skipping foliage from the Motion Vectors pass (`2.4 ms` steady mountain / `5.1–7.4 ms` dense foliage GPU pass total) or lowering shadow map `1536 → 1024` (`6.4–10.5 ms` GPU pass at `1536`).
3. **Hardware lifecycle**: HOME menu, sleep, docking, longer play sessions, and shader caches for other level bundles.

## Console versions

PEAK is on Switch 2, PS5 and Xbox Series; there is no Switch 1 version. None is a better source: PS5/Xbox code is x86-64 and
the Switch 2 build targets its own GPU API, all of them encrypted. The Steam build has portable IL and SPIR-V.
