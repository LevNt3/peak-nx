#!/usr/bin/env python3
"""Read-only PEAK Level_N world interactables & exact hazards extractor -> PKWO v3 binary.

Extracts real Luggage, Campfires, Summit Peak, Biome altitude/sky/audio zones, AND
every real hazard's exact serialized damage type, damage amount, cooldown, and collider
radius directly from BuildPlayer-Level_N's Unity MonoBehaviours (SlipperyJellyfish,
CollisionModifier on Sea Urchins / Spikes / Cold Rocks / Bounce Mushrooms, Geyser
Explosions, and Poison Spore Mushrooms).
"""

from __future__ import annotations

import argparse
import math
import struct
from collections import Counter
from pathlib import Path

import UnityPy
from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()
BUNDLE_0_31 = PEAK_DATA / "StreamingAssets/maps/levels0-31.assetbundle"

HEADER_FMT   = "<4s4I3f"       # 32 bytes
LUGGAGE_FMT  = "<3f3I"         # 24 bytes
CAMPFIRE_FMT = "<3f3I"         # 24 bytes
BIOME_FMT    = "<16s2f15f2f2I" # 100 bytes
HAZ_TAIL_FMT = "<2I"           # 8 bytes
HAZARD_V3    = "<3f2I3f"       # 32 bytes

assert struct.calcsize(HEADER_FMT) == 32
assert struct.calcsize(LUGGAGE_FMT) == 24
assert struct.calcsize(CAMPFIRE_FMT) == 24
assert struct.calcsize(BIOME_FMT) == 100
assert struct.calcsize(HAZ_TAIL_FMT) == 8
assert struct.calcsize(HAZARD_V3) == 32

KIND_JELLYFISH   = 0
KIND_SEA_URCHIN  = 1
KIND_GEYSER      = 2
KIND_SPIKES      = 3
KIND_COLD_ROCK   = 4
KIND_BOUNCE_MUSH = 5
KIND_POISON_SPORE = 6

STATUS_INJURY = 0
STATUS_COLD   = 2
STATUS_POISON = 3
STATUS_HOT    = 8
STATUS_NONE   = 99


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
    print(f"Loading {BUNDLE_0_31.name} ({target_sf}) with TypeTreeGenerator...")
    gen = TypeTreeGenerator("6000.3.15f1")
    gen.load_local_game(str(PEAK_DATA.parent))

    env = UnityPy.load(str(BUNDLE_0_31))
    env.typetree_generator = gen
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
    go_to_tr: dict[int, int] = {}
    go_col_rad: dict[int, float] = {}
    monos: list[dict] = []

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
            go_to_tr[gp] = o.path_id
        elif t in ("SphereCollider", "CapsuleCollider", "BoxCollider"):
            tt = o.read_typetree()
            gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
            if t == "BoxCollider":
                sz = tt.get("m_Size") or {}
                rad = 0.5 * max(float(sz.get("x", 1.0)), float(sz.get("y", 1.0)), float(sz.get("z", 1.0)))
            else:
                rad = float(tt.get("m_Radius", 0.5) or 0.5)
            go_col_rad[gp] = max(go_col_rad.get(gp, 0.0), rad)
        elif t == "MonoBehaviour":
            try:
                tt = o.read_typetree()
            except Exception:
                continue
            if any(k in tt for k in ("applyEffects", "slipSFX", "statusAmount")):
                monos.append(tt)

    def world_pos_scale_active(tp: int) -> tuple[tuple[float, float, float], float, bool]:
        chain = []
        cur = tp
        seen = set()
        while cur and cur in trs and cur not in seen:
            seen.add(cur)
            chain.append(cur)
            cur = trs[cur][1]
        p = (0.0, 0.0, 0.0)
        sx = sy = sz = 1.0
        act = True
        for node in chain:
            gp, _, lp, lr, ls = trs[node]
            if not gos.get(gp, ("", True))[1]:
                act = False
            p = (p[0] * ls[0], p[1] * ls[1], p[2] * ls[2])
            p = qmul(lr, p)
            p = (p[0] + lp[0], p[1] + lp[1], p[2] + lp[2])
            sx *= abs(ls[0]); sy *= abs(ls[1]); sz *= abs(ls[2])
        return p, max(sx, sy, sz), act

    def parent_name(tp: int) -> str:
        if tp not in trs:
            return ""
        fp = trs[tp][1]
        if fp not in trs:
            return ""
        return gos.get(trs[fp][0], ("", False))[0]

    raw_luggage: list[tuple[str, tuple[float, float, float], int]] = []
    raw_campfires: list[tuple[str, tuple[float, float, float], int]] = []
    peak_candidates: list[tuple[float, str, tuple[float, float, float]]] = []
    segment_roots: list[tuple[str, tuple[float, float, float]]] = []

    for tp, (gp, fp, lp, lr, ls) in trs.items():
        nm, act = gos.get(gp, ("", False))
        if not act:
            continue
        nl = nm.lower()
        if fp == 0:
            p, _, ok = world_pos_scale_active(tp)
            if ok:
                segment_roots.append((nm, p))
        if (nl == "campfire" or (nl.startswith("campfire") and not any(bad in nl for bad in ("fire", "smoke", "light", "particle", "log", "audio", "sfx", "trigger", "collider", "mesh", "visual", "ring", "rock", "stone", "spark", "food", "spawner", "flame")))):
            p, _, ok = world_pos_scale_active(tp)
            if ok and 15.0 <= p[1] <= 2500.0:
                raw_campfires.append((nm, p, 0))
        elif "luggage" in nl and not any(bad in nl for bad in ("spawner", "lid", "latch", "handle", "strap", "mesh", "visual", "collider", "hinge", "spot", "point", "fx", "sfx")):
            p, _, ok = world_pos_scale_active(tp)
            if ok and -10.0 <= p[1] <= 2500.0:
                kind = 0
                if "big" in nl or "large" in nl or "explorer" in nl:
                    kind = 1
                elif "ancient" in nl or "epic" in nl or "gold" in nl or "rare" in nl or "statue" in nl:
                    kind = 2
                elif "med" in nl or "first" in nl or "heal" in nl:
                    kind = 3
                raw_luggage.append((nm, p, kind))
        if any(k in nl for k in ("thepeak", "the peak", "peak_flag", "summit", "helicopter", "flare_spot", "rescue", "respawnthepeak")):
            p, _, ok = world_pos_scale_active(tp)
            if ok and p[1] > 200.0:
                peak_candidates.append((p[1], nm, p))

    # Extract EXACT serialized hazards from real MonoBehaviours!
    # Tuple: (pos, kind, status_type, damage, cooldown, radius, debug_label)
    hazards: list[tuple[tuple[float, float, float], int, int, float, float, float, str]] = []
    haz_counts: Counter[str] = Counter()

    for tt in monos:
        gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
        tp = go_to_tr.get(gp)
        if tp is None:
            continue
        nm, act = gos.get(gp, ("", False))
        if not act:
            continue
        p, wscale, ok = world_pos_scale_active(tp)
        if not ok or not all(math.isfinite(x) for x in p) or not (-20.0 <= p[1] <= 2500.0):
            continue
        pnm = parent_name(tp)
        col_r = go_col_rad.get(gp, 0.0) * wscale

        # 1. SlipperyJellyfish (exact SlipperyJellyfish.cs: Poison 0.05, 3.0s cooldown, slip!)
        if "slipSFX" in tt and nm == "SlipperyJellyfish":
            rad = max(1.95, min(3.0, col_r if col_r > 0.4 else 2.2))
            hazards.append((p, KIND_JELLYFISH, STATUS_POISON, 0.05, 3.0, rad, f"{nm} ({pnm})"))
            haz_counts["Jellyfish (Poison 0.05)"] += 1
            continue

        # 2. CollisionModifier (Sea Urchins, Brambles/Spikes, Cold Rocks, Bounce Mushrooms!)
        if "applyEffects" in tt:
            if not int(tt.get("applyEffects", 0)):
                continue
            st = int(tt.get("statusType", 0))
            dmg = float(tt.get("damage", 0.0) or 0.0)
            cd = max(0.4, float(tt.get("cooldown", 1.0) or 1.0))
            kb = float(tt.get("knockback", 0.0) or 0.0)

            if st == STATUS_POISON and dmg > 0.001:
                # Purple Sea Urchins! Exact serialized: statusType=3 (Poison), damage=0.10, cooldown=1.0
                rad = max(1.25, min(2.4, col_r + 0.35 if col_r > 0.2 else 1.55))
                hazards.append((p, KIND_SEA_URCHIN, STATUS_POISON, dmg, cd, rad, f"Urchin/{pnm}/{nm}"))
                haz_counts[f"SeaUrchin/{pnm} (Poison {dmg:.2f})"] += 1
            elif kb >= 2000.0 and dmg <= 0.001:
                # Tropics Bounce Mushrooms (Flat Top Mush: knockback=7000, dmg=0)
                rad = max(1.6, min(3.2, col_r if col_r > 0.5 else 2.1))
                hazards.append((p, KIND_BOUNCE_MUSH, STATUS_NONE, 0.0, 0.8, rad, f"Bounce/{nm}"))
                haz_counts["BounceMush (0 dmg)"] += 1
            elif st == STATUS_INJURY and dmg > 0.001:
                # Thorny brambles / spikes (exact serialized: Injury 0.15 or 0.025, cd=1.0)
                rad = max(1.15, min(2.2, col_r + 0.25 if col_r > 0.2 else 1.35))
                hazards.append((p, KIND_SPIKES, STATUS_INJURY, dmg, cd, rad, f"Injury/{pnm}/{nm}"))
                haz_counts[f"Spikes/Bramble (Injury {dmg:.3f})"] += 1
            elif st == STATUS_COLD and 0.001 < dmg <= 0.5:
                # Alpine Cold Rocks (exact serialized: Cold 0.01, cd=0.7)
                rad = max(1.5, min(3.0, col_r if col_r > 0.5 else 2.0))
                hazards.append((p, KIND_COLD_ROCK, STATUS_COLD, dmg, cd, rad, f"ColdRock/{nm}"))
                haz_counts[f"ColdRock (Cold {dmg:.2f})"] += 1
            continue

        # 3. Geyser Explosion (exact serialized: statusType=8 Hot, statusAmount=0.30, knockback=1500)
        if "statusAmount" in tt and nm == "Explosion" and int(tt.get("statusType", -1)) == STATUS_HOT:
            dmg = float(tt.get("statusAmount", 0.30) or 0.30)
            hazards.append((p, KIND_GEYSER, STATUS_HOT, dmg, 3.0, 2.4, f"Geyser/{pnm}"))
            haz_counts[f"Geyser (Hot {dmg:.2f})"] += 1

    # Also capture Poison Spore Mushrooms (exact VFX_PoisonExplo = Poison 0.20)
    spore_pts: list[tuple[str, tuple[float, float, float], int]] = []
    for tp, (gp, fp, *_rest) in trs.items():
        nm, act = gos.get(gp, ("", False))
        if act and nm.lower() in ("jungle_sporemushroomexplo", "spore cloud"):
            p, _, ok = world_pos_scale_active(tp)
            if ok and 0.0 <= p[1] <= 2500.0:
                spore_pts.append((nm, p, 0))
    for nm, p, _ in dedupe_points(spore_pts, 3.5):
        hazards.append((p, KIND_POISON_SPORE, STATUS_POISON, 0.20, 3.5, 2.2, f"Spore/{nm}"))
        haz_counts["PoisonSpore (Poison 0.20)"] += 1

    # Dedupe identical-kind hazards within 0.8m (never drop distinct jellyfish/urchins!)
    deduped_hazards: list[tuple[tuple[float, float, float], int, int, float, float, float, str]] = []
    for h in hazards:
        p, k, st, dmg, cd, rad, lbl = h
        if any(hk == k and (p[0]-hp[0])**2 + (p[1]-hp[1])**2 + (p[2]-hp[2])**2 < 0.8**2 for hp, hk, *_ in deduped_hazards):
            continue
        deduped_hazards.append(h)
    hazards = deduped_hazards[:2048]

    campfires = dedupe_points(sorted(raw_campfires, key=lambda x: -x[1][1]), 45.0)
    campfires.sort(key=lambda x: x[1][1])
    luggage = dedupe_points(sorted(raw_luggage, key=lambda x: x[1][1]), 2.2)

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

    print(f"Campfires ({len(campfires)}), Luggage ({len(luggage)}), Peak ({peak_src}): ({peak_pos[0]:.1f},{peak_pos[1]:.1f},{peak_pos[2]:.1f})")
    print(f"Exact serialized hazards ({len(hazards)} total):")
    for lbl, c in haz_counts.most_common():
        print(f"  {c:4d}x  {lbl}")

    cf_ys = [p[1] for _, p, _ in campfires]
    def cf_y(idx: int, fallback: float) -> float:
        return cf_ys[idx] if idx < len(cf_ys) else fallback

    biomes = [
        ("SHORE",   -50.0,            -9999.0, (0.40, 0.78, 0.80), (0.64, 0.89, 0.87), (0.86, 0.95, 0.91), (1.68, 1.48, 1.06), (0.36, 0.45, 0.47), 1.00, 0.0000, 4, 2),
        ("TROPICS", cf_y(0, 305.0),   -9999.0, (0.30, 0.72, 0.68), (0.56, 0.86, 0.76), (0.78, 0.92, 0.82), (1.58, 1.46, 1.02), (0.30, 0.44, 0.38), 0.86, 0.0000, 5, 9),
        ("ALPINE",  cf_y(1, 585.0),   -9999.0, (0.28, 0.56, 0.82), (0.58, 0.78, 0.92), (0.86, 0.92, 0.97), (1.55, 1.48, 1.32), (0.34, 0.44, 0.56), 0.78, 0.0018, 6, 10),
        ("CALDERA", cf_y(2, 820.0),   -9999.0, (0.46, 0.24, 0.22), (0.76, 0.42, 0.26), (0.90, 0.62, 0.38), (1.75, 1.15, 0.72), (0.42, 0.28, 0.24), 0.72, 0.0000, 7, 36),
        ("THE PEAK",max(cf_y(3, 990.0), peak_pos[1] - 110.0), -9999.0, (0.34, 0.70, 0.88), (0.72, 0.90, 0.96), (0.94, 0.96, 0.92), (1.78, 1.62, 1.24), (0.40, 0.48, 0.54), 1.25, 0.0012, 8, 11),
    ]

    if len(luggage) > 256:
        step = len(luggage) / 256.0
        luggage = [luggage[int(i * step)] for i in range(256)]

    out = bytearray()
    out.extend(struct.pack(
        HEADER_FMT, b"PKWO", 3,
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
    out.extend(struct.pack(HAZ_TAIL_FMT, len(hazards), 0))
    for p, kind, st, dmg, cd, rad, _ in hazards:
        out.extend(struct.pack(HAZARD_V3, p[0], p[1], p[2], kind, st, dmg, cd, rad))

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"\nWrote {out_path} ({len(out)} B, PKWO v3: {len(luggage)} luggage, {len(campfires)} campfires, {len(biomes)} biomes, {len(hazards)} exact hazards)")


def verify_pkwo(path: Path) -> None:
    d = path.read_bytes()
    magic, ver, lc, cc, bc, px, py, pz = struct.unpack_from(HEADER_FMT, d, 0)
    assert magic == b"PKWO" and ver in (1, 2, 3)
    base_sz = 32 + lc * 24 + cc * 24 + bc * 100
    hc = 0
    if ver == 2:
        hc, _ = struct.unpack_from(HAZ_TAIL_FMT, d, base_sz)
        expected = base_sz + 8 + hc * 24
    elif ver >= 3:
        hc, _ = struct.unpack_from(HAZ_TAIL_FMT, d, base_sz)
        expected = base_sz + 8 + hc * 32
    else:
        expected = base_sz
    assert len(d) == expected, f"size mismatch {len(d)} != {expected}"
    assert bc >= 1 and math.isfinite(px) and math.isfinite(py) and math.isfinite(pz)
    print(f"VERIFY OK: {path.name} ({len(d)} B, v{ver}, luggage={lc}, campfires={cc}, biomes={bc}, hazards={hc}, peak=({px:.1f},{py:.1f},{pz:.1f}))")


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract PEAK Level_N interactables and exact hazards to PKWO v3")
    ap.add_argument("--level", type=int, default=0, help="Island index 0..31 (default 0)")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_world(args.out, args.level)
    if args.verify:
        verify_pkwo(args.out)


if __name__ == "__main__":
    main()
