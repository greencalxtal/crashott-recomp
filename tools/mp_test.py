#!/usr/bin/env python3
"""Runs the online test scenarios (tests/online/*.mpt) with a host and a client on this PC and compares them.

    python3 tools/mp_test.py --list
    python3 tools/mp_test.py NAME... | --all [--exe EXE] [--lag MS] [--jitter MS] [--loss PCT] [--out DIR]
                             [--fps-host N] [--fps-client N] [--env K=V] [--env-host K=V] [--env-client K=V]
                             [--level NAME | --all-levels]
    python3 tools/mp_test.py --compare HOST_LOG CLIENT_LOG [--out DIR]

Every game runs over a home connection with a VPN unless told otherwise: --lag 60 --jitter 20 --loss 1 (NETWORK).
Each option replaces its own value; 0 for all three is a perfect connection. --all-levels runs each scenario once per
story level (the L<n>_E<n> folders of the game files), each in OUT/<level>/, and the report gets a table of the levels:
terminado (both games went on to the next level), atascado (stopped short) or cerrado (a crash, a fatal line or no log).

A scenario is a text file: header lines "# level: L1_E1", "# timeout: 200" (seconds, host), "# client_delay: 12",
"# description: ...", "# env: KEY=VALUE ..." (both games), then the commands the in-game director runs (not interpreted
here). --fps-host / --fps-client set the frame limit of one game (else its profile's, config/run.toml); the report's
table gives the limit each side ran at. --env-host / --env-client give one game a variable. The logs of both games,
report.md and report.json go into --out (default build/mp_tests/<timestamp>). A scenario is "UNRELIABLE (machine
loaded)" when a game's average frame took more than 20 ms or the 1-minute load passed twice the CPU count: its differences
are listed all the same. Exit code 0 only if every scenario passed or is a KNOWN FAIL. One pair of games at a time.

A scenario may declare a known failure: "# known_fail: <reason>" and one "# known_fail_on: <signature>" per failure line
it gives (the text of the report's line, without counts and numbers: "hp: 820168AC AC68C6125E67254D: hp differs for N s").
Its result is KNOWN FAIL only when every failure line is one it declares and each declared one shows. Any other
failure stays a FAIL, and so does a declared one that no longer shows.

Disk: a run only deletes screenshots it no longer needs (prune_screenshots). Removing older data is manual:
"--prune" removes old screenshots of build/runs and old report folders of build/mp_tests (the newest KEEP_REPORTS
stay); "--prune --dry-run" only prints what it would free. Nothing else is touched: not the git worktrees under build/.
"""
import argparse
import datetime
import gzip
import html
import json
import math
import os
import re
import shutil
import signal
import subprocess
import sys
from collections import Counter
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import mp_coverage  # noqa: E402  (its LEVEL_RE: the level each run.log loaded)
import mp_state  # noqa: E402
import objective_compare  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SCENARIOS = ROOT / "tests" / "online"
RUNS = ROOT / "build" / "runs"        # [paths].runs of config/run.toml
OUTPUT = ROOT / "build" / "mp_tests"
RUN_GAME = ROOT / "tools" / "run_game.py"
OBJECTIVE_COMPARE = ROOT / "tools" / "objective_compare.py"

# Tolerances.
CHARACTER_DRIFT = 3.0   # units, actors of a checked class
PLAYER_DRIFT = 2.0      # units
HP_TOLERANCE = 0.5      # only when both hp are >= 0
OFFENDERS_SHOWN = 10    # per failing checkpoint, in report.md
MAX_AVG_FRAME_MS = 20.0  # a side slower than this on average: the machine was loaded

UNRELIABLE = "UNRELIABLE (machine loaded)"
STUCK_WAITS = 20
NOT_EXERCISED = "NOT EXERCISED"  # nothing failed, but the run did not give the detectors what the scenario promises

DEFAULT_TIMEOUT = 200
DEFAULT_CLIENT_DELAY = 12
TEST_PROFILES = {"host": "mp_test_host", "client": "mp_test_client"}
LOBBY_PROFILES = {"host": "mp_lobby_host", "client": "mp_lobby_c1"}  # "# lobby: yes"
CLIENT_EXTRA = 15       # client timeout = host timeout - client_delay + this
WAIT_GRACE = 150        # past the game's timeout before run_game is killed (its own grace is 90 s)
FAILED_RUNS_WITH_PICTURES = 10  # failed scenarios whose build/runs screenshots are kept; a passed one keeps none
FAILED_MARK = "mp_test_failed"  # in the run folders of a scenario that did not pass
KEEP_PASSED_RUNS = 5            # build/runs: the newest passed runs (any tool) that keep their screenshots
KEEP_REPORTS = 10               # build/mp_tests: the newest report folders kept; older ones are removed whole
KEEP_REPORT_PICTURES = 3        # ... and the newest of those keep their pictures (the failed ones: FAILED_RUNS_WITH_PICTURES)
KNOWN_FAIL = "KNOWN FAIL"       # a scenario whose failures are exactly the ones its header declares

# The network every game runs over by default: one way in ms, extra random ms, percent of packets dropped.
# Estimate, not a measurement: ~115 ms round trip over Tailscale (see docs/internals/online-testing.md).
NETWORK = {"lag": 60, "jitter": 20, "loss": 1}
ASSETS = ROOT / "private" / "assets" / "raw" / "default"  # the game files (tools/assets.py); levels in ASSETS/levels
LEVEL_FOLDER = re.compile(r"L\d+_E\d+[A-Z]?")  # the story levels among those folders (not AI_pathfind, SoundTest...)

CLASSES = {
    "82017B04": "NPC", "82017B8C": "titan", "82017D5C": "fodder", "82017E5C": "strong", "82017F0C": "bear",
    "82017CDC": "captain", "82017C5C": "boss", "82016A6C": "collectable", "82016794": "breakable",
    "8201662C": "accessory", "82017DDC": "shooter",
}
# Classes whose presence, position and hp fail a test; the others only warn.
CHECKED = {"NPC", "titan", "fodder", "strong", "bear", "captain", "boss", "shooter", "collectable", "breakable"}

TEST_TAG = "[mp][test] "
NUM = r"[^,\s]+"
BEGIN_RE = re.compile(r"begin role=(\w+) scenario=(.+)$")
STEP_RE = re.compile(r'step (\d+) "(.*?)" (ok|timeout|failed)(?:\s+(.*))?$')
ACTOR_RE = re.compile(rf"cp (\S+) actor name=([0-9A-Fa-f]{{16}}) class=([0-9A-Fa-f]{{8}}) "
                      rf"pos=({NUM}),({NUM}),({NUM}) hp=(\S+) raw=([0-9A-Fa-f]+)")
PLAYER_RE = re.compile(rf"cp (\S+) player slot=(\d+) pos=({NUM}),({NUM}),({NUM}) hp=(\S+) onfoot=([01]) "
                       rf"titan=([0-9A-Fa-f]+)(?: out=([01]))?")
STAT_RE = re.compile(r"cp (\S+) stat mojo=(\S+)")
STATS_RE = re.compile(r"cp (\S+) stats((?: \d+=\d+)*)$")
CP_OBJECTIVE_RE = re.compile(r"cp (\S+) objective id=([0-9A-Fa-f]{16}) step=(\d+)/(\d+)")
END_RE = re.compile(r"cp (\S+) end actors=(\d+)")
DONE_RE = re.compile(r"done steps=(\d+) failed=(\d+)")
# The runtime's own lines, one per interval (the counters start over after each).
PACING_RE = re.compile(r"present pacing: (\d+) frames, avg ([\d.]+) ms, max ([\d.]+) ms, (\d+) over 50 ms")
CORRECTIONS_RE = re.compile(r"characters up to ([\d.]+) off before the write, (\d+) moved")
# A dropped item's reward: the client logs "took" when its own player's flight of it finished (possibly twice for the
# same name); the host logs "won by player n" (1 = host, 2 = client) for a dropped item only. Level items have no
# "won by" line (the host logs "of player n: taken" for them), so they never count here.
TOOK_RE = re.compile(r"\[mp\]\[pickup\] took ([0-9A-Fa-f]{16})\b")
WON_RE = re.compile(r"\[mp\]\[drop\] ([0-9A-Fa-f]{16}) won by player (\d+)")
CLIENT_PLAYER = 2


# ------------------------------------------------------------------------------------------------ scenarios

def read_scenario(path):
    header, signatures = {}, []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.strip()
        if not line:
            continue
        if not line.startswith("#"):
            break
        m = re.match(r"#\s*(level|timeout|client_delay|description|require|solo|controls|env|invincible|lobby|known_fail)\s*:\s*(.*)$", line)
        if m:
            header[m.group(1)] = m.group(2).strip()
        m = re.match(r"#\s*known_fail_on\s*:\s*(.*)$", line)
        if m:
            signatures.append(m.group(1).strip())
    if bool(header.get("known_fail")) != bool(signatures):
        raise SystemExit(f"{path}: a known failure needs '# known_fail: <reason>' and '# known_fail_on: <signature>' lines")
    try:
        timeout = int(header.get("timeout", DEFAULT_TIMEOUT))
        delay = int(header.get("client_delay", DEFAULT_CLIENT_DELAY))
    except ValueError as error:
        raise SystemExit(f"{path}: invalid header ({error})")
    return {"name": path.stem, "path": path.resolve(), "level": header.get("level", ""), "level_forced": False,
            "timeout": timeout,
            "client_delay": delay, "description": header.get("description", ""),
            "require": header.get("require", ""), "solo": header.get("solo", "") == "yes",
            "lobby": header.get("lobby", "") == "yes",  # "# lobby: yes": both games through the menus and the lobby
            "controls": header.get("controls", "") == "yes",
            "invincible": header.get("invincible", "") != "no",  # "# invincible: no": players can die
            "env": header.get("env", "").split(),  # "# env: KEY=VALUE ..." on both machines
            "reloads": any(line.startswith("level client") for line in path.read_text(encoding="utf-8", errors="replace").splitlines()),
            "known": ({"reason": header["known_fail"], "signatures": signatures} if signatures else None)}


def scenario_files():
    return sorted(SCENARIOS.glob("*.mpt"))


# ------------------------------------------------------------------------------------------------ log parsing

def number(text):
    try:
        return float(text)
    except ValueError:
        return math.nan


def new_checkpoint():
    return {"actors": {}, "players": {}, "mojo": None, "objectives": {}, "end": None}


def parse_log(text):
    """The director's lines of a run.log. A checkpoint taken again under the same name becomes name#2."""
    log = {"begin": None, "steps": {}, "checkpoints": {}, "done": None, "fatal": []}
    current = {}   # cp name -> key in log["checkpoints"]
    uses = {}

    def checkpoint(name, opens=True):
        """The one being read; after its "end" line an actor, player or end line starts a new one
        (the mojo and objective lines come from elsewhere and may arrive late)."""
        key = current.get(name)
        if key is None or (opens and log["checkpoints"][key]["end"] is not None):
            uses[name] = uses.get(name, 0) + 1
            key = current[name] = name if uses[name] == 1 else f"{name}#{uses[name]}"
            log["checkpoints"][key] = new_checkpoint()
        return log["checkpoints"][key]

    for line in text.splitlines():
        if "[fatal]" in line or "[crash]" in line:
            log["fatal"].append(line.strip())
        at = line.find(TEST_TAG)
        if at < 0:
            continue
        body = line[at + len(TEST_TAG):].rstrip()
        if m := ACTOR_RE.match(body):
            actor = {"class": m[3].upper(), "pos": (number(m[4]), number(m[5]), number(m[6])),
                     "hp": number(m[7]), "raw": m[8].upper()}
            same = checkpoint(m[1])["actors"].setdefault(m[2].upper(), [])
            if actor not in same:
                same.append(actor)
        elif m := PLAYER_RE.match(body):
            checkpoint(m[1])["players"][int(m[2])] = {
                "pos": (number(m[3]), number(m[4]), number(m[5])), "hp": number(m[6]), "onfoot": int(m[7]),
                "titan": "0" if int(m[8], 16) == 0 else m[8].upper(), "out": m[9] == "1"}
        elif m := STAT_RE.match(body):
            checkpoint(m[1], opens=False)["mojo"] = number(m[2])
        elif m := STATS_RE.match(body):
            checkpoint(m[1], opens=False)["stats"] = dict(pair.split("=") for pair in m[2].split())
        elif m := CP_OBJECTIVE_RE.match(body):
            checkpoint(m[1], opens=False)["objectives"][m[2].upper()] = f"{m[3]}/{m[4]}"
        elif m := END_RE.match(body):
            checkpoint(m[1])["end"] = int(m[2])
        elif m := STEP_RE.match(body):
            number_, status = int(m[1]), m[3]
            # A later "ok" does not hide a failure of the same step.
            if number_ not in log["steps"] or status != "ok":
                log["steps"][number_] = {"command": m[2], "status": status, "detail": m[4] or ""}
        elif m := DONE_RE.match(body):
            log["done"] = {"steps": int(m[1]), "failed": int(m[2])}
        elif m := BEGIN_RE.match(body):
            log["begin"] = {"role": m[1], "scenario": m[2]}
    return log


def parse_metrics(text):
    """Frame pacing over the whole run and, on the client, how much it had to correct the characters."""
    pacing = [(int(f), float(avg), float(top), int(over)) for f, avg, top, over in PACING_RE.findall(text)]
    corrections = [(float(off), int(moved)) for off, moved in CORRECTIONS_RE.findall(text)]
    frames = sum(p[0] for p in pacing)
    return {
        "frames": frames,
        "avg_ms": sum(p[0] * p[1] for p in pacing) / frames if frames else None,
        "max_ms": max((p[2] for p in pacing), default=None),
        "over_50": sum(p[3] for p in pacing) if pacing else None,
        "moved": sum(c[1] for c in corrections) if corrections else None,
        "max_off": max((c[0] for c in corrections), default=None),
    }


def load_average():
    """1-minute load of this machine (None where the system does not give it)."""
    try:
        return os.getloadavg()[0]
    except (AttributeError, OSError):
        return None


# ------------------------------------------------------------------------------------------------ comparison

PLAYER_CLASS = "82016BD4"  # CCrash
PROJECTILE_CLASS = "82018434"  # ProjectileAmmo: each machine makes its own shots, under its own names
PROJECTILE_PAIR = 4.0  # units: one on each machine at one place
SIGHT = 60.0


def class_name(code):
    return CLASSES.get(code, "other")


def distance(a, b):
    d = math.dist(a, b)
    return math.inf if math.isnan(d) else d


def hp_differs(a, b):
    return a >= 0 and b >= 0 and abs(a - b) > HP_TOLERANCE


def fmt_pos(pos):
    return ",".join(f"{v:.2f}" for v in pos)


def persistent_loose(checkpoints):
    """An item taken on one machine takes a moment to go on the other, and so does a blow's damage: a failure
    only when the next checkpoint still has it (the item on one side only, the actor's hitpoints differing)."""
    previous = {}
    for n, cp in enumerate(checkpoints):
        for key, text in cp["loose"].items():
            # With no next checkpoint to tell them apart, differing hitpoints fail.
            lasts = key in previous or (key[1] == "hp" and n == len(checkpoints) - 1)
            cp["offenders" if lasts else "warns"].append(text)
        previous = cp.pop("loose")


def pair_projectiles(host_lone, client_lone):
    """Projectiles only one machine has: each is paired, one to one, with the nearest of the other machine's within
    PROJECTILE_PAIR units. Returns the two unpaired lists of (actor name, actor)."""
    free, left = list(client_lone), []
    for item in host_lone:
        near = min(free, key=lambda other: distance(item[1]["pos"], other[1]["pos"]), default=None)
        if near is not None and distance(item[1]["pos"], near[1]["pos"]) < PROJECTILE_PAIR:
            free.remove(near)
        else:
            left.append(item)
    return left, free


def compare_checkpoint(name, host, client):
    out = {"name": name, "host": sum(map(len, host["actors"].values())),
           "client": sum(map(len, client["actors"].values())), "missing": 0, "missing_warn": 0,
           "drift_max": 0.0, "drift_mean": 0.0, "player_drift_max": 0.0, "hp_diffs": 0,
           "fails": [], "warns": [], "offenders": [], "loose": {}}
    drifts = []

    def offend(failed, text):
        out["offenders" if failed else "warns"].append(text)

    def report_extra(side, actor_name, a):
        kind = class_name(a["class"])
        # A thing far from every player (the game's reserve of enemies and pickups, off the map) is nobody's.
        players = [p["pos"] for p in host["players"].values()]
        unseen = players and all(distance(a["pos"], p) > SIGHT for p in players)
        checked = kind in CHECKED and a["hp"] != 0 and not unseen
        out["missing" if checked else "missing_warn"] += 1
        text = (f"{kind} {actor_name} (class {a['class']}): only on the {side}, "
                f"at {fmt_pos(a['pos'])} hp {a['hp']:g}")
        if checked and kind == "collectable":
            out["loose"][(actor_name, side)] = text  # a difference only if it lasts (persistent_loose)
        else:
            offend(checked, text)

    lone = {"host": [], "client": []}  # projectiles on one machine only: paired by place below
    for actor_name in sorted(set(host["actors"]) | set(client["actors"])):
        order = lambda a: (a["class"], a["pos"], a["hp"])  # noqa: E731
        h = sorted(host["actors"].get(actor_name, []), key=order)
        c = sorted(client["actors"].get(actor_name, []), key=order)
        for a, b in zip(h, c):
            if a["class"] == PLAYER_CLASS:
                continue  # each machine names its own player first: they are compared by slot (player drift)
            kinds = (class_name(a["class"]), class_name(b["class"]))
            # A corpse falls and is cleared away on each machine's own.
            checked = any(k in CHECKED for k in kinds) and not (a["hp"] == 0 and b["hp"] == 0)
            label = f"{kinds[0]} {actor_name}"
            drift = distance(a["pos"], b["pos"])
            if a["class"] != b["class"]:
                out["warns"].append(f"{label}: class host {a['class']} client {b['class']}")
            if checked:
                drifts.append(drift)
            if drift > CHARACTER_DRIFT:
                # Mojo orbs scatter and fly to a player on each machine's own: only where they are differs.
                offend(checked and "collectable" not in kinds, f"{label}: drift {drift:.2f} (host {fmt_pos(a['pos'])}, client {fmt_pos(b['pos'])})")
            if hp_differs(a["hp"], b["hp"]):
                text = f"{label}: hp host {a['hp']:g} client {b['hp']:g}"
                if checked:
                    out["hp_diffs"] += 1
                    # The two dumps are not the same instant: a blow still on its way differs at one of them.
                    out["loose"][(actor_name, "hp")] = text
                else:
                    offend(False, text)
        for side, extra in (("host", h[len(c):]), ("client", c[len(h):])):
            for a in extra:
                if a["class"] == PROJECTILE_CLASS:
                    lone[side].append((actor_name, a))
                else:
                    report_extra(side, actor_name, a)
    left_host, left_client = pair_projectiles(lone["host"], lone["client"])
    for side, items in (("host", left_host), ("client", left_client)):
        for actor_name, a in items:
            report_extra(side, actor_name, a)
    if drifts:
        out["drift_max"] = max(drifts)
        finite = [d for d in drifts if math.isfinite(d)]
        out["drift_mean"] = sum(finite) / len(finite) if finite else math.inf

    for slot in sorted(set(host["players"]) | set(client["players"])):
        a, b = host["players"].get(slot), client["players"].get(slot)
        if a is None or b is None:
            offend(True, f"player {slot}: only on the {'host' if b is None else 'client'}")
            continue
        if a.get("out") or b.get("out"):
            # A knocked-out character waits aside, not where the other machine has it.
            out["warns"].append(f"player {slot}: knocked out (host {int(a.get('out', False))} client {int(b.get('out', False))})")
            continue
        drift = distance(a["pos"], b["pos"])
        out["player_drift_max"] = max(out["player_drift_max"], drift)
        if drift > PLAYER_DRIFT:
            offend(True, f"player {slot}: drift {drift:.2f} (host {fmt_pos(a['pos'])}, client {fmt_pos(b['pos'])})")
        if hp_differs(a["hp"], b["hp"]):
            out["hp_diffs"] += 1
            offend(True, f"player {slot}: hp host {a['hp']:g} client {b['hp']:g}")
        if a["titan"] != b["titan"]:
            offend(True, f"player {slot}: titan host {a['titan']} client {b['titan']}")
        if a["onfoot"] != b["onfoot"]:
            out["warns"].append(f"player {slot}: onfoot host {a['onfoot']} client {b['onfoot']}")

    # The mojo total must be the same on both machines: a difference fails (the stats line's copy of it too).
    if host["mojo"] != client["mojo"]:
        mojo = ["none" if cp["mojo"] is None else f"{cp['mojo']:g}" for cp in (host, client)]
        out["fails"].append(f"mojo host {mojo[0]} client {mojo[1]}")
    ours, theirs = host.get("stats", {}), client.get("stats", {})
    for stat in sorted(set(ours) | set(theirs), key=int):
        if ours.get(stat, "0") != theirs.get(stat, "0"):
            text = f"stat {stat}: host {ours.get(stat, '0')} client {theirs.get(stat, '0')}"
            out["fails" if stat in mp_state.SHARED_STATS else "warns"].append(text)
    for key in sorted(set(host["objectives"]) | set(client["objectives"])):
        a, b = host["objectives"].get(key), client["objectives"].get(key)
        if a != b:
            out["warns"].append(f"objective {key}: step host {a} client {b}")
    for side, cp in (("host", host), ("client", client)):
        count = sum(map(len, cp["actors"].values()))
        if cp["end"] is None:
            out["warns"].append(f"{side}: checkpoint without its end line")
        elif cp["end"] != count:
            out["warns"].append(f"{side}: end line says {cp['end']} actors, {count} distinct lines read")
    return out


def double_rewards(host_text, client_text):
    """[(item, [players the host says won it])] for each item the client logged as taken while the host's log says
    another player won it (n != 2). Names are compared case-insensitively; one entry per name."""
    took = {name.upper() for name in TOOK_RE.findall(client_text)}
    won = {}
    for name, player in WON_RE.findall(host_text):
        won.setdefault(name.upper(), set()).add(int(player))
    return [(name, sorted(won[name] - {CLIENT_PLAYER})) for name in sorted(took & set(won))
            if won[name] - {CLIENT_PLAYER}]


def loaded_levels(text):
    """The levels a run.log loaded, in order. The "level_start" event is the load itself; the one-time "boot:
    straight into level" line is used only for a log that has no event (it names the same first level)."""
    events = [m[1] for m in mp_coverage.LEVEL_RE.finditer(text) if "event level_start" in m.group(0)]
    return events or [m[1] for m in mp_coverage.LEVEL_RE.finditer(text)]


def compare_objectives(host_path, client_path):
    """(failed, output of tools/objective_compare.py). Neither log having steps is not a mismatch."""
    if not objective_compare.parse(host_path) and not objective_compare.parse(client_path):
        return False, "no objective steps in either log"
    result = subprocess.run([sys.executable, str(OBJECTIVE_COMPARE), str(host_path), str(client_path)],
                            capture_output=True, text=True, errors="replace")
    return result.returncode != 0, (result.stdout + result.stderr).strip()


def compare_states(result, host, client, options):
    """The frame by frame comparison (tools/mp_state.py) into the scenario's result."""
    lag, require = options.get("lag", 0), options.get("require", "")
    if options.get("controls"):  # a run that shows things wrong on purpose: only whether each one was reported counts
        rows = mp_state.controls(mp_state.read_state(host, "host"), mp_state.read_state(client, "client"), lag)
        result["state"] = "\n".join(f"- {name}: {what} (reported: {found})" for name, what, found in rows)
        result["fails"] += [f"control {name}: MISSED (reported: {found})" for name, what, found in rows if what == "MISSED"]
        result["warns"] += [f"control {name}: pending, the game has that bug itself" for name, what, _ in rows if what == "pending"]
        absent = sorted(set(mp_state.FAULTS) - {row[0] for row in rows})
        result["missing"] += [f"control {name} did not run" for name in absent]
        return
    pair = mp_state.analyse(mp_state.read_state(host, "host"), mp_state.read_state(client, "client"), lag,
                            mp_state.SOLO if options.get("solo") else mp_state.DETECTORS)
    result["state"] = mp_state.text_report(pair)
    result["findings"] = [f._asdict() for f in pair.found]
    result["info"] = pair.info
    failed = {f.detector for f in pair.found if f.level == "fail"}
    for detector in sorted(failed):
        found = [f for f in pair.found if f.detector == detector and f.level == "fail"]
        result["fails"].append(f"{detector} x{len(found)}: {found[0].kind} {found[0].name}: {found[0].text}")
    result["missing"] += mp_state.required(pair, require)
    if not options.get("solo"):
        result["missing"] += mp_state.spawned(pair, options.get("script", ""))


def signature(text):
    """A failure line with what changes from one run to the next taken out: the count of x25 and every number (39 %,
    0.9 s). Object ids stay (they say which object failed), and so does a name with a digit in it (P0)."""
    text = re.sub(r" x\d+:", ":", text)
    text = re.sub(r"(?<![\w.])\d+(?:\.\d+)?(?![\w.])", "N", text)
    return " ".join(text.split())


def known_failure(result, known):
    """The reason when the failures of the scenario are exactly the declared ones. A declared failure that no longer
    shows is added to the failures (so it is a FAIL): the header has to be updated, or the failure is back."""
    declared = {signature(text) for text in known["signatures"]}
    seen = {signature(text) for text in result["fails"]}
    gone = sorted(declared - seen)
    if gone:
        result["fails"] += [f"known failure no longer shows ({known['reason']}): {text}" for text in gone]
        return None
    return known["reason"] if seen and seen <= declared else None


def analyse(name, host_path, client_path, errors=(), loads=None, states=None, options=None):
    """One scenario's result from the two logs; `errors` are failures of the launch itself, `loads` the 1-minute
    load at its start and end."""
    result = {"scenario": name, "status": "FAIL", "passed": False, "unreliable": [], "fails": list(errors), "known": None,
              "warns": [], "failed_steps": [], "checkpoints": [], "objectives": "", "metrics": {},
              "load": None, "state": "", "findings": [], "missing": [], "pictures": []}
    options = options or {}
    result["fps"] = dict(options.get("fps", {}))  # the frame limit each side ran at (report.md)
    result["network"] = options.get("network")  # {side: lag, jitter, loss} each game ran with; None for --compare
    if loads:
        cpus = os.cpu_count() or 1
        result["load"] = {"start": loads[0], "end": loads[1], "cpus": cpus}
        for when, load in zip(("start", "end"), loads):
            if load is not None and load > 2 * cpus:  # two games and the runner are part of the load
                result["unreliable"].append(f"load {load:.1f} at the {when} with {cpus} CPUs")
    logs, texts = {}, {}
    stuck, objectives_differ = {}, None  # the playthrough section (report.md)
    for side, path in (("host", host_path), ("client", client_path))[:1 if options.get("solo") else 2]:
        if path is None or not Path(path).is_file():
            result["fails"].append(f"{side}: no log")
            continue
        text = texts[side] = Path(path).read_text(encoding="utf-8", errors="replace")
        log = logs[side] = parse_log(text)
        metrics = result["metrics"][side] = parse_metrics(text)
        # A side run under 60 FPS on purpose (--fps-host / --fps-client) takes that long by design.
        fps = (options or {}).get("fps", {}).get(side)
        limit = max(MAX_AVG_FRAME_MS, 1000 / fps + 4) if fps else MAX_AVG_FRAME_MS
        if metrics["avg_ms"] is not None and metrics["avg_ms"] > limit:
            result["unreliable"].append(f"{side}: average frame {metrics['avg_ms']:.1f} ms")
        waits = Counter(re.findall(r"\[test\] (wait id=\w+ step=\d+)", text)).most_common(1)
        if waits:
            stuck[side] = f"{waits[0][0]} (x{waits[0][1]})"
        if waits and waits[0][1] >= STUCK_WAITS:  # the level was not played beyond there
            result["missing"].append(f"autoplay never got past \"{waits[0][0]}\" (asked {waits[0][1]} times)")
        for line in log["fatal"][:5]:
            result["fails"].append(f"{side}: {line}")
        for n, step in sorted(log["steps"].items()):
            if step["status"] != "ok":
                text = f'{side} step {n} "{step["command"]}" {step["status"]} {step["detail"]}'.rstrip()
                result["failed_steps"].append(text)
                result["fails"].append(text)
        if log["done"] is None:
            result["fails"].append(f"{side}: no done line")
        elif log["done"]["failed"] and not any(s["status"] != "ok" for s in log["steps"].values()):
            result["fails"].append(f"{side}: done line says failed={log['done']['failed']}")
        if log["begin"] is None:
            result["warns"].append(f"{side}: no begin line")
        elif log["begin"]["role"] != side:
            result["warns"].append(f"{side}: begin line says role={log['begin']['role']}")
    if len(logs) == 2:
        host, client = logs["host"]["checkpoints"], logs["client"]["checkpoints"]
        for key in list(host) + [k for k in client if k not in host]:
            if key not in host or key not in client:
                side = "client" if key not in client else "host"
                result["fails"].append(f"checkpoint {key}: missing on the {side}")
                continue
            result["checkpoints"].append(compare_checkpoint(key, host[key], client[key]))
        persistent_loose(result["checkpoints"])
        for cp in result["checkpoints"]:
            if cp["offenders"]:
                cp["fails"].append(f"checkpoint {cp['name']}: {len(cp['offenders'])} difference(s)")
            result["fails"] += cp["fails"]
            result["warns"] += [f"checkpoint {cp['name']}: {w}" for w in cp["warns"]]
        if not host and not client:
            result["warns"].append("no checkpoints in either log")
        for name, players in double_rewards(texts["host"], texts["client"]):
            result["fails"].append(f"double reward: item {name} won by player {', '.join(map(str, players))} "
                                   "and also taken by the client")
        failed, result["objectives"] = compare_objectives(host_path, client_path)
        objectives_differ = failed
        if failed and options.get("reloads"):
            result["warns"].append("objective steps differ: the scenario reloads the client's level, which runs them again")
        elif failed:
            result["fails"].append("objective steps differ (tools/objective_compare.py)")
    result["playthrough"] = {
        "levels": {side: loaded_levels(text) for side, text in texts.items()},
        "fatal": {side: len(log["fatal"]) for side, log in logs.items()},
        "stuck": stuck,
        "objectives_differ": objectives_differ,  # None: the two logs were not both there to compare
    }
    if options.get("controls"):
        result["fails"] = list(errors) + [f for f in result["fails"] if " step " in f or "log" in f or "done line" in f
                                          or f.startswith("double reward")]
    if states is not None:
        absent = [side for side in ("host", "client") if not states.get(side)]
        if absent:
            result["fails"].append(f"no state file of the {' and the '.join(absent)}")
        else:
            compare_states(result, states["host"], states["client"], options)
    known = options.get("known")
    if known and not result["unreliable"] and not result["missing"]:
        result["known"] = known_failure(result, known)
    result["status"] = (UNRELIABLE if result["unreliable"] else "FAIL" if result["fails"] else
                        NOT_EXERCISED if result["missing"] else "PASS")
    if result["known"] and result["status"] == "FAIL":
        result["status"] = KNOWN_FAIL
    result["passed"] = result["status"] == "PASS"
    return result


def accepted(result):
    """Passed, or a KNOWN FAIL: what the exit code and the summary count as not failing."""
    return result["passed"] or result["status"] == KNOWN_FAIL


# ------------------------------------------------------------------------------------------------ report

def cell(text):
    return str(text).replace("|", "\\|").replace("\n", " ")


def shown(value):
    return "-" if value is None else f"{value:.2f}" if isinstance(value, float) else value


def playthrough_row(r):
    """One scenario's line of the playthrough table: the levels each game loaded, crashes, the wait it stopped at."""
    p = r.get("playthrough") or {}
    levels, fatal, stuck = p.get("levels", {}), p.get("fatal", {}), p.get("stuck", {})
    host, client = levels.get("host"), levels.get("client")

    def sequence(names):
        return "-" if names is None else " > ".join(names) if names else "none logged"

    level = r.get("level") or "-"
    if r.get("level_forced"):
        level += " (--level)"
    differ = p.get("objectives_differ")
    return [label(r), level, sequence(host), sequence(client),
            "-" if client is None else "yes" if host == client else "no",
            fatal.get("host", "-"), fatal.get("client", "-"),
            "; ".join(f"{side}: {wait}" for side, wait in stuck.items()) or "none",
            {True: "differ", False: "same", None: "-"}[differ]]


def label(r):
    return r["scenario"] + (f" at {r['level']}" if r.get("sweep") else "")


def network_text(network):
    if not network:
        return "not known (--compare: the logs do not say)"
    return "; ".join(f"{side} lag {v['lag']} ms, jitter {v['jitter']} ms, loss {v['loss']} %" for side, v in network.items())


def level_verdict(r):
    """terminado: both games loaded the level after it (went on to the next). cerrado: a fatal line, a missing log or
    no game of the pair loaded it. atascado: the games stopped short of the next level (see the stuck objective)."""
    p = r.get("playthrough") or {}
    levels = p.get("levels", {})
    crashed = any(p.get("fatal", {}).values()) or any(f.endswith(": no log") for f in r["fails"])
    if crashed or "host" not in levels:
        return "cerrado"
    if all(len(names) > 1 for names in levels.values()):
        return "terminado"
    return "atascado"


def report_markdown(results):
    passed = sum(r["passed"] for r in results)
    known = sum(r["status"] == KNOWN_FAIL for r in results)
    unreliable = sum(r["status"] == UNRELIABLE for r in results)
    lines = ["# Online test report", "",
             f"{passed} of {len(results)} scenario(s) passed, {known} known failure(s), {unreliable} unreliable.", "",
             "Connection each game ran with (lag, jitter, loss):", ""]
    lines += [f"- {label(r)}: {network_text(r.get('network'))}" for r in results] + [""]
    lines += ["| scenario | result | failed steps | checkpoint | host | client | missing | drift max | drift mean "
             "| player drift max | hp diffs |",
             "|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in results:
        head = [r["scenario"], r["status"], len(r["failed_steps"])]
        rows = [[cp["name"], cp["host"], cp["client"], cp["missing"], f"{cp['drift_max']:.2f}",
                 f"{cp['drift_mean']:.2f}", f"{cp['player_drift_max']:.2f}", cp["hp_diffs"]]
                for cp in r["checkpoints"]] or [["-"] * 8]
        lines += ["| " + " | ".join(cell(v) for v in head + row) + " |" for row in rows]
    lines += ["", "| scenario | side | fps limit | frames | avg ms | max ms | over 50 ms | characters moved | max off "
                  "| load at start | load at end |", "|---|---|---|---|---|---|---|---|---|---|---|"]
    for r in results:
        load = r["load"] or {}
        for side, m in r["metrics"].items():
            row = [r["scenario"], side, shown(r.get("fps", {}).get(side)), m["frames"], shown(m["avg_ms"]), shown(m["max_ms"]),
                   shown(m["over_50"]), shown(m["moved"]), shown(m["max_off"]), shown(load.get("start")), shown(load.get("end"))]
            lines.append("| " + " | ".join(cell(v) for v in row) + " |")
    swept = [r for r in results if r.get("sweep")]
    if swept:
        counts = Counter(level_verdict(r) for r in swept)
        lines += ["", "## Levels", "", f"{counts['terminado']} terminado, {counts['atascado']} atascado, "
                  f"{counts['cerrado']} cerrado of {len(swept)} level(s). The last level of the game has no next one, "
                  "so it cannot be terminado.", "",
                  "| level | result | host levels | client levels | same levels | crash or fatal host "
                  "| crash or fatal client | stuck objective wait | scenario |", "|---|---|---|---|---|---|---|---|---|"]
        for r in swept:
            row = [r["level"], level_verdict(r)] + playthrough_row(r)[2:8] + [r["status"]]
            lines.append("| " + " | ".join(cell(v) for v in row) + " |")
    lines += ["", "## Playthrough", "", "| scenario | level | host levels | client levels | same levels | crash or fatal host "
                  "| crash or fatal client | stuck objective wait | objectives |", "|---|---|---|---|---|---|---|---|---|"]
    for r in results:
        lines.append("| " + " | ".join(cell(v) for v in playthrough_row(r)) + " |")
    for r in results:
        if not (r["fails"] or r["warns"] or r["unreliable"] or r["state"] or r["missing"]):
            continue
        lines += ["", f"## {r.get('folder', label(r))}"]
        if r["unreliable"]:
            lines += ["", f"{UNRELIABLE}:", ""] + [f"- {u}" for u in r["unreliable"]]
        if r["fails"]:
            lines += ["", "Failures:", ""] + [f"- {f}" for f in r["fails"]]
        if r["missing"]:
            lines += ["", f"{NOT_EXERCISED} (the scenario or the game did not produce it):", ""] + [f"- {m}" for m in r["missing"]]
        if r["state"]:
            lines += ["", "Frame by frame (tools/mp_state.py):", "", r["state"]]
        if r["pictures"]:
            lines += ["", f"Pictures, host left and client right: {r.get('folder', r['scenario'])}/pairs.html", ""] + [f"- {p}" for p in r["pictures"]]
        for cp in r["checkpoints"]:
            if cp["offenders"]:
                lines += ["", f"Checkpoint {cp['name']}, first {min(OFFENDERS_SHOWN, len(cp['offenders']))} of "
                              f"{len(cp['offenders'])} differences:", ""]
                lines += [f"- {o}" for o in cp["offenders"][:OFFENDERS_SHOWN]]
        if r["warns"]:
            lines += ["", f"Warnings ({len(r['warns'])}):", ""] + [f"- {w}" for w in r["warns"][:30]]
            if len(r["warns"]) > 30:
                lines.append(f"- ... {len(r['warns']) - 30} more in report.json")
        if r["fails"] and r["objectives"]:
            lines += ["", "```", r["objectives"], "```"]
    return "\n".join(lines) + "\n"


def json_safe(value):
    if isinstance(value, float) and not math.isfinite(value):
        return str(value)
    if isinstance(value, dict):
        return {k: json_safe(v) for k, v in value.items()}
    if isinstance(value, list):
        return [json_safe(v) for v in value]
    return value


def write_report(out, results):
    out.mkdir(parents=True, exist_ok=True)
    (out / "report.md").write_text(report_markdown(results), encoding="utf-8")
    summary = {"passed": all(accepted(r) for r in results), "scenarios": results}
    (out / "report.json").write_text(json.dumps(json_safe(summary), indent=2), encoding="utf-8")


# ------------------------------------------------------------------------------------------------ running

def run_directories(profile):
    if not RUNS.is_dir():
        return set()
    pattern = re.compile(rf"\d{{8}}-\d{{6}}_{re.escape(profile)}(_\d+)?$")
    return {p for p in RUNS.iterdir() if p.is_dir() and pattern.fullmatch(p.name)}


TITLE_BAR = 37  # what the desktop adds above a window
# Offscreen (run_game.py's default), each game renders at the size its window has when stacked.
OFFSCREEN_SIZE = (1080, 923)


def stacked_windows():
    """On a portrait monitor the two games open one above the other, the host on top: the value of
    CRASH_RESTART_WINDOW for each. Empty without one (the profiles' own places then)."""
    if not sys.platform.startswith("linux"):
        return {}
    try:
        listed = subprocess.run(["xrandr", "--listmonitors"], capture_output=True, text=True, timeout=10).stdout
    except (OSError, subprocess.SubprocessError):
        return {}
    for width, height, x, y in re.findall(r" (\d+)/\d+x(\d+)/\d+\+(\d+)\+(\d+)", listed):
        width, height, x, y = int(width), int(height), int(x), int(y)
        if height > width:
            half = height // 2
            return {side: f"{x},{y + i * half + TITLE_BAR},{width},{half - TITLE_BAR}"
                    for i, side in enumerate(("host", "client"))}
    return {}


def side_of_profile(profile):
    return profile.rsplit("_", 1)[-1]  # "mp_test_host" -> "host"


def profile_fps(profile):
    """The frame limit the profile sets itself (config/run.toml); None when it sets none or cannot be read."""
    try:
        import tomllib
        data = tomllib.loads((ROOT / "config" / "run.toml").read_text(encoding="utf-8"))
        return data["profiles"][profile].get("fps_limit")
    except (ImportError, OSError, KeyError, ValueError, AttributeError):
        return None


def frame_limit(options, profile):
    """The frame limit a side really runs at: --fps-host / --fps-client, else the profile's own."""
    given = options.fps_host if side_of_profile(profile) == "host" else options.fps_client
    return given if given is not None else profile_fps(profile)


def network(scenario, options, side):
    """The lag, jitter and loss one game runs with, in the order start() sets them: NETWORK, then --lag, --jitter,
    --loss, then the scenario's '# env:', then --env and --env-host / --env-client (the last one given wins)."""
    values = dict(NETWORK)
    for key in NETWORK:
        given = getattr(options, key)
        if given is not None:
            values[key] = given
    one_side = options.env_host if side == "host" else options.env_client
    for pair in scenario.get("env", []) + options.env + one_side:
        key, _, value = pair.partition("=")
        name = key[len("CRASH_MP_"):].lower()
        if key.startswith("CRASH_MP_") and name in NETWORK:
            values[name] = int(value) if value.isdigit() else value
    return values


def delay_of(values):
    """Lag plus jitter in ms: how late a packet may come, the tolerance of the state comparison (0 if not a number)."""
    return sum(v for v in (values["lag"], values["jitter"]) if isinstance(v, int))


def start(side, profile, scenario, timeout, options, output):
    exe = (options.exe_host if side == "host" else options.exe_client) or options.exe
    command = [sys.executable, str(RUN_GAME), profile, "--no-build", "--exe", exe]
    values = {"timeout": timeout, "env.CRASH_MP_TEST": scenario["path"], "env.CRASH_MP_OBJECTIVE_PROBE": 1}
    if scenario["lobby"]:  # the profile's own menu input: no direct boot, and what the director profiles set
        values.update({"dev_invincible": "true", "skip_cinematics": "true", "env.CRASH_MP_TRACE": 1000})
    else:
        values["boot"] = f"level:{scenario['level']}"
    if not scenario.get("invincible", True):
        values["dev_invincible"] = "false"
    for key, value in network(scenario, options, side).items():  # NETWORK, or what --lag/--jitter/--loss/env said
        values[f"env.CRASH_MP_{key.upper()}"] = value
    given = options.fps_host if side == "host" else options.fps_client
    if given is not None:  # otherwise the profile's own limit (config/run.toml) stands
        values["fps_limit"] = given
    if options.show:
        command.append("--show")
        placement = stacked_windows().get(side)
        if placement:
            values["env.CRASH_RESTART_WINDOW"] = placement
            values["env.SDL_VIDEO_DRIVER"] = "x11"  # a Wayland window cannot choose its place
    elif sys.platform.startswith("linux"):
        width, height = OFFSCREEN_SIZE
        values["env.CRASH_WINDOW_SIZE"] = f"{width}x{height}"
        # The profiles' own window (CRASH_RESTART_WINDOW) is applied after CRASH_WINDOW_SIZE.
        values["env.CRASH_RESTART_WINDOW"] = f"0,0,{width},{height}"
    one_side = options.env_host if side == "host" else options.env_client
    for pair in scenario.get("env", []) + options.env + one_side:
        key, _, value = pair.partition("=")
        values[f"env.{key}"] = value
    for key, value in values.items():
        command += ["--set", f"{key}={value}"]
    with open(output, "wb") as log:
        # Its own process group, so run_game and the game it started can be stopped together.
        return subprocess.Popen(command, cwd=ROOT, stdout=log, stderr=subprocess.STDOUT,
                                start_new_session=os.name == "posix")


def stop(process):
    """Only the process group this runner started."""
    if process.poll() is None:
        if os.name == "posix":
            os.killpg(process.pid, signal.SIGKILL)
        else:
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(process.pid)], capture_output=True)
        process.wait()


SHOT_RE = re.compile(r"\[mp\]\[test\] photo (\S+) frame=(\d+)")


def shots(run):
    """name -> the picture a "photo" line of that run.log asked for."""
    if not run or not (run / "run.log").is_file():
        return {}
    files = sorted((int(m[1]), p) for p in run.glob("screenshot_*.png") if (m := re.match(r"screenshot_(\d+)$", p.stem)))
    out = {}
    for name, frame in SHOT_RE.findall((run / "run.log").read_text(encoding="utf-8", errors="replace")):
        found = next((f for f in files if int(frame) <= f[0] <= int(frame) + 30), None)
        if found:
            out[name] = found[1]
            files.remove(found)
    return out


def side_by_side(folder, runs):
    """One picture per shot, host left and client right (ffmpeg; without it two files), and pairs.html with them all."""
    host, client = shots(runs.get("host")), shots(runs.get("client"))
    rows, out = [], []
    ffmpeg = shutil.which("ffmpeg")
    for name in host:
        if name not in client:
            continue
        pictures = [folder / f"pair_{name}.png"]
        fit = "scale=960:810:force_original_aspect_ratio=decrease,pad=960:810:(ow-iw)/2:(oh-ih)/2"
        done = ffmpeg and subprocess.run([ffmpeg, "-v", "error", "-y", "-i", str(host[name]), "-i", str(client[name]), "-filter_complex",
                                          f"[0]{fit}[a];[1]{fit}[b];[a][b]hstack=inputs=2", "-frames:v", "1", str(pictures[0])],
                                         capture_output=True).returncode == 0
        if not done:
            pictures = [folder / f"{name}_{side}.png" for side in ("host", "client")]
            shutil.copy2(host[name], pictures[0])
            shutil.copy2(client[name], pictures[1])
        out += [p.name for p in pictures]
        rows.append(f"<h2>{html.escape(name)}</h2>" + "".join(f'<img src="{p.name}" width="{98 // len(pictures)}%">' for p in pictures))
    if rows:
        (folder / "pairs.html").write_text("<!doctype html><title>host | client</title>" + "\n".join(rows), encoding="utf-8")
    return out


def run_scenario(scenario, options, out):
    folder = out / scenario["name"]
    folder.mkdir(parents=True, exist_ok=True)
    timeout, delay = scenario["timeout"], scenario["client_delay"]
    errors = []
    if not scenario["level"]:
        return analyse(scenario["name"], None, None, ["the scenario has no '# level:' header"])
    profiles = dict(LOBBY_PROFILES if scenario["lobby"] else TEST_PROFILES)
    load_at_start = load_average()
    if scenario["solo"]:
        del profiles["client"]
    before = {side: run_directories(profile) for side, profile in profiles.items()}
    processes = {}
    try:
        processes["host"] = start("host", profiles["host"], scenario, timeout, options, folder / "host_runner.log")
        try:
            if scenario["solo"]:
                raise subprocess.TimeoutExpired("", 0)
            processes["host"].wait(timeout=delay)
            errors.append(f"the host ended before the client started (see {folder / 'host_runner.log'})")
        except subprocess.TimeoutExpired:
            if not scenario["solo"]:
                processes["client"] = start("client", profiles["client"], scenario, max(timeout - delay + CLIENT_EXTRA, 1),
                                        options, folder / "client_runner.log")
        for side, process in processes.items():
            try:
                process.wait(timeout=timeout + CLIENT_EXTRA + WAIT_GRACE)
            except subprocess.TimeoutExpired:
                errors.append(f"{side}: run_game did not end and was killed")
                stop(process)
    finally:
        for process in processes.values():
            stop(process)
    loads = (load_at_start, load_average())
    logs, runs, states = {}, {}, {}
    for side, profile in profiles.items():
        new = sorted(run_directories(profile) - before[side], key=lambda p: p.stat().st_mtime)
        logs[side] = None
        if new and (new[-1] / "run.log").is_file():
            logs[side] = folder / f"{side}.log"
            shutil.copy2(new[-1] / "run.log", logs[side])
            runs[side] = new[-1]
            state = new[-1] / f"state_{side}.tsv"
            if state.is_file():
                states[side] = folder / f"state_{side}.tsv.gz"
                with open(state, "rb") as raw, gzip.open(states[side], "wb", 5) as packed:
                    shutil.copyfileobj(raw, packed)
                state.unlink()
    if scenario["solo"]:
        states["client"] = states.get("host")  # itself: only the detectors of one machine run
    sides = {side: network(scenario, options, side) for side in profiles}
    result = analyse(scenario["name"], logs["host"], logs.get("client"), errors, loads, states,
                     {"lag": max(delay_of(values) for values in sides.values()), "require": scenario["require"],
                      "solo": scenario["solo"], "controls": scenario["controls"], "reloads": scenario.get("reloads"),
                      "script": scenario["path"].read_text(encoding="utf-8", errors="replace"),
                      "fps": {side: frame_limit(options, profile) for side, profile in profiles.items()},
                      "network": sides, "known": scenario["known"]})
    result["pictures"] = side_by_side(folder, runs)
    result["level"], result["level_forced"] = scenario["level"], scenario["level_forced"]
    prune_screenshots([run for side, profile in profiles.items() for run in run_directories(profile) - before[side]],
                      result["passed"])
    return result


def screenshots_of(run):
    """The screenshot_*.png files of a run, its restart_* folders included; the copied userdata is never touched."""
    return [p for p in run.rglob("screenshot_*.png") if "userdata" not in p.parts and p.is_file()]


def delete_screenshots(run):
    remove_all(screenshots_of(run))


def prune_screenshots(new_runs, passed):
    """Screenshots are nearly all the size of build/runs; logs and the rest stay. A passed scenario loses them (the
    report's pictures are already copies in --out); a failed one keeps them while it is among the newest failures."""
    if passed:
        for run in new_runs:
            delete_screenshots(run)
        return
    if not new_runs:
        return
    mark = min(run.name for run in new_runs)  # starts with the time: one per scenario, sorts by age
    for run in new_runs:
        (run / FAILED_MARK).write_text(mark, encoding="utf-8")
    failed = {}
    for file in RUNS.glob(f"*/{FAILED_MARK}"):
        failed.setdefault(file.read_text(encoding="utf-8"), []).append(file.parent)
    for old in sorted(failed, reverse=True)[FAILED_RUNS_WITH_PICTURES:]:
        for run in failed[old]:
            delete_screenshots(run)


def run_passed(run):
    """result.json of a run (run_game writes it when the run ends): True or False, None while running or unknown."""
    try:
        return json.loads((run / "result.json").read_text(encoding="utf-8"))["passed"] is True
    except (OSError, ValueError, KeyError, TypeError):
        return None


def report_passed(folder):
    try:
        return json.loads((folder / "report.json").read_text(encoding="utf-8")).get("passed") is True
    except (OSError, ValueError, AttributeError):
        return False


def is_worktree(folder):
    """Never pruned: a git worktree (build/worktree-* or a folder of its own), nor a symlink."""
    return folder.is_symlink() or (folder / ".git").exists()


def plan_runs(runs=None):
    """The screenshot files of build/runs that pruning deletes: a passed run's beyond the newest KEEP_PASSED_RUNS, and
    a failed run's beyond the newest FAILED_RUNS_WITH_PICTURES failures (one per scenario, by its mark)."""
    runs = RUNS if runs is None else Path(runs)
    if not runs.is_dir():
        return []
    doomed, failed, passed_kept = [], {}, 0
    for run in sorted((p for p in runs.iterdir() if p.is_dir() and not is_worktree(p)), key=lambda p: p.name, reverse=True):
        mark = run / FAILED_MARK
        if mark.is_file():  # a failure counts whether or not it has pictures left
            failed.setdefault(mark.read_text(encoding="utf-8"), []).extend(screenshots_of(run))
        elif run_passed(run):
            pictures = screenshots_of(run)
            if pictures:
                passed_kept += 1
                if passed_kept > KEEP_PASSED_RUNS:
                    doomed += pictures
    for old in sorted(failed, reverse=True)[FAILED_RUNS_WITH_PICTURES:]:
        doomed += failed[old]
    return doomed


def plan_reports(output=None):
    """build/mp_tests: the report folders beyond the newest KEEP_REPORTS, removed whole; of the kept ones, the pictures
    of all but the newest KEEP_REPORT_PICTURES, except those of the newest FAILED_RUNS_WITH_PICTURES failures."""
    output = OUTPUT if output is None else Path(output)
    if not output.is_dir():
        return [], []
    folders = sorted((p for p in output.iterdir() if p.is_dir() and not is_worktree(p)),
                     key=lambda p: p.stat().st_mtime, reverse=True)
    whole, pictures, failed_kept = folders[KEEP_REPORTS:], [], 0
    for index, folder in enumerate(folders[:KEEP_REPORTS]):
        failed = not report_passed(folder)
        failed_kept += failed
        if index < KEEP_REPORT_PICTURES or (failed and failed_kept <= FAILED_RUNS_WITH_PICTURES):
            continue
        pictures += [p for p in folder.rglob("*.png") if p.is_file() and not p.is_symlink()]
    return whole, pictures


def size_of(path):
    if path.is_dir() and not path.is_symlink():
        return sum(f.stat().st_size for f in path.rglob("*") if f.is_file() and not f.is_symlink())
    return path.stat().st_size if path.is_file() else 0


def remove_all(paths):
    for path in paths:
        if path.is_dir() and not path.is_symlink():
            shutil.rmtree(path)
        else:
            path.unlink(missing_ok=True)


def cleanup(dry_run=False):
    """Prunes build/runs and build/mp_tests; with dry_run it only plans (reads, removes nothing)."""
    runs = plan_runs()
    whole, pictures = plan_reports()
    result = {"runs": runs, "reports": whole, "report_pictures": pictures,
              "runs_bytes": sum(map(size_of, runs)), "reports_bytes": sum(map(size_of, whole + pictures))}
    if not dry_run:
        remove_all(runs + whole + pictures)
    return result


def describe_cleanup(result, dry_run):
    freed = result["runs_bytes"] + result["reports_bytes"]
    return (f"build/runs: {len(result['runs'])} screenshot file(s), {result['runs_bytes'] / 1e9:.2f} GB; "
            f"build/mp_tests: {len(result['reports'])} report folder(s) and {len(result['report_pictures'])} picture(s), "
            f"{result['reports_bytes'] / 1e9:.2f} GB; {'would free' if dry_run else 'freed'} {freed / 1e9:.2f} GB")


def lock_runner():
    """Held while the games run: a second mp_test.py would share the network port with the first."""
    OUTPUT.mkdir(parents=True, exist_ok=True)
    handle = open(OUTPUT / ".lock", "w")
    try:
        import fcntl
        fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
    except ImportError:
        pass
    except OSError:
        raise SystemExit("another mp_test.py is running its games; wait for it to finish")
    return handle


def interrupt(*_):
    raise KeyboardInterrupt


def key_value(text):
    key, sep, value = text.partition("=")
    if not sep or not key.strip():
        raise argparse.ArgumentTypeError(f"expected KEY=VALUE, got {text!r}")
    return text


def level_name(text):
    if not re.fullmatch(r"[A-Za-z0-9_]+", text):
        raise argparse.ArgumentTypeError(f"expected a level name such as L1_E2, got {text!r}")
    return text


def positive(text):
    try:
        value = int(text)
    except ValueError:
        value = 0
    if value < 1:
        raise argparse.ArgumentTypeError(f"expected a whole number of frames per second, got {text!r}")
    return value


def game_levels():
    """The story levels of the game: the level folders the game files were extracted to (tools/assets.py)."""
    folder = ASSETS / "levels"
    names = sorted(p.name for p in folder.glob("*") if p.is_dir() and LEVEL_FOLDER.fullmatch(p.name)) if folder.is_dir() else []
    if not names:
        raise SystemExit(f"no level folders in {folder} (the game files, extracted by tools/assets.py)")
    return names


def prune_command(dry_run):
    """--prune: the cleanup of cleanup(), by hand. Under the runner's lock, so no games are running on the folders."""
    lock = None if dry_run else lock_runner()
    try:
        result = cleanup(dry_run)
    finally:
        if lock:
            lock.close()
    print(describe_cleanup(result, dry_run))
    for path in result["reports"]:
        print(f"   {'would remove' if dry_run else 'removed'} {path}")
    return 0


def main(argv=None):
    parser = argparse.ArgumentParser(description="Runs the online test scenarios of tests/online/*.mpt.")
    parser.add_argument("names", nargs="*", metavar="NAME", help="scenarios to run")
    parser.add_argument("--all", action="store_true", help="run every scenario")
    parser.add_argument("--list", action="store_true", help="list the scenarios")
    parser.add_argument("--exe", default="build/CrashOTTRecomp", help="game executable (default: %(default)s)")
    parser.add_argument("--exe-host", help="the host's executable, when not --exe (tools/proton_game.py: the Windows build)")
    parser.add_argument("--exe-client", help="the client's executable, when not --exe")
    parser.add_argument("--lag", type=int, metavar="MS", help=f"one-way delay of received packets (default {NETWORK['lag']})")
    parser.add_argument("--jitter", type=int, metavar="MS", help=f"extra random delay, up to MS (default {NETWORK['jitter']})")
    parser.add_argument("--loss", type=int, metavar="PCT", help=f"percentage of packets dropped (default {NETWORK['loss']})")
    parser.add_argument("--env", action="append", default=[], type=key_value, metavar="KEY=VALUE",
                        help="a variable for both games (A/B runs): the shell's CRASH_* never reach them")
    parser.add_argument("--env-host", action="append", default=[], type=key_value, metavar="KEY=VALUE",
                        help="a variable for the host's game only (repeatable)")
    parser.add_argument("--env-client", action="append", default=[], type=key_value, metavar="KEY=VALUE",
                        help="a variable for the client's game only (repeatable)")
    parser.add_argument("--show", action="store_true",
                        help="open both games' windows, stacked on a portrait monitor (default: offscreen, Linux)")
    parser.add_argument("--fps-host", type=positive, metavar="N", help="frame limit of the host's game (default: its profile's)")
    parser.add_argument("--fps-client", type=positive, metavar="N", help="frame limit of the client's game (default: its profile's)")
    parser.add_argument("--level", type=level_name, metavar="NAME",
                        help="level for both games instead of each scenario's '# level:' (e.g. L1_E2); the report says so")
    parser.add_argument("--all-levels", action="store_true",
                        help="run each scenario once per story level of the game, each in OUT/<level>/ (use with play)")
    parser.add_argument("--state", nargs=2, metavar=("HOST", "CLIENT"), help="with --compare: their state_*.tsv[.gz]")
    parser.add_argument("--out", metavar="DIR", help="output folder (default: build/mp_tests/<timestamp>)")
    parser.add_argument("--compare", nargs=2, metavar=("HOST_LOG", "CLIENT_LOG"), help="only analyse two logs")
    parser.add_argument("--prune", action="store_true",
                        help="only prune build/runs (screenshots) and build/mp_tests (old reports), then exit")
    parser.add_argument("--dry-run", action="store_true", help="with --prune: print what would be removed, remove nothing")
    options = parser.parse_args(argv)
    if options.dry_run and not options.prune:
        parser.error("--dry-run goes with --prune")
    if options.prune:
        return prune_command(options.dry_run)
    if options.all_levels and (options.level or options.compare):
        parser.error("--all-levels takes each level from the game's own list: not with --level or --compare")

    out =Path(options.out).resolve() if options.out else OUTPUT / datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
    if options.list:
        for path in scenario_files():
            s = read_scenario(path)
            print(f"{s['name']:28} {s['level']:8} {s['timeout']:4} s  {s['description']}")
        return 0
    if options.compare:
        host = Path(options.compare[0])
        begin = parse_log(host.read_text(encoding="utf-8", errors="replace"))["begin"] if host.is_file() else None
        states = dict(zip(("host", "client"), options.state)) if options.state else None
        name = begin["scenario"] if begin else "compare"
        path = SCENARIOS / f"{name}.mpt"
        header = read_scenario(path) if path.is_file() else {"require": "", "solo": False, "controls": False}
        results = [analyse(name, *options.compare, states=states,
                           options={"lag": (options.lag or 0) + (options.jitter or 0), "require": header["require"], "solo": header["solo"],
                                    "controls": header["controls"], "reloads": header.get("reloads"), "known": header.get("known")})]
    else:
        available = {p.stem: p for p in scenario_files()}
        names = list(available) if options.all else [Path(n).stem for n in options.names]
        unknown = [n for n in names if n not in available]
        if unknown or not names:
            parser.error(f"unknown scenario: {', '.join(unknown)}" if unknown else
                         f"no scenario to run (names, or --all with files in {SCENARIOS})")
        scenarios = [read_scenario(available[n]) for n in names]
        if options.level:  # both games boot this level (start() passes scenario["level"] as the boot spec)
            for scenario in scenarios:
                scenario["level"], scenario["level_forced"] = options.level, True
        levels = game_levels() if options.all_levels else [None]
        lock = lock_runner()
        signal.signal(signal.SIGTERM, interrupt)
        results = []
        try:
            for scenario in scenarios:
                for level in levels:
                    job = dict(scenario, level=level, level_forced=True) if level else scenario
                    print(f"== {scenario['name']}{' at ' + level if level else ''} (up to {scenario['timeout']} s)", flush=True)
                    results.append(run_scenario(job, options, out / level if level else out))
                    if level:
                        results[-1].update(sweep=True, folder=f"{level}/{scenario['name']}")
                    print(f"   {results[-1]['status']}", flush=True)
                    write_report(out, results)   # partial reports survive an interrupted run
        except KeyboardInterrupt:
            print("interrupted")
            return 130
        finally:
            lock.close()

    write_report(out, results)
    for r in results:
        print(f"{r['status']} {label(r)}" + (f": {r['known']}" if r["known"] else ""))
        for failure in r["unreliable"] + r["fails"][:8] + r["missing"]:
            print(f"     {failure}")
    print(f"report: {out / 'report.md'}")
    return 0 if all(accepted(r) for r in results) else 1


if __name__ == "__main__":
    sys.exit(main())
