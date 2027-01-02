# Online connection: phased plan

Status as of 31 December 2026, branch `online-conexion` (uncommitted changes included), checked against the code. The
round 1 tests are unit tests (`tests/unit/native_tests.cpp`) and `tests/online/security.py`; there is no test of a match
joined from another network yet. Lines in `runtime/online/`.

## Today

- Host: MULTIPLAYER > HOST GAME; the code is shown by default on the waiting screen or in the HUB lobby; SELECT (BACK)
  hides or shows it. Guest: FIND GAME > SERVER LIST (local network) or ENTER CODE (code or `IP[:port]`), with a 6 s wait.
- The code carries all of the host's addresses (up to 6), the port and the match identifier, with a CRC-32 check
  (`mp_code.cpp`). Details in `multiplayer.md`, "Joining".
- UPnP opens UDP 47810 with a 2 h lease and removes it when the session closes. STUN from Google/Cloudflare for the
  public IP. Discord: local. GitHub for updates. There is no own server or relay (removed in this branch).
- No direct remote code execution path has been seen in a normal match.

## Usability problems (status)

1. While it checks the internet, the code only gives the local addresses: not reviewed in this round.
2. "Internet: open" only means the router accepted; nobody tests inbound access from outside. Pending.
3. Errors with no way out: partly done; the rejection reasons state the next step (VPN, firewall, UDP 47810).
4. After a failure, the field keeps what was typed: done. A wrong password is still reported as WRONG PASSWORD.
5. Copy and paste the code: done (RB copies the code; Ctrl+V and LB in the field).
6. Languages: done for the new texts (the seven in `settings::Tr`); the rest not reviewed.
7. Different versions: done. A code from another version with a good CRC says "update the game"; the lobby says
   DIFFERENT VERSION. Codes of 7 or 10 letters: there are no longer two formats, now only one.
8. The IP is not shown on screen: done (the code is shown by default and SELECT hides it; logs and the Discord secret
   do not include it).

## Security

| Severity | Issue | Status |
|---|---|---|
| High | `HostReceive` accepts inputs by player number, without checking the address | done (hybrid channel packets, `mp_net.cpp`) |
| High | ROSTER sends each player's `token` to everyone | done (protocol 20: each player gets only their own) |
| Medium | FNV password with no salt and no attempt limit; traffic neither encrypted nor authenticated | pending (phase 3) |
| Medium | Discord: codes and IPs in the logs | done (the join secret is not logged) |
| Medium | Ports that may stay open after an abrupt close | pending (phase 0C) |
| Medium | The updater checks a SHA-256 published in the same release | pending |
| Low/medium | SSDP accepts any address on the local network; names not sanitized; level range not checked | done for names and level; SSDP not reviewed |

Test commands still let the host run Lua on a client started with `CRASH_MP_TEST` (`RunLuaCode` in `mp_test.cpp`):
pending (phase 0D). Suspicion: SIGPIPE protection is missing in `mp_nat.cpp`: pending (phase 0C).

## Phase 0: security

- 0A `mp_net.cpp`: done. Inputs only from the player's address.
- 0B `mp_lobby.cpp`: done for ROSTER (tokens), names (`CleanName`), player and level, and a cap of 16 in the list.
  Pending: password attempt cap.
- 0C `mp_nat.cpp`: pending: renew and close ports, SIGPIPE, maximum time.
- 0D: pending: exclude test commands from public builds.

## Phase 1: interface (initial idea)

Replaced by round 1 below.

## Next phases

- 2: NAT-PMP, port seen by STUN, and IPv6. No server; does not solve every carrier network.
- 3: secret key in the code and traffic authenticated and encrypted with a well-known library.
- 4: own self-hostable server for hole punching and as a fallback. Secret rooms, limits, and forwarding only to the
  recipient. The previous relay was removed; nothing from it is carried over.

## Round 1 (branch `online-conexion`): joining by IP

Why Tailscale failed: the host only showed the local or public IP; the menu did not let you type "." or ":"; an IP
without dots was read as a code; the list uses broadcast, which Tailscale does not carry.

| Item | Files | Status |
|---|---|---|
| S1 | `mp_net.cpp`, `mp.h` | done: relay and `SendToDirect` removed; inputs only from the player's address |
| S2 | `mp_lobby.cpp` | done: ROSTER with own tokens, clean names, level and players validated |
| A | `mp_addresses.h`, `_win32.cpp`, `_posix.cpp` | done: active IPv4, no loopback, link-local or multicast; Docker, VM and WSL at the end |
| B | `gpu/window*`, `kernel/pc_input.cpp`, `settings/keyboard.*` | done: copy, paste (Ctrl+V, LB), "." and ":" |
| C | `settings/settings.*` | not done: no recent addresses |
| D | `mp_lobby.*` | partly: one code with all addresses, queries all at once, different version visible. No recent list |
| E | `mp_menu.cpp`, `config/run.toml` | partly: ENTER CODE accepts IP[:port]. JOIN is not a single list: SERVER LIST and ENTER CODE remain |
| F | `mp_menu.cpp` | not done: HOW TO JOIN |
| G | `multiplayer.md`, this file | done in this pass |

Pending to close the round: C, F, the single list (E), and checking it with two machines over Tailscale, with
`tests/online/security.py` and the scenarios in `tests/online/`, before the round is accepted.
