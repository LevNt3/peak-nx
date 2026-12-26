// Keeps PEAK's RenderTextures sized for a 720p Switch screen and drops 64-bit depth buffers where 32-bit suffices.
// Called at startup from OfflinePlatform.InitializeAfterAssembliesLoaded() and from Guidebook.OnEnable() (see Patcher.cs).
using UnityEngine;
using UnityEngine.Experimental.Rendering;
using UnityEngine.SceneManagement;
using UnityEngine.UI;

namespace PeakNx
{
    public static class Textures
    {
        static bool hooked;

        public static void Boot()
        {
            if (hooked) return;
            hooked = true;
            SceneManager.sceneLoaded += (_, __) => ShrinkRenderTextures();
            ShrinkRenderTextures();
        }

        // Runs after Awake and before Start / first render of each scene, so Mirror (3000x1500 + D32S8) is shrunk
        // before its camera allocates GPU memory.
        static void ShrinkRenderTextures()
        {
            foreach (var rt in Resources.FindObjectsOfTypeAll<RenderTexture>())
            {
                if (rt == null) continue;
                var n = rt.name;
                if (n == "Mirror")
                    Resize(rt, 1024, 512, GraphicsFormat.D24_UNorm_S8_UInt); // 2:1, matches 3000x1500
                else if (n == "BookRenderTexCurrent" || n == "BookRenderTexLast" || n == "BookRenderTexDummy")
                    Resize(rt, 1200, 600, GraphicsFormat.D24_UNorm_S8_UInt); // 2:1, matches 1800x900
                else if (n == "HeroRenderTex" || n == "PS5PhotoboothRenderTexDisplay" || n.StartsWith("PSPhotoboothRenderTexActual"))
                    Resize(rt, 16, 16, GraphicsFormat.None);                 // unused on Switch (HeroCamera disabled, PS5-only photobooth)
                else if (n == "PassportRenderTex" || n.StartsWith("PhotoboothRenderTex"))
                    Resize(rt, rt.width, rt.height, GraphicsFormat.D24_UNorm_S8_UInt);
            }
        }

        // Called from Guidebook.OnEnable() instead of its direct 3600x1800 / 1800x900 width/height writes.
        // Low renderScale (0.2x) sets scaleFactor=2 (3600x1800) so book text stays legible; cap it at 1800x900 (1x).
        // Other renderScales set scaleFactor=1 (1800x900); shrink to 1200x600 (2/3x) for 720p.
        public static void ResizeBook(Texture cur, Texture last, RenderTexture book, CanvasScaler scaler)
        {
            bool low = scaler != null && scaler.scaleFactor > 1.5f;
            int w = low ? 1800 : 1200, h = low ? 900 : 600;
            if (scaler != null) scaler.scaleFactor = low ? 1f : 2f / 3f;
            Resize(cur as RenderTexture, w, h, GraphicsFormat.D24_UNorm_S8_UInt);
            Resize(last as RenderTexture, w, h, GraphicsFormat.D24_UNorm_S8_UInt);
            Resize(book, w, h, GraphicsFormat.D24_UNorm_S8_UInt);
        }

        static void Resize(RenderTexture rt, int w, int h, GraphicsFormat depth)
        {
            if (rt == null) return;
            if (rt.width == w && rt.height == h && rt.depthStencilFormat == depth) return;
            if (rt.IsCreated()) rt.Release();
            rt.width = w;
            rt.height = h;
            rt.depthStencilFormat = depth;
        }
    }
}
