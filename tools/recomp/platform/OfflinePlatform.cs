// PEAK's own IPlatform interface, implemented for a console without Steam: offline solo play only.
// Achievements and stats live in a local text file. It never logs in anywhere or talks to a server.
using System;
using System.Collections;
using System.Collections.Generic;
using System.IO;
using Portningsbolaget.Platforms;
using UnityEngine;

namespace PeakNx
{
    public sealed class OfflinePlatform : IPlatform
    {
        // Selects the branches PEAK's developers wrote for running without Steam.
        public static IReadOnlyList<string> Tags { get; } = new[] { "NoSteam" };

        public static string LocalNickName() => "Scout";

        // Android's streamingAssetsPath points inside the APK, where Directory.GetFiles cannot look.
        // The level bundles (14 GB) sit next to it as ordinary files instead.
        public static string StreamingAssets()
        {
            var p = Application.streamingAssetsPath;
            return p.StartsWith("jar:") ? Path.Combine(Application.persistentDataPath, "StreamingAssets") : p;
        }

        readonly Dictionary<string, int> values = new Dictionary<string, int>();
        bool dirty;

        static string Dir => Path.Combine(Application.persistentDataPath, "platform");
        static string StatsPath => Path.Combine(Dir, "stats.txt");

        public bool Initialized { get; private set; }
        public string NickName => LocalNickName();
        public PlatformUtility.PlatformFamily PlatformFamily => PlatformUtility.PlatformFamily.Switch;
        public Action<bool> OnStatsReceived { get; set; }
        public Action<string, string> OnJoinedSession { get; set; }
        public Action<bool> OnSignedInStateChanged { get; set; }

        // Quicksave stores this ID, so it has to survive restarts.
        public ulong UserID
        {
            get
            {
                if (!ulong.TryParse(PlayerPrefs.GetString("PeakNxUserID"), out var id))
                {
                    id = (ulong)UnityEngine.Random.Range(1000, int.MaxValue);
                    PlayerPrefs.SetString("PeakNxUserID", id.ToString());
                }
                return id;
            }
        }

        public void InitializeAfterAssembliesLoaded() => Textures.Boot();

        public void InitializeAfterSceneLoad()
        {
            RenderTuning.Boot();
            try
            {
                if (File.Exists(StatsPath))
                    foreach (var line in File.ReadAllLines(StatsPath))
                    {
                        int eq = line.LastIndexOf('=');
                        if (eq > 0 && int.TryParse(line.Substring(eq + 1), out var v)) values[line.Substring(0, eq)] = v;
                    }
            }
            catch (Exception e) { Debug.LogException(e); }
            Initialized = true;
        }

        public void Update() { }
        public void Teardown() => StoreStats();

        public void StoreStats()
        {
            if (!dirty || IslandRoute.On) return;
            try
            {
                Directory.CreateDirectory(Dir);
                var lines = new List<string>();
                foreach (var kv in values) lines.Add(kv.Key + "=" + kv.Value);
                WriteAtomic(StatsPath, System.Text.Encoding.UTF8.GetBytes(string.Join("\n", lines) + "\n"));
                dirty = false;
            }
            catch (Exception e) { Debug.LogException(e); }
        }

        void Set(string key, int value) { values[key] = value; dirty = true; }

        public void UnlockAchievement(string a) { Set("ach." + a, 1); StoreStats(); }
        public void GetAchievementState(string a, out bool achieved) => achieved = values.TryGetValue("ach." + a, out var v) && v != 0;
        public void ProgressAchievement(string a, int amount) { GetStat(a, out var v); SetStat(a, v + amount); }
        public void ClearAchievementsProgress() { values.Clear(); dirty = true; }
        public void RequestStats() => OnStatsReceived?.Invoke(true);
        public void RequestStats(string[] achievements) => RequestStats();
        public void InitStats(Tuple<string, int>[] targets) { }
        public bool GetStat(string s, out int value) { values.TryGetValue("stat." + s, out value); return true; }
        public bool SetStat(string s, int value) { Set("stat." + s, value); return true; }
        public bool GetProgress(string n, out int p, bool fromPrefs = false) => GetStat(n, out p);
        public bool SetProgress(string n, int p, bool toPrefs = false) => SetStat(n, p);
        public void SaveProgress(Action<FileResult> cb) { StoreStats(); cb?.Invoke(FileResult.Succeeded); }
        public void LoadProgress(Action<FileResult> cb) => cb?.Invoke(FileResult.Succeeded);
        public IEnumerator LoadProgressAsync(Action<FileResult> cb) { cb?.Invoke(FileResult.Succeeded); yield break; }

        public void HasInternetConnection(Action<bool> cb, bool explicitRetry = false) => cb?.Invoke(false);
        public void CanPlayMultiplayer(Action<RestrictedReason> cb) => cb?.Invoke(RestrictedReason.NoInternet);

        static string SavePath(string name) => Path.Combine(Dir, Path.GetFileName(name) + ".sav");

        public void RequestSaveExists(string n, Action<FileResult> cb) => cb?.Invoke(File.Exists(SavePath(n)) ? FileResult.Succeeded : FileResult.NotFound);

        public void RequestSave(string n, byte[] data, Action<FileResult> cb)
        {
            var r = FileResult.Succeeded;
            try { if (!IslandRoute.On) { Directory.CreateDirectory(Dir); WriteAtomic(SavePath(n), data); } }     // the benchmark saves nothing
            catch (Exception e) { Debug.LogException(e); r = FileResult.Failed; }
            cb?.Invoke(r);
        }

        public void RequestLoadAsync(string n, Action<FileResult, byte[]> cb)
        {
            byte[] data = null;
            var r = FileResult.NotFound;
            try { if (File.Exists(SavePath(n))) { data = File.ReadAllBytes(SavePath(n)); r = FileResult.Succeeded; } }
            catch (Exception e) { Debug.LogException(e); r = FileResult.Failed; }
            cb?.Invoke(r, data);
        }

        public IEnumerator RequestLoad(string n, Action<FileResult, byte[]> cb) { RequestLoadAsync(n, cb); yield break; }

        public void RequestDelete(string n, Action<FileResult> cb)
        {
            var r = FileResult.Succeeded;
            try { if (!IslandRoute.On) File.Delete(SavePath(n)); }
            catch (Exception e) { Debug.LogException(e); r = FileResult.Failed; }
            cb?.Invoke(r);
        }

        static void WriteAtomic(string path, byte[] data)
        {
            var tmp = path + ".tmp";
            File.WriteAllBytes(tmp, data);
            File.Delete(path);
            File.Move(tmp, path);
        }
    }
}
