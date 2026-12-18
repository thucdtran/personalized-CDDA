#include "perf_hooks.h"

#include <algorithm>
#include <map>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "creature_tracker.h"
#include "field.h"
#include "field_type.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_scale_constants.h"
#include "npc.h"
#include "cata_path.h"
#include "filesystem.h"
#include "input_recorder.h"
#include "op_census.h"
#include "output.h"
#include "path_info.h"
#include "perf.h"
#include "string_formatter.h"
#include "translations.h"
#include "uilist.h"

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
#include <csignal>
#define CATA_PERF_HOOKS_SIGNALS
#endif

namespace perf_hooks
{
namespace
{

using clock = std::chrono::steady_clock;

const char *const turn_timer_name = "Game Turn";

std::atomic<bool> toggle_requested{ false };

struct window_state {
    bool open = false;
    clock::time_point wall_start;
    time_point game_start;
    std::vector<double> turn_ms;
    int slow_turns = 0;
};

window_state window;

int stall_ms_from_env()
{
    const char *v = std::getenv( "CATA_PERF_STALL_MS" );
    return v != nullptr ? std::max( 0, std::atoi( v ) ) : 0;
}

// set at startup, so the value is there before init() too (tests, perf_switches)
int stall_ms = stall_ms_from_env();

// Per-turn bookkeeping.
uint64_t turn_compute_before = 0;
bool turn_was_reset = false;

#if defined(CATA_PERF_HOOKS_SIGNALS)
extern "C" void on_sigusr1( int )
{
    toggle_requested.store( true, std::memory_order_relaxed );
}
#endif

cata_path perf_dir()
{
    return PATH_INFO::config_dir_path() / "perf";
}

std::string timestamp()
{
    const std::time_t now = std::time( nullptr );
    char buf[32];
    std::strftime( buf, sizeof( buf ), "%Y%m%d-%H%M%S", std::localtime( &now ) );
    return buf;
}

// What's loaded around the player: the things per-turn cost scales with.
// Walks every tile of the reality bubble, so only run it occasionally.
std::string scene_census()
{
    map &here = get_map();
    const tripoint_bub_ms u = get_avatar().pos_bub( here );
    struct field_stat {
        int tiles = 0;
        int64_t items_deep = 0;
    };
    std::map<std::string, field_stat> fields;
    int64_t items_top = 0;
    int64_t items_deep = 0;
    int item_tiles = 0;
    struct tile_stat {
        int deep;
        int top;
        tripoint_bub_ms p;
    };
    std::vector<tile_stat> heavy;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            int deep = 0;
            int top = 0;
            if( here.has_items( p ) ) {
                for( const item &it : here.i_at( p ) ) {
                    ++top;
                    deep += 1 + static_cast<int>( it.all_items_ptr().size() );
                }
                ++item_tiles;
                items_top += top;
                items_deep += deep;
                heavy.push_back( { deep, top, p } );
            }
            for( const auto &fe : here.field_at( p ) ) {
                if( !fe.second.is_field_alive() ) {
                    continue;
                }
                field_stat &fs = fields[fe.first.id().str()];
                ++fs.tiles;
                fs.items_deep += deep;
            }
        }
    }
    std::sort( heavy.begin(), heavy.end(), []( const tile_stat & a, const tile_stat & b ) {
        return a.deep > b.deep;
    } );
    int npcs = 0;
    for( npc &guy : g->all_npcs() ) {
        static_cast<void>( guy );
        ++npcs;
    }
    std::string out = string_format(
                          "scene census (reality bubble, all z-levels)\n"
                          "  monsters: %d   npcs: %d   vehicles: %d\n"
                          "  items: %lld top-level, %lld incl. nested, on %d tiles\n"
                          "  live fields (tiles / nested items on those tiles):\n",
                          static_cast<int>( get_creature_tracker().get_monsters_list().size() ), npcs,
                          static_cast<int>( here.get_vehicles().size() ),
                          static_cast<long long>( items_top ), static_cast<long long>( items_deep ), item_tiles );
    std::vector<std::pair<std::string, field_stat>> fv( fields.begin(), fields.end() );
    std::sort( fv.begin(), fv.end(), []( const auto & a, const auto & b ) {
        return a.second.tiles > b.second.tiles;
    } );
    for( const auto &[name, fs] : fv ) {
        out += string_format( "    %-28s %6d tiles  %8lld items\n", name, fs.tiles,
                              static_cast<long long>( fs.items_deep ) );
    }
    out += "  heaviest item tiles (nested count / top-level, offset from player):\n";
    for( size_t i = 0; i < std::min<size_t>( heavy.size(), 10 ); ++i ) {
        const tripoint_rel_ms d = heavy[i].p - u;
        out += string_format( "    %6d / %5d at (%d, %d, z%+d)\n", heavy[i].deep, heavy[i].top,
                              d.x(), d.y(), d.z() );
    }
    return out + "\n";
}

clock::time_point last_census;
bool census_done = false;

// The census for a stall report: the first stall, then at most every 30 s.
std::string maybe_census()
{
    const clock::time_point now = clock::now();
    if( census_done && now - last_census < std::chrono::seconds( 30 ) ) {
        return std::string();
    }
    census_done = true;
    last_census = now;
    return scene_census();
}

std::string write_report( const std::string &prefix, const std::string &body )
{
    const cata_path dir = perf_dir();
    assure_dir_exist( dir );
    // Avoid clobbering when several reports land within the same second.
    static int seq = 0;
    const cata_path file = dir / string_format( "%s-%s-%03d.txt", prefix, timestamp(), seq++ % 1000 );
    std::ofstream out( file.get_unrelative_path(), std::ios::binary );
    out << body;
    return file.generic_u8string();
}

std::string turn_summary( std::vector<double> ms )
{
    if( ms.empty() ) {
        return "turns: 0\n";
    }
    double total = 0;
    for( double v : ms ) {
        total += v;
    }
    std::sort( ms.begin(), ms.end() );
    return string_format(
               "turns: %zu  compute total: %.1f ms  mean: %.3f ms  p50: %.3f ms  p90: %.3f ms  p99: %.3f ms  max: %.3f ms\n",
               ms.size(), total, total / static_cast<double>( ms.size() ), ms[ms.size() / 2],
               ms[std::min( ms.size() - 1, ms.size() * 9 / 10 )],
               ms[std::min( ms.size() - 1, ms.size() * 99 / 100 )], ms.back() );
}

void open_window()
{
    window = window_state{};
    window.open = true;
    window.wall_start = clock::now();
    window.game_start = calendar::turn;
    cata_timer::reset_stats();
    turn_compute_before = 0;
    // census builds (make OP_CENSUS=1): the window is also an operation census
    CATA_OP_ONLY( op_census::begin_scene( "game-" + timestamp() ) );
}

std::string close_window()
{
    window.open = false;
    const double wall_s = std::chrono::duration<double>( clock::now() - window.wall_start ).count();
    std::string body = string_format( "CDDA profile window\n"
                                      "wall time: %.2f s   game time elapsed: %s\n",
                                      wall_s, to_string( calendar::turn - window.game_start ) );
    body += turn_summary( window.turn_ms );
    if( stall_ms > 0 ) {
        body += string_format( "turns over stall threshold (%d ms): %d\n", stall_ms, window.slow_turns );
    }
    body += "\nTime is compute time (input wait excluded). Children sorted by cost.\n\n";
    body += cata_timer::stats_report( 0.5 );
    body += "\n" + scene_census();
#if defined(CATA_OP_CENSUS)
    {
        const std::string json = op_census::end_scene();
        const cata_path dir = perf_dir();
        assure_dir_exist( dir );
        const cata_path file = dir / string_format( "census-%s.json", timestamp() );
        std::ofstream out( file.get_unrelative_path(), std::ios::binary );
        out << json;
        body += "\nOperation census: " + file.generic_u8string() +
                " (tools/perf/census_report.py turns it into tables)\n";
    }
#endif
    return write_report( "profile", body );
}

} // namespace

void init()
{
    if( std::getenv( "CATA_PERF_STALL_MS" ) != nullptr ) {
        stall_ms = stall_ms_from_env();
    }
#if defined(CATA_PERF_HOOKS_SIGNALS)
    std::signal( SIGUSR1, on_sigusr1 );
#endif
}

void poll()
{
    if( toggle_requested.exchange( false, std::memory_order_relaxed ) ) {
        const std::string msg = toggle_window();
        DebugLog( D_INFO, D_MAIN ) << "perf_hooks: " << msg;
    }
}

void before_turn()
{
    poll();
    turn_was_reset = false;
    if( !window.open && stall_ms > 0 ) {
        // Per-turn breakdown: start each turn from zero so a slow turn's report
        // contains that turn only.
        cata_timer::reset_stats();
        turn_was_reset = true;
    }
    turn_compute_before = cata_timer::compute_time_us( turn_timer_name );
}

void after_turn()
{
    const uint64_t after = cata_timer::compute_time_us( turn_timer_name );
    const double ms = after >= turn_compute_before ?
                      static_cast<double>( after - turn_compute_before ) / 1000.0 : 0.0;
    if( window.open ) {
        window.turn_ms.push_back( ms );
        if( stall_ms > 0 && ms > stall_ms ) {
            ++window.slow_turns;
        }
    } else if( turn_was_reset && stall_ms > 0 && ms > stall_ms ) {
        std::string body = string_format( "CDDA stall: one turn took %.1f ms of compute (threshold %d ms)\n"
                                          "game time: %s\n\n", ms, stall_ms, to_string( calendar::turn ) );
        body += cata_timer::stats_report( 0.5 );
        body += "\n" + maybe_census();
        const std::string file = write_report( "stall", body );
        input_recorder::marker( string_format( "stall %.1fms %s", ms, file ) );
        DebugLog( D_INFO, D_MAIN ) << "perf_hooks: slow turn (" << ms << " ms) written to " << file;
    }
    poll();
}

std::string toggle_window()
{
    if( !window.open ) {
        open_window();
        input_recorder::marker( "profile_window_start" );
        return "profile window started";
    }
    const std::string file = close_window();
    input_recorder::marker( "profile_window_stop " + file );
    return "profile written to " + file;
}

bool window_open()
{
    return window.open;
}

int stall_threshold_ms()
{
    return stall_ms;
}

void set_stall_threshold_ms( int ms )
{
    stall_ms = std::max( 0, ms );
}

void debug_menu()
{
    uilist menu;
    menu.text = _( "Profiling hooks (see tools/perf/README.md)" );
    menu.addentry( 0, true, 'w', window.open ? _( "Stop profile window and write report" ) :
                   _( "Start profile window" ) );
    menu.addentry( 1, true, 's', stall_ms > 0 ?
                   string_format( _( "Stall logger: on, %d ms (change / 0 = off)" ), stall_ms ) :
                   std::string( _( "Stall logger: off (set threshold in ms)" ) ) );
    menu.query();
    if( menu.ret == 0 ) {
        popup( toggle_window() );
    } else if( menu.ret == 1 ) {
        int ms = stall_ms > 0 ? stall_ms : 250;
        if( query_int( ms, true, _( "Log turns slower than (ms, 0 = off):" ) ) ) {
            set_stall_threshold_ms( ms );
        }
    }
}

} // namespace perf_hooks
