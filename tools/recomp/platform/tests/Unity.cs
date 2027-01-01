// Stand-ins for the few parts of Unity that AbTest.cs and RenderTuning.cs touch. They only remember values. The frame
// order is Unity's: Update, coroutines, LateUpdate; stopping a coroutine does not run its finally blocks.
using System;
using System.Collections;
using System.Collections.Generic;
using System.Linq;

namespace UnityEngine
{
    public class Object
    {
        internal static readonly List<Object> All = new List<Object>();
        internal bool dead;
        public string name = "";
        public Object() => All.Add(this);
        public static bool operator ==(Object a, Object b) => Gone(a) ? Gone(b) : ReferenceEquals(a, b);
        public static bool operator !=(Object a, Object b) => !(a == b);
        static bool Gone(Object o) => o is null || o.dead;
        public static void Destroy(Object o) { o.dead = true; All.Remove(o); }
        public static void DontDestroyOnLoad(Object o) { }
        public static T[] FindObjectsByType<T>(FindObjectsSortMode m) where T : Object => All.OfType<T>().ToArray();
        public static T FindAnyObjectByType<T>() where T : Object => All.OfType<T>().FirstOrDefault();
    }
    public enum FindObjectsSortMode { None }
    public enum LODFadeMode { None, CrossFade, SpeedTree }
    public class LODGroup : Object { public LODFadeMode fadeMode; public bool animateCrossFading; }
    public class Component : Object
    {
        public Transform transform;
        public Component() => transform = this as Transform ?? new Transform();
        public T GetComponent<T>() where T : class => null;
    }
    public class MonoBehaviour : Component
    {
        internal readonly List<Stack<IEnumerator>> routines = new List<Stack<IEnumerator>>();
        public bool isActiveAndEnabled = true, useGUILayout = true;
        internal void Send(string message) => GetType().GetMethod(message, (System.Reflection.BindingFlags)0x34)?.Invoke(this, null);
        public void StartCoroutine(IEnumerator e) { var s = new Stack<IEnumerator>(); s.Push(e); routines.Add(s); Step(s); }
        public void StopAllCoroutines() => routines.Clear();
        static void Step(Stack<IEnumerator> s)
        {
            while (s.Count > 0)
            {
                if (!s.Peek().MoveNext()) { s.Pop(); continue; }
                if (s.Peek().Current is IEnumerator inner) s.Push(inner); else return;
            }
        }
        internal static void Frame(params MonoBehaviour[] all)
        {
            Time.frameCount++; Time.realtimeSinceStartup += 0.05f; Time.time += Time.timeScale == 0 ? 0 : Time.captureDeltaTime > 0 ? Time.captureDeltaTime : 0.05f;
            foreach (var b in all) b.Send("Update");
            foreach (var b in all) foreach (var s in b.routines.ToArray()) Step(s);
            foreach (var b in all) b.Send("LateUpdate");
        }
    }
    public class GameObject : Object
    {
        public static readonly Dictionary<string, GameObject> Paths = new Dictionary<string, GameObject>(); public object Part;
        public GameObject(string n) { } public T AddComponent<T>() where T : new() => new T();
        public static GameObject Find(string path) => Paths.TryGetValue(path, out var g) ? g : null; public T GetComponent<T>() where T : class => Part as T;
    }
    public class Transform : Component { public Transform() { } public Vector3 position; public Quaternion rotation; }
    public class Camera : Component { public static Camera main; public object targetTexture; public bool enabled; }
    public class Renderer : Component { public Bounds bounds; public bool enabled = true; public Material sharedMaterial; }
    public class MeshRenderer : Renderer { }
    public struct Bounds { public float SqrDistance(Vector3 p) => 0; }
    public struct Plane { }
    public static class GeometryUtility { public static void CalculateFrustumPlanes(Camera c, Plane[] p) { } public static bool TestPlanesAABB(Plane[] p, Bounds b) => true; }
    public struct Vector3 { public float x, y, z; public static float Distance(Vector3 a, Vector3 b) => MathF.Abs(a.x - b.x) + MathF.Abs(a.y - b.y) + MathF.Abs(a.z - b.z); }
    public struct Quaternion { public Vector3 eulerAngles; public static float Angle(Quaternion a, Quaternion b) => Vector3.Distance(a.eulerAngles, b.eulerAngles); }
    public static class Mathf
    {
        public static float Abs(float a) => MathF.Abs(a); public static float Sqrt(float a) => MathF.Sqrt(a); public static float Max(float a, float b) => MathF.Max(a, b);
        public static int RoundToInt(float a) => (int)MathF.Round(a); public static float Min(float a, float b) => MathF.Min(a, b); public static float Ceil(float a) => MathF.Ceiling(a);
    }
    public static class Application { public static void Quit() { } }
    public static class Time { public static int frameCount; public static float realtimeSinceStartup, captureDeltaTime, time, timeScale = 1; }
    public static class Screen { public static int width = 1280, height = 720; }
    public static class Debug { internal static readonly List<string> Lines = new List<string>(); public static void Log(object o) => Lines.Add(o + ""); }
    public static class QualitySettings { public static float lodBias = 0.85f; }
    public static class Resources { public static T[] FindObjectsOfTypeAll<T>() where T : Object => Object.All.OfType<T>().ToArray(); }
    public class Shader : Object
    {
        internal static readonly Dictionary<int, float> Global = new Dictionary<int, float>();
        public static int PropertyToID(string n) => n.GetHashCode();
        public static float GetGlobalFloat(int id) => Global.TryGetValue(id, out var v) ? v : 0;
        public static void SetGlobalFloat(string n, float v) => Global[PropertyToID(n)] = v;
        public static void DisableKeyword(string k) { }
    }
    public class Material : Object
    {
        public Shader shader; bool motion = true; readonly Dictionary<int, float> floats = new Dictionary<int, float>();
        public Material(string shader, bool motion = true) { this.shader = new Shader { name = shader }; this.motion = motion; }
        public Material(Material m) { shader = m.shader; motion = m.motion; name = m.name; }
        public bool GetShaderPassEnabled(string p) => motion;
        public void SetShaderPassEnabled(string p, bool on) => motion = on;
        public void SetFloat(string n, float v) => floats[Shader.PropertyToID(n)] = v;
        public float GetFloat(int id) => floats[id];
    }
    public struct Color { public static Color white; }
    public class GUIStyleState { public Color textColor; }
    public class GUIStyle { public int fontSize; public GUIStyleState normal; }
    public struct Rect { public Rect(float a, float b, float c, float d) { } }
    public static class GUI { public static void Label(Rect r, string s, GUIStyle g) { } }
    public enum EventType { Repaint }
    public class Event { public static Event current; public EventType type; }
}
namespace UnityEngine.SceneManagement
{
    public enum LoadSceneMode { Single }
    public struct Scene
    {
        public string name; internal int id;
        public static bool operator ==(Scene a, Scene b) => a.id == b.id;
        public static bool operator !=(Scene a, Scene b) => a.id != b.id;
    }
    public static class SceneManager
    {
        static Scene now;
        public static event Action<Scene, LoadSceneMode> sceneLoaded;
        public static Scene GetActiveScene() => now;
        internal static void Load(string name) { now = new Scene { name = name, id = now.id + 1 }; sceneLoaded?.Invoke(now, 0); }
    }
}
namespace UnityEngine.Rendering { public static class GraphicsSettings { public static object currentRenderPipeline; } }
namespace UnityEngine.Rendering.Universal
{
    public enum DepthPrimingMode { Forced } public enum DepthFormat { Depth_32 } public enum ScriptableRenderPassInput { Depth } public enum ShadowResolution { }
    public enum UpscalingFilterSelection { FSR, Linear }
    public class ScriptableRendererFeature : Object { public bool isActive { get; private set; } = true; public void SetActive(bool on) => isActive = on; }
    public class FullScreenPassRendererFeature : ScriptableRendererFeature { public Material passMaterial; public ScriptableRenderPassInput requirements; }
    public class DecalRendererFeature : ScriptableRendererFeature { }
    public class DecalProjector : MonoBehaviour
    {
        internal delegate void DecalProjectorAction(DecalProjector d);
        internal static event DecalProjectorAction onDecalAdd, onDecalRemove;
    }
    public class UniversalRendererData { public DepthPrimingMode depthPrimingMode; public DepthFormat depthAttachmentFormat; public List<ScriptableRendererFeature> rendererFeatures = new List<ScriptableRendererFeature>(); }
    public class UniversalRenderPipelineAsset
    {
        public object[] rendererDataList = { new UniversalRendererData() };
        ShadowResolution m_MainLightShadowmapResolution = (ShadowResolution)2048;
        public int mainLightShadowmapResolution => (int)m_MainLightShadowmapResolution;
        public bool gpuResidentDrawerEnableOcclusionCullingInCameras; public float smallMeshScreenPercentage = 0.2f; public int shadowCascadeCount = 2;
        public UpscalingFilterSelection upscalingFilter;
    }
}
namespace PeakNx { static class EarlyPrepass { internal static bool On; internal static void Read() { } internal static void Switch(bool on) => On = on; } }
namespace PeakNx { static class FarMesh { internal static float Pixels; internal static int Built; internal static void Read() { } internal static void Keep() { } internal static void Build() => Built++; } }   // FarMesh.cs needs the real engine
