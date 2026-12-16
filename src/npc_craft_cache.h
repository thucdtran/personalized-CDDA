#pragma once
#ifndef CATA_SRC_NPC_CRAFT_CACHE_H
#define CATA_SRC_NPC_CRAFT_CACHE_H

// Speedups for NPCs next to a stockpile (personal fork). npc::find_nearby_food asks the NPC's
// has_flag once per food (can_eat, will_eat); nothing in the scan changes the NPC, so the
// answers are remembered for the scan.
#include <utility>
#include <vector>

#include "type_id.h"

class Character;

namespace npc_craft_cache
{

// Character::has_flag answers for one character, remembered while a flag_memo_scope is alive.
struct flag_memo {
    const Character *who = nullptr;
    std::vector<std::pair<json_character_flag, bool>> answers;
};
extern flag_memo *active_flag_memo;

// Open only around code that changes nothing has_flag reads for `who` (traits, mutations,
// bionics, effects, body parts, martial arts buffs): a pure scan. Nests.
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
};

} // namespace npc_craft_cache

#endif // CATA_SRC_NPC_CRAFT_CACHE_H
