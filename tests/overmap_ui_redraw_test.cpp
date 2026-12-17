#include <string>
#include <vector>

#include "cata_catch.h"
#include "coordinates.h"
#include "overmap_ui.h"
#include "point.h"

#if defined(TILES)
#include <memory>

#include "avatar.h"
#include "cata_tiles.h"
#include "output.h"
#include "overmapbuffer.h"
#include "sdl_renderer_recovery.h"
#endif

TEST_CASE( "overmap_map_redraw_needed_only_when_view_changes", "[overmap]" )
{
    const overmap_ui::map_view_state drawn{ tripoint_abs_omt( 10, 20, 0 ), true };
    GIVEN( "TIMEOUT pass" ) {
        WHEN( "cursor and blink phase are unchanged, nothing animates" ) {
            THEN( "the map keeps its pixels" ) {
                CHECK_FALSE( overmap_ui::map_redraw_needed( "TIMEOUT", drawn, drawn, false ) );
            }
        }
        WHEN( "edge scroll or path replay moved the cursor" ) {
            const overmap_ui::map_view_state now{ tripoint_abs_omt( 11, 20, 0 ), true };
            THEN( "the map is redrawn" ) {
                CHECK( overmap_ui::map_redraw_needed( "TIMEOUT", drawn, now, false ) );
            }
        }
        WHEN( "blink phase flipped" ) {
            const overmap_ui::map_view_state now{ drawn.cursor, false };
            THEN( "the map is redrawn" ) {
                CHECK( overmap_ui::map_redraw_needed( "TIMEOUT", drawn, now, false ) );
            }
        }
        WHEN( "overmap tiles are animated" ) {
            THEN( "the map is redrawn" ) {
                CHECK( overmap_ui::map_redraw_needed( "TIMEOUT", drawn, drawn, true ) );
            }
        }
    }
    GIVEN( "any other action with an unchanged view" ) {
        const std::vector<std::string> actions = {
            "MOUSE_MOVE", "CONFIRM", "ANY_INPUT", "zoom_in", "TOGGLE_BLINKING", "SEARCH"
        };
        for( const std::string &action : actions ) {
            CAPTURE( action );
            CHECK( overmap_ui::map_redraw_needed( action, drawn, drawn, false ) );
        }
    }
}

#if defined(TILES)
TEST_CASE( "draw_om_clears_the_animated_flag_on_a_static_view", "[tiles][overmap]" )
{
    software_render_fixture fx;
    if( !fx.available() ) {
        WARN( "dummy SDL video backend unavailable; skipping" );
        return;
    }
    const std::shared_ptr<const tileset> ts =
        renderer_recovery_test_support::install_synthetic_bundle_with_highlight(
            "overmap_anim_ts", "color_pixel_darken", 1, 1 );
    REQUIRE( ts );
    const std::unique_ptr<cata_tiles> om = renderer_recovery_test_support::make_test_tiles( ts );
    GIVEN( "the overmap context drew an animated tile last frame" ) {
        renderer_recovery_test_support::set_has_animated_tiles( *om, true );
        WHEN( "draws a view with no animated tile" ) {
            renderer_recovery_test_support::draw_test_overmap( *om, get_avatar().pos_abs_omt() );
            THEN( "it doesn't report animation anymore" ) {
                CHECK_FALSE( om->has_animated_tiles() );
            }
        }
    }
}

// Personal fork (tools/perf/OVERMAP_UI.md): the overmap tile resolution cache
// draws the same sprites in the same order as the lookups it replaces, cold
// and warm, with a tileset that resolves nearly everything through the ASCII
// fallback.
TEST_CASE( "draw_om_tile_cache_draws_what_the_lookups_draw", "[tiles][overmap]" )
{
    software_render_fixture fx;
    if( !fx.available() ) {
        WARN( "dummy SDL video backend unavailable; skipping" );
        return;
    }
    const std::unique_ptr<cata_tiles> om =
        renderer_recovery_test_support::make_loaded_tiles( "ASCIITiles", 4 );
    REQUIRE( om );
    const tripoint_abs_omt home = get_avatar().pos_abs_omt();
    overmap_buffer.reveal( home.xy(), 40, 0 );
    const int saved_tw = OVERMAP_WINDOW_TERM_WIDTH;
    const int saved_th = OVERMAP_WINDOW_TERM_HEIGHT;
    // 100 x 60 OMTs in 8 x 16 cells at 2 px a tile
    OVERMAP_WINDOW_TERM_WIDTH = 100 * om->get_tile_width() / 8;
    OVERMAP_WINDOW_TERM_HEIGHT = 60 * om->get_tile_height() / 16;
    const std::vector<tripoint_abs_omt> centers = { home, home + point( 7, -3 ), home };
    const auto draw = [&]( const bool cached, const bool reset ) {
        if( reset ) {
            om->set_om_resolve_cache_enabled( cached );
        }
        std::vector<std::vector<std::string>> frames;
        std::vector<drawn_sprite_record> log;
        renderer_recovery_test_support::log_draw_light( *om, &log );
        renderer_recovery_test_support::draw_test_overmap_frames( *om, centers, [&]( size_t ) {
            std::vector<std::string> ids;
            ids.reserve( log.size() );
            for( const drawn_sprite_record &r : log ) {
                ids.push_back( r.id + "/" + std::to_string( static_cast<int>( r.light ) ) + "/" +
                               std::to_string( r.anchor.has_value() ) );
            }
            frames.push_back( std::move( ids ) );
            log.clear();
        } );
        renderer_recovery_test_support::log_draw_light( *om, nullptr );
        return frames;
    };
    const std::vector<std::vector<std::string>> plain = draw( false, true );
    CHECK( om->om_resolve_cache_size() == 0 );
    const std::vector<std::vector<std::string>> cached = draw( true, true );
    const size_t remembered = om->om_resolve_cache_size();
    CHECK( remembered > 0 );
    REQUIRE( plain.size() == cached.size() );
    for( size_t i = 0; i < plain.size(); ++i ) {
        CAPTURE( i );
        CHECK( plain[i].size() > 1000 );
        CHECK( plain[i] == cached[i] );
    }
    // the warm cache draws the same, and views already drawn add nothing
    const std::vector<std::vector<std::string>> again = draw( true, false );
    CHECK( again == plain );
    CHECK( om->om_resolve_cache_size() == remembered );
    OVERMAP_WINDOW_TERM_WIDTH = saved_tw;
    OVERMAP_WINDOW_TERM_HEIGHT = saved_th;
}
#endif // TILES
