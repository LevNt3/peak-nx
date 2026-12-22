# PEAK Architecture Overview

Target build: Steam AppID `3527290`, BuildID `27441198`, `version.txt` `3.2.0--logFile` (`a65c90816`), `LandCrab / PEAK`.

## Build & Runtime Summary

| Property | Value |
| --- | --- |
| Engine | Unity `6000.3.15f1` (`PEAK_Data/globalgamemanagers`) |
| Scripting Backend | Mono (`MonoBleedingEdge/`, 223 managed DLLs, 47.4 MB) |
| Graphics / Threading (`boot.config`) | `gfx-enable-gfx-jobs=1`, `gfx-threading-mode=6`, `hdr-display-enabled=0` |
| Install Size | `16,493,061,929` bytes (~15.36 GiB / 16.49 GB) |
| Game Code Decompiled | `Assembly-CSharp.dll` (1.66 MB, 1,165 `.cs` files), `Assembly-CSharp-firstpass.dll` (80 KB, 16 `.cs` files) |

### Managed Assembly Breakdown (`inventory/managed.txt`)

- **Game (2 DLLs, 1.74 MB):** `Assembly-CSharp.dll`, `Assembly-CSharp-firstpass.dll` (DOTween Pro/module extensions only).
- **Custom studio / porting `.asmdef` (19 DLLs, 541 KB):** `Managers.dll`, `Platforms.dll`, `PlatformProviders.dll`, `PortningsbolagetMemory.dll`, `SteamCommon.dll`, `SteamManagerAssembly.dll`, `EpicCommon.dll`, `Photon.dll`, `User.dll`, `Utilities.dll`, `pworld.dll`, `Ashley.MeshSplitter.dll`, `Zorro.AutoLOD.dll`, `Zorro.ControllerSupport.dll`, `Zorro.Core.Runtime.dll`, `Zorro.JiggleBones.dll`, `Zorro.PhotonUtility.dll`, `Zorro.Settings.Runtime.dll`, `Zorro.UI.Runtime.dll`.
- **UnityEngine modules (83 DLLs, 10.08 MB):** Core, Physics/Physics2D/PhysX, Animation, Audio, UI/UIElements, Terrain, VFX, Video, XR/VR, etc.
- **Unity packages (57 DLLs, 9.48 MB):** URP + GPUDriven + UnifiedRayTracing, InputSystem, Cinemachine, Localization, Addressables, Burst, Collections, Mathematics, Splines, AI Navigation, Animation Rigging, Services (`Core`, `Authentication`, `Multiplayer`, `QoS`, `Wire`), `Microsoft.GDK`.
- **System / Mono / BCL (32 DLLs, 20.44 MB):** Includes unused desktop assemblies such as `System.Windows.Forms.dll` (2.88 MB) and `Mono.WebBrowser.dll`.
- **Third-party / middleware (30 DLLs, 5.14 MB):** Photon PUN2 / Realtime / Chat / Voice, `com.rlabrecque.steamworks.net`, `EpicOnlineService`, `XblPCSandbox`, Sirenix/Odin Serialization, DOTween/DemiLib, `Newtonsoft.Json`, `HBAO.*`, `LightVolume.Runtime`, `sc.posteffects.runtime`, `Whinarn.UnityMeshSimplifier.Runtime`, `UnityUIExtensions`, `Tayx.Graphy`, `websocket-sharp`.

## Boot Sequence & Entry Points

From `PEAK_Data/RuntimeInitializeOnLoads.json` and decompiled code:

1. **BeforeSplashScreen (`loadTypes: 3`):**
   - `GameBooter.Initialize()` (`decompiled/Assembly-CSharp/GameBooter.cs`) — hooks `SceneManager.sceneLoaded` (`AutoBoot`), calls `IntegratedGraphicsHelper.DisableGPUCullingIfNecessary()`, and subscribes `NetCode.Matchmaking.InviteReceived`.
   - `PlatformBootstrap.InitialiseBeforeSplashScreen()` (`decompiled/Assembly-CSharp/PlatformBootstrap.cs`) — scans Zorro CLI console commands/type parsers and calls `CustomTypeRPCSerialization.Initialize()`. Its `Start()` coroutine waits for `PlatformManager.Platform.Initialized && PlatformUtility.Initialised`.
2. **SubsystemRegistration / AfterAssembliesLoaded / AfterSceneLoad (un-decompiled DLLs):**
   - `Portningsbolaget.Platforms.PlatformManager` initializes across all three phases.
   - `Portningsbolaget.Photon.PhotonAuthManager` and `SteamManager` run at `SubsystemRegistration`.
   - `InputProcessorHelpers.Initialize()` registers `FramerateIndependentProcessor` and `Clamp01Processor` on `InputSystem`.
   - `Sirenix.Serialization`, `Zorro.Core.Runtime`, `Zorro.JiggleBones`, `pworld`, `Unity.Burst`, `Unity.InputSystem`, and `Unity.Services.*` also register startup hooks.
3. **First scene load (`GameBooter.AutoBoot`):** creates a persistent `Game` object with `GameHandler` (`[DefaultExecutionOrder(-100)]`) and `UIInputHandler`.
   - `GameHandler.Initialize()` calls `UserManager.Initialize()` and attaches `OnJoinedSession` / `OnSignedInStateChanged` to `PlatformManager.Platform`.
   - `GameHandler.Awake()` registers core `GameService` instances: `MapBundleService`, `PlayerHandler`, `ConnectionService`, `PersistentPlayerDataService`, `NextLevelService`, `RichPresenceService`, plus `SteamLobbyHandler`, `SteamAuthTicketService`, and `SteamManager` unless `CurrentPlayer.Tags.Contains("NoSteam")`.

## Codebase Layout (`Assembly-CSharp`)

Most game scripts live in the global namespace (940 of 1,165 `.cs` files). Structured subfolders:

- `Peak/` (95 files), `Peak/Afflictions/` (27), `Peak/Network/` (16), `Peak/ProcGen/` (6), `Peak/UI/` (5), `Peak/Dev/` (5), `Peak/Math/` (4), `Peak/Development/` (4), `Peak/Settings/` (3), `Peak/Island/` (3), `Peak/LevelGeneration/` (2), `Peak/SFX/` (1), `Peak/Build/` (1)
- `Portningsbolaget/` (27 files + `Tools/InputUtility.cs`) — console/crossplay UI, block/report popups, `ModUtility`, `HashGrid`, `CameraPlatformSettings`, `ParticlePlatformSettings`
- `Crab/Network/` (8 files), `Knot/` (6), `UnityEngine/UI/ProceduralImage/` (4), `Photon/Voice/Unity/UtilityScripts/` (2)

Core runtime abstractions:

- **Services (`GameService`):** `ConnectionService`, `MapBundleService`, `NextLevelService`, `PersistentPlayerDataService`, `PlayerHandler`, `RichPresenceService`, `SteamAuthTicketService`, `SteamLobbyHandler`.
- **Singletons (`Singleton<T>`):** `AchievementManager`, `CursorHandler`, `Customization`, `GameOverHandler`, `MainCameraMovement`, `MapHandler`, `MountainProgressHandler`, `NetworkStats`, `OrbFogHandler`, `PeakHandler`, `ReconnectHandler`, `UIInputHandler`.
- **Gameplay:** `Character`, `CharacterMovement`, `CharacterClimbing`, `CharacterItems`, `CharacterAfflictions`, `CharacterData`, `Player`, `RunManager`, `LevelGeneration`, `MapHandler`.
- **Networking facade (`Peak/Network/NetCode.cs`):** `ISessionAPI` (`PhotonShim`), `IMatchmakingAPI` (`SteamLobbyAPI` or `NoMatchmaking`), `INetworkRoomEvents` (`PhotonRoomEvents`).

## Data, Serialization & Level Streaming

- **Serialization:** Zorro's custom binary serializer (`Zorro.Core.Serizalization`, 68 files) for Photon RPCs and reconnect/spawn records; `JsonUtility` for `Quicksave` and `CloudAPI`; `Newtonsoft.Json` only for localization tables (`LocalizedText.cs`); `Sirenix.Serialization` imported in only 1 file (`Guidebook.cs`).
- **Level distribution:** **No Addressables calls** exist in `Assembly-CSharp`. Instead, `MapBundleService` scans `Application.streamingAssetsPath + "/maps"` for `*Levels*.assetBundle` and loads the active daily map range asynchronously with `AssetBundle.LoadFromFileAsync`.
- **Built-in scenes & assets:** `PEAK_Data/` holds 5 scenes (`level0`–`level4`; `level4` = 170.1 MB), `sharedassets0`–`4` (largest: `sharedassets3.assets.resS` = 262.8 MB, `sharedassets4.assets.resS` = 121.6 MB), `resources.assets` (41.1 MB) + `.resS` (494.3 MB) + `.resource` (175.1 MB).
- **`StreamingAssets/` (`14.53 GB`):**
  - `maps/` (16 files, `14,529,640,528` bytes): 7 unencrypted `UnityFS` v8 bundles (`levels0-31.assetbundle` through `levels192-207.assetbundle`, ~1.41–2.19 GB each) + 7 `.manifest` files + `maps` (583 B) + `maps.manifest` (625 B).
  - `SaveIcon_PS5.png` (470 KB) and `UnityServicesProjectConfiguration.json` (2.3 KB).

## Decompiled Custom Studio Assemblies (19 DLLs, 508 `.cs` files)

All 19 studio/porting `.asmdef` DLLs are now decompiled under `decompiled/`. Key contents:

- **Portningsbolaget platform/online layer (10 DLLs, 58 `.cs` files):**
  - `Managers` (`PlatformManager`), `Platforms` (`IPlatform`, `PlatformUtility`, `DebugPlatform`), `PlatformProviders` (`IPlatformIdentityProvider` + Steam/Xbox/PlayStation/Switch/Debug providers), `User` (`UserManager`), `Utilities` (room-code/hash helpers).
  - `EpicCommon` (`IOnlineService`, `EpicOnlineService`, `DebugOnlineService`), `PortningsbolagetMemory` (`MemoryWrapper` P/Invoke shim exclusively for EOS SDK allocation).
  - `Photon` (`IPhotonAuth`, `PhotonAuthManager`, `PhotonUtility` + Steam/Xbox/PlayStation/Switch/Debug auth managers).
  - `SteamCommon` (`SteamRuntimeManager` — the active `IPlatform` on PC) and `SteamManagerAssembly` (`SteamManager` AppID `3527290`).
- **Landfall / Zorro / world utilities (9 DLLs, 450 `.cs` files):**
  - `Zorro.Core.Runtime` (152 `.cs` files) — core singletons, CLI console (`CLI/`), binary serialization (`Serizalization/`), `ComputeKernel`, `NativeAnimationCurve`, `DistanceDisablerJob`, `SmallShadowCheckJob`, `FileUtility`, `CubeSplitting`, `Compression`.
  - `pworld` (168 `.cs` files) — general gameplay/math extensions (`ExtCompute`, `ExtJobs`), `PUpdate`, `PPID`, `PUI`, `PCurve`, and `PPhys/Bursted/` spring/rotator/scaler Jobs.
  - `Zorro.Settings.Runtime` (40 `.cs` files) — `ISettingsSaveLoad`, `DefaultSettingsSaveLoad` (`PlayerPrefs`), typed settings.
  - `Zorro.ControllerSupport` (36 `.cs` files) — `InputHandler`, `GamepadType`, glyph DB, modal navigation, `Rumble`.
  - `Zorro.UI.Runtime` (29 `.cs` files) — UI modals/pages.
  - `Zorro.JiggleBones` (12 `.cs` files) — Burst-compiled particle/bone chain simulation (`ParticleSimulationJob`, `ApplyDampeningAndForcesJob`, etc.).
  - `Zorro.PhotonUtility` (6 `.cs` files) — typed custom command listeners/packages over Photon.
  - `Zorro.AutoLOD` (3 `.cs` files) — `LODGenerator` ScriptableObject with **empty stub methods** at runtime (editor-only tool).
  - `Ashley.MeshSplitter` (4 `.cs` files) — `MeshSplitter`/`MeshPieces` metadata holders only (editor-only tool).

### Usage from `Assembly-CSharp`

`Assembly-CSharp` heavily depends on `Zorro.Core.Runtime` (275 hits / 233 files), `Zorro.Settings.Runtime` (72 / 70), `pworld` (43 / 40), `Zorro.UI.Runtime` (34 / 29), `Zorro.ControllerSupport` (30 / 30), and the `Portningsbolaget` layer (72 hits / 49 files). `Zorro.AutoLOD` and `Ashley.MeshSplitter` are authoring leftovers.
