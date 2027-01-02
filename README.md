# CrashRecomp: Crash of the Titans on PC

A native port of **Crash of the Titans** (Xbox 360) for Windows and Linux. The game's PowerPC code is statically
recompiled with [XenonRecomp](https://github.com/hedge-dev/XenonRecomp), and a runtime replaces the console
(graphics, audio, input, files, saves).

This is an independent continuation of [VitoMiguelF/crashott-pc](https://github.com/VitoMiguelF/crashott-pc), which
is archived. Report problems [here](https://github.com/greencalxtal/crashott-recomp/issues).

![Title screen](docs/screenshots/title.jpg)

**No game files are included.** You need your own legally obtained copy of the Xbox 360 game. The installer builds
everything from your copy on your PC. Crash of the Titans is © Activision / Radical Entertainment; this is an
unofficial fan project.

## Features

- 30, 60, 120 fps or unlimited, up to 4K, with 16:10, 21:9 and 32:9
- DLSS (NVIDIA RTX) and FSR 3.1 (Windows), FXAA and SMAA
- Keyboard and mouse, Xbox and PlayStation controllers, local co-op
- Xbox, PlayStation, Nintendo Switch or keyboard button icons
- A launcher and an in-game settings screen
- Optional subtitles, HD AI Remaster textures and models, and lighting remaster
- Skippable cutscenes, achievements, cheat menu and developer console
- Mods, and tools to export the game's sounds, textures and models
- Brazilian Portuguese translation

| Launcher | Lighting remaster (before / after) |
|---|---|
| ![Launcher](docs/screenshots/launcher.jpg) | ![Lighting](docs/screenshots/lighting.jpg) |

## Requirements

- Windows 10/11 x64, or x86-64 Linux with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39, Arch, SteamOS 3.8)
- A GPU with Vulkan 1.3
- Your game as an `.iso`, or as the folder with its files (`default.xex`, `default.rcf`, `english.rcf`,
  `sound1.rcf`, `sound2.rcf`, `shaders/`). Only the retail `default.xex` is supported.
- About 4.3 GB of free space, plus 3.2 GB if the installer has to extract an `.iso`

## Install

Download the installer from the [releases](https://github.com/greencalxtal/crashott-recomp/releases):
`CrashSetup-<version>.exe` on Windows (**not tested on Windows yet**, reports are welcome),
`CrashSetup-<version>-x86_64.AppImage` on Linux. It carries the compiler and libraries, asks for your game and builds it. Only the optional subtitles and HD AI Remaster are downloaded.

## Build from source

You need Git and Python 3.11 or newer. The compiler and the other tools are downloaded into the project.

```bash
git clone https://github.com/greencalxtal/crashott-recomp
```

```bash
cd crashott-recomp
```

```bash
python tools/build.py game "<your .iso or game folder>"
```

The result is in `dist/`. To make the installer: `python tools/build.py package`. See
[CONTRIBUTING.md](CONTRIBUTING.md) for the rest.

## Playing

Start `CrashLauncher`. The defaults match the console (1280x720, extras off), except the frame rate, which is 60 fps (the console ran at 30;
Options > video).

| Key | Action |
|---|---|
| F1 | Performance overlay |
| F8 | Lighting remaster on/off |
| F12 | Screenshot |
| Alt+Enter | Fullscreen |
| F10 | Developer console (enable it in DEFINITIVE EDITION first) |

**Cheat menu:** pause, hold RT and press Y Y X X (keyboard: hold Shift, press Tab Tab Backspace Backspace).
Unlocks are saved in your game.

## Saves

Saves are in `userdata/content`. Before the game overwrites or deletes one, a copy goes to
`userdata/save_backups/<slot>/<date>` (last 30 per slot). To restore one, close the game and copy the contents of that
`<date>` folder over `userdata/content/B13EBABEBABEBABE/565507E4/00000001`.

## Mods

Put each mod in `mods/<name>/`. A mod can replace `.rcf` entries, sounds and textures. To export the game's assets
from your own copy (about 18 GB), use the installer's **ASSETS FOR MODDING** option or:

```bash
python tools/assets.py all
```

Do not share files made from the game.

## Troubleshooting

In the launcher, **ADVANCED > SETUP > DIAGNOSTICS** copies what a bug report needs (your user name is removed and
nothing is sent). Paste it in the [issue](https://github.com/greencalxtal/crashott-recomp/issues).

- **Windows Security blocks `XenonRecomp.exe` (`Contebrew.A!ml`):** a false positive on a program compiled on your PC.
  Allow it in Protection history and run the installer again.
- **Black flicker:** set `gpu_safe_mode = "on"` under `[video]` in `userdata/settings.toml`.

## Linux notes

- FSR 3.1 is not available on Linux yet. DLSS works with NVIDIA's driver.
- The launcher's UPDATE button is Windows only.

## Documentation

- [ROADMAP.md](ROADMAP.md): what is planned
- [CONTRIBUTING.md](CONTRIBUTING.md): building, tests, pull requests
- [docs/internals/](docs/internals/README.md): how each part works
- [docs/dev_features.md](docs/dev_features.md): developer console and cheats

## Credits and licenses

- Original port by VitoMiguelF ([crashott-pc](https://github.com/VitoMiguelF/crashott-pc)). MIT
  ([LICENSE](LICENSE)). The original and this continuation are written with Claude Code.
- [XenonRecomp](https://github.com/hedge-dev/XenonRecomp) by hedge-dev (MIT).
- Third-party libraries and tools: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- The subtitles and HD AI Remaster are fan-made downloads from the original project, kept out of git so they can be
  removed on request.
