# Online co-op: hybrid plan (lockstep replacement)

Goal: online co-op that feels like same-screen couch co-op, with each player using their own camera. Up to 4 players in the future. Lockstep is kept only as diagnostic/experiment, not the main path.

## Non-negotiables

- No visible divergence of Crash positions/poses/actions between machines. What one player sees is the same world state as others (same-screen couch co-op feel).
- Everyone stays in the same place on level change, challenge entry, or cinematic: teleport/warp all players to the same anchor.
- Must tolerate imperfect network (latency/jitter/loss) and machine stalls better than lockstep.
- Must not require bit-identical simulation across machines.

## Why not lockstep

Lockstep gave identical sim but required full determinism. Measured failures: camera/cull/fade affected sim (fixed), D3D fence wait caused nondeterministic 2s loader release (fixed), and harsh lag/freeze still produced desyncs. It is too fragile for bad networks/machine stalls and for a closed recompiled engine.

## Chosen model

**Host-authoritative world + authoritative replicated player state + input sending.**

- The host owns the "truth" for gameplay state.
- Clients send inputs (buttons/stick/actions) with tick numbers.
- Host applies inputs in tick order and simulates/advances gameplay.
- Host broadcasts authoritative snapshots/events (player transforms/anim/state, enemies, mounts, props, triggers).
- Clients render authoritative state (interpolated between snapshots for smooth display). No client-owned divergent Crash position.

### Position rule (same-screen feel)

To avoid different Crash positions, the displayed Crash transform is authoritative, not locally predicted physics. This means:
- Local input is sent immediately; visible movement reflects host-applied result.
- Input-to-motion latency is RTT/2 + buffer (needs tuning). LAN: small. Internet: visible but consistent.
- Camera may remain locally responsive; the Crash itself must not diverge.

(If later needed, prediction can be added only as camera/animation hinting, never as authoritative position.)

## Authority table

| Entity / system | Owner | Replication |
|---|---|---|
| Local player input | owning client | reliable/timed input packets to host |
| Crash player transform/anim/action state | host (after applying input) | snapshot delta, high priority |
| Remote players (proxies) | host state | interpolated render only |
| Enemies/NPC/AI | host | snapshot delta |
| Mounts/titans/jacks | host arbitrates; rider provides input intent | reliable events + state snapshot |
| Breakables/pickups/props | host | reliable spawn/despawn/change events + snapshot |
| Triggers/level progress/cutscenes | host | reliable events |
| Zone/challenge transition | host | reliable event + teleport all players to anchor |
| Pause/menu | host | reliable event (policy TBD) |

## Protocol

- UDP transport (reuse `mp_net.cpp`).
- Two channels:
  - **Unreliable sequenced**: snapshots (latest wins), inputs (recent window resent).
  - **Reliable ordered**: join/leave, zone change, spawn/despawn, jack/mount, cutscene, resync.
- Every packet carries tick/seq/ack bitfield.
- Snapshot rate target: 20-30 Hz; interpolation buffer 100-150 ms (tunable).
- Input rate: every local tick (60 Hz) or bundled.
- Max players: 4 (reserve IDs/slots now).

## Phases

### Phase 0 — Foundation (first)
1. Document current replication paths (`mp_net`, `mp_players`, `mp_stream`, `mp_actions`).
2. Add protocol header/types: tick, seq, ack, reliable/unreliable channel, player slot IDs (0-3).
3. Add host/client role model that does not depend on lockstep.
4. Add net harness mode (reuses 2-process local test, lag/loss/freeze) measuring consistency/position error, not bit-identical sim.

### Phase 1 — Authoritative players (core)
1. Client sends input packets (tick + buttons/stick).
2. Host applies inputs to the correct player slot.
3. Host broadcasts authoritative player states (pos/rot/anim/action/mount id).
4. Clients render remote and local players from authoritative state (smoothed).
5. Remove local divergent position ownership; no two different visible positions.
6. Verify 2 players, then 4 slots.

### Phase 2 — World sync
1. Host-owned enemy/NPC snapshot replication (priority/nearest).
2. Breakables/pickups/props: reliable events + periodic state.
3. Spawn/despawn IDs stable across machines.
4. Zone/challenge/cinematic: host event + teleport everyone to same anchor.

### Phase 3 — Combat/mounts
1. Jack/mount/dismount as reliable events with host arbitration.
2. Stun/hit/damage events authoritative from host.
3. Mount rider input forwarded; mount transform replicated.

### Phase 4 — Robustness
1. Full snapshot resync on join, desync signal, or zone load.
2. Freeze/disconnect handling: timeout, pause/reconnect policy, resync.
3. Metrics/log overlay: RTT, loss, jitter, correction count, snapshot bytes.

### Phase 5 — Product
1. Lobby/menu host+join.
2. Per-player camera/HUD.
3. 2 real PCs (Windows/Linux), bad-network tests.

## Tests (every phase)

- 2 local processes, simulated lag/jitter/loss/freeze (extend `tools/lockstep_test.py`).
- Assertions: no position divergence beyond interpolation epsilon; same zone/progress/events.
- Scenarios: walk/fight, jack titan, breakables, zone change, cinematic, 5s freeze, 10% loss.
- Later: 3-4 players.

## Immediate next implementation steps

1. Write this plan in repo (done).
2. Add/extend net test harness for "position error" reporting mode.
3. Introduce protocol structs/channel IDs in `runtime/online/`.
4. Prototype host-applied input + authoritative player transform broadcast for 2 players.
5. Keep lockstep code behind flag for diagnosis.
