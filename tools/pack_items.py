#!/usr/bin/env python3
"""Read-only PEAK 3D item & scout hand mesh extractor -> compact PKIT v1 binary.

Extracts PEAK's real 3D item meshes and Chubby Hand from resources.assets,
normalizes each mesh to centered unit scale (max extent = 1.0), and packs
vertices + indices in pksc::Vertex (32-byte) format for direct deko3d rendering.
"""

from __future__ import annotations

import argparse
import math
import struct
from pathlib import Path
from typing import Any

import UnityPy
from UnityPy.export.MeshExporter import MeshHandler
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()

HEADER_FMT = "<4s7I"     # 32 bytes
DESC_FMT   = "<5I3f"     # 32 bytes
VERTEX_FMT = "<3f3f2f"   # 32 bytes

assert struct.calcsize(HEADER_FMT) == 32
assert struct.calcsize(DESC_FMT) == 32
assert struct.calcsize(VERTEX_FMT) == 32

# (slot_id, prefab_name_or_None, preferred_mesh_name_hint, fallback_linear_rgb)
# slot_id 0 = Scout Chubby Hand; 1..16 = game::ItemId; 17 = Backpack
ITEM_SPECS: list[tuple[int, str | None, str, tuple[float, float, float]]] = [
    (0,  None,                "Chubby Hand",             (0.76, 0.50, 0.34)),
    (1,  "TrailMix",          "Cube.006",                (0.58, 0.34, 0.16)),
    (2,  "Granola Bar",       "Cube",                    (0.72, 0.48, 0.18)),
    (3,  "Marshmallow",       "Cylinder",                (0.95, 0.92, 0.86)),
    (4,  "Marshmallow",       "Cylinder",                (0.76, 0.44, 0.16)), # Roasted Mallow
    (5,  "Item_Coconut_half", "Mesh_CoconutGreen Half",  (0.32, 0.20, 0.10)),
    (6,  "Apple Berry Red",   "Apple Berry",             (0.78, 0.12, 0.12)),
    (7,  "Bandages",          "Cylinder",                (0.88, 0.85, 0.80)),
    (8,  "FirstAidKit",       "Lid",                     (0.82, 0.14, 0.12)),
    (9,  "Energy Drink",      "Cube",                    (0.14, 0.72, 0.26)),
    (10, "Sports Drink",      "Cylinder",                (0.12, 0.52, 0.90)),
    (11, "Antidote",          "Cylinder",                (0.46, 0.18, 0.82)),
    (12, "Cure-All",          "Jug",                     (0.92, 0.74, 0.20)),
    (13, None,                "RopeSpool",               (0.58, 0.62, 0.68)), # Piton fallback mesh
    (14, "RopeSpool",         "Torus",                   (0.68, 0.52, 0.28)),
    (15, "Flare",             "Cylinder",                (0.88, 0.16, 0.12)),
    (16, "Lantern",           "GasLamp",                 (0.90, 0.60, 0.16)),
    (17, None,                "Backpack_Ground_LOD2",    (0.38, 0.44, 0.22)),
]


def pad_bytes(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def extract_normalized_mesh(obj: Any) -> tuple[bytes, int, bytes, int] | None:
    mesh = obj.read()
    mh = MeshHandler(mesh)
    mh.process()
    vc = int(mh.m_VertexCount or 0)
    verts = mh.m_Vertices
    if vc <= 0 or not verts:
        return None
    normals = mh.m_Normals
    uv0 = mh.m_UV0
    has_n = normals is not None and len(normals) >= vc
    has_u = uv0 is not None and len(uv0) >= vc

    bmin = [float("inf")] * 3
    bmax = [float("-inf")] * 3
    pts = []
    for i in range(vc):
        v = verts[i]
        px, py, pz = float(v[0]), float(v[1]), float(v[2])
        if not (math.isfinite(px) and math.isfinite(py) and math.isfinite(pz)):
            px = py = pz = 0.0
        pts.append((px, py, pz))
        if px < bmin[0]: bmin[0] = px
        if py < bmin[1]: bmin[1] = py
        if pz < bmin[2]: bmin[2] = pz
        if px > bmax[0]: bmax[0] = px
        if py > bmax[1]: bmax[1] = py
        if pz > bmax[2]: bmax[2] = pz

    cx = 0.5 * (bmin[0] + bmax[0])
    cy = 0.5 * (bmin[1] + bmax[1])
    cz = 0.5 * (bmin[2] + bmax[2])
    span = max(bmax[0] - bmin[0], bmax[1] - bmin[1], bmax[2] - bmin[2], 1e-4)
    inv_s = 1.0 / span

    vbuf = bytearray(vc * 32)
    for i in range(vc):
        px, py, pz = pts[i]
        nx, ny, nz = (0.0, 1.0, 0.0)
        if has_n:
            n = normals[i]
            if math.isfinite(n[0]) and math.isfinite(n[1]) and math.isfinite(n[2]):
                nx, ny, nz = float(n[0]), float(n[1]), float(n[2])
        u, w = (0.0, 0.0)
        if has_u:
            uv = uv0[i]
            if math.isfinite(uv[0]) and math.isfinite(uv[1]):
                u, w = float(uv[0]), float(uv[1])
        struct.pack_into(
            VERTEX_FMT, vbuf, i * 32,
            (px - cx) * inv_s, (py - cy) * inv_s, (pz - cz) * inv_s,
            nx, ny, nz, u, w,
        )

    indices: list[int] = []
    for sm_tris in mh.get_triangles():
        for tri in sm_tris:
            if len(tri) == 3:
                i0, i1, i2 = int(tri[0]), int(tri[1]), int(tri[2])
                if 0 <= i0 < vc and 0 <= i1 < vc and 0 <= i2 < vc:
                    indices.extend((i0, i1, i2))
    if not indices:
        return None
    ibuf = struct.pack(f"<{len(indices)}I", *indices)
    return bytes(vbuf), vc, ibuf, len(indices)


def pack_items(out_path: Path) -> None:
    env = UnityPy.load(str(PEAK_DATA / "resources.assets"))
    gos: dict[int, str] = {}
    trs: dict[int, tuple[int, int, list[int]]] = {}
    mfs: dict[int, int] = {}
    mesh_objs: dict[int, tuple[str, Any]] = {}
    mesh_by_name: dict[str, Any] = {}

    for o in env.objects:
        t = o.type.name
        if t == "GameObject":
            gos[o.path_id] = str(o.read_typetree().get("m_Name", ""))
        elif t == "Transform":
            tt = o.read_typetree()
            gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            fp = int((tt.get("m_Father") or {}).get("m_PathID", 0) or 0)
            kids = [int(c.get("m_PathID", 0) or 0) for c in (tt.get("m_Children") or [])]
            trs[o.path_id] = (gp, fp, kids)
        elif t == "MeshFilter":
            tt = o.read_typetree()
            gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            mp = int((tt.get("m_Mesh") or {}).get("m_PathID", 0) or 0)
            if mp:
                mfs[gp] = mp
        elif t == "Mesh":
            nm = str(o.read_typetree().get("m_Name", ""))
            mesh_objs[o.path_id] = (nm, o)
            if nm and nm not in mesh_by_name:
                mesh_by_name[nm] = o

    go_to_tr = {gp: tp for tp, (gp, _, _) in trs.items()}

    def find_prefab_mesh(prefab_name: str, hint: str) -> Any | None:
        def walk(tp: int, depth: int = 0) -> list[tuple[str, Any]]:
            if depth > 4:
                return []
            gp, _, kids = trs[tp]
            out: list[tuple[str, Any]] = []
            if gp in mfs and mfs[gp] in mesh_objs:
                mnm, mobj = mesh_objs[mfs[gp]]
                if mnm != "Chubby Hand":
                    out.append((mnm, mobj))
            for k in kids:
                if k in trs:
                    out.extend(walk(k, depth + 1))
            return out

        for gp, nm in gos.items():
            if nm == prefab_name and gp in go_to_tr and trs[go_to_tr[gp]][1] == 0:
                cands = walk(go_to_tr[gp])
                for mnm, mobj in cands:
                    if mnm == hint:
                        return mobj
                if cands:
                    return cands[0][1]
        return mesh_by_name.get(hint)

    vtx_blob = bytearray()
    idx_blob = bytearray()
    descs: list[tuple[int, int, int, int, int, float, float, float]] = []
    packed_cache: dict[int, tuple[int, int, int, int]] = {}

    for slot_id, prefab_nm, hint, col in ITEM_SPECS:
        mobj = find_prefab_mesh(prefab_nm, hint) if prefab_nm else mesh_by_name.get(hint)
        if mobj is None:
            print(f"  WARN: slot[{slot_id:2d}] {prefab_nm or hint} not found")
            continue
        if mobj.path_id in packed_cache:
            voff, vc, ioff, ic = packed_cache[mobj.path_id]
        else:
            res = extract_normalized_mesh(mobj)
            if res is None:
                continue
            vb, vc, ib, ic = res
            voff = len(vtx_blob) // 32
            ioff = len(idx_blob) // 4
            vtx_blob.extend(vb)
            idx_blob.extend(ib)
            packed_cache[mobj.path_id] = (voff, vc, ioff, ic)
        descs.append((slot_id, voff, vc, ioff, ic, col[0], col[1], col[2]))
        print(f"  item[{slot_id:2d}] {(prefab_nm or hint):22s} verts={vc:4d} tris={ic//3:4d}")

    out = bytearray(32)
    for d in descs:
        out.extend(struct.pack(DESC_FMT, *d))
    pad_bytes(out, 16)
    vtx_off = len(out)
    out.extend(vtx_blob)
    pad_bytes(out, 16)
    idx_off = len(out)
    out.extend(idx_blob)
    pad_bytes(out, 16)

    out[:32] = struct.pack(
        HEADER_FMT, b"PKIT", 1, len(descs),
        vtx_off, len(vtx_blob), idx_off, len(idx_blob), 0,
    )
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"\nWrote {out_path} ({len(out)/1024:.1f} KiB, {len(descs)} real 3D PEAK meshes)")


def verify_pkit(path: Path) -> None:
    d = path.read_bytes()
    magic, ver, mc, voff, vsz, ioff, isz, _ = struct.unpack_from(HEADER_FMT, d, 0)
    assert magic == b"PKIT" and ver == 1 and mc > 0
    assert voff + vsz <= len(d) and ioff + isz <= len(d)
    max_v = vsz // 32
    max_i = isz // 4
    for i in range(mc):
        sid, vo, vc, io_, ic, *_ = struct.unpack_from(DESC_FMT, d, 32 + i * 32)
        assert vo + vc <= max_v and io_ + ic <= max_i and ic % 3 == 0
    print(f"VERIFY OK: {path.name} ({len(d)/1024:.1f} KiB, {mc} item meshes, {max_v} verts, {max_i//3} tris)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract real PEAK 3D item & scout hand meshes -> PKIT v1")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_items(args.out)
    if args.verify:
        verify_pkit(args.out)


if __name__ == "__main__":
    main()
