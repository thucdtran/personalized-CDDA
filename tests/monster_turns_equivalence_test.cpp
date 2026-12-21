// Personal fork: the fast paths in monster turns (monster_perf::reference_paths,
// kill switch CATA_NO_FAST_MONSTER_TURNS=1) must give exactly what the
// original code gives. See tools/perf/MONSTER_TURNS.md.
//
// 1. Routes: every monster's route to several destinations, in a burning city
//    and a quiet town, with the per-search avoid memo and without, compared
//    tile by tile.
// 2. will_move_to: every monster against every tile around it (burning tiles
//    included), original and single-pass field checks.
// 3. Game: the same scene from the same seed is played for a number of turns
//    with the original paths and with the fast ones. Every monster's position,
//    hp, destination, attack target, wander target, anger, morale and path
//    length after every turn, and the next random numbers at the end, must
//    match. A second original run checks the scene replays at all.

#include <algorithm>
#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "coordinates.h"
#include "creature.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

// perf_fields_city_test.cpp
void build_burning_city( int houses, int windspeed );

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

// will_move_to with every fast path on except `off`
bool will_move_to_without( const monster &m, const tripoint_bub_ms &p, monster_perf::fast off )
{
    const reference_mode mode( false );
    monster_perf::set( off, false );
    const bool r = m.will_move_to( p );
    monster_perf::set( off, true );
    return r;
}

// the original, all fast paths, and each fast path turned off alone must agree
void require_will_move_to_agree( const monster &m, const tripoint_bub_ms &p, bool &ref_out )
{
    bool ref = false;
    {
        const reference_mode mode( true );
        ref = m.will_move_to( p );
    }
    bool fast = false;
    {
        const reference_mode mode( false );
        fast = m.will_move_to( p );
    }
    CAPTURE( m.type->id.str(), p.to_string_writable() );
    REQUIRE( ref == fast );
    for( int i = 0; i < static_cast<int>( monster_perf::fast::num ); ++i ) {
        const monster_perf::fast f = static_cast<monster_perf::fast>( i );
        CAPTURE( monster_perf::name( f ) );
        REQUIRE( will_move_to_without( m, p, f ) == ref );
    }
    ref_out = ref;
}

const std::vector<std::string> kinds = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                         "mon_dog", "mon_zombie_tough", "mon_feral_human_axe",
                                         "mon_chicken", "mon_zombie_dog"
                                       };

void spawn_monsters( int n )
{
    map &here = get_map();
    int placed = 0;
    for( int i = 0; i < n * 40 && placed < n; ++i ) {
        const tripoint_bub_ms p( rng( 5, MAPSIZE_X - 6 ), rng( 5, MAPSIZE_Y - 6 ), 0 );
        if( !here.passable( p ) || here.field_at( p ).field_count() != 0 ||
            get_creature_tracker().creature_at( p ) != nullptr ||
            rl_dist( p, get_avatar().pos_bub() ) < 10 ) {
            continue;
        }
        const monster probe{ mtype_id( kinds[placed % kinds.size()] ) };
        if( !probe.will_move_to( p ) || !probe.know_danger_at( p ) ) {
            continue;
        }
        spawn_test_monster( kinds[placed % kinds.size()], p );
        ++placed;
    }
}

void rebuild_caches()
{
    map &here = get_map();
    for( int z = OVERMAP_HEIGHT; z >= -OVERMAP_DEPTH; --z ) {
        here.invalidate_map_cache( z );
        here.build_map_cache( z, true );
    }
}

void burning_scene( int houses, int monsters, unsigned seed )
{
    build_burning_city( houses, 0 );
    rng_set_engine_seed( seed );
    for( int t = 0; t < 25; ++t ) {
        get_map().process_fields();
        calendar::turn += 1_turns;
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

// closed roofed buildings with doors; hidden: the avatar shut in a closed room
void quiet_scene( int monsters, unsigned seed, bool hidden )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 3 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    rng_set_engine_seed( seed );
    map &here = get_map();
    for( int b = 0; b < 6; ++b ) {
        const tripoint_bub_ms c( 20 + ( b % 3 ) * 30, 25 + ( b / 3 ) * 50, 0 );
        for( int x = 0; x < 9; ++x ) {
            for( int y = 0; y < 9; ++y ) {
                const bool edge = x == 0 || y == 0 || x == 8 || y == 8;
                here.ter_set( c + point( x, y ), edge ? ter_str_id( "t_wall" ) : ter_str_id( "t_floor" ) );
                here.ter_set( c + tripoint( x, y, 1 ), ter_str_id( "t_flat_roof" ) );
            }
        }
        here.ter_set( c + point( 4, 0 ), b % 2 ? ter_str_id( "t_door_c" ) : ter_str_id( "t_door_o" ) );
        if( b == 4 ) {
            here.ter_set( c + point( 4, 8 ), ter_str_id( "t_window" ) );
        }
    }
    if( hidden ) {
        const tripoint_bub_ms u = get_avatar().pos_bub();
        for( int d = -2; d <= 2; ++d ) {
            for( const point &e : { point( d, -2 ), point( d, 2 ), point( -2, d ), point( 2, d ) } ) {
                here.ter_set( u + e, ter_str_id( "t_wall" ) );
            }
        }
    }
    rebuild_caches();
    spawn_monsters( monsters );
}

std::vector<monster *> monsters_now()
{
    std::vector<monster *> out;
    for( monster &m : g->all_monsters() ) {
        out.push_back( &m );
    }
    return out;
}

// Every monster's route to a spread of destinations, both ways.
int compare_routes()
{
    int compared = 0;
    const std::vector<monster *> mons = monsters_now();
    const tripoint_bub_ms u = get_avatar().pos_bub();
    for( size_t i = 0; i < mons.size(); ++i ) {
        const monster &m = *mons[i];
        std::vector<tripoint_bub_ms> dests = { u, mons[( i + 7 ) % mons.size()]->pos_bub(),
                                               m.pos_bub() + tripoint( 9, -4, 0 ), m.pos_bub() + tripoint( -13, 11, 0 )
                                             };
        for( tripoint_bub_ms &d : dests ) {
            d = tripoint_bub_ms( clamp( d.x(), 0, MAPSIZE_X - 1 ), clamp( d.y(), 0, MAPSIZE_Y - 1 ), d.z() );
            std::vector<tripoint_bub_ms> ref;
            {
                const reference_mode mode( true );
                ref = monster_perf::route_to( m, d );
            }
            std::vector<tripoint_bub_ms> fast;
            {
                const reference_mode mode( false );
                fast = monster_perf::route_to( m, d );
            }
            CAPTURE( m.type->id.str(), m.pos_bub().to_string_writable(), d.to_string_writable() );
            REQUIRE( ref == fast );
            compared += ref.empty() ? 0 : 1;
        }
    }
    return compared;
}

// Every monster against every tile within 6 of it, both ways.
int compare_will_move_to()
{
    int compared = 0;
    int with_fields = 0;
    map &here = get_map();
    for( monster *m : monsters_now() ) {
        for( const tripoint_bub_ms &p : here.points_in_radius( m->pos_bub(), 6 ) ) {
            bool ref = false;
            require_will_move_to_agree( *m, p, ref );
            ++compared;
            with_fields += here.field_at( p ).field_count() != 0;
        }
    }
    CAPTURE( compared );
    return with_fields;
}

struct game_trace {
    std::vector<uint64_t> per_turn;
    std::vector<int> next_rolls;
    int monsters = 0;
};

uint64_t mix( uint64_t h, int64_t v )
{
    return ( h ^ static_cast<uint64_t>( v ) ) * 1099511628211ULL;
}

uint64_t mix_point( uint64_t h, const tripoint_abs_ms &p )
{
    return mix( mix( mix( h, p.x() ), p.y() ), p.z() );
}

// The two serial paths from PARALLEL_MONSTERS.md (same_level_first,
// danger_roll_run), on or off for the life of the object.
struct serial_paths_mode {
    explicit serial_paths_mode( bool on ) :
        old_level( monster_perf::path_enabled( monster_perf::fast::same_level_first ) ),
        old_rolls( monster_perf::path_enabled( monster_perf::fast::danger_roll_run ) ) {
        monster_perf::set( monster_perf::fast::same_level_first, on );
        monster_perf::set( monster_perf::fast::danger_roll_run, on );
    }
    ~serial_paths_mode() {
        monster_perf::set( monster_perf::fast::same_level_first, old_level );
        monster_perf::set( monster_perf::fast::danger_roll_run, old_rolls );
    }
    serial_paths_mode( const serial_paths_mode & ) = delete;
    serial_paths_mode &operator=( const serial_paths_mode & ) = delete;
    bool old_level;
    bool old_rolls;
};

game_trace play( const std::function<void()> &build, const int turns, const bool reference,
                 const unsigned seed, const bool serial_paths = true )
{
    const reference_mode mode( reference );
    const serial_paths_mode serial( serial_paths );
    // as determinism_test.cpp: state the harness carries between scenes
    rng_set_engine_seed( seed );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    build();
    g->set_safe_mode( SAFE_MODE_OFF );
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    rng_set_engine_seed( seed );
    game_trace tr;
    avatar &u = get_avatar();
    for( int t = 0; t < turns; ++t ) {
        // keep the avatar out of the input loop, and alive
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        // Healed avatars keep the creature that last brought them to 0 hp;
        // that monster may be gone by now (an earlier turn or scene), and a
        // later drop to 0 hp would read it (Creature::check_dead_state).
        u.clear_killer();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        // in list order: monster order is part of what must not change
        uint64_t h = 14695981039346656037ULL;
        for( monster &m : g->all_monsters() ) {
            h = mix( mix_point( h, m.pos_abs() ), m.get_hp() );
            h = m.has_dest() ? mix_point( h, m.get_dest() ) : mix( h, -2 );
            const Creature *target = m.attack_target();
            h = target != nullptr ? mix_point( h, target->pos_abs() ) : mix( h, -1 );
            h = mix_point( h, m.wander_pos );
            h = mix( mix( mix( mix( h, m.anger ), m.morale ), m.wandf ), m.get_moves() );
            h = mix( h, m.get_reachable_zone() == 0 ? 0 : 1 );
        }
        h = mix( mix( h, u.get_hp() ), static_cast<int64_t>( g->num_creatures() ) );
        tr.per_turn.push_back( h );
    }
    for( int i = 0; i < 8; ++i ) {
        tr.next_rolls.push_back( rng( 0, 1 << 30 ) );
    }
    tr.monsters = static_cast<int>( g->num_creatures() );
    return tr;
}

// serial_paths_only: compare the fast paths with same_level_first and
// danger_roll_run off (twice) against all fast paths on, instead of the
// original code against all fast paths.
void compare_games( const std::function<void()> &build, const int turns, const unsigned seed,
                    const bool serial_paths_only = false )
{
    const bool base_reference = !serial_paths_only;
    const bool base_serial = !serial_paths_only;
    // warm-up: the first scene of a process carries lazily built state
    play( build, turns, base_reference, seed, base_serial );
    const game_trace ref = play( build, turns, base_reference, seed, base_serial );
    const game_trace ref2 = play( build, turns, base_reference, seed, base_serial );
    const game_trace fast = play( build, turns, false, seed, true );
    CAPTURE( ref.monsters );
    // the scene must replay identically, or the comparison means nothing
    REQUIRE( ref.per_turn == ref2.per_turn );
    REQUIRE( ref.next_rolls == ref2.next_rolls );
    for( size_t t = 0; t < ref.per_turn.size(); ++t ) {
        CAPTURE( t );
        CHECK( ref.per_turn[t] == fast.per_turn[t] );
    }
    CHECK( ref.next_rolls == fast.next_rolls );
}

} // namespace

TEST_CASE( "monster_turns_fast_routes_match", "[monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "burning city" ) {
        rng_set_engine_seed( 31 );
        burning_scene( 6, 120, 31 );
        CHECK( compare_routes() > 50 );
    }
    SECTION( "quiet town" ) {
        rng_set_engine_seed( 32 );
        quiet_scene( 150, 32, false );
        CHECK( compare_routes() > 50 );
    }
    clear_creatures();
}

TEST_CASE( "monster_turns_fast_will_move_to_matches", "[monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    rng_set_engine_seed( 33 );
    burning_scene( 6, 120, 33 );
    // the burning city must put fields under some of the tiles checked
    CHECK( compare_will_move_to() > 0 );
    clear_creatures();
}

// Fields that block a monster type, or are impassable, aren't used by the
// base game's data; the test data mod defines one of each.
TEST_CASE( "monster_turns_fast_will_move_to_matches_with_blocking_fields",
           "[monster][perf_equivalence]" )
{
    clear_map_without_vision();
    clear_creatures();
    map &here = get_map();
    const field_type_str_id blocks( "fd_test_blocks_zombie" );
    const field_type_str_id wall( "fd_test_impassable" );
    REQUIRE( blocks.is_valid() );
    REQUIRE( wall.is_valid() );
    const tripoint_bub_ms base( 40, 40, 0 );
    const std::vector<std::string> types = { "mon_zombie", "mon_dog", "mon_feral_human_pipe",
                                             "mon_zombie_fat", "mon_chicken"
                                           };
    for( size_t i = 0; i < types.size(); ++i ) {
        spawn_test_monster( types[i], base + point( static_cast<int>( i ) * 8, 0 ) );
    }
    for( int x = -3; x < 40; ++x ) {
        for( int y = -4; y <= 4; ++y ) {
            const tripoint_bub_ms p = base + point( x, y );
            const int k = ( x * 3 + y * 5 ) % 7;
            if( k == 0 || k == 3 ) {
                here.add_field( p, blocks, 1 );
            }
            if( k == 1 || k == 3 ) {
                here.add_field( p, wall, 1 );
            }
            if( k == 2 ) {
                here.add_field( p, field_type_str_id( "fd_smoke" ), 2 );
                here.add_field( p, wall, 1 );
            }
        }
    }
    int blocked = 0;
    for( monster *m : monsters_now() ) {
        for( const tripoint_bub_ms &p : here.points_in_radius( m->pos_bub(), 6 ) ) {
            bool ref = false;
            require_will_move_to_agree( *m, p, ref );
            blocked += here.field_at( p ).field_count() != 0 && !ref;
        }
    }
    CHECK( blocked > 0 );
    clear_creatures();
}

TEST_CASE( "monster_turns_fast_same_game", "[monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "burning city" ) {
        compare_games( [] {
            burning_scene( 6, 80, 99 );
        }, 15, 99 );
    }
    SECTION( "quiet town, monsters close in" ) {
        compare_games( [] {
            quiet_scene( 150, 1234, false );
        }, 15, 1234 );
    }
    SECTION( "quiet town, avatar hidden, monsters wander" ) {
        compare_games( [] {
            quiet_scene( 150, 4321, true );
        }, 15, 4321 );
    }
    clear_creatures();
}

// tile_flags: will_move_to reading the tile's terrain and furniture once.
// A grid of terrain and furniture carrying every flag will_move_to asks about,
// checked for monsters that walk, fly, swim, dig, climb or are large; compared
// with all fast paths off, and with only tile_flags off.
TEST_CASE( "monster_turns_tile_flags_will_move_to_matches", "[monster][perf_equivalence]" )
{
    clear_map_without_vision();
    clear_creatures();
    map &here = get_map();
    const std::vector<std::string> ters = { "t_floor", "t_dirt", "t_rock_floor", "t_water_sh",
                                            "t_water_dp", "t_chainfence", "t_nl_chasm", "t_lava", "t_window_open",
                                            "t_wall", "t_moss_underground", "t_string_point_big", "t_dock", "t_bridge",
                                            "t_door_c", "t_door_o", "t_grass"
                                          };
    const std::vector<std::string> furns = { "f_null", "f_room_divider", "f_dirtmound_pile",
                                             "f_rubble", "f_bookcase", "f_chair"
                                           };
    std::vector<ter_str_id> ter_ids;
    for( const std::string &t : ters ) {
        if( ter_str_id( t ).is_valid() ) {
            ter_ids.emplace_back( t );
        }
    }
    std::vector<furn_str_id> furn_ids;
    for( const std::string &f : furns ) {
        if( furn_str_id( f ).is_valid() ) {
            furn_ids.emplace_back( f );
        }
    }
    REQUIRE( ter_ids.size() >= 12 );
    const tripoint_bub_ms base( 30, 30, 0 );
    std::vector<tripoint_bub_ms> tiles;
    for( size_t ti = 0; ti < ter_ids.size(); ++ti ) {
        for( size_t fi = 0; fi < furn_ids.size(); ++fi ) {
            const tripoint_bub_ms p = base + point( static_cast<int>( ti ), static_cast<int>( fi ) + 2 );
            here.ter_set( p, ter_ids[ti] );
            // furniture can't stand on open air (furn_set refuses it with an error), so
            // that column keeps none, as it always ended up
            if( !here.is_open_air( p ) ) {
                here.furn_set( p, furn_ids[fi] );
            }
            tiles.push_back( p );
        }
    }
    // flags that will_move_to reads must all occur on some tile
    int flagged = 0;
    for( const ter_furn_flag f : {
             ter_furn_flag::TFLAG_CLIMBABLE, ter_furn_flag::TFLAG_DEEP_WATER,
             ter_furn_flag::TFLAG_SWIMMABLE, ter_furn_flag::TFLAG_DIGGABLE,
             ter_furn_flag::TFLAG_SMALL_PASSAGE, ter_furn_flag::TFLAG_MON_AVOID_STRICT
         } ) {
        flagged += std::any_of( tiles.begin(), tiles.end(), [&]( const tripoint_bub_ms & p ) {
            return here.has_flag( f, p );
        } ) ? 1 : 0;
    }
    CHECK( flagged == 6 );
    here.build_map_cache( 0, true );
    const std::vector<std::string> types = { "mon_zombie", "mon_dog", "mon_zombie_hulk", "mon_bat",
                                             "mon_crow", "mon_fish_brown_trout", "mon_graboid", "mon_dermatik_larva",
                                             "mon_zombie_child", "mon_feral_human_pipe"
                                           };
    int compared = 0;
    int refused = 0;
    for( const std::string &t : types ) {
        if( !mtype_id( t ).is_valid() ) {
            continue;
        }
        // not spawned: will_move_to needs only the monster and its position,
        // and spawning would refuse types (fish) that can't stand on grass
        monster m{ mtype_id( t ) };
        m.spawn( base + point( 2, 0 ) );
        for( const tripoint_bub_ms &p : tiles ) {
            bool ref = false;
            require_will_move_to_agree( m, p, ref );
            ++compared;
            refused += ref ? 0 : 1;
        }
    }
    CHECK( compared > 500 );
    // some tiles must be refused and some accepted, or the test shows nothing
    CHECK( refused > 0 );
    CHECK( refused < compared );
}

TEST_CASE( "monster_turns_field_facts_match_loaded_types", "[monster][perf_equivalence]" )
{
    // the test data mod adds a field that blocks a monster type and one that
    // is impassable, so the per-type table, not the skip, is what runs here
    REQUIRE( field_type_str_id( "fd_test_blocks_zombie" ).is_valid() );
    CHECK( monster_perf::field_facts_match_data() );
}

// The two serial paths from tools/perf/PARALLEL_MONSTERS.md §5
// (CATA_NO_FAST_MONSTER=same_level_first, danger_roll_run).

// same_level_first: the "is any neighbouring square free?" answer with the
// monster's own level first equals the original order, for every monster in
// three scenes and for probes on roofs, stairs and ramps.
TEST_CASE( "monster_same_level_first_free_neighbour_matches", "[monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const reference_mode mode( false );
    int compared = 0;
    int free_count = 0;
    int blocked_count = 0;
    const auto compare_all = [&]() {
        for( monster *m : monsters_now() ) {
            const bool original = monster_perf::any_free_neighbour_for_test( *m, false );
            const bool same_level = monster_perf::any_free_neighbour_for_test( *m, true );
            CAPTURE( m->type->id.str(), m->pos_bub().to_string_writable() );
            REQUIRE( original == same_level );
            ++compared;
            ( original ? free_count : blocked_count )++;
        }
    };
    SECTION( "burning city" ) {
        burning_scene( 6, 120, 77 );
        compare_all();
    }
    SECTION( "quiet town, crowded, with roofs, stairs and ramps" ) {
        quiet_scene( 300, 2024, false );
        map &here = get_map();
        // stairs and ramps between ground and roof, and probes standing on
        // them, on the roofs and in tight corners
        const std::vector<std::string> probes = { "mon_zombie", "mon_dog", "mon_zombie_tough", "mon_chicken" };
        int k = 0;
        for( int b = 0; b < 6; ++b ) {
            const tripoint_bub_ms c( 20 + ( b % 3 ) * 30, 25 + ( b / 3 ) * 50, 0 );
            here.ter_set( c + point( 2, 2 ), ter_str_id( "t_stairs_up" ) );
            here.ter_set( c + tripoint( 2, 2, 1 ), ter_str_id( "t_stairs_down" ) );
            here.ter_set( c + point( 6, 6 ), ter_str_id( "t_ramp_up_high" ) );
            here.ter_set( c + tripoint( 6, 6, 1 ), ter_str_id( "t_ramp_up_low" ) );
            for( const tripoint &d : { tripoint( 2, 2, 0 ), tripoint( 2, 2, 1 ), tripoint( 6, 6, 0 ),
                                       tripoint( 4, 4, 1 ), tripoint( 1, 1, 0 ), tripoint( 7, 7, 1 ), tripoint( 4, -1, 0 )
                                     } ) {
                const tripoint_bub_ms p = c + d;
                if( get_creature_tracker().creature_at( p ) == nullptr ) {
                    spawn_test_monster( probes[k++ % probes.size()], p );
                }
            }
        }
        rebuild_caches();
        compare_all();
    }
    SECTION( "quiet town, avatar hidden" ) {
        quiet_scene( 150, 4321, true );
        compare_all();
    }
    CAPTURE( compared, free_count, blocked_count );
    CHECK( compared > 100 );
    CHECK( free_count > 0 );
    clear_creatures();
}

// danger_roll_run: one_in_run gives what one_in gives, roll for roll, and
// leaves the engine where one_in leaves it, with other draws in between.
TEST_CASE( "one_in_run_matches_one_in", "[rng][perf_equivalence]" )
{
    const bool old_fast = rng_perf::fast;
    for( const bool fast : { true, false } ) {
        rng_perf::fast = fast;
        for( const int chance : { 1, 2, 3, 7, 20, 100, 1000000 } ) {
            for( const unsigned seed : { 1U, 7U, 4242U, 2147483646U } ) {
                CAPTURE( fast, chance, seed );
                rng_set_engine_seed( seed );
                std::vector<int> expected;
                for( int i = 0; i < 3000; ++i ) {
                    expected.push_back( one_in( chance ) ? 1 : 0 );
                    if( i % 97 == 0 ) {
                        expected.push_back( rng( -50, 50 ) + 1000 );
                    }
                }
                const rng_state_snapshot expected_end = rng_snapshot_state();
                rng_set_engine_seed( seed );
                std::vector<int> got;
                one_in_run run( chance );
                for( int i = 0; i < 3000; ++i ) {
                    got.push_back( run.roll() ? 1 : 0 );
                    if( i % 97 == 0 ) {
                        got.push_back( rng( -50, 50 ) + 1000 );
                    }
                }
                CHECK( got == expected );
                CHECK( rng_snapshot_state() == expected_end );
            }
        }
    }
    rng_perf::fast = old_fast;
}

// Both serial paths on against both off (the other fast paths on in both),
// over 60 turns of the three monster scenes: every monster's state after every
// turn and the next random numbers must match.
TEST_CASE( "monster_serial_paths_same_game", "[monster][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    SECTION( "burning city" ) {
        compare_games( [] {
            burning_scene( 6, 80, 99 );
        }, 60, 99, true );
    }
    SECTION( "quiet town, monsters close in" ) {
        compare_games( [] {
            quiet_scene( 150, 1234, false );
        }, 60, 1234, true );
    }
    SECTION( "quiet town, avatar hidden, monsters wander" ) {
        compare_games( [] {
            quiet_scene( 150, 4321, true );
        }, 60, 4321, true );
    }
    clear_creatures();
}
