# Changelog

All notable changes to CrashOTT Recomp are listed here. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).
Release dates are the dates of the release tags (`git tag`). Online work is tracked in
[ROADMAP.md](ROADMAP.md#online-multiplayer) (status) and
[docs/internals/online-history.md](docs/internals/online-history.md) (what was done, by date).

## [Unreleased]

## [v1.11.0] - 2027-01-02

Pre-release. Online co-op is still experimental; what is open is in [ROADMAP.md](ROADMAP.md#online-multiplayer).

### Added

- Friendly fire option: players cannot damage each other or each other's titan.
- Button icons in a Nintendo Switch style.
- Online: one invite code with all the host's addresses; join by code or by IP.
- Online: the cyclic breakable of L1_E1 is synced between players.

### Changed

- Online screens are translated into the seven game languages (not yet proofread by native speakers).
- Repository, tool messages and test profile names are all in English.
- Renamed CrashRecomp to CrashOTT Recomp; existing installs are migrated.
- Online: the host's lobby runs over the game's animated backdrop; the host's invite code is shown by default
  (SELECT hides it, RB copies it); Y kicks a player in the lobby; the mojo room score is the host's (protocol 19);
  lobby protocol 20.

### Fixed

- Vulkan: a covered window no longer freezes the game for a second at a time.
- Online: L1_E1 and L1_E2 can be finished; the client follows through the level-end screens; the lobby's level end.
- Online tests: every level runs in one pass; judge differences a player cannot see as the same, which removes
  several false failures (test tooling only).

## [v1.11.0-online.2] - 2026-12-31

Pre-release. The online work between this tag and `v1.11.0-online.1` is listed in
[online-history.md](docs/internals/online-history.md).

## [v1.11.0-online.1] - 2026-12-30

Pre-release: enemies, titans and items stay in step between the players.

### Added

- Online: the host drives the level objectives and the client follows.
- Online test battery that finds synchronisation faults.

## [v1.10.2] - 2026-12-26

### Changed

- The README points to the releases.

### Fixed

- The packaging output is translated to English.

## [v1.10.1] - 2026-10-31

### Fixed

- Setup: downloads that Python's TLS refuses go through Windows' own `curl.exe`.

## [v1.07] - 2026-10-26

### Added

- Linux installer and colour subtitles.

## [v1.06] - 2026-10-25

### Fixed

- Intel iGPU fix and faster shaders.

## [v1.05] - 2026-10-25

### Changed

- The release is a single `.exe`.

## [v1.04] - 2026-10-24

### Changed

- FPS gain and native path documented.

## [v1.03] - 2026-10-23

### Changed

- Version references updated.

## [v1.02] - 2026-10-22

### Added

- Local co-op: a second controller plays as player 2.

## [v1.01] - 2026-10-22

### Added

- Skippable cutscenes and the in-game developer console.

## [v1.0] - 2026-10-22

First release: Crash of the Titans recompiled for Windows.

[Unreleased]: https://github.com/greencalxtal/crashott-recomp/compare/v1.11.0...HEAD
[v1.11.0]: https://github.com/greencalxtal/crashott-recomp/compare/v1.10.2...v1.11.0
[v1.11.0-online.2]: https://github.com/greencalxtal/crashott-recomp/compare/v1.11.0-online.1...v1.11.0-online.2
[v1.11.0-online.1]: https://github.com/greencalxtal/crashott-recomp/compare/v1.10.2...v1.11.0-online.1
[v1.10.2]: https://github.com/greencalxtal/crashott-recomp/compare/v1.10.1...v1.10.2
[v1.10.1]: https://github.com/greencalxtal/crashott-recomp/compare/v1.07...v1.10.1
[v1.07]: https://github.com/greencalxtal/crashott-recomp/compare/v1.06...v1.07
[v1.06]: https://github.com/greencalxtal/crashott-recomp/compare/v1.05...v1.06
[v1.05]: https://github.com/greencalxtal/crashott-recomp/compare/v1.04...v1.05
[v1.04]: https://github.com/greencalxtal/crashott-recomp/compare/v1.03...v1.04
[v1.03]: https://github.com/greencalxtal/crashott-recomp/compare/v1.02...v1.03
[v1.02]: https://github.com/greencalxtal/crashott-recomp/compare/v1.01...v1.02
[v1.01]: https://github.com/greencalxtal/crashott-recomp/compare/v1.0...v1.01
