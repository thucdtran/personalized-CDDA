// Equivalence tests for the nested-container load fast paths
// (src/nested_load_fastpath.h, tools/perf/NESTED_CONTAINERS.md). The same
// saved items are loaded once with the original code
// (nested_load_fastpath::enabled = false) and once with the fast paths, and the
// results are compared exactly: every item's full serialized state, weight and
// volume, the uids the load draws (copying an item draws new ones), and a
// submap of MRE racks stored the way the save does and loaded back.

#include <cstdint>
#include <functional>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "coordinates.h"
#include "flexbuffer_json.h"
#include "game.h"
#include "item.h"
#include "item_factory.h"
#include "item_group.h"
#include "item_pocket.h"
#include "item_uid.h"
#include "itype.h"
#include "json.h"
#include "json_loader.h"
#include "map.h"
#include "map_helpers.h"
#include "mapbuffer.h"
#include "nested_load_fastpath.h"
#include "player_helpers.h"
#include "point.h"
#include "pocket_type.h"
#include "rng.h"
#include "submap.h"
#include "type_id.h"
#include "units.h"

static const furn_str_id furn_f_rack( "f_rack" );

static const item_group_id Item_spawn_data_MRE( "MRE" );

static const itype_id itype_9mm( "9mm" );
static const itype_id itype_anvil( "anvil" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bag_plastic( "bag_plastic" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_glock_19( "glock_19" );
static const itype_id itype_glockmag( "glockmag" );
static const itype_id itype_water_clean( "water_clean" );

namespace
{

struct nested_switch {
    bool saved = nested_load_fastpath::enabled;
    explicit nested_switch( bool on ) {
        nested_load_fastpath::enabled = on;
    }
    ~nested_switch() {
        nested_load_fastpath::enabled = saved;
    }
    nested_switch( const nested_switch & ) = delete;
    nested_switch &operator=( const nested_switch & ) = delete;
};

std::string to_json( const item &it )
{
    std::ostringstream ss;
    JsonOut jsout( ss );
    it.serialize( jsout );
    return ss.str();
}

// uids drawn after `base` written relative to it, so two runs that draw the
// same uids in the same order compare equal (the global counter differs)
std::string relative_uids( const std::string &json, int64_t base )
{
    static const std::regex uid_re( "\"uid\":([0-9]+)" );
    std::string out;
    std::sregex_iterator it( json.begin(), json.end(), uid_re );
    size_t last = 0;
    for( ; it != std::sregex_iterator(); ++it ) {
        const std::smatch &m = *it;
        out += json.substr( last, m.position( 0 ) - last );
        const int64_t v = std::stoll( m[1].str() );
        out += v > base ? "\"uid\":+" + std::to_string( v - base ) : m[0].str();
        last = m.position( 0 ) + m.length( 0 );
    }
    return out + json.substr( last );
}

struct loaded {
    std::string json;
    units::mass weight;
    units::volume volume;
    int nested = 0;
    int64_t uids_drawn = 0;
};

loaded load_item( const std::string &json, bool fast )
{
    nested_switch sw( fast );
    const int64_t base = generate_next_item_uid();
    item it;
    it.deserialize( json_loader::from_string( json ).get_object() );
    loaded ret;
    ret.json = relative_uids( to_json( it ), base );
    // how many uids the load drew
    ret.uids_drawn = generate_next_item_uid() - base;
    ret.weight = it.weight();
    ret.volume = it.volume();
    ret.nested = static_cast<int>( it.all_items_ptr().size() );
    return ret;
}

// sealed MREs (three levels), a loaded gun, a backpack of nested things, and
// items that don't fit where they were saved (the fallback paths)
std::vector<item> sample_items()
{
    std::vector<item> items;
    rng_set_engine_seed( 4242 );
    for( int i = 0; i < 60; ++i ) {
        for( item &it : item_group::items_from( Item_spawn_data_MRE, calendar::turn ) ) {
            items.push_back( it );
        }
    }
    item gun( itype_glock_19 );
    item mag( itype_glockmag );
    mag.ammo_set( itype_9mm );
    gun.put_in( mag, pocket_type::MAGAZINE_WELL );
    items.push_back( gun );

    item pack( itype_backpack );
    item bottle( itype_bottle_plastic );
    bottle.fill_with( item( itype_water_clean ) );
    pack.put_in( bottle, pocket_type::CONTAINER );
    for( item &it : item_group::items_from( Item_spawn_data_MRE, calendar::turn ) ) {
        pack.put_in( it, pocket_type::CONTAINER );
    }
    items.push_back( pack );

    // too big for its pocket: loads into a migration pocket
    item bag( itype_bag_plastic );
    bag.force_insert_item( item( itype_anvil ), pocket_type::CONTAINER );
    items.push_back( bag );

    // far more rounds than the magazine takes: the volume check can't stop at
    // the rounds' own term and falls back to the full scan
    item overfull( itype_glockmag );
    overfull.force_insert_item( item( itype_9mm, calendar::turn, 400 ), pocket_type::MAGAZINE );
    items.push_back( overfull );
    return items;
}

} // namespace

TEST_CASE( "nested_load_items_match_reference", "[nested_containers]" )
{
    const std::vector<item> items = sample_items();
    REQUIRE( items.size() > 60 );
    int checked = 0;
    for( const item &it : items ) {
        const std::string json = to_json( it );
        const loaded ref = load_item( json, false );
        const loaded fast = load_item( json, true );
        CAPTURE( it.typeId().str() );
        CHECK( fast.json == ref.json );
        CHECK( fast.weight == ref.weight );
        CHECK( fast.volume == ref.volume );
        CHECK( fast.nested == ref.nested );
        CHECK( fast.uids_drawn == ref.uids_drawn );
        ++checked;
    }
    CHECK( checked == static_cast<int>( items.size() ) );
}

TEST_CASE( "ammo_pocket_volume_fits_matches_capacity", "[nested_containers]" )
{
    nested_switch sw( true );
    const std::vector<const itype *> &all = item_controller->all();
    int checked = 0;
    for( const itype *t : all ) {
        for( const pocket_data &pd : t->pockets ) {
            if( pd.ammo_restriction.empty() ) {
                continue;
            }
            const units::volume cap = pd.volume_capacity();
            for( const itype *a : all ) {
                if( !a->ammo || pd.ammo_restriction.count( a->ammo->type ) == 0 ) {
                    continue;
                }
                const int stack = a->stack_size ? a->stack_size : 1;
                const units::volume term = 1_ml * divide_round_up(
                                               a->volume * pd.ammo_restriction.at( a->ammo->type ) / 1_ml, stack );
                for( const units::volume &v : {
                         0_ml, term - 1_ml, term, term + 1_ml, cap - 1_ml, cap, cap + 1_ml
                     } ) {
                    CAPTURE( t->get_id().str(), a->get_id().str(), units::to_milliliter( v ) );
                    CHECK( pd.volume_fits( v, *a ) == ( v <= cap ) );
                    ++checked;
                }
            }
            // an item of a type the pocket doesn't take: always the full check
            CHECK( pd.volume_fits( cap, *t ) == true );
            CHECK( pd.volume_fits( cap + 1_ml, *t ) == false );
        }
    }
    CHECK( checked > 100 );
}

// A submap full of MRE racks, stored as the save does and loaded back (the
// load the bubble does on entering), once on each path.
TEST_CASE( "nested_load_submap_matches_reference", "[nested_containers]" )
{
    clear_avatar();
    clear_map_without_vision();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    rng_set_engine_seed( 4242 );
    // racks west of the avatar, all on one submap or two
    for( int r = 0; r < 6; ++r ) {
        const tripoint_bub_ms p = c + tripoint( -2 - r, -2 + ( r % 2 ) * 4, 0 );
        here.furn_set( p, furn_f_rack );
        for( int i = 0; i < 15; ++i ) {
            for( item &it : item_group::items_from( Item_spawn_data_MRE, calendar::turn ) ) {
                here.add_item( p, it );
            }
        }
    }
    const auto store = []( const submap & sm ) {
        std::ostringstream ss;
        JsonOut jsout( ss );
        jsout.start_object();
        jsout.member( "version", savegame_version );
        sm.store( jsout );
        jsout.end_object();
        return ss.str();
    };
    int submaps = 0;
    for( const tripoint_bub_ms &p : {
             c + tripoint( -2, -2, 0 ), c + tripoint( -7, 2, 0 )
         } ) {
        const submap *sm = MAPBUFFER.lookup_submap( project_to<coords::sm>( here.get_abs( p ) ) );
        REQUIRE( sm != nullptr );
        const std::string saved = store( *sm );
        const auto load = [&]( bool fast ) {
            nested_switch sw( fast );
            const int64_t base = generate_next_item_uid();
            submap loaded;
            JsonObject jo = json_loader::from_string( saved ).get_object();
            jo.allow_omitted_members();
            const int version = jo.get_int( "version" );
            for( JsonMember member : jo ) {
                const std::string name = member.name();
                if( name != "version" ) {
                    loaded.load( member, name, version );
                }
            }
            std::string out = relative_uids( store( loaded ), base );
            return out + "|" + std::to_string( generate_next_item_uid() - base );
        };
        const std::string ref = load( false );
        const std::string fast = load( true );
        CHECK( ref.size() > 10000 );
        CHECK( fast == ref );
        CHECK( load( false ) == ref );
        ++submaps;
    }
    CHECK( submaps == 2 );
    clear_map_without_vision();
}
