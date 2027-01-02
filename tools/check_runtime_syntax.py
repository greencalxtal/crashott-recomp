#!/usr/bin/env python3
"""Syntax-check the runtime/ sources that CI can compile without the game.

The source selection is the one CMakeLists.txt makes for the host OS (Linux: *_posix.cpp and *_sdl.cpp;
Windows: *_win32.cpp; never xex_image/, dlss_module/ or *_android.cpp). Each source is compiled with
-fsyntax-only. A source whose first missing header is one the repository does not have (the recompiled
game in generated/, build output, or an SDK that the full build fetches) is reported as not covered, not
as a failure. Any other compile error fails the check. Standard library only.

    python tools/check_runtime_syntax.py

Linux compiles with $CXX (default c++). Windows compiles with llvm-mingw's clang++ from toolchain/.
"""

import concurrent.futures
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
WINDOWS = sys.platform == "win32"

INCLUDE_DIRS = [
    "runtime",
    "thirdparty/stb",
    "thirdparty/imgui",
    "thirdparty/imgui/backends",
    "thirdparty/vulkan/include",
    "thirdparty/dxc/include",
    "thirdparty/fsr/include",
]

# A missing header whose name contains one of these is not in the repository: not covered, not failed.
NOT_IN_REPO = (
    "ppc_config.h",        # generated/ppc: the recompiled game
    "ppc_context.h",       # generated/ppc, or tools/XenonRecomp (not tracked)
    "mp_skin_palettes.inc",  # build output (CMakeLists.txt, from the user's game data)
    "SDL3/",               # thirdparty/sdl3 (fetched for the full build)
    "vulkan/vulkan.h",     # Vulkan SDK headers (not tracked)
    "dxcapi.h",            # DXC headers (not tracked)
    "libav",               # FFmpeg headers (thirdparty/ffmpeg, not tracked)
    "ft2build.h",          # FreeType headers (not tracked)
)

# Sources that fail for a reason in the source itself. They are listed, so CI stays green, and each must be
# fixed in the source; the check fails once one of them compiles, so this list cannot go stale.
KNOWN_GAPS = {}

# GCC: "fatal error: x.h: No such file or directory". Clang (Windows): "fatal error: 'x.h' file not found".
MISSING = re.compile(r"fatal error: (?:'([^']+)' file not found|(\S+): No such file or directory)")


def compiler_command():
    if WINDOWS:
        clang = ROOT / "toolchain" / "llvm-mingw" / "bin" / "clang++.exe"
        if not clang.is_file():
            sys.exit(f"{clang} is missing: run python tools/toolchain.py fetch")
        command = [str(clang), "--target=x86_64-w64-mingw32", "-D_WIN32_WINNT=0x0A00", "-DWINVER=0x0A00"]
    else:
        command = [os.environ.get("CXX", "c++")]
    command += ["-std=gnu++20", "-mavx", "-fsyntax-only", "-DNOMINMAX", "-DWIN32_LEAN_AND_MEAN"]
    for directory in INCLUDE_DIRS:
        command += ["-I", str(ROOT / directory)]
    return command


def candidates():
    selected = []
    for path in sorted((ROOT / "runtime").rglob("*.cpp")):
        parts = path.relative_to(ROOT).parts
        if "xex_image" in parts or "dlss_module" in parts or path.name.endswith("_android.cpp"):
            continue
        if WINDOWS and (path.name.endswith("_posix.cpp") or path.name.endswith("_sdl.cpp")):
            continue
        if not WINDOWS and path.name.endswith("_win32.cpp"):
            continue
        selected.append(path)
    return selected


def check(command, path):
    """Return (status, detail): status is ok, not-covered, or fail."""
    done = subprocess.run(command + [str(path)], cwd=ROOT, capture_output=True, text=True, errors="replace")
    if done.returncode == 0:
        return "ok", ""
    output = done.stderr + done.stdout
    missing = MISSING.search(output)
    header = missing and (missing.group(1) or missing.group(2))
    if header and any(tag in header for tag in NOT_IN_REPO):
        return "not-covered", f"needs {header}"
    return "fail", "\n".join(output.strip().splitlines()[:12])


def main():
    sys.stdout.reconfigure(errors="replace")
    command = compiler_command()
    files = candidates()
    with concurrent.futures.ThreadPoolExecutor(max_workers=os.cpu_count() or 2) as pool:
        results = list(pool.map(lambda path: check(command, path), files))

    counts = {"ok": 0, "not-covered": 0, "fail": 0}
    for path, (status, detail) in zip(files, results):
        name = path.relative_to(ROOT).as_posix()
        if name in KNOWN_GAPS:
            if status == "ok":
                status, detail = "fail", "compiles now: remove it from KNOWN_GAPS in tools/check_runtime_syntax.py"
            else:
                status, detail = "not-covered", f"known gap: {KNOWN_GAPS[name]}"
        counts[status] += 1
        if status == "ok":
            print(f"ok           {name}")
        elif status == "not-covered":
            print(f"not covered  {name}  ({detail})")
        else:
            print(f"FAIL         {name}\n{detail}")

    stale = sorted(set(KNOWN_GAPS) - {p.relative_to(ROOT).as_posix() for p in files})
    for name in stale:
        print(f"FAIL         {name}: in KNOWN_GAPS but not a runtime source for this OS")
        counts["fail"] += 1

    print(f"\n{len(files)} sources: {counts['ok']} compiled, {counts['not-covered']} not covered, {counts['fail']} failed")
    return 1 if counts["fail"] else 0


if __name__ == "__main__":
    sys.exit(main())
