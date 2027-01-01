// Graphics settings for the console, chosen from measurements on a Switch (tools/recomp/PlayTest.cs, bench = 1).
// None of them changes what is drawn, except the shadow map (slightly softer edges) and how often the mirror is redrawn.
using System;
using System.Collections.Generic;
using System.Reflection;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;
using UnityEngine.SceneManagement;

namespace PeakNx
{
    public sealed class RenderTuning : MonoBehaviour
    {
        static readonly int Strength = Shader.PropertyToID("_Strength");
        static readonly int Haze = Shader.PropertyToID("_GlobalHazeAmount"), HazeDistort = Shader.PropertyToID("_Noise_Distort_Amount");
        static readonly Plane[] planes = new Plane[6];
        static UniversalRenderPipelineAsset done;
        static ScriptableRendererFeature scary;
        static Material scaryMaterial;
        static ScriptableRendererFeature haze;
        static Material hazeMaterial;
        static DecalRendererFeature decal;
        static int decals = -1;                 // active decal projectors; -1: cannot be counted, search for them

        public static void Boot()
        {
            if (IslandRoute.On && Type.GetType("PlayTest, PlayTest") == null)
            {
                // Without the driver somebody would play a run that is not saved.
                Debug.Log("[peak-nx] bench = island needs a test build: closing. Take the line out of config.txt to play.");
                Application.Quit();
                return;
            }
            var g = new GameObject("PeakNx.RenderTuning");
            DontDestroyOnLoad(g);
            CountDecals();
            Trial.Read();
            FarMesh.Read();
            EarlyPrepass.Read();
            g.AddComponent<RenderTuning>();
            if (Environment.GetEnvironmentVariable("PEAKNX_FPS") != null) g.AddComponent<FpsCounter>();
            if (Environment.GetEnvironmentVariable("PEAKNX_AB") != null && !IslandRoute.On) g.AddComponent<AbTest>();
        }

        void OnEnable() => SceneManager.sceneLoaded += OnSceneLoaded;
        void OnDisable()
        {
            SceneManager.sceneLoaded -= OnSceneLoaded;
            // Nobody watches the two effects any more: always on, as PEAK has them.
            if (scary != null) scary.SetActive(true);
            if (haze != null) haze.SetActive(true);
        }
        static void OnSceneLoaded(Scene s, LoadSceneMode m) { SyncDecals(); StaticMotion(); if (Trial.NoFade) NoFade(); if (Trial.NoLowWater) NoLowWater(); FarMesh.Build(); }

        // A material whose motion vector pass is switched on is drawn in that pass even when the object stands still. Unity's
        // editor therefore switches it off in all of its own materials ("regressing MV perf", MaterialPostprocessor.cs);
        // moving and animated objects are drawn anyway. PEAK's own shaders were missed: their
        // still objects go through the pass once more, only to write the camera's motion that is there already.
        // Two shaders are left alone: their pass writes the lit colour instead of motion, on a PC too (Trial: foliage).
        internal static bool AllMotion;
        const string MotionPass = "MotionVectors";
        static readonly HashSet<Material> still = new HashSet<Material>(), leaves = new HashSet<Material>();     // for Motion()
        static bool Leaf(Material m) => !AllMotion && (m.shader.name == "GD/FoliageGD" || m.shader.name == "W/Peak_Rope");
        static void StaticMotion()
        {
            int n = 0;
            still.RemoveWhere(m => m == null); leaves.RemoveWhere(m => m == null);
            foreach (var m in Resources.FindObjectsOfTypeAll<Material>())
            {
                if (m.shader == null || !m.GetShaderPassEnabled(MotionPass)) continue;
                if (Leaf(m)) { leaves.Add(m); continue; }
                m.SetShaderPassEnabled(MotionPass, false);
                still.Add(m);
                n++;
            }
            if (n > 0) Debug.Log($"[peak-nx] {n} materials no longer draw motion vectors of things that stand still");
        }

        // AbTest: switches the pass for the materials above and returns how to go back. The game copies materials while it
        // runs, and a copy keeps the state of that moment, so those that appear meanwhile go back as well.
        internal static Action Motion(bool leaf, bool on)
        {
            var before = new HashSet<Material>();
            foreach (var m in Resources.FindObjectsOfTypeAll<Material>()) if (m.GetShaderPassEnabled(MotionPass) == on) before.Add(m);
            foreach (var m in leaf ? leaves : still) if (m != null) m.SetShaderPassEnabled(MotionPass, on);
            return () =>
            {
                foreach (var m in Resources.FindObjectsOfTypeAll<Material>())
                    if (m.shader != null && m.GetShaderPassEnabled(MotionPass) == on && !before.Contains(m) && Leaf(m) == leaf) m.SetShaderPassEnabled(MotionPass, !on);
            };
        }

        // The GPU Resident Drawer refuses every object in a level of detail group with an animated cross-fade (the engine's
        // ParallelFilterRenderersAndCollectMaterials), and most groups of PEAK have one, though the shaders on them (rocks, foliage,
        // bark) contain no fade. Such objects are drawn one by one, at the foot of the island 931 of 1551 draws that could be 42, and
        // occlusion culling does not reach them. The engine looks only at animateCrossFading; its setter also tells it to look at the
        // group's objects again. No fade mode either, like the groups that are drawn together already. Prefabs as well, so that what is
        // spawned later has it too. On the console: 7.5 ms less a frame at the foot of the island, and no difference in the pictures.
        // Off unless config.txt says render_test = fade=1. Returns how to go back; null if there are none.
        static readonly List<(LODGroup g, LODFadeMode mode)> noFade = new List<(LODGroup, LODFadeMode)>();
        internal static Action NoFade()
        {
            int n = 0;
            noFade.RemoveAll(e => e.g == null);
            foreach (var g in Resources.FindObjectsOfTypeAll<LODGroup>())
            {
                if (!g.animateCrossFading) continue;
                noFade.Add((g, g.fadeMode)); n++;
                g.fadeMode = LODFadeMode.None;
                g.animateCrossFading = false;
            }
            if (n == 0) return null;
            Debug.Log($"[peak-nx] {n} level of detail groups without animated cross-fade");
            return () => Fade();
        }

        // As PEAK has them (AbTest: fade=1). Returns how to switch it off again; null if it was not off.
        internal static Action Fade()
        {
            if (noFade.Count == 0) return null;
            foreach (var (g, mode) in noFade) if (g != null) { g.fadeMode = mode; g.animateCrossFading = true; }
            noFade.Clear();
            return () => NoFade();
        }

        // The sea is drawn twice: 1600 pieces at height 0, and under them, at -1 m, the single plane "Collision", which has the
        // same see-through material and covers as many pixels. This leaves out the picture of the lower one, not its collider.
        internal static Action NoLowWater()
        {
            var plane = GameObject.Find("Misc/Water/Collision");
            var water = plane != null ? plane.GetComponent<MeshRenderer>() : null;
            if (water == null || !water.enabled || water.sharedMaterial == null || water.sharedMaterial.shader.name != "GD/Water-GD") return null;
            water.enabled = false;
            Debug.Log("[peak-nx] the lower water plane is not drawn");
            return () => { if (water != null) water.enabled = true; };
        }

        void Update()
        {
            if (GraphicsSettings.currentRenderPipeline is UniversalRenderPipelineAsset urp && urp != done)
            {
                done = urp;
                try { Apply(urp); }
                catch (Exception e) { Debug.Log("[peak-nx] graphics settings: " + e); }
            }
            if (decal != null && (decals >= 0 ? decal.isActive != decals > 0 : Time.frameCount % 30 == 0)) SyncDecals();
            Trial.Keep();
            FarMesh.Keep();
        }

        // After the game has set its values for this frame.
        void LateUpdate()
        {
            // PEAK's "scary" full-screen effect is drawn at strength 0 all the time: 2 ms a frame for nothing.
            if (scary != null && scaryMaterial != null)
            {
                bool on = scaryMaterial.GetFloat(Strength) > 0.001f;
                if (scary.isActive != on) scary.SetActive(on);
            }
            // The heat haze as well, another 2 ms: only deserts and the caldera have any. The shader takes whole pixels of the
            // picture, moved by at most amount * _Noise_Distort_Amount of its width. Under half a pixel that is the pixel
            // itself, so the picture is copied to itself. (After a desert the game leaves an amount of about 0.02 behind.)
            if (haze != null && hazeMaterial != null)
            {
                bool on = Trial.Haze || Mathf.Abs(Shader.GetGlobalFloat(Haze) * hazeMaterial.GetFloat(HazeDistort)) * Screen.width > 0.4f;
                if (haze.isActive != on) haze.SetActive(on);
            }
        }

        // Searching the scene for a decal took 30 ms on the Island, every 30 frames. The projectors report themselves,
        // to code inside the render pipeline only.
        static void CountDecals()
        {
            try
            {
                const BindingFlags all = BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
                var type = typeof(DecalProjector).GetNestedType("DecalProjectorAction", all);
                foreach (var (on, handler) in new[] { ("onDecalAdd", nameof(DecalAdded)), ("onDecalRemove", nameof(DecalRemoved)) })
                    typeof(DecalProjector).GetEvent(on, all).GetAddMethod(true).Invoke(null, new object[] { Delegate.CreateDelegate(type, typeof(RenderTuning).GetMethod(handler, all)) });
                decals = 0;
                foreach (var d in FindObjectsByType<DecalProjector>(FindObjectsSortMode.None)) if (d.isActiveAndEnabled) decals++;
            }
            catch (Exception e) { decals = -1; Debug.Log("[peak-nx] decals cannot be counted: " + e.Message); }
        }
        static void DecalAdded(DecalProjector d) => decals++;
        static void DecalRemoved(DecalProjector d) => decals--;

        static void SyncDecals()
        {
            if (decal == null) return;
            // DBuffer decals force DepthNormals (7-9 ms), clear 3 MRTs, and enable _DBUFFER_MRT3 on every opaque shader
            // even when 0 DecalProjectors exist. Enable DecalRendererFeature only while a DecalProjector is active.
            bool on = decals >= 0 ? decals > 0 : FindAnyObjectByType<DecalProjector>() != null;
            if (decal.isActive != on) decal.SetActive(on);
            if (!on)
            {
                Shader.DisableKeyword("_DBUFFER_MRT1");
                Shader.DisableKeyword("_DBUFFER_MRT2");
                Shader.DisableKeyword("_DBUFFER_MRT3");
            }
        }

        static void Apply(UniversalRenderPipelineAsset urp)
        {
            // PEAK draws all depths first anyway, but then shades hidden surfaces too. Using those depths takes the
            // beach's main pass from 119 to 16 ms.
            var renderer = (UniversalRendererData)urp.rendererDataList[0];
            renderer.depthPrimingMode = DepthPrimingMode.Forced;
            // PEAK uses no stencil on the main 3D camera (0 non-UI stencil shaders, BlueNoise LOD crossfade).
            // D32_SFLOAT keeps identical 32-bit float reversed-Z precision at half the bandwidth (4 vs 8 B/px)
            // and avoids NVK's stencil_copy_temp so hardware depth compression (ZF32_2CZ) activates.
            renderer.depthAttachmentFormat = DepthFormat.Depth_32;
            string fogReq = "not found";
            foreach (var f in renderer.rendererFeatures)
            {
                if (f is FullScreenPassRendererFeature { passMaterial: not null } full)
                {
                    if (full.passMaterial.name.StartsWith("M_VFX_Scary"))
                    {
                        scary = full;
                        scaryMaterial = full.passMaterial;
                    }
                    else if (full.passMaterial.name.Contains("FogFeature"))
                    {
                        // Shader Graphs/FogFeature only reads _CameraDepthTexture, but the asset sets requirements = -1
                        // (Depth|Normal|Color|Motion), forcing the full DepthNormals prepass for nothing.
                        full.requirements = ScriptableRenderPassInput.Depth;
                        fogReq = full.requirements.ToString();
                        // The depth texture is there without it: the pipeline asset asks for it, the cameras follow the asset.
                        haze = full;
                        hazeMaterial = full.passMaterial;
                    }
                }
                else if (f is DecalRendererFeature d)
                {
                    decal = d;
                }
            }
            SyncDecals();
            // 2048 costs 21 ms on the beach, 1024 7.5 ms.
            ShadowMap(urp, 1536);
            Debug.Log($"[peak-nx] graphics set: depth priming ({renderer.depthAttachmentFormat}), shadow map {urp.mainLightShadowmapResolution}, scary {(scary != null ? "on demand" : "not found")}, fog req {fogReq}, haze {(haze != null ? "on demand" : "not found")}, decals {(decal != null ? (decal.isActive ? "on" : "on demand (0)") : "not found")}");
        }

        internal static void ShadowMap(UniversalRenderPipelineAsset urp, int size) =>
            typeof(UniversalRenderPipelineAsset).GetField("m_MainLightShadowmapResolution", BindingFlags.Instance | BindingFlags.NonPublic)
                .SetValue(urp, (UnityEngine.Rendering.Universal.ShadowResolution)size);

        // Mirror.LateUpdate (Airport) calls this first. The mirror draws the room a second time, 11 ms a frame:
        // only while it is in view, every second frame up close and every fourth further away.
        public static void Mirror(Camera mirror, Transform glass)
        {
            var main = Camera.main;
            if (mirror == null || glass == null || main == null || mirror.targetTexture == null) return;
            var r = glass.GetComponent<Renderer>();
            if (r == null) return;
            var b = r.bounds;
            GeometryUtility.CalculateFrustumPlanes(main, planes);
            float distance = Mathf.Sqrt(b.SqrDistance(main.transform.position));
            mirror.enabled = distance < 40f && GeometryUtility.TestPlanesAABB(planes, b) && Time.frameCount % (distance < 6f ? 2 : 4) == 0;
        }
    }

    // config.txt: render_test = lod=0.6 occlusion=1 cascades=2 shadow=1024 small=1 upscaler=fsr foliage=1 haze=1 fade=1 lowwater=0
    // Experiments that change the picture. Nothing here is on by default. haze=1 and fade=1 bring back what PEAK does and nobody sees:
    // the empty haze, and the cross-fade between levels of detail.
    static class Trial
    {
        static float lod = 1, lodSet, small = -1;
        static int cascades, shadow;
        static bool occlusion, upscale;
        internal static bool Haze, NoFade = true, NoLowWater;
        internal static readonly HashSet<string> Used = new HashSet<string>();      // AbTest leaves these alone
        static UpscalingFilterSelection upscaler;

        public static void Read()
        {
            var text = Environment.GetEnvironmentVariable("PEAKNX_RENDER");
            if (string.IsNullOrEmpty(text)) return;
            foreach (var word in text.Split(' ', StringSplitOptions.RemoveEmptyEntries))
            {
                var kv = word.Split('=');
                string key = kv[0], v = kv.Length > 1 ? kv[1] : "";
                float.TryParse(v, System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out float n);
                if (key == "lod" && n >= 0.2f && n <= 2) lod = n;
                else if (key == "occlusion") occlusion = n > 0;
                else if (key == "foliage") RenderTuning.AllMotion = n > 0;
                else if (key == "haze") Haze = n > 0;
                else if (key == "fade" && (v == "0" || v == "1")) NoFade = v == "0";
                else if (key == "lowwater" && v == "0") NoLowWater = true;
                else if (key == "cascades" && n >= 1 && n <= 4) cascades = (int)n;
                else if (key == "shadow" && n >= 512 && n <= 2048) shadow = (int)n;
                else if (key == "small" && n >= 0 && n <= 5) small = n;
                else if (key == "upscaler" && (v == "fsr" || v == "linear")) { upscale = true; upscaler = v == "fsr" ? UpscalingFilterSelection.FSR : UpscalingFilterSelection.Linear; }
                else { Debug.Log("[peak-nx] render_test: unknown \"" + word + "\""); continue; }
                Used.Add(key);
                Debug.Log("[peak-nx] render_test: " + word);
            }
        }

        // The game's own settings write some of these again later.
        public static void Keep()
        {
            if (lod != 1 && QualitySettings.lodBias != lodSet) QualitySettings.lodBias = lodSet = QualitySettings.lodBias * lod;
            if (!(GraphicsSettings.currentRenderPipeline is UniversalRenderPipelineAsset urp)) return;
            if (occlusion && !urp.gpuResidentDrawerEnableOcclusionCullingInCameras) urp.gpuResidentDrawerEnableOcclusionCullingInCameras = true;
            if (small >= 0 && Mathf.Abs(urp.smallMeshScreenPercentage - small) > 0.001f) urp.smallMeshScreenPercentage = small;
            if (cascades > 0 && urp.shadowCascadeCount != cascades) urp.shadowCascadeCount = cascades;
            if (shadow > 0 && urp.mainLightShadowmapResolution != shadow) RenderTuning.ShadowMap(urp, shadow);
            if (upscale && urp.upscalingFilter != upscaler) urp.upscalingFilter = upscaler;
        }
    }

    // config.txt: fps = 1
    sealed class FpsCounter : MonoBehaviour
    {
        GUIStyle style;
        string text = "";
        float since;
        int frames;

        void Awake() => useGUILayout = false;       // only labels at fixed places: no layout pass for OnGUI

        void Update()
        {
            frames++;
            float now = Time.realtimeSinceStartup;
            if (now - since < 0.5f) return;
            text = Mathf.RoundToInt(frames / (now - since)) + " fps" + (AbTest.Now == "" ? "" : "  " + AbTest.View + " " + AbTest.Now);
            since = now;
            frames = 0;
        }

        void OnGUI()
        {
            if (Event.current.type != EventType.Repaint) return;
            if (style == null) style = new GUIStyle { fontSize = Screen.height / 36, normal = { textColor = Color.white } };
            GUI.Label(new Rect(Screen.width * 0.02f, Screen.height * 0.02f, 600, 40), text, style);
        }
    }
}
