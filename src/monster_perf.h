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

// The route a monster's movement asks for (map::route with its pathfinding
// settings and get_path_avoid()), through whichever path reference_paths
// selects. For tests comparing the two.
std::vector<tripoint_bub_ms> route_to( const monster &mon, const tripoint_bub_ms &dest );
} // namespace monster_perf

#endif // CATA_SRC_MONSTER_PERF_H
