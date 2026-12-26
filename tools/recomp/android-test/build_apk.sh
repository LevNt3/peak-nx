#!/usr/bin/env bash
# Pack the recompiled game + data into a test APK for the Android emulator. usage: build_apk.sh <packaged data dir> <abi>
# This only checks the recompiled game on a real Android system before it goes to the Switch loader.
set -euo pipefail
D=$(realpath "$1"); ABI=$2; HERE=$(cd "$(dirname "$0")" && pwd); W=$(cd "$HERE/../../.." && pwd)/scratch/recomp
BT=$(ls -d "$W"/asdk/build-tools/* | tail -1); JAR=$(ls "$W"/asdk/platforms/*/android.jar | tail -1)
B=$W/apk; rm -rf "$B/tmp"; mkdir -p "$B/tmp/classes" "$B/tmp/dex"; cd "$B"
CJ=$W/android/Variations/il2cpp/Release/Classes/classes.jar
javac -nowarn --release 11 -cp "$JAR:$CJ" -d tmp/classes "$W/android/Source/com/unity3d/player/UnityPlayerActivity.java" 2>&1 | grep -v -i 'warning\|^Note' || true
"$BT/d8" --release --min-api 26 --lib "$JAR" --output tmp/dex "$CJ" $(find tmp/classes -name '*.class') 2>&1 | tail -3
V=$W/android/Apk/res/values; mkdir -p tmp/res/values; cp "$V/ids.xml" tmp/res/values/; cp "$V/unityLibrary/strings.xml" tmp/res/values/
mkdir -p tmp/libs; cp "$W/out/$ABI"/lib{main,il2cpp}.so tmp/libs/
if [ "$ABI" = x86_64 ]; then python3 "$HERE/patch_unity.py" "$W/out/$ABI/libunity.so" tmp/libs/libunity.so; else cp "$W/out/$ABI/libunity.so" tmp/libs/; fi
"$BT/aapt2" compile --dir tmp/res -o tmp/res.zip
"$BT/aapt2" link -o tmp/base.apk -I "$JAR" --manifest "$HERE/AndroidManifest.xml" --auto-add-overlay tmp/res.zip
python3 - "$D" tmp/libs "$ABI" tmp/base.apk tmp/dex/classes.dex <<'P'
import sys, zipfile, pathlib
data, libs, abi, apk, dex = sys.argv[1:]
with zipfile.ZipFile(apk, "a", zipfile.ZIP_STORED) as z:
    z.write(dex, "classes.dex")
    for l in ("libmain.so", "libunity.so", "libil2cpp.so"):
        z.write(f"{libs}/{l}", f"lib/{abi}/{l}")
    burst = pathlib.Path(libs, "lib_burst_generated.so")
    if burst.exists(): z.write(burst, f"lib/{abi}/{burst.name}")
    root = pathlib.Path(data)
    for f in sorted((root / "assets").rglob("*")):
        if f.is_file(): z.write(f, f.relative_to(root).as_posix())
P
"$BT/zipalign" -f 4 tmp/base.apk tmp/aligned.apk
[ -f debug.keystore ] || keytool -genkeypair -keystore debug.keystore -storepass android -keypass android -alias a -keyalg RSA -validity 9999 -dname CN=test >/dev/null 2>&1
"$BT/apksigner" sign --ks debug.keystore --ks-pass pass:android --out "peak-$ABI.apk" tmp/aligned.apk
rm -rf tmp; ls -la "$B/peak-$ABI.apk"
