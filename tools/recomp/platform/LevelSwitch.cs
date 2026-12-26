// PEAK loads the next scene while the old one is still there: the Airport and a level together need 400 MB more than either.
// Here the old scene goes first, behind the loading screen; loading in single mode would destroy it a little later anyway.
using System.Collections;
using UnityEngine;
using UnityEngine.SceneManagement;

namespace PeakNx
{
    public static class LevelSwitch
    {
        // Wraps LoadingScreenHandler.EnsureBundleLoaded, which both of PEAK's ways to load a scene wait for.
        public static IEnumerator Clear(IEnumerator next)
        {
            var empty = SceneManager.CreateScene("PeakNx.Empty" + Time.frameCount);
            SceneManager.SetActiveScene(empty);
            for (int i = SceneManager.sceneCount - 1; i >= 0; i--)
            {
                var old = SceneManager.GetSceneAt(i);
                if (old != empty && old.isLoaded) yield return SceneManager.UnloadSceneAsync(old);
            }
            LightMap.Release();
            yield return Resources.UnloadUnusedAssets();
            System.GC.Collect();
            yield return next;
        }
    }
}
