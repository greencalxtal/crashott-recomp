# Roadmap

What is planned, in order of priority. There are no dates. Issue numbers (#) are those of the
[original project](https://github.com/VitoMiguelF/crashott-pc/issues). Technical detail for each area is linked from
its section; finished online work is in [docs/internals/online-history.md](docs/internals/online-history.md) and
release notes are in [CHANGELOG.md](CHANGELOG.md).

## v1.10.2: the handover

Released as a pre-release:

- New project identity: links, updates and Android id.
- CI builds the installer and the launcher on Windows and Linux.
- Saves are copied before the game overwrites or deletes them, and an unwritable folder is reported (#19, #34, #44).
- DIAGNOSTICS button for bug reports.
- The installer takes the game's `.iso`.
- Repository in English.

## v1.11: stability

- Crashes at the start of episode 1, in chapter 9 and at level 20 (#10, #4, #36): boot every level, and play the
  fights and the final cutscenes.
- Analog stick snapping to directions, unresponsive enemy AI, Uka Uka collecting no mojo (#40, #17): compare with
  the original game before changing anything.
- Update the test profiles that press DOWN three times to reach SETTINGS (`controls_screen`): since MULTIPLAYER
  joined the main menu that opens the credits.

## v1.12: graphics and performance

- Frame drops with some effects, mostly on Intel and AMD GPUs (#7).
- Shadow artefacts of the lighting remaster (#35) and HD AI Remaster problems (#30).
- FSR on Linux.
- Native GPU path, in parts: see [Native GPU](#native-gpu).

## v1.13: comfort

- Choose the audio output and disable hotkeys (#43).
- Skip cutscenes with one press (#29); the white Crash in single player (#28).
- Steam Deck testing and an updater for Linux.
- Community translations. A Russian dub (#9) could only be built from the player's own copy.
- Choose the folder the `.iso` is extracted to: see [Installer](#installer-choosing-where-the-game-is-extracted).

## Online multiplayer

Goal: playing online should feel like playing on the same couch, each player with their own camera and no lag on their
controller. How each change is checked: [online-testing.md](docs/internals/online-testing.md). How it works internally:
[multiplayer.md](docs/internals/multiplayer.md).

| Phase | What | Status |
|---|---|---|
| 0 | Enemies, titans and objects identical on both screens; test battery | Done (v1.11.0-online.1), tested on a single PC |
| 1 | Test with two real computers | First round done on 30 December; failures below; second round not done |
| 1.0-1.3 | Tests that reproduce the failures; small fixes; enemies, objects and mojo; power-up and movement | Implemented, tested on one PC (see the open items) |
| 1b | Player 2 does not appear until it has really loaded | Implemented, tested on one PC (re-entering not tested) |
| 2 | Maximum distance between players and countdown to return | Implemented, tested on one PC; distance not measured |
| 3 | Cutscenes: both players see them | Level start tested; mid-level only read in the code |

### Current status

Status of 2 January 2027 (fixed L1_E1 breakable and false failures of L1_E3 and L4_E4). Everything on a single PC, with
60 ms one-way latency, 0-20 ms jitter and 1% packet loss. Protocol 22: both computers need the same version. Proton is
not real Windows.

**Works** (test; Linux unless stated):

- `levels_chain`: the host goes through all 20 levels; they load on both machines and the client enters all of them,
  with no crashes or freezes. The report still FAILs on props and positions (point 2).
- `play` of L1_E1 and L1_E2 (`--level`): both screens go on to the next level. With test helpers: the titans are
  stunned with one hit.
- No friendly fire (`game.friendly_fire = false`, the host decides): `friendly_fire` fails without the rule and passes
  with it, on foot and titan against titan. Locally, a hit between players has not been achieved in a test.
- `quick`, `full`, `level_end` and `level_end_lobby` passed on 2 January, before protocol 22; not repeated.
- Cyclic breakable of L1_E1: `cycle_L1_E1` fails without `mp_props` (26.9 s different) and passes with it.
- Mojo room (1182): both players leave on their own.

**Fails or unconfirmed, by priority:**

1. L1_E3: two 25-minute `play` runs with no crashes, neither reaches the end. Test limit: the host stays mounted on a
   titan and the teleport does not move it (pressing Y did not bring it down). The client reaches x,z of
   (-191, 24, 838), but the ground (y 9.4); it is not known whether that volume can be met that way. The projectiles
   (`82018434`) "only on one screen" and P0 "idle" were detector issues: the recorded run no longer gives any FAIL (the
   run has not been repeated).
2. `load_L4_E4` (L4_E4 and the move to L5_E1) still FAILs: glasses at 0.5-0.6 on the client for 0.6 s
   (`F2E8E509F1FB44EA`) and the health of an object (`820168AC`) different for 4 s on entering.
3. Mid-level, ending and boss cutscenes: never run in a session. Risk: the repeated sequences in L5_E1 could hold for
   10 s each time.
4. Moving parts with a player on top, untested (`board` missing). Progress is only saved on the host.
5. `autoplay` does not win the fights that require riding a titan. Without a lobby the client stays on the end screen.
6. Untested: real Windows, two PCs, mojo room from the HUB, disconnect on the end screen, `entities_*`.
7. Dropped objects sometimes end up different on the two screens (phase 1.2). Their appearance on the client comes
   with the network delay.
8. Blue leg (freejack, `sub_821529A0`) not seen by the other player: it is not sent, and no fix is confirmed.
9. Untested on two PCs: the power-up and movement of the other player (1.3), a titan, the mojo upgrades unlocked by
   mojo (1.2), and the pause in both directions.

**Explained, the detectors no longer fail on it** (do not investigate again; details in
[online-history.md](docs/internals/online-history.md#explanations-already-found-do-not-investigate-again)): glasses
handed out among identical enemies, animations at a different beat, the "non-numeric" position of some enemies'
physical bodies, scripts and platforms stopped where each machine had them, health 7/0 between two deaths.

**Next step:** find how to get off the titan in `autoplay` (check it with a short scenario) before another
`play --level L1_E3`; and play L1_E1 and L1_E2 with two people and a lobby.

### Connection

Status of 31 December 2026, branch `online-conexion`. One code with all the host's addresses, or `IP[:port]` typed by
hand; the game does not show IPs. Protocol 20 (both sides on the same version). Design:
[online-connection-plan.md](docs/internals/online-connection-plan.md).

**Untested:** two real PCs, Tailscale or another VPN, linking and running on Windows (the changed files build with
zig), real controller and mouse in the new menus, Discord invite.

**Next step:** join from another PC over Tailscale.

### Phase 1: two real computers

Everything measured so far was with both games on the same PC. Install **the same version** on both.

1. Host: MULTIPLAYER > HOST GAME (NEW GAME or LOAD GAME). In the HUB, COPY CODE to give it to the other player.
2. Client: MULTIPLAYER > FIND GAME: SERVER LIST on the same local network, ENTER CODE otherwise. UDP port 47810 of the
   host (firewall; over the internet the game tries to open it by itself with UPnP).
3. Host: CONTINUE STORY.

What to check: that you appear together; enemies without getting stuck or stuttering; mounting titans, both of you;
picking up objects; dying and respawning; changing level; leaving and re-entering.

If something fails: write down the time and what was on screen (ideally a video of each screen), and copy
`userdata/crashrecomp_log.txt` from **both** computers (and `crashrecomp_log_prev.txt` if the game closed).

Work for this phase: make `tools/mp_state.py` compare the logs of two PCs (today it assumes the same clock), so that a
real session can be recorded with `CRASH_MP_WATCH=1` and run through the same detectors.

**Second round (to do):** a new build on two PCs, with both hitting the same enemy, golden mask on each side, player 2
falling, pause closed both ways, and a titan.

**Rules that came out of the first round** (kept for every change): nothing depends on each PC's FPS, events are sent
once with a number, and durations are in milliseconds. Mojo is shared: the host's total is the one. Each new test has
to fail before the fix. The first round's failures and their fixes are in
[online-history.md](docs/internals/online-history.md#first-two-pc-round-30-december).

### Phase 1b: player 2 appears only once loaded

**Status:** implemented and tested on one PC. Open: re-entering a level, and the check below with a client that enters
late.

Today the host hides each client's player while that client is not yet playing; the player appears next to the host
on the first packet saying it is playing, and again on re-entering and on every level change. Not visible, no
collisions, takes no hits, does not count as a KO. To check: the opening cutscene (which waits for the clients up to
45 s) does not depend on the figure, and objectives or teleports that wait for two players do not get stuck while it
is hidden.

Test: a scenario where the client enters late; before it enters, the host has only one visible player; afterwards, both
of them, together, on both screens.

### Phase 2: maximum distance between players

**Status:** implemented on one PC. Open: the measurement (2a) has no number yet.

- Leash: the old one (`CRASH_MP_LEASH`) is off and is not recovered this way. Seen: a single player about 300 units
  away can slip off a platform and fall.
- 2a. Measure (not done): scenario `distance.mpt`, the host still and the client moving away at 10, 20, 40, 60, 80, 120,
  160 and 300 units, with enemies in both places. Technical limit: the largest distance with no failure. Game limit: what
  a combat zone of each level occupies. Warning distance = the smaller of the two, with a margin; a table per level if
  it differs.
- 2b. Warning and countdown (design): at the warning distance, an arrow toward the companion and "RETURN" with a 10 s
  countdown on the screen of whoever separated (only the warning on the other screen); cancelled on return, with a
  margin so it does not flicker; at zero, the player appears next to the companion. Does not count during cutscenes,
  loads, KO, or the first seconds of a level. The client has to return, since the host holds the objectives
  (alternative: whoever is farther from the current objective).
- 2c. Test `distance.mpt`: the warning appears at the set distance, is cancelled on return, and after 10 s the player
  is next to the other one on both screens.

### Phase 3: cutscenes

**Status:** the opening cutscene of L1_E1 checked; the rest open.

1. Check the **mid-level** ones, especially when one player triggers them and the other is far away. If the other
   machine does not manage to start it, the host waits 10 s and carries on alone.
2. Check the videos, and the level-end and boss cutscenes.
3. Fix what comes up: the host announces which cutscene starts, and the client launches it even if it did not trigger it.
4. A test scenario without skipping cutscenes that fails if one machine sees one and the other does not.

### Known failures (no assigned phase)

Those in [online-testing.md](docs/internals/online-testing.md#known-limits-2026-12-30): a mask on another enemy when
entering late, jerks of the other player's titan with bad network, dropped objects in a KO. Untested: bosses, titans
other than Spike, and Windows.

## Installer: choosing where the game is extracted

For the main branch. Not related to online mode.

### What is wanted

After choosing the `.iso`, be able to pick the folder where the game files will be extracted.

### Current behavior

- The graphical installer (`UnpackIso`, `launcher/installer.inc`) extracts into a new folder next to the `.iso`,
  `<name> (game files)`. It asks for confirmation showing that path, but you can only accept or cancel.
- It only lets you choose another folder if the `.iso`'s folder is write-protected or has no space.
- From the terminal (`setup.py --game game.iso` and `appimage_install.py`, with `unpack_iso` from `tools/setup.py`)
  it always extracts next to the `.iso`.
- The single-file installer then copies the game to `game\` inside the install folder, so the files end up on disk
  twice.

### Phases

| Phase | What | Status |
|---|---|---|
| 1 | Choose the folder in the graphical installer | Pending |
| 2 | The same from the terminal | Pending |
| 3 | Don't keep the game twice on disk | Pending |

**Phase 1: graphical installer**

1. The confirmation window gets three options: **Extract here**, **Choose another folder** and **Cancel**, with the
   path and size shown. By default, next to the `.iso`, as today.
2. When another folder is chosen, `<name> (game files)` is created inside it, and it is checked that it is writable
   and has space; if not, it asks again (the loop already exists).
3. The final path is shown again before starting.
4. `--autostart` still asks nothing.

Caution: on Windows the confirmation is a `MessageBox`, which does not allow custom button text; `TaskDialog` or a
custom dialog will be needed. On Linux, `AskButtons` already supports three buttons.

It counts as done when, on Linux and Windows: extraction goes to the chosen folder; cancelling writes nothing; a folder
without space or write-protected asks again; and a second pass to the same folder reuses the files that were already
complete.

**Phase 2: terminal**

- Option `--extract-to FOLDER` in `tools/setup.py` and `tools/appimage_install.py`, used by `unpack_iso`.
- Without it, everything stays as today. In interactive mode it asks; with `--yes`, it does not.

**Phase 3: a single copy**

Allow the `.iso` to be extracted directly into `game\` in the install folder. Today the `.iso` is extracted at startup,
before choosing where to install, so extraction would have to move to the INSTALL step, or the files would have to be
moved instead of copied.

### To decide

- If an empty folder is chosen, extract directly into it instead of creating `<name> (game files)` inside?
- Remember the last folder chosen for the next install?

## Native GPU

The native GPU path (the Pure3D xn and Xbox D3D layers, one-pass scene, native D3D flush, shader warm-up) is planned in
parts. Its plan, milestone status, task board and risks are in [native-gpu-plan.md](docs/internals/native-gpu-plan.md);
that file stays technical because the code and the function-name list refer to it.

## Later

- **Launcher on SDL3 on Windows too**, as on Linux and Android, instead of Win32 + Direct3D 11: one window,
  drawing and input path, so testing on Linux covers most of what Windows shows. SDL3 would have to be linked
  into the installer.
- **HD AI Remaster and subtitles** are derived from the game: replace the downloads with tools that generate them
  from the player's own copy.
- **Online:** real authentication (the password travels as a reusable hash), packet fuzzing and maybe a relay
  server (#37).
- **Code:** game addresses in one place, more unit tests, compiler warnings and sanitizers.
- **Android** stays experimental: it needs Vulkan 1.3, which some Mali phones lack (#31).
- **PS Vita:** a feasibility study. Parked.

## Not planned

Mind over Mutant, the PSP minigames and macOS, until the above is stable.
