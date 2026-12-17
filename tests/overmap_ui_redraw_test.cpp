#include <algorithm>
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

// Personal fork (tools/perf/OVERMAP_UI.md): the overmap tile graphic cache.
namespace
{
using drawn_frames = std::vector<std::vector<std::string>>;

// every sprite id, light policy and anchor drawn, in order, per frame
drawn_frames draw_om_frames( cata_tiles &om, const std::vector<tripoint_abs_omt> &centers )
{
    drawn_frames frames;
    std::vector<drawn_sprite_record> log;
    renderer_recovery_test_support::log_draw_light( om, &log );
    renderer_recovery_test_support::draw_test_overmap_frames( om, centers, [&]( size_t ) {
        std::vector<std::string> ids;
        ids.reserve( log.size() );
        for( const drawn_sprite_record &r : log ) {
            ids.push_back( r.id + "/" + std::to_string( static_cast<int>( r.light ) ) + "/" +
                           std::to_string( r.anchor.has_value() ) );
        }
        frames.push_back( std::move( ids ) );
        log.clear();
    } );
    renderer_recovery_test_support::log_draw_light( om, nullptr );
    return frames;
}

// the overmap area as 100 x 60 OMTs at `om`'s tile size, in 8 x 16 cells
struct om_view_size {
    int saved_w = OVERMAP_WINDOW_TERM_WIDTH;
    int saved_h = OVERMAP_WINDOW_TERM_HEIGHT;
    explicit om_view_size( const cata_tiles &om ) {
        set( om );
    }
    void set( const cata_tiles &om ) const {
        OVERMAP_WINDOW_TERM_WIDTH = std::max( 1, 100 * om.get_tile_width() / 8 );
        OVERMAP_WINDOW_TERM_HEIGHT = std::max( 1, 60 * om.get_tile_height() / 16 );
    }
    ~om_view_size() {
        OVERMAP_WINDOW_TERM_WIDTH = saved_w;
        OVERMAP_WINDOW_TERM_HEIGHT = saved_h;
    }
    om_view_size( const om_view_size & ) = delete;
    om_view_size &operator=( const om_view_size & ) = delete;
};
} // namespace

// Cold and warm, it draws the same sprites in the same order as the lookups
// it replaces, with a tileset that resolves nearly everything through the
// ASCII fallback; verify mode finds no difference.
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
    const om_view_size view( *om );
    const std::vector<tripoint_abs_omt> centers = { home, home + point( 7, -3 ), home };

    om->set_om_resolve_cache_enabled( false );
    const drawn_frames plain = draw_om_frames( *om, centers );
    CHECK( om->om_resolve_cache_size() == 0 );
    om->set_om_resolve_cache_enabled( true );
    const drawn_frames cached = draw_om_frames( *om, centers );
    const size_t remembered = om->om_resolve_cache_size();
    CHECK( remembered > 0 );
    REQUIRE( plain.size() == cached.size() );
    for( size_t i = 0; i < plain.size(); ++i ) {
        CAPTURE( i );
        CHECK( plain[i].size() > 1000 );
        CHECK( plain[i] == cached[i] );
    }
    // the warm cache draws the same, and views already drawn add nothing
    CHECK( draw_om_frames( *om, centers ) == plain );
    CHECK( om->om_resolve_cache_size() == remembered );
    // verify mode resolves every hit the slow way too
    om->set_om_resolve_verify( true );
    CHECK( draw_om_frames( *om, centers ) == plain );
    om->set_om_resolve_verify( false );
    CHECK( om->om_resolve_verify_failures() == 0 );
}

// Switching overmap tilesets mid-run (as the options menu does) empties the
// cache, and each tileset then draws what its own lookups draw.
TEST_CASE( "draw_om_tile_cache_follows_a_tileset_switch", "[tiles][overmap]" )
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
    const om_view_size view( *om );
    const std::vector<tripoint_abs_omt> centers = { home, home + point( -5, 4 ) };

    const auto plain_frames = [&]() {
        om->set_om_resolve_cache_enabled( false );
        drawn_frames f = draw_om_frames( *om, centers );
        om->set_om_resolve_cache_enabled( true );
        return f;
    };
    const drawn_frames ascii_plain = plain_frames();
    CHECK( draw_om_frames( *om, centers ) == ascii_plain );
    CHECK( om->om_resolve_cache_size() > 0 );

    REQUIRE( renderer_recovery_test_support::reload_tiles( *om, "Larwick Overmap", 4 ) );
    view.set( *om );
    CHECK( om->om_resolve_cache_size() == 0 );
    const drawn_frames larwick_cached = draw_om_frames( *om, centers );
    const drawn_frames larwick_plain = plain_frames();
    CHECK( larwick_cached == larwick_plain );
    CHECK( larwick_plain != ascii_plain );

    REQUIRE( renderer_recovery_test_support::reload_tiles( *om, "ASCIITiles", 4 ) );
    view.set( *om );
    CHECK( om->om_resolve_cache_size() == 0 );
    CHECK( draw_om_frames( *om, centers ) == ascii_plain );
    CHECK( om->om_resolve_verify_failures() == 0 );
}
#endif // TILES
