#if defined(TILES)
// Tileset work done ahead on the background data load's worker (sdltiles.h
// tileset_prefetch, tileset_cache::prepare()): parsing the tileset and decoding and
// baking its atlases without a renderer must give exactly what the upload on the main
// thread would have made itself.  No renderer is needed to check that: the textures
// are created from these surfaces either way.

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "atlas_bake_plan.h"
#include "cata_catch.h"
#include "cata_path.h"
#include "cata_tiles.h"
#include "options.h"
#include "overlay_ordering.h"
#include "path_info.h"
#include "sdl_wrappers.h"
#include "tileset_loader.h"

namespace
{

bool same_pixels( const SDL_Surface_Ptr &a, const SDL_Surface_Ptr &b )
{
    if( !a || !b ) {
        return !a && !b;
    }
    if( a->w != b->w || a->h != b->h || a->format != b->format ) {
        return false;
    }
    const size_t row = static_cast<size_t>( a->w ) * 4;
    for( int y = 0; y < a->h; ++y ) {
        if( std::memcmp( static_cast<const char *>( a->pixels ) + static_cast<size_t>( y ) * a->pitch,
                         static_cast<const char *>( b->pixels ) + static_cast<size_t>( y ) * b->pitch, row ) != 0 ) {
            return false;
        }
    }
    return true;
}

bool same_rect( const SDL_Rect &a, const SDL_Rect &b )
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

// Registers a shipped tileset under a test id for the scope.
struct test_tileset {
    std::string id;
    explicit test_tileset( const std::string &dir ) : id( "tileset_prefetch_test_" + dir ) {
        TILESETS[id] = PATH_INFO::gfxdir() / dir;
    }
    ~test_tileset() {
        TILESETS.erase( id );
    }
};

void check_prepared_matches_upload( const std::string &dir, const bool terrain,
                                    const int max_tex )
{
    CAPTURE( dir, max_tex );
    const test_tileset fixture( dir );
    tileset_prepare_request req;
    req.tileset_id = fixture.id;
    req.terrain = terrain;
    req.memory_map_mode = "color_pixel_sepia_light";
    req.filter_fingerprint = 1;
    req.plan = atlas_bake_plan{};
    req.max_tex_w = max_tex;
    req.max_tex_h = max_tex;
    const std::map<std::string, int> ordering_before = tileset_mutation_overlay_ordering;
    uint64_t budget = static_cast<uint64_t>( 1 ) << 40;
    const std::shared_ptr<prepared_tileset> prep = tileset_cache::prepare( req, budget );
    REQUIRE( prep );
    // parsing ahead leaves the live overlay ordering alone
    CHECK( tileset_mutation_overlay_ordering == ordering_before );

    // What the main thread's load parses.
    static const SDL_Renderer_Ptr no_renderer;
    tileset direct;
    tileset_cache::loader parser( direct, no_renderer, req.memory_map_mode, req.filter_fingerprint );
    tileset_mutation_overlay_ordering.clear();
    parser.parse( fixture.id, false, false, terrain );
    CHECK( prep->overlay_ordering == tileset_mutation_overlay_ordering );
    tileset_mutation_overlay_ordering = ordering_before;
    CHECK( prep->ts->get_tileset_id() == direct.get_tileset_id() );
    CHECK( prep->ts->get_tile_width() == direct.get_tile_width() );
    CHECK( prep->ts->get_tile_height() == direct.get_tile_height() );
    const std::vector<atlas_replay_descriptor> &descs = direct.get_atlas_descriptors();
    REQUIRE( prep->ts->get_atlas_descriptors().size() == descs.size() );
    REQUIRE( !descs.empty() );
    for( const char *id : {
             "unknown", "unknown_terrain", "highlight_item"
         } ) {
        CHECK( ( prep->ts->find_tile_type( id ) == nullptr ) == ( direct.find_tile_type( id ) == nullptr ) );
    }

    // What the upload bakes: decoded from disk again, split by the renderer's limits.
    REQUIRE( prep->baked.size() == descs.size() );
    tileset_cache::loader baker( direct, no_renderer, req.memory_map_mode, req.filter_fingerprint );
    baker.set_bake_plan( *req.plan );
    int chunks = 0;
    for( size_t i = 0; i < descs.size(); ++i ) {
        const atlas_replay_descriptor &d = descs[i];
        const atlas_replay_descriptor &pd = prep->ts->get_atlas_descriptors()[i];
        CHECK( d.image_path_u8 == pd.image_path_u8 );
        CHECK( d.atlas_offset == pd.atlas_offset );
        CHECK( d.expected_tilecount == pd.expected_tilecount );
        REQUIRE( prep->baked[i] );
        const baked_atlas at_upload = baker.bake_atlas( d, nullptr,
                                      tileset_cache::loader::chunk_limits( d, max_tex, max_tex, false ) );
        const baked_atlas &ahead = *prep->baked[i];
        CHECK( ahead.tile_atlas_width == at_upload.tile_atlas_width );
        REQUIRE( ahead.chunks.size() == at_upload.chunks.size() );
        for( size_t c = 0; c < ahead.chunks.size(); ++c ) {
            const baked_atlas_chunk &x = ahead.chunks[c];
            const baked_atlas_chunk &y = at_upload.chunks[c];
            CHECK( x.pos == y.pos );
            REQUIRE( x.opaque_bounds.size() == y.opaque_bounds.size() );
            for( size_t k = 0; k < x.opaque_bounds.size(); ++k ) {
                CHECK( same_rect( x.opaque_bounds[k], y.opaque_bounds[k] ) );
            }
            CHECK( same_pixels( x.scan, y.scan ) );
            for( size_t v = 0; v < x.filtered.size(); ++v ) {
                CHECK( same_pixels( x.filtered[v], y.filtered[v] ) );
            }
            ++chunks;
        }
    }
    CHECK( chunks >= static_cast<int>( descs.size() ) );

    // Over the budget: parsed, nothing baked (the upload bakes it as before).
    uint64_t no_budget = 0;
    const std::shared_ptr<prepared_tileset> unbaked = tileset_cache::prepare( req, no_budget );
    REQUIRE( unbaked->baked.size() == descs.size() );
    for( const std::optional<baked_atlas> &b : unbaked->baked ) {
        CHECK_FALSE( b.has_value() );
    }
    CHECK( unbaked->baked_bytes == 0 );
}

} // namespace

TEST_CASE( "tileset_prepared_ahead_matches_upload", "[tiles][background_load]" )
{
    // one atlas with a transparency color; whole, and split into chunks
    check_prepared_matches_upload( "ASCIITileset", false, 16384 );
    check_prepared_matches_upload( "ASCIITileset", false, 64 );
    // several atlases, an overmap (terrain) tileset
    check_prepared_matches_upload( "Larwick_Overmap", true, 16384 );
    check_prepared_matches_upload( "Larwick_Overmap", true, 96 );
}
namespace
{

double median_ms( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v[v.size() / 2];
}

template<typename F>
double time_ms( F &&f )
{
    const auto start = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

} // namespace

// Main-thread time of a tileset load before and after the worker prepares it
// (tools/perf/STARTUP.md).  CATA_TILESET_BENCH_DIR names a tileset directory (e.g.
// tools/perf/synth-tileset.py output); SDL_VIDEO_DRIVER=offscreen gives a renderer.
// Before: parse (decodes each atlas to size it) + decode and bake each atlas again +
// create the textures.  After: create the textures from the prepared surfaces, plus
// decode and bake for atlases over the budget.  Texture creation is timed on the
// software renderer with the chunking a hardware renderer with 16384 px textures gets.
TEST_CASE( "tileset_prefetch_bench", "[.][tileset_prefetch_bench]" )
{
    const char *dir = std::getenv( "CATA_TILESET_BENCH_DIR" );
    REQUIRE( dir != nullptr );
    const std::string id = "tileset_prefetch_bench";
    TILESETS[id] = cata_path( cata_path::root_path::unknown, std::string( dir ) );
    REQUIRE( SDL_Init( SDL_INIT_VIDEO ) );
    SDL_Window *window = SDL_CreateWindow( "bench", 640, 480, 0 );
    REQUIRE( window != nullptr );
    SDL_Renderer_Ptr renderer( SDL_CreateRenderer( window, nullptr ) );
    REQUIRE( renderer );
    static const SDL_Renderer_Ptr no_renderer;
    const int max_tex = 16384;
    tileset_prepare_request req;
    req.tileset_id = id;
    req.memory_map_mode = "color_pixel_sepia_light";
    req.plan = atlas_bake_plan{};
    req.max_tex_w = max_tex;
    req.max_tex_h = max_tex;

    std::vector<double> parse_t;
    std::vector<double> bake_t;
    std::vector<double> upload_t;
    std::vector<double> prepare_t;
    std::vector<double> after_t;
    for( int rep = 0; rep < 3; ++rep ) {
        tileset ts;
        tileset_cache::loader parser( ts, no_renderer, req.memory_map_mode, 0 );
        parse_t.push_back( time_ms( [&]() {
            parser.parse( id, false, false, false );
        } ) );
        tileset_cache::loader baker( ts, no_renderer, req.memory_map_mode, 0 );
        baker.set_bake_plan( *req.plan );
        std::vector<baked_atlas> baked;
        std::vector<double> bake_each;
        for( const atlas_replay_descriptor &d : ts.get_atlas_descriptors() ) {
            bake_each.push_back( time_ms( [&]() {
                baked.push_back( baker.bake_atlas( d, nullptr,
                                                   tileset_cache::loader::chunk_limits( d, max_tex, max_tex, false ) ) );
            } ) );
        }
        double bake_total = 0;
        for( double b : bake_each ) {
            bake_total += b;
        }
        bake_t.push_back( bake_total );
        const auto upload = [&]( const baked_atlas & b ) {
            for( const baked_atlas_chunk &c : b.chunks ) {
                SDL_Texture_Ptr t = CreateTextureFromSurface( renderer, c.scan );
                for( const SDL_Surface_Ptr &f : c.filtered ) {
                    if( f ) {
                        SDL_Texture_Ptr tf = CreateTextureFromSurface( renderer, f );
                    }
                }
            }
        };
        upload_t.push_back( time_ms( [&]() {
            for( const baked_atlas &b : baked ) {
                upload( b );
            }
        } ) );
        baked.clear();
        // the worker
        std::shared_ptr<prepared_tileset> prep;
        prepare_t.push_back( time_ms( [&]() {
            uint64_t budget = static_cast<uint64_t>( 384 ) * 1024 * 1024;
            prep = tileset_cache::prepare( req, budget );
        } ) );
        // the main thread afterwards
        after_t.push_back( time_ms( [&]() {
            const std::vector<atlas_replay_descriptor> &descs = prep->ts->get_atlas_descriptors();
            for( size_t i = 0; i < descs.size(); ++i ) {
                if( prep->baked[i] ) {
                    upload( *prep->baked[i] );
                } else {
                    upload( baker.bake_atlas( descs[i], nullptr,
                                              tileset_cache::loader::chunk_limits( descs[i], max_tex, max_tex, false ) ) );
                }
            }
        } ) );
        if( rep == 0 ) {
            size_t n = 0;
            for( const std::optional<baked_atlas> &b : prep->baked ) {
                n += b ? 1 : 0;
            }
            WARN( "atlases " << prep->baked.size() << ", baked ahead " << n << " (" <<
                  ( prep->baked_bytes >> 20 ) << " MB)" );
        }
    }
    const double before = median_ms( parse_t ) + median_ms( bake_t ) + median_ms( upload_t );
    WARN( "medians of 3 (ms): parse " << median_ms( parse_t ) << ", decode+bake " <<
          median_ms( bake_t ) << ", texture creation " << median_ms( upload_t ) <<
          "; main thread before " << before << ", after " << median_ms( after_t ) <<
          "; worker prepare " << median_ms( prepare_t ) );
    renderer.reset();
    SDL_DestroyWindow( window );
    TILESETS.erase( id );
}
#endif // TILES
