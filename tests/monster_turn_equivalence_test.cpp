// Equivalence tests for the fast paths in per-turn monster processing
// (see src/monster_perf.h). Each test runs the same scene twice from the same
// RNG seed, once through the original code paths (monster_perf::reference_paths
// = true) and once through the fast paths, and requires identical results:
// every monster's state after each step, the avatar's state, and the next
// random number drawn (so the number and order of RNG draws match).
//
// Covered fast paths:
//  - monster::anger_cub_threatened: early return for types without babies
//  - monster::plan: no second sees() of the avatar inside rate_target
//  - melee_actor::find_target: reach-1 adjacency test before attack_target()
//  - creature_tracker::is_present: per-monster record of its location key
//    instead of a hash lookup (also compared directly against the lookup
//    after every tracker mutation, including inconsistent ones)

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "bodypart.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const ter_str_id ter_t_wall( "t_wall" );

namespace
{

struct reference_mode {
    explicit reference_mode( bool on ) : old( monster_perf::reference_paths ) {
        monster_perf::reference_paths = on;
    }
    ~reference_mode() {
        monster_perf::reference_paths = old;
    }
    reference_mode( const reference_mode & ) = delete;
    reference_mode &operator=( const reference_mode & ) = delete;
    bool old;
};

struct scene_spec {
    std::vector<std::string> types;
    int count = 0;
    int min_r = 2;
    int max_r = 14;
    bool fire = false;
    bool walls = false;
    int steps = 6;
};

void build_scene( const scene_spec &spec )
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    const tripoint_bub_ms center( 60, 60, 0 );
    g->place_player( center );
    clear_creatures();
    map &here = get_map();
    if( spec.walls ) {
        // a broken wall line: some monsters see the avatar, some don't
        for( int d = -8; d <= 8; d += 1 ) {
            if( d % 4 != 0 ) {
                here.ter_set( center + point( d, -6 ), ter_t_wall );
                here.ter_set( center + point( -6, d ), ter_t_wall );
            }
        }
    }
    if( spec.fire ) {
        for( int k = 0; k < 6; ++k ) {
            here.add_field( center + point( static_cast<int>( 9 * std::cos( k * 1.05 ) ),
                                            static_cast<int>( 9 * std::sin( k * 1.05 ) ) ), field_fd_fire, 2 );
        }
    }
    here.build_map_cache( 0, true );
    std::vector<std::string> types;
    for( const std::string &t : spec.types ) {
        if( mtype_id( t ).is_valid() ) {
            types.push_back( t );
        }
    }
    REQUIRE( !types.empty() );
    int placed = 0;
    const int span = spec.max_r - spec.min_r + 1;
    for( int i = 0; placed < spec.count && i < spec.count * 40; ++i ) {
        const double angle = i * 2.399963;
        const double r = spec.min_r + std::fmod( i * 3.71, static_cast<double>( span ) );
        const tripoint_bub_ms p = center + point( static_cast<int>( std::lround( r * std::cos( angle ) ) ),
                                  static_cast<int>( std::lround( r * std::sin( angle ) ) ) );
        if( !here.passable( p ) || get_creature_tracker().creature_at( p ) != nullptr ) {
            continue;
        }
        spawn_test_monster( types[placed % types.size()], p );
        ++placed;
    }
}

std::string monster_state( const monster &m )
{
    std::ostringstream os;
    os << m.type->id.str() << " pos " << m.pos_abs().to_string_writable() << " hp " << m.get_hp()
       << " moves " << m.get_moves() << " anger " << m.anger << " morale " << m.morale
       << " friendly " << m.friendly << " dead " << m.is_dead() << " wandf " << m.wandf
       << " wander " << m.wander_pos.to_string_writable() << " aggro " << m.aggro_character;
    if( m.has_dest() ) {
        os << " dest " << m.get_dest().to_string_writable();
    }
    return os.str();
}

// Lowest current hp over the avatar's body parts. Scenes stop (the same way in
// both modes) before the avatar could die, as a death mid-attack can't be
// handled in tests.
int avatar_lowest_hp()
{
    const avatar &u = get_avatar();
    int lowest = INT_MAX;
    for( const bodypart_id &bp : u.get_all_body_parts() ) {
        lowest = std::min( lowest, u.get_part_hp_cur( bp ) );
    }
    return lowest;
}

// One step of monster processing, as game::monmove runs it for each monster.
std::vector<std::string> run_scene( const scene_spec &spec, unsigned seed, bool reference )
{
    const reference_mode mode( reference );
    rng_set_engine_seed( seed );
    build_scene( spec );
    std::vector<std::string> log;
    avatar &u = get_avatar();
    for( int step = 0; step < spec.steps; ++step ) {
        bool stop = false;
        for( monster &critter : g->all_monsters() ) {
            if( avatar_lowest_hp() < 40 ) {
                stop = true;
                break;
            }
            if( !critter.is_dead() ) {
                critter.process_turn();
            }
            while( critter.get_moves() > 0 && !critter.is_dead() ) {
                critter.plan( false );
                critter.move();
                critter.process_triggers();
            }
        }
        g->cleanup_dead();
        for( const monster &critter : g->all_monsters() ) {
            log.push_back( monster_state( critter ) );
        }
        std::ostringstream os;
        os << "step " << step << " avatar hp " << u.get_hp() << " pain " << u.get_pain()
           << " next roll " << rng( 0, INT_MAX );
        log.push_back( os.str() );
        if( stop ) {
            log.push_back( "stopped: avatar hurt" );
            break;
        }
    }
    clear_creatures();
    return log;
}

// The first scene run in a process differs from later ones (something
// initialized lazily on first use draws random numbers). Run one throwaway
// scene first so every compared run starts from the same warmed-up state.
void warm_up()
{
    static bool done = false;
    if( !done ) {
        scene_spec spec;
        spec.types = { "mon_zombie", "mon_feral_human_pipe", "mon_dog" };
        spec.count = 20;
        run_scene( spec, 7, true );
        done = true;
    }
}

void check_scene( const scene_spec &spec, const std::vector<unsigned> &seeds )
{
    warm_up();
    for( const unsigned seed : seeds ) {
        CAPTURE( seed );
        const std::vector<std::string> ref = run_scene( spec, seed, true );
        const std::vector<std::string> fast = run_scene( spec, seed, false );
        REQUIRE( ref.size() == fast.size() );
        for( size_t i = 0; i < ref.size(); ++i ) {
            CAPTURE( i );
            CHECK( ref[i] == fast[i] );
        }
    }
}

} // namespace

TEST_CASE( "monster_turn_fast_paths_match_reference", "[monster][monmove][perf_equivalence]" )
{
    // The reference itself must be repeatable, or the comparison means nothing.
    SECTION( "reference is deterministic" ) {
        scene_spec spec;
        spec.types = { "mon_zombie", "mon_feral_human_pipe", "mon_dog" };
        spec.count = 20;
        warm_up();
        const std::vector<std::string> a = run_scene( spec, 7, true );
        const std::vector<std::string> b = run_scene( spec, 7, true );
        REQUIRE( a.size() == b.size() );
        for( size_t i = 0; i < a.size(); ++i ) {
            CAPTURE( i );
            REQUIRE( a[i] == b[i] );
        }
    }
    SECTION( "zombies and ferals closing in on the avatar" ) {
        scene_spec spec;
        spec.types = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                       "mon_feral_human_axe", "mon_feral_human_crowbar"
                     };
        spec.count = 30;
        check_scene( spec, { 1, 2, 3 } );
    }
    SECTION( "mixed factions with babies, fire and partial walls" ) {
        // dogs and pups (baby type, PARROT_AT_DANGER), bears and cubs
        // (PLAYER_NEAR_BABY), wolves hostile to zombies
        scene_spec spec;
        spec.types = { "mon_dog", "mon_dog_pup", "mon_zombie", "mon_wolf", "mon_bear",
                       "mon_bear_cub", "mon_feral_human_pipe", "mon_zombie_dog"
                     };
        spec.count = 40;
        spec.fire = true;
        spec.walls = true;
        check_scene( spec, { 11, 12, 13 } );
    }
    SECTION( "far ring, monsters mostly out of reach" ) {
        scene_spec spec;
        spec.types = { "mon_zombie", "mon_feral_human_pipe", "mon_dog", "mon_wolf" };
        spec.count = 60;
        spec.min_r = 10;
        spec.max_r = 40;
        spec.steps = 4;
        check_scene( spec, { 21, 22 } );
    }
}

// is_present() against the original lookup, after every kind of tracker
// change, including ones that leave the location map inconsistent.
TEST_CASE( "creature_tracker_is_present_matches_lookup", "[monster][creature_tracker][perf_equivalence]" )
{
    clear_map_without_vision();
    clear_creatures();
    creature_tracker &tracker = get_creature_tracker();
    map &here = get_map();
    const tripoint_bub_ms base( 30, 30, 0 );

    std::vector<shared_ptr_fast<monster>> keep;
    const auto check_all = [&]() {
        for( const shared_ptr_fast<monster> &m : keep ) {
            CHECK( tracker.is_present( m.get() ) == tracker.is_present_by_lookup( m.get() ) );
        }
        CHECK( tracker.is_present( &get_avatar() ) == tracker.is_present_by_lookup( &get_avatar() ) );
    };

    for( int i = 0; i < 12; ++i ) {
        monster &m = spawn_test_monster( i % 2 ? "mon_zombie" : "mon_dog", base + point( i * 2, 0 ) );
        keep.push_back( g->shared_from( m ) );
    }
    check_all();
    for( const shared_ptr_fast<monster> &m : keep ) {
        CHECK( tracker.is_present( m.get() ) );
    }

    // normal moves (update_pos)
    keep[0]->setpos( here, base + point( 0, 3 ) );
    keep[1]->setpos( here, base + point( 1, 3 ) );
    check_all();
    CHECK( tracker.is_present( keep[0].get() ) );

    // swap positions
    tracker.swap_positions( *keep[2], *keep[3] );
    check_all();

    // position changed behind the tracker's back: entry stays at the old key
    keep[4]->spawn( here.get_abs( base + point( 4, 7 ) ) );
    check_all();
    CHECK( !tracker.is_present( keep[4].get() ) );
    // and back
    keep[4]->spawn( here.get_abs( base + point( 8, 0 ) ) );
    check_all();
    CHECK( tracker.is_present( keep[4].get() ) );

    // swap with one side filed elsewhere: map keys and positions disagree
    keep[5]->spawn( here.get_abs( base + point( 5, 9 ) ) );
    tracker.swap_positions( *keep[5], *keep[6] );
    check_all();

    // dead monsters
    keep[7]->die( &here, nullptr );
    check_all();
    CHECK( !tracker.is_present( keep[7].get() ) );
    g->cleanup_dead();
    check_all();

    // removed but kept alive
    tracker.remove( *keep[8] );
    check_all();
    CHECK( !tracker.is_present( keep[8].get() ) );

    // a monster filed under two keys: move it behind the tracker's back, then
    // through update_pos from a stale old position
    {
        monster &m = *keep[9];
        const tripoint_abs_ms filed = m.pos_abs();
        m.spawn( here.get_abs( base + point( 9, 11 ) ) );
        tracker.update_pos( m, here.get_abs( base + point( 40, 40 ) ), m.pos_abs() );
        check_all();
        m.spawn( filed );
        check_all();
        // remove_from_location_map's fallback path
        m.spawn( here.get_abs( base + point( 9, 13 ) ) );
        tracker.remove( m );
        check_all();
    }

    // copies are never tracked, assignment doesn't change where the tracker files it
    {
        monster copy = *keep[10];
        CHECK( tracker.is_present( &copy ) == tracker.is_present_by_lookup( &copy ) );
        CHECK( !tracker.is_present( &copy ) );
        *keep[10] = *keep[11];
        keep[10]->spawn( here.get_abs( base + point( 20, 0 ) ) );
        check_all();
        keep[10]->spawn( here.get_abs( base + point( 22, 0 ) ) );
        check_all();
    }

    clear_creatures();
    check_all();
}
