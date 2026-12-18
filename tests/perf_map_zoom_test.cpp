// Personal fork: moving around the map view zoomed out (tools/perf/MAP_ZOOM.md).
//
// perf_map_zoom_walk (hidden): the avatar walks through a town with items,
// fields and monsters, at night by default. Each step is one game turn
// (simulation), the caches game::draw rebuilds (build_map_cache +
// update_visibility_cache), then the map view drawn by cata_tiles::draw at each
// zoom in turn, from the same world state. Reported per zoom: squares drawn
// and ms per frame (p50/p95/p99/max); per step: simulation and draw caches.
//   ./tests/cata_test --rng-seed 1 "perf_map_zoom_walk"
// Env:
//   CATA_PERF_MZ_TILESET   tileset id (default UltimateCataclysm; must be in gfx/)
//   CATA_PERF_MZ_ZOOMS     zoom steps, comma separated (default 16,8,4: the
//                          default, half and farthest zoom)
//   CATA_PERF_MZ_PX        view size in pixels (default 1920x1080)
//   CATA_PERF_MZ_STEPS     steps walked (default 20; half east, half back)
//   CATA_PERF_MZ_ITEMS / _MONSTERS / _FIELDS   scene contents (2000 / 30 / 300)
//   CATA_PERF_MZ_DAY=1     at noon instead of night
//   CATA_PERF_MZ_DIGEST=1  hash the sprites drawn at each zoom, in order
//   CATA_PERF_MZ_AB=<name> in-process A/B: each zoom is drawn twice per step,
//                          with the switch off ("old") and on ("new"), the
//                          order alternating; rows and digests for each.
//                          Names: sdlchecks (SDL's per-call object lookup)
// The draw runs on the SDL software renderer fixture (dummy video), so it times
// the CPU side of drawing; the GPU side of the real renderer is not in it.

#if defined(TILES)

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_tiles.h"
#include "city.h"
#include "coordinates.h"
#include "field_type.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "monster.h"
#include "overmapbuffer.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "sdl_renderer_recovery.h"
#include "sdl_wrappers.h"
#include "type_id.h"

static const field_type_str_id field_fd_blood( "fd_blood" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_tshirt( "tshirt" );

static const mtype_id mon_zombie( "mon_zombie" );

namespace
{

int env_int( const char *name, const int fallback )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : fallback;
}

std::string env_str( const char *name, const char *fallback )
{
    const char *v = std::getenv( name );
    return v ? v : fallback;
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

void print_row( const std::string &what, const std::vector<double> &ms )
{
    printf( "%-28s n %3zu  p50 %8.2f  p95 %8.2f  p99 %8.2f  max %8.2f ms\n", what.c_str(),
            ms.size(), pct( ms, 0.5 ), pct( ms, 0.95 ), pct( ms, 0.99 ), pct( ms, 1.0 ) );
}

uint64_t fnv( uint64_t h, const std::string &s )
{
    for( const char c : s ) {
        h ^= static_cast<unsigned char>( c );
        h *= 1099511628211ULL;
    }
    h ^= 0xff;
    h *= 1099511628211ULL;
    return h;
}

double ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

// items, fields and zombies scattered around the avatar, from the seeded RNG
void populate( const int items, const int monsters, const int fields )
{
    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub( here );
    const std::vector<itype_id> kinds = { itype_rock, itype_2x4, itype_tshirt, itype_jeans };
    const auto random_spot = [&]( const int radius ) {
        return c + tripoint( rng( -radius, radius ), rng( -radius, radius ), 0 );
    };
    for( int i = 0; i < items; ++i ) {
        const tripoint_bub_ms p = random_spot( 40 );
        if( here.inbounds( p ) && here.passable( p ) ) {
            here.add_item_or_charges( p, item( kinds[i % kinds.size()], calendar::turn ) );
        }
    }
    for( int i = 0; i < fields; ++i ) {
        const tripoint_bub_ms p = random_spot( 40 );
        if( here.inbounds( p ) ) {
            here.add_field( p, i % 3 == 0 ? field_fd_smoke : field_fd_blood, 1 + i % 3 );
        }
    }
    int placed = 0;
    for( int tries = 0; placed < monsters && tries < monsters * 20; ++tries ) {
        const tripoint_bub_ms p = random_spot( 30 );
        if( here.inbounds( p ) && rl_dist( p, c ) > 6 &&
            g->place_critter_at( mon_zombie, p ) != nullptr ) {
            ++placed;
        }
    }
}

} // namespace

TEST_CASE( "perf_map_zoom_walk", "[.][perf][tiles]" )
{
    software_render_fixture fx;
    if( !fx.available() ) {
        WARN( "dummy SDL video backend unavailable; skipping" );
        return;
    }
    const std::string tileset_id = env_str( "CATA_PERF_MZ_TILESET", "UltimateCataclysm" );
    std::vector<int> zooms;
    {
        std::stringstream ss( env_str( "CATA_PERF_MZ_ZOOMS", "16,8,4" ) );
        std::string tok;
        while( std::getline( ss, tok, ',' ) ) {
            zooms.push_back( std::max( 1, std::atoi( tok.c_str() ) ) );
        }
    }
    int px_w = 1920;
    int px_h = 1080;
    {
        const std::string px = env_str( "CATA_PERF_MZ_PX", "1920x1080" );
        const size_t x = px.find( 'x' );
        if( x != std::string::npos ) {
            px_w = std::max( 1, std::atoi( px.substr( 0, x ).c_str() ) );
            px_h = std::max( 1, std::atoi( px.substr( x + 1 ).c_str() ) );
        }
    }
    const int steps = std::max( 2, env_int( "CATA_PERF_MZ_STEPS", 20 ) );
    const bool digest = std::getenv( "CATA_PERF_MZ_DIGEST" ) != nullptr;
    const std::string ab = env_str( "CATA_PERF_MZ_AB", "" );
    // variant 0 is the old way, 1 the new; without an A/B only the current
    std::vector<std::function<void()>> variants;
    std::vector<std::string> variant_names;
    if( ab == "sdlchecks" ) {
        variants = { []() {
            set_sdl_fast_param_checks( false );
        }, []() {
            set_sdl_fast_param_checks( true );
        }
                   };
        variant_names = { "old", "new" };
    } else {
        REQUIRE( ab.empty() );
        variants = { []() {} };
        variant_names = { "" };
    }
    const bool fast_checks_before = sdl_fast_param_checks();

    const std::unique_ptr<cata_tiles> tiles =
        renderer_recovery_test_support::make_loaded_tiles( tileset_id, 16, /*overmap=*/false );
    if( !tiles ) {
        WARN( "tileset " << tileset_id << " didn't load; is it in gfx/?" );
        return;
    }

    clear_avatar();
    g->ensure_gamemode();
    rng_set_engine_seed( 4711 );
    avatar &u = get_avatar();
    const city_reference town = overmap_buffer.closest_city( u.pos_abs_sm() );
    REQUIRE( town );
    g->place_player_overmap( project_to<coords::omt>( tripoint_abs_sm( town.abs_sm_pos.xy(), 0 ) ) );
    map &here = get_map();
    if( std::getenv( "CATA_PERF_MZ_DAY" ) ) {
        set_time_to_day();
    } else {
        set_time( calendar::turn - time_past_midnight( calendar::turn ) + 1_days + 23_hours );
    }
    populate( env_int( "CATA_PERF_MZ_ITEMS", 2000 ), env_int( "CATA_PERF_MZ_MONSTERS", 30 ),
              env_int( "CATA_PERF_MZ_FIELDS", 300 ) );
    printf( "\ntown %s, tileset %s (%d px), view %d x %d px, %s, %d steps\n",
            town.city->name.c_str(), tileset_id.c_str(), tiles->get_tile_width(), px_w, px_h,
            std::getenv( "CATA_PERF_MZ_DAY" ) ? "noon" : "night", steps );

    std::vector<double> sim_ms;
    std::vector<double> cache_ms;
    const size_t nv = variants.size();
    // indexed [zoom * nv + variant]
    std::vector<std::vector<double>> draw_ms( zooms.size() * nv );
    std::vector<uint64_t> digests( zooms.size() * nv, 1469598103934665603ULL );
    std::vector<size_t> sprites( zooms.size() * nv, 0 );
    std::vector<drawn_sprite_record> log;

    for( int s = 0; s < steps; ++s ) {
        // half the walk east, then back
        const int dx = s < steps / 2 ? 1 : -1;
        const tripoint_bub_ms dest = u.pos_bub( here ) + tripoint( dx, 0, 0 );
        if( here.passable( dest ) ) {
            u.setpos( here, dest );
        }
        // the turn runs the world; the avatar has no moves, so it asks for no input
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        auto t0 = std::chrono::steady_clock::now();
        g->update_map( u );
        g->do_turn();
        sim_ms.push_back( ms_since( t0 ) );

        const int z = u.posz();
        t0 = std::chrono::steady_clock::now();
        here.build_map_cache( z );
        here.update_visibility_cache( z );
        cache_ms.push_back( ms_since( t0 ) );

        // each zoom (and variant) draws the same world; the order rotates each step
        const size_t draws = zooms.size() * nv;
        for( size_t k = 0; k < draws; ++k ) {
            const size_t di = ( k + s ) % draws;
            const size_t zi = di / nv;
            const size_t vi = ( di % nv + s ) % nv;
            const size_t slot = zi * nv + vi;
            variants[vi]();
            tiles->set_draw_scale( zooms[zi] );
            const int w = std::max( 1, px_w / tiles->get_tile_width() );
            const int h = std::max( 1, px_h / tiles->get_tile_height() );
            if( digest ) {
                renderer_recovery_test_support::log_draw_light( *tiles, &log );
            }
            t0 = std::chrono::steady_clock::now();
            renderer_recovery_test_support::draw_test_map( *tiles, u.pos_bub( here ), w, h );
            draw_ms[slot].push_back( ms_since( t0 ) );
            if( digest ) {
                renderer_recovery_test_support::log_draw_light( *tiles, nullptr );
                for( const drawn_sprite_record &r : log ) {
                    digests[slot] = fnv( digests[slot], r.id );
                }
                sprites[slot] += log.size();
                log.clear();
            }
        }
    }
    set_sdl_fast_param_checks( fast_checks_before );

    print_row( "simulation (update_map+turn)", sim_ms );
    print_row( "draw caches", cache_ms );
    for( size_t zi = 0; zi < zooms.size(); ++zi ) {
        tiles->set_draw_scale( zooms[zi] );
        const int w = std::max( 1, px_w / tiles->get_tile_width() );
        const int h = std::max( 1, px_h / tiles->get_tile_height() );
        for( size_t vi = 0; vi < nv; ++vi ) {
            const size_t slot = zi * nv + vi;
            std::string label = "draw zoom " + std::to_string( zooms[zi] ) + " (" +
                                std::to_string( tiles->get_tile_width() ) + " px, " + std::to_string( w ) + "x" +
                                std::to_string( h ) + ")";
            if( !variant_names[vi].empty() ) {
                label += " " + variant_names[vi];
            }
            print_row( label, draw_ms[slot] );
            if( digest ) {
                printf( "    digest %016llx, %zu sprites\n", static_cast<unsigned long long>( digests[slot] ),
                        sprites[slot] );
            }
        }
        if( digest && nv == 2 ) {
            CHECK( digests[zi * nv] == digests[zi * nv + 1] );
        }
    }
}

// The quick SDL parameter checks (CATA_NO_SDL_FAST_PARAM_CHECKS) draw the
// same map frame as the full ones, sprite for sprite, and the switch sets
// SDL's hint both ways.
TEST_CASE( "sdl_fast_param_checks_draw_the_same_map", "[tiles]" )
{
    software_render_fixture fx;
    if( !fx.available() ) {
        WARN( "dummy SDL video backend unavailable; skipping" );
        return;
    }
    const std::unique_ptr<cata_tiles> tiles =
        renderer_recovery_test_support::make_loaded_tiles( "ASCIITiles", 16, /*overmap=*/false );
    REQUIRE( tiles );
    const bool before = sdl_fast_param_checks();
    const auto frame = [&]( const bool fast ) {
        set_sdl_fast_param_checks( fast );
        CHECK( std::string( SDL_GetHint( SDL_HINT_INVALID_PARAM_CHECKS ) ) == ( fast ? "1" : "2" ) );
        std::vector<drawn_sprite_record> log;
        renderer_recovery_test_support::log_draw_light( *tiles, &log );
        renderer_recovery_test_support::draw_test_map( *tiles, get_avatar().pos_bub(), 40, 30 );
        renderer_recovery_test_support::log_draw_light( *tiles, nullptr );
        std::vector<std::string> ids;
        for( const drawn_sprite_record &r : log ) {
            ids.push_back( r.id + "/" + std::to_string( static_cast<int>( r.light ) ) );
        }
        return ids;
    };
    const std::vector<std::string> full = frame( false );
    const std::vector<std::string> fast = frame( true );
    CHECK( !full.empty() );
    CHECK( fast == full );
    set_sdl_fast_param_checks( before );
}
#endif // TILES
