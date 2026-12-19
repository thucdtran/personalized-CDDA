#include <cstdio>
#include <string>

#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "map.h"
#include "mapgen_functions.h"
#include "mapgendata.h"
#include "type_id.h"
#include "visitable.h"

// Hidden census (run by name): how many of an item a building's mapgen spawns,
// over many runs. Compares builds for changes in item distribution:
//   cata_test "item_spawn_census_hardware_nails"
static const itype_id itype_nail( "nail" );
static const ter_str_id ter_t_dirt( "t_dirt" );
static const furn_str_id furn_f_null( "f_null" );

TEST_CASE( "item_spawn_census_hardware_nails", "[.][census]" )
{
    const int runs = 200;
    for( const char *variant : {
             "s_hardware", "s_hardware_1", "s_hardware_2", "s_hardware_3"
         } ) {
        long nails = 0;
        long stacks = 0;
        long most = 0;
        long items = 0;
        for( int i = 0; i < runs; ++i ) {
            const tripoint_abs_omt pos( 50, 50, 0 );
            smallmap tm;
            tm.load( pos, false );
            map &m = *tm.cast_to_map();
            for( const tripoint_bub_ms &p : m.points_on_zlevel( 0 ) ) {
                m.i_clear( p );
                m.furn_set( p, furn_f_null );
                m.ter_set( p, ter_t_dirt );
            }
            mapgendata md( pos, m, 0.0f, calendar::turn, nullptr );
            REQUIRE( run_mapgen_func( variant, md ) );
            long here = 0;
            for( const tripoint_bub_ms &p : m.points_on_zlevel( 0 ) ) {
                for( item &it : m.i_at( p ) ) {
                    it.visit_items( [&]( item * e, item * ) {
                        ++items;
                        if( e->typeId() == itype_nail ) {
                            here += e->charges;
                            ++stacks;
                        }
                        return VisitResponse::NEXT;
                    } );
                }
            }
            nails += here;
            most = std::max( most, here );
        }
        std::printf( "census %-14s runs %d: nails/run %.1f, nail stacks/run %.2f, max nails %ld, items/run %.1f\n",
                     variant, runs, static_cast<double>( nails ) / runs,
                     static_cast<double>( stacks ) / runs, most, static_cast<double>( items ) / runs );
    }
}
