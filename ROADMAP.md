# Roadmap

What is planned, in order of priority. There are no dates. Issue numbers (#) are those of the
[original project](https://github.com/VitoMiguelF/crashott-pc/issues).

## v1.10.2: the handover

Done on the `v1.10.2` branch, not released yet:

- New project identity: links, updates and Android id.
- CI builds the installer and the launcher on Windows and Linux.
- Saves are copied before the game overwrites or deletes them, and an unwritable folder is reported (#19, #34, #44).
- DIAGNOSTICS button for bug reports.
- The installer takes the game's `.iso`.
- Repository in English.

Left:

- Merge into `main` and publish the release, with Windows marked as untested.
- Get reports from Windows players: nobody has built or run the game on Windows since the fork.

## v1.11: stability

- Crashes at the start of episode 1, in chapter 9 and at level 20 (#10, #4, #36): boot every level, and play the
  fights and the final cutscenes.
- Analog stick snapping to directions, unresponsive enemy AI, Uka Uka collecting no mojo (#40, #17): compare with
  the original game before changing anything.
- Update the test profiles that press DOWN three times to reach SETTINGS (`controles_tela`): since MULTIPLAYER
  joined the main menu that opens the credits.

## v1.12: graphics and performance

- Frame drops with some effects, mostly on Intel and AMD GPUs (#7).
- Shadow artefacts of the lighting remaster (#35) and HD AI Remaster problems (#30).
- FSR on Linux.

## v1.13: comfort

- Choose the audio output and disable hotkeys (#43).
- Skip cutscenes with one press (#29); the white Crash in single player (#28).
- Steam Deck testing and an updater for Linux.
- Community translations. A Russian dub (#9) could only be built from the player's own copy.

## Later

- **Launcher on SDL3 on Windows too**, as on Linux and Android, instead of Win32 + Direct3D 11: one window,
  drawing and input path, so testing on Linux covers most of what Windows shows. SDL3 would have to be linked
  into the installer. Waits for someone who can test it on Windows.
- **HD AI Remaster and subtitles** are derived from the game: replace the downloads with tools that generate them
  from the player's own copy.
- **Online:** real authentication (the password travels as a reusable hash), packet fuzzing and maybe a relay
  server (#37).
- **Rendering:** the [native GPU plan](docs/internals/native-gpu-plan.md), in parts.
- **Code:** game addresses in one place, more unit tests, compiler warnings and sanitizers.
- **Android** stays experimental: it needs Vulkan 1.3, which some Mali phones lack (#31).
- **PS Vita:** a feasibility study. Parked.

## Not planned

Mind over Mutant, the PSP minigames and macOS, until the above is stable.
