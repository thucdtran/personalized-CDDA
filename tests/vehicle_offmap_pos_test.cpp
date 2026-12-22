#include <memory>
#include <vector>

#include "cata_catch.h"
#include "coordinates.h"
#include "map.h"
#include "map_helpers.h"
#include "mapbuffer.h"
#include "point.h"
#include "submap.h"
#include "type_id.h"
#include "units.h"
#include "vehicle.h"

static const ter_str_id ter_t_pavement( "t_pavement" );

static const vproto_id vehicle_prototype_bicycle( "bicycle" );

// A vehicle's submap position is not saved. A submap read back from disk into
// the map buffer, without entering the map (a power grid partner just outside
// it, say), must still give its vehicles their real position: the off-map
// solar catch-up looked up the tile under each panel and found submap (0,0,0).
TEST_CASE( "vehicle_read_from_disk_knows_its_position", "[vehicle][mapbuffer]" )
{
    clear_map();
    map &here = get_map();
    const tripoint_abs_omt far_omt = project_to<coords::omt>( here.get_abs_sub() ) +
                                     tripoint_rel_omt( 20, 20, 0 );
    tripoint_abs_ms expected_pos;
    tripoint_abs_sm expected_sm;
    {
        tinymap tm;
        tm.load( far_omt, false );
        map &m = *tm.cast_to_map();
        // A clear, empty spot: mapgen may have put walls or cars there.
        for( wrapped_vehicle &wv : m.get_vehicles() ) {
            m.destroy_vehicle( wv.v );
        }
        for( int x = 0; x < SEEX; ++x ) {
            for( int y = 0; y < SEEY; ++y ) {
                m.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_pavement );
                m.furn_set( tripoint_bub_ms( x, y, 0 ), furn_str_id::NULL_ID() );
            }
        }
        vehicle *veh = m.add_vehicle( vehicle_prototype_bicycle, tripoint_bub_ms( 5, 5, 0 ),
                                      0_degrees, 0, veh_spawn_status::UNDAMAGED, false, true );
        REQUIRE( veh != nullptr );
        expected_pos = veh->pos_abs();
        expected_sm = veh->sm_pos;
    }
    REQUIRE( expected_sm != tripoint_abs_sm::zero );

    // Write it out, drop it from memory, read it back.
    MAPBUFFER.save( false );
    MAPBUFFER.clear_outside_reality_bubble();
    submap *sm = MAPBUFFER.lookup_submap( expected_sm );
    REQUIRE( sm != nullptr );
    REQUIRE( sm->vehicles.size() == 1 );
    const vehicle &read_back = *sm->vehicles.front();
    CHECK( read_back.sm_pos == expected_sm );
    CHECK( read_back.pos_abs() == expected_pos );
}
