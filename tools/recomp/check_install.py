#!/usr/bin/env python3
"""Checks an install candidate (folder with MANIFEST.txt) before anything touches the Switch, and rehearses the update and the way back.

  check_install.py scratch/recomp/diag/island5                          the package itself, and a rehearsal on the card as last known
  check_install.py ... --ask > card.json                                what has to be read from the card; fill in the answers
  check_install.py ... --card card.json                                 may this card be updated? If so, the steps
  check_install.py ... --card card.json --rollback                      the steps back, from whatever state the card is in
  check_install.py ... --config pulled.txt --start 1 --out new.txt      the card's own config.txt with the test's lines
                                           --start route                for candidates after island5: the game measures by itself

Works on local files only: it never talks to a Switch.

SAFE ORDER (it replaces "COPY to the card, in this order" in the MANIFEST.txt of island4 and island5: file by file, a break leaves
libil2cpp.so and code.apk of different builds, and the game does not start):
  1. Read the card (--ask), then --card. On STOP, touch nothing.
  2. Swap libil2cpp.so, code.apk, peak-nx-recomp.nro and config.txt together, each with its old sha256 and a backup name.
     nx-connect whose status says "replace_set":true and "file_hash":true (protocol 11) does it in one step:
       nx-connect replace-set --yes --limit-rate 850K --allow-dir /switch/peak-nx \\
         --file LOCAL /switch/peak-nx/... --expect-sha256 OLD --sd-backup /switch/peak-nx/....pre-island  (--file ... for each)
     Older nx-connect: the steps --card prints. Upload everything as .new, check it, and only then rename, without a pause.
  3. Leave the shader (shaders/*.spv) out. It is a new file: replace-set refuses the whole set if one target does not exist, and
     the test does not read it. If it is ever wanted, push it alone, once its folder exists.
  4. config.txt: always made from the card's own (--config). Its backup is config.txt.pre-island; config.txt.old is taken since
     December. A taken name is never overwritten or deleted: choose another one with --config-backup .pre-island2, in every call.
  5. Back: read the card again, then --card --rollback. The new files move aside to *.replaced, the backups return.
As of 29 December 2026 replace-set was tested offline only, and none of this has been done on a Switch."""
import argparse, hashlib, json, re, struct, sys, zipfile
from pathlib import Path

ROOT = "/switch/peak-nx/"
LIB, CODE, NRO, CONFIG, BASE = (ROOT + n for n in ("lib/libil2cpp.so", "lib/code.apk", "peak-nx-recomp.nro", "config.txt", "base.apk"))
BASE_SIZE = 1867571902      # on the card since 26 December; its two lists of scripts are those of every code.apk since then
LISTED = "/switch/peak-nx-recomp/peak-nx-recomp.nro"     # the same loader where sphaira's homebrew list finds it, with a name and an icon
KEEP_FREE = 200 << 20       # besides the uploads: logs and caches
ASIDE, CONFIG_BACKUP = ".replaced", ".pre-island"
TEST = {1: {"fps": "1", "gpu_profile": "1", "ab": "haze=1 still=1 occlusion=1"}, 2: {"fps": "1", "gpu_profile": "1", "profile": "100"},
        "route": {"fps": "1", "gpu_profile": "1", "bench": "island", "ab": "fade=1"},       # plays by itself: IslandRoute.cs
        "look": {"fps": "1", "profile": "100", "render_test": "fade=1"},        # normal play, saves as always: with PEAK's cross-fades, which are off by default
        "pictures": {"bench": "pictures", "ab": "fade=1"},     # flies the same way with and without it and keeps every frame (IslandRoute.cs)
        # One run for far_mesh, early_prepass and lift_wind: measured, then filmed, each with one start without lift_wind and one with it.
        **{w + n: {**b, "bench_limit": "840", **lift} for n, lift in (("0", {}), ("1", {"lift_wind": "1"})) for w, b in (
            ("speed", {"fps": "1", "gpu_profile": "1", "bench": "island", "ab": "far_mesh=1 early_prepass=1 far_mesh=1+early_prepass=1"}),
            ("film", {"bench": "pictures", "ab": "far_mesh=1" + ("" if n == "1" else " early_prepass=1")}))},
        # From the sea to the mountain 60 times, where the GPU was lost twice: as installed, then with one thing changed each (gpu_fault.c).
        **{"turns" + n: {"fps": "1", "gpu_profile": "1", "profile": "100", "bench": "turns", **one} for n, one in (
            ("", {}), ("-late", {"late_free": "4"}), ("-early0", {"early_submit": "0"}), ("-spare0", {"spare_blocks": "0"}), ("-prof0", {"gpu_profile": "0"}))},
        # Higher clocks through sys-clk, only for this title and only while it runs (clocks.h): each alone and together, then both for 11 minutes.
        **{n: {"fps": "1", "gpu_profile": "1", "bench": "island", "lift_wind": "1", "early_prepass": "1", **one} for n, one in (
            ("clocks", {"bench_limit": "840", "ab": "cpu=1785 gpu=768 cpu=1785+gpu=768 cpu=1785+gpu=614"}), ("heat", {"bench_limit": "1020", "ab": "cpu=1785+gpu=768", "hold": "660"}))},
        "shaders": {"fps": "1", "gpu_profile": "3", "no_empty_fs": "1", "bench": "island"}}      # the same way without ab, but counts by shader (gpu_prof.c)
DEFAULTS = "ab profile render_test shader_swap bench bench_limit hold skip_draws early_z trim_shaders no_empty_fs lift_wind far_mesh early_prepass early_submit spare_blocks late_free keep_zcull fps gpu_profile".split()    # absent: as shipped
ROUTE = b"bench = island: the game plays by itself"       # in the loaders that know it (bp_config.c)
GUARD = b"[guard] the benchmark is ended: "                # in the loaders that close PEAK when that benchmark hangs (bench_guard.c)
_sums = {}


def sha(p):
    p = Path(p).resolve(); s = p.stat(); k = (p, s.st_size, s.st_mtime_ns)
    if k not in _sums:
        with open(p, "rb") as f: _sums[k] = hashlib.file_digest(f, "sha256").hexdigest()
    return _sums[k]


# ---- the package

class Item:
    def __init__(self, kind, target, body):
        get = lambda k: (re.search(rf"(?m)^  {k}\s+(.+)$", body) or [None, ""])[1].strip()
        self.kind, self.target, self.source, self.size, self.sha, self.backup = kind, target, get("source"), int(get("size") or -1), get("sha256"), get("backup")
        old = get("replaces").split()
        self.old = old[0] if old and re.fullmatch("[0-9a-f]{64}", old[0]) else None      # None: a new file


def manifest(folder):
    text = (Path(folder) / "MANIFEST.txt").read_text()
    items = [Item(*m) for m in re.findall(r"(?m)^(COPY|CHECK)  (/\S+)\n((?:  .*\n)+)", text)]
    return items, re.findall(r"forbidden.*sha256 ([0-9a-f]{64})", text), bool(re.search(r"(?m)^ .*\bab = ", text))


def methods_in_metadata(code_apk):
    """(number of methods, problems) from the global-metadata.dat in code.apk"""
    with zipfile.ZipFile(code_apk) as z:
        one = lambda end: next(z.read(n) for n in z.namelist() if n.endswith(end))
        meta, boot, guid = one("global-metadata.dat"), one("boot.config").decode(), one("unity_app_guid").decode().strip()
    magic, version, *_ = struct.unpack_from("<2I", meta)
    md5, bad = hashlib.md5(meta).hexdigest(), []
    if md5 != guid or f"build-guid={guid}" not in boot.split(): bad.append("code.apk: its guid is not that of its metadata, so the loader would not refresh the copy on the card")
    if (magic, version) != (0xFAB11BAF, 39): return None, bad + [f"code.apk: metadata version {version}, this check knows 39"]
    return struct.unpack_from("<I", meta, 19 * 4)[0], bad       # the 6th table of (offset, size, count): methods


def methods_in_library(lib, sym):
    """The same number from libil2cpp.so: the sum over its modules. Their addresses are in the copy with symbols."""
    d, s = Path(lib).read_bytes(), Path(sym).read_bytes()
    note = lambda b: b[b.index(b"GNU\0") + 4:][:20]
    if note(d) != note(s): return None
    at, n = struct.unpack_from("<Q", s, 40)[0], struct.unpack_from("<H", s, 60)[0]
    sec = [struct.unpack_from("<IIQQQQIIQQ", s, at + 64 * i) for i in range(n)]
    tab = next(x for x in sec if x[1] == 2); names = sec[tab[6]][4]
    ph, pn = struct.unpack_from("<Q", d, 32)[0], struct.unpack_from("<H", d, 56)[0]
    load = [p for p in (struct.unpack_from("<IIQQQQQQ", d, ph + 56 * i) for i in range(pn)) if p[0] == 1]
    total = 0
    for i in range(tab[4], tab[4] + tab[5], 24):
        name, info, _, _, va, size = struct.unpack_from("<IBBHQQ", s, i)
        if info & 15 != 1 or size != 136: continue
        if s[names + name:s.index(b"\0", names + name)].endswith(b"_CodeGenModule"):
            p = next(p for p in load if p[3] <= va < p[3] + p[5]); total += struct.unpack_from("<I", d, va - p[3] + p[2] + 8)[0]
    return total


def check_package(folder):
    """Everything wrong with the files on this PC. An empty list is a yes."""
    folder, bad = Path(folder), []
    items, forbidden, wants_ab = manifest(folder)
    local = lambda t: folder / t[1:]
    for t in (LIB, CODE, NRO):                                  # a loader that did not change stays on the card
        if t not in [i.target for i in items if i.kind == "COPY" or t == NRO]: bad.append(f"the manifest does not copy {t}")
    if len({i.target for i in items}) != len(items): bad.append("the manifest names a file twice")
    for i in items:
        p = local(i.target)
        if i.source != str(p.absolute()): bad.append(f"{i.target}: the manifest's source is {i.source}, not in this folder")
        if not p.is_file(): bad.append(f"{i.target}: missing in the package"); continue
        if (p.stat().st_size, sha(p)) != (i.size, i.sha): bad.append(f"{i.target}: not the file in the manifest")
        if sha(p) in forbidden: bad.append(f"{i.target}: this is the forbidden loader")
        if i.old and not i.backup: bad.append(f"{i.target}: replaces a file without a backup name")
    for line in (folder / "SHA256SUMS").read_text().splitlines():
        want, name = line.split(None, 1); p = folder / name
        if not p.is_file() or sha(p) != want: bad.append(f"{name}: not as in SHA256SUMS")
    if not all(local(t).is_file() for t in (LIB, CODE, NRO)): return bad
    try:
        meta, more = methods_in_metadata(local(CODE)); bad += more
        code = methods_in_library(local(LIB), folder / "libil2cpp.sym.so")
        if code is None: bad.append("libil2cpp.sym.so is of another build than libil2cpp.so")
        elif meta is not None and code != meta: bad.append(f"libil2cpp.so and code.apk do not belong together: {code} methods against {meta}")
    except Exception as e: bad.append(f"libil2cpp.so / code.apk cannot be read: {type(e).__name__} {e}")
    nro, elf = local(NRO).read_bytes(), (folder / "peak-nx-recomp.elf").read_bytes()
    if nro[16:20] != b"NRO0": bad.append("the loader is not an .nro")
    if LISTED in [i.target for i in items] and local(LISTED).is_file():
        n = struct.unpack_from("<I", nro, 24)[0]; other = local(LISTED).read_bytes()
        if other[:n] != nro[:n]: bad.append("the loader for the homebrew list is another program than peak-nx-recomp.nro")
        if other[n:n + 4] != b"ASET" or not struct.unpack_from("<Q", other, n + 16)[0]: bad.append("the loader for the homebrew list has no icon")
    note = elf.find(b"\x04\0\0\0\x14\0\0\0\x03\0\0\0GNU\0")        # build id, 20 bytes
    if note < 0: bad.append("peak-nx-recomp.elf has no build id")
    elif nro[0x40:0x54] != elf[note + 16:note + 36]: bad.append("peak-nx-recomp.elf is of another build than the .nro")
    if wants_ab and b"PEAKNX_AB" not in nro: bad.append("the test needs the setting ab, this loader does not know it")
    if "bench = island" in (folder / "MANIFEST.txt").read_text(): bad += check_route(local(CODE), nro)
    return bad


def check_route(code_apk, nro):
    """The benchmark that plays by itself needs the loader (saves nothing), the game code and its start in the lists."""
    bad = [] if ROUTE in nro else ["this loader does not know bench = island and would let it save"]
    if GUARD not in nro: bad.append("this loader does not end a benchmark that hangs")
    with zipfile.ZipFile(code_apk) as z:
        one = lambda end: next(z.read(n) for n in z.namelist() if n.endswith(end))
        if b"IslandRoute\0" not in one("global-metadata.dat"): bad.append("the game code has no IslandRoute")
        boot = [r for r in json.loads(one("RuntimeInitializeOnLoads.json"))["root"] if (r["assemblyName"], r["className"], r["methodName"]) == ("PlayTest", "PlayTest", "Boot")]
        if not boot or "PlayTest.dll" not in json.loads(one("ScriptingAssemblies.json"))["names"]: bad.append("PlayTest is not started: packed without --playtest")
    return bad


# ---- the card, as {path: sha256}; a path that is not there is None or left out

def targets(items): return [i for i in items if i.kind == "COPY" and i.old]


def questions(items):
    q = {i.target: "sha256, or null if it is not there" for i in items}
    q[CONFIG] = "sha256, or null"
    for t, b in [(i.target, i.backup) for i in targets(items)] + [(CONFIG, CONFIG + CONFIG_BACKUP)]:
        for name in (b, t + ".new", t + ASIDE): q[name] = "null if it is not there, or its sha256"
    return {"files": q, "base_size": "size of base.apk in bytes", "free": "free bytes on the SD card", "running": "null if no game or homebrew is open"}


def unseen(items, files):
    return [f"{p}: not checked" for p in questions(items)["files"] if p not in files or not (files[p] is None or re.fullmatch("[0-9a-f]{64}", str(files[p])))]


def check_card(items, card):
    """Reasons not to touch this card. What was not looked at counts as a reason."""
    f = card.get("files", {}); bad = unseen(items, f)
    if bad: return bad
    for i in items:
        have = f[i.target]
        if i.kind == "CHECK" and have != i.sha: bad.append(f"{i.target}: {'missing' if not have else 'another version'} on the card")
        elif i.kind == "COPY" and i.old and have != i.old: bad.append(f"{i.target}: " + ("missing" if not have else "the new one is there already" if have == i.sha else "not the version this update expects"))
        elif i.kind == "COPY" and not i.old and have not in (None, i.sha): bad.append(f"{i.target}: another file has this name")
    for p in [i.backup for i in targets(items)] + [i.target + ".new" for i in targets(items)] + [CONFIG + CONFIG_BACKUP, CONFIG + ".new"]:
        if f[p]: bad.append(f"{p}: the name is taken")
    if not f[CONFIG]: bad.append(f"{CONFIG}: missing")
    if card.get("base_size") != BASE_SIZE: bad.append(f"base.apk: {card.get('base_size')} bytes, expected {BASE_SIZE}")
    need = sum(i.size for i in targets(items)) + KEEP_FREE
    if type(card.get("free")) is not int or card["free"] < need: bad.append(f"free space: {card.get('free')} bytes, needs {need}")
    if card.get("running", "?") is not None: bad.append("a program is open, or nobody looked")
    return bad


def update_steps(items):
    """All uploads first: until the renames start, the card still runs the old build. The library and its code.apk are renamed next to each other."""
    t = targets(items)
    return [("put", i.target + ".new", i.sha) for i in t] + [("put", CONFIG + ".new", "new config")] + \
           [s for i in t for s in (("rename", i.target, i.backup), ("rename", i.target + ".new", i.target))] + \
           [("rename", CONFIG, CONFIG + CONFIG_BACKUP), ("rename", CONFIG + ".new", CONFIG)]


def rollback_steps(items, files):
    """(steps, problems) back to the versions before the update, from any point of it. Nothing is deleted."""
    steps, bad = [], []
    for target, backup, old in [(i.target, i.backup, i.old) for i in targets(items)] + [(CONFIG, CONFIG + CONFIG_BACKUP, None)]:
        have, kept = files.get(target), files.get(backup)
        if old is None and not kept: continue                          # config.txt was not changed yet
        if have and have == old: continue
        if not kept or (old and kept != old): bad.append(f"{target}: the old version is not at {backup}; copy it from the PC (sha256 {old})"); continue
        if have:
            if files.get(target + ASIDE): bad.append(f"{target + ASIDE}: the name is taken"); continue
            steps.append(("rename", target, target + ASIDE))
        steps.append(("rename", backup, target))
    return ([], bad) if bad else (steps, [])


def run(files, steps):
    """The card after these steps. Like nx-connect it refuses to overwrite."""
    files = {k: v for k, v in files.items() if v}
    for kind, a, b in steps:
        dest = a if kind == "put" else b
        if dest in files: raise RuntimeError(f"{dest} exists")
        files[dest] = b if kind == "put" else files.pop(a)
    return files


def state(items, files):
    """What would happen if somebody started the game now."""
    by = {i.target: i for i in targets(items)}
    which = lambda t: "missing" if not files.get(t) else "new" if files[t] == by[t].sha else "old" if files[t] == by[t].old else "unknown"
    lib, code = map(which, (LIB, CODE)); same = next((i for i in items if i.kind == "CHECK" and i.target == NRO), None)
    nro = which(NRO) if not same else "missing" if not files.get(NRO) else lib if files[NRO] == same.sha else "unknown"
    if "missing" in (lib, code, nro): return "does not start: a file is missing"
    if lib != code: return "BROKEN: libil2cpp.so and code.apk are of different builds"
    return lib if lib == nro else f"starts, but mixed: game {lib}, loader {nro}"


def last_known(items):
    return {i.target: i.old if i.kind == "COPY" else i.sha for i in items} | {CONFIG: "old config"}


def rehearse(items):
    """Interrupts the update after every step and goes back each time. Returns [(step, state)], problems."""
    start, steps, seen, bad = {k: v for k, v in last_known(items).items() if v}, update_steps(items), [], []
    for n in range(len(steps) + 1):
        now = run(start, steps[:n]); seen.append((steps[n - 1] if n else None, state(items, now)))
        back, why = rollback_steps(items, now); bad += why
        after = run(now, back)
        if any(after.get(k) != v for k, v in start.items()): bad.append(f"after step {n} the way back does not restore the card")
        if sorted(after.values()) != sorted(now.values()): bad.append(f"after step {n} the way back loses a file")
    if seen[-1][1] != "new": bad.append("the finished update is not the new build")
    return seen, bad


# ---- config.txt

def settings(text):
    """As bp_config.c reads it; a later line wins, but a bench or ab that is on stays on."""
    out = {}
    for line in text.splitlines():
        k, eq, v = line.split("#")[0].partition("=")
        if eq and not (k.strip() in ("bench", "ab") and v.strip() in ("", "0")): out[k.strip()] = v.strip()
    return out


def config_for(text, start):
    keep = [l for l in text.splitlines() if l.split("#")[0].partition("=")[0].strip() not in DEFAULTS or "=" not in l.split("#")[0]]
    return "\n".join(keep + [f"{k} = {v}" for k, v in TEST[start].items()]) + "\n"


def check_config(text, start):
    s, want = settings(text), TEST[start]
    bad = [f"{k} = {s.get(k, '(absent)')}, should be {want.get(k, 'absent')}" for k in DEFAULTS if s.get(k) != want.get(k)]
    return bad + [f"a line is too long for the loader: {l[:40]}..." for l in text.splitlines() if len(l.encode()) > 250]


def say(steps):
    for n, (kind, a, b) in enumerate(steps, 1): print(f"  {n:2}. " + (f"upload {a}, then check its sha256: {b}" if kind == "put" and len(b) == 64 else f"upload {a}" if kind == "put" else f"rename {a}  ->  {b}"))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("folder", type=Path); ap.add_argument("--ask", action="store_true"); ap.add_argument("--card", type=Path); ap.add_argument("--rollback", action="store_true")
    ap.add_argument("--config", type=Path); ap.add_argument("--start", type=lambda x: int(x) if x.isdigit() else x, choices=TEST, default=1, help="1: ab while a person plays; 2: without ab; route: bench = island; shaders: the same, which shader costs what; speed0/1, film0/1: far_mesh and early_prepass measured and filmed, without and with lift_wind; turns...: the turn at which the GPU was lost, again and again"); ap.add_argument("--out", type=Path)
    ap.add_argument("--config-backup", default=CONFIG_BACKUP, metavar="SUFFIX", help="if config.txt.pre-island is taken (default: %(default)s)")
    a = ap.parse_args()
    if not re.fullmatch(r"\.[\w-]+", a.config_backup) or a.config_backup in (".new", ".old", ASIDE): ap.error("--config-backup: a suffix like .pre-island2")
    globals()["CONFIG_BACKUP"] = a.config_backup
    items = manifest(a.folder)[0]
    stop = lambda what, bad: (print(f"STOP: {what}"), [print("  -", b) for b in bad], sys.exit(1))
    if a.ask: return print(json.dumps(questions(items), indent=1))
    if a.config:
        bench, nro = TEST[a.start].get("bench"), (a.folder / NRO[1:]).read_bytes()
        if "early_prepass" in TEST[a.start].get("ab", "") and b"PEAKNX_EARLY_PREPASS" not in nro: stop("config.txt", ["this loader does not know early_prepass"])
        if bench == "island" and ROUTE not in nro: stop("config.txt", ["this loader does not know bench = island: PEAK would run the old benchmark, and save"])
        if bench == "pictures" and b"[config] bench = pictures" not in nro: stop("config.txt", ["this loader does not know bench = pictures: PEAK would be played, and save"])
        if "cpu=" in TEST[a.start].get("ab", "") and b"[clocks] through sys-clk" not in nro: stop("config.txt", ["this loader cannot set clocks"])
        if bench == "turns" and b"[config] bench = turns" not in nro: stop("config.txt", ["this loader does not know bench = turns: PEAK would be played, and save"])
        text = config_for(a.config.read_text(), a.start); bad = check_config(text, a.start)
        if bad: stop("config.txt", bad)
        if a.out:
            with open(a.out, "x") as f: f.write(text)
        return print(text, end="")
    if a.rollback:
        if not a.card: ap.error("--rollback needs --card")
        card = json.loads(a.card.read_text()); files = card.get("files", {})
        if bad := unseen(items, files) + (["a program is open, or nobody looked"] if card.get("running", "?") is not None else []): stop("this card", bad)
        steps, bad = rollback_steps(items, files)
        print("now:", state(items, files))
        if bad: stop("no way back by renaming alone", bad)
        return say(steps) if steps else print("nothing to do")
    if bad := check_package(a.folder): stop("the package", bad)
    print("package: complete, every hash right, library and metadata belong together, loader fits the test")
    seen, bad = rehearse(items)
    if bad: stop("the rehearsal", bad)
    print(f"rehearsal: interrupted after each of {len(seen) - 1} steps, the way back restored the card every time")
    for step, what in seen[1:]: print(f"  after {step[0]} {step[1].removeprefix(ROOT)}{' -> ' + step[2].removeprefix(ROOT) if step[0] == 'rename' else ''}: {what}")
    if not a.card: return print("card: not checked (--ask, then --card). Order and commands: --help, not the manifest")
    card = json.loads(a.card.read_text())
    if bad := check_card(items, card): stop("this card", bad)
    print("card: as expected. Steps; the renames belong together:"); say(update_steps(items))
    for i in items:
        if i.kind == "COPY" and not i.old: print(f"  not needed for the test: {i.target}" + (" (there already)" if card["files"][i.target] else " (a new file; its folder may have to be made first)"))


if __name__ == "__main__": main()
