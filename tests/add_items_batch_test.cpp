// Equivalence tests for map::add_items_batch: the stored-volume memo used while
// spawning many items must give exactly the same map, item order and RNG state
// as re-summing every tile's volume on every add (map::add_items_batch_enabled =
// false is the old path).

#include <functional>
#include <list>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "activity_handlers.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "item.h"
#include "item_group.h"
#include "map.h"
#include "map_helpers.h"
#include "mapgen.h"
#include "mapgendata.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "string_formatter.h"
#include "type_id.h"

static const furn_str_id furn_f_bookcase( "f_bookcase" );

static const item_group_id Item_spawn_data_digging_soil_loam_50L( "digging_soil_loam_50L" );
static const item_group_id Item_spawn_data_guns_pistol_common( "guns_pistol_common" );

static const itype_id itype_apple( "apple" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_chem_sulphuric_acid( "chem_sulphuric_acid" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );

static const mtype_id mon_zombie( "mon_zombie" );

static const update_mapgen_id update_mapgen_fbmc_radio_tower_1_prepalisade(
    "fbmc_radio_tower_1_prepalisade" );

namespace
{

// Every item on the tiles around center, in stack order, plus the next RNG roll.
struct outcome {
    std::vector<std::string> tiles;
    std::vector<std::string> returned;
    int next_roll = 0;
};

std::string describe( const item &it )
{
    return string_format( "%s c%d v%d d%d a%d dirty%d", it.typeId().str(), it.charges,
                          units::to_milliliter( it.volume() ), it.damage(), it.active ? 1 : 0,
                          it.has_own_flag( flag_id( "DIRTY" ) ) ? 1 : 0 );
}

void snapshot( map &m, const tripoint_bub_ms &center, int r, outcome &o )
{
    for( int dx = -r; dx <= r; ++dx ) {
        for( int dy = -r; dy <= r; ++dy ) {
            const tripoint_bub_ms p = center + tripoint( dx, dy, 0 );
            std::string s = string_format( "(%d,%d) n=%zu:", dx, dy, m.i_at( p ).size() );
            for( const item &it : m.i_at( p ) ) {
                s += " [" + describe( it ) + "]";
            }
            o.tiles.push_back( s );
        }
    }
}

// Run the same seeded scenario with the memo on and off.
// setup runs before the RNG is seeded.
std::pair<outcome, outcome> run_both( const std::function<void( outcome & )> &scenario,
                                      const std::function<void()> &setup = {} )
{
    std::pair<outcome, outcome> res;
    const bool was_enabled = map::add_items_batch_enabled;
    // A discarded warm-up pass first: some code does one-time setup that draws from
    // the RNG (null_item_reference()'s static item, for one, is built on the first
    // call and item() picks a variant). Without it the first compared pass would
    // draw extra rolls the second doesn't, whichever mode goes first.
    for( int pass = 0; pass < 3; ++pass ) {
        const bool enabled = pass == 2;
        map::add_items_batch_enabled = enabled;
        clear_map_without_vision();
        if( setup ) {
            setup();
        }
        rng_set_engine_seed( 1234567 );
        outcome warm_up;
        outcome &o = pass == 0 ? warm_up : enabled ? res.second : res.first;
        scenario( o );
        o.next_roll = rng( 0, 1000000000 );
    }
    map::add_items_batch_enabled = was_enabled;
    return res;
}

void check_same( const std::pair<outcome, outcome> &r )
{
    REQUIRE( r.first.tiles.size() == r.second.tiles.size() );
    for( size_t i = 0; i < r.first.tiles.size(); ++i ) {
        CAPTURE( i );
        CHECK( r.first.tiles[i] == r.second.tiles[i] );
    }
    CHECK( r.first.returned == r.second.returned );
    CHECK( r.first.next_roll == r.second.next_roll );
}

std::vector<item> mixed_items( int n )
{
    std::vector<item> v;
    for( int i = 0; i < n; ++i ) {
        switch( i % 9 ) {
            case 0:
                v.emplace_back( itype_welding_rod_steel );
                break;
            case 1:
                v.emplace_back( itype_nail, calendar::turn, 7 ); // merges into one stack
                break;
            case 2:
                v.emplace_back( itype_apple ); // temperature tracked: processed on add
                break;
            case 3:
                v.push_back( item::make_corpse( mon_zombie, calendar::turn ) );
                break;
            case 4:
                v.emplace_back( itype_water_clean, calendar::turn, 3 ); // liquid
                break;
            case 5:
                v.emplace_back( itype_rock );
                break;
            case 6:
                v.emplace_back( itype_jeans );
                break;
            case 7:
                v.emplace_back( itype_can_beans );
                break;
            default:
                if( i % 27 == 8 ) {
                    v.emplace_back( itype_chem_sulphuric_acid, calendar::turn, 1 ); // drop action
                } else {
                    v.emplace_back( itype_rock );
                }
                break;
        }
    }
    return v;
}

} // namespace

TEST_CASE( "add_items_batch_spawn_items_matches_unbatched", "[map][items][add_items_batch]" )
{
    const tripoint_bub_ms center( 60, 60, 0 );
    SECTION( "mixed items onto an empty tile" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            for( item *it : here.spawn_items( center, mixed_items( 300 ) ) ) {
                o.returned.push_back( describe( *it ) );
            }
            snapshot( here, center, 2, o );
        } ) );
    }
    SECTION( "mixed items onto a nearly full tile overflow to neighbours" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            // Fill to within a few rocks of the tile's volume limit.
            const item rock( itype_rock );
            while( here.free_volume( center ) >= rock.volume() * 20 ) {
                here.add_item( center, rock );
            }
            for( int round = 0; round < 3; ++round ) {
                for( item *it : here.spawn_items( center, mixed_items( 200 ) ) ) {
                    o.returned.push_back( describe( *it ) );
                }
            }
            snapshot( here, center, 3, o );
        } ) );
    }
    SECTION( "non-food items onto a nearly full tile (memo stays live)" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            const item rock( itype_rock );
            while( here.free_volume( center ) >= rock.volume() * 40 ) {
                here.add_item( center, rock );
            }
            std::vector<item> v;
            for( int i = 0; i < 400; ++i ) {
                v.emplace_back( i % 3 == 0 ? itype_jeans : i % 3 == 1 ? itype_rock : itype_welding_rod_steel );
                if( i % 50 == 0 ) {
                    v.emplace_back( itype_nail, calendar::turn, 9 );
                }
            }
            for( item *it : here.spawn_items( center, v ) ) {
                o.returned.push_back( describe( *it ) );
            }
            snapshot( here, center, 3, o );
        } ) );
    }
    SECTION( "furniture with a small volume limit" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            here.furn_set( center, furn_f_bookcase );
            for( item *it : here.spawn_items( center, mixed_items( 400 ) ) ) {
                o.returned.push_back( describe( *it ) );
            }
            snapshot( here, center, 3, o );
        } ) );
    }
}

TEST_CASE( "add_items_batch_place_items_matches_unbatched", "[map][items][add_items_batch]" )
{
    const tripoint_bub_ms center( 60, 60, 0 );
    SECTION( "one tile, repeated soil spawns, inside an outer batch (as mapgen repeat does)" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            map::add_items_batch outer( here );
            for( int i = 0; i < 400; ++i ) {
                for( item *it : here.place_items( Item_spawn_data_digging_soil_loam_50L, 99, center, center,
                                                  true, calendar::turn ) ) {
                    o.returned.push_back( describe( *it ) );
                }
            }
            snapshot( here, center, 3, o );
        } ) );
    }
    SECTION( "guns get magazines after the add loop" ) {
        check_same( run_both( [&]( outcome & o ) {
            map &here = get_map();
            map::add_items_batch outer( here );
            for( int i = 0; i < 60; ++i ) {
                for( item *it : here.place_items( Item_spawn_data_guns_pistol_common, 100, center, center,
                                                  true, calendar::turn, 100, 100 ) ) {
                    o.returned.push_back( describe( *it ) );
                }
                for( item *it : here.place_items( Item_spawn_data_digging_soil_loam_50L, 100, center,
                                                  center, true, calendar::turn ) ) {
                    o.returned.push_back( describe( *it ) );
                }
            }
            snapshot( here, center, 3, o );
        } ) );
    }
}

// The update mapgen that made this worth doing: 1080 soil spawns onto one tile.
TEST_CASE( "add_items_batch_radio_tower_blueprint_matches_unbatched",
           "[map][items][add_items_batch][mapgen]" )
{
    std::pair<outcome, outcome> res;
    const bool was_enabled = map::add_items_batch_enabled;
    // Pass 0 is a discarded warm-up, as in run_both().
    for( int pass = 0; pass < 3; ++pass ) {
        const bool enabled = pass == 2;
        map::add_items_batch_enabled = enabled;
        rng_set_engine_seed( 7654321 );
        outcome warm_up;
        outcome &o = pass == 0 ? warm_up : enabled ? res.second : res.first;
        small_fake_map tmp_map( ter_str_id( "t_dirt" ).id() );
        mapgendata base_md( *tmp_map.cast_to_map(), mapgendata::dummy_settings );
        mapgendata md( base_md, mapgen_arguments{} );
        md.skip = { mapgen_phase::zones };
        const auto fn = update_mapgens.find( update_mapgen_fbmc_radio_tower_1_prepalisade );
        REQUIRE( fn != update_mapgens.end() );
        REQUIRE( fn->second.funcs()[0]->update_map( md ).success() );
        snapshot( *tmp_map.cast_to_map(), tripoint_bub_ms( 4, 9, 0 ), 4, o );
        o.next_roll = rng( 0, 1000000000 );
    }
    map::add_items_batch_enabled = was_enabled;
    // The pile is big enough to overflow the tile.
    CHECK( res.first.tiles.size() == 81 );
    check_same( res );
}

TEST_CASE( "add_items_batch_drop_on_map_matches_unbatched", "[map][items][add_items_batch]" )
{
    const tripoint_bub_ms center( 60, 60, 0 );
    check_same( run_both( [&]( outcome & o ) {
        avatar &u = get_avatar();
        map &here = get_map();
        const item rock( itype_rock );
        while( here.free_volume( center ) >= rock.volume() * 30 ) {
            here.add_item( center, rock );
        }
        for( int round = 0; round < 4; ++round ) {
            std::vector<item> v = mixed_items( 150 );
            if( round == 3 ) {
                // No temperature-tracked items: the memo stays live for the whole drop.
                v.clear();
                for( int i = 0; i < 300; ++i ) {
                    v.emplace_back( i % 3 == 0 ? itype_jeans : i % 3 == 1 ? itype_rock : itype_welding_rod_steel );
                }
                v.emplace_back( itype_nail, calendar::turn, 9 );
            }
            const std::list<item> dropped( v.begin(), v.end() );
            for( const item_location &loc : drop_on_map( u, item_drop_reason::deliberate, dropped, &here,
                    center ) ) {
                o.returned.push_back( describe( *loc ) + string_format( " @%d,%d",
                                      loc.pos_bub( here ).x(), loc.pos_bub( here ).y() ) );
            }
        }
        snapshot( here, center, 3, o );
    }, [&]() {
        // Setting up the avatar uses the RNG; do it before seeding. Keep the
        // dropper off the pile so acid landing there doesn't hit them.
        clear_avatar();
        get_avatar().setpos( get_map(), center + tripoint( -8, -8, 0 ) );
    } ) );
}
