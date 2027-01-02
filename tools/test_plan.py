#!/usr/bin/env python3
"""Which tests a change needs: the matrix in CONTRIBUTING.md (section 3). It only prints; it runs nothing.

    python tools/test_plan.py                # changes against HEAD, plus untracked files
    python tools/test_plan.py --base main    # the whole branch against main
    python tools/test_plan.py --release      # also the release level (before a release)

Every changed file gets the highest level its rules match; the change set gets the highest level of its files.
Paths no rule matches fall back to `boot`: add a rule here when that is wrong.
"""
import argparse
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

# Levels, weakest first. The number is the rank: the highest rank wins.
NONE, UNIT, SCENARIO, BOOT, QUICK, LOBBY, RELEASE = range(7)
LEVEL_NAMES = ["none", "unit", "scenario", "boot", "quick", "lobby", "release"]

UNIT_CMDS = [
    "python -m unittest discover -s tests/unit",
    'python -m unittest discover -s tools/tests -p "test_*.py"',
]
BOOT_CMD = "python tools/run_game.py boot"
BOOT_SHOW_CMD = "python tools/run_game.py boot --show"
QUICK_CMD = "python tools/mp_test.py quick"
FULL_CMD = "python tools/mp_test.py full"
RELEASE_CMDS = [FULL_CMD, "python tools/mp_test.py levels_chain", "python tools/mp_test.py level_end",
                "python tools/mp_test.py play"]
LOBBY_CMDS = [QUICK_CMD, "python tools/mp_test.py level_end_lobby", "python tests/online/security.py"]

PACKAGING = {"tools/make_installer.py", "tools/make_appimage.py", "tools/make_dist.py",
             "tools/make_release.py", "tools/appimage_install.py"}
ROUND_CORE = {"mp_proto", "mp_net", "mp_channel", "mp_events"}  # full test once, when the round closes
WINDOW_FILES = {"runtime/gpu/window_sdl.cpp", "runtime/gpu/rhi_vulkan.cpp"}

# runtime/<area>/ -> the profile that exercises it (boot is always added). Unknown areas get boot only.
AREA_PROFILES = {"audio": "audio_surround", "camera": "free_camera", "achievements": "achievements",
                 "settings": "settings", "dev": "dev_api", "gpu": "menu"}


class Match:
    def __init__(self, rank, reason, cmds=(), notes=()):
        self.rank = rank
        self.reason = reason
        self.cmds = list(cmds)
        self.notes = list(notes)


def judge(path, touched=lambda path: []):
    """The Match of one changed path. `touched(path)` lists the profiles a run.toml / run_game.py edit touches."""
    p = path
    if p.endswith(".md") or p.startswith(("docs/", ".claude/", ".github/ISSUE_TEMPLATE/")) \
            or p == ".github/pull_request_template.md":
        return Match(NONE, "docs or templates; C++ comments still need a build")
    if p.startswith("tools/tests/") or p.startswith("tests/unit/") or p == "tools/objective_compare.py" \
            or p == "tools/test_plan.py" or re.fullmatch(r"tools/mp_[^/]+\.py", p):
        return Match(UNIT, "tool or unit test", UNIT_CMDS)
    m = re.fullmatch(r"tests/online/([A-Za-z0-9_]+)\.mpt", p)
    if m:
        return Match(SCENARIO, "online scenario", [f"python tools/mp_test.py {m.group(1)}"])
    if p == "tests/online/security.py":
        return Match(SCENARIO, "online security script", ["python tests/online/security.py"])
    if p.startswith("launcher/") or p in PACKAGING:
        return Match(UNIT, "launcher / packaging", UNIT_CMDS,
                     ["CI also builds the installer on every push (.github/workflows/ci.yml)"])
    if p == "tools/run_game.py" or p == "config/run.toml":
        profiles = touched(p) if p == "config/run.toml" else []
        notes = [] if profiles or p == "tools/run_game.py" else ["no [profiles.*] section touched: boot only"]
        return Match(BOOT, "runner / profiles: boot + the touched profile",
                     [BOOT_CMD] + [f"python tools/run_game.py {n}" for n in profiles], notes)
    if p in WINDOW_FILES:
        return Match(BOOT, "window / renderer: boot offscreen and once with --show", [BOOT_CMD, BOOT_SHOW_CMD])
    if p.startswith("runtime/online/"):
        stem = Path(p).stem
        if stem in ("mp_lobby", "mp_nat"):
            return Match(LOBBY, "lobby / NAT", LOBBY_CMDS)
        notes = [f"before closing the round: {FULL_CMD}"] if stem in ROUND_CORE else []
        return Match(QUICK, "online code", [QUICK_CMD], notes)
    if p.startswith(("runtime/kernel/", "runtime/cpu/")) and re.search(r"time|clock|tick", Path(p).stem):
        return Match(QUICK, "timing code", [QUICK_CMD])
    if p.startswith("runtime/"):
        parts = p.split("/")
        cmds = [BOOT_CMD]
        if len(parts) > 2 and parts[1] in AREA_PROFILES:
            cmds.append(f"python tools/run_game.py {AREA_PROFILES[parts[1]]}")
        return Match(BOOT, "runtime, outside online: boot + the profile of the area", cmds)
    return Match(BOOT, "no rule matches: boot (add a rule to tools/test_plan.py)", [BOOT_CMD])


def changed_lines(diff_text):
    """New-file line numbers touched by a `git diff -U0` (a deletion marks the line after it)."""
    lines = set()
    for m in re.finditer(r"^@@ -\S+ \+(\d+)(?:,(\d+))? @@", diff_text, re.M):
        start, count = int(m.group(1)), int(m.group(2) or 1)
        lines.update(range(start, start + max(count, 1)))
    return lines


def profiles_in(text, changed):
    """Names of the [profiles.NAME] sections that contain a changed line (headers at column 0)."""
    found, section = [], None
    for n, line in enumerate(text.splitlines(), 1):
        header = re.match(r"\[([A-Za-z0-9_.\-]+)\]\s*(#.*)?$", line)
        if header:
            section = header.group(1)
        if n in changed and section and section.startswith("profiles."):
            name = section[len("profiles."):]
            if name not in found:
                found.append(name)
    return found


def git(*args):
    result = subprocess.run(["git", "-C", str(ROOT), *args], capture_output=True, text=True)
    if result.returncode:
        sys.exit(f"git {' '.join(args)} failed: {result.stderr.strip()}")
    return result.stdout


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--base", default="HEAD", metavar="REF", help="compare with REF (default: %(default)s)")
    parser.add_argument("--release", action="store_true", help="add the release level to the plan")
    args = parser.parse_args(argv)

    untracked = set(git("ls-files", "--others", "--exclude-standard").split())
    tracked = git("diff", "--name-only", "--no-renames", args.base).split()
    paths = sorted(set(tracked) | untracked)

    def touched(path):
        text = (ROOT / path).read_text(encoding="utf-8") if (ROOT / path).exists() else ""
        if path in untracked:
            changed = set(range(1, len(text.splitlines()) + 1))
        else:
            changed = changed_lines(git("diff", "-U0", "--no-color", args.base, "--", path))
        return profiles_in(text, changed)

    print(f"Changes against {args.base} (plus untracked files): {len(paths)} file(s)")
    if not paths and not args.release:
        print("Required level: none (nothing changed)")
        return 0

    level, cmds, notes = NONE, [], []
    for path in paths:
        match = judge(path, touched)
        level = max(level, match.rank)
        print(f"  {path}: {LEVEL_NAMES[match.rank]} ({match.reason})")
        for cmd in match.cmds:
            if cmd not in cmds:
                cmds.append(cmd)
        notes += [n for n in match.notes if n not in notes]
    if args.release:
        level = RELEASE
        cmds += [c for c in RELEASE_CMDS if c not in cmds]

    print(f"Required level: {LEVEL_NAMES[level]}")
    if cmds:
        print("Run (from the repository root):")
        for cmd in cmds:
            print(f"  {cmd}")
    for note in notes:
        print(f"Note: {note}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
