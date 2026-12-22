# Engine Subsystems & Switch Hardware Fit

Assessment against **Nintendo Switch (Horizon OS, Tegra X1 ARM64, Maxwell GPU, ~3.2 GB usable unified RAM+VRAM)**.

## Rendering (URP + Compute + HBAO)

- **Pipeline:** Unity 6 URP (`Unity.RenderPipelines.Universal.Runtime`, `Unity.RenderPipelines.GPUDriven.Runtime`, `Unity.RenderPipelines.Core.Runtime`). `boot.config` enables `gfx-enable-gfx-jobs=1` and `gfx-threading-mode=6` (native graphics jobs) with HDR disabled (`hdr-display-enabled=0`).
- **GPU Resident Drawer / Culling:** `GameBooter.Initialize()` calls `IntegratedGraphicsHelper.DisableGPUCullingIfNecessary()`, which disables `gpuResidentDrawerEnableOcclusionCullingInCameras` on Intel/Vega iGPUs. Tegra X1 Maxwell is far weaker than modern iGPUs and lacks practical headroom for GPU-driven culling.
- **Custom Renderer Features:**
  - `SingleBufferFeature.cs` (`ScriptableRendererFeature` / `ScriptableRenderPass`) allocates full-resolution `RTHandle` temporaries and performs `Blitter.BlitCameraTexture` passes using the legacy `Execute()` path (not URP `RenderGraph`, 0 `RenderGraph` hits in `Assembly-CSharp`).
  - `EyeBlinkController.cs` and `ItemRenderFeatureManager.cs` toggle renderer features on `UniversalRendererData.rendererDataList[0]` at runtime.
- **Compute Shaders & Indirect Drawing:**
  - `GrassRenderer.cs` dispatches a `ComputeShader` per chunk (`MAX_GRASS = 10000`, `148`-byte stride ≈ 1.48 MB/chunk append buffer) and renders via `Graphics.DrawProceduralIndirect`.
  - `BasicGrassSpawner.cs` holds a `ComputeShader` reference and raycasts up to 100k `GrassPoint` entries.
  - `SimpleDrawMesh.cs` uses `Graphics.DrawMeshInstanced`.
- **Post-Processing & Lighting:**
  - `HBAO` (`HBAO.Universal.Runtime`, controlled by `PostHandler.cs` via `AOSetting`) — expensive on Tegra X1 fill-rate/bandwidth; should default off.
  - `LightVolume` (`LightVolume.Runtime`, used in `LevelGeneration.cs`, `AmbienceAudio.cs`, `WindChillZone.cs`) — `LevelGeneration.Generate()` runs `await LightVolume.Instance().Bake(skipCompression: true)` at runtime! Uncompressed light volumes will spike RAM/VRAM usage.
  - `sc.posteffects.runtime`, `Unity.VisualEffectGraph.Runtime`, and `Unity.UnifiedRayTracing.Runtime` are shipped in `Managed/` but have **0 direct hits** in `Assembly-CSharp` (may still be used in scenes/prefabs/shaders).
- **Platform Knobs Already Present:** `Portningsbolaget/CameraPlatformSettings.cs` (AA, post-processing, shadows) and `Portningsbolaget/ParticlePlatformSettings.cs` (stubbed out in the PC build with constant `1f` multipliers).
- **Texture/LOD/Quality Settings:** `SettingsHandler.cs` already exposes `RenderScaleSetting`, `ShadowDistanceSettings`, `TextureQualitySetting`, `LodQuality`, and `AOSetting`. `Zorro.AutoLOD`, `Whinarn.UnityMeshSimplifier.Runtime`, and `Ashley.MeshSplitter` exist in `Managed/` with minimal/no direct game-code calls.

## Input

- **Primary System:** Unity Input System (`Unity.InputSystem`, 21 files) + `Zorro.ControllerSupport` (30 files). `CharacterInput.cs` binds all gameplay actions (`Move`, `Look`, `Jump`, `Sprint`, `Interact`, `Drop`, `Crouch`, `UsePrimary`, `UseSecondary`, `Hotbar1–9`, `SelectSlot*`, `SelectBackpack`, `PushToTalk`, `Ping`, `Emote`, `Pause`) through `InputSystem.actions`.
- **Switch Glyph & Gamepad Support:** `InLineInputPrompts.cs`, `Portningsbolaget/PlayerUiButton.cs`, and `Portningsbolaget/PlayerUiSlider.cs` already handle `GamepadType.Switch`, and `Zorro.ControllerSupport/Zorro/ControllerSupport/InputHandler.cs` returns `true` for `GamepadType.Switch` in `GamepadUsesHaptics()`. **However**, `InputHandler.FindGamepadType()` only recognizes `XInputController`, `DualSenseGamepadHID`, and `DualShockGamepad` on PC — Switch Joy-Con / Pro Controller fall through to `GamepadType.Unkown`. `Portningsbolaget/PlayerUI.cs` reads `Gamepad.current`.
- **Legacy Input Holdovers:** 83 hits across 17 files still call `UnityEngine.Input` (`GetKey`, `GetAxis`, `mousePosition`), mostly debug/editor/tool scripts (`GodCam`, `CinemaCamera`, `DemoScript`, `BingBong*`, `DebugSpawner`, `PrefabTester`), plus `Pretitle.cs` (`Space`/`Escape`), `PointPinger.cs` (`Input.mousePosition`), `CursorAnimation.cs`, and `Knot/*.cs`. These are minor cleanup items compared to graphics/platform blockers.
- **Cursor / Rebinding / Haptics:** `CursorHandler.cs` toggles `Cursor.lockState` only for `KeyboardMouse`. `Rebinding.cs` persists overrides via `PlayerPrefs`. `Assembly-CSharp` has **0 rumble/haptics calls** (`Zorro.ControllerSupport.Rumble` exists in the un-decompiled DLL).

## Audio & Voice

- **Middleware:** Pure **Unity Audio** (`AudioSource`: 64 hits / 43 files, `AudioMixer`: 22 / 5, `AudioClip`: 38 / 11, `AudioReverb*`: 4 / 3). **No FMOD or Wwise.** This is favorable for Switch memory and plugin complexity.
- **Voice Chat:** `PhotonVoice.PUN` (`VoiceClientHandler.cs`, `CharacterVoiceHandler.cs`) uses `AudioMixerGroup`s (`Voice1Effects`–`Voice4Effects`), `OnAudioFilterRead` for mouth/volume metering, and `UnityEngine.Microphone` (`MicrophoneSetting.cs`, `PushToTalkSetting.cs`, `DebugVoiceTester.cs`).
- **Switch Constraints:** `AudioIn.dll`, `opus_egpv.dll`, and `webrtc-audio.dll` are Win64-only, and Switch 1 has no built-in microphone (only USB/headset mics on supported APIs). `DebugVoiceTester.cs` busy-loops on `Microphone.GetPosition(null) <= 0` — dangerous if enabled without a mic.

## Saves & Persistence

- **Settings & Rebinds:** `CustomSettingsSaveLoad.cs` (`ISettingsSaveLoad`), `Rebinding.cs`, `RunSettings.cs`, `LobbyTypeSetting.cs`, `MainMenuPageSelector.cs`, `MapDebugUI.cs`, and `Peak/Network/NetworkingUtilities.cs` all store state in **`PlayerPrefs`** (38 hits / 8 files).
- **Quicksave (`Peak/Quicksave.cs`):** Writes JSON (`JsonUtility.ToJson`) to `Path.Join(Application.persistentDataPath, "quicksave.peak")`. Contains run progress, `SpawnHistory`, `openLuggageViewIds`, loose items, serialized `runSettings`, and per-player binary `reconnectData` + `achievementData`. No `SteamRemoteStorage` / cloud save usage.
- **Switch Implications:** Horizon OS `nn::fs` save data requires pre-declared fixed quotas, explicit mount/commit cycles, and doesn't map directly to ad-hoc Win32 `PlayerPrefs` registry writes or raw `File.WriteAllText`. Both `Quicksave` and `CustomSettingsSaveLoad` need clean single-file commit semantics (fortunately localized to ~2 core classes).

## Memory & Asset Budget (~3.2 GiB Usable RAM)

### On-Disk Sizes (`PEAK_Data/`)

| Bucket | Size | Notes |
| --- | ---: | --- |
| `PEAK_Data/StreamingAssets/maps/` | 14.53 GB | 7 unencrypted `UnityFS` bundles (`levels0-31` … `levels192-207`), 1.41–2.19 GB each |
| `PEAK_Data/resources.assets` + `.resS` + `.resource` | 710.5 MB | Always-available resources (loaded on demand / pooled) |
| `PEAK_Data/sharedassets0–4` (`.assets` + `.resS` + `.resource`) | 858.4 MB | Scene dependencies; `sharedassets3` alone is 304.2 MB, `sharedassets4` is 315.1 MB |
| `PEAK_Data/level0–4` + `.resS` | 194.9 MB | `level4` alone is 170.1 MB |
| `PEAK_Data/globalgamemanagers*` | 69.7 MB | Global settings, shaders, assets |
| `PEAK_Data/Managed/` + `Plugins/` | 69.9 MB | Managed DLLs (47.4 MB) + native plugins (22.5 MB) |

### Measured Asset Footprint (`UnityPy 1.25.4`, 0 Parse Errors)

Generated by gitignored `scratch/inspect_assets.py` (saved to `scratch/asset_report.txt`), metadata/TypeTree-only (no image decode, no extraction):

| Target | Textures (GPU / RGBA32 equiv) | Readable Tex CPU | Meshes (Buf / Readable CPU) | Audio (Comp / PCM / Est RAM) |
| --- | --- | --- | --- | --- |
| `resources.assets` (39.2 MiB idx) | 538: **436.20 MiB** / 2,144.40 MiB | 4: 1.33 MiB | 346 (518k v / 631k t): **26.76 MiB** / 0.61 MiB | 707: 166.98 / 618.28 / **466.82 MiB** (689 `DecompressOnLoad`) |
| `sharedassets4.assets` (102.1 MiB idx) | 48: **72.22 MiB** / 327.88 MiB | 0: 0.00 MiB | 4,321 (2.74M v / 2.53M t): **125.38 MiB** / **80.37 MiB** (4,007 R=1) | 151: 82.45 / 310.35 / **219.54 MiB** (139 `DecompressOnLoad`) |
| `levels0-31.assetbundle` (2,086.7 MiB, 32 scenes) | 38,829: **1,964.68 MiB** / 9,882.84 MiB | **37,930: 1,246.19 MiB** | 4,794 (3.88M v / 4.14M t): **198.05 MiB** / **99.57 MiB** (4,117 R=1) | 812: 254.87 / 940.97 / **692.97 MiB** (780 `DecompressOnLoad`) |

#### Texture Formats in `levels0-31.assetbundle`

| Format | Count | GPU / VRAM | RGBA32 Equiv | Notes |
| --- | ---: | ---: | ---: | --- |
| `BC6H` | 18,957 | 826.57 MiB | 3,306.71 MiB | ~592/scene, **readable** (`m_IsReadable=1`) |
| `BC4` | 18,956 | 413.28 MiB | 3,306.21 MiB | ~592/scene, **readable** (`m_IsReadable=1`) |
| `DXT5` | 481 | 238.82 MiB | 955.25 MiB | Shared textures (mostly `Level_19.sharedAssets`) |
| `DXT1` | 232 | 222.50 MiB | 1,780.01 MiB | Shared textures |
| `RGBA32` | 103 | 186.34 MiB | 186.34 MiB | Uncompressed (`T_Foliage TreeCrown 1/4`, `T_Foliage_Bush`, `MYRES`, `TheBoys*`) |
| `RGB24` | 36 | 48.85 MiB | 198.47 MiB | Uncompressed (`ProceduralSkybox Stars Noise` 2048² = 16 MiB) |
| `BC7` / `Alpha8` / `-1` (3D) | 63 | 28.32 MiB | 149.85 MiB | Includes `256³` `3D_Perlin` (9.14 MiB) |

Note: Tegra X1 Maxwell natively supports BC1–BC7 (and ASTC), so PC BCn textures do **not** need RGBA32 decompression at runtime.

#### Critical Packaging Finding: `Level_19.sharedAssets` & Per-Scene Duplication

Because `levels0-31.assetbundle` has `Dependencies: []` and Unity lists `Level_19.unity`, `Level_21.unity`, `Level_22.unity` first in the manifest:

- **Shared bundle pool** lives inside `BuildPlayer-Level_19.sharedAssets` (687.24 MiB tex, 141.05 MiB mesh, 595.05 MiB audio RAM), `Level_21.sharedAssets` (25.05 / 12.45 / 35.77 MiB), and `Level_22.sharedAssets` (12.56 / 25.65 / 62.15 MiB), plus 1.49 MiB of meshes in `Level_2/5/27.sharedAssets`. Total shared pool = **724.85 MiB tex GPU**, **180.64 MiB mesh GPU** (~99.57 MiB readable CPU), **692.97 MiB audio RAM** — and it heavily **overlaps** `resources.assets` and `sharedassets4.assets` (`T_Foliage TreeCrown 1/4`, `MYRES`, `3D_Perlin`, `TheBoys_Transparent`, `Mt. Spiral`, `BingBong`).
- **Per-scene unique CAB (`BuildPlayer-Level_N`)**: 1,144–1,240 textures (**29.81–51.12 MiB GPU**, median scene `46.97 MiB` tex+mesh GPU, **`46.77 MiB` extra CPU copy** because `BC6H`+`BC4` textures are `m_IsReadable=1`!). Across the 32 scenes, `37,904` textures are duplicated (**1,239.92 MiB** of `BC6H`+`BC4` — avg **38.75 MiB/scene**).
- **Scene object density:** `6,154,399` GameObjects across 32 scenes (**~192,325 GameObjects/scene**, **~18,243 MeshColliders**, **~16,018 CapsuleColliders**, **~13,731 LODGroups**). That puts severe CPU, Transform, and PhysX BVH pressure on Switch 1's Cortex-A57 cores.

### Single-Map RAM/VRAM Estimate (Switch ~3.2 GiB Unified Memory)

| Scenario | Raw Assets | Notes |
| --- | ---: | --- |
| **Deduplicated 1 map (as shipped)** | **1,791.77 MiB (1.75 GiB)** | Shared pool (724.85 tex + 180.64 mesh + 99.57 readable mesh + 692.97 PCM audio) + 1 median scene (46.97 GPU + 46.77 readable CPU) |
| **+ Engine / runtime overhead (est.)** | **+600–1,200 MiB** | Unity 6 + URP, render targets / `SingleBufferFeature`, Mono/IL2CPP heap, ~192k GameObjects + PhysX BVH, `LightVolume.Bake(skipCompression: true)`, grass `ComputeBuffer`s, Photon → **~2.39–2.99+ GiB total** |
| **Naive non-deduplicated worst case** | **3,221.00 MiB (3.15 GiB)** | Before engine overhead, if `resources.assets` (931.72 MiB) + `sharedassets4.assets` (497.51 MiB) stay resident alongside `Level_19.sharedAssets` → **instant OOM** |
| **If textures were RGBA32-expanded** | **3,516.22 MiB (3.43 GiB)** | Textures alone → impossible (avoided by Maxwell BCn/ASTC support) |
| **Optimized 1 map (`CompressedInMemory` audio)** | **1,287.64 MiB (1.26 GiB)** | Keeps Vorbis compressed (`186.84 MiB` vs `690.97 MiB` PCM) → saves **504.13 MiB** |
| **Optimized 1 map (+ strip `m_IsReadable` CPU copies)** | **1,141.30 MiB (1.11 GiB)** | Strips 46.77 MiB/scene `BC6H`/`BC4` + 99.57 MiB mesh CPU copies (saves **146.34 MiB**; compressing the 235.19 MiB `RGBA32`/`RGB24` textures would save ~150+ MiB more) |

**Bottom line:** As shipped, a single map is **marginally over/at the ~3.2 GiB cliff** once engine/PhysX/URP overhead is added (and OOMs instantly if `resources.assets`/`sharedassets4.assets` aren't deduplicated or during map transitions). **With audio switched from `DecompressOnLoad` to `CompressedInMemory`/streaming, `m_IsReadable` stripped, and `RGBA32`/`RGB24` textures compressed, the asset floor drops to ~1.0–1.1 GiB**, making Switch 1 *memory-feasible* on paper — leaving runtime/CPU/GPU (~192k GameObjects, Tegra X1 fill-rate, and lack of Switch SDK/project source) as the harder hurdles.
