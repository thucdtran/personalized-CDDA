#pragma once
#ifndef CATA_SRC_TILE_FOOD_SUMMARY_H
#define CATA_SRC_TILE_FOOD_SUMMARY_H

// Personal-fork feature: a one-line food total for a tile in look-around.

#include <string>

#include "coords_fwd.h"

class Character;
class item_location;
class map;

namespace tile_food_summary
{

struct totals {
    int kcal = 0;
    int quench = 0;
    // Number of edible items (counting each charge) that went into the totals.
    int count = 0;
};

/**
 * Why @p you can't consume @p loc right now, or an empty string if they can.
 * The Eat menu greys out items with this reason, so the totals here count
 * exactly what that menu would let you pick.
 */
std::string consume_denial( const Character &you, const item_location &loc );

/**
 * Calories and quench of everything on @p pos that @p you could eat or drink
 * right now, including what is inside containers (see-through or not).  Calories are the ones the
 * Eat menu shows per item, multiplied by the item's count.
 */
totals sum_at( const Character &you, map &here, const tripoint_bub_ms &pos );

/** Whether look-around shows the line this session; starts from the LOOK_FOOD_TOTALS option. */
bool shown();
void toggle_shown();

} // namespace tile_food_summary

#endif // CATA_SRC_TILE_FOOD_SUMMARY_H
