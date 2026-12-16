#pragma once
#ifndef CATA_SRC_PARALLEL_NEUTRAL_H
#define CATA_SRC_PARALLEL_NEUTRAL_H

#include <cstddef>
#include <cstdint>
#include <functional>

// Behaviour-neutral parallel work (personal fork; tools/perf/PARALLEL_NEUTRAL.md).
//
// A small persistent worker pool for per-turn work whose result does not
// depend on how it is split: each index is computed by a pure function of
// state that nobody writes while the pool runs, and results land in slots
// owned by that index. Nothing here may touch the RNG, debugmsg, the UI or
// any lazily built cache.
//
// NOTE: obj/*.d files only list the PCH, so after editing this header touch
// every .cpp that includes it (src/creature_tracker.cpp,
// src/parallel_neutral.cpp, tests/flood_fill_zone_equivalence_test.cpp,
// tests/determinism_test.cpp, tests/perf_parallel_neutral_test.cpp) or delete
// their objects.
namespace parallel_neutral
{

// Threads used, the calling thread included. CATA_PARALLEL_THREADS=N
// overrides (1 = everything inline); default: hardware threads, at most 8.
int threads();
// For tests: 0 restores the default.
void set_threads( int n );

// Runs fn( i ) for i in [0, n). The calling thread takes part and the call
// returns when every index is done. fn must not throw.
void parallel_for( size_t n, const std::function<void( size_t )> &fn );

} // namespace parallel_neutral

// Option REACHABILITY_PARALLEL (debug, off by default; options.cpp).
// When on, large reachability floods evaluate their tile test for whole
// levels at once on the worker pool and then read the answers from bit
// masks. The flood itself, and so the order creatures are found in, is
// unchanged.
extern bool reachability_parallel;
// Tests: force the parallel path for every flood (no size threshold).
extern bool reachability_parallel_force;
// Tests: compare every mask bit with the original tile test as it is built
// (counted in reachability_stats.verify_mismatches).
extern bool reachability_parallel_verify;

struct reachability_flood_stats {
    int64_t floods = 0;
    int64_t ns = 0;
    int64_t parallel_switches = 0;
    int64_t mask_ns = 0;
    int64_t verify_mismatches = 0;
};
extern reachability_flood_stats reachability_stats;

#endif // CATA_SRC_PARALLEL_NEUTRAL_H
