"""Parser, comparator and launcher of tools/mp_test.py with synthetic logs (no game is started).

    python3 tools/tests/test_mp_test.py
"""
import contextlib
import io
import json
import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import mp_test  # noqa: E402

TITAN, FODDER, ACCESSORY, PROJECTILE = "82017B8C", "82017D5C", "8201662C", "82018434"
A, B, C = "00000000000000AA", "00000000000000BB", "00000000000000CC"
OBJECTIVE = "4E59E32C47A677DC"


def actor(name, cls=FODDER, pos=(1.0, 2.0, 3.0), hp=10, cp="c1"):
    return (f"[mp][test] cp {cp} actor name={name} class={cls} pos={pos[0]},{pos[1]},{pos[2]} "
            f"hp={hp} raw=0123456789ABCDEF")


def player(slot=0, pos=(0.0, 0.0, 0.0), hp=100, onfoot=1, titan="0", cp="c1"):
    return f"[mp][test] cp {cp} player slot={slot} pos={pos[0]},{pos[1]},{pos[2]} hp={hp} onfoot={onfoot} titan={titan}"


def log(role="host", actors=(), players=(), mojo=50, steps=(), done=True, extra=(), cp="c1", objective=(0,)):
    lines = ["VdSwap #1", f"[mp][test] begin role={role} scenario=fight"]
    lines += [f"[mp][objective] run id={OBJECTIVE} step={i}" for i in objective]
    lines += list(steps) or ['[mp][test] step 1 "wait 2" ok']
    if cp:
        lines += list(actors) + list(players)
        lines += [f"[mp][test] cp {cp} stat mojo={mojo}",
                  f"[mp][test] cp {cp} objective id={OBJECTIVE} step=1/9",
                  f"[mp][test] cp {cp} end actors={len(actors)}"]
    lines += list(extra)
    if done:
        lines.append("[mp][test] done steps=1 failed=0")
    return "\n".join(lines) + "\n"


class Analyse(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)

    def run_logs(self, host, client):
        (self.dir / "h.log").write_text(host)
        (self.dir / "c.log").write_text(client)
        return mp_test.analyse("fight", self.dir / "h.log", self.dir / "c.log")

    def pair(self, host_args, client_args):
        return self.run_logs(log("host", **host_args), log("client", **client_args))

    def assert_fail(self, result, text):
        self.assertFalse(result["passed"])
        everything = result["fails"] + [o for cp in result["checkpoints"] for o in cp["offenders"]]
        self.assertTrue(any(text in f for f in everything), everything)

    def test_parse(self):
        parsed = mp_test.parse_log(log(actors=[actor(A, hp=-1), actor(B, TITAN)], players=[player(titan=B)],
                                       steps=['[lua] [mp][test] step 3 "goto "x"" failed no path']))
        cp = parsed["checkpoints"]["c1"]
        self.assertEqual(cp["actors"][A][0]["pos"], (1.0, 2.0, 3.0))
        self.assertEqual((cp["players"][0]["titan"], cp["mojo"], cp["end"]), (B, 50, 2))
        self.assertEqual(cp["objectives"], {OBJECTIVE: "1/9"})
        self.assertEqual(parsed["steps"][3], {"command": 'goto "x"', "status": "failed", "detail": "no path"})
        self.assertEqual(parsed["begin"], {"role": "host", "scenario": "fight"})
        self.assertEqual(parsed["done"], {"steps": 1, "failed": 0})

    def test_identical_logs_pass(self):
        args = {"actors": [actor(A), actor(B, TITAN)], "players": [player(), player(1, titan=B)]}
        result = self.pair(args, args)
        self.assertTrue(result["passed"], result["fails"])
        self.assertEqual(result["warns"], [])

    def test_within_tolerances(self):
        result = self.pair({"actors": [actor(A)], "players": [player()]},
                           {"actors": [actor(A, pos=(4.0, 2.0, 3.0), hp=10.5)], "players": [player(pos=(2.0, 0, 0))]})
        self.assertTrue(result["passed"], result["fails"])
        self.assertAlmostEqual(result["checkpoints"][0]["drift_max"], 3.0)

    def test_missing_actor(self):
        result = self.pair({"actors": [actor(A), actor(B, TITAN)]}, {"actors": [actor(A)]})
        self.assert_fail(result, "only on the host")
        self.assertEqual(result["checkpoints"][0]["missing"], 1)
        self.assert_fail(self.pair({"actors": []}, {"actors": [actor(C)]}), "only on the client")

    def test_projectile_named_differently_at_one_place_is_not_reported(self):
        """Each machine makes its own shots: one under another name within 4 units of the other is the same shot."""
        result = self.pair({"actors": [actor(A, PROJECTILE)]}, {"actors": [actor(B, PROJECTILE, pos=(2.5, 2.0, 3.0))]})
        self.assertFalse([w for w in result["warns"] if "only on the" in w], result["warns"])

    def test_projectile_without_a_twin_is_still_reported(self):
        host = {"actors": [actor(A, PROJECTILE), actor(C, PROJECTILE, pos=(9.0, 2.0, 3.0))]}
        result = self.pair(host, {"actors": [actor(B, PROJECTILE, pos=(2.5, 2.0, 3.0))]})
        reported = [w for w in result["warns"] if "only on the" in w]
        self.assertEqual(len(reported), 1, result["warns"])
        self.assertIn("only on the host", reported[0])
        self.assertIn("9.00", reported[0])

    def test_hp_differing_at_one_checkpoint_only_warns(self):
        """The dumps are not the same instant: a blow on its way differs at one and is gone at the next."""
        def two(role, first, second):
            done = "[mp][test] done steps=1 failed=0"
            second_cp = [actor(A, hp=second, cp="c2"), "[mp][test] cp c2 stat mojo=50", "[mp][test] cp c2 end actors=1", done]
            return log(role, actors=[actor(A, hp=first)], done=False) + "\n".join(second_cp) + "\n"

        passing = self.run_logs(two("host", 7, 0), two("client", 0, 0))
        self.assertTrue(passing["passed"], passing)
        stuck = self.run_logs(two("host", 7, 7), two("client", 0, 0))
        self.assertFalse(stuck["passed"], stuck)

    def test_drift_hp_titan(self):
        self.assert_fail(self.pair({"actors": [actor(A)]}, {"actors": [actor(A, pos=(4.1, 2.0, 3.0))]}), "drift 3.10")
        self.assert_fail(self.pair({"players": [player()]}, {"players": [player(pos=(2.1, 0, 0))]}), "drift 2.10")
        self.assert_fail(self.pair({"actors": [actor(A)]}, {"actors": [actor(A, hp=9)]}), "hp host 10 client 9")
        self.assert_fail(self.pair({"players": [player(titan=A)]}, {"players": [player(titan=B)]}), "titan host")
        self.assert_fail(self.pair({"players": [player()]}, {"players": []}), "only on the host")

    def test_negative_hp_ignored(self):
        result = self.pair({"actors": [actor(A, hp=-1)]}, {"actors": [actor(A, hp=50)]})
        self.assertTrue(result["passed"], result["fails"])

    def test_warnings_only(self):
        result = self.pair({"actors": [actor(A, ACCESSORY), actor(B, "DEADBEEF")]},
                           {"actors": [actor(B, "DEADBEEF", pos=(90.0, 2.0, 3.0))]})
        self.assertTrue(result["passed"], result["fails"])
        text = "\n".join(result["warns"])
        for expected in ("accessory", "other"):
            self.assertIn(expected, text)

    def test_orbs_in_flight(self):
        orb = actor(A, "82016A6C")
        once = self.pair({"actors": [orb]}, {"actors": []})
        self.assertTrue(once["passed"], once["fails"])
        lasting = self.run_logs(log(actors=[orb], done=False) + "\n" + log(actors=[orb.replace("cp c1", "cp c2")], cp="c2"),
                                log("client", done=False) + "\n" + log("client", cp="c2"))
        self.assertIn("checkpoint c2: 1 difference(s)", lasting["fails"])

    def test_mojo_is_shared(self):
        self.assert_fail(self.pair({"mojo": 1}, {"mojo": 2}), "mojo host 1 client 2")

    def test_mojo_stats_line_fails(self):
        # The "cp <name> stats" line carries the mojo as stat 21: a difference there fails too, the other stats only warn.
        self.assert_fail(self.pair({"extra": ["[mp][test] cp c1 stats 21=50"]},
                                   {"extra": ["[mp][test] cp c1 stats 21=40"]}), "stat 21: host 50 client 40")
        result = self.pair({"extra": ["[mp][test] cp c1 stats 21=50 5=1"]}, {"extra": ["[mp][test] cp c1 stats 21=50 5=2"]})
        self.assertTrue(result["passed"], result["fails"])
        self.assertIn("stat 5: host 1 client 2", "\n".join(result["warns"]))

    def test_checkpoint_missing_and_repeated(self):
        self.assert_fail(self.pair({}, {"cp": None}), "missing on the client")
        late = ["[lua] [mp][test] cp c1 stat mojo=7.0"]
        self.assertEqual(list(mp_test.parse_log(log(extra=late))["checkpoints"]), ["c1"])
        again = [actor(A), "[mp][test] cp c1 end actors=1"]
        self.assertEqual(list(mp_test.parse_log(log(extra=again))["checkpoints"]), ["c1", "c1#2"])
        self.assert_fail(self.run_logs(log(extra=again), log("client")), "c1#2: missing on the client")

    def test_steps_done_fatal(self):
        timeout = ['[mp][test] step 2 "waitfor boss" timeout']
        result = self.pair({"steps": timeout}, {})
        self.assert_fail(result, "waitfor boss")
        self.assertEqual(len(result["failed_steps"]), 1)
        self.assert_fail(self.pair({}, {"done": False}), "client: no done line")
        self.assert_fail(self.pair({"extra": ["[crash] access violation"]}, {}), "[crash] access violation")
        self.assert_fail(self.pair({}, {"extra": ["[fatal] out of memory"]}), "[fatal] out of memory")

    def test_objective_steps(self):
        self.assert_fail(self.pair({"objective": (0, 1)}, {"objective": (0, 2)}), "objective steps differ")
        self.assert_fail(self.pair({"objective": (0,)}, {"objective": ()}), "objective steps differ")
        self.assertTrue(self.pair({"objective": ()}, {"objective": ()})["passed"])

    def test_looping_objective(self):
        loop = (0, 1) * 10
        self.assertTrue(self.pair({"objective": loop}, {"objective": (0, 1, 0)})["passed"])
        self.assertTrue(self.pair({"objective": loop}, {"objective": loop + (0, 1) * 5})["passed"])
        self.assert_fail(self.pair({"objective": loop}, {"objective": (0, 0)}), "objective steps differ")
        # Not looping: the old rule.
        self.assert_fail(self.pair({"objective": tuple(range(10))}, {"objective": (0, 1)}), "objective steps differ")

    def test_checkpoint_objective_step_only_warns(self):
        client = log("client").replace("step=1/9", "step=4/9")
        result = self.run_logs(log(), client)
        self.assertEqual(result["status"], "PASS", result["fails"])
        self.assertIn("step host 1/9 client 4/9", "\n".join(result["warns"]))

    def test_double_reward_function(self):
        host = ("[mp][drop] 00000000000000aa won by player 1\n[mp][drop] 00000000000000BB won by player 2\n"
                "[mp][drop] 00000000000000CC won by player 1\n[mp][drop] 00000000000000CC won by player 2\n")
        client = ("[mp][pickup] took 00000000000000AA\n[mp][pickup] took 00000000000000BB\n"
                  "[mp][pickup] took 00000000000000CC\n[mp][pickup] took 00000000000000DD\n")
        self.assertEqual(mp_test.double_rewards(host, client), [("00000000000000AA", [1]),
                                                               ("00000000000000CC", [1])])
        self.assertEqual(mp_test.double_rewards(host, ""), [])
        self.assertEqual(mp_test.double_rewards("", client), [])

    def test_double_reward_fails(self):
        result = self.pair(dict(extra=["[mp][drop] 00000000000000AA won by player 1"]),
                           dict(extra=["[mp][pickup] took 00000000000000AA", "[mp][pickup] took 00000000000000AA"]))
        self.assertFalse(result["passed"])
        self.assertIn("double reward: item 00000000000000AA won by player 1 and also taken by the client",
                      result["fails"])
        self.assertEqual(sum(f.startswith("double reward") for f in result["fails"]), 1)

    def test_no_double_reward(self):
        # won by the client itself, a level item (no "won by" line) taken by the client, and a dropped item the
        # host did not win taken by no one: none of them is a double reward
        result = self.pair(dict(extra=["[mp][drop] 00000000000000AA won by player 2",
                                       "[mp][pickup] 00000000000000BB of player 2: taken"]),
                           dict(extra=["[mp][pickup] took 00000000000000AA", "[mp][pickup] took 00000000000000BB"]))
        self.assertTrue(result["passed"], result["fails"])
        self.assertFalse(any(f.startswith("double reward") for f in result["fails"]))

    def test_double_reward_without_client_log(self):
        result = self.run_logs(log("host", extra=["[mp][drop] 00000000000000AA won by player 1"]), "")
        self.assertFalse(any(f.startswith("double reward") for f in result["fails"]))

    def test_metrics_and_unreliable(self):
        def pacing(frames, avg, top, over):
            return (f"[gpu] present pacing: {frames} frames, avg {avg} ms, max {top} ms, {over} over 50 ms; "
                    "waiting for the GPU 0.00 ms/frame")

        def corrections(off, moved):
            return f"[mp] client: 3 actors mirrored; characters up to {off} off before the write, {moved} moved"

        host = log(extra=[pacing(300, "2.00", "10.00", 0), pacing(100, "6.00", "64.00", 3)])
        client = log("client", extra=[pacing(300, "2.00", "9.00", 1), corrections("1.50", 5), corrections("3.25", 40)])
        result = self.run_logs(host, client)
        self.assertEqual(result["status"], "PASS", result["fails"])
        h, c = result["metrics"]["host"], result["metrics"]["client"]
        self.assertEqual((h["frames"], h["avg_ms"], h["max_ms"], h["over_50"], h["moved"]), (400, 3.0, 64.0, 3, None))
        self.assertEqual((c["moved"], c["max_off"]), (45, 3.25))
        slow = self.run_logs(host, log("client", extra=[pacing(300, "33.00", "500.00", 30)], done=False))
        self.assertEqual((slow["status"], slow["passed"]), (mp_test.UNRELIABLE, False))
        self.assertIn("client: no done line", slow["fails"])
        with mock.patch("os.cpu_count", return_value=4):
            paths = self.dir / "h.log", self.dir / "h.log"
            busy = mp_test.analyse("fight", *paths, loads=(1.0, 8.5))
            calm = mp_test.analyse("fight", *paths, loads=(4.0, None))
        self.assertEqual(busy["status"], mp_test.UNRELIABLE)
        self.assertNotIn("load", " ".join(calm["unreliable"]))
        text = mp_test.report_markdown([busy])
        self.assertIn("| fight | UNRELIABLE (machine loaded) |", text)
        self.assertIn("| fight | host | - | 400 | 3.00 | 64.00 | 3 | - | - | 1.00 | 8.50 |", text)

    def test_autoplay_stuck(self):
        result = self.run_logs(log(extra=["[mp][test] wait id=6DE1 step=0 check=0 try=0"] * mp_test.STUCK_WAITS), log("client"))
        self.assertEqual(result["status"], mp_test.NOT_EXERCISED)

    def test_no_log(self):
        result = mp_test.analyse("fight", None, self.dir / "none.log")
        self.assertEqual(result["fails"], ["host: no log", "client: no log"])

    def test_compare_command_and_report(self):
        (self.dir / "h.log").write_text(log(actors=[actor(f"{i:016X}") for i in range(15)]))
        (self.dir / "c.log").write_text(log("client"))
        out = self.dir / "out"
        with contextlib.redirect_stdout(io.StringIO()):
            code = mp_test.main(["--compare", str(self.dir / "h.log"), str(self.dir / "c.log"), "--out", str(out)])
            self.assertEqual(mp_test.main(["--compare", str(self.dir / "h.log"), str(self.dir / "h.log"),
                                           "--out", str(self.dir / "same")]), 0)
        self.assertEqual(code, 1)
        text = (out / "report.md").read_text()
        self.assertIn("| fight | FAIL | 0 | c1 | 15 | 0 | 15 |", text)
        self.assertEqual(text.count("only on the host"), mp_test.OFFENDERS_SHOWN)
        self.assertFalse(json.loads((out / "report.json").read_text())["passed"])


# Stands in for tools/run_game.py: records its arguments and writes a run.log where run_game would.
FAKE_RUN_GAME = """
import os, sys, time
from pathlib import Path
runs, profile = Path({runs!r}), sys.argv[1]
folder = runs / ("20260101-000000_" + profile)
n = 1
while folder.exists():  # a later run of the same profile gets its own folder, as the real timestamps would
    folder = runs / ("20260101-000000_%s_%d" % (profile, n))
    n += 1
folder.mkdir(parents=True)
role = profile.rsplit("_", 1)[1]
(folder / "args").write_text("\\n".join(sys.argv[1:]) + "\\n" + os.environ.get("LD_LIBRARY_PATH", ""))
(folder / "run.log").write_text("[mp][test] begin role=%s scenario=fight\\n[mp][test] done steps=0 failed=0\\n" % role)
extra = float(os.environ.get("FAKE_LIFT", 0)) if role == "client" else 0
with open(folder / ("state_%s.tsv" % role), "w") as out:
    for t in range(0, 20000, 50):
        for name, kind, x in (("P0", "82016BD4", 0), ("P1", "82016BD4", 2), ("00000000000000E1", "82017D5C", 4)):
            x += t / 1000  # everybody walks along x
            y = extra if name[0] == "0" else 0
            at = "%.3f %.3f 0" % (x, y)
            out.write("A %d %s %s - %s %s 90 AA 5 0.1 0 4 -1 31 - -1\\n" % (t, name, kind, at, at))
time.sleep(1.5)
"""


class Launch(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.dir = Path(temp.name)
        self.scenarios, self.runs = self.dir / "scenarios", self.dir / "runs"
        self.scenarios.mkdir()
        (self.scenarios / "fight.mpt").write_text(
            "# level: L1_E2\n# timeout: 40\n# client_delay: 1\n# description: a fight\n\nwait 2\n# timeout: 1\n")
        fake = self.dir / "fake_run_game.py"
        fake.write_text(FAKE_RUN_GAME.format(runs=str(self.runs)))
        patch = mock.patch.multiple(mp_test, SCENARIOS=self.scenarios, RUNS=self.runs, RUN_GAME=fake,
                                    OUTPUT=self.dir / "output")
        patch.start()
        self.addCleanup(patch.stop)
        # The result must not depend on how busy this machine is.
        idle = mock.patch.object(mp_test, "load_average", return_value=0.5)
        idle.start()
        self.addCleanup(idle.stop)

    def test_header_and_list(self):
        scenario = mp_test.read_scenario(self.scenarios / "fight.mpt")
        self.assertEqual((scenario["level"], scenario["timeout"], scenario["client_delay"]), ("L1_E2", 40, 1))
        printed = io.StringIO()
        with contextlib.redirect_stdout(printed):
            self.assertEqual(mp_test.main(["--list"]), 0)
        self.assertIn("a fight", printed.getvalue())

    def test_run_pair(self):
        out = self.dir / "out"
        with contextlib.redirect_stdout(io.StringIO()), mock.patch("signal.signal"):
            code = mp_test.main(["--all", "--lag", "80", "--loss", "2", "--out", str(out)])
        self.assertEqual(code, 0, (out / "report.md").read_text())
        self.assertTrue((out / "fight" / "host.log").is_file() and (out / "fight" / "client.log").is_file())
        for role, timeout in (("host", 40), ("client", 54)):
            args = (self.runs / f"20260101-000000_mp_test_{role}" / "args").read_text().splitlines()
            for expected in ("--no-build", "build/CrashOTTRecomp", "boot=level:L1_E2", f"timeout={timeout}",
                             f"env.CRASH_MP_TEST={(self.scenarios / 'fight.mpt').resolve()}",
                             "env.CRASH_MP_OBJECTIVE_PROBE=1", "env.CRASH_MP_LAG=80", "env.CRASH_MP_LOSS=2"):
                self.assertIn(expected, args)
            self.assertIn("env.CRASH_MP_JITTER=20", args)  # not given: the default still applies
            if sys.platform.startswith("linux"):
                self.assertTrue(args[-1].startswith(str(mp_test.ROOT / "dist")))

    def run_one(self, *arguments, header=""):
        if header:
            path = self.scenarios / "fight.mpt"
            path.write_text(header + path.read_text())
        out = self.dir / "out"
        with contextlib.redirect_stdout(io.StringIO()), mock.patch("signal.signal"):
            code = mp_test.main(["fight", "--out", str(out), *arguments])
        return code, json.loads((out / "report.json").read_text())["scenarios"][0]

    def test_state_fails_the_run(self):
        with mock.patch.dict("os.environ", FAKE_LIFT="1.5"):
            code, result = self.run_one()
        self.assertEqual((code, result["status"]), (1, "FAIL"))
        self.assertIn("height", result["fails"][0])

    def test_controls_have_to_be_reported(self):
        # The fake game marks no "fault client ...": every control is absent.
        code, result = self.run_one(header="# controls: yes\n")
        self.assertEqual((code, result["status"]), (1, mp_test.NOT_EXERCISED))
        self.assertIn("control lift did not run", result["missing"])

    def test_env_header(self):
        path = self.scenarios / "fight.mpt"
        path.write_text("# env: CRASH_A=1 CRASH_B=two\n" + path.read_text())
        self.assertEqual(mp_test.read_scenario(path)["env"], ["CRASH_A=1", "CRASH_B=two"])

    def test_fps_and_env_per_side(self):
        code, result = self.run_one("--fps-host", "30", "--fps-client", "45", "--env-host", "CRASH_H=1",
                                    "--env-client", "CRASH_C=2", "--env", "CRASH_BOTH=3", header="# env: CRASH_SCN=4\n")
        self.assertEqual(result["fps"], {"host": 30, "client": 45})
        args = {role: (self.runs / f"20260101-000000_mp_test_{role}" / "args").read_text().splitlines() for role in ("host", "client")}
        self.assertIn("fps_limit=30", args["host"])
        self.assertIn("fps_limit=45", args["client"])
        self.assertNotIn("fps_limit=45", args["host"])
        self.assertNotIn("fps_limit=30", args["client"])
        for role, own in (("host", "CRASH_H=1"), ("client", "CRASH_C=2")):
            other = "CRASH_C=2" if role == "host" else "CRASH_H=1"
            self.assertIn(f"env.{own}", args[role])
            self.assertNotIn(f"env.{other}", args[role])
            for shared in ("CRASH_BOTH=3", "CRASH_SCN=4"):
                self.assertIn(f"env.{shared}", args[role])
        text = (self.dir / "out" / "report.md").read_text()
        self.assertIn("| fight | host | 30 |", text)
        self.assertIn("| fight | client | 45 |", text)

    def test_fps_default_is_the_profiles(self):
        code, result = self.run_one()
        self.assertEqual(result["fps"], {"host": mp_test.profile_fps("mp_test_host"),
                                         "client": mp_test.profile_fps("mp_test_client")})
        args = (self.runs / "20260101-000000_mp_test_host" / "args").read_text().splitlines()
        self.assertFalse(any(a.startswith("fps_limit=") for a in args))

    def test_bad_env_and_fps_rejected(self):
        for bad in (["--env-host", "NOVALUE"], ["--env-client", "=1"], ["--fps-host", "0"], ["--fps-client", "fast"]):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                mp_test.main(["fight", *bad])

    def test_not_exercised(self):
        code, result = self.run_one(header="# require: moving_enemies=5\n")
        self.assertEqual((code, result["status"]), (1, mp_test.NOT_EXERCISED))

    def test_solo(self):
        code, result = self.run_one(header="# solo: yes\n# require: moving_enemies=1\n")
        self.assertEqual((code, result["fails"]), (0, []))
        self.assertFalse(any("client" in p.name for p in self.runs.iterdir()))

    def test_loaded_levels(self):
        event = "[test] event level_start (frame 10, input clock 1.00 s, tick 5): {} (index {})"
        boot = "[test] boot: straight into level L1_E1 (no save)"
        self.assertEqual(mp_test.loaded_levels(boot + "\n"), ["L1_E1"])
        # With the event as well, the boot line (the same first level) is not counted twice.
        text = boot + "\n" + event.format("L1_E1", 0) + "\n" + event.format("L1_E2", 1) + "\n"
        self.assertEqual(mp_test.loaded_levels(text), ["L1_E1", "L1_E2"])
        self.assertEqual(mp_test.loaded_levels("nothing here\n"), [])

    def test_playthrough_levels_crash_and_stuck_wait(self):
        event = "[test] event level_start (frame {f}, input clock 1.00 s, tick 5): {level} (index {i})"
        host = log("host", extra=[event.format(f=10, level="L1_E1", i=0), event.format(f=900, level="L1_E2", i=1),
                                  "[mp][test] wait id=00000000000000AB step=3 check=0 try=0"])
        client = log("client", extra=[event.format(f=10, level="L1_E1", i=0), "[fatal] device lost"])
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "h.log").write_text(host)
            (Path(folder) / "c.log").write_text(client)
            result = mp_test.analyse("fight", Path(folder) / "h.log", Path(folder) / "c.log")
        play = result["playthrough"]
        self.assertEqual(play["levels"], {"host": ["L1_E1", "L1_E2"], "client": ["L1_E1"]})
        self.assertEqual(play["fatal"], {"host": 0, "client": 1})
        self.assertEqual(play["stuck"], {"host": "wait id=00000000000000AB step=3 (x1)"})
        self.assertFalse(play["objectives_differ"])
        row = mp_test.playthrough_row({"scenario": "fight", "playthrough": play, "level": "L1_E1"})
        self.assertEqual(row[1:8], ["L1_E1", "L1_E1 > L1_E2", "L1_E1", "no", 0, 1, "host: wait id=00000000000000AB step=3 (x1)"])
        self.assertIn("## Playthrough", mp_test.report_markdown([result]))

    def test_level_option_overrides_the_header(self):
        code, result = self.run_one("--level", "L1_E3")
        args = (self.runs / "20260101-000000_mp_test_host" / "args").read_text().splitlines()
        self.assertIn("boot=level:L1_E3", args)
        self.assertEqual((result["level"], result["level_forced"]), ("L1_E3", True))
        text = (self.dir / "out" / "report.md").read_text()
        self.assertIn("| fight | L1_E3 (--level) | none logged | none logged | yes |", text)

    def test_bad_level_name_rejected(self):
        for bad in ("L1 E2", "L1-E2", ""):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                mp_test.main(["fight", "--level", bad])

    def host_args(self, role="host"):
        return (self.runs / f"20260101-000000_mp_test_{role}" / "args").read_text().splitlines()

    def test_default_network_is_realistic_and_reported(self):
        code, result = self.run_one()
        args = self.host_args()
        for expected in ("env.CRASH_MP_LAG=60", "env.CRASH_MP_JITTER=20", "env.CRASH_MP_LOSS=1"):
            self.assertIn(expected, args)
        network = {"lag": 60, "jitter": 20, "loss": 1}
        self.assertEqual(result["network"], {"host": network, "client": network})
        self.assertIn("- fight: host lag 60 ms, jitter 20 ms, loss 1 %; client lag 60 ms, jitter 20 ms, loss 1 %",
                      (self.dir / "out" / "report.md").read_text())

    def test_zero_turns_the_network_off(self):
        code, result = self.run_one("--lag", "0", "--jitter", "0", "--loss", "0")
        args = self.host_args()
        for expected in ("env.CRASH_MP_LAG=0", "env.CRASH_MP_JITTER=0", "env.CRASH_MP_LOSS=0"):
            self.assertIn(expected, args)
        self.assertEqual(result["network"]["host"], {"lag": 0, "jitter": 0, "loss": 0})

    def test_scenario_env_and_flags_win_over_the_defaults(self):
        code, result = self.run_one("--loss", "2", "--env-client", "CRASH_MP_LOSS=3", header="# env: CRASH_MP_LAG=5\n")
        host, client = self.host_args(), self.host_args("client")
        self.assertIn("env.CRASH_MP_LAG=5", host)  # the scenario's own line beats the default
        self.assertNotIn("env.CRASH_MP_LAG=60", host)
        self.assertIn("env.CRASH_MP_LOSS=2", host)  # --loss
        self.assertIn("env.CRASH_MP_LOSS=3", client)  # --env-client beats --loss
        self.assertNotIn("env.CRASH_MP_LOSS=2", client)
        self.assertEqual(result["network"], {"host": {"lag": 5, "jitter": 20, "loss": 2},
                                             "client": {"lag": 5, "jitter": 20, "loss": 3}})

    def test_all_levels_runs_each_level_in_its_folder(self):
        assets = self.dir / "assets"
        for name in ("L1_E1", "L1_E2", "AI_pathfind"):
            (assets / "levels" / name).mkdir(parents=True)
        out = self.dir / "out"
        with contextlib.redirect_stdout(io.StringIO()), mock.patch("signal.signal"), \
                mock.patch.object(mp_test, "ASSETS", assets):
            mp_test.main(["fight", "--all-levels", "--out", str(out)])
        self.assertTrue((out / "L1_E1" / "fight" / "host.log").is_file())
        self.assertTrue((out / "L1_E2" / "fight" / "client.log").is_file())
        self.assertFalse((out / "AI_pathfind").exists())
        text = (out / "report.md").read_text()
        self.assertIn("## Levels", text)
        self.assertIn("| L1_E1 | atascado |", text)
        self.assertIn("| L1_E2 | atascado |", text)
        self.assertIn("## L1_E2/fight", text)

    def test_all_levels_needs_the_game_files_and_no_other_level(self):
        with contextlib.redirect_stderr(io.StringIO()), mock.patch.object(mp_test, "ASSETS", self.dir / "nothing"):
            with self.assertRaises(SystemExit):
                mp_test.main(["fight", "--all-levels"])
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            mp_test.main(["fight", "--all-levels", "--level", "L1_E2"])


class Network(unittest.TestCase):
    def options(self, **given):
        values = {"lag": None, "jitter": None, "loss": None, "env": [], "env_host": [], "env_client": []}
        return SimpleNamespace(**{**values, **given})

    def test_defaults_flags_and_env_order(self):
        scenario = {"env": []}
        self.assertEqual(mp_test.network(scenario, self.options(), "host"), {"lag": 60, "jitter": 20, "loss": 1})
        self.assertEqual(mp_test.network(scenario, self.options(lag=0), "host")["lag"], 0)
        scenario = {"env": ["CRASH_MP_LAG=5"]}
        self.assertEqual(mp_test.network(scenario, self.options(lag=80), "host")["lag"], 5)
        values = mp_test.network(scenario, self.options(env=["CRASH_MP_LAG=7"], env_host=["CRASH_MP_LOSS=4"]), "host")
        self.assertEqual((values["lag"], values["loss"]), (7, 4))
        self.assertEqual(mp_test.network(scenario, self.options(env_host=["CRASH_MP_LOSS=4"]), "client")["loss"], 1)
        self.assertEqual(mp_test.network({"env": ["CRASH_OTHER=9"]}, self.options(), "host")["lag"], 60)

    def test_delay_is_lag_plus_jitter(self):
        self.assertEqual(mp_test.delay_of({"lag": 60, "jitter": 20, "loss": 1}), 80)
        self.assertEqual(mp_test.delay_of({"lag": 5, "jitter": "x", "loss": 0}), 5)

    def test_compare_does_not_invent_a_network(self):
        with tempfile.TemporaryDirectory() as folder:
            folder = Path(folder)
            (folder / "h.log").write_text(log())
            (folder / "c.log").write_text(log("client"))
            with contextlib.redirect_stdout(io.StringIO()):
                mp_test.main(["--compare", str(folder / "h.log"), str(folder / "c.log"), "--out", str(folder / "out")])
            result = json.loads((folder / "out" / "report.json").read_text())["scenarios"][0]
            self.assertIsNone(result["network"])
            self.assertIn("not known", (folder / "out" / "report.md").read_text())


class Levels(unittest.TestCase):
    def result(self, host=None, client=None, fatal=(0, 0), fails=()):
        levels = {side: list(names) for side, names in (("host", host), ("client", client)) if names is not None}
        return {"fails": list(fails), "playthrough": {"levels": levels, "fatal": dict(zip(("host", "client"), fatal))}}

    def test_verdicts(self):
        two = ["L1_E1", "L1_E2"]
        self.assertEqual(mp_test.level_verdict(self.result(two, two)), "terminado")
        self.assertEqual(mp_test.level_verdict(self.result(two, ["L1_E1"])), "atascado")
        self.assertEqual(mp_test.level_verdict(self.result(two, two, fatal=(0, 1))), "cerrado")
        self.assertEqual(mp_test.level_verdict(self.result(two, two, fails=["client: no log"])), "cerrado")
        self.assertEqual(mp_test.level_verdict(self.result(client=two)), "cerrado")


class Screenshots(unittest.TestCase):
    def test_pruning(self):
        with tempfile.TemporaryDirectory() as folder, mock.patch.object(mp_test, "RUNS", Path(folder)), \
                mock.patch.object(mp_test, "FAILED_RUNS_WITH_PICTURES", 2):
            def pair(stamp, passed):
                runs = [Path(folder) / f"{stamp}_mp_test_{side}" for side in ("host", "client")]
                for run in runs:
                    run.mkdir()
                    (run / "screenshot_00001.png").write_bytes(b"x")
                    (run / "run.log").write_text("log")
                mp_test.prune_screenshots(runs, passed)
                return runs

            def pictures(runs):
                return [(run / "screenshot_00001.png").exists() for run in runs]

            passed = pair("1", True)
            failed = [pair(stamp, False) for stamp in "234"]
            self.assertEqual(pictures(passed), [False, False])
            self.assertEqual([pictures(runs) for runs in failed], [[False, False], [True, True], [True, True]])
            self.assertTrue(all((run / "run.log").exists() for runs in [passed, *failed] for run in runs))


if __name__ == "__main__":
    unittest.main()
