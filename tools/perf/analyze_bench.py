#!/usr/bin/env python3
"""Summarize CSV files written by the frame time benchmark.

usage: analyze_bench.py [--kinds turn,rebuild,idle] [--columns sim_us,...] file.csv ...

Prints p50 / p95 / p99 in milliseconds per frame kind and variant, median SDL
counters when present, and pixel comparison results.  Rows of several files are
pooled, so repeated runs of one configuration can be passed together.
"""
import argparse
import csv
from collections import defaultdict

TIMES = ["sim_us", "ui_us", "tiles_us", "points_us", "lightmap_us", "layers_us",
         "memorize_us", "refresh_us", "present_us", "gpu_wait_us"]


def percentile(values, q):
    """Nearest-rank percentile."""
    values = sorted(values)
    return values[max(0, -(-len(values) * q // 100) - 1)]


def main():
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--kinds", default="turn,rebuild,idle")
    parser.add_argument("--columns", default=",".join(TIMES))
    parser.add_argument("files", nargs="+")
    args = parser.parse_args()

    rows = defaultdict(list)
    for name in args.files:
        with open(name, encoding="utf-8") as stream:
            for row in csv.DictReader(stream):
                rows[row["kind"], int(row["variant"])].append(row)

    for kind in args.kinds.split(","):
        for (row_kind, variant), group in sorted(rows.items()):
            if row_kind != kind:
                continue
            print(f"\n{kind} variant={variant} n={len(group)}   (ms)")
            print(f"  {'section':<12}{'p50':>9}{'p95':>9}{'p99':>9}{'mean':>9}")
            for column in args.columns.split(","):
                values = [float(row[column]) / 1000 for row in group]
                if not any(values):
                    continue
                print(f"  {column[:-3]:<12}" + "".join(
                    f"{percentile(values, q):>9.3f}" for q in (50, 95, 99))
                      + f"{sum(values) / len(values):>9.3f}")
            counters = [c for c in group[0] if c.startswith("sdl_")]
            medians = {c: percentile([int(row[c]) for row in group], 50) for c in counters}
            if any(medians.values()):
                print("  median " + " ".join(f"{c[4:]}={v}" for c, v in medians.items()))

    for (kind, variant), group in sorted(rows.items()):
        if kind == "parity":
            differing = [int(row["pixels_differing"]) for row in group]
            delta = max(int(row["max_channel_delta"]) for row in group)
            print(f"\nparity variant={variant}: {sum(d == 0 for d in differing)}/{len(group)} frames"
                  f" identical, worst frame {max(differing)} pixels, max channel delta {delta}")


if __name__ == "__main__":
    main()
