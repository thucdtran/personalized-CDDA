// Personal fork: probes for e-devices holding many files (tools/perf/EFILES.md).
// Hidden; run with
//   ./tests/cata_test "perf_efiles_menu"
// CATA_PERF_EFILES_N sets the number of e-books on the source laptop (default 5000).
// Each mode is timed in the same process, interleaved, fast path on and off.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "cata_catch.h"
#include "efile_fastpath.h"
#include "efile_test_helpers.h"
#include "game_inventory.h"
#include "item.h"
#include "item_location.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "type_id.h"

static const itype_id itype_backpack( "backpack" );
static const itype_id itype_battery( "battery" );
static const itype_id itype_laptop( "laptop" );
static const itype_id itype_portable_hard_drive( "portable_hard_drive" );
static const itype_id itype_usb_drive( "usb_drive" );

namespace
{
using perf_clock = std::chrono::steady_clock;

double ms_since( perf_clock::time_point t0 )
{
    return std::chrono::duration<double, std::milli>( perf_clock::now() - t0 ).count();
}

double pct( std::vector<double> v, double q )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[std::min( v.size() - 1,
                                         static_cast<size_t>( q * ( v.size() - 1 ) + 0.5 ) )];
}

void line( const std::string &id, const std::vector<double> &ms )
{
    printf( "EFILES|%s|p50 %.3f|p95 %.3f|p99 %.3f|max %.3f|n %zu\n", id.c_str(), pct( ms, 0.5 ),
            pct( ms, 0.95 ), pct( ms, 0.99 ), ms.empty() ? 0.0 : *std::max_element( ms.begin(), ms.end() ),
            ms.size() );
    fflush( stdout );
}
} // namespace

// The file selection menu with every file of a 5k-e-book laptop selected: one
// redraw (the menu asks for its header stats 3 times per redraw), the redraw
// after toggling one file, and the activity start (total time of all files).
// "fast" (laptop to USB drive, compatible ports) and "slow" (laptop to laptop,
// a portable hard drive nearby: every file looks for external storage).
TEST_CASE( "perf_efiles_menu", "[.][perf][efiles_perf]" )
{
    const char *n_env = std::getenv( "CATA_PERF_EFILES_N" );
    const int n = n_env ? std::max( 10, std::atoi( n_env ) ) : 5000;
    const char *r_env = std::getenv( "CATA_PERF_EFILES_REPS" );
    const int reps = r_env ? std::max( 1, std::atoi( r_env ) ) : 3;
    clear_avatar();
    clear_map();
    avatar &u = get_avatar();
    u.wear_item( item( itype_backpack ), false );
    item a = efile_test::device( itype_laptop, n, 0 );
    a.ammo_set( itype_battery, 200 );
    u.wield( a );
    item b = efile_test::device( itype_laptop, 0, 0 );
    b.ammo_set( itype_battery, 200 );
    u.i_add( b );
    u.i_add( efile_test::device( itype_usb_drive, 0, 0 ) );
    get_map().add_item( u.pos_bub() + tripoint::east,
                        efile_test::device( itype_portable_hard_drive, 10, 0 ) );
    item_location laptop = u.get_wielded_item();
    item_location laptop_b;
    item_location usb;
    u.visit_items( [&]( const item_location & loc ) {
        if( loc->typeId() == itype_laptop && loc.get_item() != laptop.get_item() ) {
            laptop_b = loc;
        } else if( loc->typeId() == itype_usb_drive ) {
            usb = loc;
        }
        return VisitResponse::NEXT;
    } );
    REQUIRE( laptop_b );
    REQUIRE( usb );
    std::vector<std::pair<item_location, int>> all;
    for( item *f : laptop->efiles() ) {
        all.emplace_back( item_location( laptop, f ), 1 );
    }
    std::vector<std::pair<item_location, int>> all_but_one( all.begin() + 1, all.end() );

    for( const bool slow_ports : {
             false, true
         } ) {
        const item_location &target = slow_ports ? laptop_b : usb;
        const std::string tag = slow_ports ? "slow" : "fast";
        std::vector<double> redraw[2];
        std::vector<double> toggle[2];
        std::vector<double> start[2];
        for( int rep = 0; rep < reps; ++rep ) {
            for( const int mode : {
                     0, 1
                 } ) {
                efile_fastpath::set_override( mode );
                game_menus::inv::efile_select_stats_cache cache( u, laptop, { target }, target,
                        EF_COPY_FROM_THIS );
                static_cast<void>( cache( all ) );
                // a redraw (scrolling): the header asks three times
                perf_clock::time_point t0 = perf_clock::now();
                for( int k = 0; k < 3; ++k ) {
                    static_cast<void>( cache( all ) );
                }
                redraw[mode].push_back( ms_since( t0 ) );
                // toggling one file, then the redraw
                t0 = perf_clock::now();
                for( int k = 0; k < 3; ++k ) {
                    static_cast<void>( cache( all_but_one ) );
                }
                toggle[mode].push_back( ms_since( t0 ) );
                // the activity's total time, as start() sums it
                std::vector<item_location> files;
                for( const auto &p : all ) {
                    files.push_back( p.first );
                }
                t0 = perf_clock::now();
                {
                    const efile_fastpath::memo_scope memo;
                    static_cast<void>( efile_activity_actor::total_processing_time( laptop, { target }, files,
                                       EF_COPY_FROM_THIS, u, true ) );
                }
                start[mode].push_back( ms_since( t0 ) );
            }
        }
        efile_fastpath::set_override( -1 );
        for( const int mode : {
                 0, 1
             } ) {
            const std::string m = mode ? "fastpath" : "original";
            line( "menu_redraw_" + tag + "_" + m, redraw[mode] );
            line( "menu_toggle_" + tag + "_" + m, toggle[mode] );
            line( "activity_start_" + tag + "_" + m, start[mode] );
        }
    }
}

// upstream #86566: copying a photo gallery onto itself doubles it, so a phone
// can end up with one file holding a huge number of photos. Times, per gallery
// size: the phone's name (the sidebar, when wielded), copying the phone item,
// saving it to JSON, and merging the gallery into another device's gallery
// (what one copy of the file does).
TEST_CASE( "perf_efiles_gallery", "[.][perf][efiles_perf]" )
{
    for( const int photos : {
             2000, 20000, 200000
         } ) {
        clear_avatar();
        avatar &u = get_avatar();
        item phone = efile_test::device( itype_id( "smart_phone" ), 20, photos );
        u.wield( phone );
        item_location wielded = u.get_wielded_item();
        const std::string tag = std::to_string( photos );
        std::vector<double> name;
        std::vector<double> copy;
        std::vector<double> save;
        for( int rep = 0; rep < 5; ++rep ) {
            perf_clock::time_point t0 = perf_clock::now();
            static_cast<void>( u.weapname( true ) );
            name.push_back( ms_since( t0 ) );
            t0 = perf_clock::now();
            item c( *wielded );
            copy.push_back( ms_since( t0 ) );
            t0 = perf_clock::now();
            std::ostringstream os;
            JsonOut jsout( os );
            wielded->serialize( jsout );
            save.push_back( ms_since( t0 ) );
        }
        item *gallery = wielded->get_photo_gallery();
        REQUIRE( gallery != nullptr );
        std::vector<double> merge;
        for( int rep = 0; rep < 3; ++rep ) {
            item target_gallery( *gallery );
            const perf_clock::time_point t0 = perf_clock::now();
            std::vector<item::extended_photo_def> all;
            target_gallery.read_extended_photos( all, "CAMERA_EXTENDED_PHOTOS", false );
            gallery->read_extended_photos( all, "CAMERA_EXTENDED_PHOTOS", true );
            target_gallery.write_extended_photos( all, "CAMERA_EXTENDED_PHOTOS" );
            merge.push_back( ms_since( t0 ) );
        }
        line( "gallery_" + tag + "_name", name );
        line( "gallery_" + tag + "_item_copy", copy );
        line( "gallery_" + tag + "_save_json", save );
        line( "gallery_" + tag + "_merge_copy", merge );
    }
}
