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


# census op -> regex for the function its counter sits in (demangled callgrind names)
CALLGRIND_MAP = [
    ('sees_call', r'^Creature::sees\(map const&, Creature const&\) const$'),
    ('sees_point', r'^Creature::sees\(map const&, tripoint_bub_ms const&, bool, int\) const$'),
    ('map_sees', r'^map::sees\(tripoint_bub_ms const&, tripoint_bub_ms const&, int, int&, bool, bool, los_trace\) const$'),
    ('path_route', r'^map::route\(tripoint_bub_ms const&, tripoint_bub_ms const&, pathfinding_settings const&, '),
    ('monster_plan', r'^monster::plan\(bool\)$'),
    ('monster_move', r'^monster::move\(\)$'),
    ('monster_step', r'^monster::move_to\('),
    ('monster_process_turn', r'^monster::process_turn\(\)$'),
    ('monster_melee', r'^monster::melee_attack\(Creature&, float\)$'),
    ('can_move_to', r'^monster::can_move_to\(tripoint_bub_ms const&\) const$'),
    ('attitude_check', r'^monster::attitude_to\(Creature const&\) const$'),
    ('reach_query', r'^creature_tracker::flood_fill_zone\(Creature const&\)$'),
    ('rng_draw', r'^rng_get_engine\(\)$'),
    ('rng_item_seed', r'^rng_item_seed\(\)$'),
    ('creature_in_field', r'^map::creature_in_field\(Creature&\)$'),
    ('field_submap', r'^map::process_fields_in_submap\('),
    ('scent_update', r'^scent_map::update\(tripoint_bub_ms const&, map&\)$'),
    ('sound_event', r'^sounds::sound\(tripoint_bub_ms const&, int, sounds::sound_t, std::__cxx11::basic_string'),
    ('sound_heard_check', r'^monster::hear_sound\('),
    ('npc_move', r'^npc::move\(\)$'),
    ('npc_ai_cache', r'^npc::regen_ai_cache\(\)$'),
    ('eoc_activate', r'^effect_on_condition::activate\(dialogue&, bool\) const$'),
    ('light_source', r'^map::apply_light_source\('),
    ('lightmap_call', r'^map::generate_lightmap\(int\)$'),
    ('seen_cache_build', r'^map::build_seen_cache\('),
    ('character_update_body', r'^Character::update_body\(time_point const&, time_point const&\)$'),
    ('item_process_call', r'^item::process\(map&, Character\*, tripoint_bub_ms const&, float, temperature_flag, float, bool\)$'),
    ('activity_turn', r'^player_activity::do_turn\(Character&\)$'),
    ('mon_info_update', r'^game::mon_info_update\(\)$'),
    ('timed_event', r'^timed_event_manager::process\(\)$'),
]

SHARE_FUNCS = [
    r'^monmove\(\)$|^\(anonymous namespace\)::monmove\(\)$', r'^monster::plan\(bool\)$', r'^monster::move\(\)$',
    r'^creature_tracker::flood_fill_zone\(Creature const&\)$', r'^Creature::sees\(map const&, Creature const&\) const$',
    r'^map::route\(tripoint_bub_ms const&, tripoint_bub_ms const&, pathfinding_settings const&, ',
    r'^monster::process_turn\(\)$', r'^process_npc_turn\(map&, npc&\)$', r'^npc::move\(\)$',
    r'^map::process_fields\(\)$', r'^map::process_items\(\)$', r'^map::build_map_cache\(int, bool\)$',
    r'^sounds::process_sounds\(\)$', r'^scent_map::update\(', r'^Character::process_turn\(\)$',
    r'^Character::update_body\(time_point const&, time_point const&\)$', r'^map::vehmove\(\)$',
    r'^rng_get_engine\(\)$', r'^operator new\(unsigned long\)$', r'^game::mon_info_update\(\)$',
]


def parse_callgrind(path):
    """Exact call counts and inclusive Ir per function from a raw callgrind.out file."""
    names = {}
    calls = {}
    incl = {}
    selfc = {}
    fn = None
    cfn = None
    pending_call = None

    def name_of(tok):
        m = re.match(r'\((\d+)\)(?: (.*))?$', tok)
        if not m:
            return tok
        if m.group(2):
            names[m.group(1)] = m.group(2)
        return names.get(m.group(1), m.group(1))

    with open(path, errors='replace') as fh:
        for line in fh:
            line = line.rstrip('\n')
            if not line:
                continue
            if line.startswith('fn='):
                fn = name_of(line[3:])
                continue
            if line.startswith('cfn='):
                cfn = name_of(line[4:])
                continue
            if line.startswith('calls='):
                pending_call = int(line[6:].split()[0])
                continue
            c0 = line[0]
            if c0.isdigit() or c0 in '+-*':
                parts = line.split()
                cost = int(parts[-1]) if len(parts) > 1 else 0
                if pending_call is not None:
                    calls[cfn] = calls.get(cfn, 0) + pending_call
                    if cfn != fn:
                        incl[cfn] = incl.get(cfn, 0) + cost
                    pending_call = None
                elif fn is not None:
                    selfc[fn] = selfc.get(fn, 0) + cost
    return calls, incl, selfc


def compare_callgrind(cg_path, scenes):
    calls, incl, selfc = parse_callgrind(cg_path)
    total_ir = sum(selfc.values()) or 1
    census = {}
    for s in scenes:
        for st in s['stages']:
            if st['stage'] == 'outside_turn':
                continue
            for k, v in st['ops'].items():
                census[k] = census.get(k, 0) + v
    print(f'Callgrind: {total_ir:,} Ir inside game::do_turn; census: {len(scenes)} scene file(s).\n')
    print('| census op | census count | function | callgrind calls | match |')
    print('|---|---:|---|---:|---|')
    for op, pat in CALLGRIND_MAP:
        rx = re.compile(pat)
        hits = [(n, c) for n, c in calls.items() if rx.search(n)]
        cg = sum(c for _, c in hits)
        cn = census.get(op, 0)
        if cg == 0 and cn == 0:
            continue
        fname = hits[0][0][:70] if hits else pat
        match = 'exact' if cg == cn else (f'{cg / cn:.3f}x' if cn else 'census 0')
        print(f'| {op} | {cn:,} | `{fname}` | {cg:,} | {match} |')
    print()
    print('| function (inclusive, inside do_turn) | Ir | share |')
    print('|---|---:|---:|')
    for pat in SHARE_FUNCS:
        rx = re.compile(pat)
        best = None
        for n, v in incl.items():
            if rx.search(n) and (best is None or v > best[1]):
                best = (n, v)
        if best:
            print(f'| `{best[0][:80]}` | {best[1]:,} | {100 * best[1] / total_ir:.1f}% |')
    print()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('paths', nargs='+')
    ap.add_argument('--csv')
    ap.add_argument('--callgrind', help='callgrind.out file: print call counts of matching functions')
    ap.add_argument('--compare-callgrind', help='callgrind.out file: census counts against exact call counts')
    ap.add_argument('--match', default=r'Creature::sees\(|map::sees\(|map::route\(|monster::plan\(|monster::move\(\)|'
                    r'monster::can_move_to|flood_fill_zone|rng_get_engine|castLight|apply_light_source|'
                    r'generate_lightmap|monster::process_turn|npc::move\(\)|effect_on_condition::activate|'
                    r'scent_map::update\(|process_fields_in_submap|monster::attitude_to|operator new\(')
    a = ap.parse_args()
    scenes = load(a.paths)
    if a.csv:
        write_csv(scenes, a.csv)
    if a.compare_callgrind:
        compare_callgrind(a.compare_callgrind, scenes)
        return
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
