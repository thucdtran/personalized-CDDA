// The crafting menu's session caches must not change anything the player sees or
// anything the world simulation draws.  Each check runs the same menu session with
// the caches switched off (the code as it was) and on, from the same RNG seeds, and
// compares every view exactly: recipes listed, their order and indent, availability
// state and colours, the displayed (decorated) names, the hidden count, and both RNG
// engines (world and item seed) after every keypress.
//
// Caches covered (kill switches):
//   session sort context    CATA_NO_SORT_CONTEXT_CACHE (read once at startup: not switched here)
//   recipe_filter_memo      CATA_NO_INCREMENTAL_RECIPE_FILTER
//   recipe_subset index     CATA_NO_LAZY_RECIPE_INDEX
//   availability (lazy)     CATA_NO_LAZY_AVAILABILITY
//   info panel estimates    CATA_NO_CRAFT_ESTIMATE_CACHE

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <tuple>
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
#include "name_perf.h"
#include "output.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "rng_snapshot.h"
#include "skill.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"
#include "uistate.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_debug_backpack( "debug_backpack" );
static const itype_id itype_fat( "fat" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_pot( "pot" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_seasoning_salt( "seasoning_salt" );
static const itype_id itype_sheet_cotton( "sheet_cotton" );
static const itype_id itype_stick( "stick" );
static const itype_id itype_thread( "thread" );
static const itype_id itype_water_clean( "water_clean" );

namespace
{

struct session_switches {
    bool memo;
    bool index;
    bool lazy;
    bool estimates;
    explicit session_switches( bool on ) : memo( recipe_filter_memo::enabled() ), index( recipe_subset::lazy_index_enabled() ),
        lazy( availability::lazy_enabled() ),
        estimates( crafting_session_caches::estimate_cache_enabled() ) {
        // CATA_TEST_SESSION_ONLY=memo|index|lazy|estimates: switch on one cache alone (bisecting)
        const char *only = std::getenv( "CATA_TEST_SESSION_ONLY" );
        const auto pick = [&]( const char *name ) {
            return on && ( only == nullptr || std::string( only ) == name );
        };
        recipe_filter_memo::enabled() = pick( "memo" );
        recipe_subset::lazy_index_enabled() = pick( "index" );
        availability::lazy_enabled() = pick( "lazy" );
        crafting_session_caches::estimate_cache_enabled() = pick( "estimates" );
    }
    ~session_switches() {
        recipe_filter_memo::enabled() = memo;
        recipe_subset::lazy_index_enabled() = index;
        availability::lazy_enabled() = lazy;
        crafting_session_caches::estimate_cache_enabled() = estimates;
    }
    session_switches( const session_switches & ) = delete;
    session_switches &operator=( const session_switches & ) = delete;
};

struct uistate_backup {
    std::set<recipe_id> hidden = uistate.hidden_recipes;
    std::set<recipe_id> favorite = uistate.favorite_recipes;
    std::set<recipe_id> expanded = uistate.expanded_recipes;
    cata::flat_set<recipe_id> read = uistate.read_recipes;
    std::vector<recipe_id> recent = uistate.recent_recipes;
    uistate_backup() = default;
    ~uistate_backup() {
        uistate.hidden_recipes = hidden;
        uistate.favorite_recipes = favorite;
        uistate.expanded_recipes = expanded;
        uistate.read_recipes = read;
        uistate.recent_recipes = recent;
    }
    uistate_backup( const uistate_backup & ) = delete;
    uistate_backup &operator=( const uistate_backup & ) = delete;
};

std::vector<int> state_of( const availability &a )
{
    return { a.can_craft_recipe, a.crafter_has_primary_skill, a.would_use_rotten(),
             a.would_use_favorite(), a.useless_practice, a.apparently_craftable(), a.has_proficiencies,
             a.has_all_skills, a.is_nested_category, static_cast<int>( a.color() ),
             static_cast<int>( a.selected_color() )
           };
}

struct shown_row {
    std::string id;
    int indent;
    std::vector<int> state;
    std::string name;
    bool operator==( const shown_row &o ) const {
        return std::tie( id, indent, state, name ) == std::tie( o.id, o.indent, o.state, o.name );
    }
};

struct shown_view {
    std::string op;
    std::vector<shown_row> rows;
    size_t num_hidden = 0;
    // the info panel's time and success chance for the first two rows, drawn twice
    std::vector<double> estimates;
    rng_engines_snapshot rng_after;
    rng_engines_snapshot rng_after_names;
};

bool same_rng( const rng_engines_snapshot &a, const rng_engines_snapshot &b )
{
    return a.world == b.world && a.item_seed == b.item_seed;
}

// One script of menu keypresses.  An op is
//   "TAB <category> <subcategory>"  a tab (filter cleared), as recalculate_recipes() lists it
//   "UNREAD <0|1>"                   highlight unread recipes, unread first
//   "WORLD <n>"                      the player acts: world change n, then a new menu session
//   anything else                    the filter string as typed
struct menu_script_runner {
    avatar &u;
    const std::function<void( int )> &world_change;
    bool unread = false;

    std::vector<shown_view> run( const std::vector<std::string> &ops, unsigned seed ) {
        // both runs start with no remembered names: a remembered name is built without
        // a temporary item, so it draws nothing
        clear_recipe_name_cache();
        clear_type_tname_cache();
        rng_set_engine_seed( seed );
        std::vector<shown_view> out;
        std::unique_ptr<session> s = std::make_unique<session>( u );
        for( const std::string &op : ops ) {
            shown_view v;
            v.op = op;
            if( op.rfind( "WORLD ", 0 ) == 0 ) {
                // the menu closes, the player acts, the menu opens again
                s.reset();
                world_change( std::stoi( op.substr( 6 ) ) );
                s = std::make_unique<session>( u );
            } else if( op.rfind( "UNREAD ", 0 ) == 0 ) {
                unread = op.substr( 7 ) == "1";
            } else {
                recipe_list_data list = s->view( op, unread );
                v.rng_after = rng_snapshot_engines();
                for( size_t i = 0; i < list.entries.size(); ++i ) {
                    const recipe &r = *list.entries[i];
                    v.rows.push_back( { r.ident().str(), list.indent[i], state_of( list.available[i] ),
                                        r.result_name( true ) } );
                }
                v.num_hidden = list.num_hidden;
                for( int frame = 0; frame < 2; ++frame ) {
                    for( size_t i = 0; i < 2 && i < list.entries.size(); ++i ) {
                        const recipe &r = *list.entries[i];
                        if( !r.is_nested() ) {
                            v.estimates.push_back( static_cast<double>(
                                                       s->caches.expected_time_to_craft( u, r, 1 + frame ) ) );
                            v.estimates.push_back( s->caches.recipe_success_chance( u, r ) );
                        }
                    }
                }
            }
            v.rng_after_names = rng_snapshot_engines();
            out.push_back( std::move( v ) );
        }
        return out;
    }

    // what crafting_ui_impl::recalculate_recipes() computes for one keypress
    struct session {
        avatar &u;
        temp_crafting_inventory::query_cache_scope scope;
        std::map<const recipe *, availability> cache;
        crafting_session_caches caches;
        const recipe_subset *available;
        explicit session( avatar &who ) : u( who ) {
            u.invalidate_crafting_inventory();
            available = &u.get_group_available_recipes();
        }
        recipe_list_data view( const std::string &op, bool unread ) {
            std::vector<const recipe *> picking;
            bool skip_hidden = false;
            bool skip_sort = false;
            if( op.rfind( "TAB ", 0 ) == 0 ) {
                const size_t sp = op.find( ' ', 4 );
                const std::string cat = op.substr( 4, sp - 4 );
                const std::string sub = op.substr( sp + 1 );
                const auto result = recipes_from_cat( *available, crafting_category_id( cat ), sub );
                picking = result.first;
                skip_hidden = result.second;
                skip_sort = sub == "CSC_*_RECENT";
            } else {
                const std::string qry = trim( op );
                const recipe_subset found = caches.filter_memo.filter( *available, qry, u, {} );
                picking.assign( found.begin(), found.end() );
            }
            return build_recipe_list( std::move( picking ), skip_hidden, skip_sort, u, false, nullptr,
                                      unread, unread, cache, *available, &caches );
        }
    };
};

void compare_runs( const std::vector<shown_view> &old_way, const std::vector<shown_view> &new_way,
                   size_t &rows, size_t &craftable )
{
    REQUIRE( old_way.size() == new_way.size() );
    for( size_t v = 0; v < old_way.size(); ++v ) {
        CAPTURE( v, old_way[v].op );
        REQUIRE( old_way[v].rows.size() == new_way[v].rows.size() );
        CHECK( old_way[v].num_hidden == new_way[v].num_hidden );
        CHECK( old_way[v].estimates == new_way[v].estimates );
        for( size_t i = 0; i < old_way[v].rows.size(); ++i ) {
            CAPTURE( i, old_way[v].rows[i].id, new_way[v].rows[i].id );
            CHECK( old_way[v].rows[i] == new_way[v].rows[i] );
            craftable += old_way[v].rows[i].state[0];
        }
        rows += old_way[v].rows.size();
        CHECK( same_rng( old_way[v].rng_after, new_way[v].rng_after ) );
        CHECK( same_rng( old_way[v].rng_after_names, new_way[v].rng_after_names ) );
    }
}

// a book with recipes the avatar does not know
const itype *pick_recipe_book( const avatar &u )
{
    const itype *best = nullptr;
    size_t best_new = 0;
    for( const itype *t : item_controller->all() ) {
        if( !t->book || t->book->recipes.empty() ) {
            continue;
        }
        size_t fresh = 0;
        for( const auto &e : t->book->recipes ) {
            fresh += u.knows_recipe( e.recipe ) ? 0 : 1;
        }
        if( fresh > best_new ) {
            best = t;
            best_new = fresh;
        }
    }
    return best;
}

// Partial recipe knowledge, uneven skills, a recipe book carried, things to craft
// with carried and nearby, favourites, hidden and expanded nested recipes.
void build_menu_scene( avatar &u )
{
    clear_avatar();
    clear_map();
    map &here = get_map();
    const tripoint_bub_ms c( 60, 60, 0 );
    u.setpos( here, c );
    int i = 0;
    for( const auto &[id, rec] : recipe_dict ) {
        if( i++ % 3 != 0 ) {
            u.learn_recipe( &rec, true );
        }
    }
    int lvl = 0;
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 1 + ( lvl++ % 6 ) );
    }
    u.worn.wear_item( u, item( itype_debug_backpack ), false, false );
    for( const itype_id &t : {
             itype_hammer, itype_knife_hunting, itype_pot, itype_thread, itype_sheet_cotton,
             itype_stick, itype_fat, itype_fat, itype_rock, itype_rock
         } ) {
        u.i_add( item( t ) );
    }
    for( int k = 0; k < 60; ++k ) {
        u.i_add( item( itype_seasoning_salt ) );
    }
    for( int k = 0; k < 150; ++k ) {
        here.add_item( c + tripoint::south, item( k % 3 == 0 ? itype_2x4 : k % 3 == 1 ? itype_scrap :
                                               itype_stick ) );
    }
    here.add_item( c + tripoint::east, item( itype_water_clean, calendar::turn, 10 ) );

    int n = 0;
    for( const auto &[id, rec] : recipe_dict ) {
        ++n;
        if( rec.is_nested() && n % 2 == 0 ) {
            uistate.expanded_recipes.insert( id );
        } else if( n % 23 == 0 ) {
            uistate.favorite_recipes.insert( id );
        } else if( n % 41 == 0 ) {
            uistate.hidden_recipes.insert( id );
        } else if( n % 5 == 0 ) {
            uistate.read_recipes.insert( id );
        }
    }
    u.invalidate_crafting_inventory();
}

std::vector<std::string> menu_ops()
{
    std::vector<std::string> ops = {
        "TAB CC_FOOD CSC_ALL", "TAB CC_ARMOR CSC_ALL", "TAB CC_FOOD CSC_ALL",
        "s", "sa", "sal", "salt", "sal", "sa", "s", "st", "sti", "stic", "stick", "stic",
        "TAB CC_WEAPON CSC_ALL", "c", "c:", "c:s", "c:st", "c:s", "c:", "c",
        "-", "-a", "-ab", "-a", "a", "ab", "a",
        "s,a", "s,ab", "s,a", "q:", "q:cut", "t:ham", "p:fab", "l:3", "m:yes", "m:no",
        " s", " sa ", "SA", "Sa", "sA",
        "TAB CC_* CSC_*_FAVORITE", "TAB CC_* CSC_*_RECENT", "TAB CC_* CSC_*_HIDDEN",
        "UNREAD 1", "TAB CC_FOOD CSC_ALL", "s", "sa", "TAB CC_ARMOR CSC_ALL", "UNREAD 0",
        "WORLD 1", "TAB CC_FOOD CSC_ALL", "s", "sa", "sal",
        "WORLD 2", "s", "sa", "TAB CC_OTHER CSC_ALL",
        "WORLD 3", "TAB CC_FOOD CSC_ALL", "s", "sa", "s",
        "WORLD 4", "s", "sa", "TAB CC_ARMOR CSC_ALL",
    };
    for( const auto &[id, rec] : recipe_dict ) {
        if( rec.category.is_valid() && rec.category.str() != "CC_*" ) {
            const std::string t = "TAB " + rec.category.str() + " CSC_ALL";
            if( std::find( ops.begin(), ops.end(), t ) == ops.end() ) {
                ops.push_back( t );
            }
        }
    }
    return ops;
}

} // namespace

TEST_CASE( "crafting_menu_session_caches_keep_every_view", "[crafting][recipe][gui]" )
{
    uistate_backup ui;
    avatar &u = get_avatar();
    build_menu_scene( u );
    const itype *book = pick_recipe_book( u );
    REQUIRE( book != nullptr );
    item book_item( book );
    u.identify( book_item );
    const tripoint_bub_ms c = u.pos_bub();
    // the player acts between menu sessions: books gained and lost, items used up and found
    const std::function<void( int )> world_change = [&]( int n ) {
        map &here = get_map();
        switch( n ) {
            case 1:
                u.i_add( book_item );
                break;
            case 2:
                here.i_clear( c + tripoint::south );
                u.remove_items_with( [&]( const item & it ) {
                    return it.typeId() == book->get_id();
                } );
                break;
            case 3:
                here.add_item( c + tripoint::west, book_item );
                for( int k = 0; k < 40; ++k ) {
                    here.add_item( c + tripoint::west, item( itype_2x4 ) );
                }
                break;
            case 4:
                u.remove_items_with( []( const item & it ) {
                    return it.typeId() == itype_hammer || it.typeId() == itype_knife_hunting;
                } );
                here.i_clear( c + tripoint::west );
                break;
        }
        u.invalidate_crafting_inventory();
    };
    const std::vector<std::string> ops = menu_ops();
    size_t rows = 0;
    size_t craftable = 0;
    for( const unsigned seed : { 7u, 4242u } ) {
        CAPTURE( seed );
        std::vector<shown_view> old_way;
        std::vector<shown_view> new_way;
        // the same world at the start of each run
        build_menu_scene( u );
        {
            session_switches off( false );
            menu_script_runner r{ u, world_change };
            old_way = r.run( ops, seed );
        }
        build_menu_scene( u );
        {
            session_switches on( true );
            menu_script_runner r{ u, world_change };
            new_way = r.run( ops, seed );
        }
        compare_runs( old_way, new_way, rows, craftable );
    }
    // the scene must show plenty of both craftable and uncraftable recipes
    CHECK( rows > 2000 );
    CHECK( craftable > 50 );
    CHECK( craftable < rows - 50 );
}

TEST_CASE( "recipe_subset_lazy_index_answers_as_eager", "[crafting][recipe]" )
{
    std::vector<const recipe *> all;
    for( const auto &[id, rec] : recipe_dict ) {
        all.push_back( &rec );
    }
    REQUIRE( all.size() > 100 );
    std::set<crafting_category_id> cats;
    std::set<itype_id> comps;
    for( const recipe *r : all ) {
        cats.insert( r->category );
        for( const auto &opts : r->simple_requirements().get_components() ) {
            for( const item_comp &ic : opts ) {
                comps.insert( ic.type );
            }
        }
    }
    const auto answers = [&]( const recipe_subset & s ) {
        std::vector<std::string> out;
        for( const crafting_category_id &cat : cats ) {
            for( const recipe *r : s.in_category( cat ) ) {
                out.push_back( cat.str() + "/" + r->ident().str() );
            }
            out.push_back( s.empty_category( cat ) ? "empty" : "full" );
            for( const char *sub : { "CSC_ALL", "CSC_FOOD_MEAT", "CSC_ARMOR_TORSO" } ) {
                out.push_back( std::to_string( s.in_category( cat, sub ).size() ) );
                out.push_back( s.empty_category( cat, sub ) ? "e" : "f" );
            }
        }
        for( const itype_id &c : comps ) {
            out.push_back( std::to_string( s.of_component( c ).size() ) );
        }
        for( size_t i = 0; i < all.size(); i += 7 ) {
            out.push_back( s.contains( all[i] ) ? "y" : "n" );
            out.push_back( std::to_string( s.get_custom_difficulty( all[i] ) ) );
        }
        for( const recipe *r : s ) {
            out.push_back( r->ident().str() );
        }
        return out;
    };
    // the same operations with the index built eagerly (as before) and lazily
    const auto script = [&]( bool lazy ) {
        const bool was = recipe_subset::lazy_index_enabled();
        recipe_subset::lazy_index_enabled() = lazy;
        std::vector<std::vector<std::string>> out;
        recipe_subset a;
        for( size_t i = 0; i < all.size(); i += 3 ) {
            a.include( all[i], i % 5 == 0 ? 1 : -1 );
        }
        out.push_back( answers( a ) );
        recipe_subset b = a;     // shares the index
        for( size_t i = 1; i < all.size(); i += 4 ) {
            b.include( all[i] );
        }
        out.push_back( answers( a ) );
        out.push_back( answers( b ) );
        for( size_t i = 0; i < all.size(); i += 6 ) {
            b.remove( all[i] );  // stays in the index, as before
        }
        out.push_back( answers( b ) );
        recipe_subset c( b, std::vector<const recipe *>( b.begin(), b.end() ) );
        c.include( a );
        out.push_back( answers( c ) );
        out.push_back( answers( a.intersection( b ) ) );
        out.push_back( answers( b.difference( a ) ) );
        recipe_subset d = c;
        d.clear();
        out.push_back( answers( d ) );
        d.include( all[0] );
        d.include( all[0], 0 );
        out.push_back( answers( d ) );
        out.push_back( answers( c ) );
        recipe_subset::lazy_index_enabled() = was;
        return out;
    };
    const std::vector<std::vector<std::string>> eager = script( false );
    const std::vector<std::vector<std::string>> lazy = script( true );
    REQUIRE( eager.size() == lazy.size() );
    for( size_t i = 0; i < eager.size(); ++i ) {
        CAPTURE( i );
        CHECK( eager[i] == lazy[i] );
    }
}



// learn_recipe() includes one recipe at a time with knows_recipe() questions in between
// (npc::randomize asks about every recipe). include() keeps the id set contains() uses
// up to date instead of discarding it; the answers must match a scan of every recipe.
// The questions use copies of recipe objects (same id, other address), which only the
// id set can answer.
TEST_CASE( "recipe_subset_ids_kept_across_include", "[crafting][recipe]" )
{
    std::vector<const recipe *> all;
    for( const auto &[id, rec] : recipe_dict ) {
        all.push_back( &rec );
    }
    REQUIRE( all.size() > 100 );
    std::vector<recipe> copies;
    for( size_t i = 0; i < all.size(); i += 11 ) {
        copies.push_back( *all[i] );
    }
    const auto scan = []( const recipe_subset & s, const recipe * r ) {
        return std::any_of( s.begin(), s.end(), [r]( const recipe * e ) {
            return e->ident() == r->ident();
        } );
    };
    const bool was = recipe_subset::lazy_index_enabled();
    recipe_subset::lazy_index_enabled() = true;
    const bool keep_was = recipe_subset::keep_ids_enabled();
    recipe_subset::keep_ids_enabled() = true;
    recipe_subset learned;
    recipe_subset snapshot;
    int checked = 0;
    int yes = 0;
    for( size_t i = 0; i < all.size(); i += 3 ) {
        learned.include( all[i] );
        if( i % 30 == 0 ) {
            // a copy sharing the id set: its answers must not change as `learned` grows
            snapshot = learned;
        }
        if( i % 9 == 0 ) {
            for( const recipe &c : copies ) {
                const bool known = learned.contains( &c );
                CHECK( known == scan( learned, &c ) );
                CHECK( snapshot.contains( &c ) == scan( snapshot, &c ) );
                yes += known ? 1 : 0;
                ++checked;
            }
        }
        if( i % 300 == 0 && i > 0 ) {
            learned.remove( all[i - 3] );
        }
    }
    recipe_subset::lazy_index_enabled() = was;
    recipe_subset::keep_ids_enabled() = keep_was;
    CHECK( checked > 1000 );
    CHECK( yes > 100 );
    CHECK( yes < checked - 100 );
}
