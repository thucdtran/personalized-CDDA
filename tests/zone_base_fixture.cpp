#include "zone_base_fixture.h"

#include <string>
#include <utility>

#include "avatar.h"
#include "calendar.h"
#include "clzones.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "type_id.h"

static const faction_id faction_your_followers( "your_followers" );

namespace zone_base_fixture
{

namespace
{

struct zone_spec {
    const char *type;
    const char *filter; // LOOT_CUSTOM only
};

// zones that take the item mix below
const std::vector<zone_spec> taking_zones = {
    { "LOOT_CLOTHING", nullptr },
    { "LOOT_FOOD", nullptr },
    { "LOOT_TOOLS", nullptr },
    { "LOOT_SPARE_PARTS", nullptr },
    { "LOOT_WOOD", nullptr },
    { "LOOT_CONTAINERS", nullptr },
    { "LOOT_CUSTOM", "jeans" },
};

// zones none of the items go to
const std::vector<zone_spec> filler_zones = {
    { "LOOT_BOOKS", nullptr },
    { "LOOT_AMMO", nullptr },
    { "LOOT_GUNS", nullptr },
    { "LOOT_WEAPONS", nullptr },
    { "LOOT_CHEMICAL", nullptr },
    { "LOOT_DRINK", nullptr },
    { "LOOT_MAGAZINES", nullptr },
    { "LOOT_MANUALS", nullptr },
    { "LOOT_SEEDS", nullptr },
    { "LOOT_FUEL", nullptr },
    { "LOOT_CUSTOM", "c:books" },
    { "LOOT_CUSTOM", "katana" },
    { "LOOT_DRUGS", nullptr },
    { "LOOT_MODS", nullptr },
    { "LOOT_TRAPS", nullptr },
};

const std::vector<const char *> item_mix = {
    "jeans", "tshirt", "socks", "can_beans", "hammer", "scrap", "rock",
    "2x4", "bottle_plastic", "glass_shard", "welding_rod_steel", "pipe",
};

} // namespace

layout build( int zones, int items, bool sortable, bool carts, int dest_fill )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    const tripoint_bub_ms avatar_pos( 60, 69, 0 );
    g->place_player( avatar_pos );
    get_avatar().worn.wear_item( get_avatar(), item( itype_id( "backpack" ) ), false, false );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    map &here = get_map();
    zone_manager &mgr = zone_manager::get_manager();
    mgr.clear();

    layout lay;
    // 7x7 unsorted pile south of the avatar, its top row adjacent
    const tripoint_bub_ms pile_nw( 57, 70, 0 );
    for( int dy = 0; dy < 7; ++dy ) {
        for( int dx = 0; dx < 7; ++dx ) {
            lay.unsorted_tiles.push_back( pile_nw + tripoint( dx, dy, 0 ) );
        }
    }
    mapgen_place_zone( here.get_abs( pile_nw ), here.get_abs( pile_nw + tripoint( 6, 6, 0 ) ),
                       zone_type_id( "LOOT_UNSORTED" ), faction_your_followers, "Unsorted" );

    // destination zones: 10 per row, 8 tiles apart, rows north of the avatar
    for( int i = 0; i < zones; ++i ) {
        zone_spec spec;
        if( sortable && i < static_cast<int>( taking_zones.size() ) ) {
            spec = taking_zones[i];
        } else {
            const int j = sortable ? i - static_cast<int>( taking_zones.size() ) : i;
            spec = filler_zones[j % filler_zones.size()];
        }
        const tripoint_bub_ms nw( 24 + 8 * ( i % 10 ), 22 + 8 * ( i / 10 ), 0 );
        const tripoint_bub_ms se = nw + tripoint( 2, 2, 0 );
        const zone_type_id type( spec.type );
        mapgen_place_zone( here.get_abs( nw ), here.get_abs( se ), type, faction_your_followers,
                           std::string( spec.type ) + std::to_string( i ),
                           spec.filter != nullptr ? spec.filter : "" );
        for( int dy = 0; dy < 3; ++dy ) {
            for( int dx = 0; dx < 3; ++dx ) {
                lay.zone_tiles.push_back( nw + tripoint( dx, dy, 0 ) );
            }
        }
    }
    if( carts ) {
        const std::vector<std::pair<const char *, const char *>> cart_zones = {
            { "LOOT_CUSTOM", "socks" }, { "LOOT_FOOD", nullptr }, { "LOOT_CUSTOM", "c:books" },
        };
        for( size_t i = 0; i < cart_zones.size(); ++i ) {
            const tripoint_bub_ms pos( 70 + 3 * static_cast<int>( i ), 64, 0 );
            vehicle *cart = here.add_vehicle( vproto_id( "test_shopping_cart" ), pos, 0_degrees, 0,
                                              veh_spawn_status::UNDAMAGED );
            if( cart == nullptr ) {
                continue;
            }
            cart->set_owner( get_avatar() );
            mapgen_place_zone( here.get_abs( pos ), here.get_abs( pos ), zone_type_id( cart_zones[i].first ),
                               faction_your_followers, std::string( "cart" ) + std::to_string( i ),
                               cart_zones[i].second != nullptr ? cart_zones[i].second : "" );
            lay.cart_tiles.push_back( pos );
        }
        here.check_vehicle_zones( 0 );
        mgr.cache_vzones();
    }
    mgr.cache_data();

    for( const tripoint_bub_ms &p : lay.zone_tiles ) {
        for( int i = 0; i < dest_fill; ++i ) {
            here.add_item( p, item( itype_id( "scrap" ), calendar::turn_zero ) );
        }
    }
    for( int i = 0; i < items; ++i ) {
        const tripoint_bub_ms &p = lay.unsorted_tiles[i % lay.unsorted_tiles.size()];
        here.add_item( p, item( itype_id( item_mix[( i / lay.unsorted_tiles.size() ) %
                                                   item_mix.size()] ), calendar::turn_zero ) );
    }
    here.build_map_cache( 0, true );
    return lay;
}

int items_on( const std::vector<tripoint_bub_ms> &tiles )
{
    map &here = get_map();
    int n = 0;
    for( const tripoint_bub_ms &p : tiles ) {
        n += static_cast<int>( here.i_at( p ).size() );
    }
    return n;
}

} // namespace zone_base_fixture
