# Contributing to CrashOTT Recomp

## 1. Set up from your own dump

You need your own legally obtained copy of Crash of the Titans for Xbox 360 (`default.xex`, `default.rcf`,
...). Nothing from the game is in this repository, and nothing from it may ever be added.

1. You need Git and any Python 3.11+ only to get started; the compilers come in a portable folder.
2. Clone your fork (or the repo, if you are a collaborator), fetch the portable toolchain once (llvm-mingw,
   CMake, Ninja and an embeddable Python with numpy and Pillow, pinned by SHA-256, into `toolchain\`;
   ~300 MB of downloads) and run the installer with its Python:
   ```bat
   git clone https://github.com/greencalxtal/crashott-recomp CrashOTTRecomp
   cd CrashOTTRecomp
   python tools\toolchain.py fetch
   toolchain\python\python.exe tools\setup.py --game <your game folder>
   ```
   It clones XenonRecomp at the pinned commit and applies `patches/XenonRecomp.patch`, downloads FFmpeg /
   DLSS / FSR from their official sources (checked by SHA-256), copies `default.xex` into `private\`,
   recompiles the game code into `generated\ppc`, builds and makes `dist\`. Your game folder is only read.
3. Enable the repository's pre-commit hook once (it refuses game-derived files):
   ```bat
   git config core.hooksPath .githooks
   ```
   Write everything in English (code, comments, docs, commits, pull requests). Only game localization uses
   other languages. The hook and CI run `tools/check_language.py`.
4. Machine-specific settings (your game folder, or `[build] toolchain = "msvc"` to build with Visual Studio
   2022+ and LLVM `clang-cl` instead of `toolchain\`) go in `config/local.toml` (gitignored); see
   `tools/buildenv.py`. Changes must build with the bundled toolchain (llvm-mingw); keep MSVC-only
   constructs (`__try` / `__except`, MSVC-only headers or libraries) out of the code.

`--game` also takes the `.iso` of the disc: its files are extracted next to it first.

Read `docs/internals/` before changing an area.

## Building

Same commands on Windows and Linux, from the repository root:

```bash
python tools/build.py check                 # what is there and what is missing
python tools/build.py game <game folder>    # compiles the game into dist/ (your own copy)
python tools/build.py package [TAG]         # the installer: release/<TAG>/ (no game file needed)
python tools/build.py test                  # boot test on dist/ (after game)
python -m unittest discover -s tests/unit   # what can be tested without the game (GitHub runs it too)
```

`package` packs the working tree, uncommitted changes included. Windows gives `CrashSetup-<TAG>.exe`, Linux gives
`CrashSetup-<TAG>-x86_64.AppImage`. The official builds (`v*` tags) run in GitHub Actions
(`.github/workflows/appimage.yml`). macOS is not supported yet.

## 2. Branches and pull requests

- Never push to `main` (the one exception is the release commit below). Create a branch per change: `git switch -c fix/menu-mouse-hover`.
- Keep commits focused. Message: a short imperative summary line, a blank line, then what changed, why, and
  how it was verified (which test profiles). If an AI assistant co-wrote it, end with its
  `Co-Authored-By:` line.
- One topic per pull request, and keep it small: if a change needs a second topic or grows past one review sitting,
  split it into another pull request.
- Every user-visible change gets a line under `Unreleased` in [CHANGELOG.md](CHANGELOG.md) (Added, Changed or Fixed).
- Update the docs in the same change: the matching `docs/internals/` file for new addresses, hooks or traps.
- Push your branch and open a pull request against `main`. The repo owner reviews and merges; releases and
  tags are made only by the owner.

### Releases (owner only)

No release branch or pull request:

1. Run the release tests (section 3).
2. In `CHANGELOG.md`, move the `Unreleased` lines under a new `## [vX.Y.Z] - YYYY-MM-DD` heading and update the
   links at the bottom.
3. Commit that on `main`, push and wait for CI to pass.
4. Tag it: `git tag -a vX.Y.Z -m "CrashOTT Recomp vX.Y.Z" && git push origin vX.Y.Z`.
5. GitHub builds both installers into a draft release. Write the notes and publish it.

## 3. Test before opening a PR

Run the smallest test that covers your change. `python tools/test_plan.py` reads your changes (against `HEAD`,
or `--base main` for the whole branch, plus untracked files) and prints the level and the commands. It only
prints. The matrix, the highest matching row wins for a change set:

| Changed | Required |
|---|---|
| `*.md`, `docs/`, `.claude/`, `.github` templates, comment-only edits | none (comments in C++ still need a build) |
| `tools/mp_*.py`, `tools/objective_compare.py`, `tools/tests/` | unit: `python -m unittest discover -s tools/tests -p "test_*.py"` and `python -m unittest discover -s tests/unit` |
| `tests/online/X.mpt` | that scenario only: `python tools/mp_test.py X` |
| `launcher/`, packaging tools | unit (above); CI builds the installer on every push |
| `tools/run_game.py`, `config/run.toml` | `boot` + the touched profile |
| `runtime/` outside online | `boot` + the profile for that area |
| `runtime/gpu/window_sdl.cpp`, `runtime/gpu/rhi_vulkan.cpp` | `boot` offscreen and once with `--show` |
| `runtime/online/`, timing code in `runtime/kernel` or `runtime/cpu` | `python tools/mp_test.py quick` |
| `mp_proto`, `mp_net`, `mp_channel`, `mp_events` | quick while iterating; `python tools/mp_test.py full` once, when the round closes |
| `mp_lobby`, `mp_nat` | quick + `level_end_lobby` + `python tests/online/security.py` |
| release | `full` + `levels_chain` + `level_end` + `play` (`python tools/test_plan.py --release`) |

```bash
python tools/run_game.py --list                   # the profiles
python tools/run_game.py boot                     # boot path, kernel, intro videos
python tools/run_game.py menu                     # menus / menu music
python tools/run_game.py direct_level              # anything in a level
```

- The game tests need your built game (`python tools/build.py game <game folder>`).
- Tests run offscreen by default: no window, no audio, no real gamepad, so the PC stays usable. Add `--show` to
  watch a run (`run_game.py` and `mp_test.py`).
- Avoid `--all` on `run_game.py`: 54 profiles, about 49 minutes of timeouts at most (profiles overlap). Run it only
  before a release, when asked.
- Tests run on a copy of `tests\userdata_base`, never on your real saves.
- Close other game instances first for anything timing-sensitive (benchmarks, input scripts); a running
  `CrashOTTRecomp.exe` also blocks linking. Run one online test at a time.
- New tests: copy a profile in `config/run.toml`, use `boot = "..."` and event anchors
  (`["@gameplay_ready"]`) instead of wall-clock button times, and add `expect` checks.
- List the tests you ran and their result (`build\runs\...\result.json`) in the PR description.

## 4. No game-derived files in commits

Never commit: `default.xex`, `image.bin`, `.rcf` / `.bik` / `.rsd` / `.p3d` / `.xma` files, `private/`,
`generated/`, `dist/`, `build/`, `release/`, extracted assets or textures, decompiled scripts, shader caches,
texture dumps, subtitle transcripts, game screenshots outside the few in `docs/screenshots/`, or built
`.exe` / `.dll` files. The `.gitignore` covers these; `tools/check_game_files.py` checks the staged files
(pre-commit hook) and a GitHub Action checks every pull request. Mods and translations are fine when they
contain only your own work (e.g. the PT-BR pack stores translations by text hash, with no game text).

## 5. Reporting bugs

Open an issue with the **Bug report** template and include:
- version (release tag or commit), Windows version, CPU / GPU, controller(s);
- what you did and what happened (the level / menu, steps to reproduce);
- the log: the game writes it to the console, so reproduce the bug with
  `CrashOTTRecomp.exe > crash_log.txt 2>&1` from a command prompt in `dist\` (test runs already have it in
  `build\runs\<run>\run.log`);
- for crashes, the `[crash]` / `[fatal]` block of the log;
- the **window title** (`... | run <folder> | session <id> | PID n`) or the `game: PID ...` line, so the
  instance can be matched to its log;
- your `settings.toml` options that differ from the defaults (or the whole file).

Never attach game files or save files containing game data you don't own.
