// Points PEAK's Steam entry points at PeakNx.OfflinePlatform. Usage: Patcher <managed dir> [search dir...]
// Every edit checks how many places it matched, so a game update fails here instead of misbehaving later.
using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using Mono.Cecil;
using Mono.Cecil.Cil;
using Mono.Cecil.Rocks;

var dir = args[0];
var resolver = new DefaultAssemblyResolver();
foreach (var a in args) resolver.AddSearchDirectory(a);
var rp = new ReaderParameters { AssemblyResolver = resolver, InMemory = true };
var platform = AssemblyDefinition.ReadAssembly(Path.Combine(dir, "PeakNx.Platform.dll"), rp).MainModule.GetType("PeakNx.OfflinePlatform");
MethodDefinition P(string n) => platform.Methods.Single(m => m.Name == n && m.Parameters.Count == 0);

void Edit(string file, Action<ModuleDefinition> edit)
{
    var path = Path.Combine(dir, file);
    using var asm = AssemblyDefinition.ReadAssembly(path, rp);
    if (asm.MainModule.AssemblyReferences.Any(r => r.Name == "PeakNx.Platform")) throw new Exception(file + " is already patched");
    edit(asm.MainModule);
    asm.Write(path);
}
IEnumerable<TypeDefinition> All(IEnumerable<TypeDefinition> ts) => ts.SelectMany(t => All(t.NestedTypes).Prepend(t));
IEnumerable<(MethodDefinition m, Instruction i)> Code(IEnumerable<TypeDefinition> ts) =>
    ts.SelectMany(t => t.Methods).Where(m => m.HasBody).SelectMany(m => m.Body.Instructions.ToArray().Select(i => (m, i)));
void Expect(string what, int got, int want) { if (got != want) throw new Exception($"{what}: matched {got}, expected {want}"); Console.WriteLine($"  {what}: {got}"); }
bool Calls(Instruction i, string type, string name) => i.Operand is MethodReference r && r.DeclaringType.FullName == type && r.Name == name;
void ReturnNow(ModuleDefinition mod, string type, string method)
{
    var body = mod.GetType(type).Methods.Single(m => m.Name == method).Body;
    body.Instructions.Clear(); body.ExceptionHandlers.Clear(); body.Variables.Clear();
    body.GetILProcessor().Emit(OpCodes.Ret);
    Console.WriteLine($"  {type}.{method}: returns immediately");
}

Edit("Managers.dll", mod =>
{
    var hits = Code(All(mod.Types)).Where(x => x.i.OpCode == OpCodes.Newobj && Calls(x.i, "SteamRuntimeManager", ".ctor")).ToList();
    Expect("platform = OfflinePlatform", hits.Count, 1);
    hits[0].i.Operand = mod.ImportReference(P(".ctor"));
});

Edit("Photon.dll", mod =>
{
    var hits = Code(All(mod.Types)).Where(x => x.i.OpCode == OpCodes.Newobj && Calls(x.i, "Portningsbolaget.Photon.SteamPhotonAuthManager", ".ctor")).ToList();
    Expect("Photon auth = PEAK's debug stub", hits.Count, 1);
    hits[0].i.Operand = mod.GetType("Portningsbolaget.Photon.DebugPhotonAuthManager").Methods.Single(m => m.IsConstructor);
    _ = mod.ImportReference(platform); // marks the module as patched
    mod.AssemblyReferences.Add(new AssemblyNameReference("PeakNx.Platform", new Version(1, 0, 0, 0)));
});

Edit("User.dll", mod =>
{
    // Epic Online Services has no Switch homebrew library; it is only used for online accounts and reports.
    ReturnNow(mod, "Portningsbolaget.Platforms.UserManager", "Initialize");
    ReturnNow(mod, "Portningsbolaget.Platforms.UserManager", "Teardown");
    mod.AssemblyReferences.Add(new AssemblyNameReference("PeakNx.Platform", new Version(1, 0, 0, 0)));
});

Edit("Assembly-CSharp.dll", mod =>
{
    var types = All(mod.Types).ToList();

    // Register the lobby service even without Steam: offline code still looks it up, then does nothing with it.
    // Runs first because it uses the CurrentPlayer.Tags check as its landmark.
    var reg = Code(types).Where(x => x.i.OpCode == OpCodes.Newobj && Calls(x.i, "SteamLobbyHandler", ".ctor")).ToList();
    Expect("SteamLobbyHandler registration", reg.Count, 1);
    var (awake, ctor) = reg[0];
    awake.Body.SimplifyMacros();
    var move = new[] { ctor.Previous, ctor, ctor.Next };
    var check = ctor.Previous;
    while (!Calls(check, "Unity.Multiplayer.PlayMode.CurrentPlayer", "get_Tags")) check = check.Previous;
    var il = awake.Body.GetILProcessor();
    foreach (var i in move) il.Remove(i);
    foreach (var i in move) il.InsertBefore(check, i);
    awake.Body.OptimizeMacros();

    // The files are named levels0-31.assetbundle; only Windows matches this pattern regardless of case.
    var maps = Code(types.Where(t => t.FullName == "MapBundleService")).Where(x => x.m.IsConstructor).ToList();
    var glob = maps.Where(x => x.i.OpCode == OpCodes.Ldstr && (string)x.i.Operand == "*Levels*.assetBundle").ToList();
    Expect("level bundle pattern", glob.Count, 1);
    glob[0].i.Operand = "levels*.assetbundle";
    var root = maps.Where(x => Calls(x.i, "UnityEngine.Application", "get_streamingAssetsPath")).ToList();
    Expect("level bundle folder", root.Count, 1);
    root[0].i.Operand = mod.ImportReference(P("StreamingAssets"));

    int tags = 0, name = 0, shot = 0, ach = 0;
    foreach (var (m, i) in Code(types))
    {
        if (Calls(i, "Unity.Multiplayer.PlayMode.CurrentPlayer", "get_Tags")) { i.Operand = mod.ImportReference(P("get_Tags")); tags++; }
        else if (Calls(i, "Steamworks.SteamFriends", "GetPersonaName")) { i.Operand = mod.ImportReference(P("LocalNickName")); name++; }
        else if (Calls(i, "Steamworks.SteamScreenshots", "TriggerScreenshot")) { i.OpCode = OpCodes.Nop; i.Operand = null; shot++; }
        // The offline platform does have achievements and stats, so keep that code path switched on.
        else if (m.DeclaringType.FullName.StartsWith("AchievementManager") && i.OpCode == OpCodes.Ldstr && (string)i.Operand == "NoSteam") { i.Operand = "NoAchievements"; ach++; }
    }
    // PEAK has its own handheld profile (render scale, shadows, texture size, world detail, no AO) and picks it on a
    // Steam Deck. Use it here too; these are only the defaults of the game's settings menu.
    var deck = types.Single(t => t.FullName == "SettingsHandler").Methods.Single(m => m.Name == "get_IsOnSteamDeck");
    deck.Body.Instructions.Clear(); deck.Body.ExceptionHandlers.Clear(); deck.Body.Variables.Clear();
    var dil = deck.Body.GetILProcessor(); dil.Append(dil.Create(OpCodes.Ldc_I4_1)); dil.Append(dil.Create(OpCodes.Ret));
    var loading = types.Single(t => t.FullName == "LoadingScreenHandler").Methods.Single(m => m.Name == "set_loading");
    var first = loading.Body.Instructions[0]; var lil = loading.Body.GetILProcessor();
    lil.InsertBefore(first, lil.Create(OpCodes.Ldarg_0));
    lil.InsertBefore(first, lil.Create(OpCodes.Call, mod.ImportReference(platform.Module.GetType("PeakNx.ConsolePad").Methods.Single(m => m.Name == "Loading"))));
    // Both ways to load a scene first wait for its bundle; the old scene is emptied before that (LevelSwitch.cs).
    var wait = Code(types.Where(t => t.FullName.StartsWith("LoadingScreenHandler"))).Where(x => Calls(x.i, "LoadingScreenHandler", "EnsureBundleLoaded")).ToList();
    Expect("scene loads", wait.Count, 2);
    foreach (var (m, i) in wait)
        m.Body.GetILProcessor().InsertAfter(i, Instruction.Create(OpCodes.Call, mod.ImportReference(platform.Module.GetType("PeakNx.LevelSwitch").Methods.Single(x => x.Name == "Clear"))));

    // Keep Guidebook render textures sized for 720p with 32-bit depth (see Textures.cs).
    var bookType = types.Single(t => t.FullName == "Guidebook");
    var bookOnEnable = bookType.Methods.Single(m => m.Name == "OnEnable");
    bookOnEnable.Body.SimplifyMacros();
    var bil = bookOnEnable.Body.GetILProcessor();
    var bookDims = bookOnEnable.Body.Instructions.Where(i => Calls(i, "UnityEngine.Texture", "set_width") || Calls(i, "UnityEngine.Texture", "set_height")).ToList();
    Expect("Guidebook RT size writes", bookDims.Count, 8);
    foreach (var i in bookDims) { i.OpCode = OpCodes.Pop; i.Operand = null; bil.InsertAfter(i, bil.Create(OpCodes.Pop)); }
    var isSingle = bookOnEnable.Body.Instructions.Where(i => i.OpCode == OpCodes.Ldfld && i.Operand is FieldReference { Name: "isSinglePage" }).ToList();
    Expect("Guidebook isSinglePage check", isSingle.Count, 1);
    var bookAnchor = isSingle[0].Previous; // ldarg.0 (simplified to ldarg) landed on by both branches of the RenderScale check
    if (bookAnchor.OpCode != OpCodes.Ldarg && bookAnchor.OpCode != OpCodes.Ldarg_0) throw new Exception("Guidebook.OnEnable: expected ldarg.0 before isSinglePage");
    var resizeBook = mod.ImportReference(platform.Module.GetType("PeakNx.Textures").Methods.Single(m => m.Name == "ResizeBook"));
    FieldDefinition BF(string n) => bookType.Fields.Single(f => f.Name == n);
    foreach (var ins in new[] {
        bil.Create(OpCodes.Ldfld, BF("currentRenderTexture")),
        bil.Create(OpCodes.Ldarg_0), bil.Create(OpCodes.Ldfld, BF("lastRenderTexture")),
        bil.Create(OpCodes.Ldarg_0), bil.Create(OpCodes.Ldfld, BF("guidebookRenderTexture")),
        bil.Create(OpCodes.Ldarg_0), bil.Create(OpCodes.Ldfld, BF("canvasScaler")),
        bil.Create(OpCodes.Call, resizeBook),
        bil.Create(OpCodes.Ldarg_0),
    }.Reverse()) bil.InsertAfter(bookAnchor, ins);
    bookOnEnable.Body.OptimizeMacros();

    // The Airport mirror is only drawn while it can be seen, and "Medium" renders at 0.5 instead of 0.4 (see RenderTuning.cs).
    var graphics = platform.Module.GetType("PeakNx.RenderTuning");
    var mirror = types.Single(t => t.FullName == "Mirror");
    var late = mirror.Methods.Single(m => m.Name == "LateUpdate").Body;
    var top = late.Instructions[0]; var mil = late.GetILProcessor();
    foreach (var n in new[] { "mirrorCamera", "mirrorTransform" })
    {
        mil.InsertBefore(top, mil.Create(OpCodes.Ldarg_0));
        mil.InsertBefore(top, mil.Create(OpCodes.Ldfld, mirror.Fields.Single(f => f.Name == n)));
    }
    mil.InsertBefore(top, mil.Create(OpCodes.Call, mod.ImportReference(graphics.Methods.Single(m => m.Name == "Mirror"))));
    var medium = Code(types.Where(t => t.FullName == "RenderScaleSetting")).Where(x => x.i.OpCode == OpCodes.Ldc_R4 && (float)x.i.Operand == 0.4f).ToList();
    Expect("medium render scale", medium.Count, 1);
    medium[0].i.Operand = 0.5f;

    if (tags < 15) throw new Exception($"CurrentPlayer.Tags: only {tags} uses found");
    Console.WriteLine($"  CurrentPlayer.Tags: {tags}");
    Expect("player name", name, 1); Expect("Steam screenshot", shot, 1); Expect("achievement checks", ach, 2);
});
Edit("LightVolume.Runtime.dll", mod =>
{
    // The light map is unpacked layer by layer into a GPU-only texture (see LightMap.cs).
    var light = platform.Module.GetType("PeakNx.LightMap");
    MethodReference M(string n) => mod.ImportReference(light.Methods.Single(m => m.Name == n && m.IsPublic));
    var unpack = mod.GetType("Peak.CompressableLightMap").Methods.Single(m => m.Name == "Decompress").Body;
    object Op(string n) => unpack.Instructions.Select(i => i.Operand).OfType<MemberReference>().First(r => r.Name == n);
    var ops = new[] { "DestroyLastLightMap", "rgbMapSlices", "alphaChannelSlices", "get_gridRes", "x", "y", "z", "hdrDecompressScalar" }.ToDictionary(n => n, Op);
    unpack.Instructions.Clear(); unpack.ExceptionHandlers.Clear(); unpack.Variables.Clear();
    var il = unpack.GetILProcessor();
    il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Call, (MethodReference)ops["DestroyLastLightMap"]);
    foreach (var f in new[] { "rgbMapSlices", "alphaChannelSlices" }) { il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, (FieldReference)ops[f]); }
    foreach (var f in new[] { "x", "y", "z" }) { il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Call, (MethodReference)ops["get_gridRes"]); il.Emit(OpCodes.Ldfld, (FieldReference)ops[f]); }
    il.Emit(OpCodes.Ldarg_0); il.Emit(OpCodes.Ldfld, (FieldReference)ops["hdrDecompressScalar"]);
    il.Emit(OpCodes.Call, M("Decompress")); il.Emit(OpCodes.Ret);

    var volume = mod.GetType("LightVolume").Methods;
    var load = volume.Single(m => m.Name == "LoadLightMapData").Body;
    var own = load.Instructions.Last(i => i.Operand is MethodReference { Name: "get_Uncompressed" });
    load.GetILProcessor().InsertAfter(own, Instruction.Create(OpCodes.Call, M("Pick")));
    var read = volume.Single(m => m.Name == "SamplePosition").Body.Instructions.Where(i => Calls(i, "UnityEngine.Texture3D", "GetPixel")).ToList();
    Expect("light map reads", read.Count, 1);
    read[0].OpCode = OpCodes.Call; read[0].Operand = M("Sample");
});
Edit("Zorro.Core.Runtime.dll", mod =>
{
    // See ScanIndex.cs. Same results as before, in the same order.
    var wanted = new[] { "Zorro.Core.CLI.ConsoleCommandAttribute", "Zorro.Core.CLI.TypeParserAttribute" };
    bool Has(ICustomAttributeProvider p) => p.HasCustomAttributes && p.CustomAttributes.Any(a => wanted.Contains(a.AttributeType.FullName));
    var lines = new List<string>(); int found = 0;
    foreach (var f in Directory.GetFiles(dir, "*.dll").OrderBy(f => f, StringComparer.Ordinal))
    {
        using var asm = AssemblyDefinition.ReadAssembly(f, rp);
        var types = All(asm.MainModule.Types).ToList();
        foreach (var t in types)
        {
            int n = t.Methods.Count(m => m.IsPublic && Has(m)) + (Has(t) ? 1 : 0);
            if (n == 0) continue;
            if (t.Methods.Any(m => m.IsPublic && !m.IsStatic && Has(m))) throw new Exception(t.FullName + ": instance console command, subclasses would inherit it");
            found += n; lines.Add(asm.Name.Name + "|" + t.FullName.Replace('/', '+'));
        }
        foreach (var (m, i) in Code(types))
            if (i.Operand is GenericInstanceMethod g && g.DeclaringType.Name == "ReflectionUtility" && g.Parameters.Count == 0
                && g.Name is "GetMethodsWithAttribute" or "GetClassesWithAttribute" && !wanted.Contains(g.GenericArguments[0].FullName))
                throw new Exception($"{m.FullName} searches for {g.GenericArguments[0].FullName}, which the scan index does not cover");
    }
    if (found < 50) throw new Exception($"only {found} console commands found");
    Console.WriteLine($"  console scan: {found} entries in {lines.Count} types");

    var scan = Code(new[] { mod.GetType("Zorro.Core.ReflectionUtility") })
        .Where(x => x.m.Parameters.Count == 0 && Calls(x.i, "System.Reflection.Assembly", "GetTypes")).ToList();
    Expect("console scan loops", scan.Count, 2);
    var index = platform.Module.GetType("PeakNx.ScanIndex");
    foreach (var (_, i) in scan) { i.OpCode = OpCodes.Call; i.Operand = mod.ImportReference(index.Methods.Single(m => m.Name == "Types")); }

    index.Methods.Single(m => m.Name == "Names").Body.Instructions.Single(i => i.OpCode == OpCodes.Ldstr).Operand = string.Join("\n", lines);
    platform.Module.Write(Path.Combine(dir, "PeakNx.Platform.dll"));
});
Console.WriteLine("patched " + dir);
