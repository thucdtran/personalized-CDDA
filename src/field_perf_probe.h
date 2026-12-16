#pragma once
#ifndef CATA_SRC_FIELD_PERF_PROBE_H
#define CATA_SRC_FIELD_PERF_PROBE_H

#include <cstdint>
#include <vector>

// Optional timing of map::process_fields(), per field type and phase, for the
// perf tests (tests/perf_fields_city_test.cpp). Off (nullptr) by default: the
// field loop then pays one predictable branch per field entry. Timing does
// not touch game state or the RNG.
struct field_perf_probe {
    struct per_type {
        // processors (spread, fire, ...) of entries older than 0 turns
        int64_t process_ns = 0;
        // field_entry::do_decay() plus on_field_modified() afterwards
        int64_t decay_ns = 0;
        // entries processed (age > 0), newborn entries (age 0), dead entries removed
        int64_t entries = 0;
        int64_t newborn = 0;
        int64_t removed = 0;
    };
    // indexed by field_type_id::to_i()
    std::vector<per_type> types;
    // whole process_fields() calls
    int64_t total_ns = 0;
    int64_t calls = 0;
    // submaps visited and tiles scanned in them, tiles that held a field
    int64_t submaps = 0;
    int64_t tiles_scanned = 0;
    int64_t tiles_with_fields = 0;

    // false: only the what-if switches below act, nothing is timed or counted
    bool timing = true;

    // "What if" switches for estimating bigger changes (perf tests only;
    // they change the simulation, so results are not comparable):
    // create_hot_air() adds nothing
    bool what_if_no_hot_air = false;
    // create_hot_air() adds this many puffs instead of 5 (-1: unchanged)
    int what_if_hot_air_puffs = -1;
    // gas entries (smoke, hot air, dust, ...) skip their processors
    bool what_if_no_gas_processing = false;
};

// Pass nullptr to switch off.
void set_field_perf_probe( field_perf_probe *probe );

#endif // CATA_SRC_FIELD_PERF_PROBE_H
