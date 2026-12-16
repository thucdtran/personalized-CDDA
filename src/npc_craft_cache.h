#pragma once
#ifndef CATA_SRC_NPC_CRAFT_CACHE_H
#define CATA_SRC_NPC_CRAFT_CACHE_H

// Kill switch for the NPC-next-to-a-stockpile speedups (personal fork). An NPC that needs
// food, drink or warmth scans every item within 6 tiles, on many turns, while it crafts or works:
//  - npc::find_nearby_food / find_nearby_warm_clothing test the item filter before building an
//    item_location, and skip the line-of-sight test on tiles that hold nothing they could pick;
//  - npc::find_nearby_water_sources tests the terrain before line of sight.
// Each gives exactly the same results as the original code, which is kept and runs when this is
// false. tests/npc_craft_cache_equivalence_test.cpp runs both and compares them.
// The environment variable CATA_NO_NPC_CRAFT_CACHE=1 starts with it off.
namespace npc_craft_cache
{
extern bool enabled;
} // namespace npc_craft_cache

#endif // CATA_SRC_NPC_CRAFT_CACHE_H
