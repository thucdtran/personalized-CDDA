// Equivalence tests for the per-cluster "probably a fire" memo used by monster::hear_sound
// (src/sound_fire_memo.h). The same scene is built twice from the same seed and processed with
// the memo on and off (the kill switch); every monster's full serialized state and the next
// RNG draws must match exactly.

#include <algorithm>
#include <climits>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sound_fire_memo.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const furn_str_id furn_f_brazier( "f_brazier" );

namespace
{

struct memo_switch_guard {
    bool old = sounds::fire_memo_enabled;
    ~memo_switch_guard() {
        sounds::fire_memo_enabled = old;
    }
};

// Monsters of several kinds (incl. GOODHEARING and ones we make fearful or angry) around
// the avatar, fires of every relevant kind next to some sound sources.
void build_scene( unsigned seed )
{
    // Reset recipe from tests/determinism_test.cpp: everything the harness can reset between
    // scenes, so the same seed replays the same turns.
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
    const tripoint_bub_ms c( 60, 60, 0 );
    // fire intensity 3 uncontained (sounds ignored), 1 (not big enough), 3 in a brazier
    // (contained), and none.
    here.add_field( c + point( 10, 0 ), field_fd_fire, 3 );
    here.add_field( c + point( -10, 1 ), field_fd_fire, 1 );
    here.furn_set( c + point( 0, 12 ), furn_f_brazier );
    here.add_field( c + point( 0, 12 ), field_fd_fire, 3 );
    here.add_field( c + point( 1, -12 ), field_fd_fire, 2 );
    const std::vector<std::string> kinds = { "mon_zombie", "mon_dog", "mon_zombie_fat",
                                             "mon_zombie_scissorlimbs", "mon_zombie_tough"
                                           };
    int n = 0;
    for( int dx = -30; dx <= 30; dx += 4 ) {
        for( int dy = -30; dy <= 30; dy += 5 ) {
            if( std::abs( dx ) < 3 && std::abs( dy ) < 3 ) {
                continue;
            }
            monster &m = spawn_test_monster( kinds[n % kinds.size()], c + point( dx, dy ) );
            if( n % 7 == 3 ) {
                m.morale = -5;
            } else if( n % 5 == 1 ) {
                m.anger = 30;
            }
            ++n;
        }
    }
    here.build_map_cache( 0, true );
    rng_set_engine_seed( seed );
}

void make_noise( int round )
{
    const tripoint_bub_ms c( 60, 60, 0 );
    // Next to the fires (and on them), far away, quiet and loud, provocative or not.
    const std::vector<point> spots = { { 10, 0 }, { 11, 1 }, { -10, 1 }, { 0, 12 }, { 1, -12 },
        { 0, 0 }, { 25, -20 }, { -28, 27 }, { 3, 3 }
    };
    for( size_t i = 0; i < spots.size(); ++i ) {
        const int vol = 5 + static_cast<int>( ( i * 17 + round * 7 ) % 90 );
        sounds::sound( c + spots[i], vol, i % 3 == 0 ? sounds::sound_t::alert : sounds::sound_t::combat,
                       "noise", false, "", "" );
    }
    if( round % 2 ) {
        sounds::sound( c + point( 10, 0 ), 120, sounds::sound_t::combat, "BOOM", false, "", "" );
    }
}

std::string snapshot()
{
    // Each monster serialised on its own, then sorted, so the snapshot reflects the world and
    // not the tracker's internal order.
    std::vector<std::string> mons;
    for( const monster &m : g->all_monsters() ) {
        std::ostringstream ms;
        JsonOut mj( ms );
        m.serialize( mj );
        mons.push_back( ms.str() );
    }
    std::sort( mons.begin(), mons.end() );
    std::ostringstream os;
    for( const std::string &m : mons ) {
        os << m << '\n';
    }
    int reacted = 0;
    for( const monster &m : g->all_monsters() ) {
        reacted += m.wandf > 0 ? 1 : 0;
    }
    os << "\nreacted " << reacted << "\nrng:";
    for( int i = 0; i < 4; ++i ) {
        os << ' ' << rng( 0, INT_MAX );
    }
    return os.str();
}

// Where two snapshots first differ, with some context, for failure messages.
std::string first_difference( const std::string &a, const std::string &b )
{
    size_t i = 0;
    while( i < a.size() && i < b.size() && a[i] == b[i] ) {
        ++i;
    }
    const size_t from = i > 200 ? i - 200 : 0;
    return "at " + std::to_string( i ) + "\nA: " + a.substr( from, 300 ) + "\nB: " + b.substr( from, 300 );
}

std::string run_process_sounds( unsigned seed, bool memo, int rounds )
{
    sounds::fire_memo_enabled = memo;
    build_scene( seed );
    for( int r = 0; r < rounds; ++r ) {
        make_noise( r );
        sounds::process_sounds();
    }
    return snapshot();
}

std::string run_turns( unsigned seed, bool memo, int turns )
{
    sounds::fire_memo_enabled = memo;
    build_scene( seed );
    for( int t = 0; t < turns; ++t ) {
        avatar &u = get_avatar();
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        u.set_moves( 0 );
        make_noise( t );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
    }
    return snapshot() + "\navatar " + get_avatar().pos_bub().to_string();
}

} // namespace

TEST_CASE( "sound_fire_memo_process_sounds_matches", "[sounds][monster]" )
{
    const memo_switch_guard guard;
    const on_out_of_scope cleanup( []() {
        clear_creatures();
        clear_map();
    } );
    for( unsigned seed : {
             1u, 77u, 4242u, 99991u
         } ) {
        CAPTURE( seed );
        const std::string with_memo = run_process_sounds( seed, true, 6 );
        const std::string without_memo = run_process_sounds( seed, false, 6 );
        CAPTURE( first_difference( with_memo, without_memo ) );
        CHECK( with_memo == without_memo );
        // The scene must actually make monsters react, or the comparison proves nothing.
        CHECK( with_memo.find( "\nreacted 0\n" ) == std::string::npos );
        CHECK( with_memo != run_process_sounds( seed + 1, true, 6 ) );
    }
}

TEST_CASE( "sound_fire_memo_same_seed_turns_match", "[sounds][monster]" )
{
    const memo_switch_guard guard;
    override_option no_autosave( "AUTOSAVE", "false" );
    const time_point start = calendar::turn;
    const on_out_of_scope cleanup( [start]() {
        calendar::turn = start;
        clear_creatures();
        clear_map();
    } );
    for( unsigned seed : {
             5u, 31337u
         } ) {
        CAPTURE( seed );
        // Warm-up (lazy initialisation on first use), then a control: the scene replays
        // identically with the same switch setting.
        run_turns( seed, true, 25 );
        const std::string a = run_turns( seed, false, 25 );
        const std::string b = run_turns( seed, false, 25 );
        CAPTURE( first_difference( a, b ) );
        REQUIRE( a == b );
        const std::string c = run_turns( seed, true, 25 );
        CAPTURE( first_difference( a, c ) );
        CHECK( a == c );
    }
}
