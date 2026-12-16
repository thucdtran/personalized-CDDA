#pragma once
#ifndef CATA_SRC_MONSTER_PERF_H
#define CATA_SRC_MONSTER_PERF_H

// Switch between the fast paths in per-turn monster processing and the
// original code they replace. The fast paths must give exactly the same
// results, RNG draws included; equivalence tests flip this to compare both.
namespace monster_perf
{
// true: run the original (reference) code paths
extern bool reference_paths;
} // namespace monster_perf

#endif // CATA_SRC_MONSTER_PERF_H
