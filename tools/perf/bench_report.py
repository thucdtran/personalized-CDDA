#!/usr/bin/env python3
"""Turn a tools/perf/bench.sh run folder into a markdown table and JSON.

  bench_report.py RUN_DIR [--md out.md] [--json out.json]

Per scene: median of the base runs and of the head runs, and the spread: the
larger half-range ((max - min) / 2) of the two sides. A row is marked
REGRESSION when head is slower than base by more than 2x the spread and by
more than 3%. Every unit here is "lower is better".
"""
import argparse
import glob
import json
import os
import re
import statistics
import sys

SET_ORDER = ['turns', 'menus', 'load']


def read_meta(run_dir):
    meta = {}
    path = os.path.join(run_dir, 'meta.txt')
    if os.path.exists(path):
        for line in open(path):
            k, _, v = line.rstrip('\n').partition('=')
            meta[k] = v
    return meta


def collect(run_dir):
    # scenes[id] = {label, unit, set, base: [..], head: [..]}
    scenes = {}
    order = []

    def add(sid, label, unit, set_, side, value):
        if sid not in scenes:
            scenes[sid] = {'label': label, 'unit': unit, 'set': set_, 'base': [], 'head': []}
            order.append(sid)
        scenes[sid][side].append(value)

    for path in sorted(glob.glob(os.path.join(run_dir, '*_*_*.txt'))):
        name = os.path.basename(path)[:-4]
        m = re.match(r'(base|head)_([a-z]+)_(\d+)$', name)
        if not m:
            continue
        side, set_, _rep = m.groups()
        if set_ == 'dataload':
            secs, _, rc = open(path).read().strip().partition(' ')
            if rc.strip() == '0':
                add('data_load', 'game data load (whole cata_test start-up, no tests run)', 's',
                    'load', side, float(secs))
            continue
        for line in open(path, errors='replace'):
            if not line.startswith('BENCH|'):
                continue
            parts = line.rstrip('\n').split('|', 4)
            if len(parts) < 5:
                continue
            _, sid, value, unit, label = parts
            add(sid, label, unit, set_, side, float(value))
    order.sort(key=lambda s: (SET_ORDER.index(scenes[s]['set'])
                              if scenes[s]['set'] in SET_ORDER else 9))
    return scenes, order


def summarize(scenes, order):
    rows = []
    for sid in order:
        s = scenes[sid]
        b = statistics.median(s['base']) if s['base'] else None
        h = statistics.median(s['head']) if s['head'] else None

        def half_range(v):
            return (max(v) - min(v)) / 2.0 if len(v) > 1 else 0.0
        spread = max(half_range(s['base']), half_range(s['head']))
        change = (h - b) / b * 100.0 if (b and h is not None) else None
        regression = bool(b and h is not None and h - b > 2 * spread and change > 3.0)
        rows.append({
            'id': sid, 'label': s['label'], 'unit': s['unit'], 'set': s['set'],
            'base': None if b is None else round(b, 4),
            'head': None if h is None else round(h, 4),
            'spread': round(spread, 4),
            'change_pct': None if change is None else round(change, 1),
            'regression': regression,
            'base_runs': [round(x, 4) for x in s['base']],
            'head_runs': [round(x, 4) for x in s['head']],
        })
    return rows


def fmt(v):
    if v is None:
        return 'n/a'
    if abs(v) >= 100:
        return '%.0f' % v
    if abs(v) >= 10:
        return '%.1f' % v
    if abs(v) >= 1:
        return '%.2f' % v
    return '%.3f' % v


def markdown(rows, meta):
    out = []
    out.append('base: `%s` (%s)  ' % (meta.get('base_ref', '?'), meta.get('base_desc', '')))
    out.append('head: `%s` (%s)  ' % (meta.get('head_ref', '?'), meta.get('head_desc', '')))
    out.append('%s reps per side, alternating; %s' % (meta.get('reps', '?'), meta.get('host', '')))
    out.append('')
    out.append('| scene | unit | base | head | change | spread |')
    out.append('|---|---|---:|---:|---:|---:|')
    for r in rows:
        if r['change_pct'] is None:
            change = 'n/a'
        else:
            change = '%+.1f%%' % r['change_pct']
            if r['base'] and r['head']:
                ratio = r['base'] / r['head'] if r['head'] else 0
                if ratio >= 1.5:
                    change += ' (%.1fx faster)' % ratio
            if r['regression']:
                change += ' **REGRESSION**'
        spread = '±%s' % fmt(r['spread'])
        if r['base']:
            spread += ' (%.0f%%)' % (100.0 * r['spread'] / r['base'])
        out.append('| %s | %s | %s | %s | %s | %s |' % (
            r['label'], r['unit'], fmt(r['base']), fmt(r['head']), change, spread))
    out.append('')
    out.append('spread = larger half-range of the base and head runs; REGRESSION = head slower '
               'by more than 2x the spread and by more than 3%.')
    return '\n'.join(out) + '\n'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('run_dir')
    ap.add_argument('--md')
    ap.add_argument('--json')
    a = ap.parse_args()
    meta = read_meta(a.run_dir)
    scenes, order = collect(a.run_dir)
    if not order:
        print('no BENCH lines found in %s' % a.run_dir, file=sys.stderr)
        sys.exit(1)
    rows = summarize(scenes, order)
    md = markdown(rows, meta)
    sys.stdout.write(md)
    if a.md:
        with open(a.md, 'w') as f:
            f.write(md)
    if a.json:
        doc = {
            'base': {'ref': meta.get('base_ref'), 'desc': meta.get('base_desc')},
            'head': {'ref': meta.get('head_ref'), 'desc': meta.get('head_desc')},
            'reps': int(meta.get('reps', '0') or 0),
            'host': meta.get('host'),
            'datasets': rows,
        }
        with open(a.json, 'w') as f:
            json.dump(doc, f, indent=1)
            f.write('\n')
    if any(r['regression'] for r in rows):
        print('regressions: %s' % ', '.join(r['id'] for r in rows if r['regression']),
              file=sys.stderr)


if __name__ == '__main__':
    main()
