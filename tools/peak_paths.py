"""Shared read-only PEAK_Data path discovery (matches AGENTS.md rule)."""

from __future__ import annotations

import os
import re
from pathlib import Path


def find_peak_data(explicit: str | Path | None = None) -> Path:
    """Locate PEAK_Data strictly read-only without assuming /mnt/sda1."""
    # A folder that was named is the only one that counts: Steam's copy may be another version.
    named = explicit or os.environ.get("PEAK_DIR")
    if named:
        p = Path(named)
        p = p if p.name == "PEAK_Data" else p / "PEAK_Data"
        if (p / "globalgamemanagers").is_file():
            return p
        raise FileNotFoundError(f"no PEAK in {named} (--peak-dir or PEAK_DIR)")

    candidates: list[Path] = []
    # Parse Steam libraryfolders.vdf if present
    vdf_paths = [
        Path.home() / ".local/share/Steam/steamapps/libraryfolders.vdf",
        Path.home() / ".steam/steam/steamapps/libraryfolders.vdf",
    ]
    for vdf in vdf_paths:
        if vdf.is_file():
            try:
                txt = vdf.read_text(encoding="utf-8", errors="ignore")
                for m in re.finditer(r'"path"\s+"([^"]+)"', txt):
                    lib = Path(m.group(1).replace("\\\\", "/"))
                    candidates.append(lib / "steamapps/common/PEAK/PEAK_Data")
            except OSError:
                pass

    # Common Steam library locations
    for root in (Path.home() / ".local/share/Steam", Path.home() / ".steam/steam", Path("/mnt"), Path("/media")):
        if root.name in ("Steam", "steam"):
            candidates.append(root / "steamapps/common/PEAK/PEAK_Data")
        elif root.is_dir():
            try:
                for child in root.iterdir():
                    if child.is_dir():
                        candidates.append(child / "SteamLibrary/steamapps/common/PEAK/PEAK_Data")
                        candidates.append(child / "steamapps/common/PEAK/PEAK_Data")
            except OSError:
                pass

    for cand in candidates:
        if cand.is_dir() and (cand / "globalgamemanagers").is_file():
            return cand

    raise FileNotFoundError(
        "PEAK_Data not found. Set PEAK_DIR=<path-to-PEAK> or pass --peak-dir."
    )
