// The performance switch registry (src/perf_switches.h, tools/perf/SWITCHES.md).
//
//  - perf_switches_registry: every entry is well formed and reads back what is
//    set through it. (Startup values are not compared with the defaults here:
//    the test harness turns some verify switches on before any test runs.)
//  - perf_switches_seeded_from_env: a child cata_test started with every
//    switch's environment variable set reports every switch flipped, with the
//    environment as its origin. Startup seeding is the code that has always
//    read those variables; this checks the registry sees what it set.
//  - perf_switches_flip_mid_run: for every switch the menu can change in a
//    running game, a scene (fires on item piles, smoke, animals, parked cars)
//    runs a few turns, the switch is flipped through the registry, the scene
//    goes on, the switch is flipped back, and the scene goes on again. Every
//    turn's digest (fields, items, monsters, avatar, next random number) must
//    equal the unflipped run's. New switches are covered by being registered.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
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
#include "mapbuffer.h"
#include "monster.h"
#include "mtype.h"
#include "options_helpers.h"
#include "perf_switches.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "string_formatter.h"
#include "submap.h"
#include "type_id.h"
#include "weather.h"

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const vproto_id vehicle_prototype_car( "car" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_9mm( "9mm" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_tshirt( "tshirt" );

namespace
{

using perf_switches::entry;

// The value an entry takes when its variable is set to flip_env.
int flipped_value( const entry &e )
{
    if( e.type == perf_switches::kind::boolean ) {
        return e.default_value == 0 ? 1 : 0;
    }
    return std::clamp( std::atoi( e.flip_env ), e.min_value, e.max_value );
}

// For the mid-run flip: a value other than the current one.
int other_value( const entry &e )
{
    const int now = e.get();
    if( e.type == perf_switches::kind::boolean ) {
        return now == 0 ? 1 : 0;
    }
    const int f = flipped_value( e );
    if( f != now ) {
        return f;
    }
    return now == e.min_value ? e.max_value : e.min_value;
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
        return string_format( "turn %d rng %016llx fields %016llx items %016llx monsters %016llx avatar %016llx",
                              turn, static_cast<unsigned long long>( rng ),
                              static_cast<unsigned long long>( fields ), static_cast<unsigned long long>( items ),
                              static_cast<unsigned long long>( monsters ), static_cast<unsigned long long>( avatar ) );
    }
};

turn_digest digest_world()
{
    map &here = get_map();
    turn_digest d;
    d.turn = to_turns<int>( calendar::turn - calendar::turn_zero );
    {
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
                it.mix( static_cast<uint64_t>( i.weight().value() ) );
            }
        }
    }
    d.fields = f.h;
    d.items = it.h;
    std::vector<std::tuple<int, int, int, std::string, int, int, std::string>> mons;
    for( const monster &m : g->all_monsters() ) {
        const tripoint_bub_ms p = m.pos_bub();
        mons.emplace_back( p.x(), p.y(), p.z(), m.type->id.str(), m.get_hp(), m.get_moves(),
                           effects_str( m ) );
    }
    std::sort( mons.begin(), mons.end() );
    fnv m;
    for( const auto &t : mons ) {
        m.mix( static_cast<uint64_t>( std::get<0>( t ) * 1000 + std::get<1>( t ) * 10 + std::get<2>( t ) ) );
        m.mix( std::get<3>( t ) );
        m.mix( static_cast<uint64_t>( std::get<4>( t ) ) );
        m.mix( static_cast<uint64_t>( std::get<5>( t ) ) );
        m.mix( std::get<6>( t ) );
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
    return d;
}

// The scene of tests/determinism_test.cpp: a burning block of item piles,
// smoke, animals and parked cars. `flip` runs between turns flip_at and
// flip_back (before the turn of that index); null: no flip.
std::vector<turn_digest> run_scene( unsigned int seed, int turns, entry *flip, int flip_at,
                                    int flip_back )
{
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
    const tripoint car_offsets[] = { tripoint( 15, -3, 0 ), tripoint( 18, 10, 0 ), tripoint( 0, 12, 0 ) };
    for( const tripoint &off : car_offsets ) {
        REQUIRE( here.add_vehicle( vehicle_prototype_car, c + off, 0_degrees, 50,
                                   veh_spawn_status::DEFAULT_LIGHT_DMG ) );
    }
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer", "mon_squirrel" };
    for( int i = 0; i < 8; ++i ) {
        spawn_test_monster( animals[i % 4], c + tripoint( -10 + 3 * i, -12 + ( i % 3 ), 0 ) );
    }
    here.build_map_cache( 0, true );

    rng_set_engine_seed( seed );
    std::vector<turn_digest> out;
    out.push_back( digest_world() );
    int saved = 0;
    for( int t = 0; t < turns; ++t ) {
        if( flip != nullptr && t == flip_at ) {
            saved = flip->get();
            REQUIRE( perf_switches::set( *flip, other_value( *flip ) ) );
            REQUIRE( flip->get() != saved );
        }
        if( flip != nullptr && t == flip_back ) {
            REQUIRE( perf_switches::set( *flip, saved ) );
            REQUIRE( flip->get() == saved );
        }
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        try {
            g->do_turn();
        } catch( const std::runtime_error &e ) {
            FAIL( "do_turn asked for input: " << e.what() );
        }
        out.push_back( digest_world() );
    }
    return out;
}

std::string env_assignments()
{
    // list-valued variables ("NAME=item") collect their items
    std::map<std::string, std::string> vars;
    for( const entry &e : perf_switches::all() ) {
        if( !e.from_env || e.when == perf_switches::applies::option ) {
            continue;
        }
        const std::string var = perf_switches::env_variable( e );
        std::string &v = vars[var];
        if( var != e.name ) {
            v += v.empty() ? e.flip_env : std::string( "," ) + e.flip_env;
        } else {
            v = e.flip_env;
        }
    }
    std::string out;
    for( const auto &kv : vars ) {
        out += kv.first + "=" + kv.second + " ";
    }
    return out;
}

} // namespace

TEST_CASE( "perf_switches_registry", "[perf_switches]" )
{
    std::set<std::string> names;
    for( entry &e : perf_switches::all() ) {
        CAPTURE( e.name );
        CHECK( names.insert( e.name ).second );
        CHECK( e.label != nullptr );
        CHECK( e.description != nullptr );
        CHECK( e.get != nullptr );
        CHECK( e.min_value <= e.default_value );
        CHECK( e.default_value <= e.max_value );
        if( e.type == perf_switches::kind::boolean ) {
            CHECK( e.max_value == 1 );
        }
        if( e.when == perf_switches::applies::option || e.when == perf_switches::applies::startup ) {
            // the menu shows these but can't change them
            CHECK_FALSE( e.changeable() );
            const int before = e.get();
            CHECK_FALSE( perf_switches::set( e, before == 0 ? 1 : 0 ) );
            CHECK( e.get() == before );
            continue;
        }
        REQUIRE( e.set != nullptr );
        const int before = e.get();
        const int other = other_value( e );
        CHECK( perf_switches::set( e, other ) );
        CHECK( e.get() == other );
        CHECK( perf_switches::origin_of( e ) == perf_switches::origin::menu );
        CHECK( perf_switches::set( e, before ) );
        CHECK( e.get() == before );
        if( e.type == perf_switches::kind::integer ) {
            // clamped to its range
            CHECK( perf_switches::set( e, e.max_value + 1000 ) );
            CHECK( e.get() == e.max_value );
            CHECK( perf_switches::set( e, before ) );
        }
    }
    perf_switches::reset_all();
    for( const entry &e : perf_switches::all() ) {
        CAPTURE( e.name );
        CHECK( e.get() == e.startup_value );
        CHECK( perf_switches::origin_of( e ) != perf_switches::origin::menu );
    }
    CHECK( perf_switches::find( "CATA_NO_FLAT_FIELDS" ) != nullptr );
    CHECK( perf_switches::find( "no such switch" ) == nullptr );
}

// Run by perf_switches_seeded_from_env in a child process: writes every entry's
// value and origin to $CATA_PERF_SWITCHES_OUT.
TEST_CASE( "perf_switches_print", "[.][perf_switches_child]" )
{
    const char *out = std::getenv( "CATA_PERF_SWITCHES_OUT" );
    REQUIRE( out != nullptr );
    std::ofstream o( out );
    for( const entry &e : perf_switches::all() ) {
        o << e.name << " " << e.get() << " " <<
          perf_switches::origin_name( perf_switches::origin_of( e ) ) << "\n";
    }
}

TEST_CASE( "perf_switches_seeded_from_env", "[perf_switches]" )
{
#if !defined(__linux__)
    // No SKIP() before Catch 3.3: warn and pass.
    WARN( "skipped: needs /proc/self/exe to start a child test process" );
    return;
#endif
    const std::string out = "perf_switches_seed.out";
    std::remove( out.c_str() );
    // this test binary (read the link here: in the child, /proc/self/exe is env)
    const std::string self = std::filesystem::read_symlink( "/proc/self/exe" ).string();
    const std::string cmd = "env " + env_assignments() + "CATA_PERF_SWITCHES_OUT=" + out +
                            " '" + self + "' --rng-seed 1 perf_switches_print > perf_switches_seed.log 2>&1";
    CAPTURE( cmd );
    REQUIRE( std::system( cmd.c_str() ) == 0 );
    std::ifstream in( out );
    REQUIRE( in.good() );
    std::map<std::string, std::pair<int, std::string>> seen;
    std::string name;
    int value = 0;
    std::string origin;
    while( in >> name >> value >> origin ) {
        seen[name] = { value, origin };
    }
    std::remove( out.c_str() );
    std::remove( "perf_switches_seed.log" );
    for( const entry &e : perf_switches::all() ) {
        CAPTURE( e.name );
        const auto found = seen.find( e.name );
        REQUIRE( found != seen.end() );
        if( !e.from_env || e.when == perf_switches::applies::option ) {
            continue;
        }
        CHECK( found->second.first == flipped_value( e ) );
        CHECK( found->second.first != e.default_value );
        CHECK( found->second.second == "env" );
    }
}

TEST_CASE( "perf_switches_flat_fields_converts_submaps", "[perf_switches]" )
{
    clear_map_without_vision();
    map &here = get_map();
    here.add_field( get_avatar().pos_bub() + tripoint( 3, 0, 0 ), field_fd_smoke, 2 );
    entry *e = perf_switches::find( "CATA_NO_FLAT_FIELDS" );
    REQUIRE( e != nullptr );
    const int before = e->get();
    const auto all_match = []( bool flat ) {
        for( auto &sm : MAPBUFFER ) {
            if( sm.second && !sm.second->is_uniform() &&
                ( sm.second->get_field_block() != nullptr ) != flat ) {
                return false;
            }
        }
        return true;
    };
    for( const int v : {
             0, 1, before
         } ) {
        REQUIRE( perf_switches::set( *e, v ) );
        CHECK( flat_fields_enabled() == ( v != 0 ) );
        CHECK( all_match( v != 0 ) );
        CHECK( here.get_field_intensity( get_avatar().pos_bub() + tripoint( 3, 0, 0 ),
                                         field_fd_smoke ) == 2 );
    }
    perf_switches::reset_all();
}

TEST_CASE( "perf_switches_flip_mid_run", "[perf_switches]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const unsigned int seed = 4242;
    const int turns = 12;
    // warm-up: state the harness can't reset settles (see determinism_test.cpp)
    run_scene( seed, turns, nullptr, -1, -1 );
    const std::vector<turn_digest> reference = run_scene( seed, turns, nullptr, -1, -1 );
    REQUIRE( reference.front().fields != reference.back().fields );
    int flipped = 0;
    for( entry &e : perf_switches::all() ) {
        if( !e.runtime() || e.changes_results ) {
            continue;
        }
        CAPTURE( e.name );
        const int before = e.get();
        cache_verify::reset_counts();
        const std::vector<turn_digest> run = run_scene( seed, turns, &e, turns / 3, 2 * turns / 3 );
        CHECK( e.get() == before );
        // (CATA_VERIFY_CACHES itself checks every cache for four turns here)
        CAPTURE( cache_verify::summary() );
        if( cache_verify::open_findings() > 0 ) {
            WARN( "open finding (tools/perf/SWITCHES.md): " << cache_verify::open_findings_summary() );
        }
        CHECK( cache_verify::mismatch_count() - cache_verify::open_findings() == 0 );
        REQUIRE( run.size() == reference.size() );
        for( size_t i = 0; i < run.size(); ++i ) {
            if( !( run[i] == reference[i] ) ) {
                CAPTURE( reference[i].str() );
                CAPTURE( run[i].str() );
                FAIL_CHECK( "diverges at digest " << i );
                break;
            }
        }
        ++flipped;
    }
    perf_switches::reset_all();
    CHECK( flipped > 40 );
    // nothing above left the process in another state
    const std::vector<turn_digest> again = run_scene( seed, turns, nullptr, -1, -1 );
    CHECK( again == reference );
}

// Verify caches on for a whole run: every cache's answer is also worked out the
// slow way. None may differ, and checking may not change the simulation (the
// checks leave the random engines as they were).
TEST_CASE( "verify_caches_finds_nothing_and_changes_nothing", "[perf_switches][cache_verify]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const unsigned int seed = 4242;
    const int turns = 12;
    run_scene( seed, turns, nullptr, -1, -1 );
    const std::vector<turn_digest> reference = run_scene( seed, turns, nullptr, -1, -1 );
    entry *v = perf_switches::find( "CATA_VERIFY_CACHES" );
    REQUIRE( v != nullptr );
    REQUIRE( perf_switches::set( *v, 1 ) );
    cache_verify::reset_counts();
    const std::vector<turn_digest> verified = run_scene( seed, turns, nullptr, -1, -1 );
    perf_switches::reset_all();
    CAPTURE( cache_verify::summary() );
    if( cache_verify::open_findings() > 0 ) {
        WARN( "open finding (tools/perf/SWITCHES.md): " << cache_verify::open_findings_summary() );
    }
    CHECK( cache_verify::mismatch_count() - cache_verify::open_findings() == 0 );
    // it did check: fires, item weights, monsters, sunlight, transparency ...
    CHECK( cache_verify::check_count() > 1000 );
    CHECK( verified == reference );
}

// The check finds a stale cache: a contained item's charges changed behind the
// weight cache's back (set_untracked() bumps nothing).
TEST_CASE( "verify_caches_reports_a_stale_cache", "[perf_switches][cache_verify]" )
{
    item backpack( itype_backpack );
    REQUIRE( backpack.put_in( item( itype_9mm, calendar::turn, 50 ),
                              pocket_type::CONTAINER ).success() );
    const units::mass before = backpack.weight();
    item *ammo = nullptr;
    for( item *it : backpack.all_items_top( pocket_type::CONTAINER ) ) {
        ammo = it;
    }
    REQUIRE( ammo != nullptr );
    REQUIRE( ammo->charges == 50 );
    entry *v = perf_switches::find( "CATA_VERIFY_CACHES" );
    REQUIRE( v != nullptr );
    REQUIRE( perf_switches::set( *v, 1 ) );
    cache_verify::reset_counts();
    // cached: no mismatch
    CHECK( backpack.weight() == before );
    CHECK( cache_verify::mismatch_count() == 0 );
    ammo->charges.set_untracked( 10 );
    // the cache still answers with 50 rounds; the slow way counts 10
    CHECK( backpack.weight() == before );
    CHECK( cache_verify::mismatch_count() > 0 );
    CHECK( cache_verify::summary().find( "item weight" ) != std::string::npos );
    perf_switches::reset_all();
    cache_verify::reset_counts();
}

// Which switch a verify mismatch depends on: the verified scene once per
// runtime switch, that switch alone flipped from its startup value.
//   ./tests/cata_test "verify_caches_bisect"
TEST_CASE( "verify_caches_bisect", "[.][cache_verify]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const unsigned int seed = 4242;
    const int turns = 12;
    run_scene( seed, turns, nullptr, -1, -1 );
    entry *v = perf_switches::find( "CATA_VERIFY_CACHES" );
    REQUIRE( v != nullptr );
    // CATA_BISECT_ONLY=name,name limits it to those switches
    const char *only = std::getenv( "CATA_BISECT_ONLY" );
    for( entry &e : perf_switches::all() ) {
        if( !e.runtime() || &e == v ||
            ( only != nullptr && ( "," + std::string( only ) + "," ).find( "," + std::string( e.name ) + "," ) ==
              std::string::npos ) ) {
            continue;
        }
        REQUIRE( perf_switches::set( e, other_value( e ) ) );
        REQUIRE( perf_switches::set( *v, 1 ) );
        cache_verify::reset_counts();
        run_scene( seed, turns, nullptr, -1, -1 );
        const long n = cache_verify::mismatch_count();
        perf_switches::reset_all();
        printf( "BISECT %s=%d: %ld mismatches %s\n", e.name, other_value( e ), n,
                cache_verify::summary().c_str() );
    }
    cache_verify::reset_counts();
}
