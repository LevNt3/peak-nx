#!/usr/bin/env python3
"""Experiment: Unity's own mobile version of the upscaler (STP) for the console.

PEAK is a PC build, so its upscaler is compiled at desktop quality. Unity uses a simpler version on phones and on the Switch
(STP_TAA_Q 0 in StpCommon.hlsl): 6 instead of 18 texture gathers a pixel. This compiles that version from the shader source in
the downloaded editor (build_il2cpp.sh fetches it) and stores it under the hash of PEAK's shader; the loader swaps it in when
config.txt says "shader_swap = 1". Nothing generated here belongs into the repository.

usage: stp_mobile.py <PEAK_Data> <output folder, becomes /switch/peak-nx/shaders>        needs UnityPy, glslangValidator, spirv-val
"""
import re, struct, subprocess, sys, tempfile
from pathlib import Path
import UnityPy

ROOT = Path(__file__).resolve().parents[2]
CORE = "Packages/com.unity.render-pipelines.core"
SRC = ROOT / "scratch/recomp/editor/Editor/Data/Resources/PackageManager/BuiltInPackages/com.unity.render-pipelines.core"
VARIANT = "DISABLE_TEXTURE2D_X_ARRAY"                        # the one the port uses: no 16-bit arithmetic, no VR


def words(b): return list(struct.unpack(f"<{len(b) // 4}I", b))


def bindings(w):
    """name -> (set, binding) ids and values of the resources"""
    names, dec, i = {}, {}, 5
    while i < len(w):
        n, op = w[i] >> 16, w[i] & 0xffff
        if op == 5: names[w[i + 1]] = struct.pack(f"<{n - 2}I", *w[i + 2:i + n]).split(b"\0")[0].decode()
        if op == 71 and w[i + 2] in (33, 34): dec.setdefault(w[i + 1], {})[w[i + 2]] = i + 3
        i += n
    clean = lambda s: re.sub(r"_origX\dX$", "", s).replace("samplers_", "s_") or "constants"
    return {clean(names.get(k, "")): v for k, v in dec.items()}


def original(data: Path) -> bytes:
    for o in UnityPy.load(str(data / "globalgamemanagers.assets")).objects:
        if o.type.name == "ComputeShader" and (t := o.read_typetree())["m_Name"] == "StpTaa":
            kernel = next(v for v in t["variants"] if v["targetRenderer"] == 21)["kernels"][0]      # 21: Vulkan
            return bytes(kernel["uniqueVariants"][dict(kernel["variantIndices"])[VARIANT]]["code"])
    sys.exit("StpTaa not found")


def compile_mobile(quality: int) -> bytes:
    with tempfile.TemporaryDirectory() as tmp:
        inc = Path(tmp) / CORE
        for sub in ("ShaderLibrary", "Runtime/STP"):
            for f in (SRC / sub).rglob("*.hlsl"):
                s = f.read_text("utf-8-sig")
                if f.name == "Macros.hlsl":                  # glslang has no separate half type: drop those overloads
                    s = "".join(l for l in s.splitlines(True) if "min16float" not in l or l.startswith("#"))
                if f.name == "Common.hlsl":
                    s = s.replace("half3 SafeNormalize(half3", "half3 SafeNormalizeH(half3").replace("IsNormalized(half3", "IsNormalizedH(half3")
                out = inc / sub / f.relative_to(SRC / sub)
                out.parent.mkdir(parents=True, exist_ok=True)
                out.write_text(s)
        s = (SRC / "Runtime/STP/StpTaa.compute").read_text("utf-8-sig")
        s = "".join(l for l in s.splitlines(True) if not l.startswith("#pragma") and "Threading.hlsl" not in l)
        s = s.replace("Threading::Group group", "uint3 gid : SV_GroupID, uint gix : SV_GroupIndex").replace("group.groupID", "gid").replace("group.groupIndex", "gix")
        src, spv = Path(tmp) / "taa.hlsl", Path(tmp) / "taa.spv"
        src.write_text(s)
        d = ["SHADER_API_VULKAN=1", "SHADER_STAGE_COMPUTE=1", "SHADER_TARGET=45", VARIANT + "=1", "INTRINSIC_WAVEREADFIRSTLANE=1", f"STP_TAA_Q={quality}"]
        r = subprocess.run(["glslangValidator", "-D", "-V100", "-S", "comp", "-e", "main", "--sep", "StpTaa", f"-I{tmp}", *("-D" + x for x in d),
                            "--auto-map-bindings", "--auto-map-locations", "-o", spv, src], capture_output=True, text=True)
        if r.returncode: sys.exit(r.stdout[-3000:])
        return spv.read_bytes()


def main():
    data, out = Path(sys.argv[1]), Path(sys.argv[2])
    quality = int(sys.argv[3]) if len(sys.argv) > 3 else 0   # 1: desktop, to check this script against PEAK's shader
    was = original(data)
    old, w = bindings(words(was)), words(compile_mobile(quality))
    new = bindings(w)
    if set(old) != set(new): sys.exit(f"different resources: {sorted(old)} / {sorted(new)}")
    ow = words(was)
    for name, at in new.items():
        for k in (33, 34): w[at[k]] = ow[old[name][k]]
    h = 0xcbf29ce484222325
    for x in ow: h = ((h ^ x) * 0x100000001b3) & (1 << 64) - 1          # the same sum as in vk_tweaks.c
    out.mkdir(parents=True, exist_ok=True)
    f = out / f"{h:016x}.spv"
    f.write_bytes(struct.pack(f"<{len(w)}I", *w))
    subprocess.run(["spirv-val", f], check=True)
    print(f, len(was), "->", f.stat().st_size, "bytes;", ", ".join(f"{n} {ow[old[n][34]]}/{ow[old[n][33]]}" for n in sorted(old)))


main()
