# Online co-op: predictive plan (lockstep replacement)

Goal: online co-op that feels like same-screen couch co-op, with each player using their own camera. Up to 4 players. No visible input latency for the local player. Lockstep is diagnostic only.

## Non-negotiables (as requested)

- No visible input latency: local Crash responds instantly.
- Fully predictive feel (It Takes Two style).
- No gameplay desync (same game outcome/state), and no obvious teleport/correction of Crashes.
- Everyone stays in the same place on level change, challenge entry, or cinematic: teleport/warp all players to the same anchor.
- Must tolerate latency/jitter/loss/machine stalls better than lockstep.
- Must not require bit-identical simulation.

## Reality constraint (important)

With network latency, two machines cannot show the exact same remote-character position at the same millisecond without delaying local input. The practical "couch co-op" solution is:
- **Your Crash = instant local prediction** (zero input latency).
- **Other Crashes = remote proxies** interpolated/smoothed from network state (small visual lag acceptable, no snapping).
- **Shared world = host-authoritative** so gameplay state is consistent.

This avoids gameplay desync while keeping controls instant. "No different positions" is enforced as: no persistent divergence, no teleport corrections, same authoritative world events/outcomes.

## Chosen model

**Predictive local player + host-authoritative shared world + replicated remote proxies.**

- Each client owns its local Crash input/feel: apply input immediately.
- Client sends inputs (tick stamped) to host.
- Host runs authoritative world simulation (enemies, props, breakables, triggers, progression, combat arbitration).
- Host broadcasts snapshots/events.
- Remote Crashes are rendered from snapshot interpolation + dead-reckoning; corrections are smoothed.
- Local Crash is reconciled only when host rejects an impossible state (rare); normal case no correction.

## Authority table

| Entity / system | Owner | Replication |
|---|---|---|
| Local player input/feel | owning client | input packets to host (tick+seq) |
| Local player immediate movement | owning client (predicted) | state sent to host; host validates |
| Remote player visual | network proxy | interpolation/extrapolation from snapshots |
| Enemies/NPC/AI | host | snapshot delta |
| Mounts/titans/jacks | host arbitrates; rider input owner sends intent | reliable events + state snapshot |
| Breakables/pickups/props | host | reliable events + snapshot |
| Triggers/level progress/cutscenes | host | reliable events |
| Zone/challenge transition | host | reliable event + teleport all players to same anchor |
| Pause/menu | host | reliable event |

## Protocol

- UDP (`mp_net.cpp`).
- Unreliable sequenced: inputs (rolling window), snapshots (latest wins).
- Reliable ordered: join/leave, zone/cinematic, spawn/despawn, jack/mount, pickups, resync.
- Header: magic/version/channel/msg/slot/seq/ack/ackBits/tick.
- 4 player slots reserved.
- Snapshot 20-30 Hz, interp buffer 100-150 ms, input 60 Hz.
- Quantize transforms to reduce bandwidth.

## Phases

### Phase 0 — Foundation
1. Freeze lockstep as diagnostic only.
2. Authority table + protocol types (`mp_proto.h`) + channel/reliability.
3. Net harness for lag/loss/freeze measuring correction count, position error, event consistency.

### Phase 1 — Instant local player, remote proxy
1. Local Crash: apply input locally every tick (no wait).
2. Send input packets with tick/seq.
3. Receive remote player snapshots and render proxy with interpolation.
4. Smooth correction for remote proxy only; no hard snap except teleport/resync.
5. Keep camera local.

### Phase 2 — Host-authoritative shared world
1. Host simulates/owns enemies, breakables, pickups, props.
2. Replicate by priority/distance; stable entity IDs.
3. Reliable events for spawns/despawns/state changes.

### Phase 3 — Combat/mounts/cutscenes
1. Jack/mount/dismount reliable events, host arbitration.
2. Hit/stun/damage host-authoritative.
3. Zone change/cinematic: reliable event, teleport all to same anchor.

### Phase 4 — Robustness
1. Full resync snapshot on join/reconnect/zone load/desync signal.
2. Freeze handling: timeout + reconnect/resync (no silent divergence).
3. Metrics overlay/log.

### Phase 5 — Product
1. Lobby/menu, 4-player slots.
2. Per-player HUD/camera polish.
3. Real 2-PC tests.

## Immediate next steps

1. Keep plan in repo (done).
2. Implement reliable/unreliable channel layer over `mp_net`.
3. Implement local-input immediate apply path for slot owner.
4. Implement snapshot encode/decode + proxy interpolation for remote Crashes.
5. Add host arbitration hooks for world entities.

## Status: world digest (phase 2 diagnostics)

- `CRASH_MP_DIGEST_MS` (default 2000, 0 = off, hybrid only): the host sends every actor's name, hitpoints, class
  (controller vtable) and position as `Msg::WorldDigest` (chunks of 32, unreliable). A client compares it with
  its own actors (`CompareDigest`, mp_net.cpp) and logs `[mp][world] digest ...`. A difference seen on two
  digests in a row is "persistent" and is the only one named.
- Class names: the vtable address to a name through `private/symbols/rtti.json` (`classes[].vtables[].address`).
- Measured with `mp_m3_host` + `mp_m3_client` (hybrid, L1_E1 first fight), client view, after the fight:
  - `82016A6C` Collectable: 7 on the host, none on the client (mojo/drops spawned by the host's kills and never
    spawned on the client). Persistent.
  - `82017D5C` Fodder: 1-2 on the client at hitpoints 0.0, gone on the host (killed there, still alive here).
  - `8201662C` Accessory: 1-2 on the client the host does not have.
  - Idle (`mp_planta_*`): 439 vs 438-439 actors, no persistent difference.
- Spawn crash (solved as a test problem, not in the game): the objective in `tools/dev_lua/mp_spawn_test.lua`
  crashed about 12 s in when it spawned Ratcicle, BratGirl, Snipe, Sludge or Battler in L1_E1, in
  `CPlaySequenceLayer::vf12` (Ratcicle, Sludge, Battler) or `sub_8224B9A8` (Snipe, BratGirl). Each type alone
  crashes; a lone Spike runs, with or without the `NIS_20` argument. The crash happens before the teleports. The
  script now spawns two Spikes only; the root cause (a sound registry entry missing for those types) is open.
- Spawns are not replicated yet: with the Spike script on the host, the client has no spawned Strong (82017E5C)
  at all (persistent `onlyHost=2`).
- Next (phase 2): reliable events for collectable spawn/removal and for a client's removal of actors the host
  has gone (membership from the digest), then the spawns of breakable drops.

## Status: destroy probe and client removals

- `CRASH_MP_DESTROY_PROBE=1` (mp_sim.cpp, hybrid or not): logs every delete request (`sub_820919F0`) and every
  CActor destructor (`sub_82090B20`): name, class, place, and the guest caller. Caller names come from
  `diag::DescribeHostAddress`, because `ctx.lr` is 0 (`skip_lr` in config/Crash.toml).
- Measured with `mp_m3_host` + `mp_m3_client`: a host pickup leaves through `Collectable::vf25` (sub_82151A50) and
  `sub_821514E0`, both into the delete request `sub_820919F0`. Chiratta and other enemies: no Fodder died in that
  run, so the Fodder death path (`NPCBase::vf14`, sub_82166440, planned from code) is not yet confirmed.
- Client removal (mp_net.cpp, `ApplyRemovals`): a local Collectable or Fodder that the host lacks in two digests in
  a row is removed with the same delete request, looked up again from the live lists. Seen once in a 75 s run, no
  crash. Host-only collectables (drops the host made from kills) are still missing on the client: spawn
  replication is the next step.

## Status: spawns are not the problem; drops are

- With the same spawn script on both windows (`mp_spawn_c` now runs `mp_spawn_test.lua`), the world digest
  converges: 441 = 441, no persistent mismatch after about 6 s. The earlier "invisible titan" was the test,
  which ran the script on the host only. Real play runs the objectives on both machines.
- `mp_m3_host` + `mp_m3_client` (75-90 s fight, hybrid): 0 crashes. The digest shows the remaining divergences:
  seven host-only Collectables (`82016A6C`, drops from the host's kills) for about 6 s, one host-only Accessory
  (`8201662C`) early, and client-only Fodder removed by `ApplyRemovals`. It ends 439 = 439.
- Still open: drops the host creates from kills, which the client does not create at the same time (sub_821A7590
  path), and accessories. Next step if drops must match: host-authoritative spawn events for drops, which needs
  the spawn replay design in the Sonnet plan (sub_821363E8 with the same arguments on the client).
