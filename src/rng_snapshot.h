#pragma once
#ifndef CATA_SRC_RNG_SNAPSHOT_H
#define CATA_SRC_RNG_SNAPSHOT_H

#include <vector>

#include "rng.h"

// The world and item-seed engines together, for code that must leave both exactly
// as it found them (e.g. computing a cached UI string whose computation draws).
struct rng_engines_snapshot {
    cata_default_random_engine world;
    cata_default_random_engine item_seed;
};
rng_engines_snapshot rng_snapshot_engines();
void rng_restore_engines( const rng_engines_snapshot &s );

// The draws a piece of code made, recorded so that they can be made again without
// running it (e.g. when its result was cached): rng() and rng_bits() calls on the
// world engine, in order, with their arguments, and rng_item_seed() calls.
// `complete()` says whether every access to the world engine was one of those.
struct rng_draw_log {
    struct draw {
        bool bits;
        int lo;
        int hi;
    };
    std::vector<draw> draws;
    int item_seeds = 0;
    int engine_accesses = 0;
    bool complete() const {
        return engine_accesses == static_cast<int>( draws.size() );
    }
};
// start (log) or stop (nullptr) recording; not nestable
void rng_record_draws( rng_draw_log *log );
// makes the logged draws again, from the engines' current state
void rng_replay_draws( const rng_draw_log &log );

#endif // CATA_SRC_RNG_SNAPSHOT_H
