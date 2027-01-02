"""Attacks a real host with two made-up players (UDP on this PC, no second game) and checks that it holds:
a pad sent for a player from another port is dropped, and no player is told another's token.

    python tests/online/security.py            # builds nothing: build/CrashOTTRecomp as it is
    python tests/online/security.py --exe X    # another executable
    python tests/online/security.py --show     # with the host's window

One online test at a time: it uses the game's port 47810.
"""
import argparse
import os
import re
import signal
import socket
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
LOBBY_MAGIC, HYBRID_MAGIC = 0x434D4C31, 0x31484D50
HELLO, WELCOME, DENY, ROSTER, PING, LEAVE = 3, 4, 5, 6, 7, 9
HOST = ("127.0.0.1", 47810)
sys.path.insert(0, str(ROOT / "tools"))
import mp_test  # noqa: E402  (where the test windows go)
PASSWORD = "CRASH"  # profile mp_lobby_host


def version():
    text = (ROOT / "runtime/online/mp_lobby.cpp").read_text(encoding="utf-8")
    return int(re.search(r"VERSION = (\d+)", text).group(1))


def password_hash(password):
    h = 0xCBF29CE484222325
    for byte in ("crash-mp:" + password).encode():
        h = ((h ^ byte) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return f"{h:016x}"


def text(value):
    data = value.encode()
    return struct.pack(">B", len(data)) + data


class Player:
    def __init__(self, name, token):
        self.name, self.token = name, token
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.2)
        self.session, self.slot, self.denied, self.rosters = 0, None, None, []
        self.stop = threading.Event()
        threading.Thread(target=self.run, daemon=True).start()

    def send(self, kind, body):
        self.sock.sendto(struct.pack(">IBI", LOBBY_MAGIC, kind, self.session) + body, HOST)

    def run(self):
        last = 0.0
        while not self.stop.is_set():
            if time.monotonic() - last >= 0.4:
                last = time.monotonic()
                if self.slot is None:
                    self.send(HELLO, struct.pack(">II", version(), self.token) + text(self.name)
                              + text(password_hash(PASSWORD)) + struct.pack(">BI", 0, 0))
                else:
                    self.send(PING, struct.pack(">IIIBII", self.token, 0, 1, 0, 0, 0))
            try:
                data = self.sock.recv(2048)
            except OSError:
                continue
            if len(data) < 9 or struct.unpack_from(">I", data)[0] != LOBBY_MAGIC:
                continue
            kind, session = struct.unpack_from(">BI", data, 4)
            if kind == WELCOME and struct.unpack_from(">I", data, 9)[0] == self.token:
                self.session, self.slot = session, data[13]
            elif kind == DENY:
                self.denied = data[13]
            elif kind == ROSTER:
                self.rosters.append(data[9:])


def roster_tokens(body):
    """{slot: token} of a ROSTER packet's players."""
    count, at, tokens = body[13], 14, {}
    for _ in range(count):
        slot, token, length = struct.unpack_from(">BIB", body, at)
        tokens[slot] = token
        at += 6 + length + 2 + 1 + 4
    return tokens


class Pad:
    """Input bundles of the hybrid channel (mp_channel::Encode, DecodeInputBundle) for a player."""
    sequence = 1000

    @classmethod
    def send(cls, sock, slot, buttons, bundle_slot=None):
        cls.sequence += 1
        sample = struct.pack(">IHHhhhh", cls.sequence, buttons, 0, 0, 0, 0, 0)
        payload = struct.pack(">BBHI", slot if bundle_slot is None else bundle_slot, 1, 0, cls.sequence) + sample
        header = struct.pack(">IBBBBIIII", HYBRID_MAGIC, 1, 0, 10, slot, cls.sequence, 0, 0, cls.sequence)
        sock.sendto(header + payload, HOST)


class Host:
    def __init__(self, exe, show):
        runs = ROOT / "build/runs"
        before = set(runs.glob("*")) if runs.exists() else set()
        command = [sys.executable, str(ROOT / "tools/run_game.py"), "mp_lobby_host", "--no-build", "--set", "timeout=240"]
        if exe:
            command += ["--exe", exe]
        if show:
            command.append("--show")
            placement = mp_test.stacked_windows().get("host")
            if placement:
                command += ["--set", f"env.CRASH_RESTART_WINDOW={placement}", "--set", "env.SDL_VIDEO_DRIVER=x11"]
        self.process = subprocess.Popen(command, cwd=ROOT, stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT,
                                        start_new_session=True)
        deadline = time.monotonic() + 30
        self.log = None
        while time.monotonic() < deadline and not self.log:
            for folder in set(runs.glob("*mp_lobby_host*")) - before:
                if (folder / "run.log").exists():
                    self.log = folder / "run.log"
            time.sleep(0.2)
        if not self.log:
            raise SystemExit("the host did not start")

    def close(self):
        """Ends run_game.py and the game it started (its own process group)."""
        if self.process.poll() is None:
            if os.name == "nt":
                subprocess.run(["taskkill", "/T", "/F", "/PID", str(self.process.pid)], capture_output=True)
            else:
                os.killpg(self.process.pid, signal.SIGTERM)
            self.process.wait(10)

    def lines(self):
        return self.log.read_text(encoding="utf-8", errors="replace").splitlines()

    def wait(self, pattern, seconds):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline and self.process.poll() is None:
            if any(re.search(pattern, line) for line in self.lines()):
                return
            time.sleep(0.5)
        raise SystemExit(f"the host never logged /{pattern}/ (log: {self.log})")


def stats(lines):
    """(pad packets per second, buttons) of the host's five-second stats lines."""
    found = (re.search(r"client pad ([\d.]+) packets/s, buttons ([0-9A-F]{4})", line) for line in lines)
    return [(float(m.group(1)), int(m.group(2), 16)) for m in found if m]


def attack(host, sock, seconds, **pad):
    """Sends the pad for `seconds`; returns the stats lines that cover only that time."""
    start = len(host.lines())
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        Pad.send(sock, **pad)
        time.sleep(1 / 30)
    return stats(host.lines()[start:])[1:]  # the first one began before


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--exe")
    parser.add_argument("--show", action="store_true", help="open the host's window (default: offscreen, Linux)")
    args = parser.parse_args()

    failed = []
    host = Host(args.exe, args.show)
    players = []
    try:
        host.wait(r"\[lobby\] hosting on", 90)
        players = [Player("UNO", 0x11111111), Player("DOS", 0x22222222)]
        host.wait(r"\[lobby\] level .* started with 3 player", 150)
        host.wait(r"client pad", 90)
        if any(player.slot is None for player in players):
            raise SystemExit(f"the made-up players did not get in (denied: {[p.denied for p in players]})")
        # The host's stats line shows the buttons of player 2 (slot 1) only: that one is `one`.
        one, two = sorted(players, key=lambda player: player.slot)

        seen = [roster_tokens(body) for body in one.rosters]
        if not seen:
            failed.append("no roster arrived")
        elif any(two.token in tokens.values() for tokens in seen):
            failed.append("a player was told another player's token")
        elif seen[-1].get(one.slot) != one.token:
            failed.append("a player was not told its own token")

        stranger = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        for label, pad in (("another port", dict(slot=one.slot, buttons=0x0100)),
                           ("another port, header of another slot", dict(slot=two.slot, buttons=0x0100, bundle_slot=one.slot))):
            got = attack(host, stranger, 16, **pad)
            if not got:
                failed.append(f"no stats while sending from {label}")
            elif any(rate > 0 or buttons == 0x0100 for rate, buttons in got):
                failed.append(f"a pad from {label} was accepted: {got}")

        got = attack(host, one.sock, 16, slot=one.slot, buttons=0x0200)
        if not any(buttons == 0x0200 for _, buttons in got):
            failed.append(f"the player's own pad was not accepted: {got}")
    finally:
        for player in players:
            player.stop.set()
        host.close()

    for message in failed:
        print("FAIL:", message)
    print("security: " + ("FAIL" if failed else "ok") + f" (host log: {host.log})")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
