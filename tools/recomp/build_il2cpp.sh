#!/usr/bin/env bash
# Recompile PEAK's own managed assemblies (IL) to a native ARM64 libil2cpp.so with Unity's IL2CPP.
# Output stays in gitignored scratch/recomp/. The PEAK install is only read.
# ABIS="arm64-v8a x86_64" also builds for the Android emulator; PLAYTEST=1 adds the test driver.
# Needs ~25 GB free, curl, bsdtar, cpio, unzip, xz, python3.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd); W=$ROOT/scratch/recomp; T=$ROOT/tools/recomp; mkdir -p "$W/dl"; cd "$W"
DATA=$(cd "$ROOT/tools" && python3 -c 'import peak_paths; print(peak_paths.find_peak_data())')
REV=c1aa84e375f6 VER=6000.3.15f1 U=https://download.unity3d.com/download_unity/$REV
get() { [ -f "dl/$1" ] || { curl -fL --retry 5 -C - -o "dl/$1.part" "$2" && mv "dl/$1.part" "dl/$1"; }; }

if [ ! -d editor/Editor ]; then
  get editor.tar.xz "$U/LinuxEditorInstaller/Unity-$VER.tar.xz"
  mkdir -p editor; tar -C editor --use-compress-program='xz -T0' -xf dl/editor.tar.xz
fi
if [ ! -d android/Variations ]; then
  get android.pkg "$U/MacEditorTargetInstaller/UnitySetup-Android-Support-for-Editor-$VER.pkg"
  mkdir -p android; (cd android; bsdtar -xOf ../dl/android.pkg TargetSupport.pkg.tmp/Payload | gzip -dc | cpio -idm --quiet --no-absolute-filenames)
fi
if [ ! -d ndk/android-ndk-r27c ]; then
  get ndk.zip https://dl.google.com/android/repository/android-ndk-r27c-linux.zip
  mkdir -p ndk; unzip -q dl/ndk.zip -d ndk
fi

IL=$W/editor/Editor/Data/il2cpp; D=$IL/build/deploy
python3 "$T/patch_gc.py" "$IL"
B=$W/editor/Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux
A=$W/android/Variations/il2cpp

# PEAK's own DLLs + the matching Android engine DLLs; the class library comes from Unity's AOT profile.
rm -rf stage linked cpp data; mkdir -p stage/user stage/engine
cp "$A"/Managed/*.dll stage/engine/
for f in "$DATA"/Managed/*.dll; do b=$(basename "$f")
  [ -f "stage/engine/$b" ] || [ -f "$B/$b" ] || [ -f "$B/Facades/$b" ] || cp "$f" stage/user/
done

# Swap Steam/Epic for the offline platform layer (see platform/Patcher.cs).
R=(); for f in stage/engine/UnityEngine*.dll stage/user/Platforms.dll "$B"/{mscorlib,System,System.Core}.dll "$B"/Facades/netstandard.dll; do R+=("-r:$f"); done
csc() { dotnet editor/Editor/Data/DotNetSdkRoslyn/csc.dll -nologo -nostdlib -noconfig -target:library -optimize+ -langversion:latest -nowarn:0618,0649,8632 "$@"; }
csc -unsafe+ -out:stage/user/PeakNx.Platform.dll "${R[@]}" -r:stage/user/Unity.InputSystem.dll -r:stage/user/UnityEngine.UI.dll \
  -r:stage/user/Unity.RenderPipelines.Universal.Runtime.dll -r:stage/user/Unity.RenderPipelines.Core.Runtime.dll -r:stage/user/Unity.RenderPipelines.GPUDriven.Runtime.dll \
  "$T"/platform/{OfflinePlatform,ConsolePad,LevelSwitch,LightMap,RenderTuning,FarMesh,EarlyPrepass,AbTest,IslandRoute,ScanIndex,Textures}.cs
dotnet build -v q --nologo "$T/platform/Patcher.csproj"
dotnet patcher/bin/Patcher.dll stage/user stage/engine "$B" "$B/Facades"
if [ "${PLAYTEST:-0}" = 1 ]; then
  for f in Assembly-CSharp UnityEngine.UI Unity.InputSystem Unity.TextMeshPro PhotonUnityNetworking PhotonRealtime Zorro.Core.Runtime Unity.RenderPipelines.Universal.Runtime Unity.RenderPipelines.Core.Runtime Unity.RenderPipelines.GPUDriven.Runtime; do R+=("-r:stage/user/$f.dll"); done
  csc -out:stage/user/PlayTest.dll "${R[@]}" -r:stage/user/PeakNx.Platform.dll "$T/PlayTest.cs"
fi

args=(); for f in "$W"/stage/*/*.dll; do args+=("--include-assembly=$f" "--allowed-assembly=$f"); done
for f in "$B"/*.dll "$B"/Facades/*.dll; do args+=("--allowed-assembly=$f"); done
"$D/UnityLinker" --out="$W/linked" --core-action=link --user-action=copy "${args[@]}" \
  --include-link-xml="$W/android/Tools/AndroidNativeLink.xml" --rule-set=conservative \
  --dotnetruntime=il2cpp --dotnetprofile=unityaot-linux --platform=Android --use-editor-options

# Sorted: il2cpp keeps the given order of DLLs that rank the same, and a folder's order depends on the disk.
"$D/il2cpp" --convert-to-cpp --assembly="$(printf '%s\n' "$W"/linked/*.dll | LC_ALL=C sort | paste -sd,)" --generatedcppdir="$W/cpp" --data-folder="$W/data" \
  --symbols-folder="$W/sym" --emit-null-checks --enable-array-bounds-check --dotnetprofile=unityaot-linux \
  --platform=Android --architecture=ARM64 --extra-types-file="$IL/il2cpp_default_extra_types.txt"

for ABI in ${ABIS:-arm64-v8a}; do
  # Unity compiles for size (-Os) and any ARMv8; the Switch has Cortex-A57 cores and room for the code.
  # Packed relocations: 24 MB of records become less than 1 MB (the loader reads them).
  case $ABI in arm64-v8a) CPU=ARM64; OPT=("--compiler-flags=-O2 -mcpu=cortex-a57 -mno-outline-atomics -fno-stack-protector" "--linker-flags=-Wl,--pack-dyn-relocs=relr");; x86_64) CPU=x64; OPT=();; *) echo "unknown ABI $ABI"; exit 1;; esac
  mkdir -p "out/$ABI" "cache/$ABI"
  "$D/il2cpp" --compile-cpp --generatedcppdir="$W/cpp" --data-folder="$W/data" --platform=Android \
    --architecture=$CPU --configuration="${CONFIG:-Release}" --dotnetprofile=unityaot-linux \
    --plugin="$W/android/Bee/Unity.IL2CPP.Bee.BuildLogic.Android.dll" --plugin="$W/android/Bee/Bee.Toolchain.Android.dll" \
    --tool-chain-path="$W/ndk/android-ndk-r27c" --baselib-directory="$A/Release/StaticLibs/$ABI" \
    --outputpath="$W/out/$ABI/libil2cpp.so" --cachedirectory="$W/cache/$ABI" --incremental-g-c-time-slice=3 "${OPT[@]}" > "compile-$ABI.log" 2>&1 \
    || { tail -40 "compile-$ABI.log"; exit 1; }
  cp "$A/Release/Libs/$ABI"/lib{unity,main}.so "out/$ABI/"
  file "out/$ABI"/*.so
done
ls -la "$W/data/Metadata/global-metadata.dat"
