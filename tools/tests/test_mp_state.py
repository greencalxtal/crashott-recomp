"""Detectors of tools/mp_state.py: a healthy synthetic pair passes, and each injected fault is caught by its own.

    python3 tools/tests/test_mp_state.py
"""
import math
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

HERE = Path(__file__).resolve()
sys.path[:0] = [str(HERE.parent), str(HERE.parents[1])]
import mp_state as ms  # noqa: E402

FODDER, STRONG, CRASH, GLASSES = "82017D5C", "82017E5C", "82016BD4", "8201662C"
E1, E2, G1, T1 = ("%016X" % n for n in (0xE1, 0xE2, 0x61, 0x71))
G2 = "%016X" % 0x62  # glasses that only one machine has
SECONDS, LAG = 40, 80
IDLE, WALK, SIT, STOMP = 10, 11, 20, 30


def world(t):
    """name -> (kind, parent, pos, yaw, node, hp): what is true at t (seconds)."""
    s = {}
    a = t * 0.8
    s["P0"] = (CRASH, "-", (math.sin(t * .5) * 3, 0.0, 0.0), 90.0, WALK, 30)
    riding = 20 < t < 35
    titan = (20 + math.sin(t * .5) * 3, 0.0, 5.0)
    s[T1] = (STRONG, "-", titan, 45.0, STOMP if riding else IDLE, 50)
    s["P1"] = (CRASH, T1, (titan[0], 1.8, titan[2]), 45.0, SIT, 30) if riding else (CRASH, "-", (3.0 + math.sin(t * .5) * 3, 0.0, 2.0), 0.0, WALK, 30)
    for name, dx in ((E1, 0.0), (E2, 4.0)):
        pos = (dx + 4 * math.cos(a), 0.0, 4 * math.sin(a))
        s[name] = (FODDER, "-", pos, -math.degrees(a), WALK, 0 if name == E2 and t > 30 else 4)
    x, y, z = s[E1][2]
    s[G1] = (GLASSES, E1, (x, 1.0, z), s[E1][3], 0, -1)
    return s


def rows(role, fault=None, stopped=lambda t: False, on_host=None):
    """One side's file. Each machine is LAG behind the other for what the other decides; `fault(t, name, item)`
    changes what the client shows and `on_host` what the host does (item: a dict of the row's fields). While `stopped(t)` no animation time advances."""
    out = ["# v1", 'M 1000 end "wait client timeout 90" ok']
    for frame in range(SECONDS * 60):
        t = frame / 60
        ms_ = 1000 + round(t * 1000)
        now, late = world(t), world(max(0, t - LAG / 1000))
        for name in now:
            owner = "client" if name == "P1" or (name == T1 and 20 < t < 35) else "host"
            kind, parent, pos, yaw, node, hp = (now if owner == role else late)[name]
            i = dict(kind=kind, parent=parent, pos=pos, body=pos, yaw=yaw, node=node, hp=hp, flags=31, target="P0", state=-1)
            change = fault if role == "client" else on_host
            if change:
                i = change(t, name, i)
                if i is None:
                    continue
            p, b = i["pos"], i["body"]
            out.append(f"A {ms_} {name} {i['kind']} {i['parent']} {p[0]:.3f} {p[1]:.3f} {p[2]:.3f} {b[0]:.3f} {b[1]:.3f} {b[2]:.3f} "
                       f"{i['yaw']:.1f} {i.get('tree', 'AA' if i['node'] else '0')} {i['node']} {0.5 if stopped(t) else t % 1:.3f} 0 {i['hp']} -1 {i['flags']} {i['target']} {i['state']}")
        if frame % 60 == 0:
            mojo = 100 if not (fault and role == "client") else fault(t, "mojo", 100)
            out.append(f"W {ms_} L1_E1_R1 0 {frame} 21:{mojo}")
    return "\n".join(out) + "\n"


def shift(names, dx=0.0, dy=0.0, dz=0.0, when=lambda t: 5 < t < 15, body=False):
    def fault(t, name, i):
        if name in names and when(t):
            x, y, z = i["pos"]
            i["pos"] = (x + dx, y + dy, z + dz)
            if body:
                i["body"] = i["pos"]
        return i
    return fault


class Detectors(unittest.TestCase):
    host = None

    def run_pair(self, fault=None, lag=0, stopped=lambda t: False):
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host", stopped=stopped))
            c.write_text(rows("client", fault, stopped))
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"), lag)

    def failed(self, pair):
        return {f.detector for f in pair.found if f.level == "fail"}

    def caught(self, detector, fault):
        pair = self.run_pair(fault)
        self.assertIn(detector, self.failed(pair), ms.text_report(pair))

    def test_healthy(self):
        pair = self.run_pair()
        self.assertEqual(self.failed(pair), set(), ms.text_report(pair))
        self.assertEqual(ms.required(pair, "moving_enemies=2 ride_seconds_P1=10 deaths=1 accessories=1"), [])
        self.assertTrue(ms.required(pair, "moving_enemies=99"))

    def test_two_steady_clocks(self):
        # Windows under Wine against Linux: the two steady clocks are seconds apart, the wall clock is one.
        with tempfile.TemporaryDirectory() as folder:
            sides = []
            for role, clock in (("host", 0), ("client", 4255)):
                out = [f"# v1 role={role} slot=0 clock={1000 + clock} unix=1800000000000"]
                for line in rows(role).splitlines()[1:]:
                    p = line.split()
                    p[1] = str(int(p[1]) + clock)
                    out.append(" ".join(p))
                Path(folder, role).write_text("\n".join(out) + "\n")
                sides.append(ms.read_state(Path(folder, role), role))
        pair = ms.analyse(*sides)
        self.assertEqual(self.failed(pair), set(), ms.text_report(pair))
        self.assertEqual(sides[0].marks[0][0], sides[1].marks[0][0])
        self.assertEqual(sides[0].bad + sides[1].bad, 0)

    def test_zone(self):
        self.caught("zone", shift(["P1"], dx=60, when=lambda t: t < 8))

    def test_apart(self):
        self.caught("apart", shift([E1], dx=12, body=True))

    def test_apart_standing_still(self):
        # Something that stands still writes a row only now and then: in the wrong place it must still be caught.
        def fault(t, name, i):
            if name == E1 and 5 < t < 15:
                if round(t * 60) % 120:
                    return None
                i["pos"] = i["body"] = (40.0, 0.0, 40.0)
            return i
        self.caught("apart", fault)

    def test_apart_big_one_at_zero_hitpoints(self):
        # A big one goes to 0 hitpoints and fights on: it is judged like any other.
        real = world

        def hurt(t):
            s = real(t)
            s[T1] = s[T1][:-1] + (0,)
            return s
        with mock.patch.dict(globals(), world=hurt):
            self.caught("apart", shift({T1}, dx=6.0))

    def test_spawned(self):
        # What a scenario spawns must be there to be compared, and of a class the online moves.
        script = 'o:DO_SpawnEnemy("g", "Gone", "Characters:Parafox", "at", "", 20, false)'
        self.assertEqual(2, len(ms.spawned(self.run_pair(), script)))
        self.assertEqual([], ms.spawned(self.run_pair(), 'o:DO_SpawnEnemy("g", "Built" .. i, "c", "at", "", 20, false)'))
        with mock.patch.object(ms, "actor_name", lambda text: E1):
            self.assertEqual([], ms.spawned(self.run_pair(), script))
            with mock.patch.object(ms, "ENEMIES", set()):
                self.assertIn("not one the online moves", ms.spawned(self.run_pair(), script)[0])

    def test_floating(self):
        self.caught("height", shift([E1], dy=1.5, body=True))

    def test_body(self):
        self.caught("body", shift([E1], dx=1.4))

    def test_twitch(self):
        self.caught("twitch", lambda t, n, i: shift([E1], dx=0.5 * (int(t * 10) % 2), body=True)(t, n, i))

    def test_jump(self):
        self.caught("jump", lambda t, n, i: shift([E1], dx=1.2 * (int(t) % 2), body=True)(t, n, i))

    def test_charge_is_not_a_jump(self):
        """P1 charges: 26 units/s on the host (what it shows) and 19 on its own machine (the client). Motion, not a jump."""
        real = world

        def path(t):  # the host's picture: 26 units/s from 5 s to 10 s, then still
            return 3.0 + 26.0 * min(max(t - 5, 0), 5)

        def charged(t):
            s = real(t)
            s["P1"] = (CRASH, "-", (path(t), 0.0, 2.0), 0.0, WALK, 30)
            return s

        def own(t, name, i):  # its own machine: 19 units/s
            if name == "P1":
                i["pos"] = i["body"] = (3.0 + 19.0 * min(max(t - 5, 0), 5), 0.0, 2.0)
            return i
        with mock.patch.dict(globals(), world=charged):
            pair = self.run_pair(own)
            self.assertNotIn("jump", self.failed(pair), ms.text_report(pair))
            with mock.patch.dict(ms.L, {"jump_own_share": 99.0}):  # the same run without the rule: it is a jump
                self.assertIn("jump", self.failed(self.run_pair(own)))

    def test_still_player_jumping_on_the_client_is_a_jump(self):
        real = world

        def still(t):
            s = real(t)
            s["P0"] = (CRASH, "-", (0.0, 0.0, 0.0), 90.0, WALK, 30)
            return s
        with mock.patch.dict(globals(), world=still):
            pair = self.run_pair(lambda t, n, i: shift(["P0"], dx=1.2 * (int(t) % 2), body=True)(t, n, i))
        self.assertIn("jump", self.failed(pair), ms.text_report(pair))

    def test_moving_piece_late_by_8_seconds_fails(self):
        self.assertIn("mover", self.failed(self.run_piece(late=8.0)))

    def test_moving_piece_late_by_100_ms_passes(self):
        self.assertNotIn("mover", self.failed(self.run_piece(late=0.1)))

    def test_stuck_and_treadmill(self):
        held = {}

        def fault(t, name, i):
            if name == E1 and 5 < t < 15:
                i["pos"] = i["body"] = held.setdefault(name, i["pos"])
            return i
        failed = self.failed(self.run_pair(fault))
        self.assertLessEqual({"stuck", "treadmill"}, failed)

    def test_frozen_on_both(self):
        """The case no comparison of the two sides can see."""
        text = {}
        for role in ("host", "client"):
            still = []
            for line in rows(role).splitlines():
                p = line.split()
                if p[0] == "A" and p[2] in (E1, E2, G1):
                    p[5:11], p[13] = ["1", "0", "2"] * 2, str(IDLE)
                still.append(" ".join(p))
            text[role] = "\n".join(still)
        with tempfile.TemporaryDirectory() as folder:
            for role, t in text.items():
                Path(folder, role).write_text(t)
            pair = ms.analyse(*(ms.read_state(Path(folder, r), r) for r in ("host", "client")))
        self.assertIn("frozen", self.failed(pair), ms.text_report(pair))

    def test_glasses(self):
        self.caught("accessory", shift([G1], dz=1.0))

    def test_glasses_on_another_enemy_of_the_wave(self):
        """Each machine gives them to one of the pair: on its head there, no fault; off any head, one."""
        def worn(lift):
            def fault(t, name, i):
                if name == G1:
                    x, y, z = world(max(0, t - LAG / 1000))[E2][2]
                    i.update(parent=E2, pos=(x, 1.0 + lift, z), body=(x, 1.0 + lift, z), yaw=world(max(0, t - LAG / 1000))[E2][3])
                return i
            return self.run_pair(fault)
        pair = worn(0.0)
        self.assertNotIn("accessory", self.failed(pair), ms.text_report(pair))
        self.assertIn("accessory", self.failed(worn(1.0)))

    def test_glasses_on_a_head_at_another_moment_of_its_animation(self):
        """The head lifts them every few seconds, at a time of its own on each machine: no fault."""
        def lifted(shift):
            def fault(t, name, i):
                if name == G1 and (t + shift) % 3 < 1.2:
                    x, y, z = i["pos"]
                    i.update(pos=(x, y + 0.6, z), body=(x, y + 0.6, z))
                return i
            return fault
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host", on_host=lifted(0)))
            c.write_text(rows("client", lifted(1.5)))
            pair = ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"), LAG)
        self.assertNotIn("accessory", self.failed(pair), ms.text_report(pair))

    def test_seat_at_another_moment_of_the_titans_animation(self):
        """The titan lifts its rider every few seconds, at a time of its own on each machine: no fault."""
        def lifted(shift):
            def fault(t, name, i):
                if name in ("P0", "P1") and i["parent"] == T1 and (t + shift) % 3 < 1.2:
                    x, y, z = i["pos"]
                    i.update(pos=(x, y + 0.6, z), body=(x, y + 0.6, z))
                return i
            return fault
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host", on_host=lifted(0)))
            c.write_text(rows("client", lifted(1.5)))
            pair = ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"), LAG)
        self.assertNotIn("seat", self.failed(pair), ms.text_report(pair))

    def test_rider_behind_titan(self):
        self.caught("seat", shift(["P1"], dz=-1.5, dy=-1.8, when=lambda t: 20 < t < 35, body=True))

    def test_rider_off_its_seat_in_a_stopped_world(self):
        # A tutorial box or the level's end: each machine holds whatever pose it was in.
        sunk = shift(["P1"], dy=-0.7, when=lambda t: 24 < t < 28, body=True)
        self.assertTrue({"seat", "height"} <= self.failed(self.run_pair(sunk)))
        pair = self.run_pair(sunk, stopped=lambda t: 23 < t < 29)
        self.assertFalse({"seat", "height"} & self.failed(pair), ms.text_report(pair))

    def test_twitch(self):
        def sideways(t, name, i):
            if name == E1 and 5 < t < 15:
                x, y, z = i["pos"]
                i["pos"] = (x + (0.4 if int(t * 10) % 2 else -0.4), y, z)
            return i
        self.caught("twitch", sideways)

        def bouncing(t, name, i):  # up and down on the spot: the top of a bounce is no twitch
            if name == E1 and 5 < t < 15:
                i["pos"] = (4.0, abs(t % 1 - 0.5) * 10, 0.0)
            return i
        self.assertNotIn("twitch", self.failed(self.run_pair(bouncing)))

    def test_not_riding_there(self):
        def fault(t, name, i):
            if name == "P1":
                i["parent"] = "-"
            return i
        self.caught("ride", fault)  # the host alone shows the ride

        def off(t, name, i):
            if name == "P0" and 5 < t < 15:
                i["parent"] = T1
            return i
        self.caught("ride", off)

    def test_rider_wrong_animation(self):
        def fault(t, name, i):
            if name == "P1" and 20 < t < 35:
                i["node"] = IDLE
            return i
        self.caught("anim", fault)

    def test_facing(self):
        def fault(t, name, i):
            if name == E1 and 5 < t < 15:
                i["yaw"] += 180
            return i
        self.caught("yaw", fault)

    def test_life(self):
        def late(t, name, i):
            if name == E2 and 30 < t < 32:
                i["hp"] = 4
            return i
        self.caught("late", late)
        self.caught("hp", late)
        self.caught("missing", lambda t, n, i: None if n == E1 and t > 10 else i)

        def hidden(t, name, i):
            if name == T1:
                i["flags"] &= ~ms.VISIBLE
            return i
        self.caught("visible", hidden)

    def test_controls(self):
        """Faults one after another in one run: each slice is judged alone, and an unreported one is MISSED."""
        def fault(t, name, i):
            return shift([E1], dy=1.5, body=True, when=lambda t: 5 < t < 10)(t, name, i)
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h"), Path(folder, "c")
            h.write_text(rows("host") + "".join(f'M {t} begin "fault client {n}"\n' for t, n in (
                (1500, "none"), (6000, "lift"), (11000, "turn"))))
            c.write_text(rows("client", fault))
            found = ms.controls(ms.read_state(h, "host"), ms.read_state(c, "client"))
        self.assertEqual([f[:2] for f in found], [("lift", "caught"), ("turn", "MISSED")], found)

    def test_mojo(self):
        self.caught("mojo", lambda t, n, i: 90 if n == "mojo" and t > 10 else i)

    def test_no_tree_on_one_side_is_no_move(self):
        """mp_watch writes 'no tree' as 00000000: on one side only, that is nothing to compare, not a move that is wrong."""
        def fault(t, name, i):
            if name == E1 and 5 < t < 15:
                i["tree"] = "00000000"
            return i
        self.assertNotIn("anim", self.failed(self.run_pair(fault)))

    def run_drop(self, host_gone=13000, client_gone=13000, fault=None):
        """A healthy pair with one dropped collectable; the client's copy may be changed by fault and go later."""
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host") + coin("host", host_gone))
            c.write_text(rows("client") + coin("client", client_gone, fault))
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"))

    def test_drop_path_healthy(self):
        pair = self.run_drop()
        self.assertNotIn("drop_path", self.failed(pair), ms.text_report(pair))

    def run_rest(self, host_rest, end_off):
        """The client's copy lies from 6 s, 1 unit off; the host's comes to rest at host_rest ms; after it the client's is end_off away."""
        def lines(role):
            out = []
            for ms_ in range(5000, 13000, 100):
                resting = ms_ >= (host_rest if role == "host" else 6000)
                x = 5.0 if role == "host" else 6.0 if ms_ < host_rest + 100 else 5.0 + end_off
                state = 6 if ms_ >= 12000 else 3 if resting else 2 if ms_ >= 5500 else 1
                out.append(f"A {ms_} {DROP} 82016A6C - {x:.3f} 1.000 5.000 {x:.3f} 1.000 5.000 0.0 0 0 0.10 0 10 -1 31 - {state}\n")
            return "".join(out) + f"D 13000 {DROP}\n"
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host") + lines("host"))
            c.write_text(rows("client") + lines("client"))
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"))

    def test_drop_path_client_rests_first(self):
        pair = self.run_rest(host_rest=6900, end_off=0.0)
        self.assertNotIn("drop_path", self.failed(pair), ms.text_report(pair))

    def test_drop_path_stays_off_after_both_rest(self):
        self.assertIn("drop_path", self.failed(self.run_rest(host_rest=6900, end_off=1.0)))


    def test_drop_path_flight_off(self):
        """Flying (state 1) 3 units from where the host has it for 0.9 s."""
        pair = self.run_drop(fault=moved(dx=3.0, when=lambda t: 5 < t < 6))
        self.assertIn("drop_path", self.failed(pair), ms.text_report(pair))

    def test_drop_path_rest_off(self):
        """Resting (state 3) 1 unit from where the host has it for 1.5 s: not far enough to be a flight fault."""
        pair = self.run_drop(fault=moved(dy=1.0, when=lambda t: 7 < t < 8.5))
        self.assertIn("drop_path", self.failed(pair), ms.text_report(pair))

    def test_drop_path_blink_late(self):
        """Blinking (state 6) starts 0.5 s after the host's: more than 250 ms."""
        def late(t, item):
            if 12 <= t < 12.5 and item["state"] == 6:
                item["state"] = 3
            return item
        pair = self.run_drop(fault=late)
        self.assertIn("drop_path", self.failed(pair), ms.text_report(pair))

    def test_drop_path_gone_late(self):
        """Gone 0.5 s after the host: more than 300 ms."""
        pair = self.run_drop(client_gone=13500)
        self.assertIn("drop_path", self.failed(pair), ms.text_report(pair))

    def test_drop_path_after_pickup_not_judged(self):
        """Picked up (state 4) on the client at 9 s, where it is shown 3 units off: after the pickup nothing is judged."""
        def picked(t, item):
            if t >= 9:
                item["state"] = 4
                item["pos"] = (item["pos"][0] + 3.0, item["pos"][1], item["pos"][2])
            return item
        pair = self.run_drop(fault=picked, client_gone=9500)
        self.assertNotIn("drop_path", self.failed(pair), ms.text_report(pair))

    def run_piece(self, late):
        """A healthy pair plus a moving piece; the client shows it `late` seconds behind."""
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host") + piece("host"))
            c.write_text(rows("client") + piece("client", late))
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"))

    def run_extra(self, host_extra="", client_extra=""):
        """A healthy pair with extra rows on either side (a collectable, say)."""
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host") + host_extra)
            c.write_text(rows("client") + client_extra)
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"))

    def test_collectable_dropped_fails(self):
        """An orb on the host only for 3 s, never on the client: a failure (it used to be a warning)."""
        pair = self.run_extra(host_extra=pickup(range(5000, 8000, 100)))
        self.assertIn("missing", self.failed(pair), ms.text_report(pair))

    def test_collectable_in_flight_passes(self):
        """On the host only for 0.4 s, the client shows it after 0.3 s: still flying, not dropped."""
        pair = self.run_extra(host_extra=pickup(range(5000, 5400, 100)))
        self.assertNotIn("missing", self.failed(pair), ms.text_report(pair))
        late = self.run_extra(host_extra=pickup(range(5000, 8000, 100)), client_extra=pickup(range(5300, 8000, 100)))
        self.assertNotIn("missing", self.failed(late), ms.text_report(late))

    def test_piece_stopped_far_from_a_player_is_not_judged(self):
        """A platform the game no longer runs, far from a player: each machine holds it where it stopped."""
        def platform(z, x):
            return "".join(f"A {t} 00000000000000F1 820184E4 - {x} 0.0 {z} {x} 0.0 {z} 0.0 0 0 0.10 0 -1 -1 0 - -1\n"
                           for t in range(5000, 20000, 100))
        far = self.run_extra(host_extra=platform(200.0, 0.0), client_extra=platform(200.0, 11.0))
        self.assertNotIn("prop", self.failed(far), ms.text_report(far))
        near = self.run_extra(host_extra=platform(8.0, 0.0), client_extra=platform(8.0, 11.0))
        self.assertIn("prop", self.failed(near), ms.text_report(near))

    def test_accessory_only_on_one_side_warns(self):
        """Glasses on the host only for 3 s: a warning, as before (a collectable is the one that fails)."""
        glasses = "".join(f"A {t} {G2} 8201662C - 0.5 1.0 0.0 0.5 1.0 0.0 0.0 0 0 0.10 0 10 -1 31 - -1\n"
                          for t in range(5000, 8000, 100))
        pair = self.run_extra(host_extra=glasses)
        self.assertNotIn("missing", self.failed(pair), ms.text_report(pair))
        self.assertTrue(any(f.detector == "missing" and f.level == "warn" for f in pair.found), ms.text_report(pair))

    def run_marked(self, fault, marks):
        """The client with `fault`; the host's file with `marks` (its own lines, "M ms text")."""
        with tempfile.TemporaryDirectory() as folder:
            h, c = Path(folder, "h.tsv"), Path(folder, "c.tsv")
            h.write_text(rows("host") + marks)
            c.write_text(rows("client", fault))
            return ms.analyse(ms.read_state(h, "host"), ms.read_state(c, "client"))

    def test_body_height_alone_not_a_number_is_not_a_broken_position(self):
        """The body's height only (the drawn place is right): nothing. Its x too: a fail."""
        for broken, fails in ((("by",), False), (("bx", "by"), True)):
            lines = ""
            for ms_ in (2000, 5000):
                v = {"bx": "1.000", "by": "1.000"}
                v.update({k: "nan" for k in broken})
                lines += f"A {ms_} NANNY 82017D5C - 1.000 1.000 1.000 {v['bx']} {v['by']} 1.000 0.0 0 0 0.10 0 10 -1 31 - -1\n"
            lines += "A 6000 NANNY 82017D5C - 1.000 1.000 1.000 1.000 1.000 1.000 0.0 0 0 0.10 0 10 -1 31 - -1\n"
            found = [f for f in self.run_marked(None, lines).found if "not a number" in f.text]
            self.assertEqual(bool(found), fails, broken)

    def test_stuck_teleport_in_the_middle_of_a_window_is_not_stuck(self):
        """The host's titan teleports 0.7 s into the window 10-13 s (rows at 1000 + 1000 x world seconds); the client
        shows it still from 9 to 15 s. Neither the window's first nor its last moment is quiet: only the middle is."""
        self.assertIn("stuck", self.failed(self.run_marked(hold_still(E1, 8, 14), "")), "control: no teleport")
        pair = self.run_marked(hold_still(E1, 8, 14), "M 10700 goto all enemy, teleport\n")
        self.assertNotIn("stuck", self.failed(pair), ms.text_report(pair))

    def test_projectiles_named_differently_at_one_place_pair(self):
        """Each machine makes its own shots: the same shot under another name on the other machine is not missing."""
        pair = self.run_extra(host_extra=shot(SHOT1, 5000, 8000), client_extra=shot(SHOT2, 5000, 8000, pos=(2.0, 1.0, 1.0)))
        self.assertNotIn("missing", self.failed(pair), ms.text_report(pair))

    def test_extra_projectile_on_one_side_is_missing(self):
        """A shot the other machine does not have fails, and one shot there pairs with only one of two on the host."""
        one = self.run_extra(host_extra=shot(SHOT1, 5000, 8000))
        self.assertIn("missing", self.failed(one), ms.text_report(one))
        two = self.run_extra(host_extra=shot(SHOT1, 5000, 8000) + shot(SHOT3, 5000, 8000), client_extra=shot(SHOT2, 5000, 8000))
        self.assertIn("missing", self.failed(two), ms.text_report(two))
        apart = self.run_extra(host_extra=shot(SHOT1, 5000, 8000), client_extra=shot(SHOT2, 5000, 8000, pos=(10.0, 1.0, 1.0)))
        self.assertIn("missing", self.failed(apart), ms.text_report(apart))


DROP = "00000000000000D1"


def coin(role, gone=13000, fault=None):
    """A collectable dropped at 5 s, in one machine's file: flying down to the floor (state 1) until 6 s, resting (3)
    until 12 s, blinking (6) after that, gone at `gone` ms. fault(t, item) changes the client's copy (item: pos, state)."""
    out = []
    for ms_ in range(5000, gone, 100):
        item = dict(pos=(5.0, 1.0 + 2.0 * max(0, 6000 - ms_) / 1000, 5.0), state=1 if ms_ < 6000 else 3 if ms_ < 12000 else 6)
        if fault and role == "client":
            item = fault(ms_ / 1000, item)
            if item is None:
                continue
        x, y, z = item["pos"]
        out.append(f"A {ms_} {DROP} 82016A6C - {x:.3f} {y:.3f} {z:.3f} {x:.3f} {y:.3f} {z:.3f} 0.0 0 0 0.10 0 10 -1 31 - {item['state']}\n")
    out.append(f"D {gone} {DROP}\n")
    return "".join(out)


def moved(dx=0.0, dy=0.0, when=lambda t: True):
    def fault(t, item):
        if when(t):
            x, y, z = item["pos"]
            item["pos"] = (x + dx, y + dy, z)
        return item
    return fault


PIECE = "%016X" % 0xB1


def piece(role, late=0.0):
    """A moving piece of the level (kind 820168AC) swinging 4 units each side, a row every 100 ms. The client
    shows it `late` seconds behind where the host has it."""
    out = []
    for ms_ in range(0, SECONDS * 1000, 100):
        t = ms_ / 1000 - (late if role == "client" else 0.0)
        x = 4 * math.sin(t * 0.5)
        out.append(f"A {1000 + ms_} {PIECE} 820168AC - {x:.3f} 0.000 0.000 {x:.3f} 0.000 0.000 0.0 0 0 0.10 0 10 -1 31 - -1\n")
    return "".join(out)


def pickup(times, name="00000000000000C1"):
    """Rows of a collectable (an orb) at those moments in ms, near the players."""
    return "".join(f"A {t} {name} 82016A6C - 0.500 1.000 0.000 0.500 1.000 0.000 0.0 0 0 0.10 0 10 -1 31 - -1\n"
                   for t in times)


def hold_still(name, lo, hi):
    """The client keeps `name` where it was at `lo` from `lo` to `hi` seconds of the world (the host moves on)."""
    held = {}

    def fault(t, n, i):
        if n == name and lo < t < hi:
            i["pos"] = i["body"] = held.setdefault(n, i["pos"])
        return i
    return fault


SHOT1, SHOT2, SHOT3 = ("%016X" % n for n in (0x91, 0x92, 0x93))


def shot(name, t0, t1, pos=(1.0, 1.0, 1.0)):
    """A projectile (the game's ProjectileAmmo) at pos from t0 to t1 ms, a row every 100 ms, then gone."""
    x, y, z = pos
    out = [f"A {t} {name} 82018434 - {x:.3f} {y:.3f} {z:.3f} {x:.3f} {y:.3f} {z:.3f} 0.0 0 0 0.10 0 10 -1 31 - -1\n"
           for t in range(t0, t1, 100)]
    return "".join(out) + f"D {t1} {name}\n"


if __name__ == "__main__":
    unittest.main()
