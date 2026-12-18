#pragma once
#ifndef CATA_SRC_SAVE_E_H
#define CATA_SRC_SAVE_E_H

// Personal fork, perf batch E (saving and loading): experimental caches that
// keep answers across turns. See tools/perf/SAVE_E.md.
//
// Every cache here is OFF by default until it has been played with
// "Verify caches" on. To turn them all on by default, change `default_on`
// below (the registry and the environment seeding follow it).
namespace save_e
{
constexpr bool default_on = false;

// The value a switch starts with: `default_on`, unless its environment
// variable is set ("0" off, anything else on).
bool env_or_default( const char *name );
// The value of the environment variable that gives the non-default value.
constexpr const char *flip_value()
{
    return default_on ? "0" : "1";
}

// Known-missing submap quads (mapbuffer.cpp). CATA_SAVE_E_MISSING.
bool missing_cache_enabled();
// Turning it on or off drops what it knew.
void set_missing_cache( bool on );

// Call-local fast path, not a cache (default on): map::actualize and the
// phase change pass of map::loadn read tiles from the submap they work on and
// skip per-tile steps that would return at once. CATA_NO_LOAD_ACTUALIZE_FASTPATH.
extern bool actualize_fastpath;
// Call-local fast path, not a cache (default on): overmap::unserialize fills
// each tile's map data summary straight into the layer, once per RLE run.
// CATA_NO_OVERMAP_LOAD_FASTPATH.
extern bool overmap_load_fastpath;
// Call-local fast path, not a cache (default on): overmap::serialize reads the
// map data summaries in place. CATA_NO_OVERMAP_SAVE_FASTPATH.
extern bool overmap_save_fastpath;
// Call-local, not a cache (default on): overmap::serialize writes the terrain
// layers and map data on a worker thread while the main thread writes the rest,
// then joins the text in the original order. CATA_NO_OVERMAP_SAVE_SPLIT.
extern bool overmap_save_split;

// What the mapbuffer's "is this quad on disk?" questions cost (tests, perf).
struct missing_counters {
    // questions about a quad not in memory (lookup_submap, submap_exists, submap_exists_approx)
    long asked = 0;
    // of those, answered "not on disk" from the cache without touching the disk
    long answered_from_cache = 0;
    // file_exist() calls on a zzip or quad file
    long stats = 0;
    // zzip::load calls (open, mmap, read the footer)
    long zzip_loads = 0;
    // the answer was "not on disk" after asking the disk
    long found_missing = 0;
    // a region's zzip entry list was read into the cache
    long regions_indexed = 0;
};
missing_counters &missing_stats();
void reset_missing_stats();
} // namespace save_e

#endif // CATA_SRC_SAVE_E_H
