// PEAK's debug console looks for its commands by reading the attributes of every method in the program.
// Mono does that quickly; IL2CPP needs about 50 seconds for it. Patcher.cs looks the types up at build time
// and stores their names here, so the same search only visits types that contain something to find.
using System;
using System.Collections.Generic;
using System.Reflection;

namespace PeakNx
{
    public static class ScanIndex
    {
        static string Names() => ""; // "assembly|Namespace.Type+Nested" lines, written by Patcher.cs

        static Dictionary<string, List<string>> index;

        public static Type[] Types(Assembly assembly)
        {
            if (index == null)
            {
                index = new Dictionary<string, List<string>>();
                foreach (var line in Names().Split('\n'))
                {
                    var p = line.Split('|');
                    if (p.Length != 2) continue;
                    if (!index.TryGetValue(p[0], out var l)) index[p[0]] = l = new List<string>();
                    l.Add(p[1]);
                }
            }
            if (!index.TryGetValue(assembly.GetName().Name, out var names)) return Type.EmptyTypes;
            var types = new Type[names.Count];
            for (int i = 0; i < types.Length; i++) types[i] = assembly.GetType(names[i], true);
            return types;
        }
    }
}
