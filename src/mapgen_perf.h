#pragma once
#ifndef CATA_SRC_MAPGEN_PERF_H
#define CATA_SRC_MAPGEN_PERF_H

// Personal fork: generation speedups (tools/perf/MAPGEN.md).

#include <string>
#include <utility>
#include <vector>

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

// true (the default) unless CATA_NO_MAPGEN_ROW_SYMBOL_CACHE is set at startup: setting
// up a json mapgen works out what each symbol of its rows stands for in its palette
// (the map_key, whether it has terrain, its pieces) the first time the symbol appears,
// not at every tile.  Same pieces in the same order, same messages.  false: every tile.
namespace mapgen_perf
{
extern bool row_symbol_cache;

// true (the default) unless CATA_NO_CENSUS_UNIFORM_MAP is set at startup: the
// blueprint census (get_changed_ids_from_update) runs each blueprint on a scratch
// map whose submaps start uniform, so only those the blueprint writes to get
// per-tile storage, and the count skips levels still uniform in the base terrain
// (they add nothing).  Same terrain and furniture counts.  false: every submap
// filled tile by tile first, and every tile counted.
extern bool census_uniform_map;

// Tests: every json mapgen loaded (overmap terrain, nested and update), named, with
// its functions' weights and the places and pieces setting them up made.
std::vector<std::pair<std::string, std::string>> describe_json_mapgen_setups();
} // namespace mapgen_perf

#endif // CATA_SRC_MAPGEN_PERF_H
