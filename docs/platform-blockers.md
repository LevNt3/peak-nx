# Platform, Networking & Native Blockers (Switch)

Assessment scoped strictly to porting blockers for **Nintendo Switch (Horizon OS, ARM64, ~3.2 GB usable RAM)** — no DRM-bypass or emulator discussion.

## Executive Finding: Existing Switch Hooks Are Compiled-Out Stubs on PC

Decompiling all 19 custom studio DLLs confirms **Portningsbolaget** structured a clean multi-platform abstraction targeting Steam, Xbox, PlayStation, Switch, and Switch 2 — **but in this Steam PC build, all non-Steam backends are compiled-out stubs**:

- **`PlatformManager.cs`** (`decompiled/Managers/Portningsbolaget/Platforms/PlatformManager.cs`) hard-wires `s_platform = new SteamRuntimeManager();` at `SubsystemRegistration`.
- **`PhotonAuthManager.cs`** (`decompiled/Photon/Portningsbolaget/Photon/PhotonAuthManager.cs`) hard-wires `PHOTON_AUTH = new SteamPhotonAuthManager();`.
- **`UserManager.cs`** (`decompiled/User/Portningsbolaget/Platforms/UserManager.cs`) hard-wires `new SteamIdentityProvider()` and `new EpicOnlineService(PlatformEnvironment.Production)`.
- **`PlatformUtility.cs`** (`decompiled/Platforms/Portningsbolaget/Platforms/PlatformUtility.cs`) maps both `RuntimePlatform.Switch` and `RuntimePlatform.Switch2` to `PlatformFamily.Switch`, and defines enum entries `Platform.Switch` (`0x8000`) and `Platform.Switch2` (`0x10000`).
- **`SwitchIdentityProvider.cs`** (`decompiled/PlatformProviders/Portningsbolaget/Platforms/SwitchIdentityProvider.cs`) is a stub returning `"_FailedToken_"` for both `GetDisplayNameAsync()` and `GetIdTokenAsync()`.
- **`SwitchPhotonAuthManager.cs`** (`decompiled/Photon/Portningsbolaget/Photon/SwitchPhotonAuthManager.cs`) is a stub whose `Authenticate()` only runs `yield return null;` without invoking the callback.
- **`EpicOnlineService.cs`** (`decompiled/EpicCommon/Portningsbolaget/EOSCommon/EpicOnlineService.cs`) embeds EOS product/client credentials (values omitted here) and switches `ExternalCredentialType` by provider, including `"switch"` → `NintendoNsaIdToken` and `"nintendo"` → `NintendoIdToken` (plus `PsnIdToken`, `XblXstsToken`, `SteamAppTicket`).
- **`DevMessageUI.cs`** (`decompiled/Assembly-CSharp/DevMessageUI.cs`) specifically checks `RuntimePlatform.Switch2` (not `RuntimePlatform.Switch`).
- **`Debug*` offline implementations already exist** — this significantly simplifies any offline/prototype port:
  - `Platforms/Portningsbolaget/Platforms/DebugPlatform.cs`: complete no-op `IPlatform` invoking `OnStatsReceived(true)` and `FileResult.Succeeded`.
  - `PlatformProviders/Portningsbolaget/Platforms/DebugIdentityProvider.cs`: returns `"Debug User"` / `"_FailedToken_"`.
  - `EpicCommon/Portningsbolaget/EOSCommon/DebugOnlineService.cs`: in-memory mock `IOnlineService` returning `DEBUG_<provider>_USER_ID` (eliminates EOS + `MemoryWrapper`).
  - `Photon/Portningsbolaget/Photon/DebugPhotonAuthManager.cs`: calls `onAuthenticated(true)` immediately (logs error).

## Native Plugins Matrix (`PEAK_Data/Plugins/x86_64/`)

All 7 native binaries are **Windows x86_64 PE DLLs** and cannot load on Horizon OS ARM64:

| File | Size | Role | Switch Blocker |
| --- | ---: | --- | --- |
| `EOSSDK-Win64-Shipping.dll` | 19.53 MB | Epic Online Services SDK (`EpicOnlineService.cs`) | **High** — needs native Horizon OS EOS SDK, or swap to `DebugOnlineService` |
| `lib_burst_generated.dll` | 1.24 MB | Burst AOT compiled jobs (`Unity.Burst`) | **High** — x86_64 only; recompile via Unity Switch toolchain or run managed fallback |
| `webrtc-audio.dll` | 830 KB | Photon Voice WebRTC AEC/NS/AGC DSP | **High** — no Horizon OS build shipped; replace or disable voice DSP |
| `opus_egpv.dll` | 441 KB | Photon Voice Opus audio codec | **High** — rebuild ARM64 or drop voice chat |
| `steam_api64.dll` | 320 KB | Steamworks SDK 1.61 (`Steamworks.NET 2024.8.0`) | **High** — unavailable on Horizon OS; swap `IPlatform`/auth/leaks |
| `AudioIn.dll` | 146 KB | Photon Voice native mic capture (WASAPI/Win) | **High** — unavailable on Horizon OS |
| `MemoryWrapper-x64-Release.dll` | 11 KB | Native allocator hooks for EOS (`MemoryWrapper.cs`) | **Low (removable with EOS)** — **only** caller is `EpicOnlineService.cs:58` |

## P/Invoke, Unsafe, Burst & AOT Audit (All 21 Decompiled Assemblies)

- **`[DllImport]`:** **4 hits total across all 21 assemblies**, all in `decompiled/PortningsbolagetMemory/Portningsbolaget/Memory/MemoryWrapper.cs` (`Init`, `GetAllocateFunctionPointer`, `GetReallocateFunctionPointer`, `GetReleaseFunctionPointer` from `MemoryWrapper-x64-Release`), called solely by `EpicOnlineService` constructor. Zero other studio or game DLLs P/Invoke directly.
- **`unsafe`:** 0 hits in `Assembly-CSharp`; 8 hits across 3 files in `Zorro.Core.Runtime` (`ByteArrayConvertion.cs`, `EnumFlagExtensions.cs`, `NativeArrayExtensions.cs` — `UnsafeUtility.MemCpy` / GC pinning). `Marshal.SizeOf` appears once (`pworld/pworld/Scripts/Extensions/ExtCompute.cs`).
- **Burst Jobs (`[BurstCompile]`):** 10 total across the decompiled codebase — **all pure C# Unity Jobs** (no native calls, clean ARM64 Burst recompile or managed fallback):
  - `Zorro.Core.Runtime` (2): `DistanceDisablerJob`, `SmallShadowCheckJob` (`IJobParallelForTransform`)
  - `Zorro.JiggleBones` (5): `InitTransformsJob`, `CopyBoneDataJob`, `ApplyDampeningAndForcesJob`, `ParticleSimulationJob`, `ApplyParticlePositionJob`
  - `pworld` (2 + 1 unattributed): `SpringJobPosition`, `SpringJobRotation` (+ `SpringJobScale` in `PPhys/Bursted/Jobs/`)
  - `Assembly-CSharp` (1): `[BurstCompile]` misplaced on `BasicGrassSpawner` (`MonoBehaviour`)
- **AOT / IL2CPP hygiene:** 0 hits for `Reflection.Emit`, `Assembly.Load`, `BinaryFormatter`, `System.Windows.Forms`, `Microsoft.Win32`, or Win32 DLL names across all 21 assemblies. Only 4 `Activator` calls exist (`ConsoleHandler`, `TextTagParser`, `CustomCommandListener`).
- **Input handler gap:** `Zorro.ControllerSupport/Zorro/ControllerSupport/InputHandler.cs` returns `true` for `GamepadType.Switch` in `GamepadUsesHaptics()`, **but `FindGamepadType()` only recognizes `XInputController`, `DualSenseGamepadHID`, and `DualShockGamepad`** — Switch controllers fall through to `GamepadType.Unkown`.
- **Integrity Check (`Portningsbolaget/ModUtility.cs`):** Computes MD5 checksums over Windows filenames (`Peak.exe`, `UnityPlayer.dll`, `levels*.assetbundle`) against `fcs.pb` with `_Data\` path assumptions.

## Steamworks Coupling in `Assembly-CSharp` + Studio DLLs

- **Studio DLLs (cleanly isolated):** Only `SteamCommon` (`SteamRuntimeManager`), `SteamManagerAssembly` (`SteamManager`, AppID `3527290`), `PlatformProviders` (`SteamIdentityProvider`), and `Photon` (`SteamPhotonAuthManager`) reference `Steamworks` (39 hits across 4 files).
- **`Assembly-CSharp` direct leaks** (bypass `IPlatform`):
  - `Peak/Network/NetworkingUtilities.cs`: **unconditional** `SteamFriends.GetPersonaName()` even offline; `SteamAPI.IsSteamRunning()` / `SteamUser.GetSteamID()` gated by `NoSteam`.
  - `SteamLobbyHandler.cs`, `Peak/Network/SteamLobbyAPI.cs`, `Peak/Network/SteamMatchmaking.cs`: `SteamMatchmaking`, `+connect_lobby` CLI args.
  - `AirportInviteFriendsKiosk.cs`, `PauseMenuMainPage.cs`: `SteamFriends.ActivateGameOverlayInviteDialog`.
  - `SteamRichPresence.cs`: `SteamFriends.SetRichPresence`.
  - `SteamAuthTicketService.cs`: `SteamUser.GetAuthSessionTicket` / `CancelAuthTicket`.
  - `SettingsHandler.cs`: `SteamUtils.IsSteamRunningOnSteamDeck()`.
  - `MainMenuJoinRoomPage.cs`: `PlatformManager.Platform is SteamRuntimeManager`.
  - `NetworkConnector.cs`: unguarded `GameHandler.GetService<SteamLobbyHandler>()` calls.
  - **Unused in `Assembly-CSharp`:** `SteamUserStats` (only inside `SteamRuntimeManager`), `SteamRemoteStorage` (no cloud saves), `SteamInput`, `SteamApps`.

## Multiplayer, Live-Ops & Voice

- **Photon PUN2 + Realtime:** Core gameplay networking (`247` files in `Assembly-CSharp`). Requires Photon Cloud access and a working `IPhotonAuth` backend.
- **Live-Ops (`CloudAPI.cs`):** Hardcoded `UnityWebRequest` GET calls to `https://peaklogin3.azurewebsites.net/api/VersionCheck`, `peaklogin-beta.azurewebsites.net`, and `peaklogin.azurewebsites.net/api/VerifyLobby`. `NextLevelService.cs` falls back to a deterministic UTC daily level index offline.
- **Voice Chat (`PhotonVoice`):** 8 files in `Assembly-CSharp`; Win64-only native plugins (`AudioIn.dll`, `opus_egpv.dll`, `webrtc-audio.dll`) and Switch 1 lacks a built-in microphone.
- **Dormant Unity Services:** `Unity.Services.{Core,Authentication,Multiplayer,QoS,Wire}` appear in `UnityServicesProjectConfiguration.json` and `RuntimeInitializeOnLoads.json` but have **0 hits** across `Assembly-CSharp`.

## Platform Runtime Reality

Horizon OS cannot run Windows `UnityPlayer.dll` or Mono x86_64 binaries. A real Switch port requires either:
1. Rebuilding from the original Unity project via Unity `6000.3.15f1` with the official Nintendo Switch SDK / IL2CPP ARM64 target (swapping `PlatformManager`/`PhotonAuthManager`/`UserManager` implementations and disabling/replacing EOS + Photon Voice), **or**
2. A clean-room / engine reimplementation consuming the unencrypted `UnityFS` assets.
