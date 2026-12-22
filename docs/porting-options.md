# Switch Porting & Reimplementation Options

Grounded in static analysis of all 21 decompiled assemblies (`1,689` `.cs` files, `127,872` non-blank LOC) and `UnityPy` asset audits (`docs/scene-and-shader-audit.md`).

## Host Toolchain Status

- **Installed:** `cargo`/`rustc`, `gcc`/`g++`, `clang`, `dotnet`, `ilspycmd 11.3.0.10298`, `uv`, `scratch/.venv` (`UnityPy 1.25.4`).
- **Missing:** `/opt/devkitpro` (`devkitA64`, `libnx`), `aarch64-none-elf-gcc`, `cmake`, `ninja`, `godot`.

## Key Gameplay & Engine Coupling Facts

1. **Full active-ragdoll physics (not a capsule controller):**
   - `0` `CharacterController` usages; **`162` `Rigidbody` hits (62 files)**, **`43` `ConfigurableJoint` hits (13 files)**, **`10` `FixedJoint` hits (5 files)**.
   - `Bodypart.cs` + `CharacterRagdoll.cs` drive each limb with `CollisionDetectionMode.Continuous`, `PlayableGraph` manual pose sampling, `joint.SetTargetRotationLocal(...)`, torque/spring forces scaled to 60 Hz, and `Physics.Raycast`/casts (`66` hits / 43 files).
   - **Implication:** Any non-Unity engine rewrite needs a real 3D rigid-body + motorized-joint physics solver (e.g., Jolt Physics) and careful tuning — not a simple kinematic mover.
2. **Pre-baked scenes (no runtime worldgen required to load a map):**
   - `LevelGeneration.Run()` and `PropGrouper.RunAll()` are called only from debug/CLI/editor paths (`MapDebugUI`, `ConsoleCommands`, `PropSpawner`). Shipped `Level_0`–`Level_207` scenes are **pre-baked** geometry with `MapHandler` handling biome progression, campfires, spawners, and rising lava.
3. **Photon PUN2 underpins even offline solo mode:**
   - `333` `PhotonView` hits (124 files), `258` `[PunRPC]` methods (110 files), `389` `.RPC(` calls (140 files), `50` `PhotonNetwork.Instantiate` (42 files), `32` `OfflineMode` checks (16 files).
   - `MainMenu.DisconnectForOfflineMode()` sets `PhotonNetwork.OfflineMode = true`, and `RunManager` / `NetworkConnector` still execute through PUN2's local loopback room.
4. **Codebase scope (`127,872` non-blank LOC total):**
   - Misc / Gameplay / Dev: `41,332` LOC (535 files)
   - `Zorro.*` / `pworld` / studio libs: `23,284` LOC (450 files)
   - Character / Ragdoll / Player: `20,204` LOC (108 files)
   - World / ProcGen / Hazards / AI: `10,744` LOC (122 files)
   - Items / Actions / Afflictions: `10,078` LOC (184 files)
   - UI / Settings / Audio / Loc: `9,423` LOC (137 files)
   - Net / Platform / Voice + Portningsbolaget/Steam/EOS/Photon DLLs: `9,622` LOC (137 files)
   - `Assembly-CSharp-firstpass` (DOTween glue): `3,185` LOC (16 files)

## Viable Architecture Options

| Option | Runtime / Stack | Pros | Cons / Risks | Effort to First Playable |
| --- | --- | --- | --- | --- |
| **A. Asset Pipeline + Offline Vertical Slice (Recommended First)** | Python (`UnityPy`) bundle splitter/optimizer → minimal viewer/prototype (PC first, then Switch `.nro` with `devkitPro`/`libnx`) | Proves real Switch 1 frame rate & RAM on **Airport** (5.4k GOs) and 1 optimized **`Level_0`** (~1.18 GiB opt, stripped LODs/readable flags) *before* committing to a 100k-LOC rewrite | Not a full game by itself; defers choice of final game runtime until data validates performance | **Low–Medium** (days–weeks) |
| **B. Clean-Room Native Horizon OS Engine** | C++ or Rust + `libnx` + `deko3d`/Vulkan + Jolt Physics + custom `UnityFS` loader/repacked assets | Best RAM/CPU control on Tegra X1 (~3.2 GiB); zero external engine overhead; full native access to Joy-Con/audio/fs | Massive scope: must reimplement active-ragdoll climbing, `~109` shaders (or consolidated PBR approximations), `211k`-object culling/instancing, UI, audio, and local RPC dispatch | **Very High** (many months+) |
| **C. Open-Source Engine Reimplementation (e.g., Godot 4)** | Convert `UnityFS` → glTF/packed scenes, port core gameplay logic into Godot | Far faster iteration on UI, physics, animation, and shaders than raw C++/Rust | Unofficial Switch 1 Godot homebrew ports have tight RAM/driver/shader constraints and lag upstream; still requires rewriting ~98k LOC + ragdoll physics | **High** (months) |
| **D. Re-scope Target Platform / OS** | L4T Linux on Switch (ARM64 + Box64/Wine/DXVK) or pause for Switch 2 / official SDK | Avoids clean-room rewrite entirely; keeps real `UnityPlayer.dll`/Mono behavior | Poor UX (requires booting Linux, not Horizon OS), x86_64 emulation overhead on 1 GHz A57 likely unplayable, and still faces the 1.9–3.2 GiB RAM cliff | **Low setup / High runtime risk** |

> **Note:** Official Unity 6 (`6000.3.15f1`) Switch builds require licensed Nintendo developer access + original Unity project source, neither of which is part of a clean-room reverse-engineering workspace.

## Decisions Required From You

These choices cannot be derived objectively from static analysis:

1. **Strategy:** Asset pipeline + vertical slice first (**A**), jump straight into a clean-room native C++/Rust Horizon OS engine (**B**), Godot reimplementation (**C**), or re-scope away from native Horizon OS (**D**)?
2. **Initial Scope:** Offline solo vertical slice (`Airport` + 1 optimized biome/level, no voice/online), full offline solo game (all biomes/items/afflictions), or include local/LAN co-op?
3. **First Target & Toolchain:** Start with a PC-side asset splitter/optimizer + test harness (zero new SDKs needed), or install `devkitPro`/`libnx` + `cmake`/`ninja` immediately to bring up a Switch homebrew `.nro`?
