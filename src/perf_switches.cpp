#include "perf_switches.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#include "butcher_stack_display.h"
#include "cache_verify.h"
#include "flood_fill_rows.h"
#include "char_flag_sources.h"
#include "crafting_gui_helpers.h"
#include "debug.h"
#include "display_stack_key.h"
#include "efile_fastpath.h"
#include "eoc_fastpath.h"
#include "eoc_profile.h"
#include "event_statistics.h"
#include "field.h"
#include "fire_burn.h"
#include "fire_fuel.h"
#include "inventory_listing_fastpath.h"
#include "item_processing_fastpath.h"
#include "item_weight_epoch.h"
#include "keep_data.h"
#include "light_parallel.h"
#include "map.h"
#include "map_shift_caches.h"
#include "mapbuffer.h"
#include "mapcache_e.h"
#include "mapgen_perf.h"
#include "monster_perf.h"
#include "name_perf.h"
#include "nested_load_fastpath.h"
#include "npc_ai_perf.h"
#include "npc_craft_cache.h"
#include "output.h"
#include "perf_hooks.h"
#include "pocket_sum_cache.h"
#include "recipe_dictionary.h"
#include "route_fail_memo.h"
#include "reconcile_walk.h"
#include "save_accel.h"
#include "save_e.h"
#include "scent_map.h"
#include "sound_fire_memo.h"
#include "stacking_fastpath.h"
#include "string_formatter.h"
#include "submap.h"
#include "sunlight_cache.h"
#include "uilist.h"
#include "vehicle_perf.h"
#include "weather_decay_switch.h"
#include "zone_perf.h"

// Switches with no header of their own (defined next to the code that reads them).
extern bool flat_transparency_enabled;        // lightmap.cpp
extern bool perf_fov_trace;                   // lightmap.cpp
extern bool seen_cast_memo_enabled;           // lightmap.cpp
extern bool level_reach_scan_fast;            // map_visibility.cpp
extern bool saved_recipes_fastpath;           // item.cpp
extern bool sort_context_cache_enabled;       // crafting_gui_helpers.cpp
extern bool reachability_fast_predicate;      // creature_tracker.cpp
extern bool reachability_rows;                // creature_tracker.cpp (batch E)
void set_reachability_rows( bool on );        // creature_tracker.cpp
extern bool reachability_sky_shortcut;        // creature_tracker.cpp (option)
extern bool food_no_material_default_heat;    // item.cpp (option)
#if defined(TILES)
extern bool tint_overlay_off;                 // cata_tiles.cpp
bool sdl_fast_param_checks();                 // sdltiles.cpp
void set_sdl_fast_param_checks( bool fast );
#endif
namespace background_load
{
extern bool enabled;
extern bool browse_while_loading;
extern bool progress_screen;
extern bool early_messages;
extern bool prepare_tileset;
extern bool again_after_game;
extern bool cosmetic_menu_sounds;
extern bool new_world;
} // namespace background_load
namespace load_cache
{
extern bool verification_stamp_enabled;
extern bool blueprint_cache_enabled;
extern bool stamp_error_replay_enabled;
extern bool load_error_popups_once;
} // namespace load_cache

namespace perf_switches
{
namespace
{

// A bool variable read where it is used; DEF is its value with the variable unset.
#define PERF_BOOL( NAME, LABEL, DESC, VAR, DEF, WHEN ) \
    entry{ NAME, LABEL, DESC, kind::boolean, DEF, applies::WHEN, \
           []() { return static_cast<int>( VAR ); }, []( int v ) { VAR = v != 0; } }
// The same through a getter and a setter (a flush, or storage behind a function).
#define PERF_BOOL_FN( NAME, LABEL, DESC, GET, SET, DEF, WHEN ) \
    entry{ NAME, LABEL, DESC, kind::boolean, DEF, applies::WHEN, \
           []() { return static_cast<int>( GET ); }, []( int v ) { SET( v != 0 ); } }
#define PERF_INT( NAME, LABEL, DESC, GET, SET, DEF, LO, HI, WHEN ) \
    entry{ NAME, LABEL, DESC, kind::integer, DEF, applies::WHEN, \
           []() { return static_cast<int>( GET ); }, []( int v ) { SET( v ); }, LO, HI }
// Read once at startup by code that asks the environment itself: shown, not changed.
#define PERF_STARTUP( NAME, LABEL, DESC ) \
    entry{ NAME, LABEL, DESC, kind::boolean, 0, applies::startup, \
           []() { return static_cast<int>( env_flag( NAME ) ); }, nullptr }
// A game option: shown here, changed in Settings.
#define PERF_OPTION( NAME, LABEL, DESC, VAR ) \
    entry{ NAME, LABEL, DESC, kind::boolean, 0, applies::option, \
           []() { return static_cast<int>( VAR ); }, nullptr }

bool env_flag( const char *name )
{
    const char *v = std::getenv( name );
    return v != nullptr && *v != '\0' && *v != '0';
}

entry flip( entry e, const char *env_value )
{
    e.flip_env = env_value;
    return e;
}

entry changes_results( entry e )
{
    e.changes_results = true;
    return e;
}

entry as( role r, entry e )
{
    e.kind_of = r;
    return e;
}

// A batch E cache: off by default on this branch until it has been played
// with Verify caches on (its own header has the default; one line flips it).
entry experimental( entry e )
{
    e.experimental = true;
    e.flip_env = e.default_value != 0 ? "0" : "1";
    return e;
}

entry no_env( entry e )
{
    e.from_env = false;
    return e;
}

// Every submap anywhere switches storage too, so no field sits in the other
// layout (field.h: set_flat_fields_enabled only affects submaps made later).
void set_flat_fields_everywhere( bool on )
{
    set_flat_fields_enabled( on );
    for( auto &sm : MAPBUFFER ) {
        if( sm.second ) {
            sm.second->set_flat_fields( on );
        }
    }
}

void set_pocket_sum_cache( bool on )
{
    pocket_sum_cache::enabled = on;
    pocket_sum_cache::invalidate_all();
}

void set_fire_fuel_summary( bool on )
{
    fire_fuel_summary::enabled = on;
    // every tile summary is rebuilt before it is used again
    ++item_fire_key_epoch;
}

void set_name_fastpath( bool on )
{
    name_fastpath::enabled = on;
    clear_recipe_name_cache();
    clear_type_tname_cache();
}

void set_monster_path( monster_perf::fast f, bool on )
{
    monster_perf::set( f, on );
}

void set_eoc_path( eoc_fastpath::path p, bool on )
{
    eoc_fastpath::set_enabled( p, on );
}

void set_efile_fastpath( bool on )
{
    efile_fastpath::set_override( on ? 1 : 0 );
}

void set_zone_change( zone_perf::change c, bool old )
{
    zone_perf::set_old_path( c, old );
}

std::vector<entry> build()
{
    using zc = zone_perf::change;
    using mf = monster_perf::fast;
    using ep = eoc_fastpath::path;
    std::vector<entry> v = {
        // --- checks ---------------------------------------------------------------------------
        as( role::check, PERF_BOOL( "CATA_VERIFY_CACHES", "Verify caches (all)",
                   "Check: every cache and memo of the perf work also works its answer out the slow way and logs any difference to debug.log, once per cache and kind, with a backtrace (tools/perf/SWITCHES.md, Caches).  Turns the verify switches below on too.  Slow.",
                   cache_verify::all, 0, now ) ),
        as( role::check, PERF_BOOL( "CATA_FLAT_FIELDS_VERIFY", "Verify flat field terrain facts",
                   "Check: compare every terrain fact the field code uses with a fresh computation (debugmsg on a difference).  Slow.",
                   flat_fields_check::verify, 0, now ) ),
        as( role::check, PERF_BOOL( "CATA_FIRE_FUEL_VERIFY", "Verify fire fuel summaries",
                   "Check: rebuild every reused fire fuel summary and compare (debugmsg on a difference).  Slow.",
                   fire_fuel_summary::verify, 0, now ) ),
        as( role::check, PERF_BOOL_FN( "CATA_ITEM_WEIGHT_CACHE_VERIFY", "Verify item weight cache",
                      "Check: compare every cached weight with a fresh one (debugmsg on a difference).  Slow.",
                      item_weight_epoch::cache_verify(), item_weight_epoch::set_cache_verify, 0, now ) ),
        as( role::check, PERF_BOOL( "CATA_POCKET_SUM_CACHE_VERIFY", "Verify pocket sum cache",
                   "Check: compare every cached pocket sum with a fresh one (debugmsg on a difference).",
                   pocket_sum_cache::verify, 0, now ) ),
        as( role::check, PERF_BOOL_FN( "CATA_EOC_NEAR_OM_VERIFY", "Verify EOC near-overmap memo",
                      "Check: every near_om answer from the memo or the snapshot is recomputed the original way (debugmsg on a difference).",
                      eoc_fastpath::near_om_verify(), eoc_fastpath::set_near_om_verify, 0, now ) ),
        // --- fields, fire, light, scent, sound -----------------------------------------
        PERF_BOOL_FN( "CATA_NO_FLAT_FIELDS", "Flat field storage",
                      "Submaps keep their fields in flat arrays (field_block) instead of a map per tile.  Changing it converts every loaded submap; entries stay as they are.",
                      flat_fields_enabled(), set_flat_fields_everywhere, 1, flushed ),
        PERF_BOOL( "CATA_NO_FLAT_TRANSPARENCY", "Flat fields in transparency build",
                   "The transparency cache build reads fields from the flat arrays.  Same cache either way.",
                   flat_transparency_enabled, 1, now ),
        PERF_BOOL_FN( "CATA_NO_FIRE_FUEL_SUMMARY", "Fire fuel summaries",
                      "Fires walk only the items on their tile that can burn.  Changing it makes every tile summary rebuild before use.",
                      fire_fuel_summary::enabled, set_fire_fuel_summary, 1, flushed ),
        PERF_BOOL( "CATA_NO_HOT_UNBREAKABLE", "UNBREAKABLE from hot flag bits",
                   "Fire burn reads UNBREAKABLE from the item's hot flag bits instead of three set lookups.",
                   fire_fast_paths::hot_unbreakable, 1, now ),
        no_env( PERF_BOOL( "fire_fast_paths", "Fire processing fast paths",
                           "Code-only knob (no environment variable; tests flip it): fire tiles skip empty spawns, one-submap neighbour lookups, single flag cache rebuilds, inert-item and front-cache lookups.",
                           fire_fast_paths::enabled, 1, now ) ),
        no_env( PERF_BOOL_FN( "burn_simulation_cache", "Burn simulation cache",
                              "Code-only knob: per-type burn results are cached.  Changing it forgets the cache.",
                              burn_simulation_cache_is_enabled(), set_burn_simulation_cache_enabled, 1, flushed ) ),
        no_env( PERF_BOOL_FN( "field_fast_paths", "Field processing fast paths",
                              "Code-only knob: map::add_field, spread_gas and field decay fast paths.",
                              field_fast_paths_enabled(), set_field_fast_paths_enabled, 1, now ) ),
        flip( PERF_BOOL( "CATA_RAIN_DECAY_SKIP", "Rain decay entry skip",
                         "While it rains, field decay subtracts each tile's entry count instead of walking copies of the entries.  CATA_RAIN_DECAY_SKIP=0 turns it off.",
                         rain_decay_skip_enabled, 1, now ), "0" ),
        PERF_BOOL( "CATA_SCENT_REFERENCE", "Reference scent update",
                   "On: the original scent diffusion code runs instead of the fast one.  Same scent either way.",
                   scent_map::use_reference_update, 0, now ),
        flip( PERF_BOOL( "CATA_SOUND_FIRE_MEMO", "Sound fire memo",
                         "Sound processing remembers per source whether it is probably a fire, instead of asking for every listener.  CATA_SOUND_FIRE_MEMO=0 turns it off.",
                         sounds::fire_memo_enabled, 1, now ), "0" ),
        PERF_BOOL( "CATA_SCENE_UNIFORM_OFF", "Uniform submap shortcut",
                   "The outside and floor cache builds skip a uniform submap whose terrain marks nothing.",
                   scene_uniform_shortcut, 1, now ),
        PERF_BOOL( "CATA_SHIFT_TRANSPARENCY_REBUILD", "Keep transparency caches on shift",
                   "Map shifts move the transparency and sight caches with the map and rebuild only the new submaps.",
                   shift_keeps_transparency, 1, now ),
        flip( PERF_INT( "CATA_LIGHT_THREADS", "Light casting threads",
                            "Buffered light sources are cast by this many workers (0: the original serial loop).  Bit-identical results for every value.",
                            light_parallel_threads(), light_parallel_threads() = , 0, 0, 64, now ), "4" ),
        as( role::tuning, no_env( PERF_INT( "light_min_sources", "Parallel light minimum sources",
                          "Code-only knob: levels with fewer buffered light sources than this take the serial loop.",
                          light_parallel::min_sources(), light_parallel::min_sources() = static_cast<size_t>, 64, 0, 1000000,
                          now ) ) ),
        no_env( PERF_BOOL( "sunlight_incremental", "Incremental sunlight pass",
                           "Code-only knob: a level under roofs redoes only the tiles whose inputs changed since its last sunlight pass (tools/perf/MAP_CACHES.md).",
                           sunlight_incremental, 1, now ) ),
        // --- batch E (tools/perf/MAPCACHE_E.md): experimental, off by default ------
        as( role::experimental, PERF_BOOL( "CATA_SEEN_CAST_MEMO", "Sight cast memo (batch E, experimental)",
                                           "Experimental: while the avatar stays on one tile, a recast of its view redoes only the parts of the cast (of 24) that read a changed tile, and replays the rest.  Same view either way.  CATA_SEEN_CAST_MEMO=1 turns it on.",
                                           seen_cast_memo_enabled, mapcache_e_default_on ? 1 : 0, now ) ),
        as( role::experimental, PERF_BOOL( "CATA_LEVEL_REACH_SCAN", "Level reach scan (batch E, experimental)",
                                           "Experimental: the test whether the view reaches a level below the avatar ORs blocks of cells instead of testing each.  Same answer.  CATA_LEVEL_REACH_SCAN=1 turns it on.",
                                           level_reach_scan_fast, mapcache_e_default_on ? 1 : 0, now ) ),
        as( role::debug, PERF_BOOL( "CATA_PERF_FOV_TRACE", "Trace field of view rebuilds",
                   "Debug: print to stderr what marks the avatar's field of view for a recast (tools/perf/FOV.md).",
                   perf_fov_trace, 0, now ) ),
        // --- generation ------------------------------------------------------------------
        PERF_BOOL( "CATA_MAPGEN_EAGER_CACHES", "Lazy level caches in mapgen",
                   "Mapgen's scratch maps don't allocate a level cache until something needs it.",
                   mapgen_lazy_caches, 1, now ),
        PERF_BOOL( "CATA_OVERMAP_SAFE_SCAN_FULL", "Overmap safe-spawn scan shortcut",
                   "Placing a special skips the lookup of tiles that cannot hold a SAFE_AT_WORLDGEN special.",
                   overmap_safe_scan_fast, 1, now ),
        // --- monsters ----------------------------------------------------------------------
        PERF_BOOL( "CATA_NO_FAST_MONSTER_TURNS", "Reference monster turns",
                   "On: per-turn monster processing takes the original code paths everywhere.",
                   monster_perf::reference_paths, 0, now ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=tile_flags", "Monster move: one tile read",
                            "will_move_to reads the tile's terrain and furniture once for all its flag tests.",
                            monster_perf::path_enabled( mf::tile_flags ),
                            []( bool on ) { set_monster_path( mf::tile_flags, on ); }, 1, now ), "tile_flags" ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=field_facts", "Monster move: field facts",
                            "will_move_to reads only the field types that can block a monster or be impassable.",
                            monster_perf::path_enabled( mf::field_facts ),
                            []( bool on ) { set_monster_path( mf::field_facts, on ); }, 1, now ), "field_facts" ),
        experimental( PERF_BOOL_FN( "CATA_REACHABILITY_ROWS", "Reachability flood: kept tile-test rows",
                                    "Batch E (tools/perf/MONMOVE_E.md).  The reachability flood keeps its tile test as rows of bits from one flood to the next (each row rebuilt when the transparency, terrain, furniture, vehicles or, with impassable field types, fields under it change) and walks a word at a time.  Same tiles in the same order, so the same creature lists.",
                                    reachability_rows, set_reachability_rows, reachability_rows_default, flushed ) ),
        experimental( PERF_BOOL( "CATA_CHAR_FLAG_SOURCES", "Character flags: body part and buff sources",
                                 "Batch E (tools/perf/MONMOVE_E.md).  Character::has_flag skips the body part and martial arts buff walks for a flag that no body part type and no buff lists (tables from the loaded data, rebuilt when it changes).  Hot when monsters look at or hit the player.",
                                 char_flag_sources::enabled, char_flag_sources::default_enabled, now ) ),
        experimental( PERF_BOOL( "CATA_WOUND_PAIN_HOIST", "Character pain: one immunity test",
                                 "Batch E (tools/perf/MONMOVE_E.md).  Character::get_pain asks once whether the character is immune to pain instead of once per wound.  Keeps no state.",
                                 wound_pain_hoist::enabled, wound_pain_hoist::default_enabled, now ) ),
        experimental( PERF_BOOL_FN( "CATA_ROUTE_FAIL_MEMO", "Monster route: failed-route memo",
                                    "Batch E (tools/perf/MONMOVE_E.md).  A monster whose search for a route failed after exploring everything it could reach does not search again from inside that area while nothing the search reads has changed (terrain, furniture, the pathfinding and outside caches, fields that can stop monsters, vehicles nearby, the monster's type and movement state).  The straight-line check still runs.  Off: every search runs.",
                                    route_fail_memo::enabled, route_fail_memo::set_enabled,
                                    route_fail_memo::default_enabled, flushed ) ),
        PERF_BOOL( "CATA_NO_FAST_REACHABILITY", "Fast reachability tile test",
                   "The reachability flood reads terrain and furniture straight from the submaps.  Same zones either way.",
                   reachability_fast_predicate, 1, now ),
        changes_results( PERF_OPTION( "REACHABILITY_SKY_SHORTCUT", "Skip empty sky in reachability",
                                      "Game option (Settings -> Debug): open-air sky levels are flooded in one step.  Same candidates, different order.",
                                      reachability_sky_shortcut ) ),
        // --- items -------------------------------------------------------------------------
        PERF_BOOL( "CATA_NO_ITEM_FASTPATH", "Item processing fast paths",
                   "Per-turn item processing fast paths (off: the original code, and the two below off too).",
                   item_processing_fastpath::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_HEAT_TER_MEMO", "Heat scan terrain memo",
                   "The heat radiation scan reuses the last terrain's heat instead of looking it up per tile.",
                   item_processing_fastpath::heat_ter_memo, 1, now ),
        PERF_BOOL( "CATA_NO_LAZY_WATERTIGHT", "Lazy watertight check",
                   "Item processing works out whether an item is in a watertight container only when it can matter.",
                   item_processing_fastpath::lazy_watertight, 1, now ),
        PERF_BOOL( "CATA_NO_NESTED_LOAD_FASTPATH", "Nested container load fast paths",
                   "Loading items moves saved contents into their pockets instead of copying them, and skips the item type scan of ammo pockets when the rounds' own type settles the size check.",
                   nested_load_fastpath::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_ADD_ITEMS_BATCH", "Batched add_items",
                   "map::add_items puts many items on a tile in one pass.",
                   map::add_items_batch_enabled, 1, now ),
        PERF_BOOL( "CATA_RECONCILE_FULL_WALK", "Reconcile walk skips no-op items",
                   "The wakeup reconcile walk visits only items that can have work.",
                   reconcile_fast_walk, 1, now ),
        flip( PERF_BOOL_FN( "CATA_ITEM_WEIGHT_CACHE", "Item weight cache",
                            "item::weight() results are cached until anything they read changes.  Changing it drops every cached weight.  CATA_ITEM_WEIGHT_CACHE=0 turns it off.",
                            item_weight_epoch::cache_enabled(), item_weight_epoch::set_cache_enabled, 1, flushed ), "0" ),
        PERF_BOOL_FN( "CATA_NO_POCKET_SUM_CACHE", "Pocket sum cache",
                      "Pocket volume and weight sums are cached inside pickup / try_add scopes.  Changing it drops every cached sum.",
                      pocket_sum_cache::enabled, set_pocket_sum_cache, 1, flushed ),
        PERF_BOOL( "CATA_NO_STACKING_FASTPATH", "Container name stacking",
                   "aggregated_contents() makes one stacks_with() call where both groups ask the same.",
                   stacking_fastpath::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_AGGREGATE_FASTPATH", "Container name deferred grouping",
                   "aggregated_contents() counts groups first and compares items only for the group it returns, when no item in the container holds items (tools/perf/EFILES.md).",
                   stacking_fastpath::deferred, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EFILE_FASTPATH", "E-file fast paths",
                      "E-devices with many files: skip-copy and transfer answers from per-device lists built once per scope (tools/perf/EFILES.md).  No state outlives one call.",
                      efile_fastpath::enabled(), set_efile_fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_DISPLAY_STACK_KEY", "Display stack key",
                   "Item lists compare a stacking hash before the full comparison.  Applies to menus opened after the change.",
                   display_stacking::use_keys, 1, now ),
        PERF_BOOL( "CATA_NO_LISTING_LEAF_SKIP", "Inventory listing leaf skip",
                   "Inventory menus skip the contents walk for items with empty pockets.",
                   inventory_listing::skip_childless, 1, now ),
        PERF_BOOL_FN( "CATA_NO_NAME_FASTPATH", "Name fast paths",
                      "ASCII lcmatch, compiled item filters, remembered recipe and type names.  Changing it forgets the remembered names.",
                      name_fastpath::enabled, set_name_fastpath, 1, flushed ),
        PERF_BOOL( "CATA_NO_SAVED_RECIPES_FASTPATH", "Saved recipes shortcut",
                   "get_saved_recipes() returns at once for items without saved recipes.",
                   saved_recipes_fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_BUTCHER_STACK_INDEX", "Butcher menu name index",
                   "The butcher menu groups items by name through a hash map.",
                   butcher_stack_index_enabled(), 1, now ),
        PERF_OPTION( "FOOD_NO_MATERIAL_DEFAULT_HEAT", "Default heat for foods without materials",
                     "Game option (Settings -> Debug): foods with no materials warm and cool like other food.  Changes behaviour.",
                     food_no_material_default_heat ),
        // --- NPCs, zones, crafting ------------------------------------------------------------
        PERF_BOOL( "CATA_NO_NPC_CRAFT_CACHE", "NPC stockpile scan fast paths",
                   "NPCs next to a stockpile filter items before line of sight, rate food once and remember flags per scan.",
                   npc_craft_cache::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_NPC_ROUTE_MEMO", "NPC route avoid memo",
                   "NPC routes remember each tile's avoid answer for one search instead of asking up to 8 times.  The memo lives for one route call.",
                   npc_ai_perf::memo_avoid, 1, now ),
        PERF_BOOL( "CATA_NO_DARK_PRUNE_HOIST", "Zone job light test hoist",
                   "Zone jobs work out the worker's blindness and own light once per location pruning, not once per tile.",
                   npc_ai_perf::dark_prune_hoist, 1, now ),
        PERF_BOOL( "CATA_NO_NUTRIENT_MEMO", "NPC food nutrient memo",
                   "While an NPC scans for food, default nutrients are remembered per (character, type, flags) (tools/perf/ACTIVITIES_UPS.md).  A scope lives one scan.",
                   npc_craft_cache::nutrient_memo_enabled, 1, now ),
        PERF_BOOL( "CATA_ZONE_LEGACY", "Zone legacy paths (all)",
                   "On: the original loot-sorting and zone-query code paths.",
                   zone_perf::legacy, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_REQ_INVENTORY", "Zone legacy: requirement inventory",
                      "On: a zone job's materials check sees every stockpile item, as before.",
                      zone_perf::old_path( zc::requirement_inventory ),
                      []( bool old ) { set_zone_change( zc::requirement_inventory, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_CONSTRUCT_INVENTORY", "Zone legacy: construction inventory",
                      "On: construction sites are checked against every reachable item, as before.",
                      zone_perf::old_path( zc::construction_inventory ),
                      []( bool old ) { set_zone_change( zc::construction_inventory, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_DEST_CAPACITY", "Zone legacy: destination capacity",
                      "On: loot sorting sums a destination's free volume for every item considered.",
                      zone_perf::old_path( zc::dest_capacity ),
                      []( bool old ) { set_zone_change( zc::dest_capacity, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_SCAN_ZONE_MEMO", "Zone legacy: scan zone memo",
                      "On: zone-type and filtered-zone questions are asked again every time.",
                      zone_perf::old_path( zc::scan_zone_memo ),
                      []( bool old ) { set_zone_change( zc::scan_zone_memo, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_BATCH_ZONE_PREFILTER", "Zone legacy: batch prefilter",
                      "On: loot sorting's look for more to carry works out every item's destination.",
                      zone_perf::old_path( zc::batch_zone_prefilter ),
                      []( bool old ) { set_zone_change( zc::batch_zone_prefilter, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_BATCH_ORDER", "Zone legacy: batch order",
                      "On: that look tests whether an item fits before its zone.",
                      zone_perf::old_path( zc::batch_order ),
                      []( bool old ) { set_zone_change( zc::batch_order, old ); }, 0, now ),
        // --- effects on condition ------------------------------------------------------------
        PERF_BOOL_FN( "CATA_NO_EOC_NEAR_OM", "EOC: near overmap terrain memo",
                      "u_near_om_location / npc_near_om_location answers remembered while overmap terrain is unchanged (epoch-checked) (tools/perf/EOC.md).",
                      eoc_fastpath::enabled( ep::near_om ), []( bool on ) { set_eoc_path( ep::near_om, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_CONST_IDS", "EOC: constant trait ids",
                      "u_has_trait / u_has_any_trait with constant names use ids resolved at load.",
                      eoc_fastpath::enabled( ep::const_ids ), []( bool on ) { set_eoc_path( ep::const_ids, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_EVENT_CTX", "EOC: event context once",
                      "Event EOCs build the event's context once per event, not once per EOC.",
                      eoc_fastpath::enabled( ep::event_ctx ), []( bool on ) { set_eoc_path( ep::event_ctx, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_MATH_ARGS", "EOC: math arguments by reference",
                      "Math functions read their arguments by reference instead of copying them on every evaluation.",
                      eoc_fastpath::enabled( ep::math_args ), []( bool on ) { set_eoc_path( ep::math_args, on ); }, 1, now ),
        as( role::debug, PERF_BOOL( "CATA_EOC_PROFILE", "Time EOCs",
                   "Debug: time every EOC activation by id (report from the EOC profile).",
                   effect_on_conditions::profile_flag(), 0, now ) ),
        PERF_BOOL( "CATA_NO_LAZY_AVAILABILITY", "Crafting: lazy availability",
                   "The crafting menu works out a recipe's secondary availability only when shown.  Menus opened after the change.",
                   availability::lazy_enabled(), 1, now ),
        PERF_BOOL( "CATA_NO_CRAFT_ESTIMATE_CACHE", "Crafting: estimate cache",
                   "The crafting menu remembers time and success estimates per recipe for the session.",
                   crafting_session_caches::estimate_cache_enabled(), 1, now ),
        PERF_BOOL( "CATA_NO_INCREMENTAL_RECIPE_FILTER", "Crafting: incremental filter",
                   "Typing a longer name filter narrows the previous result instead of filtering everything again.",
                   recipe_filter_memo::enabled(), 1, now ),
        PERF_BOOL( "CATA_NO_SORT_CONTEXT_CACHE", "Crafting: sort context cache",
                   "The crafting menu's sort context is built once per crafter per session.",
                   sort_context_cache_enabled, 1, now ),
        PERF_BOOL( "CATA_NO_KEEP_RECIPE_IDS", "Recipe set: keep id set",
                   "Adding a recipe to a recipe set updates its id set instead of dropping it.",
                   recipe_subset::keep_ids_enabled(), 1, now ),
        PERF_BOOL( "CATA_NO_LAZY_RECIPE_INDEX", "Recipe set: lazy index",
                   "Recipe sets index recipes by category and component on first question, not on every add.",
                   recipe_subset::lazy_index_enabled(), 1, now ),
        // --- vehicles ---------------------------------------------------------------------------
        PERF_BOOL( "CATA_NO_VEH_FLAG_BITS", "Vehicle part flag bits",
                   "has_part() tests the part type's bitflag instead of its string flag set.",
                   vehicle_perf::flag_bits, 1, now ),
        PERF_BOOL( "CATA_NO_VEH_LAZY_CONTROLS", "Vehicle lazy controls check",
                   "vehicle::idle() looks for the player at the controls only when the vehicle has turrets.",
                   vehicle_perf::lazy_controls, 1, now ),
        PERF_BOOL( "CATA_NO_VEH_RECHARGE_SKIP", "Vehicle recharge skip",
                   "Vehicle item processing skips the recharger lookup when the vehicle has no recharger.",
                   vehicle_perf::recharge_skip, 1, now ),
        PERF_BOOL( "CATA_NO_VEH_CACHING_POS_ONCE", "Vehicle caching: position once",
                   "map::do_vehicle_caching() computes each part's position once.",
                   vehicle_perf::caching_pos_once, 1, now ),
        PERF_BOOL( "CATA_NO_VEH_SCENT_WALK", "Vehicle scent blocker walk",
                   "map::scent_blockers() walks vehicles without building a list.",
                   vehicle_perf::scent_walk, 1, now ),
        changes_results( PERF_BOOL( "CATA_NO_VEH_STABLE_ORDER", "Vehicle stable order",
                                    "Determinism fix, not a speed-up: vehicle collisions and the part cache use a run-independent order.  Off: heap address order (differs between runs).",
                                    vehicle_perf::stable_order, 1, now ) ),
        // --- saving and loading -----------------------------------------------------------------
        PERF_BOOL_FN( "CATA_SAVE_NO_SKIP", "Save: skip unchanged files",
                      "Saving skips map and overmap files whose content is unchanged.  The reference path forgets what it knew, so changing it is safe.",
                      save_accel::skip_unchanged(), save_accel::set_skip_unchanged, 1, now ),
        PERF_BOOL_FN( "CATA_SAVE_NO_PARALLEL", "Save: parallel compression",
                      "Saving compresses map files on several threads.",
                      save_accel::parallel_compress(), save_accel::set_parallel_compress, 1, now ),
        as( role::tuning, flip( PERF_INT( "CATA_SAVE_THREADS", "Save: compression threads",
                            "Threads compressing on save, main thread included (0: hardware default, up to 16).",
                            save_accel::thread_setting(), save_accel::set_threads, 0, 0, 64, now ), "2" ) ),
        PERF_BOOL( "CATA_NO_LOAD_ACTUALIZE_FASTPATH", "Map load: per-tile steps from the submap",
                   "Loading submaps into the map (save load, map shifts) reads each tile from its submap and skips per-tile steps (funnels, plants, fruit, sap, radiation, cosmetic fields, phase change) that would return at once.  Same results.",
                   save_e::actualize_fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_OVERMAP_LOAD_FASTPATH", "Overmap load: map data summaries per run",
                   "Reading an overmap from the save stores each tile's map data summary directly, looked up once per run of identical terrain, instead of through absolute coordinates per tile.  Same results.",
                   save_e::overmap_load_fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_OVERMAP_SAVE_FASTPATH", "Overmap save: summaries read in place",
                   "Writing an overmap reads each tile's map data summary in place instead of copying a pointer per tile.  Same file.",
                   save_e::overmap_save_fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_OVERMAP_SAVE_SPLIT", "Overmap save: terrain on a worker",
                   "Writing an overmap writes its terrain layers and map data summaries on a worker thread while the main thread writes the rest, then joins them in the original order.  Same file.",
                   save_e::overmap_save_split, 1, now ),
        // batch E: experimental, off until played with Verify caches (save_e.h: default_on)
        experimental( PERF_BOOL_FN( "CATA_SAVE_E_MISSING", "Known-missing submaps (experimental)",
                            "Remembers which map quads are not on disk (and, for compressed worlds, which quads each region file holds), so walking into new ground or generating a building does not open the save files again for every submap.  Dropped when a quad is written, the world or dimension changes, or this is changed.  CATA_SAVE_E_MISSING=1 turns it on.",
                            save_e::missing_cache_enabled(), save_e::set_missing_cache, save_e::default_on, flushed ) ),
        PERF_BOOL( "CATA_NO_BG_LOAD", "Background load at main menu",
                   "The main menu starts loading the last world's game data in the background.  Applies the next time the main menu opens.",
                   background_load::enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH", "Load: achievement watchers",
                   "Building the achievement watchers when a save loads (or a game starts) reads event sets in place and computes each event transformation once, instead of copying the sets and recomputing every transformation for each statistic that uses it.  Same results.",
                   achievements_load::fastpath, 1, now ),
        PERF_BOOL( "CATA_NO_BG_LOAD_BROWSE", "Background load: browse without waiting",
                   "While the main menu loads in the background, the Load tab opens and lists worlds and characters at once; the menu waits only when a save is picked or for anything that needs the game data or changes options or mods.  Off: it waits before any input but cursor movement.  Applies now.",
                   background_load::browse_while_loading, 1, now ),
        PERF_BOOL( "CATA_NO_BG_LOAD_PROGRESS", "Background load: progress screen",
                   "When the main menu has to wait for the background load, it shows the loading screen with the step being loaded.  Off: a static \"Please wait\" pop-up.  Applies now.",
                   background_load::progress_screen, 1, now ),
        PERF_BOOL( "CATA_NO_BG_LOAD_EARLY_ERRORS", "Background load: report errors when done",
                   "The background load's error messages (mod data errors) pop up as soon as it finishes, while the main menu is still open: the same messages in the same order.  Off: they pop up after a save is picked.  Applies now.",
                   background_load::early_messages, 1, now ),
        PERF_BOOL( "CATA_NO_BG_LOAD_TILESET", "Background load: prepare the tileset",
                   "The background load also parses the tileset and decodes and bakes its images (up to 384 MB), leaving only the texture upload for after a save is picked.  Off: the whole tileset load happens then.  Tiles builds only.  Applies the next time the main menu opens.",
                   background_load::prepare_tileset, 1, next_load ),
        PERF_BOOL( "CATA_NO_BG_LOAD_AGAIN", "Background load: again after a game",
                   "Back at the main menu from a game, the background load starts again, so loading a second time in the same run is as quick as the first.  Off: only the first main menu of a run starts one.  Applies the next time the main menu opens.",
                   background_load::again_after_game, 1, next_load ),
        PERF_BOOL( "CATA_NO_BG_LOAD_COSMETIC_SOUNDS", "Background load: cosmetic menu sounds",
                   "While a background load's result waits at the main menu, menu sound effects pick their variant with the cosmetic random engine.  Off: the world engine, whose use on the main thread discards the background load (with sound on, moving the cursor made the next load a full one).  Applies now.",
                   background_load::cosmetic_menu_sounds, 1, now ),
        PERF_BOOL( "CATA_NO_BG_LOAD_NEW_WORLD", "Background load: worlds without saves",
                   "The background load also runs for a world without saves: the main menu's for a last-played world with no characters, and the world creation screen's for the world being made (from a copy, restarted when its mods or options change, stopped before renaming, the mod manager or advanced options).  The new game uses it when the world created has the same load inputs.  Same data.  Off: only the last-played world, if it has saves.  Applies the next time the main menu or world creation screen opens.",
                   background_load::new_world, 1, next_load ),
        as( role::debug, PERF_BOOL( "CATA_KEEP_DATA", "Keep game data between games (experimental)",
                   "Experimental, off by default.  Back at the main menu from a game, the game data stays loaded; the next game in a world with the same load inputs (mods, data files, options) uses it instead of loading again (no unload, no JSON read, no finalization).  What play changes in the data is reset (tools/perf/KEEP_DATA.md); if any generic factory gained an object during play, it loads fresh.  Applies the next time a game starts.",
                   keep_data::enabled, 0, next_load ) ),
        as( role::check, PERF_BOOL( "CATA_KEEP_DATA_VERIFY", "Verify kept game data",
                   "Check: where the kept data would be used, take a digest of it (every generic factory's ids, the other registries, item/recipe/monster/terrain contents), load fresh instead and compare; differences go to debug.log (keep data).  The game runs on the fresh data.  Applies the next time a game starts.",
                   keep_data::verify_own, 0, next_load ) ),
        PERF_BOOL( "CATA_NO_VERIFY_STAMP", "Load: verification stamp",
                   "Skip the JSON verification step when the same data was verified before.  Applies the next time game data loads.",
                   load_cache::verification_stamp_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_BLUEPRINT_CACHE", "Load: mapgen blueprint cache",
                   "Reuse parsed mapgen blueprints from the load cache.  Applies the next time game data loads.",
                   load_cache::blueprint_cache_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_STAMP_ERROR_REPLAY", "Load: stamp loads with errors",
                   "Write the verification stamp even when the load reported errors, and report verification's errors again when the stamp skips it.  Off: no stamp after a load with errors.  Applies the next time game data loads.",
                   load_cache::stamp_error_replay_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_LOAD_ERRORS_ONCE", "Load: error pop-ups once",
                   "The pop-ups for errors in the game data (loading and verification) show only on the first load after mods, data files, the game or options change; later loads write them to debug.log only.  Errors during play always pop up.  Off: the pop-ups on every load.  Applies the next time game data loads.",
                   load_cache::load_error_popups_once, 1, next_load ),
        // --- profiling ----------------------------------------------------------------------------
        as( role::debug, flip( PERF_INT( "CATA_PERF_STALL_MS", "Stall logger threshold (ms)",
                            "Log every turn slower than this to <config>/perf/ (0: off).  Also under Profiling hooks.",
                            perf_hooks::stall_threshold_ms(), perf_hooks::set_stall_threshold_ms, 0, 0, 600000, now ), "250" ) ),
        // --- tooling read once at startup (shown only) ------------------------------------------
        as( role::debug, PERF_STARTUP( "CATA_RECORD", "Record input (--record)",
                      "Record this session's input for replay (tools/perf/replay.sh).  Read by main() at startup." ) ),
        as( role::debug, flip( entry{ "CATA_REPLAY_PROFILE_FROM", "Replay: profile from event", "With --replay, open the profile window at this event (0: not set).  Read when the replay starts.",
                     kind::integer, 0, applies::startup, []()
        {
            const char *v = std::getenv( "CATA_REPLAY_PROFILE_FROM" );
            return v != nullptr ? std::max( 0, std::atoi( v ) ) : 0;
        }, nullptr, 0, 1000000000 }, "5" ) ),
        as( role::debug, PERF_STARTUP( "CATA_REPLAY_PROFILE", "Replay: profile whole replay",
                      "With --replay, profile from the first event.  Read when the replay starts." ) ),
        as( role::debug, PERF_STARTUP( "CATA_REPLAY_EXIT", "Replay: exit at end",
                      "With --replay, quit when the recorded input runs out.  Read when the replay starts." ) ),
        as( role::debug, PERF_STARTUP( "CATA_LOAD_RNG_TRACE", "Load RNG trace",
                      "Trace random draws while loading (tools/perf/rng-trace-diff.sh).  Read by main() at startup." ) ),
        as( role::debug, PERF_STARTUP( "CATA_LOAD_DIGEST", "Load digest file",
                      "Path: write a digest of the loaded world after a background load (tools/perf/bg-load-equivalence.sh).  Shown as on when set." ) ),
        as( role::debug, flip( PERF_STARTUP( "CATA_PERF_FOV_TILE", "FOV trace tile",
                            "x,y,z: the FOV trace also prints what is on this tile.  Read once, the first time the trace runs.  Shown as on when set." ),
              "1,1,0" ) ),
#if defined(TILES)
        as( role::debug, PERF_STARTUP( "CATA_DISABLE_SPRITE_SHADERS", "Disable sprite shaders",
                      "Tiles: skip the shader variant path.  Read when the renderer probes it at startup." ) ),
        as( role::debug, PERF_STARTUP( "CATA_FORCE_ATLAS_VARIANTS", "Force atlas variants",
                      "Tiles: bake sprite variants into the atlas instead of using shaders.  Read when the tileset loads." ) ),
        as( role::debug, flip( entry{ "CATA_PREFILTER_LOOKUP", "Force manual prefilter lookup", "Tiles: CATA_PREFILTER_LOOKUP=manual skips the hardware lookup probe.  Read when the renderer probes it at startup.",
                     kind::boolean, 0, applies::startup, []()
        {
            const char *v = std::getenv( "CATA_PREFILTER_LOOKUP" );
            return static_cast<int>( v != nullptr && std::string( v ) == "manual" );
        }, nullptr }, "manual" ) ),
        as( role::debug, PERF_BOOL( "CATA_DISABLE_TINT_OVERLAY", "Disable colored-light tint overlay",
                   "Debug: draw without the colored-light tint overlay.",
                   tint_overlay_off, 0, now ) ),
        PERF_BOOL( "CATA_NO_OM_TILE_CACHE", "Disable overmap tile graphic cache",
                   "Tiles: the overmap resolves every tile graphic the slow way (tools/perf/OVERMAP_UI.md).  Entries depend on the tileset only.",
                   om_tile_cache_disabled(), 0, now ),
        PERF_BOOL_FN( "CATA_NO_SDL_FAST_PARAM_CHECKS", "Full SDL parameter checks",
                      "Tiles: SDL looks every texture it draws up in its object table (the default SDL level).  Off: quick checks only, same picture (tools/perf/MAP_ZOOM.md).",
                      !sdl_fast_param_checks(), []( bool full ) { set_sdl_fast_param_checks( !full ); }, 0, now ),
        as( role::check, PERF_BOOL( "CATA_OM_TILE_CACHE_VERIFY", "Verify overmap tile graphic cache",
                   "Check: every overmap tile cache hit is resolved the slow way too (debugmsg on a difference).",
                   om_tile_cache_verify(), 0, now ) ),
#endif
    };
    return v;
}

#undef PERF_BOOL
#undef PERF_BOOL_FN
#undef PERF_INT
#undef PERF_OPTION
#undef PERF_STARTUP

} // namespace

std::string env_variable( const entry &e )
{
    const std::string n = e.name;
    const size_t eq = n.find( '=' );
    return eq == std::string::npos ? n : n.substr( 0, eq );
}

bool env_sets( const entry &e )
{
    if( !e.from_env || e.when == applies::option ) {
        return false;
    }
    const std::string var = env_variable( e );
    const char *v = std::getenv( var.c_str() );
    if( v == nullptr ) {
        return false;
    }
    const std::string n = e.name;
    const size_t eq = n.find( '=' );
    if( eq == std::string::npos ) {
        return true;
    }
    const std::string list = "," + std::string( v ) + ",";
    return list == ",all," || list.find( "," + n.substr( eq + 1 ) + "," ) != std::string::npos;
}

std::vector<entry> &all()
{
    static std::vector<entry> entries = [] {
        std::vector<entry> v = build();
        for( entry &e : v )
        {
            e.startup_value = e.get();
            e.env_set = env_sets( e );
        }
        return v;
    }();
    return entries;
}

entry *find( std::string_view name )
{
    for( entry &e : all() ) {
        if( name == e.name ) {
            return &e;
        }
    }
    return nullptr;
}

bool set( entry &e, int value )
{
    if( !e.changeable() ) {
        return false;
    }
    value = std::clamp( value, e.min_value, e.max_value );
    if( e.type == kind::boolean ) {
        value = value != 0 ? 1 : 0;
    }
    if( value != e.get() ) {
        e.set( value );
    }
    e.set_from_menu = true;
    return true;
}

void reset_all()
{
    for( entry &e : all() ) {
        if( e.changeable() && e.get() != e.startup_value ) {
            e.set( e.startup_value );
        }
        e.set_from_menu = false;
    }
}

origin origin_of( const entry &e )
{
    if( e.set_from_menu ) {
        return origin::menu;
    }
    const int v = e.get();
    if( v != e.startup_value ) {
        return origin::code;
    }
    if( e.env_set ) {
        return origin::env;
    }
    return v == e.default_value ? origin::defaults : origin::code;
}

const char *origin_name( origin o )
{
    switch( o ) {
        case origin::defaults:
            return "default";
        case origin::env:
            return "env";
        case origin::menu:
            return "menu";
        case origin::code:
            return "code";
    }
    return "?";
}

const char *applies_name( applies a )
{
    switch( a ) {
        case applies::now:
            return "now";
        case applies::flushed:
            return "now, cache flushed";
        case applies::next_load:
            return "next load";
        case applies::startup:
            return "restart only";
        case applies::option:
            return "game option";
    }
    return "?";
}

std::string value_string( const entry &e, int value )
{
    if( e.type == kind::boolean ) {
        return value != 0 ? "on" : "off";
    }
    return std::to_string( value );
}

void debug_menu()
{
    int selected = 0;
    while( true ) {
        uilist menu;
        menu.title = "Performance switches (this session only; tools/perf/SWITCHES.md)";
        menu.desc_enabled = true;
        menu.selected = selected;
        int idx = 0;
        for( const entry &e : all() ) {
            const origin o = origin_of( e );
            std::string col = string_format( "%-5s %-7s", value_string( e, e.get() ), origin_name( o ) );
            std::string desc = string_format( "%s\n\n%s: %s.  Default %s, at startup %s.  Takes effect: %s.",
                                              e.description,
                                              e.from_env ? ( e.when == applies::option ? "Option" : "Environment" ) : "Code-only knob",
                                              e.name, value_string( e, e.default_value ),
                                              value_string( e, e.startup_value ), applies_name( e.when ) );
            if( e.changes_results ) {
                desc += "  Changes results (not an equivalence switch).";
            }
            if( e.experimental ) {
                desc += "  Experimental (batch E): off by default until played with Verify caches on.";
            }
            if( !e.changeable() ) {
                desc += e.when == applies::option ? "  Change it in Settings -> Debug." :
                        "  Read only at startup: set the environment variable and restart.";
            }
            std::string label = e.label;
            if( e.when == applies::next_load ) {
                label += " (next load)";
            } else if( e.when == applies::startup ) {
                label += " (restart)";
            } else if( e.when == applies::option ) {
                label += " (option)";
            }
            if( e.experimental ) {
                label += " (experimental)";
            }
            menu.addentry_col( idx, e.changeable(), -1, label, col, desc );
            ++idx;
        }
        const int reset_idx = idx;
        menu.addentry_col( reset_idx, true, 'r', "Reset all to startup values", "",
                           "Every switch changed here or by code goes back to its startup value." );
        menu.query();
        if( menu.ret < 0 || menu.ret > reset_idx ) {
            return;
        }
        selected = menu.ret;
        if( menu.ret == reset_idx ) {
            reset_all();
            continue;
        }
        entry &e = all()[menu.ret];
        if( e.type == kind::boolean ) {
            set( e, e.get() == 0 ? 1 : 0 );
        } else {
            int v = e.get();
            if( query_int( v, true, string_format( "%s (%d to %d):", e.label, e.min_value, e.max_value ) ) ) {
                set( e, v );
            }
        }
    }
}

} // namespace perf_switches
