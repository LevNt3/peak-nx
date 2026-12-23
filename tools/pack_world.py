#!/usr/bin/env python3
"""Read-only Level_0 world interactables & biome extractor -> PKWO v1 binary.

Extracts real Luggage positions, Campfire checkpoints, Summit Peak position,
and biome elevation thresholds directly from PEAK's BuildPlayer-Level_0 scene.
"""

from __future__ import annotations

import argparse
import math
import struct
from pathlib import Path
from typing import Any

import UnityPy
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()
BUNDLE_0_31 = PEAK_DATA / "StreamingAssets/maps/levels0-31.assetbundle"

HEADER_FMT   = "<4s4I3f"       # 32 bytes
LUGGAGE_FMT  = "<3f3I"         # 24 bytes
CAMPFIRE_FMT = "<3f3I"         # 24 bytes
BIOME_FMT    = "<16s2f15f2f2I" # 100 bytes
HAZ_TAIL_FMT = "<2I"           # 8 bytes
HAZARD_FMT   = "<3fIfI"        # 24 bytes

assert struct.calcsize(HEADER_FMT) == 32
assert struct.calcsize(LUGGAGE_FMT) == 24
assert struct.calcsize(CAMPFIRE_FMT) == 24
assert struct.calcsize(BIOME_FMT) == 100
assert struct.calcsize(HAZ_TAIL_FMT) == 8
assert struct.calcsize(HAZARD_FMT) == 24


def qmul(q: tuple[float, float, float, float], v: tuple[float, float, float]) -> tuple[float, float, float]:
    qx, qy, qz, qw = q
    vx, vy, vz = v
    tx = 2.0 * (qy * vz - qz * vy)
    ty = 2.0 * (qz * vx - qx * vz)
    tz = 2.0 * (qx * vy - qy * vx)
    return (
        vx + qw * tx + (qy * tz - qz * ty),
        vy + qw * ty + (qz * tx - qx * tz),
        vz + qw * tz + (qx * ty - qy * tx),
    )


def dedupe_points(items: list[tuple[str, tuple[float, float, float], int]], min_dist: float) -> list[tuple[str, tuple[float, float, float], int]]:
    out: list[tuple[str, tuple[float, float, float], int]] = []
    d2_min = min_dist * min_dist
    for nm, p, kind in items:
        if not all(math.isfinite(x) for x in p):
            continue
        if any((p[0] - q[0]) ** 2 + (p[1] - q[1]) ** 2 + (p[2] - q[2]) ** 2 < d2_min for _, q, _ in out):
            continue
        out.append((nm, p, kind))
    return out


def pack_world(out_path: Path, level_idx: int = 0) -> None:
    target_sf = f"BuildPlayer-Level_{level_idx}"
    print(f"Loading {BUNDLE_0_31.name} ({target_sf})...")
    env = UnityPy.load(str(BUNDLE_0_31))
    sf = None
    for f in env.files.values():
        if hasattr(f, "files"):
            for k, inner in f.files.items():
                if k == target_sf:
                    sf = inner
                    break
        if sf is not None:
            break
    if sf is None:
        raise RuntimeError(f"{target_sf} not found inside levels0-31.assetbundle")

    gos: dict[int, tuple[str, bool]] = {}
    trs: dict[int, tuple[int, int, tuple[float, float, float], tuple[float, float, float, float], tuple[float, float, float]]] = {}

    for o in sf.objects.values():
        t = o.type.name
        if t == "GameObject":
            tt = o.read_typetree()
            gos[o.path_id] = (str(tt.get("m_Name", "")), bool(tt.get("m_IsActive", True)))
        elif t == "Transform":
            tt = o.read_typetree()
            gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            fp = int((tt.get("m_Father") or {}).get("m_PathID", 0) or 0)
            lp = tt.get("m_LocalPosition") or {}
            lr = tt.get("m_LocalRotation") or {}
            ls = tt.get("m_LocalScale") or {}
            trs[o.path_id] = (
                gp, fp,
                (float(lp.get("x", 0.0)), float(lp.get("y", 0.0)), float(lp.get("z", 0.0))),
                (float(lr.get("x", 0.0)), float(lr.get("y", 0.0)), float(lr.get("z", 0.0)), float(lr.get("w", 1.0))),
                (float(ls.get("x", 1.0)), float(ls.get("y", 1.0)), float(ls.get("z", 1.0))),
            )

    def world_pos_and_active(tp: int) -> tuple[tuple[float, float, float], bool]:
        chain = []
        cur = tp
        seen = set()
        while cur and cur in trs and cur not in seen:
            seen.add(cur)
            chain.append(cur)
            cur = trs[cur][1]
        p = (0.0, 0.0, 0.0)
        act = True
        for node in chain:
            gp, _, lp, lr, ls = trs[node]
            if not gos.get(gp, ("", True))[1]:
                act = False
            p = (p[0] * ls[0], p[1] * ls[1], p[2] * ls[2])
            p = qmul(lr, p)
            p = (p[0] + lp[0], p[1] + lp[1], p[2] + lp[2])
        return p, act

    raw_luggage: list[tuple[str, tuple[float, float, float], int]] = []
    raw_campfires: list[tuple[str, tuple[float, float, float], int]] = []
    raw_hazards: list[tuple[str, tuple[float, float, float], int]] = []
    peak_candidates: list[tuple[float, str, tuple[float, float, float]]] = []
    segment_roots: list[tuple[str, tuple[float, float, float]]] = []

    for tp, (gp, fp, lp, lr, ls) in trs.items():
        nm, act = gos.get(gp, ("", False))
        if not act:
            continue
        nl = nm.lower()
        if fp == 0:
            p, ok = world_pos_and_active(tp)
            if ok:
                segment_roots.append((nm, p))
        if (nl == "campfire" or (nl.startswith("campfire") and not any(bad in nl for bad in ("fire", "smoke", "light", "particle", "log", "audio", "sfx", "trigger", "collider", "mesh", "visual", "ring", "rock", "stone", "spark", "food", "spawner", "flame")))):
            p, ok = world_pos_and_active(tp)
            if ok and 15.0 <= p[1] <= 2500.0:
                raw_campfires.append((nm, p, 0))
        elif "luggage" in nl and not any(bad in nl for bad in ("spawner", "lid", "latch", "handle", "strap", "mesh", "visual", "collider", "hinge", "spot", "point", "fx", "sfx")):
            p, ok = world_pos_and_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                kind = 0
                if "big" in nl or "large" in nl or "explorer" in nl:
                    kind = 1
                elif "ancient" in nl or "epic" in nl or "gold" in nl or "rare" in nl or "statue" in nl:
                    kind = 2
                elif "med" in nl or "first" in nl or "heal" in nl:
                    kind = 3
                raw_luggage.append((nm, p, kind))
        elif nl == "slipperyjellyfish" or "urchin" in nl:
            p, ok = world_pos_and_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                raw_hazards.append((nm, p, 0))
        elif nl in ("jungle_sporemushroomexplo", "spore cloud", "poisonmush_autolod spores variant"):
            p, ok = world_pos_and_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                raw_hazards.append((nm, p, 1))
        elif nl == "geyser":
            p, ok = world_pos_and_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                raw_hazards.append((nm, p, 2))
        elif nl == "floorspikes" or nl.startswith("spiketrap"):
            p, ok = world_pos_and_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                raw_hazards.append((nm, p, 3))
        if any(k in nl for k in ("thepeak", "the peak", "peak_flag", "summit", "helicopter", "flare_spot", "rescue", "respawnthepeak")):
            p, ok = world_pos_and_active(tp)
            if ok and p[1] > 200.0:
                peak_candidates.append((p[1], nm, p))

    # Fallback broader campfire match if strict filter caught none
    if not raw_campfires:
        for tp, (gp, fp, *_rest) in trs.items():
            nm, act = gos.get(gp, ("", False))
            if act and "campfire" in nm.lower():
                p, ok = world_pos_and_active(tp)
                if ok and -10.0 <= p[1] <= 2500.0:
                    raw_campfires.append((nm, p, 0))

    if not raw_luggage:
        for tp, (gp, fp, *_rest) in trs.items():
            nm, act = gos.get(gp, ("", False))
            if act and "luggage" in nm.lower():
                p, ok = world_pos_and_active(tp)
                if ok and -10.0 <= p[1] <= 2500.0:
                    raw_luggage.append((nm, p, 0))

    campfires = dedupe_points(sorted(raw_campfires, key=lambda x: -x[1][1]), 45.0)
    campfires.sort(key=lambda x: x[1][1])
    luggage = dedupe_points(sorted(raw_luggage, key=lambda x: x[1][1]), 2.2)
    hazards = dedupe_points(sorted(raw_hazards, key=lambda x: x[1][1]), 3.5)
    if len(hazards) > 320:
        step = len(hazards) / 320.0
        hazards = [hazards[int(i * step)] for i in range(320)]

    # Determine Peak/Summit coordinates (highest valid peak marker or highest campfire/terrain point)
    if peak_candidates:
        peak_candidates.sort(key=lambda x: -x[0])
        peak_pos = peak_candidates[0][2]
        peak_src = peak_candidates[0][1]
    elif campfires:
        top_cf = campfires[-1][1]
        peak_pos = (top_cf[0], top_cf[1] + 180.0, top_cf[2] + 120.0)
        peak_src = "above top campfire"
    else:
        peak_pos = (0.0, 950.0, 1400.0)
        peak_src = "fallback"

    print(f"Root objects ({len(segment_roots)}): {[n for n, _ in segment_roots[:20]]}")
    print(f"Campfires ({len(campfires)}):")
    for nm, p, _ in campfires[:12]:
        print(f"  {nm:32s} ({p[0]:7.1f}, {p[1]:7.1f}, {p[2]:7.1f})")
    print(f"Luggage ({len(luggage)}), first 12:")
    for nm, p, k in luggage[:12]:
        print(f"  {nm:32s} kind={k} ({p[0]:7.1f}, {p[1]:7.1f}, {p[2]:7.1f})")
    print(f"Summit Peak ({peak_src}): ({peak_pos[0]:.1f}, {peak_pos[1]:.1f}, {peak_pos[2]:.1f})")

    # Build 5 canonical PEAK biome altitude zones driven by real campfire elevations!
    # Audio clip IDs match audio.h: Shore=4, Tropics=5, Alpine=6, Caldera=7, Peak=8
    # Ambience clip IDs: Beach=2, WindLow=9, WindHigh=10, Peak=11
    cf_ys = [p[1] for _, p, _ in campfires]
    def cf_y(idx: int, fallback: float) -> float:
        return cf_ys[idx] if idx < len(cf_ys) else fallback

    biomes = [
        # (name, min_y, min_z, sky_top, sky_mid, sky_hor, sun_col, amb_sky, fog_mul, cold_rate, music_id, amb_id)
        ("SHORE",   -50.0,            -9999.0, (0.40, 0.78, 0.80), (0.64, 0.89, 0.87), (0.86, 0.95, 0.91), (1.68, 1.48, 1.06), (0.36, 0.45, 0.47), 1.00, 0.0000, 4, 2),
        ("TROPICS", cf_y(0, 305.0),   -9999.0, (0.30, 0.72, 0.68), (0.56, 0.86, 0.76), (0.78, 0.92, 0.82), (1.58, 1.46, 1.02), (0.30, 0.44, 0.38), 0.86, 0.0000, 5, 9),
        ("ALPINE",  cf_y(1, 585.0),   -9999.0, (0.28, 0.56, 0.82), (0.58, 0.78, 0.92), (0.86, 0.92, 0.97), (1.55, 1.48, 1.32), (0.34, 0.44, 0.56), 0.78, 0.0018, 6, 10),
        ("CALDERA", cf_y(2, 820.0),   -9999.0, (0.46, 0.24, 0.22), (0.76, 0.42, 0.26), (0.90, 0.62, 0.38), (1.75, 1.15, 0.72), (0.42, 0.28, 0.24), 0.72, 0.0000, 7, 36),
        ("THE PEAK",max(cf_y(3, 990.0), peak_pos[1] - 110.0), -9999.0, (0.34, 0.70, 0.88), (0.72, 0.90, 0.96), (0.94, 0.96, 0.92), (1.78, 1.62, 1.24), (0.40, 0.48, 0.54), 1.25, 0.0012, 8, 11),
    ]

    # Cap luggage to 256 closest/well-distributed items across the climb
    if len(luggage) > 256:
        step = len(luggage) / 256.0
        luggage = [luggage[int(i * step)] for i in range(256)]

    out = bytearray()
    out.extend(struct.pack(
        HEADER_FMT, b"PKWO", 2,
        len(luggage), len(campfires), len(biomes),
        peak_pos[0], peak_pos[1], peak_pos[2],
    ))
    for i, (nm, p, kind) in enumerate(luggage):
        seed = ((i + 1) * 2654435761) & 0xFFFFFFFF
        out.extend(struct.pack(LUGGAGE_FMT, p[0], p[1], p[2], kind, seed, 0))
    for i, (nm, p, _) in enumerate(campfires):
        out.extend(struct.pack(CAMPFIRE_FMT, p[0], p[1], p[2], min(i + 1, len(biomes) - 1), 0, 0))
    for nm, min_y, min_z, st, sm, sh, sc, amb, fmul, cr, mus, aclip in biomes:
        nb = nm.encode("ascii", "ignore")[:15].ljust(16, b"\x00")
        out.extend(struct.pack(
            BIOME_FMT, nb, min_y, min_z,
            *st, *sm, *sh, *sc, *amb,
            fmul, cr, mus, aclip,
        ))
    HAZ_RAD = (1.6, 2.2, 2.4, 1.6)
    out.extend(struct.pack(HAZ_TAIL_FMT, len(hazards), 0))
    for nm, p, kind in hazards:
        rad = HAZ_RAD[kind] if 0 <= kind < len(HAZ_RAD) else 1.8
        out.extend(struct.pack(HAZARD_FMT, p[0], p[1], p[2], kind, rad, 0))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"\nWrote {out_path} ({len(out)} B: {len(luggage)} luggage, {len(campfires)} campfires, {len(biomes)} biomes, {len(hazards)} hazards)")


def verify_pkwo(path: Path) -> None:
    d = path.read_bytes()
    magic, ver, lc, cc, bc, px, py, pz = struct.unpack_from(HEADER_FMT, d, 0)
    assert magic == b"PKWO" and ver in (1, 2)
    base_sz = 32 + lc * 24 + cc * 24 + bc * 100
    hc = 0
    if ver >= 2:
        hc, _ = struct.unpack_from(HAZ_TAIL_FMT, d, base_sz)
        expected = base_sz + 8 + hc * 24
    else:
        expected = base_sz
    assert len(d) == expected, f"size mismatch {len(d)} != {expected}"
    assert bc >= 1 and math.isfinite(px) and math.isfinite(py) and math.isfinite(pz)
    print(f"VERIFY OK: {path.name} ({len(d)} B, v{ver}, luggage={lc}, campfires={cc}, biomes={bc}, hazards={hc}, peak=({px:.1f},{py:.1f},{pz:.1f}))")


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract PEAK Level_N interactables and biomes to PKWO v1")
    ap.add_argument("--level", type=int, default=0, help="Island index 0..31 (default 0)")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_world(args.out, args.level)
    if args.verify:
        verify_pkwo(args.out)


if __name__ == "__main__":
    main()
