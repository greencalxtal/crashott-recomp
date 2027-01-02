#!/usr/bin/env python3
"""The Windows build under Proton, for tests on Linux only (never something to give a player).

Takes the game's own arguments, so it goes wherever a test takes an executable:

    python3 tools/mp_test.py quick --exe tools/proton_game.py                 # both games Windows
    python3 tools/mp_test.py quick --exe-host tools/proton_game.py            # Windows host, Linux client

The exe is build/win/CrashOTTRecomp.exe (CRASH_WINDOWS_EXE) and Proton the newest one Steam has (CRASH_PROTON,
its folder). The prefix is build/win/proton, shared by both games. Proton is not Windows: what passes here
still has to be tried on a real Windows PC.
"""
import os
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
STEAM = Path.home() / ".local" / "share" / "Steam"


def find_proton():
    given = os.environ.get("CRASH_PROTON")
    if given:
        return Path(given) / "proton"
    for pattern in ("compatibilitytools.d/GE-Proton*/proton", "steamapps/common/Proton [0-9]*/proton",
                    "steamapps/common/Proton*/proton"):
        found = sorted(STEAM.glob(pattern))
        if found:
            return found[-1]
    raise SystemExit("no Proton found in Steam: install one, or set CRASH_PROTON to its folder")


def main():
    exe = Path(os.environ.get("CRASH_WINDOWS_EXE") or ROOT / "build" / "win" / "CrashOTTRecomp.exe")
    if not exe.is_file():
        raise SystemExit(f"no Windows build at {exe}")
    proton = find_proton()
    prefix = ROOT / "build" / "win" / "proton"
    prefix.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, STEAM_COMPAT_DATA_PATH=str(prefix), STEAM_COMPAT_CLIENT_INSTALL_PATH=str(STEAM))
    os.execve(proton, [str(proton), "runinprefix", str(exe), *sys.argv[1:]], env)


if __name__ == "__main__":
    main()
