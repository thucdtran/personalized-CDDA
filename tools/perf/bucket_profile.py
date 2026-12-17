#!/usr/bin/env python3
"""Group a folded perf profile into a few readable buckets.

  perf record -g --call-graph fp -o perf.data ./tests/cata_test "<scenario>"
  perf script -i perf.data | awk -f tools/perf/stackcollapse-perf.awk > folded.txt
  tools/perf/bucket_profile.py folded.txt --under 'game::do_turn' \
      --bucket 'crafting inventory build=temp_crafting_inventory::add|crafting_inventory' \
      --bucket 'pathfinding=pathfind|route' --top 30

--under REGEX   only count samples with a frame matching REGEX (the operation
                the scenario times; drops setup such as spawning the items).
--bucket N=RE   ordered; a sample goes to the first bucket with a frame matching
                RE (anywhere in its stack). Unmatched samples go to "other".
                Order the specific buckets first.
--top K         also print the K frames with the most inclusive samples (each
                frame counted once per sample) and the K hottest leaf frames.
--json          print the buckets as JSON ([{"bucket":..,"pct":..}]).
"""
import argparse
import collections
import json
import re
import sys


def load(path):
    stacks = []
    with open(path) as f:
        for line in f:
            line = line.rstrip('\n')
            if not line:
                continue
            stack, _, count = line.rpartition(' ')
            try:
                n = int(count)
            except ValueError:
                continue
            stacks.append((stack.split(';'), n))
    return stacks


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('folded')
    ap.add_argument('--under', action='append', default=[])
    ap.add_argument('--bucket', action='append', default=[])
    ap.add_argument('--top', type=int, default=0)
    ap.add_argument('--json', action='store_true')
    a = ap.parse_args()

    under = [re.compile(u) for u in a.under]
    buckets = []
    for b in a.bucket:
        name, _, rx = b.partition('=')
        buckets.append((name, re.compile(rx)))

    total = 0
    per_bucket = collections.OrderedDict((name, 0) for name, _ in buckets)
    per_bucket['other'] = 0
    incl = collections.Counter()
    leaf = collections.Counter()
    for frames, n in load(a.folded):
        if under and not any(u.search(fr) for u in under for fr in frames):
            continue
        total += n
        for name, rx in buckets:
            if any(rx.search(fr) for fr in frames):
                per_bucket[name] += n
                break
        else:
            per_bucket['other'] += n
        if a.top:
            for fr in set(frames):
                incl[fr] += n
            leaf[frames[-1]] += n

    if total == 0:
        print('no samples matched', file=sys.stderr)
        sys.exit(1)
    rows = [{'bucket': k, 'pct': round(100.0 * v / total, 1)} for k, v in per_bucket.items() if v]
    if a.json:
        print(json.dumps(rows))
    else:
        print(f'{total} samples')
        for r in rows:
            print(f"  {r['pct']:5.1f}%  {r['bucket']}")
    if a.top:
        print('\ninclusive:')
        for fr, v in incl.most_common(a.top):
            print(f'  {100.0 * v / total:5.1f}%  {fr[:150]}')
        print('\nself (leaf):')
        for fr, v in leaf.most_common(a.top):
            print(f'  {100.0 * v / total:5.1f}%  {fr[:150]}')


if __name__ == '__main__':
    main()
