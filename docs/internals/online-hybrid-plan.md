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
