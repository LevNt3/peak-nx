// config.txt: ab = haze=1 still=1 occlusion=1
// Measures what an option costs without a second run: on an island each word is switched on for ~100 frames, with ~100 frames
// without it before and after, over and over. The loader writes the GPU time per pass after each part, and
// tools/recomp/compare_runs.py makes the table. Stand still: each part says how far the view moved, and one that moved is not used.
// Both sides see the same place, sun and clock. Settings of the loader (early_z, trim_shaders, ...) cannot be switched here.
using System;
using System.Collections;
using System.Globalization;
using System.Runtime.InteropServices;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;
using UnityEngine.SceneManagement;

namespace PeakNx
{
    sealed class AbTest : MonoBehaviour
    {
        const int Settle = 45, Measure = 100;       // frames; the upscaler and the frames under way need some to settle
        internal static string Now = "";
        [DllImport("peaknx")] static extern void peaknx_mark(string what);

        static bool OnIsland => SceneManager.GetActiveScene().name.Contains("Level_") && Camera.main != null;

        IEnumerator Start()
        {
            var words = (Environment.GetEnvironmentVariable("PEAKNX_AB") ?? "").Split(' ', StringSplitOptions.RemoveEmptyEntries);
            if (words.Length == 0) yield break;
            while (true)
            {
                if (!OnIsland) { Now = ""; yield return null; continue; }
                foreach (var word in words)
                {
                    yield return Part(null);
                    yield return Part(word);
                }
            }
        }

        static IEnumerator Part(string word)
        {
            if (!OnIsland) yield break;
            Action undo = null;
            if (word != null)
            {
                try { undo = Change(word); }
                catch (Exception e) { Debug.Log($"[peak-nx] ab: {word}: {e}"); }
                if (undo == null) { Debug.Log($"[peak-nx] ab: cannot switch \"{word}\""); yield break; }
            }
            Now = word ?? "base";
            for (int i = 0; i < Settle; i++) yield return null;
            var cam = Camera.main;
            if (cam != null)
            {
                Vector3 at = cam.transform.position; Quaternion facing = cam.transform.rotation;
                float away = 0, turned = 0, start = Time.realtimeSinceStartup;
                int n = 0;
                peaknx_mark("");
                while (n < Measure)
                {
                    yield return null;
                    if (cam == null || !OnIsland) break;
                    n++;
                    away = Mathf.Max(away, Vector3.Distance(at, cam.transform.position));
                    turned = Mathf.Max(turned, Quaternion.Angle(facing, cam.transform.rotation));
                }
                if (n == Measure)
                {
                    var angles = facing.eulerAngles;
                    peaknx_mark(FormattableString.Invariant(
                        $"ab {Now}: {(Time.realtimeSinceStartup - start) / n * 1000:F2} ms a frame, moved {away:F2} m {turned:F1} deg, at {at.x:F1} {at.y:F1} {at.z:F1} facing {angles.y:F0} {angles.x:F0}"));
                }
            }
            undo?.Invoke();
        }

        // Switches one thing on and returns how to switch it back, or null.
        static Action Change(string word)
        {
            var kv = word.Split('=');
            if (kv.Length != 2 || !(GraphicsSettings.currentRenderPipeline is UniversalRenderPipelineAsset urp)) return null;
            float.TryParse(kv[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float n);
            switch (kv[0])
            {
                case "haze": Trial.Haze = true; return () => Trial.Haze = false;                              // the empty haze, as in PEAK
                case "still": RenderTuning.StillMotion(true); return () => RenderTuning.StillMotion(false);   // motion pass for still objects, as in PEAK
                case "foliage": RenderTuning.LeafMotion(false); return () => RenderTuning.LeafMotion(true);
                case "occlusion":
                    urp.gpuResidentDrawerEnableOcclusionCullingInCameras = true;
                    return () => urp.gpuResidentDrawerEnableOcclusionCullingInCameras = false;
                case "lod" when n > 0: { float o = QualitySettings.lodBias; QualitySettings.lodBias = o * n; return () => QualitySettings.lodBias = o; }
                case "small": { float o = urp.smallMeshScreenPercentage; urp.smallMeshScreenPercentage = n; return () => urp.smallMeshScreenPercentage = o; }
                case "cascades" when n >= 1 && n <= 4: { int o = urp.shadowCascadeCount; urp.shadowCascadeCount = (int)n; return () => urp.shadowCascadeCount = o; }
                case "shadow" when n >= 512 && n <= 2048: { int o = urp.mainLightShadowmapResolution; RenderTuning.ShadowMap(urp, (int)n); return () => RenderTuning.ShadowMap(urp, o); }
                default: return null;
            }
        }
    }
}
