// config.txt: ab = haze=1 still=1 occlusion=1
// Measures what an option costs without a second run: on an island each word is switched on for ~100 frames, with ~100 frames
// without it before and after, over and over. The loader writes the GPU time per pass after each part, and
// tools/recomp/compare_runs.py makes the table. Stand still: each part says how far the view moved, and one that moved is not used.
// Words joined with + are switched on together: ab = fade=1 fade=1+occlusion=1
// Both sides see the same place, sun and clock. Settings of the loader (early_z, trim_shaders, ...) cannot be switched here.
using System;
using System.Collections;
using System.Collections.Generic;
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
        internal static string Now = "", View = "";     // View: IslandRoute.cs
        [DllImport("peaknx")] static extern void peaknx_mark(string what);

        // Clocks, through sys-clk (the loader's clocks.c): 1 if it took the wish, and whether they are as asked by now.
        [DllImport("peaknx")] static extern int peaknx_clock(int which, int mhz);
        [DllImport("peaknx")] static extern int peaknx_clocks_ready();
        [DllImport("peaknx")] static extern void peaknx_clocks_off();
        static readonly string[] Clocks = { "cpu", "gpu", "mem" };
        static bool clocks;             // one was asked for in this run

        internal static void ClocksOff() { Restore(); if (clocks) peaknx_clocks_off(); clocks = false; }

        static bool OnIsland => SceneManager.GetActiveScene().name.Contains("Level_") && Camera.main != null;

        static Action undo;             // puts back what the current part has switched

        void OnEnable() => StartCoroutine(Run());
        void OnDisable() { StopAllCoroutines(); Restore(); }       // a stopped coroutine does not clean up after itself

        internal static void Restore()
        {
            var u = undo;
            undo = null; Now = "";
            u?.Invoke();
        }

        // For pictures (IslandRoute.cs): on until Restore. False if it changes nothing.
        internal static bool Switch(string word)
        {
            Restore();
            undo = Change(word);
            if (undo != null) Now = word;
            return undo != null;
        }

        internal static List<string> Words() => new List<string>((Environment.GetEnvironmentVariable("PEAKNX_AB") ?? "").Split(' ', StringSplitOptions.RemoveEmptyEntries));

        // One view of the route: a part without any word before, between and after the others, at least three.
        internal static IEnumerator Round(List<string> words, string view)
        {
            View = view;
            yield return Part(null, null);
            foreach (var word in words.ToArray())
            {
                yield return Part(word, words);
                yield return Part(null, null);
            }
            for (int i = words.Count; i < 2; i++) yield return Part(null, null);
            View = "";
        }

        internal static IEnumerator Stay(int frames, string what)
        {
            peaknx_mark("");
            for (int i = 0; i < frames; i++) yield return null;
            peaknx_mark(what);
        }

        static IEnumerator Run()
        {
            var words = Words();
            while (words.Count > 0)
            {
                if (!OnIsland) { yield return null; continue; }
                foreach (var word in words.ToArray())
                {
                    yield return Part(null, null);
                    yield return Part(word, words);
                }
            }
        }

        // One word for a long time, measured all along, with a part without it before and after. For heat.
        internal static IEnumerator Hold(List<string> words, string view, float seconds)
        {
            View = view;
            yield return Part(null, null);
            yield return Part(words[0], words, seconds);
            yield return Part(null, null);
            View = "";
        }

        static IEnumerator Part(string word, List<string> words, float hold = 0)
        {
            if (!OnIsland) yield break;
            var scene = SceneManager.GetActiveScene();
            if (word != null)
            {
                try { undo = Change(word); }
                catch (Exception e) { Debug.Log($"[peak-nx] ab: {word}: {e}"); }
                if (undo == null)
                {
                    Debug.Log($"[peak-nx] ab: left out \"{word}\": unknown, on already, or in render_test as well");
                    words.Remove(word);
                    yield break;
                }
            }
            try
            {
                Now = word ?? "base";
                if (clocks) while (peaknx_clocks_ready() == 0) yield return null;       // if they never are, the loader ends the game
                for (int i = 0; i < Settle; i++)
                {
                    yield return null;
                    if (!OnIsland || SceneManager.GetActiveScene() != scene) yield break;
                }
                float end = Time.realtimeSinceStartup + hold;
                do
                {
                    var cam = Camera.main;
                    Vector3 at = cam.transform.position; Quaternion facing = cam.transform.rotation;
                    float away = 0, turned = 0, start = Time.realtimeSinceStartup;
                    peaknx_mark("");
                    for (int n = 0; n < Measure; n++)
                    {
                        yield return null;
                        if (cam == null || !OnIsland || SceneManager.GetActiveScene() != scene) yield break;
                        away = Mathf.Max(away, Vector3.Distance(at, cam.transform.position));
                        turned = Mathf.Max(turned, Quaternion.Angle(facing, cam.transform.rotation));
                    }
                    var angles = facing.eulerAngles;
                    peaknx_mark(FormattableString.Invariant(
                        $"ab {Now}: {(Time.realtimeSinceStartup - start) / Measure * 1000:F2} ms a frame, moved {away:F2} m {turned:F1} deg, at {at.x:F1} {at.y:F1} {at.z:F1} facing {angles.y:F0} {angles.x:F0}") + (View == "" ? "" : ", view " + View));
                } while (Time.realtimeSinceStartup < end);
            }
            finally { Restore(); }
        }

        // Switches a word on, or several joined with +, and returns how to switch back; null if any of them would measure nothing.
        static Action Change(string words)
        {
            var back = new Stack<Action>();
            void Back() { while (back.Count > 0) back.Pop()(); }
            try
            {
                foreach (var word in words.Split('+'))
                {
                    var b = One(word);
                    if (b == null) { Back(); return null; }
                    back.Push(b);
                }
            }
            catch { Back(); throw; }
            return Back;
        }

        static Action One(string word)
        {
            var kv = word.Split('=');
            // render_test sets its values again every frame and would undo ours, or add to it.
            if (kv.Length != 2 || Trial.Used.Contains(kv[0]) || !(GraphicsSettings.currentRenderPipeline is UniversalRenderPipelineAsset urp)) return null;
            if (!float.TryParse(kv[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float n)) return null;
            switch (kv[0])
            {
                case "haze" when n == 1: return Set(() => Trial.Haze, v => Trial.Haze = v, true);       // the empty haze, as in PEAK
                case "still" when n == 1: return RenderTuning.Motion(false, true);                      // motion pass for still objects, as in PEAK
                case "foliage" when n == 1: return RenderTuning.Motion(true, false);
                case "fade" when n == 1: return RenderTuning.Fade();                                     // the cross-fade, as in PEAK
                case "fade" when n == 0: return RenderTuning.NoFade();                                  // changes nothing: off by default
                case "lowwater" when n == 0: return RenderTuning.NoLowWater();
                case "occlusion" when n == 0 || n == 1:
                    return Set(() => urp.gpuResidentDrawerEnableOcclusionCullingInCameras, v => urp.gpuResidentDrawerEnableOcclusionCullingInCameras = v, n > 0);
                case "lod" when n >= 0.2f && n <= 2: return Set(() => QualitySettings.lodBias, v => QualitySettings.lodBias = v, QualitySettings.lodBias * n);
                case "small" when n >= 0 && n <= 5: return Set(() => urp.smallMeshScreenPercentage, v => urp.smallMeshScreenPercentage = v, n);
                case "cascades" when n >= 1 && n <= 4: return Set(() => urp.shadowCascadeCount, v => urp.shadowCascadeCount = v, (int)n);
                case "shadow" when n >= 512 && n <= 2048: return Set(() => urp.mainLightShadowmapResolution, v => RenderTuning.ShadowMap(urp, v), (int)n);
                case "far_mesh" when n > 0 && n <= 8: return Set(() => FarMesh.Pixels, v => { FarMesh.Pixels = v; FarMesh.Keep(); }, n);
                case "cpu": case "gpu": case "mem":
                    int which = Array.IndexOf(Clocks, kv[0]);
                    if (peaknx_clock(which, (int)n) == 0) return null;
                    clocks = true;
                    return () => peaknx_clock(which, 0);
                case "early_prepass" when n == 1: return Set(() => EarlyPrepass.On, EarlyPrepass.Switch, true);
                default: return null;
            }
        }

        // The old value comes back, unless the game's settings menu has written another one in the meantime.
        static Action Set<T>(Func<T> get, Action<T> set, T value)
        {
            var same = EqualityComparer<T>.Default;
            T old = get();
            if (same.Equals(old, value)) return null;
            set(value);
            T ours = get();
            return () => { if (same.Equals(get(), ours)) set(old); };
        }
    }
}
