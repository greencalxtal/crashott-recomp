#!/usr/bin/env python3
"""Compares two sim_state.txt of the lockstep test bench (profiles sim_a and sim_b) step by step.

    python tools/sim_compare.py a/sim_state.txt b/sim_state.txt
"""
import struct
import sys


def steps(path):
    """Yields (step, header words, {actor: transform words}) rebuilt from the changes."""
    state, header = {}, None
    with open(path, errors="replace") as f:
        for line in f:
            words = line.split()
            if words and words[0] == "S" and len(words) == 9:
                if header:
                    yield header, state
                header = words
            elif len(words) == 17:
                state[words[0]] = words[1:]
            elif len(words) == 2 and words[1] == "gone":
                state.pop(words[0], None)


def distance(a, b):
    """Largest difference of the position (words 12-14) and of the rotation."""
    f = lambda h: struct.unpack(">f", bytes.fromhex(h))[0]
    pairs = [abs(f(x) - f(y)) for x, y in zip(a, b)]
    return max(pairs[12:15]), max(pairs[:12])


def main(a_path, b_path):
    first, last, compared = {}, {}, 0
    sets_differ = rand_differs = None
    for (ha, a), (hb, b) in zip(steps(a_path), steps(b_path)):
        compared += 1
        step = int(ha[1])
        if rand_differs is None and ha[3] != hb[3]:
            rand_differs = step
        if sets_differ is None and a.keys() != b.keys():
            sets_differ = step
        for name in a.keys() & b.keys():
            if a[name] != b[name]:
                first.setdefault(name, step)
                last[name] = distance(a[name], b[name])
        players = ha[7:9]
    print(f"steps compared {compared} ({compared / 60:.0f} s)")
    if not compared:
        return 1
    print(f"rand() differs from step {rand_differs}; actor sets differ from step {sets_differ}")
    print(f"actors that ever differed: {len(first)}")
    for name, step in sorted(first.items(), key=lambda item: item[1])[:10]:
        who = " P1" if name.lstrip("0") == players[0] else " P2" if name.lstrip("0") == players[1] else ""
        position, rotation = last[name]
        print(f"  {name}{who}: from step {step}, last gap: position {position:.4f}, rotation {rotation:.4f}")
    return 1 if first or sets_differ is not None else 0


if __name__ == "__main__":
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(main(sys.argv[1], sys.argv[2]))
