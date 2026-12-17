#pragma once
#ifndef CATA_SRC_FIRE_BURN_H
#define CATA_SRC_FIRE_BURN_H

#include "units.h"

class item;
struct fire_data;

/** What one item did in a fire tile's turn. */
struct fire_item_burn {
    /** False when the item took no burn: it was left exactly as it was. */
    bool took_burn = false;
    /** The item is burnt up and should be removed (its contents spilled). */
    bool destroyed = false;
    /** Mass burnt off this turn; burn products are made from it. */
    units::mass burned_mass = 0_gram;
};

/**
 * One item's share of a fire tile's turn, as the fire field runs it: take the
 * burn (adding fuel and smoke to @p frd), apply it, and work out the mass lost.
 * Weighs the item only when its weight can have changed.
 */
fire_item_burn burn_item_in_fire( item &fuel, fire_data &frd );

/** Forget cached per-type burn results (call when game data is unloaded). */
void clear_burn_simulation_cache();
/** Tests compare cached and uncached results; the game leaves this on. */
void set_burn_simulation_cache_enabled( bool enabled );
bool burn_simulation_cache_is_enabled();

/**
 * Kill switch for the fire processing fast paths (fire tiles skip an empty
 * spawn_items, map::get_neighbors' one-submap lookup, item::heat_up's single
 * flag cache rebuild, item::burn_amount's inert-item and front-cache lookups).
 * Tests turn it off to run the original code alongside; the game leaves it on.
 * Not thread safe: only flip it from single-threaded test code.
 */
namespace fire_fast_paths
{
extern bool enabled;
/** burn_amount() reads UNBREAKABLE from the item's hot flag bits (off:
 * has_flag()); CATA_NO_HOT_UNBREAKABLE=1 at startup turns it off. Exact
 * either way; tests and perf A/B flip it. */
extern bool hot_unbreakable;
} // namespace fire_fast_paths

#endif // CATA_SRC_FIRE_BURN_H
