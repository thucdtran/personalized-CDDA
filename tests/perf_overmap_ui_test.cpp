// Personal fork: the overmap screen zoomed out (tools/perf/OVERMAP_UI.md,
// upstream #88328 / #70540 / #77341).
//
// perf_overmap_zoomed_out (hidden): the overmap's map area drawn frame after
// frame while the view scrolls east, as holding a direction key does, at a
// zoomed-out size. Per frame: draw time, overmaps held in memory, coordinates
// known to have no overmap file, resident memory. Ends with a digest of what was
// drawn, to compare builds or kill switches.
//   ./tests/cata_test --rng-seed 1 "perf_overmap_zoomed_out"
// Env:
//   CATA_PERF_OM_W / CATA_PERF_OM_H   view size in OMTs (default 960 x 540:
//                                      2 px tiles on a 1920 x 1080 view, the
//                                      ASCII overmap tileset at the last zoom)
//   CATA_PERF_OM_FRAMES               frames (default 40)
//   CATA_PERF_OM_STEP                 OMTs scrolled per frame (default 30)
//   CATA_PERF_OM_REVEAL               radius revealed around the avatar first
//                                      (default 200 OMTs; 0 = none)
// The text overmap (draw_ascii) runs in every build. A TILES build also draws
// the tiles overmap (cata_tiles::draw_om) with gfx/ASCIITiles at zoom 4 on a
// software renderer.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <mach/mach.h>
#endif

#include "avatar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "cursesdef.h"
#include "output.h"
#include "overmap_ui.h"
#include "overmapbuffer.h"
#include "point.h"

#if defined(TILES)
#include <memory>

#include "cata_tiles.h"
#include "sdl_renderer_recovery.h"
#endif

namespace
{

int env_int( const char *name, const int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : fallback;
}

// resident set size, MB; 0 where unknown. The fork's allocator keeps freed
// pages for reuse, so this is a high-water mark more than memory in use
double rss_mb()
{
#if defined(__linux__)
    long pages = 0;
    long resident = 0;
    if( FILE *f = std::fopen( "/proc/self/statm", "r" ) ) {
        if( std::fscanf( f, "%ld %ld", &pages, &resident ) != 2 ) {
            resident = 0;
        }
        std::fclose( f );
    }
    return static_cast<double>( resident ) * 4096.0 / ( 1024.0 * 1024.0 );
#elif defined(__APPLE__)
    mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if( task_info( mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>( &info ),
                   &count ) != KERN_SUCCESS ) {
        return 0.0;
    }
    return static_cast<double>( info.resident_size ) / ( 1024.0 * 1024.0 );
#else
    return 0.0;
#endif
}

double pct( std::vector<double> v, const double p )
{
    if( v.empty() ) {
        return 0.0;
    }
    std::sort( v.begin(), v.end() );
    const size_t i = std::min( v.size() - 1, static_cast<size_t>( p * ( v.size() - 1 ) + 0.5 ) );
    return v[i];
}

#if defined(TILES)
uint64_t fnv( uint64_t h, const std::string &s )
{
    for( const char c : s ) {
        h ^= static_cast<unsigned char>( c );
        h *= 1099511628211ULL;
    }
    return h;
}
#endif

struct frame_stats {
    std::vector<double> ms;
    double rss_start = 0.0;
    double rss_end = 0.0;
    size_t overmaps_start = 0;
    size_t overmaps_end = 0;
    size_t non_existing_end = 0;
};

void report( const char *what, const frame_stats &st, const uint64_t digest )
{
    printf( "%-6s frames %3zu  ms p50 %8.2f p95 %8.2f p99 %8.2f max %8.2f  "
            "overmaps %zu -> %zu  no-file %zu  RSS MB %.1f -> %.1f  digest %016llx\n",
            what, st.ms.size(), pct( st.ms, 0.5 ), pct( st.ms, 0.95 ), pct( st.ms, 0.99 ),
            pct( st.ms, 1.0 ), st.overmaps_start, st.overmaps_end, st.non_existing_end,
            st.rss_start, st.rss_end, static_cast<unsigned long long>( digest ) );
}

} // namespace

TEST_CASE( "perf_overmap_zoomed_out", "[.][perf][overmap]" )
{
    const int w = std::max( 1, env_int( "CATA_PERF_OM_W", 960 ) );
    const int h = std::max( 1, env_int( "CATA_PERF_OM_H", 540 ) );
    const int frames = std::max( 1, env_int( "CATA_PERF_OM_FRAMES", 40 ) );
    const int step = env_int( "CATA_PERF_OM_STEP", 30 );
    const int reveal = env_int( "CATA_PERF_OM_REVEAL", 200 );

    const tripoint_abs_omt home = get_avatar().pos_abs_omt();
    if( reveal > 0 ) {
        overmap_buffer.reveal( home.xy(), reveal, 0 );
    }
    std::vector<tripoint_abs_omt> centers;
    for( int i = 0; i < frames; ++i ) {
        centers.push_back( home + point( i * step, 0 ) );
    }
    printf( "\nview %d x %d OMTs, %d frames, %d OMTs per frame, revealed radius %d\n", w, h, frames,
            step, reveal );

    {
        const int saved_w = OVERMAP_WINDOW_WIDTH;
        const int saved_h = OVERMAP_WINDOW_HEIGHT;
        OVERMAP_WINDOW_WIDTH = w;
        OVERMAP_WINDOW_HEIGHT = h;
        catacurses::window win = catacurses::newwin( h, w, point::zero );
        overmap_ui::overmap_draw_data_t data;
        data.origin_pos = home;
        frame_stats st;
        st.rss_start = rss_mb();
        st.overmaps_start = overmap_buffer.loaded_overmap_count();
        for( const tripoint_abs_omt &c : centers ) {
            data.cursor_pos = c;
            werase( win );
            const auto t0 = std::chrono::steady_clock::now();
            overmap_ui::draw_ascii_for_bench( win, data );
            st.ms.push_back( std::chrono::duration<double, std::milli>(
                                 std::chrono::steady_clock::now() - t0 ).count() );
        }
        st.rss_end = rss_mb();
        st.overmaps_end = overmap_buffer.loaded_overmap_count();
        st.non_existing_end = overmap_buffer.known_non_existing_count();
        report( "ascii", st, 0 );
        OVERMAP_WINDOW_WIDTH = saved_w;
        OVERMAP_WINDOW_HEIGHT = saved_h;
    }

#if defined(TILES)
    {
        software_render_fixture fx;
        if( !fx.available() ) {
            WARN( "dummy SDL video backend unavailable; skipping the tiles overmap" );
            return;
        }
        const int zoom = std::max( 1, env_int( "CATA_PERF_OM_ZOOM", 4 ) );
        const std::unique_ptr<cata_tiles> om =
            renderer_recovery_test_support::make_loaded_tiles( "ASCIITiles", zoom );
        REQUIRE( om );
        // draw_om sizes its area in terminal cells of the 8 x 16 test font
        const int saved_tw = OVERMAP_WINDOW_TERM_WIDTH;
        const int saved_th = OVERMAP_WINDOW_TERM_HEIGHT;
        OVERMAP_WINDOW_TERM_WIDTH = std::max( 1, w * om->get_tile_width() / 8 );
        OVERMAP_WINDOW_TERM_HEIGHT = std::max( 1, h * om->get_tile_height() / 16 );
        printf( "tiles: ASCIITiles at zoom %d, %d x %d px per OMT, %d x %d cells\n", zoom,
                om->get_tile_width(), om->get_tile_height(), OVERMAP_WINDOW_TERM_WIDTH,
                OVERMAP_WINDOW_TERM_HEIGHT );
        std::vector<drawn_sprite_record> log;
        uint64_t digest = 1469598103934665603ULL;
        frame_stats st;
        st.rss_start = rss_mb();
        st.overmaps_start = overmap_buffer.loaded_overmap_count();
        auto t0 = std::chrono::steady_clock::now();
        const bool want_digest = std::getenv( "CATA_PERF_OM_DIGEST" ) != nullptr;
        if( want_digest ) {
            renderer_recovery_test_support::log_draw_light( *om, &log );
        }
        renderer_recovery_test_support::draw_test_overmap_frames( *om, centers,
        [&]( size_t ) {
            const auto t1 = std::chrono::steady_clock::now();
            st.ms.push_back( std::chrono::duration<double, std::milli>( t1 - t0 ).count() );
            for( const drawn_sprite_record &r : log ) {
                digest = fnv( digest, r.id );
            }
            log.clear();
            t0 = std::chrono::steady_clock::now();
        } );
        renderer_recovery_test_support::log_draw_light( *om, nullptr );
        st.rss_end = rss_mb();
        st.overmaps_end = overmap_buffer.loaded_overmap_count();
        st.non_existing_end = overmap_buffer.known_non_existing_count();
        report( "tiles", st, want_digest ? digest : 0 );
        OVERMAP_WINDOW_TERM_WIDTH = saved_tw;
        OVERMAP_WINDOW_TERM_HEIGHT = saved_th;
    }
#endif
}
