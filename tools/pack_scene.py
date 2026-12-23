#!/usr/bin/env python3
"""Read-only PEAK scene packer -> compact PKSC v1 binary for Switch (deko3d).

Reads /mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data strictly read-only.
Outputs a 16-byte-aligned (512-byte-aligned textures) binary scene pack to
scratch/packed/<scene>.pkscn with optional verification pass (--verify).
"""

from __future__ import annotations

import argparse
import gc
import math
import re
import struct
import sys
from collections import Counter
from pathlib import Path
from typing import Any

from PIL import Image
import UnityPy
from UnityPy.enums import TextureFormat
from UnityPy.export.MeshExporter import MeshHandler
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()
BUNDLE_0_31 = PEAK_DATA / "StreamingAssets/maps/levels0-31.assetbundle"

HEADER_FMT = "<4s15I9f3I"  # 112 bytes
MESH_DESC_FMT = "<4I6f2I"  # 48 bytes
TEX_DESC_FMT = "<8I"       # 32 bytes
MAT_DESC_FMT = "<4f4fiI2f" # 48 bytes (base_rgba, top_rgba, tex_id, flags, uv_scale_xy)
INST_DESC_FMT = "<2I16f6f" # 96 bytes
VERTEX_FMT = "<3f3f2f"     # 32 bytes

assert struct.calcsize(HEADER_FMT) == 112
assert struct.calcsize(MESH_DESC_FMT) == 48
assert struct.calcsize(TEX_DESC_FMT) == 32
assert struct.calcsize(MAT_DESC_FMT) == 48
assert struct.calcsize(INST_DESC_FMT) == 96
assert struct.calcsize(VERTEX_FMT) == 32

TEX_FMT_RGBA8 = 1
TEX_FMT_BC1 = 2
TEX_FMT_BC3 = 3
TEX_FMT_BC7 = 4

MAT_FLAG_ALPHA_CLIP = 1
MAT_FLAG_TRANSPARENT = 2
MAT_FLAG_TRIPLANAR = 4
MAT_FLAG_DETAIL_BLEND = 8
MAT_FLAG_TOP_COLOR = 16
MAT_FLAG_WATER = 32

TEX_FMT_NAMES = {
    TEX_FMT_RGBA8: "RGBA8",
    TEX_FMT_BC1: "BC1",
    TEX_FMT_BC3: "BC3",
    TEX_FMT_BC7: "BC7",
}

LOD_SUFFIX_RE = re.compile(r"_LOD_(\d+)$", re.IGNORECASE)


def align_up(n: int, align: int) -> int:
    return (n + align - 1) & ~(align - 1)


def pad_bytes(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def quat_to_mat4(qx: float, qy: float, qz: float, qw: float,
                 px: float, py: float, pz: float,
                 sx: float, sy: float, sz: float) -> list[float]:
    """Column-major 4x4 TRS matrix matching GLSL mat4 layout."""
    xx, yy, zz = qx * qx, qy * qy, qz * qz
    xy, xz, yz = qx * qy, qx * qz, qy * qz
    wx, wy, wz = qw * qx, qw * qy, qw * qz
    return [
        (1.0 - 2.0 * (yy + zz)) * sx, (2.0 * (xy + wz)) * sx,       (2.0 * (xz - wy)) * sx,       0.0,
        (2.0 * (xy - wz)) * sy,       (1.0 - 2.0 * (xx + zz)) * sy, (2.0 * (yz + wx)) * sy,       0.0,
        (2.0 * (xz + wy)) * sz,       (2.0 * (yz - wx)) * sz,       (1.0 - 2.0 * (xx + yy)) * sz, 0.0,
        px,                           py,                           pz,                           1.0,
    ]


def mat4_mul(a: list[float], b: list[float]) -> list[float]:
    """Column-major 4x4 matrix multiply a * b."""
    out = [0.0] * 16
    for col in range(4):
        bc = col * 4
        b0, b1, b2, b3 = b[bc], b[bc + 1], b[bc + 2], b[bc + 3]
        out[bc + 0] = a[0] * b0 + a[4] * b1 + a[8] * b2 + a[12] * b3
        out[bc + 1] = a[1] * b0 + a[5] * b1 + a[9] * b2 + a[13] * b3
        out[bc + 2] = a[2] * b0 + a[6] * b1 + a[10] * b2 + a[14] * b3
        out[bc + 3] = a[3] * b0 + a[7] * b1 + a[11] * b2 + a[15] * b3
    return out


def transform_aabb(m: list[float], bmin: tuple[float, float, float],
                   bmax: tuple[float, float, float]) -> tuple[list[float], list[float]]:
    wmin = [m[12], m[13], m[14]]
    wmax = [m[12], m[13], m[14]]
    for i in range(3):
        for j in range(3):
            v = m[j * 4 + i]
            a = v * bmin[j]
            b = v * bmax[j]
            if a < b:
                wmin[i] += a
                wmax[i] += b
            else:
                wmin[i] += b
                wmax[i] += a
    return wmin, wmax


def mip0_size_bytes(w: int, h: int, fmt: int) -> int:
    if fmt == TEX_FMT_BC1:
        return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 8
    if fmt in (TEX_FMT_BC3, TEX_FMT_BC7):
        return max(1, (w + 3) // 4) * max(1, (h + 3) // 4) * 16
    return w * h * 4


def is_finite_list(vals: list[float] | tuple[float, ...]) -> bool:
    return all(math.isfinite(v) for v in vals)


def load_assets_env(paths: list[Path]) -> list[tuple[str, Any]]:
    """Load multiple serialized assets/bundles into separate UnityPy envs."""
    envs = []
    for p in paths:
        envs.append((p.name, UnityPy.load(str(p))))
    return envs


def resolve_pptr(ref: dict[str, Any] | None,
                 src_file: Any,
                 obj_by_file_pid: dict[tuple[str, int], Any],
                 external_maps: dict[str, str]) -> Any | None:
    if not isinstance(ref, dict):
        return None
    pid = int(ref.get("m_PathID", 0) or 0)
    if pid == 0:
        return None
    fid = int(ref.get("m_FileID", 0) or 0)
    if fid == 0:
        return obj_by_file_pid.get((src_file.name, pid))
    exts = getattr(src_file, "externals", None) or []
    idx = fid - 1
    if 0 <= idx < len(exts):
        ext_path = str(getattr(exts[idx], "path", "") or getattr(exts[idx], "name", ""))
        base = Path(ext_path).name.lower()
        target_name = external_maps.get(base, Path(ext_path).name)
        hit = obj_by_file_pid.get((target_name, pid))
        if hit is not None:
            return hit
        # Also try exact case-insensitive filename match across loaded files
        for fname in (target_name.lower(), ext_path.lower()):
            if fname in external_maps:
                hit = obj_by_file_pid.get((external_maps[fname], pid))
                if hit is not None:
                    return hit
    return None


def extract_mesh_submeshes(
    obj: Any,
) -> tuple[bytes, int, list[tuple[int, bytes, int, tuple[float, float, float], tuple[float, float, float]]]] | None:
    """Return (vtx_bytes, vtx_count, [(submesh_idx, idx_bytes, idx_count, bmin, bmax), ...])."""
    mesh = obj.read()
    mh = MeshHandler(mesh)
    mh.process()
    vc = int(mh.m_VertexCount or 0)
    verts = mh.m_Vertices
    if vc <= 0 or not verts:
        return None
    normals = mh.m_Normals
    uv0 = mh.m_UV0

    vbuf = bytearray(vc * 32)
    positions: list[tuple[float, float, float]] = [(0.0, 0.0, 0.0)] * vc
    has_norm = normals is not None and len(normals) >= vc
    has_uv = uv0 is not None and len(uv0) >= vc
    for i in range(vc):
        v = verts[i]
        px, py, pz = float(v[0]), float(v[1]), float(v[2])
        if not (math.isfinite(px) and math.isfinite(py) and math.isfinite(pz)):
            px = py = pz = 0.0
        positions[i] = (px, py, pz)
        if has_norm:
            n = normals[i]
            nx, ny, nz = float(n[0]), float(n[1]), float(n[2])
            if not (math.isfinite(nx) and math.isfinite(ny) and math.isfinite(nz)):
                nx, ny, nz = 0.0, 1.0, 0.0
        else:
            nx, ny, nz = 0.0, 1.0, 0.0
        if has_uv:
            uv = uv0[i]
            u, w = float(uv[0]), float(uv[1])
            if not (math.isfinite(u) and math.isfinite(w)):
                u = w = 0.0
        else:
            u = w = 0.0
        struct.pack_into(VERTEX_FMT, vbuf, i * 32, px, py, pz, nx, ny, nz, u, w)

    tris_by_sm = mh.get_triangles()
    submeshes: list[tuple[int, bytes, int, tuple[float, float, float], tuple[float, float, float]]] = []
    for sm_idx, sm_tris in enumerate(tris_by_sm):
        indices: list[int] = []
        bmin = [float("inf"), float("inf"), float("inf")]
        bmax = [float("-inf"), float("-inf"), float("-inf")]
        for tri in sm_tris:
            if len(tri) == 3:
                i0, i1, i2 = int(tri[0]), int(tri[1]), int(tri[2])
                if 0 <= i0 < vc and 0 <= i1 < vc and 0 <= i2 < vc:
                    indices.append(i0)
                    indices.append(i1)
                    indices.append(i2)
                    for vi in (i0, i1, i2):
                        px, py, pz = positions[vi]
                        if px < bmin[0]: bmin[0] = px
                        if py < bmin[1]: bmin[1] = py
                        if pz < bmin[2]: bmin[2] = pz
                        if px > bmax[0]: bmax[0] = px
                        if py > bmax[1]: bmax[1] = py
                        if pz > bmax[2]: bmax[2] = pz
        if indices:
            ibuf = struct.pack(f"<{len(indices)}I", *indices)
            submeshes.append((sm_idx, ibuf, len(indices), (bmin[0], bmin[1], bmin[2]), (bmax[0], bmax[1], bmax[2])))
    if not submeshes:
        return None
    return bytes(vbuf), vc, submeshes


def extract_tex_blob(obj: Any, max_uncompressed_dim: int) -> tuple[int, int, int, bytes] | None:
    """Return (width, height, pksc_format, mip0_bytes) in bottom-up Unity/deko3d row order."""
    tt = obj.read_typetree()
    name = str(tt.get("m_Name", ""))
    w = int(tt.get("m_Width", 0) or 0)
    h = int(tt.get("m_Height", 0) or 0)
    if w <= 0 or h <= 0 or w > 4096 or h > 4096:
        return None
    # Skip unnamed 192x276 LightVolume BC6H/BC4 slices
    if not name and w == 192 and h == 276:
        return None
    fmt_raw = int(tt.get("m_TextureFormat", -1))
    try:
        tfmt = TextureFormat(fmt_raw)
    except Exception:
        return None

    direct_map = {
        TextureFormat.DXT1: TEX_FMT_BC1,
        TextureFormat.DXT5: TEX_FMT_BC3,
        TextureFormat.BC7: TEX_FMT_BC7,
        TextureFormat.RGBA32: TEX_FMT_RGBA8,
    }
    if tfmt in direct_map:
        pkfmt = direct_map[tfmt]
        need = mip0_size_bytes(w, h, pkfmt)
        tex = obj.read()
        raw = tex.get_image_data()
        if raw and len(raw) >= need:
            # Downscale oversized uncompressed RGBA32 only (PIL image is top-down -> flip back to bottom-up)
            if pkfmt == TEX_FMT_RGBA8 and max(w, h) > max_uncompressed_dim:
                img = tex.image.convert("RGBA")
                img.thumbnail((max_uncompressed_dim, max_uncompressed_dim))
                img = img.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
                w, h = img.size
                raw = img.tobytes()
                need = w * h * 4
            return w, h, pkfmt, bytes(raw[:need])

    # Decode non-BCn/non-RGBA32 (e.g. RGB24, crunched) to RGBA8 capped at max_uncompressed_dim; flip to bottom-up
    fallback_fmts = {
        TextureFormat.RGB24, TextureFormat.ARGB32, TextureFormat.BGRA32,
        TextureFormat.Alpha8, TextureFormat.R8, TextureFormat.RGB565, TextureFormat.RGBA4444,
        TextureFormat.DXT1Crunched, TextureFormat.DXT5Crunched,
    }
    if tfmt in fallback_fmts:
        tex = obj.read()
        img = tex.image.convert("RGBA")
        if max(img.size) > max_uncompressed_dim:
            img.thumbnail((max_uncompressed_dim, max_uncompressed_dim))
        img = img.transpose(Image.Transpose.FLIP_TOP_BOTTOM)
        w, h = img.size
        return w, h, TEX_FMT_RGBA8, img.tobytes()

    return None


def _get_uv_scale(te: dict[str, Any] | None) -> tuple[float, float]:
    if not isinstance(te, dict):
        return 1.0, 1.0
    sc = te.get("m_Scale") or {}
    sx = float(sc.get("x", 1.0) or 1.0)
    sy = float(sc.get("y", 1.0) or 1.0)
    if not math.isfinite(sx) or sx == 0.0:
        sx = 1.0
    if not math.isfinite(sy) or sy == 0.0:
        sy = 1.0
    return sx, sy


def parse_material(obj: Any,
                   obj_by_file_pid: dict[tuple[str, int], Any],
                   external_maps: dict[str, str]) -> tuple[list[float], list[float], Any | None, int, tuple[float, float]]:
    tt = obj.read_typetree()
    mname = str(tt.get("m_Name", ""))
    sh_obj = resolve_pptr(tt.get("m_Shader"), obj.assets_file, obj_by_file_pid, external_maps)
    sh_name = ""
    if sh_obj is not None:
        try:
            stt = sh_obj.read_typetree()
            sh_name = str((stt.get("m_ParsedForm") or {}).get("m_Name") or stt.get("m_Name") or "")
        except Exception:
            sh_name = ""

    props = tt.get("m_SavedProperties") or {}
    colors = {k: v for k, v in (props.get("m_Colors") or [])}
    tex_envs = {k: v for k, v in (props.get("m_TexEnvs") or [])}
    floats = {k: v for k, v in (props.get("m_Floats") or [])}

    def pick_tex(keys: tuple[str, ...]) -> tuple[Any | None, tuple[float, float]]:
        for tkey in keys:
            te = tex_envs.get(tkey)
            if isinstance(te, dict):
                cand = resolve_pptr(te.get("m_Texture"), obj.assets_file, obj_by_file_pid, external_maps)
                if cand is not None and cand.type.name == "Texture2D":
                    return cand, _get_uv_scale(te)
        return None, (1.0, 1.0)

    def get_col(key: str, default: list[float]) -> list[float]:
        c = colors.get(key)
        if isinstance(c, dict):
            return [float(c.get("r", default[0])), float(c.get("g", default[1])),
                    float(c.get("b", default[2])), float(c.get("a", default[3]))]
        return list(default)

    # Special case: GD/Water-GD ocean & water surfaces
    if "Water" in sh_name or "_WaterColor" in colors:
        wcol = get_col("_WaterColor", [0.15, 0.48, 0.52, 0.92])
        wcol[3] = 0.92
        foam_tex, _ = pick_tex(("_SeaFoam", "_Foam", "_Cloudtex"))
        return wcol, [1.0, 1.0, 1.0, 1.0], foam_tex, (MAT_FLAG_WATER | MAT_FLAG_TRIPLANAR), (0.04, 0.04)

    col_raw = colors.get("_BaseColor") or colors.get("_Color") or colors.get("_TintColor")
    if isinstance(col_raw, dict):
        base_color = [float(col_raw.get("r", 1.0)), float(col_raw.get("g", 1.0)),
                      float(col_raw.get("b", 1.0)), float(col_raw.get("a", 1.0))]
    else:
        base_color = [1.0, 1.0, 1.0, 1.0]

    top_color = get_col("_TopColor", [1.0, 1.0, 1.0, 1.0])
    tint_raw = colors.get("_Tint")

    flags = 0
    if float(floats.get("_AlphaClip", 0.0) or 0.0) >= 0.2:
        flags |= MAT_FLAG_ALPHA_CLIP

    surface = float(floats.get("_Surface", 0.0) or 0.0)
    dst_blend = float(floats.get("_DstBlend", 0.0) or 0.0)
    rq = int(tt.get("m_CustomRenderQueue", -1) or -1)
    if surface >= 0.5 or rq >= 3000 or dst_blend >= 0.5:
        flags |= MAT_FLAG_TRANSPARENT
    else:
        base_color[3] = 1.0

    tex_obj = None
    uv_scale = (1.0, 1.0)
    is_foliage = ("Foliage" in sh_name or "Foliage" in mname)

    # 1. Foliage cutout mask (_Shape on GD/FoliageGD; ShaderGraph ignores _Shape_ST 12x12 tiling)
    shape_tex, _ = pick_tex(("_Shape",))
    if shape_tex is not None:
        tex_obj = shape_tex
        uv_scale = (1.0, 1.0)
        if "Opaque" not in sh_name:
            flags |= MAT_FLAG_ALPHA_CLIP
        # GD/FoliageGD: palm fronds use linear _Tint; shore beach grass uses linear _Color1
        if is_foliage:
            c1 = colors.get("_Color1")
            if isinstance(tint_raw, dict) and base_color[0] > base_color[1] * 1.5 and float(tint_raw.get("g", 0)) > float(tint_raw.get("r", 0)):
                base_color[0] = float(tint_raw.get("r", 0.11))
                base_color[1] = float(tint_raw.get("g", 0.26))
                base_color[2] = float(tint_raw.get("b", 0.12))
            elif isinstance(c1, dict) and max(base_color[0], base_color[1], base_color[2]) < 0.22 and float(c1.get("r", 0)) > 0.45:
                base_color[0] = float(c1.get("r", 0.62))
                base_color[1] = float(c1.get("g", 0.42))
                base_color[2] = float(c1.get("b", 0.19))
    else:
        # 2. Explicit UV albedo (_BaseTexture on W/Peak_Standard, _BaseMap/_MainTex on URP/Character)
        albedo_tex, albedo_scale = pick_tex(("_BaseTexture", "_BaseMap", "_MainTex", "_AlbedoMap", "_Albedo", "_Diffuse"))
        if albedo_tex is not None:
            tex_obj = albedo_tex
            uv_scale = albedo_scale
            if isinstance(tint_raw, dict):
                tr, tg, tb = float(tint_raw.get("r", 1.0)), float(tint_raw.get("g", 1.0)), float(tint_raw.get("b", 1.0))
                if max(tr, tg, tb) > 0.05:
                    base_color[0] *= tr
                    base_color[1] *= tg
                    base_color[2] *= tb
        else:
            # 3. Peak_Standard / Peak_Rock triplanar detail mask (_Texture1 / _TopTex)
            det_tex, _ = pick_tex(("_Texture1", "_TopTex"))
            if det_tex is not None:
                tex_obj = det_tex
                uv1 = float(floats.get("_UV1", 4.0) or 4.0)
                tp_scale = 1.0 / max(abs(uv1), 0.5) if math.isfinite(uv1) else 0.25
                uv_scale = (tp_scale, tp_scale)
                flags |= MAT_FLAG_TRIPLANAR | MAT_FLAG_DETAIL_BLEND
            # GD/FoliageGD beach bark blends _Color1 + _Tint instead of raw salmon _BaseColor
            if is_foliage and isinstance(tint_raw, dict) and base_color[0] > 0.9 and base_color[1] < 0.65:
                c1 = colors.get("_Color1")
                if isinstance(c1, dict) and float(c1.get("r", 0)) > 0.6:
                    base_color[0] = float(c1.get("r", 0.84)) * 0.80
                    base_color[1] = float(c1.get("g", 0.75)) * 0.66
                    base_color[2] = float(c1.get("b", 0.67)) * 0.50
                    flags &= ~MAT_FLAG_ALPHA_CLIP
            # Only apply _Tint to white base colors (avoid double-darkening dark rock colors)
            elif isinstance(tint_raw, dict) and min(base_color[0], base_color[1], base_color[2]) > 0.8:
                tr, tg, tb = float(tint_raw.get("r", 1.0)), float(tint_raw.get("g", 1.0)), float(tint_raw.get("b", 1.0))
                if max(tr, tg, tb) > 0.05:
                    base_color[0] *= tr
                    base_color[1] *= tg
                    base_color[2] *= tb

    # W/Peak_Rock / terrain upward-facing _TopColor (golden beach sand, alpine snow, grass tops)
    use_top = float(floats.get("_UseTopColor", 0.0) or 0.0) >= 0.5
    if use_top and not is_foliage and ("Rock" in sh_name or "Terrain" in sh_name or "Sand" in mname or "Rock" in mname or "Grass" in mname or "Cliff" in mname or "Snow" in mname or "Beach" in mname):
        if max(top_color[0], top_color[1], top_color[2]) > 0.05 and top_color[3] > 0.05:
            flags |= MAT_FLAG_TOP_COLOR

    return base_color, top_color, tex_obj, flags, uv_scale


def pack_scene(scene: str, out_path: Path, target_lod: int, max_tex_dim: int, max_instances: int) -> None:
    print(f"Packing scene '{scene}' -> {out_path} (target_lod={target_lod}, max_tex_dim={max_tex_dim})")
    envs: list[tuple[str, Any]] = []
    if scene == "title":
        paths = [
            PEAK_DATA / "level1",
            PEAK_DATA / "sharedassets1.assets",
            PEAK_DATA / "sharedassets0.assets",
            PEAK_DATA / "resources.assets",
            PEAK_DATA / "globalgamemanagers.assets",
            PEAK_DATA / "Resources/unity default resources",
        ]
        envs = load_assets_env(paths)
        scene_file_name = "level1"
    elif scene == "airport":
        paths = [
            PEAK_DATA / "level3",
            PEAK_DATA / "sharedassets3.assets",
            PEAK_DATA / "sharedassets1.assets",
            PEAK_DATA / "sharedassets0.assets",
            PEAK_DATA / "resources.assets",
            PEAK_DATA / "globalgamemanagers.assets",
            PEAK_DATA / "Resources/unity default resources",
        ]
        envs = load_assets_env(paths)
        scene_file_name = "level3"
    elif scene.startswith("level") and scene[5:].isdigit():
        lvl_idx = int(scene[5:])
        if not (0 <= lvl_idx <= 31):
            raise ValueError(f"Unsupported level index: {lvl_idx} (expected 0..31)")
        paths = [
            BUNDLE_0_31,
            PEAK_DATA / "resources.assets",
            PEAK_DATA / "sharedassets1.assets",
            PEAK_DATA / "sharedassets0.assets",
            PEAK_DATA / "globalgamemanagers.assets",
            PEAK_DATA / "Resources/unity default resources",
        ]
        envs = load_assets_env(paths)
        scene_file_name = f"BuildPlayer-Level_{lvl_idx}"
    else:
        raise ValueError(f"Unsupported scene: {scene}")

    # Index objects across loaded serialized files
    obj_by_file_pid: dict[tuple[str, int], Any] = {}
    external_maps: dict[str, str] = {}
    allowed_bundle_cabs = {scene_file_name}
    if scene.startswith("level"):
        # Include every .sharedAssets referenced by the target BuildPlayer-Level_N
        for label, env in envs:
            if label != BUNDLE_0_31.name:
                continue
            for f in env.files.values():
                if hasattr(f, "files") and scene_file_name in f.files:
                    sf_target = f.files[scene_file_name]
                    for ext in getattr(sf_target, "externals", []):
                        ext_name = Path(getattr(ext, "path", "") or "").name
                        if ext_name:
                            allowed_bundle_cabs.add(ext_name)
    scene_objs: list[Any] = []

    for label, env in envs:
        for obj in env.objects:
            fname = obj.assets_file.name if obj.assets_file is not None else label
            if label == BUNDLE_0_31.name and fname not in allowed_bundle_cabs:
                continue
            obj_by_file_pid[(fname, obj.path_id)] = obj
            external_maps[fname.lower()] = fname
            external_maps[Path(fname).name.lower()] = fname
            if fname == scene_file_name:
                scene_objs.append(obj)

    print(f"Indexed {len(obj_by_file_pid):,} objects; scene '{scene_file_name}' has {len(scene_objs):,} objects")

    # Build Transform TRS + GameObject active/name maps for the target scene
    go_info: dict[int, tuple[str, bool]] = {}
    tr_local: dict[int, tuple[int, list[float], int]] = {}  # pid -> (go_pid, local_mat, father_pid)
    mesh_filters: list[tuple[int, dict[str, Any], Any]] = []  # (go_pid, mesh_pptr, assets_file)
    mesh_renderers: dict[int, list[dict[str, Any]]] = {}      # go_pid -> [mat_pptrs]
    renderer_files: dict[int, Any] = {}
    skipped_inactive = 0
    skipped_lod = 0

    for obj in scene_objs:
        t = obj.type.name
        if t == "GameObject":
            tt = obj.read_typetree()
            go_info[obj.path_id] = (str(tt.get("m_Name", "")), bool(tt.get("m_IsActive", True)))
        elif t in ("Transform", "RectTransform"):
            tt = obj.read_typetree()
            go_pid = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            father_pid = int((tt.get("m_Father") or {}).get("m_PathID", 0) or 0)
            lp = tt.get("m_LocalPosition") or {}
            lr = tt.get("m_LocalRotation") or {}
            ls = tt.get("m_LocalScale") or {}
            mat = quat_to_mat4(
                float(lr.get("x", 0.0)), float(lr.get("y", 0.0)), float(lr.get("z", 0.0)), float(lr.get("w", 1.0)),
                float(lp.get("x", 0.0)), float(lp.get("y", 0.0)), float(lp.get("z", 0.0)),
                float(ls.get("x", 1.0)), float(ls.get("y", 1.0)), float(ls.get("z", 1.0)),
            )
            tr_local[obj.path_id] = (go_pid, mat, father_pid)
        elif t == "MeshFilter":
            tt = obj.read_typetree()
            go_pid = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            mref = tt.get("m_Mesh")
            if isinstance(mref, dict) and int(mref.get("m_PathID", 0) or 0) != 0:
                mesh_filters.append((go_pid, mref, obj.assets_file))
        elif t == "MeshRenderer":
            tt = obj.read_typetree()
            if not bool(tt.get("m_Enabled", True)):
                continue
            # Skip ShadowCastingMode.ShadowsOnly (3) invisible blocker slabs
            if int(tt.get("m_CastShadows", 1) or 0) == 3:
                continue
            go_pid = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            mats = tt.get("m_Materials") or []
            mesh_renderers[go_pid] = mats
            renderer_files[go_pid] = obj.assets_file

    go_to_tr: dict[int, int] = {gp: tp for tp, (gp, _, _) in tr_local.items()}
    world_cache: dict[int, list[float]] = {}
    active_cache: dict[int, bool] = {}

    def get_world_and_active(tr_pid: int) -> tuple[list[float], bool]:
        if tr_pid in world_cache:
            return world_cache[tr_pid], active_cache[tr_pid]
        chain = []
        cur = tr_pid
        seen = set()
        while cur and cur in tr_local and cur not in world_cache and cur not in seen:
            seen.add(cur)
            chain.append(cur)
            cur = tr_local[cur][2]
        if cur and cur in world_cache:
            wmat = world_cache[cur]
            wact = active_cache[cur]
        else:
            wmat = [1.0, 0.0, 0.0, 0.0,
                    0.0, 1.0, 0.0, 0.0,
                    0.0, 0.0, 1.0, 0.0,
                    0.0, 0.0, 0.0, 1.0]
            wact = True
        for node in reversed(chain):
            go_pid, lmat, _ = tr_local[node]
            gnm, is_act = go_info.get(go_pid, ("", True))
            # Skip editor-only IK grip preview hands hidden at runtime by Item.Awake()
            if gnm in ("Hand_L", "Hand_R"):
                is_act = False
            wact = wact and is_act
            wmat = mat4_mul(wmat, lmat)
            world_cache[node] = wmat
            active_cache[node] = wact
        return wmat, wact

    # Pack unique meshes (per-submesh), textures, materials, and instances
    # mesh_submesh_map: (file, pid) -> list[(submesh_idx, mesh_desc_id)] or [] on failure
    mesh_submesh_map: dict[tuple[str, int], list[tuple[int, int]]] = {}
    tex_id_map: dict[tuple[str, int], int] = {}
    mat_id_map: dict[tuple[str, int], int] = {}

    mesh_descs: list[tuple[int, int, int, int, tuple[float, float, float], tuple[float, float, float]]] = []
    tex_descs: list[tuple[int, int, int, int, int, int]] = []
    mat_descs: list[tuple[list[float], list[float], int, int, tuple[float, float]]] = []
    inst_descs: list[tuple[int, int, list[float], list[float], list[float]]] = []

    vtx_blob = bytearray()
    idx_blob = bytearray()
    tex_blob = bytearray()

    default_mat_id = 0
    mat_descs.append(([0.75, 0.78, 0.82, 1.0], [1.0, 1.0, 1.0, 1.0], -1, 0, (1.0, 1.0)))

    scene_min = [float("inf"), float("inf"), float("inf")]
    scene_max = [float("-inf"), float("-inf"), float("-inf")]
    # Determine canonical spawn position from scene transforms before mesh filtering
    spawn_pos: list[float] | None = None
    if scene == "title":
        # Title MainCamera exact position
        for tp, (gp, _, fp) in tr_local.items():
            nm, act = go_info.get(gp, ("", True))
            if act and nm == "MainCamera" and fp == 0:
                wm, _ = get_world_and_active(tp)
                spawn_pos = [wm[12], wm[13], wm[14]]
                break
        if spawn_pos is None:
            spawn_pos = [31.70, 4.63, -405.84]
    elif scene == "airport":
        # Root SpawnPoint inside Airport terminal
        for tp, (gp, _, fp) in tr_local.items():
            nm, act = go_info.get(gp, ("", True))
            if act and nm == "SpawnPoint" and fp == 0:
                wm, _ = get_world_and_active(tp)
                spawn_pos = [wm[12], wm[13], wm[14]]
                break
    elif scene.startswith("level"):
        # Pick shore-level player SpawnPoint (avoid palm-tree/luggage sub-spawns and summit spawns)
        candidates: list[tuple[float, list[float]]] = []
        for tp, (gp, _, fp) in tr_local.items():
            nm, act = go_info.get(gp, ("", True))
            if not act:
                continue
            nl = nm.lower()
            if nl == "spawnpoint" or "playerspawn" in nl or "beachentry" in nl or "crashed" in nl or "plane" in nl:
                wm, wact = get_world_and_active(tp)
                if not wact or not is_finite_list(wm):
                    continue
                parent_nm = go_info.get(tr_local[fp][0], ("", True))[0].lower() if fp in tr_local else ""
                if any(bad in parent_nm for bad in ("palm", "tree", "planter", "luggage", "fruit", "berry")):
                    continue
                y = wm[13]
                if -5.0 <= y <= 80.0:
                    prio = 0.0 if nl == "spawnpoint" else 20.0
                    candidates.append((prio + abs(y - 5.0), [wm[12], y + 2.0, wm[14]]))
        if candidates:
            candidates.sort(key=lambda x: x[0])
            spawn_pos = candidates[0][1]

    mesh_fail = 0
    tex_fail = 0
    tex_fmt_counts: Counter[int] = Counter()

    def get_or_pack_material(mat_ref: dict[str, Any], src_file: Any) -> int:
        nonlocal tex_fail
        mat_obj = resolve_pptr(mat_ref, src_file, obj_by_file_pid, external_maps)
        if mat_obj is None or mat_obj.type.name != "Material":
            return default_mat_id
        mtkey = (mat_obj.assets_file.name, mat_obj.path_id)
        if mtkey in mat_id_map:
            return mat_id_map[mtkey]
        try:
            base_color, top_color, tex_obj, mflags, uv_scale = parse_material(mat_obj, obj_by_file_pid, external_maps)
        except Exception:
            base_color, top_color, tex_obj, mflags, uv_scale = ([1.0, 1.0, 1.0, 1.0], [1.0, 1.0, 1.0, 1.0], None, 0, (1.0, 1.0))
        tid = -1
        if tex_obj is not None:
            tkey = (tex_obj.assets_file.name, tex_obj.path_id)
            if tkey not in tex_id_map:
                tres = None
                try:
                    tres = extract_tex_blob(tex_obj, max_tex_dim)
                except Exception:
                    tres = None
                if tres is None:
                    tex_fail += 1
                    tex_id_map[tkey] = -1
                else:
                    tw, th, tf, tbytes = tres
                    pad_bytes(tex_blob, 512)
                    toff = len(tex_blob)
                    tex_blob.extend(tbytes)
                    tid = len(tex_descs)
                    tex_id_map[tkey] = tid
                    tex_descs.append((tw, th, 1, tf, toff, len(tbytes)))
                    tex_fmt_counts[tf] += 1
            tid = tex_id_map[tkey]
        new_mat_id = len(mat_descs)
        mat_id_map[mtkey] = new_mat_id
        mat_descs.append((base_color, top_color, tid, mflags, uv_scale))
        return new_mat_id

    for go_pid, mref, mf_file in mesh_filters:
        if max_instances > 0 and len(inst_descs) >= max_instances:
            break
        mats = mesh_renderers.get(go_pid)
        if not mats:
            continue
        tr_pid = go_to_tr.get(go_pid)
        if tr_pid is None:
            continue
        go_name, _ = go_info.get(go_pid, ("", True))
        if go_name.lower() in ("post fog", "fogvolume"):
            continue
        # Prune redundant LOD levels for massive scenes
        lod_m = LOD_SUFFIX_RE.search(go_name)
        if lod_m and int(lod_m.group(1)) != target_lod:
            skipped_lod += 1
            continue
        wmat, is_active = get_world_and_active(tr_pid)
        if not is_active:
            skipped_inactive += 1
            continue
        if not is_finite_list(wmat):
            continue

        mobj = resolve_pptr(mref, mf_file, obj_by_file_pid, external_maps)
        if mobj is None or mobj.type.name != "Mesh":
            continue
        mkey = (mobj.assets_file.name, mobj.path_id)
        if mkey not in mesh_submesh_map:
            res = None
            try:
                res = extract_mesh_submeshes(mobj)
            except Exception:
                res = None
            if res is None:
                mesh_fail += 1
                mesh_submesh_map[mkey] = []
                continue
            vb, vc, submeshes = res
            voff = len(vtx_blob) // 32
            vtx_blob.extend(vb)
            sm_ids: list[tuple[int, int]] = []
            for sm_idx, ib, ic, bmin, bmax in submeshes:
                ioff = len(idx_blob) // 4
                idx_blob.extend(ib)
                mid = len(mesh_descs)
                mesh_descs.append((voff, vc, ioff, ic, bmin, bmax))
                sm_ids.append((sm_idx, mid))
            mesh_submesh_map[mkey] = sm_ids

        sm_ids = mesh_submesh_map[mkey]
        if not sm_ids:
            continue

        rfile = renderer_files[go_pid]
        for sm_idx, mid in sm_ids:
            if max_instances > 0 and len(inst_descs) >= max_instances:
                break
            mat_ref = mats[sm_idx] if sm_idx < len(mats) else mats[-1]
            mat_id = get_or_pack_material(mat_ref, rfile)
            _, _, _, _, mbmin, mbmax = mesh_descs[mid]
            wmin, wmax = transform_aabb(wmat, mbmin, mbmax)
            for i in range(3):
                if wmin[i] < scene_min[i]: scene_min[i] = wmin[i]
                if wmax[i] > scene_max[i]: scene_max[i] = wmax[i]
            inst_descs.append((mid, mat_id, wmat, wmin, wmax))

    if not inst_descs:
        raise RuntimeError(f"Zero instances extracted for '{scene}'!")

    if spawn_pos is None:
        cx = 0.5 * (scene_min[0] + scene_max[0])
        cy = min(scene_max[1], scene_min[1] + 0.15 * (scene_max[1] - scene_min[1]) + 15.0)
        cz = 0.5 * (scene_min[2] + scene_max[2])
        spawn_pos = [cx, cy, cz]

    # Assemble 16-byte-aligned PKSC v1 binary
    out = bytearray(112)
    mesh_table_off = len(out)
    for voff, vc, ioff, ic, bmin, bmax in mesh_descs:
        out.extend(struct.pack(MESH_DESC_FMT, voff, vc, ioff, ic, *bmin, *bmax, 0, 0))
    pad_bytes(out, 16)

    mat_table_off = len(out)
    for col, top_col, tid, flags, uv_scale in mat_descs:
        out.extend(struct.pack(MAT_DESC_FMT, *col, *top_col, tid, flags, uv_scale[0], uv_scale[1]))
    pad_bytes(out, 16)

    tex_table_off = len(out)
    for tw, th, mips, tf, toff, tsz in tex_descs:
        out.extend(struct.pack(TEX_DESC_FMT, tw, th, mips, tf, toff, tsz, 0, 0))
    pad_bytes(out, 16)

    inst_table_off = len(out)
    for mid, mat_id, wmat, wmin, wmax in inst_descs:
        out.extend(struct.pack(INST_DESC_FMT, mid, mat_id, *wmat, *wmin, *wmax))
    pad_bytes(out, 16)

    vtx_blob_off = len(out)
    out.extend(vtx_blob)
    pad_bytes(out, 16)

    idx_blob_off = len(out)
    out.extend(idx_blob)
    pad_bytes(out, 16)

    pad_bytes(out, 512)
    tex_blob_off = len(out)
    out.extend(tex_blob)

    header = struct.pack(
        HEADER_FMT,
        b"PKSC", 2,
        len(mesh_descs), len(mat_descs), len(tex_descs), len(inst_descs),
        mesh_table_off, mat_table_off, tex_table_off, inst_table_off,
        vtx_blob_off, len(vtx_blob),
        idx_blob_off, len(idx_blob),
        tex_blob_off, len(tex_blob),
        *scene_min, *scene_max,
        *spawn_pos,
        0, 0, 0,
    )
    out[:112] = header

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)

    total_tris = sum(ic // 3 for _, _, _, ic, _, _ in mesh_descs)
    inst_tris = sum(mesh_descs[mid][3] // 3 for mid, _, _, _, _ in inst_descs)
    fmt_summary = ", ".join(f"{TEX_FMT_NAMES.get(k, k)}={v}" for k, v in sorted(tex_fmt_counts.items()))
    print(f"Wrote {out_path} ({len(out) / (1024*1024):.2f} MiB)")
    print(f"  meshes={len(mesh_descs)} (fail={mesh_fail}), mats={len(mat_descs)}, tex={len(tex_descs)} (fail={tex_fail}; {fmt_summary})")
    print(f"  instances={len(inst_descs):,} (skipped_inactive={skipped_inactive:,}, skipped_lod={skipped_lod:,})")
    print(f"  unique_tris={total_tris:,}, instanced_tris={inst_tris:,}")
    print(f"  blobs: vtx={len(vtx_blob)/(1024*1024):.2f} MiB, idx={len(idx_blob)/(1024*1024):.2f} MiB, tex={len(tex_blob)/(1024*1024):.2f} MiB")
    print(f"  bounds min={[round(x,1) for x in scene_min]} max={[round(x,1) for x in scene_max]} spawn={[round(x,1) for x in spawn_pos]}")

    del envs, obj_by_file_pid, scene_objs
    gc.collect()


def verify_pksc(path: Path) -> None:
    data = path.read_bytes()
    assert len(data) >= 112, "file too small"
    hdr = struct.unpack_from(HEADER_FMT, data, 0)
    magic, ver, mc, mtc, tc, ic, m_off, mt_off, t_off, i_off, v_off, v_sz, x_off, x_sz, tx_off, tx_sz = hdr[:16]
    assert magic == b"PKSC", f"bad magic: {magic!r}"
    assert ver == 2, f"bad version: {ver}"
    assert m_off + mc * 48 <= len(data)
    assert mt_off + mtc * 48 <= len(data)
    assert t_off + tc * 32 <= len(data)
    assert i_off + ic * 96 <= len(data)
    assert v_off + v_sz <= len(data)
    assert x_off + x_sz <= len(data)
    assert tx_off + tx_sz <= len(data)
    assert v_sz % 32 == 0 and x_sz % 4 == 0

    max_vtx = v_sz // 32
    max_idx = x_sz // 4
    meshes = []
    for k in range(mc):
        voff, vc, ioff, idx_c, *rest = struct.unpack_from(MESH_DESC_FMT, data, m_off + k * 48)
        assert voff + vc <= max_vtx, f"mesh {k} vtx OOB"
        assert ioff + idx_c <= max_idx, f"mesh {k} idx OOB"
        # Sample-check all indices for mesh
        idxs = struct.unpack_from(f"<{idx_c}I", data, x_off + ioff * 4)
        if idxs:
            assert max(idxs) < vc, f"mesh {k} index >= vc"
        meshes.append((vc, idx_c))

    for k in range(tc):
        tw, th, mips, tf, toff, tsz, _, _ = struct.unpack_from(TEX_DESC_FMT, data, t_off + k * 32)
        assert tw > 0 and th > 0 and tf in TEX_FMT_NAMES
        assert toff % 512 == 0, f"tex {k} not 512-byte aligned"
        assert toff + tsz <= tx_sz, f"tex {k} OOB"

    for k in range(mtc):
        r, g, b, a, tr, tg, tb, ta, tid, flags, usx, usy = struct.unpack_from(MAT_DESC_FMT, data, mt_off + k * 48)
        assert -1 <= tid < tc, f"mat {k} bad tex id {tid}"
        assert is_finite_list((r, g, b, a, tr, tg, tb, ta, usx, usy))

    for k in range(ic):
        mid, mat_id, *rest = struct.unpack_from(INST_DESC_FMT, data, i_off + k * 96)
        assert 0 <= mid < mc, f"inst {k} bad mesh id {mid}"
        assert 0 <= mat_id < mtc, f"inst {k} bad mat id {mat_id}"
        assert is_finite_list(rest), f"inst {k} non-finite matrix/aabb"

    print(f"VERIFY OK: {path.name} ({len(data)/(1024*1024):.2f} MiB, {mc} meshes, {mtc} mats, {tc} tex, {ic:,} inst)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Pack PEAK Unity scene to PKSC v2 binary")
    ap.add_argument("--scene", required=True, help="title, airport, or level0..level31")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--lod", type=int, default=1, help="Target LOD level for *_LOD_N meshes (default 1 for Switch budget)")
    ap.add_argument("--max-tex-dim", type=int, default=512, help="Max dim for uncompressed RGBA32/RGB24 textures")
    ap.add_argument("--max-instances", type=int, default=0, help="0 = unlimited")
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()

    pack_scene(args.scene, args.out, args.lod, args.max_tex_dim, args.max_instances)
    if args.verify:
        verify_pksc(args.out)


if __name__ == "__main__":
    main()
