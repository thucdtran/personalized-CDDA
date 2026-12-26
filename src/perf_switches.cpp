#include "perf_switches.h"

#include <algorithm>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>

#include "butcher_stack_display.h"
#include "cache_verify.h"
#include "catacharset.h"
#include "construction.h"
#include "crafting_gui_helpers.h"
#include "debug.h"
#include "display_stack_key.h"
#include "do_turn.h"
#include "efile_fastpath.h"
#include "eoc_fastpath.h"
#include "eoc_profile.h"
#include "event_statistics.h"
#include "fault.h"
#include "field.h"
#include "field_perf.h"
#include "fire_burn.h"
#include "fire_fuel.h"
#include "inventory_listing_fastpath.h"
#include "item_factory_perf.h"
#include "item_pocket_perf.h"
#include "item_processing_fastpath.h"
#include "item_weight_epoch.h"
#include "light_parallel.h"
#include "load_perf.h"
#include "map.h"
#include "map_shift_caches.h"
#include "mapbuffer.h"
#include "mapgen.h"
#include "mapgen_perf.h"
#include "monster_perf.h"
#include "name_perf.h"
#include "nested_load_fastpath.h"
#include "npc_ai_perf.h"
#include "npc_craft_cache.h"
#include "npc_vision_memo.h"
#include "output.h"
#include "perf_hooks.h"
#include "pocket_sum_cache.h"
#include "recipe_dictionary.h"
#include "reconcile_walk.h"
#include "rng.h"
#include "save_accel.h"
#include "scent_map.h"
#include "sound_fire_memo.h"
#include "stacking_fastpath.h"
#include "string_formatter.h"
#include "submap.h"
#include "sunlight_cache.h"
#include "tileset_perf.h"
#include "uilist.h"
#include "vehicle_perf.h"
#include "weather_decay_switch.h"
#include "wound.h"
#include "zone_perf.h"

// Switches with no header of their own (defined next to the code that reads them).
extern bool flat_transparency_enabled;        // lightmap.cpp
extern bool perf_fov_trace;                   // lightmap.cpp
extern bool saved_recipes_fastpath;           // item.cpp
extern bool sort_context_cache_enabled;       // crafting_gui_helpers.cpp
extern bool reachability_fast_predicate;      // creature_tracker.cpp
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
namespace json_fast_keys
{
extern bool enabled;
extern bool filter;
} // namespace json_fast_keys
namespace load_cache
{
extern bool verification_stamp_enabled;
extern bool blueprint_cache_enabled;
extern bool stamp_error_replay_enabled;
extern bool load_error_popups_once;
extern bool save_load_popups_once;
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

void set_efile_fastpath( bool on )
{
    efile_fastpath::set_override( on ? 1 : 0 );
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
        PERF_BOOL( "CATA_NO_MONSTER_FIELD_IDS", "Monster in field: ids converted once",
                   "A monster standing in a field compares its type with the 17 types it reacts to using ids converted once per load, instead of converting each name at every comparison.  Same comparisons.  Takes effect immediately.",
                   field_perf::monster_field_ids, 1, now ),
        // --- random numbers ----------------------------------------------------------------
        PERF_BOOL( "CATA_NO_FAST_RNG", "Fast exact dice rolls",
                   "The game's random number generator steps without a division, and rng() turns its output into a roll inline, the way this platform's standard library does.  Same numbers in the same order.  Off if the startup self-check finds any difference on this platform.  Takes effect immediately.",
                   rng_perf::fast, 1, now ),
        // --- monsters ----------------------------------------------------------------------
        PERF_BOOL( "CATA_NO_FAST_MONSTER_TURNS", "Reference monster turns",
                   "On: per-turn monster processing takes the original code paths everywhere.",
                   monster_perf::reference_paths, 0, now ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=tile_flags", "Monster move: one tile read",
                            "will_move_to reads the tile's terrain and furniture once for all its flag tests.",
                            monster_perf::path_enabled( mf::tile_flags ),
                            []( bool on ) { monster_perf::set( mf::tile_flags, on ); }, 1, now ), "tile_flags" ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=field_facts", "Monster move: field facts",
                            "will_move_to reads only the field types that can block a monster or be impassable.",
                            monster_perf::path_enabled( mf::field_facts ),
                            []( bool on ) { monster_perf::set( mf::field_facts, on ); }, 1, now ), "field_facts" ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=same_level_first", "Monster move: own level first",
                            "A monster's \"is any neighbouring square free?\" test tries its own level before the levels above and below.  Same answer: the test only asks whether one exists, and only reads.",
                            monster_perf::path_enabled( mf::same_level_first ),
                            []( bool on ) { monster_perf::set( mf::same_level_first, on ); }, 1, now ), "same_level_first" ),
        flip( PERF_BOOL_FN( "CATA_NO_FAST_MONSTER=danger_roll_run", "Monster danger call: one roll run",
                            "The zombie danger call rolls its one-in-20 per creature through one run that fetches the random engine once.  Same rolls in the same order.",
                            monster_perf::path_enabled( mf::danger_roll_run ),
                            []( bool on ) { monster_perf::set( mf::danger_roll_run, on ); }, 1, now ), "danger_roll_run" ),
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
        PERF_BOOL( "CATA_NO_NPC_VISION_MEMO", "NPC vision memo",
                   "While an NPC assesses danger it works out its vision range, sight ranges and monster-relevant mutations once, not once per creature it looks at.  The memo lives one danger check.",
                   npc_vision_memo::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_NUTRIENT_MEMO", "NPC food nutrient memo",
                   "While an NPC scans for food, default nutrients are remembered per (character, type, flags) (tools/perf/ACTIVITIES_UPS.md).  A scope lives one scan.",
                   npc_craft_cache::nutrient_memo_enabled, 1, now ),
        PERF_BOOL( "CATA_ZONE_LEGACY", "Zone legacy paths (all)",
                   "On: the original loot-sorting and zone-query code paths.",
                   zone_perf::legacy, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_REQ_INVENTORY", "Zone legacy: requirement inventory",
                      "On: a zone job's materials check sees every stockpile item, as before.",
                      zone_perf::old_path( zc::requirement_inventory ),
                      []( bool old ) { zone_perf::set_old_path( zc::requirement_inventory, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_CONSTRUCT_INVENTORY", "Zone legacy: construction inventory",
                      "On: construction sites are checked against every reachable item, as before.",
                      zone_perf::old_path( zc::construction_inventory ),
                      []( bool old ) { zone_perf::set_old_path( zc::construction_inventory, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_DEST_CAPACITY", "Zone legacy: destination capacity",
                      "On: loot sorting sums a destination's free volume for every item considered.",
                      zone_perf::old_path( zc::dest_capacity ),
                      []( bool old ) { zone_perf::set_old_path( zc::dest_capacity, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_SCAN_ZONE_MEMO", "Zone legacy: scan zone memo",
                      "On: zone-type and filtered-zone questions are asked again every time.",
                      zone_perf::old_path( zc::scan_zone_memo ),
                      []( bool old ) { zone_perf::set_old_path( zc::scan_zone_memo, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_BATCH_ZONE_PREFILTER", "Zone legacy: batch prefilter",
                      "On: loot sorting's look for more to carry works out every item's destination.",
                      zone_perf::old_path( zc::batch_zone_prefilter ),
                      []( bool old ) { zone_perf::set_old_path( zc::batch_zone_prefilter, old ); }, 0, now ),
        PERF_BOOL_FN( "CATA_ZONE_LEGACY_BATCH_ORDER", "Zone legacy: batch order",
                      "On: that look tests whether an item fits before its zone.",
                      zone_perf::old_path( zc::batch_order ),
                      []( bool old ) { zone_perf::set_old_path( zc::batch_order, old ); }, 0, now ),
        // --- effects on condition ------------------------------------------------------------
        PERF_BOOL_FN( "CATA_NO_EOC_NEAR_OM", "EOC: near overmap terrain memo",
                      "u_near_om_location / npc_near_om_location answers remembered while overmap terrain is unchanged (epoch-checked) (tools/perf/EOC.md).",
                      eoc_fastpath::enabled( ep::near_om ), []( bool on ) { eoc_fastpath::set_enabled( ep::near_om, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_CONST_IDS", "EOC: constant trait ids",
                      "u_has_trait / u_has_any_trait with constant names use ids resolved at load.",
                      eoc_fastpath::enabled( ep::const_ids ), []( bool on ) { eoc_fastpath::set_enabled( ep::const_ids, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_EVENT_CTX", "EOC: event context once",
                      "Event EOCs build the event's context once per event, not once per EOC.",
                      eoc_fastpath::enabled( ep::event_ctx ), []( bool on ) { eoc_fastpath::set_enabled( ep::event_ctx, on ); }, 1, now ),
        PERF_BOOL_FN( "CATA_NO_EOC_MATH_ARGS", "EOC: math arguments by reference",
                      "Math functions read their arguments by reference instead of copying them on every evaluation.",
                      eoc_fastpath::enabled( ep::math_args ), []( bool on ) { eoc_fastpath::set_enabled( ep::math_args, on ); }, 1, now ),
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
        PERF_BOOL( "CATA_NO_WAIT_REDRAW_CAP", "Waiting screen: frame cap",
                   "While sleeping, waiting or doing a long activity, progress-popup frames are shown at most every CATA_WAIT_REDRAW_MS of wall time; whole-screen redraws keep their game-time schedule.  Only the number of frames changes.",
                   wait_ui::cap_enabled, 1, now ),
        as( role::tuning, flip( PERF_INT( "CATA_WAIT_REDRAW_MS", "Waiting screen: shortest frame gap (ms)",
                            "Shortest wall-clock gap between waiting-screen frames (0: no cap).",
                            wait_ui::min_redraw_ms, wait_ui::set_min_redraw_ms, 250, 0, 2000, now ), "0" ) ),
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
        PERF_BOOL( "CATA_NO_VERIFY_STAMP", "Load: verification stamp",
                   "Skip the JSON verification step when the same data was verified before.  Applies the next time game data loads.",
                   load_cache::verification_stamp_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_BLUEPRINT_CACHE", "Load: mapgen blueprint cache",
                   "Reuse parsed mapgen blueprints from the load cache.  Applies the next time game data loads.",
                   load_cache::blueprint_cache_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_LAZY_PARENT_TERRAIN", "Verify: map terrain only when overlap check needs it",
                   "Checking a json mapgen builds its own tile-by-tile terrain only when the nested-overlap check first needs it, instead of for every mapgen.  Building it reports nothing, so the messages are the same.  Applies the next time game data is verified.",
                   mapgen_perf::lazy_parent_terrain, 1, next_load ),
        PERF_BOOL( "CATA_NO_SIBLING_OVERLAP_MEMO", "Verify: sibling overlap data once per variant",
                   "The sibling overlap check works out each nested variant's terrain and furniture tiles once per verification, and looks terrain tiles up among furniture tiles instead of comparing each pair.  Same first overlap for every pair, same messages.  Applies the next time game data is verified.",
                   mapgen_perf::sibling_overlap_memo, 1, next_load ),
        PERF_BOOL( "CATA_NO_CENSUS_UNIFORM_MAP", "Load: blueprint census on a lazy map",
                   "The blueprint census runs each blueprint on a scratch map whose 84 submaps start uniform, so only the ones it writes to get per-tile storage, and counts only the levels it wrote to.  Same terrain and furniture counts.  Applies the next time game data loads.",
                   mapgen_perf::census_uniform_map, 1, next_load ),
        PERF_BOOL( "CATA_NO_MAPGEN_MERGE_ONCE", "Load: mapgen parameters merged once per piece",
                   "Finalizing a map's parameters merges each repeated nested piece once while nothing could come out differently (no parameter added since, and its last merge reported nothing), and skips building a message context when a nested map has no parameters to merge.  Same parameters, same messages.  Applies the next time game data loads.",
                   mapgen_perf::merge_parameters_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_MAPGEN_SETUP_TRIMS", "Load: mapgen setup trims",
                   "Mapgen setup records each piece's phase as it is added (once per row symbol) so the phase sort doesn't ask every piece again, and reads rows of plain ASCII one byte per symbol.  Same pieces in the same order.  Applies the next time game data loads.",
                   mapgen_perf::setup_trims, 1, next_load ),
        PERF_BOOL( "CATA_NO_MAPGEN_ROW_SYMBOL_CACHE", "Load: mapgen row symbols once per map",
                   "Mapgen setup works out what each symbol in a map's rows stands for in its palette the first time it appears, instead of at every tile.  Same pieces in the same order, same messages.  Applies the next time game data loads.",
                   mapgen_perf::row_symbol_cache, 1, next_load ),
        PERF_BOOL( "CATA_NO_MAPGEN_PHASE_BUCKETS", "Load: mapgen phase grouping",
                   "Mapgen setup orders each map's pieces by phase in one pass (one phase lookup per piece) instead of a stable sort.  Same order.  Applies the next time game data loads.",
                   mapgen_perf::phase_buckets, 1, next_load ),
        PERF_BOOL( "CATA_NO_ITEM_ACTIONS_ONCE", "Load: item action table once",
                   "Reading item definitions builds the table of item actions (use functions) once per data load, instead of again for every item definition.  Same table.  Applies the next time game data loads.",
                   load_perf::item_actions_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_NESTED_RECIPE_SET", "Load: nested recipe check",
                   "Finalizing recipes checks that each recipe in a nested subcategory is in some nested group with one set of every nested group's members, instead of searching all recipes for each one.  Same messages.  Applies the next time game data loads.",
                   load_perf::nested_recipe_set, 1, next_load ),
        PERF_BOOL( "CATA_NO_MODIFIER_MEMBERS_ONCE", "Load: modifier members once per object",
                   "Reading a field checks whether \"extend\", \"delete\", \"relative\" or \"proportional\" names it where that isn't allowed.  Whether the object has any of those four is looked up once per object, not four times per field.  Same errors.  Applies the next time game data loads.",
                   load_perf::modifier_members_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_FACTORY_MOVE_INSERT", "Load: move definitions into place",
                   "A definition read from JSON (items, monsters, spells and every other type kept by a generic factory) is moved into its list instead of copied.  Same data.  Applies the next time game data loads.",
                   load_perf::factory_move_insert, 1, next_load ),
        PERF_BOOL( "CATA_NO_RESERVE_LOAD_LISTS", "Load: size lists up front",
                   "A dialogue topic's responses and a vehicle prototype's parts get room for all their entries before they are filled, instead of growing (and copying) as each is added.  Same data.  Applies the next time game data loads.",
                   load_perf::reserve_load_lists, 1, next_load ),
        PERF_BOOL( "CATA_NO_ITEM_CHECK_SEEDED", "Load: item group checks seeded",
                   "Verifying item groups seeds the random engines from each check's own name before it spawns, so what one check spawns doesn't depend on the checks before it.  Changes which items the checks roll (not the game's random numbers, which are put back after verifying).  Applies the next time game data is verified.",
                   load_perf::item_check_seeded, 1, next_load ),
        PERF_BOOL( "CATA_NO_ITEM_CHECK_ONE_COPY", "Load: item entry checks make one copy",
                   "Verifying a plain item entry without a container makes its items only until one is made without a message, instead of its whole maximized count (thousands for powders and liquids), and skips the item uids the rest would take.  Same messages and item uids.  Needs the seeded checks.  Applies the next time game data is verified.",
                   load_perf::item_check_one_copy, 1, next_load ),
        PERF_BOOL( "CATA_NO_ITEM_SPAWN_TYPE_CACHE", "Items: spawn entries keep their item type",
                   "An item group entry works out the item type it spawns once, instead of turning its id into an item type id and looking the type up for every item, and makes its message context once.  Same items.  Applies at once.",
                   load_perf::item_spawn_type_cache, 1, now ),
        PERF_BOOL( "CATA_NO_TRAIT_GROUP_EMPTY_CHECK", "Items: skip the empty trait group lookup",
                   "Making an item tests whether its type's trait group id is empty before looking it up (almost no item type has one).  Same items.  Applies at once.",
                   load_perf::trait_group_empty_check, 1, now ),
        PERF_BOOL( "CATA_NO_POCKET_INSERT_ONE_CHECK", "Items: one fit check per insert",
                   "Putting an item in a container checks once whether the chosen pocket can hold it, instead of again when inserting (the same check, with nothing changed in between).  Same items.  Applies at once.",
                   item_pocket_perf::insert_one_check, 1, now ),
        PERF_BOOL( "CATA_NO_AMMO_INDEX", "Load: ammo items indexed by type",
                   "Finalizing guns and magazines lists the ammo items of each ammo type they take from one index built per load, instead of scanning every item type for each gun or magazine and ammo type.  Same lists.  Applies the next time game data loads.",
                   item_factory_perf::ammo_index, 1, next_load ),
        PERF_BOOL( "CATA_NO_JSON_KEY_DISPATCH", "Load: conditions and effects by key",
                   "Reading a dialogue or effect-on-condition condition or effect finds its parser from the object's own keys, instead of asking each of several hundred parsers in turn whether its key is present.  Same parser chosen.  Applies the next time game data loads.",
                   load_perf::json_key_dispatch, 1, next_load ),
        PERF_BOOL( "CATA_NO_PARALLEL_VERIFY", "Load: mapgen and item checks together",
                   "Verifying game data runs the mapgen definition checks on a second thread while the item checks run, and reports their messages at their own step, in the same order.  Same messages.  Applies the next time game data is verified.",
                   load_perf::parallel_verify, 1, next_load ),
        PERF_BOOL( "CATA_NO_ASCII_GLYPH_SPLIT", "Load: ASCII map rows",
                   "Splitting text into screen characters (mapgen rows at load) takes printable ASCII a byte at a time without decoding and measuring it.  Same pieces.  Applies at once.",
                   catacharset_perf::ascii_glyph_split, 1, now ),
        PERF_BOOL( "CATA_NO_ARMOR_COVERAGE_ONCE", "Load: armor coverage once per portion",
                   "Finalizing armor sums each armor portion's sub-limb coverage per limb in one pass, instead of again for every covered limb and material, and moves new per-limb entries into place instead of copying them.  Same armor data.  Applies the next time game data loads.",
                   item_factory_perf::armor_coverage_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_FAULT_FIX_ONE_PASS", "Load: fault fixes, requirement passes until settled",
                   "Finalizing fault fixes stops running the pass over every requirement set (once per fault fix) after a pass changes nothing; the rest would change nothing either.  Same data.  Applies the next time game data loads.",
                   fault_perf::one_pass, 1, next_load ),
        PERF_BOOL( "CATA_NO_WOUND_FIX_ONE_PASS", "Load: wound fixes, requirement passes until settled",
                   "Finalizing wound fixes stops running the pass over every requirement set (once per wound fix, 123) after a pass changes nothing; the rest would change nothing either.  Same data.  Applies the next time game data loads.",
                   wound_perf::one_pass, 1, next_load ),
        PERF_BOOL( "CATA_NO_BUILD_SEQUENCE_MEMO", "Load: camp build routes once per target",
                   "Faction camp blueprint requirements remember the shortest construction route to each terrain or furniture for the loaded constructions, instead of rebuilding the construction table and searching again for every blueprint.  Same routes.  Applies at once (the remembered routes are cleared when constructions load).",
                   construction_perf::build_sequence_memo, 1, now ),
        PERF_BOOL( "CATA_NO_MAPGEN_CHECK_ONCE", "Verify: mapgen pieces once",
                   "Verification checks a map piece placed at many tiles once when its check does not read the position and reported no error; after an error every placement is checked.  Same messages.  Applies the next time game data is verified.",
                   mapgen_perf::check_pieces_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_NESTED_TERRAIN_MEMO", "Verify: nested terrain once",
                   "The nested mapgen overlap check works out each nested mapgen's terrain once per verification instead of once per parent mapgen placing it.  Same messages.  Applies the next time game data is verified.",
                   mapgen_perf::nested_terrain_memo, 1, next_load ),
        PERF_BOOL( "CATA_NO_STAMP_ERROR_REPLAY", "Load: stamp loads with errors",
                   "Write the verification stamp even when the load reported errors, and report verification's errors again when the stamp skips it.  Off: no stamp after a load with errors.  Applies the next time game data loads.",
                   load_cache::stamp_error_replay_enabled, 1, next_load ),
        PERF_BOOL( "CATA_NO_LOAD_ERRORS_ONCE", "Load: error pop-ups once",
                   "The pop-ups for errors in the game data (loading and verification) show only on the first load after mods, data files, the game or options change; later loads write them to debug.log only.  Errors during play always pop up.  Off: the pop-ups on every load.  Applies the next time game data loads.",
                   load_cache::load_error_popups_once, 1, next_load ),
        PERF_BOOL( "CATA_NO_FAST_JSON_KEYS", "Load: fast JSON member lookup",
                   "Looking up a member of a JSON object (game data, saves: an item asks for ~45) compares the stored keys byte by byte, stopping at the first difference, instead of measuring each first.  Same order, same answers.  Applies at once.",
                   json_fast_keys::enabled, 1, now ),
        PERF_BOOL( "CATA_NO_JSON_KEY_FILTER", "Load: JSON absent-member check",
                   "A JSON object with 4 or more members keeps a 64-bit summary of its member names (from their first three letters), so asking for a member it does not have is answered without a search; an item read from a save asks for ~45 members and has a handful.  Same answers.  Applies at once.",
                   json_fast_keys::filter, 1, now ),
        PERF_BOOL( "CATA_NO_SAVE_LOAD_POPUPS_ONCE", "Load: save errors once per kind",
                   "Error pop-ups while a save loads are shown at the end of the load, one per kind (source line), with a count of the rest; all of them are in debug.log.  Off: every one pops up as it happens.  Applies the next time a save loads.",
                   load_cache::save_load_popups_once, 1, next_load ),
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
        PERF_BOOL( "CATA_NO_OPAQUE_SCAN_BY_MASK", "Tileset: opaque bounds by alpha mask",
                   "Tiles: finding each sprite's opaque bounds while the tileset bakes reads each pixel's alpha with the surface's alpha mask instead of asking SDL for all four channels (a locked format lookup per pixel).  Same sprites.  Applies the next time the tileset loads.",
                   tileset_perf::opaque_scan_by_mask, 1, next_load ),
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
    return n.substr( 0, n.find( '=' ) );
}

bool env_sets( const entry &e )
{
    if( !e.from_env || e.when == applies::option ) {
        return false;
    }
    const char *v = std::getenv( env_variable( e ).c_str() );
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
