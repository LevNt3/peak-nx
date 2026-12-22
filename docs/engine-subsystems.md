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
- **Switch Glyph & Gamepad Support:** `InLineInputPrompts.cs`, `Portningsbolaget/PlayerUiButton.cs`, and `Portningsbolaget/PlayerUiSlider.cs` already handle `GamepadType.Switch`. `Portningsbolaget/PlayerUI.cs` reads `Gamepad.current`.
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

## Memory & Asset Budget (~3.2 GB Usable RAM)

| Bucket | Size | Notes |
| --- | ---: | --- |
| `PEAK_Data/StreamingAssets/maps/` | 14.53 GB | 7 unencrypted `UnityFS` bundles (`levels0-31` … `levels192-207`), 1.41–2.19 GB each |
| `PEAK_Data/resources.assets` + `.resS` + `.resource` | 710.5 MB | Always-available resources (loaded on demand / pooled) |
| `PEAK_Data/sharedassets0–4` (`.assets` + `.resS` + `.resource`) | 858.4 MB | Scene dependencies; `sharedassets3` alone is 304.2 MB, `sharedassets4` is 315.1 MB |
| `PEAK_Data/level0–4` + `.resS` | 194.9 MB | `level4` alone is 170.1 MB |
| `PEAK_Data/globalgamemanagers*` | 69.7 MB | Global settings, shaders, assets |
| `PEAK_Data/Managed/` + `Plugins/` | 69.9 MB | Managed DLLs (47.4 MB) + native plugins (22.5 MB) |

**Why ~3.2 GB usable RAM is the #1 technical constraint:**

1. **Bundle granularity:** `MapBundleService.cs` loads an entire **1.41–2.19 GB** `levels*.assetbundle` covering 32 daily maps just to play 1 map. Even compressed on disk, metadata/decompression buffers and resident scene assets (`level4` + `sharedassets4` + `resources` + uncompressed `LightVolume` + grass `ComputeBuffer`s + Unity/URP runtime + Photon/OS overhead) can easily saturate or OOM 3.2 GB unified RAM+VRAM.
2. **Double-buffered/uncompressed assets:** `LightVolume.Bake(skipCompression: true)` and full-resolution `SingleBufferFeature` `RTHandle`s increase peak VRAM pressure on a shared-memory console.
3. **No Addressables granularity:** Because maps are shipped as monolithic 32-level `AssetBundle`s (not per-map bundles), Switch deployment would either require splitting/repacking bundles per level or aggressive texture/mesh downscaling (e.g. `TextureQualitySetting` / mip stripping / ASTC recompression).
4. **Disk/SD size:** 16.49 GB raw install is manageable on a Switch SD card, though PC DXTC/BC textures and uncompressed audio should be audited and transcoded for Switch GPU/RAM limits (BC7/BC3 vs ASTC, `resources.resource` = 175 MB).
