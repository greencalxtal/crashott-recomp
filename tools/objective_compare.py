#!/usr/bin/env python3
"""Compare the objective steps a host and a client executed (CRASH_MP_OBJECTIVE_PROBE=1).

Usage: python3 tools/objective_compare.py HOST_run.log CLIENT_run.log [--tail N]

Reads the "[mp][objective] run id=<16 hex> step=<i>" lines. The client follows the host, so for every objective
its steps must be the host's, in order; up to N at the end (default 3) may still be on their way when the run is
cut off. A level watcher objective loops over its steps all the time (the host ran more than twice as many steps
as its highest step index + 1): there, one list being the start of the other counts as behind, however far.
Exit code 0 if so, 1 otherwise (also when a log has no such line).
"""
import re
import sys
from pathlib import Path

LINE_RE = re.compile(r'\[mp\]\[objective\] run id=([0-9A-F]{16}) step=(\d+)')


def names():
    """hex id -> script name, from the decompiled scripts (tools/luadec.py all), when they are there."""
    found = {}
    for f in (Path(__file__).resolve().parent.parent / 'private' / 'scripts_dec').rglob('*.dec.lua'):
        for name in re.findall(r'NewObjective\("([^"]+)"', f.read_text(errors='replace')):
            h = 0
            for c in name.encode():
                h = (h * 65599 ^ (c - 256 if c > 127 else c)) & (2 ** 64 - 1)
            found[f'{h:016X}'] = name
    return found


def parse(path):
    steps = {}
    with open(path, errors='replace') as f:
        for line in f:
            m = LINE_RE.search(line)
            if m:
                steps.setdefault(m.group(1), []).append(int(m.group(2)))
    return steps


def looping(steps):
    return bool(steps) and len(steps) > 2 * (max(steps) + 1)


def main():
    args = sys.argv[1:]
    tail = 3
    if '--tail' in args:
        i = args.index('--tail')
        tail = int(args[i + 1])
        del args[i:i + 2]
    if len(args) != 2:
        print(__doc__)
        return 2
    host, client = parse(args[0]), parse(args[1])
    if not host or not client:
        print(f'NO DATA: host objectives {len(host)}, client objectives {len(client)}')
        return 1
    label = names()
    same = behind = 0
    bad = []
    for k in sorted(set(host) | set(client)):
        h, c = host.get(k, []), client.get(k, [])
        if h == c:
            same += 1
        elif h[:len(c)] == c and len(h) - len(c) <= tail:
            behind += 1
        elif looping(h) and (h[:len(c)] == c or c[:len(h)] == h):
            behind += 1
        else:
            pos = next((i for i in range(min(len(h), len(c))) if h[i] != c[i]), min(len(h), len(c)))
            bad.append(f'  {label.get(k, k)}: host ran {len(h)}, client {len(c)}, differ from #{pos}: '
                       f'host {h[pos:pos + 8]} client {c[pos:pos + 8]}')
    total = sum(map(len, host.values()))
    print(f'host steps {total}, client steps {sum(map(len, client.values()))}; objectives identical {same}, '
          f'client a few behind {behind}, different {len(bad)}')
    print('\n'.join(bad[:30]))
    print('RESULT: DIFFERENCES FOUND' if bad else 'RESULT: MATCH')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
