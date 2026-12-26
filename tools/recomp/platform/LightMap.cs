// The level's light map, decompressed without needing the memory of a PC.
// PEAK stores it as one BC6H + one BC4 texture per layer and, when a level starts, unpacks them into a managed
// Color[] of the whole volume (320 MB), copies that into a readable Texture3D (167 MB) and uploads it (167 MB + 167 MB
// of staging). Here every layer goes through the same calls (GetPixels, SetPixels into RGBAHalf) but straight into a
// 3D texture that exists only on the GPU, a few layers per frame behind the loading screen. The game itself only ever
// reads the alpha channel back (wind shelter, ambience), so that stays in memory; the source layers are destroyed (they belong to the level's scene, which starts once).
using System;
using System.Collections;
using Unity.Collections;
using UnityEngine;
using UnityEngine.Rendering;

namespace PeakNx
{
    public sealed class LightMap : MonoBehaviour
    {
        const float FrameBudget = 0.03f;     // seconds of unpacking per frame; the loading screen is up
        static LightMap runner;
        static RenderTexture map;
        static NativeArray<ushort> alpha;
        static int w, h, d;

        // CompressableLightMap.Decompress, after it has destroyed the previous map.
        public static void Decompress(Texture2D[] rgb, Texture2D[] a, int x, int y, int z, float scalar)
        {
            if (runner == null)
            {
                runner = new GameObject("PeakNx.LightMap").AddComponent<LightMap>();
                DontDestroyOnLoad(runner.gameObject);
            }
            Release();
            w = x; h = y; d = z;
            map = new RenderTexture(new RenderTextureDescriptor(x, y, RenderTextureFormat.ARGBHalf, 0)
                { dimension = TextureDimension.Tex3D, volumeDepth = z, useMipMap = false, sRGB = false })
                { name = "LightVolumeBakeTexture", wrapMode = TextureWrapMode.Clamp, filterMode = FilterMode.Bilinear };
            map.Create();
            alpha = new NativeArray<ushort>(x * y * z, Allocator.Persistent, NativeArrayOptions.UninitializedMemory);
            for (int i = 0; i < z; i++)
            {
                var p = a[i].GetPixels();
                int at = i * x * y;
                for (int j = 0; j < p.Length; j++) alpha[at + j] = Mathf.FloatToHalf(p[j].r);
                if (i % 64 == 63) GC.Collect();
            }
            runner.StartCoroutine(runner.Fill(rgb, a, scalar));
        }

        IEnumerator Fill(Texture2D[] rgb, Texture2D[] a, float scalar)
        {
            float t = Time.realtimeSinceStartup, frame = t, worst = 0;
            var target = map;
            var layer = new Texture2D(w, h, TextureFormat.RGBAHalf, false, true);
            for (int i = 0; i < d; i++)
            {
                var p = rgb[i].GetPixels();
                bool scale = rgb[i].format != TextureFormat.BC6H;
                int at = i * w * h;
                for (int j = 0; j < p.Length; j++)
                {
                    p[j].a = Mathf.HalfToFloat(alpha[at + j]);
                    worst = Mathf.Max(worst, Mathf.Abs(p[j].a - Mathf.Round(p[j].a * 255) / 255));
                    if (scale) { p[j].r *= scalar; p[j].g *= scalar; p[j].b *= scalar; }
                }
                layer.SetPixels(p);
                layer.Apply(false);
                Graphics.CopyTexture(layer, 0, 0, target, i, 0);
                Destroy(rgb[i]);
                Destroy(a[i]);
                if (i % 32 == 31) { p = null; GC.Collect(); }
                if (Time.realtimeSinceStartup - frame < FrameBudget) continue;
                yield return null;
                frame = Time.realtimeSinceStartup;
            }
            Destroy(layer);
            GC.Collect();
            Debug.Log($"[peak-nx] light map {w}x{h}x{d} ready after {Time.realtimeSinceStartup - t:F1}s, alpha error {worst}");
        }

        public static void Release()
        {
            if (runner != null) runner.StopAllCoroutines();
            if (map != null) { map.Release(); DestroyImmediate(map); }
            map = null;
            if (alpha.IsCreated) alpha.Dispose();
        }

        // LightVolume.LoadLightMapData hands its texture to the shaders through this.
        public static Texture Pick(Texture own) => own != null ? own : map;

        // LightVolume.SamplePosition, instead of Texture3D.GetPixel (same clamping).
        public static Color Sample(Texture3D own, int x, int y, int z)
        {
            if (own != null) return own.GetPixel(x, y, z);
            if (!alpha.IsCreated) return default;
            x = Mathf.Clamp(x, 0, w - 1); y = Mathf.Clamp(y, 0, h - 1); z = Mathf.Clamp(z, 0, d - 1);
            return new Color(0, 0, 0, Mathf.HalfToFloat(alpha[x + w * (y + h * z)]));
        }
    }
}
