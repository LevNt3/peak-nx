#!/usr/bin/env python3
"""Tests for check_install.py (python3 tools/recomp/test_check_install.py). Everything happens in temporary folders; the candidates
are only linked to, never written. The class Package needs scratch/recomp/diag, which exists only on the PC that built them."""
import contextlib, copy, io, json, sys, tempfile, unittest
from pathlib import Path
from unittest import mock
sys.path.insert(0, str(Path(__file__).resolve().parent))
import check_install as c

DIAG = Path(__file__).resolve().parents[2] / "scratch/recomp/diag"
FIVE, TESTA, TESTB = DIAG / "island5", DIAG / "testa-mirror-10m", DIAG / "peak-nx-recomp.testb-768k.nro"
H = lambda x: f"{x:064x}"
SHADER = c.ROOT + "shaders/s.spv"


def made():
    text = "".join(f"{k}  {t}\n  source    x\n  size      {n}\n  sha256    {H(n)}\n" + (f"  replaces  {H(n + 100)}  (old)\n  backup    {t}.pre-island\n" if old else "  replaces  nothing\n") + "\n"
                   for k, t, n, old in (("COPY", c.LIB, 1, 1), ("COPY", c.CODE, 2, 1), ("COPY", SHADER, 3, 0), ("COPY", c.NRO, 4, 1), ("CHECK", c.ROOT + "lib/libunity.so", 5, 0)))
    with tempfile.TemporaryDirectory() as d:
        (Path(d) / "MANIFEST.txt").write_text(text); return c.manifest(d)[0]


def card(items):
    f = {p: None for p in c.questions(items)["files"]} | {k: v for k, v in c.last_known(items).items()} | {c.CONFIG: H(9)}
    return {"files": f, "base_size": c.BASE_SIZE, "free": 10 ** 9, "running": None}


class Card(unittest.TestCase):
    def setUp(self): self.items = made(); self.card = card(self.items)

    def refuses(self, why, **files_or_facts):
        k = copy.deepcopy(self.card); f = files_or_facts.pop("files", {}); k["files"] |= f; k |= files_or_facts
        bad = c.check_card(self.items, k); self.assertTrue(any(why in b for b in bad), (why, bad)); self.assertEqual(len(bad), 1, bad)

    def test_as_last_known(self): self.assertEqual(c.check_card(self.items, self.card), [])

    def test_shader(self):                                       # may be missing, may be there, may not be something else
        self.assertIsNone(self.card["files"][SHADER])
        self.card["files"][SHADER] = H(3); self.assertEqual(c.check_card(self.items, self.card), [])
        self.refuses("another file has this name", files={SHADER: H(77)})
        self.assertFalse(any(SHADER in str(s) for s in c.update_steps(self.items)))

    def test_refusals(self):
        self.refuses("libil2cpp.so: not the version", files={c.LIB: H(50)}); self.refuses("code.apk: missing", files={c.CODE: None})
        self.refuses("the new one is there already", files={c.NRO: H(4)}); self.refuses("libunity.so: another version", files={c.ROOT + "lib/libunity.so": H(6)})
        self.refuses("libunity.so: missing", files={c.ROOT + "lib/libunity.so": None})
        for p in (c.LIB + ".pre-island", c.NRO + ".new", c.CONFIG + ".pre-island", c.CONFIG + ".new"): self.refuses("the name is taken", files={p: H(8)})
        self.refuses("base.apk", base_size=5); self.refuses("free space", free=1000); self.refuses("free space", free=None); self.refuses("program is open", running="0100")
        self.refuses("config.txt: missing", files={c.CONFIG: None})

    def test_what_nobody_looked_at(self):
        self.refuses("libil2cpp.so: not checked", files={c.LIB: "sha256, or null if it is not there"})
        del self.card["files"][c.CODE + ".pre-island"]; self.refuses("not checked")
        self.card = card(self.items); del self.card["running"]; self.refuses("program is open")

    def test_states(self):
        f = c.last_known(self.items); self.assertEqual(c.state(self.items, f), "old")
        self.assertIn("BROKEN", c.state(self.items, f | {c.LIB: H(1)})); self.assertIn("BROKEN", c.state(self.items, f | {c.CODE: H(2)}))
        self.assertIn("does not start", c.state(self.items, f | {c.CODE: None})); self.assertIn("game old, loader new", c.state(self.items, f | {c.NRO: H(4)}))
        self.assertIn("loader unknown", c.state(self.items, f | {c.NRO: H(66)}))

    def test_way_back(self):
        seen, bad = c.rehearse(self.items); self.assertEqual(bad, []); self.assertEqual((seen[0][1], seen[4][1], seen[-1][1]), ("old", "old", "new"))
        start = {k: v for k, v in c.last_known(self.items).items() if v}; now = c.run(start, c.update_steps(self.items))
        steps, bad = c.rollback_steps(self.items, now); after = c.run(now, steps); self.assertEqual(c.state(self.items, after), "old")
        self.assertEqual(after[c.CONFIG], "old config"); self.assertEqual(after[c.LIB + c.ASIDE], H(1))
        self.assertEqual(c.rollback_steps(self.items, after), ([], []), "a second time there is nothing to do")

    def test_way_back_refuses(self):                             # all or nothing: half a way back would split the pair
        start = {k: v for k, v in c.last_known(self.items).items() if v}; now = c.run(start, c.update_steps(self.items))
        for change in ({c.CODE + ".pre-island": None}, {c.CODE + ".pre-island": H(55)}, {c.LIB + c.ASIDE: H(1)}):
            steps, bad = c.rollback_steps(self.items, now | change); self.assertEqual(steps, []); self.assertEqual(len(bad), 1)

    def test_loader_that_did_not_change(self):                   # it is only checked, and belongs to both builds
        for i in self.items:
            if i.target == c.NRO: i.kind, i.old, i.backup = "CHECK", None, ""
        self.assertEqual(c.check_card(self.items, card(self.items)), [])
        seen, bad = c.rehearse(self.items); self.assertEqual((bad, seen[0][1], seen[-1][1]), ([], "old", "new")); self.assertEqual(len(seen), 10)
        self.assertFalse(any(c.NRO in s for step, _ in seen[1:] for s in step))
        f = c.last_known(self.items); self.assertIn("a file is missing", c.state(self.items, f | {c.NRO: None})); self.assertIn("loader unknown", c.state(self.items, f | {c.NRO: H(66)}))
        self.card = card(self.items); self.refuses("another version", files={c.NRO: H(66)})

    def test_a_broken_way_back_is_noticed(self):
        with mock.patch.object(c, "rollback_steps", lambda i, f: ([], [])): self.assertTrue(c.rehearse(self.items)[1])

    def test_never_overwrites(self):
        with self.assertRaises(RuntimeError): c.run({"a": "1", "b": "2"}, [("rename", "a", "b")])


class Config(unittest.TestCase):
    OLD = "# PEAK for Switch\nresolution = 720\nbuttons = position  # mine\nbench = 1\nbench = 0\nprofile = 100\nrender_test = haze=1\nshader_swap=1\r\nfps = 1\nab = lod=0.6"

    def test_both_starts(self):
        for n in c.TEST:
            new = c.config_for(self.OLD, n); self.assertEqual(c.check_config(new, n), []); s = c.settings(new)
            self.assertEqual((s["resolution"], s["buttons"]), ("720", "position")); self.assertIn("# PEAK for Switch", new); self.assertEqual(c.config_for(new, n), new)
        s = c.settings(c.config_for(self.OLD, 2)); self.assertNotIn("ab", s); self.assertEqual(s["profile"], "100")
        route = c.config_for(self.OLD, "route"); self.assertEqual(c.settings(route)["bench"], "island")
        self.assertNotIn("bench", c.settings(c.config_for(route, 1)), "back to playing: the benchmark is off again")
        self.assertEqual(c.settings(c.config_for(route, "shaders")).get("ab"), None)
        look = c.settings(c.config_for(route, "look")); self.assertEqual(look["render_test"], "fade=1")
        self.assertFalse({"bench", "ab", "gpu_profile"} & set(look), "a person plays and the game saves")
        far = [c.settings(c.config_for(self.OLD, n)) for n in ("speed0", "speed1", "film0", "film1")]
        self.assertEqual([(s["bench"], len(s["ab"].split()), s.get("lift_wind"), s["bench_limit"]) for s in far], [("island", 3, None, "840"), ("island", 3, "1", "840"), ("pictures", 2, None, "840"), ("pictures", 1, "1", "840")])
        for n in ("clocks", "heat"):
            words = c.settings(c.config_for(self.OLD, n))["ab"].replace("+", " ").split()
            self.assertFalse(set(words) - {"cpu=1785", "gpu=768", "gpu=614"}, "nothing above what the maintainer allowed")
        plain = c.settings(c.config_for(self.OLD, "turns")); self.assertEqual((plain["bench"], plain["profile"]), ("turns", "100"))
        self.assertFalse({"late_free", "early_submit", "spare_blocks", "ab"} & set(plain), "the first one is as installed")
        for n in ("late", "early0", "spare0", "prof0"): self.assertEqual(len(set(c.settings(c.config_for(self.OLD, "turns-" + n)).items()) - set(plain.items())), 1, n)
        self.assertNotIn("bench_limit", c.settings(c.config_for(route + "bench_limit = 60\n", 1)))

    def test_the_old_one_is_refused(self):
        bad = "\n".join(c.check_config(self.OLD, 1))
        for k in ("ab = lod", "bench = 1", "render_test", "shader_swap", "profile = 100"): self.assertIn(k, bad)


@unittest.skipUnless((FIVE / "MANIFEST.txt").exists(), "no candidates here")
class Package(unittest.TestCase):
    def setUp(self):                                             # links to the real files; the manifest is a copy with this folder's name
        t = tempfile.TemporaryDirectory(); self.addCleanup(t.cleanup); self.d = Path(t.name).resolve() / "island5"
        for p in FIVE.rglob("*"):
            if p.is_file(): q = self.d / p.relative_to(FIVE); q.parent.mkdir(parents=True, exist_ok=True); q.symlink_to(p)
        self.put("MANIFEST.txt", (FIVE / "MANIFEST.txt").read_text().replace(str(FIVE), str(self.d))); self.sums()

    def put(self, name, what):
        p = self.d / name; p.unlink(missing_ok=True); p.symlink_to(what) if isinstance(what, Path) else p.write_text(what) if isinstance(what, str) else p.write_bytes(what)

    def sums(self): self.put("SHA256SUMS", "".join(f"{c.sha(p)}  {p.relative_to(self.d)}\n" for p in self.d.rglob("*") if p.is_file() and p.name != "SHA256SUMS"))

    def accept(self, target, what):                              # a wrong file that the manifest and the sums call right
        old = next(i for i in c.manifest(self.d)[0] if i.target == target); self.put(target[1:], what); p = self.d / target[1:]
        self.put("MANIFEST.txt", (self.d / "MANIFEST.txt").read_text().replace(old.sha, c.sha(p)).replace(f"{old.size}\n", f"{p.stat().st_size}\n")); self.sums()

    def says(self, why):
        bad = c.check_package(self.d); self.assertTrue(any(why in b for b in bad), (why, bad))

    def test_the_real_ones(self):
        self.assertEqual(c.check_package(FIVE), []); self.assertEqual(c.check_package(self.d), [])
        self.assertEqual(c.check_package(DIAG / "island4"), []); self.assertEqual(c.rehearse(c.manifest(FIVE)[0])[1], [])

    def test_library_of_another_build(self):
        self.accept(c.LIB, TESTA / "libil2cpp.so"); self.says("libil2cpp.sym.so is of another build")
        self.put("libil2cpp.sym.so", TESTA / "libil2cpp.sym.so"); self.sums(); self.says("do not belong together: 203340 methods against 203562")

    def test_metadata_of_another_build(self):
        self.accept(c.CODE, DIAG / "island4" / c.CODE[1:]); self.says("do not belong together: 203562 methods against 203519")
        self.accept(c.CODE, TESTA / "code.apk.lists-playtest"); self.says("its guid is not that of its metadata")

    def test_wrong_loader(self):
        self.put(c.NRO[1:], TESTB); self.says("not the file in the manifest"); self.says("does not know it")
        self.accept(c.NRO, TESTB); self.says("the test needs the setting ab"); self.says("another build than the .nro")
        self.accept(c.NRO, DIAG / "island3" / c.NRO[1:]); self.says("forbidden loader")

    def test_loader_that_cannot_end_a_hanging_benchmark(self):
        code = self.d / c.CODE[1:]
        self.assertIn("this loader does not end a benchmark that hangs", c.check_route(code, c.ROUTE))
        self.assertNotIn("this loader does not end a benchmark that hangs", c.check_route(code, c.ROUTE + c.GUARD))

    def test_benchmark_that_is_not_there(self):                  # island5 with a manifest that promises it
        self.put("MANIFEST.txt", (self.d / "MANIFEST.txt").read_text() + "\n  bench = island\n"); self.sums()
        self.says("would let it save"); self.says("the game code has no IslandRoute")
        self.assertFalse(any("PlayTest" in b for b in c.check_package(self.d)))
        self.accept(c.CODE, TESTA / "code.apk"); self.says("packed without --playtest")

    def test_missing_and_damaged(self):
        shader = next(i.target for i in c.manifest(self.d)[0] if "/shaders/" in i.target)
        (self.d / shader[1:]).unlink(); self.says("missing in the package")
        self.put(c.CODE[1:], (FIVE / c.CODE[1:]).read_bytes()[:-1000]); self.says("not the file in the manifest"); self.says("cannot be read")

    def test_what_is_on_the_card_now(self):                      # Test A's game with Test B's loader: copies are here in case a backup is lost
        old = {i.target: i.old for i in c.targets(c.manifest(FIVE)[0])}
        self.assertEqual(old, {c.LIB: c.sha(TESTA / "libil2cpp.so"), c.CODE: c.sha(TESTA / "code.apk"), c.NRO: c.sha(TESTB)})
        self.assertEqual(c.methods_in_metadata(TESTA / "code.apk"), (c.methods_in_library(TESTA / "libil2cpp.so", TESTA / "libil2cpp.sym.so"), []))

    def test_command_line(self):
        self.addCleanup(setattr, c, "CONFIG_BACKUP", c.CONFIG_BACKUP)
        def call(*a):
            out = io.StringIO()
            with mock.patch.object(sys, "argv", ["x", *map(str, a)]), contextlib.redirect_stdout(out):
                try: c.main(); code = 0
                except SystemExit as e: code = e.code
            return code, out.getvalue()
        items = c.manifest(FIVE)[0]; f = self.d / "card.json"; k = card(items); f.write_text(json.dumps(k))
        code, out = call(FIVE, "--card", f); self.assertEqual(code, 0, out); self.assertIn("10. rename", out); self.assertIn("not needed for the test", out)
        k["files"] |= c.run({a: b for a, b in k["files"].items() if b}, [("rename", c.LIB, c.LIB + ".pre-island")]) | {c.LIB: None}; f.write_text(json.dumps(k))
        code, out = call(FIVE, "--card", f); self.assertEqual(code, 1); self.assertIn("missing", out)
        code, out = call(FIVE, "--card", f, "--rollback"); self.assertEqual(code, 0); self.assertIn(f"1. rename {c.LIB}.pre-island  ->  {c.LIB}", out); self.assertNotIn(" 2.", out)
        code, out = call(FIVE, "--ask"); f.write_text(out); self.assertEqual(call(FIVE, "--card", f)[0], 1); self.assertEqual(call(FIVE, "--card", f, "--rollback")[0], 1)
        g = self.d / "config.txt"; g.write_text(Config.OLD); self.assertEqual(call(FIVE, "--config", g, "--out", self.d / "n")[0], 0); self.assertEqual(c.check_config((self.d / "n").read_text(), 1), [])
        code, out = call(FIVE, "--config", g, "--start", "route"); self.assertEqual(code, 1); self.assertIn("does not know bench = island", out)
        k = card(items); k["files"][c.CONFIG + ".pre-island"] = H(8); f.write_text(json.dumps(k))      # an earlier backup stays
        code, out = call(FIVE, "--card", f); self.assertEqual(code, 1); self.assertIn("config.txt.pre-island: the name is taken", out)
        k["files"] |= {c.CONFIG + ".pre-island2": None}; f.write_text(json.dumps(k))
        code, out = call(FIVE, "--card", f, "--config-backup", ".pre-island2"); self.assertEqual(code, 0, out); self.assertIn("config.txt  ->  /switch/peak-nx/config.txt.pre-island2", out)
        self.assertEqual(call(FIVE, "--config-backup", ".old")[0], 2)
        with self.assertRaises(FileExistsError): call(FIVE, "--config", g, "--out", g)


if __name__ == "__main__": unittest.main()
