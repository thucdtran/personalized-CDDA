// Perf batch E (saving and loading), personal fork: equivalence tests and
// measurements for the experimental caches in save_e.h. See tools/perf/SAVE_E.md.
//
// Known-missing submaps: mapbuffer::lookup_submap / submap_exists /
// submap_exists_approx remember which quads are not on disk. With the cache on
// or off a scenario must give the same answers, the same submaps, the same
// random draws and the same save files.

#include <algorithm>
#include <bitset>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "game.h"
#include "item.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "overmap_map_data_cache.h"
#include "overmapbuffer.h"
#include "path_info.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "rng_snapshot.h"
#include "save_accel.h"
#include "save_e.h"
#include "string_formatter.h"
#include "submap.h"
#include "type_id.h"
#include "worldfactory.h"
#include "zzip.h"

static const itype_id itype_rock( "rock" );

namespace
{

struct missing_switch {
    bool old = save_e::missing_cache_enabled();
    explicit missing_switch( bool on ) {
        save_e::set_missing_cache( on );
    }
    ~missing_switch() {
        save_e::set_missing_cache( old );
    }
};

struct compression_switch {
    bool old = world_generator->active_world->has_compression_enabled();
    explicit compression_switch( bool on ) {
        REQUIRE( world_generator->active_world->set_compression_enabled( on ) );
    }
    ~compression_switch() {
        world_generator->active_world->set_compression_enabled( old );
    }
};

struct verify_switch {
    bool old = cache_verify::all;
    explicit verify_switch( bool on ) {
        cache_verify::all = on;
    }
    ~verify_switch() {
        cache_verify::all = old;
    }
};

std::filesystem::path world_dir()
{
    return PATH_INFO::world_base_save_path().get_unrelative_path();
}

std::filesystem::path dict_for( const std::string &rel )
{
    return std::filesystem::u8path( "data/raw/compression" ) /
           ( rel.find( "overmaps/" ) != std::string::npos ? "overmaps.dict" : "maps.dict" );
}

// Every map and overmap file under the world, zzips expanded to their entries.
std::map<std::string, std::string> logical_files()
{
    std::map<std::string, std::string> out;
    const std::filesystem::path root = world_dir();
    if( !std::filesystem::exists( root ) ) {
        return out;
    }
    for( const auto &e : std::filesystem::recursive_directory_iterator( root ) ) {
        if( !e.is_regular_file() ) {
            continue;
        }
        const std::filesystem::path rel = std::filesystem::relative( e.path(), root );
        const std::string s = rel.generic_u8string();
        const bool maps = s.rfind( "maps/", 0 ) == 0 || s.find( "/maps/" ) != std::string::npos;
        const bool overmaps = s.rfind( "overmaps/", 0 ) == 0 ||
                              s.find( "/overmaps/" ) != std::string::npos ||
                              rel.filename().generic_u8string().rfind( "o.", 0 ) == 0 ||
                              s.find( ".seen." ) != std::string::npos;
        if( ( !maps && !overmaps ) || rel.extension() == ".tmp" ) {
            continue;
        }
        if( rel.extension() == ".zzip" ) {
            std::optional<zzip> z = zzip::load( e.path(), dict_for( s ) );
            REQUIRE( z );
            for( const std::filesystem::path &p : z->get_entries() ) {
                std::vector<std::byte> b = z->get_file( p );
                out[s + ":" + p.generic_u8string()] =
                    std::string( reinterpret_cast<const char *>( b.data() ), b.size() );
            }
        } else {
            std::ifstream f( e.path(), std::ios::binary );
            out[s] = std::string( std::istreambuf_iterator<char>( f ), {} );
        }
    }
    return out;
}

void snapshot( const std::filesystem::path &to )
{
    std::filesystem::remove_all( to );
    std::filesystem::create_directories( to.parent_path() );
    std::filesystem::copy( world_dir(), to, std::filesystem::copy_options::recursive );
}

void restore( const std::filesystem::path &from )
{
    std::filesystem::remove_all( world_dir() );
    std::filesystem::copy( from, world_dir(), std::filesystem::copy_options::recursive );
}

// The map's map and overmap files only (keeps the rest of the world dir).
void wipe_map_files()
{
    const std::filesystem::path root = world_dir();
    std::vector<std::filesystem::path> gone;
    for( const auto &e : std::filesystem::directory_iterator( root ) ) {
        const std::string name = e.path().filename().generic_u8string();
        if( name == "maps" || name == "overmaps" || name.rfind( "o.", 0 ) == 0 ||
            name.find( ".seen." ) != std::string::npos || name == "dimensions" ) {
            gone.push_back( e.path() );
        }
    }
    for( const std::filesystem::path &p : gone ) {
        std::filesystem::remove_all( p );
    }
}

// What a submap holds, as a save would write it.
std::string submap_text( const submap *sm )
{
    if( sm == nullptr ) {
        return "null";
    }
    std::ostringstream os;
    JsonOut jsout( os );
    jsout.start_object();
    sm->store( jsout );
    jsout.end_object();
    return os.str();
}

// A drop of state into the trace: the answers for a block of quads.
void probe_block( std::string &trace, const tripoint_abs_omt &base, int radius )
{
    for( int z : { -2, 0, 1 } ) {
        for( int y = -radius; y <= radius; ++y ) {
            for( int x = -radius; x <= radius; ++x ) {
                const tripoint_abs_omt omt = base + tripoint( x, y, 0 );
                const tripoint_abs_sm sm( project_to<coords::sm>( omt ).xy(), z );
                trace += MAPBUFFER.submap_exists_approx( sm ) ? 'a' : '-';
                trace += overmap_buffer.is_omt_generated( tripoint_abs_omt( omt.xy(), z ) ) ? 'g' : '-';
                trace += MAPBUFFER.submap_exists( sm + point( 1, 1 ) ) ? 'e' : '-';
            }
        }
    }
    trace += '\n';
}

// The whole bubble's submaps, as text.
void probe_bubble( std::string &trace )
{
    map &here = get_map();
    const tripoint_abs_sm origin = here.get_abs_sub();
    uint64_t h = 1469598103934665603ULL;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int y = 0; y < here.getmapsize(); ++y ) {
            for( int x = 0; x < here.getmapsize(); ++x ) {
                const tripoint_abs_sm p( origin.x() + x, origin.y() + y, z );
                const std::string text = submap_text( MAPBUFFER.lookup_submap( p ) );
                if( std::getenv( "CATA_SAVE_E_DUMP" ) != nullptr ) {
                    // full text instead of a hash, to find a difference
                    trace += p.to_string() + " " + text + "\n";
                }
                for( char c : text ) {
                    h = ( h ^ static_cast<unsigned char>( c ) ) * 1099511628211ULL;
                }
            }
        }
    }
    trace += string_format( "bubble %s %016llx\n", origin.to_string(),
                            static_cast<unsigned long long>( h ) );
}

// Where the scenes start: the middle of overmap (0,0), away from other overmaps.
tripoint_abs_omt home()
{
    return tripoint_abs_omt( 90, 90, 0 );
}

// Drop overmaps and submaps from memory and read the world back from disk
// (what a save and load does to the map). The cache is dropped with it.
void reload_world( const tripoint_abs_omt &where, bool drop_overmaps = true )
{
    if( drop_overmaps ) {
        overmap_buffer.clear();
    }
    MAPBUFFER.clear();
    get_map() = map();
    // place_player_overmap keeps the avatar's spot in the bubble: put it in
    // the middle, whatever it was before.
    get_avatar().set_pos_abs_only( project_to<coords::ms>( get_map().get_abs_sub() ) +
                                   tripoint( HALF_MAPSIZE_X, HALF_MAPSIZE_Y, 0 ) );
    g->place_player_overmap( where );
    REQUIRE( project_to<coords::omt>( get_avatar().pos_abs() ) == where );
}

struct scenario_result {
    std::string trace;
    std::map<std::string, std::string> files;
    save_e::missing_counters counters;
};

// The scenario: generate new ground, save, come back, look far away, place a
// special (is_omt_generated sweeps), save and reload, more turns.
scenario_result run_scenario( bool cache_on, const rng_engines_snapshot &rng_start )
{
    missing_switch sw( cache_on );
    scenario_result r;
    const time_point turn_start = calendar::turn;
    save_e::reset_missing_stats();
    // Load the saved world (mapgen on the way draws random numbers).
    rng_restore_engines( rng_start );
    reload_world( home() );
    const tripoint_abs_omt start = project_to<coords::omt>( get_avatar().pos_abs() );
    r.trace += string_format( "start %s at %s\n", start.to_string(), get_avatar().pos_bub().to_string() );

    probe_bubble( r.trace );
    probe_block( r.trace, start, 6 );
    // Walk east into new ground, one OMT at a time for a while, then in jumps.
    for( int step = 1; step <= 12; ++step ) {
        g->place_player_overmap( start + point( step < 6 ? step : 6 + ( step - 6 ) * 4, 0 ) );
        probe_bubble( r.trace );
        r.trace += string_format( "rng %d\n", rng( 0, 1 << 30 ) );
    }
    get_map().add_item( get_avatar().pos_bub() + point( 1, 0 ), item( itype_rock ) );
    REQUIRE( g->save() );
    probe_block( r.trace, start, 8 );
    // A few turns where we are.
    for( int i = 0; i < 3; ++i ) {
        calendar::turn += 1_turns;
        get_map().process_fields();
        r.trace += string_format( "rng %d\n", rng( 0, 1 << 30 ) );
    }
    // Back home: quads written by the save are read again.
    g->place_player_overmap( start );
    probe_bubble( r.trace );
    // Something far away (an NPC or a vehicle being loaded).
    {
        tinymap far;
        far.load( start + tripoint( 40, 40, 0 ), false );
        r.trace += submap_text( MAPBUFFER.lookup_submap( project_to<coords::sm>( start + tripoint( 40, 40,
                                0 ) ) ) ).substr( 0, 200 ) + "\n";
    }
    probe_block( r.trace, start + point( 40, 40 ), 3 );
    REQUIRE( g->save() );
    probe_block( r.trace, start + point( 40, 40 ), 3 );
    // Save and reload: cold cache, everything read back from disk.
    reload_world( start + point( 3, 0 ) );
    probe_bubble( r.trace );
    probe_block( r.trace, start, 8 );
    g->place_player_overmap( start + point( 26, 0 ) );
    probe_bubble( r.trace );
    REQUIRE( g->save() );
    r.trace += string_format( "rng %d %d\n", rng( 0, 1 << 30 ), rng_bits() & 0xffff );
    r.files = logical_files();
    r.counters = save_e::missing_stats();
    calendar::turn = turn_start;
    return r;
}

// Runs the scenario in a child process (a fresh game: no state carried over
// from earlier runs, such as unique NPCs already placed) with the given
// environment, and returns what it wrote: the trace, then one line per file.
std::string run_child( const std::string &env, bool compressed )
{
    const std::string out = "save_e_child.out";
    std::remove( out.c_str() );
    // this test binary (read the link here: in the child, /proc/self/exe is env)
    const std::string self = std::filesystem::read_symlink( "/proc/self/exe" ).string();
    // CATA_SAVE_E_TEST=name in env picks another child test
    std::string test = "save_e_scenario_child";
    const size_t at = env.find( "CATA_SAVE_E_TEST=" );
    if( at != std::string::npos ) {
        test = env.substr( at + 17, env.find( ' ', at ) - ( at + 17 ) );
    }
    const std::string cmd = "env " + env + " CATA_SAVE_E_OUT=" + out + " CATA_SAVE_E_COMPRESSED=" +
                            ( compressed ? "1" : "0" ) + " '" + self +
                            "' --rng-seed 1 " + test + " > save_e_child.log 2>&1";
    CAPTURE( cmd );
    const int rc = std::system( cmd.c_str() );
    if( rc != 0 ) {
        std::ifstream log( "save_e_child.log" );
        const std::string text( ( std::istreambuf_iterator<char>( log ) ), {} );
        CAPTURE( text.size() > 4000 ? text.substr( text.size() - 4000 ) : text );
        CHECK( rc == 0 );
    }
    std::ifstream in( out );
    std::string result( ( std::istreambuf_iterator<char>( in ) ), {} );
    std::remove( out.c_str() );
    return result;
}

// The value of "key N" in a child's output.
long child_number( const std::string &text, const std::string &key )
{
    const size_t at = text.find( "\n" + key + " " );
    return at == std::string::npos ? -1 : std::atol( text.c_str() + at + key.size() + 2 );
}

// Everything but the counter lines, which differ by design.
std::string child_state( const std::string &text )
{
    const size_t at = text.find( "\ncounters\n" );
    return at == std::string::npos ? text : text.substr( 0, at );
}

void check_scenario_equivalence( bool compressed )
{
#if !defined(__linux__)
    WARN( "skipped: needs /proc/self/exe to start a child test process" );
    return;
#endif
    const std::string off = run_child( "CATA_SAVE_E_MISSING=0", compressed );
    const std::string on = run_child( "CATA_SAVE_E_MISSING=1", compressed );
    CAPTURE( compressed );
    REQUIRE( off.find( "\nfiles\n" ) != std::string::npos );
    REQUIRE( on.find( "\nfiles\n" ) != std::string::npos );
    CHECK( child_number( off, "from_cache" ) == 0 );
    CHECK( child_number( on, "from_cache" ) > 0 );
    CHECK( child_number( on, "disk" ) < child_number( off, "disk" ) );
    // Same answers, same submaps, same draws, same files, in the same order.
    const std::string a = child_state( off );
    const std::string b = child_state( on );
    if( a != b ) {
        size_t i = 0;
        while( i < a.size() && i < b.size() && a[i] == b[i] ) {
            ++i;
        }
        CAPTURE( i, a.substr( i > 200 ? i - 200 : 0, 400 ), b.substr( i > 200 ? i - 200 : 0, 400 ) );
        CHECK( a == b );
    }
}

} // namespace

TEST_CASE( "save_e_missing_cache_equivalence_compressed", "[save_e][save]" )
{
    check_scenario_equivalence( true );
}

TEST_CASE( "save_e_missing_cache_equivalence_uncompressed", "[save_e][save]" )
{
    check_scenario_equivalence( false );
}

// Each way a quad can appear on disk after the cache said it was missing.
static void check_invalidation( bool compressed )
{
    compression_switch comp( compressed );
    missing_switch sw( true );
    verify_switch verify( true );
    cache_verify::reset_counts();
    clear_avatar();
    wipe_map_files();
    reload_world( home(), false );
    REQUIRE( g->save() );
    const tripoint_abs_omt start = project_to<coords::omt>( get_avatar().pos_abs() );

    // A quad never generated: missing, asked twice (the second from the cache).
    const tripoint_abs_omt far = start + point( 30, 0 );
    const tripoint_abs_sm far_sm = project_to<coords::sm>( far );
    save_e::reset_missing_stats();
    CHECK_FALSE( MAPBUFFER.submap_exists_approx( far_sm ) );
    CHECK_FALSE( MAPBUFFER.submap_exists_approx( far_sm ) );
    CHECK( save_e::missing_stats().answered_from_cache >= 1 );
    // A neighbour in the same region: the region's entry list answers.
    const tripoint_abs_omt near_far = far + point( 1, 0 );
    if( project_to<coords::seg>( near_far ) == project_to<coords::seg>( far ) ) {
        save_e::reset_missing_stats();
        CHECK_FALSE( MAPBUFFER.submap_exists_approx( project_to<coords::sm>( near_far ) ) );
        CHECK( save_e::missing_stats().answered_from_cache == 1 );
    }

    // Generate it (mapgen asks submap_exists on every level), put something
    // in it so it is not uniform, save: it is on disk now.
    {
        tinymap tm;
        tm.load( far, false );
        tm.add_item( tripoint_omt_ms( 5, 5, 0 ), item( itype_rock ) );
    }
    REQUIRE( g->save() );
    // Saved and evicted (outside the bubble): read from disk, not "missing".
    CHECK( MAPBUFFER.submap_exists_approx( far_sm ) );
    CHECK( MAPBUFFER.lookup_submap( far_sm ) != nullptr );
    CHECK( !MAPBUFFER.lookup_submap( far_sm )->get_items( point_sm_ms( 5, 5 ) ).empty() );

    // Dimension / world change drops it: clear() (place_player_overmap after a
    // dimension change, world load) and the context check.
    CHECK( MAPBUFFER.disk_index_size() > 0 );
    MAPBUFFER.clear();
    CHECK( MAPBUFFER.disk_index_size() == 0 );
    reload_world( start, false );
    // Turning it off and on drops it.
    CHECK_FALSE( MAPBUFFER.submap_exists_approx( project_to<coords::sm>( start + point( 33, 7 ) ) ) );
    CHECK( MAPBUFFER.disk_index_size() > 0 );
    save_e::set_missing_cache( false );
    CHECK( MAPBUFFER.disk_index_size() == 0 );
    save_e::set_missing_cache( true );

    CHECK( cache_verify::check_count() > 0 );
    CHECK( cache_verify::mismatch_count() == 0 );
    clear_overmaps();
}

TEST_CASE( "save_e_missing_cache_invalidation_compressed", "[save_e][save]" )
{
    check_invalidation( true );
}

TEST_CASE( "save_e_missing_cache_invalidation_uncompressed", "[save_e][save]" )
{
    check_invalidation( false );
}

// Verify mode over the whole scenario: no mismatch, and the same game as
// without verification.
TEST_CASE( "save_e_missing_cache_verify_scenario", "[save_e][save][cache_verify]" )
{
#if !defined(__linux__)
    WARN( "skipped: needs /proc/self/exe to start a child test process" );
    return;
#endif
    const std::string plain = run_child( "CATA_SAVE_E_MISSING=1", true );
    const std::string verified = run_child( "CATA_SAVE_E_MISSING=1 CATA_VERIFY_CACHES=1", true );
    REQUIRE( plain.find( "\nfiles\n" ) != std::string::npos );
    CHECK( child_number( verified, "verify_checks" ) > 0 );
    CHECK( child_number( verified, "verify_mismatches" ) == 0 );
    CHECK( child_state( plain ) == child_state( verified ) );
}

// The scenario, in a child process started by the tests above: writes the
// trace, every map and overmap file's content hash, and the counters to
// $CATA_SAVE_E_OUT.
TEST_CASE( "save_e_scenario_child", "[.][save_e_child]" )
{
    const char *out = std::getenv( "CATA_SAVE_E_OUT" );
    REQUIRE( out != nullptr );
    const char *comp_env = std::getenv( "CATA_SAVE_E_COMPRESSED" );
    compression_switch comp( comp_env == nullptr || *comp_env != '0' );
    cache_verify::reset_counts();
    clear_avatar();
    // Start from a world with nothing saved.
    wipe_map_files();
    rng_set_engine_seed( 4321 );
    reload_world( home() );
    REQUIRE( g->save() );
    const scenario_result r = run_scenario( save_e::missing_cache_enabled(), rng_snapshot_engines() );
    std::ofstream o( out, std::ios::binary );
    o << r.trace << "\nfiles\n";
    for( const auto &f : r.files ) {
        uint64_t h = 1469598103934665603ULL;
        for( char c : f.second ) {
            h = ( h ^ static_cast<unsigned char>( c ) ) * 1099511628211ULL;
        }
        o << f.first << " " << f.second.size() << " " << h << "\n";
    }
    o << "\ncounters\n";
    o << "from_cache " << r.counters.answered_from_cache << "\n";
    o << "disk " << r.counters.stats + r.counters.zzip_loads << "\n";
    o << "verify_checks " << cache_verify::check_count() << "\n";
    o << "verify_mismatches " << cache_verify::mismatch_count() << "\n";
}

// ------------------------------------------------------------------------------------------------
// Measurement: how often the questions go to disk, and what they cost.
//   ./tests/cata_test "perf_save_e_missing"
// CATA_PERF_SAVE_E_REPS=N (default 5) interleaved repetitions, off and on.

namespace
{

struct scene_numbers {
    double ms = 0;
    save_e::missing_counters c;
};

// One scene from the saved snapshot: the time and the counters.
template<typename F>
scene_numbers time_scene( bool cache_on, const std::filesystem::path &snap, F &&scene )
{
    restore( snap );
    reload_world( home() );
    missing_switch sw( cache_on );
    save_e::reset_missing_stats();
    const auto t0 = std::chrono::steady_clock::now();
    scene();
    const auto t1 = std::chrono::steady_clock::now();
    scene_numbers n;
    n.ms = std::chrono::duration<double, std::milli>( t1 - t0 ).count();
    n.c = save_e::missing_stats();
    return n;
}

double pct( std::vector<double> v, double p )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( p * ( v.size() - 1 ) + 0.5 ) );
    return v[i];
}

} // namespace

TEST_CASE( "perf_save_e_missing", "[.][perf][save_e]" )
{
    const char *reps_env = std::getenv( "CATA_PERF_SAVE_E_REPS" );
    const int reps = reps_env ? std::max( 1, std::atoi( reps_env ) ) : 5;
    const std::filesystem::path scratch = std::filesystem::u8path( PATH_INFO::user_dir() ) /
                                          "save_e_perf";
    for( bool compressed : { true, false } ) {
        compression_switch comp( compressed );
        clear_avatar();
        wipe_map_files();
        reload_world( home() );
        // Some explored ground around home, saved: the region files exist.
        for( int i = 1; i <= 4; ++i ) {
            g->place_player_overmap( home() + point( i * 5, 0 ) );
        }
        g->place_player_overmap( home() );
        REQUIRE( g->save() );
        snapshot( scratch / "s0" );

        struct scene {
            const char *name;
            std::function<void()> run;
        };
        const std::vector<scene> scenes = {
            { "reload world from disk", []() {
                    // what game::load's load_map does: cold, everything from disk
                    reload_world( home() );
                }
            },
            { "walk 12 OMTs into new ground", []() {
                    for( int i = 1; i <= 12; ++i ) {
                        g->place_player_overmap( home() + point( 20 + i, 3 ) );
                    }
                }
            },
            { "teleport 4x into new ground", []() {
                    for( int i = 1; i <= 4; ++i ) {
                        g->place_player_overmap( home() + point( 20 + 12 * i, -30 ) );
                    }
                }
            },
            { "mapgen questions, 25x25 new OMTs", []() {
                    // what map::generate and loadn ask before generating: every
                    // submap of every level, none of them on disk yet
                    int n = 0;
                    for( int y = 0; y < 25; ++y ) {
                        for( int x = 0; x < 25; ++x ) {
                            const tripoint_abs_sm base = project_to<coords::sm>( home() + point( -60 + x, 40 + y ) );
                            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                                for( const point &d : {
                                         point::zero, point::south, point::east, point::south_east
                                     } ) {
                                    n += MAPBUFFER.submap_exists( tripoint_abs_sm( base.xy() + d, z ) );
                                }
                            }
                        }
                    }
                    REQUIRE( n == 0 );
                }
            },
            { "is_omt_generated 60x60 sweep", []() {
                    int n = 0;
                    for( int y = -30; y < 30; ++y ) {
                        for( int x = -30; x < 30; ++x ) {
                            n += overmap_buffer.is_omt_generated( home() + point( x, y ) );
                        }
                    }
                    REQUIRE( n > 0 );
                }
            },
            { "load far tinymaps x20", []() {
                    for( int i = 0; i < 20; ++i ) {
                        tinymap tm;
                        tm.load( home() + point( -40 - i * 2, 25 ), false );
                    }
                }
            },
        };
        const char *only = std::getenv( "CATA_PERF_SAVE_E_SCENE" );
        for( const scene &s : scenes ) {
            if( only != nullptr && std::string( s.name ).find( only ) == std::string::npos ) {
                continue;
            }
            std::vector<double> off_ms;
            std::vector<double> on_ms;
            scene_numbers off_n;
            scene_numbers on_n;
            for( int r = 0; r < reps; ++r ) {
                // interleaved, alternating which goes first
                for( int k = 0; k < 2; ++k ) {
                    const bool on = ( k == 1 ) != ( r % 2 == 1 );
                    scene_numbers n = time_scene( on, scratch / "s0", s.run );
                    ( on ? on_ms : off_ms ).push_back( n.ms );
                    ( on ? on_n : off_n ) = n;
                }
            }
            printf( "%s | %-30s | off p50 %8.1f p95 %8.1f max %8.1f ms | on p50 %8.1f p95 %8.1f max %8.1f ms\n",
                    compressed ? "zzip " : "plain", s.name, pct( off_ms, 0.5 ), pct( off_ms, 0.95 ),
                    pct( off_ms, 1.0 ), pct( on_ms, 0.5 ), pct( on_ms, 0.95 ), pct( on_ms, 1.0 ) );
            printf( "      |   off: asked-from-disk stats %ld zzip loads %ld missing %ld | on: stats %ld zzip loads %ld missing %ld from cache %ld regions %ld\n",
                    off_n.c.stats, off_n.c.zzip_loads, off_n.c.found_missing, on_n.c.stats,
                    on_n.c.zzip_loads, on_n.c.found_missing, on_n.c.answered_from_cache,
                    on_n.c.regions_indexed );
        }
    }
    std::filesystem::remove_all( scratch );
    clear_overmaps();
}

// game::load( const save_t & ) is private; reach it the standard way (explicit
// instantiation may name private members) instead of changing game.h for a test.
namespace
{
struct game_load_tag {
    using type = bool ( game::* )( const save_t & );
    friend type get( game_load_tag );
};
template<typename Tag, typename Tag::type M>
struct private_member {
    friend typename Tag::type get( Tag ) {
        return M;
    }
};
template struct private_member<game_load_tag, &game::load>;
} // namespace

// ------------------------------------------------------------------------------------------------
// Save load: game::load on a small save, timed, for profiling (perf record).
//   ./tests/cata_test --mods=... "perf_save_e_load"
// CATA_PERF_SAVE_E_LOADS=N loads (default 10).
TEST_CASE( "perf_save_e_load", "[.][perf][save_e]" )
{
    const char *n_env = std::getenv( "CATA_PERF_SAVE_E_LOADS" );
    const int loads = n_env ? std::max( 1, std::atoi( n_env ) ) : 10;
    clear_avatar();
    avatar &u = get_avatar();
    u.name = "Perf Loader";
    u.set_save_id( "Perf Loader" );
    // Some explored ground, a few items carried and on the ground.
    for( int i = 1; i <= 3; ++i ) {
        g->place_player_overmap( project_to<coords::omt>( u.pos_abs() ) + point( 4, 0 ) );
    }
    for( int i = 0; i < 60; ++i ) {
        u.i_add( item( itype_rock ) );
        get_map().add_item( u.pos_bub() + point( 1 + i % 5, 1 ), item( itype_rock ) );
    }
    REQUIRE( g->save() );
    const save_t save = save_t::from_save_id( u.get_save_id() );
    // Interleaved: each round loads once per configuration, in a rotating order.
    struct config {
        const char *name;
        bool overmap_fast;
        bool actualize_fast;
        bool missing_cache;
        std::vector<double> ms;
    };
    std::vector<config> configs = {
        { "reference (all off)", false, false, false, {} },
        { "overmap load fast path", true, false, false, {} },
        { "+ map load fast path", true, true, false, {} },
        { "+ known-missing cache", true, true, true, {} },
    };
    // CATA_PERF_SAVE_E_LOAD_ONLY=k: only configuration k (for a profile)
    if( const char *only = std::getenv( "CATA_PERF_SAVE_E_LOAD_ONLY" ) ) {
        const size_t k = std::min<size_t>( std::atoi( only ), configs.size() - 1 );
        configs = { configs[k] };
    }
    const bool old_fast = save_e::actualize_fastpath;
    const bool old_om_fast = save_e::overmap_load_fastpath;
    const bool old_cache = save_e::missing_cache_enabled();
    for( int i = 0; i < loads; ++i ) {
        for( size_t k = 0; k < configs.size(); ++k ) {
            config &c = configs[( i + k ) % configs.size()];
            save_e::actualize_fastpath = c.actualize_fast;
            save_e::overmap_load_fastpath = c.overmap_fast;
            save_e::set_missing_cache( c.missing_cache );
            // as from the main menu: nothing of the world in memory
            overmap_buffer.clear();
            MAPBUFFER.clear();
            get_map() = map();
            const auto t0 = std::chrono::steady_clock::now();
            REQUIRE( ( ( *g ).*get( game_load_tag() ) )( save ) );
            c.ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count() );
        }
    }
    save_e::actualize_fastpath = old_fast;
    save_e::overmap_load_fastpath = old_om_fast;
    save_e::set_missing_cache( old_cache );
    for( const config &c : configs ) {
        printf( "game::load x%d, %-40s p50 %7.1f p95 %7.1f p99 %7.1f max %7.1f ms\n", loads, c.name,
                pct( c.ms, 0.5 ), pct( c.ms, 0.95 ), pct( c.ms, 0.99 ), pct( c.ms, 1.0 ) );
    }
    clear_avatar();
    clear_overmaps();
}

// ------------------------------------------------------------------------------------------------
// Save cost after exploring: g->save() and its map parts, by overmaps loaded.
//   ./tests/cata_test "perf_save_e_explore"
// CATA_PERF_SAVE_E_OVERMAPS=N explores N x N overmaps (default 3); CATA_PERF_SAVE_E_REPS saves (default 5).
TEST_CASE( "perf_save_e_explore", "[.][perf][save_e]" )
{
    const char *n_env = std::getenv( "CATA_PERF_SAVE_E_OVERMAPS" );
    const int side = n_env ? std::max( 1, std::atoi( n_env ) ) : 3;
    const char *reps_env = std::getenv( "CATA_PERF_SAVE_E_REPS" );
    const int reps = reps_env ? std::max( 1, std::atoi( reps_env ) ) : 5;
    clear_avatar();
    wipe_map_files();
    reload_world( home() );
    // Visit the middle of each overmap (generates it and the ground there).
    for( int y = 0; y < side; ++y ) {
        for( int x = 0; x < side; ++x ) {
            g->place_player_overmap( tripoint_abs_omt( x * OMAPX + OMAPX / 2, y * OMAPY + OMAPY / 2, 0 ) );
            for( int s = 1; s <= 3; ++s ) {
                g->place_player_overmap( tripoint_abs_omt( x * OMAPX + OMAPX / 2 + s * 2,
                                         y * OMAPY + OMAPY / 2, 0 ) );
            }
        }
    }
    REQUIRE( g->save() );
    // Interleaved: the overmap save fast path off and on, rotating which goes first.
    std::vector<double> total[2];
    std::vector<double> overmaps[2];
    std::vector<double> maps[2];
    const bool old = save_e::overmap_save_fastpath;
    const bool old_split = save_e::overmap_save_split;
    for( int r = 0; r < reps; ++r ) {
        for( int k = 0; k < 2; ++k ) {
            // CATA_PERF_SAVE_E_ONLY_ON=1: fast path on in every round (for a profile)
            const int on = std::getenv( "CATA_PERF_SAVE_E_ONLY_ON" ) ? 1 : ( r + k ) % 2;
            save_e::overmap_save_fastpath = on == 1;
            save_e::overmap_save_split = on == 1;
            // A few turns pass between saves, as in play.
            calendar::turn += 10_turns;
            auto t0 = std::chrono::steady_clock::now();
            REQUIRE( g->save() );
            total[on].push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count() );
            t0 = std::chrono::steady_clock::now();
            overmap_buffer.save();
            overmaps[on].push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count() );
            t0 = std::chrono::steady_clock::now();
            MAPBUFFER.save();
            maps[on].push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count() );
        }
    }
    save_e::overmap_save_fastpath = old;
    save_e::overmap_save_split = old_split;
    size_t submaps = 0;
    for( auto it = MAPBUFFER.begin(); it != MAPBUFFER.end(); ++it ) {
        ++submaps;
    }
    for( int on = 0; on < 2; ++on ) {
        printf( "%dx%d overmaps explored (%zu submaps in memory), overmap save fast path + split %s: g->save p50 %.1f p95 %.1f p99 %.1f max %.1f ms | overmap_buffer.save p50 %.1f p95 %.1f max %.1f | MAPBUFFER.save p50 %.1f p95 %.1f max %.1f\n",
                side, side, submaps, on ? "on " : "off", pct( total[on], 0.5 ), pct( total[on], 0.95 ),
                pct( total[on], 0.99 ), pct( total[on], 1.0 ), pct( overmaps[on], 0.5 ), pct( overmaps[on], 0.95 ),
                pct( overmaps[on], 1.0 ), pct( maps[on], 0.5 ), pct( maps[on], 0.95 ), pct( maps[on], 1.0 ) );
    }
    clear_overmaps();
}

// ------------------------------------------------------------------------------------------------
// Map load fast path (map::actualize, the phase change pass of map::loadn):
// a patch with every kind of tile those steps act on is saved, left for a
// season and a half, and loaded back (actualize runs on load); the patch,
// the random draws and the saved files must be the same with the fast path
// on and off. Each mode in its own child process.
static const furn_str_id furn_f_plant_seed( "f_plant_seed" );
static const ter_str_id ter_t_tree_apple_harvested( "t_tree_apple_harvested" );
static const ter_str_id ter_t_tree_maple_tapped( "t_tree_maple_tapped" );
static const ter_str_id ter_t_water_sh( "t_water_sh" );
static const ter_str_id ter_t_dirt( "t_dirt" );
static const trap_str_id tr_funnel( "tr_funnel" );
static const itype_id itype_seed_tomato( "seed_tomato" );
static const itype_id itype_bucket( "bucket" );
static const field_type_str_id field_fd_blood( "fd_blood" );

TEST_CASE( "save_e_actualize_child", "[.][save_e_child]" )
{
    const char *out = std::getenv( "CATA_SAVE_E_OUT" );
    REQUIRE( out != nullptr );
    const char *comp_env = std::getenv( "CATA_SAVE_E_COMPRESSED" );
    compression_switch comp( comp_env == nullptr || *comp_env != '0' );
    clear_avatar();
    wipe_map_files();
    rng_set_engine_seed( 9876 );
    reload_world( home() );
    map &here = get_map();
    // A patch two OMTs east of the avatar (left behind when we go away).
    const tripoint_bub_ms base = get_avatar().pos_bub() + point( 2 * 24, 0 );
    for( int i = 0; i < 24; ++i ) {
        const tripoint_bub_ms p = base + point( i % 12, i / 12 * 2 );
        here.ter_set( p, ter_t_dirt );
        switch( i % 6 ) {
            case 0:
                here.furn_set( p, furn_f_plant_seed );
                here.add_item( p, item( itype_seed_tomato, calendar::turn ) );
                break;
            case 1:
                here.ter_set( p, ter_t_tree_apple_harvested );
                break;
            case 2:
                here.ter_set( p, ter_t_tree_maple_tapped );
                break;
            case 3:
                here.set_radiation( p, 20 + i );
                break;
            case 4:
                here.add_field( p, field_fd_blood, 2 );
                break;
            case 5:
                here.trap_set( p, tr_funnel );
                here.add_item( p, item( itype_bucket ) );
                break;
        }
        here.ter_set( p + point( 0, 1 ), ter_t_water_sh );
    }
    const tripoint_abs_omt patch = project_to<coords::omt>( here.get_abs( base ) );
    REQUIRE( g->save() );
    // Away (the patch is saved and leaves memory), a season and a half passes.
    g->place_player_overmap( home() + point( 0, 40 ) );
    REQUIRE( g->save() );
    calendar::turn += 140_days;
    // Back: the patch is read from disk and actualized.
    g->place_player_overmap( home() );
    std::ofstream o( out, std::ios::binary );
    for( int dx = 0; dx <= 1; ++dx ) {
        const tripoint_abs_sm sm = project_to<coords::sm>( patch ) + point( dx, 0 );
        o << sm.to_string() << " " << submap_text( MAPBUFFER.lookup_submap( sm ) ) << "\n";
    }
    o << "rng " << rng( 0, 1 << 30 ) << "\n";
    // A few turns there, then save.
    for( int i = 0; i < 5; ++i ) {
        calendar::turn += 1_turns;
        here.process_fields();
        here.process_items();
    }
    o << "rng " << rng( 0, 1 << 30 ) << "\n";
    REQUIRE( g->save() );
    for( const auto &f : logical_files() ) {
        uint64_t h = 1469598103934665603ULL;
        for( char c : f.second ) {
            h = ( h ^ static_cast<unsigned char>( c ) ) * 1099511628211ULL;
        }
        o << f.first << " " << f.second.size() << " " << h << "\n";
    }
}

TEST_CASE( "save_e_actualize_fastpath_equivalence", "[save_e][save]" )
{
#if !defined(__linux__)
    WARN( "skipped: needs /proc/self/exe to start a child test process" );
    return;
#endif
    for( bool compressed : { true, false } ) {
        const std::string on = run_child( "CATA_SAVE_E_TEST=save_e_actualize_child", compressed );
        const std::string off = run_child( "CATA_SAVE_E_TEST=save_e_actualize_child CATA_NO_LOAD_ACTUALIZE_FASTPATH=1",
                                           compressed );
        CAPTURE( compressed );
        REQUIRE( on.find( "rng " ) != std::string::npos );
        // the patch was really worked on: fruit back, sap, blood gone or aged
        CHECK( on.find( "t_tree_apple\"" ) != std::string::npos );
        if( on != off ) {
            size_t i = 0;
            while( i < on.size() && i < off.size() && on[i] == off[i] ) {
                ++i;
            }
            CAPTURE( i, on.substr( i > 200 ? i - 200 : 0, 400 ), off.substr( i > 200 ? i - 200 : 0, 400 ) );
            CHECK( on == off );
        }
    }
}

// Overmap load fast path: the same overmaps read from the same files with it
// on and off hold the same terrain and the same map data summaries (the same
// placeholder entry, or a summary with the same bits).
TEST_CASE( "save_e_overmap_load_fastpath_equivalence", "[save_e][save]" )
{
    for( bool compressed : { true, false } ) {
        compression_switch comp( compressed );
        clear_avatar();
        wipe_map_files();
        reload_world( home() );
        // Some walking, so that real (non-placeholder) summaries exist too.
        for( int i = 1; i <= 3; ++i ) {
            g->place_player_overmap( home() + point( i * 3, 0 ) );
        }
        REQUIRE( g->save() );
        const bool old = save_e::overmap_load_fastpath;
        std::string seen[2];
        for( int k = 0; k < 2; ++k ) {
            save_e::overmap_load_fastpath = k == 1;
            // read the overmaps back from the files (the map stays as it is)
            overmap_buffer.clear();
            std::string &out = seen[k];
            uint64_t h = 1469598103934665603ULL;
            const auto mix = [&h]( uint64_t v ) {
                h = ( h ^ v ) * 1099511628211ULL;
            };
            int real = 0;
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                for( int y = 0; y < OMAPY; ++y ) {
                    for( int x = 0; x < OMAPX; ++x ) {
                        const tripoint_abs_omt p( x, y, z );
                        mix( overmap_buffer.ter( p ).to_i() );
                        const std::shared_ptr<map_data_summary> s = overmap_buffer.get_omt_summary( p );
                        if( !s ) {
                            mix( 0 );
                        } else if( s->placeholder ) {
                            mix( reinterpret_cast<uintptr_t>( s.get() ) );
                        } else {
                            ++real;
                            mix( std::hash<std::bitset<24 * 24>>()( s->passable ) );
                        }
                    }
                }
            }
            out = string_format( "%016llx real %d", static_cast<unsigned long long>( h ), real );
        }
        save_e::overmap_load_fastpath = old;
        CAPTURE( compressed );
        CHECK( seen[0] == seen[1] );
        CHECK( seen[1].find( "real 0" ) == std::string::npos );
    }
    clear_overmaps();
}

// Overmap save fast path: the text written for each overmap is the same, byte
// for byte, with it on and off.
TEST_CASE( "save_e_overmap_save_fastpath_equivalence", "[save_e][save]" )
{
    clear_avatar();
    reload_world( home(), false );
    for( int i = 1; i <= 3; ++i ) {
        g->place_player_overmap( home() + point( i * 3, 0 ) );
    }
    // real (non-placeholder) summaries, as a changed map leaves behind
    for( int i = 0; i < 5; ++i ) {
        overmap_buffer.set_passable( project_to<coords::ms>( home() + point( i, 2 * i ) ) + tripoint( i, 3, 0 ),
                                     false );
    }
    const bool old = save_e::overmap_save_fastpath;
    const bool old_split = save_e::overmap_save_split;
    int compared = 0;
    int with_real_summaries = 0;
    for( int y = -1; y <= 1; ++y ) {
        for( int x = -1; x <= 1; ++x ) {
            overmap *om = overmap_buffer.get_existing( point_abs_om( x, y ) );
            if( om == nullptr ) {
                continue;
            }
            // reference: both off; then each combination of the in-place read
            // and the split (terrain part on a worker)
            save_e::overmap_save_fastpath = false;
            save_e::overmap_save_split = false;
            const overmap::save_job off = om->prepare_save();
            overmap::save_job on;
            for( int c = 1; c < 4; ++c ) {
                save_e::overmap_save_fastpath = ( c & 1 ) != 0;
                save_e::overmap_save_split = ( c & 2 ) != 0;
                on = om->prepare_save();
                CAPTURE( x, y, c );
                CHECK( off.terrain == on.terrain );
                CHECK( off.view == on.view );
            }
            with_real_summaries += on.terrain.find( "\"map_data\":[[" ) != std::string::npos;
            ++compared;
        }
    }
    save_e::overmap_save_fastpath = old;
    save_e::overmap_save_split = old_split;
    CHECK( compared > 0 );
    // the walk left real (non-placeholder) summaries somewhere
    CHECK( with_real_summaries > 0 );
}
