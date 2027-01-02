#!/usr/bin/env python3
"""What the level scripts can spawn and wait for, and how much of it the online test runs exercised.

Usage:
  python3 tools/mp_coverage.py inventory [--json]
  python3 tools/mp_coverage.py coverage RUN_LOG... [--level L1_E1] [--json]

The scripts are read and decompiled at run time (tools/luadec.py) from private/assets/raw/default (--assets DIR
for another place). The game runs the .blua files (source in_game_art_360), not the .lua ones that
private/scripts_dec/**/*.dec.lua come from: their objectives differ, so those cannot be used here.

Coverage reads the objective probe (CRASH_MP_OBJECTIVE_PROBE=1):
  [mp][objective] run id=<16 hex> step=<i>                           a step was executed
  [mp][objective] id=<16 hex> obj=<8 hex> step=<i>/<n> t=<ms>        an objective's step count
  [mp][test] forced id=<16 hex>                                      a test satisfied that objective's wait
id is the hash (h = h*65599 ^ c, 64 bits) of the name given to NewObjective, i the index of the step. A spawn
step that ran means its template was spawned; a wait step that ran means the wait was satisfied.

Step indexes against the builder calls of one objective, as measured from the <n> of real runs:
  - one step per call; Done() is none, DO_DisplayMessageDebug is none, DO_TeleportAllPlayers is two;
  - AND()/OR() join the calls on both sides into one step, NOT() joins the call after it.
An objective whose <n> differs from what this rule gives is left out and listed, so a wrong rule shows up.

The current level comes from "[test] event level_start ...: <level> (index n)" or "[test] boot: straight into
level <level>" lines; --level sets it for logs without them.
"""
import argparse
import json
import re
import sys
from collections import Counter
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / 'tools'))
import luadec  # noqa: E402

# Verb -> index of the template among its arguments.
SPAWNS = {
    'DO_SpawnEnemy': 2,
    'DO_SpawnEnemyFromGameLink': 2,
    'DO_SpawnCollectable': 2,
    'DO_SpawnProp': 2,
    'DO_SpawnDropperFromLocator': 2,
    'DO_SpawnLauncherFromLocator': 2,
    'DO_SpawnDropperTargettingPlayer': 2,
}
STEPS_PER_CALL = {'DO_DisplayMessageDebug': 0, 'DO_TeleportAllPlayers': 2}  # default 1
# The jackable kinds (the fight tree sub types, docs/internals/input-and-coop.md), and the bosses.
TITANS = {'Spike', 'Shurtle', 'Sludge', 'Ratcicle', 'Battler', 'Grizzly', 'Roller', 'Parafox', 'Stinky',
          'Eelectric', 'Shellephant', 'Scorporilla', 'Yuktopus', 'UkaUkaBoss', 'NinaSpiderBot'}
BOSSES = {'Yuktopus', 'Tiny', 'NGin', 'UkaUkaBoss', 'NinaSpiderBot'}

CALL_RE = re.compile(r'\s*pObjective:(\w+)\((.*)\)\s*$')
ARG_RE = re.compile(r'\s*("(?:\\.|[^"\\])*"|[^,]*)\s*(?:,|$)')
OBJECTIVE_RE = re.compile(r'NewObjective\("([^"]*)"')
LEVEL_RE = re.compile(r'\[test\] (?:event level_start\b.*?: |boot: straight into level )(\w+)')
RUN_RE = re.compile(r'\[mp\]\[objective\] run id=([0-9A-F]{16}) step=(\d+)')
COUNT_RE = re.compile(r'\[mp\]\[objective\] id=([0-9A-F]{16}) obj=[0-9A-F]+ step=\d+/(\d+)')
FORCED_RE = re.compile(r'\[mp\]\[test\] forced id=([0-9A-F]{16})')


def name_hash(text):
    h = 0
    for c in text.encode():
        h = (h * 65599 ^ (c - 256 if c > 127 else c)) & (2 ** 64 - 1)
    return h


def kind(template):
    """The category a template is counted in."""
    category, _, short = template.rpartition(':')
    if category == 'Characters':
        return 'boss' if short in BOSSES else 'titan' if short in TITANS else 'enemy'
    if category == 'Collectables':
        return 'collectable'
    return 'prop'


def template_of(call):
    verb, args = call
    index = SPAWNS.get(verb)
    return args[index] if index is not None and len(args) > index else None


def steps_of(calls):
    """The game's step array for an objective's builder calls: each step a list of calls."""
    steps, join, prefix = [], False, []
    for call in calls:
        verb = call[0]
        if verb == 'Done':
            continue
        if verb in ('AND', 'OR') and steps:
            steps[-1].append(call)
            join = True
        elif verb == 'NOT':
            prefix = [call]
        else:
            if join:
                steps[-1] += prefix + [call]
            else:
                steps += [prefix + [call] for _ in range(STEPS_PER_CALL.get(verb, 1))]
            join, prefix = False, []
    return steps


def parse_objectives(folder):
    """The objectives of a folder's scripts, in the variant the game loads."""
    objectives = []
    for script in sorted(folder.glob('objectives*')):
        if script.suffix == '.lua' and script.with_suffix('.blua').exists():
            continue
        calls = None
        for line in luadec.decompile(luadec.load(script.read_bytes())):
            for text in line.splitlines():
                if m := OBJECTIVE_RE.search(text):
                    calls = []
                    objectives.append({'name': m.group(1), 'file': script.stem, 'calls': calls})
                elif calls is not None and (m := CALL_RE.match(text)):
                    args = [a[1:-1] if a.startswith('"') else a for a in ARG_RE.findall(m.group(2))]
                    calls.append((m.group(1), args))
    for objective in objectives:
        objective['steps'] = steps_of(objective['calls'])
    return objectives


def read_scripts(assets):
    """{level: its objectives}, and the objectives every level has."""
    folders = [f for f in (assets / 'levels').glob('*') if f.is_dir()]
    if not folders:
        sys.exit(f'no level scripts in {assets / "levels"} (the game files, extracted by tools/assets.py)')
    folders.sort(key=lambda f: (not f.name.startswith('L'), f.name))
    return {f.name: parse_objectives(f) for f in folders}, parse_objectives(assets / 'script' / 'objectives')


def summary(objectives):
    """A level's counts and templates, as the table and the JSON give them."""
    calls = [c for o in objectives for c in o['calls']]
    verbs = Counter(c[0] for c in calls)
    templates = Counter(t for c in calls if (t := template_of(c)))
    spawned = Counter()
    for t, n in templates.items():
        spawned[kind(t)] += n
    mojo = [o for o in objectives if 'mojo' in o['name'].lower()]
    counts = {
        'objectives': len(objectives),
        'enemy': spawned['enemy'], 'titan': spawned['titan'], 'boss': spawned['boss'],
        'collectable': spawned['collectable'], 'prop': spawned['prop'],
        'groups': len({c[1][0] for c in calls if template_of(c)}),
        'Jack': verbs['WAIT_Jack'], 'Jacking': verbs['WAIT_Jacking'],
        'Trigger': verbs['WAIT_TriggerVolume'], 'Interaction': verbs['WAIT_Interaction'],
        'HiddenIdol': verbs['WAIT_HiddenIdolCollected'], 'MojoIdol': verbs['WAIT_MojoRoomIdolCollected'],
        'mojo_objectives': len(mojo), 'mojo_steps': sum(len(o['steps']) for o in mojo),
        'timers': verbs['DO_StartTimer'],
    }
    marks = sorted({c[1][0] for c in calls if template_of(c) and 'boss' in c[1][0].lower()})
    if any(c[0] == 'DO_StartMusic' and 'cue_jack_boss' in c[1] for c in calls):
        marks.insert(0, 'boss music')
    marks += sorted({o['file'] for o in objectives if o['file'] != 'objectives'})
    types = sorted({m for c in calls for a in c[1] for m in re.findall(r'EMojoRoomType_(\w+)', a)})
    return counts, templates, types, marks


def print_inventory(levels, as_json):
    data = {name: summary(objectives) for name, objectives in levels.items()}
    if as_json:
        print(json.dumps({name: {'counts': c, 'templates': dict(sorted(t.items())), 'mojo_room_types': m,
                                 'boss_and_challenge': b} for name, (c, t, m, b) in data.items()}, indent=1))
        return
    columns = list(next(iter(data.values()))[0])
    print('| level | ' + ' | '.join(columns) + ' |')
    print('|---' * (len(columns) + 1) + '|')
    totals = Counter()
    for name, (counts, *_) in data.items():
        totals.update(counts)
        print(f'| {name} | ' + ' | '.join(str(counts[c]) for c in columns) + ' |')
    print('| total | ' + ' | '.join(str(totals[c]) for c in columns) + ' |')
    for name, (_, templates, types, marks) in data.items():
        print(f'\n## {name}')
        for category in ('boss', 'titan', 'enemy', 'collectable', 'prop'):
            found = [f'{t} x{n}' for t, n in sorted(templates.items()) if kind(t) == category]
            if found:
                print(f'- {category}: {", ".join(found)}')
        if types:
            print(f'- mojo room types: {", ".join(types)}')
        if marks:
            print(f'- boss/challenge: {", ".join(marks)}')


def read_log(path, level):
    """(level, id) -> step counts seen, and the executed steps as (level, id, index, forced)."""
    counts, runs, forced = {}, [], set()
    with open(path, errors='replace') as f:
        for line in f:
            if m := RUN_RE.search(line):
                i = int(m.group(1), 16)
                runs.append((level, i, int(m.group(2)), i in forced))
                forced.discard(i)
            elif m := COUNT_RE.search(line):
                counts.setdefault((level, int(m.group(1), 16)), set()).add(int(m.group(2)))
            elif m := FORCED_RE.search(line):
                forced.add(int(m.group(1), 16))
            elif m := LEVEL_RE.search(line):
                level = m.group(1)
    return counts, runs


def coverage(levels, shared, logs, default_level):
    by_hash = {}
    for level, objectives in levels.items():
        table = by_hash[level] = {}
        for o in objectives + shared:
            table.setdefault(name_hash(o['name']), []).append(o)

    ran = {}  # level -> (objective object id, step) -> forced only
    played, unknown, mismatched, run_lines, mapped = set(), set(), {}, 0, 0
    for log in logs:
        counts, runs = read_log(log, default_level)
        chosen = {}  # (level, id) -> the objective, or None
        for (level, i), seen in counts.items():
            candidates = by_hash.get(level, {}).get(i, [])
            fits = [o for o in candidates if len(o['steps']) in seen]
            chosen[level, i] = fits[0] if fits else None
            if candidates and not fits:
                mismatched[level, candidates[0]['name']] = (sorted(seen), [len(o['steps']) for o in candidates])
        for level, i, index, was_forced in runs:
            run_lines += 1
            candidates = by_hash.get(level, {}).get(i, [])
            objective = chosen[level, i] if (level, i) in chosen else (candidates[0] if len(candidates) == 1 else None)
            if not candidates:
                unknown.add((level or '?', f'{i:016X}'))
                continue
            played.add(level)
            if not objective:
                continue
            if index >= len(objective['steps']):
                mismatched[level, objective['name']] = ([f'step {index}'], [len(objective['steps'])])
                continue
            mapped += 1
            steps = ran.setdefault(level, {})
            key = id(objective), index
            steps[key] = steps.get(key, True) and was_forced

    report = {'run_lines': run_lines, 'mapped': mapped, 'levels': {},
              'unknown_ids': sorted(f'{level} {i}' for level, i in unknown),
              'mismatched_objectives': {f'{level} {name}': {'game': g, 'script': s}
                                        for (level, name), (g, s) in sorted(mismatched.items())}}
    for level, objectives in levels.items():
        if level not in played:
            continue
        steps = ran.get(level, {})
        total, done, forced = Counter(), Counter(), Counter()  # waits by type
        templates, exercised = set(), Counter()
        spawn_steps = spawn_run = 0
        never, partial = [], {}
        for o in objectives:
            reached = [n for n in range(len(o['steps'])) if (id(o), n) in steps]
            if o['steps'] and not reached:
                never.append(o['name'])
            elif len(reached) < len(o['steps']):
                partial[o['name']] = f'{max(reached) + 1}/{len(o["steps"])}'
            for n, step in enumerate(o['steps']):
                hit = (id(o), n) in steps
                negated = False
                for verb, args in step:
                    if verb.startswith('WAIT_'):
                        wait = ('NOT ' if negated else '') + verb
                        total[wait] += 1
                        done[wait] += hit
                        forced[wait] += hit and steps[id(o), n]
                    negated = verb == 'NOT'
                    if t := template_of((verb, args)):
                        templates.add(t)
                        spawn_steps += 1
                        spawn_run += hit
                        exercised[t] += hit
        hit_templates = {t for t, n in exercised.items() if n}
        report['levels'][level] = {
            'templates': [len(hit_templates), len(templates)],
            'spawn_steps': [spawn_run, spawn_steps],
            'objectives': [len(objectives) - len(never), len(objectives)],
            **{f'{k}s': {'exercised': {t: exercised[t] for t in sorted(hit_templates) if kind(t) == k},
                         'never': sorted(t for t in templates - hit_templates if kind(t) == k)}
               for k in ('titan', 'boss')},
            'waits': {w: {'run': done[w], 'total': total[w], 'forced': forced[w]} for w in sorted(total)},
            'exercised': {t: exercised[t] for t in sorted(hit_templates)},
            'never_spawned': sorted(templates - hit_templates),
            'objectives_never_run': never,
            'objectives_partly_run': partial,
        }
    report['levels_not_run'] = [n for n, o in levels.items() if n not in played and summary(o)[1]]
    return report


def print_coverage(report):
    def listed(names, limit=12):
        return ', '.join(names[:limit]) + (f', ... {len(names) - limit} more (--json)' if len(names) > limit else '')

    print(f'{report["mapped"]}/{report["run_lines"]} executed step lines mapped to a script call')
    for name, lv in report['levels'].items():
        print(f'\n## {name}')
        print('- templates {}/{}, spawn steps {}/{}, objectives started {}/{}'.format(
            *lv['templates'], *lv['spawn_steps'], *lv['objectives']))
        for k in ('titan', 'boss'):
            found = [f'{t} x{n}' for t, n in lv[f'{k}s']['exercised'].items()]
            never = lv[f'{k}s']['never']
            if found or never:
                print(f'- {k}s spawned: {", ".join(found) or "none"}; never: {", ".join(never) or "none"}')
        print('- waits satisfied: ' + ', '.join(
            f'{w} {c["run"]}/{c["total"]}' + (f' ({c["forced"]} forced)' if c['forced'] else '')
            for w, c in lv['waits'].items()))
        if lv['never_spawned']:
            print('- never spawned: ' + ', '.join(lv['never_spawned']))
        if lv['objectives_never_run']:
            print('- objectives never run: ' + listed(lv['objectives_never_run']))
    print('\nlevels not run: ' + (', '.join(report['levels_not_run']) or 'none'))
    if report['unknown_ids']:
        print(f'objective ids in no script: {listed(report["unknown_ids"], 6)}')
    for name, n in report['mismatched_objectives'].items():
        print(f'STEP COUNT MISMATCH {name}: game {n["game"]}, script {n["script"]} (left out)')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument('--json', action='store_true')
    common.add_argument('--assets', type=Path, default=ROOT / 'private' / 'assets' / 'raw' / 'default')
    commands = parser.add_subparsers(dest='command', required=True)
    commands.add_parser('inventory', parents=[common])
    run = commands.add_parser('coverage', parents=[common])
    run.add_argument('logs', nargs='+', type=Path)
    run.add_argument('--level', help='the level of logs that do not say it')
    args = parser.parse_args()
    levels, shared = read_scripts(args.assets)
    if args.command == 'inventory':
        print_inventory(levels, args.json)
        return 0
    report = coverage(levels, shared, args.logs, args.level)
    if args.json:
        print(json.dumps(report, indent=1))
    else:
        print_coverage(report)
    return 0 if report['mapped'] else 1


if __name__ == '__main__':
    sys.exit(main())
