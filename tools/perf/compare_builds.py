#!/usr/bin/env python3
"""Benchmark two executables in turn and compare them.

  tools/perf/compare_builds.py <old> <new> [--runs N] [NAME=VALUE ...]

Every run has to simulate the same world and draw the same frames, turn by
turn; any difference is reported and the exit status is 1.  Times are per turn,
taking for each turn its median over the runs, so that the percentiles describe
turns and not disturbances of the machine.  NAME=VALUE goes to run_bench.sh.
"""
import argparse
import csv
import os
import statistics
import subprocess
import sys
import tempfile

SECTIONS = ["sim", "ui", "tiles", "points", "lightmap", "layers", "memorize",
            "refresh", "present"]


def percentile(values, q):
    values = sorted(values)
    return values[min(len(values) - 1, int(q * len(values)))]


def run(binary, settings, folder, tag):
    path = os.path.join(folder, tag + ".csv")
    here = os.path.dirname(os.path.abspath(__file__))
    env = dict(os.environ, BIN=binary)
    done = subprocess.run([os.path.join(here, "run_bench.sh"), path] + settings,
                          env=env, stderr=subprocess.PIPE, check=False,
                          stdout=subprocess.DEVNULL, universal_newlines=True)
    if done.returncode != 0:
        sys.exit("%s failed:\n%s" % (binary, done.stderr[-3000:]))
    with open(path) as source:
        return list(csv.DictReader(source))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("old")
    parser.add_argument("new")
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("settings", nargs="*")
    args = parser.parse_args()
    settings = ["CATA_BENCH_REPS=0", "CATA_BENCH_PARITY=1"] + args.settings
    rows = {"old": [], "new": []}
    with tempfile.TemporaryDirectory() as folder:
        for i in range(args.runs):
            # neither build always runs first
            for name in (("old", "new") if i % 2 == 0 else ("new", "old")):
                rows[name].append(run(os.path.abspath(getattr(args, name)), settings, folder,
                                      "%s%d" % (name, i)))

    turns = {name: [[r for r in one if r["kind"] == "turn"] for one in runs]
             for name, runs in rows.items()}
    reference = turns["old"][0]
    bad = 0
    for column in ("world_hash", "frame_hash"):
        for name, runs in turns.items():
            for one in runs:
                differing = [r["turn"] for r, want in zip(one, reference)
                             if r[column] != want[column]]
                if differing or len(one) != len(reference):
                    bad += 1
                    print("DIFFERENT %s in a %s run, first at turn %s (%d turns)" %
                          (column, name, differing[0] if differing else "?", len(differing)))
    print("%d turns, %d runs each: %s" % (
        len(reference), args.runs, "NOT identical" if bad else "identical world and frames"))

    def times(name, sections):
        return [statistics.median(sum(float(one[t][s + "_us"]) for s in sections) / 1000
                                  for one in turns[name]) for t in range(len(reference))]

    print("%-10s %26s   %26s   %s" % ("ms", "old p50/p95/p99", "new p50/p95/p99", "p50 / mean"))
    for label, sections in [("sim+ui", ["sim", "ui"])] + [(s, [s]) for s in SECTIONS]:
        old, new = times("old", sections), times("new", sections)
        cells = ["/".join("%.2f" % percentile(v, q) for q in (0.5, 0.95, 0.99))
                 for v in (old, new)]
        base = percentile(old, 0.5)
        print("%-10s %26s   %26s   %+.1f%% / %+.1f%%" % (
            label, cells[0], cells[1],
            100 * (percentile(new, 0.5) / base - 1) if base else 0,
            100 * (sum(new) / sum(old) - 1) if sum(old) else 0))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
