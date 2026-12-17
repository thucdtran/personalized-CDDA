#pragma once
#ifndef CATA_SRC_MAPGEN_PERF_H
#define CATA_SRC_MAPGEN_PERF_H

// Personal fork: generation speedups (tools/perf/MAPGEN.md).

// true (the default) unless CATA_MAPGEN_EAGER_CACHES is set at startup: marking
// a level's lightmap dirty, asking for its vehicle zones, and adding a submap
// with no vehicles to the vehicle list leave a level with no cache yet as it
// is (a new cache starts dirty and holds no vehicles), so mapgen's scratch maps
// don't allocate and clear a multi-megabyte cache per level. false: the cache
// is allocated, as before.
extern bool mapgen_lazy_caches;

// true (the default) unless CATA_OVERMAP_SAFE_SCAN_FULL is set at startup:
// overmap::can_place_special, checking the spawn radius of a special for
// SAFE_AT_WORLDGEN specials, skips the lookup of tiles not in their overmap's
// safe_at_worldgen (every such special's tiles are in it, and it only grows).
// false: every tile looked up, as before.
extern bool overmap_safe_scan_fast;
// Tests only: with overmap_safe_scan_fast, skip every tile, so a test can tell
// which refusals the scan alone made.
extern bool overmap_safe_scan_skip_all_for_test;

#endif // CATA_SRC_MAPGEN_PERF_H
