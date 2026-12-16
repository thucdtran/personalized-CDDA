#include "perf_hooks.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_path.h"
#include "filesystem.h"
#include "input_recorder.h"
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
int stall_ms = 0;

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
    return write_report( "profile", body );
}

} // namespace

void init()
{
    if( const char *v = std::getenv( "CATA_PERF_STALL_MS" ) ) {
        stall_ms = std::max( 0, std::atoi( v ) );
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
