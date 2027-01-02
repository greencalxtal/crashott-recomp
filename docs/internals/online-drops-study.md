# Study: drops and progression online (29-12-2026)

Question: how do we guarantee that drops, and what depends on them, match on both machines?

Lockstep is discarded (it caused too many problems) and is not an option here.

## Conclusion

The problem is not only drops. The hybrid mode runs the game's objectives on both machines, each on its own. The
proposal is that **the host decides when each objective advances and the client follows it**. The game has a single
place where this happens.

I do not recommend replicating the creation of each drop: it fixes what is seen, but the story can still diverge.

## What depends on drops in this game

From the decompiled `objectives.lua` of the 20 `L*` levels.

| What | Where | Depends on |
|---|---|---|
| Combat that waits for a `c_freeJack` to be picked up (and respawns it 12 s later) | `L2_E2Combat5` | `WAIT_NumActorsInGroup` |
| Mojo room challenges "collect everything" | `L1_E4`, `L3_E4`, `L5_E1` | `WAIT_NumActorsInGroup` |
| Mojo challenges by amount | mojo rooms | local counter `FakeMojoCount` |
| Hidden voodoo dolls | 61 waits | `WAIT_HiddenIdolCollected` |
| Crash upgrades | engine (`CRequirementMojoUpgradeValue`) | accumulated mojo |
| Required kills | 60 waits | local counter `FODDERKILLED` |

I found no main objective in the scripts that asks you to pick up an item dropped by an enemy, apart from the free
jack. There may be one in native code, which I did not review in depth. The hidden voodoo dolls are optional
([crashmania](https://www.crashmania.net/en/encyclopedia/voodoo-dolls/)).

## Why they diverge today

1. Each machine decides when an objective advances. Triggers use the players' positions
   (`MID_POINT_OF_ALL_ACTIVE_PLAYERS`), and the remote player is interpolated, with a delay.
2. If the client picks something up, the host does not find out: there is no pickup message.
3. `ApplyRemovals` (added in this branch) deletes on the client the enemies the host no longer has. Deleting is not
   killing: according to the code, there is no drop and no kill count. Inference, not measured.
4. The 7 collectables that only the host had fit the above. Also an inference.

## How others solve it

What the pages I read say. None of them explains in detail how a pickup is resolved.

| Project | Model | Useful idea |
|---|---|---|
| [sm64coopdx](https://github.com/coop-deluxe/sm64coopdx) | each object has an owner (the closest player) | same ids and seed on every machine ([sync_object.c](https://raw.githubusercontent.com/coop-deluxe/sm64coopdx/main/src/pc/network/sync_object.c)) |
| [Anchor](https://github.com/garrettjoecox/anchor) (Zelda OoT) | each client runs its own game; the server relays | obtained items and flags are shared, not actors; a player who joins late loads another player's state |
| [Skyrim Together](https://wiki.tiltedphoques.com/tilted-online/technical-documentation/overview.md) | server with partial authority | the server numbers the entities; each one is local on one machine and remote on the others |

Anchor's idea fits best: share progress and collected items, not each actor. It is harder here, because those
projects start from code with names and we start from recompiled code.

## How an objective advances (read from the assembly)

`CObjectiveManager::vf10` (`sub_8220AC38`) updates each active objective with `sub_822009A0`:

- An objective is a list of steps (waits `WAIT_` and actions `DO_`). `+40` points to the current step and `+28` to
  the end.
- For each step it calls `vf01` (done?). If it returns 1, it calls `vf02` (run) and moves to the next step.
- An objective reset clears a bit at `+44` and breaks the loop.

By replacing that function on the client, you control everything an objective decides: kills, triggers, pickups and
counters. Still to check: how to identify an objective by name on both machines, and that skipping a step's wait does
not leave anything half-done.

## Options

| | Story | Visible drops | Work | Main risk |
|---|---|---|---|---|
| **1. The host directs the objectives, plus real pickups and kills** | same on both | same, except for a network delay | medium-high | forcing a step from outside can leave state half-done |
| 2. Replicate only named flags and counters | same for what is covered | unchanged | medium | triggers and actor groups are left out |
| 3. Replicate drop creation | can diverge | same | medium-high | duplicates; does not solve the underlying problem |

I recommend option 1. Option 2 is the fallback if option 1 fails at step 2.

## Plan

| Step | What is done | Accepted when |
|---|---|---|
| 1. Observe | log each step change (objective, index) on both machines, without changing the game | each objective is identified the same way on both, and the points of divergence are visible |
| 2. Follow the host | the host sends step changes over the reliable channel; the client does not advance on its own | `L1_E1` (first combat) and `L2_E2Combat5` reach the same state in 5 runs with delay and loss |
| 3. Pickups | whoever picks up notifies the host, the host confirms, and both remove the object | picking up on the client advances the objective on both |
| 4. Kills | replace the removal with the game's death (`LandHit`) | the client drops items and counts the kill |
| 5. Recovery | realign after a disconnect or a late join (see `CObjectiveManager::CSaveGameHandler`) | a client joining mid-level ends up on the same step |

Step 3 is required if step 2 is done: without it, if the client picks up the free jack, the host keeps waiting and the
match gets stuck.

## Step 1: done (29-12-2026)

Tools: `CRASH_MP_OBJECTIVE_PROBE=1` (logs each step change), `tools/objective_compare.py HOST CLIENT` and
`tools/dev_lua/mp_objective_clear.lua`. Profiles `mp_m3_host` + `mp_m3_client`, hybrid mode, one PC.

- Identity: the 64-bit number at `objective+8` is the digest of the name (`h = h*65599 ^ c`). The 136 objectives
  match on host and client, and 135 translate to their name. `+16` is only a counter.
- Normal run: all 136 with the same step sequence, but the story barely advances (nobody kills the enemies), so it
  does not prove they stay the same.
- First combat group emptied only on the client, or only on the host: in both cases `L1_E1_Combat1` finishes on the
  client (6/6) and keeps waiting on the host (5/6).
- The cause is `ApplyRemovals`: the client deletes enemies the host does not have, its group drops to zero and its
  objective advances. It must be removed or limited in step 2.
- On the side that empties the group, `L1_E1_Combat1` goes back from step 5 to 3 and respawns enemies. Step 2 must
  accept an objective moving backwards.

The time offset between the two has not been measured: the probe counts from the first line of each process.

## Steps 2 to 5: implemented (29-12-2026)

| What | How | Where |
|---|---|---|
| Objectives | the host runs and sends each step; the client runs only those, including when an objective moves backwards | `mp_objectives.cpp` |
| Transport | its own reliable, ordered stream, with a separate test (`tools/tests/mp_events_test.cpp`) | `mp_events.cpp` |
| Late join | the host keeps the level's log and sends all of it to the client that announces itself | `mp_objectives.cpp` |
| Renumbered enemies | the client matches its copy to the host's (same class, closest one) | `PairCharacters` |
| Deaths and breakables | what the host no longer has dies through the game's death; it is only deleted if that is not possible | `ApplyRemovals` |
| Client pickups | notifies the host; if the host's copy does not pick it up, the object is moved to it | `ApplyPickups` |
| Client's own orbs | the ones the host never had are no longer deleted | `CompareDigest` |
| MULTIPLAYER menu | hybrid mode is the default (`CRASH_MP_MODEL=mirror` returns to the previous one) | `mp_hybrid.cpp` |

Tested with two windows on one PC: `mp_m3_*` (L1_E1, and the same start on L2_E2, L3_E4 and L5_E1) and
`mp_lobby_host` + `mp_lobby_c1` (with one client), with and without 80 ms of delay and 5 % loss, and a client that
joins 45 s late. In every run of the final version of the objectives, the client ran the same steps as the host
(except the last ones, still in flight when the run was cut).

## What is not tested

- Real play with controllers: the tests push the level with scripts and an automatic hit.
- A full level to the end, and moving from one level to the next in the same session.
- Two PCs over a real network, and the Windows build.
- Whether a pickup needed for the story (the free jack in `L2_E2Combat5`) works when the client picks it up.
- Dying and restarting from a checkpoint; leaving and rejoining the match.

## What still differs

- Orbs dropped by enemies belong to each machine: each player picks up their own, and the mojo totals may not match.
- Some minor actor differences remain (projectiles, accessories).
