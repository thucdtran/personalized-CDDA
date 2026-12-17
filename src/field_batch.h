#pragma once
#ifndef CATA_SRC_FIELD_BATCH_H
#define CATA_SRC_FIELD_BATCH_H

#include <array>
#include <cstdint>
#include <vector>

#include "map_scale_constants.h"

class map;

/**
 * Batched map::on_field_modified() (FLAT_FIELDS, FLAT_DATA.md section 3.2).
 *
 * Everything on_field_modified() does is idempotent (a monotonic max, dirty
 * flags, a bit, set inserts) except the field revision, which takes a new
 * cache generation per call. During one map::process_fields() pass a tile's
 * second and later notifications with flags it already got are skipped, and
 * each level that was notified at all takes one more new generation when the
 * pass ends, so the revision afterwards is still newer than any value seen
 * during the pass. Only with flat fields on.
 */
struct field_modified_batch {
    enum : uint8_t {
        done_base = 1, done_transparency = 2, done_pathfinding = 4, done_support = 8
    };
    const map *active = nullptr;
    std::array<std::vector<uint8_t>, OVERMAP_LAYERS> done;
    std::vector<std::pair<int, int>> touched;
    std::array<bool, OVERMAP_LAYERS> level_touched{};
    uint64_t skipped = 0;
    uint64_t passed = 0;
};
field_modified_batch &get_field_modified_batch();

#endif // CATA_SRC_FIELD_BATCH_H
