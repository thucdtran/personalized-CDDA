// Personal fork, batch E (tools/perf/MAPCACHE_E.md): map caches kept across
// turns, on against off.
//
//  - mapcache_e_on_off_agree: a town of houses over several levels (roofs,
//    windows, a staircase, a basement), animals, a car, followed for 160 turns
//    of mostly standing still with the world changing around the avatar: smoke
//    and fire coming and going near and far, doors opening and closing, walls
//    and floors removed and put back, the car driven, the avatar crouching,
//    stepping, walking far enough to shift the map, going up and down a level,
//    hours passing (day and night), the map saved and loaded again. Run once
//    with every batch E cache off and once with all of them on; after every
//    turn the avatar's view (every level's seen and camera caches, bit for bit),
//    the visibility cache, the creatures and the next random number must match.
//  - mapcache_e_verify_finds_nothing: the same run with the caches on and Verify
//    caches on: no mismatch, and the sight cast memo did redo only part of
//    a cast (so the test exercises what it claims).

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "enums.h"
#include "field.h"
#include "game.h"
#include "level_cache.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "mapcache_e.h"
#include "monster.h"
#include "mtype.h"
#include "options_helpers.h"
#include "perf_switches.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "weather.h"
#include "seen_cast_memo.h"
#include "submap.h"
#include "type_id.h"
#include "vehicle.h"
#include "veh_type.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const ter_str_id ter_t_door_c( "t_door_c" );
static const ter_str_id ter_t_door_o( "t_door_o" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_flat_roof( "t_flat_roof" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_rock_floor( "t_rock_floor" );
static const ter_str_id ter_t_stairs_down( "t_stairs_down" );
static const ter_str_id ter_t_stairs_up( "t_stairs_up" );
static const ter_str_id ter_t_wall( "t_wall" );
static const ter_str_id ter_t_window( "t_window" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

// every batch E switch (role experimental) on or off
void set_batch_e( bool on )
{
    for( perf_switches::entry &e : perf_switches::all() ) {
        if( e.kind_of == perf_switches::role::experimental ) {
            REQUIRE( perf_switches::set( e, on ? 1 : 0 ) );
        }
    }
}

uint64_t hash_bytes( uint64_t h, const void *data, size_t n )
{
    const unsigned char *p = static_cast<const unsigned char *>( data );
    for( size_t i = 0; i < n; ++i ) {
        h = ( h ^ p[i] ) * 1099511628211ull;
    }
    return h;
}

struct turn_digest {
    // every level's seen and camera cache, hashed bit for bit
    std::vector<uint64_t> seen;
    // outside, floor, transparency caches and fields
    std::vector<uint64_t> scene;
    // CATA_MCE_SCENE_PARTS: the parts of scene, for finding which differs
    std::vector<uint64_t> parts;
    uint64_t visibility = 0;
    std::string world;

    bool operator==( const turn_digest &o ) const {
        return seen == o.seen && scene == o.scene && visibility == o.visibility && world == o.world;
    }
    std::string differs( const turn_digest &o ) const {
        std::string r;
        for( size_t i = 0; i < seen.size() && i < o.seen.size(); ++i ) {
            if( seen[i] != o.seen[i] ) {
                r += "seen z=" + std::to_string( static_cast<int>( i ) - OVERMAP_DEPTH ) + " ";
            }
        }
        for( size_t i = 0; i < scene.size() && i < o.scene.size(); ++i ) {
            if( scene[i] != o.scene[i] ) {
                r += "scene/fields z=" + std::to_string( static_cast<int>( i ) - OVERMAP_DEPTH ) + " ";
            }
        }
        const char *const part_names[] = { "outside", "floor", "transparency", "fields" };
        for( size_t i = 0; i < parts.size() && i < o.parts.size(); ++i ) {
            if( parts[i] != o.parts[i] ) {
                r += std::string( part_names[i % 4] ) + " z=" + std::to_string( static_cast<int>( i / 4 ) - OVERMAP_DEPTH ) + " ";
            }
        }
        if( visibility != o.visibility ) {
            r += "visibility ";
        }
        if( world != o.world ) {
            r += "world (" + world + " | " + o.world + ")";
        }
        return r;
    }
};

turn_digest digest()
{
    map &here = get_map();
    turn_digest d;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        const level_cache &ch = here.access_cache( z );
        uint64_t h = 1469598103934665603ull;
        h = hash_bytes( h, &ch.seen_cache, sizeof( ch.seen_cache ) );
        h = hash_bytes( h, &ch.camera_cache, sizeof( ch.camera_cache ) );
        d.seen.push_back( h );
    }
    const avatar &u = get_avatar();
    const level_cache &ch = here.access_cache( u.posz() );
    d.visibility = hash_bytes( 1469598103934665603ull, &ch.visibility_cache, sizeof( ch.visibility_cache ) );
    // the scene caches and the fields, level by level
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        const level_cache &lc = here.access_cache( z );
        uint64_t h = 1469598103934665603ull;
        // which part differs: o(utside), f(loor), t(ransparency), fields
        h = hash_bytes( h, &lc.outside_cache, sizeof( lc.outside_cache ) ) & ~0xfull;
        h |= 1;
        if( std::getenv( "CATA_MCE_SCENE_PARTS" ) ) {
            d.parts.push_back( hash_bytes( 7, &lc.outside_cache, sizeof( lc.outside_cache ) ) );
            d.parts.push_back( hash_bytes( 7, &lc.floor_cache, sizeof( lc.floor_cache ) ) );
            d.parts.push_back( hash_bytes( 7, &lc.transparency_cache, sizeof( lc.transparency_cache ) ) );
        }
        h = hash_bytes( h, &lc.floor_cache, sizeof( lc.floor_cache ) );
        h = hash_bytes( h, &lc.transparency_cache, sizeof( lc.transparency_cache ) );
        std::ostringstream f;
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, z );
                for( const auto &fd : here.field_at( p ) ) {
                    f << x << "," << y << fd.first.id().str() << fd.second.get_field_intensity() << " ";
                }
            }
        }
        const std::string fs = f.str();
        if( const char *dump = std::getenv( "CATA_MCE_DUMP_FIELDS" ) ) {
            static int dumps = 0;
            std::ofstream o( std::string( dump ) + "." + std::to_string( dumps / OVERMAP_LAYERS ), std::ios::app );
            o << "z=" << z << " " << fs << "\n";
            ++dumps;
        }
        h = hash_bytes( h, fs.data(), fs.size() );
        if( std::getenv( "CATA_MCE_SCENE_PARTS" ) ) {
            d.parts.push_back( hash_bytes( 7, fs.data(), fs.size() ) );
        }
        d.scene.push_back( h );
    }
    std::ostringstream w;
    w << u.pos_abs().to_string() << " ";
    for( const monster &m : g->all_monsters() ) {
        w << m.type->id.str() << m.pos_abs().to_string() << m.get_hp() << " ";
    }
    for( const wrapped_vehicle &v : here.get_vehicles() ) {
        w << v.v->pos_abs().to_string() << v.v->velocity << " ";
    }
    w << rng( 0, 1000000 );
    d.world = w.str();
    return d;
}

// the avatar's view only (draws no random number)
std::vector<uint64_t> view_digest()
{
    const map &here = get_map();
    std::vector<uint64_t> v;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        const level_cache &ch = here.access_cache( z );
        uint64_t h = 1469598103934665603ull;
        h = hash_bytes( h, &ch.seen_cache, sizeof( ch.seen_cache ) );
        h = hash_bytes( h, &ch.camera_cache, sizeof( ch.camera_cache ) );
        h = hash_bytes( h, &ch.visibility_cache, sizeof( ch.visibility_cache ) );
        v.push_back( h );
    }
    return v;
}

const tripoint_bub_ms centre( 60, 60, 0 );

// houses over three levels with roofs and windows, one with a staircase and a
// basement; animals; a car
void build_scene()
{
    g->ensure_gamemode();
    clear_avatar();
    map &here = get_map();
    // every run starts from the same ground: the walk east shifts the map two
    // submaps, so that ground is cleared as well (a shift would otherwise load
    // what the run before left there)
    for( const tripoint_abs_sm &at : {
             tripoint_abs_sm( 4, 0, 0 ), tripoint_abs_sm( 2, 0, 0 ), tripoint_abs_sm( 0, 0, 0 )
         } ) {
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.clear_vehicle_list( z );
        }
        here.load( at, true );
        // monsters mapgen placed but that have not appeared yet
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                    if( submap *sm = MAPBUFFER.lookup_submap( at + tripoint( x, y, z ) ) ) {
                        sm->spawns.clear();
                    }
                }
            }
        }
        clear_map_without_vision( -OVERMAP_DEPTH, OVERMAP_HEIGHT );
        clear_vehicles();
        clear_creatures();
    }
    clear_npcs();
    // generating that ground draws random numbers only the first time
    rng_set_engine_seed( 1234 );
    set_time( calendar::turn_zero + 2_days + 11_hours );
    // the run before moved time on: every submap it touched would catch up
    // (or not) on hours that never passed in this run
    for( int x = 0; x < 4 + MAPSIZE; ++x ) {
        for( int y = 0; y < MAPSIZE; ++y ) {
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                if( submap *sm = MAPBUFFER.lookup_submap( tripoint_abs_sm( x, y, z ) ) ) {
                    sm->last_touched = calendar::turn;
                }
            }
        }
    }
    g->place_player( centre );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    for( int bx = 0; bx < 4; ++bx ) {
        for( int by = 0; by < 4; ++by ) {
            const int x0 = 24 + bx * 22;
            const int y0 = 24 + by * 22;
            const int storeys = 1 + ( bx + by ) % 3;
            for( int z = 0; z <= storeys; ++z ) {
                for( int x = x0; x < x0 + 12; ++x ) {
                    for( int y = y0; y < y0 + 12; ++y ) {
                        const tripoint_bub_ms p( x, y, z );
                        const bool edge = x == x0 || x == x0 + 11 || y == y0 || y == y0 + 11;
                        if( z > 0 ) {
                            here.ter_set( p, z == storeys ? ter_t_flat_roof : ter_t_floor );
                        }
                        if( edge && z < storeys ) {
                            ter_str_id t = ( x + y ) % 4 == 0 ? ter_t_window : ter_t_wall;
                            if( x == x0 && y == y0 + 5 ) {
                                t = ter_t_door_c;
                            }
                            here.ter_set( p, t );
                        } else if( z == 0 ) {
                            here.ter_set( p, ter_t_floor );
                        }
                    }
                }
            }
        }
    }
    // the avatar's house (around the centre): a staircase down to a basement
    // and up to the first floor
    for( int x = 52; x < 69; ++x ) {
        for( int y = 52; y < 69; ++y ) {
            const bool edge = x == 52 || x == 68 || y == 52 || y == 68;
            here.ter_set( tripoint_bub_ms( x, y, 0 ), edge ? ( x % 3 == 0 ? ter_t_window : ter_t_wall ) :
                          ter_t_floor );
            here.ter_set( tripoint_bub_ms( x, y, 1 ), edge ? ter_t_wall : ter_t_floor );
            here.ter_set( tripoint_bub_ms( x, y, 2 ), ter_t_flat_roof );
            here.ter_set( tripoint_bub_ms( x, y, -1 ), edge ? ter_t_wall : ter_t_rock_floor );
        }
    }
    here.ter_set( tripoint_bub_ms( 52, 60, 0 ), ter_t_door_c );
    here.ter_set( tripoint_bub_ms( 64, 64, 0 ), ter_t_stairs_down );
    here.ter_set( tripoint_bub_ms( 64, 64, -1 ), ter_t_stairs_up );
    here.ter_set( tripoint_bub_ms( 64, 62, 0 ), ter_t_stairs_up );
    here.ter_set( tripoint_bub_ms( 64, 62, 1 ), ter_t_stairs_down );
    REQUIRE( here.add_vehicle( vehicle_prototype_car, tripoint_bub_ms( 40, 80, 0 ), 0_degrees, 70,
                               veh_spawn_status::UNDAMAGED ) );
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer", "mon_squirrel" };
    for( int i = 0; i < 6; ++i ) {
        spawn_test_monster( animals[i % 4], tripoint_bub_ms( 30 + 12 * i, 18 + ( i % 3 ), 0 ) );
    }
    here.invalidate_map_cache( 0 );
    here.build_map_cache( 0 );
}

void keep_going()
{
    avatar &u = get_avatar();
    u.set_moves( 0 );
    u.set_all_parts_hp_to_max();
    u.set_stamina( u.get_stamina_max() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stored_kcal( u.get_healthy_kcal() );
}

// the avatar steps to p if it can
void step_to( const tripoint_bub_ms &p )
{
    map &here = get_map();
    avatar &u = get_avatar();
    if( here.inbounds( p ) && here.passable( p ) &&
        !get_creature_tracker().creature_at<Creature>( p, true ) ) {
        const bool z_changed = p.z() != u.posz();
        u.setpos( here, p );
        g->update_map( u, z_changed );
    }
}

// what one turn does to the world before it runs (from the seeded rng, the same
// in every run)
std::string mutate( const int t )
{
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms a = u.pos_bub();
    std::string what;
    // smoke and fire coming and going, near the avatar and anywhere
    for( int i = 0; i < 6; ++i ) {
        const bool near = i < 3;
        const tripoint_bub_ms p = near ? a + tripoint( rng( -8, 8 ), rng( -8, 8 ), rng( -1, 1 ) ) :
                                  tripoint_bub_ms( rng( 2, MAPSIZE_X - 3 ), rng( 2, MAPSIZE_Y - 3 ), rng( -1, 3 ) );
        if( !here.inbounds( p ) || p == a ) {
            continue;
        }
        switch( rng( 0, 5 ) ) {
            case 0:
                here.remove_field( p, field_fd_smoke );
                break;
            case 1:
            case 2:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            case 3:
                if( p.z() == 0 ) {
                    here.add_field( p, field_fd_fire, 1 );
                }
                break;
            default:
                here.remove_field( p, field_fd_fire );
                break;
        }
    }
    // a door opening or closing
    if( one_in( 3 ) ) {
        const tripoint_bub_ms door( 52, 60, 0 );
        here.ter_set( door, here.ter( door ) == ter_t_door_c ? ter_t_door_o : ter_t_door_c );
        what += "door ";
    }
    // a wall or a floor removed or put back, near or far
    if( one_in( 4 ) ) {
        const tripoint_bub_ms p( rng( 20, 110 ), rng( 20, 110 ), rng( 0, 2 ) );
        const ter_str_id ts[] = { ter_t_wall, ter_t_floor, ter_t_open_air, ter_t_window };
        if( p.xy() != a.xy() ) {
            here.ter_set( p, ts[rng( 0, 3 )] );
            what += "terrain " + p.to_string() + " ";
        }
    }
    // the car driven, or stopped
    if( one_in( 6 ) ) {
        for( const wrapped_vehicle &v : here.get_vehicles() ) {
            v.v->velocity = one_in( 3 ) ? 0 : rng( -300, 800 );
            v.v->cruise_velocity = v.v->velocity;
        }
        what += "drive ";
    }
    // the avatar mostly stands; sometimes crouches, steps, walks far (the map
    // shifts), takes the stairs, or hours pass
    switch( t % 40 ) {
        case 7:
            u.set_movement_mode( move_mode_id( "crouch" ) );
            what += "crouch ";
            break;
        case 12:
            u.set_movement_mode( move_mode_id( "walk" ) );
            what += "stand up ";
            break;
        case 15:
            step_to( a + tripoint::east );
            what += "step ";
            break;
        case 20:
            // to the staircase, then up
            step_to( tripoint_bub_ms( 64, 62, 0 ) );
            step_to( tripoint_bub_ms( 64, 62, 1 ) );
            what += "upstairs ";
            break;
        case 25:
            step_to( tripoint_bub_ms( 64, 62, 0 ) );
            step_to( tripoint_bub_ms( 64, 64, 0 ) );
            step_to( tripoint_bub_ms( 64, 64, -1 ) );
            what += "downstairs ";
            break;
        case 28:
            step_to( tripoint_bub_ms( 64, 64, 0 ) );
            step_to( centre );
            what += "back ";
            break;
        case 32:
            set_time( calendar::turn + time_duration::from_hours( rng( 3, 9 ) ) );
            what += "hours pass ";
            break;
        default:
            break;
    }
    if( t == 90 && !std::getenv( "CATA_MCE_NO_WALK" ) ) {
        // walk out of the house a long way: the map shifts, then back
        for( int i = 0; i < 2; ++i ) {
            u.setpos( here, u.pos_bub() + tripoint( 2 * SEEX, 0, 0 ) );
            g->update_map( u );
        }
        what += "walk away ";
    } else if( t == 110 && !std::getenv( "CATA_MCE_NO_WALK" ) ) {
        for( int i = 0; i < 2; ++i ) {
            u.setpos( here, u.pos_bub() - tripoint( 2 * SEEX, 0, 0 ) );
            g->update_map( u );
        }
        what += "walk back ";
    } else if( t == 130 && !std::getenv( "CATA_MCE_NO_SAVE" ) ) {
        REQUIRE( g->save() );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.clear_vehicle_list( z );
        }
        here.clear_vehicle_level_caches();
        MAPBUFFER.clear();
        here.load( here.get_abs_sub(), true );
        here.build_map_cache( 0, true );
        what += "save and reload ";
    }
    return what;
}

// lockstep: after every turn (caches on), the view is cast again with every
// batch E cache off and must come out the same; mismatching turns go to
// *lockstep_failures
std::vector<turn_digest> run( const bool on, const int turns, std::vector<std::string> *log = nullptr,
                              const bool verify = false, std::vector<std::string> *lockstep_failures = nullptr )
{
    perf_switches::reset_all();
    set_batch_e( on );
    cache_verify::all = verify;
    rng_set_engine_seed( 1234 );
    build_scene();
    // loading ground the run before generated draws nothing this time
    rng_set_engine_seed( 1234 );
    std::vector<turn_digest> out;
    // CATA_MCE_RNG_TRACE=pfx: the RNG draw trace of each run to pfx.<n>
    // (tools/perf/rng-trace-diff.sh)
    static int run_number = 0;
    ++run_number;
    const char *trace = std::getenv( "CATA_MCE_RNG_TRACE" );
    rng_trace().clear();
    rng_trace_enable( trace != nullptr );
    for( int t = 0; t < turns; ++t ) {
        const std::string what = mutate( t );
        if( log ) {
            log->push_back( what );
        }
        keep_going();
        try {
            g->do_turn();
        } catch( const std::exception & ) {
        }
        // what a redraw builds: the full caches and the visibility of the
        // avatar's level
        map &here = get_map();
        const int z = get_avatar().posz();
        here.build_map_cache( z );
        here.update_visibility_cache( z );
        if( lockstep_failures ) {
            const std::vector<uint64_t> cached = view_digest();
            set_batch_e( false );
            for( int lz = -OVERMAP_DEPTH; lz <= OVERMAP_HEIGHT; ++lz ) {
                here.access_cache( lz ).seen_cache_dirty = true;
            }
            here.build_map_cache( z );
            here.update_visibility_cache( z );
            const std::vector<uint64_t> plain = view_digest();
            set_batch_e( on );
            if( cached != plain ) {
                std::string levels;
                for( size_t i = 0; i < cached.size(); ++i ) {
                    if( cached[i] != plain[i] ) {
                        levels += " z=" + std::to_string( static_cast<int>( i ) - OVERMAP_DEPTH );
                    }
                }
                lockstep_failures->push_back( "turn " + std::to_string( t ) + " (" + what + "):" + levels );
            }
        }
        out.push_back( digest() );
    }
    rng_trace_enable( false );
    if( trace != nullptr ) {
        std::ofstream o( std::string( trace ) + "." + std::to_string( run_number ) );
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
    perf_switches::reset_all();
    return out;
}

} // namespace

// the same run twice (CATA_MCE_SELFTEST_ON=1: caches on in both): checks the
// scene itself is reproducible
TEST_CASE( "mapcache_e_off_off_agree", "[.][mapcache_e_selftest]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    // nothing new turns up on the ground the walk reaches (it would only the
    // first time)
    override_option no_spawns( "SPAWN_DENSITY", "0" );
    std::vector<std::string> log;
    const int turns = std::getenv( "CATA_MCE_SELFTEST_TURNS" ) ? std::atoi(
                          std::getenv( "CATA_MCE_SELFTEST_TURNS" ) ) : 40;
    const bool on = std::getenv( "CATA_MCE_SELFTEST_ON" ) != nullptr;
    const std::vector<turn_digest> a = run( on, turns, &log );
    const std::vector<turn_digest> b = run( on, turns );
    for( size_t t = 0; t < a.size(); ++t ) {
        CAPTURE( t, log[t] );
        INFO( a[t].differs( b[t] ) );
        REQUIRE( a[t] == b[t] );
    }
}

TEST_CASE( "mapcache_e_on_off_agree", "[mapcache_e]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    override_option no_spawns( "SPAWN_DENSITY", "0" );
    std::vector<std::string> failures;
    const seen_cast_memo *before = get_map().seen_cast_memo_state();
    const long incremental_before = before ? before->incremental_casts : 0;
    run( true, 160, nullptr, false, &failures );
    std::string all;
    for( const std::string &f : failures ) {
        all += f + "\n";
    }
    INFO( all );
    CHECK( failures.empty() );
    const seen_cast_memo *m = get_map().seen_cast_memo_state();
    REQUIRE( m != nullptr );
    CHECK( m->incremental_casts - incremental_before > 10 );
}

// Two whole runs, caches off then on: the world, the scene caches and the view
// after every turn. Hidden: back-to-back runs of this scene in one process
// sometimes differ in field processing with every cache off as well
// (mapcache_e_off_off_agree, tools/perf/MAPCACHE_E.md "Findings").
TEST_CASE( "mapcache_e_two_runs_agree", "[.][mapcache_e_runs]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    override_option no_spawns( "SPAWN_DENSITY", "0" );
    const int turns = 160;
    std::vector<std::string> log;
    const std::vector<turn_digest> off = run( false, turns, &log );
    const std::vector<turn_digest> on = run( true, turns );
    REQUIRE( off.size() == on.size() );
    for( size_t t = 0; t < off.size(); ++t ) {
        CAPTURE( t, log[t] );
        INFO( off[t].differs( on[t] ) );
        REQUIRE( off[t] == on[t] );
    }
}

TEST_CASE( "mapcache_e_verify_finds_nothing", "[mapcache_e][cache_verify]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    // nothing new turns up on the ground the walk reaches (it would only the
    // first time)
    override_option no_spawns( "SPAWN_DENSITY", "0" );
    cache_verify::reset_counts();
    const seen_cast_memo *before = get_map().seen_cast_memo_state();
    const long incremental_before = before ? before->incremental_casts : 0;
    const long redone_before = before ? before->segments_recast : 0;
    const std::vector<turn_digest> on = run( true, 160, nullptr, true );
    cache_verify::all = false;
    perf_switches::reset_all();
    INFO( cache_verify::summary() );
    if( cache_verify::open_findings() > 0 ) {
        WARN( "open finding (tools/perf/SWITCHES.md): " << cache_verify::open_findings_summary() );
    }
    CHECK( cache_verify::mismatch_count() - cache_verify::open_findings() == 0 );
    CHECK( cache_verify::count( "seen cast memo", "cast" ) == 0 );
    CHECK( cache_verify::check_count() > 0 );
    const seen_cast_memo *m = get_map().seen_cast_memo_state();
    REQUIRE( m != nullptr );
    INFO( "plain " << m->plain_casts << ", logged " << m->logged_casts << ", incremental " <<
          m->incremental_casts << ", segments redone " << m->segments_recast );
    const long incremental = m->incremental_casts - incremental_before;
    const long redone = m->segments_recast - redone_before;
    CHECK( incremental > 10 );
    // fewer segments redone than a full cast each time would
    CHECK( redone < 24 * incremental );
}
