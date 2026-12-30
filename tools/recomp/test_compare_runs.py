#!/usr/bin/env python3
"""Tests for compare_runs.py on made-up logs (python3 tools/recomp/test_compare_runs.py). Every number here is invented:
they check how the script reads and refuses, and say nothing about the game. The last class uses the real logs if there."""
import re, subprocess, sys, tempfile, unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
CONSOLE = HERE.parents[1] / "scratch/recomp/console"
GRAPHICS = "Unity: [peak-nx] graphics set: made up"


def window(main=20.0, draws=2000, tris=2000, indirect=0, shadow=(8.0, 200, 340), clock=1.0, fps=20.0, shaded=None, prepass=None, passes=1.0, total=True):
    """Five seconds of log. Indirect draws are in the draw count, but bring no triangles, as in the loader's gpu_prof.c."""
    more = lambda k: f", shaded {k[0]} k vertices, {k[1]} k pixels; {k[2]} k triangles on screen" + (f" of {k[3]} k drawn" if len(k) > 3 else "") if k else ""
    row = lambda ms, size, col, n, dep, d, t, end="", comp="", p=1.0: f"[gpu]   {ms:6.2f} ms  {size[0]:4} x {size[1]:<4} color {col} x{n} depth {dep} samples 1{comp}: {p:.1f} passes, {d} draws, {t} k triangles{end}"
    rows = [row(main, (640, 360), 122, 2, 126, draws, tris, (", 700 indirect" if shaded and len(shaded) > 3 and indirect else "") + more(shaded), p=passes), row(shadow[0], (1536, 1536), 0, 0, 124, shadow[1], shadow[2], more(shaded and (500, 0, 200))),
            row(5.5 * clock, (160, 90), 0, 0, 0, 0, 0, comp=" COMPUTE"), row(2.5 * clock, (1280, 720), 122, 2, 0, 1, 0)]
    ms = main + shadow[0] + 8 * clock
    if prepass: rows.append(row(prepass, (640, 360), 0, 0, 126, indirect, 0, p=2.0)); ms += prepass
    return "\n".join([f"[fps] {fps} fps over 300 frames; worst 60 ms; 300 over 34 ms, 9 over 50",
                      f"[gpu] a frame: {ms + 0.5:.1f} ms from first pass to last, {ms:.1f} ms inside passes, {draws + shadow[1]} draws, {tris + shadow[2]} k triangles" +
                      (f", {indirect} indirect, 9 dispatches" if total else ""), *rows])


def start(*windows, level="Level_7", test=()):
    lines = ["[boot] === PEAK for Switch, made up ===", GRAPHICS, *(f"Unity: [peak-nx] render_test: {t}" for t in test), f"Unity: Loading Level: {level}", *windows]
    return "\n".join(lines) + "\n"


HID = dict(draws=900, tris=5, indirect=700, main=12.0, prepass=3.0)      # what a window looks like with occlusion culling


class Made(unittest.TestCase):
    def run_it(self, base, new, *args):
        with tempfile.TemporaryDirectory() as d:
            for n, t in (("b", base), ("n", base + new)):
                (Path(d) / n).mkdir(); (Path(d) / n / "debug.log").write_text(t)
            p = subprocess.run([sys.executable, "-B", str(HERE / "compare_runs.py"), f"{d}/n", "--base", f"{d}/b", *args], capture_output=True, text=True)
        self.assertNotIn("Traceback", p.stderr)
        return p.stdout + p.stderr

    def value(self, out, name):                            # of the last table: the pairs come last
        return re.findall(rf"(?m)^  {re.escape(name)} +(.*)$", out)[-1].split()

    base = start(*[window()] * 3)

    def test_direct_runs_still_compare(self):
        out = self.run_it(self.base, start(*[window(main=15.0)] * 3))
        self.assertIn("1 with a like one in build A", out)
        self.assertEqual(self.value(out, "depth prepass + main")[:3], ["20.00", "15.00", "-5.00"])

    def test_indirect_is_never_matched_by_triangles(self):
        # even when the triangles that are counted happen to fit an earlier view
        out = self.run_it(self.base, start(*[window(indirect=700, main=10.0)] * 3, test=["occlusion=1"]))
        self.assertNotIn("like one in build", out); self.assertNotIn("less", out)
        self.assertIn("3 of 3 island windows hold indirect draws", out); self.assertIn("no comparison was possible", out)
        self.assertIn("not known", out)

    def test_indirect_in_an_earlier_run_is_no_reference(self):
        occ = start(*[window(indirect=700, main=10.0)] * 3, test=["occlusion=1"])
        out = self.run_it(occ, start(*[window()] * 3))
        self.assertNotIn("like one in build", out); self.assertIn("no comparison was possible", out)

    def test_same_spot(self):
        new = start(*[window()] * 3) + start(*[window(**HID)] * 3, test=["occlusion=1"])
        out = self.run_it(self.base, new, "--same-spot", "n.1#1=n.2#1")
        self.assertEqual(self.value(out, "depth prepass + main")[:3], ["20.00", "15.00", "-5.00"])      # the separate prepass is counted in
        self.assertIn("less (hint)", out); self.assertIn("not known: the triangles of indirect", out)
        self.assertIn("how much was culled is not known", out)

    def test_counters(self):
        a, b = window(shaded=(3000, 400, 900)), window(**HID, shaded=(1200, 390, 500))
        out = self.run_it(self.base, start(*[a] * 2) + start(*[b] * 2, test=["occlusion=1"]), "--same-spot", "n.1#1=n.2#1")
        self.assertIn("k vertices shaded 3000 -> 1200", out); self.assertIn("k triangles on screen 900 -> 500", out)
        self.assertNotIn("like one in build A", out.replace("0 with a like one in build A", ""))       # counters on: not against runs without

    def test_counters_of_the_newer_loader(self):
        a, b = window(shaded=(3000, 400, 900, 2000)), window(**HID, shaded=(1200, 390, 500, 800))
        out = self.run_it(self.base, start(*[a] * 2) + start(*[b] * 2, test=["occlusion=1"]), "--same-spot", "n.1#1=n.2#1")
        self.assertIn("k triangles drawn 2000 -> 800", out); self.assertIn("700 a frame, in depth prepass + main)", out)

    def refused(self, a, b, why, la="Level_7", lb="Level_7"):
        out = self.run_it(self.base, start(*a, level=la) + start(*b, level=lb, test=["occlusion=1"]), "--same-spot", "n.1#1=n.2#1")
        self.assertIn("NOT COMPARED, " + why, out); self.assertNotIn("before", out.split("===== the same spot")[1].split("\nkeep")[0])
        self.assertIn("no comparison was possible", out)

    def test_refusals(self):
        a, b = [window()] * 2, [window(**HID)] * 2
        self.refused(a, b, "another level", lb="Level_8")
        self.refused(a, [window(**HID, clock=1.5)] * 2, "another clock")
        self.refused(a, [window(**HID, shaded=(1, 1, 1))] * 2, "gpu_profile = 2 in only one")
        self.refused(a, b[:1], "not standing still")
        self.refused(a, [window(**HID, shadow=(8.0, 200, 900))] * 2, "the shadow maps differ")
        self.refused(a, [window(draws=900, tris=900)] * 2, "the main pass drew something else")

    def test_other_shadow_work_takes_the_verdict_from_the_total(self):
        new = start(*[window()] * 2) + start(*[window(**HID, shadow=(4.0, 200, 250))] * 2, test=["occlusion=1"])
        out = self.run_it(self.base, new, "--same-spot", "n.1#1=n.2#1")
        for n in ("shadow map", "GPU, first to last", "frame time"): self.assertIn("no verdict", " ".join(self.value(out, n)))
        self.assertIn("less", self.value(out, "GPU without shadow map"))

    def part(self, word, moved="0.02 m 0.1", at="1.0 2.0 3.0 facing 90 5", **k):
        return f"[bench] == ab {word}: 50.00 ms a frame, moved {moved} deg, at {at}\n" + window(**k).split("\n", 1)[1]

    def switched(self, out):                               # only that table, which comes before the ones against other runs
        return re.split(r"(?m)^overclocked, heavy", out[out.index("switched on and off"):])[0]

    def test_switched_in_one_run(self):
        # the pictures get slower all the time (the sun): only neighbours are compared, so the 2 ms still show
        parts = []
        for i in range(8): parts += [self.part("base", main=20 + i), self.part("haze=1", main=22.5 + i)]
        out = self.run_it(self.base, start(window(), *parts))
        self.assertIn("8 times", out); v = self.value(self.switched(out), "depth prepass + main")
        self.assertEqual((v[2], v[4]), ("+2.00", "MORE")); self.assertNotIn("benchmark", out)

    def test_switched_parts_that_do_not_count(self):
        b = self.part("base")
        out = self.run_it(self.base, start(window(), b, self.part("haze=1", moved="2.00 m 0.1"), b, self.part("haze=1", at="50.0 2.0 3.0 facing 90 5"), b))
        self.assertIn("1 left out", out); self.assertIn("no statement", out)
        self.assertIn("no statement", self.run_it(self.base, start(window(), b, self.part("haze=1", clock=1.5), b)))

    def test_no_haze_draws_the_720p_pass_with_one_output(self):
        plain = lambda s: s.replace("1280 x 720  color 122 x2", "1280 x 720  color 122 x1")     # as island6 does without haze
        out = self.run_it(self.base, start(window(), *[plain(self.part("base")), self.part("haze=1", main=22.0)] * 4, plain(self.part("base"))))
        self.assertNotIn("left out", out); self.assertEqual(self.value(self.switched(out), "depth prepass + main")[2], "+2.00")
        self.assertIn("overclocked", out)

    def test_switched_occlusion(self):
        parts = [self.part("base"), self.part("occlusion=1", **HID)] * 5
        out = self.run_it(self.base, start(window(), *parts))
        self.assertEqual(self.value(self.switched(out), "depth prepass + main")[2], "-5.00"); self.assertIn("draws indirectly", out)
        self.assertIn("main pass and prepass: 2000 -> 1600", out)

    def test_words_together(self):
        out = self.run_it(self.base, start(window(), *[self.part("base"), self.part("fade=0", draws=700), self.part("base"), self.part("fade=0+occlusion=1", **HID)] * 4, self.part("base")))
        self.assertIn("fade=0: 4 times", out); self.assertIn("fade=0+occlusion=1: 4 times", out); self.assertIn("main pass and prepass: 2000 -> 700", out)

    def route(self, main=20.0, words=("haze=1", 2.0), end="done", scale="0.50", at="16.0 3.0 -373.0", **k):
        parts, away = [], dict(main=main / 2, tris=300, draws=400)
        for i in range(4):
            for name, face, kw in (("mountain", "0 345", dict(main=main)), ("away", "180 0", away)):
                for word in ("base", words[0], "base"):
                    more = dict(k, **kw); more["main"] += (words[1] if word != "base" else 0) + 0.05 * (i % 2)
                    parts.append(self.part(word, at=f"{at} facing {face}, view {name}", **more))
        return start(f"Unity: [PLAY] route: Level_144, render scale {scale}, lod 0.85, shadows 75 m x1", *parts, f"Unity: [peak-nx] route: {end}", level="Level_144")

    def test_route_has_a_table_for_each_view(self):
        out = self.run_it(self.base, self.route())
        for v in ("mountain", "away"): self.assertIn(f"haze=1: 4 times, view {v}", out)
        self.assertNotIn("did not finish", out); self.assertNotIn("benchmark", out); self.assertNotIn("left out", out)
        self.assertIn("did not finish: a button was pressed", self.run_it(self.base, self.route(end="a button was pressed")))

    def test_route_without_options_shows_each_pass(self):
        log = self.route(words=("base", 0.0), shaded=(4000, 460.8, 500, 2000)).replace("460.8 k", "461 k")
        out = self.run_it(self.base, log); far = out[out.index("view away by itself"):]
        row = re.search(r"(?m)^  depth prepass +640x360 .*$", out[out.index("view mountain by itself: 12 parts, overclocked"):])[0].split("|")[1].split()
        self.assertEqual(row, ["4000", "500", "25%", "461", "2.0", "5.0", "43.4"])       # 20 ms over 4000 k vertices and 461 k pixels
        self.assertIn("ns/vertex", far); self.assertNotIn("switched on and off", out); self.assertNotIn("no comparison was possible", out)

    def test_which_shader_covers_the_screen(self):               # the line as gpu_prof.c writes it (test_gpu_prof.c)
        line = "[shader]   5.00 ms   640 x 360  color 122 depth 126 subpass 1: d0aa6218672cf5ab 3 words, blend 1 6>7, depth write 0 test 6, cull 0: 200.0 draws, 3000 triangles, 7000 vertices, 460800 pixels"
        log = self.route(words=("base", 0.0)); self.assertNotIn("by shader", self.run_it(self.base, log))
        log = re.sub(r"(?m)^(\[gpu\]   .*COMPUTE.*)$", lambda m: m[1] + "\n" + line, log); self.assertIn("[shader]", log)
        out = self.run_it(self.base, log)
        self.assertEqual(out.count("by shader"), 2)
        self.assertRegex(out, r"640x360 +2  d0aa6218672cf5ab   5.00     200    3000      460.8    2.00  blend 1 6>7, depth write 0 test 6, cull 0")

    def test_two_builds_on_the_route(self):
        out = self.run_it(self.route(), self.route(main=17.0)); cut = out[out.index("\nview mountain:"):]
        self.assertIn("(now, 8 parts)", cut.split("\n\n")[0])          # only those without an option
        near, far = cut.split("\nview away:")
        self.assertEqual((self.value(near, "depth prepass + main")[2], self.value(near, "depth prepass + main")[4]), ("-3.00", "less"))
        self.assertEqual(self.value(re.split("\n\n", far)[0], "depth prepass + main")[2], "-1.50")
        same = self.run_it(self.route(), self.route()); self.assertNotIn("less", same[same.index("\nview mountain:"):].split("\n\n")[0])

    def test_routes_that_do_not_compare(self):
        for why, k in (("another clock", dict(clock=1.5)), ("other settings", dict(scale="0.60")), ("the camera stood more than 2 m away", dict(at="21.0 3.0 -373.0"))):
            out = self.run_it(self.route(), self.route(**k)); self.assertEqual(out.count("not compared: " + why), 2, why)
        out = self.run_it(self.route(), self.route().replace("Level_144\n", "Level_145\n")); self.assertIn("not compared: another level", out)

    def test_unknown_view(self):
        self.assertIn("no such view", self.run_it(self.base, start(*[window()] * 2), "--same-spot", "n.1#1=n.9#9"))

    def test_occlusion_that_did_not_start_and_indirect_unasked(self):
        self.assertIn("it was not at work there", self.run_it(self.base, start(*[window()] * 3, test=["occlusion=1"])))
        self.assertIn("indirect draws without occlusion=1", self.run_it(self.base, start(*[window(indirect=700)] * 3)))

    def test_a_log_without_the_indirect_count_is_not_trusted(self):
        out = self.run_it(self.base, start(*[window(total=False)] * 3))
        self.assertNotIn("like one in build", out)

    def test_test_settings_are_no_reference_for_the_default(self):
        out = self.run_it(self.base + start(*[window()] * 3, test=["foliage=1"]), start(*[window()] * 3))
        self.assertIn("TEST foliage=1", out); self.assertEqual(out.count("1 with a like one"), 2)       # two builds, kept apart
        self.assertNotIn("like one in build", self.run_it(self.base, start(*[window()] * 3, test=["lod=0.6"])))


@unittest.skipUnless((CONSOLE / "7/debug.log").exists(), "no logs from the console here")
class Real(unittest.TestCase):
    def run_it(self, *args):
        p = subprocess.run([sys.executable, "-B", str(HERE / "compare_runs.py"), *map(str, args)], capture_output=True, text=True)
        self.assertNotIn("Traceback", p.stderr)
        return p.stdout + p.stderr

    def test_baseline(self):
        out = self.run_it("--baseline", "--base", CONSOLE / "6", "--base", CONSOLE / "7")
        self.assertIn("22.27    13.99     7.90", out); self.assertIn("57.10    41.10    30.80", out)
        self.assertNotIn("not known", out)

    def test_a_run_against_itself(self):
        out = self.run_it("--baseline", "--base", CONSOLE / "7", "--same-spot", "7.5#15=7.5#15")
        self.assertIn("+0.00", out); self.assertNotIn("less", out.split("===== the same spot")[1].split("fewer")[0]); self.assertNotIn("MORE", out)

    def test_different_views_are_refused(self):
        out = self.run_it("--baseline", "--base", CONSOLE / "7", "--same-spot", "7.5#15=7.6#10", "7.5#15=7.5#18", "7.6#5=7.6#12")
        self.assertIn("another level", out); self.assertEqual(out.count("NOT COMPARED"), 3)


if __name__ == "__main__":
    unittest.main()
