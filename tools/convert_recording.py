"""Converts a profile recorded with F5 (config/recorded/<name>.toml) to one that boots straight into
the game (runtime/settings/direct_boot.h) instead of replaying the way through the intros and menus.
The recording itself is left as it is: the new profile goes to config/recorded/<name>_boot.toml.

    python tools/convert_recording.py recorded_20261020_221744 --boot load:1
    python tools/convert_recording.py recorded_20261020_221744 --boot load:1 --no-calibrate

The recorded replay starts at the game's first controller read and walks the menus (START on the
logos, DOWN, A on LOAD GAME...). The converted one boots with `boot` and starts with
[t, "EVENT", "gameplay_ready"]: the replay waits for the player to have control and re-aligns its
timeline there, so the recorded play keeps its distance to that moment. What came before it (the
menus) is dropped; everything after it (presses, sticks, the loads' SYNC, SHOT, END) is kept.

When the player got control in the recording is not written in it (older recordings have no
events), so by default the converter replays the original once (tools/run_game.py, alone, a copy
of its saves) and reads it from the run's log: the tick of the first gameplay_ready minus how far
the SYNCs had moved the timeline by then. --no-calibrate uses the last load (SYNC) before the
recorded part instead, which is earlier than the real moment (the title card, the HUD fading in)
by up to a second or so. Recordings made now have EVENT entries already; they don't need this.
"""
import argparse
import re
import subprocess
import sys
import tomllib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RECORDED = ROOT / "config" / "recorded"
TICKS = 30
SYNC_LINE = re.compile(r"^\[input\] replay sync \d+ at t=([\d.]+) s: .*\(tick (-?\d+), timeline ([+-][\d.]+) s\)", re.MULTILINE)
EVENT_LINE = re.compile(r"^\[test\] event (\w+) \(frame \d+, input clock [-\d.]+ s, tick (-?\d+)\)", re.MULTILINE)


def calibrate(name, anchor, runs):
    """Replays the recording once and returns the recorded time (s) of the first `anchor` event."""
    print(f"calibrating: running {name} once to see when {anchor} happens (unattended, on a copy of the saves)...")
    command = [sys.executable, str(ROOT / "tools" / "run_game.py"), name, "--no-build", "--runs", runs]
    output = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace").stdout
    print(output)
    folder = re.search(r"folder: (.+)", output)
    if not folder:
        raise SystemExit("run folder not found in run_game.py's output")
    log = (Path(folder.group(1).strip()) / "run.log").read_text(encoding="utf-8", errors="replace")
    event = next((int(m.group(2)) for m in EVENT_LINE.finditer(log) if m.group(1) == anchor), None)
    if event is None:
        raise SystemExit(f"event {anchor} did not happen while replaying the recording (does the exe have direct boot? build first)")
    # The shift in effect at that tick: the last SYNC that ended before it.
    shift = 0.0
    for m in SYNC_LINE.finditer(log):
        if int(m.group(2)) <= event:
            shift = float(m.group(3))
    recorded = event / TICKS - shift
    print(f"{anchor}: replay tick {event}, timeline {shift:+.2f} s -> {recorded:.2f} s in recording time")
    return recorded


def entry_text(entry):
    def value(v):
        return f'"{v}"' if isinstance(v, str) else (f"{v:.2f}" if isinstance(v, float) else str(v))
    return "[" + ", ".join(value(v) for v in entry) + "]"


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description="Converts an F5 recording to start with direct boot.")
    parser.add_argument("name", help="recorded profile name (config/recorded/<name>.toml)")
    parser.add_argument("--boot", required=True, help='boot of the new profile: "load:1", "load:2:L1_E3", "level:L1_E2"...')
    parser.add_argument("--anchor", default="gameplay_ready", help="event where the replay restarts (default gameplay_ready)")
    parser.add_argument("--no-calibrate", action="store_true", help="don't run the recording; use the last SYNC before F5")
    parser.add_argument("--runs", default="build/auto_tests/conversion", help="calibration run folder")
    args = parser.parse_args()

    source = RECORDED / f"{args.name}.toml"
    with open(source, "rb") as f:
        profile = tomllib.load(f)["profiles"][args.name]
    text = source.read_text(encoding="utf-8")
    replay = profile["replay"]
    f5 = re.search(r"# --- F5: (?:recording starts|inicio da gravacao) \(([\d.]+) s\)", text)
    start = float(f5.group(1)) if f5 else min(e[0] for e in replay if e[1] == "SHOT")

    if args.no_calibrate:
        syncs = [e[0] for e in replay if e[1] == "SYNC" and e[0] <= start]
        if not syncs:
            raise SystemExit("no SYNC before F5: use calibration")
        anchor_time = syncs[-1]
        print(f"no calibration: {args.anchor} at the last SYNC before F5, {anchor_time:.2f} s")
    else:
        anchor_time = calibrate(args.name, args.anchor, args.runs)
    if anchor_time > start:
        print(f"warning: {args.anchor} came after F5 ({anchor_time:.2f} > {start:.2f} s): what was recorded before it is dropped")

    # A load (SYNC) that ended by the anchor would move the timeline away from it again.
    kept = [e for e in replay if e[0] > anchor_time or (e[0] == anchor_time and e[1] != "SYNC")]
    dropped = [e for e in replay if e[0] < anchor_time and e[1] != "SYNC"]
    new_name = f"{args.name}_boot"
    lines = [f"# Converted from {source.name} by tools/convert_recording.py: starts with boot = {args.boot!r} and",
             f"# realigns at {args.anchor} (recording: {anchor_time:.2f} s); the path through the menus ({len(dropped)} entries before) was removed.",
             f"[profiles.{new_name}]",
             f'description = "{profile.get("description", "")} | convertido: boot {args.boot}, a partir de {args.anchor}"',
             "test = false",
             f"timeout = {int(max(e[0] for e in replay) - anchor_time + 90)}",
             f"audio = {'true' if profile.get('audio', True) else 'false'}",
             'userdata_mode = "copy"']
    if profile.get("userdata_from"):
        lines.append(f'userdata_from = "{profile["userdata_from"]}"   # relative to this file')
    if profile.get("env"):
        lines.append("env = { " + ", ".join(f"{k} = '{v}'" for k, v in profile["env"].items()) + " }")
    lines.append(f'boot = "{args.boot}"')
    lines.append("replay = [")
    lines.append(f'    [{anchor_time:.2f}, "EVENT", "{args.anchor}"],   # the player has control (the replay waits and realigns here)')
    row = []
    for e in kept:
        item = entry_text(e)
        if e[1] in ("SYNC", "SHOT", "END", "EVENT", "WAIT"):
            if row:
                lines.append("    " + " ".join(row))
                row = []
            lines.append(f"    {item},")
        else:
            row.append(item + ",")
            if len(row) == 4:
                lines.append("    " + " ".join(row))
                row = []
    if row:
        lines.append("    " + " ".join(row))
    lines.append("]")
    lines.append("expect = { exit = [\"ok\"], events = [\"" + args.anchor + "\"], log_absent = ['\\[fatal\\]', '\\[crash\\]', "
                 "'replay sync .* timed out', 'replay event .* timed out'], log_contains = ['\\[input\\] replay finished'] }")
    target = RECORDED / f"{new_name}.toml"
    target.write_text("\n".join(lines) + "\n", encoding="utf-8")
    print(f"wrote {target.relative_to(ROOT)} ({len(kept)} entries; {len(dropped)} menu-path entries removed)")
    print(f"run with: python tools/run_game.py {new_name}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
