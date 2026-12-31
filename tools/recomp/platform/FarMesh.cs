// config.txt: far_mesh = <pixels>. Things far away are drawn with fewer triangles: while a level loads, coarser triangle lists are made
// from the user's own meshes and added to them as levels of detail inside the mesh ("Mesh LOD", new in Unity 6). The engine picks a
// level by size on screen, so that nothing moves by more than <pixels> pixels of a 720p picture; close up everything stays as it is.
// Vertices, textures and materials do not change. A mesh that something can collide with is left alone. Off by default.
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Runtime.InteropServices;
using Unity.Collections;
using Unity.Collections.LowLevel.Unsafe;
using UnityEngine;
using UnityEngine.Rendering;

namespace PeakNx
{
    static class FarMesh
    {
        [DllImport("peaknx")] static extern unsafe int peaknx_simplify(void* pos, void* attr, int vertices, void* idx, int n, float size, float error, void* result);
        [DllImport("peaknx")] static extern int peaknx_mesh_kept(int id);          // 1: Unity would have dropped its copy of this mesh, but was asked to keep it for us

        const int Levels = 8, MinTriangles = 100, MaxTriangles = 10000;   // level n may be 2^(n - Finest) of the mesh's size away from it
        const int Finest = 11;
        // Only what the level has many of: 157 of 309 meshes in Level_144, a third of the work, 92 % of the triangles that can go.
        const int MinCopies = 40, MinDrawn = 5000;
        const float Never = 0.01f;                  // as threshold, the least Unity takes: the full mesh, but for what is a few pixels big

        internal static float Pixels;               // 0: off. AbTest changes it
        static bool lists;
        static readonly System.Diagnostics.Stopwatch simplifying = new System.Diagnostics.Stopwatch();
        static readonly HashSet<int> done = new HashSet<int>();

        internal static void Read()
        {
            float.TryParse(Environment.GetEnvironmentVariable("PEAKNX_FARMESH"), NumberStyles.Float, CultureInfo.InvariantCulture, out float n);
            Pixels = n > 0 && n <= 8 ? n : 0;
            // ab = far_mesh=1 needs the lists as well, but starts without using them
            lists = Pixels > 0 || (Environment.GetEnvironmentVariable("PEAKNX_AB") ?? "").Contains("far_mesh=");
        }

        // Every frame: the game's own quality settings write this too.
        internal static void Keep()
        {
            float want = Pixels > 0 ? Pixels : Never;
            if (lists && QualitySettings.meshLodThreshold != want) QualitySettings.meshLodThreshold = want;
        }

        // After a scene has loaded and before anything of it is drawn.
        internal static void Build()
        {
            if (!lists) return;
            Keep();
            var clock = System.Diagnostics.Stopwatch.StartNew();
            var solid = new HashSet<Mesh>();
            foreach (var c in Resources.FindObjectsOfTypeAll<MeshCollider>()) if (c.sharedMesh != null) solid.Add(c.sharedMesh);
            var copies = new Dictionary<Mesh, int>();
            foreach (var f in Resources.FindObjectsOfTypeAll<MeshFilter>())
            {
                var mesh = f.sharedMesh;
                if (mesh != null) copies[mesh] = copies.TryGetValue(mesh, out int n) ? n + 1 : 1;
            }
            simplifying.Reset();
            int made = 0, seen = 0; long added = 0, freed = 0;
            foreach (var (mesh, count) in copies)
            {
                if (!done.Add(mesh.GetInstanceID())) continue;
                seen++;
                if (!mesh.isReadable) continue;
                try
                {
                    if (!solid.Contains(mesh))
                    {
                        long more = AddLevels(mesh, count);
                        if (more > 0) { made++; added += more; }
                    }
                }
                catch (Exception e) { Debug.Log($"[peak-nx] far_mesh: {mesh.name}: {e.Message}"); }
                if (peaknx_mesh_kept(mesh.GetInstanceID()) != 0) { mesh.UploadMeshData(true); freed++; }
            }
            Debug.Log($"[peak-nx] far_mesh: {made} of {seen} new meshes have coarser lists, {added >> 10} KB more, {freed} released, {clock.ElapsedMilliseconds} ms ({simplifying.ElapsedMilliseconds} simplifying)");
        }

        // Returns the bytes added, 0 if there is nothing to gain.
        static unsafe long AddLevels(Mesh mesh, int copies)
        {
            int subs = mesh.subMeshCount;
            if (mesh.lodCount > 1 || mesh.vertexCount < 3 || subs == 0) return 0;
            long all = 0;
            for (int s = 0; s < subs; s++) { if (mesh.GetTopology(s) != MeshTopology.Triangles) return 0; all += mesh.GetIndexCount(s); }
            if (all < MinTriangles * 3 || all > MaxTriangles * 3 || copies < MinCopies || all * copies < MinDrawn * 3) return 0;

            int vertices = mesh.vertexCount;
            using var datas = Mesh.AcquireReadOnlyMeshData(mesh);
            var data = datas[0];
            using var pos = new NativeArray<Vector3>(vertices, Allocator.TempJob);
            using var attr = new NativeArray<float>(vertices * 9, Allocator.TempJob);
            data.GetVertices(pos);
            float* a = (float*)attr.GetUnsafePtr();
            if (data.HasVertexAttribute(VertexAttribute.Normal))
            {
                using var n = new NativeArray<Vector3>(vertices, Allocator.TempJob); data.GetNormals(n);
                for (int i = 0; i < vertices; i++) *(Vector3*)(a + i * 9) = n[i];
            }
            if (data.HasVertexAttribute(VertexAttribute.TexCoord0))
            {
                using var uv = new NativeArray<Vector2>(vertices, Allocator.TempJob); data.GetUVs(0, uv);
                for (int i = 0; i < vertices; i++) *(Vector2*)(a + i * 9 + 3) = uv[i];
            }
            if (data.HasVertexAttribute(VertexAttribute.Color))
            {
                using var c = new NativeArray<Color>(vertices, Allocator.TempJob); data.GetColors(c);
                for (int i = 0; i < vertices; i++) *(Color*)(a + i * 9 + 5) = c[i];
            }

            bool wide = mesh.indexFormat == IndexFormat.UInt32;
            var old = new uint[wide ? data.GetIndexData<uint>().Length : data.GetIndexData<ushort>().Length];
            if (wide) data.GetIndexData<uint>().CopyTo(old);
            else { var raw = data.GetIndexData<ushort>(); for (int i = 0; i < old.Length; i++) old[i] = raw[i]; }

            float size = mesh.bounds.size.magnitude;
            var result = new List<uint>(old.Length * 2);          // every part: its full list, then the coarser ones
            var sub = new SubMeshDescriptor[subs];
            var range = new MeshLodRange[subs, Levels + 1];
            bool any = false;
            for (int s = 0; s < subs; s++)
            {
                var d = mesh.GetSubMesh(s);
                int start = result.Count;
                for (int i = 0; i < d.indexCount; i++) result.Add(old[d.indexStart + i]);
                var last = range[s, 0] = new MeshLodRange(0, (uint)d.indexCount);
                var full = new uint[d.indexCount];
                for (int i = 0; i < full.Length; i++) full[i] = old[d.indexStart + i] + (uint)d.baseVertex;
                // The coarsest first: once a list is not much shorter than the full one, the finer ones are not either.
                var found = new uint[Levels + 1][];
                simplifying.Start();
                for (int level = Levels; level >= 1 && full.Length > 36; level--)
                {
                    var less = new uint[full.Length];
                    int n;
                    fixed (uint* from = full, to = less)
                        n = peaknx_simplify(pos.GetUnsafeReadOnlyPtr(), a, vertices, from, full.Length, size, Mathf.Pow(2, level - Finest), to);
                    if (n < 3 || n > full.Length * 0.85f) break;
                    Array.Resize(ref less, n);
                    found[level] = less;
                }
                simplifying.Stop();
                for (int level = 1; level <= Levels; level++)
                {
                    var less = found[level];
                    if (less != null && less.Length < last.indexCount * 0.85f)
                    {
                        last = new MeshLodRange((uint)(result.Count - start), (uint)less.Length);
                        foreach (uint i in less) result.Add(i - (uint)d.baseVertex);
                        any = true;
                    }
                    range[s, level] = last;             // no better than the level before: the same list again
                }
                d.indexStart = start; d.indexCount = result.Count - start;
                sub[s] = d;
            }
            if (!any) return 0;

            const MeshUpdateFlags quiet = MeshUpdateFlags.DontRecalculateBounds | MeshUpdateFlags.DontValidateIndices | MeshUpdateFlags.DontResetBoneBounds;
            var bounds = mesh.bounds;
            mesh.SetIndexBufferParams(result.Count, mesh.indexFormat);
            if (wide) mesh.SetIndexBufferData(result, 0, 0, result.Count, quiet);
            else
            {
                var small = new ushort[result.Count];
                for (int i = 0; i < small.Length; i++) small[i] = (ushort)result[i];
                mesh.SetIndexBufferData(small, 0, 0, small.Length, quiet);
            }
            for (int s = 0; s < subs; s++) mesh.SetSubMesh(s, sub[s], quiet);
            mesh.lodCount = Levels + 1;
            for (int s = 0; s < subs; s++) for (int level = 0; level <= Levels; level++) mesh.SetLod(s, level, range[s, level], quiet);
            mesh.lodSelectionCurve = new Mesh.LodSelectionCurve(1, Finest);     // level = log2(pixels allowed / size in pixels) + Finest
            mesh.bounds = bounds;
            return (long)(result.Count - old.Length) * (wide ? 4 : 2);
        }
    }
}
