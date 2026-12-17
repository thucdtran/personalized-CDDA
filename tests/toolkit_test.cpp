#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "iteminfo_query.h"
#include "json.h"
#include "json_loader.h"
#include "map.h"
#include "map_helpers.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "point.h"
#include "toolkit.h"
#include "type_id.h"

static const itype_id itype_backpack( "backpack" );
static const itype_id itype_belt_grinder( "belt_grinder" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_saw( "saw" );

static const quality_id qual_BUTCHER( "BUTCHER" );
static const quality_id qual_GRIND( "GRIND" );
static const quality_id qual_HAMMER( "HAMMER" );
static const quality_id qual_SAW_W( "SAW_W" );

TEST_CASE( "toolkit_tag_is_an_item_variable", "[toolkit]" )
{
    item hammer( itype_hammer );
    CHECK_FALSE( toolkit::has_toolkit( hammer ) );
    toolkit::set_toolkit( hammer, "Workshop" );
    CHECK( toolkit::has_toolkit( hammer ) );
    CHECK( toolkit::toolkit_of( hammer ) == "Workshop" );
    CHECK( hammer.tname().find( "[T]" ) != std::string::npos );
    toolkit::set_toolkit( hammer, "" );
    CHECK_FALSE( toolkit::has_toolkit( hammer ) );
}

TEST_CASE( "toolkit_item_qualities", "[toolkit]" )
{
    toolkit::quality_levels levels;

    SECTION( "penalty levels count and are flagged" ) {
        toolkit::add_item_qualities( item( itype_saw ), false, levels );
        CHECK( levels.count( qual_SAW_W ) == 1 );
        REQUIRE( levels.count( qual_BUTCHER ) == 1 );
        CHECK( toolkit::is_penalty( levels.at( qual_BUTCHER ).lvl ) );
        CHECK_FALSE( toolkit::is_penalty( levels.at( qual_SAW_W ).lvl ) );
    }

    SECTION( "charged qualities are flagged" ) {
        toolkit::add_item_qualities( item( itype_belt_grinder ), false, levels );
        REQUIRE( levels.count( qual_GRIND ) == 1 );
        CHECK( levels.at( qual_GRIND ).lvl.needs_charge );
    }

    SECTION( "container contents count only when asked" ) {
        item bag( itype_backpack );
        REQUIRE( bag.put_in( item( itype_saw ), pocket_type::CONTAINER ).success() );
        toolkit::add_item_qualities( bag, false, levels );
        CHECK( levels.count( qual_SAW_W ) == 0 );
        toolkit::add_item_qualities( bag, true, levels );
        CHECK( levels.count( qual_SAW_W ) == 1 );
    }
}

TEST_CASE( "toolkit_compare", "[toolkit]" )
{
    toolkit::quality_levels have;
    toolkit::add_item_qualities( item( itype_rock ), false, have );
    REQUIRE( have.at( qual_HAMMER ).lvl.value == 1 );

    const toolkit::comparison c = toolkit::compare( item( itype_hammer ), have );
    bool hammer_improved = false;
    for( const auto &i : c.improved ) {
        if( std::get<0>( i ) == qual_HAMMER ) {
            hammer_improved = std::get<1>( i ).value == 1 && std::get<2>( i ).value == 3;
        }
    }
    CHECK( hammer_improved );
    CHECK_FALSE( c.added.empty() );

    const toolkit::comparison none = toolkit::compare( item( itype_rock ), have );
    CHECK( none.added.empty() );
    CHECK( none.improved.empty() );
}

TEST_CASE( "toolkit_registry_rescan_and_save", "[toolkit]" )
{
    clear_map();
    clear_avatar();
    avatar &u = get_avatar();
    map &here = get_map();
    toolkit::registry &reg = toolkit::get_registry();
    reg.clear();

    const tripoint_bub_ms pos = u.pos_bub() + tripoint::east;
    item hammer( itype_hammer );
    toolkit::set_toolkit( hammer, "Workshop" );
    here.add_item( pos, hammer );
    here.add_item( pos, item( itype_saw ) ); // untagged, not recorded

    item carried_saw( itype_saw );
    toolkit::set_toolkit( carried_saw, "Mobile" );
    u.i_add( carried_saw );

    reg.rescan( u, here );
    REQUIRE( reg.records().size() == 2 );
    CHECK( reg.toolkit_names() == std::vector<std::string> { "Mobile", "Workshop" } );
    CHECK( reg.levels_of( "Workshop" ).at( qual_HAMMER ).lvl.value == 3 );
    CHECK( reg.levels_of( "Workshop" ).count( qual_SAW_W ) == 0 );
    CHECK( reg.levels_of( "Mobile" ).count( qual_SAW_W ) == 1 );
    CHECK( toolkit::on_person( u ).count( qual_SAW_W ) == 1 );

    SECTION( "records survive a save round trip" ) {
        reg.target = toolkit::compare_target::one_toolkit;
        reg.target_toolkit = "Workshop";
        std::ostringstream os;
        JsonOut jsout( os );
        reg.serialize( jsout );
        reg.clear();
        JsonValue jv = json_loader::from_string( os.str() );
        reg.deserialize( jv.get_object() );
        CHECK( reg.records().size() == 2 );
        CHECK( reg.target == toolkit::compare_target::one_toolkit );
        CHECK( reg.target_toolkit == "Workshop" );
        CHECK( reg.levels_of( "Workshop" ).at( qual_HAMMER ).lvl.value == 3 );
    }

    SECTION( "items gone from the loaded map are dropped on rescan" ) {
        here.i_clear( pos );
        reg.rescan( u, here );
        CHECK( reg.toolkit_names() == std::vector<std::string> { "Mobile" } );
    }
    reg.clear();
}

TEST_CASE( "toolkit_line_in_item_info", "[toolkit]" )
{
    clear_avatar();
    toolkit::get_registry().clear();
    const std::vector<iteminfo_parts> parts = { iteminfo_parts::QUALITIES_TOOLKIT };
    const iteminfo_query query( parts );

    const auto versus_line = [&query]() {
        std::vector<iteminfo> info;
        item( itype_hammer ).info( info, &query, 1 );
        for( const iteminfo &line : info ) {
            if( line.sFmt.find( "Versus" ) != std::string::npos ) {
                return line.sFmt;
            }
        }
        return std::string();
    };
    CHECK( versus_line().find( "NEW" ) != std::string::npos );

    // Carrying a hammer already: a second one adds nothing, so no line.
    get_avatar().i_add( item( itype_hammer ) );
    CHECK( versus_line().empty() );
}
