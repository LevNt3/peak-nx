# Platform, Networking & Native Blockers (Switch)

Assessment scoped strictly to porting blockers for **Nintendo Switch (Horizon OS, ARM64, ~3.2 GB usable RAM)** — no DRM-bypass or emulator discussion.

## Executive Finding: Existing Porting Layer Targets Switch 2

Type-list inspection of `PEAK_Data/Managed/` shows Swedish porting studio **Portningsbolaget** already built a multi-platform layer covering Steam, Xbox, PlayStation, and Switch:

- `PlatformProviders.dll`: `IPlatformIdentityProvider`, `SteamIdentityProvider`, `XboxIdentityProvider`, `PlaystationIdentityProvider`, `SwitchIdentityProvider`, `DebugIdentityProvider`.
- `Photon.dll`: `IPhotonAuth`, `PhotonAuthManager`, `SteamPhotonAuthManager`, `XboxPhotonAuthManager`, `PlaystationPhotonAuthManager`, `SwitchPhotonAuthManager`, `DebugPhotonAuthManager`.
- `Platforms.dll`: `IPlatform`, `PlatformUtility`, `DebugPlatform` (used by `GameHandler`, `AchievementManager`, `CharacterVoiceHandler`, `PlayerUI`, `PlatformBootstrap`).
- `User.dll` / `EpicCommon.dll`: `UserManager`, `IOnlineService`, `EpicOnlineService`, `DebugOnlineService` (cross-platform auth, reporting, and sanctions).
- `decompiled/Assembly-CSharp/DevMessageUI.cs` explicitly checks `RuntimePlatform.PS5`, `RuntimePlatform.XboxOne`, `RuntimePlatform.GameCoreXboxSeries`, and **`RuntimePlatform.Switch2`** (not `RuntimePlatform.Switch`).
- `PEAK_Data/StreamingAssets/SaveIcon_PS5.png` confirms active console-port artifacts in the PC build.

This significantly reduces architectural rework for platform identity/auth, **but** the shipped Steam build still contains Windows/x86_64 binaries and direct Steamworks leaks in `Assembly-CSharp`.

## Native Plugins Matrix (`PEAK_Data/Plugins/x86_64/`)

All 7 native binaries are **Windows x86_64 PE DLLs** and cannot load on Horizon OS ARM64:

| File | Size | Role | Switch Blocker |
| --- | ---: | --- | --- |
| `EOSSDK-Win64-Shipping.dll` | 19.53 MB | Epic Online Services SDK (auth/sanctions/reporting via `EpicCommon`) | **High** — requires native Horizon OS EOS SDK or stub/replacement |
| `lib_burst_generated.dll` | 1.24 MB | Burst AOT compiled jobs (`Unity.Burst`) | **High** — x86_64 only; must recompile via Unity Switch toolchain or fall back to managed |
| `webrtc-audio.dll` | 830 KB | Photon Voice WebRTC AEC/NS/AGC DSP | **High** — no Horizon OS build shipped; replace or disable voice DSP |
| `opus_egpv.dll` | 441 KB | Photon Voice Opus audio codec | **High** — must rebuild ARM64 or drop voice chat |
| `steam_api64.dll` | 320 KB | Steamworks SDK 1.61 (`Steamworks.NET 2024.8.0`) | **High** — unavailable on Horizon OS; must remove/replace |
| `AudioIn.dll` | 146 KB | Photon Voice native mic capture (WASAPI/Win) | **High** — unavailable on Horizon OS |
| `MemoryWrapper-x64-Release.dll` | 11 KB | `PortningsbolagetMemory.dll` native memory helper | **Medium** — 0 direct calls in `Assembly-CSharp`; verify usage in `Managers`/`Platforms` |

## Steamworks Coupling in `Assembly-CSharp`

`GameHandler.Awake()` gates `SteamLobbyHandler`, `SteamAuthTicketService`, and `SteamManager` behind `!CurrentPlayer.Tags.Contains("NoSteam")`, and `NetCode` swaps `SteamLobbyAPI` for `NoMatchmaking` / `RichPresenceService` swaps `SteamRichPresence` for `NoRichPresence` under the same tag. However, several files still import or call `Steamworks` directly without going through `IPlatform`:

- **Matchmaking / Invites / Lobby Chat:** `SteamLobbyHandler.cs` (`SteamMatchmaking`, `SteamUser`, `+connect_lobby` CLI args), `Peak/Network/SteamLobbyAPI.cs` (`GameLobbyJoinRequested_t`, `CreateLobby`, member enumeration), `Peak/Network/SteamMatchmaking.cs` (obsolete wrapper).
- **Direct Overlay & Presence Calls:** `AirportInviteFriendsKiosk.cs` and `PauseMenuMainPage.cs` (`SteamFriends.ActivateGameOverlayInviteDialog`), `SteamRichPresence.cs` (`SteamFriends.SetRichPresence`).
- **Identity & Auth:** `Peak/Network/NetworkingUtilities.cs` (`SteamFriends.GetPersonaName()`, `SteamAPI.IsSteamRunning()`, `SteamUser.GetSteamID()` — **unconditional** `GetPersonaName()` call even offline!), `SteamAuthTicketService.cs` (`SteamUser.GetAuthSessionTicket` / `CancelAuthTicket`).
- **Platform Checks:** `SettingsHandler.cs` (`SteamUtils.IsSteamRunningOnSteamDeck()`), `MainMenuJoinRoomPage.cs` (`is SteamRuntimeManager`), `AirportPhotoboothKiosk.cs` (unused `using Steamworks;`).
- **Not used in `Assembly-CSharp`:** `SteamUserStats` (routed through `PlatformManager.Platform`), `SteamRemoteStorage` (no cloud saves), `SteamInput`, `SteamApps`.

`NetworkConnector.cs` also calls `GameHandler.GetService<SteamLobbyHandler>()` directly in `Start()`, `KeepSettingLobbyData()`, `OnCreatedRoom()`, and `OnJoinedRoom()` — these would throw `NullReferenceException` / `KeyNotFoundException` if `SteamLobbyHandler` is omitted without guards.

## Multiplayer, Backend & Voice

- **Photon PUN2 + Realtime:** Core gameplay networking (`247` files reference `Photon.Pun`, `49` reference `Photon.Realtime`, `9` use `Zorro.PhotonUtility` custom commands). Requires active internet, Photon Cloud access, and a working `IPhotonAuth` backend (`SwitchPhotonAuthManager` exists in `Photon.dll` but requires Nintendo NSO/identity tokens).
- **Crossplay & Live-Ops Endpoints (`CloudAPI.cs`):** Hardcoded `UnityWebRequest` GET requests to `https://peaklogin3.azurewebsites.net/api/VersionCheck`, `peaklogin-beta.azurewebsites.net`, and `peaklogin.azurewebsites.net/api/VerifyLobby`. `NextLevelService.cs` falls back to a deterministic UTC daily level index when offline.
- **Voice Chat (`PhotonVoice`):** Used across 8 files (`VoiceClientHandler.cs`, `CharacterVoiceHandler.cs`, `AnimatedMouth.cs`, etc.) with `Microphone.devices` selection (`MicrophoneSetting.cs`) and `AudioSource` playback. All 3 native plugins (`AudioIn.dll`, `opus_egpv.dll`, `webrtc-audio.dll`) are Windows x86_64 only, and Switch 1 lacks a built-in microphone.
- **Dormant Unity Services:** `UnityServicesProjectConfiguration.json` and `RuntimeInitializeOnLoads.json` include `Unity.Services.{Core,Authentication,Multiplayer,QoS,Wire}` packages, but `Assembly-CSharp` has **0 references** to `Unity.Services` or `Unity.Networking.Transport`.

## P/Invoke, Unsafe, AOT & Windows-Only APIs

In `Assembly-CSharp` / `Assembly-CSharp-firstpass`:

- **`DllImport`:** 0 hits (all P/Invoke lives inside `com.rlabrecque.steamworks.net`, `EpicOnlineService`, `PhotonVoice`, `PortningsbolagetMemory`, etc.).
- **`unsafe` / `System.Windows.Forms` / `Microsoft.Win32` / Win32 DLL names:** 0 hits.
- **`RuntimeInformation` / `SpecialFolder` / `Reflection.Emit` / `Assembly.Load`:** 0 hits (good sign for AOT/IL2CPP compatibility inside game code itself, though Sirenix/Odin serialization and `Newtonsoft.Json` should be checked under IL2CPP stripping).
- **`Application.platform`:** 1 file (`DevMessageUI.cs`), branching on `WindowsPlayer`/`WindowsEditor`, `PS5`, `XboxOne`/`GameCoreXboxSeries`, `Switch2`.
- **`System.Diagnostics.Process`:** 1 hit (`Peak/Build/GitHelper.cs`), guarded by `if (!Application.isEditor)`.
- **`BurstCompile`:** 1 attribute on `BasicGrassSpawner` (a `MonoBehaviour` class; uses `NativeList<GrassPoint>`). Actual Burst-compiled jobs likely reside in `Zorro.Core.Runtime`, `Zorro.JiggleBones`, `pworld`, and `Unity.RenderPipelines.GPUDriven.Runtime` (all register `EarlyInit` hooks in `RuntimeInitializeOnLoads.json`).
- **Integrity Check (`Portningsbolaget/ModUtility.cs`):** Computes MD5 checksums over desktop filenames (`Peak.exe`, `UnityPlayer.dll`, `levels*.assetbundle`, etc.) against `fcs.pb` — Windows-specific path assumptions (`_Data\`).

## Platform Runtime Reality

Horizon OS does **not** run Windows `UnityPlayer.dll` or Mono x86_64 binaries. Any real Switch port requires either:
1. Rebuilding the game via Unity 6 (`6000.3.15f1`) with the official Nintendo Switch SDK / IL2CPP ARM64 target (unavailable without licensed Nintendo developer access + original Unity project), **or**
2. A clean-room / engine reimplementation consuming the unencrypted `UnityFS` assets.
