#!/usr/bin/env python3
"""Read-only PEAK UI & Font packer -> PKUI v2 binary for Switch (deko3d).

Extracts PEAK's official splash/title textures AND bakes PEAK's actual
Pangolin-Regular TrueType font (from sharedassets0.assets) into a smooth
512x512 anti-aliased RGBA8 proportional font atlas with exact glyph metrics.
Reads PEAK_Data strictly read-only; outputs to gitignored scratch/packed/ui.pkui.
"""

from __future__ import annotations

import argparse
import io
import struct
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont
import UnityPy

PEAK_DATA = Path("/mnt/sda1/SteamLibrary/steamapps/common/PEAK/PEAK_Data")

HEADER_FMT = "<4s3I"      # 16 bytes: magic, version=2, tex_count, glyph_count
ENTRY_FMT = "<6I"        # 24 bytes: id, w, h, data_off, data_size, pad
GLYPH_FMT = "<9f"        # 36 bytes: u0, v0, u1, v1, w, h, xoff, yoff, xadv

assert struct.calcsize(HEADER_FMT) == 16
assert struct.calcsize(ENTRY_FMT) == 24
assert struct.calcsize(GLYPH_FMT) == 36

TEX_ID_FONT = 8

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
    (9, "resources.assets",     "UI_Banner", 256, 256),
]


def pad_bytes(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def bake_pangolin_font(env_shared0: object, font_px: int = 36) -> tuple[bytes, int, int, list[tuple[float, ...]]]:
    """Extract Pangolin-Regular TTF from sharedassets0.assets and bake a 512x512 RGBA8 atlas."""
    ttf_bytes: bytes | None = None
    for obj in env_shared0.objects:
        if obj.type.name == "Font":
            tt = obj.read_typetree()
            if tt.get("m_Name") == "Pangolin-Regular":
                ttf_bytes = bytes(tt.get("m_FontData") or b"")
                break
    if not ttf_bytes:
        raise RuntimeError("Pangolin-Regular Font not found in sharedassets0.assets")

    font = ImageFont.truetype(io.BytesIO(ttf_bytes), font_px)
    atlas_w, atlas_h = 512, 512
    # White RGB + alpha from rendered anti-aliased grayscale mask
    mask = Image.new("L", (atlas_w, atlas_h), 0)
    draw = ImageDraw.Draw(mask)

    ascent, _ = font.getmetrics()
    pad = 3
    cur_x, cur_y, row_h = pad, pad, 0
    glyphs: list[tuple[float, ...]] = []

    for code in range(32, 127):
        ch = chr(code)
        adv = float(font.getlength(ch))
        bbox = font.getbbox(ch)
        if not bbox or ch == " ":
            glyphs.append((0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, adv / font_px))
            continue
        x0, y0, x1, y1 = bbox
        gw, gh = x1 - x0, y1 - y0
        if gw <= 0 or gh <= 0:
            glyphs.append((0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, adv / font_px))
            continue
        if cur_x + gw + pad > atlas_w:
            cur_x = pad
            cur_y += row_h + pad
            row_h = 0
        if cur_y + gh + pad > atlas_h:
            raise RuntimeError("Font atlas overflow; reduce font_px")

        draw.text((cur_x - x0, cur_y - y0), ch, fill=255, font=font)
        u0 = cur_x / atlas_w
        v0 = cur_y / atlas_h
        u1 = (cur_x + gw) / atlas_w
        v1 = (cur_y + gh) / atlas_h
        # Store metrics normalized by font_px so C++ draws at any pixel height cleanly
        glyphs.append((
            u0, v0, u1, v1,
            gw / font_px, gh / font_px,
            x0 / font_px, y0 / font_px,
            adv / font_px,
        ))
        cur_x += gw + pad
        row_h = max(row_h, gh)

    # Convert L mask -> RGBA8 with pure white RGB so vertex tint controls text color cleanly
    white = Image.new("L", (atlas_w, atlas_h), 255)
    rgba = Image.merge("RGBA", (white, white, white, mask))
    return rgba.tobytes(), atlas_w, atlas_h, glyphs


def pack_ui(out_path: Path) -> None:
    needed_files = sorted({src for _, src, _, _, _ in UI_MANIFEST} | {"sharedassets0.assets"})
    envs = {fn: UnityPy.load(str(PEAK_DATA / fn)) for fn in needed_files}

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
        w, h = img.size
        raw = img.tobytes()
        pad_bytes(blob, 512)
        off = len(blob)
        blob.extend(raw)
        entries.append((tex_id, w, h, off, len(raw)))
        print(f"  packed id={tex_id} {name}: {w}x{h} ({len(raw)/1024:.1f} KiB)")

    # Bake real Pangolin-Regular TTF font atlas into id=8
    font_raw, fw, fh, glyphs = bake_pangolin_font(envs["sharedassets0.assets"], font_px=36)
    pad_bytes(blob, 512)
    font_off = len(blob)
    blob.extend(font_raw)
    entries.append((TEX_ID_FONT, fw, fh, font_off, len(font_raw)))
    print(f"  packed id={TEX_ID_FONT} Pangolin-Regular TTF atlas: {fw}x{fh} ({len(font_raw)/1024:.1f} KiB, {len(glyphs)} glyphs)")

    header_and_tables = 16 + len(entries) * 24 + len(glyphs) * 36
    data_base = (header_and_tables + 511) & ~511

    out = bytearray(data_base)
    struct.pack_into(HEADER_FMT, out, 0, b"PKUI", 2, len(entries), len(glyphs))
    pos = 16
    for tex_id, w, h, rel_off, sz in entries:
        struct.pack_into(ENTRY_FMT, out, pos, tex_id, w, h, data_base + rel_off, sz, 0)
        pos += 24
    for g in glyphs:
        struct.pack_into(GLYPH_FMT, out, pos, *g)
        pos += 36
    out.extend(blob)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"Wrote {out_path} ({len(out)/(1024*1024):.2f} MiB, {len(entries)} textures, {len(glyphs)} font glyphs)")


def verify_pkui(path: Path) -> None:
    data = path.read_bytes()
    assert len(data) >= 16
    magic, ver, count, gcount = struct.unpack_from(HEADER_FMT, data, 0)
    assert magic == b"PKUI" and ver == 2 and count > 0 and gcount == 95
    for i in range(count):
        tid, w, h, off, sz, _ = struct.unpack_from(ENTRY_FMT, data, 16 + i * 24)
        assert w > 0 and h > 0 and sz == w * h * 4
        assert off % 512 == 0 and off + sz <= len(data)
    print(f"VERIFY OK: {path.name} ({len(data)/(1024*1024):.2f} MiB, {count} UI textures, {gcount} glyphs)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Pack PEAK UI textures & Pangolin TTF font into PKUI v2")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_ui(args.out)
    if args.verify:
        verify_pkui(args.out)


if __name__ == "__main__":
    main()
