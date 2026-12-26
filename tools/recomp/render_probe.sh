#!/usr/bin/env bash
# Load PEAK's original scenes in Unity's stock Linux player (Vulkan) without any PEAK gameplay or
# platform assemblies, and save screenshots to scratch/recomp/rtest/. Run build_arm64.sh first.
# Headless (gamescope), no network, throwaway HOME. PROBE_LEVEL=1 measures frame time only.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); W=$ROOT/scratch/recomp; T=$W/rtest; E=$W/editor/Editor/Data
DATA=$(cd "$ROOT/tools" && python3 -c 'import peak_paths; print(peak_paths.find_peak_data())')
V=$E/PlaybackEngines/LinuxStandaloneSupport/Variations
rm -rf "$T"; mkdir -p "$T"/PEAK_Data/{Managed,Plugins} "$T"/home/{.config,.cache,.local/share}
cp "$V/linux64_player_nondevelopment_mono/UnityPlayer.so" "$T/"; cp "$V/linux64_player_nondevelopment_mono/LinuxPlayer" "$T/PEAK.x86_64"
cp -r "$V/linux64_player_nondevelopment_mono/Data/MonoBleedingEdge" "$DATA/boot.config" "$T/PEAK_Data/"
for f in "$DATA"/*; do b=$(basename "$f"); case $b in
  Managed|Plugins|boot.config|ScriptingAssemblies.json|RuntimeInitializeOnLoads.json) ;; *) ln -s "$f" "$T/PEAK_Data/$b";; esac; done
python3 - "$DATA" "$T/PEAK_Data" "$V/mono/Managed" "$E/MonoBleedingEdge/lib/mono/unityjit-linux" <<'P'
import glob, json, os, re, shutil, sys
data, out, engine, bcl = sys.argv[1:]
drop = re.compile(r'^(Assembly-CSharp|com\.rlab|Epic|Steam|Managers|Photon|Platform|Portnings|User\.|Unity\.Microsoft|Unity\.Services|XblPC|Zorro|pworld|websocket|unity-websocket|Ashley|Utilities|Sirenix\.OdinInspector\.Modules|Tayx|Unity\.Networking)')
for p in glob.glob(data + '/Managed/*.dll'):
    b = os.path.basename(p)
    if drop.match(b): continue
    src = next((s for s in (f'{engine}/{b}', f'{bcl}/{b}', f'{bcl}/Facades/{b}') if os.path.exists(s)), p)
    shutil.copy(src, f'{out}/Managed/{b}')
d = json.load(open(data + '/ScriptingAssemblies.json'))
z = [(n, t) for n, t in zip(d['names'], d['types']) if not drop.match(n)] + [('PeakProbe.dll', 16)]
json.dump({'names': [n for n, _ in z], 'types': [t for _, t in z]}, open(out + '/ScriptingAssemblies.json', 'w'))
r = json.load(open(data + '/RuntimeInitializeOnLoads.json'))
r['root'] = [x for x in r['root'] if not drop.match(x['assemblyName'] + '.dll')] + [
    {'assemblyName': 'PeakProbe', 'nameSpace': '', 'className': 'Probe', 'methodName': 'Boot', 'loadTypes': 0, 'isUnityClass': False}]
json.dump(r, open(out + '/RuntimeInitializeOnLoads.json', 'w'))
P
M=$T/PEAK_Data/Managed; refs=(); for f in "$M"/{mscorlib,netstandard,System,System.Core}.dll "$M"/UnityEngine*.dll; do refs+=("-r:$f"); done
dotnet "$E/DotNetSdkRoslyn/csc.dll" -nologo -nostdlib -noconfig -target:library -optimize+ -langversion:latest \
  -out:"$M/PeakProbe.dll" "${refs[@]}" "$ROOT/tools/recomp/RenderProbe.cs"
cd "$T"; export PROBE_OUT=$T HOME=$T/home XDG_CONFIG_HOME=$T/home/.config XDG_DATA_HOME=$T/home/.local/share XDG_CACHE_HOME=$T/home/.cache
unset DBUS_SESSION_BUS_ADDRESS DISPLAY WAYLAND_DISPLAY
# Unity's player can segfault while quitting; success is judged by the probe's own DONE line.
timeout -k 5 300 bwrap --dev-bind / / --unshare-net --perms 1777 --tmpfs /tmp/.X11-unix \
  gamescope --backend headless -W 1280 -H 720 -w 1280 -h 720 -- ./PEAK.x86_64 -force-vulkan -job-worker-count 2 \
  -logFile "$T/player.log" > gamescope.log 2>&1 || true
grep '\[PROBE\]' player.log | grep -vE '  (spawn|cam) '; grep -q '\[PROBE\] DONE' player.log
