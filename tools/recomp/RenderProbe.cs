// Rendering probe: loads PEAK scenes in a stock Unity player without any PEAK game assemblies.
using System.Collections; using System.IO; using System.Linq; using UnityEngine; using UnityEngine.SceneManagement; using UnityEngine.Profiling; using UnityEngine.Rendering;
public class Probe : MonoBehaviour {
  static string Out => System.Environment.GetEnvironmentVariable("PROBE_OUT") ?? Application.persistentDataPath;
  [RuntimeInitializeOnLoadMethod(RuntimeInitializeLoadType.AfterSceneLoad)]
  public static void Boot(){ var g=new GameObject("Probe"); DontDestroyOnLoad(g); g.AddComponent<Probe>(); }
  static void SystemInfoL(){ L("cpus="+SystemInfo.processorCount+" workers="+Unity.Jobs.LowLevel.Unsafe.JobsUtility.JobWorkerCount); }
  static void L(string s)=>Debug.Log("[PROBE] "+s);
  void Start(){ StartCoroutine(Run()); }
  Camera cam; float farc=1500;
  IEnumerator Shot(string n, Vector3 p, Vector3 look){
    foreach(var c in FindObjectsByType<Camera>(FindObjectsSortMode.None)) if(c!=cam) c.enabled=false;
    if(cam==null){ cam=new GameObject("ProbeCam").AddComponent<Camera>(); DontDestroyOnLoad(cam.gameObject);} 
    cam.fieldOfView=70; cam.farClipPlane=farc; cam.nearClipPlane=0.1f; cam.transform.position=p; cam.transform.rotation=Quaternion.LookRotation(look);
    for(int i=0;i<40;i++) yield return null;
    float t=Time.realtimeSinceStartup; for(int i=0;i<60;i++) yield return null; float ms=(Time.realtimeSinceStartup-t)/60*1000;
    yield return new WaitForEndOfFrame();
    var tx=ScreenCapture.CaptureScreenshotAsTexture(); if(System.Environment.GetEnvironmentVariable("PROBE_LEVEL")==null) File.WriteAllBytes(Path.Combine(Out,n+".png"),ImageConversion.EncodeToPNG(tx)); Destroy(tx);
    L($"shot {n} pos={p} frame={ms:F2}ms alloc={Profiler.GetTotalAllocatedMemoryLong()>>20}MB gfx={Profiler.GetAllocatedMemoryForGraphicsDriver()>>20}MB");
  }
  IEnumerator Views(string n){
    var all=FindObjectsByType<Transform>(FindObjectsInactive.Include,FindObjectsSortMode.None);
    L($"{n}: transforms={all.Length} renderers={FindObjectsByType<Renderer>(FindObjectsSortMode.None).Length} lights={FindObjectsByType<Light>(FindObjectsSortMode.None).Length} pipeline={GraphicsSettings.currentRenderPipeline}");
    var sp=all.Where(t=>t.name.ToLower().Contains("spawn")).Take(12).ToArray(); foreach(var s in sp) L($"  spawn {s.name} {s.position} fwd={s.forward}");
    var bad=FindObjectsByType<Renderer>(FindObjectsSortMode.None).SelectMany(r=>r.sharedMaterials).Where(m=>m&&m.shader&&!m.shader.isSupported).Select(m=>m.shader.name).Distinct().ToArray(); L("unsupported shaders: "+bad.Length+" "+string.Join(",",bad));
    var c=FindObjectsByType<Camera>(FindObjectsInactive.Include,FindObjectsSortMode.None).Where(x=>x!=cam).ToArray(); foreach(var x in c) L($"  cam {x.name} {x.transform.position}");
    if(n=="Level"&&System.Environment.GetEnvironmentVariable("PROBE_LEVEL")!=null){ foreach(var far in new[]{1500f,300f,120f}){ farc=far; yield return Shot("beach_far"+far,new Vector3(0,12,-330),Vector3.forward); }
 var map=all.Where(t=>t.parent==null&&t.gameObject.scene.name.StartsWith("Level")).Select(t=>(t,n:t.GetComponentsInChildren<Renderer>().Length)).OrderByDescending(x=>x.n).Take(6).ToArray();
 foreach(var m in map){ L($"root {m.t.name} r={m.n}"); foreach(Transform ch in m.t){ int k=ch.GetComponentsInChildren<Renderer>().Length; if(k>300){ L($"   child {ch.name} r={k} pos={ch.position}"); foreach(Transform c2 in ch){int k2=c2.GetComponentsInChildren<Renderer>().Length; if(k2>300) L($"      {c2.name} r={k2} active={c2.gameObject.activeInHierarchy}");} } } }
 foreach(var r in FindObjectsByType<Renderer>(FindObjectsSortMode.None)) if(r.bounds.center.z>140||r.bounds.center.y>260) { var tr=r.transform; }
 var top=map[0].t; foreach(Transform ch in top){ var rs=ch.GetComponentsInChildren<Renderer>(); if(rs.Length>300 && rs.Average(r=>r.bounds.center.z)>-100) ch.gameObject.SetActive(false); else if(rs.Length>300) foreach(Transform c2 in ch){ var r2=c2.GetComponentsInChildren<Renderer>(); if(r2.Length>100&&r2.Average(r=>r.bounds.center.z)>-60) c2.gameObject.SetActive(false);} }
 yield return null; L("active renderers now "+FindObjectsByType<Renderer>(FindObjectsSortMode.None).Length);
 foreach(var far in new[]{1500f,300f,120f}){ farc=far; yield return Shot("beachOnly_far"+far,new Vector3(0,12,-330),Vector3.forward); } yield break; } var s0=sp.FirstOrDefault(t=>t.name.ToLower().Contains("spawnpoint"))??sp.FirstOrDefault(); Vector3 p=s0?s0.position+Vector3.up*1.8f:Vector3.up*10; Vector3 f=s0?s0.forward:Vector3.forward; f.y=0; if(f.sqrMagnitude<.01f) f=Vector3.forward;
    for(int i=0;i<4;i++) yield return Shot($"{n}_{i}",p,Quaternion.Euler(0,90*i,0)*f);
  }
  IEnumerator Run(){
    QualitySettings.vSyncCount=0; Application.targetFrameRate=-1; yield return new WaitForSeconds(1);
    L($"platform={Application.platform} gfx={SystemInfo.graphicsDeviceType} {SystemInfo.graphicsDeviceName}");
    bool lo=System.Environment.GetEnvironmentVariable("PROBE_LEVEL")!=null; if(lo){SystemInfoL();} foreach(var sc in lo?new string[0]:new[]{"Title","Airport"}){ float t=Time.realtimeSinceStartup; var op=SceneManager.LoadSceneAsync(sc); if(op==null){L("no scene "+sc);continue;} yield return op; L($"loaded {sc} {Time.realtimeSinceStartup-t:F1}s"); yield return new WaitForSeconds(1); yield return Views(sc);} 
    { float t=Time.realtimeSinceStartup; var br=AssetBundle.LoadFromFileAsync(Application.streamingAssetsPath+"/maps/levels0-31.assetbundle"); yield return br; var ab=br.assetBundle; if(ab==null) L("bundle FAILED"); else { L("bundle ok scenes="+ab.GetAllScenePaths().Length); var op=SceneManager.LoadSceneAsync(Path.GetFileNameWithoutExtension(ab.GetAllScenePaths()[0])); yield return op; L($"loaded level {Time.realtimeSinceStartup-t:F1}s"); yield return new WaitForSeconds(1); yield return Views("Level"); } }
    L("DONE"); Application.Quit();
  }
}
