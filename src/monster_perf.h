#pragma once
#ifndef CATA_SRC_MONSTER_PERF_H
#define CATA_SRC_MONSTER_PERF_H

#include <vector>

#include "coordinates.h"

class monster;

// Switch between the fast paths in per-turn monster processing and the
// original code they replace. The fast paths must give exactly the same
// results, RNG draws included; equivalence tests flip this to compare both.
namespace monster_perf
{
// true: run the original (reference) code paths. Starts true when the
// environment variable CATA_NO_FAST_MONSTER_TURNS is set.
extern bool reference_paths;

// Individual fast paths, each with its own switch for A/B runs and
// equivalence tests. A path runs only when reference_paths is false and the
// path isn't turned off. CATA_NO_FAST_MONSTER=name[,name...] turns paths off
// at startup (names below).
enum class fast : int {
    // will_move_to: read the tile's terrain and furniture once for all its
    // flag tests ("tile_flags")
    tile_flags = 0,
    // will_move_to: per field type, whether it can block a monster type or be
    // impassable, so the field loop reads only those types' data, and is
    // skipped when no loaded field type can do either ("field_facts")
    field_facts,
    // monster::move's "is any neighbouring square free?" test tries the
    // monster's own level before the levels above and below; same answer, it
    // only asks whether one exists and only reads ("same_level_first",
    // tools/perf/PARALLEL_MONSTERS.md)
    same_level_first,
    // the danger call (PARROT_AT_DANGER) rolls its one_in( 20 ) per creature
    // through one_in_run, which fetches the engine once per scan; same rolls
    // in the same order ("danger_roll_run")
    danger_roll_run,
    num
};
// The danger call (PARROT_AT_DANGER) draws the gap to the next creature whose
// one_in( 20 ) would hit (one_in_by_gaps) instead of rolling per creature.  Same odds,
// other draws: this changes the game a seed gives.  On unless the environment
// variable CATA_NO_DANGER_GAP_ROLL is set; reference_paths doesn't turn it off.
extern bool danger_gap_roll;

// For tests: monster::move's "is any neighbouring square free?" answer, in
// the original order or with the monster's own level first.
bool any_free_neighbour_for_test( const monster &mon, bool same_level_first );

bool on( fast f );
// the path's own switch, whatever reference_paths says
bool path_enabled( fast f );
void set( fast f, bool enabled );
const char *name( fast f );

// The route a monster's movement asks for (map::route with its pathfinding
// settings and get_path_avoid()), through whichever path reference_paths
// selects. For tests comparing the two.
std::vector<tripoint_bub_ms> route_to( const monster &mon, const tripoint_bub_ms &dest );

// For tests: the cached per-field-type facts agree with the loaded field
// types, recomputed from scratch.
bool field_facts_match_data();
} // namespace monster_perf

#endif // CATA_SRC_MONSTER_PERF_H
