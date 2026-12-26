# PEAK Burst AOT Recompilation (`arm64-v8a`)

Builds `scratch/recomp/burst/out/arm64-v8a/lib_burst_generated.so` (ARMv8.0-A baseline) from PEAK's linked managed assemblies using Unity's own `com.unity.burst` AOT compiler (`bcl.exe`).

## Usage

Run after `tools/recomp/build_il2cpp.sh` has populated `scratch/recomp/{editor,android,ndk,linked}`:

```bash
tools/recomp/burst/build_burst.sh
```

Output: `scratch/recomp/burst/out/arm64-v8a/lib_burst_generated.so` (~1.4 MB).

## Burst Version Evidence

- PEAK's `PEAK_Data/Managed/Unity.Burst.dll` embeds the package cache path `Library\PackageCache\com.unity.burst@6bb9aca3ef38\Runtime\BurstCompiler.cs`.
- In Unity's public registry (`https://packages.unity.com/com.unity.burst`), version **`1.8.29`** has `dist.shasum = 6bb9aca3ef382e98bd0c1e4ab5fc74380c16095f` (exact 12-hex prefix match).
- The exact same tarball (`sha1 = 6bb9aca3ef382e98bd0c1e4ab5fc74380c16095f`) is also bundled in Unity Editor `6000.3.15f1` at `Editor/Data/Resources/PackageManager/Editor/com.unity.burst-1.8.29.tgz`. `build_burst.sh` uses the bundled tarball if present and otherwise downloads it from `https://download.packages.unity.com/com.unity.burst/-/com.unity.burst-1.8.29.tgz`.

## How `bcl.exe` Is Invoked

Derived directly from `com.unity.burst` `1.8.29`'s `Editor/BurstAotCompiler.cs` and `Editor/BurstPlatformAotSettings.cs`:

- Runtime: Unity Editor's `MonoBleedingEdge/bin/mono` running `.Runtime/bcl.exe +burstc @bcl.rsp`.
- Environment: `ANDROID_NDK_ROOT=scratch/recomp/ndk/android-ndk-r27c`, `BURST_ANDROID_MIN_API_LEVEL=25` (matching `libil2cpp.so` / `libunity.so`).
- Target: `--platform=Android --target=ARMV8A_AARCH64` (baseline ARMv8.0-A + NEON, no dotprod/FP16/LSE; matches Switch's Cortex-A57).
- Optimization & safety: `--opt-level=2` (`OptimizeFor.Default`), safety checks off (`--global-safety-checks-setting=Off`, release default), no `--float-mode` override so every `[BurstCompile]` attribute keeps its exact compiled-in `FloatPrecision` and `FloatMode`.
- Inputs: snapshot of `scratch/recomp/linked/` copied to `scratch/recomp/burst/in/`, with all non-`UnityEngine.*`/non-BCL DLLs passed as `--root-assembly`.

## Verification

- **Format**: `ELF 64-bit LSB shared object, ARM aarch64, dynamically linked, for Android 25, built by NDK r27c`.
- **Method hash parity**: **172 / 172 (100.00%)** exported 32-hex method hashes match PEAK's Windows `lib_burst_generated.dll` (0 missing, 0 extra), plus `burst.initialize`, 172 `burst.initialize.statics.<hash>`, and 172 `burst.initialize.externals.<hash>`.
- **Dynamic dependencies (`DT_NEEDED`)**: `libm.so`, `libdl.so`, `libc.so` (`BIND_NOW`).
- **Imported symbols (`.dynsym` undefined)**: only 3 Bionic CRT symbols:
  - `__cxa_atexit@LIBC`
  - `__cxa_finalize@LIBC`
  - `__register_atfork@LIBC`
  (Burst inlines Sleef math and resolves Unity/IL2CPP callbacks dynamically via `burst.initialize`, so there are zero `libm`/`libdl`/`libunity`/`libil2cpp` link-time imports.)
- **ARMv8.0-A ISA audit**: across all 123,439 disassembled instructions, 0 LSE atomics, 0 dotprod, 0 FP16 arithmetic, 0 crypto, 0 PAC. The only post-v8.0 mnemonics are 6 `bti c` (`0xd503245f`) instructions inside NDK r27c's `crtbegin_so.o` (`__on_dlclose`, `atexit`, `pthread_atfork`, etc.), which sit in the ARMv8.0 HINT space and execute as NOP on Cortex-A57.
- **Float mode parity**: 170 methods compile with `FloatPrecision=Standard, FloatMode=Default`; 2 URP methods (`ZBinningJob`, `TileRangeExpansionJob`) compile with `FloatPrecision=Standard, FloatMode=Fast` per their `[BurstCompile]` attributes—identical to PEAK's Windows build.

## Coverage (172 Methods Across 12 Assemblies)

| Assembly | Methods | Types | Notes |
| --- | ---: | ---: | --- |
| `Unity.Networking.Transport` | 51 | 37 | Transport/TLS/WebSocket jobs |
| `Unity.RenderPipelines.GPUDriven.Runtime` | 49 | 43 | GPU-driven culling/instance jobs |
| `Unity.Collections` | 28 | 27 | Sorting/collection jobs |
| `Unity.Animation.Rigging` | 13 | 13 | IK/constraint animation jobs (`ProcessAnimationJobStruct`) |
| `Unity.RenderPipelines.Universal.2D.Runtime` | 10 | 1 | `ShadowUtility` helpers |
| `Unity.RenderPipelines.Universal.Runtime` | 7 | 7 | URP culling/tiling/decal jobs (2 `FloatMode=Fast`) |
| `Zorro.JiggleBones` | 5 | 5 | `InitTransformsJob`, `ParticleSimulationJob`, `ApplyDampeningAndForcesJob`, `ApplyParticlePositionJob`, `CopyBoneDataJob` |
| `Unity.Burst` | 3 | 2 | `IsBurstEnabled`, X86 CSR trampolines |
| `Zorro.Core.Runtime` | 2 | 2 | `DistanceDisablerJob`, `SmallShadowCheckJob` |
| `pworld` | 2 | 2 | `SpringJobPosition`, `SpringJobRotation` |
| `Unity.Splines` | 1 | 1 | Spline job |
| `Unity.UnifiedRayTracing.Runtime` | 1 | 1 | Ray tracing helper |

*(Note: `Assembly-CSharp.dll` puts `[BurstCompile]` on `BasicGrassSpawner : MonoBehaviour`, which has no Burst-eligible job/static entry points and is ignored by Burst on both Windows and ARM64.)*

## Open Problems / Risks

1. **Runtime loading & `burst.initialize` not yet tested on Switch/Android**: `libunity.so` loads `lib_burst_generated.so` via `dlopen` and calls `burst.initialize`; the custom Switch ELF loader must expose `lib_burst_generated.so` by filename (note: `bcl.exe` does not emit `DT_SONAME`) and provide stubs/implementations for the 3 CRT imports (`__cxa_atexit`, `__cxa_finalize`, `__register_atfork`).
2. **`burst.link.xml` ordering**: Unity normally runs Burst *before* `UnityLinker` and feeds `burst.link.xml` into `UnityLinker` so external P/Invoke & `SharedStatic` `.cctor` methods called through `burst.initialize` are never stripped. Because `build_il2cpp.sh` links with `--user-action=copy --core-action=link --rule-set=conservative`, all 172 methods and their `burst.link.xml` targets were still present in `linked/`, but if `build_il2cpp.sh` ever tightens stripping, pass `--include-link-xml=scratch/recomp/burst/burst.link.xml` to `UnityLinker`.
3. **Unstripped size**: `lib_burst_generated.so` is `not stripped` (~1.44 MB); stripping `.symtab` (`llvm-strip --strip-unneeded`) can shrink it later if needed without affecting `.dynsym`.
