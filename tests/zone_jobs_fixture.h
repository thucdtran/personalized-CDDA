#pragma once
#ifndef CATA_TESTS_ZONE_JOBS_FIXTURE_H
#define CATA_TESTS_ZONE_JOBS_FIXTURE_H

#include <string>
#include <vector>

#include "coordinates.h"

class Character;
class npc;

// Zone jobs next to a big stockpile: the zone_base_fixture base (a 7x7 unsorted
// pile of N items next to the avatar, plus category loot zones) with one kind
// of work zone south of it, worked by the avatar or by an NPC follower.
namespace zone_jobs_fixture
{

enum class job {
    construct_missing, // wood wall blueprints; no wood sheets/panels or nails anywhere
    construct_fetch,   // the same, with the materials in the stockpile
    farm,              // farm plots on untilled dirt; the hoe is in the stockpile
    chop_trees,        // trees in a chop zone; the axe is in the stockpile
    butcher,           // chicken corpses in a corpse zone; the knife is in the stockpile
};

std::string job_name( job j );

struct scene {
    job kind = job::farm;
    std::vector<tripoint_bub_ms> sites;  // work tiles
    std::vector<tripoint_bub_ms> pile;   // unsorted stockpile tiles
    npc *worker = nullptr;               // set when an NPC does the work
};

// Resets the world and builds the scene: items in the pile, sites work tiles.
// The worker (avatar, or an NPC follower when use_npc) stands next to the pile
// with a backpack, a hammer and a saw and the fabrication skill to build.
scene build( job kind, int items, int sites, bool use_npc );

// Starts the job: assigns the multi-activity (avatar) or gives the order (NPC).
void start( scene &s );

Character &worker( scene &s );

// Work units finished so far (walls built, plots tilled, trees felled,
// corpses butchered).
int done( const scene &s );

} // namespace zone_jobs_fixture

#endif // CATA_TESTS_ZONE_JOBS_FIXTURE_H
