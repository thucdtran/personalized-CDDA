// Same-seed reproducibility check for the per-turn world simulation.
//
// Runs a fixed scene (a burning block of item tiles, smoke, animals, parked
// cars) for N game turns through game::do_turn(), from the same RNG seed, and
// compares per-turn digests of the RNG state, fields, items, monsters and the
// avatar. Any difference means the simulation depends on something other than
// the seed and the scene (pointer order, uninitialised data, carried-over
// static state, wall-clock time ...), which breaks replays and makes
// equivalence checks of performance changes impossible.
//
// Hidden ([.]) because it takes a few seconds:
//   ./tests/cata_test "[determinism]"
// To compare two processes, give both the same --rng-seed (the test world's
// overmap is generated from it) and CATA_DET_OUT, then diff the files.
// Environment:
//   CATA_DET_TURNS=n        turns per run (default 60)
//   CATA_DET_OUT=file       also write the per-turn digests of the first
//                           (warm-up) run, to compare two separate processes
//   CATA_DET_RNG_TRACE=pfx  write the RNG draw trace of each run to pfx.<run>;
//                           tools/perf/rng-trace-diff.sh finds the first
//                           differing draw and symbolises both stacks
//   CATA_DET_DUMP=pfx       write the full state behind the digest of each
//                           compared run to pfx.<run>, at digest CATA_DET_DUMP_AT
//                           (default 0, the scene before the first turn;
//                           -1 for every turn)
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <ostream>
#include <functional>
#include <string>
#include <tuple>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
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
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "parallel_neutral.h"
#include "scent_map.h"
#include "sounds.h"
#include "type_id.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const vproto_id vehicle_prototype_car( "car" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_tshirt( "tshirt" );

namespace
{

std::string effects_str( const Creature &c )
{
    std::vector<std::string> v;
    for( const effect &e : c.get_effects() ) {
        v.push_back( string_format( "%s:%s:%d:%d", e.get_id().str(), e.get_bp().id().str(),
                                    to_turns<int>( e.get_duration() ), e.get_intensity() ) );
    }
    std::sort( v.begin(), v.end() );
    std::string out;
    for( const std::string &s : v ) {
        out += s + ";";
    }
    return out;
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

struct turn_digest {
    int turn = 0;
    uint64_t rng = 0;
    uint64_t fields = 0;
    uint64_t items = 0;
    uint64_t monsters = 0;
    uint64_t avatar = 0;

    bool operator==( const turn_digest &o ) const {
        return std::tie( turn, rng, fields, items, monsters, avatar ) ==
               std::tie( o.turn, o.rng, o.fields, o.items, o.monsters, o.avatar );
    }
    std::string str() const {
        return string_format( "turn %4d rng %016llx fields %016llx items %016llx monsters %016llx avatar %016llx",
                              turn, static_cast<unsigned long long>( rng ),
                              static_cast<unsigned long long>( fields ), static_cast<unsigned long long>( items ),
                              static_cast<unsigned long long>( monsters ), static_cast<unsigned long long>( avatar ) );
    }
};

turn_digest digest_world( std::ostream *detail = nullptr )
{
    map &here = get_map();
    turn_digest d;
    d.turn = to_turns<int>( calendar::turn - calendar::turn_zero );
    {
        // the next draw is a function of the engine state alone
        cata_default_random_engine copy = rng_get_engine();
        d.rng = copy();
    }
    fnv f;
    fnv it;
    for( int z = -2; z <= 2; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                f.mix( static_cast<uint64_t>( p.x() * 1000 + p.y() * 10 + z + 10 ) );
                f.mix( fe.first.id().str() );
                f.mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                f.mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
                if( detail ) {
                    *detail << "F " << p.x() << "," << p.y() << "," << z << " " << fe.first.id().str() << " " <<
                            fe.second.get_field_intensity() << " " << to_turns<int>( fe.second.get_field_age() ) << "\n";
                }
            }
            if( !here.has_items( p ) ) {
                continue;
            }
            it.mix( static_cast<uint64_t>( p.x() * 1000 + p.y() * 10 + z + 10 ) );
            for( const item &i : here.i_at( p ) ) {
                it.mix( i.typeId().str() );
                it.mix( static_cast<uint64_t>( i.charges ) );
                it.mix( static_cast<uint64_t>( i.burnt ) );
                it.mix( static_cast<uint64_t>( i.damage() ) );
                it.mix( static_cast<uint64_t>( i.all_items_ptr().size() ) );
                if( detail ) {
                    *detail << "I " << p.x() << "," << p.y() << "," << z << " " << i.typeId().str() << " " << i.charges
                            << " " << i.burnt << " " << i.damage() << " " << i.all_items_ptr().size() << "\n";
                }
            }
        }
    }
    d.fields = f.h;
    d.items = it.h;

    // all_monsters() order is the creature tracker's; sort by state so the
    // digest only reflects the world
    std::vector<std::tuple<int, int, int, std::string, int, int, std::string>> mons;
    for( const monster &m : g->all_monsters() ) {
        const tripoint_bub_ms p = m.pos_bub();
        mons.emplace_back( p.x(), p.y(), p.z(), m.type->id.str(), m.get_hp(), m.get_moves(),
                           effects_str( m ) );
    }
    std::sort( mons.begin(), mons.end() );
    fnv m;
    for( const auto &t : mons ) {
        const int key = std::get<0>( t ) * 1000 + std::get<1>( t ) * 10 + std::get<2>( t );
        m.mix( static_cast<uint64_t>( key ) );
        m.mix( std::get<3>( t ) );
        m.mix( static_cast<uint64_t>( std::get<4>( t ) ) );
        m.mix( static_cast<uint64_t>( std::get<5>( t ) ) );
        m.mix( std::get<6>( t ) );
        if( detail ) {
            *detail << "M " << std::get<0>( t ) << "," << std::get<1>( t ) << "," << std::get<2>( t ) << " " <<
                    std::get<3>( t ) << " " << std::get<4>( t ) << " " << std::get<5>( t ) << " " <<
                    std::get<6>( t ) << "\n";
        }
    }
    d.monsters = m.h;

    const avatar &u = get_avatar();
    fnv a;
    a.mix( static_cast<uint64_t>( u.pos_bub().x() * 1000 + u.pos_bub().y() ) );
    a.mix( static_cast<uint64_t>( u.get_hp() ) );
    a.mix( static_cast<uint64_t>( u.get_moves() ) );
    a.mix( static_cast<uint64_t>( u.get_stamina() ) );
    a.mix( effects_str( u ) );
    d.avatar = a.h;
    if( detail ) {
        *detail << "A " << u.pos_bub().x() << "," << u.pos_bub().y() << " hp " << u.get_hp() << " moves " <<
                u.get_moves() << " stamina " << u.get_stamina() << " effects " << effects_str( u ) << "\n";
    }
    return d;
}

// One run of the scene from `seed`. Each run rebuilds the scene from scratch,
// so anything that differs between runs was carried over in process state.
// perturb: between turns, build and drop temporary items the way UI, menu and
// cache code does. Must not change the simulation.
bool reachability_door_toggle = false;

std::vector<turn_digest> run_scene( unsigned int seed, int turns, const std::string &trace_file,
                                    const std::string &dump_file, int dump_at, bool perturb )
{
    std::ofstream dump;
    if( !dump_file.empty() ) {
        dump.open( dump_file );
    }
    const auto digest = [&]( int idx ) {
        return digest_world( dump.is_open() && ( dump_at < 0 || dump_at == idx ) ? &dump : nullptr );
    };
    // seed first: clearing the avatar and the map draws random numbers too
    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    clear_avatar();
    // every level the scene can reach: fire sends hot air and smoke up
    clear_map_without_vision( -2, 2 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 12_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    // process-wide state the game would set up once per session: the first
    // do_turn() of a process starts the game instead of advancing the turn,
    // and weather keeps its next-change time across scenes
    g->new_game = false;
    // sounds, sound markers and scent outlive the map clearing
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();

    // scene construction may draw random numbers too (item variants ...)
    rng_set_engine_seed( seed );
    // weather (wind steers fire, smoke and hot air) keeps its state across
    // scenes and only updates on the minute: regenerate it now
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    const itype_id kinds[] = { itype_2x4, itype_jeans, itype_rock, itype_tshirt };
    const tripoint_bub_ms block = c + tripoint( 12, -6, 0 );
    int n = 0;
    for( int dx = 0; dx < 12; ++dx ) {
        for( int dy = 0; dy < 12; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            for( int i = 0; i < 3; ++i ) {
                here.add_item( p, item( kinds[n++ % 4] ) );
            }
            if( ( dx + dy ) % 3 == 0 ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
    here.add_field( c + tripoint( -6, 4, 0 ), field_fd_smoke, 3 );
    // parked cars, one inside the fire: vehicle processing order and fire
    // damage to vehicle parts
    const tripoint car_offsets[] = { tripoint( 15, -3, 0 ), tripoint( 18, 10, 0 ), tripoint( 0, 12, 0 ) };
    for( const tripoint &off : car_offsets ) {
        REQUIRE( here.add_vehicle( vehicle_prototype_car, c + off, 0_degrees, 50,
                                   veh_spawn_status::DEFAULT_LIGHT_DMG ) );
    }
    // animals: monster movement, fleeing and fear rolls, but nothing that can
    // kill the avatar mid-turn (death ends the scene)
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer", "mon_squirrel" };
    for( int i = 0; i < 8; ++i ) {
        spawn_test_monster( animals[i % 4], c + tripoint( -10 + 3 * i, -12 + ( i % 3 ), 0 ) );
    }
    here.build_map_cache( 0, true );

    rng_set_engine_seed( seed );
    rng_trace().clear();
    rng_trace_enable( !trace_file.empty() );
    std::vector<turn_digest> out;
    out.push_back( digest( 0 ) );
    for( int t = 0; t < turns; ++t ) {
        // keep the avatar out of the input loop (moves <= 0 skips it) and
        // alive; both are deterministic interventions
        if( perturb ) {
            const item null_item;
            const item temp( itype_2x4 );
            u.calc_encumbrance();
        }
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        if( reachability_door_toggle ) {
            // invalidates the reachability zones every turn (walled in on z=0,
            // nothing can stand on it)
            map &m = get_map();
            const tripoint_bub_ms door( 100, 20, 0 );
            for( const tripoint_bub_ms &w : m.points_in_radius( door, 1 ) ) {
                if( w != door ) {
                    m.ter_set( w, ter_str_id( "t_brick_wall" ) );
                }
            }
            m.ter_set( door, t % 2 ? ter_str_id( "t_door_c" ) : ter_str_id( "t_door_o" ) );
        }
        try {
            g->do_turn();
        } catch( const std::runtime_error &e ) {
            FAIL( "do_turn asked for input: " << e.what() );
        }
        out.push_back( digest( t + 1 ) );
    }
    rng_trace_enable( false );
    if( !trace_file.empty() ) {
        std::ofstream o( trace_file );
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
    return out;
}

} // namespace

TEST_CASE( "same_seed_runs_are_identical", "[.][determinism]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = std::getenv( "CATA_DET_TURNS" ) ? std::atoi( std::getenv( "CATA_DET_TURNS" ) ) :
                      60;
    const char *trace = std::getenv( "CATA_DET_RNG_TRACE" );
    const unsigned int seed = 4242;
    const char *dump = std::getenv( "CATA_DET_DUMP" );
    const char *dump_at_env = std::getenv( "CATA_DET_DUMP_AT" );
    const int dump_at = dump_at_env ? std::atoi( dump_at_env ) : 0;
    std::vector<std::vector<turn_digest>> runs;
    // Run 0 is a warm-up: the test process carries state between scenes that
    // the harness can't reset (timed events queued at absolute turns while the
    // calendar is moved back, lazily built caches ...). After one full run,
    // runs 1 and 2 start from the same carried-over state exactly when the
    // simulation is deterministic, which is the property under test.
    for( int r = 0; r <= 2; ++r ) {
        const std::string sfx = "." + std::to_string( r );
        // the second compared run also makes UI-style temporaries every turn
        runs.push_back( run_scene( seed, turns, trace && r > 0 ? trace + sfx : "",
                                   dump && r > 0 ? dump + sfx : "", dump_at, r == 2 ) );
    }
    const std::vector<turn_digest> &a = runs[1];
    const std::vector<turn_digest> &b = runs[2];
    if( const char *outp = std::getenv( "CATA_DET_OUT" ) ) {
        // the warm-up run: the first scene of a fresh process, what a replay sees
        std::ofstream o( outp );
        for( const turn_digest &d : runs[0] ) {
            o << d.str() << "\n";
        }
    }
    REQUIRE( a.size() == b.size() );
    for( size_t i = 0; i < a.size(); ++i ) {
        if( !( a[i] == b[i] ) ) {
            CAPTURE( a[i].str() );
            CAPTURE( b[i].str() );
            FAIL( "runs diverge at digest " << i );
        }
    }
    // the scene must actually do something for the check to mean anything
    CHECK( a.front().fields != a.back().fields );
    CHECK( a.front().items != a.back().items );
}

// REACHABILITY_PARALLEL must not change the game: the same scene from the same
// seed, turn by turn, with the option off and with it on for every flood
// (forced, 4 threads, every mask bit also checked against the original test).
// A door walled in on z=0 opens and closes every turn so the zones are
// rebuilt every turn, as in a burning town.
TEST_CASE( "same_seed_runs_identical_with_parallel_reachability", "[determinism][parallel]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = std::getenv( "CATA_DET_TURNS" ) ? std::atoi( std::getenv( "CATA_DET_TURNS" ) ) :
                      30;
    const bool was = reachability_parallel;
    const bool was_force = reachability_parallel_force;
    const bool was_verify = reachability_parallel_verify;
    std::vector<std::vector<turn_digest>> runs;
    const int64_t switches_before = reachability_stats.parallel_switches;
    const int64_t mismatches_before = reachability_stats.verify_mismatches;
    reachability_door_toggle = true;
    for( int r = 0; r <= 2; ++r ) {
        // run 0: warm-up (see same_seed_runs_are_identical); 1: off; 2: on
        reachability_parallel = r == 2;
        reachability_parallel_force = r == 2;
        reachability_parallel_verify = r == 2;
        parallel_neutral::set_threads( 4 );
        runs.push_back( run_scene( 4242, turns, "", "", 0, false ) );
    }
    reachability_door_toggle = false;
    reachability_parallel = was;
    reachability_parallel_force = was_force;
    reachability_parallel_verify = was_verify;
    parallel_neutral::set_threads( 0 );
    CHECK( reachability_stats.parallel_switches > switches_before );
    CHECK( reachability_stats.verify_mismatches == mismatches_before );
    const std::vector<turn_digest> &a = runs[1];
    const std::vector<turn_digest> &b = runs[2];
    REQUIRE( a.size() == b.size() );
    for( size_t i = 0; i < a.size(); ++i ) {
        if( !( a[i] == b[i] ) ) {
            CAPTURE( a[i].str() );
            CAPTURE( b[i].str() );
            FAIL( "runs diverge at digest " << i );
        }
    }
}
