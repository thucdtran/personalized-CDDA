// Diagnostics only (hidden tag): load a real save and report on, or act on,
// the area around the avatar.  Used to reproduce problems reported from play
// without touching the player's own files: copy the world into a separate
// user dir and run, e.g.
//   CATA_PROBE_WORLD=Keyesport ./tests/cata_test --user-dir=../probe_ud/ \
//       --mods=<the world's mods> '[real_save_probe]'
// CATA_PROBE_FASTPATHS=0 turns every runtime fast path off before loading.
// CATA_PROBE_SMASH_TRIES (default 20): smashes per bashable neighbour.

#include <algorithm>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "damage.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "mapdata.h"
#include "messages.h"
#include "perf_switches.h"
#include "point.h"
#include "string_formatter.h"
#include "worldfactory.h"

namespace
{

std::string bash_line( const map_common_bash_info &b,
                       const std::map<damage_type_id, int> &smash )
{
    return string_format( "str %d-%d hp %d damage_to %d", b.str_min, b.str_max, b.hp(),
                          b.damage_to( smash ) );
}

std::string describe_tile( map &here, const tripoint_bub_ms &p,
                           const std::map<damage_type_id, int> &smash )
{
    std::string s = string_format( "ter %s", here.ter( p ).id().str() );
    if( here.ter( p ).obj().bash ) {
        s += " [" + bash_line( *here.ter( p ).obj().bash, smash ) + "]";
    }
    if( here.has_furn( p ) ) {
        s += string_format( " furn %s", here.furn( p ).id().str() );
        if( here.furn( p ).obj().bash ) {
            s += " [" + bash_line( *here.furn( p ).obj().bash, smash ) + "]";
        }
    }
    for( const auto &fd : here.field_at( p ) ) {
        s += string_format( " field %s", fd.first.id().str() );
    }
    int revivable = 0;
    for( const item &it : here.i_at( p ) ) {
        revivable += it.can_revive() ? 1 : 0;
    }
    if( revivable ) {
        s += string_format( " revivable corpses %d", revivable );
    }
    if( here.veh_at( p ) ) {
        s += " vehicle";
    }
    s += here.is_bashable( p ) ? " bashable" : " not-bashable";
    return s;
}

} // namespace

TEST_CASE( "real_save_probe", "[.][real_save_probe]" )
{
    const char *world_name = std::getenv( "CATA_PROBE_WORLD" );
    if( world_name == nullptr ) {
        WARN( "set CATA_PROBE_WORLD to a world in the user dir" );
        return;
    }
    const char *fp = std::getenv( "CATA_PROBE_FASTPATHS" );
    const bool fast_paths = fp == nullptr || std::string( fp ) != "0";
    if( !fast_paths ) {
        for( perf_switches::entry &e : perf_switches::all() ) {
            if( e.runtime() && !e.changes_results && e.kind_of == perf_switches::role::fast_path &&
                e.type != perf_switches::kind::integer ) {
                REQUIRE( perf_switches::set( e, 1 - e.default_value ) );
            }
        }
    }
    const char *tries_env = std::getenv( "CATA_PROBE_SMASH_TRIES" );
    const int tries = tries_env ? std::atoi( tries_env ) : 20;

    // the same steps as "load a world" from the main menu (setup, then load).
    // game::load re-reads the world list, which frees the test world the
    // active-world pointer refers to: clear it first, and point it back at
    // the (re-read) test world at the end so the harness deletes that one.
    const std::string test_world_name = world_generator->active_world->world_name;
    world_generator->set_active_world( nullptr );
    REQUIRE( g->load( std::string( world_name ) ) );
    on_out_of_scope restore_world( [&test_world_name]() {
        world_generator->set_active_world( world_generator->get_world( test_world_name ) );
    } );

    avatar &u = get_avatar();
    map &here = get_map();
    const std::map<damage_type_id, int> smash = u.smash_ability();
    std::string smash_s;
    for( const auto &d : smash ) {
        smash_s += string_format( " %s=%d", d.first.str(), d.second );
    }
    const item_location weapon = u.get_wielded_item();
    printf( "probe: fast paths %s; avatar at %s; str %d; wielding %s; smash:%s\n",
            fast_paths ? "on" : "off", u.pos_bub().to_string().c_str(), u.get_str(),
            weapon ? weapon->typeId().str().c_str() : "nothing", smash_s.c_str() );

    std::vector<tripoint_bub_ms> targets;
    for( int dy = -1; dy <= 1; ++dy ) {
        for( int dx = -1; dx <= 1; ++dx ) {
            if( dx == 0 && dy == 0 ) {
                continue;
            }
            const tripoint_bub_ms p = u.pos_bub() + tripoint_rel_ms( dx, dy, 0 );
            printf( "probe: (%+d,%+d) %s\n", dx, dy, describe_tile( here, p, smash ).c_str() );
            if( here.is_bashable( p ) ) {
                targets.push_back( p );
            }
        }
    }

    for( const tripoint_bub_ms &target : targets ) {
        const std::string before = describe_tile( here, target, smash );
        int attempt = 0;
        int did = 0;
        int can = 0;
        bool success = false;
        const size_t msgs_before = Messages::size();
        for( attempt = 1; attempt <= tries && !success; ++attempt ) {
            u.set_moves( 100 );
            tripoint_bub_ms p = target;
            const avatar::smash_result r = u.smash( p );
            did += r.did_smash ? 1 : 0;
            can += r.can_smash ? 1 : 0;
            success = r.success;
        }
        printf( "probe: smash %s: %s after %d tries (did_smash %d, can_smash %d)\n  before: %s\n  after:  %s\n",
                target.to_string().c_str(), success ? "BROKE" : "not broken", attempt - 1, did, can,
                before.c_str(), describe_tile( here, target, smash ).c_str() );
        const size_t new_msgs = Messages::size() - msgs_before;
        for( const auto &m : Messages::recent_messages( std::min<size_t>( new_msgs, 6 ) ) ) {
            printf( "  msg: %s\n", m.second.c_str() );
        }
    }
}
