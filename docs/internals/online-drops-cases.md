# Dropped items: edge cases and plan

Analysis from 30 December on `049a3bc` (only the host creates dropped items; see
[multiplayer.md](multiplayer.md#dropped-items)), done by reading the code and the test logs. The status table comes
later, with phases 1 and 2 already done.

In 26 pairs of logs (about 950 items) the client created every one the host reported. One disappeared on the client
and was rebuilt about 3 s later. No crash or story lock-up was seen.

## Status after phases 1 and 2 (30 December)

Both done, tested on a single PC. How it works: [multiplayer.md](multiplayer.md#dropped-items).

| # | Case | Status |
|---|---|---|
| 1 | What another player picked up did not count on the client | Fixed (`drops_shared.mpt`) |
| 2 | Older version, or `CRASH_MP_DROPS=0` on the host only | Fixed: version 16 and the host's announcement |
| 3 | The client returns from another level | Fixed in the code; the test does not check this case |
| 5, 6 | Ghosts and delayed deletions on restart | Fixed (`drops_restart.mpt`; never seen failing before) |
| 7 | Another player riding a titan | Fixed in the code, no test |
| 8, 10 | Another player's item disappeared without flying toward them | Fixed: it goes to the winner's copy |
| 9 | Two players picked up the same mask or life | Fixed for **dropped** items (`drops_race.mpt`, tested with mojo). Level items still go to both players |
| 11, 12 | Incomplete pickup or client leaving | The reservation expires after 6 s; no test |
| 4, 13 | Missing level item; lost hit on a breakable | Not done (phase 4) |
| 14-18, 25 | See "Not worth it" | Not done |

Found while testing, predating these changes: if the client goes to another level alone and returns with the test
command (`drops_return.mpt`), its Crash stays invisible on its screen and the mojo counter does not match. It happens
with the previous code too; it has not been seen whether it can happen when playing.

## Already solved

Joining late or returning with items on the ground; notice of a level still loading; lost or out-of-order notices
(they travel over a reliable, ordered channel); picking up an item mid-flight; more than 4 items per frame; exhausted
item reserve; hidden or departed players (they do not collide); pause (the game does not stop online). Slot
assignment with 3-8 players is correct in the code, not executed.

## Still unknown

| Question | How to check |
|---|---|
| Everyone dies and a checkpoint reload with items on the ground | Extend `fall.mpt`; log when the level changes |
| 5 s stall on the host or the client | New director command `stall <who> <s>` |
| Downed player on top of an item; cutscene mid-flight | Scenario without invincibility with the item underneath |
| Items that fly straight to a player (never happened in the tests) and the path `sub_82136DA0` | Log who calls it and play L1-L3 |
| Template not loaded on the client (could close the game) | Log the load of each `Collectables:` in every level |
| Three players | `mp_test.py` only compares two; a third process is needed |

## What remains

- **Phase 3:** the experiments from "Still unknown". One is already answered: the reward arrives at the end of the
  flight. `sub_82136DA0` is a wrapper of `sub_821363E8` (called by `sub_82107368` and `sub_821DCF90`), and an unloaded
  template could close the game (read from the code, not executed).
- **Phase 4:** only if the tests require it: re-create any item the client is missing (4), and send hits on
  breakables over the reliable channel (13).

## Not worth it

14 and 15 fix themselves; 16 and 25 need too many coincidences; 18 is only extra traffic; the exact spot where each
item ends up is already corrected.
