#pragma once
#ifndef CATA_SRC_EFILE_FASTPATH_H
#define CATA_SRC_EFILE_FASTPATH_H

#include <cstdint>

// Personal fork: exact fast paths for e-devices holding many files (upstream
// #86566, #89211, #87780); see tools/perf/EFILES.md.
// CATA_NO_EFILE_FASTPATH=1 runs the original code everywhere.
namespace efile_fastpath
{

bool enabled();
// Tests only: -1 follows the environment, 0 forces the original code, 1 the fast path.
void set_override( int v );

// While a memo_scope is alive, efile_activity_actor::efile_skip_copy and
// find_external_transfer_estorage answer from per-device lists built once in
// the scope instead of walking every file and every nearby item for each file.
// Only for code that changes no item while the scope is alive (the file menu's
// header stats, the activity's total time). Does nothing with the fast path off.
class memo_scope
{
    public:
        memo_scope();
        ~memo_scope();
        memo_scope( const memo_scope & ) = delete;
        memo_scope &operator=( const memo_scope & ) = delete;
    private:
        bool active;
};

// True inside a memo_scope (with the fast path on).
bool memo_active();
// Changes every time an outermost memo_scope starts: memo tables built for an
// older generation are stale.
uint64_t memo_generation();

} // namespace efile_fastpath

#endif // CATA_SRC_EFILE_FASTPATH_H
