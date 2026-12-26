// Test-only driver: plays PEAK's real menus and a run with a virtual gamepad and saves screenshots.
using System; using System.Collections; using System.IO; using System.Linq; using UnityEngine; using UnityEngine.InputSystem; using UnityEngine.InputSystem.LowLevel; using UnityEngine.Profiling; using UnityEngine.SceneManagement; using UnityEngine.UI;
public class PlayTest : MonoBehaviour {
  static string Out => Environment.GetEnvironmentVariable("PROBE_OUT") ?? Application.persistentDataPath;
  [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
  public static void Boot(){ var g=new GameObject("PlayTest"); DontDestroyOnLoad(g); g.AddComponent<PlayTest>(); }
  static void L(string s)=>Debug.Log("[PLAY] "+s);
  int errors; Gamepad pad; GamepadState st;
  void Awake(){ Application.logMessageReceived+=(m,t,k)=>{ if(k==LogType.Exception){ errors++; if(errors<60) L("EXC "+m.Split('\n')[0]+" @ "+(t??"").Split('\n').FirstOrDefault()); } }; }
  void Start(){ pad=InputSystem.AddDevice<Gamepad>(); StartCoroutine(Run()); }
  void Update(){ InputSystem.QueueStateEvent(pad,st); }
  int shot;
  IEnumerator Shot(string n){ yield return new WaitForEndOfFrame(); var x=ScreenCapture.CaptureScreenshotAsTexture(); File.WriteAllBytes(Path.Combine(Out,$"play_{shot++:00}_{n}.png"),ImageConversion.EncodeToPNG(x)); Destroy(x);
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
  IEnumerator Run(){
    yield return Until("Title",()=>SceneManager.GetActiveScene().name=="Title",60);
    yield return new WaitForSecondsRealtime(4); L("buttons: "+string.Join(" / ",FindObjectsByType<Button>(FindObjectsSortMode.None).Select(Txt))); yield return Shot("title");
    var retry=FindObjectsByType<Button>(FindObjectsSortMode.None).FirstOrDefault(b=>Txt(b).IndexOf("try again",StringComparison.OrdinalIgnoreCase)>=0);   // the "failed to connect" question: answer it, or it takes the jump button later
    var off=retry?retry.transform.parent.GetComponentsInChildren<Button>().FirstOrDefault(b=>b!=retry):null;
    if(off){ L("modal: "+Txt(off)); off.onClick.Invoke(); } yield return new WaitForSecondsRealtime(2);
    Click("offline"); yield return new WaitForSecondsRealtime(5); yield return Shot("menu");
    if(SceneManager.GetActiveScene().name=="Title"){ var mm=FindAnyObjectByType<MainMenu>(FindObjectsInactive.Include); if(mm) mm.playSoloButton.onClick.Invoke(); }
    yield return Until("Airport",()=>SceneManager.GetActiveScene().name=="Airport"&&Character.localCharacter,90);
    yield return new WaitForSecondsRealtime(6); yield return Shot("airport"); Mem("airport");
    yield return Until("Loaded",()=>!LoadingScreenHandler.loading,180);
    FindAnyObjectByType<AirportCheckInKiosk>().StartGame(0);
    yield return Until("Level",()=>SceneManager.GetActiveScene().name.StartsWith("Level_")&&Character.localCharacter,180);
    yield return new WaitForSecondsRealtime(12); yield return Shot("level_start"); Mem("level");
    yield return new WaitForSecondsRealtime(15); yield return Shot("level_awake");
    var p0=Character.localCharacter.Center;
    st.leftStick=new Vector2(0,1); yield return new WaitForSecondsRealtime(4); L($"walked {(Character.localCharacter.Center-p0).magnitude:F1}m"); yield return Shot("walk");
    st=st.WithButton(GamepadButton.South); yield return new WaitForSecondsRealtime(.3f); yield return Shot("jump"); st=st.WithButton(GamepadButton.South,false);
    for(int i=0;i<4;i++){ st.rightStick=new Vector2(.6f,0); yield return new WaitForSecondsRealtime(1); st.rightStick=Vector2.zero; yield return new WaitForSecondsRealtime(3); yield return Shot("roam"+i); }
    L($"moved total {(Character.localCharacter.Center-p0).magnitude:F1}m, exceptions={errors}"); L("DONE"); Application.Quit();
  }
}
