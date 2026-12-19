#include <memory>
#include <string>

#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "debug.h"
#include "game.h"
#include "map.h"
#include "map_helpers.h"
#include "monster.h"
#include "overmapbuffer.h"
#include "point.h"
#include "type_id.h"

static const mtype_id mon_zombie( "mon_zombie" );

// A monster stored on the overmap is brought back while another creature stands
// on its tile (one that arrived while it was stored, e.g. through a teleport
// trap). It used to be forced onto that tile, and creature_tracker::add()
// refused it with "there's already a monster at ...". It now takes a free tile
// next to it.
TEST_CASE( "stored_monster_returns_beside_a_creature_on_its_tile", "[hordes][monster]" )
{
    clear_map();
    map &here = get_map();
    const tripoint_bub_ms pos( 40, 40, 0 );
    const tripoint_abs_ms abs_pos = here.get_abs( pos );
    const tripoint_abs_sm sm = project_to<coords::sm>( abs_pos );
    // nothing else stored in this submap
    overmap_buffer.spawn_monster( sm );
    clear_creatures();

    // the stored monster
    monster stored( mon_zombie );
    stored.spawn( pos );
    overmap_buffer.despawn_monster( stored );
    REQUIRE( overmap_buffer.entity_at( abs_pos ) != nullptr );

    // the newcomer on its tile
    monster *newcomer = g->place_critter_at( mon_zombie, pos );
    REQUIRE( newcomer != nullptr );
    REQUIRE( g->num_creatures() == 2 ); // avatar and the newcomer

    const std::string errors = capture_debugmsg_during( [&]() {
        overmap_buffer.spawn_monster( sm );
    } );
    CHECK( errors.empty() );
    CHECK( overmap_buffer.entity_at( abs_pos ) == nullptr );
    REQUIRE( g->num_creatures() == 3 );
    CHECK( get_creature_tracker().creature_at<monster>( abs_pos ) == newcomer );
    int beside = 0;
    for( monster &m : g->all_monsters() ) {
        if( &m != newcomer && square_dist( m.pos_abs(), abs_pos ) == 1 ) {
            ++beside;
        }
    }
    CHECK( beside == 1 );
}
