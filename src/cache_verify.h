#pragma once
#ifndef CATA_SRC_CACHE_VERIFY_H
#define CATA_SRC_CACHE_VERIFY_H

#include <string>

#include "rng_snapshot.h"

// Personal fork: "Verify caches" (CATA_VERIFY_CACHES=1, or the debug menu's
// Performance switches page). While it is on, every cache and memo of the perf
// work (tools/perf/SWITCHES.md, "Caches") works its answer out the slow way
// next to the cached one and reports a difference through mismatch(). Off by
// default; when off each cache pays one predictable branch on `all`.
//
// The older per-cache verify modes (CATA_FLAT_FIELDS_VERIFY,
// CATA_ITEM_WEIGHT_CACHE_VERIFY, CATA_POCKET_SUM_CACHE_VERIFY,
// CATA_FIRE_FUEL_VERIFY, CATA_EOC_NEAR_OM_VERIFY, CATA_OM_TILE_CACHE_VERIFY)
// keep their variables and their debugmsg; the master switch turns all of them
// on as well, reporting through mismatch() instead.
namespace cache_verify
{
extern bool all;

// A cached answer differed from the slow one. `cache` names the cache
// ("item weight"), `kind` the sort of difference ("weight"), `details` the
// inputs and both answers. Every call is counted; the first of each
// (cache, kind) is written to debug.log with a backtrace, later ones only
// counted (debug.log keeps a per-cache total, see summary()).
void mismatch( const char *cache, const char *kind, const std::string &details );
// For the caches with their own verify switch: mismatch(), plus the debugmsg
// that switch has always given when `own_switch` is on.
void report( bool own_switch, const char *cache, const char *kind, const std::string &details );

// Mismatches since start or the last reset (tests).
long mismatch_count();
// Checks made since start or the last reset: a cached answer compared with the
// slow one (tests: proves verification ran).
long check_count();
extern long checks;
inline void checked()
{
    ++checks;
}
void reset_counts();

// Whether this is the thread that ran static initialisation (the game's main
// thread). Checks that touch the shared random engines only run there.
bool main_thread();

// While alive, nothing the slow recomputation draws from the world and
// item-seed random engines (temporary items take an item seed) reaches the
// simulation: both engines are put back as they were.
class rng_kept
{
    public:
        rng_kept();
        ~rng_kept();
        rng_kept( const rng_kept & ) = delete;
        rng_kept &operator=( const rng_kept & ) = delete;
    private:
        rng_engines_snapshot kept;
};
// "cache/kind: n" per line, for reports and test failures.
std::string summary();
// Mismatches of one (cache, kind) since start or the last reset.
long count( const std::string &cache, const std::string &kind );

// Findings that are reported but not fixed yet (tools/perf/SWITCHES.md, "Open
// findings"): tests count them separately and warn, instead of failing, so the
// suite stays usable while each one is tracked. Every other mismatch fails.
long open_findings();
std::string open_findings_summary();
} // namespace cache_verify

#endif // CATA_SRC_CACHE_VERIFY_H
