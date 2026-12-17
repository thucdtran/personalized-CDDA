// Personal fork: the e-file fast paths (src/efile_fastpath.h) give the same
// results as the original code. Each check runs the original code
// (efile_fastpath::set_override( 0 ), as CATA_NO_EFILE_FASTPATH=1 does) and the
// fast path on the same scene and compares. See tools/perf/EFILES.md.

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "efile_fastpath.h"
#include "efile_test_helpers.h"
#include "flag.h"
#include "game.h"
#include "game_inventory.h"
#include "inventory_ui.h"
#include "item_category.h"
#include "item_pocket.h"
#include "item.h"
#include "item_location.h"
#include "item_tname.h"
#include "map.h"
#include "map_helpers.h"
#include "messages.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "skill.h"
#include "stacking_fastpath.h"
#include "type_id.h"

static const itype_id itype_backpack( "backpack" );
static const itype_id itype_battery( "battery" );
static const itype_id itype_efile_junk( "efile_junk" );
static const itype_id itype_laptop( "laptop" );
static const itype_id itype_portable_hard_drive( "portable_hard_drive" );
static const itype_id itype_smart_phone( "smart_phone" );
static const itype_id itype_usb_drive( "usb_drive" );

static const skill_id skill_computer( "computer" );

namespace
{

struct override_guard {
    ~override_guard() {
        efile_fastpath::set_override( -1 );
    }
};

struct scene {
    item_location laptop_a;
    item_location laptop_b;
    item_location usb;
    item_location phone;
    item_location floor_drive;
};

// Laptop A (wielded) and B share some book types; a USB drive and a phone in a
// backpack; a browsed portable hard drive and an unbrowsed USB drive on the floor
// (the external transfer storage candidates).
scene build_scene( int books, int computer_skill )
{
    clear_avatar();
    clear_map();
    avatar &u = get_avatar();
    u.set_skill_level( skill_computer, computer_skill );
    u.wear_item( item( itype_backpack ), false );
    item a = efile_test::device( itype_laptop, books, 30, 0 );
    a.put_in( item( itype_efile_junk ), pocket_type::E_FILE_STORAGE );
    a.ammo_set( itype_battery, 200 );
    u.wield( a );
    item b = efile_test::device( itype_laptop, books, 10, books / 2 );
    b.ammo_set( itype_battery, 200 );
    u.i_add( b );
    u.i_add( efile_test::device( itype_usb_drive, books / 3, 0, 7 ) );
    u.i_add( efile_test::device( itype_smart_phone, books / 4, 40, 3 ) );
    map &here = get_map();
    const tripoint_bub_ms p = u.pos_bub() + tripoint::east;
    here.add_item( p, efile_test::device( itype_portable_hard_drive, books / 5, 0, 11 ) );
    item unbrowsed( itype_usb_drive );
    here.add_item( p, unbrowsed );

    scene s;
    s.laptop_a = u.get_wielded_item();
    u.visit_items( [&]( const item_location & loc ) {
        if( loc->typeId() == itype_laptop && loc.get_item() != s.laptop_a.get_item() ) {
            s.laptop_b = loc;
        } else if( loc->typeId() == itype_usb_drive ) {
            s.usb = loc;
        } else if( loc->typeId() == itype_smart_phone ) {
            s.phone = loc;
        }
        return VisitResponse::NEXT;
    } );
    for( item &it : here.i_at( p ) ) {
        if( it.typeId() == itype_portable_hard_drive ) {
            s.floor_drive = item_location( map_cursor( here.get_abs( p ) ), &it );
        }
    }
    REQUIRE( s.laptop_a );
    REQUIRE( s.laptop_b );
    REQUIRE( s.usb );
    REQUIRE( s.phone );
    REQUIRE( s.floor_drive );
    return s;
}

std::vector<std::pair<item_location, int>> files_of( item_location dev, int every )
{
    std::vector<std::pair<item_location, int>> res;
    int i = 0;
    for( item *f : dev->efiles() ) {
        if( i++ % every == 0 ) {
            res.emplace_back( item_location( dev, f ), 1 );
        }
    }
    return res;
}

std::vector<item_location> locs_of( const std::vector<std::pair<item_location, int>> &sel )
{
    std::vector<item_location> res;
    for( const auto &p : sel ) {
        res.push_back( p.first );
    }
    return res;
}

} // namespace

TEST_CASE( "efile_select_stats_equivalence", "[efiles]" )
{
    override_guard guard;
    for( const int skill : {
             0, 3
         } ) {
        scene s = build_scene( 120, skill );
        avatar &u = get_avatar();
        const std::vector<efile_action> actions = { EF_MOVE_FROM_THIS, EF_MOVE_ONTO_THIS,
                                                    EF_COPY_FROM_THIS, EF_COPY_ONTO_THIS, EF_WIPE, EF_BROWSE
                                                  };
        const std::vector<std::vector<item_location>> target_sets = {
            { s.laptop_b }, { s.usb }, { s.phone }, { s.laptop_b, s.usb, s.phone }
        };
        int checked = 0;
        for( const efile_action action : actions ) {
            for( const std::vector<item_location> &targets : target_sets ) {
                for( const int every : {
                         1, 3, 1000
                     } ) {
                    // the files come from laptop A; the "to" device as efile_select picks it
                    const bool from_used = efile_activity_actor::efile_action_is_from( action );
                    const item_location to = from_used ? targets.front() : s.laptop_a;
                    const std::vector<std::pair<item_location, int>> sel = files_of( s.laptop_a, every );
                    CAPTURE( skill, static_cast<int>( action ), targets.size(), every );

                    efile_fastpath::set_override( 0 );
                    const inventory_selector::header_stats slow =
                        game_menus::inv::efile_select_stats( u, s.laptop_a, targets, to, action, sel );
                    const time_duration slow_total = efile_activity_actor::total_processing_time(
                                                         s.laptop_a, targets, locs_of( sel ), action, u, skill < 1 );
                    std::vector<const item *> slow_ext;
                    for( const auto &f : sel ) {
                        slow_ext.push_back( efile_activity_actor::find_external_transfer_estorage(
                                                u, f.first, to, f.first.parent_item() ).get_item() );
                    }

                    efile_fastpath::set_override( 1 );
                    inventory_selector::header_stats fast;
                    time_duration fast_total;
                    std::vector<const item *> fast_ext;
                    {
                        const efile_fastpath::memo_scope memo;
                        REQUIRE( efile_fastpath::memo_active() );
                        fast = game_menus::inv::efile_select_stats( u, s.laptop_a, targets, to, action, sel );
                        fast_total = efile_activity_actor::total_processing_time(
                                         s.laptop_a, targets, locs_of( sel ), action, u, skill < 1 );
                        for( const auto &f : sel ) {
                            fast_ext.push_back( efile_activity_actor::find_external_transfer_estorage(
                                                    u, f.first, to, f.first.parent_item() ).get_item() );
                        }
                    }
                    CHECK_FALSE( efile_fastpath::memo_active() );
                    CHECK( slow == fast );
                    CHECK( slow_total == fast_total );
                    CHECK( slow_ext == fast_ext );
                    ++checked;
                }
            }
        }
        CHECK( checked == 6 * 4 * 3 );
    }
}

TEST_CASE( "efile_skip_copy_equivalence", "[efiles]" )
{
    override_guard guard;
    scene s = build_scene( 90, 1 );
    for( const item_location &target : {
             s.laptop_b, s.usb, s.phone
         } ) {
        const efile_transfer transfer( s.laptop_a, target );
        for( item *f : s.laptop_a->efiles() ) {
            efile_fastpath::set_override( 0 );
            const bool slow = efile_activity_actor::efile_skip_copy( transfer, *f );
            efile_fastpath::set_override( 1 );
            const efile_fastpath::memo_scope memo;
            CHECK( slow == efile_activity_actor::efile_skip_copy( transfer, *f ) );
        }
    }
}

TEST_CASE( "efile_memo_scope_is_off_without_fastpath", "[efiles]" )
{
    override_guard guard;
    efile_fastpath::set_override( 0 );
    {
        const efile_fastpath::memo_scope memo;
        CHECK_FALSE( efile_fastpath::memo_active() );
    }
    efile_fastpath::set_override( 1 );
    const uint64_t g0 = efile_fastpath::memo_generation();
    {
        const efile_fastpath::memo_scope outer;
        const efile_fastpath::memo_scope inner;
        CHECK( efile_fastpath::memo_active() );
        CHECK( efile_fastpath::memo_generation() == g0 + 1 );
    }
    CHECK_FALSE( efile_fastpath::memo_active() );
}

// The whole copy and move activities, both ways from the same scene and seed:
// the same total time, the same files on every device afterwards, the same
// messages and the same RNG stream.
TEST_CASE( "efile_activity_equivalence", "[efiles]" )
{
    override_guard guard;
    struct outcome {
        int moves_total = 0;
        int turns = 0;
        std::vector<std::vector<std::string>> files;
        std::vector<std::string> msgs;
        int skill = 0;
        int rng_after = 0;
    };
    // the target sets the menus allow: "move from" picks one device
    for( const efile_action action : {
             EF_COPY_FROM_THIS, EF_MOVE_FROM_THIS, EF_COPY_ONTO_THIS, EF_MOVE_ONTO_THIS, EF_WIPE
         } ) {
        const auto run = [action]( bool fast ) {
            efile_fastpath::set_override( fast ? 1 : 0 );
            // some book names are picked at random when the item is made
            rng_set_engine_seed( 1234 );
            scene s = build_scene( 24, 0 );
            avatar &u = get_avatar();
            Messages::clear_messages();
            const time_point start = calendar::turn;
            std::vector<item_location> targets = { s.laptop_b, s.usb };
            if( action == EF_MOVE_FROM_THIS || action == EF_WIPE ) {
                targets = { s.laptop_b };
            }
            std::vector<item_location> files;
            if( efile_activity_actor::efile_action_is_from( action ) ) {
                for( item *f : s.laptop_a->efiles() ) {
                    files.emplace_back( s.laptop_a, f );
                }
            } else {
                for( item_location &t : targets ) {
                    for( item *f : t->efiles() ) {
                        files.emplace_back( t, f );
                    }
                }
            }
            u.assign_activity( efile_activity_actor( s.laptop_a, targets, files, action,
                               COMBO_NONE ) );
            outcome o;
            o.moves_total = u.activity.moves_total;
            while( u.activity && o.turns < 100000 ) {
                u.mod_moves( u.get_speed() );
                while( u.get_moves() > 0 && u.activity ) {
                    u.activity.do_turn( u );
                }
                calendar::turn += 1_turns;
                ++o.turns;
            }
            for( const item_location &d : {
                     s.laptop_a, s.laptop_b, s.usb
                 } ) {
                std::vector<std::string> names;
                for( const item *f : d->efiles() ) {
                    names.push_back( f->typeId().str() + "|" + f->get_var( "CAMERA_EXTENDED_PHOTOS" ) );
                }
                o.files.push_back( names );
            }
            for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 200 ) ) {
                o.msgs.push_back( m.second );
            }
            o.skill = static_cast<int>( u.get_skill_level( skill_computer ) * 100 );
            o.rng_after = rng( 0, 1000000000 );
            calendar::turn = start;
            return o;
        };
        CAPTURE( static_cast<int>( action ) );
        const outcome slow = run( false );
        const outcome fast = run( true );
        CHECK( slow.moves_total > 0 );
        CHECK( slow.moves_total == fast.moves_total );
        CHECK( slow.turns == fast.turns );
        CHECK( slow.files == fast.files );
        CHECK( slow.msgs == fast.msgs );
        CHECK( slow.skill == fast.skill );
        CHECK( slow.rng_after == fast.rng_after );
    }
}

// The e-book recipe lists in the device's item info.
TEST_CASE( "efile_item_info_equivalence", "[efiles]" )
{
    override_guard guard;
    for( const int known : {
             0, 1, 2
         } ) {
        scene s = build_scene( 150, 1 );
        avatar &u = get_avatar();
        // none, every other recipe, or all known
        int i = 0;
        if( known > 0 ) {
            for( const auto &entry : recipe_dict ) {
                if( known == 2 || i++ % 2 == 0 ) {
                    u.learn_recipe( &entry.second, true );
                }
            }
        }
        u.set_skill_level( skill_id( "electronics" ), 3 );
        CAPTURE( known );
        efile_fastpath::set_override( 0 );
        std::vector<iteminfo> slow_info;
        const std::string slow = s.laptop_a->info( true, slow_info );
        efile_fastpath::set_override( 1 );
        std::vector<iteminfo> fast_info;
        const std::string fast = s.laptop_a->info( true, fast_info );
        CHECK( slow == fast );
        REQUIRE( slow_info.size() == fast_info.size() );
        for( size_t k = 0; k < slow_info.size(); ++k ) {
            CHECK( slow_info[k].sName == fast_info[k].sName );
            CHECK( slow_info[k].sFmt == fast_info[k].sFmt );
        }
    }
}

namespace
{
struct agg_sig {
    const item *header;
    unsigned int count;
    tname::segment_bitset bits;
    std::string name;
    std::string name_many;
    std::string display;
    bool operator==( const agg_sig &o ) const {
        return header == o.header && count == o.count && bits == o.bits && name == o.name &&
               name_many == o.name_many && display == o.display;
    }
};

agg_sig agg_of( const item &container )
{
    const item::aggregate_t a = container.aggregated_contents();
    return { a.header, a.count, a.info.bits, container.tname(), container.tname( 2 ),
             container.display_name() };
}

int agg_same( const item &container, const std::string &what )
{
    int n = 0;
    for( const bool shared : {
             false, true
         } ) {
        stacking_fastpath::enabled = shared;
        stacking_fastpath::deferred = false;
        const agg_sig ref = agg_of( container );
        stacking_fastpath::deferred = true;
        const agg_sig fast = agg_of( container );
        INFO( what << " (shared " << shared << "): " << ref.name << " / " << fast.name );
        CHECK( ref == fast );
        ++n;
    }
    stacking_fastpath::enabled = true;
    return n;
}
} // namespace

// item::aggregated_contents() with the deferred grouping (stacking_fastpath::deferred,
// CATA_NO_AGGREGATE_FASTPATH=1 turns it off): the same aggregate and names.
TEST_CASE( "aggregated_contents_deferred_equivalence", "[efiles][stacking_fastpath]" )
{
    int compared = 0;
    const auto fill = []( const std::vector<item> &items ) {
        item bag( itype_id( "debug_backpack" ) );
        for( const item &it : items ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        return bag;
    };
    // e-devices: books of many kinds, photos, junk, unbrowsed, broken
    rng_set_engine_seed( 77 );
    for( const int books : {
             0, 1, 2, 3, 40, 700, 2000
         } ) {
        item laptop = efile_test::device( itype_laptop, books, books % 3 ? 25 : 0 );
        compared += agg_same( laptop, "laptop " + std::to_string( books ) );
        item usb = efile_test::device( itype_usb_drive, books, 0, 5 );
        for( int i = 0; i < books / 2 + 1; ++i ) {
            usb.put_in( item( itype_efile_junk ), pocket_type::E_FILE_STORAGE );
        }
        compared += agg_same( usb, "usb mixed " + std::to_string( books ) );
        item unbrowsed = laptop;
        unbrowsed.set_browsed( false );
        compared += agg_same( unbrowsed, "unbrowsed" );
        item broken = laptop;
        broken.set_damage( broken.max_damage() );
        compared += agg_same( broken, "broken" );
    }
    // a library with a few odd files: labelled, favourite, flagged
    item lib = efile_test::device( itype_laptop, 300, 0 );
    int k = 0;
    for( item *f : lib.efiles() ) {
        if( k == 3 ) {
            f->set_var( "item_label", "odd" );
        } else if( k == 9 ) {
            f->set_favorite( true );
        } else if( k == 17 ) {
            f->set_flag( flag_id( "CAN_USE_IN_DARK" ) );
        }
        ++k;
    }
    compared += agg_same( lib, "library with odd files" );
    // plain containers: identical, mostly one type, mixed, damaged, filthy, food
    std::vector<item> same( 200, item( itype_id( "welding_rod_steel" ) ) );
    compared += agg_same( fill( same ), "identical rods" );
    std::vector<item> odd = same;
    odd[7].set_var( "item_label", "odd" );
    odd[50].set_flag( flag_id( "FILTHY" ) );
    odd[120].set_damage( odd[120].max_damage() / 2 );
    odd[150].set_favorite( true );
    compared += agg_same( fill( odd ), "rods, four differing" );
    std::vector<item> mixed;
    const itype_id ids[] = { itype_id( "jeans" ), itype_id( "tshirt" ), itype_id( "apple" ), itype_id( "can_beans" ), itype_id( "rock" ) };
    for( int i = 0; i < 61; ++i ) {
        mixed.emplace_back( ids[i % 5] );
    }
    compared += agg_same( fill( mixed ), "five kinds" );
    std::vector<item> jeans( 30, item( itype_id( "jeans" ) ) );
    for( int i = 0; i < 31; ++i ) {
        jeans.emplace_back( itype_id( "tshirt" ) );
    }
    compared += agg_same( fill( jeans ), "jeans and shirts, no majority type" );
    std::vector<item> apples;
    for( int i = 0; i < 12; ++i ) {
        item a( itype_id( "apple" ), calendar::turn_zero - time_duration::from_days( i ) );
        apples.push_back( a );
    }
    compared += agg_same( fill( apples ), "apples of different ages" );
    for( int n = 1; n <= 4; ++n ) {
        std::vector<item> few;
        for( int i = 0; i < n; ++i ) {
            few.emplace_back( ids[( i * 3 ) % 5] );
        }
        compared += agg_same( fill( few ), "few " + std::to_string( n ) );
    }
    // not inert: nested containers (the original runs)
    item bottle( itype_id( "bottle_plastic" ) );
    bottle.put_in( item( itype_id( "water_clean" ), calendar::turn_zero, 2 ), pocket_type::CONTAINER );
    std::vector<item> bottles( 20, bottle );
    bottles.emplace_back( itype_id( "rock" ) );
    compared += agg_same( fill( bottles ), "bottles of water" );
    item wrapped = fill( mixed );
    item outer( itype_id( "debug_backpack" ) );
    outer.put_in( wrapped, pocket_type::CONTAINER );
    outer.put_in( item( itype_id( "rock" ) ), pocket_type::CONTAINER );
    compared += agg_same( outer, "nested backpack" );
    // every container type holding a few of one thing, and a mix
    for( const itype *type : item_controller->all() ) {
        item c( type, calendar::turn_zero );
        if( !c.is_container() ) {
            continue;
        }
        for( int i = 0; i < 3; ++i ) {
            const item rod( itype_id( "welding_rod_steel" ) );
            if( c.can_contain( rod ).success() ) {
                c.put_in( rod, pocket_type::CONTAINER );
            }
        }
        const item apple( itype_id( "apple" ) );
        if( c.can_contain( apple ).success() ) {
            c.put_in( apple, pocket_type::CONTAINER );
        }
        compared += agg_same( c, type->get_id().str() );
    }
    stacking_fastpath::deferred = true;
    CAPTURE( compared );
    CHECK( compared > 200 );
}

namespace
{
struct listing_selector : inventory_pick_selector {
    using inventory_pick_selector::inventory_pick_selector;
    using inventory_selector::get_all_columns;
};

// the entries of a menu as the player sees them: names, counts, categories, order
std::vector<std::string> menu_rows( listing_selector &inv )
{
    std::vector<std::string> rows;
    for( inventory_column *col : inv.get_all_columns() ) {
        for( inventory_entry *e : col->get_entries( []( const inventory_entry & ) {
        return true;
    }, true ) ) {
            if( !e->is_item() ) {
                continue;
            }
            std::string r = e->any_item()->tname( e->get_stack_size() ) + "|" +
                            std::to_string( e->get_stack_size() ) + "|" + e->get_category_ptr()->get_id().str();
            for( const item_location &l : e->locations ) {
                r += "|" + std::to_string( reinterpret_cast<uintptr_t>( l.get_item() ) );
                const item_pocket *pk = l.parent_pocket();
                r += ":" + std::to_string( reinterpret_cast<uintptr_t>( pk ) );
            }
            rows.push_back( r );
        }
    }
    return rows;
}
} // namespace

// The inventory lists that show e-files (the read menu, e-file selection):
// the same entries, stacks, pockets and order both ways.
TEST_CASE( "efile_menu_lists_equivalence", "[efiles]" )
{
    override_guard guard;
    rng_set_engine_seed( 5 );
    scene s = build_scene( 200, 1 );
    avatar &u = get_avatar();
    // duplicates so that some entries stack
    for( int i = 0; i < 30; ++i ) {
        s.laptop_a->put_in( item( itype_efile_junk ), pocket_type::E_FILE_STORAGE );
    }
    const auto build = [&]( int which ) {
        const inventory_selector_preset preset;
        listing_selector inv( u, preset );
        if( which == 0 ) {
            inv.add_character_items( u, true );
            inv.add_nearby_items( 1, true );
        } else if( which == 1 ) {
            inv.add_contained_efiles( s.laptop_a );
            inv.add_contained_efiles( s.laptop_b );
        } else if( which == 2 ) {
            inv.add_contained_ebooks( s.laptop_a );
        } else {
            inv.add_character_ebooks( u );
        }
        return menu_rows( inv );
    };
    for( int which = 0; which < 4; ++which ) {
        CAPTURE( which );
        efile_fastpath::set_override( 0 );
        const std::vector<std::string> slow = build( which );
        efile_fastpath::set_override( 1 );
        const std::vector<std::string> fast = build( which );
        CHECK( slow.size() > 100 );
        CHECK( slow == fast );
    }
}
