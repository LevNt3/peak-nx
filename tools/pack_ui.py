#!/usr/bin/env python3
"""Data-driven Unity Canvas/uGUI + DarumaDropOne SDF font exporter -> PKUI v3.

Reads PEAK_Data strictly read-only using UnityPy + TypeTreeGeneratorAPI to
export PEAK's real Unity RectTransform hierarchies, Sprites (with 9-slice borders),
Image colors/rotations, TextMeshProUGUI text/colors/alignments, English
Localized_Text strings, and the real DarumaDropOne-Regular SDF font atlas.
"""

from __future__ import annotations

import argparse
import csv
import io
import math
import re
import struct
import unicodedata
from pathlib import Path
from typing import Any

from PIL import Image
import UnityPy
from UnityPy.helpers.TypeTreeGenerator import TypeTreeGenerator
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()

HEADER_FMT = "<4s9I2f"   # 48 bytes
GLYPH_FMT  = "<9f"       # 36 bytes
SPRITE_FMT = "<4I5f3I"   # 48 bytes
PAGE_FMT   = "<4I"       # 16 bytes
NODE_FMT   = "<3Ii3I12fI" # 80 bytes

assert struct.calcsize(HEADER_FMT) == 48
assert struct.calcsize(GLYPH_FMT) == 36
assert struct.calcsize(SPRITE_FMT) == 48
assert struct.calcsize(PAGE_FMT) == 16
assert struct.calcsize(NODE_FMT) == 80

REF_W, REF_H = 1920.0, 1080.0
SCR_W, SCR_H = 1280.0, 720.0
SCALE_X = SCR_W / REF_W
SCALE_Y = SCR_H / REF_H

# Mirror pkui_format.h enums
PAGE_PRETITLE = 0
PAGE_FIRST_TIME = 1
PAGE_TITLE_MAIN = 2
PAGE_SETTINGS = 3
PAGE_BOARDING_PASS = 4
PAGE_STAMINA_HUD = 5

KIND_IMAGE = 0
KIND_TEXT = 1

FLAG_HIDDEN = 1
FLAG_PRESERVE_ASPECT = 2
FLAG_WORD_WRAP = 4
FLAG_SDF_CUTOUT = 8
FLAG_MASK_WRITE = 16
FLAG_MASK_TEST = 32

TAG_NONE = 0
TAG_PRE_UNITY = 1
TAG_PRE_LANDFALL = 2
TAG_PRE_AGGRO = 3
TAG_PRE_COMBINED = 4
TAG_PRE_STAR = 5
TAG_PRE_DAP = 6
TAG_TITLE_VERSION = 10
TAG_TITLE_TIMER = 11
TAG_TITLE_DEVMESSAGE = 12
TAG_BP_ASCENT_TITLE = 20
TAG_BP_ASCENT_DESC = 21
TAG_BP_REWARD_GROUP = 22
TAG_BP_CUSTOM_BTN = 23
TAG_BP_SCOUT2 = 24
TAG_BP_SCOUT3 = 25
TAG_BP_SCOUT4 = 26
TAG_BP_START_BTN = 27
TAG_STAMINA_FILL = 30
TAG_ICON_OUTLINE = 40
TAG_ICON_INJURY = 41
TAG_ICON_HUNGER = 42
TAG_ICON_COLD = 43
TAG_ICON_WEIGHT = 44
TAG_ICON_TRAILMIX = 45
TAG_ICON_GRANOLA = 46
TAG_ICON_MARSHMALLOW = 47
TAG_ICON_COCONUT = 48
TAG_ICON_BANDAGE = 49
TAG_ICON_MEDKIT = 50
TAG_ICON_ENERGYDRINK = 51
TAG_ICON_PITON = 52
TAG_ICON_FLARE = 53
TAG_ICON_LANTERN = 54
TAG_ICON_BERRY = 55
TAG_ICON_POISON = 56
TAG_ICON_HEAT = 57
TAG_ICON_BACKPACK = 58
TAG_ICON_ANTIDOTE = 59
TAG_ICON_CUREALL = 60
TAG_ICON_SPORTSDRINK = 61

GROUP_NONE = 0
GROUP_TITLE_HOST = 1
GROUP_TITLE_JOIN = 2
GROUP_TITLE_SOLO = 3
GROUP_TITLE_SETTINGS = 4
GROUP_TITLE_CREDITS = 5
GROUP_TITLE_DISCORD = 6
GROUP_TITLE_QUIT = 7
GROUP_TITLE_CONTINUE = 8
GROUP_SETUP_CONTINUE = 9
GROUP_SETTINGS_BACK = 10
GROUP_BP_START = 11
GROUP_BP_INC = 12
GROUP_BP_DEC = 13
GROUP_BP_CLOSE = 14

RICH_TAG_RE = re.compile(r"<[^>]+>")


def pad_bytes(buf: bytearray, align: int) -> None:
    rem = len(buf) % align
    if rem:
        buf.extend(b"\x00" * (align - rem))


def load_english_localization(env_res: Any) -> dict[str, str]:
    loc: dict[str, str] = {}
    for o in env_res.objects:
        if o.type.name == "TextAsset":
            tt = o.read_typetree()
            if tt.get("m_Name") == "Localized_Text":
                text = str(tt.get("m_Script", ""))
                reader = csv.reader(io.StringIO(text))
                header = next(reader, None)
                if not header:
                    break
                for row in reader:
                    if len(row) >= 2 and row[0].strip():
                        loc[row[0].strip()] = row[1]
                break
    return loc


def extract_daruma_sdf(env_s0: Any, obj_map: dict[tuple[str, int], Any], ext_map: dict[str, str]) -> tuple[bytes, int, int, float, float, list[tuple[float, ...]]]:
    """Extract PEAK's real DarumaDropOne-Regular SDF font atlas + glyph metrics."""
    def resolve(ref: Any, sf: Any) -> Any:
        if not isinstance(ref, dict): return None
        pid = int(ref.get("m_PathID", 0) or 0)
        if not pid: return None
        fid = int(ref.get("m_FileID", 0) or 0)
        if fid == 0: return obj_map.get((sf.name, pid))
        exts = getattr(sf, "externals", None) or []
        if 0 <= fid - 1 < len(exts):
            p = str(getattr(exts[fid - 1], "path", "") or getattr(exts[fid - 1], "name", ""))
            return obj_map.get((ext_map.get(Path(p).name.lower(), Path(p).name), pid))
        return None

    font_tt = None
    font_sf = None
    for o in env_s0.objects:
        if o.type.name == "MonoBehaviour":
            try:
                tt = o.read_typetree()
            except Exception:
                continue
            if "m_GlyphTable" in tt and "DarumaDropOne" in str(tt.get("m_Name", "")):
                font_tt = tt
                font_sf = o.assets_file
                break
    if font_tt is None:
        raise RuntimeError("DarumaDropOne-Regular SDF MonoBehaviour not found")

    atlas_obj = None
    for ref in (font_tt.get("m_AtlasTextures") or []):
        atlas_obj = resolve(ref, font_sf)
        if atlas_obj is not None:
            break
    if atlas_obj is None:
        for o in env_s0.objects:
            if o.type.name == "Texture2D" and "DarumaDropOne" in str(o.read_typetree().get("m_Name", "")):
                atlas_obj = o
                break
    if atlas_obj is None:
        raise RuntimeError("DarumaDropOne-Regular SDF Atlas texture not found")

    # Decode Alpha8 SDF atlas via PIL (top-down!), downscale to 512x512 RGBA8 (white RGB + SDF in A)
    src_w = int(font_tt.get("m_AtlasWidth", 1024))
    src_h = int(font_tt.get("m_AtlasHeight", 1024))
    atlas_img = atlas_obj.read().image
    if atlas_img.mode == "RGBA":
        alpha_ch = atlas_img.getchannel("A")
    else:
        alpha_ch = atlas_img.convert("L")
    dst_w, dst_h = 512, 512
    alpha_small = alpha_ch.resize((dst_w, dst_h), Image.Resampling.BILINEAR)
    white = Image.new("L", (dst_w, dst_h), 255)
    rgba = Image.merge("RGBA", (white, white, white, alpha_small))

    fi = font_tt.get("m_FaceInfo") or {}
    pt_size = float(fi.get("m_PointSize", 34.0) or 34.0)
    ascent = float(fi.get("m_AscentLine", 34.0)) / pt_size
    line_h = float(fi.get("m_LineHeight", 40.0)) / pt_size
    sdf_pad = 6.0  # out of m_AtlasPadding=15, gives crisp anti-aliased edge without bleeding

    gmap = {int(g["m_Index"]): g for g in (font_tt.get("m_GlyphTable") or [])}
    cmap = {int(c["m_Unicode"]): int(c["m_GlyphIndex"]) for c in (font_tt.get("m_CharacterTable") or [])}

    glyphs: list[tuple[float, ...]] = []
    for code in range(32, 127):
        gidx = cmap.get(code)
        if gidx is None and 97 <= code <= 122:
            gidx = cmap.get(code - 32)  # fallback lowercase -> uppercase if missing
        g = gmap.get(gidx) if gidx is not None else None
        if g is None:
            glyphs.append((0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.35))
            continue
        m = g.get("m_Metrics") or {}
        r = g.get("m_GlyphRect") or {}
        gw = float(r.get("m_Width", 0))
        gh = float(r.get("m_Height", 0))
        gx = float(r.get("m_X", 0))
        gy = float(r.get("m_Y", 0))
        adv = float(m.get("m_HorizontalAdvance", 0.0)) / pt_size
        if gw <= 0 or gh <= 0:
            glyphs.append((0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, adv))
            continue
        # m_GlyphRect.m_Y is bottom-up in Unity; convert to top-down UV
        x0 = max(0.0, gx - sdf_pad)
        x1 = min(float(src_w), gx + gw + sdf_pad)
        y0_bot = max(0.0, gy - sdf_pad)
        y1_bot = min(float(src_h), gy + gh + sdf_pad)
        u0 = x0 / src_w
        u1 = x1 / src_w
        v0 = 1.0 - (y1_bot / src_h)  # top edge
        v1 = 1.0 - (y0_bot / src_h)  # bottom edge

        pad_l = gx - x0
        pad_t = y1_bot - (gy + gh)
        out_w = (x1 - x0) / pt_size
        out_h = (y1_bot - y0_bot) / pt_size
        bx = (float(m.get("m_HorizontalBearingX", 0.0)) - pad_l) / pt_size
        by = (float(m.get("m_HorizontalBearingY", 0.0)) + pad_t) / pt_size
        glyphs.append((u0, v0, u1, v1, out_w, out_h, bx, by, adv))

    return rgba.tobytes(), dst_w, dst_h, ascent, line_h, glyphs


def mat2d_mul(a: tuple[float, ...], b: tuple[float, ...]) -> tuple[float, ...]:
    """2D affine matrix (m00, m01, tx, m10, m11, ty) multiply a * b."""
    return (
        a[0] * b[0] + a[1] * b[3],
        a[0] * b[1] + a[1] * b[4],
        a[0] * b[2] + a[1] * b[5] + a[2],
        a[3] * b[0] + a[4] * b[3],
        a[3] * b[1] + a[4] * b[4],
        a[3] * b[2] + a[4] * b[5] + a[5],
    )


def mat2d_pt(m: tuple[float, ...], x: float, y: float) -> tuple[float, float]:
    return (m[0] * x + m[1] * y + m[2], m[3] * x + m[4] * y + m[5])


def quat_scale_2d(lr: dict[str, Any], ls: dict[str, Any], tx: float, ty: float) -> tuple[float, ...]:
    qx = float(lr.get("x", 0.0))
    qy = float(lr.get("y", 0.0))
    qz = float(lr.get("z", 0.0))
    qw = float(lr.get("w", 1.0))
    sx = float(ls.get("x", 1.0))
    sy = float(ls.get("y", 1.0))
    # Upper-left 2x2 of 3D quaternion rotation matrix * scale (handles Z rotation AND 180-deg X/Y flips)
    r00 = (1.0 - 2.0 * (qy * qy + qz * qz)) * sx
    r01 = (2.0 * (qx * qy - qw * qz)) * sy
    r10 = (2.0 * (qx * qy + qw * qz)) * sx
    r11 = (1.0 - 2.0 * (qx * qx + qz * qz)) * sy
    return (r00, r01, tx, r10, r11, ty)


class SceneUIExtractor:
    def __init__(self, env: Any, obj_map: dict[tuple[str, int], Any], ext_map: dict[str, str], loc_en: dict[str, str]):
        self.env = env
        self.obj_map = obj_map
        self.ext_map = ext_map
        self.loc_en = loc_en

        self.gos: dict[int, tuple[str, bool]] = {}
        self.rts: dict[int, tuple[int, int, list[int], dict[str, Any]]] = {}
        self.go_to_rt: dict[int, int] = {}
        self.imgs: dict[int, tuple[Any, dict[str, Any], Any]] = {}   # gpid -> (sprite_obj, tt, assets_file)
        self.tmps: dict[int, dict[str, Any]] = {}
        self.loc_keys: dict[int, str] = {}
        self.hlayouts: dict[int, dict[str, Any]] = {}
        self.vlayouts: dict[int, dict[str, Any]] = {}
        self.masks: set[int] = set()

        for o in env.objects:
            t = o.type.name
            if t == "GameObject":
                tt = o.read_typetree()
                self.gos[o.path_id] = (str(tt.get("m_Name", "")), bool(tt.get("m_IsActive", True)))
            elif t == "RectTransform":
                tt = o.read_typetree()
                gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
                fp = int((tt.get("m_Father") or {}).get("m_PathID", 0) or 0)
                kids = [int(c.get("m_PathID", 0) or 0) for c in (tt.get("m_Children") or [])]
                self.rts[o.path_id] = (gp, fp, kids, tt)
                self.go_to_rt[gp] = o.path_id
            elif t == "MonoBehaviour":
                try:
                    tt = o.read_typetree()
                except Exception:
                    continue
                gp = int((tt.get("m_GameObject") or {}).get("m_PathID", 0) or 0)
                if not gp:
                    continue
                if "m_Sprite" in tt and "m_Color" in tt:
                    if bool(tt.get("m_Enabled", True)):
                        sp = self.resolve(tt.get("m_Sprite"), o.assets_file)
                        self.imgs[gp] = (sp, tt, o.assets_file)
                elif "m_text" in tt and "m_fontSize" in tt:
                    if bool(tt.get("m_Enabled", True)):
                        self.tmps[gp] = tt
                elif "index" in tt and isinstance(tt.get("index"), str) and tt.get("index"):
                    self.loc_keys[gp] = str(tt["index"])
                elif "m_Spacing" in tt and "m_Padding" in tt and "m_ChildAlignment" in tt:
                    # HorizontalLayoutGroup / VerticalLayoutGroup (e.g. ScoutHiker icons row)
                    self.hlayouts[gp] = tt
                elif "m_ShowMaskGraphic" in tt:
                    if bool(tt.get("m_Enabled", True)):
                        self.masks.add(gp)

    def resolve(self, ref: Any, sf: Any) -> Any:
        if not isinstance(ref, dict): return None
        pid = int(ref.get("m_PathID", 0) or 0)
        if not pid: return None
        fid = int(ref.get("m_FileID", 0) or 0)
        if fid == 0: return self.obj_map.get((sf.name, pid))
        exts = getattr(sf, "externals", None) or []
        if 0 <= fid - 1 < len(exts):
            p = str(getattr(exts[fid - 1], "path", "") or getattr(exts[fid - 1], "name", ""))
            return self.obj_map.get((self.ext_map.get(Path(p).name.lower(), Path(p).name), pid))
        return None

    def find_rt_by_name(self, name: str, parent_hint: str | None = None) -> int | None:
        for rp, (gp, fp, _, _) in self.rts.items():
            nm, _ = self.gos.get(gp, ("", False))
            if nm != name:
                continue
            if parent_hint is not None:
                pnm = self.gos.get(self.rts[fp][0], ("", False))[0] if fp in self.rts else ""
                if pnm != parent_hint:
                    continue
            return rp
        return None

    def compute_node_rect(self, rt: dict[str, Any], pw: float, ph: float, ppivx: float, ppivy: float) -> tuple[float, float, float, float, tuple[float, ...]]:
        am = rt.get("m_AnchorMin") or {}
        ax = rt.get("m_AnchorMax") or {}
        ap = rt.get("m_AnchoredPosition") or {}
        sd = rt.get("m_SizeDelta") or {}
        pv = rt.get("m_Pivot") or {}
        lr = rt.get("m_LocalRotation") or {}
        ls = rt.get("m_LocalScale") or {}

        amin_x, amin_y = float(am.get("x", 0.5)), float(am.get("y", 0.5))
        amax_x, amax_y = float(ax.get("x", 0.5)), float(ax.get("y", 0.5))
        ap_x, ap_y = float(ap.get("x", 0.0)), float(ap.get("y", 0.0))
        sd_x, sd_y = float(sd.get("x", 0.0)), float(sd.get("y", 0.0))
        pv_x, pv_y = float(pv.get("x", 0.5)), float(pv.get("y", 0.5))

        px_min = -ppivx * pw
        py_min = -ppivy * ph
        ax0 = px_min + amin_x * pw
        ax1 = px_min + amax_x * pw
        ay0 = py_min + amin_y * ph
        ay1 = py_min + amax_y * ph

        cw = (ax1 - ax0) + sd_x
        ch = (ay1 - ay0) + sd_y
        tx = ax0 + (ax1 - ax0) * pv_x + ap_x
        ty = ay0 + (ay1 - ay0) * pv_y + ap_y
        mloc = quat_scale_2d(lr, ls, tx, ty)
        return cw, ch, pv_x, pv_y, mloc


def pack_ui(out_path: Path) -> None:
    gen = TypeTreeGenerator("6000.3.15f1")
    gen.load_local_game(str(PEAK_DATA.parent))

    needed = ("level0", "level1", "level3", "sharedassets0.assets", "sharedassets1.assets",
              "sharedassets3.assets", "resources.assets", "globalgamemanagers.assets")
    envs: dict[str, Any] = {}
    obj_map: dict[tuple[str, int], Any] = {}
    ext_map: dict[str, str] = {}
    for fn in needed:
        e = UnityPy.load(str(PEAK_DATA / fn))
        e.typetree_generator = gen
        envs[fn] = e
        for o in e.objects:
            n = o.assets_file.name
            obj_map[(n, o.path_id)] = o
            ext_map[n.lower()] = n

    loc_en = load_english_localization(envs["resources.assets"])
    print(f"Loaded {len(loc_en)} English localized strings from Localized_Text")

    # Extract DarumaDropOne-Regular SDF font
    font_raw, fw, fh, font_ascent, font_line_h, glyphs = extract_daruma_sdf(envs["sharedassets0.assets"], obj_map, ext_map)
    print(f"Extracted DarumaDropOne-Regular SDF atlas: {fw}x{fh} ({len(font_raw)/1024:.1f} KiB, {len(glyphs)} glyphs)")

    # Sprite table deduplication
    sprite_map: dict[tuple[str, int], int] = {}
    sprites: list[tuple[int, int, int, int, tuple[float, float, float, float], float]] = []
    sprite_blob = bytearray()

    def get_or_pack_sprite(sp_obj: Any) -> int:
        if sp_obj is None or sp_obj.type.name != "Sprite":
            return -1
        key = (sp_obj.assets_file.name, sp_obj.path_id)
        if key in sprite_map:
            return sprite_map[key]
        tt = sp_obj.read_typetree()
        sname = str(tt.get("m_Name", ""))
        b = tt.get("m_Border") or {}
        border = (float(b.get("x", 0.0)), float(b.get("y", 0.0)), float(b.get("z", 0.0)), float(b.get("w", 0.0)))
        ppu = float(tt.get("m_PixelsToUnits", 100.0) or 100.0)
        try:
            img = sp_obj.read().image.convert("RGBA")
        except Exception:
            sprite_map[key] = -1
            return -1
        # Restore tight-packed Unity Sprite transparent margin from m_Rect + textureRectOffset
        r = tt.get("m_Rect") or {}
        rw = int(round(float(r.get("width", 0.0) or 0.0)))
        rh = int(round(float(r.get("height", 0.0) or 0.0)))
        rd = tt.get("m_RD") or {}
        off = rd.get("textureRectOffset") or {}
        ox = int(round(float(off.get("x", 0.0) or 0.0)))
        oy = int(round(float(off.get("y", 0.0) or 0.0)))
        if sname != "DottedLine" and (rw > img.width + 1 or rh > img.height + 1):
            cw = max(rw, img.width)
            ch = max(rh, img.height)
            canvas = Image.new("RGBA", (cw, ch), (0, 0, 0, 0))
            px = max(0, min(cw - img.width, ox))
            py = max(0, min(ch - img.height, ch - oy - img.height))
            canvas.paste(img, (px, py))
            img = canvas
        orig_w, orig_h = img.size
        max_dim = 512 if sname in ("Logo", "Logo_Blurred", "Logo@4x 1", "LandCrab", "rgb_landfall_monocrome_white_transparent_T", "White_Vertical3x") else 256
        scale = 1.0
        if max(orig_w, orig_h) > max_dim:
            scale = max_dim / max(orig_w, orig_h)
            nw = max(1, int(round(orig_w * scale)))
            nh = max(1, int(round(orig_h * scale)))
            img = img.resize((nw, nh), Image.Resampling.LANCZOS)
            border = (border[0] * scale, border[1] * scale, border[2] * scale, border[3] * scale)
            ppu *= scale
        w, h = img.size
        raw = img.tobytes()
        pad_bytes(sprite_blob, 512)
        off = len(sprite_blob)
        sprite_blob.extend(raw)
        sid = len(sprites)
        sprite_map[key] = sid
        sprites.append((w, h, off, len(raw), border, ppu))
        print(f"  sprite[{sid:2d}] {sname}: {w}x{h} border={[round(x,1) for x in border]} ppu={ppu:.1f}")
        return sid

    def get_or_pack_tex2d(tex_obj: Any, max_dim: int = 128) -> int:
        if tex_obj is None or tex_obj.type.name != "Texture2D":
            return -1
        key = (tex_obj.assets_file.name, tex_obj.path_id)
        if key in sprite_map:
            return sprite_map[key]
        tt = tex_obj.read_typetree()
        sname = str(tt.get("m_Name", ""))
        try:
            img = tex_obj.read().image.convert("RGBA")
        except Exception:
            sprite_map[key] = -1
            return -1
        if max(img.size) > max_dim:
            img.thumbnail((max_dim, max_dim), Image.Resampling.LANCZOS)
        w, h = img.size
        raw = img.tobytes()
        pad_bytes(sprite_blob, 512)
        off = len(sprite_blob)
        sprite_blob.extend(raw)
        sid = len(sprites)
        sprite_map[key] = sid
        sprites.append((w, h, off, len(raw), (0.0, 0.0, 0.0, 0.0), 100.0))
        print(f"  icon  [{sid:2d}] {sname}: {w}x{h}")
        return sid

    # String table
    str_blob = bytearray(b"\x00")
    str_cache: dict[str, int] = {"": 0}
    def intern_str(s: str) -> int:
        if s in str_cache:
            return str_cache[s]
        off = len(str_blob)
        str_blob.extend(s.encode("utf-8", "ignore") + b"\x00")
        str_cache[s] = off
        return off

    all_nodes: list[tuple[Any, ...]] = []
    pages: list[tuple[int, int, int]] = []

    def emit_node(kind: int, tag: int, group_id: int, sprite_id: int, img_type: int, align: int,
                  text: str, font_size_ref: float, color: tuple[float, float, float, float],
                  mworld: tuple[float, ...], cw: float, ch: float, pv_x: float, pv_y: float,
                  ppu_mul: float, flags: int) -> None:
        # Local corners in Unity Y-up space:
        # Top-Left: (-pv_x*cw, (1-pv_y)*ch)
        # Top-Right: ((1-pv_x)*cw, (1-pv_y)*ch)
        # Bottom-Left: (-pv_x*cw, -pv_y*ch)
        tl = mat2d_pt(mworld, -pv_x * cw, (1.0 - pv_y) * ch)
        tr = mat2d_pt(mworld, (1.0 - pv_x) * cw, (1.0 - pv_y) * ch)
        bl = mat2d_pt(mworld, -pv_x * cw, -pv_y * ch)

        # Convert Unity (1920x1080 Y-up) -> Screen (1280x720 Y-down)
        ox, oy = tl[0] * SCALE_X, (REF_H - tl[1]) * SCALE_Y
        trx, try_ = tr[0] * SCALE_X, (REF_H - tr[1]) * SCALE_Y
        blx, bly = bl[0] * SCALE_X, (REF_H - bl[1]) * SCALE_Y
        ax_x, ax_y = trx - ox, try_ - oy
        ay_x, ay_y = blx - ox, bly - oy

        all_nodes.append((
            kind, tag, group_id, sprite_id, img_type, align, intern_str(text),
            font_size_ref * SCALE_Y,
            color[0], color[1], color[2], color[3],
            ox, oy, ax_x, ax_y, ay_x, ay_y,
            ppu_mul / SCALE_Y, flags,
        ))

    def walk_unity_tree(ext: SceneUIExtractor, rt_pid: int,
                        pw: float, ph: float, ppivx: float, ppivy: float,
                        parent_mat: tuple[float, ...],
                        group_id: int, path_prefix: str,
                        include_inactive_names: set[str],
                        skip_names: set[str],
                        tag_fn: Any, group_fn: Any,
                        force_active_root: bool = False,
                        in_mask: bool = False) -> None:
        gp, fp, kids, rt = ext.rts[rt_pid]
        nm, act = ext.gos.get(gp, ("", True))
        if nm in skip_names:
            return
        if not act and not force_active_root and nm not in include_inactive_names:
            return

        cw, ch, pv_x, pv_y, mloc = ext.compute_node_rect(rt, pw, ph, ppivx, ppivy)
        # Unity ContentSizeFitter expands DevMessage/Text (TMP) height to fit multi-line note
        if nm == "Text (TMP)" and "DevMessage" in path_prefix and abs(ch) < 1.0:
            ch = 118.0
        mworld = mat2d_mul(parent_mat, mloc)
        cur_path = f"{path_prefix}/{nm}" if path_prefix else nm
        cur_group = group_fn(nm, cur_path, group_id)
        cur_tag = tag_fn(nm, cur_path)
        is_mask_node = (gp in ext.masks)

        # Emit Image if present
        if gp in ext.imgs:
            sp_obj, itt, _ = ext.imgs[gp]
            col_d = itt.get("m_Color") or {}
            col = (float(col_d.get("r", 1.0)), float(col_d.get("g", 1.0)),
                   float(col_d.get("b", 1.0)), float(col_d.get("a", 1.0)))
            if col[3] > 0.005 or cur_tag != TAG_NONE:
                sid = get_or_pack_sprite(sp_obj)
                sname = str(sp_obj.read_typetree().get("m_Name", "")) if (sp_obj is not None and sp_obj.type.name == "Sprite") else ""
                itype = int(itt.get("m_Type", 0) or 0)
                ppu_mul = float(itt.get("m_PixelsPerUnitMultiplier", 1.0) or 1.0)
                flags = 0
                if not act and not force_active_root:
                    flags |= FLAG_HIDDEN
                if bool(itt.get("m_PreserveAspect", False)):
                    flags |= FLAG_PRESERVE_ASPECT
                # Scouts/UI SDF-cutout sprites (UI_Blur*, UI_Banner) get razor-sharp alpha cutoff, except soft Shadows
                if nm != "Shadow" and (sname.startswith("UI_Blur") or sname == "UI_Banner"):
                    flags |= FLAG_SDF_CUTOUT
                if is_mask_node:
                    flags |= FLAG_MASK_WRITE
                elif in_mask:
                    flags |= FLAG_MASK_TEST
                emit_node(KIND_IMAGE, cur_tag, cur_group, sid, itype, 0, "", 0.0, col,
                          mworld, cw, ch, pv_x, pv_y, ppu_mul, flags)

        # Emit TextMeshProUGUI if present
        if gp in ext.tmps:
            ttt = ext.tmps[gp]
            col_d = ttt.get("m_fontColor") or {}
            col = (float(col_d.get("r", 1.0)), float(col_d.get("g", 1.0)),
                   float(col_d.get("b", 1.0)), float(col_d.get("a", 1.0)))
            if col[3] > 0.005 or cur_tag != TAG_NONE:
                raw_txt = str(ttt.get("m_text", "") or "")
                lkey = ext.loc_keys.get(gp)
                if lkey and lkey in ext.loc_en:
                    raw_txt = ext.loc_en[lkey]
                clean_txt = RICH_TAG_RE.sub("", raw_txt).strip()
                # Normalize accented characters (e.g. French 'CRÉDITS' -> 'CREDITS') to clean ASCII
                clean_txt = unicodedata.normalize("NFKD", clean_txt).encode("ascii", "ignore").decode("ascii")
                fsz = float(ttt.get("m_fontSize", 24.0) or 24.0)
                align = int(ttt.get("m_HorizontalAlignment", 2) or 2)
                flags = 0
                if not act and not force_active_root:
                    flags |= FLAG_HIDDEN
                if bool(ttt.get("m_enableWordWrapping", True)):
                    flags |= FLAG_WORD_WRAP
                if in_mask:
                    flags |= FLAG_MASK_TEST
                emit_node(KIND_TEXT, cur_tag, cur_group, -1, 0, align, clean_txt, fsz, col,
                          mworld, cw, ch, pv_x, pv_y, 1.0, flags)

        child_in_mask = in_mask or is_mask_node

        # Handle HorizontalLayoutGroup on Icons (4 ScoutHikers) and BoardingPass/Scouts (centered single solo scout)
        if gp in ext.hlayouts and nm in ("Icons", "Scouts"):
            hl = ext.hlayouts[gp]
            spacing = float(hl.get("m_Spacing", -4.0) or 0.0)
            active_kids = [k for k in kids if k in ext.rts and ext.gos.get(ext.rts[k][0], ("", False))[1]
                           and ext.rts[k][0] in ext.imgs]
            if nm == "Scouts" and active_kids:
                active_kids = active_kids[:1]  # offline solo: center single scout icon
            sizes = []
            for k in active_kids:
                krt = ext.rts[k][3]
                ksd = krt.get("m_SizeDelta") or {}
                sizes.append((float(ksd.get("x", 30.0)), float(ksd.get("y", 30.0))))
            total_w = sum(s[0] for s in sizes) + spacing * max(0, len(sizes) - 1)
            start_x = (0.5 - pv_x) * cw - total_w * 0.5
            cx_cur = start_x
            for k, (kw, kh) in zip(active_kids, sizes):
                kgp = ext.rts[k][0]
                km = mat2d_mul(mworld, (1.0, 0.0, cx_cur + kw * 0.5, 0.0, 1.0, (0.5 - pv_y) * ch))
                sp_obj, itt, _ = ext.imgs[kgp]
                col_d = itt.get("m_Color") or {}
                col = (float(col_d.get("r", 1.0)), float(col_d.get("g", 1.0)),
                       float(col_d.get("b", 1.0)), float(col_d.get("a", 1.0)))
                sid = get_or_pack_sprite(sp_obj)
                kflags = FLAG_MASK_TEST if child_in_mask else 0
                emit_node(KIND_IMAGE, TAG_NONE, cur_group, sid, int(itt.get("m_Type", 0) or 0),
                          0, "", 0.0, col, km, kw, kh, 0.5, 0.5, 1.0, kflags)
                cx_cur += kw + spacing
            return

        for k in kids:
            if k in ext.rts:
                walk_unity_tree(ext, k, cw, ch, pv_x, pv_y, mworld, cur_group, cur_path,
                                include_inactive_names, skip_names, tag_fn, group_fn, False, child_in_mask)

    canvas_mat = (1.0, 0.0, 0.0, 0.0, 1.0, 0.0)  # origin at bottom-left (0,0) of 1920x1080

    # ---------- PAGE 0: Pretitle (level0/Canvas) ----------
    ext0 = SceneUIExtractor(envs["level0"], obj_map, ext_map, loc_en)
    p0_start = len(all_nodes)
    c0_rt = ext0.find_rt_by_name("Canvas")
    if c0_rt is not None:
        _, _, c0_kids, _ = ext0.rts[c0_rt]
        def pre_tag(nm: str, path: str) -> int:
            if nm == "MadeWithUnity": return TAG_PRE_UNITY
            if nm == "Landfall": return TAG_PRE_LANDFALL
            if nm == "Aggro": return TAG_PRE_AGGRO
            if nm == "Combined": return TAG_PRE_COMBINED
            if nm == "Combined (1)": return TAG_PRE_STAR
            if nm == "Dap": return TAG_PRE_DAP
            return TAG_NONE
        for k in c0_kids:
            if k in ext0.rts:
                walk_unity_tree(ext0, k, REF_W, REF_H, 0.0, 0.0, canvas_mat, GROUP_NONE, "Pretitle",
                                include_inactive_names={"Combined", "Combined (1)"},
                                skip_names={"Fade", "Landfall (1)", "Image"},
                                tag_fn=pre_tag, group_fn=lambda n, p, g: g)
    pages.append((PAGE_PRETITLE, p0_start, len(all_nodes) - p0_start))

    # ---------- PAGE 1: FirstTimeSetupPage (level1) ----------
    ext1 = SceneUIExtractor(envs["level1"], obj_map, ext_map, loc_en)
    p1_start = len(all_nodes)
    ft_rt = ext1.find_rt_by_name("FirstTimeSetupPage")
    if ft_rt is not None:
        walk_unity_tree(ext1, ft_rt, REF_W, REF_H, 0.0, 0.0, canvas_mat, GROUP_NONE, "",
                        include_inactive_names=set(), skip_names={"SettingParent"},
                        tag_fn=lambda n, p: TAG_NONE,
                        group_fn=lambda n, p, g: GROUP_SETUP_CONTINUE if n == "ContinueButton" else g,
                        force_active_root=True)
    pages.append((PAGE_FIRST_TIME, p1_start, len(all_nodes) - p1_start))

    # ---------- PAGE 2: TitleMain (level1/Canvas/MainPage + Vignette) ----------
    p2_start = len(all_nodes)
    c1_rt = ext1.find_rt_by_name("Canvas")
    if c1_rt is not None:
        _, _, c1_kids, _ = ext1.rts[c1_rt]
        def title_group(nm: str, path: str, cur: int) -> int:
            m = {
                "Button_PlayWithFriends": GROUP_TITLE_HOST,
                "Button_JoinGame": GROUP_TITLE_JOIN,
                "Button_PlaySolo": GROUP_TITLE_SOLO,
                "Button_Settings": GROUP_TITLE_SETTINGS,
                "Button_Credits": GROUP_TITLE_CREDITS,
                "Button_Discord": GROUP_TITLE_DISCORD,
                "Button_Quit": GROUP_TITLE_QUIT,
                "Button_Continue": GROUP_TITLE_CONTINUE,
            }
            return m.get(nm, cur)
        def title_tag(nm: str, path: str) -> int:
            if nm == "Version": return TAG_TITLE_VERSION
            if nm == "Timer" and "NextLevelUI" in path: return TAG_TITLE_TIMER
            if nm == "MESSAGE" and "DevMessage" in path: return TAG_TITLE_DEVMESSAGE
            return TAG_NONE
        for k in c1_kids:
            if k not in ext1.rts:
                continue
            knm = ext1.gos.get(ext1.rts[k][0], ("", False))[0]
            if knm == "MainPage":
                walk_unity_tree(ext1, k, REF_W, REF_H, 0.0, 0.0, canvas_mat, GROUP_NONE, "",
                                include_inactive_names=set(),
                                skip_names={"OLDMENU", "Merch", "Shill", "Flash", "SFX Hover", "SFX Click", "Button_Continue"},
                                tag_fn=title_tag, group_fn=title_group)
    pages.append((PAGE_TITLE_MAIN, p2_start, len(all_nodes) - p2_start))

    # ---------- PAGE 3: SettingsPage (level1) ----------
    p3_start = len(all_nodes)
    sp_rt = ext1.find_rt_by_name("SettingsPage")
    if sp_rt is not None:
        walk_unity_tree(ext1, sp_rt, REF_W, REF_H, 0.0, 0.0, canvas_mat, GROUP_NONE, "",
                        include_inactive_names=set(),
                        skip_names={"Blocklist", "Content", "Flash"},
                        tag_fn=lambda n, p: TAG_NONE,
                        group_fn=lambda n, p, g: GROUP_SETTINGS_BACK if "LeaveGame" in n else g,
                        force_active_root=True)
    pages.append((PAGE_SETTINGS, p3_start, len(all_nodes) - p3_start))

    # ---------- PAGE 4: BoardingPass (level3) ----------
    ext3 = SceneUIExtractor(envs["level3"], obj_map, ext_map, loc_en)
    p4_start = len(all_nodes)
    bp_rt = ext3.find_rt_by_name("BoardingPass")
    if bp_rt is not None:
        def bp_group(nm: str, path: str, cur: int) -> int:
            if nm == "StartGameButton": return GROUP_BP_START
            if nm == "IncrementButton": return GROUP_BP_INC
            if nm == "DecrementButton": return GROUP_BP_DEC
            if nm == "CloseButton": return GROUP_BP_CLOSE
            return cur
        def bp_tag(nm: str, path: str) -> int:
            if nm == "Title" and "Ascent" in path: return TAG_BP_ASCENT_TITLE
            if nm == "Description" and "Ascent" in path: return TAG_BP_ASCENT_DESC
            if nm in ("PassengerName", "PlayerName"): return TAG_BP_REWARD_GROUP
            if nm == "Scout2": return TAG_BP_SCOUT2
            if nm == "Scout3": return TAG_BP_SCOUT3
            if nm == "Scout4": return TAG_BP_SCOUT4
            if nm == "StartGameButton": return TAG_BP_START_BTN
            return TAG_NONE
        walk_unity_tree(ext3, bp_rt, REF_W, REF_H, 0.0, 0.0, canvas_mat, GROUP_NONE, "",
                        include_inactive_names=set(),
                        skip_names={"SFX", "SFX_Hover", "CustomButton", "CUSTOM_OPTIONS_BUTTON", "Reward", "and all previous modifiers"},
                        tag_fn=bp_tag, group_fn=bp_group, force_active_root=True)
    pages.append((PAGE_BOARDING_PASS, p4_start, len(all_nodes) - p4_start))

    # ---------- PAGE 5: Stamina & Gameplay HUD Icons (real PEAK status + item icons!) ----------
    p5_start = len(all_nodes)
    sprite_by_name: dict[str, Any] = {}
    tex_by_name: dict[str, Any] = {}
    for fn_src in ("sharedassets3.assets", "resources.assets"):
        for o in envs[fn_src].objects:
            if o.type.name == "Sprite":
                nm = str(o.read_typetree().get("m_Name", ""))
                if nm and nm not in sprite_by_name:
                    sprite_by_name[nm] = o
            elif o.type.name == "Texture2D":
                nm = str(o.read_typetree().get("m_Name", ""))
                if nm and nm not in tex_by_name:
                    tex_by_name[nm] = o

    hud_sprite_specs = [
        (TAG_ICON_OUTLINE,     "Sprite",    "UI_Blur_Outlne"),
        (TAG_ICON_INJURY,      "Sprite",    "IC_Injury"),
        (TAG_ICON_HUNGER,      "Sprite",    "IC_Stomach"),
        (TAG_ICON_COLD,        "Sprite",    "IC_Cold"),
        (TAG_ICON_WEIGHT,      "Sprite",    "IC_Weight"),
        (TAG_ICON_TRAILMIX,    "Texture2D", "TrailMix"),
        (TAG_ICON_GRANOLA,     "Texture2D", "Granola Bar"),
        (TAG_ICON_MARSHMALLOW, "Texture2D", "Marshmallow"),
        (TAG_ICON_COCONUT,     "Texture2D", "Item_Coconut_half"),
        (TAG_ICON_BANDAGE,     "Texture2D", "Bandages"),
        (TAG_ICON_MEDKIT,      "Texture2D", "FirstAidKit"),
        (TAG_ICON_ENERGYDRINK, "Texture2D", "Energy Drink"),
        (TAG_ICON_PITON,       "Texture2D", "RopeSpool"),
        (TAG_ICON_FLARE,       "Texture2D", "Flare"),
        (TAG_ICON_LANTERN,     "Texture2D", "Lantern"),
        (TAG_ICON_BERRY,       "Texture2D", "Apple Berry Red"),
        (TAG_ICON_POISON,      "Sprite",    "IC_Poison"),
        (TAG_ICON_HEAT,        "Sprite",    "IC_Heat"),
        (TAG_ICON_BACKPACK,    "Texture2D", "Backpack"),
        (TAG_ICON_ANTIDOTE,    "Texture2D", "Antidote"),
        (TAG_ICON_CUREALL,     "Texture2D", "Cure-All"),
        (TAG_ICON_SPORTSDRINK, "Texture2D", "Sports Drink"),
    ]
    for tag_id, otype, name in hud_sprite_specs:
        if otype == "Sprite":
            sid = get_or_pack_sprite(sprite_by_name.get(name))
        else:
            sid = get_or_pack_tex2d(tex_by_name.get(name), 128)
        if sid >= 0:
            emit_node(KIND_IMAGE, tag_id, GROUP_NONE, sid, 0, 0, "", 0.0, (1.0, 1.0, 1.0, 1.0),
                      canvas_mat, 64.0, 64.0, 0.5, 0.5, 1.0, FLAG_HIDDEN)
    pages.append((PAGE_STAMINA_HUD, p5_start, len(all_nodes) - p5_start))

    # Assemble binary PKUI v3
    # Layout: Header(48) + Glyphs(95*36) + Sprites(S*48) + Pages(P*16) + Nodes(N*80) + StrBlob(padded) + FontAtlas(512-aligned) + SpriteBlob(512-aligned)
    meta_size = 48 + len(glyphs) * 36 + len(sprites) * 48 + len(pages) * 16 + len(all_nodes) * 80 + len(str_blob)
    font_tex_off = (meta_size + 511) & ~511
    sprite_blob_base = ((font_tex_off + len(font_raw)) + 511) & ~511

    out = bytearray()
    out.extend(struct.pack(
        HEADER_FMT,
        b"PKUI", 3,
        len(sprites), len(pages), len(all_nodes), len(str_blob),
        font_tex_off, fw, fh, len(font_raw),
        font_ascent, font_line_h,
    ))
    for g in glyphs:
        out.extend(struct.pack(GLYPH_FMT, *g))
    for w, h, rel_off, sz, border, ppu in sprites:
        out.extend(struct.pack(SPRITE_FMT, w, h, sprite_blob_base + rel_off, sz, *border, ppu, 0, 0, 0))
    for pid, first, count in pages:
        out.extend(struct.pack(PAGE_FMT, pid, first, count, 0))
    for n in all_nodes:
        out.extend(struct.pack(NODE_FMT, *n))
    out.extend(str_blob)
    pad_bytes(out, 512)
    assert len(out) == font_tex_off
    out.extend(font_raw)
    pad_bytes(out, 512)
    assert len(out) == sprite_blob_base
    out.extend(sprite_blob)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"\nWrote {out_path} ({len(out)/(1024*1024):.2f} MiB)")
    print(f"  sprites={len(sprites)}, pages={len(pages)}, nodes={len(all_nodes)}, str_blob={len(str_blob)} B")
    for pid, first, count in pages:
        print(f"  page {pid}: {count} Unity UI nodes")


def verify_pkui(path: Path) -> None:
    d = path.read_bytes()
    hdr = struct.unpack_from(HEADER_FMT, d, 0)
    magic, ver, sc, pc, nc, str_sz, foff, fw, fh, fsz, fasc, flh = hdr
    assert magic == b"PKUI" and ver == 3
    assert foff % 512 == 0 and foff + fsz <= len(d) and fsz == fw * fh * 4
    pos = 48 + 95 * 36
    for i in range(sc):
        w, h, off, sz, *_ = struct.unpack_from(SPRITE_FMT, d, pos + i * 48)
        assert w > 0 and h > 0 and off % 512 == 0 and off + sz <= len(d) and sz == w * h * 4
    print(f"VERIFY OK: {path.name} ({len(d)/(1024*1024):.2f} MiB, {sc} sprites, {pc} pages, {nc} Unity UI nodes)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Export PEAK Unity Canvas UI + DarumaDropOne SDF font to PKUI v3")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_ui(args.out)
    if args.verify:
        verify_pkui(args.out)


if __name__ == "__main__":
    main()
