#!/usr/bin/env python3
"""Read-only PEAK audio extractor -> compact PKAU v1 binary for Switch audout.

Extracts real PEAK music, ambience, and SFX clips directly from PEAK_Data,
resamples cleanly to 24,000 Hz (exact 2:1 integer ratio for Switch 48 kHz
audout), encodes long loops as IMA-ADPCM (4:1 compression) and short SFX as
PCM16 mono for zero-latency playback.
"""

from __future__ import annotations

import argparse
import io
import math
import struct
import wave
from pathlib import Path
from typing import Any

import UnityPy
from peak_paths import find_peak_data

PEAK_DATA = find_peak_data()

SAMPLE_RATE = 24000
HEADER_FMT = "<4s7I"   # 32 bytes
CLIP_FMT   = "<8I"     # 32 bytes

CODEC_PCM16 = 0
CODEC_IMA_ADPCM = 1

FLAG_LOOP = 1

# Must mirror audio::ClipId in switch-app/src/audio.h
# (clip_id, source_file, clip_name, codec, loop, max_seconds)
CLIP_MANIFEST: list[tuple[int, str, str, int, bool, float]] = [
    (0,  "sharedassets0.assets", "Au_LandCrab2",                 CODEC_IMA_ADPCM, False, 12.0),
    (1,  "sharedassets1.assets", "Music Title 2",                CODEC_IMA_ADPCM, True,  75.0),
    (2,  "sharedassets1.assets", "Au_Ambience_Beach",            CODEC_IMA_ADPCM, True,  40.0),
    (3,  "sharedassets3.assets", "Music Airport",                CODEC_IMA_ADPCM, True,  75.0),
    (4,  "resources.assets",     "Music Climb Shore",            CODEC_IMA_ADPCM, True,  75.0),
    (5,  "resources.assets",     "Music Climb Tropics",          CODEC_IMA_ADPCM, True,  65.0),
    (6,  "resources.assets",     "Music Climb Alpine 2",         CODEC_IMA_ADPCM, True,  75.0),
    (7,  "resources.assets",     "Music Climb Caldera",          CODEC_IMA_ADPCM, True,  60.0),
    (8,  "resources.assets",     "Music Climb Peak",             CODEC_IMA_ADPCM, True,  60.0),
    (9,  "resources.assets",     "Au_Ambience_WindLow",          CODEC_IMA_ADPCM, True,  20.0),
    (10, "resources.assets",     "Au_Ambience_WindRough",        CODEC_IMA_ADPCM, True,  20.0),
    (11, "resources.assets",     "Au_Ambience_Peak",             CODEC_IMA_ADPCM, True,  35.0),
    (12, "sharedassets1.assets", "Au_ComputerClick",             CODEC_PCM16,     False,  1.5),
    (13, "resources.assets",     "Au_UI_Click2",                 CODEC_PCM16,     False,  1.5),
    (14, "sharedassets3.assets", "Au_BoardingPass1",             CODEC_PCM16,     False,  2.5),
    (15, "sharedassets3.assets", "Au_BoardingPass2",             CODEC_PCM16,     False,  2.5),
    (16, "resources.assets",     "Au_Step_Sand1",                CODEC_PCM16,     False,  1.0),
    (17, "resources.assets",     "Au_Step_Sand2",                CODEC_PCM16,     False,  1.0),
    (18, "resources.assets",     "Au_Step_Stone1",               CODEC_PCM16,     False,  1.0),
    (19, "resources.assets",     "Au_Step_Stone2",               CODEC_PCM16,     False,  1.0),
    (20, "resources.assets",     "Au_Step_HardSurface2",         CODEC_PCM16,     False,  1.0),
    (21, "resources.assets",     "Au_Movement_Jump",             CODEC_PCM16,     False,  1.2),
    (22, "resources.assets",     "Au_grabLedge",                 CODEC_PCM16,     False,  1.2),
    (23, "resources.assets",     "Au_Grab1",                     CODEC_PCM16,     False,  1.2),
    (24, "sharedassets3.assets", "Au_NoStamina",                 CODEC_PCM16,     False,  3.5),
    (25, "resources.assets",     "Au_Stonehit4",                 CODEC_PCM16,     False,  1.5),
    (26, "resources.assets",     "Au_Luggage_Open1",             CODEC_PCM16,     False,  1.5),
    (27, "resources.assets",     "Au_GenerigEquip4",             CODEC_PCM16,     False,  1.5),
    (28, "resources.assets",     "Au_Eat_1",                     CODEC_PCM16,     False,  1.5),
    (29, "resources.assets",     "Au_Heal_Hunger Good",          CODEC_PCM16,     False,  2.0),
    (30, "resources.assets",     "Au_Heal_Drink",                CODEC_PCM16,     False,  2.0),
    (31, "resources.assets",     "Au_Heal_Injury",               CODEC_PCM16,     False,  1.5),
    (32, "resources.assets",     "Au_Fire_Ignite",               CODEC_PCM16,     False,  3.5),
    (33, "resources.assets",     "Au_FlareOn",                   CODEC_PCM16,     False,  4.5),
    (34, "resources.assets",     "Au_MetalPoleGrab",             CODEC_PCM16,     False,  2.5),
    (35, "resources.assets",     "Music Stinger Shore Sunrise 1", CODEC_IMA_ADPCM, False, 20.0),
    (36, "resources.assets",     "Au_Ambience_Inside_Vulcano",   CODEC_IMA_ADPCM, True,  20.0),
    (37, "resources.assets",     "Au_Fire_Small",                CODEC_PCM16,     False,  1.2),
    (38, "resources.assets",     "Au_Thorn2",                    CODEC_PCM16,     False,  1.2),
    (39, "resources.assets",     "Au_Step_Grass_Base",           CODEC_PCM16,     False,  1.0),
    (40, "resources.assets",     "Au_AirHorn",                   CODEC_PCM16,     False,  2.0),
]

IMA_INDEX_TABLE = (-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8)
IMA_STEP_TABLE = (
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230,
    253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963,
    1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
    3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487,
    12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
)


def decode_wav_to_mono_24k(wav_bytes: bytes, max_seconds: float, is_loop: bool) -> list[int]:
    with wave.open(io.BytesIO(wav_bytes), "rb") as wf:
        ch = wf.getnchannels()
        sw = wf.getsampwidth()
        sr = wf.getframerate()
        nframes = wf.getnframes()
        raw = wf.readframes(nframes)

    if sw != 2:
        raise ValueError(f"Unsupported WAV sample width {sw}")

    total_samples = len(raw) // 2
    pcm = struct.unpack(f"<{total_samples}h", raw)
    if ch == 1:
        mono = list(pcm)
    else:
        # Downmix stereo/multi-ch to mono
        mono = [(pcm[i] + pcm[i + 1]) >> 1 for i in range(0, total_samples - (ch - 1), ch)]

    max_src = int(max_seconds * sr)
    if len(mono) > max_src:
        mono = mono[:max_src]

    # Resample cleanly to SAMPLE_RATE (24,000 Hz)
    if sr == SAMPLE_RATE:
        out = mono
    elif sr == SAMPLE_RATE * 2:
        # Fast exact 2:1 box-filtered decimation (48 kHz -> 24 kHz)
        out = [(mono[i] + mono[i + 1]) >> 1 for i in range(0, len(mono) - 1, 2)]
    else:
        ratio = sr / float(SAMPLE_RATE)
        dst_n = max(1, int(len(mono) / ratio))
        out = [0] * dst_n
        last = len(mono) - 1
        for i in range(dst_n):
            pos = i * ratio
            idx = int(pos)
            frac = pos - idx
            s0 = mono[idx]
            s1 = mono[min(idx + 1, last)]
            out[i] = int(s0 + (s1 - s0) * frac)

    # Smooth micro-crossfade loop seam (last 200ms into first 200ms) so truncated loops never click
    if is_loop and len(out) > SAMPLE_RATE:
        fade = min(4800, len(out) // 8)
        for i in range(fade):
            t = i / float(fade)
            out[i] = int(out[i] * t + out[len(out) - fade + i] * (1.0 - t))
        out = out[:-fade]

    return out


def encode_ima_adpcm(samples: list[int]) -> bytes:
    """Encode mono PCM16 into compact raw IMA-ADPCM stream: 4-byte state header + packed nibbles."""
    if not samples:
        return b""
    predictor = samples[0]
    step_idx = 0
    out = bytearray(struct.pack("<hBB", predictor, step_idx, 0))
    n = len(samples)
    byte_acc = 0
    have_low = False
    for i in range(1, n):
        step = IMA_STEP_TABLE[step_idx]
        diff = samples[i] - predictor
        sign = 8 if diff < 0 else 0
        if diff < 0:
            diff = -diff
        delta = 0
        vpdiff = step >> 3
        if diff >= step:
            delta |= 4
            diff -= step
            vpdiff += step
        step >>= 1
        if diff >= step:
            delta |= 2
            diff -= step
            vpdiff += step
        step >>= 1
        if diff >= step:
            delta |= 1
            vpdiff += step
        if sign:
            predictor -= vpdiff
        else:
            predictor += vpdiff
        if predictor > 32767:
            predictor = 32767
        elif predictor < -32768:
            predictor = -32768
        nib = sign | delta
        step_idx += IMA_INDEX_TABLE[nib]
        if step_idx < 0:
            step_idx = 0
        elif step_idx > 88:
            step_idx = 88
        if not have_low:
            byte_acc = nib
            have_low = True
        else:
            out.append(byte_acc | (nib << 4))
            have_low = False
    if have_low:
        out.append(byte_acc)
    return bytes(out)


def pack_audio(out_path: Path) -> None:
    files_needed = sorted({f for _, f, *_ in CLIP_MANIFEST})
    clip_lookup: dict[tuple[str, str], Any] = {}
    for fn in files_needed:
        env = UnityPy.load(str(PEAK_DATA / fn))
        for o in env.objects:
            if o.type.name == "AudioClip":
                tt = o.read_typetree()
                nm = str(tt.get("m_Name", ""))
                clip_lookup[(fn, nm)] = o

    descs: list[tuple[int, int, int, int, int, int, int, int]] = []
    blob = bytearray()

    for cid, fn, nm, codec, is_loop, max_sec in CLIP_MANIFEST:
        obj = clip_lookup.get((fn, nm))
        if obj is None:
            print(f"  WARN: missing clip[{cid:2d}] {fn}:{nm}")
            continue
        ac = obj.read()
        samples_map = ac.samples
        if not samples_map:
            print(f"  WARN: failed to decode clip[{cid:2d}] {nm}")
            continue
        wav_bytes = next(iter(samples_map.values()))
        pcm = decode_wav_to_mono_24k(wav_bytes, max_sec, is_loop)
        if codec == CODEC_IMA_ADPCM:
            enc = encode_ima_adpcm(pcm)
        else:
            enc = struct.pack(f"<{len(pcm)}h", *pcm)

        # 4-byte align each clip
        rem = len(blob) % 4
        if rem:
            blob.extend(b"\x00" * (4 - rem))
        off = len(blob)
        blob.extend(enc)
        flags = FLAG_LOOP if is_loop else 0
        descs.append((cid, codec, 1, len(pcm), off, len(enc), flags, 0))
        kind = "ADPCM" if codec == CODEC_IMA_ADPCM else "PCM16"
        print(f"  clip[{cid:2d}] {nm:30s} {kind} {len(pcm)/SAMPLE_RATE:5.2f}s -> {len(enc)/1024:6.1f} KiB")

    data_off = 32 + len(descs) * 32
    out = bytearray()
    out.extend(struct.pack(HEADER_FMT, b"PKAU", 1, len(descs), SAMPLE_RATE, data_off, len(blob), 0, 0))
    for d in descs:
        out.extend(struct.pack(CLIP_FMT, *d))
    out.extend(blob)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(out)
    print(f"\nWrote {out_path} ({len(out)/(1024*1024):.2f} MiB, {len(descs)} clips @ {SAMPLE_RATE} Hz)")


def verify_pkau(path: Path) -> None:
    d = path.read_bytes()
    magic, ver, cnt, sr, doff, dsz, _, _ = struct.unpack_from(HEADER_FMT, d, 0)
    assert magic == b"PKAU" and ver == 1 and sr == SAMPLE_RATE
    assert doff == 32 + cnt * 32 and doff + dsz == len(d)
    for i in range(cnt):
        cid, codec, ch, frames, off, sz, flags, _ = struct.unpack_from(CLIP_FMT, d, 32 + i * 32)
        assert ch == 1 and frames > 0 and off + sz <= dsz
        if codec == CODEC_PCM16:
            assert sz == frames * 2
        else:
            assert codec == CODEC_IMA_ADPCM and sz >= 4
    print(f"VERIFY OK: {path.name} ({len(d)/(1024*1024):.2f} MiB, {cnt} clips)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Extract PEAK AudioClips to compact PKAU v1")
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--verify", action="store_true")
    args = ap.parse_args()
    pack_audio(args.out)
    if args.verify:
        verify_pkau(args.out)


if __name__ == "__main__":
    main()
