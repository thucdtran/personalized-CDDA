#pragma once
#ifndef CATA_TESTS_ZONE_BASE_FIXTURE_H
#define CATA_TESTS_ZONE_BASE_FIXTURE_H

#include <vector>

#include "coordinates.h"

// A synthetic large base for zone-activity tests: one square LOOT_UNSORTED
// pile next to the avatar and many destination zones (category and custom
// filter zones, 3x3 tiles each) spread in a grid within sorting range.
namespace zone_base_fixture
{

struct layout {
    std::vector<tripoint_bub_ms> unsorted_tiles;
    std::vector<tripoint_bub_ms> zone_tiles; // every destination zone tile
    std::vector<tripoint_bub_ms> cart_tiles;
};

// Resets the avatar, map and zones, then builds the base.
// zones: number of destination zones (>= 1).
// items: items spread round-robin over the unsorted tiles, in a fixed mix of
//   clothing, food, tools, spare parts, firewood, containers and other.
// sortable: when false, the zones that would take those items are left out
//   (filler zone types and non-matching custom filters only), so the pile has
//   nowhere to go and every sort pass has to look at every item.
// carts: also park shopping carts carrying vehicle-bound zones (a custom
//   filter zone and a food zone) among the destination zones.
// dest_fill: items already lying on every destination zone tile (an established
//   base), so checks of how full a destination is have something to count
layout build( int zones, int items, bool sortable, bool carts = false, int dest_fill = 0 );

int items_on( const std::vector<tripoint_bub_ms> &tiles );

} // namespace zone_base_fixture

#endif // CATA_TESTS_ZONE_BASE_FIXTURE_H
