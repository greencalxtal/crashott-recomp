# Online tests

In-game test suite: two game instances on the same PC (host and client), a director that runs a script on both, a
frame-by-frame log of what each one shows, and a comparator that says whether they look the same. **Any change to
`runtime/online/` must pass here before it is accepted.**

It does not walk through the levels: right after starting, the script creates in L1_E1 what must be checked (enemies
with accessories, titans, mojo, breakables) and makes both players do everything that must look the same.

## Parts

| Part | What it does |
|---|---|
| `runtime/online/mp_test.{h,cpp}` | In-game director. Acts only with `CRASH_MP_TEST=<scenario>`. The host runs the script and sends its actions to the client. |
| `runtime/online/mp_watch.{h,cpp}` | Writes `state_host.tsv` and `state_client.tsv`: position, body, turn, animation, life, stun, visibility, target and what each actor is attached to, plus hits, mojo and director marks. |
| `tools/mp_state.py` | Compares the two files and decides what was seen differently (the detectors). |
| `tools/mp_test.py` | Launches host and client, collects logs and states, applies `mp_state.py` and the checkpoint comparison, and writes the report. |
| `tests/online/*.mpt` | Scenarios. |
| `tools/objective_compare.py` | Compares the objective steps of each machine. |
| `tools/tests/test_mp_test.py`, `test_mp_state.py`, `mp_events_test.cpp` | Tests of the comparator, the detectors and the reliable channel (no game needed). |

## How to run

You need an up-to-date `build/CrashOTTRecomp` and the user's copy of the game.

```bash
ninja -C build CrashOTTRecomp -j4
python3 tools/tests/test_mp_state.py
python3 tools/tests/test_mp_test.py
python3 tools/mp_test.py quick
python3 tools/mp_test.py quick --lag 80 --jitter 30 --loss 5
python3 tools/mp_test.py full
python3 tools/mp_test.py controls
python3 tools/mp_test.py quick --fps-host 60 --fps-client 30
python3 tools/mp_test.py quick --env-client CRASH_DEV_ONE_HIT_TITANS=1
python3 tools/mp_test.py play --all-levels
```

**Display.** On Linux, runs are offscreen by default (`display = "offscreen"`, the default for `run_game.py` profiles; `mp_test.py`
does the same): no window, no audio and no real gamepads, so the PC stays usable during a test. Add
`--show` to open the windows as a player sees them. With `mp_test.py --show` the two windows are stacked on a portrait
monitor when one is configured (host on top, client below). On Windows, and with `--exe tools/proton_game.py`, windows
always open. Profiles with `display = "window"` (`play`, `record`, `coop_manual`, `performance*`) also open a window
without `--show`.

Default network: each run uses `--lag 60 --jitter 20 --loss 1`. This is an estimate for playing over Tailscale or a
VPN, not a measurement: about 50 ms round trip on the same continent, about 15 ms over Wi-Fi and, if Tailscale goes
through a DERP relay (slower than a direct connection), about 50 ms more; that gives ~115 ms, or ~60 ms one way.
Jitter 0-20 ms and 1 % loss. Worst case to test by hand: `--lag 150 --jitter 40 --loss 2` (distant relay, another
continent). Sources: https://tailscale.com/docs/reference/connection-types; the ping and Wi-Fi figures come from
guides, not measurements.

Screenshots in `build/runs`: if the scenario passes, its `screenshot_*.png` files are deleted (the ones in the report
are already copied to the output folder); if it does not pass, the 10 most recent failures are kept. Logs and the rest
are not deleted. Runs that were interrupted or launched by hand with `run_game.py` are not touched.

Removing old data is manual (`tools/mp_test.py --prune`); a test run never removes older reports by itself. `--prune`
keeps:

- `build/runs`: screenshots of the 5 newest passed runs and of the 10 newest failures (one per scenario). A run with no
  `result.json` (still running, or interrupted before it ended) is never touched.
- `build/mp_tests`: the 10 newest report folders; older ones are removed whole (logs, state and pictures). The 3 newest
  keep their pictures, and so do the newest 10 failed reports. Named reports (`base_L4`...) count like the others: copy
  what you want first.
- Nothing else is removed. Git worktrees under `build/` (`build/worktree-*`) and any folder with a `.git` are skipped.
- `python3 tools/mp_test.py --prune --dry-run` prints what pruning would free, without removing anything;
  `--prune` does it, under the runner's lock.

Launcher options (`tools/mp_test.py`):

| Option | Effect |
|---|---|
| `--lag MS` / `--jitter MS` / `--loss PCT` | Network of each game (defaults 60, 20 and 1). Each one replaces only its own value; `--lag 0 --jitter 0 --loss 0` removes it. The scenario's `# env:` or a `--env` that sets `CRASH_MP_LAG/JITTER/LOSS` overrides these options. The report says which values each game ran with. |
| `--all-levels` | Runs the scenario once per story level (`L<n>_E<n>` folders of the game files), each in `<date>/<level>/`. The report adds the "Levels" table: finished (both reached the next level), stuck (stopped at an objective) or closed (a fatal failure or a missing log). Cannot be combined with `--level` or `--compare`. It takes the scenario's time per level: with `play`, up to about 9 min each. |
| `--fps-host N` / `--fps-client N` | Frame rate limit of the host or client game (`fps_limit` of `run_game.py`). Without it, the value in the profile in `config/run.toml` (`mp_test_host` and `mp_test_client`, 60). The report says the fps each side ran at, in the "fps limit" column. |
| `--env KEY=VALUE` | Variable for both games (repeatable). |
| `--env-host KEY=VALUE` / `--env-client KEY=VALUE` | Variable only for the host game or only for the client game (repeatable). |
| `--level NAME` | Level for both games instead of each scenario's `# level:` header (e.g. `L1_E2`). The report marks it "(--level)" in the Playthrough section. |
| `--show` | Opens both games' windows (see Display above). |

A value without `=`, or an fps that is not a positive integer, is rejected before anything launches. The scenario's
`# env:` header sets variables in both games, the same as `--env`.

Each run leaves `build/mp_tests/<date>/` (or `--out DIR`): `report.md`, `report.json` and, per scenario, `host.log`,
`client.log`, `state_*.tsv.gz` and side-by-side screenshots. To analyse again without launching the game:

```bash
python3 tools/mp_test.py --compare DIR/host.log DIR/client.log --state DIR/state_host.tsv.gz DIR/state_client.tsv.gz
```

Known failures: a scenario that fails for a reason already in `ROADMAP.md` can say so in its header:

```text
# known_fail: roadmap item 2 (2 January 2027): an accessory (glasses) 0.5 m off its owner on the client
# known_fail_on: accessory: accessory F2E8E509F1FB44EA: on the client up to N off its place on its owner 6F9FC74986764ED6 for N s
```

One `# known_fail_on:` per failure line it gives, written as the report prints it, with counts (`x3`) and numbers
replaced by `N` (`tools/mp_test.py` `signature`; object ids are kept). The result is `KNOWN FAIL` only when every
failure line of the run is a declared one and each declared one shows. Any other failure stays `FAIL`, and so does a
declared failure that no longer shows (the header must then be updated). Unreliable or not exercised runs are not
turned into known failures. Exit code 0 when every scenario passed or is a known failure.

Rules:

- **One pair of games at a time** (the launcher has a lock). Before, run `pgrep -x CrashOTTRecomp`: if a game is open
  that is not from the test, wait. Do not close someone else's.
- **PC without other heavy loads.** If the machine is overloaded the result is `UNRELIABLE` and is not valid.
- With `--show` on a portrait monitor, the launcher stacks the windows on it: host on top, client below.
- The tests make the player invincible. The `CRASH_*` variables in the shell do **not** reach the game: use
  `--env KEY=VALUE`, `--env-host` / `--env-client`, or the scenario's `# env:` header.
- A PC different from the development one runs at a different pace: if the test client is slower, fix both sides with
  `--fps-host` and `--fps-client` (e.g. 60 and 60) before comparing pauses or movement, and note it in the report.
- To rebuild while a batch is running, copy the executable first and pass `--exe build/<copy>`.

### Windows from Linux (Proton, tests only)

You need llvm-mingw (the version in `tools/toolchain.py`) and a CMake build in `build/win`
(`CMAKE_SYSTEM_NAME=Windows`), with `dxcompiler.dll` and the FFmpeg DLLs from `tools/setup.py` next to the exe. The
code includes headers with capitals (`Windows.h`): on Linux they are resolved with shim headers in `build/win/shim`.

```bash
python3 tools/mp_test.py quick --exe tools/proton_game.py          # Windows against Windows
python3 tools/mp_test.py full --exe-host tools/proton_game.py      # Windows host, Linux client
```

Wine's monotonic clock does not match Linux's. So each `state_*.tsv` records in its header the process clock
(`clock=`) and the system time (`unix=`), and `tools/mp_state.py` compares by system time. In a mix, both executables
must be rebuilt with that header.

## Scenarios

| Scenario | Duration | Covers |
|---|---|---|
| `quick` | ~2 min 15 s | Appearing next to the host; moving and using the buttons at once; enemies with accessories; separating and coming back; fight; mojo; breakables and pickup; door; two titans, one per player: mount, walk, attack and dismount; level change. With `CRASH_DEV_ONE_HIT_TITANS=1`. |
| `full` | ~4 min | What `quick` does not: the client joins with the fight already started, goes far away, a titan with the other on foot, a dead titan with the player on top, two level changes (one requested only to the client). |
| `controls` | ~2 min | Detector test: the client deliberately shows each fault (freeze, lift, shake, turn, loose accessories, delay, bad seat, bad animation, make disappear, appear far away) and all must trigger. |
| `fall` | not measured | One host player dies once: exactly one KO on each side and everyone plays again. No invincibility (`# invincible: no`). |
| `fall_twice` | not measured | Like `fall`, with two deaths in a row: the host's repeated KO rounds do not count as different objectives. |
| `shared_fight` | not measured | Both hit the same enemies at once: same life, deaths, items and mojo on both. |
| `distance` | ~30 s of play (calculated, not measured) | Maximum distance (`# env: CRASH_MP_MAX_DISTANCE=30`): a quick return cancels the countdown; a 14 s absence brings the client back next to the host. |
| `powerup` | not measured | Each player takes a golden mask; the `pair_*.png` photos show whether the other screen shows its power (the detector does not check it). |
| `levels_chain` | ~6 min | The host loads the 20 levels one after another; on each one the client has to join and appear next to it. It does not play the levels. |
| `friendly_fire` | not measured | With `CRASH_FRIENDLY_FIRE=0` (friendly fire off): both hit each other on foot and mounted (`duel`). `hpmark all` before each group and `unhurt all` after: fails if the player's own life or its titan's life drops. |
| `probe` | ~1 min | The test bench is set: one of each thing on both machines. |
| `baseline` | ~1 min | The game alone, without online, in the same fight: the limits come from here. |
| `drops_shared` | not measured | Level items (mojo, golden mask) picked up only by the host and only by the client; then the items dropped by killed enemies, picked up by both. Ends with a checkpoint. |
| `mojo_room` | not measured | Items from the mojo room (score, stat 24) picked up only by the host and only by the client. The total of both must match. Ends with a checkpoint. |
| `drops_race` | not measured | Both teleported onto the same item at once (`both`), three items one after another. Only one receives it. Then three enemies drop items and both go for each one at once (`both collect`). |
| `drops_restart` | not measured | Enemies drop items that stay on the ground; the host reloads L1_E1 (`level host`). The client's view after the reload must match. |
| `drops_rest` | not measured | Items stay on the ground with nobody picking them up until they disappear. Place, blinking and removal must match (`drop_path`). |
| `drops_ko` | not measured | Like `drops_rest`, but the client's player is KO while the items blink. Its machine stays in the level and must receive the blinking (`drop_path`). |
| `spike_volume` | not measured | L1_E1 with the whole level loaded: walking to `PlaySpike` starts the Spike scene and the Spike it creates mounts (`wait objective`). Fails if the volume registry still has 75 entries. |
| `jack_lunge` | not measured | L1_E1: the client's player charges a titan to mount it. What decides is that it does not close; sometimes it also marks `twitch` for a sway of under 1 s of the client's player on the host during the charge. |
| `drops_return` | not measured | Enemies drop items; the client goes to L2_E1 and back to L1_E1 (`level client`). It must see the same as the host. Requires `levels=2`. |
| `level_end` | ~2 min | L1_E1: jumps to the last trigger and goes through the end screens. The client presses A, Y and B before the host and must not move on its own; then the host goes through them (`continue`) and both end up in the next level's game (`screen ... 638`). Waits first for the client to have joined. The end screens and the level change are not compared: each machine loads at its own pace. |
| `level_end_lobby` | ~3 min | Like `level_end`, entering through the main menu and the lobby (`# lobby: yes`): the host goes through the screens and picks CONTINUE STORY in its lobby. |
| `play` | ~25 min | One level from start to finish with `autoplay 1400 8 20 0` on both games (not observing, a checkpoint every 20 s, and a final one); `autoplay` ends when the end screen appears and `continue` passes it. It compares the checkpoints like any scenario; the Playthrough section also shows the levels each side loaded, fatal failures and where an objective got stuck. Titans are stunned with one hit (`CRASH_DEV_ONE_HIT_TITANS`). With `--all-levels` it runs on every level and gives the "Levels" table. A PASS only means there were no differences: check Playthrough to see whether the next level was reached. |
| `play_solo` | ~20 min | `play` with the host alone. Useful to know whether a stall is from online or from autoplay. |

To play another level without editing the scenario: `python3 tools/mp_test.py play --level L1_E2`. Each level is one run.

`autoplay` only fights, picks up, waits for the objective steps (`Unblock`) and sets checkpoints. At an interaction wait it
goes next to the object, presses B (`use`) and then A on both players, which closes the tutorial box. If the same
objective step comes up three times without progress, it assumes it is done and notes it in the log
(`[mp][test] forced objective=…`): a level with many forced steps does not prove a person could pass it. It does not
hit titans, only mounts them: one left at 0 life from a test hit cannot be mounted nor counts as defeated. Mounted,
with a wait less than 45 m away, the host's player walks there attacking (`walk`); farther away it asks for a
teleport, which does not move it while it stays mounted. `autoplay` does not press menu buttons: it ends when the end
screen appears and `continue` passes it. It sends no order to skip cutscenes either. It does not always reach the end:
some fights can only be won mounted, and the time it takes varies a lot from run to run (L1_E1: from 11 to more than 18
minutes).

Object scenarios (`drops_*`) use `Collectables:c_mojoL` and `Collectables:c_freeJack` (golden mask). There is no
confirmed extra-life template in the repository: it is not tested.

The `.mpt` files are generated by a script (`build/test_plan/gen.py`, outside the repository); they can be edited by hand.

## All entities

```bash
python3 tools/mp_test.py tests/online/entities_*.mpt
```

Eight short games, one per level, which together spawn the 23 types of enemy, titan and boss next to both players. They
are on different levels because a character only has its animations on a level that uses it (spawning it on another
one closes the game), and in separate games because spawning after `level all` also closes it (changing level without
spawning works). It does not cover objects, platforms or mounting titans.

A titan reaches 0 life with a strong hit and stays alive: only for small enemies (`Fodder`) is 0 death. The game
(`DiesAtZero`) and the analyser (`alive`) take this into account.

## When to run what

| Change | Minimum |
|---|---|
| Anything online | the two Python tests and `quick` |
| Actors, hits, deaths, titans, levels | + `full` |
| Enemies or titans (tracking, life, animations) | + `tests/online/entities_*.mpt` |
| Network (packets, channel, interpolation) | + `quick --lag 80 --jitter 30 --loss 5` |
| `mp_state.py` or `mp_watch.cpp` | + `controls` |

## What fails a test

Each failure appears in `report.md` with the detector, the moment and the actor. The limits are in the `L` dictionary of
`tools/mp_state.py`; the reference is the host for everything except a player and what it mounts, which is decided by
its own machine.

| Detector | Triggers when |
|---|---|
| `zone` | The players are not together when the client joins. |
| `apart`, `height`, `yaw` | Something is in another place, at another height or facing another way for more than 1 s. It is sampled by time: what stands still writes few lines and still counts. |
| `jump` | It moves in jumps well beyond what its own machine does. |
| `twitch` | It vibrates back and forth (micro-corrections). |
| `stuck`, `frozen`, `treadmill` | It walks there and not here; it stays stuck; it walks without advancing. |
| `body` | The physical body and the drawing pull in different directions. |
| `accessory` | Glasses or helmet out of place on whoever wears them (any place they have on the host within ±1.5 s counts: the head moves with the animation). In a wave each machine hands out the glasses its own way: if on the client another enemy of the same class wears them, they are judged on that one and it only warns. |
| `ride`, `seat` | Mounted on one machine and not the other, or badly seated (any posture it has on its machine within ±1.5 s counts: the animation runs to another beat). With the world stopped on both (the Crash's animation does not advance: tutorial, level end) neither `seat` nor `height` judges that player. |
| `anim` | Makes movements its machine is not making. |
| `missing`, `late` | It is on one side and not the other; it dies at the wrong time. A collectable (orb, pickup) that is on one side only for more than 1 s also triggers: in flight it arrives in under 1 s and does not count. |
| `hp`, `stun`, `visible`, `state`, `prop` | Different life, stun, visibility, state or scenery objects. |
| `mojo` | The total mojo does not match between the two machines for more than 3 s. |
| double reward | In any scenario with both logs: a dropped item that the host says another player won (`[mp][drop] NAME won by player n`, n ≠ 2) and that the client logged as picked up (`[mp][pickup] took NAME`). Fails with `double reward: item NAME won by player n and also taken by the client`. Level items do not count: they have no `won by` line. A repeated `took` counts once. |

Also: checkpoints (`checkpoint`), objective steps, a failed script step, `[crash]`, and the `# require:` conditions
(fails if it did not reach what the test says it tests, e.g. seconds mounted or enemies moving).

At checkpoints (`cp NAME ...` in the director's log): a total mojo (`stat mojo=`, and the 21 in the `stats` line)
that differs between the two machines fails; an object on only one machine fails if it is still there at two
consecutive checkpoints (a single checkpoint may be an object in flight and only warns); the other counters only warn.
An enemy's life differing at a single isolated checkpoint also warns (one may die just between the two snapshots);
it fails if it lasts two in a row or is at the last one.

Deliberately not counted: scenery pieces (`prop`) while any player is more than 60 units away (the game does not move
them and each machine leaves them where they stopped), the first 3 seconds of the client (the game keeps it next to the
host), what is more than 60 units from the players (the reserve of enemies and objects outside the map) and, in
scenarios that reload the level only on the client, the objective steps it repeats.

## Writing a scenario

A text file in `tests/online/`. Header: `# level:`, `# timeout:` (seconds of the host), `# client_delay:`,
`# description:`, and optional `# require:`, `# env: KEY=VALUE ...` (in both games), `# solo: yes`,
`# controls: yes`, `# invincible: no` (players can die; by default they are invincible). Then one command per line.
`<who>` is `host`, `client` or `all`; `<type>` is `enemy`, `titan`, `ridden`, `fodder`, `boss`, `pickup`,
`breakable` or `interactable`.
`# lobby: yes` starts from the `mp_lobby_host` and `mp_lobby_c1` profiles (main menu, room and save slots) instead of
loading the level directly. The scenario's button presses also reach the game's own menus (lobby), and while one is open
the game does not receive them.

| Command | Effect |
|---|---|
| `wait client timeout S` | Until the client is playing. Always the first line. |
| `wait <type> <op> N [timeout S]` | Condition (`>=`, `<=`, `==`). |
| `wait objective <hash> <op> N [timeout S]` | Steps that objective has executed on the host (the `id` in the checkpoints). |
| `sleep S` / `observe S label` | Wait; `observe` also leaves a mark in the logs. |
| `both A \|\| B` | A on the host and B on the client at the same time. |
| `together` | At this instant the players must be together. |
| `checkpoint NAME` | Both machines dump actors, players, stats and objectives. |
| `teleport <who> x y z` | Moves that player. |
| `goto` / `hit <who> <type> [damage]` / `killall` | Go next to one, hit it, hit everyone. |
| `approach` / `engage <who> S` | Approach the enemies; also hit them for S seconds. |
| `stun <who>` / `jack <who>` | Stuns the nearest free titan / stuns it and mounts it. |
| `collect <who>` | Picks up the nearest item. |
| `press <who> BUTTON [S]` / `stick <who> x y [S]` | Gamepad. |
| `continue [S]` | Goes through the end-of-level screens on the host: A on the count and on the save screens, Y on the HUB (A if there is a lobby), until back in the game. |
| `screen <who> <node> [S]` | Waits until that game's menu is on the node (638: playing; 1175: level end). |
| `duel <who> S [button]` | Walks to the other player (or the titan being mounted) and hits it for S seconds (friendly fire). |
| `hpmark <who>` | Records the life of its own player and of the titan it mounts (if mounted). Without known life it fails with `hp unknown`. |
| `unhurt <who>` | Fails if that life dropped (tolerance 0.01) or the recorded titan no longer exists or nobody mounts it. Detail: `player 30 -> 21, titan 30 -> 14`. |
| `walk <who> x z [S]` | Walks with the stick to the point, pressing Y and X in turns (at most `S` seconds). Works while mounted: this is how the Spike's door is broken. |
| `use <who> x y z` | Goes next to something to use (a portal, a stone) and presses circle/B every 0.5 s, 6 s at most. Autoplay does this on the first try of an interaction wait. |
| `photo label` / `shot <who> [N] [FRAMES]` | Screenshots of both at once / of one. |
| `lua <who> <code>` | The game's Lua (see `dev-tools.md`). To create things, same name on both. |
| `level <who> <level>` | Loads another level. Then: `sleep`, `wait client`. |
| `fault client <fault>` | Only in `controls`: the client deliberately shows something wrong (`off` removes it). |
| `stall <host\|client> S` | Freezes that side's game thread for S seconds (max 25; the host waits 30 s for the client's reply). The other side keeps going. Only one of the two, never `all`. |

Only enemies whose templates are loaded in the level can be created (in L1_E1: Chiratta and Spike); otherwise the game
crashes. Anything created with `lua` before the client joins is not replicated to it.

## Delegating the run to subagents

Games cannot run in parallel, so subagents (Haiku is enough) are launched **one after another**. To each: read this
document; one scenario per command (tool `timeout`: 600000 ms); do not edit or commit; report the result and the `FAIL`
lines of `report.md`, and state `UNRELIABLE` as such. The coordinator separates script failures from game failures and
repeats doubtful ones.

## Known limits (2026-12-30)

Not covered: boss fights (bosses are only spawned alone), cutscenes (the test profiles skip them), a player's death and
respawn, real gamepads, two PCs over a real network, Windows, saving between sessions, nor quitting and rejoining.

Failures seen so far that are still open:

- If the client joins when the host is already far into the level, a mask can sit on an enemy of the group different
  from the one carrying it on the host, and an enemy that had already died takes a few seconds to disappear.
- With 80 ms latency, 30 ms jitter and 5 % loss, the titan mounted by the other player sometimes advances with small
  jerks when charging.
- What a player drops on going KO may not show on the other machine (seen once).
- A player alone and very far from the other can slide off a platform; the game treats it as fallen.
