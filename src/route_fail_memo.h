#pragma once
#ifndef CATA_SRC_ROUTE_FAIL_MEMO_H
#define CATA_SRC_ROUTE_FAIL_MEMO_H

#include <cstdint>
#include <string>
#include <vector>

#include "coordinates.h"
#include "map_scale_constants.h"

class map;
class monster;

// Personal fork, batch E (tools/perf/MONMOVE_E.md): the failed-route memo.
//
// A monster that can't reach its destination (a player in a sealed room, on a
// roof, across a fence it can't bash) asks map::route again every few turns,
// from wherever its straight-line walk has taken it, and every search fails
// the same way after exploring everything it can reach. The memo remembers,
// per monster, the tiles a failed search expanded. A later search for the same
// destination from one of those tiles, inside a search box that fits in the
// remembered one, with nothing the search reads changed since, must fail too:
// it is skipped after route()'s own straight-line and distance checks, which
// still run. Why that is exact, and what counts as "changed", is in
// MONMOVE_E.md.
//
// EXPERIMENTAL: off by default on this branch until it has been played with
// Verify caches on. Flip `default_enabled` to turn it on by default.
namespace route_fail_memo
{
constexpr bool default_enabled = false;

// The switch (CATA_ROUTE_FAIL_MEMO=1 / =0, debug menu "Performance switches").
extern bool enabled;
// Forget every remembered search (the switch's flush).
void clear();
void set_enabled( bool on );

// Inputs of a search that are built lazily and read by it: bumped each time
// map::update_pathfinding_cache or map::build_outside_cache writes a level.
extern std::uint64_t pf_cache_writes[OVERMAP_LAYERS];
extern std::uint64_t outside_cache_writes[OVERMAP_LAYERS];
inline void pf_cache_written( int z )
{
    ++pf_cache_writes[z + OVERMAP_DEPTH];
}
inline void outside_cache_written( int z )
{
    ++outside_cache_writes[z + OVERMAP_DEPTH];
}

// What map::route reports about one search while a trace is active.
struct search_trace {
    const monster *who = nullptr;
    // the search as route() ran it (target clipped to the map)
    tripoint_bub_ms from;
    tripoint_bub_ms to;
    int radius = 0;
    tripoint_bub_ms box_min;
    tripoint_bub_ms box_max;
    // the A* part ran (route() did not return from its prelude or the memo)
    bool searched = false;
    // ended because the open set ran out (not on max_length)
    bool exhausted = false;
    // a point on another z-level was added or a ledge test read one
    bool other_level = false;
    // the memo said the search must fail; route() returned without searching
    bool skipped = false;
    // with Verify caches: the memo said it must fail, the search ran anyway
    bool predicted_empty = false;
    // on from.z(), bit x * MAPSIZE_Y + y: tiles the search expanded; tiles it
    // closed because this monster can't enter them from anywhere (the tile
    // half of the avoid test, or impassable); tiles it avoided only because a
    // creature stood on them near the monster
    std::vector<std::uint64_t> expanded;
    std::vector<std::uint64_t> blocked;
    std::vector<std::uint64_t> creature;

    // Before route() is called: every avoid answer is recorded from then on
    // (route()'s straight-line check asks first, and its answers are reused).
    void begin( const monster &mon, const tripoint_bub_ms &start );

    void mark_expanded( const tripoint_bub_ms &p ) {
        mark( expanded, p );
    }
    void mark_blocked( const tripoint_bub_ms &p ) {
        mark( blocked, p );
    }
    void mark_creature( const tripoint_bub_ms &p ) {
        mark( creature, p );
    }
    private:
        void mark( std::vector<std::uint64_t> &bits, const tripoint_bub_ms &p ) {
            if( p.z() != from.z() || p.x() < 0 || p.x() >= MAPSIZE_X || p.y() < 0 ||
                p.y() >= MAPSIZE_Y ) {
                other_level = true;
                return;
            }
            const int i = p.x() * MAPSIZE_Y + p.y();
            bits[static_cast<size_t>( i ) >> 6] |= std::uint64_t( 1 ) << ( i & 63 );
        }
};

// Set around one monster's map::route call; nullptr otherwise.
extern search_trace *active;

// Called by map::route right before its A* search, after the straight-line
// and distance checks: true when the search can't find a route and is
// skipped. Records the search's start, target and box in `trace`.
bool before_search( const map &here, search_trace &trace, const tripoint_bub_ms &from,
                    const tripoint_bub_ms &to, int radius, const tripoint_bub_ms &box_min,
                    const tripoint_bub_ms &box_max );

// Whether this monster's searches may be remembered (see MONMOVE_E.md:
// monsters whose avoid test reads sunlight or whether they stand on a vehicle
// are left out).
bool eligible( const monster &mon );

// After the search: remembers a failed, complete search, or forgets the
// monster's entry. Reports a Verify mismatch when a predicted failure found a
// route.
void after_search( const map &here, search_trace &trace, bool found );

// Test helpers.
long hits();
long stored();
void reset_counts();
// hits, stores, and why lookups and stores didn't happen
std::string summary();
} // namespace route_fail_memo

#endif // CATA_SRC_ROUTE_FAIL_MEMO_H
