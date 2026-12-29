// Is the heat haze pass on exactly while there is haze, and does the A/B mode leave everything as it was?
using System;
using System.Linq;
using System.Runtime.InteropServices;
using PeakNx;
using UnityEngine;
using UnityEngine.Rendering;
using UnityEngine.Rendering.Universal;
using UnityEngine.SceneManagement;

static class Tests
{
    [DllImport("peaknx")] static extern IntPtr last_mark();
    static string Mark => Marshal.PtrToStringUTF8(last_mark());

    static UniversalRenderPipelineAsset urp;
    static FullScreenPassRendererFeature haze, scary;
    static RenderTuning tuning; static AbTest ab;
    static Material rock, urpLit, leaf, deadLeaf;
    static int failed;

    static void Check(bool ok, string what) { if (!ok) { failed++; Console.WriteLine("  FAILED: " + what); } }
    static void Haze(float v) => Shader.SetGlobalFloat("_GlobalHazeAmount", v);
    static void Frames(int n) { while (n-- > 0) if (ab != null) MonoBehaviour.Frame(tuning, ab); else MonoBehaviour.Frame(tuning); }
    static bool Until(string part) { for (int i = 0; i < 2000; i++) { if (AbTest.Now == part) return true; Frames(1); } return false; }

    static UniversalRenderPipelineAsset Pipeline()
    {
        var p = new UniversalRenderPipelineAsset();
        haze = new FullScreenPassRendererFeature { passMaterial = new Material("fog", false) { name = "Shader Graphs_FogFeature" } };
        haze.passMaterial.SetFloat("_Noise_Distort_Amount", 0.01f);
        scary = new FullScreenPassRendererFeature { passMaterial = new Material("scary", false) { name = "M_VFX_Scary" } };
        scary.passMaterial.SetFloat("_Strength", 0);
        ((UniversalRendererData)p.rendererDataList[0]).rendererFeatures.AddRange(new ScriptableRendererFeature[] { haze, scary });
        return p;
    }

    static void Fresh(string words = null, string renderTest = null)
    {
        if (ab != null) { ab.Send("OnDisable"); ab = null; }
        if (tuning != null) tuning.Send("OnDisable");
        UnityEngine.Object.All.Clear(); Debug.Lines.Clear();
        foreach (var t in new[] { typeof(Trial), typeof(RenderTuning), typeof(AbTest) }) System.Runtime.CompilerServices.RuntimeHelpers.RunClassConstructor(t.TypeHandle);
        foreach (var (k, v) in new (string, object)[] { ("lod", 1f), ("lodSet", 0f), ("small", -1f), ("cascades", 0), ("shadow", 0), ("occlusion", false), ("Haze", false) })
            typeof(Trial).GetField(k, (System.Reflection.BindingFlags)0x38).SetValue(null, v);
        Trial.Used.Clear(); RenderTuning.AllMotion = false; QualitySettings.lodBias = 0.85f; Haze(0);
        GraphicsSettings.currentRenderPipeline = urp = Pipeline();
        rock = new Material("rock"); urpLit = new Material("lit", false); leaf = new Material("GD/FoliageGD"); deadLeaf = new Material("GD/FoliageGD", false);
        Environment.SetEnvironmentVariable("PEAKNX_RENDER", renderTest); Environment.SetEnvironmentVariable("PEAKNX_AB", words);
        Trial.Read();
        Camera.main = new Camera();
        tuning = new RenderTuning(); tuning.Send("OnEnable");
        SceneManager.Load("Airport"); Frames(2);
        SceneManager.Load("Level_7"); Frames(2);
        if (words != null) { ab = new AbTest(); ab.Send("OnEnable"); }
    }

    static string State() => string.Join(" ", Trial.Haze, haze.isActive, urp.gpuResidentDrawerEnableOcclusionCullingInCameras, QualitySettings.lodBias, urp.smallMeshScreenPercentage,
        urp.shadowCascadeCount, urp.mainLightShadowmapResolution, rock.GetShaderPassEnabled(""), urpLit.GetShaderPassEnabled(""), leaf.GetShaderPassEnabled(""), deadLeaf.GetShaderPassEnabled(""));

    static readonly string[] Words = { "haze=1", "still=1", "foliage=1", "occlusion=1", "lod=0.6", "small=1", "cascades=1", "shadow=1024" };

    static void HazeFollowsTheWeather()
    {
        Fresh();
        Check(!haze.isActive, "off without haze");
        Haze(1); Frames(1); Check(haze.isActive, "on in the same frame as the weather");
        Haze(0.02f); Frames(1); Check(!haze.isActive, "off with what a desert leaves behind");
        // a pixel is moved from 0.5 / 12.8 on: the pass must be there before
        for (float v = 0; v <= 1; v += 0.001f) { Haze(v); Frames(1); if (v * 0.01f * Screen.width >= 0.5f) Check(haze.isActive, "on at " + v); }
        Haze(-1); Frames(1); Check(haze.isActive, "on when it goes the other way");
    }

    static void HazeAcrossScenesAndPipelines()
    {
        Fresh();
        Haze(1); Frames(1); SceneManager.Load("Airport"); Frames(1); Check(haze.isActive, "a new scene does not decide, the value does");
        Haze(0); Frames(1); Check(!haze.isActive, "off after the level's haze is cleared");
        Haze(1); SceneManager.Load("Level_8"); Frames(1); Check(haze.isActive, "on in the next level");
        var (oldUrp, oldHaze) = (urp, haze);
        GraphicsSettings.currentRenderPipeline = urp = Pipeline(); Haze(0); Frames(1); Check(!haze.isActive, "another pipeline: its own feature is followed");
        Haze(1); GraphicsSettings.currentRenderPipeline = oldUrp; Frames(1); Check(oldHaze.isActive, "and the first one again after going back");
    }

    static void HazeWithoutAWatcher()
    {
        Fresh();
        Check(!haze.isActive && !scary.isActive, "both off at first");
        tuning.Send("OnDisable"); Check(haze.isActive && scary.isActive, "as in PEAK while the component is off");
        tuning.Send("OnEnable"); Frames(1); Check(!haze.isActive && !scary.isActive, "watched again");
    }

    static void EveryWordSwitchesAndReturns()
    {
        foreach (var word in Words)
        {
            Fresh(word); string before = State();
            Check(Until(word), word + " runs"); Frames(1); Check(State() != before, word + " changes something");
            Check(Until("base"), word + " ends"); Frames(1); Check(State() == before, $"{word} returns: {before} -> {State()}");
            Check(Mark.StartsWith("ab " + word + ": 50.00 ms a frame, moved 0.00 m"), "its line: " + Mark);
        }
        Fresh(string.Join(" ", Words)); string start = State();
        Frames(145 * 2 * Words.Length * 5); Until("base"); Frames(1); Check(State() == start, "nothing adds up over five rounds: " + State());
    }

    // seconds into the part: while it settles, and while it measures
    static void EveryWordReturnsWhenCutShort()
    {
        foreach (var word in Words) foreach (int into in new[] { 3, 80 })
        {
            Fresh(word); string before = State(); string at = $"{word}, frame {into}: ";
            Until(word); Frames(into); ab.Send("OnDisable"); Frames(1); Check(State() == before && AbTest.Now == "", at + "switched off");
            ab.Send("OnEnable"); Check(Until(word), at + "starts again"); Frames(into);
            string mark = Mark;
            SceneManager.Load("Airport"); Frames(2); Check(State() == before && AbTest.Now == "", at + "left the island: " + State());
            Check(Mark == mark, at + "no line for half a part");
            SceneManager.Load("Level_8"); Until(word); Frames(into); SceneManager.Load("Level_9"); Frames(2); Check(State() == before && AbTest.Now != word, at + "straight to another level");
            Until(word); Frames(into); Camera.main = null; Frames(2); Check(State() == before, at + "no camera"); Camera.main = new Camera();
            Until(word); Frames(into); Camera.main.transform.position.x += 5; Until("base"); Frames(1); Check(State() == before, at + "walked away");
            if (into == 80) Check(Mark.Contains("moved 5.00 m"), at + "and the line says so: " + Mark);
        }
    }

    static void ValuesThatWereNotTheUsual()
    {
        Fresh("occlusion=1"); ab.Send("OnDisable"); urp.gpuResidentDrawerEnableOcclusionCullingInCameras = true; ab.Send("OnEnable");
        Frames(1000); Check(urp.gpuResidentDrawerEnableOcclusionCullingInCameras, "occlusion that was on stays on");
        Check(Debug.Lines.Count(l => l.Contains("left out")) == 1, "said once, not every round");
        Fresh("lod=0.6"); Until("lod=0.6"); Frames(5); QualitySettings.lodBias = 1; Until("base"); Check(QualitySettings.lodBias == 1, "the player's new setting wins");
        Fresh("cascades=1"); Until("cascades=1"); Frames(5); urp.shadowCascadeCount = 4; Until("base"); Check(urp.shadowCascadeCount == 4, "also for shadows");
    }

    static void TogetherWithRenderTest()
    {
        foreach (var (word, test) in new[] { ("haze=1", "haze=1"), ("lod=0.6", "lod=0.8"), ("occlusion=1", "occlusion=1"), ("cascades=1", "cascades=3"), ("shadow=1024", "shadow=512"), ("small=1", "small=2"), ("foliage=1", "foliage=1") })
        {
            Fresh(word + " still=1", test); string before = State();
            Frames(2000); Until("base"); Frames(1); Check(State() == before, $"{word} against render_test {test}: {before} -> {State()}");
            Check(Debug.Lines.Any(l => l.Contains($"left out \"{word}\"")) && Until("still=1"), word + " is left out, the next word runs");
        }
        Fresh("haze still=x lod=9 nonsense=1 =1"); Frames(3000); Check(AbTest.Now == "" && Mark != "" && Debug.Lines.Count(l => l.Contains("left out")) == 5, "only bad words: it stops");
    }

    static void MaterialsThatComeAndGo()
    {
        Fresh("still=1"); Until("still=1"); Frames(5); var copy = new Material(rock); UnityEngine.Object.Destroy(rock);
        Until("base"); Check(!copy.GetShaderPassEnabled(""), "a copy made meanwhile is switched back too");
        Fresh("foliage=1"); Until("foliage=1"); Frames(5); copy = new Material(leaf);
        Until("base"); Check(copy.GetShaderPassEnabled("") && !deadLeaf.GetShaderPassEnabled(""), "also a leaf's, but not one that was off before");
        Fresh("still=1"); ab.Send("OnDisable"); var late = new Material("late"); ab.Send("OnEnable"); Until("still=1"); Until("base");
        Check(late.GetShaderPassEnabled(""), "one that was on all along stays on until the next scene");
    }

    static int Main()
    {
        foreach (var test in new Action[] { HazeFollowsTheWeather, HazeAcrossScenesAndPipelines, HazeWithoutAWatcher, EveryWordSwitchesAndReturns, EveryWordReturnsWhenCutShort, ValuesThatWereNotTheUsual, TogetherWithRenderTest, MaterialsThatComeAndGo })
        {
            Console.WriteLine(test.Method.Name);
            try { test(); } catch (Exception e) { failed++; Console.WriteLine("  FAILED: " + e); }
        }
        Console.WriteLine(failed == 0 ? "ok" : failed + " failed");
        return failed == 0 ? 0 : 1;
    }
}
