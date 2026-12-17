// Performance probes for name generation and name filters: item::tname /
// display_name on a mixed corpus, item filter strings over a big item list,
// the crafting menu's search typed one character at a time, and drawing the
// recipe list.  Hidden from normal runs ("[.]"); run explicitly:
//   ./tests/cata_test "perf_names_*"
// CATA_PERF_NAMES_N=4000 sets the corpus size (default 4000).
// The CATA_NO_* switches in tools/perf/NAMES.md time the original code paths.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_utility.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "item.h"
#include "item_search.h"
#include "item_tname.h"
#include "enum_conversions.h"
#include "map.h"
#include "map_helpers.h"
#include "output.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_flashlight( "flashlight" );
static const itype_id itype_glock_19( "glock_19" );
static const itype_id itype_glockmag( "glockmag" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_holo_sight( "holo_sight" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_kevlar( "kevlar" );
static const itype_id itype_light_battery_cell( "light_battery_cell" );
static const itype_id itype_knife_combat( "knife_combat" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_milk( "milk" );
static const itype_id itype_suppressor( "suppressor" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );
static const itype_id itype_welding_rod_steel( "welding_rod_steel" );
static const itype_id itype_9mm( "9mm" );
static const itype_id itype_battery( "battery" );

static const mtype_id mon_zombie( "mon_zombie" );

namespace
{

double ms_since( std::chrono::steady_clock::time_point start )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
            start ).count();
}

// Fastest of repeated calls (at least 5, until min_ms has passed): the VM's timer noise only adds.
double time_per_call( const std::function<void()> &fn, double min_ms = 60.0, int max_reps = 200 )
{
    int reps = 0;
    const auto start = std::chrono::steady_clock::now();
    double best = 1e30;
    do {
        const auto t0 = std::chrono::steady_clock::now();
        fn();
        best = std::min( best, ms_since( t0 ) );
        ++reps;
    } while( ( reps < 5 || ms_since( start ) < min_ms ) && reps < max_reps );
    return best;
}

int corpus_size()
{
    const char *v = std::getenv( "CATA_PERF_NAMES_N" );
    return v ? std::max( 1, std::atoi( v ) ) : 4000;
}

void row( const char *name, double ms, const char *unit = "ms" )
{
    printf( "  %-64s %10.3f %s\n", name, ms, unit );
    fflush( stdout );
}

} // namespace

// The kinds of item the owner asked about: containers with contents, food with
// rot, damaged armour, guns with mods and magazines, corpses, plus plain items.
std::vector<item> perf_names_corpus( int n );
std::vector<item> perf_names_corpus( int n )
{
    std::vector<item> base;
    {
        item bag( itype_backpack );
        bag.put_in( item( itype_hammer ), pocket_type::CONTAINER );
        bag.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
        bag.put_in( item( itype_tshirt ), pocket_type::CONTAINER );
        base.push_back( bag );
        base.push_back( item( itype_backpack ) );
    }
    {
        item bottle( itype_bottle_plastic );
        bottle.put_in( item( itype_water_clean, calendar::turn, 2 ), pocket_type::CONTAINER );
        base.push_back( bottle );
        item milk_bottle( itype_bottle_plastic );
        item milk( itype_milk, calendar::turn, 1 );
        milk.set_rot( 2_days );
        milk_bottle.put_in( milk, pocket_type::CONTAINER );
        base.push_back( milk_bottle );
        base.push_back( item( itype_bottle_plastic ) );
    }
    base.push_back( item( itype_can_beans ) );
    for( const time_duration rot : {
             0_turns, 2_days, 20_days
         } ) {
        item apple( itype_apple );
        apple.set_rot( rot );
        base.push_back( apple );
        item bread( itype_bread );
        bread.set_rot( rot );
        base.push_back( bread );
        item meat( itype_meat_cooked );
        meat.set_rot( rot );
        base.push_back( meat );
    }
    for( const int dmg : {
             0, 1000, 2500, 3999
         } ) {
        item jeans( itype_jeans );
        jeans.set_damage( dmg );
        base.push_back( jeans );
        item kevlar( itype_kevlar );
        kevlar.set_damage( dmg );
        base.push_back( kevlar );
    }
    {
        item jeans( itype_jeans );
        jeans.set_flag( flag_id( "FIT" ) );
        jeans.set_flag( flag_id( "FILTHY" ) );
        base.push_back( jeans );
        item shirt( itype_tshirt );
        shirt.set_var( "item_note", "lucky shirt" );
        base.push_back( shirt );
    }
    {
        item gun( itype_glock_19 );
        base.push_back( gun );
        item gun2( itype_glock_19 );
        gun2.put_in( item( itype_suppressor ), pocket_type::MOD );
        gun2.put_in( item( itype_holo_sight ), pocket_type::MOD );
        item mag( itype_glockmag );
        mag.ammo_set( itype_9mm, 10 );
        gun2.put_in( mag, pocket_type::MAGAZINE_WELL );
        base.push_back( gun2 );
        item mag2( itype_glockmag );
        mag2.ammo_set( itype_9mm, 15 );
        base.push_back( mag2 );
        base.push_back( item( itype_9mm, calendar::turn, 50 ) );
    }
    {
        base.push_back( item( itype_flashlight ) );
        item cell( itype_light_battery_cell );
        cell.ammo_set( itype_battery, 50 );
        base.push_back( cell );
        base.push_back( item( itype_knife_combat ) );
        base.push_back( item( itype_2x4 ) );
        base.push_back( item( itype_welding_rod_steel ) );
        item labelled( itype_welding_rod_steel );
        labelled.set_var( "item_label", "my rod" );
        base.push_back( labelled );
    }
    {
        base.push_back( item::make_corpse( mon_zombie ) );
        item c2 = item::make_corpse( mon_zombie, calendar::turn, "Bob" );
        base.push_back( c2 );
    }
    std::vector<item> out;
    out.reserve( n );
    for( int i = 0; i < n; ++i ) {
        out.push_back( base[i % base.size()] );
    }
    return out;
}

TEST_CASE( "perf_names_tname", "[.][perf][names]" )
{
    clear_avatar();
    clear_map_without_vision();
    const int n = corpus_size();
    const std::vector<item> corpus = perf_names_corpus( n );
    printf( "\ntname / display_name on a mixed corpus of %d items (ms per pass, fastest of several)\n", n );
    size_t sink = 0;
    row( "tname()", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += it.tname().size();
        }
    }, 400.0, 1000 ) );
    row( "display_name()", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += it.display_name().size();
        }
    }, 400.0, 1000 ) );
    row( "tname(1, false) (unprefixed, sort key)", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += it.tname( 1, false ).size();
        }
    } ) );
    row( "tname(1, base_item_name)", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += it.tname( 1, tname::base_item_name ).size();
        }
    } ) );
    row( "remove_color_tags( tname() ) (name filter key)", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += remove_color_tags( it.tname() ).size();
        }
    } ) );
    row( "type_name(1)", time_per_call( [&]() {
        for( const item &it : corpus ) {
            sink += it.type_name( 1 ).size();
        }
    } ) );
    // per segment cost, to see which parts of tname are heavy
    printf( "  per segment (ms per pass, segment alone):\n" );
    for( tname::segments seg : tname::get_tname_set() ) {
        tname::segment_bitset only;
        only.set( seg );
        // segments read sub-flags from the full default set
        tname::segment_bitset segs = tname::default_tname;
        const double ms = time_per_call( [&]() {
            for( const item &it : corpus ) {
                sink += tname::print_segment( seg, it, 1, segs ).size();
            }
        }, 20.0, 50 );
        if( ms > 0.05 ) {
            printf( "    %-30s %8.3f\n", io::enum_to_string( seg ).c_str(), ms );
        }
    }
    CHECK( sink > 0 );
}

TEST_CASE( "perf_names_item_filter", "[.][perf][names]" )
{
    clear_avatar();
    clear_map_without_vision();
    const int n = corpus_size();
    const std::vector<item> corpus = perf_names_corpus( n );
    printf( "\nitem filter strings over %d mixed items (ms: compile once + apply to all)\n", n );
    for( const char *q : {
             "rod", "c:food", "-rod", "rod,-steel", "m:steel", "q:hammer", "b:rod;steel", "-c:food,-m:cotton"
         } ) {
        int matched = 0;
        const double ms = time_per_call( [&]() {
            matched = 0;
            const auto fn = item_filter_from_string( q );
            for( const item &it : corpus ) {
                matched += fn( it ) ? 1 : 0;
            }
        } );
        char label[96];
        snprintf( label, sizeof( label ), "\"%s\" (%d match)", q, matched );
        row( label, ms );
    }
    int lc = 0;
    row( "lcmatch( tname, \"rod\" ) only, names precomputed", time_per_call( [&]() {
        static std::vector<std::string> names;
        if( names.empty() ) {
            for( const item &it : corpus ) {
                names.push_back( remove_color_tags( it.tname() ) );
            }
        }
        for( const std::string &s : names ) {
            lc += lcmatch( s, "rod" ) ? 1 : 0;
        }
    } ) );
    CHECK( lc >= 0 );
}

namespace
{
void crafting_setup( avatar &u )
{
    clear_avatar();
    clear_map_without_vision();
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 10 );
    }
    map &here = get_map();
    const tripoint_bub_ms c = u.pos_bub();
    // availability (not names) dominates a cold open with many items; keep it small
    const char *v = std::getenv( "CATA_PERF_NAMES_CRAFT_ITEMS" );
    const int n = v ? std::atoi( v ) : 400;
    for( int i = 0; i < n; ++i ) {
        here.add_item( c + tripoint( i % 5 - 2, ( i / 5 ) % 5 - 2, 0 ), item( i % 2 ? itype_2x4 :
                       itype_welding_rod_steel ) );
    }
    u.invalidate_crafting_inventory();
}
} // namespace

TEST_CASE( "perf_names_crafting_search", "[.][perf][names][crafting]" )
{
    avatar &u = get_avatar();
    crafting_setup( u );
    // The crafting menu holds one of these for its whole session
    // (select_crafter_and_crafting_recipe). Without it every inventory question walks
    // every item, and the cold pass below took ~6-8 s instead of ~40 ms.
    temp_crafting_inventory::query_cache_scope scope;
    const recipe_subset &available = u.get_group_available_recipes();
    printf( "\ncrafting menu, %zu recipes known (ms)\n", available.size() );
    std::map<const recipe *, availability> cache;
    const auto keystroke = [&]( const std::string & qry ) {
        recipe_subset filtered = filter_recipes( available, qry, u, {} );
        std::vector<const recipe *> picking( filtered.begin(), filtered.end() );
        recipe_list_data d = build_recipe_list( std::move( picking ), false, false, u, false, nullptr,
                                                false, false, cache, available );
        return d.entries.size();
    };
    // Warm the availability cache the way a menu session does, so the numbers are what each
    // further keystroke costs.  The cold first pass is reported separately.
    {
        const auto start = std::chrono::steady_clock::now();
        std::vector<const recipe *> all( available.begin(), available.end() );
        build_recipe_list( std::move( all ), false, false, u, false, nullptr, false, false, cache,
                           available );
        row( "cold: availability + sort of every known recipe", ms_since( start ) );
    }
    for( const std::string full : {
             "rod", "steel", "-rod", "c:plank", "t:hammer", "q:cut"
         } ) {
        double total = 0;
        size_t shown = 0;
        for( size_t len = 1; len <= full.size(); ++len ) {
            const std::string qry = full.substr( 0, len );
            if( qry.size() == 2 && qry[1] == ':' ) {
                continue; // "c:" alone is not a prefix filter yet
            }
            if( qry == "-" ) {
                continue;
            }
            total += time_per_call( [&]() {
                shown = keystroke( qry );
            }, 30.0, 20 );
        }
        char label[96];
        snprintf( label, sizeof( label ), "type \"%s\" one char at a time (%zu shown at end)",
                  full.c_str(), shown );
        row( label, total );
    }
    {
        std::vector<const recipe *> all( available.begin(), available.end() );
        row( "sort of every known recipe (availability cached)", time_per_call( [&]() {
            std::vector<const recipe *> p = all;
            build_recipe_list( std::move( p ), false, false, u, false, nullptr, false, false, cache,
                               available );
        }, 30.0, 20 ) );
        size_t sink = 0;
        row( "draw 40 rows: result_name( true )", time_per_call( [&]() {
            for( size_t i = 0; i < 40 && i < all.size(); ++i ) {
                sink += all[i]->result_name( true ).size();
            }
        }, 30.0, 2000 ) );
        row( "result_name() of every known recipe", time_per_call( [&]() {
            for( const recipe *r : all ) {
                sink += r->result_name().size();
            }
        }, 30.0, 50 ) );
        CHECK( sink > 0 );
    }
}
