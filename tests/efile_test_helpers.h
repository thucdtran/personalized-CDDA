#pragma once
#ifndef CATA_TESTS_EFILE_TEST_HELPERS_H
#define CATA_TESTS_EFILE_TEST_HELPERS_H

// Personal fork: e-devices holding many files, for the e-file fast path tests
// and probes (tools/perf/EFILES.md).

#include <algorithm>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "item.h"
#include "item_factory.h"
#include "itype.h"
#include "pocket_type.h"
#include "type_id.h"

namespace efile_test
{

// every book type, sorted by id
inline const std::vector<const itype *> &book_types()
{
    static std::vector<const itype *> kinds;
    if( kinds.empty() ) {
        for( const itype *t : item_controller->all() ) {
            if( t->book ) {
                kinds.push_back( t );
            }
        }
        std::sort( kinds.begin(), kinds.end(), []( const itype * a, const itype * b ) {
            return a->get_id().str() < b->get_id().str();
        } );
    }
    return kinds;
}

// A browsed e-device holding `books` e-books (book types in turn from `first`)
// and, if photos > 0, one photo gallery of that many photos.
inline item device( const itype_id &dev, int books, int photos, int first = 0 )
{
    const std::vector<const itype *> &kinds = book_types();
    item d( dev, calendar::turn_zero );
    d.set_browsed( true );
    for( int i = 0; i < books; ++i ) {
        REQUIRE( d.put_in( item( kinds[( first + i ) % kinds.size()], calendar::turn_zero ),
                           pocket_type::E_FILE_STORAGE ).success() );
    }
    if( photos > 0 ) {
        item gallery( itype_id( "efile_photos" ), calendar::turn_zero );
        std::vector<item::extended_photo_def> v( photos );
        for( int i = 0; i < photos; ++i ) {
            v[i].quality = i % 5;
            v[i].name = "photo #" + std::to_string( i );
            v[i].description = "A blurry photo of a street corner. Day " + std::to_string( i % 90 ) + ".";
        }
        gallery.write_extended_photos( v, "CAMERA_EXTENDED_PHOTOS" );
        REQUIRE( d.put_in( gallery, pocket_type::E_FILE_STORAGE ).success() );
    }
    return d;
}

} // namespace efile_test

#endif // CATA_TESTS_EFILE_TEST_HELPERS_H
