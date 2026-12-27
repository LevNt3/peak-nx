#!/usr/bin/env python3
"""Is it still right that objects standing still skip the motion vector pass (RenderTuning.StaticMotion)? Run after a PEAK update.

usage: scratch/.venv/bin/python tools/recomp/check_motion.py <PEAK_Data>

Moving and skinned objects are drawn in that pass either way: the engine and the GPU Resident Drawer look at each object,
not at its material. A still object gets the camera's motion instead, which is wrong only if
  1. its shader adds motion of its own, which needs last frame's time (_LastTimeParameters), or
  2. it is opaque and its renderer asks for no motion at all (Force No Motion).
Looks at the shaders and prefabs in the loose data files, not inside the level bundles.
"""
import struct, sys
from pathlib import Path
import lz4.block, UnityPy

data = Path(sys.argv[1])
files = [str(f) for f in sorted(data.iterdir()) if f.name.startswith(("level", "sharedassets", "resources.assets", "globalgamemanagers.assets"))
         and f.suffix not in (".resS", ".resource")]
flat = lambda x: x if isinstance(x, list) else [x]


def motion_passes(form):
    return [p for s in form["m_SubShaders"] for p in s["m_Passes"] if dict(p["m_State"]["m_Tags"]["tags"]).get("LIGHTMODE") == "MOTIONVECTORS"]


bad, shaders, renderers = [], 0, 0
for o in UnityPy.load(*files).objects:
    if o.type.name == "Shader":
        t = o.read_typetree()
        if not motion_passes(t["m_ParsedForm"]):
            continue
        shaders += 1
        blob = bytes(t["compressedBlob"])
        for off, clen, dlen in zip(t["offsets"], t["compressedLengths"], t["decompressedLengths"]):
            for a, c, d in zip(flat(off), flat(clen), flat(dlen)):
                if b"_LastTimeParameters" in lz4.block.decompress(blob[a:a + c], uncompressed_size=d):
                    bad.append(f"shader {t['m_ParsedForm']['m_Name']} moves by itself")
                    break
    elif o.type.name.endswith("Renderer") and o.type.name != "CanvasRenderer":
        t = o.read_typetree()
        renderers += 1
        if t.get("m_MotionVectors") != 2:
            continue
        r = o.read()
        for m in r.m_Materials:
            m = m.read()
            s = m.m_Shader.read().object_reader.read_typetree()["m_ParsedForm"]
            tags = [dict(x["m_Tags"]["tags"]).get("QUEUE") for x in s["m_SubShaders"]]
            q = m.m_CustomRenderQueue if m.m_CustomRenderQueue >= 0 else 3000 if "Transparent" in tags else 2000
            if q <= 2500 and motion_passes(s):
                bad.append(f"{r.m_GameObject.read().m_Name} ({m.m_Name}, queue {q}) wants no motion and is opaque")

print(f"{shaders} shaders with a motion vector pass, {renderers} renderers")
print("\n".join(sorted(set(bad))) or "ok: nothing standing still has motion of its own")
sys.exit(bool(bad))
