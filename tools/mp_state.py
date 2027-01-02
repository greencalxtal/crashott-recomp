#!/usr/bin/env python3
"""Compares what the two machines of an online run showed, frame by frame (runtime/online/mp_watch.cpp).

    python3 tools/mp_state.py HOST CLIENT [--lag MS] [--json]     state_host.tsv(.gz) and state_client.tsv(.gz)
    python3 tools/mp_state.py --legacy HOST_RUN_LOG CLIENT_RUN_LOG  runs older than mp_watch ([mp] enemies / anim lines)

Rows, space separated, t = that game's steady clock in ms. It need not be the same on both sides (under Wine it is
not Linux's): the header's clock=<t> unix=<wall clock ms> are one instant, and t is moved to the wall clock as the
file is read (one PC only). A file without them is taken as it is.
  A t name kind parent x y z bx by bz yaw tree node ntime mode hp stun flags target state
      an actor. name: 16 hex, or P<slot> for a player; kind: its controller's vtable; parent: the actor it is attached
      to, or the titan a player rides (- = none); b: its physics body; yaw: degrees; tree/node/ntime: fight tree
      (0 0 -1 = none); flags: 1 visible, 2 on ground, 4 in play, 8 has physics, 16 has render, 32 knocked out,
      64 stunned. Written every frame while it changes, else every 100 ms (characters) or 5 s (the rest).
  D t name                      it is gone
  W t room cutscene frame stat:value,...   the world, on change and every second
  H t victim attacker delta applied        a change of hitpoints (applied 1: the host's value being written)
  M t text                      the director: steps, observe, photo
The host is the reference for everything except a player and what it rides: their reference is that player's machine.
"""
import argparse
import bisect
import gzip
import json
import math
import re
import sys
from collections import Counter, defaultdict, namedtuple

Row = namedtuple("Row", "t name kind parent pos body yaw tree node ntime mode hp stun flags target state")
Finding = namedtuple("Finding", "detector level name kind t0 t1 value limit text")

VISIBLE, ON_GROUND, IN_PLAY, HAS_PHYSICS, HAS_RENDER, OUT, STUNNED = 1, 2, 4, 8, 16, 32, 64
NAMES = {"82017B04": "NPC", "82017B8C": "titan", "82017D5C": "fodder", "82017E5C": "strong", "82017F0C": "bear",
         "82017CDC": "captain", "82017C5C": "boss", "82016A6C": "collectable", "82016794": "breakable",
         "8201662C": "accessory", "82017DDC": "shooter", "82016BD4": "crash", "8201740C": "interactable",
         "82016984": "cheerleader",
         "82018CCC": "switch", "820184E4": "script", "8201670C": "breakablebase"}
# 82017DDC is the game's "Projectile" class: the jackable titans that shoot (Parafox), not their shots.
TITANS = {"82017B8C", "82017E5C", "82017F0C", "82017CDC", "82017DDC"}
ENEMIES = TITANS | {"82017B04", "82017D5C", "82017C5C"}
ACCESSORY, CRASH, COLLECTABLE = "8201662C", "82016BD4", "82016A6C"
PROJECTILE = "82018434"  # the game's ProjectileAmmo: each machine makes its own shots, under its own names


def alive(row):
    """A big one goes to 0 hitpoints and fights on; only the others are dead at 0."""
    return row.hp != 0 or row.kind in TITANS
STAT_MOJO = "21"
SHARED_STATS = (STAT_MOJO, "24")  # the host's: mojo, mojo room score
SILENT = 6500

# Limits. Units are the game's (Crash is about 1.2 tall), times ms. Changed only by the calibration step.
L = {
    "follow_ms": 20000,  # after a level change asked of one side only
    "in_sight": 60.0,   # units from a player: beyond this a prop's state is not judged
    "delay": 250,            # a view may show what its reference showed up to this long ago (+ 2 x lag)
    "zone": 8.0,             # players apart when the client has just come in
    "apart_player": 2.0, "apart": 1.5, "apart_ms": 1000,
    "jump_speed": 20.0, "jump_window_ms": 30, "jump_step": 0.5, "jumps_per_min": 6.0, "jumps_min": 3,
    "twitch_ratio": 2.0, "twitch_extra": 0.3, "twitch_min": 5,       # reversals per moving second
    "stuck_ms": 3000, "stuck_ref": 1.5, "stuck_view": 0.3,
    "frozen_ms": 6000, "frozen_reach": 12.0, "frozen_range": 0.3, "frozen_share": 0.5, "frozen_windows": 4,
    "tug": 1.0, "tug_ms": 500,
    "height": 0.5, "height_ms": 1000, "hover_ms": 2000,
    "stopped_ms": 300,  # a Crash's animation time unchanged for this long on both: the world is stopped there
    "seat": 0.4, "seat_ms": 500, "accessory": 0.4, "accessory_near": 1.5, "pose_ms": 1500,
    "anim_ms": 1000, "anim_share": 0.15,
    "treadmill_ms": 1500,  # the game alone does it for 1 s (the baseline scenario)
    "yaw": 60.0, "yaw_ms": 1000,
    "late_ms": 700, "hp_ms": 1500, "gone_ms": 2500, "loose_ms": 1000,  # a collectable on one machine only: about 1 s to arrive
    "visible_ms": 1000, "state_ms": 2500, "stat_ms": 3000,
    "target_ms": 1500,
    "drop_near": 2.0, "drop_flight_ms": 150,  # a collectable in flight or at rest (states 1-3): where the host has it
    "drop_rest": 0.5, "drop_rest_ms": 500,
    "drop_blink_ms": 250, "drop_gone_ms": 300,  # plus 2 x lag, as the window of the other detectors
    "jump_own_ms": 350, "jump_own_share": 0.6,  # a player's jump the reference made itself (own_speed) is no jump
    "mover_reach": 1.0, "mover_dist": 2.0, "mover_ms": 1500,  # a moving piece: the client's place vs the host's lately
    "mover_enter_ms": 5000, "mover_ahead_ms": 100,
    "projectile_pair": 4.0,  # units: a projectile on one machine and one on the other at one place
}


# ------------------------------------------------------------------------------------------------ reading

class Side:
    def __init__(self, role):
        self.role, self.rows, self.gone = role, defaultdict(list), defaultdict(list)
        self.world, self.hits, self.marks = [], [], []
        self.times, self.bad = {}, 0
        self.born = None  # its first moment, kept by cut()
        self.broken = defaultdict(list)  # name -> when its position was not a number

    def seal(self):
        for name, rows in self.rows.items():
            rows.sort(key=lambda r: r.t)
            self.times[name] = [r.t for r in rows]
        if self.born is None:
            self.born = min((times[0] for times in self.times.values()), default=0)
        return self

    def at(self, name, t):
        """The row in force at t (None before the first, after it is gone)."""
        times = self.times.get(name)
        i = bisect.bisect_right(times, t) - 1 if times else -1
        if i < 0:
            return None
        row = self.rows[name][i]
        if t - row.t > SILENT:  # everything alive is written at least every 5 s
            return None
        return None if any(row.t <= g <= t for g in self.gone.get(name, ())) else row

    def cut(self, t0, t1):
        """Only what happened between those times."""
        part = Side(self.role)
        part.born = self.born
        for name, rows in self.rows.items():
            kept = [r for r in rows if t0 <= r.t <= t1]
            if kept:
                part.rows[name] = kept
        for name, times in self.gone.items():
            part.gone[name] = [t for t in times if t0 <= t <= t1]
        for key in ("world", "hits", "marks"):
            setattr(part, key, [x for x in getattr(self, key) if t0 <= x[0] <= t1])
        return part.seal()

    def window(self, name, t0, t1):
        """Every row in force at some moment of [t0, t1]."""
        times = self.times.get(name)
        if not times:
            return []
        i = max(bisect.bisect_right(times, t0) - 1, 0)
        rows = self.rows[name][i:bisect.bisect_right(times, t1)]
        return rows

    def span(self):
        return (min((x[0] for x in self.times.values()), default=0), max((x[-1] for x in self.times.values()), default=0))


def opened(path):
    return gzip.open(path, "rt", encoding="utf-8", errors="replace") if str(path).endswith(".gz") else \
        open(path, encoding="utf-8", errors="replace")


def read_state(path, role):
    side = Side(role)
    shift = 0  # this file's steady clock -> the wall clock
    with opened(path) as lines:
        for line in lines:
            p = line.split()
            if not p:
                continue
            try:
                if p[0] in ("A", "D", "W", "H", "M"):
                    p[1] = int(p[1]) + shift
                if p[0] == "#":
                    anchor = dict(s.split("=", 1) for s in p[1:] if "=" in s)
                    if "clock" in anchor and "unix" in anchor:
                        shift = int(anchor["unix"]) - int(anchor["clock"])
                elif p[0] == "A" and len(p) == 21:
                    f = [float(v) for v in p[5:12]]
                    # Only the physics body's height, with the drawn place right: the game does this by itself to
                    # enemies as L5_E1 loads (also with CRASH_MP_FOLLOW=0), and no screen shows it.
                    if not math.isfinite(f[4]) and all(map(math.isfinite, f[:4] + f[5:])):
                        f[4] = f[1]
                    if not all(map(math.isfinite, f)):  # a moment at a level's start; place() reports one that stays
                        side.broken[p[2]].append(p[1])
                        continue
                    side.rows[p[2]].append(Row(p[1], p[2], p[3], p[4], tuple(f[:3]), tuple(f[3:6]), f[6],
                                               p[12].lstrip("0") or "0",  # mp_watch writes no tree as 00000000
                                               int(p[13]), float(p[14]), int(p[15]), float(p[16]), float(p[17]),
                                               int(p[18]), p[19], int(p[20])))
                elif p[0] == "D":
                    side.gone[p[2]].append(p[1])
                elif p[0] == "W":
                    stats = dict(s.split(":") for s in p[5].split(",") if ":" in s) if len(p) > 5 else {}
                    side.world.append((p[1], p[2], int(p[3]), int(p[4]), stats))
                elif p[0] == "H":
                    side.hits.append((p[1], p[2], p[3], float(p[4]), p[5] == "1"))
                elif p[0] == "M":
                    side.marks.append((p[1], " ".join(p[2:])))
                else:
                    side.bad += 1
            except (ValueError, IndexError):
                side.bad += 1  # the last line of a killed run may be cut
    return side.seal()


LEGACY_ENEMY = re.compile(r"\| (\w{8}) vt (\w{8}) \(([-\d.]+), ([-\d.]+), ([-\d.]+)\) hp ([-\d.]+)")
LEGACY_PLAYER = re.compile(r"\| P(\d) \(([-\d.]+), ([-\d.]+), ([-\d.]+)\) co-op (\d)")


def read_legacy(path, role):
    """Only places and hitpoints, four times a second, of the first six enemies."""
    side = Side(role)
    slot = (lambda i: i - 1) if role == "host" else (lambda i: {1: 1, 2: 0}.get(i, i - 1))
    with opened(path) as lines:
        for line in lines:
            m = re.search(r"\[mp\] (enemies|anim) \w+ t=(\d+)(.*)", line)
            if not m:
                continue
            t = int(m[2])
            if m[1] == "enemies":
                for name, kind, x, y, z, hp in LEGACY_ENEMY.findall(m[3] if m[3].startswith("|") else " " + m[3]):
                    pos = (float(x), float(y), float(z))
                    side.rows[name].append(Row(t, name, kind, "-", pos, pos, 0.0, "0", 0, -1.0, 0, float(hp), -1.0,
                                               VISIBLE | ON_GROUND, "-", -1))
            else:
                for i, x, y, z, coop in LEGACY_PLAYER.findall(m[3]):
                    name, pos = f"P{slot(int(i))}", (float(x), float(y), float(z))
                    side.rows[name].append(Row(t, name, CRASH, "-", pos, pos, 0.0, "0", 0, -1.0, 0, 30.0, -1.0,
                                               VISIBLE | ON_GROUND | (IN_PLAY if coop == "2" else 0), "-", -1))
    return side.seal()


# ------------------------------------------------------------------------------------------------ helpers

def turn(a, b):
    return abs((a - b + 180) % 360 - 180)


def local_offset(row, parent):
    """Where row is seen from parent: across, up, ahead."""
    dx, dy, dz = (a - b for a, b in zip(row.pos, parent.pos))
    s, c = math.sin(math.radians(parent.yaw)), math.cos(math.radians(parent.yaw))
    return dx * c - dz * s, dy, dx * s + dz * c


def lasting(samples, least, gap=1000):
    """samples: (t, bad, value). The stretches where every sample is bad, `least` ms or longer: (t0, t1, worst).
    Samples more than `gap` ms apart do not belong together (something was left out in between)."""
    out, start, worst, last = [], None, 0.0, None
    for t, bad, value in samples:
        if bad and (last is None or t - last < gap):
            start, worst = (t, value) if start is None else (start, max(worst, value))
        else:
            if start is not None and last - start >= least:
                out.append((start, last, worst))
            start, worst = (t, value) if bad else (None, 0.0)
        last = t
    if start is not None and last - start >= least:
        out.append((start, last, worst))
    return out


def reach(rows):
    return max((math.dist(r.pos, rows[0].pos) for r in rows), default=0.0)


class Pair:
    def __init__(self, host, client, lag=0):
        self.host, self.client, self.delay = host, client, L["delay"] + 2 * lag
        self.found, self.info = [], {}
        a, b = host.span(), client.span()
        self.t0, self.t1 = max(a[0], b[0]), min(a[1], b[1])
        self.rider_of = {}  # titan -> [(t0, t1, player)] on the rider's own machine
        for player in self.players():
            side = self.side_of(player)
            for row in side.rows[player]:
                if row.parent != "-":
                    spans = self.rider_of.setdefault(row.parent, [])
                    if spans and spans[-1][2] == player and row.t - spans[-1][1] < 500:
                        spans[-1] = (spans[-1][0], row.t, player)
                    else:
                        spans.append((row.t, row.t, player))

    def players(self):
        return sorted(n for n in set(self.host.rows) & set(self.client.rows) if n.startswith("P"))

    def side_of(self, player):
        return self.host if player == "P0" else self.client

    def reference(self, name, t):
        """The machine that decides that actor at t, and the one that only shows it."""
        owner = name if name.startswith("P") else next(
            (p for a, b, p in self.rider_of.get(name, ()) if a <= t <= b), "P0")
        return (self.host, self.client) if owner == "P0" else (self.client, self.host)

    def both(self, kinds):
        for name in sorted(set(self.host.rows) & set(self.client.rows)):
            if self.host.rows[name][0].kind in kinds:
                yield name

    def add(self, detector, level, row, t0, t1, value, limit, text):
        self.found.append(Finding(detector, level, row.name, NAMES.get(row.kind, row.kind), int(t0), int(t1),
                                  round(float(value), 3), limit, text))

    def usable(self, row):
        """In the common time, alive and, for a player, in play."""
        if row is None or not self.t0 <= row.t <= self.t1 or row.flags & OUT:
            return False
        return bool(row.flags & IN_PLAY) if row.name.startswith("P") else alive(row)

    def views(self, name, step=50):
        """(view side, view row, the reference's rows it may be showing), every `step` ms. By time, not by the rows
        written: something standing still writes few of them, and in the wrong place is just as wrong."""
        for view in (self.host, self.client):
            times = view.times.get(name)
            if not times:
                continue
            for t in range(max(self.t0, times[0]), min(self.t1, times[-1]) + 1, step):
                row = view.at(name, t)
                row = row and row._replace(t=t)
                if not self.usable(row):
                    continue
                ref, shown = self.reference(name, t)
                if shown is not view:
                    continue
                rows = [r for r in ref.window(name, t - self.delay, t + 50) if self.usable(r._replace(t=t))]
                if rows and not self.quiet(t):
                    yield ref, view, row, rows

    def quiet(self, t):
        """A cutscene plays (or did 2 s ago) on either side, or a teleport / level step just ran."""
        return self.calm_overlaps(t, t)

    def calm_overlaps(self, a, b):
        """Whether a quiet stretch (see quiet) on either side overlaps [a, b]: a teleport in the middle of a window
        makes the whole window quiet, though neither its first nor its last moment is."""
        for side in (self.host, self.client):
            self.prepare_calm(side)
            i = bisect.bisect_right(side.calm_at, b)
            if any(x <= b and a <= y for x, y in side.calm[:i]):
                return True
        return False

    def prepare_calm(self, side):
        """The side's quiet stretches, sorted by start (once)."""
        if hasattr(side, "calm"):
            return
        side.calm = [(w[0], w[0] + 2000) for w in side.world if w[2]]
        side.calm += [(m[0] - 200, m[0] + 1500 + self.delay) for m in side.marks
                      if re.search(r"\b(teleport|goto|level|collect|jack)\b", m[1])]
        # One side's own level change: the other follows seconds later (mp_net.cpp FollowHostLevel).
        # Until the scenario saw the client in again ("wait client"), however long its load took.
        for m in side.marks:
            if re.search(r"\blevel (host|client|all)\b", m[1]):
                back = next((b[0] for b in side.marks if b[0] > m[0] and re.match(r'end "wait client.* ok', b[1])), None)
                side.calm.append((m[0], back + 3000 if back else m[0] + L["follow_ms"]))
        side.calm += [(m[0] - 50, m[0] + 400) for m in side.marks if m[1].startswith("photo")]
        # A level change by itself (the end screens): until the other side is in the new level too.
        other = self.client if side is self.host else self.host
        was = last = None
        for w in side.world:
            level = w[1].rsplit("_", 1)[0]
            if was not in (None, level) and level != "-":
                there = next((o[0] for o in other.world if o[0] >= w[0] - L["follow_ms"] and o[1].rsplit("_", 1)[0] == level), None)
                # From its last row in the old level: while it loads it writes nothing, and what went is stamped late.
                side.calm.append((min(last, w[0] - 2000), max(there or w[0] + L["follow_ms"], w[0]) + 3000))
            was, last = level if level != "-" else was, w[0]
        side.calm.sort()
        side.calm_at = [c[0] for c in side.calm]


# ------------------------------------------------------------------------------------------------ detectors

def zone(p):
    """The client comes in beside the host: 3 s after every "wait client" that worked, and where `together` asks."""
    checks = [t + 3000 for t, text in p.host.marks if re.match(r'end "wait client.* ok', text)]
    checks += [t for t, text in p.host.marks if text.startswith("together")]
    if not p.host.marks:
        checks = [p.t0 + 5000]
    for t in checks:
        for side in (p.host, p.client):
            a, b = side.at("P0", t), side.at("P1", t)
            if not a or not b:
                missing = "P1" if a else "P0"
                p.found.append(Finding("zone", "fail", missing, "crash", t, t, -1, L["zone"], f"{missing} is not there on the {side.role}"))
                continue
            d = math.dist(a.pos, b.pos)
            if d > L["zone"]:
                p.add("zone", "fail", b, t, t, d, L["zone"], f"on the {side.role} the players are {d:.0f} apart when the client comes in")


def stopped(p, name, t):
    """The world stands still on both machines (a tutorial box, the level's end): each holds a pose of its own."""
    for side in (p.host, p.client):
        rows = side.window(name, t - L["stopped_ms"], t)
        if not side.at(name, t) or any(r.ntime != rows[0].ntime for r in rows):
            return False
    return True


def place(p):
    """Elsewhere, at another height, facing another way than where the reference had it lately."""
    for side in (p.host, p.client):
        for name, times in side.broken.items():
            if side.rows.get(name) and times[-1] - times[0] > 1000:
                p.add("apart", "fail", side.rows[name][0], times[0], times[-1], 0, 0, f"on the {side.role}: its position is not a number")
    for name in p.both(ENEMIES | {CRASH}):
        far, high, facing = defaultdict(list), defaultdict(list), defaultdict(list)
        limit = L["apart_player"] if name.startswith("P") else L["apart"]
        for _, view, row, refs in p.views(name):
            best = min(refs, key=lambda r: math.dist(r.pos, row.pos))
            d = math.dist(best.pos, row.pos)
            level = math.hypot(best.pos[0] - row.pos[0], best.pos[2] - row.pos[2])
            dy = min((abs(r.pos[1] - row.pos[1]) for r in refs if math.hypot(r.pos[0] - row.pos[0], r.pos[2] - row.pos[2]) < level + 0.2))
            yaw = min(turn(r.yaw, row.yaw) for r in refs)
            far[view].append((row.t, d > limit, d))
            high[view].append((row.t, dy > L["height"] and not (name.startswith("P") and stopped(p, name, row.t)), dy))
            facing[view].append((row.t, yaw > L["yaw"], yaw))
        for detector, data, key, lim, what in (
                ("apart", far, "apart_ms", limit, "from where the other machine has it"),
                ("height", high, "height_ms", L["height"], "above or below where the other machine has it"),
                ("yaw", facing, "yaw_ms", L["yaw"], "degrees away from its facing on the other machine")):
            for view, samples in data.items():
                for a, b, worst in lasting(samples, L[key]):
                    p.add(detector, "fail", view.rows[name][0], a, b, worst, lim, f"on the {view.role}: up to {worst:.2f} {what} for {(b - a) / 1000:.1f} s")


def own_speed(p, name, t):
    """The fastest the reference moved around t (units/s), between two of its rows 30 to 60 ms apart; 0 if none."""
    ref = p.reference(name, p.t0)[0]
    rows = [r for r in ref.rows.get(name, ()) if t - L["jump_own_ms"] <= r.t <= t + L["jump_own_ms"]]
    best = 0.0
    for i, a in enumerate(rows):
        for b in rows[i + 1:]:
            dt = b.t - a.t
            if dt > 60:
                break
            if dt >= 30:
                best = max(best, math.dist(a.pos, b.pos) / dt * 1000)
    return best


def smooth(p):
    """Jumps and to-and-fro on screen that the reference does not have."""
    total = {}
    for kinds, label in ((ENEMIES, "enemies"), ({CRASH}, "players")):
        for own in (True, False):  # the reference's own picture first: the measure of the game's own motion
            jumps, turns, moving, worst = 0, 0, 0.0, []
            for name in p.both(kinds):
                for side in (p.host, p.client):
                    if (p.reference(name, p.t0)[0] is side) != own:
                        continue
                    n, k, secs, bursts = motion(p, side, name)
                    if label == "players" and not own:  # a jump the reference made too (a charge) is motion, not a jump
                        bursts = [b for b in bursts if own_speed(p, name, b[0]) < L["jump_own_share"] * b[1]]
                        n = len(bursts)
                    jumps, turns, moving = jumps + n, turns + k, moving + secs
                    worst += [(name, *b) for b in bursts]
            total[label, own] = (jumps, turns, moving)
            if own:
                continue
            j0, k0, s0 = total[label, True]
            rate = lambda n, s: n / s if s else 0.0  # noqa: E731
            some = worst and max(worst, key=lambda b: b[2])
            if jumps - rate(j0, s0) * moving >= L["jumps_min"] and 60 * (rate(jumps, moving) - rate(j0, s0)) > L["jumps_per_min"]:
                row = Row(some[1], some[0], label, *[None] * 13)
                p.add("jump", "fail", row, some[1], some[1], 60 * rate(jumps, moving), L["jumps_per_min"],
                      f"{label}: {jumps} jumps in {moving:.0f} s of motion here, {j0} in {s0:.0f} s on their own machine; "
                      f"worst {some[2]:.0f} units/s")
            limit = max(L["twitch_ratio"] * rate(k0, s0), rate(k0, s0) + L["twitch_extra"])
            if turns >= L["twitch_min"] and rate(turns, moving) > limit:
                p.found.append(Finding("twitch", "fail", label, label, p.t0, p.t1, round(rate(turns, moving), 3), round(limit, 3),
                                       f"{label}: {turns} reversals in {moving:.0f} s of motion here, {k0} in {s0:.0f} s on their own machine"))
    p.info["motion"] = {f"{k[0]} {'reference' if k[1] else 'shown'}": [v[0], v[1], round(v[2], 1)] for k, v in total.items()}


def motion(p, side, name):
    jumps, turns, moving, bursts = 0, 0, 0.0, []
    previous, before = None, None
    recent = []  # the last samples: a jump is measured from one at least jump_window_ms old
    for row in side.rows[name]:
        # The first moments of a client: it is taken to the host's side (mp_net.cpp Join).
        if not p.usable(row) or p.quiet(row.t) or row.t < p.client.born + 3000:
            previous = before = None
            recent = []
            continue
        if recent and row.t - recent[-1].t > 120:
            recent = []
        # A late frame and the one that catches up with it, a few ms apart, are one movement and no jump.
        while len(recent) > 1 and row.t - recent[1].t >= L["jump_window_ms"]:
            del recent[0]
        if recent and row.t - recent[0].t >= L["jump_window_ms"]:
            step, span = math.dist(row.pos, recent[0].pos), row.t - recent[0].t
            if step > L["jump_step"] and step / span * 1000 > L["jump_speed"]:
                jumps += 1
                bursts.append((row.t, step / span * 1000))
                recent = []
        recent.append(row)
        if previous is None:
            previous = row
            continue
        dt = row.t - previous.t
        if dt <= 0:
            continue
        step = math.dist(row.pos, previous.pos)
        if dt < 45:
            continue  # directions over ~50 ms: a single frame's is noise
        if dt <= 150 and step > dt / 1000:  # faster than 1 unit/s
            # Along the ground: every jump and bounce turns round at its top, and which sample catches that is chance.
            v = [(row.pos[i] - previous.pos[i]) / dt for i in (0, 2)]
            moving += dt / 1000
            if before and sum(a * b for a, b in zip(v, before)) < -0.5 * math.hypot(*v) * math.hypot(*before):
                turns += 1
            before = v
        else:
            before = None
        previous = row
    return jumps, turns, moving, bursts


def stuck(p):
    """Still here while it goes somewhere on the machine that decides it."""
    for name in p.both(ENEMIES | {CRASH}):
        t, bad = p.t0, []
        while t + L["stuck_ms"] < p.t1:
            ref, view = p.reference(name, t)
            a = [r for r in ref.window(name, t, t + L["stuck_ms"]) if p.usable(r)]
            b = [r for r in view.window(name, t, t + L["stuck_ms"] + p.delay) if p.usable(r)]
            if len(a) > 5 and len(b) > 5 and not p.calm_overlaps(t, t + L["stuck_ms"]) and \
                    reach(a) > L["stuck_ref"] and reach(b) < L["stuck_view"]:
                bad.append((t, view.role, reach(a)))
            t += L["stuck_ms"] // 2
        if bad:
            p.add("stuck", "fail", p.host.rows[name][0], bad[0][0], bad[-1][0] + L["stuck_ms"], max(b[2] for b in bad), L["stuck_view"],
                  f"still on the {bad[0][1]} in {len(bad)} windows while it went {max(b[2] for b in bad):.1f} on the other machine")


def frozen(p):
    """Enemies that a player stands next to and that do nothing, on either machine (both can be wrong alike)."""
    size, count = L["frozen_ms"], defaultdict(lambda: [0, 0, []])
    for name in p.both(ENEMIES):
        for side in (p.host, p.client):
            t = p.t0
            while t + size < p.t1:
                rows = [r for r in side.window(name, t, t + size) if r.t >= t - 1000]
                if len(rows) > 8 and all(alive(r) and not r.flags & STUNNED for r in rows):
                    middle = rows[len(rows) // 2]
                    near = []
                    for player in p.players():
                        at = [p.side_of(player).at(player, t + k * size // 4) for k in range(5)]
                        if all(r and r.flags & IN_PLAY and math.dist(r.pos, middle.pos) < L["frozen_reach"] for r in at):
                            near.append(player)
                    if near and middle.name not in p.rider_of:
                        c = count[side.role, "+".join(near)]
                        c[0] += 1
                        if reach(rows) < L["frozen_range"] and len({(r.tree, r.node) for r in rows}) == 1:
                            c[1] += 1
                            c[2].append((name, t))
                t += size
    p.info["engaged windows (side, players near): [all, frozen]"] = {f"{a} {b}": c[:2] for (a, b), c in count.items()}
    for (role, near), (n, still, where) in count.items():
        if n >= L["frozen_windows"] and still / n > L["frozen_share"]:
            row = p.host.rows[where[0][0]][0]
            p.add("frozen", "fail", row, where[0][1], where[-1][1] + size, still / n, L["frozen_share"],
                  f"on the {role}, with {near} beside them, enemies did nothing in {still} of {n} windows of {size // 1000} s "
                  f"({', '.join(sorted({w[0] for w in where})[:6])})")


def body(p):
    """The physics body away from the picture: hits, collisions and accessories happen where nothing is seen."""
    for name in sorted(set(p.host.rows) | set(p.client.rows)):
        for side in (p.host, p.client):
            rows = [r for r in side.rows.get(name, ()) if r.kind in ENEMIES | {CRASH} and r.flags & HAS_PHYSICS and
                    p.usable(r) and r.parent == "-" and not p.quiet(r.t)]
            samples = [(r.t, math.dist(r.pos, r.body) > L["tug"], math.dist(r.pos, r.body)) for r in rows]
            for a, b, worst in lasting(samples, L["tug_ms"]):
                p.add("body", "fail", rows[0], a, b, worst, L["tug"], f"on the {side.role} its body is up to {worst:.1f} from its picture for {(b - a) / 1000:.1f} s")


def hover(p):
    """Off the ground and not falling. A warning until the calibration says which kinds never touch it."""
    for name in p.both(ENEMIES):
        for side in (p.host, p.client):
            rows = [r for r in side.rows[name] if p.usable(r) and r.flags & HAS_PHYSICS and r.name not in p.rider_of]
            samples = [(b.t, not b.flags & ON_GROUND and abs(b.pos[1] - a.pos[1]) < 0.02, 1.0) for a, b in zip(rows, rows[1:])]
            for a, b, _ in lasting(samples, L["hover_ms"]):
                p.add("hover", "warn", rows[0], a, b, (b - a) / 1000, L["hover_ms"] / 1000, f"on the {side.role} in the air, at the same height, for {(b - a) / 1000:.1f} s")


def accessories(p):
    """Glasses and helmets: on their owner here as there."""
    for name in p.both({ACCESSORY}):
        owner = p.host.rows[name][0].parent
        if owner == "-":  # no attachment read: the enemy it is on in most of the host's rows
            votes = Counter()
            for row in p.host.rows[name][:: max(1, len(p.host.rows[name]) // 20)]:
                near = [(math.dist(r.pos, row.pos), n) for n in p.both(ENEMIES) if (r := p.host.at(n, row.t))]
                if near and min(near)[0] < L["accessory_near"]:
                    votes[min(near)[1]] += 1
            owner = votes.most_common(1)[0][0] if votes else "-"
        if owner == "-" or owner not in p.client.rows:
            continue
        samples, swapped = [], []
        for row in p.client.rows[name]:
            # Which enemy of a wave wears the glasses is each machine's own: on another of the same kind there, they
            # are judged by their place on that one.
            other = p.client.at(row.parent, row.t) if row.parent not in ("-", owner) else None
            wearer = row.parent if other and other.kind in ENEMIES and other.kind == p.host.rows[owner][0].kind else owner
            mine, its, there = p.client.at(wearer, row.t), p.host.at(owner, row.t), p.host.at(name, row.t)
            if not (mine and its and there and p.usable(mine) and p.usable(its)) or math.dist(its.pos, there.pos) > L["accessory_near"]:
                continue  # knocked off on the host too
            here = local_offset(row, mine)

            def closest(before, after):
                return min((math.dist(here, local_offset(r, o)) for r in p.host.window(name, before, after)
                            if (o := p.host.at(owner, r.t))), default=None)

            off = closest(row.t - p.delay, row.t + 50)
            if off is not None and off > L["accessory"]:
                # The head moves with the animation and each machine is at its own moment of it: any place it has on
                # the host in those seconds will do.
                off = closest(row.t - p.delay - L["pose_ms"], row.t + L["pose_ms"])
            if off is not None:  # None: the host had not seen the owner yet at any of those moments
                samples.append((row.t, off > L["accessory"], off))
                if wearer != owner:
                    swapped.append((row, wearer))
        if swapped:
            row, wearer = swapped[0]
            p.add("accessory", "warn", row, row.t, swapped[-1][0].t, 0, 0, f"on the client it is {wearer} that wears it, not {owner}")
        for a, b, worst in lasting(samples, L["seat_ms"]):
            p.add("accessory", "fail", p.client.rows[name][0], a, b, worst, L["accessory"],
                  f"on the client up to {worst:.2f} off its place on its owner {owner} for {(b - a) / 1000:.1f} s")


def riders(p):
    """A ridden titan on the other machine: the same titan, the rider on its seat, both in the owner's moves."""
    rides = 0
    for titan, spans in p.rider_of.items():
        for a, b, player in spans:
            if b - a < 1000:
                continue
            rides += 1
            own = p.side_of(player)
            view = p.client if own is p.host else p.host
            linked, seat = [], []
            for row in view.window(player, a + p.delay + 500, b):
                mount, mine, rider = view.at(titan, row.t), own.at(titan, row.t), own.at(player, row.t)
                linked.append((row.t, row.parent != titan, 1.0))
                if not mount or not mine or not rider:
                    seat.append((row.t, True, 99.0))
                    continue
                here = local_offset(row, mount)

                def closest(before, after):
                    return min((math.dist(here, local_offset(r, o)) for r in own.window(player, before, after)
                                if r.parent == titan and (o := own.at(titan, r.t))), default=0.0)

                off = closest(row.t - p.delay, row.t + 50)
                if off > L["seat"]:  # the seat moves with the titan's animation, as a head does (accessories)
                    off = closest(row.t - p.delay - L["pose_ms"], row.t + L["pose_ms"])
                seat.append((row.t, off > L["seat"] and not stopped(p, player, row.t), off))
            row = view.rows[player][0] if view.rows.get(player) else own.rows[player][0]
            if not linked:
                p.add("ride", "fail", row, a, b, 0, 0, f"{player} rides {titan} on its machine, no state of it on the {view.role}")
            for x, y, _ in lasting(linked, L["seat_ms"]):
                p.add("ride", "fail", row, x, y, (y - x) / 1000, 0.5, f"rides {titan} on its machine, not on the {view.role}, for {(y - x) / 1000:.1f} s")
            for x, y, worst in lasting(seat, L["seat_ms"]):
                p.add("seat", "fail", row, x, y, worst, L["seat"], f"on the {view.role} up to {worst:.2f} off its seat on {titan} for {(y - x) / 1000:.1f} s")
    for player in p.players():  # and on foot on its machine, still riding on the other
        own, view = p.side_of(player), p.client if player == "P0" else p.host
        samples = [(r.t, r.parent != "-" and all(o.parent == "-" for o in own.window(player, r.t - p.delay - 500, r.t + 50)), 1.0)
                   for r in view.rows[player] if p.t0 < r.t < p.t1]
        for x, y, _ in lasting(samples, L["seat_ms"]):
            p.add("ride", "fail", view.rows[player][0], x, y, (y - x) / 1000, 0.5, f"on foot on its machine, still riding on the {view.role}, for {(y - x) / 1000:.1f} s")
    p.info["rides"] = rides


def animation(p):
    """The fight tree node shown is one the reference was in lately."""
    shares = defaultdict(lambda: [0, 0])
    walk = defaultdict(list)  # (tree, node) -> speeds where the reference decides: which moves travel
    for name in p.both(ENEMIES | {CRASH}):
        samples = defaultdict(list)
        for ref, view, row, refs in p.views(name):
            # The client has just come in: the host's player is in a default move there until it makes a new one.
            joining = name == "P0" and row.t < p.client.born + 5000
            if joining or row.tree == "0" or all(r.tree == "0" for r in refs):
                continue
            nodes = {(r.tree, r.node) for r in refs}
            bad = (row.tree, row.node) not in nodes
            samples[view].append((row.t, bad, 1.0))
            group = "ridden titan" if name in p.rider_of else "rider" if row.parent != "-" or refs[-1].parent != "-" else \
                "player" if name.startswith("P") else "enemy"
            shares[group][0] += 1
            shares[group][1] += bad
        for a, b in zip(p.host.rows[name], p.host.rows[name][1:]):
            if 0 < b.t - a.t <= 120 and b.node == a.node and b.tree != "0":
                walk[b.tree, b.node].append(math.dist(a.pos, b.pos) / (b.t - a.t) * 1000)
        for view, s in samples.items():
            for a, b, _ in lasting(s, L["anim_ms"]):
                p.add("anim", "fail", view.rows[name][0], a, b, (b - a) / 1000, L["anim_ms"] / 1000,
                      f"on the {view.role} in moves its own machine was not in, for {(b - a) / 1000:.1f} s")
    for group, (n, bad) in shares.items():
        if n > 100 and bad / n > L["anim_share"]:
            p.found.append(Finding("anim", "fail", group, group, p.t0, p.t1, round(bad / n, 3), L["anim_share"], f"{group}: {100 * bad / n:.0f} % of {n} samples show another move"))
    p.info["moves differing: [samples, differing]"] = dict(shares)
    travels = {k for k, v in walk.items() if len(v) > 60 and sorted(v)[len(v) // 4] > 1.0}
    for name in p.both(ENEMIES):  # walking on the spot
        spans = {}
        for side in (p.host, p.client):
            rows = [r for r in side.rows[name] if p.usable(r)]
            s = [(b.t, (b.tree, b.node) in travels and math.dist(a.pos, b.pos) < 0.1 * (b.t - a.t) / 1000, 1.0) for a, b in zip(rows, rows[1:])]
            spans[side.role] = [(a, b, rows[0]) for a, b, _ in lasting(s, L["treadmill_ms"])]
        for role, other in (("host", "client"), ("client", "host")):
            for a, b, row in spans[role]:
                # On both machines at once it is the game's own (the game alone does it too): reported, not failed.
                there = p.host.window(name, a, b)
                both = role == "host" or any(a < y + p.delay and x < b + p.delay for x, y, _ in spans[other]) \
                    or bool(there) and reach(there) < 0.5  # the host's stands there too
                p.add("treadmill", "warn" if both else "fail", row, a, b, (b - a) / 1000, L["treadmill_ms"] / 1000,
                      f"on the {role} it walks on the spot for {(b - a) / 1000:.1f} s" + (", as the host does by itself or too" if both else ""))


def watched(p, row):
    """Both players are close enough to see it (the same reach as mp_watch.cpp's characters): some things only play
    near a player, and with one of them far away nobody can tell the two apart."""
    players = [p.host.at(name, row.t) for name in ("P0", "P1")]
    return all(not a or math.dist(a.pos, row.pos) < L["in_sight"] for a in players)


def pooled(row):
    """A character that draws nothing: the game's reserve of enemies, off the map. Nobody's picture."""
    return row.kind in ENEMIES and row.flags & HAS_RENDER and not row.flags & VISIBLE


def projectile_partners(p):
    """A projectile only one machine has is paired, one to one, with one only the other has when their lives overlap
    and their first and last positions agree (each machine makes its own shots, under its own names).
    Returns {(role, name): the other machine's name}."""
    grace = p.delay + L["gone_ms"]
    lone = lambda side, other: sorted(n for n, rows in side.rows.items()  # noqa: E731
                                      if rows and rows[0].kind == PROJECTILE and n not in other.rows)
    partner, free = {}, lone(p.client, p.host)
    for a in lone(p.host, p.client):
        ra = p.host.rows[a]
        for b in free:
            rb = p.client.rows[b]
            if ra[-1].t >= rb[0].t - grace and rb[-1].t >= ra[0].t - grace and \
                    math.dist(ra[0].pos, rb[0].pos) < L["projectile_pair"] and math.dist(ra[-1].pos, rb[-1].pos) < L["projectile_pair"]:
                partner[p.host.role, a], partner[p.client.role, b] = b, a
                free.remove(b)
                break
    return partner


def life(p):
    """On both, with the same hitpoints, stun, visibility and target, and dying at the same time."""
    twins = projectile_partners(p)
    for name in sorted(set(p.host.rows) | set(p.client.rows)):
        kind = (p.host.rows.get(name) or p.client.rows.get(name))[0].kind
        # A collectable (an orb, a pickup) must be on the other machine within about a second of being on this one,
        # flying included: a dropped one fails. Anything else gets the longer grace of gone_ms.
        loose = kind == COLLECTABLE
        hold = L["loose_ms"] if loose else L["gone_ms"]
        grace = p.delay + hold
        for side, other in ((p.host, p.client), (p.client, p.host)):
            samples = []
            twin = twins.get((side.role, name))
            for row in side.rows.get(name, ()):
                if p.t0 + grace < row.t < p.t1 - grace and (row.hp != 0) and not pooled(row) and not row.flags & OUT and not p.quiet(row.t) and \
                        (row.name.startswith("P") or watched(p, row)):
                    if twin:  # a shot of its own under another name: there if the twin is within reach of it
                        there = any(math.dist(q.pos, row.pos) < L["projectile_pair"] for q in other.window(twin, row.t - grace, row.t + grace))
                    else:
                        there = other.rows.get(name) and any(other.at(name, row.t + d) for d in (-grace, 0, grace))
                    samples.append((row.t, not there, 1.0))
            level = "warn" if kind == ACCESSORY else "fail"
            # Never on the other one: but not for a thing that came and went (the host takes away what a client
            # made by itself within a moment).
            never = samples and all(s[1] for s in samples) and samples[-1][0] - samples[0][0] >= hold
            if never or lasting(samples, hold, SILENT):
                bad = [s[0] for s in samples if s[1]]
                p.add("missing", level, side.rows[name][0], bad[0], bad[-1], (bad[-1] - bad[0]) / 1000, hold / 1000, f"only on the {side.role}")
    fields = (("hp", "hp_ms", "fail", lambda a, b: a.hp >= 0 and b.hp >= 0 and abs(a.hp - b.hp) > 0.5),
              ("stun", "state_ms", "fail", lambda a, b: (a.flags ^ b.flags) & STUNNED),
              ("visible", "visible_ms", "fail", lambda a, b: a.flags & b.flags & HAS_RENDER and (a.flags ^ b.flags) & VISIBLE),
              ("target", "target_ms", "warn", lambda a, b: a.target != b.target),
              ("state", "state_ms", "fail", lambda a, b: a.state != b.state))
    for name in sorted(set(p.host.rows) & set(p.client.rows)):
        kind = p.host.rows[name][0].kind
        for detector, key, level, differs in fields:
            samples = []
            for row in p.client.rows[name]:
                # A far ornament that cycles by itself (L1_E1 has one 120 units up) is nobody's picture.
                ridden = detector == "stun" and any(a <= row.t <= b + p.delay for a, b, _ in p.rider_of.get(name, ()))
                if p.t0 < row.t < p.t1 and not p.quiet(row.t) and not ridden and (detector != "state" or watched(p, row)):
                    # Either side may be ahead: a client's own hit shows there before the host has it.
                    refs = p.host.window(name, row.t - p.delay, row.t + p.delay)
                    if refs:
                        samples.append((row.t, all(differs(row, r) for r in refs), 1.0))
            for a, b, _ in lasting(samples, L[key], SILENT):
                p.add(detector, "warn" if kind == COLLECTABLE else level, p.client.rows[name][0], a, b, (b - a) / 1000, L[key] / 1000,
                      f"{detector} differs for {(b - a) / 1000:.1f} s")
        deaths = [next((r.t for a, r in zip(s.rows[name], s.rows[name][1:]) if a.hp > 0 and r.hp == 0), None) for s in (p.host, p.client)]
        if None not in deaths and kind in ENEMIES and abs(deaths[0] - deaths[1]) > L["late_ms"] + p.delay - L["delay"] \
                and not p.quiet(min(deaths)):  # one died while the other was still loading the level
            p.add("late", "fail", p.host.rows[name][0], min(deaths), max(deaths), abs(deaths[0] - deaths[1]) / 1000, L["late_ms"] / 1000,
                  f"dies {abs(deaths[0] - deaths[1])} ms apart on the two machines")


def props(p):
    """Doors, platforms, switches: in the same place."""
    for name in p.both(set(NAMES) - ENEMIES - {CRASH, COLLECTABLE, ACCESSORY}):
        samples = []
        for row in p.client.rows[name]:
            refs = p.host.window(name, row.t - p.delay, row.t + 50)
            # Far from a player the game does not run a piece: each machine holds it where it stopped.
            if refs and p.t0 < row.t < p.t1 and not p.quiet(row.t) and watched(p, row):
                d = min(math.dist(r.pos, row.pos) for r in refs)
                samples.append((row.t, d > 1.0, d))
        for a, b, worst in lasting(samples, L["state_ms"], SILENT):
            p.add("prop", "fail", p.client.rows[name][0], a, b, worst, 1.0, f"up to {worst:.1f} from its place on the host for {(b - a) / 1000:.1f} s")


def drop_path(p):
    """A dropped collectable (it passes through state 1) on both machines: where it lies, when it blinks and when it
    goes are the same on both. Judged up to the first pickup (state 4 or 5) on either side: that is the host's to say."""
    lag = p.delay - L["delay"]  # 2 x the run's lag
    for name in p.both({COLLECTABLE}):
        if not any(r.state == 1 for side in (p.host, p.client) for r in side.rows[name]):
            continue
        picked = [r.t for side in (p.host, p.client) for r in side.rows[name] if r.state in (4, 5)]
        end = min(picked, default=p.t1)

        def judged(t):
            return p.t0 < t < min(p.t1, end) and not p.quiet(t)

        samples = []  # (t, state, distance from the host's rows), the view being the client's
        for row in p.client.rows[name]:
            if judged(row.t) and row.state in (1, 2, 3):
                refs = p.host.window(name, row.t - p.delay, row.t + 50)
                if refs:
                    samples.append((row.t, row.state, min(math.dist(r.pos, row.pos) for r in refs)))
        for a, b, worst in lasting([(t, d > L["drop_near"], d) for t, _, d in samples], L["drop_flight_ms"], SILENT):
            p.add("drop_path", "fail", p.client.rows[name][0], a, b, worst, L["drop_near"],
                  f"up to {worst:.1f} from where the host has it, flying or at rest, for {(b - a) / 1000:.1f} s")
        rest = []  # by time (what lies still writes few rows), once the host's copy has been at rest for p.delay
        for t in range(int(p.t0), int(min(p.t1, end)), 50):
            mine = p.client.at(name, t)
            if mine and mine.state == 3 and judged(t):
                refs = p.host.window(name, t - p.delay, t)
                if refs and all(r.state in (3, 6) for r in refs):
                    d = min(math.dist(r.pos, mine.pos) for r in refs)
                    rest.append((t, d > L["drop_rest"], d))
        for a, b, worst in lasting(rest, L["drop_rest_ms"]):
            p.add("drop_path", "fail", p.client.rows[name][0], a, b, worst, L["drop_rest"],
                  f"at rest {worst:.1f} from where the host has it for {(b - a) / 1000:.1f} s")

        def moments(side, test):  # the times a row starts to pass the test
            out, before = [], None
            for row in side.rows[name]:
                if test(row, before):
                    out.append(row.t)
                before = row
            return out

        blinks = {side.role: moments(side, lambda r, b: r.state == 6 and (b is None or b.state != 6)) for side in (p.host, p.client)}
        gone = {side.role: list(side.gone.get(name, ())) for side in (p.host, p.client)}
        for label, times, limit in (("blink", blinks, L["drop_blink_ms"] + lag), ("gone", gone, L["drop_gone_ms"] + lag)):
            for side, other in ((p.client, "host"), (p.host, "client")):
                for t in times[side.role]:
                    if not judged(t):
                        continue  # the other side's may be just past the edge of what is judged: it still matches
                    near = min((abs(t - u) for u in times[other]), default=None)
                    if near is None or near > limit:
                        p.add("drop_path", "fail", side.rows[name][0], t, t, (near or 0) / 1000, limit / 1000,
                              f"{label} on the {side.role} {(near or 0) / 1000:.2f} s from the {other}'s")


MOVER = "820168AC"  # a piece of the level that moves on its own (its class is not named in the code yet)


def mover(p):
    """A moving piece the client shows where the host had it more than a moment ago: far from every place the host
    had it in the window [t - delay, t + 100 ms]. Judged only where both sides have it, and not in the first moments."""
    for name in p.both({MOVER}):
        if reach([r for r in p.host.rows[name] if p.usable(r)]) <= L["mover_reach"]:
            continue
        samples = []
        for t in range(max(p.t0, p.client.born + L["mover_enter_ms"]), p.t1 + 1, 50):
            row = p.client.at(name, t)
            if row is None or p.quiet(t):
                continue
            row = row._replace(t=t)
            if not p.usable(row):
                continue
            ahead = [r for r in p.host.window(name, t - p.delay, t + L["mover_ahead_ms"]) if p.usable(r)]
            if not ahead:
                continue
            d = min(math.dist(r.pos, row.pos) for r in ahead)
            samples.append((t, d > L["mover_dist"], d))
        for a, b, worst in lasting(samples, L["mover_ms"]):
            p.add("mover", "fail", p.client.rows[name][0], a, b, worst, L["mover_dist"],
                  f"on the client: up to {worst:.2f} units from where the host had it, for {(b - a) / 1000:.1f} s")


def world(p):
    """Mojo and the other counters, cutscenes and rooms."""
    if not p.host.world or not p.client.world:
        return
    times = [w[0] for w in p.host.world]
    mojo, scene = [], []
    for t, _, cut, _, stats in p.client.world:
        i = bisect.bisect_right(times, t)
        refs = p.host.world[max(0, i - 2):i + 1]
        if refs and p.t0 < t < p.t1 and not p.quiet(t):
            mojo.append((t, any(all(r[4].get(s, "0") != stats.get(s, "0") for r in refs) for s in SHARED_STATS), 1.0))
            scene.append((t, all(r[2] != cut for r in refs), 1.0))
    for detector, samples in (("mojo", mojo), ("cutscene", scene)):
        for a, b, _ in lasting(samples, L["stat_ms"], 2500):
            p.found.append(Finding(detector, "fail", "-", "world", a, b, (b - a) / 1000, L["stat_ms"] / 1000, f"{detector} differs for {(b - a) / 1000:.1f} s"))
    a, b = p.host.world[-1][4], p.client.world[-1][4]
    p.info["counters differing at the end"] = {k: [a.get(k, "0"), b.get(k, "0")] for k in sorted(set(a) | set(b), key=int) if a.get(k, "0") != b.get(k, "0")}


def exercised(p):
    """What the run gave the detectors to look at: a scenario's '# require:' is checked against this."""
    out = Counter()
    for name in p.both(ENEMIES):
        _, _, secs, _ = motion(p, p.host, name)
        out["moving_enemies"] += secs > 2
        out["moving_seconds"] += secs
    out["accessories"] = len(list(p.both({ACCESSORY})))
    out["titans"] = len(list(p.both(TITANS)))
    for spans in p.rider_of.values():
        for a, b, player in spans:
            out[f"ride_seconds_{player}"] += (b - a) / 1000
    out["deaths"] = sum(any(r.hp == 0 for r in p.host.rows[n]) for n in p.both(ENEMIES))
    out["player_seconds"] = sum(motion(p, p.side_of(n), n)[2] for n in p.players())
    out["hits_on_players"] = len({(h[0], h[1]) for h in p.host.hits if h[1].startswith("P") and h[3] < 0})
    for kind, label in (("82016794", "broken"), (COLLECTABLE, "picked")):
        out[label] = sum(any(r.hp == 0 for r in p.host.rows[n]) or bool(p.host.gone.get(n)) for n in p.both({kind}))
    out["cutscenes"] = sum(b[2] and not a[2] for a, b in zip(p.host.world, p.host.world[1:]) if b[0] > p.t0)
    out["levels"] = len({w[1][:5] for w in p.client.world if w[1] != "-"})
    p.info["exercised"] = {k: round(v, 1) for k, v in out.items()}


DETECTORS = (zone, place, smooth, stuck, frozen, body, hover, accessories, riders, animation, life, props, drop_path, mover,
             world, exercised)
LEGACY = (zone, stuck, frozen, exercised)
SOLO = (frozen, body, hover, animation, exercised)  # one machine, no client: the game's own behaviour


def analyse(host, client, lag=0, detectors=DETECTORS, least=5000):
    pair = Pair(host, client, lag)
    if pair.t1 - pair.t0 < least:
        pair.found.append(Finding("state", "fail", "-", "run", pair.t0, pair.t1, 0, 5, "less than 5 s in common in the two state files"))
        return pair
    for detector in detectors:
        detector(pair)
    pair.found.sort(key=lambda f: (f.level != "fail", f.detector, f.t0))
    return pair


# The director's "fault client NAME" -> the detectors of which at least one has to report it.
FAULTS = {"lift": {"height"}, "twitch": {"twitch", "jump"}, "turn": {"yaw"}, "freeze": {"stuck", "treadmill", "apart"},
          "glasses": {"accessory"}, "seat": {"seat"}, "node": {"anim"}, "vanish": {"visible"}, "late": {"hp", "late"},
          "zone": {"zone"}}


def controls(host, client, lag=0):
    """The run that shows things wrong on purpose, slice by slice: (fault, "caught" | "MISSED" | "pending", detail).
    pending: the same detector also went off in the slice called "none", so the game has that bug itself."""
    marks = [(t, m[1]) for t, text in host.marks if (m := re.match(r'begin "fault client (\w+)"', text))]
    end = min(host.span()[1], client.span()[1])
    slices = []
    for i, (t, name) in enumerate(marks):
        stop = marks[i + 1][0] if i + 1 < len(marks) else end
        pair = analyse(host.cut(t, stop), client.cut(t, stop), lag, least=2000)
        slices.append((name, {f.detector for f in pair.found if f.level == "fail"}))
    sound = set().union(*(found for name, found in slices if name == "none"))
    out = []
    for name, found in slices:
        if name in FAULTS:
            hit = found & FAULTS[name]
            out.append((name, "MISSED" if not hit else "pending" if hit <= sound else "caught", ", ".join(sorted(found)) or "nothing"))
    return out


def required(pair, text):
    """'# require: moving_enemies=3 moving_seconds=20': what is short, as text."""
    have = pair.info.get("exercised", {})
    return [f"{k}: {have.get(k, 0)} of {v}" for k, v in (w.split("=") for w in text.split()) if have.get(k, 0) < float(v)]


# Characters a scenario may spawn that are no enemy and each machine shows on its own: the bosses watching a fight.
CHEERLEADER = "82016984"
SPAWN_RE = re.compile(r'DO_SpawnEnemy\("[^"]+", "([^"]+)",')  # a name written out: not one built with ..


def actor_name(text):
    """An actor's name in the state files: the game's 64 bit hash of the name the script gave it."""
    h = 0
    for c in text.encode():
        h = (h * 65599 ^ (c - 256 if c > 127 else c)) & (2 ** 64 - 1)
    return "%016X" % h


def spawned(pair, script):
    """Everything the scenario spawns by name is on both machines and of a class the online moves: what is not would
    pass every detector, having nothing to be compared with."""
    out = []
    for name in dict.fromkeys(SPAWN_RE.findall(script)):
        for side in (pair.host, pair.client):
            rows = next((side.rows[n] for n in (actor_name(name), actor_name("ref_" + name)) if n in side.rows), None)
            if not rows:
                out.append(f"spawned {name}: not in the {side.role}'s state")
            elif rows[0].kind not in ENEMIES | {CHEERLEADER}:
                out.append(f"spawned {name}: class {rows[0].kind} is not one the online moves")
    return out


def text_report(pair, shown=6):
    lines = []
    for key, value in pair.info.items():
        lines.append(f"- {key}: {json.dumps(value)}")
    count = Counter((f.level, f.detector) for f in pair.found)
    seen = Counter()
    for f in pair.found:
        seen[f.level, f.detector] += 1
        if seen[f.level, f.detector] <= shown:
            lines.append(f"- {f.level.upper()} {f.detector} t={(f.t0 - pair.t0) / 1000:.1f} s {f.kind} {f.name}: {f.text}")
        elif seen[f.level, f.detector] == shown + 1:
            lines.append(f"- ... {count[f.level, f.detector] - shown} more {f.detector}")
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("host")
    parser.add_argument("client")
    parser.add_argument("--lag", type=int, default=0, help="the run's --lag + --jitter, ms")
    parser.add_argument("--legacy", action="store_true")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()
    read = read_legacy if args.legacy else read_state
    pair = analyse(read(args.host, "host"), read(args.client, "client"), args.lag, LEGACY if args.legacy else DETECTORS)
    if args.json:
        print(json.dumps({"info": pair.info, "findings": [f._asdict() for f in pair.found]}, indent=1))
    else:
        print(text_report(pair))
    return 1 if any(f.level == "fail" for f in pair.found) else 0


if __name__ == "__main__":
    sys.exit(main())
