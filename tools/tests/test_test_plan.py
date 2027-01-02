"""Matrix rules of tools/test_plan.py (no git, no game is started).

    python3 tools/tests/test_test_plan.py
"""
import contextlib
import io
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import test_plan as tp  # noqa: E402

RUN_TOML = """\
[defaults]
timeout = 0

[profiles.boot]
test = true

[profiles.menu]
test = true
input = [
  [2, "DOWN"],
]

[profiles.direct_level]
test = true
"""


def level_of(*paths, touched=lambda path: []):
    return max(tp.judge(p, touched).rank for p in paths)


class JudgeTest(unittest.TestCase):
    def test_docs_and_templates_need_nothing(self):
        for p in ("CONTRIBUTING.md", "ROADMAP.md", ".claude/settings.json",
                  ".github/ISSUE_TEMPLATE/bug_report.md", ".github/pull_request_template.md"):
            self.assertEqual(tp.judge(p).rank, tp.NONE, p)

    def test_tools_and_unit_tests(self):
        for p in ("tools/mp_state.py", "tools/mp_test.py", "tools/objective_compare.py", "tools/tests/test_mp_state.py",
                  "tests/unit/test_native.py"):
            self.assertEqual(tp.judge(p).rank, tp.UNIT, p)

    def test_online_scenario_runs_only_that_scenario(self):
        match = tp.judge("tests/online/drops_ko.mpt")
        self.assertEqual(match.rank, tp.SCENARIO)
        self.assertEqual(match.cmds, ["python tools/mp_test.py drops_ko"])

    def test_launcher_and_packaging(self):
        self.assertEqual(tp.judge("launcher/xiso.cpp").rank, tp.UNIT)
        self.assertEqual(tp.judge("tools/make_installer.py").rank, tp.UNIT)

    def test_window_and_renderer_boot_offscreen_and_shown(self):
        match = tp.judge("runtime/gpu/rhi_vulkan.cpp")
        self.assertEqual(match.rank, tp.BOOT)
        self.assertEqual(match.cmds, [tp.BOOT_CMD, tp.BOOT_SHOW_CMD])

    def test_runtime_area_boots_and_runs_its_profile(self):
        match = tp.judge("runtime/audio/mixer.cpp")
        self.assertEqual(match.rank, tp.BOOT)
        self.assertEqual(match.cmds, [tp.BOOT_CMD, "python tools/run_game.py audio_surround"])
        self.assertEqual(tp.judge("runtime/xex_image/loader.cpp").cmds, [tp.BOOT_CMD])

    def test_online_code_is_quick_and_lobby_is_stronger(self):
        self.assertEqual(tp.judge("runtime/online/mp_actions.cpp").cmds, [tp.QUICK_CMD])
        core = tp.judge("runtime/online/mp_net.cpp")
        self.assertEqual(core.rank, tp.QUICK)
        self.assertIn(f"before closing the round: {tp.FULL_CMD}", core.notes)
        lobby = tp.judge("runtime/online/mp_lobby.cpp")
        self.assertEqual(lobby.rank, tp.LOBBY)
        self.assertIn("python tests/online/security.py", lobby.cmds)
        self.assertEqual(tp.judge("runtime/online/mp_nat.h").rank, tp.LOBBY)

    def test_unknown_path_falls_back_to_boot(self):
        match = tp.judge("something/new.cpp")
        self.assertEqual(match.rank, tp.BOOT)
        self.assertEqual(match.cmds, [tp.BOOT_CMD])

    def test_runner_touches_boot_plus_profile(self):
        touched = lambda path: ["menu"]  # noqa: E731
        self.assertEqual(tp.judge("config/run.toml", touched).cmds,
                         [tp.BOOT_CMD, "python tools/run_game.py menu"])
        self.assertEqual(tp.judge("tools/run_game.py").cmds, [tp.BOOT_CMD])

    def test_highest_level_wins(self):
        self.assertEqual(level_of("docs/a.md", "tools/mp_state.py"), tp.UNIT)
        self.assertEqual(level_of("docs/a.md", "runtime/online/mp_lobby.cpp", "tools/mp_state.py"), tp.LOBBY)
        self.assertEqual(level_of("CONTRIBUTING.md"), tp.NONE)


class ProfilesTest(unittest.TestCase):
    def test_changed_lines_from_zero_context_diff(self):
        diff = "@@ -10,0 +11,2 @@ x\n+a\n+b\n@@ -40 +42 @@\n-old\n+new\n@@ -60,2 +0,0 @@\n-x\n-y\n"
        self.assertEqual(tp.changed_lines(diff), {11, 12, 42, 0})

    def test_profile_sections_containing_changed_lines(self):
        self.assertEqual(tp.profiles_in(RUN_TOML, tp.changed_lines("@@ -1 +9,2 @@\n")), ["menu"])
        self.assertEqual(tp.profiles_in(RUN_TOML, {1, 2}), [])          # [defaults]
        self.assertEqual(tp.profiles_in(RUN_TOML, {14}), ["direct_level"])

    def test_array_lines_do_not_start_a_section(self):
        # line 10 is an indented array entry and line 11 a closing "]" inside [profiles.menu]
        self.assertEqual(tp.profiles_in(RUN_TOML, {10}), ["menu"])
        self.assertEqual(tp.profiles_in(RUN_TOML, {11}), ["menu"])


class CliTest(unittest.TestCase):
    def test_runs_against_head(self):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            code = tp.main(["--base", "HEAD"])
        self.assertEqual(code, 0)
        self.assertIn("Required level:", out.getvalue())


if __name__ == "__main__":
    unittest.main()
