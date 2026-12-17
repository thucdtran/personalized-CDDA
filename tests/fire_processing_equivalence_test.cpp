#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <regex>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "coordinates.h"
#include "field.h"
#include "fire.h"
#include "fire_burn.h"
#include "flag.h"
#include "game.h"
#include "item.h"
#include "item_lookup_reference.h"
#include "item_pocket.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "mtype.h"
#include "player_helpers.h"
#include "point.h"
#include "pocket_type.h"
#include "rng.h"
#include "scent_map.h"
#include "type_id.h"
#include "weather.h"

// Fire processing fast paths (round 2). None may change any outcome:
// - map::get_neighbors looks a 3x3 block's submap up once when the block lies
//   inside one submap (set_field_fast_paths_enabled; private, so covered by
//   the scenes: interior, submap borders, both bubble corners);
// - the fire processor skips map::spawn_items when nothing is to be spawned
//   (set_field_fast_paths_enabled);
// - item::heat_up rebuilds the prefix/suffix flag caches once instead of three
//   times (item_lookup_reference);
// - item::burn_amount answers inert items (cached burn of zero) without the
//   UNBREAKABLE lookup, and serves cache hits without a second lookup
//   (item_lookup_reference).
// The whole-scene test runs every fast path against every reference path
// (including the earlier burn cache), from the same seed, and compares every
// field, every item (serialized) and the next random roll.

static const field_type_str_id field_fd_fire( "fd_fire" );

static const flag_id json_flag_FIELD_DRESS( "FIELD_DRESS" );
static const flag_id json_flag_FIELD_DRESS_FAILED( "FIELD_DRESS_FAILED" );
static const flag_id json_flag_GIBBED( "GIBBED" );
static const flag_id json_flag_PREFIX_XL( "PREFIX_XL" );
static const flag_id json_flag_QUARTERED( "QUARTERED" );
static const flag_id json_flag_SKINNED( "SKINNED" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_barrel_small( "barrel_small" );
static const itype_id itype_belt223( "belt223" );
static const itype_id itype_shotgun_d( "shotgun_d" );
static const itype_id itype_stock_none( "stock_none" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_charcoal( "charcoal" );
static const itype_id itype_cotton_patchwork( "cotton_patchwork" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_lamp_oil( "lamp_oil" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_sneakers( "sneakers" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_umbrella( "umbrella" );
static const itype_id itype_water_clean( "water_clean" );

static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_zombie_brute( "mon_zombie_brute" );
static const mtype_id mon_zombie_hulk( "mon_zombie_hulk" );

static const ter_str_id ter_t_concrete_roof( "t_concrete_roof" );
static const ter_str_id ter_t_floor( "t_floor" );

namespace
{

// Serialized item, minus the per-copy unique ids, plus the flag caches that
// serialization leaves out.
std::string item_state( const item &it )
{
    static const std::regex uid( "\"uid\":[0-9]+," );
    std::string ret = std::regex_replace( serialize_wrapper( [&it]( JsonOut & jsout ) {
        it.serialize( jsout );
    } ), uid, "" );
    for( const flag_id &f : it.get_prefix_flags() ) {
        ret += " prefix:" + f.str();
    }
    for( const flag_id &f : it.get_suffix_flags() ) {
        ret += " suffix:" + f.str();
    }
    return ret;
}

// The item mix of a burning town: inert metal/glass/stone, wood and cloth,
// food (heated while burning, some of it frozen or cold), containers holding
// food and liquid, loose liquid, charges, corpses, and flagged items.
item scene_item( int n )
{
    switch( n % 18 ) {
        case 0:
            return item( itype_2x4 );
        case 1:
            return item( itype_rock );
        case 2:
            return item( itype_crowbar );
        case 3: {
            item jeans( itype_jeans );
            if( n % 36 == 3 ) {
                jeans.set_flag( json_flag_PREFIX_XL );
            }
            return jeans;
        }
        case 4:
            return item( itype_tshirt );
        case 5:
            return item( itype_can_beans );
        case 6:
            return item( itype_scrap );
        case 7:
            return item( itype_glass_shard );
        case 8: {
            item bottle( itype_bottle_plastic );
            bottle.put_in( item( itype_water_clean ), pocket_type::CONTAINER );
            return bottle;
        }
        case 9: {
            item meat( itype_meat_cooked );
            meat.set_flag( n % 4 == 1 ? flag_FROZEN : flag_COLD );
            return meat;
        }
        case 10:
            return item( itype_charcoal, calendar::turn, 30 );
        case 11:
            return item::make_corpse( mon_zombie, calendar::turn );
        case 12: {
            // a burnable type made unbreakable on the item
            item board( itype_2x4 );
            board.set_flag( flag_UNBREAKABLE );
            return board;
        }
        case 13:
            return item( itype_cotton_patchwork );
        case 14: {
            item apple( itype_apple );
            apple.set_flag( flag_SHREDDED );
            return apple;
        }
        case 15:
            return item( itype_socks );
        case 16: {
            item bottle( itype_bottle_plastic );
            bottle.put_in( item( itype_lamp_oil, calendar::turn, 250 ), pocket_type::CONTAINER );
            return bottle;
        }
        default:
            return item( itype_lamp_oil, calendar::turn, 50 );
    }
}

// A burning base: packed backpacks (nested containers, sealed liquid),
// guns (some with mods), full ammo belts, loose clutter.
item base_item( int n )
{
    switch( n % 6 ) {
        case 0: {
            item pack( itype_backpack );
            pack.put_in( item( itype_jeans ), pocket_type::CONTAINER );
            pack.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
            item bottle( itype_bottle_plastic );
            bottle.put_in( item( itype_water_clean, calendar::turn, 2 ), pocket_type::CONTAINER );
            pack.put_in( bottle, pocket_type::CONTAINER );
            return pack;
        }
        case 1: {
            item gun( itype_shotgun_d );
            if( n % 12 == 1 ) {
                gun.put_in( item( itype_stock_none ), pocket_type::MOD );
                gun.put_in( item( itype_barrel_small ), pocket_type::MOD );
            }
            return gun;
        }
        case 2: {
            item belt( itype_belt223 );
            belt.ammo_set( belt.ammo_default() );
            return belt;
        }
        default:
            return scene_item( n / 6 * 3 + n % 6 - 3 );
    }
}

enum class fire_scene : int {
    base,
    outdoor_calm,
    outdoor_windy,
    indoor,
    map_edge,
    map_far_edge,
};

struct fire_result {
    // x, y, z, type, intensity, age
    std::vector<std::tuple<int, int, int, int, int, int>> fields;
    std::vector<std::pair<std::pair<int, int>, std::string>> items;
    std::vector<int> scent;
    int next_roll = 0;
};

void reset_fire_world()
{
    clear_avatar();
    clear_map_without_vision( -2, 0 );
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

// A block of burning item tiles (some left unlit for the fire to spread into),
// built from a fixed seed so every build is the same.
void build_fire_scene( fire_scene kind, int side, int per_tile, tripoint_bub_ms &block )
{
    // items roll their variant and description when created
    rng_set_engine_seed( 1234 );
    reset_fire_world();
    map &here = get_map();
    weather_manager &weather = get_weather();
    const bool windy = kind == fire_scene::outdoor_windy || kind == fire_scene::map_edge ||
                       kind == fire_scene::map_far_edge;
    weather.windspeed = windy ? 40 : 0;
    weather.winddirection = windy ? 100 : 0;

    // a block straddling submap borders (bubble x 70..85 crosses 72 and 84),
    // or one in the bubble's north-west or south-east corner (neighbors off
    // the map: map::get_neighbors' edge handling)
    block = kind == fire_scene::map_edge ? tripoint_bub_ms( 0, 0, 0 ) :
            kind == fire_scene::map_far_edge ?
            tripoint_bub_ms( MAPSIZE_X - side, MAPSIZE_Y - side, 0 ) :
            tripoint_bub_ms( 70, 40, 0 );
    int n = 0;
    for( int dx = 0; dx < side; ++dx ) {
        for( int dy = 0; dy < side; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            if( kind == fire_scene::indoor ) {
                here.ter_set( p, ter_t_floor );
                if( !( dx == 7 && dy == 7 ) ) {
                    here.ter_set( p + tripoint::above, ter_t_concrete_roof );
                }
            }
            for( int i = 0; i < per_tile; ++i ) {
                here.add_item( p, kind == fire_scene::base ? base_item( n++ ) : scene_item( n++ ) );
            }
            if( kind == fire_scene::base && ( dx * side + dy ) % 4 == 0 ) {
                here.add_item( p, item::make_corpse( mon_zombie, calendar::turn ) );
            }
            // leave some tiles unlit so the fire spreads into items
            if( ( dx * 5 + dy * 3 ) % 4 != 0 ) {
                here.add_field( p, field_fd_fire, 1 + ( dx * 7 + dy ) % 3 );
            }
        }
    }
    here.build_map_cache( 0, true );
}

// Which code runs: the original code (every field, item lookup and burn fast
// path off), everything but this file's fast paths, or everything.
enum class fire_mode : int {
    original,
    without_fire_fast_paths,
    all_fast,
};

fire_result run_fire_scene( fire_scene kind, fire_mode mode, int turns )
{
    tripoint_bub_ms block;
    const int side = 16;
    build_fire_scene( kind, side, 6, block );
    map &here = get_map();

    const bool all_on = mode != fire_mode::original;
    set_field_fast_paths_enabled( all_on );
    set_burn_simulation_cache_enabled( all_on );
    fire_fast_paths::enabled = mode == fire_mode::all_fast;
    fire_result r;
    {
        item_lookup_reference::scope sc( !all_on );
        rng_set_engine_seed( 4711 );
        for( int t = 0; t < turns; ++t ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        r.next_roll = rng( 0, 1000000000 );
    }
    set_field_fast_paths_enabled( true );
    set_burn_simulation_cache_enabled( true );
    fire_fast_paths::enabled = true;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                r.fields.emplace_back( p.x(), p.y(), z, fe.first.to_i(), fe.second.get_field_intensity(),
                                       to_turns<int>( fe.second.get_field_age() ) );
            }
        }
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        for( const item &it : here.i_at( p ) ) {
            r.items.emplace_back( std::make_pair( p.x(), p.y() ), item_state( it ) );
        }
    }
    for( const tripoint_bub_ms &p : here.points_in_radius( block + tripoint( side / 2, side / 2, 0 ),
            side ) ) {
        r.scent.push_back( here.inbounds( p ) ? get_scent().get( p ) : -1 );
    }
    return r;
}

} // namespace

namespace
{
void check_same( const fire_result &a, const fire_result &b )
{
    CHECK( a.fields.size() == b.fields.size() );
    CHECK( a.fields == b.fields );
    CHECK( a.items.size() == b.items.size() );
    if( a.items != b.items ) {
        for( size_t i = 0; i < std::min( a.items.size(), b.items.size() ); ++i ) {
            if( a.items[i] != b.items[i] ) {
                CAPTURE( i, a.items[i].first, a.items[i].second, b.items[i].first, b.items[i].second );
                CHECK( false );
                break;
            }
        }
    }
    CHECK( a.scent == b.scent );
    CHECK( a.next_roll == b.next_roll );
}
} // namespace

TEST_CASE( "fire_processing_round2_is_equivalent", "[field][fire]" )
{
    const std::vector<std::pair<fire_scene, std::string>> scenes = {
        { fire_scene::outdoor_calm, "outdoor calm" },
        { fire_scene::base, "burning base (packs, guns, ammo belts, corpses)" },
        { fire_scene::outdoor_windy, "outdoor windy" },
        { fire_scene::indoor, "indoor" },
        { fire_scene::map_edge, "north-west map edge, windy" },
        { fire_scene::map_far_edge, "south-east map edge, windy" },
    };
    // first runs in a process make lazy one-off random draws; warm up
    ( void )run_fire_scene( fire_scene::outdoor_calm, fire_mode::original, 3 );
    ( void )run_fire_scene( fire_scene::outdoor_calm, fire_mode::all_fast, 3 );
    for( const auto &scene : scenes ) {
        CAPTURE( scene.second );
        const int turns = 60;
        const fire_result before = run_fire_scene( scene.first, fire_mode::without_fire_fast_paths,
                                   turns );
        const fire_result before2 = run_fire_scene( scene.first, fire_mode::without_fire_fast_paths,
                                    turns );
        const fire_result fast = run_fire_scene( scene.first, fire_mode::all_fast, turns );
        const fire_result original = run_fire_scene( scene.first, fire_mode::original, turns );
        // the comparison means something only if a scene replays exactly
        REQUIRE( before.fields == before2.fields );
        REQUIRE( before.items == before2.items );
        REQUIRE( before.next_roll == before2.next_roll );
        // the scene burns: fires, hot air and smoke, items burnt and destroyed
        CHECK( before.fields.size() > 300 );
        CHECK( before.items.size() < static_cast<size_t>( 16 * 16 * 6 ) );
        // this file's fast paths alone, and every fast path against the
        // original code
        check_same( before, fast );
        check_same( original, fast );
    }
}

// Time process_fields() over a burning block with this file's fast paths off
// and on, alternating in one process (cross-process timings on a shared
// machine vary more than the difference), each from a freshly built scene and
// the same seed. Best of CATA_PERF_REPEAT (default 3) rounds; block sides 8,
// 16, 24, 32 tiles (N = side^2 burning tiles) and a fitted exponent k
// (time ~ N^k). CATA_PERF_FIRE_SCENE=base for the burning base item mix
// (packs, guns, ammo belts, corpses). CATA_PERF_FIRE_PER_TILE items per tile (default 10),
// CATA_PERF_FIRE_TURNS turns (default 100). CATA_PERF_FIRE_ONLY_FAST=1 skips
// the original path (for profiling).
TEST_CASE( "perf_fire_round2_ab", "[.][perf][fire]" )
{
    const int per_tile = std::getenv( "CATA_PERF_FIRE_PER_TILE" ) ?
                         std::max( 1, std::atoi( std::getenv( "CATA_PERF_FIRE_PER_TILE" ) ) ) : 10;
    const int turns = std::getenv( "CATA_PERF_FIRE_TURNS" ) ?
                      std::max( 1, std::atoi( std::getenv( "CATA_PERF_FIRE_TURNS" ) ) ) : 100;
    const int rounds = std::getenv( "CATA_PERF_REPEAT" ) ?
                       std::max( 1, std::atoi( std::getenv( "CATA_PERF_REPEAT" ) ) ) : 3;
    // CATA_PERF_FIRE_SCENE=base: the burning base mix instead of town clutter
    const char *scene_env = std::getenv( "CATA_PERF_FIRE_SCENE" );
    const fire_scene scene = scene_env && std::string( scene_env ) == "base" ? fire_scene::base :
                             fire_scene::outdoor_calm;
    std::vector<double> ns;
    std::vector<double> best_ms[2];
    printf( "\n%6s %8s %14s %14s %8s %s\n", "side", "tiles", "before ms/turn", "after ms/turn",
            "speedup", "same end state" );
    for( const int side : { 8, 16, 24, 32 } ) {
        double best[2] = { 1e300, 1e300 };
        int next_roll[2] = { 0, 0 };
        size_t fields[2] = { 0, 0 };
        for( int round = 0; round < rounds; ++round ) {
            for( int mode = 0; mode < 2; ++mode ) {
                if( mode == 0 && std::getenv( "CATA_PERF_FIRE_ONLY_FAST" ) ) {
                    // profiling the fast path alone
                    continue;
                }
                tripoint_bub_ms block;
                build_fire_scene( scene, side, per_tile, block );
                map &here = get_map();
                fire_fast_paths::enabled = mode == 1;
                rng_set_engine_seed( 4711 );
                const auto t0 = std::chrono::steady_clock::now();
                for( int t = 0; t < turns; ++t ) {
                    here.process_fields();
                    calendar::turn += 1_turns;
                }
                const double ms = std::chrono::duration<double, std::milli>(
                                      std::chrono::steady_clock::now() - t0 ).count() / turns;
                next_roll[mode] = rng( 0, 1000000000 );
                fire_fast_paths::enabled = true;
                fields[mode] = 0;
                for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
                    fields[mode] += here.field_at( p ).field_count();
                }
                best[mode] = std::min( best[mode], ms );
            }
        }
        ns.push_back( side * side );
        best_ms[0].push_back( best[0] );
        best_ms[1].push_back( best[1] );
        printf( "%6d %8d %14.3f %14.3f %8.2f %s\n", side, side * side, best[0], best[1],
                best[0] / best[1], next_roll[0] == next_roll[1] && fields[0] == fields[1] ? "yes" : "NO" );
        fflush( stdout );
    }
    // least-squares slope of log(ms) against log(N)
    for( int mode = 0; mode < 2; ++mode ) {
        double sx = 0;
        double sy = 0;
        double sxx = 0;
        double sxy = 0;
        const double n = ns.size();
        for( size_t i = 0; i < ns.size(); ++i ) {
            const double x = std::log( ns[i] );
            const double y = std::log( best_ms[mode][i] );
            sx += x;
            sy += y;
            sxx += x * x;
            sxy += x * y;
        }
        printf( "%s: k = %.2f\n", mode == 0 ? "before" : "after", ( n * sxy - sx * sy ) /
                ( n * sxx - sx * sx ) );
    }
}

// item::heat_up's single cache rebuild must leave the item exactly as the
// three unset_flag() calls did, whatever temperature flags it had.
TEST_CASE( "fire_heat_up_fast_path_is_equivalent", "[fire][item]" )
{
    std::vector<item> items;
    for( int n = 0; n < 36; ++n ) {
        items.push_back( scene_item( n ) );
    }
    for( const flag_id &f : {
             flag_COLD, flag_FROZEN, flag_SHREDDED, flag_HOT, json_flag_PREFIX_XL
         } ) {
        item meat( itype_meat_cooked );
        meat.set_flag( f );
        items.push_back( meat );
        item jeans( itype_jeans );
        jeans.set_flag( f );
        jeans.set_flag( flag_COLD );
        items.push_back( jeans );
    }
    for( const item &orig : items ) {
        CAPTURE( orig.typeId().str() );
        item ref( orig );
        item fast( orig );
        fire_fast_paths::enabled = false;
        ref.heat_up();
        fire_fast_paths::enabled = true;
        fast.heat_up();
        CHECK( item_state( ref ) == item_state( fast ) );
        CHECK( ref.has_flag( flag_HOT ) );
        CHECK( !fast.has_flag( flag_COLD ) );
    }
}

// item::burn_amount on items whose type burns to nothing, burns, or is
// unbreakable only on the item: same result, same fuel and smoke, cold and
// warm cache.
TEST_CASE( "fire_burn_amount_fast_path_is_equivalent", "[fire][item]" )
{
    std::vector<item> items;
    for( int n = 0; n < 36; ++n ) {
        items.push_back( scene_item( n ) );
    }
    item rock( itype_rock );
    rock.set_flag( flag_UNBREAKABLE );
    items.push_back( rock );
    for( const bool contained : { false, true } ) {
        for( int intensity = 1; intensity <= 3; ++intensity ) {
            CAPTURE( contained, intensity );
            clear_burn_simulation_cache();
            // pass 0 fills the cache, pass 1 hits it
            for( int pass = 0; pass < 2; ++pass ) {
                for( const item &it : items ) {
                    CAPTURE( pass, it.typeId().str() );
                    fire_data frd_ref( intensity, contained );
                    fire_data frd_fast( intensity, contained );
                    float ref = 0.0f;
                    float fast = 0.0f;
                    rng_set_engine_seed( 31 );
                    fire_fast_paths::enabled = false;
                    ref = it.burn_amount( frd_ref );
                    fire_fast_paths::enabled = true;
                    const int roll_ref = rng( 0, 1000000 );
                    if( pass == 0 ) {
                        // the fast path from a cold cache too
                        clear_burn_simulation_cache();
                    }
                    rng_set_engine_seed( 31 );
                    fast = it.burn_amount( frd_fast );
                    const int roll_fast = rng( 0, 1000000 );
                    CHECK( ref == fast );
                    CHECK( frd_ref.fuel_produced == frd_fast.fuel_produced );
                    CHECK( frd_ref.smoke_produced == frd_fast.smoke_produced );
                    CHECK( roll_ref == roll_fast );
                }
            }
        }
    }
}

namespace
{
// Corpses of a small, a large and a huge (over the item volume cap) monster,
// plain and with every combination of the butchery flags that scale volume.
std::vector<item> sample_corpses()
{
    const flag_id flags[] = { json_flag_QUARTERED, json_flag_FIELD_DRESS,
                              json_flag_FIELD_DRESS_FAILED, json_flag_GIBBED, json_flag_SKINNED
                            };
    std::vector<item> ret;
    for( const mtype_id &mon : {
             mon_zombie, mon_zombie_brute, mon_zombie_hulk
         } ) {
        for( int mask = 0; mask < 32; ++mask ) {
            item corpse = item::make_corpse( mon, calendar::turn );
            for( int b = 0; b < 5; ++b ) {
                if( mask & ( 1 << b ) ) {
                    corpse.set_flag( flags[b] );
                }
            }
            ret.push_back( corpse );
        }
    }
    return ret;
}
} // namespace

// item::corpse_volume skips its five flag lookups when none of those flags'
// hot bits is set. Same volume on both paths for every flag combination.
TEST_CASE( "fire_corpse_volume_fast_path_is_equivalent", "[fire][item]" )
{
    int plain = 0;
    for( const item &corpse : sample_corpses() ) {
        CAPTURE( corpse.get_mtype()->id.str(), corpse.get_flags().size() );
        fire_fast_paths::enabled = false;
        const units::volume ref = corpse.base_volume();
        fire_fast_paths::enabled = true;
        const units::volume fast = corpse.base_volume();
        CHECK( units::to_milliliter( ref ) == units::to_milliliter( fast ) );
        plain += !corpse.has_flag( json_flag_QUARTERED ) && !corpse.has_flag( json_flag_FIELD_DRESS ) &&
                 !corpse.has_flag( json_flag_FIELD_DRESS_FAILED ) && !corpse.has_flag( json_flag_GIBBED ) &&
                 !corpse.has_flag( json_flag_SKINNED );
    }
    // one corpse per monster takes the fast path
    CHECK( plain == 3 );
}

// item::heat_up's specific energy from made_of()'s first material, for
// corpses (flagged or not) and items of every material in the scene mix.
TEST_CASE( "fire_heat_up_energy_fast_path_is_equivalent", "[fire][item]" )
{
    std::vector<item> items = sample_corpses();
    for( int n = 0; n < 36; ++n ) {
        items.push_back( scene_item( n ) );
    }
    // several materials with different thermal properties
    for( const itype_id &id : {
             itype_hammer, itype_sneakers, itype_umbrella
         } ) {
        items.emplace_back( id );
        REQUIRE( items.back().made_of().size() > 1 );
    }
    for( const item &orig : items ) {
        CAPTURE( orig.typeId().str() );
        item ref( orig );
        item fast( orig );
        fire_fast_paths::enabled = false;
        ref.heat_up();
        fire_fast_paths::enabled = true;
        fast.heat_up();
        // (the serialized item carries temperature and specific energy)
        const std::string st = item_state( fast );
        CHECK( st.find( "\"specific_energy\"" ) != std::string::npos );
        CHECK( item_state( ref ) == st );
    }
}
