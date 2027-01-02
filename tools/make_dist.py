"""Assembles dist\\, the folder to play from: the exe and its DLLs together with mods\\, userdata\\,
languages\\, the optional data derived from your game and a game\\ folder for the dump.

    python tools/make_dist.py                         # updates dist\\ from build\\CrashOTTRecomp.exe
    python tools/make_dist.py --game D:\\Games\\Crash   # also tells the game where your dump is
    python tools/make_dist.py --no-remaster           # without the HD AI Remaster data
    cmake --build build --target dist                 # the same, after building

dist\\
    CrashLauncher.exe               the launcher: the options with the game's look, then PLAY
    CrashOTTRecomp.exe                 the game (our code + the recompiled code)
    *.dll                           FFmpeg (LGPL), NVIDIA DLSS, AMD FidelityFX (licenses in licenses\\)
    game\\                           your game dump (default.xex, default.rcf...), or [paths] game in
                                    userdata\\settings.toml (--game; the exe also asks on the first run)
    mods\\                           mods (kept as they are)
    userdata\\                       saves, settings.toml, shader cache (kept as they are)
    languages\\                      language packs (PT-BR), copied from the project
    data\\                           optional, derived from YOUR game, never share: subtitles\\english.txt,
                                    symbols\\functions.csv, remaster_full\\ (HD AI Remaster, hard links)
    licenses\\                       third-party licenses
    README.txt

Updated on every run: the exe, the DLLs, languages\\, data\\, licenses\\ and README.txt. Never touched:
game\\, mods\\ and userdata\\ (only created when missing). Fails if dist\\CrashOTTRecomp.exe is running.

--installed (the single-file installer, through setup.py --play-dir): the play folder is the install
folder and holds only what the player uses; the rest goes to its CrashOTTRecomp\\ subfolder, which is
also the project the game was built from (the runtime finds languages\\ and data\\ there, paths.h):

    <install>\\                          "Crash of the Titans Definitive Edition"
        CrashLauncher.exe, CrashOTTDE.exe (the game: build\\CrashOTTRecomp.exe renamed), *.dll
        game\\ (the dump, always copied), userdata\\, mods\\
        CrashOTTRecomp\\                    languages\\, data\\, licenses\\ + the project (toolchain\\, build\\...)
No README.txt files there.

On Linux the same, with CrashOTT Recomp / CrashOTTDE and CrashLauncher (no .exe) and the .so files the build
put next to the exe (FFmpeg, DXC, SDL3; the exes find them with their $ORIGIN rpath) instead of the DLLs.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PRIVATE = ROOT / "private"
WINDOWS = sys.platform == "win32"
EXE = ".exe" if WINDOWS else ""

LICENSES = {
    "CrashOTTRecomp_LICENSE.txt": ROOT / "LICENSE",
    "THIRD_PARTY_NOTICES.md": ROOT / "THIRD_PARTY_NOTICES.md",
    "ffmpeg_LICENSE.txt": ROOT / "thirdparty" / "ffmpeg" / "LICENSE.txt",
    "ffmpeg_README.md": ROOT / "thirdparty" / "ffmpeg" / "README.md",
    "dlss_LICENSE.txt": ROOT / "thirdparty" / "dlss" / "LICENSE.txt",
    "fsr_license.md": ROOT / "thirdparty" / "fsr" / "license.md",
    "dxc_LICENSE-MS.txt": ROOT / "thirdparty" / "dxc" / "bin" / "LICENSE-MS.txt",
    "dxc_LICENSE-LLVM.txt": ROOT / "thirdparty" / "dxc" / "bin" / "LICENSE-LLVM.txt",
    "smaa_LICENSE.txt": ROOT / "thirdparty" / "smaa" / "LICENSE.txt",
    "imgui_LICENSE.txt": ROOT / "thirdparty" / "imgui" / "LICENSE.txt",
    "sdl3_copyright.txt": ROOT / "thirdparty" / "sdl3" / "copyright",
    "freetype_LICENSE.txt": ROOT / "thirdparty" / "freetype" / "LICENSE.TXT",
    "freetype_FTL.txt": ROOT / "thirdparty" / "freetype" / "FTL.TXT",
}
# HD AI Remaster: the mod folders the runtime looks for under data\ (runtime/settings/hd_remaster.cpp),
# and the parts of them it reads.
REMASTERS = ["remaster_full/mods/remaster_full", "remaster_l1/mods_final/remaster_l1_final"]
REMASTER_PARTS = ["rcf", "hd_textures"]

README = """CrashOTT Recomp - Crash of the Titans (Xbox 360) recompiled for Windows
===================================================================

To play: CrashLauncher.exe (the options, with the game's look, then PLAY) or CrashOTTRecomp.exe directly.

Folders
  game\\       your game (default.xex, default.rcf, english.rcf, sound1.rcf...). If the game is in
              another folder, that goes in userdata\\settings.toml ([paths] game); the first time
              without a game, CrashOTT Recomp asks where it is.
  mods\\       mods (one per folder; see the project's README, "Mods").
  userdata\\   your saves, settings.toml (the SETTINGS screen's options) and the shader cache.
  languages\\  language packs (Brazilian Portuguese).
  data\\       optional, generated from YOUR game: subtitle text, function names for crash reports,
              HD AI Remaster. Without this folder the game runs the same, without those extras.
  licenses\\   licenses of FFmpeg, DLSS, FidelityFX, SMAA and Dear ImGui.

Sharing
  This folder is your installation: don't publish it. CrashOTTRecomp.exe holds the game's recompiled code
  and game\\ is the game itself. For someone else to play, send them the project's link
  (https://github.com/greencalxtal/crashott-recomp): the installer builds everything from their copy.
  The subtitles and HD AI Remaster in data\\ come from the project's releases; mods made from the
  game's files are derived content.

Command line options (normally not needed): --game, --mods, --userdata, --languages, --data <folder>.
In-game keys: F1 overlay, F12 screenshot, Alt+Enter full screen.
"""

GAME_README = """Put your Crash of the Titans (Xbox 360) files here: default.xex, default.rcf,
english.rcf, sound1.rcf, sound2.rcf, shaders\\... (the whole game folder).

If the game is in another folder there is no need to copy it: CrashOTT Recomp uses [paths] game from
userdata\\settings.toml (or asks for the folder the first time). The game files are never changed.
"""

MODS_README = """CrashOTT Recomp mods: one folder per mod (mods\\<name>\\...). load_order.txt (optional) sets the order.
See "Mods" in the project's README. Mods made from the game's files are for your own use only.
"""


README_LINUX = """CrashOTT Recomp - Crash of the Titans (Xbox 360) recompiled for Linux
=================================================================

To play: ./CrashLauncher (the options, with the game's look, then PLAY) or ./CrashOTTRecomp directly.
On the Steam Deck, add CrashLauncher to Steam as a non-Steam game.

Folders
  game/       your game (default.xex, default.rcf, english.rcf, sound1.rcf...). If the game is in
              another folder, that goes in userdata/settings.toml ([paths] game).
  mods/       mods (one per folder; see the project's README, "Mods").
  userdata/   your saves, settings.toml (the SETTINGS screen's options) and the shader cache.
  languages/  language packs (Brazilian Portuguese).
  data/       optional, generated from YOUR game (subtitles, function names, HD AI Remaster).
  licenses/   licenses of FFmpeg, DXC, SDL, FreeType, SMAA and Dear ImGui.

Sharing
  This folder is your installation: don't publish it. CrashOTT Recomp holds the game's recompiled code
  and game/ is the game itself. For someone else to play, send them the project's link
  (https://github.com/greencalxtal/crashott-recomp): the installer builds everything from their copy.

In-game keys: F1 overlay, F12 screenshot, Alt+Enter full screen.
"""

# The game's exe in the installed layout (--installed).
INSTALLED_EXE = "CrashOTTDE" + EXE


def running(exe):
    """Whether a process is running from `exe` (PowerShell Get-Process gives the image paths; /proc on Linux)."""
    if not WINDOWS:
        target = str(exe.resolve())
        for proc in Path("/proc").glob("[0-9]*"):
            try:
                if os.readlink(proc / "exe") == target:
                    return True
            except OSError:
                pass
        return False
    try:
        out = subprocess.run(["powershell", "-NoProfile", "-Command",
                              "Get-Process CrashOTTRecomp, CrashOTTDE -ErrorAction SilentlyContinue | ForEach-Object { $_.Path }"],
                             capture_output=True, text=True, timeout=30).stdout
    except (OSError, subprocess.TimeoutExpired):
        return False
    target = os.path.normcase(str(exe.resolve()))
    return any(os.path.normcase(line.strip()) == target for line in out.splitlines() if line.strip())


def copy_if_newer(source, target):
    if target.exists() and target.stat().st_size == source.stat().st_size and target.stat().st_mtime >= source.stat().st_mtime:
        return False
    target.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(source, target)
    return True


def mirror(source, target, link=False):
    """Makes `target` hold exactly the files of `source` (hard links when `link`, else copies)."""
    count = 0
    wanted = set()
    for file in source.rglob("*"):
        if not file.is_file():
            continue
        rel = file.relative_to(source)
        wanted.add(rel)
        dest = target / rel
        if link:
            if dest.exists() and os.path.samefile(dest, file):
                continue
            dest.parent.mkdir(parents=True, exist_ok=True)
            if dest.exists():
                dest.unlink()
            try:
                os.link(file, dest)
            except OSError:
                shutil.copy2(file, dest)
            count += 1
        elif copy_if_newer(file, dest):
            count += 1
    if target.is_dir():
        for file in sorted(target.rglob("*"), reverse=True):
            rel = file.relative_to(target)
            if file.is_file() and rel not in wanted:
                file.unlink()
            elif file.is_dir() and not any(file.iterdir()):
                file.rmdir()
    return count


def set_game_folder(userdata, game):
    """Writes [paths] game into userdata\\settings.toml (the runtime keeps it when it rewrites the file)."""
    settings = userdata / "settings.toml"
    line = f'game = "{game.resolve().as_posix()}"   # game folder (default.xex, default.rcf); without this line: the game\\ folder next to the exe\n'
    text = settings.read_bytes().decode("utf-8") if settings.exists() else ""
    lines = text.splitlines(keepends=True)
    out, section, done = [], "", False
    for raw in lines:
        stripped = raw.strip()
        if stripped.startswith("["):
            if section == "paths" and not done:
                out.append(line)
                done = True
            section = stripped[1:stripped.find("]")].strip().lower()
        elif section == "paths" and stripped.split("=", 1)[0].strip().lower() == "game":
            if not done:
                out.append(line)
                done = True
            continue
        out.append(raw)
    if section == "paths" and not done:
        out.append(line)
        done = True
    if not done:
        # A new [paths] table at the top, after the header comments.
        head = 0
        while head < len(out) and (out[head].startswith("#") or not out[head].strip()):
            head += 1
        out[head:head] = ["[paths]\n", line, "\n"]
    settings.write_bytes("".join(out).encode("utf-8"))  # LF, like the runtime writes it


def main():
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    parser = argparse.ArgumentParser(description="Assembles dist\\ (the game, ready to play) from the build.")
    parser.add_argument("--exe", default=str(ROOT / "build" / ("CrashOTTRecomp" + EXE)), help="the built CrashOTTRecomp.exe (default: build\\CrashOTTRecomp.exe)")
    parser.add_argument("--out", default=str(ROOT / "dist"), help="output folder (default: dist)")
    parser.add_argument("--game", help="your game folder: written to [paths] game in dist's userdata\\settings.toml")
    parser.add_argument("--no-remaster", action="store_true", help="leave the HD AI Remaster out of data\\")
    parser.add_argument("--no-data", action="store_true", help="no data\\ (subtitles, symbols, remaster)")
    parser.add_argument("--installed", action="store_true",
                        help="the installer's layout: only what the player uses in --out, the rest in --out\\CrashOTTRecomp")
    args = parser.parse_args()

    exe = Path(args.exe).resolve()
    out = Path(args.out).resolve()
    support = out / "CrashOTTRecomp" if args.installed else out  # languages\, data\, licenses\
    game_exe = out / (INSTALLED_EXE if args.installed else "CrashOTTRecomp" + EXE)
    if not exe.is_file():
        raise SystemExit(f"{exe} not found: build first (cmake --build build)")
    if running(game_exe):
        raise SystemExit(f"{game_exe} is running: close the game and run again")
    out.mkdir(parents=True, exist_ok=True)

    launcher = exe.parent / "CrashLauncher.exe"
    if WINDOWS:
        files = [exe, *([launcher] if launcher.is_file() else []), *sorted(exe.parent.glob("*.dll"))]
        if not launcher.is_file():
            print(f"warning: {launcher} does not exist (cmake --build build --target CrashLauncher)")
    else:
        launcher = exe.parent / "CrashLauncher"
        # SDL3 comes from thirdparty/sdl3 (setup.py) when the build didn't put its own copy next to the exe.
        sdl3 = ROOT / "thirdparty" / "sdl3" / "lib" / "libSDL3.so.0"
        libs = {f.name: f for f in exe.parent.glob("*.so*") if f.is_file()}
        if "libSDL3.so.0" not in libs and sdl3.is_file():
            libs["libSDL3.so.0"] = sdl3
        files = [exe, *([launcher] if launcher.is_file() else []), *(libs[name] for name in sorted(libs))]
        if not launcher.is_file():
            print(f"warning: {launcher} does not exist (cmake --build build --target CrashLauncher)")
    changed = [f.name for f in files if copy_if_newer(f, game_exe if f == exe else out / f.name)]
    print(f"exe and DLLs: {', '.join(changed) if changed else 'up to date'}")
    if (support / "languages").resolve() != (ROOT / "languages").resolve():
        print(f"languages\\: {mirror(ROOT / 'languages', support / 'languages')} file(s) updated")

    for folder, text in (("game", GAME_README), ("mods", MODS_README)):
        (out / folder).mkdir(exist_ok=True)
        if not args.installed and not any((out / folder).iterdir()):
            (out / folder / "README.txt").write_text(text, encoding="utf-8")
    (out / "userdata").mkdir(exist_ok=True)

    data = support / "data"
    if args.no_data:
        print("data\\: not included (--no-data)")
    else:
        files = {"subtitles/english.txt": PRIVATE / "subtitles" / "english.txt",
                 "symbols/functions.csv": PRIVATE / "symbols" / "functions.csv"}
        for rel, source in files.items():
            if source.is_file():
                copy_if_newer(source, data / rel)
            else:
                print(f"data\\{rel}: {source} does not exist (optional)")
        # Only the remaster the runtime would pick (the whole game before level 1).
        remaster = None if args.no_remaster else next((r for r in REMASTERS if (PRIVATE / r / "rcf").is_dir() or (PRIVATE / r / "hd_textures").is_dir()), None)
        for r in REMASTERS:
            top = data / r.split("/")[0]
            if r != remaster and top.exists():
                shutil.rmtree(top)
        if remaster:
            linked = sum(mirror(PRIVATE / r / part, data / remaster / part, link=True) for r in [remaster] for part in REMASTER_PARTS if (PRIVATE / r / part).is_dir())
            print(f"data\\{remaster.split('/')[0]}: HD AI Remaster ({linked} file(s) hard linked, no copy)")
        print("data\\: subtitles, symbols" + (", HD AI Remaster" if remaster else ""))

    licenses = support / "licenses"
    for name, source in LICENSES.items():
        if source.is_file():
            copy_if_newer(source, licenses / name)
    if not args.installed:
        (out / "README.txt").write_text(README if WINDOWS else README_LINUX, encoding="utf-8")

    if args.game:
        game = Path(args.game)
        if not ((game / "default.xex").is_file() and (game / "default.rcf").is_file()):
            raise SystemExit(f"{game} has no default.xex and default.rcf")
        set_game_folder(out / "userdata", game)
        print(f"game: {game} (userdata\\settings.toml, [paths] game)")
    print(f"done: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
