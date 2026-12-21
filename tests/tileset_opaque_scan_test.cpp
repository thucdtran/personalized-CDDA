#if defined(TILES)

#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "cata_catch.h"
#include "sdl_utils.h"
#include "sdl_wrappers.h"
#include "tileset_perf.h"

namespace
{
// Every sprite cell's opaque bounds, the way the tileset loader scans a sheet.
std::string scan_cells( const SDL_Surface_Ptr &surf, const int cell )
{
    std::string out;
    for( int y = 0; y + cell <= surf->h; y += cell ) {
        for( int x = 0; x + cell <= surf->w; x += cell ) {
            const SDL_Rect r = tileset_perf::compute_opaque_rect( surf, SDL_Rect{ x, y, cell, cell } );
            out += std::to_string( r.x ) + "," + std::to_string( r.y ) + "," + std::to_string( r.w ) +
                   "," + std::to_string( r.h ) + ";";
        }
    }
    return out;
}

std::string scan_both_ways( const SDL_Surface_Ptr &surf, const int cell, std::string &slow )
{
    const bool was = tileset_perf::opaque_scan_by_mask;
    tileset_perf::opaque_scan_by_mask = false;
    slow = scan_cells( surf, cell );
    tileset_perf::opaque_scan_by_mask = true;
    std::string fast = scan_cells( surf, cell );
    tileset_perf::opaque_scan_by_mask = was;
    return fast;
}
} // namespace

// Opaque bounds by alpha mask (tileset_perf::opaque_scan_by_mask) are the same as by
// SDL_GetRGBA, for every sprite of every tileset sheet here and for edge-case pixels.
TEST_CASE( "opaque_scan_by_mask_same_bounds", "[tiles][tileset]" )
{
    SECTION( "edge-case alpha values" ) {
        SDL_Surface_Ptr surf = create_surface_32( 8, 8 );
        REQUIRE( surf );
        const std::vector<Uint8> alphas = { 0, 1, 2, 127, 128, 254, 255 };
        for( const Uint8 a : alphas ) {
            SDL_FillSurfaceRect( surf.get(), nullptr, 0 );
            Uint32 *pixels = static_cast<Uint32 *>( surf->pixels );
            pixels[3 * ( surf->pitch / 4 ) + 5] = SDL_MapSurfaceRGBA( surf.get(), 10, 20, 30, a );
            std::string slow;
            const std::string fast = scan_both_ways( surf, 8, slow );
            CAPTURE( static_cast<int>( a ) );
            CHECK( fast == slow );
            CHECK( ( fast == "0,0,0,0;" ) == ( a == 0 ) );
        }
    }
    SECTION( "a format without alpha is opaque everywhere" ) {
        SDL_Surface_Ptr surf( SDL_CreateSurface( 8, 8, SDL_PIXELFORMAT_XRGB8888 ) );
        REQUIRE( surf );
        SDL_FillSurfaceRect( surf.get(), nullptr, 0 );
        std::string slow;
        const std::string fast = scan_both_ways( surf, 8, slow );
        CHECK( fast == slow );
        CHECK( fast == "0,0,8,8;" );
    }
    SECTION( "tileset sheets" ) {
        int sheets = 0;
        std::error_code ec;
        for( const auto &entry : std::filesystem::recursive_directory_iterator( "gfx", ec ) ) {
            if( entry.path().extension() != ".png" ) {
                continue;
            }
            SDL_Surface_Ptr image = load_image( entry.path().string().c_str() );
            if( !image ) {
                continue;
            }
            // as the loader bakes a sheet: a 32-bit copy
            SDL_Surface_Ptr surf = create_surface_32( image->w, image->h );
            REQUIRE( surf );
            REQUIRE( BlitSurface( image, nullptr, surf, nullptr ) == 0 );
            for( const int cell : {
                     16, 32
                 } ) {
                std::string slow;
                const std::string fast = scan_both_ways( surf, cell, slow );
                CAPTURE( entry.path().string(), cell );
                CHECK( fast == slow );
            }
            ++sheets;
        }
        CHECK( sheets > 0 );
    }
}

#endif // TILES
