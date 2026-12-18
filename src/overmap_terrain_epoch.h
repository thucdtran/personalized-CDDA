#pragma once
#ifndef CATA_SRC_OVERMAP_TERRAIN_EPOCH_H
#define CATA_SRC_OVERMAP_TERRAIN_EPOCH_H

#include <cstdint>

// Personal fork (tools/perf/EOC.md). A counter that changes whenever overmap
// terrain may have changed: any overmap::ter_set, and any overmap constructed,
// destroyed, populated (generated or loaded) or read from a save. Caches of
// overmap terrain (the u_near_om_location fast path) compare it to know they
// are still exact. Main thread only, like the overmap buffer.
namespace overmap_terrain_epoch
{
extern uint64_t value;
inline void bump()
{
    ++value;
}
// bumps when it is created and when it is destroyed: wrap code that writes terrain
struct scope {
    scope() {
        bump();
    }
    ~scope() {
        bump();
    }
    scope( const scope & ) = delete;
    scope &operator=( const scope & ) = delete;
};
} // namespace overmap_terrain_epoch

#endif // CATA_SRC_OVERMAP_TERRAIN_EPOCH_H
