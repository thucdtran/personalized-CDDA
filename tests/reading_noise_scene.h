#pragma once
#ifndef CATA_TESTS_READING_NOISE_SCENE_H
#define CATA_TESTS_READING_NOISE_SCENE_H

#include <string>

// Reading-in-a-noisy-world scene (tests/perf_reading_noise_test.cpp), shared with the
// equivalence tests for the changes it motivated.
namespace reading_noise
{

struct scene_config {
    bool rain = false;      // thunderstorm
    bool engine = false;    // car with its engine running next to the reading room
    bool fire = false;      // wooden house burning nearby
    int monsters = 0;       // monsters in earshot, outside the closed room
    bool horde = false;     // overmap horde entities in signal range + a car alarm
    int npcs = 0;           // NPCs talking

    bool any() const;
    std::string name() const;
};

// Builds the scene from the same seed every time (determinism reset recipe), avatar reading.
void build( const scene_config &cfg, unsigned seed );
// What the test harness does before each do_turn (keep the avatar fed, NPCs talk, alarm).
void per_turn( const scene_config &cfg, int t );
bool reading();
// (Re)starts the read activity on the avatar's book.
void start_reading();

} // namespace reading_noise

#endif // CATA_TESTS_READING_NOISE_SCENE_H
