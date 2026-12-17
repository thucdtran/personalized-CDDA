// The crafting menu when the character knows every recipe and has a realistic kit:
// the tools and qualities recipes ask for most, on the next tile (charged where they take
// charges), and a stockpile of the components recipes use most, nearby. Unlike the
// 16k-salt scenes, many recipes get far into their requirement checks here.
// Hidden; run e.g.
//   ./tests/cata_test "perf_crafting_all_known"
// CATA_PERF_KIT_TOOLS / CATA_PERF_KIT_COMPONENTS / CATA_PERF_KIT_EACH size the kit
// (defaults 80 tool types, 150 component types, 5 of each component).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "character_attire.h"
#include "color.h"
#include "coordinates.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "item.h"
#include "item_factory.h"
#include "itype.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"

static const itype_id itype_debug_backpack( "debug_backpack" );

namespace
{

int env_int( const char *name, int dflt )
{
    const char *v = std::getenv( name );
    return v ? std::max( 0, std::atoi( v ) ) : dflt;
}

double ms_since( std::chrono::steady_clock::time_point t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

bool usable_type( const itype *t )
{
    return t != nullptr && !item_is_blacklisted( t->get_id() ) &&
           t->get_id().str().find( "debug" ) == std::string::npos;
}

std::vector<itype_id> most_used( const std::map<itype_id, int> &uses, int n )
{
    std::vector<std::pair<int, itype_id>> v;
    for( const auto &[id, count] : uses ) {
        if( usable_type( item::find_type( id ) ) ) {
            v.emplace_back( -count, id );
        }
    }
    std::sort( v.begin(), v.end() );
    std::vector<itype_id> out;
    for( int i = 0; i < n && i < static_cast<int>( v.size() ); ++i ) {
        out.push_back( v[i].second );
    }
    return out;
}

item charged( const itype_id &id )
{
    item it( id );
    if( it.magazine_integral() && !it.ammo_types().empty() ) {
        const itype_id ammo = it.ammo_default();
        if( !ammo.is_null() ) {
            it.ammo_set( ammo );
        }
    }
    return it;
}

// every recipe known, skills 2..7 (or CATA_PERF_KIT_SKILL), the kit and the stockpile nearby
void build_kit_scene( avatar &u )
{
    clear_avatar();
    clear_map_without_vision();
    clear_vehicles();
    set_time_to_day();
    map &here = get_map();
    const tripoint_bub_ms c( 60, 60, 0 );
    u.setpos( here, c );
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
    }
    // CATA_PERF_KIT_SKILL=10: every skill at that level (nothing gated out by skill)
    const int skill_max = env_int( "CATA_PERF_KIT_SKILL", 0 );
    int k = 0;
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), skill_max > 0 ? skill_max : 2 + ( k++ % 6 ) );
    }
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );

    std::map<itype_id, int> tool_uses;
    std::map<itype_id, int> comp_uses;
    std::map<quality_id, int> best_level;
    for( const auto &[id, rec] : recipe_dict ) {
        const requirement_data &req = rec.simple_requirements();
        for( const auto &alts : req.get_tools() ) {
            for( const tool_comp &t : alts ) {
                ++tool_uses[t.type];
            }
        }
        for( const auto &alts : req.get_components() ) {
            for( const item_comp &ic : alts ) {
                ++comp_uses[ic.type];
            }
        }
        for( const auto &alts : req.get_qualities() ) {
            for( const quality_requirement &q : alts ) {
                best_level[q.type] = std::max( best_level[q.type], q.level );
            }
        }
    }
    std::vector<itype_id> tools = most_used( tool_uses, env_int( "CATA_PERF_KIT_TOOLS", 80 ) );
    // one item for each required quality, at the highest level recipes ask for
    for( const auto &[qual, level] : best_level ) {
        for( const itype *t : item_controller->all() ) {
            if( usable_type( t ) && t->qualities.count( qual ) && t->qualities.at( qual ).level >= level ) {
                tools.push_back( t->get_id() );
                break;
            }
        }
    }
    std::sort( tools.begin(), tools.end() );
    tools.erase( std::unique( tools.begin(), tools.end() ), tools.end() );
    int carried = 0;
    for( const itype_id &t : tools ) {
        here.add_item( c + tripoint::north, charged( t ) );
        ++carried;
    }
    const std::vector<itype_id> comps = most_used( comp_uses,
                                        env_int( "CATA_PERF_KIT_COMPONENTS", 150 ) );
    const int each = env_int( "CATA_PERF_KIT_EACH", 5 );
    int i = 0;
    for( const itype_id &t : comps ) {
        for( int n = 0; n < each; ++n ) {
            item it( t, calendar::turn );
            here.add_item( c + tripoint( ( i % 5 ) - 2, 1 + ( i / 5 ) % 2, 0 ), it );
            ++i;
        }
    }
    printf( "kit: %zu recipes known, %d tool items, %d component items of %zu types\n",
            recipe_dict.size(), carried, i, comps.size() );
    here.build_map_cache( 0, true );
    u.invalidate_crafting_inventory();
}

// one crafting-menu session, as crafting_ui_impl does it
struct menu_session {
    avatar &u;
    temp_crafting_inventory::query_cache_scope scope;
    std::map<const recipe *, availability> cache;
    crafting_session_caches caches;
    const recipe_subset *available;
    recipe_list_data list;
    explicit menu_session( avatar &who, bool acted ) : u( who ) {
        if( acted ) {
            u.invalidate_crafting_inventory();
        }
        available = &u.get_group_available_recipes();
    }
    void tab( const std::string &cat ) {
        const auto res = recipes_from_cat( *available, crafting_category_id( cat ), "CSC_ALL" );
        list = build_recipe_list( res.first, res.second, false, u, false, nullptr, false, false,
                                  cache, *available, &caches );
    }
    void filter( const std::string &q ) {
        const recipe_subset found = caches.filter_memo.filter( *available, q, u, {} );
        list = build_recipe_list( std::vector<const recipe *>( found.begin(), found.end() ), false,
                                  false, u, false, nullptr, false, false, cache, *available, &caches );
    }
};

} // namespace

TEST_CASE( "perf_crafting_all_known", "[.][perf][crafting]" )
{
    avatar &u = get_avatar();
    build_kit_scene( u );
    const std::vector<std::string> tabs = { "CC_WEAPON", "CC_AMMO", "CC_FOOD", "CC_CHEM",
                                            "CC_ELECTRONIC", "CC_ARMOR", "CC_OTHER"
                                          };
    struct step {
        std::string name;
        std::function<void( menu_session & )> run;
        bool new_session;
        bool acted;
    };
    std::vector<step> steps = {
        { "first open (WEAPON tab)", []( menu_session & m ) { m.tab( "CC_WEAPON" ); }, true, true },
        { "reopen, nothing changed", []( menu_session & m ) { m.tab( "CC_WEAPON" ); }, true, false },
    };
    for( const std::string &t : tabs ) {
        steps.push_back( { "tab " + t, [t]( menu_session & m ) { m.tab( t ); }, false, false } );
    }
    steps.push_back( { "filter key 's'", []( menu_session & m ) { m.filter( "s" ); }, false, false } );
    steps.push_back( { "filter key 'a'", []( menu_session & m ) { m.filter( "sa" ); }, false, false } );
    steps.push_back( { "filter 'c:s'", []( menu_session & m ) { m.filter( "c:s" ); }, false, false } );

    // The first frame of the menu also draws the info panels of the selected (first) row.
    // Several things behind them build process-wide caches on first use, so the first
    // call is timed apart from the second.
    {
        menu_session m( u, true );
        m.tab( "CC_WEAPON" );
        REQUIRE( !m.list.entries.empty() );
        const recipe &r = *m.list.entries.front();
        const availability &a = m.list.available.front();
        const std::vector<Character *> group = u.get_crafting_group();
        for( int call = 1; call <= 2; ++call ) {
            auto t0 = std::chrono::steady_clock::now();
            ( void )recipe_info( r, a, u, "", 1, 80, c_white, group );
            const double info_ms = ms_since( t0 );
            t0 = std::chrono::steady_clock::now();
            ( void )recipe_result_info( r, u, 1, 80, true );
            const double result_ms = ms_since( t0 );
            t0 = std::chrono::steady_clock::now();
            ( void )u.expected_time_to_craft( r, 1 );
            ( void )u.recipe_success_chance( r );
            const double time_ms = ms_since( t0 );
            printf( "info panels for %s, call %d (ms): recipe_info=%.1f recipe_result_info=%.1f "
                    "time+chance=%.1f\n", r.ident().c_str(), call, info_ms, result_ms, time_ms );
        }
    }

    std::vector<double> best( steps.size(), 1e300 );
    std::vector<size_t> rows( steps.size(), 0 );
    for( int rep = 0; rep < 3; ++rep ) {
        std::unique_ptr<menu_session> m;
        for( size_t i = 0; i < steps.size(); ++i ) {
            const auto t0 = std::chrono::steady_clock::now();
            if( steps[i].new_session ) {
                m.reset();
                m = std::make_unique<menu_session>( u, steps[i].acted );
            }
            steps[i].run( *m );
            best[i] = std::min( best[i], ms_since( t0 ) );
            rows[i] = m->list.entries.size();
        }
    }
    printf( "\ncrafting menu, every recipe known, realistic kit (best of 3, ms)\n" );
    for( size_t i = 0; i < steps.size(); ++i ) {
        printf( "  %-28s %9.1f   (%zu rows)\n", steps[i].name.c_str(), best[i], rows[i] );
    }
}

// perf_names_crafting_search's cold pass (every recipe known, skills 10, 400 rods and
// 2x4s nearby, availability and sort of all known recipes), with and without the
// query_cache_scope that the crafting menu always holds.
TEST_CASE( "perf_crafting_all_known_cold_list", "[.][perf][crafting]" )
{
    static const itype_id itype_2x4( "2x4" );
    static const itype_id itype_welding_rod_steel( "welding_rod_steel" );
    avatar &u = get_avatar();
    for( const bool scoped : {
             false, true
         } ) {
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
        for( int i = 0; i < 400; ++i ) {
            here.add_item( c + tripoint( i % 5 - 2, ( i / 5 ) % 5 - 2, 0 ),
                           item( i % 2 ? itype_2x4 : itype_welding_rod_steel ) );
        }
        u.invalidate_crafting_inventory();
        std::unique_ptr<temp_crafting_inventory::query_cache_scope> scope;
        if( scoped ) {
            scope = std::make_unique<temp_crafting_inventory::query_cache_scope>();
        }
        const auto t0 = std::chrono::steady_clock::now();
        const recipe_subset &available = u.get_group_available_recipes();
        std::map<const recipe *, availability> cache;
        crafting_session_caches caches;
        const recipe_list_data d = build_recipe_list( std::vector<const recipe *>( available.begin(),
                                   available.end() ), false, false, u, false, nullptr, false, false, cache, available, &caches );
        printf( "every known recipe listed (%zu rows), %s query_cache_scope: %.1f ms\n",
                d.entries.size(), scoped ? "inside a" : "without a", ms_since( t0 ) );
    }
}
