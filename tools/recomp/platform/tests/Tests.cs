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
    [DllImport("peaknx")] static extern IntPtr all_marks();
    [DllImport("peaknx")] static extern void forget_marks();
    [DllImport("peaknx")] static extern IntPtr clocks_asked();
    static string Asked => Marshal.PtrToStringUTF8(clocks_asked());
    static string Mark => Marshal.PtrToStringUTF8(last_mark());

    static UniversalRenderPipelineAsset urp;
    static FullScreenPassRendererFeature haze, scary;
    static RenderTuning tuning; static AbTest ab;
    static Material rock, urpLit, leaf, deadLeaf;
    static LODGroup faded, plain;
    static MeshRenderer sea;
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
        foreach (var (k, v) in new (string, object)[] { ("lod", 1f), ("lodSet", 0f), ("small", -1f), ("cascades", 0), ("shadow", 0), ("occlusion", false), ("Haze", false), ("NoFade", true), ("NoLowWater", false) })
            typeof(Trial).GetField(k, (System.Reflection.BindingFlags)0x38).SetValue(null, v);
        Trial.Used.Clear(); RenderTuning.AllMotion = false; QualitySettings.lodBias = 0.85f; Haze(0);
        GraphicsSettings.currentRenderPipeline = urp = Pipeline();
        rock = new Material("rock"); urpLit = new Material("lit", false); leaf = new Material("GD/FoliageGD"); deadLeaf = new Material("GD/FoliageGD", false);
        sea = new MeshRenderer { sharedMaterial = new Material("GD/Water-GD") }; GameObject.Paths["Misc/Water/Collision"] = new GameObject("") { Part = sea };
        faded = Fading(); plain = new LODGroup { fadeMode = LODFadeMode.CrossFade };
        Environment.SetEnvironmentVariable("PEAKNX_RENDER", renderTest); Environment.SetEnvironmentVariable("PEAKNX_AB", words);
        Trial.Read();
        Camera.main = new Camera();
        tuning = new RenderTuning(); tuning.Send("OnEnable");
        SceneManager.Load("Airport"); Frames(2);
        SceneManager.Load("Level_7"); Frames(2);
        if (words != null) { ab = new AbTest(); ab.Send("OnEnable"); }
    }

    static string State() => string.Join(" ", Trial.Haze, haze.isActive, urp.gpuResidentDrawerEnableOcclusionCullingInCameras, QualitySettings.lodBias, urp.smallMeshScreenPercentage,
        urp.shadowCascadeCount, urp.mainLightShadowmapResolution, rock.GetShaderPassEnabled(""), urpLit.GetShaderPassEnabled(""), leaf.GetShaderPassEnabled(""), deadLeaf.GetShaderPassEnabled(""), faded.fadeMode, faded.animateCrossFading, plain.fadeMode, plain.animateCrossFading, sea.enabled, FarMesh.Pixels, EarlyPrepass.On);

    static readonly string[] Words = { "haze=1", "still=1", "foliage=1", "occlusion=1", "lod=0.6", "small=1", "cascades=1", "shadow=1024", "fade=1", "fade=1+occlusion=1", "lowwater=0", "far_mesh=1", "early_prepass=1" };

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
            Check(Mark.Replace(" 49.99 ", " 50.00 ").StartsWith("ab " + word + ": 50.00 ms a frame, moved 0.00 m"), "its line: " + Mark);      // the clock is a float, as in Unity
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
        foreach (var (word, test) in new[] { ("haze=1", "haze=1"), ("lod=0.6", "lod=0.8"), ("occlusion=1", "occlusion=1"), ("cascades=1", "cascades=3"), ("shadow=1024", "shadow=512"), ("small=1", "small=2"), ("fade=1", "fade=1"), ("fade=1+occlusion=1", "occlusion=1"), ("fade=1+occlusion=1", "fade=1"), ("foliage=1", "foliage=1") })
        {
            Fresh(word + " still=1", test); string before = State();
            Frames(2000); Until("base"); Frames(1); Check(State() == before, $"{word} against render_test {test}: {before} -> {State()}");
            Check(Debug.Lines.Any(l => l.Contains($"left out \"{word}\"")) && Until("still=1"), word + " is left out, the next word runs");
        }
        Fresh("haze still=x lod=9 nonsense=1 =1"); Frames(3000); Check(AbTest.Now == "" && Mark != "" && Debug.Lines.Count(l => l.Contains("left out")) == 5, "only bad words: it stops");
    }

    static void LowWater()
    {
        Fresh(); Check(sea.enabled, "drawn twice, as in PEAK");
        Fresh(null, "lowwater=0"); Check(!sea.enabled, "left out for a level");
        Fresh("lowwater=0"); Check(Until("lowwater=0") && !sea.enabled, "A/B: off"); Check(Until("base") && sea.enabled, "and on again");
        Fresh("lowwater=0 still=1"); sea.sharedMaterial = new Material("rock"); Check(Until("still=1") && sea.enabled, "another thing of that name stays");
        Fresh("lowwater=0 still=1"); GameObject.Paths.Clear(); Check(Until("still=1") && Debug.Lines.Any(l => l.Contains("left out \"lowwater=0\"")), "a level without it");
    }

    static void Together()
    {
        Fresh("fade=1+occlusion=1 fade=1"); string before = State();
        Until("fade=1+occlusion=1"); Check(faded.animateCrossFading && urp.gpuResidentDrawerEnableOcclusionCullingInCameras, "both on");
        Until("fade=1"); Check(faded.animateCrossFading && !urp.gpuResidentDrawerEnableOcclusionCullingInCameras, "then only the one");
        Until("base"); Check(State() == before, "and all back");
        foreach (var word in new[] { "fade=1+nonsense=1", "occlusion=1+", "occlusion=1+occlusion=1" })
        {
            Fresh(word + " still=1"); before = State(); Check(Until("still=1"), word + ": left out as a whole");
            Until("base"); Frames(1); Check(State() == before && Debug.Lines.Any(l => l.Contains($"left out \"{word}\"")), word + " leaves nothing behind: " + State());
        }
    }

    static LODGroup Fading() => new LODGroup { fadeMode = LODFadeMode.CrossFade, animateCrossFading = true };
    static bool Fades(LODGroup g) => g.animateCrossFading && g.fadeMode == LODFadeMode.CrossFade;
    static bool Off(LODGroup g) => !g.animateCrossFading && g.fadeMode == LODFadeMode.None;
    static void CrossFade()
    {
        Fresh(); Check(Off(faded), "off for a level unless asked"); Check(plain.fadeMode == LODFadeMode.CrossFade, "a fade that is not animated is left alone");
        var next = Fading(); SceneManager.Load("Level_8"); Check(Off(next), "and for the next one");
        Fresh(null, "fade=0"); Check(Off(faded) && !Debug.Lines.Any(l => l.Contains("unknown")), "the line from before it was the default does no harm");
        Fresh(null, "fade=1"); Check(Fades(faded), "one setting brings it back"); next = Fading(); SceneManager.Load("Level_8"); Check(Fades(next), "in the next level too");
        Fresh(null, "fade=2"); Check(Off(faded) && Debug.Lines.Any(l => l.Contains("unknown")), "0 and 1 are all there is");
        Fresh("fade=1"); var other = Fading(); SceneManager.Load("Level_8"); Until("fade=1"); Check(Fades(faded) && Fades(other), "A/B: on"); var late = Fading();
        Frames(5); UnityEngine.Object.Destroy(faded); Until("base"); Check(Off(other) && Off(late), "and off again, also what came meanwhile; a group that is gone does not matter");
        Until("fade=1"); Check(Fades(other) && Fades(late), "round after round");
        Fresh("fade=0 still=1"); Check(Until("still=1") && Debug.Lines.Any(l => l.Contains("left out \"fade=0\"")), "nothing to measure: it is off already");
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

    // The game's side of the route, and PlayTest.cs around it.
    class Isle : MonoBehaviour, IIsland
    {
        public bool ready = true, held, button, closed; public string problem; public int keeps, kept; public Vector3 spawn = new Vector3 { x = 16, y = 3, z = -373 };
        public bool Ready => ready; public string Problem => problem;
        public void Face(float yaw, float pitch) => Check(!held, "turned while held");
        public void Hold(float yaw, float pitch)
        {
            Check(!held && AbTest.Now == "", "held between parts"); held = true;
            Camera.main.transform.position = spawn; Camera.main.transform.rotation = new Quaternion { eulerAngles = new Vector3 { x = (360 - pitch) % 360, y = yaw } };
        }
        public void Keep() { keeps++; if (held) kept++; }
        public void Release() { held = false; }
        public readonly System.Collections.Generic.List<string> film = new(); public readonly System.Collections.Generic.List<float> clock = new(); string where;
        public void Fly(float heading, float metres) { Check(held, "flies while held"); where = heading + " " + metres; }
        public System.Collections.IEnumerator Picture(string file)
        {
            if (file != null && file.StartsWith("still")) { Check(Time.timeScale == 0 && Time.frameCount % 64 == 0 && EarlyPrepass.On == file.EndsWith("early_prepass1"), "a still with the clock stopped"); film.Add(file + " " + where); clock.Add(Time.time); }
            else if (file != null) { Check(Time.timeScale == 1 && Time.captureDeltaTime > 0 && (AbTest.Now != "") == file.EndsWith("fade1"), "the clock steps, and the word is on when the file says so"); film.Add(file + " " + where); clock.Add(Time.time); }
            yield break;
        }
        public void Begin() => StartCoroutine(Go());
        System.Collections.IEnumerator Go() { yield return IslandRoute.Run(this); closed = true; }
        void Update() { if (!closed && IslandRoute.Ended(this, button)) { StopAllCoroutines(); closed = true; } }
        void LateUpdate() { if (AbTest.Now != "") Check(held, "a part without a held view"); }
    }
    static Isle isle;
    static string[] Marks => Marshal.PtrToStringUTF8(all_marks()).Split('\n', StringSplitOptions.RemoveEmptyEntries);
    static string LastLog => Debug.Lines.Last(l => l.Contains("route: "));
    static void Route(string words, bool ready = true) { Fresh(); Environment.SetEnvironmentVariable("PEAKNX_AB", words); forget_marks(); isle = new Isle { ready = ready }; isle.Begin(); }
    static int Play(int frames) { int n = 0; for (; n < frames && !isle.closed; n++) MonoBehaviour.Frame(tuning, isle); return n; }

    static void RouteFromStartToEnd()
    {
        Route("haze=1 still=1"); string before = State(); int n = Play(100000);
        Check(isle.closed && !isle.held && AbTest.Now == "" && State() == before && LastLog.EndsWith("route: done"), "ends and leaves nothing behind: " + LastLog);
        var one = new[] { "base", "haze=1", "base", "still=1", "base" };
        var want = Enumerable.Range(0, IslandRoute.Rounds).SelectMany(_ => new[] { "mountain", "away" }.SelectMany(v => one.Select(w => v + " " + w)));
        var got = Marks.Select(m => m.Split("view ")[1] + " " + m.Split(' ')[1].TrimEnd(':'));
        Check(got.SequenceEqual(want), "order of the parts: " + string.Join(", ", got.Take(12)));
        Check(Marks.All(m => m.Contains("moved 0.00 m 0.0 deg, at 16.0 3.0 -373.0 facing " + (m.EndsWith("mountain") ? "0 345" : "180 0"))), "the same two views every time: " + Marks[0] + " / " + Marks.Last());
        Check(isle.kept > 145 * Marks.Length - 10, "the sun is held all the time");
        Console.WriteLine($"  {n} frames, {Marks.Length} parts, e.g. {Marks[1]}");
    }

    static void Pictures()
    {
        Environment.SetEnvironmentVariable("BENCH", "pictures"); Check(IslandRoute.On && IslandRoute.Pictures, "bench = pictures saves nothing either");
        Route("fade=1"); Environment.SetEnvironmentVariable("BENCH", "pictures"); string before = State(); Play(100000);
        Check(isle.closed && !isle.held && State() == before && AbTest.Now == "" && Time.captureDeltaTime == 0 && LastLog.EndsWith("route: done"), "ends and leaves nothing behind: " + LastLog);
        var parts = isle.film.GroupBy(p => p.Split(' ')[0]).ToDictionary(g => g.Key, g => g.Select(p => p.Substring(p.IndexOf(' '))).ToList());
        Check(string.Join(" ", parts.Keys) == "forward.0.plain forward.1.fade1 forward.2.plain beach.0.plain beach.1.fade1 beach.2.plain", string.Join(" ", parts.Keys));
        foreach (var f in IslandRoute.Flights) Check(parts[f.name + ".0.plain"].Count == f.frames && parts[f.name + ".0.plain"].SequenceEqual(parts[f.name + ".1.fade1"]) && parts[f.name + ".0.plain"].SequenceEqual(parts[f.name + ".2.plain"]), "the same way three times: " + f.name);
        var clocks = new[] { 0f, 123.4f, 171.7f }.Select(t => { Route("fade=1"); Environment.SetEnvironmentVariable("BENCH", "pictures"); Time.time = t; Play(100000); return isle.clock; }).ToArray();
        Check(clocks.All(c => c.Count == 570 && c.Zip(clocks[0], (a, b) => MathF.Abs(a - b)).Max() < 0.001f) && clocks[0][0] > 180 && clocks[0][0] < 183, "every start films at the same times: " + clocks[1][0]);
        Route("early_prepass=1 fade=1"); Environment.SetEnvironmentVariable("BENCH", "pictures"); before = State(); Time.time = 0; Play(100000);
        Check(isle.closed && State() == before && Time.timeScale == 1 && isle.film.Count == 15 + 570 && isle.film[1] == "still.0.1.early_prepass1 0 0" && isle.clock.Take(15).Distinct().Count() == 1 && isle.clock[15] > isle.clock[0] + 30, "stills, then films: " + isle.film.Count);
        Route("early_prepass=1"); Environment.SetEnvironmentVariable("BENCH", "pictures"); before = State(); Time.time = 170; while (isle.film.Count < 4) Play(1); isle.button = true; Play(3);
        Check(isle.closed && State() == before && Time.timeScale == 1, "stills cut short: the clock runs again");
        foreach (int at in new[] { 80, 300, 500 })
        {
            Route("fade=1"); Environment.SetEnvironmentVariable("BENCH", "pictures"); before = State(); Play(at); isle.button = true; Play(3);
            Check(isle.closed && !isle.held && State() == before && AbTest.Now == "" && Time.captureDeltaTime == 0, $"cut short at {at}: everything is back");
        }
        Environment.SetEnvironmentVariable("BENCH", null);
    }

    static void TurnAfterTurn()
    {
        Environment.SetEnvironmentVariable("BENCH", "turns"); Route(null); string before = State(); int n = Play(100000);
        Check(isle.closed && !isle.held && State() == before && IslandRoute.On && LastLog.EndsWith("route: done"), "saves nothing, ends and leaves nothing behind: " + LastLog);
        Check(Marks.SequenceEqual(Enumerable.Range(1, IslandRoute.Turns).Select(t => "turn " + t)), "every turn is in the log: " + Marks.Length);
        Console.WriteLine($"  {n} frames for {IslandRoute.Turns} turns");
        Environment.SetEnvironmentVariable("BENCH", null);
    }

    static void Clocks()
    {
        int had = Asked.Length;
        Route("cpu=1785+gpu=768 gpu=844 gpu=614"); Play(100000);
        string one = "0:1785 1:768 1:0 0:0 1:614 1:0 ", asked = Asked.Substring(had);      // 844 is refused by the loader
        Check(asked == string.Concat(Enumerable.Repeat(one, 2 * IslandRoute.Rounds)) + "off ", "asked and put back, in order: " + asked);
        Check(LastLog.EndsWith("route: done") && Debug.Lines.Count(l => l.Contains("left out \"gpu=844\"")) == 1, "a clock above the limit is left out");
        Environment.SetEnvironmentVariable("PEAKNX_HOLD", "60"); had = Asked.Length;
        Route("cpu=1785+gpu=768"); int n = Play(100000); asked = Asked.Substring(had);
        Check(asked == "0:1785 1:768 1:0 0:0 off " && Marks[0].StartsWith("ab base:") && Marks.Last().StartsWith("ab base:") && Marks.Length > 8 && Marks.Skip(1).SkipLast(1).All(m => m.StartsWith("ab cpu=1785+gpu=768:") && m.EndsWith("mountain")), $"held in one piece: {Marks.Length} {asked}");
        had = Asked.Length; Route("gpu=768"); Play(400); isle.button = true; Play(3);
        Check(isle.closed && Asked.Substring(had).EndsWith("1:0 off "), "a button: the clocks go back first: " + Asked.Substring(had));
        Environment.SetEnvironmentVariable("PEAKNX_HOLD", null); had = Asked.Length; Route("lod=0.6"); Play(100000);
        Check(Asked.Length == had, "no clocks without the words");
    }

    static void RouteWithoutWords()
    {
        foreach (var words in new[] { null, "nonsense=1" })
        {
            Route(words); Play(100000); Check(LastLog.EndsWith("route: done"), "ends");
            Check(Marks.Length >= 3 * 2 * IslandRoute.Rounds && Marks.All(m => m.StartsWith("ab base:")), $"at least three parts a view without any word ({words}): {Marks.Length}");
        }
    }

    static void RouteCutShort()
    {
        // before, while turning, settling and measuring, in a part with and without the word, in the second view
        foreach (int at in new[] { 0, 5, 30, 70, 150, 230, 330, 700, 1500 }) foreach (bool button in new[] { true, false })
        {
            Route("lod=0.6 occlusion=1"); string before = State(); Play(at);
            if (button) isle.button = true; else isle.problem = "the player is down";
            string s = $"frame {at}, {(button ? "button" : "problem")}: ";
            Check(Play(3) <= 2 || at == 0 && !button, s + "ends at once"); if (!isle.closed) continue;
            Check(!isle.held && AbTest.Now == "" && State() == before, s + "everything is back: " + State());
            Check(LastLog.EndsWith(button ? "a button was pressed" : "the player is down"), s + LastLog);
            int marks = Marks.Length; for (int i = 0; i < 300; i++) MonoBehaviour.Frame(tuning, isle); Check(Marks.Length == marks && isle.routines.Count == 0, s + "nothing goes on");
        }
    }

    static void RouteThatNeverStarts()
    {
        Route("haze=1", ready: false); int n = Play(100000);
        Check(n > 1100 && n < 1300 && Marks.Length == 0 && LastLog.EndsWith("did not get up"), $"gives up after a minute: {n} frames, {LastLog}");
        Environment.SetEnvironmentVariable("BENCH", "1"); Check(!IslandRoute.On, "bench = 1 is the old benchmark");
        Environment.SetEnvironmentVariable("BENCH", "island"); Check(IslandRoute.On, "bench = island"); Environment.SetEnvironmentVariable("BENCH", null); Check(!IslandRoute.On, "off without it");
    }

    static int Main()
    {
        foreach (var test in new Action[] { HazeFollowsTheWeather, HazeAcrossScenesAndPipelines, HazeWithoutAWatcher, CrossFade, LowWater, Together, EveryWordSwitchesAndReturns, EveryWordReturnsWhenCutShort, ValuesThatWereNotTheUsual, TogetherWithRenderTest, MaterialsThatComeAndGo, RouteFromStartToEnd, Clocks, RouteWithoutWords, TurnAfterTurn, Pictures, RouteCutShort, RouteThatNeverStarts })
        {
            Console.WriteLine(test.Method.Name);
            try { test(); } catch (Exception e) { failed++; Console.WriteLine("  FAILED: " + e); }
        }
        Console.WriteLine(failed == 0 ? "ok" : failed + " failed");
        return failed == 0 ? 0 : 1;
    }
}
