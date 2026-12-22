#!/usr/bin/env python3
"""Read-only PEAK UI texture packer -> compact PKUI v1 binary for Switch (deko3d).

Extracts only the splash/title/HUD textures from PEAK_Data strictly read-only
into scratch/packed/ui.pkui (gitignored). All RGBA8 images are stored top-down
matching 2D screen-space quad UVs (0,0 top-left -> 1,1 bottom-right).
"""

from __future__ import annotations

import argparse
import struct
from pathlib import Path

from PIL import Image
import UnityPy

PEAK_DATA = Path("/mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data")

HEADER_FMT = "<4s3I"    # 16 bytes: magic, version, count, pad
ENTRY_FMT = "<6I"      # 24 bytes: id, w, h, data_off, data_size, pad

# (id, source_file, asset_name, max_w, max_h)
UI_MANIFEST: list[tuple[int, str, str, int, int]] = [
    (0, "sharedassets1.assets", "Logo", 512, 256),
    (1, "sharedassets0.assets", "LandCrab", 512, 512),
    (2, "sharedassets0.assets", "Logo_T1_MadeWith_White_RGB", 512, 188),
    (3, "sharedassets1.assets", "Logo_Landfall_1024", 256, 256),
    (4, "sharedassets1.assets", "Logo_AggroCrab_1024", 256, 256),
    (5, "sharedassets1.assets", "ScoutHiker", 64, 64),
    (6, "sharedassets1.assets", "Discord-Symbol-White", 128, 96),
    (7, "resources.assets",     "A_Wood", 256, 256),
]


def pad_bytes(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def pack_ui(out_path: Path) -> None:
    needed_files = sorted({src for _, src, _, _, _ in UI_MANIFEST})
    envs = {fn: UnityPy.load(str(PEAK_DATA / fn)) for fn in needed_files}

    # Index Texture2D by (file, name)
    tex_by_key: dict[tuple[str, str], object] = {}
    for fn, env in envs.items():
        for obj in env.objects:
            if obj.type.name == "Texture2D":
                tt = obj.read_typetree()
                name = str(tt.get("m_Name", ""))
                if name:
                    tex_by_key[(fn, name)] = obj

    entries: list[tuple[int, int, int, int, int]] = []
    blob = bytearray()

    for tex_id, src, name, max_w, max_h in UI_MANIFEST:
        obj = tex_by_key.get((src, name))
        if obj is None:
            print(f"  WARN: missing UI texture {src}:{name} (id={tex_id})")
            continue
        img = obj.read().image.convert("RGBA")
        if img.width > max_w or img.height > max_h:
            img.thumbnail((max_w, max_h), Image.Resampling.LANCZOS)
        # Ensure even/clean dimensions >= 1
        w, h = img.size
        raw = img.tobytes()
        pad_bytes(blob, 512)
        off = len(blob)
        blob.extend(raw)
        entries.append((tex_id, w, h, off, len(raw)))
        print(f"  packed id={tex_id} {name}: {w}x{h} ({len(raw)/1024:.1f} KiB)")

    header_and_table = 16 + len(entries) * 24
    data_base = (header_and_table + 511) & ~511

    out = bytearray(data_base)
    struct.pack_into(HEADER_FMT, out, 0, b"PKUI", 1, len(entries), 0)
    for idx, (tex_id, w, h, rel_off, sz) in enumerate(entries):
        struct.pack_into(ENTRY_FMT, out, 16 + idx * 24, tex_id, w, h, data_base + rel_off, sz, 0)
    out.extend(blob)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"Wrote {out_path} ({len(out)/(1024*1024):.2f} MiB, {len(entries)} textures)")


def verify_pkui(path: Path) -> None:
    data = path.read_bytes()
    assert len(data) >= 16
    magic, ver, count, _ = struct.unpack_from(HEADER_FMT, data, 0)
    assert magic == b"PKUI" and ver == 1 and count > 0
    for i in range(count):
        tid, w, h, off, sz, _ = struct.unpack_from(ENTRY_FMT, data, 16 + i * 24)
        assert w > 0 and h > 0 and sz == w * h * 4
        assert off % 512 == 0 and off + sz <= len(data)
    print(f"VERIFY OK: {path.name} ({len(data)/(1024*1024):.2f} MiB, {count} UI textures)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Pack PEAK UI/splash textures into PKUI v1")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_ui(args.out)
    if args.verify:
        verify_pkui(args.out)


if __name__ == "__main__":
    main()
