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
    num
};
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

// For the failed-route memo (route_fail_memo.h): whether fields can change a
// monster's avoid test at all (some loaded field type can block a monster
// type or be impassable at some intensity), and if so the monster's
// immunity to each impassable type, in type order.
bool route_field_immunity( const monster &mon, std::vector<bool> &immune );
// Some loaded field type is impassable at some intensity (map::passable()
// then depends on fields).
bool any_impassable_field_type();
// By field type int id: whether some intensity level of the type is
// impassable (rebuilt with the field type data).
const std::vector<char> &impassable_field_types();

// monster::get_path_avoid() is path_avoid_tile( p ) || path_avoid_creature( p ):
// the tile can't be entered or bashed by this monster; or (PRIORITIZE_TARGETS,
// PATH_AVOID_DANGER) a creature stands on it, near the monster.
bool path_avoid_tile( const monster &mon, const tripoint_bub_ms &p );
bool path_avoid_creature( const monster &mon, const tripoint_bub_ms &p );
} // namespace monster_perf

#endif // CATA_SRC_MONSTER_PERF_H
