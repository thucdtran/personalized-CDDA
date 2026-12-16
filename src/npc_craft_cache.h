#pragma once
#ifndef CATA_SRC_NPC_CRAFT_CACHE_H
#define CATA_SRC_NPC_CRAFT_CACHE_H

// Kill switch for the NPC-next-to-a-stockpile speedups (personal fork). An NPC that needs
// food, drink or warmth scans every item within 6 tiles, on many turns, while it crafts or works:
//  - npc::find_nearby_food / find_nearby_warm_clothing test the item filter before building an
//    item_location, and skip the line-of-sight test on tiles that hold nothing they could pick;
//  - npc::find_nearby_water_sources tests the terrain before line of sight;
//  - find_nearby_food rates each food once, and remembers the NPC's has_flag answers for the
//    scan (flag_memo_scope);
//  - Character::will_eat computes the food's default nutrients once for all its vitamin
//    questions, and reads each vitamin's type without looking it up by id.
// Each gives exactly the same results as the original code, which is kept and runs when this is
// false. tests/npc_craft_cache_equivalence_test.cpp runs both and compares them.
// The environment variable CATA_NO_NPC_CRAFT_CACHE=1 starts with it off.
#include <utility>
#include <vector>

#include "type_id.h"

class Character;

namespace npc_craft_cache
{
extern bool enabled;

// Character::has_flag answers for one character, remembered while a flag_memo_scope is alive.
struct flag_memo {
    const Character *who = nullptr;
    std::vector<std::pair<json_character_flag, bool>> answers;
};
extern flag_memo *active_flag_memo;

// Open only around code that changes nothing has_flag reads for `who` (traits, mutations,
// bionics, effects, body parts, martial arts buffs): a pure scan. Nests; does nothing when the
// fast paths are off.
class flag_memo_scope
{
    public:
        explicit flag_memo_scope( const Character &who );
        ~flag_memo_scope();
        flag_memo_scope( const flag_memo_scope & ) = delete;
        flag_memo_scope &operator=( const flag_memo_scope & ) = delete;
    private:
        flag_memo memo;
        flag_memo *previous = nullptr;
        bool active = false;
};
} // namespace npc_craft_cache

#endif // CATA_SRC_NPC_CRAFT_CACHE_H
