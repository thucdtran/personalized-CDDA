// Keeping the loaded overmaps and submaps between games of one world (keep_world.h,
// CATA_KEEP_WORLD, experimental): switching characters A -> B -> A gives the same
// state as loading each from disk.  Runs in a child cata_test.

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "debug.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "keep_data.h"
#include "keep_world.h"
#include "load_cache.h"
#include "main_menu.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "mapbuffer.h"
#include "monster.h"
#include "mtype.h"
#include "options_helpers.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "path_info.h"
#include "player_helpers.h"
#include "rng.h"
#include "string_formatter.h"
#include "type_id.h"
#include "weather.h"
#include "worldfactory.h"

namespace
{

const itype_id itype_2x4( "2x4" );

std::string read_file( const std::filesystem::path &p )
{
    std::ifstream in( p, std::ios::binary );
    return std::string( std::istreambuf_iterator<char>( in ), std::istreambuf_iterator<char>() );
}

std::string report_value( const std::string &report, const std::string &key )
{
    std::istringstream in( report );
    std::string line;
    while( std::getline( in, line ) ) {
        if( line.rfind( key + " ", 0 ) == 0 ) {
            return line.substr( key.size() + 1 );
        }
    }
    return "";
}

// Runs the hidden test @p child_test in a child cata_test with this world's mods.
std::string run_child( const std::string &child_test )
{
    const std::optional<std::string> exe = load_cache::executable_path_for_testing();
    if( !exe ) {
        return "";
    }
    std::string mods;
    for( const mod_id &m : world_generator->active_world->active_mod_order ) {
        if( m.str() == "dda" || m.str() == "test_data" ) {
            continue;
        }
        mods += ( mods.empty() ? "" : "," ) + m.str();
    }
    const std::filesystem::path user_dir = "keep_world_test_user";
    std::filesystem::remove_all( user_dir );
    const std::filesystem::path out = user_dir.string() + ".out";
    const std::filesystem::path log = user_dir.string() + ".log";
    std::filesystem::remove( out );
    const std::string cmd = "env CATA_KEEP_WORLD_OUT='" + out.string() + "' '" + *exe +
                            "' --rng-seed 1 --user-dir '" + user_dir.string() + "'" +
                            ( mods.empty() ? "" : " --mods=" + mods ) + " '" + child_test + "' > '" +
                            log.string() + "' 2>&1";
    const int status = std::system( cmd.c_str() );
    ( void )status;
    std::string report = read_file( out );
    if( report.empty() ) {
        report = "child log:\n" + read_file( log );
    }
    std::filesystem::remove( out );
    std::filesystem::remove( log );
    std::filesystem::remove_all( user_dir );
    return report;
}

// What quitting to the main menu leaves behind (turn_handler::cleanup_at_end,
// main_menu: pc = avatar()).
void end_game()
{
    MAPBUFFER.clear();
    overmap_buffer.clear();
    get_avatar() = avatar();
}

// game::setup(), then a new character as the test harness makes one.
void start_game( unsigned int seed )
{
    g->setup();
    overmap_buffer.init_region_layout();
    rng_set_engine_seed( seed );
    get_avatar() = avatar();
    get_avatar().create( character_type::NOW );
    get_avatar().setID( g->assign_npc_id(), false );
    get_map() = map();
    overmap_special_batch empty_specials( point_abs_om{} );
    overmap_buffer.create_custom_overmap( point_abs_om{}, empty_specials );
    map &here = get_map();
    // Generates the submaps around the start: mapgen picks from its weighted lists.
    here.load( tripoint_abs_sm( here.get_abs_sub() ), false );
    get_avatar().move_to( tripoint_abs_ms::zero );
    get_weather().update_weather();
}

std::string state_digest()
{
    map &here = get_map();
    std::string terrain;
    std::string items;
    std::string fields;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        terrain += here.ter( p ).id().str() + here.furn( p ).id().str() + ";";
        for( const item &it : here.i_at( p ) ) {
            items += it.typeId().str() + ":" + std::to_string( it.charges ) + ",";
        }
        for( const auto &f : here.field_at( p ) ) {
            fields += f.first.id().str() + std::to_string( f.second.get_field_intensity() ) + ",";
        }
        items += ";";
        fields += ";";
    }
    std::string monsters;
    for( const monster &m : g->all_monsters() ) {
        monsters += m.type->id.str() + m.pos_abs().to_string() + std::to_string( m.get_hp() ) + "|";
    }
    const avatar &u = get_avatar();
    const std::string you = u.get_name() + u.pos_abs().to_string() + std::to_string( u.get_hp() );
    const auto h = []( const std::string & t ) {
        return std::hash<std::string>()( t ) % 100000;
    };
    return string_format( "ter%zu items%zu fields%zu mon%zu(%zu) you%zu", h( terrain ),
                          h( items ), h( fields ), h( monsters ), static_cast<size_t>( g->num_creatures() ),
                          h( you ) );
}

std::string views_digest()
{
    std::vector<std::pair<std::string, std::string>> views;
    // The same overmaps on both paths (kept ones are all loaded already).
    for( const point_abs_om &p : {
             point_abs_om( 0, 0 ), point_abs_om( -1, 0 ), point_abs_om( 0, -1 ), point_abs_om( -1, -1 )
         } ) {
        views.emplace_back( p.to_string(), overmap_buffer.get( p ).view_json() );
    }
    std::sort( views.begin(), views.end() );
    std::string text;
    for( const auto &v : views ) {
        text += v.first + v.second;
    }
    return string_format( "%zu", std::hash<std::string>()( text ) );
}

void save_and_quit()
{
    REQUIRE( g->save() );
    g->uquit = QUIT_SAVED;
    turn_handler::cleanup_at_end();
    g->uquit = QUIT_NO;
    get_avatar() = avatar();
}

void new_character( unsigned int seed, const std::string &name, const tripoint_abs_ms &where )
{
    start_game( seed );
    avatar &u = get_avatar();
    u.name = name;
    u.set_save_id( name );
    u.move_to( where );
    g->ensure_gamemode();
    // Something to remember: items on the ground and a few turns.
    map &here = get_map();
    here.add_item( u.pos_bub() + tripoint::east, item( itype_2x4 ) );
    // An NPC: saved into the overmap, it points at the game's factions and missions
    // (a kept overmap with NPCs is read again from disk).
    spawn_npc( { 50, 50 }, "test_talker" );
    g->new_game = false;
    for( int t = 0; t < 3; ++t ) {
        u.set_moves( 0 );
        g->do_turn();
    }
}

std::string load_character( unsigned int seed, const std::string &name )
{
    g->setup();
    rng_set_engine_seed( seed );
    rng_trace().clear();
    rng_trace_enable( true );
    REQUIRE( main_menu::load_save_for_testing( save_t::from_save_id( name ) ) );
    rng_trace_enable( false );
    std::string frames;
    if( std::getenv( "CATA_KEEP_WORLD_TRACE" ) ) {
        for( const rng_trace_entry &e : rng_trace() ) {
            for( const std::ptrdiff_t fr : e.frames ) {
                frames += string_format( " %llx", static_cast<long long>( fr ) );
            }
            frames += "\n";
        }
        std::ofstream( std::string( std::getenv( "CATA_KEEP_WORLD_TRACE" ) ) + "." + name + "." +
                       std::to_string( keep_world::kept_this_game() ) ) << frames;
    }
    const std::string draws = string_format( "draws%zu", rng_trace().size() );
    rng_trace().clear();
    return state_digest() + " " + views_digest() + "|" + draws;
}

} // namespace

TEST_CASE( "keep_world_child", "[.][keep_world_child]" )
{
    const char *out_path = std::getenv( "CATA_KEEP_WORLD_OUT" );
    REQUIRE( out_path != nullptr );
    std::ofstream out( out_path );
    override_option no_autosave( "AUTOSAVE", "false" );
    restore_on_out_of_scope restore_keep( keep_data::enabled );
    restore_on_out_of_scope restore_world( keep_world::enabled );
    restore_on_out_of_scope restore_verify( keep_world::verify_own );
    // For bisecting (tools/perf/KEEP_DATA.md, open findings):
    // CATA_KEEP_WORLD_NO_KEEP_DATA, CATA_KEEP_WORLD_ONLY_FRESH, CATA_KEEP_WORLD_SKIP_VERIFY.
    keep_data::enabled = std::getenv( "CATA_KEEP_WORLD_NO_KEEP_DATA" ) == nullptr;
    keep_world::enabled = false;
    const unsigned int seed = 99;

    // Two characters of the test world, some distance apart (each sees other tiles).
    end_game();
    new_character( seed, "Keep World A", tripoint_abs_ms::zero );
    save_and_quit();
    // Inside the area A's game generated and saved: loading B generates nothing (mapgen
    // would depend on the random state, which differs, see below).
    new_character( seed + 1, "Keep World B", tripoint_abs_ms( 30, 18, 0 ) );
    save_and_quit();

    // Each load and save changes the world (monsters spawned on load, ...): both
    // passes start from the same files.
    const std::filesystem::path world_dir = PATH_INFO::world_base_save_path().get_unrelative_path();
    const std::filesystem::path snapshot = world_dir.string() + ".keep_world_snapshot";
    std::filesystem::remove_all( snapshot );
    std::filesystem::copy( world_dir, snapshot, std::filesystem::copy_options::recursive );
    std::vector<std::string> runs[2];
    for( const bool keep : {
             true, false
         } ) {
        keep_world::release( "test pass" );
        MAPBUFFER.clear();
        overmap_buffer.clear();
        std::filesystem::remove_all( world_dir );
        std::filesystem::copy( snapshot, world_dir, std::filesystem::copy_options::recursive );
        if( keep && std::getenv( "CATA_KEEP_WORLD_ONLY_FRESH" ) ) {
            continue;
        }
        keep_world::enabled = keep;
        std::vector<std::string> &r = runs[keep ? 0 : 1];
        for( const char *who : {
                 "Keep World A", "Keep World B", "Keep World A"
             } ) {
            r.push_back( load_character( seed, who ) );
            out << ( keep ? "kept " : "fresh " ) << who << " " << keep_world::kept_this_game() << "\n";
            out << ( keep ? "summary_kept " : "summary_fresh " ) << who << ": " << keep_world::last_summary() <<
                "\n";
            save_and_quit();
        }
    }
    out << "kept_used " << keep_world::last_summary().empty() << "\n";
    // The state (map, items, fields, monsters, avatar, overmap views) must match; the
    // random state need not: reading an overmap from disk draws random numbers
    // (city::city and radio_tower pick names the save then overwrites), reading it
    // from memory does not (tools/perf/KEEP_DATA.md).
    const auto state = []( const std::string & d ) {
        return d.substr( 0, d.find( '|' ) );
    };
    // Monsters spawned while loading (B's) are placed with random numbers: compare
    // their number only.
    const auto without_monsters = [&]( const std::string & d ) {
        std::string st = state( d );
        const size_t m = st.find( " mon" );
        const size_t paren = st.find( '(', m );
        return st.erase( m, paren - m );
    };
    for( size_t i = 0; i < 3; ++i ) {
        out << "same_" << i << " " << ( state( runs[0][i] ) == state( runs[1][i] ) ) << "\n";
        out << "same_but_monsters_" << i << " " << ( without_monsters( runs[0][i] ) == without_monsters(
                    runs[1][i] ) ) << "\n";
        out << "digests_" << i << " " << runs[0][i] << " / " << runs[1][i] << "\n";
    }

    if( std::getenv( "CATA_KEEP_WORLD_SKIP_VERIFY" ) ) {
        end_game();
        return;
    }
    // Verify: kept buffers compared with the files they were saved to.
    keep_world::enabled = true;
    keep_world::verify_own = true;
    load_character( seed, "Keep World A" );
    save_and_quit();
    cache_verify::reset_counts();
    load_character( seed, "Keep World B" );
    out << "verify_kept " << keep_world::kept_this_game() << "\n";
    out << "verify_checks " << ( cache_verify::check_count() > 0 ) << "\n";
    out << "verify_mismatches " << cache_verify::mismatch_count() << "\n";
    out << "verify_summary " << cache_verify::summary() << "\n";
    save_and_quit();
    end_game();
}

TEST_CASE( "keep_world_switch_matches_fresh_loads", "[keep_world][load_equivalence]" )
{
    const std::string report = run_child( "keep_world_child" );
    if( report.empty() ) {
        WARN( "skipped: this program's path is unknown, no child test process" );
        return;
    }
    CAPTURE( report );
    CHECK( report_value( report, "kept Keep World A" ) == "0" );
    CHECK( report_value( report, "kept Keep World B" ) == "1" );
    CHECK( report_value( report, "fresh Keep World B" ) == "0" );
    // The overmap with the NPCs was read again.
    CHECK( report_value( report, "summary_kept Keep World B:" ).find( "with NPCs or camps read again" ) != std::string::npos );
    // A, B, then A again: what the character finds is what a load from disk gives.
    // Exactly for A (both times); for B up to where the monsters spawned on load
    // stand (the random state differs, see above).
    CHECK( report_value( report, "same_0" ) == "1" );
    CHECK( report_value( report, "same_but_monsters_1" ) == "1" );
    CHECK( report_value( report, "same_2" ) == "1" );
    CHECK( report_value( report, "verify_kept" ) == "1" );
    CHECK( report_value( report, "verify_checks" ) == "1" );
    CHECK( report_value( report, "verify_mismatches" ) == "0" );
}
