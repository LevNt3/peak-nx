#!/usr/bin/env bash
# Compile PEAK's managed assemblies into an ARM64 (ARMv8.0-A) lib_burst_generated.so
# using Unity's own com.unity.burst 1.8.29 AOT compiler (bcl.exe).
# Requires scratch/recomp/{editor,android,ndk,linked} from tools/recomp/build_il2cpp.sh.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../../.." && pwd)
R=$ROOT/scratch/recomp
W=$R/burst
BURST_VER=1.8.29
BURST_SHA1=6bb9aca3ef382e98bd0c1e4ab5fc74380c16095f
BURST_URL="https://download.packages.unity.com/com.unity.burst/-/com.unity.burst-$BURST_VER.tgz"
BUNDLED_TGZ="$R/editor/Editor/Data/Resources/PackageManager/Editor/com.unity.burst-$BURST_VER.tgz"
MONO="$R/editor/Editor/Data/MonoBleedingEdge/bin/mono"
BCL_PROFILE="$R/editor/Editor/Data/MonoBleedingEdge/lib/mono/unityaot-linux"
NDK="$R/ndk/android-ndk-r27c"
SRC_LINKED="${1:-$R/linked}"

mkdir -p "$W"

# 1. Obtain & extract exact com.unity.burst 1.8.29 package (bundled in Editor 6000.3.15f1 or from registry).
if [ ! -f "$W/pkg/package/.Runtime/bcl.exe" ]; then
  if [ -f "$BUNDLED_TGZ" ]; then
    TGZ="$BUNDLED_TGZ"
  else
    TGZ="$W/com.unity.burst-$BURST_VER.tgz"
    [ -f "$TGZ" ] || { curl -fL --retry 5 -C - -o "$TGZ.part" "$BURST_URL" && mv "$TGZ.part" "$TGZ"; }
  fi
  echo "$BURST_SHA1  $TGZ" | sha1sum -c -
  rm -rf "$W/pkg" && mkdir -p "$W/pkg"
  tar -xzf "$TGZ" -C "$W/pkg"
fi

# 2. Snapshot linked assemblies so we never race with build_il2cpp.sh.
[ -d "$SRC_LINKED" ] || { echo "Missing linked assemblies at $SRC_LINKED" >&2; exit 1; }
rm -rf "$W/in" "$W/out/arm64-v8a" "$W/tmp" "$W/decode"
mkdir -p "$W/in" "$W/out/arm64-v8a" "$W/tmp" "$W/decode"
cp -a "$SRC_LINKED/." "$W/in/"

# 3. Build bcl.exe response file matching BurstAotCompiler.cs for Android arm64 (ARMv8.0-A baseline).
RSP="$W/bcl.rsp"
{
  echo "--key-folder=$R/android"
  echo "--decode-folder=$W/decode"
  echo "--platform=Android"
  echo "--target=ARMV8A_AARCH64"
  echo "--output=$W/out/arm64-v8a/lib_burst_generated"
  echo "--temp-folder=$W/tmp"
  echo "--assembly-folder=$W/in"
  echo "--assembly-folder=$BCL_PROFILE"
  echo "--assembly-folder=$BCL_PROFILE/Facades"
  echo "--opt-level=2"
  echo "--print-monopinvokecallbackmissing-message"
  echo "--generate-link-xml=$W/burst.link.xml"
  for f in "$W"/in/*.dll; do
    b=$(basename "$f")
    case "$b" in
      UnityEngine.dll|UnityEngine.*.dll|mscorlib.dll|netstandard.dll|System.dll|System.*.dll|Mono.*.dll|Microsoft.*.dll) continue ;;
    esac
    echo "--root-assembly=$f"
  done
} > "$RSP"

# 4. Run Burst AOT compiler.
ANDROID_NDK_ROOT="$NDK" \
BURST_ANDROID_MIN_API_LEVEL=25 \
"$MONO" "$W/pkg/package/.Runtime/bcl.exe" +burstc "@$RSP" > "$W/bcl.log" 2>&1 \
  || { tail -40 "$W/bcl.log"; exit 1; }

SO="$W/out/arm64-v8a/lib_burst_generated.so"
file "$SO"

# 5. Self-check: verify burst.initialize + method hashes against PEAK's Windows lib_burst_generated.dll.
WIN_DLL=$(cd "$ROOT/tools" && python3 -c 'import os, peak_paths; p = os.path.join(peak_paths.find_peak_data(), "Plugins/x86_64/lib_burst_generated.dll"); print(p if os.path.isfile(p) else "")' 2>/dev/null || true)
NDK_BIN="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin"
"$NDK_BIN/llvm-nm" -D --defined-only "$SO" | awk '{print $3}' | sort > "$W/arm64_exports.txt"

python3 - "$W/arm64_exports.txt" "$WIN_DLL" <<'EOF'
import struct, sys

is_hex32 = lambda s: len(s) == 32 and all(c in "0123456789abcdef" for c in s)
with open(sys.argv[1]) as f:
    arm_all = [l.strip() for l in f if l.strip()]
assert "burst.initialize" in arm_all, "missing burst.initialize export"
arm_hashes = {s for s in arm_all if is_hex32(s)}
print(f"ARM64 exports: {len(arm_all)} total, {len(arm_hashes)} method hashes")

win_dll = sys.argv[2]
if win_dll:
    with open(win_dll, "rb") as f:
        b = f.read()
    pe = struct.unpack_from("<I", b, 0x3C)[0]
    nsec = struct.unpack_from("<H", b, pe + 6)[0]
    opt_sz = struct.unpack_from("<H", b, pe + 20)[0]
    opt = pe + 24
    exp_rva = struct.unpack_from("<I", b, opt + 112)[0]
    secs = [struct.unpack_from("<IIII", b, opt + opt_sz + i * 40 + 8) for i in range(nsec)]
    rva2off = lambda r: next(ro + (r - va) for vs, va, rs, ro in secs if va <= r < va + max(vs, rs))
    eoff = rva2off(exp_rva)
    _, nnames, _, names_rva, _ = struct.unpack_from("<IIIII", b, eoff + 20)
    noff = rva2off(names_rva)
    win_hashes = set()
    for i in range(nnames):
        o = rva2off(struct.unpack_from("<I", b, noff + i * 4)[0])
        name = b[o:b.index(b"\0", o)].decode("ascii")
        if is_hex32(name):
            win_hashes.add(name)
    missing = sorted(win_hashes - arm_hashes)
    extra = sorted(arm_hashes - win_hashes)
    print(f"Hash match vs Windows DLL: {len(win_hashes & arm_hashes)}/{len(win_hashes)} (missing={len(missing)}, extra={len(extra)})")
    assert not missing, f"Missing {len(missing)} Windows Burst hashes: {missing[:5]}"
EOF
