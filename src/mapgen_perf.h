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

// true (the default) unless CATA_NO_LAZY_PARENT_TERRAIN is set at startup: checking a
// json mapgen builds its own terrain by tile only when the nested-overlap check first
// asks for it (where a nested map's terrain meets furniture), not for every mapgen.
// Building it reports nothing, so the messages are the same.  false: built for each.
extern bool lazy_parent_terrain;

// true (the default) unless CATA_NO_MAPGEN_SETUP_TRIMS is set at startup: setting up a
// json mapgen records each piece's phase as it is added (from the row symbol cache for
// row pieces, once per symbol), so finalizing sorts by the recorded phases instead of
// asking every piece; and a row of printable ASCII is read one byte per symbol instead
// of going through the UTF-8 splitter.  Same pieces in the same order.  false: as before.
extern bool setup_trims;

// true (the default) unless CATA_NO_MAPGEN_MERGE_ONCE is set at startup: finalizing a
// json mapgen's parameters merges each piece's parameters (only nested pieces have
// any) once per distinct piece while nothing could come out differently: a piece
// placed again with the parameters unchanged since its last merge, which reported
// nothing, would merge nothing and report nothing.  A nested map with no parameters
// to merge no longer builds the "within" context string.  false: every placement.
extern bool merge_parameters_once;

// true (the default) unless CATA_NO_SIBLING_OVERLAP_MEMO is set at startup: the sibling
// overlap check works out each nested variant's terrain and furniture tiles once per
// verification, not once per parent placing it, and looks each terrain tile up among a
// sibling's furniture tiles instead of comparing it with every one.  Same first overlap
// for every pair, so the same messages.  false: as before.
extern bool sibling_overlap_memo;

// Tests: when set, the nested-overlap checks write each comparison they make here, one
// line each, and report nothing, so a test can compare the decisions themselves.
extern std::string *overlap_trace_for_test;

// Tests: every json mapgen loaded (overmap terrain, nested and update), named, with
// its functions' weights and the places and pieces setting them up made.
std::vector<std::pair<std::string, std::string>> describe_json_mapgen_setups();
} // namespace mapgen_perf

#endif // CATA_SRC_MAPGEN_PERF_H
