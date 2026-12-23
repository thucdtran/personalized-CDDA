#pragma once
#ifndef CATA_SRC_FIRE_FUEL_H
#define CATA_SRC_FIRE_FUEL_H

#include <array>
#include <cstdint>
#include <vector>

#include "colony.h"
#include "item.h"
#include "map_scale_constants.h"

/**
 * Fire fuel summaries.
 *
 * Every turn a fire walks every item on its tile: will_explode_in_fire(), then
 * burn_item_in_fire(). Most items on a long-burning tile are inert (metal,
 * stone, glass): they take no burn, add no fuel or smoke, draw no random
 * numbers and are left exactly as they were. The summary of a tile lists the
 * items that are not inert, in colony order, so the fire walks only those.
 *
 * An item is inert (item_fire_inert()) when it has no corpse and no craft
 * data, is not liquid, and its type cannot explode in a fire, is not counted
 * by charges, has a phase other than liquid, and has a cached burn result
 * (item_degrade.cpp) of no burn, no fuel and no smoke at every fire intensity
 * 1-3. That is exactly the case in which item::burn_amount() returns 0 from
 * the per-type cache without touching the fire_data.
 *
 * A summary is valid while
 *  - the tile's item stamp (submap::item_stamp()) is unchanged: it is renewed
 *    by every non-const access to the tile's colony, so by every insert,
 *    erase, clear or replacement, and by loading, reverting, merging and
 *    swapping tiles;
 *  - item_fire_key_epoch is unchanged: it advances whenever an item may have
 *    changed in place in a way that matters (an assignment that changes the
 *    type, corpse, craft data or liquid phase; item::convert(),
 *    item::set_mtype(), item::deserialize()), and when the per-type burn
 *    results are forgotten.
 * Nothing else an inert item has (charges, damage, burnt, temperature,
 * contents) can make it take burn: count-by-charges types are never inert,
 * and the burn result of the others depends on the type only. A melting item
 * goes back to its type's phase, which is not liquid for an inert type.
 */
namespace fire_fuel_summary
{
/** On unless CATA_NO_FIRE_FUEL_SUMMARY is set at startup; tests flip it. */
extern bool enabled;
/**
 * Tests: every time a summary is reused, rebuild it from scratch and compare
 * (debugmsg on a difference). Also on with CATA_FIRE_FUEL_VERIFY=1.
 */
extern bool verify;

struct counters {
    std::uint64_t reused = 0;
    std::uint64_t rebuilt = 0;
    std::uint64_t explosive = 0;
    std::uint64_t items_skipped = 0;
    std::uint64_t full_walks = 0;
    std::uint64_t mismatches = 0;
};
extern counters stats;
} // namespace fire_fuel_summary

/** See fire_fuel_summary. Starts at 1. */
extern std::uint64_t item_fire_key_epoch;

/**
 * Whether @p it is inert in any fire of intensity 1-3 (see fire_fuel_summary).
 * May compute (and cache) the per-type burn results; draws no random numbers.
 */
bool item_fire_inert( const item &it );

struct fire_fuel_tile {
    std::uint64_t stamp = 0;
    std::uint64_t epoch = 0;
    bool valid = false;
    /** an item that will explode in fire: the fire runs its original walk */
    bool explosive = false;
    /** the items that are not inert, in colony order */
    std::vector<cata::colony<item>::iterator> candidates;
};

struct fire_fuel_store {
    std::array<fire_fuel_tile, SEEX * SEEY> tiles;
    fire_fuel_tile &at( int x, int y ) {
        return tiles[x * SEEY + y];
    }
};

#endif // CATA_SRC_FIRE_FUEL_H
