#!/usr/bin/env python3
"""Runs two local lockstep copies (host + join) and compares their sim_state.

This is a 1-PC stand-in for a 2-PC test: both copies use net_host/net_join with
scripted pads and simulated network conditions, so no real second machine is needed.

Examples:
  python tools/lockstep_test.py
  python tools/lockstep_test.py --lag 120 --jitter 60 --loss 5
  python tools/lockstep_test.py --slow-b 19 --cpus-b 2   # slow guest (CPU contention)
  python tools/lockstep_test.py --runs build/runs/lockstep_test
"""
from __future__ import annotations

import argparse
import os
import signal
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

TEMPLATE = r"""
[paths]
exe = "build/CrashOTTRecomp.exe"
game = ""
mods = "dist/mods"
userdata = "dist/userdata"
test_userdata = "tests/userdata_base"
test_shadercache = "tests/shadercache"
languages = "languages"
data = "private"
dist = "dist"
runs = "build/runs"

[build]
auto = false
build_dir = "build"
target = "CrashOTTRecomp"

[profiles.net_host]
description = "lockstep test host"
build = "same"
boot = "level:L1_E1"
pad = "none"
skip_cinematics = true
dev_invincible = true
dev_lua_file = "tools/dev_lua/sim_fight.lua"
screenshots = [5, 10, 30, 60, 100, 150, 200]
duration = {duration}
timeout = {timeout}
restart = "L2_E2"
restart_after = 35
restart_env = {{ CRASH_FIRST_RIDE = "1", CRASH_MP_ROLE = "join" }}
restart_timeout = 40
env = {{ CRASH_LOCKSTEP = "host", CRASH_LOCKSTEP_SCRIPT = "1", CRASH_LOCKSTEP_LAG = "{lag}", CRASH_LOCKSTEP_JITTER = "{jitter}", CRASH_LOCKSTEP_LOSS = "{loss}", CRASH_DEV_ONE_HIT_TITANS = "1", CRASH_LIGHTBAR_TRACE = "1", CRASH_MP = "1", CRASH_MP_ROLE = "host", CRASH_MP_ACTIONS = "0", CRASH_MP_PORT = "48030", CRASH_RESTART_WINDOW = "0,0,960,540" }}

[profiles.net_join]
description = "lockstep test join"
build = "same"
boot = "level:L1_E1"
pad = "none"
skip_cinematics = true
dev_invincible = true
dev_lua_file = "tools/dev_lua/sim_fight.lua"
screenshots = [5, 10, 30, 60, 100, 150, 200]
duration = {duration}
timeout = {timeout}
restart = "L2_E2"
restart_after = 35
restart_env = {{ CRASH_FIRST_RIDE = "1", CRASH_MP_ROLE = "join" }}
restart_timeout = 40
env = {{ CRASH_LOCKSTEP = "join", CRASH_LOCKSTEP_SCRIPT = "1", CRASH_LOCKSTEP_LAG = "{lag}", CRASH_LOCKSTEP_JITTER = "{jitter}", CRASH_LOCKSTEP_LOSS = "{loss}", CRASH_DEV_ONE_HIT_TITANS = "1", CRASH_LIGHTBAR_TRACE = "1", CRASH_MP = "1", CRASH_MP_ROLE = "host", CRASH_MP_ACTIONS = "0", CRASH_MP_PORT = "48040", CRASH_RESTART_WINDOW = "960,0,960,540" }}
"""


def sh(cmd, **kw):
    print("+", " ".join(cmd), flush=True)
    return subprocess.Popen(cmd, **kw)


def newest_run(runs_dir: Path) -> Path | None:
    if not runs_dir.exists():
        return None
    dirs = [p for p in runs_dir.iterdir() if p.is_dir()]
    return max(dirs, key=lambda p: p.stat().st_mtime) if dirs else None


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--lag", type=int, default=60, help="simulated one-way lag ms")
    ap.add_argument("--jitter", type=int, default=30, help="simulated jitter ms")
    ap.add_argument("--loss", type=int, default=2, help="simulated packet loss percent")
    ap.add_argument("--duration", type=int, default=240)
    ap.add_argument("--timeout", type=int, default=280)
    ap.add_argument("--slow-b", type=int, default=0, help="nice level for join (0 = normal)")
    ap.add_argument("--cpus-b", type=str, default="", help="taskset CPU list for join, e.g. 0,1")
    ap.add_argument("--runs", default="build/runs/lockstep_test")
    ap.add_argument("--no-dist", action="store_true", help="run build exe instead of dist")
    args = ap.parse_args()

    runs = (ROOT / args.runs)
    a_runs = runs / "a"
    b_runs = runs / "b"
    for d in (a_runs, b_runs):
        d.mkdir(parents=True, exist_ok=True)

    cfg = runs / "config.toml"
    cfg.write_text(TEMPLATE.format(lag=args.lag, jitter=args.jitter, loss=args.loss, duration=args.duration, timeout=args.timeout))

    py = sys.executable
    base = [py, "tools/run_game.py", "--config", str(cfg), "--no-build"]
    if not args.no_dist:
        base.append("--dist")

    a_cmd = base + ["net_host", "--runs", str(a_runs)]
    b_cmd = base + ["net_join", "--runs", str(b_runs)]
    b_prefix = []
    if args.cpus_b:
        b_prefix += ["taskset", "-c", args.cpus_b]
    if args.slow_b:
        b_prefix += ["nice", "-n", str(args.slow_b)]
    b_cmd = b_prefix + b_cmd

    out_a = open(runs / "host.out", "w")
    out_b = open(runs / "join.out", "w")
    procs = []
    try:
        procs.append(sh(a_cmd, cwd=ROOT, stdout=out_a, stderr=subprocess.STDOUT))
        time.sleep(7)
        procs.append(sh(b_cmd, cwd=ROOT, stdout=out_b, stderr=subprocess.STDOUT))
        rc = [p.wait() for p in procs]
    except KeyboardInterrupt:
        for p in procs:
            p.send_signal(signal.SIGINT)
        for p in procs:
            try:
                p.wait(timeout=10)
            except Exception:
                p.kill()
        rc = [1, 1]
    finally:
        out_a.close(); out_b.close()

    a = newest_run(a_runs)
    b = newest_run(b_runs)
    print("\n== runs ==")
    print("host:", a)
    print("join:", b)
    if not a or not b:
        print("missing run dirs")
        return 1

    a_state = a / "sim_state.txt"
    b_state = b / "sim_state.txt"
    if a_state.exists() and b_state.exists():
        print("\n== compare ==")
        subprocess.run([py, "tools/sim_compare.py", str(a_state), str(b_state)], cwd=ROOT)
    else:
        print("missing sim_state.txt (sim/lockstep did not start?)")
        if not a_state.exists(): print(" no", a_state)
        if not b_state.exists(): print(" no", b_state)

    print("\n== lockstep ==")
    for name, d in (("host", a), ("join", b)):
        log = d / "run.log"
        if not log.exists():
            continue
        txt = log.read_text(errors="replace").splitlines()
        interesting = [l for l in txt if "[lockstep]" in l or "took over 2 s" in l or "DESYNC" in l]
        stalls = sum(1 for l in txt if "took over 2 s" in l)
        desync = sum(1 for l in txt if "DESYNC" in l)
        print(f"[{name}] stalls={stalls} desync_lines={desync}")
        for l in interesting[:4] + interesting[-6:]:
            print(" ", l)
    return 0 if rc == [0, 0] else 1


if __name__ == "__main__":
    raise SystemExit(main())
