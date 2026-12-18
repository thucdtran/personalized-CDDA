// The operation census (src/op_census.h, tools/perf/TURN_ANATOMY.md) must not
// change the game, and must give the same counts for the same seed.
//
//   ./tests/cata_test "[op_census]"
//
// In a census build (make OP_CENSUS=1):
// - op_census_does_not_change_the_game: one scene from one seed, run with the
//   census counting and with it off; the world digest after every turn (next
//   random number, fields, items, monsters, avatar) must be identical.
// - op_census_counts_are_deterministic: the same scene twice with counting on;
//   every count (all ops except heap allocations, per stage and per turn) must be
//   identical.
// In a normal build the census compiles to nothing; the test checks that the
// macros expand to no-ops.
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <tuple>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "effect.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "mtype.h"
#include "op_census.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "string_formatter.h"
#include "type_id.h"
#include "weather.h"

#if defined(CATA_OP_CENSUS)

static const field_type_str_id field_fd_fire( "fd_fire" );
static const itype_id itype_2x4( "2x4" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_tshirt( "tshirt" );

static const ter_str_id ter_t_brick_wall( "t_brick_wall" );

namespace
{

struct fnv {
    uint64_t h = 1469598103934665603ULL;
    void mix( uint64_t v ) {
        h ^= v;
        h *= 1099511628211ULL;
    }
    void mix( const std::string &s ) {
        for( const char c : s ) {
            mix( static_cast<uint64_t>( static_cast<unsigned char>( c ) ) );
        }
    }
};

std::string digest()
{
    map &here = get_map();
    fnv f;
    {
        cata_default_random_engine copy = rng_get_engine();
        f.mix( copy() );
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        for( const auto &fe : here.field_at( p ) ) {
            f.mix( static_cast<uint64_t>( p.x() * 1000 + p.y() ) );
            f.mix( fe.first.id().str() );
            f.mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
        }
        if( here.has_items( p ) ) {
            for( const item &i : here.i_at( p ) ) {
                f.mix( i.typeId().str() );
                f.mix( static_cast<uint64_t>( i.damage() ) );
            }
        }
    }
    std::vector<std::tuple<int, int, std::string, int, int>> mons;
    for( const monster &m : g->all_monsters() ) {
        mons.emplace_back( m.pos_bub().x(), m.pos_bub().y(), m.type->id.str(), m.get_hp(),
                           m.get_moves() );
    }
    std::sort( mons.begin(), mons.end() );
    for( const auto &t : mons ) {
        f.mix( static_cast<uint64_t>( std::get<0>( t ) * 1000 + std::get<1>( t ) ) );
        f.mix( std::get<2>( t ) );
        f.mix( static_cast<uint64_t>( std::get<3>( t ) ) );
        f.mix( static_cast<uint64_t>( std::get<4>( t ) ) );
    }
    const avatar &u = get_avatar();
    // scent around the avatar (monsters follow it)
    const scent_map &scent = get_scent();
    for( int dx = -45; dx <= 45; ++dx ) {
        for( int dy = -45; dy <= 45; ++dy ) {
            const tripoint_bub_ms p = u.pos_bub() + tripoint( dx, dy, 0 );
            if( here.inbounds( p ) ) {
                f.mix( static_cast<uint64_t>( scent.get( p ) ) );
            }
        }
    }
    f.mix( static_cast<uint64_t>( u.pos_bub().x() * 1000 + u.pos_bub().y() ) );
    f.mix( static_cast<uint64_t>( u.get_hp() ) );
    f.mix( static_cast<uint64_t>( u.get_moves() ) );
    return string_format( "%016llx", static_cast<unsigned long long>( f.h ) );
}

// A small busy scene: burning item tiles, animals, zombies walking in, a wall.
std::vector<std::string> run_scene( bool counting, std::string *signature )
{
    const unsigned int seed = 777;
    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 2 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();

    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    const itype_id kinds[] = { itype_2x4, itype_rock, itype_tshirt };
    for( int dx = 0; dx < 8; ++dx ) {
        for( int dy = 0; dy < 8; ++dy ) {
            const tripoint_bub_ms p = c + tripoint( 10 + dx, -4 + dy, 0 );
            here.add_item( p, item( kinds[( dx + dy ) % 3] ) );
            if( ( dx + dy ) % 4 == 0 ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
    for( int y = -6; y <= 6; ++y ) {
        here.ter_set( c + tripoint( -5, y, 0 ), ter_t_brick_wall );
    }
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer" };
    for( int i = 0; i < 6; ++i ) {
        spawn_test_monster( animals[i % 3], c + tripoint( -12 + 4 * i, -14, 0 ) );
    }
    for( int i = 0; i < 6; ++i ) {
        spawn_test_monster( "mon_zombie", c + tripoint( -30 + 10 * i, 30, 0 ) );
    }
    here.build_map_cache( 0, true );

    rng_set_engine_seed( seed );
    op_census::set_enabled( counting );
    op_census::begin_scene( "op_census_test" );
    std::vector<std::string> out;
    out.push_back( digest() );
    for( int t = 0; t < 30; ++t ) {
        u.set_all_parts_hp_to_max();
        u.set_moves( 0 );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        out.push_back( digest() );
    }
    if( signature != nullptr ) {
        *signature = op_census::counts_signature();
    }
    op_census::end_scene();
    op_census::set_enabled( true );
    return out;
}

} // namespace

TEST_CASE( "op_census_does_not_change_the_game", "[op_census]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    // a warm-up run first: the process carries state between scenes that the
    // harness can't reset (see tests/determinism_test.cpp); after one run, two
    // runs start from the same state exactly when the simulation is deterministic
    run_scene( true, nullptr );
    std::string sig;
    const std::vector<std::string> on = run_scene( true, &sig );
    const std::vector<std::string> off = run_scene( false, nullptr );
    REQUIRE( on.size() == off.size() );
    for( size_t i = 0; i < on.size(); ++i ) {
        INFO( "turn " << i );
        CHECK( on[i] == off[i] );
    }
    // the census did count something
    CHECK( sig.find( "monster_plan" ) != std::string::npos );
    CHECK( sig.find( "rng_draw" ) != std::string::npos );
}

TEST_CASE( "op_census_counts_are_deterministic", "[op_census]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    std::string a;
    std::string b;
    run_scene( true, nullptr );
    const std::vector<std::string> wa = run_scene( true, &a );
    const std::vector<std::string> wb = run_scene( true, &b );
    CHECK( wa == wb );
    CHECK( !a.empty() );
    CHECK( a == b );
}

#else

TEST_CASE( "op_census_compiles_out", "[op_census]" )
{
    // without CATA_OP_CENSUS every hook is an empty statement
    CATA_OP_COUNT( sees_call );
    CATA_OP_ADD( scent_tiles, 5 );
    CATA_OP_STAGE( monmove_other );
    CATA_OP_TURN();
    CHECK( true );
}

#endif
