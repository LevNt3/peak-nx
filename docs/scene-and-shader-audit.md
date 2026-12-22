# Scene, Shader & Asset Overlap Audit

Measured read-only with `UnityPy 1.25.4` via gitignored `scratch/inspect_deep.py` (saved to `scratch/deep_asset_report.txt`; metadata/TypeTree only, 0 extracted assets).

## Map Bundle Manifests (All 7 Bundles)

Every bundle in `PEAK_Data/StreamingAssets/maps/` is uniform: **`Dependencies: []`** and the exact same **59 `ClassTypes`**.

| Bundle | Scenes | Disk Size |
| --- | ---: | ---: |
| `levels0-31.assetbundle` | 32 | 2,086.7 MiB |
| `levels32-63.assetbundle` | 32 | 2,083.4 MiB |
| `levels64-95.assetbundle` | 32 | 2,084.2 MiB |
| `levels96-127.assetbundle` | 32 | 2,083.3 MiB |
| `levels128-159.assetbundle` | 32 | 2,083.2 MiB |
| `levels160-191.assetbundle` | 32 | 2,086.6 MiB |
| `levels192-207.assetbundle` | 16 | 1,348.8 MiB |
| **Total** | **208** | **13,856.2 MiB (~13.53 GiB)** |

## Built-In Scenes (`globalgamemanagers` + `level0`–`4` + `sharedassets0`–`3`)

| Index | Scene Path | Scene Size | Objects | GameObjects | Key Notes |
| --- | --- | ---: | ---: | ---: | --- |
| `level0` | `Assets/8_SCENES/Pretitle.unity` | 0.04 MiB | 89 | 21 | `sharedassets0`: 47.45 MiB tex |
| `level1` | `Assets/8_SCENES/Title.unity` | 8.92 MiB | 52,515 | 14,457 | `sharedassets1`: 42.49 MiB tex, 8.80 MiB mesh, 39.26 MiB aud RAM |
| `level2` | `Assets/8_SCENES/MainMenu.unity` | 0.02 MiB | 104 | 23 | `sharedassets2`: 0.99 MiB tex |
| `level3` | `Assets/8_SCENES/Airport.unity` | 14.46 MiB | 22,501 | 5,420 | **Smallest 3D hub** — `sharedassets3`: **248.49 MiB tex**, 18.81 MiB mesh, 10.39 MiB aud RAM |
| `level4` | `Assets/8_SCENES/WilIsland.unity` | 162.19 MiB | 732,366 | 217,292 | Fallback/dev island (`sharedassets4`: 72.22 MiB tex, 125.37 MiB mesh, 219.54 MiB aud RAM) |

## Deep Dive: `BuildPlayer-Level_0` (`levels0-31.assetbundle`)

### Why ~211k GameObjects Per Scene?

- **210,891 GameObjects** (`203,164` active, `7,727` inactive) — **206,013 nodes live under a single root `Map`** (`GAME`: 3,233, `Misc`: 1,624, `FogSphereSystem`: 17, plus 4 singleton roots).
- Top drivers of object count:
  - **Colliders (`47,719`):** `21,582` `MeshCollider`, `16,980` `CapsuleCollider`, `7,717` `BoxCollider`, `1,440` `SphereCollider` (`22,703` GameObjects named `Collider`).
  - **LOD trees (`14,521` `LODGroup`s):** `13,498` `sourceName_LOD_0`, `13,498` `LOD_1`, `12,103` `LOD_2`, `10,150` `LOD_3` (`49,249` LOD child objects alone).
  - **Repeated props:** `Basalt Column` variants (`14,330`), `WildflowerProxy` (`6,700`), `fern_AutoLOD` (`2,402`), `TreeBark` (`1,232`), `RockFinal_AutoLOD` (`1,129`), `Loose Brick` (`1,000`).
  - Other active components: `87,597` `MeshRenderer`, `2,133` `ParticleSystem`, `843` `Animator`, `802` `AudioSource`, `643` `SkinnedMeshRenderer`, `178` `Rigidbody`, `8` `Light`.
- **Absent features (0 instances in `Level_0`):** `Terrain` / `TerrainData`, `VisualEffect` / `VisualEffectAsset`, `Cloth`, `VideoClip`, `NavMeshData` / `NavMeshAgent`, `ReflectionProbe`, `ArticulationBody`, and scene-placed joints (`ConfigurableJoint`, `FixedJoint`, etc. — ragdoll joints are created/prefabbed dynamically on characters).

### What Are the 1,216 `BC6H`/`BC4` Readable Textures?

- `LightmapSettings.m_Lightmaps` count is **0** (`m_GIWorkflowMode=None`, `m_LightingDataAsset=None`) — they are **not** Unity lightmaps.
- All 1,216 are **unnamed `192×276×1`, mip 1, `m_IsReadable=1` `BC6H`/`BC4` slices** (`0.05 MiB` `BC6H` + `0.03 MiB` `BC4` per pair) totaling **46.09 MiB GPU + 46.09 MiB readable CPU copy = 92.18 MiB** in `Level_0` alone. These are baked **`LightVolume`** slices consumed at runtime (and `m_IsReadable=1` doubles their RAM footprint).

## Exact Deduplicated Asset Union

Overlap between standalone `resources.assets + sharedassets4.assets` and `levels0-31` shared CABs (`Level_19/21/22/2/5/27.sharedAssets`):

- **Textures overlap:** 469 items, **`447.68 MiB`**
- **Meshes overlap:** 4,094 items, **`90.62 MiB`**
- **Audio overlap:** 785 items, **`650.51 MiB`**
- **Total cross-bundle duplicate waste:** **`1,188.81 MiB` (1.16 GiB)**

True deduplicated union (corrected for `Level_0`'s 1,214 unnamed `192×276` textures that collapsed under name-based keying in `inspect_deep.py`):

| Metric | Union (`res + sa4 + bnd_shared + Level_0`) | Single Map Only (`bnd_shared + Level_0`) |
| --- | ---: | ---: |
| Textures (GPU / RGBA32 equiv) | **831.02 MiB** / 3,738.65 MiB | 770.28 MiB |
| Readable texture CPU copy | **52.45 MiB** | 46.09 MiB |
| Meshes (buffer / readable CPU) | **241.38 MiB** / 89.49 MiB | 180.65 MiB / ~89 MiB |
| Audio (compressed / est. runtime RAM) | 265.46 MiB / **728.81 MiB** | 254.87 MiB / 692.97 MiB |
| **Total raw (as shipped)** | **1,943.15 MiB (1.90 GiB)** | **1,784.94 MiB (1.74 GiB)** |
| **Total optimized (`CompressedInMemory` aud, no readable CPU)** | **1,337.86 MiB (1.31 GiB)** | **1,205.80 MiB (1.18 GiB)** |

Compressing the remaining `RGBA32`/`RGB24` textures (~235 MiB in the bundle) to BC7/ASTC would shave roughly ~150+ MiB further.

## Shader & ComputeShader Inventory (`249` Unique Total)

| Category | Count | Notes |
| --- | ---: | --- |
| **PEAK Custom / ShaderGraph** | **109** | Top `Level_0`/`19` material users: `W/Peak_Standard` (132 mats), `W/Character` (130), `W/Peak_Rock` (44), `GD/FoliageGD` (33), `Particle_Transparent` (12), `GD/Face Cards` (12), `W/Peak_Mirage` (12), `SmokeParticle` (11), `W/Peak_Rope` (9), `W/Peak_Glass` (8), `GD/FireParticle` (8), `W/Vine` (7), `Scouts/UI` (6), `NickPost/Poison` (6) |
| Unity / URP Built-in | 52 | Standard URP Lit/Simple Lit/Unlit/Particles/post-process passes |
| SC Post Effects (`Hidden/SC Post Effects/*`) | 35 | Bundled third-party post-fx shaders |
| UI Extensions | 16 | Third-party UI particle/blend shaders |
| Other `Hidden/*` / Sirenix / TerrainEngine | 13 | 8 engine hidden (`UIR`, `Universal`, `TextCore`, `VoxelizeShader`), 3 TerrainEngine, 2 Sirenix |
| TextMeshPro | 3 | Distance Field, Mobile DF, Sprite |
| ComputeShaders | 21 | **18 Unity built-ins** (GPU-driven culling, STP, VFX, ProbeVolume); **only 3 game/lighting-specific**: `GrassGeometryCompute`, `LightVolumeRayTrace`, `LightVolumeUnifiedRTShader` |

*(565 material references in `Level_0`/`Level_19` point to external `fileID=1` shaders in `resources`/`globalgamemanagers`.)*
