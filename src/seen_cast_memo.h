#pragma once
#ifndef CATA_SRC_SEEN_CAST_MEMO_H
#define CATA_SRC_SEEN_CAST_MEMO_H

#include <array>
#include <cstdint>
#include <memory>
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
    // the distance metric (the circular distance option, `trigdist`): the cast
    // reads it, so a cast under the other metric is a different cast
    bool trigdist = false;
    // the inputs as the logs read them: every level's transparency and floor
    std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS> transparency;
    std::array<cata::mdarray<bool, point_bub_ms>, OVERMAP_LAYERS> floor;
    std::array<std::vector<zlight_write>, zlight_segments> logs;
    // per level, a box holding every cell a logged segment read (from the logs;
    // it only grows until the next full logged cast). A segment reads nothing
    // else, so an input changing outside every box changes no segment, and
    // the comparison and the copies stay inside the boxes.
    struct box {
        int x0 = MAPSIZE_X;
        int x1 = -1;
        int y0 = MAPSIZE_Y;
        int y1 = -1;
        bool empty() const {
            return x1 < x0;
        }
    };
    std::array<box, OVERMAP_LAYERS> reach;
    // Segments some recast has redone since the logs were made ("hot"); the
    // others' writes merged by max into dense grids (from the solid fill), so
    // a recast copies those and replays only the hot segments' logs.
    uint32_t hot = 0;
    bool cold_valid = false;
    std::unique_ptr<std::array<cata::mdarray<float, point_bub_ms>, OVERMAP_LAYERS>> cold;

    // Back-off where the view changes too much for the memo to pay (a burning
    // town, a fight): a recast that would redo more than a third of the
    // segments is cast plainly, and logging pauses for 2^backoff casts
    // (backoff grows by one each time, up to 6, and is reset by a recast that
    // paid).
    int backoff = 0;
    int cooldown = 0;
    long backed_off = 0;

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
