// The effect-on-condition fast paths (src/eoc_fastpath.h, tools/perf/EOC.md) against
// the original code. Meant to be run with the EOC-heavy mods as well:
//   ./tests/cata_test --rng-seed 1 "[eoc_fastpath]"
//   ./tests/cata_test --rng-seed 1 --mods=magiclysm,mindovermatter,xedra_evolved "[eoc_fastpath]"
// - every u_near_om_location condition shape (constant and variable location, the
//   FACTION_CAMP keywords, ranges 0 to 12, other z levels), at many places, after
//   overmap terrain changes and on overmaps touched for the first time;
// - u_has_trait / u_has_any_trait with constant and variable names;
// - whole runs (the avatar's recurring and event EOCs over game hours, the avatar
//   walking, a church appearing and disappearing next to them): the same globals,
//   avatar variables, effects, traits, queued EOCs, monsters, messages and the same
//   next random number with the fast paths off and on.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "activity_tracker.h"
#include "avatar.h"
#include "avatar_action.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "condition.h"
#include "coordinates.h"
#include "debug.h"
#include "creature_tracker.h"
#include "dialogue.h"
#include "effect.h"
#include "effect_on_condition.h"
#include "eoc_fastpath.h"
#include "flexbuffer_json.h"
#include "game.h"
#include "global_vars.h"
#include "json_loader.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "math_parser_diag_value.h"
#include "messages.h"
#include "monster.h"
#include "mtype.h"
#include "mutation.h"
#include "npc.h"
#include "omdata.h"
#include "options_helpers.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "overmap_terrain_epoch.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "string_formatter.h"
#include "talker.h"
#include "type_id.h"
#include "weather.h"
#include "weather_type.h"

static const oter_str_id oter_church_1_north( "church_1_north" );
static const oter_str_id oter_field( "field" );
static const oter_str_id oter_forest( "forest" );

static const ter_str_id ter_t_pavement( "t_pavement" );

static const trait_id trait_CANNIBAL( "CANNIBAL" );
static const trait_id trait_PARAIMMUNE( "PARAIMMUNE" );

namespace
{

// restores the switches as they were (the environment may have turned some off)
struct fastpath_state {
    std::array<bool, static_cast<size_t>( eoc_fastpath::path::num_paths )> saved{};
    fastpath_state() {
        for( size_t i = 0; i < saved.size(); ++i ) {
            saved[i] = eoc_fastpath::enabled( static_cast<eoc_fastpath::path>( i ) );
        }
    }
    ~fastpath_state() {
        for( size_t i = 0; i < saved.size(); ++i ) {
            eoc_fastpath::set_enabled( static_cast<eoc_fastpath::path>( i ), saved[i] );
        }
    }
};

conditional_t make_condition( const std::string &json )
{
    JsonValue jv = json_loader::from_string( json );
    return conditional_t( jv.get_object() );
}

std::vector<std::string> near_om_condition_json()
{
    std::vector<std::string> out;
    const std::vector<std::string> locations = { "field", "forest", "forest_thick", "road", "church_1",
                                                 "evac_center_13", "river", "lake_surface", "house", "no_such_terrain"
                                               };
    for( const std::string &loc : locations ) {
        for( const int r : { 0, 1, 3, 5, 12 } ) {
            out.push_back( string_format( R"({ "u_near_om_location": "%s", "range": %d })", loc, r ) );
        }
    }
    // the default range (1), both keywords, a variable location,
    // the npc side
    out.emplace_back( R"({ "u_near_om_location": "forest" })" );
    out.emplace_back( R"({ "u_near_om_location": "FACTION_CAMP_ANY", "range": 3 })" );
    out.emplace_back( R"({ "u_near_om_location": "FACTION_CAMP_START", "range": 1 })" );
    out.emplace_back( R"({ "u_near_om_location": { "global_val": "eoc_fastpath_loc" }, "range": 4 })" );
    out.emplace_back( R"({ "npc_near_om_location": "church_1", "range": 5 })" );
    out.emplace_back(
        R"({ "or": [ { "u_near_om_location": "church_1", "range": 5 }, { "u_near_om_location": "forest", "range": 3 }, { "u_near_om_location": "road", "range": 2 } ] })" );
    return out;
}

// every condition, at the talker's place: "0101..."
std::string evaluate_all( const std::vector<conditional_t> &conds, npc &who )
{
    dialogue d( get_talker_for( who ), get_talker_for( who ) );
    std::string out;
    for( const conditional_t &c : conds ) {
        out += c( d ) ? '1' : '0';
    }
    return out;
}

std::string evaluate_mode( const std::vector<conditional_t> &conds, npc &who, bool fast )
{
    eoc_fastpath::set_enabled( eoc_fastpath::path::near_om, fast );
    return evaluate_all( conds, who );
}

} // namespace

TEST_CASE( "eoc_near_om_location_matches_original", "[eoc][eoc_fastpath]" )
{
    fastpath_state restore;
    clear_avatar();
    get_globals().set_global_value( "eoc_fastpath_loc", "forest" );
    std::vector<conditional_t> conds;
    for( const std::string &js : near_om_condition_json() ) {
        conds.push_back( make_condition( js ) );
    }
    standard_npc who( "eoc_fastpath_npc" );
    const tripoint_abs_omt home = get_avatar().pos_abs_omt();
    int compared = 0;
    int matches = 0;
    const std::vector<tripoint> offsets = { { 0, 0, 0 }, { 3, 2, 0 }, { -7, 5, 0 }, { 1, 1, 0 }, { 0, 0, -1 }, { 2, -3, 1 },
        { 40, 0, 0 }, { 0, -40, 0 }, { -25, 33, 0 }, { 3, 2, 0 }, { 0, 0, 0 }
    };
    for( const tripoint &off : offsets ) {
        const tripoint_abs_omt at = home + off;
        who.set_pos_abs_only( project_to<coords::ms>( at ) );
        CAPTURE( at.to_string() );
        // the original first: it touches the overmaps, as the game would have
        const std::string original = evaluate_mode( conds, who, false );
        // twice: the first records the square, the second reads it
        CHECK( evaluate_mode( conds, who, true ) == original );
        CHECK( evaluate_mode( conds, who, true ) == original );
        // alternating with the original
        CHECK( evaluate_mode( conds, who, false ) == original );
        CHECK( evaluate_mode( conds, who, true ) == original );
        compared += static_cast<int>( conds.size() ) * 4;
        matches += static_cast<int>( std::count( original.begin(), original.end(), '1' ) );
        // a variable location changes between two calls at the same place
        get_globals().set_global_value( "eoc_fastpath_loc", "church_1" );
        const std::string original_var = evaluate_mode( conds, who, false );
        CHECK( evaluate_mode( conds, who, true ) == original_var );
        get_globals().set_global_value( "eoc_fastpath_loc", "forest" );
    }
    // the terrain changes under a recorded square: a church appears 3 tiles away,
    // then a forest next to it, then both go again
    who.set_pos_abs_only( project_to<coords::ms>( home ) );
    const tripoint_abs_omt church_at = home + tripoint( 3, -2, 0 );
    const tripoint_abs_omt forest_at = home + tripoint( -1, 0, 0 );
    const oter_id church_was = overmap_buffer.ter( church_at );
    const oter_id forest_was = overmap_buffer.ter( forest_at );
    const std::string before = evaluate_mode( conds, who, false );
    CHECK( evaluate_mode( conds, who, true ) == before );
    overmap_buffer.ter_set( church_at, oter_church_1_north.id() );
    const std::string with_church = evaluate_mode( conds, who, false );
    CHECK( with_church != before );
    // the fast path ran last before the change: its square must not be used
    eoc_fastpath::set_enabled( eoc_fastpath::path::near_om, true );
    CHECK( evaluate_mode( conds, who, true ) == with_church );
    overmap_buffer.ter_set( forest_at, oter_forest.id() );
    const std::string fast_first = evaluate_mode( conds, who, true );
    CHECK( fast_first == evaluate_mode( conds, who, false ) );
    overmap_buffer.ter_set( church_at, church_was );
    overmap_buffer.ter_set( forest_at, forest_was );
    CHECK( evaluate_mode( conds, who, true ) == before );
    CHECK( evaluate_mode( conds, who, false ) == before );
    INFO( compared << " comparisons, " << matches << " true" );
    CHECK( matches > 0 );
    CHECK( compared > 1000 );
    get_globals().remove_global_value( "eoc_fastpath_loc" );
}

// The fast path asks the overmap buffer for the same tiles in the same order, so
// overmaps it is the first to touch are generated (or loaded) the same way, with the
// same random numbers. Each run drops every overmap and starts from the same seed.
// Hidden: dropping every overmap also resets the record of globally unique specials,
// which later tests in the same process can trip over. Run it on its own:
//   ./tests/cata_test --rng-seed 1 eoc_near_om_location_first_touch_matches_original
TEST_CASE( "eoc_near_om_location_first_touch_matches_original", "[.][eoc][eoc_fastpath]" )
{
    fastpath_state restore;
    clear_avatar();
    std::vector<conditional_t> conds;
    for( const char *js : {
             R"({ "u_near_om_location": "church_1", "range": 12 })",
             R"({ "u_near_om_location": "forest", "range": 5 })",
             R"({ "u_near_om_location": "field", "range": 3 })",
             R"({ "u_near_om_location": "road", "range": 2 })"
         } ) {
        conds.push_back( make_condition( js ) );
    }
    standard_npc who( "eoc_fastpath_npc" );
    // on the corner of four overmaps far from the avatar
    const point_abs_omt far = get_avatar().pos_abs_omt().xy() + point( 3 * OMAPX, 2 * OMAPY );
    const tripoint_abs_omt corner = tripoint_abs_omt( project_to<coords::omt>( project_to<coords::om>( far ) ),
                                    0 ) + tripoint( 2, -3, 0 );
    const auto run = [&]( bool fast ) {
        overmap_buffer.clear();
        rng_set_engine_seed( 31337 );
        who.set_pos_abs_only( project_to<coords::ms>( corner ) );
        std::string out = evaluate_mode( conds, who, fast );
        out += evaluate_mode( conds, who, fast );
        for( const tripoint &off : { tripoint( 0, 0, 0 ), tripoint( 9, 9, 0 ), tripoint( -12, 4, 0 ) } ) {
            out += "|" + overmap_buffer.ter( corner + off ).id().str();
        }
        out += string_format( "|%d", rng( 0, 1000000000 ) );
        return out;
    };
    const std::string original = run( false );
    const std::string fast = run( true );
    CHECK( fast == original );
    CHECK( run( false ) == original );
    // leave the overmaps as the following tests expect: fresh around the avatar
    overmap_buffer.clear();
}

TEST_CASE( "eoc_has_trait_matches_original", "[eoc][eoc_fastpath]" )
{
    fastpath_state restore;
    clear_avatar();
    avatar &u = get_avatar();
    u.toggle_trait( trait_CANNIBAL );
    get_globals().set_global_value( "eoc_fastpath_trait", "PARAIMMUNE" );
    std::vector<conditional_t> conds;
    for( const char *js : {
             R"({ "u_has_trait": "CANNIBAL" })",
             R"({ "u_has_trait": "PARAIMMUNE" })",
             R"({ "u_has_trait": { "global_val": "eoc_fastpath_trait" } })",
             R"({ "u_has_any_trait": [ "PARAIMMUNE", "CANNIBAL" ] })",
             R"({ "u_has_any_trait": [ "PARAIMMUNE", "VEGAN" ] })",
             R"({ "u_has_any_trait": [ "VEGAN", { "global_val": "eoc_fastpath_trait" } ] })",
             R"({ "npc_has_trait": "CANNIBAL" })",
             R"({ "npc_has_any_trait": [ "CANNIBAL" ] })"
         } ) {
        conds.push_back( make_condition( js ) );
    }
    standard_npc other( "eoc_fastpath_npc" );
    const auto eval = [&]( bool fast ) {
        eoc_fastpath::set_enabled( eoc_fastpath::path::const_ids, fast );
        dialogue d( get_talker_for( u ), get_talker_for( other ) );
        std::string out;
        for( const conditional_t &c : conds ) {
            out += c( d ) ? '1' : '0';
        }
        return out;
    };
    const std::string a = eval( false );
    CHECK( a == "10010000" );
    CHECK( eval( true ) == a );
    u.toggle_trait( trait_PARAIMMUNE );
    other.toggle_trait( trait_CANNIBAL );
    const std::string b = eval( false );
    CHECK( b == "11111111" );
    CHECK( eval( true ) == b );
    get_globals().set_global_value( "eoc_fastpath_trait", "VEGAN" );
    const std::string c = eval( false );
    CHECK( eval( true ) == c );
    get_globals().remove_global_value( "eoc_fastpath_trait" );
    clear_avatar();
}

namespace
{

std::string dump_values( const global_variables::impl_t &vals )
{
    std::map<std::string, std::string> sorted;
    for( const auto &kv : vals ) {
        sorted[kv.first] = kv.second.to_string();
    }
    std::string out;
    for( const auto &kv : sorted ) {
        out += kv.first + "=" + kv.second + ";";
    }
    return out;
}

std::string world_state()
{
    avatar &u = get_avatar();
    std::string out = "turn " + std::to_string( to_turns<int>( calendar::turn - calendar::turn_zero ) ) +
                      "\n";
    out += "pos " + u.pos_abs().to_string() + "\n";
    out += "globals " + dump_values( get_globals().get_global_values() ) + "\n";
    out += "avatar " + dump_values( u.get_values() ) + "\n";
    out += "effects";
    for( const effect &e : u.get_effects() ) {
        out += " " + e.get_id().str() + ":" + std::to_string( e.get_intensity() ) + ":" +
               std::to_string( to_turns<int>( e.get_duration() ) );
    }
    out += "\ntraits";
    for( const trait_id &t : u.get_mutations() ) {
        out += " " + t.str();
    }
    out += "\nqueued";
    std::vector<std::string> queued;
    for( const queued_eoc &q : u.queued_effect_on_conditions.list ) {
        queued.push_back( q.eoc.str() + "@" + std::to_string( to_turns<int>( q.time - calendar::turn_zero ) ) );
    }
    for( const queued_eoc &q : g->queued_global_effect_on_conditions.list ) {
        queued.push_back( "g:" + q.eoc.str() + "@" + std::to_string( to_turns<int>( q.time -
                          calendar::turn_zero ) ) );
    }
    std::sort( queued.begin(), queued.end() );
    for( const std::string &q : queued ) {
        out += " " + q;
    }
    out += "\ninactive";
    for( const effect_on_condition_id &id : u.inactive_effect_on_condition_vector ) {
        out += " " + id.str();
    }
    for( const effect_on_condition_id &id : g->inactive_global_effect_on_condition_vector ) {
        out += " g:" + id.str();
    }
    out += "\nmonsters";
    for( const monster &m : g->all_monsters() ) {
        out += " " + m.type->id.str() + "@" + m.pos_abs().to_string() + ":" + std::to_string( m.get_hp() );
    }
    out += "\nmessages";
    for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 200 ) ) {
        out += "\n  " + m.second;
    }
    out += "\nnext random " + std::to_string( rng( 0, 1000000000 ) ) + "\n";
    return out;
}

void keep_alive( avatar &u )
{
    u.set_all_parts_hp_to_max();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stamina( u.get_stamina_max() );
}

// `turns` game turns from the same start: the avatar waits, every 10 turns steps
// east or west (avatar_moves events), a church appears near them a third of the
// way in and goes away at two thirds
std::string whole_run( bool fast, int turns, bool with_monsters = true )
{
    eoc_fastpath::set_all( fast );
    // seed first too: clearing the avatar and the map draws random numbers
    rng_set_engine_seed( 20261217 );
    // the test harness starts no game: do_turn() needs a game mode, and the
    // first do_turn() of a new game doesn't advance the clock
    g->ensure_gamemode();
    g->new_game = false;
    g->set_safe_mode( SAFE_MODE_OFF );
    // every run starts on the same overmap tile (the walk moves the map); no
    // creature may be left to be stored in the overmap when the bubble moves
    static std::optional<tripoint_abs_omt> origin;
    if( !origin ) {
        origin = get_avatar().pos_abs_omt();
    }
    clear_creatures();
    clear_npcs();
    // place_player_overmap keeps the avatar's position inside the bubble, which
    // is wherever the previous run or test left it; from there the walk could
    // cross into a map shift (spawning monsters) in one run and not another
    get_avatar().setpos( get_map(), tripoint_bub_ms( HALF_MAPSIZE_X, HALF_MAPSIZE_Y, 0 ), false );
    g->place_player_overmap( *origin );
    REQUIRE( get_avatar().pos_bub() == tripoint_bub_ms( HALF_MAPSIZE_X, HALF_MAPSIZE_Y, 0 ) );
    clear_avatar();
    clear_map();
    clear_creatures();
    clear_npcs();
    set_time_to_day();
    calendar::turn = calendar::turn_zero + 3_days + 10_hours;
    avatar &u = get_avatar();
    map &here = get_map();
    get_globals().clear_global_values();
    u.get_values().clear();
    // clear_avatar() keeps the weariness tracker and the last weariness level:
    // a run (or an earlier test) that ends even a little weary makes the next
    // one start by adding weary_0 with a "better rested" message
    u.activity_history = activity_tracker();
    u.old_weary_level = 0;
    Messages::clear_messages();
    // what outlives the map clearing (as tests/determinism_test.cpp resets it):
    // scent left by earlier runs changes which tiles monsters follow (and with
    // libc++ how many engine steps their random pick takes), sounds and sound
    // markers what they hear, and the weather keeps its next-change time
    get_scent().reset();
    sounds::reset_sounds();
    sounds::reset_markers();
    rng_set_engine_seed( 20261217 );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    // CATA_EOC_RNG_TRACE=pfx: the RNG draws of each run go to pfx.<run number>
    // (tools/perf/rng-trace-diff.sh finds the first difference between two runs)
    static int run_number = 0;
    ++run_number;
    const char *trace_pfx = std::getenv( "CATA_EOC_RNG_TRACE" );
    if( trace_pfx ) {
        rng_trace().clear();
        rng_trace_enable( true );
    }
    // the same overmap terrain around the avatar every run
    const tripoint_abs_omt home = u.pos_abs_omt();
    for( int dx = -14; dx <= 14 + turns / 10 / 24 + 2; ++dx ) {
        for( int dy = -14; dy <= 14; ++dy ) {
            overmap_buffer.ter_set( home + tripoint( dx, dy, 0 ), ( dx + dy ) % 7 == 0 ? oter_forest.id() :
                                    oter_field.id() );
        }
    }
    if( with_monsters ) {
        const tripoint_bub_ms c = u.pos_bub( here );
        for( int i = 0; i < 6; ++i ) {
            spawn_test_monster( i % 2 ? "mon_zombie" : "mon_dog", c + tripoint( 15 + i * 3, -12 + i * 5, 0 ) );
        }
    }
    effect_on_conditions::clear( u );
    effect_on_conditions::load_new_character( u );
    std::string trace;
    int asked_for_input = 0;
    const tripoint_abs_sm bubble = here.get_abs_sub();
    for( int t = 0; t < turns; ++t ) {
        keep_alive( u );
        if( t == turns / 3 ) {
            overmap_buffer.ter_set( u.pos_abs_omt() + tripoint( 2, 3, 0 ), oter_church_1_north.id() );
        } else if( t == 2 * turns / 3 ) {
            overmap_buffer.ter_set( u.pos_abs_omt() + tripoint( 2, 3, 0 ), oter_field.id() );
        }
        if( t % 10 == 5 ) {
            // back and forth over 6 tiles: no map shift, so no new ground (mapgen
            // would draw random numbers in the first run only)
            // never leaving the bubble's central submap (x 60..71): a step out of it
            // shifts the map, and the new submaps' spawns depend on what earlier
            // runs and tests loaded
            const bool east = ( t / 60 ) % 2 == 0;
            const int x = u.pos_bub( here ).x();
            const tripoint_rel_ms step = east ? ( x < 69 ? tripoint_rel_ms::east : tripoint_rel_ms::zero ) :
                                         ( x > 61 ? tripoint_rel_ms::west : tripoint_rel_ms::zero );
            const tripoint_bub_ms dest = u.pos_bub( here ) + step;
            if( !here.passable( dest ) ) {
                here.ter_set( dest, ter_t_pavement );
            }
            if( here.has_furn( dest ) ) {
                here.furn_set( dest, furn_str_id::NULL_ID() );
            }
            if( Creature *cr = get_creature_tracker().creature_at<Creature>( dest, true ) ) {
                if( monster *m = cr->as_monster() ) {
                    g->remove_zombie( *m );
                }
            }
            if( step != tripoint_rel_ms::zero ) {
                u.cancel_activity();
                u.set_moves( u.get_speed() );
                avatar_action::move( u, here, step );
            }
        }
        // keep the avatar out of the input loop (moves <= 0 skips it): in a TILES
        // build get_player_input touches the tile context, which tests don't have
        u.set_moves( 0 );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
            // test mode throws when the game asks for input: it must not
            ++asked_for_input;
        }
        if( t % ( turns / 4 ) == 0 ) {
            trace += "--- turn " + std::to_string( t ) + "\n" + world_state();
        }
    }
    trace += "--- end\n" + world_state();
    if( trace_pfx ) {
        rng_trace_enable( false );
        std::ofstream o( std::string( trace_pfx ) + "." + std::to_string( run_number ) );
        o << "base " << rng_trace_base_offset() << "\n";
        for( const rng_trace_entry &e : rng_trace() ) {
            o << e.turn << " " << e.state;
            for( const std::ptrdiff_t fr : e.frames ) {
                o << " " << std::hex << fr << std::dec;
            }
            o << "\n";
        }
        rng_trace().clear();
    }
    CHECK( asked_for_input == 0 );
    // the map never shifted
    CHECK( here.get_abs_sub() == bubble );
    effect_on_conditions::clear( u );
    clear_creatures();
    return trace;
}

} // namespace

TEST_CASE( "eoc_fastpaths_whole_run_matches_original", "[eoc][eoc_fastpath]" )
{
    fastpath_state restore;
    override_option no_autosave( "AUTOSAVE", "false" );
    scoped_weather_override clear_weather( WEATHER_CLEAR );
    const int turns = 1800;
    // the first run in a process sets up things once (the avatar's sleep state,
    // hunger display effects, and more later in the run): a warm-up run of the
    // same length, not compared
    whole_run( false, turns );
    const std::string original = whole_run( false, turns );
    const std::string fast = whole_run( true, turns );
    if( const char *dump = std::getenv( "CATA_EOC_FASTPATH_DUMP" ) ) {
        // CATA_EOC_FASTPATH_DUMP=prefix writes both runs to prefix.off / prefix.on
        std::ofstream( std::string( dump ) + ".off" ) << original;
        std::ofstream( std::string( dump ) + ".on" ) << fast;
    }
    CHECK( fast == original );
    // the run does something: EOCs are queued, and time passed
    CHECK( original.find( "queued " ) != std::string::npos );
    CAPTURE( original.size() );
    // and the original once more: the scene itself is deterministic
    const std::string original_again = whole_run( false, turns );
    if( const char *dump = std::getenv( "CATA_EOC_FASTPATH_DUMP" ) ) {
        std::ofstream( std::string( dump ) + ".off2" ) << original_again;
    }
    CHECK( original_again == original );
    clear_avatar();
    clear_map();
    get_globals().clear_global_values();
}

// CATA_EOC_NEAR_OM_VERIFY: every answer taken from the memo or the snapshot is
// recomputed the original way. Through runs where the terrain changes (a church
// appears and goes, conditions at many places), it recomputes and finds nothing;
// and when a terrain write is hidden from the epoch (a writer the epoch missed) it
// reports the stale answer.
TEST_CASE( "eoc_near_om_verify_mode", "[eoc][eoc_fastpath]" )
{
    fastpath_state restore;
    override_option no_autosave( "AUTOSAVE", "false" );
    scoped_weather_override clear_weather( WEATHER_CLEAR );
    eoc_fastpath::set_near_om_verify( true );
    const long verified0 = eoc_fastpath::near_om_verify_count();
    const long mismatches0 = eoc_fastpath::near_om_mismatch_count();

    // conditions at many places, terrain changing under them
    clear_avatar();
    std::vector<conditional_t> conds;
    for( const std::string &js : near_om_condition_json() ) {
        if( js.find( "global_val" ) == std::string::npos ) {
            conds.push_back( make_condition( js ) );
        }
    }
    standard_npc who( "eoc_fastpath_npc" );
    const tripoint_abs_omt home = get_avatar().pos_abs_omt();
    eoc_fastpath::set_all( true );
    for( const tripoint &off : { tripoint( 0, 0, 0 ), tripoint( 4, 1, 0 ), tripoint( 0, 0, 0 ) } ) {
        who.set_pos_abs_only( project_to<coords::ms>( home + off ) );
        const tripoint_abs_omt church_at = home + off + tripoint( 2, 2, 0 );
        const oter_id was = overmap_buffer.ter( church_at );
        evaluate_all( conds, who );
        evaluate_all( conds, who );
        overmap_buffer.ter_set( church_at, oter_church_1_north.id() );
        evaluate_all( conds, who );
        evaluate_all( conds, who );
        overmap_buffer.ter_set( church_at, was );
        evaluate_all( conds, who );
        evaluate_all( conds, who );
    }
    // a whole run (the avatar's recurring EOCs; with Xedra, the anathema EOC)
    whole_run( true, 600 );
    eoc_fastpath::set_near_om_verify( true );
    CHECK( eoc_fastpath::near_om_verify_count() > verified0 );
    CHECK( eoc_fastpath::near_om_mismatch_count() == mismatches0 );

    // a terrain write the epoch does not see: the memo is stale, verify says so
    // and returns the recomputed answer
    eoc_fastpath::set_all( true );
    who.set_pos_abs_only( project_to<coords::ms>( home ) );
    const conditional_t near_church = make_condition( R"({ "u_near_om_location": "church_1", "range": 2 })" );
    const tripoint_abs_omt hidden_at = home + tripoint( 1, 1, 0 );
    const oter_id hidden_was = overmap_buffer.ter( hidden_at );
    dialogue d( get_talker_for( who ), nullptr );
    CHECK_FALSE( near_church( d ) );
    CHECK_FALSE( near_church( d ) );
    const uint64_t epoch = overmap_terrain_epoch::value;
    overmap_buffer.ter_set( hidden_at, oter_church_1_north.id() );
    overmap_terrain_epoch::value = epoch;
    bool answer = false;
    const std::string msg = capture_debugmsg_during( [&]() {
        answer = near_church( d );
    } );
    CHECK( answer );
    CHECK( eoc_fastpath::near_om_mismatch_count() == mismatches0 + 1 );
    CHECK( msg.find( "near_om_location verify" ) != std::string::npos );
    overmap_buffer.ter_set( hidden_at, hidden_was );
    eoc_fastpath::set_near_om_verify( false );
    clear_avatar();
    clear_map();
    get_globals().clear_global_values();
}
