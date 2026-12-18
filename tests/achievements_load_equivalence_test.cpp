// Personal fork (tools/perf/ACHIEVEMENTS_LOAD.md): the achievement watchers
// built on load with the fast path on (event sets read in place, each event
// transformation computed once per init_watchers call) must give exactly what
// the original code gives: the same statistics, the same achievements reached
// and failed (and in the same order) as play goes on after the load, the same
// achievement texts, the same saved state, and no random numbers drawn.

#include <functional>
#include <random>
#include <sstream>
#include <string>
#include <vector>

#include "achievement.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_variant.h"
#include "character.h"
#include "character_id.h"
#include "enum_conversions.h"
#include "event.h"
#include "event_bus.h"
#include "event_statistics.h"
#include "json.h"
#include "json_loader.h"
#include "point.h"
#include "rng.h"
#include "stats_tracker.h"
#include "type_id.h"

static const move_mode_id move_mode_run( "run" );
static const move_mode_id move_mode_walk( "walk" );

static const mtype_id mon_dog( "mon_dog" );
static const mtype_id mon_horse( "mon_horse" );
static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_zombie_brute( "mon_zombie_brute" );
static const mtype_id mon_zombie_dog( "mon_zombie_dog" );
static const mtype_id mon_zombie_fat( "mon_zombie_fat" );

static const oter_str_id oter_field( "field" );
static const oter_str_id oter_forest( "forest" );
static const oter_str_id oter_forest_thick( "forest_thick" );

static const ter_str_id ter_t_dirt( "t_dirt" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_grass( "t_grass" );
static const ter_str_id ter_t_water_dp( "t_water_dp" );

namespace
{

// A deterministic stretch of play: OMTs entered over a wide area (and now and
// then the first one again), moves on varied terrain and modes, kills, sleep.
void play( event_bus &b, const character_id &u_id, unsigned seed, int events )
{
    const std::vector<oter_id> oters = { oter_field.id(), oter_forest.id(), oter_forest_thick.id() };
    const std::vector<ter_id> ters = { ter_t_grass.id(), ter_t_dirt.id(), ter_t_floor.id(),
                                       ter_t_water_dp.id()
                                     };
    const std::vector<mtype_id> mons = { mon_zombie, mon_zombie_fat, mon_zombie_dog,
                                         mon_zombie_brute, mon_dog
                                       };
    std::mt19937 rng( seed );
    tripoint omt( 3, 3, 0 );
    for( int i = 0; i < events; ++i ) {
        calendar::turn += 45_minutes;
        switch( i % 5 ) {
            case 0:
            case 3:
                if( rng() % 40 == 0 ) {
                    omt = tripoint::zero;
                } else {
                    omt.x = std::clamp( omt.x + static_cast<int>( rng() % 7 ) - 3, -40, 40 );
                    omt.y = std::clamp( omt.y + static_cast<int>( rng() % 7 ) - 3, -40, 40 );
                }
                b.send<event_type::avatar_enters_omt>( omt, oters[rng() % oters.size()] );
                break;
            case 1: {
                const bool mounted = rng() % 10 == 0;
                const ter_id t = ters[rng() % ters.size()];
                b.send<event_type::avatar_moves>( mounted ? mon_horse : mtype_id(), t,
                                                  rng() % 3 == 0 ? move_mode_run : move_mode_walk,
                                                  t == ter_t_water_dp.id() && rng() % 2 == 0,
                                                  static_cast<int>( rng() % 3 ) - 1 );
                break;
            }
            case 2:
                b.send<event_type::character_kills_monster>( u_id, mons[rng() % mons.size()],
                        static_cast<int>( rng() % 20 ) );
                break;
            default:
                b.send<event_type::character_wakes_up>( u_id );
                break;
        }
    }
}

// statistics behind the achievements above (and those built on transformations
// of transformations); the achievement texts show the others' current values
const std::vector<const char *> statistics_compared = {
    "first_omt", "num_avatar_enter_first_omt", "num_avatar_zombie_kills",
    "num_avatar_monster_kills", "num_moves", "num_moves_walked", "num_moves_ran",
    "num_moves_mounted", "num_moves_swam", "num_moves_swam_underwater", "avatar_id",
    "last_oter_type_avatar_entered", "avatar_damage_taken"
};

struct saved_game {
    std::string stats;
    std::string achievements;
};

saved_game make_save( const character_id &u_id )
{
    event_bus b;
    stats_tracker s;
    b.subscribe( &s );
    achievements_tracker a( s, []( const achievement *, bool ) {}, []( const achievement *, bool ) {},
                            true );
    b.subscribe( &a );
    b.send<event_type::game_start>( "equivalence" );
    b.send<event_type::game_avatar_new>( true, false, u_id, "Avatar name", "CUSTOM_PROFESSION" );
    b.send<event_type::avatar_enters_omt>( tripoint::zero, oter_field.id() );
    // about 37 days: "return to your roots" (91 days) is still pending at the load
    play( b, u_id, 11, 1200 );
    saved_game result;
    std::ostringstream ss;
    JsonOut js( ss );
    s.serialize( js );
    result.stats = ss.str();
    std::ostringstream sa;
    JsonOut ja( sa );
    a.serialize( ja );
    result.achievements = sa.str();
    return result;
}

// Everything observable about the trackers after a load, then after more play.
std::vector<std::string> load_and_play( const saved_game &save, const character_id &u_id,
                                        const time_point &saved_at, bool fast )
{
    achievements_load::fastpath = fast;
    calendar::turn = saved_at;
    rng_set_engine_seed( 77 );
    std::vector<std::string> out;
    event_bus b;
    stats_tracker s;
    b.subscribe( &s );
    achievements_tracker a( s, [&]( const achievement * ach, bool ) {
        out.push_back( "attained " + ach->id.str() + " at " + to_string( calendar::turn ) );
    }, [&]( const achievement * ach, bool ) {
        out.push_back( "failed " + ach->id.str() + " at " + to_string( calendar::turn ) );
    }, true );
    b.subscribe( &a );
    s.deserialize( json_loader::from_string( save.stats ).get_object() );
    a.deserialize( json_loader::from_string( save.achievements ).get_object() );

    auto snapshot = [&]( const std::string & when ) {
        for( const score &scr : score::get_all() ) {
            out.push_back( when + " score " + scr.id.str() + " = " + scr.value( s ).get_string() +
                           " " + scr.description( s ) );
        }
        for( const char *stat : statistics_compared ) {
            out.push_back( when + " stat " + std::string( stat ) + " = " +
                           s.value_of( event_statistic_id( stat ) ).get_string() );
        }
        for( const achievement &ach : achievement::get_all() ) {
            out.push_back( when + " " + ach.id.str() + ": " +
                           io::enum_to_string( a.is_completed( ach.id ) ) +
                           ( a.is_hidden( &ach ) ? " hidden" : "" ) + "\n" + a.ui_text_for( &ach ) );
        }
        std::ostringstream sa;
        JsonOut ja( sa );
        a.serialize( ja );
        out.push_back( when + " saved " + sa.str() );
    };
    snapshot( "loaded" );
    play( b, u_id, 12, 1500 );
    // long enough after the start for the time-bound achievements to settle
    calendar::turn += 120_days;
    b.send<event_type::character_wakes_up>( u_id );
    b.send<event_type::avatar_enters_omt>( tripoint::zero, oter_field.id() );
    snapshot( "played" );
    out.push_back( "next random number " + std::to_string( rng( 0, 1000000 ) ) );
    return out;
}

} // namespace

TEST_CASE( "achievements_load_fastpath_equivalence", "[stats][perf]" )
{
    const bool fast_before = achievements_load::fastpath;
    const time_point turn_before = calendar::turn;
    const character_id u_id = get_player_character().getID();

    calendar::turn = calendar::start_of_game;
    const saved_game save = make_save( u_id );
    const time_point saved_at = calendar::turn;

    const long reused_before = achievements_load::reused_count();
    const std::vector<std::string> fast = load_and_play( save, u_id, saved_at, true );
    const long reused_fast = achievements_load::reused_count() - reused_before;
    const std::vector<std::string> original = load_and_play( save, u_id, saved_at, false );
    const long reused_original = achievements_load::reused_count() - reused_before - reused_fast;

    achievements_load::fastpath = fast_before;
    calendar::turn = turn_before;

    // the fast path really ran, and the original path never touched the memo
    CHECK( reused_fast > 0 );
    CHECK( reused_original == 0 );
    // the save had some achievements settled already, and more settle in play
    CHECK( save.achievements.find( "completed" ) != std::string::npos );
    REQUIRE( fast.size() == original.size() );
    int attained = 0;
    for( size_t i = 0; i < fast.size(); ++i ) {
        INFO( "entry " << i );
        CHECK( fast[i] == original[i] );
        attained += fast[i].rfind( "attained ", 0 ) == 0 ? 1 : 0;
    }
    CHECK( attained > 0 );
}
