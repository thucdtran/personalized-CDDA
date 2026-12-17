// Per-turn cost of vehicles. Hidden scenes ("[.]"); run explicitly:
//   ./tests/cata_test "perf_vehicle_scenes"
// Env:
//   CATA_PERF_VEH_SCENES=none,parked,drive_empty,drive,big,big_drive
//   CATA_PERF_VEH_TURNS=60      timed turns per scene (after 5 warm-up turns)
//   CATA_PERF_VEH_PARKED=50     parked vehicles in the town scenes (up to ~170)
//   CATA_PERF_VERBOSE=1         print the full cata_timer tree per scene
//
// The scene is a small town on a cleared map: walled houses on both sides of
// an east-west road, parked vehicles of mixed types along the kerbs and in
// driveways. "drive" scenes add a car (or a semi truck) cruising east along the
// road with no driver (IN_CONTROL_OVERRIDE, as vehicle_efficiency_test does);
// when it nears the east edge it is put back west between turns, outside the
// timed region. The avatar stands still north of the road, so the map never
// shifts (map shifting is out of scope here). Turns run through
// game::do_turn().
//
// "[vehicle][perf_equivalence]" tests (not hidden) run the same scenes with each
// fast path on and off and compare per-turn digests of every vehicle (position,
// facing, velocity, parts, fuel, cargo), the map under them and the RNG state.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <numeric>
#include <ostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "options_helpers.h"
#include "perf.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vehicle_perf.h"
#include "vpart_position.h"
#include "weather.h"

static const ter_str_id ter_t_dirt( "t_dirt" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_pavement( "t_pavement" );
static const ter_str_id ter_t_wall( "t_wall" );

static const vproto_id vehicle_prototype_bicycle( "bicycle" );
static const vproto_id vehicle_prototype_car( "car" );
static const vproto_id vehicle_prototype_cube_van( "cube_van" );
static const vproto_id vehicle_prototype_motorcycle( "motorcycle" );
static const vproto_id vehicle_prototype_pickup( "pickup" );
static const vproto_id vehicle_prototype_rv( "rv" );
static const vproto_id vehicle_prototype_schoolbus( "schoolbus" );
static const vproto_id vehicle_prototype_semi_truck( "semi_truck" );
static const vproto_id vehicle_prototype_suv( "suv" );

namespace
{

int int_env( const char *name, int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : fallback;
}

std::vector<std::string> scenes_from_env( const std::string &fallback )
{
    const char *v = std::getenv( "CATA_PERF_VEH_SCENES" );
    std::stringstream ss( v ? v : fallback );
    std::vector<std::string> out;
    std::string tok;
    while( std::getline( ss, tok, ',' ) ) {
        if( !tok.empty() ) {
            out.push_back( tok );
        }
    }
    return out;
}

// the avatar stands at the map centre (60,60): placing it anywhere else
// recentres the map, so each scene would start at a different place
constexpr int road_y = 80;
constexpr int road_x0 = 12;
constexpr int road_x1 = 156;
// where a driving vehicle starts, and where it is put back
constexpr int drive_start_x = 20;
constexpr int drive_wrap_x = 130;

struct vehicle_scene {
    std::string name;
    // the driving vehicle, if any
    vehicle *driver = nullptr;
    int vehicles = 0;
    int parts = 0;
};

vehicle *place( const vproto_id &id, const tripoint_bub_ms &p, units::angle dir )
{
    return get_map().add_vehicle( id, p, dir, 30, veh_spawn_status::DEFAULT_LIGHT_DMG );
}

// A town: pavement road, two rows of walled houses, parked vehicles.
vehicle_scene build_vehicle_scene( const std::string &name, unsigned int seed, bool trace )
{
    rng_set_engine_seed( seed );
    rng_trace().clear();
    rng_trace_enable( trace );
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 2 );
    clear_vehicles();
    // a fixed date: set_time_to_day() keeps the day it finds, so each scene
    // would start later in the year (weather, solar charging)
    set_time( calendar::turn_zero + 1_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    g->new_game = false;
    // process state the game resets in game::setup(): sounds (data
    // verification at startup leaves some queued) and scent
    sounds::reset_sounds();
    get_scent().reset();
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();

    map &here = get_map();
    vehicle_scene sc;
    sc.name = name;
    if( name == "none" || name == "parked" || name == "drive" ) {
        // road
        for( int x = road_x0; x < road_x1; ++x ) {
            for( int y = road_y - 3; y <= road_y + 3; ++y ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_pavement );
            }
        }
        // houses: 9x7 walled boxes, door gap on the road side
        for( int hx = road_x0 + 2; hx + 9 < road_x1; hx += 14 ) {
            for( const int hy : {
                     road_y - 16, road_y + 9
                 } ) {
                for( int x = hx; x < hx + 9; ++x ) {
                    for( int y = hy; y < hy + 7; ++y ) {
                        const bool edge = x == hx || x == hx + 8 || y == hy || y == hy + 6;
                        const bool door = x == hx + 4 && ( hy < road_y ? y == hy + 6 : y == hy );
                        here.ter_set( tripoint_bub_ms( x, y, 0 ), edge && !door ? ter_t_wall : ter_t_floor );
                    }
                }
            }
        }
    }
    if( name == "parked" || name == "drive" ) {
        const vproto_id kinds[] = { vehicle_prototype_car, vehicle_prototype_suv, vehicle_prototype_pickup,
                                    vehicle_prototype_motorcycle, vehicle_prototype_bicycle,
                                    vehicle_prototype_cube_van, vehicle_prototype_car
                                  };
        const int want = int_env( "CATA_PERF_VEH_PARKED", 50 );
        int n = 0;
        // kerbside, both sides of the road, then driveways between houses
        std::vector<std::pair<tripoint_bub_ms, units::angle>> spots;
        for( int x = road_x0 + 4; x + 6 < road_x1; x += 7 ) {
            spots.emplace_back( tripoint_bub_ms( x, road_y - 6, 0 ), 0_degrees );
            spots.emplace_back( tripoint_bub_ms( x, road_y + 6, 0 ), 180_degrees );
        }
        for( int x = road_x0 + 12; x + 6 < road_x1; x += 14 ) {
            spots.emplace_back( tripoint_bub_ms( x, road_y - 20, 0 ), 90_degrees );
            spots.emplace_back( tripoint_bub_ms( x, road_y + 20, 0 ), 270_degrees );
        }
        // further rows on open ground, for scaling runs past ~60 vehicles
        for( const int dy : {
                 30, 38, 46
             } ) {
            if( road_y + dy + 3 >= MAPSIZE_X || road_y - dy == 60 ) {
                continue;
            }
            for( int x = road_x0 + 4; x + 6 < road_x1; x += 7 ) {
                spots.emplace_back( tripoint_bub_ms( x, road_y - dy, 0 ), 0_degrees );
                spots.emplace_back( tripoint_bub_ms( x, road_y + dy, 0 ), 180_degrees );
            }
        }
        for( const auto &[p, dir] : spots ) {
            if( n >= want ) {
                break;
            }
            if( place( kinds[n % 7], p, dir ) ) {
                ++n;
            }
        }
    }
    if( name == "big" || name == "big_drive" ) {
        for( int x = road_x0; x < road_x1; ++x ) {
            for( int y = road_y - 4; y <= road_y + 4; ++y ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_pavement );
            }
        }
        place( vehicle_prototype_rv, tripoint_bub_ms( 40, road_y - 14, 0 ), 0_degrees );
        place( vehicle_prototype_schoolbus, tripoint_bub_ms( 80, road_y - 14, 0 ), 0_degrees );
        if( name == "big" ) {
            place( vehicle_prototype_semi_truck, tripoint_bub_ms( 60, road_y + 14, 0 ), 0_degrees );
        }
    }
    if( name == "drive" || name == "drive_empty" || name == "big_drive" ) {
        if( name == "drive_empty" ) {
            for( int x = road_x0; x < road_x1; ++x ) {
                here.ter_set( tripoint_bub_ms( x, road_y, 0 ), ter_t_dirt );
            }
        }
        const vproto_id id = name == "big_drive" ? vehicle_prototype_semi_truck : vehicle_prototype_car;
        vehicle *veh = get_map().add_vehicle( id, tripoint_bub_ms( drive_start_x, road_y, 0 ), 0_degrees,
                                              100, veh_spawn_status::UNDAMAGED );
        REQUIRE( veh != nullptr );
        veh->tags.insert( "IN_CONTROL_OVERRIDE" );
        veh->engine_on = true;
        const int v = std::min( 40 * 100, veh->safe_ground_velocity( here, false ) );
        veh->cruise_velocity = v;
        veh->velocity = v;
        sc.driver = veh;
    }
    for( const wrapped_vehicle &w : here.get_vehicles() ) {
        ++sc.vehicles;
        sc.parts += static_cast<int>( w.v->part_count() );
    }
    here.build_map_cache( 0, true );
    rng_set_engine_seed( seed );
    return sc;
}

// Put a driving vehicle back west when it nears the east edge. Between turns.
void wrap_driver( vehicle_scene &sc )
{
    if( sc.driver == nullptr ) {
        return;
    }
    map &here = get_map();
    const tripoint_bub_ms p = sc.driver->pos_bub( here );
    if( p.x() >= drive_wrap_x ) {
        here.displace_vehicle( *sc.driver, tripoint_rel_ms( drive_start_x - p.x(), road_y - p.y(), 0 ) );
    }
}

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

// Every vehicle (stable order), its parts, fuel and cargo, the tiles it covers
// and the next RNG value.
uint64_t vehicle_world_digest( std::ostream *detail = nullptr )
{
    map &here = get_map();
    std::vector<vehicle *> vehs;
    for( const wrapped_vehicle &w : here.get_vehicles() ) {
        vehs.push_back( w.v );
    }
    // bubble positions: the scene is rebuilt at the same place in the bubble
    std::sort( vehs.begin(), vehs.end(), [&here]( const vehicle * a, const vehicle * b ) {
        return std::make_tuple( a->pos_bub( here ), a->name ) < std::make_tuple( b->pos_bub( here ),
                b->name );
    } );
    fnv f;
    {
        cata_default_random_engine copy = rng_get_engine();
        f.mix( copy() );
    }
    for( vehicle *v : vehs ) {
        const tripoint_bub_ms p = v->pos_bub( here );
        f.mix( static_cast<uint64_t>( p.x() * 1000003LL + p.y() * 1009 + p.z() ) );
        f.mix( v->name );
        f.mix( static_cast<uint64_t>( std::lround( to_degrees( v->face.dir() ) * 1000 ) ) );
        f.mix( static_cast<uint64_t>( std::lround( to_degrees( v->turn_dir ) * 1000 ) ) );
        f.mix( static_cast<uint64_t>( v->velocity ) );
        f.mix( static_cast<uint64_t>( v->cruise_velocity ) );
        f.mix( static_cast<uint64_t>( std::lround( v->of_turn * 1e6 ) ) );
        f.mix( static_cast<uint64_t>( std::lround( v->of_turn_carry * 1e6 ) ) );
        f.mix( static_cast<uint64_t>( v->engine_on ) );
        f.mix( static_cast<uint64_t>( v->skidding ) );
        f.mix( static_cast<uint64_t>( v->part_count() ) );
        if( detail ) {
            *detail << "V " << v->name << " " << p.to_string() << " vel " << v->velocity << " of_turn " <<
                    v->of_turn << " engine " << v->engine_on << " parts " << v->part_count() << "\n";
        }
        for( const vpart_reference &vp : v->get_all_parts() ) {
            const vehicle_part &pt = vp.part();
            f.mix( pt.info().id.str() );
            f.mix( static_cast<uint64_t>( pt.mount.x() * 1000 + pt.mount.y() ) );
            f.mix( static_cast<uint64_t>( pt.damage() ) );
            f.mix( static_cast<uint64_t>( pt.ammo_remaining() ) );
            f.mix( static_cast<uint64_t>( pt.enabled ) );
            f.mix( static_cast<uint64_t>( pt.is_broken() ) );
            if( detail ) {
                *detail << "  P " << pt.info().id.str() << " " << pt.mount.to_string();
                *detail << " dmg " << pt.damage() << " ammo " << pt.ammo_remaining();
                *detail << " en " << pt.enabled << "\n";
            }
            if( pt.info().has_flag( VPFLAG_CARGO ) ) {
                for( const item &it : v->get_items( pt ) ) {
                    f.mix( it.typeId().str() );
                    f.mix( static_cast<uint64_t>( it.charges ) );
                }
            }
        }
        for( const tripoint_abs_ms &q : v->get_points() ) {
            const tripoint_bub_ms b = here.get_bub( q );
            f.mix( here.ter( b ).id().str() );
            f.mix( here.furn( b ).id().str() );
            f.mix( static_cast<uint64_t>( here.i_at( b ).size() ) );
        }
    }
    // items, terrain and scent along the road (crashes and leaks land there)
    for( int x = road_x0; x < road_x1; ++x ) {
        for( int y = road_y - 8; y <= road_y + 8; ++y ) {
            const tripoint_bub_ms b( x, y, 0 );
            f.mix( static_cast<uint64_t>( here.i_at( b ).size() ) );
            f.mix( static_cast<uint64_t>( here.ter( b ).to_i() ) );
            // vehicles block scent (map::scent_blockers)
            f.mix( static_cast<uint64_t>( get_scent().get( b ) ) );
            if( detail && !here.i_at( b ).empty() ) {
                *detail << "I " << b.to_string() << " " << here.i_at( b ).size() << "\n";
            }
        }
    }
    return f.h;
}

struct scene_result {
    std::vector<double> turn_ms;
    std::vector<uint64_t> digests;
    std::map<std::string, double> phase_ms;
};

const std::vector<std::vector<std::string>> phase_paths = {
    { "Game Turn", "vehmove" },
    { "Game Turn", "vehmove", "veh_gain_moves" },
    { "Game Turn", "vehmove", "vehproceed" },
    { "Game Turn", "vehmove", "veh_idle" },
    { "Game Turn", "vehmove", "veh_off_map_grid" },
    { "Game Turn", "vehmove", "veh_appliance_grid" },
    { "Game Turn", "vehmove", "veh_cache_vzones" },
    { "Game Turn", "build_map_cache" },
    { "Game Turn", "process_items" },
    { "Game Turn", "monmove" },
    { "Game Turn", "process_fields" },
    { "Game Turn", "process_turn" },
    { "Game Turn", "scent.update" },
};

void write_rng_trace( const std::string &file )
{
    std::ofstream o( file );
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

scene_result run_vehicle_scene( const std::string &name, int turns, unsigned int seed,
                                bool digests )
{
    // CATA_PERF_VEH_TRACE=pfx: RNG draw trace of each run, setup included, to
    // pfx.<run> (tools/perf/rng-trace-diff.sh)
    static int trace_no = 0;
    const char *trace = std::getenv( "CATA_PERF_VEH_TRACE" );
    vehicle_scene sc = build_vehicle_scene( name, seed, trace != nullptr );
    avatar &u = get_avatar();
    scene_result r;
    const auto one_turn = [&]() {
        wrap_driver( sc );
        u.set_moves( 0 );
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error &e ) {
            FAIL( "do_turn asked for input: " << e.what() );
        }
        return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
    };
    for( int i = 0; i < 5; ++i ) {
        one_turn();
    }
    cata_timer::reset_stats();
    for( int i = 0; i < turns; ++i ) {
        r.turn_ms.push_back( one_turn() );
        if( digests ) {
            static int run_no = 0;
            std::ofstream dump;
            if( const char *d = std::getenv( "CATA_PERF_VEH_DUMP" ) ) {
                if( i == 0 ) {
                    dump.open( std::string( d ) + "." + std::to_string( run_no++ ) );
                }
            }
            r.digests.push_back( vehicle_world_digest( dump.is_open() ? &dump : nullptr ) );
        }
    }
    if( trace ) {
        rng_trace_enable( false );
        write_rng_trace( std::string( trace ) + "." + std::to_string( trace_no++ ) );
    }
    for( const std::vector<std::string> &path : phase_paths ) {
        std::vector<std::string_view> p( path.begin(), path.end() );
        r.phase_ms[path.back()] = cata_timer::compute_time_us_path( p ) / 1000.0 / std::max( 1, turns );
    }
    if( std::getenv( "CATA_PERF_VERBOSE" ) ) {
        printf( "%s\n", cata_timer::stats_report( 0.5 ).c_str() );
    }
    printf( "  %-12s vehicles %3d parts %5d\n", name.c_str(), sc.vehicles, sc.parts );
    return r;
}

// nearest-rank percentile, q in [0, 1]
double percentile( std::vector<double> v, double q )
{
    if( v.empty() ) {
        return 0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( q * v.size() ) );
    return v[i];
}

double median( const std::vector<double> &v )
{
    return percentile( v, 0.5 );
}

void print_header()
{
    printf( "%-12s %8s %8s %8s %8s %8s", "scene", "turn med", "turn avg", "p95", "p99", "max" );
    for( const std::vector<std::string> &path : phase_paths ) {
        printf( " %9.9s", path.back().c_str() );
    }
    printf( "\n" );
}

void print_row( const std::string &label, const scene_result &r )
{
    double avg = 0;
    if( !r.turn_ms.empty() ) {
        avg = std::accumulate( r.turn_ms.begin(), r.turn_ms.end(), 0.0 ) / r.turn_ms.size();
    }
    printf( "%-12s %8.3f %8.3f %8.3f %8.3f %8.3f", label.c_str(), median( r.turn_ms ), avg,
            percentile( r.turn_ms, 0.95 ), percentile( r.turn_ms, 0.99 ), percentile( r.turn_ms, 1.0 ) );
    for( const std::vector<std::string> &path : phase_paths ) {
        printf( " %9.3f", r.phase_ms.at( path.back() ) );
    }
    printf( "\n" );
    fflush( stdout );
}

} // namespace

TEST_CASE( "perf_vehicle_scenes", "[.][perf][vehicles]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = int_env( "CATA_PERF_VEH_TURNS", 60 );
    const std::vector<std::string> scenes =
        scenes_from_env( "none,parked,drive_empty,drive,big,big_drive" );
    printf( "\nms per turn (phase columns: mean ms per turn; vehicle fast paths %s)\n",
            vehicle_perf::describe().c_str() );
    std::vector<std::pair<std::string, scene_result>> rows;
    for( const std::string &s : scenes ) {
        rows.emplace_back( s, run_vehicle_scene( s, turns, 1234, false ) );
    }
    print_header();
    for( const auto &[label, r] : rows ) {
        print_row( label, r );
    }
}

// A/B: each scene with every vehicle fast path off, then on.
TEST_CASE( "perf_vehicle_fastpaths_ab", "[.][perf][vehicles]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = int_env( "CATA_PERF_VEH_TURNS", 60 );
    const std::vector<std::string> scenes = scenes_from_env( "parked,drive,big_drive" );
    std::vector<std::pair<std::string, scene_result>> rows;
    for( const std::string &s : scenes ) {
        // warm-up, see vehicle_fastpaths_match_reference
        run_vehicle_scene( s, 5, 1234, false );
        for( const bool on : {
                 false, true
             } ) {
            vehicle_perf::set_all( on );
            rows.emplace_back( s + ( on ? "/new" : "/old" ), run_vehicle_scene( s, turns, 1234, true ) );
        }
        CHECK( rows[rows.size() - 2].second.digests == rows.back().second.digests );
    }
    vehicle_perf::set_all( true );
    print_header();
    for( const auto &[label, r] : rows ) {
        print_row( label, r );
    }
}

// Same scenes, fast paths off vs on: identical vehicles, map and RNG every
// turn, in one process. Also same-seed: two runs with the same settings agree.
// tools/perf/vehicle-equivalence.sh does the same across processes.
TEST_CASE( "vehicle_fastpaths_match_reference", "[vehicle][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = int_env( "CATA_PERF_VEH_TURNS", 25 );
    for( const std::string scene : {
             "parked", "drive_empty", "drive", "big_drive"
         } ) {
        CAPTURE( scene );
        // warm-up: the first scene of a process starts from state no later
        // scene sees again (tools/perf/DETERMINISM.md)
        run_vehicle_scene( scene, turns, 99, true );
        vehicle_perf::set_all( false );
        const scene_result ref = run_vehicle_scene( scene, turns, 99, true );
        const scene_result ref2 = run_vehicle_scene( scene, turns, 99, true );
        vehicle_perf::set_all( true );
        const scene_result fast = run_vehicle_scene( scene, turns, 99, true );
        const scene_result fast2 = run_vehicle_scene( scene, turns, 99, true );
        CHECK( ref.digests == ref2.digests );
        CHECK( fast.digests == fast2.digests );
        REQUIRE( ref.digests.size() == fast.digests.size() );
        for( size_t i = 0; i < ref.digests.size(); ++i ) {
            CAPTURE( i );
            REQUIRE( ref.digests[i] == fast.digests[i] );
        }
    }
    vehicle_perf::set_all( true );
}

// One run per scene, per-turn digests to CATA_PERF_VEH_DIGEST_OUT. Run it in two
// processes, with and without the CATA_NO_VEH_* switches and the same
// --rng-seed, and compare the files: tools/perf/vehicle-equivalence.sh.
TEST_CASE( "perf_vehicle_digests", "[.][perf][vehicles]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = int_env( "CATA_PERF_VEH_TURNS", 60 );
    const char *out = std::getenv( "CATA_PERF_VEH_DIGEST_OUT" );
    REQUIRE( out != nullptr );
    std::ofstream o( out );
    o << "switches " << vehicle_perf::describe() << "\n";
    for( const std::string &s : scenes_from_env( "parked,drive,drive_empty,big,big_drive" ) ) {
        const scene_result r = run_vehicle_scene( s, turns, 4321, true );
        for( size_t i = 0; i < r.digests.size(); ++i ) {
            o << s << " " << i << " " << std::hex << r.digests[i] << std::dec << "\n";
        }
    }
}

// has_part()/has_parts() fast path: a part type's bitflag must answer exactly
// as its string flag, for every flag name that has a bitflag, on every loaded
// part type.
TEST_CASE( "vpart_bitflags_mirror_string_flags", "[vehicle][perf_equivalence]" )
{
    int checked = 0;
    for( const vpart_info &info : vehicles::parts::get_all() ) {
        for( const auto &[name, bit] : vpart_bitflag_names() ) {
            CAPTURE( info.id.str(), name );
            CHECK( info.has_flag( bit ) == info.has_flag( name ) );
            ++checked;
        }
    }
    CHECK( checked > 1000 );
}
