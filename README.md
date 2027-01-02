<div align="center">

# CrashOTT Recomp

### Crash of the Titans, native on PC

The Xbox 360 game, statically recompiled for Windows and Linux.<br>
Built from your own copy, on your own computer.

[![Release](https://img.shields.io/github/v/release/greencalxtal/crashott-recomp?include_prereleases&label=release&color=f28c00)](https://github.com/greencalxtal/crashott-recomp/releases)
![Platforms](https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-2b6cb0)
[![License](https://img.shields.io/badge/license-MIT-3da639)](LICENSE)

[**Download**](https://github.com/greencalxtal/crashott-recomp/releases) ·
[Features](#features) ·
[Install](#install) ·
[Playing](#playing) ·
[Roadmap](ROADMAP.md) ·
[Credits](#credits)

<img src="docs/screenshots/title.jpg" alt="Title screen of Crash of the Titans, Definitive Edition" width="820">

</div>

> [!IMPORTANT]
> **No game files are included.** You need your own legally obtained copy of the Xbox 360 game.

> [!NOTE]
> CrashOTT Recomp is a work in progress. It is a recompilation, so you may run into bugs;
> [reports](https://github.com/greencalxtal/crashott-recomp/issues) are very welcome.

## Standing on their shoulders

The project was started, under the name CrashRecomp, by **[VitoMiguelF](https://github.com/VitoMiguelF)**, with contributions from
**[PedroMiguelF1](https://github.com/PedroMiguelF1)**, as
[crashott-pc](https://github.com/VitoMiguelF/crashott-pc). They did the heavy lifting: the recompilation, the
runtime that stands in for the console, the Vulkan renderer, the Definitive Edition extras and the installer.

This repository is an independent continuation of their work, which is now archived. The goal is simply to keep
it alive and keep improving it. If you enjoy the game here, the credit starts with them.

## How it works

The game's PowerPC code is translated ahead of time into C++ with
[XenonRecomp](https://github.com/hedge-dev/XenonRecomp) and compiled for your PC. A runtime replaces the console:
graphics, audio, input, files and saves. It is a native program, not an emulator.

## Features

| Feature | What you get |
|---|---|
| **Smooth and sharp** | 30, 60, 120 fps or unlimited, up to 4K. DLSS (NVIDIA RTX), FSR 3.1 (Windows), FXAA and SMAA |
| **Any screen** | 16:9, 16:10, 21:9 and 32:9, showing more of the world instead of stretching it |
| **Play your way** | Keyboard and mouse, Xbox and PlayStation controllers, local co-op. Xbox, PlayStation, Nintendo Switch or keyboard button icons |
| **Online co-op** (beta) | Play the story together from two computers |
| **Definitive Edition** | Lighting remaster, optional HD AI Remaster textures and models, skippable cutscenes |
| **Comfort** | Launcher, in-game settings screen, optional subtitles, Brazilian Portuguese translation |
| **For tinkerers** | Mods, asset export, achievements, cheat menu and developer console |

## Screenshots

**Ultrawide:** the same moment at 16:9 and at 21:9.

![The same scene at 16:9 and 21:9](docs/screenshots/ultrawide.jpg)

**HD AI Remaster:** off and on.

![A cutscene with the HD AI Remaster off and on](docs/screenshots/hd_ai_remaster.jpg)

**Lighting remaster:** before and after (F8 switches it while you play).

![A level with the original and the remastered lighting](docs/screenshots/lighting.jpg)

| Settings in the game | Launcher |
|---|---|
| ![Settings screen](docs/screenshots/settings.jpg) | ![Launcher](docs/screenshots/launcher.jpg) |

## Install

**You need:**

- Windows 10/11 x64, or x86-64 Linux with glibc 2.38 or newer (Ubuntu 24.04, Fedora 39, Arch, SteamOS 3.8)
- A GPU with Vulkan 1.3
- Your game as an `.iso`, or as the folder with its files (`default.xex`, `default.rcf`, `english.rcf`,
  `sound1.rcf`, `sound2.rcf`, `shaders/`). Only the retail `default.xex` is supported
- About 4.3 GB of free space, plus 3.2 GB if the installer has to extract an `.iso`

**Then:**

1. Download the installer from the [releases](https://github.com/greencalxtal/crashott-recomp/releases).

   | System | File |
   |---|---|
   | Windows | `CrashSetup-<version>.exe` |
   | Linux | `CrashSetup-<version>-x86_64.AppImage` |

2. Run it and point it at your game. The installer carries the compiler and libraries and builds the game for
   you. Only the optional subtitles and HD AI Remaster are downloaded.
3. Start `CrashLauncher` and play.

<details>
<summary><b>Build from source</b></summary>

<br>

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

</details>

## Playing

The defaults stay close to the console (1280x720, extras off), except the frame rate, which is 60 fps (the
console ran at 30). The frame rate and the rest are in **Options** and in the launcher.

| Key | Action |
|---|---|
| F1 | Performance overlay |
| F8 | Lighting remaster on/off |
| F12 | Screenshot |
| Alt+Enter | Fullscreen |
| F10 | Developer console (enable it in DEFINITIVE EDITION first) |

**Cheat menu:** pause, hold RT and press Y Y X X (keyboard: hold Shift, press Tab Tab Backspace Backspace).
Unlocks are saved in your game.

### Online co-op (beta)

Both computers need the same version.

1. Host: **MULTIPLAYER > HOST GAME**, then share the code shown in the lobby.
2. Friend: **MULTIPLAYER > FIND GAME**, then **SERVER LIST** on the same network or **ENTER CODE** otherwise.

The host uses UDP port 47810. The game tries to open it with UPnP; if that fails, forward it on the router or use
a VPN. It is still being worked on, so expect rough edges.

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
- **On Linux:** FSR 3.1 is not available yet (DLSS works with NVIDIA's driver), and the launcher's UPDATE button
  is Windows only.

## Contributing

Bug reports, testing and pull requests are welcome.

- [ROADMAP.md](ROADMAP.md): what is planned
- [CONTRIBUTING.md](CONTRIBUTING.md): building, tests, pull requests
- [docs/internals/](docs/internals/README.md): how each part works
- [docs/dev_features.md](docs/dev_features.md): developer console and cheats

## Credits

- **[VitoMiguelF](https://github.com/VitoMiguelF)**: creator of the original port,
  [crashott-pc](https://github.com/VitoMiguelF/crashott-pc).
- **[PedroMiguelF1](https://github.com/PedroMiguelF1)**: contributor to the original port, including colour
  subtitles, skin challenges and controller mapping.
- **[XenonRecomp](https://github.com/hedge-dev/XenonRecomp)** by hedge-dev (MIT), which makes the recompilation
  possible.
- The authors of the third-party libraries and tools: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- The subtitles and HD AI Remaster are fan-made downloads from the original project, kept out of git so they can be
  removed on request.

The original and this continuation are written with Claude Code, and released under the [MIT license](LICENSE).

---

<div align="center">
<sub>Crash of the Titans is © Activision / Radical Entertainment. This is an unofficial fan project, not affiliated
with or endorsed by them.</sub>
</div>
