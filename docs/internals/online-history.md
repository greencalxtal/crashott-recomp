# Online history

The finished steps of the online work, moved out of [ROADMAP.md](../../ROADMAP.md#online-multiplayer) so that the roadmap holds
only the current status, the known failures and the plans. Dates are commit dates; `git log --oneline <tag>..HEAD`
lists every commit. Release-level summaries are in [CHANGELOG.md](../../CHANGELOG.md).

## Timeline

| Date | Work |
|---|---|
| 28 Oct 2026 | Prototype: streaming policies, actor mirror, first client input on the host; lobby on the main menu; up to 4 players, then 8 (experimental); internet hosting without a server (UPnP + STUN) |
| 29 Oct 2026 | Colours per player (12 colours, lobby protocol 5); skins through the lobby; union streaming in sessions; host-only cutscene skips; leash turned off by default |
| 30 Oct 2026 | Knocked-out players return at the checkpoint; hits count where the attacker plays; pause menus |
| 31 Oct 2026 | Discord: app id, solo / co-op / online mode, joining from Discord |
| 26 Dec 2026 | Two players riding two titans; titans' stun meter sent; simulated latency, jitter and loss in tests |
| 28-29 Dec 2026 | Lockstep tried and discarded (see [multiplayer.md](multiplayer.md#lockstep-phase-1-is-the-game-repeatable)); hybrid host-authoritative plan and protocol scaffold; the host drives the level objectives |
| 30 Dec 2026 | Phase 0 release `v1.11.0-online.1`; first fixes from the two-PC playtest; only the host creates dropped items |
| 31 Dec 2026 | Titans and pieces follow the host; jackable titans that shoot are synced; one invite code with all the host's addresses; mojo room score is the host's (protocol 19); `v1.11.0-online.2` |
| 1 Jan 2027 | L1_E1 and L1_E2 can be finished; host's lobby over the game's backdrop; invite code shown by default; lobby protocol 20; README redesigned for the release |
| 2 Jan 2027 | Cyclic breakable of L1_E1 synced; detectors judge differences a player cannot see as the same; friendly fire option; Switch-style button icons; rename to CrashOTT Recomp |

## Phase results

| Phase | What | Result |
|---|---|---|
| 0 | Enemies, titans and objects identical on both screens; test battery | Done (`v1.11.0-online.1`), tested on a single PC |
| 1 | Test with two real computers | First round on 30 December; the failures are listed below |
| 1.0 | Tests that reproduce the failures of the real test | Implemented, tested on one PC |
| 1.1 | Small fixes: messages, restart on death, pause; 60 FPS by default | Implemented, tested on one PC |
| 1.2 | Enemies, dropped objects and mojo | Implemented, tested on one PC; sometimes a dropped object ends up different |
| 1.3 | Visible power-up and movement of the other player | Implemented, tested on one PC |
| 1b | Player 2 does not appear until it has really loaded | Implemented, tested on one PC (re-entering not tested) |
| 2 | Maximum distance between players and countdown to return | Implemented, tested on one PC |
| 3 | Cutscenes: both players see them | Level start tested; mid-level only read in the code |

### First two-PC round (30 December)

Host at 120 FPS, client on a laptop at 30 FPS (the default). Logs in `build/logs_2pc_20261230/`. Some causes come
only from reading the code, as no traces were kept.

| Failure | Cause | Seen in | Addressed by |
|---|---|---|---|
| The client ignores the host for stretches | Two sequence counters on the host (controller input and snapshots) accepted as one; the client drops the one that is behind | Logs and code | 1.1 (one counter per link) |
| Duplicated dropped objects | Each PC dropped its own; the name carried the position of its corpse | Logs | 1.2 (only the host creates them) |
| The host's hits not seen on the client | The client ignored health and state from the host for 700 ms after hitting | Code | 1.2 (numbered hits) |
| Different mojo | The client only sent its own total; duplicated pickups counted twice | Code | 1.2 (the host's total) |
| Teleport loop on death | The host repeated the restart every frame | Logs (4 restarts) and code | 1.1 (one KO per death) |
| Pause does not respond on the host | After "Resume" the client was waited for 45 s as if loading a level | Logs and code | 1.1 (wait only when coming from loading) |
| The blue leg not seen by the other player | Not sent; looks like freejack (`sub_821529A0`) | Code | Not confirmed: see the roadmap |

The tests did not catch these: 60 vs 60 FPS, invincible players, no pause, and objects that exist on only one screen
only raised a warning.

Rule adopted after the round: nothing depends on each PC's FPS, events are sent once with a number, and durations
are in milliseconds. Mojo is shared: the host's total is the one.

### Test work of phase 1.0

- `mp_test.py`: FPS per side (`--fps-host`, `--fps-client`), `# env:` line fixed. Mainly 60/60 and 120/60; one pass at 30.
- The director's waits (`mp_test.cpp`) in milliseconds, not frames.
- Short log always on for both sides: mojo, objects created and picked up, KO, node and exit from menus, Start, gaps
  in the summaries.
- Each new test had to fail before the fix.

### Fixes of phases 1.1 to 1.3

- 1.1: one sequence counter per link, controller sending limited by time; one KO per death, numbered; node 630 waits
  only when coming from loading a level; 60 FPS by default (`fpsLimit` in `runtime/settings/settings.h`). A
  `fps_limit = 30` already saved in `settings.toml` stays at 30 until changed in the options.
- 1.2: each client hit carries a number, the host returns the last one applied; the host creates dropped objects and
  sends identifier, template, position and speed; picking one up is a request per identifier; the mojo total is the
  host's. Test `shared_fight.mpt` covers it.
- 1.3: active power-up and its remaining time are sent and applied on the other machine; other players move through a
  single system (`mp_follow`) with smoothing on real time.

### Phase 1b: how it was done

The way to remove a player and show it again already existed (`mp::RemovePlayer` / `mp::RestorePlayer`, used when a
player leaves the session). The host hides each client's player until that client is playing, and shows it next to
the host on the first packet saying so. The same applies on re-entering and on every level change.

### Connection work (31 December, branch `online-conexion`)

- One invite code with all the host's addresses, or `IP[:port]` typed by hand; the game does not show IPs.
- Protocol 20 (both sides on the same version). Design: [online-connection-plan.md](online-connection-plan.md).
- Checked on a single PC: joining by pasted code and by IP, with password; `security.py` (a controller from another
  port is discarded, each player only sees its own token); unit tests; `full`; builds on Linux.

### Phase 2 and 3: what existed before the work

- Phase 2: all the level's rooms stay loaded in a session (`CRASH_MP_STREAM=all`) and enemies stay alive near any
  player. The old leash (`CRASH_MP_LEASH`) was turned off on 29 October: it removed the part of the controller input
  that pushed the player away at 15 units, and it played badly. Seen in tests: a single player about 300 units away
  can slip off a platform and fall.
- Phase 3: cutscenes start together (each machine waits up to 45 s at the start of a level and 10 s mid-level); only
  the host skips, and everyone skips; after a cutscene everyone appears next to the host. Checked on 30 December with
  `mp_cinematic_host` + `mp_cinematic_c1` on the opening cutscene of L1_E1.

### Explanations already found (do not investigate again)

- Glasses at 16-61 m: each machine hands them out among identical enemies in its own way.
- Glasses and seat at 0.5-1.1 m: the animation runs to a different beat.
- "Non-numeric" position when loading L5_E1: the height of the physical body of some enemies; it also appears with
  `CRASH_MP_FOLLOW=0`.
- Scripts and platforms far from the players: each machine stops them where they were.
- Health 7/0: the snapshot falls between two deaths.
