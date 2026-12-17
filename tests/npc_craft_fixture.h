#pragma once
#ifndef CATA_TESTS_NPC_CRAFT_FIXTURE_H
#define CATA_TESTS_NPC_CRAFT_FIXTURE_H

// Shared set-up for the NPC-crafting perf probes and equivalence tests:
// K follower NPCs crafting next to a stockpile of N discrete items.

#include <optional>
#include <string>
#include <vector>

#include "options_helpers.h"
#include "type_id.h"
#include "units.h"

class npc;

namespace npc_craft_fixture
{

// While alive: clear weather and a forced 20 C, so items made for a scene are neither frozen
// nor hot whatever an earlier test left behind (a forced temperature, the weather); the previous
// forced temperature comes back at the end.
class stable_conditions
{
    public:
        stable_conditions();
        ~stable_conditions();
        stable_conditions( const stable_conditions & ) = delete;
        stable_conditions &operator=( const stable_conditions & ) = delete;
    private:
        scoped_weather_override weather;
        std::optional<units::temperature> saved_forced_temperature;
};

struct options {
    int items = 1000;          // items in the pile (spread over 7x7 tiles around the centre)
    int npcs = 1;              // follower NPCs crafting
    recipe_id recipe;          // what each NPC crafts
    bool components_in_pile = false; // the 2x4 lies in the pile instead of the NPC's hands
    bool avatar_crafts = false;      // the avatar crafts too, NPCs stand next to it (helpers)
    bool hungry = false;             // NPCs skip the test meal: hungry and thirsty, they look for food
};

struct scene {
    std::vector<npc *> npcs;
    double make_craft_ms = 0; // wall time of the make_craft calls that started the crafts
};

// clears map and avatar, sets midday, places the pile and the NPCs, starts every craft
scene build( const options &opt );

// one game turn for the crafters: every NPC's process_npc_turn (and the avatar's activity when
// it crafts), then calendar::turn += 1
void run_turn( scene &s, bool avatar_crafts );

// observable state for equivalence checks: each NPC's activity, craft progress, position,
// moves, inventory; the pile; messages
std::string snapshot( const scene &s );

} // namespace npc_craft_fixture

#endif // CATA_TESTS_NPC_CRAFT_FIXTURE_H
