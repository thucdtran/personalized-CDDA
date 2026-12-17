#include <cstdint>
#include <cstdio>
#include <regex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "fire_burn.h"
#include "fire_fuel.h"
#include "flag.h"
#include "game.h"
#include "item.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mtype.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "pocket_type.h"
#include "rng.h"
#include "scent_map.h"
#include "submap.h"
#include "type_id.h"
#include "weather.h"

// Fire fuel summaries (src/fire_fuel.h) must not change any outcome: a fire
// walking only the items that are not inert must leave the same map as one
// walking every item. Each scene is built twice from the same seed and run
// with the summary off and on (on: rebuilt and compared every time one is
// reused, CATA_FIRE_FUEL_VERIFY's check); after every turn the items on every
// tile (serialized, in order), every field entry and the next random roll
// must be the same.
//
// Mid-run the scenes also change items behind the summary's back: an inert
// item converted in place into wood, an inert item assigned over with a
// burnable one, an inert item made a corpse, items added and removed. The
// summary must notice each (item stamp or item key epoch).

void build_burning_city( int houses, int windspeed );

static const field_type_str_id field_fd_fire( "fd_fire" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_brick( "brick" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_charcoal( "charcoal" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_dynamite( "dynamite" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_hinge( "hinge" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_lamp_oil( "lamp_oil" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_pipe( "pipe" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_spike( "spike" );
static const itype_id itype_steel_chunk( "steel_chunk" );
static const itype_id itype_steel_lump( "steel_lump" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

static const mtype_id mon_zombie( "mon_zombie" );

static const ter_str_id ter_t_concrete_roof( "t_concrete_roof" );
static const ter_str_id ter_t_floor( "t_floor" );

namespace
{

std::string item_state( const item &it )
{
    static const std::regex uid( "\"uid\":[0-9]+," );
    return std::regex_replace( serialize_wrapper( [&it]( JsonOut & jsout ) {
        it.serialize( jsout );
    } ), uid, "" );
}

// Inert items (metal, stone; checked below) with some that burn mixed in:
// wood, cloth, food (some frozen), containers with liquid, charges, a corpse,
// and now and then something that explodes.
item mixed_item( int n )
{
    switch( n % 16 ) {
        case 0:
            return item( itype_2x4 );
        case 1:
            return item( itype_rock );
        case 2:
            return item( itype_crowbar );
        case 3:
            return item( itype_scrap );
        case 4:
            return item( itype_steel_chunk );
        case 5:
            return item( itype_pipe );
        case 6:
            return item( itype_jeans );
        case 7:
            return item( itype_glass_shard );
        case 8: {
            item meat( itype_meat_cooked );
            meat.set_flag( n % 32 == 8 ? flag_FROZEN : flag_COLD );
            return meat;
        }
        case 9:
            return item( itype_spike );
        case 10: {
            item bottle( itype_bottle_plastic );
            bottle.put_in( item( itype_water_clean ), pocket_type::CONTAINER );
            return bottle;
        }
        case 11:
            return item( itype_charcoal, calendar::turn, 20 );
        case 12:
            if( n % 64 == 12 ) {
                return item( itype_dynamite );
            }
            return item( itype_steel_lump );
        case 13:
            return n % 48 == 13 ? item::make_corpse( mon_zombie, calendar::turn ) : item( itype_hinge );
        case 14:
            return item( itype_can_beans );
        default:
            return n % 3 == 0 ? item( itype_lamp_oil, calendar::turn, 30 ) : item( itype_brick );
    }
}

struct turn_state {
    std::vector<std::tuple<int, int, int, std::string>> items;
    std::vector<std::tuple<int, int, int, int, int, int>> fields;
    std::vector<int> scent;
    int next_roll = 0;
};

turn_state take_state( const tripoint_bub_ms &lo, const tripoint_bub_ms &hi )
{
    map &here = get_map();
    turn_state s;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                s.fields.emplace_back( p.x(), p.y(), z, fe.first.to_i(), fe.second.get_field_intensity(),
                                       to_turns<int>( fe.second.get_field_age() ) );
            }
        }
    }
    for( int x = lo.x(); x <= hi.x(); ++x ) {
        for( int y = lo.y(); y <= hi.y(); ++y ) {
            for( int z = lo.z(); z <= hi.z(); ++z ) {
                const tripoint_bub_ms p( x, y, z );
                // read through a const map: i_at() would renew the tile's stamp
                for( const item &it : static_cast<const map &>( here ).maptile_at( p ).get_items() ) {
                    s.items.emplace_back( x, y, z, item_state( it ) );
                }
            }
        }
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        s.scent.push_back( get_scent().get( p ) );
    }
    // the next roll, without taking it
    cata_default_random_engine copy = rng_get_engine();
    s.next_roll = std::uniform_int_distribution<int>( 0, 1000000000 )( copy );
    return s;
}

void reset_world()
{
    clear_avatar();
    clear_map_without_vision( -2, 1 );
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        clear_fields( z );
    }
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    get_scent().reset();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    here.build_map_cache( 0, true );
}

// Items whose address the scene keeps, to change them in place mid-run.
struct planted {
    item *to_convert = nullptr;
    item *to_assign = nullptr;
    item *to_corpse = nullptr;
    tripoint_bub_ms add_at;
    tripoint_bub_ms remove_at;
};

// A 16x16 block of burning item tiles straddling submap borders, half of it
// under a roof, from a fixed seed.
planted build_mixed_scene( int per_tile, tripoint_bub_ms &lo, tripoint_bub_ms &hi )
{
    rng_set_engine_seed( 2468 );
    reset_world();
    map &here = get_map();
    get_weather().windspeed = 20;
    get_weather().winddirection = 200;
    const tripoint_bub_ms block( 66, 38, 0 );
    const int side = 16;
    lo = block;
    hi = block + tripoint( side - 1, side - 1, 0 );
    int n = 0;
    planted pl;
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            if( dx < side / 2 ) {
                here.ter_set( p, ter_t_floor );
                here.ter_set( p + tripoint::above, ter_t_concrete_roof );
            }
            for( int i = 0; i < per_tile; ++i ) {
                here.add_item( p, mixed_item( n++ ) );
            }
            if( ( dx * 5 + dy * 3 ) % 4 != 0 ) {
                here.add_field( p, field_fd_fire, 1 + ( dx * 7 + dy ) % 3 );
            }
        }
    }
    // three burning tiles with only inert items; keep pointers to them
    const tripoint_bub_ms a = block + tripoint( 3, 5, 0 );
    const tripoint_bub_ms b = block + tripoint( 11, 6, 0 );
    const tripoint_bub_ms c = block + tripoint( 9, 13, 0 );
    for( const tripoint_bub_ms &p : {
             a, b, c
         } ) {
        here.i_clear( p );
        for( int i = 0; i < 6; ++i ) {
            here.add_item( p, item( i % 2 ? itype_steel_chunk : itype_pipe ) );
        }
        here.add_field( p, field_fd_fire, 2 );
    }
    pl.to_convert = &*std::next( here.i_at( a ).begin(), 2 );
    pl.to_assign = &*std::next( here.i_at( b ).begin(), 4 );
    pl.to_corpse = &*std::next( here.i_at( c ).begin(), 1 );
    pl.add_at = block + tripoint( 12, 2, 0 );
    pl.remove_at = block + tripoint( 2, 12, 0 );
    here.build_map_cache( 0, true );
    return pl;
}

std::vector<turn_state> run_mixed( bool summary, int turns, bool verify = true )
{
    tripoint_bub_ms lo;
    tripoint_bub_ms hi;
    const planted pl = build_mixed_scene( 6, lo, hi );
    map &here = get_map();
    fire_fuel_summary::enabled = summary;
    fire_fuel_summary::verify = summary && verify;
    std::vector<turn_state> states;
    rng_set_engine_seed( 13579 );
    for( int t = 0; t < turns; ++t ) {
        if( t == 6 ) {
            // in place, behind the stamp's back (no map access): the summary
            // must notice through the item key epoch
            pl.to_convert->convert( itype_2x4 );
            *pl.to_assign = item( itype_tshirt );
            pl.to_corpse->set_mtype( &mon_zombie.obj() );
        }
        if( t == 9 ) {
            here.add_item( pl.add_at, item( itype_jeans ) );
            map_stack st = here.i_at( pl.remove_at );
            if( !st.empty() ) {
                st.erase( st.begin() );
            }
        }
        here.process_fields();
        calendar::turn += 1_turns;
        states.push_back( take_state( lo, hi ) );
    }
    fire_fuel_summary::enabled = true;
    fire_fuel_summary::verify = false;
    return states;
}

void check_same_states( const std::vector<turn_state> &a, const std::vector<turn_state> &b )
{
    REQUIRE( a.size() == b.size() );
    for( size_t t = 0; t < a.size(); ++t ) {
        CAPTURE( t );
        CHECK( a[t].items.size() == b[t].items.size() );
        if( a[t].items != b[t].items ) {
            for( size_t i = 0; i < std::min( a[t].items.size(), b[t].items.size() ); ++i ) {
                if( a[t].items[i] != b[t].items[i] ) {
                    CAPTURE( i, std::get<3>( a[t].items[i] ), std::get<3>( b[t].items[i] ) );
                    CHECK( false );
                    break;
                }
            }
        }
        CHECK( a[t].fields == b[t].fields );
        CHECK( a[t].scent == b[t].scent );
        CHECK( a[t].next_roll == b[t].next_roll );
        if( a[t].items != b[t].items || a[t].fields != b[t].fields || a[t].next_roll != b[t].next_roll ) {
            break;
        }
    }
}

} // namespace

TEST_CASE( "fire_fuel_summary_inert_items", "[fire][fire_fuel]" )
{
    for( const itype_id &t : {
             itype_rock, itype_crowbar, itype_scrap, itype_steel_chunk, itype_pipe, itype_spike,
             itype_steel_lump, itype_hinge, itype_brick, itype_glass_shard
         } ) {
        CAPTURE( t.str() );
        const item it( t );
        // inert means: no burn, no fuel, no smoke at any intensity, no explosion
        if( item_fire_inert( it ) ) {
            for( int i = 1; i <= 3; ++i ) {
                for( const bool contained : {
                         false, true
                     } ) {
                    fire_data frd( i, contained );
                    CHECK( it.burn_amount( frd ) == 0.0f );
                    CHECK( frd.fuel_produced == 0.0f );
                    CHECK( frd.smoke_produced == 0.0f );
                }
            }
            CHECK_FALSE( it.will_explode_in_fire() );
        }
    }
    CHECK( item_fire_inert( item( itype_pipe ) ) );
    CHECK( item_fire_inert( item( itype_steel_chunk ) ) );
    CHECK_FALSE( item_fire_inert( item( itype_2x4 ) ) );
    CHECK_FALSE( item_fire_inert( item( itype_jeans ) ) );
    CHECK_FALSE( item_fire_inert( item( itype_charcoal, calendar::turn, 20 ) ) );
    CHECK_FALSE( item_fire_inert( item( itype_lamp_oil, calendar::turn, 20 ) ) );
    CHECK_FALSE( item_fire_inert( item::make_corpse( mon_zombie, calendar::turn ) ) );
    CHECK( item( itype_dynamite ).will_explode_in_fire() );
    CHECK_FALSE( item_fire_inert( item( itype_dynamite ) ) );

    // assignment and convert advance the epoch when the key changes
    item a( itype_rock );
    const std::uint64_t e0 = item_fire_key_epoch;
    a = item( itype_rock );
    CHECK( item_fire_key_epoch == e0 );
    a = item( itype_2x4 );
    CHECK( item_fire_key_epoch != e0 );
    const std::uint64_t e1 = item_fire_key_epoch;
    item b( itype_scrap );
    b.convert( itype_rock );
    CHECK( item_fire_key_epoch != e1 );
}

TEST_CASE( "fire_fuel_summary_is_equivalent_mixed_scene", "[fire][fire_fuel][field]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = 40;
    // warm up lazy one-off draws
    ( void )run_mixed( false, 2 );
    ( void )run_mixed( true, 2 );
    const std::vector<turn_state> off = run_mixed( false, turns );
    const std::vector<turn_state> off2 = run_mixed( false, turns );
    REQUIRE( off.back().items == off2.back().items );
    REQUIRE( off.back().next_roll == off2.back().next_roll );
    fire_fuel_summary::stats = fire_fuel_summary::counters();
    const std::vector<turn_state> on = run_mixed( true, turns );
    const fire_fuel_summary::counters st = fire_fuel_summary::stats;
    printf( "fire fuel summary, mixed scene: reused %llu, rebuilt %llu, explosive %llu, colony walks %llu, items skipped %llu, mismatches %llu\n",
            static_cast<unsigned long long>( st.reused ), static_cast<unsigned long long>( st.rebuilt ),
            static_cast<unsigned long long>( st.explosive ), static_cast<unsigned long long>( st.full_walks ),
            static_cast<unsigned long long>( st.items_skipped ),
            static_cast<unsigned long long>( st.mismatches ) );
    // the scene burns, and the summary is used and reused
    CHECK( off.back().items.size() < off.front().items.size() );
    CHECK( st.reused > 0 );
    CHECK( st.items_skipped > 0 );
    CHECK( st.explosive > 0 );
    CHECK( st.mismatches == 0 );
    check_same_states( off, on );
    // and as the game runs it: no cross-check repairing a stale summary
    const std::vector<turn_state> on_plain = run_mixed( true, turns, false );
    check_same_states( off, on_plain );
}

namespace
{
std::vector<turn_state> run_city( bool summary, int houses, int inert, int turns,
                                  bool verify = true )
{
    rng_set_engine_seed( 97531 );
    build_burning_city( houses, 10 );
    map &here = get_map();
    tripoint_bub_ms lo( MAPSIZE_X, MAPSIZE_Y, 0 );
    tripoint_bub_ms hi( 0, 0, 1 );
    int n = 0;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        if( here.field_at( p ).find_field( field_fd_fire ) ) {
            for( int j = 0; j < inert; ++j ) {
                here.add_item( p, mixed_item( ( n++ * 7 ) % 5 + 1 ) );
            }
            lo = tripoint_bub_ms( std::min( lo.x(), p.x() ), std::min( lo.y(), p.y() ), 0 );
            hi = tripoint_bub_ms( std::max( hi.x(), p.x() ), std::max( hi.y(), p.y() ), 1 );
        }
    }
    fire_fuel_summary::enabled = summary;
    fire_fuel_summary::verify = summary && verify;
    std::vector<turn_state> states;
    rng_set_engine_seed( 8642 );
    for( int t = 0; t < turns; ++t ) {
        here.process_fields();
        calendar::turn += 1_turns;
        if( t % 5 == 4 || t == turns - 1 ) {
            states.push_back( take_state( lo, hi ) );
        }
    }
    fire_fuel_summary::enabled = true;
    fire_fuel_summary::verify = false;
    return states;
}
} // namespace

TEST_CASE( "fire_fuel_summary_is_equivalent_burning_city", "[fire][fire_fuel][field]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = 30;
    const std::vector<turn_state> off = run_city( false, 4, 4, turns );
    fire_fuel_summary::stats = fire_fuel_summary::counters();
    const std::vector<turn_state> on = run_city( true, 4, 4, turns );
    const fire_fuel_summary::counters st = fire_fuel_summary::stats;
    printf( "fire fuel summary, 4x4 city: reused %llu, rebuilt %llu, colony walks %llu, items skipped %llu, mismatches %llu\n",
            static_cast<unsigned long long>( st.reused ), static_cast<unsigned long long>( st.rebuilt ),
            static_cast<unsigned long long>( st.full_walks ), static_cast<unsigned long long>( st.items_skipped ),
            static_cast<unsigned long long>( st.mismatches ) );
    CHECK( st.reused > st.rebuilt );
    CHECK( st.mismatches == 0 );
    check_same_states( off, on );
    check_same_states( off, run_city( true, 4, 4, turns, false ) );
}
