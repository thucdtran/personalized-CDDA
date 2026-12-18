#pragma once
#ifndef CATA_SRC_SEEN_CAST_MEMO_H
#define CATA_SRC_SEEN_CAST_MEMO_H

#include <array>
#include <cstdint>
#include <vector>

#include "coordinates.h"
#include "map_scale_constants.h"
#include "mdarray.h"
#include "shadowcasting.h"

// Personal fork, batch E (tools/perf/MAPCACHE_E.md), switch CATA_SEEN_CAST_MEMO
// (experimental, off by default): the avatar's 3D sight cast kept across turns.
//
// While the avatar stays on one tile, something often changes the view a
// little (a door, smoke over a chimney, a floor rebuilt with nothing changed)
// and the whole cast runs again. The cast is 24 independent segments
// (shadowcasting.h, zlight_segment_reads) merged by max; this remembers each
// segment's writes and the inputs the cast read, and on a recast from the same
// tile runs again only the segments whose region holds an input that changed.
// The other segments' writes are replayed. Nothing has to tell it about
// changes: it compares the inputs themselves.
struct seen_cast_memo {
    // what the logs were cast from
    bool valid = false;
    tripoint_bub_ms origin;
    tripoint_abs_sm abs_sub;
    int penalty = 0;
    vertical_direction dir = vertical_direction::BOTH;
    // the inputs as the logs read them: every level's transparency and floor
    std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS> transparency;
    std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS> floor;
    std::array<std::vector<zlight_write>, zlight_segments> logs;

    // the last avatar cast, logged or not: a cast from the same tile logs
    bool have_last = false;
    tripoint_bub_ms last_origin;
    tripoint_abs_sm last_abs_sub;

    // counts, for tests and the doc
    long plain_casts = 0;
    long logged_casts = 0;
    long incremental_casts = 0;
    long segments_recast = 0;
};

// lightmap.cpp
extern bool seen_cast_memo_enabled;

#endif // CATA_SRC_SEEN_CAST_MEMO_H
