// Graphics settings for the console, chosen from measurements on a Switch (tools/recomp/PlayTest.cs, bench = 1).
// None of them changes what is drawn, except the shadow map (slightly softer edges) and how often the mirror is redrawn.
using System;
using System.Reflection;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;

namespace PeakNx
{
    public sealed class RenderTuning : MonoBehaviour
    {
        static readonly int Strength = Shader.PropertyToID("_Strength");
        static readonly Plane[] planes = new Plane[6];
        static UniversalRenderPipelineAsset done;
        static ScriptableRendererFeature scary;
        static Material scaryMaterial;

        public static void Boot()
        {
            var g = new GameObject("PeakNx.RenderTuning");
            DontDestroyOnLoad(g);
            g.AddComponent<RenderTuning>();
            if (Environment.GetEnvironmentVariable("PEAKNX_FPS") != null) g.AddComponent<FpsCounter>();
        }

        void Update()
        {
            if (GraphicsSettings.currentRenderPipeline is UniversalRenderPipelineAsset urp && urp != done)
            {
                done = urp;
                try { Apply(urp); }
                catch (Exception e) { Debug.Log("[peak-nx] graphics settings: " + e); }
            }
            // PEAK's "scary" full-screen effect is drawn at strength 0 all the time: 2 ms a frame for nothing.
            if (scary != null && scaryMaterial != null)
            {
                bool on = scaryMaterial.GetFloat(Strength) > 0.001f;
                if (scary.isActive != on) scary.SetActive(on);
            }
        }

        static void Apply(UniversalRenderPipelineAsset urp)
        {
            // PEAK draws all depths first anyway, but then shades hidden surfaces too. Using those depths takes the
            // beach's main pass from 119 to 16 ms.
            var renderer = (UniversalRendererData)urp.rendererDataList[0];
            renderer.depthPrimingMode = DepthPrimingMode.Forced;
            foreach (var f in renderer.rendererFeatures)
                if (f is FullScreenPassRendererFeature { passMaterial: not null } full && full.passMaterial.name.StartsWith("M_VFX_Scary"))
                {
                    scary = full;
                    scaryMaterial = full.passMaterial;
                }
            // 2048 costs 21 ms on the beach, 1024 7.5 ms.
            typeof(UniversalRenderPipelineAsset).GetField("m_MainLightShadowmapResolution", BindingFlags.Instance | BindingFlags.NonPublic)
                .SetValue(urp, (UnityEngine.Rendering.Universal.ShadowResolution)1536);
            Debug.Log($"[peak-nx] graphics set: depth priming, shadow map {urp.mainLightShadowmapResolution}, scary effect {(scary != null ? "on demand" : "not found")}");
        }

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

    // config.txt: fps = 1
    sealed class FpsCounter : MonoBehaviour
    {
        GUIStyle style;
        string text = "";
        float since;
        int frames;

        void Update()
        {
            frames++;
            float now = Time.realtimeSinceStartup;
            if (now - since < 0.5f) return;
            text = Mathf.RoundToInt(frames / (now - since)) + " fps";
            since = now;
            frames = 0;
        }

        void OnGUI()
        {
            if (Event.current.type != EventType.Repaint) return;
            if (style == null) style = new GUIStyle { fontSize = Screen.height / 36, normal = { textColor = Color.white } };
            GUI.Label(new Rect(Screen.width * 0.02f, Screen.height * 0.02f, 200, 40), text, style);
        }
    }
}
