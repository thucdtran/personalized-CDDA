// Keeping the game data between games (keep_data.h, CATA_KEEP_DATA, experimental):
// games started on kept data play exactly as games started on freshly loaded data.
// Each check runs in a child cata_test (several game starts, data loads and play in
// one process would disturb the other tests).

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
#include "effect_on_condition.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "item_factory.h"
#include "json_loader.h"
#include "keep_data.h"
#include "load_cache.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "mapbuffer.h"
#include "mongroup.h"
#include "monster.h"
#include "mtype.h"
#include "options_helpers.h"
#include "overmapbuffer.h"
#include "player_helpers.h"
#include "requirements.h"
#include "rng.h"
#include "scenario.h"
#include "string_formatter.h"
#include "trap.h"
#include "type_id.h"
#include "weather.h"
#include "worldfactory.h"

namespace
{

const itype_id itype_2x4( "2x4" );
const itype_id itype_rock( "rock" );
const itype_id itype_tshirt( "tshirt" );
const itype_id itype_missing( "keep_data_test_missing_item" );
const mongroup_id mongroup_missing( "keep_data_test_missing_group" );
const requirement_id requirement_runtime( "keep_data_test_runtime_requirement" );
const trap_str_id tr_beartrap( "tr_beartrap" );
const field_type_str_id field_fd_fire( "fd_fire" );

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
    const std::filesystem::path user_dir = "keep_data_test_user";
    std::filesystem::remove_all( user_dir );
    const std::filesystem::path out = user_dir.string() + ".out";
    const std::filesystem::path log = user_dir.string() + ".log";
    std::filesystem::remove( out );
    const std::string cmd = "env CATA_KEEP_DATA_OUT='" + out.string() + "' '" + *exe +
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
    std::string text;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        text += here.ter( p ).id().str() + here.furn( p ).id().str();
        for( const item &it : here.i_at( p ) ) {
            text += "," + it.typeId().str() + ":" + std::to_string( it.charges );
        }
        for( const auto &f : here.field_at( p ) ) {
            text += "~" + f.first.id().str() + std::to_string( f.second.get_field_intensity() );
        }
        text += ";";
    }
    for( const monster &m : g->all_monsters() ) {
        text += m.type->id.str() + m.pos_abs().to_string() + std::to_string( m.get_hp() ) + "|";
    }
    const avatar &u = get_avatar();
    text += u.get_name() + u.pos_abs().to_string() + std::to_string( u.get_hp() );
    text += " next " + std::to_string( rng_bits() );
    return string_format( "%zu", std::hash<std::string>()( text ) );
}

// A short game from @p seed: the start's mapgen, items, fire and animals for a few
// turns.  Returns one digest per stage.
std::string play( unsigned int seed )
{
    // What mapgen made at the start, then a cleared scene (as determinism_test).
    std::string out = state_digest();
    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    g->new_game = false;
    clear_creatures();
    clear_map_without_vision( -1, 1 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    for( int dx = 0; dx < 6; ++dx ) {
        for( int dy = 0; dy < 6; ++dy ) {
            const tripoint_bub_ms p = c + tripoint( 8 + dx, -3 + dy, 0 );
            here.add_item( p, item( ( dx + dy ) % 2 ? itype_2x4 : itype_tshirt ) );
            if( ( dx + dy ) % 3 == 0 ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer" };
    for( int i = 0; i < 6; ++i ) {
        spawn_test_monster( animals[i % 3], c + tripoint( -8 + 3 * i, -10, 0 ) );
    }
    here.build_map_cache( 0, true );
    rng_set_engine_seed( seed );
    for( int t = 0; t < 12; ++t ) {
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        g->do_turn();
    }
    return out + " " + state_digest();
}

// What play may change in the data (tools/perf/KEEP_DATA.md, "What is reset").
void change_data_as_play_does()
{
    capture_debugmsg_during( []() {
        // A save naming an item type or monster group that no longer exists.
        item_controller->find_template( itype_missing );
        MonsterGroupManager::GetMonsterGroup( mongroup_missing );
    } );
    requirement_data::save_requirement( requirement_data(), requirement_runtime );
    const_cast<trap &>( tr_beartrap.obj() ).set_trap_data( itype_rock );
    get_scenario()->change_start_of_game( calendar::turn_zero + 77_days );
}

std::string data_state()
{
    return string_format( "%d%d%d%d%lld", item_controller->has_template( itype_missing ),
                          static_cast<int>( MonsterGroupManager::Get_all_Groups().count( mongroup_missing ) ),
                          static_cast<int>( requirement_runtime.is_valid() ),
                          static_cast<int>( tr_beartrap->trap_item_type.has_value() ),
                          static_cast<long long>( to_turns<int>( get_scenario()->start_of_game() -
                                  calendar::turn_zero ) ) );
}

} // namespace

TEST_CASE( "keep_data_child", "[.][keep_data_child]" )
{
    const char *out_path = std::getenv( "CATA_KEEP_DATA_OUT" );
    REQUIRE( out_path != nullptr );
    std::ofstream out( out_path );
    override_option no_autosave( "AUTOSAVE", "false" );
    restore_on_out_of_scope restore_keep( keep_data::enabled );
    restore_on_out_of_scope restore_verify( keep_data::verify_own );
    const unsigned int seed = 777;
    keep_data::enabled = true;

    // Game 1 on freshly loaded data, then the changes play makes to the data.
    end_game();
    start_game( seed );
    out << "first_setup " << keep_data::last_setup() << "\n";
    play( seed );
    change_data_as_play_does();
    out << "changed_state " << data_state() << "\n";

    // Game 2 on the kept data.
    end_game();
    start_game( seed );
    out << "kept_setup " << keep_data::last_setup() << "\n";
    out << "kept_refusal " << keep_data::last_refusal() << "\n";
    const std::string kept_state = data_state();
    const std::string kept_data = keep_data::digest();
    const std::string kept_play = play( seed );
    change_data_as_play_does();

    // Game 3 on freshly loaded data (switch off), the reference.
    keep_data::enabled = false;
    end_game();
    start_game( seed );
    out << "fresh_setup " << keep_data::last_setup() << "\n";
    // Held from here (with the switch off, nothing is held): game 4 keeps it.
    keep_data::enabled = true;
    keep_data::note_loaded();
    const std::string fresh_state = data_state();
    const std::string fresh_data = keep_data::digest();
    const std::string fresh_play = play( seed );
    change_data_as_play_does();

    // Game 4 on the data kept from game 3.
    end_game();
    start_game( seed );
    out << "kept2_setup " << keep_data::last_setup() << "\n";
    const std::string kept2_play = play( seed );

    out << "same_data_state " << ( kept_state == fresh_state ) << "\n";
    out << "same_data_digest " << ( kept_data == fresh_data ) << "\n";
    out << "same_play " << ( kept_play == fresh_play ) << "\n";
    out << "same_play2 " << ( kept2_play == fresh_play ) << "\n";
    out << "fresh_state " << fresh_state << "\n";
    out << "kept_state " << kept_state << "\n";
    if( kept_data != fresh_data ) {
        out << "data_diff\n" << keep_data::diff( kept_data, fresh_data );
    }
    out << "plays " << kept_play << " / " << fresh_play << " / " << kept2_play << "\n";

    // Verify: the resettable changes leave nothing to report ...
    change_data_as_play_does();
    keep_data::verify_own = true;
    cache_verify::reset_counts();
    end_game();
    start_game( seed );
    out << "verify_setup " << keep_data::last_setup() << "\n";
    out << "verify_checks " << ( cache_verify::check_count() > 0 ) << "\n";
    out << "verify_mismatches " << cache_verify::mismatch_count() << "\n";
    out << "verify_summary " << cache_verify::summary() << "\n";

    // ... a generic factory that gained an object during play is reported, and the
    // switch alone does not keep such data.
    effect_on_conditions::load_inline_eoc( json_loader::from_string(
            R"({ "id": "keep_data_test_inline_eoc", "effect": [] })" ), "keep_data_test" );
    cache_verify::reset_counts();
    end_game();
    start_game( seed );
    out << "inserted_verify_mismatches " << cache_verify::count( "keep data",
            "changed during play" ) << "\n";
    keep_data::verify_own = false;
    effect_on_conditions::load_inline_eoc( json_loader::from_string(
            R"({ "id": "keep_data_test_inline_eoc2", "effect": [] })" ), "keep_data_test" );
    end_game();
    start_game( seed );
    out << "inserted_setup " << keep_data::last_setup() << "\n";
    out << "inserted_refusal " << keep_data::last_refusal() << "\n";
    end_game();
}

TEST_CASE( "keep_data_plays_like_fresh_data", "[keep_data][load_equivalence]" )
{
    const std::string report = run_child( "keep_data_child" );
    if( report.empty() ) {
        WARN( "skipped: this program's path is unknown, no child test process" );
        return;
    }
    CAPTURE( report );
    CHECK( report_value( report, "first_setup" ) == "fresh" );
    // The changes play makes to the data are there before the next game ...
    CHECK( report_value( report, "changed_state" ).substr( 0, 4 ) == "1111" );
    // ... and gone in it: game 2 runs on kept data and sees what a fresh load gives.
    CHECK( report_value( report, "kept_setup" ) == "kept" );
    CHECK( report_value( report, "kept_refusal" ).empty() );
    CHECK( report_value( report, "fresh_setup" ) == "fresh" );
    CHECK( report_value( report, "kept2_setup" ) == "kept" );
    CHECK( report_value( report, "same_data_state" ) == "1" );
    CHECK( report_value( report, "same_data_digest" ) == "1" );
    CHECK( report_value( report, "same_play" ) == "1" );
    CHECK( report_value( report, "same_play2" ) == "1" );
    CHECK( report_value( report, "verify_setup" ) == "verify" );
    CHECK( report_value( report, "verify_checks" ) == "1" );
    CHECK( report_value( report, "verify_mismatches" ) == "0" );
    CHECK( report_value( report, "inserted_verify_mismatches" ) == "1" );
    CHECK( report_value( report, "inserted_setup" ) == "fresh" );
    CHECK( report_value( report, "inserted_refusal" ).find( "changed during play" ) !=
           std::string::npos );
}

// The predicted key is the key the load gets.
TEST_CASE( "keep_data_predicted_key_matches_load", "[keep_data][load_cache]" )
{
    const std::optional<std::string> predicted = load_cache::predict_key_for_active_world();
    const std::optional<std::string> loaded = load_cache::compute_key_now();
    REQUIRE( loaded.has_value() );
    CHECK( predicted == loaded );
    // A different mod list predicts a different key.
    WORLD *w = world_generator->active_world;
    const std::vector<mod_id> mods = w->active_mod_order;
    on_out_of_scope restore( [&]() {
        w->active_mod_order = mods;
    } );
    w->active_mod_order.emplace_back( "magiclysm" );
    if( mod_id( "magiclysm" ).is_valid() &&
        std::count( mods.begin(), mods.end(), mod_id( "magiclysm" ) ) == 0 ) {
        CHECK( load_cache::predict_key_for_active_world() != loaded );
    }
}

// The digest and its line diff (what Verify reports).
TEST_CASE( "keep_data_diff_lists_differences", "[keep_data]" )
{
    CHECK( keep_data::diff( "a\nb\n", "b\na\n" ).empty() );
    CHECK( keep_data::diff( "a\nb\n", "a\nc\n" ) == "-b\n+c\n" );
    const std::string d = keep_data::digest();
    CHECK( d.find( "gf " ) != std::string::npos );
    CHECK( d.find( "reg itypes" ) != std::string::npos );
    CHECK( keep_data::diff( d, keep_data::digest() ).empty() );
}
