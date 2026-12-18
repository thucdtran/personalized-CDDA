// Personal fork (tools/perf/OVERMAP_UI.md): the overmap's farthest zoom step
// per tileset (overmap_zoom.h).

#include <memory>
#include <vector>

#include "cata_catch.h"
#include "overmap_zoom.h"

#if defined(TILES)
#include "cata_tiles.h"
#include "sdl_renderer_recovery.h"
#endif

TEST_CASE( "overmap_zoom_steps_stop_at_the_tilesets_farthest", "[overmap]" )
{
    using namespace overmap_zoom;
    GIVEN( "a tileset that keeps every step" ) {
        CHECK( farthest_for( 32, 32, 1.0f, true ) == 4 );
        CHECK( farthest_for( 16, 16, 1.0f, true ) == 4 );
        THEN( "zooming out from 1:1 goes 16, 8, 4 and wraps to the nearest" ) {
            std::vector<int> steps;
            int zoom = 16;
            for( int i = 0; i < 4; ++i ) {
                zoom = zoom_out( zoom, 4 );
                steps.push_back( zoom );
            }
            CHECK( steps == std::vector<int>{ 8, 4, 64, 32 } );
            CHECK( zoom_in( 64, 4 ) == 4 );
            CHECK( zoom_in( 4, 4 ) == 8 );
        }
    }
    GIVEN( "a 10 px tileset (ASCIITiles)" ) {
        const int far = farthest_for( 10, 10, 1.0f, true );
        CHECK( far == 8 );
        CHECK( tile_px( 10, 1.0f, far ) == 5 );
        THEN( "the last step out is 8, then it wraps; in from the nearest lands on 8" ) {
            CHECK( zoom_out( 16, far ) == 8 );
            CHECK( zoom_out( 8, far ) == 64 );
            CHECK( zoom_in( 64, far ) == 8 );
        }
        THEN( "a saved zoom of 4 comes back as 8; nearer ones stay" ) {
            CHECK( clamp( 4, far ) == 8 );
            CHECK( clamp( 16, far ) == 16 );
        }
        THEN( "uncapped it keeps the old steps" ) {
            CHECK( farthest_for( 10, 10, 1.0f, false ) == 4 );
        }
    }
    GIVEN( "a tiny or pixel-scaled tileset" ) {
        CHECK( farthest_for( 4, 4, 1.0f, true ) == 16 );
        CHECK( farthest_for( 10, 10, 2.0f, true ) == 4 );
        CHECK( farthest_for( 32, 8, 1.0f, true ) == 8 );
    }
}

#if defined(TILES)
TEST_CASE( "overmap_farthest_zoom_of_the_installed_tilesets", "[tiles][overmap]" )
{
    software_render_fixture fx;
    if( !fx.available() ) {
        WARN( "dummy SDL video backend unavailable; skipping" );
        return;
    }
    const std::unique_ptr<cata_tiles> ascii =
        renderer_recovery_test_support::make_loaded_tiles( "ASCIITiles", 16 );
    REQUIRE( ascii );
    CHECK( ascii->overmap_farthest_zoom( true ) == 8 );
    CHECK( ascii->overmap_farthest_zoom( false ) == 4 );
    ascii->set_draw_scale( 8 );
    CHECK( ascii->get_tile_width() == 5 );
    REQUIRE( renderer_recovery_test_support::reload_tiles( *ascii, "Larwick Overmap", 16 ) );
    CHECK( ascii->overmap_farthest_zoom( true ) == 4 );
}
#endif
