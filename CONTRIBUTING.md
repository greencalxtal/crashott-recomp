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

- Never push to `main`. Create a branch per change: `git switch -c fix/menu-mouse-hover`.
- Keep commits focused. Message: a short imperative summary line, a blank line, then what changed, why, and
  how it was verified (which test profiles). If an AI assistant co-wrote it, end with its
  `Co-Authored-By:` line.
- Update the docs in the same change: the matching `docs/internals/` file for new addresses, hooks or traps.
- Push your branch and open a pull request against `main`. The repo owner reviews and merges; releases and
  tags are made only by the owner.

## 3. Test before opening a PR

Run the profiles that exercise your change, not the whole suite:

```bat
python tools\run_game.py --list                   :: pick the relevant profiles
python tools\run_game.py fase_direta              :: e.g. anything in a level
python tools\run_game.py menu                     :: menus / menu music
python tools\run_game.py boot                     :: changes to the boot path, kernel, intro videos
```

- Avoid `--all` (about 10 minutes; profiles overlap). Run it only before a release, when asked.
- Tests run on a copy of `tests\userdata_base`, never on your real saves.
- Close other game instances first for anything timing-sensitive (benchmarks, input scripts); a running
  `CrashOTTRecomp.exe` also blocks linking.
- New tests: copy a profile in `config/run.toml`, use `boot = "..."` and event anchors
  (`["@gameplay_ready"]`) instead of wall-clock button times, and add `expect` checks.
- List the profiles you ran and their result (`build\runs\...\result.json`) in the PR description.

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
