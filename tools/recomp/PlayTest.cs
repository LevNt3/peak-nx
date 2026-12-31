// Test-only driver: plays PEAK's real menus and a run with a virtual gamepad and saves screenshots.
// Asleep unless config.txt has bench = 1, bench = island or bench = pictures (platform/IslandRoute.cs), or env.txt has PLAYTEST=1 or TOUR=<level>, so a test build can also be played.
using System; using System.Collections; using System.IO; using System.Linq; using UnityEngine; using UnityEngine.InputSystem; using UnityEngine.InputSystem.LowLevel; using UnityEngine.Profiling; using UnityEngine.SceneManagement; using UnityEngine.UI; using Zorro.Core;
public class PlayTest : MonoBehaviour {
  static string Out => Environment.GetEnvironmentVariable("PROBE_OUT") ?? Application.persistentDataPath;
  [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
  public static void Boot(){ if(Tour==null&&!Bench&&!Island&&Environment.GetEnvironmentVariable("PLAYTEST")==null) return; var g=new GameObject("PlayTest"); DontDestroyOnLoad(g); g.AddComponent<PlayTest>(); }
  static void L(string s)=>Debug.Log("[PLAY] "+s);
  int errors; Gamepad pad; GamepadState st;
  void Awake(){ Application.logMessageReceived+=(m,t,k)=>{ if(k==LogType.Exception){ errors++; if(errors<60) L("EXC "+m.Split('\n')[0]+" @ "+(t??"").Split('\n').FirstOrDefault()); } }; }
  void Start(){ pad=InputSystem.AddDevice<Gamepad>(); StartCoroutine(Run()); }
  void Update(){ InputSystem.QueueStateEvent(pad,st); if(Island&&!ending&&PeakNx.IslandRoute.Ended(isle,Pressed)) End(); }
  // bench = island: the game's side of platform/IslandRoute.cs
  static bool Island=>PeakNx.IslandRoute.On;
  readonly Isle isle=new(); bool ending;
  bool Pressed=>Gamepad.all.Any(p=>p!=pad&&p.allControls.OfType<UnityEngine.InputSystem.Controls.ButtonControl>().Any(b=>b.wasPressedThisFrame));
  void End(){ ending=true; StopAllCoroutines(); st=default; StartCoroutine(Close()); }
  IEnumerator Close(){ yield return new WaitForSecondsRealtime(2); L("DONE"); Application.Quit(); }
  class Isle : PeakNx.IIsland {
    static readonly Vector3 Spot=new(16.2f,3.4f,-373.9f);     // on the beach of Level_144, where the player wakes up: the same place in every start
    const float Hour=10; CameraOverride cam; Vector3? at; static Character Me=>Character.localCharacter;
    public bool Ready=>Me&&!LoadingScreenHandler.loading&&MainCamera.instance&&DayNightManager.instance&&Problem==null&&Me.data.passedOutOnTheBeach<=0&&!Me.data.passedOut&&Me.data.isGrounded;
    public string Problem=>!Photon.Pun.PhotonNetwork.OfflineMode||Photon.Pun.PhotonNetwork.PlayerList.Length>1?"not alone and offline":!Me?"no player":Me.data.dead||Me.data.fullyPassedOut?"the player is down":null;
    public void Face(float yaw,float pitch){ if(Me) Me.data.lookValues=new Vector2(yaw,pitch); }
    public void Hold(float yaw,float pitch){ var c=MainCamera.instance.transform; if(at==null){ at=Vector3.Distance(c.position,Spot)<5?Spot:c.position; L($"the player's view is at {c.position}, the camera at {at}"); } if(!cam) cam=new GameObject("PeakNx.View").AddComponent<CameraOverride>();
      cam.fov=c.GetComponent<Camera>().fieldOfView; cam.transform.SetPositionAndRotation(at.Value,Quaternion.Euler(-pitch,yaw,0)); cam.DoOverride(); Keep(); }
    public void Keep(){ if(cam&&DayNightManager.instance) DayNightManager.instance.timeOfDay=Hour; }
    // Above everything within 5 m of the way, smoothed: the same way every time, and never inside a rock.
    float Ground(Vector3 p)=>Physics.Raycast(new Vector3(p.x,at.Value.y+120,p.z),Vector3.down,out var h,240,HelperFunctions.terrainMapMask,QueryTriggerInteraction.Ignore)?h.point.y:at.Value.y-1.7f;
    public void Fly(float heading,float metres){ if(!cam) return; var d=Quaternion.Euler(0,heading,0)*Vector3.forward; var g=new float[19]; for(int i=0;i<19;i++) g[i]=Ground(at.Value+d*(metres+i-9));
      float y=0; for(int i=0;i<9;i++) y+=g.Skip(i).Take(11).Max()/9; var p=at.Value+d*metres; p.y=y+2.2f; cam.transform.position=p; Keep(); }
    FileStream film; string filming;
    public IEnumerator Picture(string file){ if(file==null){ film?.Dispose(); film=null; filming=null; yield break; } yield return new WaitForEndOfFrame();
      if(filming!=file){ film?.Dispose(); var dir=Path.Combine(Out,"pictures"); Directory.CreateDirectory(dir); film=new FileStream(Path.Combine(dir,file+".jpgs"),FileMode.Create); filming=file; }
      var x=ScreenCapture.CaptureScreenshotAsTexture(); var b=ImageConversion.EncodeToJPG(x,95); UnityEngine.Object.Destroy(x); film.Write(BitConverter.GetBytes(b.Length),0,4); film.Write(b,0,b.Length); }
    public void Release(){ film?.Dispose(); film=null; filming=null; if(!cam) return; if(MainCamera.instance) MainCamera.instance.SetCameraOverride(null); Destroy(cam.gameObject); cam=null; }
  }
  static void Pin(int level){ var maps=SingletonAsset<MapBaker>.Instance; NextLevelService.debugLevelIndexOffset=level-GameHandler.GetService<NextLevelService>().NextLevelIndexOrFallback%maps.ScenePaths.Length; if(NextLevelService.debugLevelIndexOffset<0) NextLevelService.debugLevelIndexOffset+=maps.ScenePaths.Length; }
  int shot;
  IEnumerator Shot(string n){ if(Island){ L("at "+n); yield break; } yield return new WaitForEndOfFrame(); var x=ScreenCapture.CaptureScreenshotAsTexture(); File.WriteAllBytes(Path.Combine(Out,$"play_{shot++:00}_{n}.png"),ImageConversion.EncodeToPNG(x)); Destroy(x);
    L($"shot {n} scene={SceneManager.GetActiveScene().name} char={(Character.localCharacter?Character.localCharacter.Center.ToString():"none")} fps={1f/Time.smoothDeltaTime:F0} alloc={Profiler.GetTotalAllocatedMemoryLong()>>20}MB mono={Profiler.GetMonoUsedSizeLong()>>20}MB"); }
  IEnumerator Until(string what, Func<bool> f, float max){ float t=Time.realtimeSinceStartup; while(!f()){ if(Time.realtimeSinceStartup-t>max){ L("TIMEOUT "+what); yield return Shot("timeout_"+what); Application.Quit(1); yield break; } yield return null; } L($"{what} after {Time.realtimeSinceStartup-t:F1}s"); }
  static long Size(Texture t){ var f=t.graphicsFormat; if(f==0) return 0; long n=0; int d=t is Texture3D v?v.depth:t is Texture2DArray a?a.depth:t is Cubemap?6:t is CubemapArray c?6*c.cubemapCount:t is RenderTexture r?Math.Max(1,r.volumeDepth)*(r.dimension==UnityEngine.Rendering.TextureDimension.Cube?6:1):1;
    long bw=UnityEngine.Experimental.Rendering.GraphicsFormatUtility.GetBlockWidth(f),bh=UnityEngine.Experimental.Rendering.GraphicsFormatUtility.GetBlockHeight(f),bs=UnityEngine.Experimental.Rendering.GraphicsFormatUtility.GetBlockSize(f); int top=t is Texture2D q?q.loadedMipmapLevel:0;
    for(int m=top;m<Math.Max(1,t.mipmapCount);m++) n+=((Math.Max(1,t.width>>m)+bw-1)/bw)*((Math.Max(1,t.height>>m)+bh-1)/bh)*bs; return n*d; }
  static long Size(Mesh m){ long n=0; for(int i=0;i<m.vertexBufferCount;i++) n+=(long)m.vertexCount*m.GetVertexBufferStride(i); for(int i=0;i<m.subMeshCount;i++) n+=(long)m.GetIndexCount(i)*(m.indexFormat==UnityEngine.Rendering.IndexFormat.UInt16?2:4); return n; }
  static void Top(string what,System.Collections.Generic.IEnumerable<(string n,long b)> e){ var a=e.OrderByDescending(x=>x.b).ToList(); L($"MEM {what}: {a.Count} = {a.Sum(x=>x.b)>>20}MB; "+string.Join(", ",a.Take(12).Select(x=>$"{x.n} {x.b/1048576f:F1}"))); }
  static void Mem(string when){ L($"MEM == {when}: alloc {Profiler.GetTotalAllocatedMemoryLong()>>20} reserved {Profiler.GetTotalReservedMemoryLong()>>20} mono {Profiler.GetMonoUsedSizeLong()>>20}/{Profiler.GetMonoHeapSizeLong()>>20} gfx {Profiler.GetAllocatedMemoryForGraphicsDriver()>>20}");
    foreach(var g in Resources.FindObjectsOfTypeAll<Texture>().GroupBy(t=>t.GetType().Name+(t.isReadable?" readable":""))) Top(g.Key,g.Select(t=>(t.name+":"+t.width+"x"+t.height+":"+t.graphicsFormat,Size(t))));
    foreach(var g in Resources.FindObjectsOfTypeAll<Mesh>().GroupBy(m=>m.isReadable)) Top("Mesh"+(g.Key?" readable":""),g.Select(m=>(m.name+":"+m.vertexCount,Size(m))));
    foreach(var g in Resources.FindObjectsOfTypeAll<AudioClip>().GroupBy(c=>c.loadType+" "+c.loadState)) Top("Audio "+g.Key,g.Select(c=>(c.name,(long)c.samples*c.channels*2)));
    L("MEM objects: "+string.Join(", ",Resources.FindObjectsOfTypeAll<UnityEngine.Object>().GroupBy(o=>o.GetType().Name).OrderByDescending(g=>g.Count()).Take(30).Select(g=>g.Key+" "+g.Count()))); }
  static string Txt(Component b)=>string.Join("|",b.GetComponentsInChildren<TMPro.TMP_Text>().Select(t=>t.text));
  bool Click(string s){ foreach(var b in FindObjectsByType<Button>(FindObjectsSortMode.None)) if(b.interactable&&Txt(b).IndexOf(s,StringComparison.OrdinalIgnoreCase)>=0){ L("click '"+Txt(b)+"'"); b.onClick.Invoke(); return true; } return false; }
  // TOUR=<level>: draws every loaded material in every part of a level, so the driver's pipeline cache has it afterwards.
  static string Tour => Environment.GetEnvironmentVariable("TOUR");
  readonly System.Collections.Generic.HashSet<string> seen=new();
  IEnumerator Materials(string where){
    var cam=Camera.main; if(!cam){ L("no camera in "+where); yield break; }
    var cube=GameObject.CreatePrimitive(PrimitiveType.Cube); var mesh=cube.GetComponent<MeshFilter>().sharedMesh; Destroy(cube);
    var fresh=Resources.FindObjectsOfTypeAll<Material>().Where(m=>m.shader&&!m.shader.name.StartsWith("Hidden/")&&!m.shader.name.StartsWith("UI/")&&!m.shader.name.StartsWith("TextMeshPro")
      &&seen.Add(m.shader.name+"|"+string.Join(" ",m.shaderKeywords.OrderBy(k=>k))+"|"+m.renderQueue+"|"+m.enableInstancing)).ToList();
    L($"{where}: {fresh.Count} new materials, {fresh.Select(m=>m.shader.name).Distinct().Count()} shaders"); var block=new MaterialPropertyBlock(); block.SetFloat("_PeakNxTour",1);
    for(int from=0;from<fresh.Count;from+=20){ var made=new System.Collections.Generic.List<GameObject>();
      for(int i=from;i<Math.Min(from+20,fresh.Count);i++) for(int k=0;k<2;k++){ int n=i-from; var g=new GameObject("tour"); g.AddComponent<MeshFilter>().sharedMesh=mesh; var q=g.AddComponent<MeshRenderer>(); q.sharedMaterial=fresh[i]; if(k==1) q.SetPropertyBlock(block);
        g.transform.SetParent(cam.transform,false); g.transform.localPosition=new Vector3((n%5-2)*.5f+k*.2f,(n/5-1.5f)*.4f,2.5f); g.transform.localScale=Vector3.one*.15f; made.Add(g); }
      for(int f=0;f<5;f++) yield return null; foreach(var g in made) Destroy(g); }
  }
  static void Quality(int q){ var h=SettingsHandler.Instance; var urp=(UnityEngine.Rendering.Universal.UniversalRenderPipelineAsset)UnityEngine.Rendering.GraphicsSettings.currentRenderPipeline; L("quality "+q);
    urp.renderScale=q==2?1f:q==1?.4f:.2f; urp.upscalingFilter=q==2?UnityEngine.Rendering.Universal.UpscalingFilterSelection.Linear:UnityEngine.Rendering.Universal.UpscalingFilterSelection.STP;
    urp.shadowDistance=q==0?0:q==1?75:200; urp.shadowCascadeCount=q==2?2:1; }
  IEnumerator Look(){ for(int i=0;i<8;i++){ st.rightStick=new Vector2(.8f,i<4?.15f:-.15f); yield return new WaitForSecondsRealtime(.6f); st.rightStick=Vector2.zero; yield return new WaitForSecondsRealtime(.4f); } }
  IEnumerator All(string where){ for(int q=0;q<3;q++){ Quality(q); seen.Clear(); yield return Materials(where+" q"+q); yield return Look(); } }
  IEnumerator TourLevel(){
    for(int s=0;s<6;s++){ L("segment "+(Segment)s); if(s>0) try{ MapHandler.JumpToSegment((Segment)s); }catch(Exception e){ L("jump: "+e.Message); }
      yield return new WaitForSecondsRealtime(8); yield return All(((Segment)s).ToString()); }
    L("TOUR DONE"); yield return new WaitForSecondsRealtime(65); L("DONE"); Application.Quit();   // the loader saves the pipelines once a minute
  }
  // BENCH=1: measures on the console what each part of the picture costs. The loader prints GPU time per pass at every mark.
  static bool Bench => Environment.GetEnvironmentVariable("BENCH")=="1";
  [System.Runtime.InteropServices.DllImport("peaknx")] static extern void peaknx_mark(string what);
  static UnityEngine.Rendering.Universal.UniversalRenderPipelineAsset Urp=>(UnityEngine.Rendering.Universal.UniversalRenderPipelineAsset)UnityEngine.Rendering.GraphicsSettings.currentRenderPipeline;
  static UnityEngine.Rendering.Universal.UniversalRendererData Rend=>(UnityEngine.Rendering.Universal.UniversalRendererData)Urp.rendererDataList[0];
  const System.Reflection.BindingFlags Any=System.Reflection.BindingFlags.Instance|System.Reflection.BindingFlags.Public|System.Reflection.BindingFlags.NonPublic;
  static object Field(object o,string f,object v){ var i=o.GetType().GetField(f,Any); if(i==null){ L("no field "+f); return null; } var old=i.GetValue(o); i.SetValue(o,i.FieldType.IsEnum?Enum.ToObject(i.FieldType,Convert.ToInt32(v)):v); return old; }
  // applies one change and returns how to undo it
  static Action Urps(string f,object v){ var o=Field(Urp,f,v); return ()=>Field(Urp,f,o); }
  static Action Priming(){ Rend.depthPrimingMode=UnityEngine.Rendering.Universal.DepthPrimingMode.Forced; return ()=>Rend.depthPrimingMode=UnityEngine.Rendering.Universal.DepthPrimingMode.Disabled; }
  static Action Scale(float v){ var o=Urp.renderScale; Urp.renderScale=v; return ()=>Urp.renderScale=o; }
  static Action Upscaler(UnityEngine.Rendering.Universal.UpscalingFilterSelection f){ var o=Urp.upscalingFilter; Urp.upscalingFilter=f; return ()=>Urp.upscalingFilter=o; }
  static Action Feature(int i){ var f=Rend.rendererFeatures[i]; var on=f.isActive; f.SetActive(false); return ()=>f.SetActive(on); }
  static Action Shadows(float d){ var o=Urp.shadowDistance; Urp.shadowDistance=d; return ()=>Urp.shadowDistance=o; }
  static Action Mirrors(){ var c=Camera.allCameras.Where(x=>x.targetTexture&&x!=Camera.main).ToList(); L("other cameras: "+string.Join(", ",c.Select(x=>x.name+" "+x.targetTexture.width+"x"+x.targetTexture.height))); foreach(var x in c) x.enabled=false; return ()=>{ foreach(var x in c) if(x) x.enabled=true; }; }
  static Action Post(){ var d=Camera.main.GetComponent<UnityEngine.Rendering.Universal.UniversalAdditionalCameraData>(); var o=d.renderPostProcessing; d.renderPostProcessing=false; return ()=>d.renderPostProcessing=o; }
  static Action Lights(){ var ls=FindObjectsByType<Light>(FindObjectsSortMode.None).Where(l=>l.type!=LightType.Directional&&l.enabled).ToList(); L("small lights: "+ls.Count+", with shadows "+ls.Count(l=>l.shadows!=LightShadows.None)); foreach(var l in ls) l.enabled=false; return ()=>{ foreach(var l in ls) if(l) l.enabled=true; }; }
  static Action And(params Action[] undo)=>()=>{ foreach(var u in undo.Reverse()) u(); };
  IEnumerator Measure(string where,string what,Func<Action> change,bool shoot=false){ Action undo=null; try{ undo=change(); }catch(Exception e){ L($"{what}: {e.GetType().Name} {e.Message}"); yield break; }
    for(int i=0;i<30;i++) yield return null; peaknx_mark(""); float t=Time.realtimeSinceStartup; for(int i=0;i<60;i++) yield return null; peaknx_mark($"{where} / {what}: {(Time.realtimeSinceStartup-t)/60*1000:F1} ms a frame"); if(shoot) yield return Shot("bench_"+where+"_"+what.Replace(' ','_')); undo(); }
  IEnumerator BenchHere(string w,bool all){ var stp=UnityEngine.Rendering.Universal.UpscalingFilterSelection.STP; var fsr=UnityEngine.Rendering.Universal.UpscalingFilterSelection.FSR; var linear=UnityEngine.Rendering.Universal.UpscalingFilterSelection.Linear;
    Urp.renderScale=.4f; Urp.upscalingFilter=stp;
    yield return Measure(w,"base",()=>()=>{},true); yield return Measure(w,"priming",Priming,true); yield return Measure(w,"no mirrors",Mirrors);
    yield return Measure(w,"soft shadows low",()=>Urps("m_SoftShadowQuality",1),true); yield return Measure(w,"no shadows",()=>Shadows(0));
    yield return Measure(w,"fsr",()=>Upscaler(fsr),true); yield return Measure(w,"linear",()=>Upscaler(linear),true); yield return Measure(w,"no small lights",Lights);
    for(int i=0;i<Rend.rendererFeatures.Count;i++) if(Rend.rendererFeatures[i].isActive){ int k=i; yield return Measure(w,"without feature "+i,()=>Feature(k),true); }
    if(all){ yield return Measure(w,"scale 0.5",()=>Scale(.5f),true); yield return Measure(w,"scale 0.6",()=>Scale(.6f)); yield return Measure(w,"soft shadows medium",()=>Urps("m_SoftShadowQuality",2),true); yield return Measure(w,"shadow map 1024",()=>Urps("m_MainLightShadowmapResolution",1024),true);
      yield return Measure(w,"no post",Post); yield return Measure(w,"no resident drawer",()=>{ var o=Urp.gpuResidentDrawerMode; Urp.gpuResidentDrawerMode=UnityEngine.Rendering.GPUResidentDrawerMode.Disabled; return ()=>Urp.gpuResidentDrawerMode=o; });
      yield return Measure(w,"no reflection probe blending",()=>And(Urps("m_ReflectionProbeBlending",false),Urps("m_ReflectionProbeBoxProjection",false))); }
    yield return Measure(w,"priming, soft low, no mirrors",()=>And(Priming(),Urps("m_SoftShadowQuality",1),Mirrors()),true);
    yield return Measure(w,"priming, soft low, no mirrors, scale 0.6",()=>And(Priming(),Urps("m_SoftShadowQuality",1),Mirrors(),Scale(.6f)),true);
    yield return Measure(w,"priming, soft low, no mirrors, scale 0.6 fsr",()=>And(Priming(),Urps("m_SoftShadowQuality",1),Mirrors(),Scale(.6f),Upscaler(fsr)),true); }
  IEnumerator BenchLevel(){ yield return BenchHere("beach",true); foreach(var s in new[]{Segment.Tropics,Segment.Alpine,Segment.Caldera}){ try{ MapHandler.JumpToSegment(s); }catch(Exception e){ L("jump: "+e.Message); } yield return new WaitForSecondsRealtime(15); yield return BenchHere(s.ToString(),false); }
    L("BENCH DONE"); yield return new WaitForSecondsRealtime(5); Application.Quit(); }
  IEnumerator Run(){
    yield return Until("Title",()=>SceneManager.GetActiveScene().name=="Title",60);
    yield return new WaitForSecondsRealtime(4); L("buttons: "+string.Join(" / ",FindObjectsByType<Button>(FindObjectsSortMode.None).Select(Txt))); yield return Shot("title");
    var retry=FindObjectsByType<Button>(FindObjectsSortMode.None).FirstOrDefault(b=>Txt(b).IndexOf("try again",StringComparison.OrdinalIgnoreCase)>=0);   // the "failed to connect" question: answer it, or it takes the jump button later
    var off=retry?retry.transform.parent.GetComponentsInChildren<Button>().FirstOrDefault(b=>b!=retry):null;
    if(off){ L("modal: "+Txt(off)); off.onClick.Invoke(); } yield return new WaitForSecondsRealtime(2);
    Click("offline"); yield return new WaitForSecondsRealtime(5); yield return Shot("menu");
    if(SceneManager.GetActiveScene().name=="Title"){ var mm=FindAnyObjectByType<MainMenu>(FindObjectsInactive.Include); if(mm) mm.playSoloButton.onClick.Invoke(); }
    yield return Until("Airport",()=>SceneManager.GetActiveScene().name=="Airport"&&Character.localCharacter,90);
    yield return new WaitForSecondsRealtime(6); yield return Shot("airport"); if(!Island) Mem("airport");
    yield return Until("Loaded",()=>!LoadingScreenHandler.loading,180);
    if(Bench) yield return BenchHere("airport",true);
    if(Tour!=null){ yield return All("airport"); var maps=SingletonAsset<MapBaker>.Instance; L("levels "+string.Join(" ",maps.BiomeIDs)); Pin(int.Parse(Tour)); }
    if(Island){ if(isle.Problem is string why){ L("route: "+why); End(); yield break; } Pin(PeakNx.IslandRoute.Level); }
    FindAnyObjectByType<AirportCheckInKiosk>().StartGame(0);
    yield return Until("Level",()=>SceneManager.GetActiveScene().name.StartsWith("Level_")&&Character.localCharacter,180);
    if(Island){ yield return new WaitForSecondsRealtime(20); L($"route: {SceneManager.GetActiveScene().name}, render scale {Urp.renderScale:F2}, lod {QualitySettings.lodBias:F2}, shadows {Urp.shadowDistance:F0} m x{Urp.shadowCascadeCount}"); yield return PeakNx.IslandRoute.Run(isle); End(); yield break; }
    yield return new WaitForSecondsRealtime(12); yield return Shot("level_start"); Mem("level"); if(Tour!=null){ yield return TourLevel(); yield break; } if(Bench){ yield return BenchLevel(); yield break; }
    yield return new WaitForSecondsRealtime(15); yield return Shot("level_awake");
    var p0=Character.localCharacter.Center;
    st.leftStick=new Vector2(0,1); yield return new WaitForSecondsRealtime(4); L($"walked {(Character.localCharacter.Center-p0).magnitude:F1}m"); yield return Shot("walk");
    st=st.WithButton(GamepadButton.South); yield return new WaitForSecondsRealtime(.3f); yield return Shot("jump"); st=st.WithButton(GamepadButton.South,false);
    for(int i=0;i<4;i++){ st.rightStick=new Vector2(.6f,0); yield return new WaitForSecondsRealtime(1); st.rightStick=Vector2.zero; yield return new WaitForSecondsRealtime(3); yield return Shot("roam"+i); }
    L($"moved total {(Character.localCharacter.Center-p0).magnitude:F1}m, exceptions={errors}"); L("DONE"); Application.Quit();
  }
}
