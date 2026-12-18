#!/usr/bin/env python3
"""Summarise operation-census JSON files (src/op_census.h, TURN_ANATOMY.md).

    tools/perf/census_report.py DIR_OR_FILES...            markdown tables
    tools/perf/census_report.py --csv OUT.csv DIR...         one long CSV of every scene
    tools/perf/census_report.py --callgrind CG.txt DIR...    census counts next to
                                                              callgrind call counts

Per scene: per-turn time and instructions, the stage table (share of time and
instructions, ops per turn), the busiest ops per turn, per-monster distribution
and the top monsters. Per command: turns simulated and the main ops.
"""
import argparse
import csv
import json
import os
import re
import sys


def load(paths):
    files = []
    for p in paths:
        if os.path.isdir(p):
            files += sorted(os.path.join(p, f) for f in os.listdir(p) if f.endswith('.json'))
        else:
            files.append(p)
    out = []
    for f in files:
        with open(f) as fh:
            try:
                out.append(json.load(fh))
            except json.JSONDecodeError as e:
                print(f'skipping {f}: {e}', file=sys.stderr)
    return out


def fmt(n, digits=1):
    if n is None:
        return ''
    if isinstance(n, float) and not n.is_integer():
        if abs(n) >= 100:
            return f'{n:,.0f}'
        return f'{n:,.{digits}f}'
    n = int(n)
    if abs(n) >= 10_000_000_000:
        return f'{n / 1e9:,.1f}G'
    if abs(n) >= 10_000_000:
        return f'{n / 1e6:,.1f}M'
    if abs(n) >= 100_000:
        return f'{n / 1e3:,.0f}k'
    return f'{n:,}'


def scene_report(s, top_ops=25):
    turns = max(1, s['turns'])
    lines = []
    instr = s.get('instructions_available')
    lines.append(f"### {s['scene']}\n")
    lines.append(f"{s['turns']} turns; {s['turn_time_ns'] / turns / 1e6:.2f} ms per turn"
                 + (f"; {s['turn_instructions'] / turns / 1e6:.1f} M instructions per turn" if instr else '')
                 + f" ({s['platform']}).\n")
    tot_t = sum(st['time_ns'] for st in s['stages']) or 1
    tot_i = sum(st['instructions'] for st in s['stages']) or 1
    lines.append('| stage | ms/turn | time % | ' + ('instr % | ' if instr else '') + 'top ops per turn |')
    lines.append('|---|---:|---:|' + ('---:|' if instr else '') + '---|')
    for st in sorted(s['stages'], key=lambda x: -x['time_ns']):
        if st['time_ns'] < tot_t * 0.002 and not st['ops']:
            continue
        ops = sorted(st['ops'].items(), key=lambda kv: -kv[1])
        ops = [(k, v) for k, v in ops if k not in ('heap_bytes',)][:4]
        opstr = ', '.join(f'{k} {fmt(v / turns)}' for k, v in ops)
        lines.append(f"| {st['stage']} | {st['time_ns'] / turns / 1e6:.3f} | {100 * st['time_ns'] / tot_t:.1f} | "
                     + (f"{100 * st['instructions'] / tot_i:.1f} | " if instr else '') + f'{opstr} |')
    lines.append('')
    lines.append('| op | per turn | total |')
    lines.append('|---|---:|---:|')
    for k, v in sorted(s['totals'].items(), key=lambda kv: -kv[1])[:top_ops]:
        lines.append(f'| {k} | {fmt(v / turns)} | {fmt(v)} |')
    lines.append('')
    m = s.get('monsters', {})
    if m.get('monster_turns'):
        pm = m['per_monster_turn']
        lines.append(f"Monster turns: {fmt(m['monster_turns'])} ({m['monster_turns'] / turns:.0f} per game turn).\n")
        lines.append('| per monster turn | p50 | p95 | p99 | max | mean |')
        lines.append('|---|---:|---:|---:|---:|---:|')
        keys = ['time_ns', 'instructions', 'work_ops', 'sees_call', 'sees_los', 'map_sees_tiles', 'monster_plan_scan',
                'can_move_to', 'path_route', 'path_node', 'path_edge', 'reach_tile', 'mattack_check', 'mattack_call',
                'rng_draw', 'heap_alloc']
        for k in keys:
            if k in pm:
                d = pm[k]
                lines.append(f"| {k} | {fmt(d['p50'])} | {fmt(d['p95'])} | {fmt(d['p99'])} | {fmt(d['max'])} | {fmt(d['mean'])} |")
        lines.append('')
        if m.get('top'):
            lines.append('Most expensive monster turns:\n')
            lines.append('| species | turn | µs | ' + ('instr | ' if instr else '') + 'state | biggest ops |')
            lines.append('|---|---:|---:|' + ('---:|' if instr else '') + '---|---|')
            for t in m['top']:
                ops = sorted(((k, v) for k, v in t['ops'].items() if k not in ('heap_bytes',)), key=lambda kv: -kv[1])[:5]
                lines.append(f"| {t['species']} | {t['turn']} | {t['time_ns'] / 1e3:.0f} | "
                             + (f"{fmt(t['instructions'])} | " if instr else '')
                             + f"{t['state']} | {', '.join(f'{k} {fmt(v)}' for k, v in ops)} |")
            lines.append('')
        if m.get('species'):
            lines.append('Per species (sorted by ' + ('instructions' if instr else 'work') + '):\n')
            lines.append('| species | monster turns | µs/turn | ' + ('instr/turn | ' if instr else '') +
                         'work ops/turn | sees/turn | path nodes/turn | specials |')
            lines.append('|---|---:|---:|' + ('---:|' if instr else '') + '---:|---:|---:|---:|')
            for sp in m['species'][:12]:
                n = max(1, sp['monster_turns'])
                lines.append(f"| {sp['species']} | {fmt(sp['monster_turns'])} | {sp['time_ns'] / n / 1e3:.1f} | "
                             + (f"{fmt(sp['instructions'] / n)} | " if instr else '')
                             + f"{fmt(sp['work_ops'] / n)} | {fmt(sp['ops'].get('sees_call', 0) / n)} | "
                             f"{fmt(sp['ops'].get('path_node', 0) / n)} | {sp['special_attacks']} |")
            lines.append('')
    if s.get('commands'):
        lines.append('| command | turns | ms | ' + ('M instr | ' if instr else '') + 'top ops |')
        lines.append('|---|---:|---:|' + ('---:|' if instr else '') + '---|')
        for c in s['commands']:
            ops = sorted(((k, v) for k, v in c['totals'].items() if k not in ('heap_bytes', 'turns')),
                         key=lambda kv: -kv[1])[:6]
            lines.append(f"| {c['command']} | {c['turns']} | {c['time_ns'] / 1e6:.2f} | "
                         + (f"{c['instructions'] / 1e6:.1f} | " if instr else '')
                         + ', '.join(f'{k} {fmt(v)}' for k, v in ops) + ' |')
        lines.append('')
    return '\n'.join(lines)


def write_csv(scenes, out):
    with open(out, 'w', newline='') as fh:
        w = csv.writer(fh)
        w.writerow(['scene', 'scope', 'stage', 'operation', 'count', 'time_ns', 'instructions', 'turns'])
        for s in scenes:
            for st in s['stages']:
                w.writerow([s['scene'], 'scene', st['stage'], '(stage)', st['entries'], st['time_ns'],
                            st['instructions'], s['turns']])
                for k, v in st['ops'].items():
                    w.writerow([s['scene'], 'scene', st['stage'], k, v, '', '', s['turns']])
            for c in s.get('commands', []):
                for st in c['stages']:
                    w.writerow([s['scene'], 'command:' + c['command'], st['stage'], '(stage)', st['entries'],
                                st['time_ns'], st['instructions'], c['turns']])
                    for k, v in st['ops'].items():
                        w.writerow([s['scene'], 'command:' + c['command'], st['stage'], k, v, '', '', c['turns']])


def callgrind_calls(path):
    """function name -> (inclusive Ir, calls) from `callgrind_annotate --inclusive=yes --tree=caller` is
    awkward; instead read the raw callgrind.out file and sum calls= lines per callee."""
    calls = {}
    names = {}
    cur_cfn = None
    with open(path, errors='replace') as fh:
        for line in fh:
            if line.startswith('cfn='):
                m = re.match(r'cfn=\((\d+)\)(?: (.*))?', line.strip())
                if m:
                    if m.group(2):
                        names[m.group(1)] = m.group(2)
                    cur_cfn = names.get(m.group(1), m.group(1))
            elif line.startswith('fn='):
                m = re.match(r'fn=\((\d+)\)(?: (.*))?', line.strip())
                if m and m.group(2):
                    names[m.group(1)] = m.group(2)
            elif line.startswith('calls=') and cur_cfn:
                n = int(line.split('=')[1].split()[0])
                calls[cur_cfn] = calls.get(cur_cfn, 0) + n
    return calls


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--csv')
    ap.add_argument('--callgrind', help='callgrind.out file: print call counts of matching functions')
    ap.add_argument('--match', default=r'Creature::sees\(|map::sees\(|map::route\(|monster::plan\(|monster::move\(\)|'
                    r'monster::can_move_to|flood_fill_zone|rng_get_engine|castLight|apply_light_source|'
                    r'generate_lightmap|monster::process_turn|npc::move\(\)|effect_on_condition::activate|'
                    r'scent_map::update\(|process_fields_in_submap|monster::attitude_to|operator new\(')
    a = ap.parse_args()
    scenes = load(a.paths)
    if a.csv:
        write_csv(scenes, a.csv)
    if a.callgrind:
        calls = callgrind_calls(a.callgrind)
        pat = re.compile(a.match)
        print('| function | callgrind calls |\n|---|---:|')
        for k, v in sorted(calls.items(), key=lambda kv: -kv[1]):
            if pat.search(k):
                print(f'| `{k[:110]}` | {v:,} |')
        print()
    for s in scenes:
        print(scene_report(s))


if __name__ == '__main__':
    main()
