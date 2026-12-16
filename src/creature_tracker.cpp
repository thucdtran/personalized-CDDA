#include "creature_tracker.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <ostream>
#include <string>
#include <type_traits>
#include <utility>

#include "avatar.h"
#include "cata_assert.h"
#include "debug.h"
#include "flood_fill.h"
#include "game.h"
#include "level_cache.h"
#include "map.h"
#include "mapdata.h"
#include "maptile_fwd.h"
#include "mongroup.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "npc.h"
#include "parallel_neutral.h"
#include "point.h"
#include "string_formatter.h"
#include "submap.h"  // IWYU pragma: keep
#include "type_id.h"

class Character;

static const efftype_id effect_ridden( "ridden" );

#define dbg(x) DebugLog((x),D_GAME) << __FILE__ << ":" << __LINE__ << ": "

// Option REACHABILITY_SKY_SHORTCUT (see options.cpp); off by default.
bool reachability_sky_shortcut = false;
// How many floods took the open-sky path (for tests).
int reachability_sky_shortcut_floods = 0;
// The flood's tile test reads terrain and furniture straight from the
// submaps, with their flags from tables (see fast_flood_predicate); same
// values as the per-tile map calls. false: the original calls. Kill switch
// for A/B: CATA_NO_FAST_REACHABILITY=1.
bool reachability_fast_predicate = std::getenv( "CATA_NO_FAST_REACHABILITY" ) == nullptr;
// Floods run and their total time, for perf tests (perf_reachability).
int reachability_floods = 0;
long long reachability_flood_ns = 0;

namespace
{
// Bumped every time the reachability zones are invalidated and rebuilt.
unsigned reachability_epoch = 0;
// Which levels are open sky only changes when terrain changes, and terrain
// changes that matter for the flood invalidate the zones, so the answer is
// worked out once per rebuild (and per map position), not once per flood.
struct open_sky_memo {
    bool valid = false;
    unsigned epoch = 0;
    const map *where = nullptr;
    tripoint_abs_sm origin;
    int bottom = OVERMAP_HEIGHT;
};
open_sky_memo sky_memo;
} // namespace

namespace
{

/**
 * creature_tracker::flood_fill_zone's tile test, computing the same values
 * as the original lambda (kept as `predicate` there) with less work per tile:
 *  - the submap of each 12x12 cell is fetched once per flood, through the
 *    same public map::maptile_at() the original calls per tile;
 *  - terrain and furniture ids are read from the submap, and what the test
 *    needs of their types (null terrain, movecost != 0, NO_FLOOR or
 *    GOES_DOWN; furniture movecost >= 0) comes from tables indexed by id,
 *    built from the same ter_t / furn_t fields;
 *  - "transparent without fields" comes from the level cache bitset, which
 *    is what map::is_transparent_wo_fields() returns.
 * Nothing changes the map during a flood, so per-flood memos are exact.
 * Only valid for a map whose every in-range tile is inbounds (the reality
 * bubble); the caller checks.
 */
class fast_flood_predicate
{
    public:
        explicit fast_flood_predicate( map &here ) : here( here ) {
            build_tables();
        }

        bool operator()( const tripoint_bub_ms &loc, int direction ) {
            if( direction == 0 ) {
                return cache( loc.z() ).transparent_cache_wo_fields[loc.x()][loc.y()] ||
                       here.passable( loc );
            }
            if( direction == 1 ) {
                const tile t = tile_at( loc );
                if( ter_bits[t.ter] & ter_null ) {
                    return false;
                }
                return passable_down( t, t.ter, loc );
            }
            if( direction == -1 ) {
                const tile up = tile_at( loc + tripoint::above );
                if( ter_bits[up.ter] & ter_null ) {
                    return false;
                }
                // the original reads the upper tile's terrain for "down" too
                return passable_down( tile_at( loc ), up.ter, loc );
            }
            return false;
        }

    private:
        struct tile {
            int ter;
            int furn;
        };
        static constexpr uint8_t ter_null = 1;
        static constexpr uint8_t ter_moves = 2;
        static constexpr uint8_t ter_gap = 4;

        map &here;
        std::array<const level_cache *, OVERMAP_LAYERS> caches{};
        std::array<std::array<std::array<const submap *, MAPSIZE>, MAPSIZE>, OVERMAP_LAYERS> submaps{};
        // per ter_id / furn_id; shared by all floods, rebuilt when the type count changes
        static std::vector<uint8_t> ter_bits;
        static std::vector<uint8_t> furn_moves;

        static void build_tables() {
            if( ter_bits.size() != ter_t::count() ) {
                ter_bits.assign( ter_t::count(), 0 );
                for( size_t i = 0; i < ter_bits.size(); ++i ) {
                    const ter_t &t = ter_id( static_cast<int>( i ) ).obj();
                    ter_bits[i] = ( t.id.is_null() ? ter_null : 0 ) | ( t.movecost != 0 ? ter_moves : 0 ) |
                                  ( t.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                                    t.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) ? ter_gap : 0 );
                }
            }
            if( furn_moves.size() != furn_t::count() ) {
                furn_moves.assign( furn_t::count(), 0 );
                for( size_t i = 0; i < furn_moves.size(); ++i ) {
                    furn_moves[i] = furn_id( static_cast<int>( i ) ).obj().movecost >= 0;
                }
            }
        }

        const level_cache &cache( int z ) {
            const level_cache *&c = caches[z + OVERMAP_DEPTH];
            if( c == nullptr ) {
                c = &here.get_cache_ref( z );
            }
            return *c;
        }

        tile tile_at( const tripoint_bub_ms &p ) {
            const submap *&sm = submaps[p.z() + OVERMAP_DEPTH][p.x() / SEEX][p.y() / SEEY];
            if( sm == nullptr ) {
                sm = here.maptile_at( p ).wrapped_submap();
            }
            const point_sm_ms l( p.x() % SEEX, p.y() % SEEY );
            return { sm->get_ter( l ).to_i(), sm->get_furn( l ).to_i() };
        }

        // check_location_passable_down( mt, ter ) of the original
        bool passable_down( const tile &mt, int ter, const tripoint_bub_ms &loc ) {
            const uint8_t bits = ter_bits[ter];
            return ( ( ( bits & ter_moves ) && furn_moves[mt.furn] ) ||
                     cache( loc.z() ).transparent_cache_wo_fields[loc.x()][loc.y()] ) &&
                   ( bits & ter_gap );
        }
};

std::vector<uint8_t> fast_flood_predicate::ter_bits;
std::vector<uint8_t> fast_flood_predicate::furn_moves;

/**
 * The same span fill as ff::flood_fill_visit_10_connected, except that the
 * levels [sky_bottom, OVERMAP_HEIGHT - 1] are open sky: every tile on them
 * passes the horizontal predicate and both vertical predicates (the caller
 * checks this). Whenever the plain fill would reach any of those levels it
 * would visit all of their tiles, and from the lowest one it would try to go
 * down into every tile of the level below. So the first span that would land
 * on a sky level calls enter_sky() (which visits whatever needs visiting up
 * there) and queues downward spans covering the whole level below; spans into
 * the sky are dropped after that. The set of visited tiles below the sky is
 * the same as the plain fill's; the order of visits is not.
 * Level OVERMAP_HEIGHT is never reached from below by the plain fill either,
 * so the caller must not use this for an origin on that level.
 */
template<typename UnaryPredicate, typename UnaryVisitor, typename SkyVisitor>
void flood_fill_10_connected_open_sky( const tripoint_bub_ms &starting_point,
                                       UnaryPredicate predicate, UnaryVisitor visitor,
                                       int sky_bottom, SkyVisitor enter_sky )
{
    using ff::span;
    using ff::add_span;
    std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS> visited;
    std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS> visited_vertically;
    std::array<std::vector<span>, OVERMAP_LAYERS> spans_to_process;
    bool sky_entered = false;
    const auto push = [&]( int startX, int endX, int y, int dy, int z, int dz ) {
        if( z >= sky_bottom && z <= OVERMAP_HEIGHT - 1 ) {
            if( !sky_entered ) {
                sky_entered = true;
                enter_sky();
                if( sky_bottom - 1 >= -OVERMAP_DEPTH ) {
                    for( int sy = 0; sy < MAPSIZE_Y; ++sy ) {
                        add_span( spans_to_process[sky_bottom - 1 + OVERMAP_DEPTH], 0, MAPSIZE_X - 1, sy, 0,
                                  sky_bottom - 1, -1 );
                    }
                }
            }
            return;
        }
        add_span( spans_to_process[z + OVERMAP_DEPTH], startX, endX, y, dy, z, dz );
    };
    int current_z = starting_point.z();
    push( starting_point.x(), starting_point.x(), starting_point.y(), 1, starting_point.z(), 0 );
    push( starting_point.x(), starting_point.x(), starting_point.y() - 1, -1, starting_point.z(), 0 );
    auto check = [&predicate, &visited]( const tripoint_bub_ms loc, int dir ) {
        return loc.z() >= -OVERMAP_DEPTH && loc.z() <= OVERMAP_HEIGHT &&
               loc.y() >= 0 && loc.y() < MAPSIZE_Y &&
               loc.x() >= 0 && loc.x() < MAPSIZE_X &&
               !visited[loc.z() + OVERMAP_DEPTH][loc.y()][loc.x()] && predicate( loc, dir );
    };
    auto check_vertical = [&predicate, &visited_vertically]( const tripoint_bub_ms loc,
    int dir ) {
        return loc.z() >= -OVERMAP_DEPTH && loc.z() <= OVERMAP_HEIGHT &&
               loc.y() >= 0 && loc.y() < MAPSIZE_Y &&
               loc.x() >= 0 && loc.x() < MAPSIZE_X &&
               !visited_vertically[loc.z() + OVERMAP_DEPTH][loc.y()][loc.x()] && predicate( loc, dir );
    };
    while( true ) {
        span current_span;
        if( !spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
            current_span = spans_to_process[current_z + OVERMAP_DEPTH].back();
            spans_to_process[current_z + OVERMAP_DEPTH].pop_back();
        } else {
            for( current_z = OVERMAP_HEIGHT; current_z >= -OVERMAP_DEPTH; current_z-- ) {
                if( !spans_to_process[current_z + OVERMAP_DEPTH].empty() ) {
                    current_span = spans_to_process[current_z + OVERMAP_DEPTH].back();
                    spans_to_process[current_z + OVERMAP_DEPTH].pop_back();
                    break;
                }
            }
            if( current_z < -OVERMAP_DEPTH ) {
                break;
            }
        }
        tripoint_bub_ms current_point{ static_cast<int>( current_span.startX ), static_cast <int>( current_span.y ), static_cast<int>( current_span.z ) };
        if( current_span.dz != 0 ) {
            bool span_found = false;
            span new_span{
                current_span.startX, current_span.endX, current_span.y, current_span.dy, current_span.z, 0
            };
            while( current_point.x() <= current_span.endX ) {
                if( check_vertical( current_point, current_span.dz ) ) {
                    span_found = true;
                    new_span.endX = current_point.x();
                    visited_vertically[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                } else {
                    if( span_found ) {
                        push( new_span.startX, new_span.endX, new_span.y, 1, current_point.z(), 0 );
                        push( new_span.startX, new_span.endX, new_span.y - 1, -1, current_point.z(), 0 );
                    }
                    new_span.startX = current_point.x() + 1;
                    span_found = false;
                }
                current_point.x()++;
            }
            if( span_found ) {
                push( new_span.startX, new_span.endX, new_span.y, 1, current_point.z(), 0 );
                push( new_span.startX, new_span.endX, new_span.y - 1, -1, current_point.z(), 0 );
            }
            continue;
        }

        if( check( current_point, 0 ) ) {
            current_point.x()--;
            while( check( current_point, 0 ) ) {
                visitor( current_point );
                visited[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                current_point.x()--;
            }
            current_point.x()++;
            if( current_point.x() < current_span.startX ) {
                push( current_point.x() - 1, current_span.startX - 1, current_span.y - current_span.dy,
                      -current_span.dy, current_point.z(), 0 );
            }
        }
        int furthestX = current_point.x();
        current_point.x() = current_span.startX;
        while( current_point.x() <= current_span.endX ) {
            while( check( current_point, 0 ) ) {
                visitor( current_point );
                visited[current_point.z() + OVERMAP_DEPTH][current_point.y()].set( current_point.x() );
                current_point.x()++;
            }
            if( current_point.x() > furthestX ) {
                push( furthestX - 1, current_point.x(), current_span.y + current_span.dy, current_span.dy,
                      current_span.z, 0 );
                if( current_z + 1 < OVERMAP_HEIGHT ) {
                    push( furthestX, current_point.x() - 1, current_span.y, 0, current_span.z + 1, 1 );
                }
                if( current_z - 1 >= -OVERMAP_DEPTH ) {
                    push( furthestX, current_point.x() - 1, current_span.y, 0, current_span.z - 1, -1 );
                }
            }
            if( current_point.x() - 1 > current_span.endX ) {
                push( current_span.endX + 1, current_point.x(), current_span.y - current_span.dy,
                      -current_span.dy, current_span.z, 0 );
            }
            current_point.x()++;
            while( current_point.x() < current_span.endX && !predicate( current_point, 0 ) ) {
                current_point.x()++;
            }
            furthestX = current_point.x();
        }
    }
}

} // namespace

creature_tracker::creature_tracker() = default;

creature_tracker::~creature_tracker() = default;

shared_ptr_fast<monster> creature_tracker::find( const tripoint_abs_ms &pos ) const
{
    const auto iter = monsters_by_location.find( pos );
    if( iter != monsters_by_location.end() ) {
        const shared_ptr_fast<monster> &mon_ptr = iter->second;
        if( !mon_ptr->is_dead() ) {
            return mon_ptr;
        }
    }
    return nullptr;
}

int creature_tracker::temporary_id( const monster &critter ) const
{
    const auto iter = std::find_if( monsters_list.begin(), monsters_list.end(),
    [&]( const shared_ptr_fast<monster> &ptr ) {
        return ptr.get() == &critter;
    } );
    if( iter == monsters_list.end() ) {
        return -1;
    }
    return iter - monsters_list.begin();
}

shared_ptr_fast<monster> creature_tracker::from_temporary_id( const int id )
{
    if( static_cast<size_t>( id ) < monsters_list.size() ) {
        return monsters_list[id];
    } else {
        return nullptr;
    }
}

bool creature_tracker::add( const shared_ptr_fast<monster> &critter_ptr )
{
    cata_assert( critter_ptr );
    map *here = &get_map();
    monster &critter = *critter_ptr;

    if( critter.type->id.is_null() ) { // Don't want to spawn null monsters o.O
        return false;
    }

    if( const shared_ptr_fast<monster> existing_mon_ptr = find( critter.pos_abs() ) ) {
        // We can spawn stuff on hallucinations, but we need to kill them first
        if( existing_mon_ptr->is_hallucination() ) {
            existing_mon_ptr->die( here, nullptr );
            // But don't remove - that would change the monster order and could segfault
        } else if( critter.is_hallucination() ) {
            return false;
        } else {
            debugmsg( "there's already a monster at %s", critter.pos_abs().to_string_writable() );
            return false;
        }
    }

    if( MonsterGroupManager::monster_is_blacklisted( critter.type->id ) ) {
        return false;
    }

    monsters_list.emplace_back( critter_ptr );
    loc_set( critter.pos_abs(), critter_ptr );
    return true;
}

size_t creature_tracker::size() const
{
    return monsters_list.size();
}

bool creature_tracker::update_pos( const monster &critter, const tripoint_abs_ms &old_pos,
                                   const tripoint_abs_ms &new_pos )
{
    map &here = get_map();

    if( critter.is_dead() ) {
        // find ignores dead critters anyway, changing their position in the
        // monsters_by_location map is useless.
        remove_from_location_map( critter );
        return true;
    }

    if( const shared_ptr_fast<monster> new_critter_ptr = find( new_pos ) ) {
        auto &othermon = *new_critter_ptr;
        if( othermon.is_hallucination() ) {
            othermon.die( &here, nullptr );
        } else {
            debugmsg( "update_zombie_pos: wanted to move %s to %s, but new location already has %s",
                      critter.disp_name(), new_pos.to_string_writable(), othermon.disp_name() );
            return false;
        }
    }

    const auto iter = std::find_if( monsters_list.begin(), monsters_list.end(),
    [&]( const shared_ptr_fast<monster> &ptr ) {
        return ptr.get() == &critter;
    } );
    if( iter != monsters_list.end() ) {
        if( const auto old_iter = monsters_by_location.find( old_pos );
            old_iter != monsters_by_location.end() ) {
            loc_erase( old_iter );
        }
        loc_set( new_pos, *iter );
        return true;
    } else {
        // We're changing the x/y/z coordinates of a zombie that hasn't been added
        // to the game yet. `add` will update monsters_by_location for us.
        debugmsg( "update_zombie_pos: no %s at %s (moving to %s)",
                  critter.disp_name(), old_pos.to_string_writable(), new_pos.to_string_writable() );
        // Rebuild cache in case the monster actually IS in the game, just bugged
        rebuild_cache();
        return false;
    }
}

void creature_tracker::remove_from_location_map( const monster &critter )
{
    const auto pos_iter = monsters_by_location.find( critter.pos_abs() );
    if( pos_iter != monsters_by_location.end() && pos_iter->second.get() == &critter ) {
        loc_erase( pos_iter );
        return;
    }

    // When it's not in the map at its current location, it might still be there under,
    // another location, so look for it.
    const auto iter = std::find_if( monsters_by_location.begin(), monsters_by_location.end(),
    [&]( const decltype( monsters_by_location )::value_type & v ) {
        return v.second.get() == &critter;
    } );
    if( iter != monsters_by_location.end() ) {
        loc_erase( iter );
    }
}

void creature_tracker::remove( const monster &critter )
{
    const auto iter = std::find_if( monsters_list.begin(), monsters_list.end(),
    [&]( const shared_ptr_fast<monster> &ptr ) {
        return ptr.get() == &critter;
    } );
    if( iter == monsters_list.end() ) {
        debugmsg( "Tried to remove invalid monster %s", critter.name() );
        return;
    }

    remove_from_location_map( critter );
    removed_this_turn_.emplace( *iter );
    monsters_list.erase( iter );
}

void creature_tracker::clear()
{
    monsters_list.clear();
    loc_clear();
    removed_this_turn_.clear();
    creatures_by_zone_and_faction_.clear();
    invalidate_reachability_cache();
}

void creature_tracker::rebuild_cache()
{
    loc_clear();
    for( const shared_ptr_fast<monster> &mon_ptr : monsters_list ) {
        loc_set( mon_ptr->pos_abs(), mon_ptr );
    }
}

void creature_tracker::loc_added( monster &mon, const tripoint_abs_ms &pos )
{
    if( mon.tracker_loc.count++ == 0 ) {
        mon.tracker_loc.key = pos;
    }
}

void creature_tracker::loc_removed( monster &mon )
{
    if( --mon.tracker_loc.count == 1 ) {
        // Was filed under two keys, now one: find which one is left. Only
        // happens if the map was already inconsistent, so it's rare.
        for( const auto &[pos, ptr] : monsters_by_location ) {
            if( ptr.get() == &mon ) {
                mon.tracker_loc.key = pos;
                break;
            }
        }
    }
}

void creature_tracker::loc_set( const tripoint_abs_ms &pos, const shared_ptr_fast<monster> &mon )
{
    shared_ptr_fast<monster> &slot = monsters_by_location[pos];
    if( slot == mon ) {
        return;
    }
    shared_ptr_fast<monster> displaced = std::move( slot );
    slot = mon;
    if( mon ) {
        loc_added( *mon, pos );
    }
    if( displaced ) {
        loc_removed( *displaced );
    }
}

void creature_tracker::loc_erase(
    std::unordered_map<tripoint_abs_ms, shared_ptr_fast<monster>>::iterator it )
{
    shared_ptr_fast<monster> removed = it->second;
    monsters_by_location.erase( it );
    if( removed ) {
        loc_removed( *removed );
    }
}

void creature_tracker::loc_clear()
{
    for( const auto &[pos, ptr] : monsters_by_location ) {
        if( ptr ) {
            ptr->tracker_loc.count = 0;
        }
    }
    monsters_by_location.clear();
}

bool creature_tracker::is_present( Creature *creature ) const
{
    if( monster_perf::reference_paths ) {
        return is_present_by_lookup( creature );
    }
    if( const monster *mon = creature->as_monster() ) {
        // Same answer as the lookup below: the entry at the monster's position
        // is the monster exactly when the monster is filed under that key.
        switch( mon->tracker_loc.count ) {
            case 0:
                return false;
            case 1:
                return mon->tracker_loc.key == mon->pos_abs() && !mon->is_dead();
            default:
                return is_present_by_lookup( creature );
        }
    }
    return is_present_by_lookup( creature );
}

bool creature_tracker::is_present_by_lookup( const Creature *creature ) const
{
    if( creature->is_monster() ) {
        if( const auto iter = monsters_by_location.find( creature->pos_abs() );
            iter != monsters_by_location.end() ) {
            if( static_cast<const Creature *>( iter->second.get() ) == creature ) {
                return !iter->second->is_dead();
            }
        }
    } else if( creature->is_avatar() ) {
        return true;
    } else if( creature->is_npc() ) {
        for( const shared_ptr_fast<npc> &cur_npc : active_npc ) {
            if( static_cast<const Creature *>( cur_npc.get() ) == creature ) {
                return !cur_npc->is_dead();
            }
        }
    }
    return false;
}

void creature_tracker::swap_positions( monster &first, monster &second )
{
    if( first.pos_abs() == second.pos_abs() ) {
        return;
    }

    if( first.get_reachable_zone() != second.get_reachable_zone() ) {
        invalidate_reachability_cache();
    }

    // Either of them may be invalid!
    const auto first_iter = monsters_by_location.find( first.pos_abs() );
    const auto second_iter = monsters_by_location.find( second.pos_abs() );
    // implied: first_iter != second_iter

    shared_ptr_fast<monster> first_ptr;
    if( first_iter != monsters_by_location.end() ) {
        first_ptr = first_iter->second;
        loc_erase( first_iter );
    }

    shared_ptr_fast<monster> second_ptr;
    if( second_iter != monsters_by_location.end() ) {
        second_ptr = second_iter->second;
        loc_erase( second_iter );
    }
    // implied: (first_ptr != second_ptr) or (first_ptr == nullptr && second_ptr == nullptr)

    const tripoint_abs_ms temp = second.pos_abs();
    second.spawn( first.pos_abs() );
    first.spawn( temp );

    // If the pointers have been taken out of the list, put them back in.
    if( first_ptr ) {
        loc_set( first.pos_abs(), first_ptr );
    }
    if( second_ptr ) {
        loc_set( second.pos_abs(), second_ptr );
    }
}

bool creature_tracker::kill_marked_for_death()
{
    map &here = get_map();
    // Important: `Creature::die` must not be called after creature objects (NPCs, monsters) have
    // been removed, the dying creature could still have a pointer (the killer) to another creature.
    bool monster_is_dead = false;
    // Copy the list so we can iterate the copy safely *and* add new monsters from within monster::die
    // This happens for example with blob monsters (they split into two smaller monsters).
    const auto copy = monsters_list;
    for( const shared_ptr_fast<monster> &mon_ptr : copy ) {
        cata_assert( mon_ptr );
        monster &critter = *mon_ptr;
        if( !critter.is_dead() ) {
            continue;
        }
        dbg( D_INFO ) << string_format( "cleanup_dead: critter at %s hp:%d %s",
                                        critter.pos_abs().to_string_writable(),
                                        critter.get_hp(), critter.name() );
        critter.die( &here, nullptr );
        monster_is_dead = true;
    }

    return monster_is_dead;
}

void creature_tracker::remove_dead()
{
    // Can't use game::all_monsters() as it would not contain *dead* monsters.
    for( auto iter = monsters_list.begin(); iter != monsters_list.end(); ) {
        monster *const critter = iter->get();
        if( critter->is_dead() ) {
            remove_from_location_map( *critter );
            iter = monsters_list.erase( iter );
        } else {
            ++iter;
        }
    }
    removed_this_turn_.clear();
}

template<typename T>
T *creature_tracker::creature_at( const tripoint_bub_ms &p, bool allow_hallucination )
{
    return creature_at<T>( get_map().get_abs( p ), allow_hallucination );
}

template<typename T>
T *creature_tracker::creature_at( const tripoint_abs_ms &p, bool allow_hallucination )
{
    if( const shared_ptr_fast<monster> mon_ptr = find( p ) ) {
        if( !allow_hallucination && mon_ptr->is_hallucination() ) {
            return nullptr;
        }
        // if we wanted to check for an NPC / player / avatar,
        // there is sometimes a monster AND an NPC/player there at the same time.
        // because the NPC/player etc may be riding that monster.
        // so only return the monster if we were actually looking for a monster.
        // otherwise, keep looking for the rider.
        // creature_at<creature> or creature_at() with no template will still default to returning monster first,
        // which is ok for the occasions where that happens.
        if( !mon_ptr->has_effect( effect_ridden ) || ( std::is_same_v<T, monster> ||
                std::is_same_v<T, Creature> || std::is_same_v<T, const monster> ||
                std::is_same_v<T, const Creature> ) ) {
            return dynamic_cast<T *>( mon_ptr.get() );
        }
    }
    constexpr bool is_npc = std::is_same_v<T, npc> || std::is_same_v<T, const npc>;
    if( !is_npc ) {
        avatar &you = get_avatar();
        if( p == you.pos_abs() ) {
            return dynamic_cast<T *>( &you );
        }
    }
    for( auto &cur_npc : active_npc ) {
        if( cur_npc->pos_abs() == p && !cur_npc->is_dead() ) {
            return dynamic_cast<T *>( cur_npc.get() );
        }
    }
    return nullptr;
}

/** This is lazily evaluated on demand. Each creature in a zone is visited
 * as it flood fills, then the zone number is incremented. At the end all creatures in
 * the same zone will have the same zone number assigned, which can be used to have creatures in
 * different zones ignore each other very cheaply.
 */
void creature_tracker::flood_fill_zone( const Creature &origin )
{
    if( dirty_ ) {
        creatures_by_zone_and_faction_.clear();
        zone_tick_ = zone_tick_ > 0 ? -1 : 1;
        zone_number_ = 1;
        dirty_ = false;
        ++reachability_epoch;
    }

    // This check insures we only flood fill when the target monster has an uninitialized zone,
    // or if it has a zone from last turn.  In other words it only triggers on
    // the first monster in a zone each turn. We can detect this because the sign
    // of the zone numbers changes on every invalidation.
    int old_zone = origin.get_reachable_zone();
    // Compare with zone_tick == old_zone && old_zone != 0
    if( old_zone * zone_tick_ > 0 ) {
        return;
    }

    struct flood_timer {
        std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
        ~flood_timer() {
            ++reachability_floods;
            reachability_flood_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now() - t0 ).count();
        }
    } timer;

    map &here = get_map();

    // The visitor below asks creature_at() about every tile the flood reaches
    // (on a large open map that is 100k+ tiles, each a hash lookup), but
    // creature_at() can only find something where a monster is tracked, where
    // the avatar stands, or where an active NPC stands. Mark those tiles first
    // and skip the lookup everywhere else. Marking a superset is harmless (the
    // lookup then runs as before), and the visitor moves nothing while the
    // flood runs, so the flood visits, finds and orders exactly what it did.
    static std::array<std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>, OVERMAP_LAYERS> occupied;
    for( auto &level : occupied ) {
        for( std::bitset<MAPSIZE_Y> &row : level ) {
            row.reset();
        }
    }
    const auto mark = [&here]( const tripoint_abs_ms & where ) {
        const tripoint_bub_ms p = here.get_bub( where );
        if( p.x() >= 0 && p.x() < MAPSIZE_X && p.y() >= 0 && p.y() < MAPSIZE_Y &&
            p.z() >= -OVERMAP_DEPTH && p.z() <= OVERMAP_HEIGHT ) {
            occupied[p.z() + OVERMAP_DEPTH][p.x()].set( p.y() );
        }
    };
    for( const auto &entry : monsters_by_location ) {
        mark( entry.first );
    }
    mark( get_avatar().pos_abs() );
    for( const shared_ptr_fast<npc> &guy : active_npc ) {
        mark( guy->pos_abs() );
    }

    // Same value as map::is_transparent_wo_fields(), read straight from the
    // level caches instead of through an out-of-line call per tile. Each
    // level is fetched on first use, as before, since fetching allocates a
    // cache that does not exist yet.
    std::array<const level_cache *, OVERMAP_LAYERS> caches{};

    const auto predicate = [&here, &caches]( const tripoint_bub_ms & loc, int direction ) {
        if( direction == 0 ) {
            if( !here.inbounds( loc ) ) {
                return false;
            }
            const level_cache *&cache = caches[loc.z() + OVERMAP_DEPTH];
            if( cache == nullptr ) {
                cache = &here.get_cache_ref( loc.z() );
            }
            return cache->transparent_cache_wo_fields[loc.x()][loc.y()] || here.passable( loc );
        }

        auto check_location_passable_down = [loc, &here]( const maptile & mt, const ter_t & ter ) {
            return ( ( ter.movecost != 0 && mt.get_furn_t().movecost >= 0 ) ||
                     here.is_transparent_wo_fields( loc ) ) &&
                   ( ter.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                     ter.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) );
        };

        if( direction == 1 ) {
            const maptile &up = here.maptile_at( loc );
            const ter_t &up_ter = up.get_ter_t();
            if( up_ter.id.is_null() ) {
                return false;
            }
            if( check_location_passable_down( up, up_ter ) ) {
                return true;
            }
        }
        if( direction == -1 ) {
            const maptile &up = here.maptile_at( loc + tripoint::above );
            const ter_t &up_ter = up.get_ter_t();
            if( up_ter.id.is_null() ) {
                return false;
            }
            const maptile &down = here.maptile_at( loc );
            const ter_t &down_ter = up.get_ter_t();
            if( down_ter.id.is_null() ) {
                return false;
            }
            if( check_location_passable_down( down, down_ter ) ) {
                return true;
            }
        }
        return false;
    };
    // The lowest level L such that every level from L up to OVERMAP_HEIGHT - 1
    // is open sky for the predicate: on every tile of those levels the
    // horizontal check passes and both vertical checks pass. That holds when
    // every tile is see-through (without fields) and its terrain has NO_FLOOR
    // or GOES_DOWN: the horizontal check accepts see-through tiles, the
    // upward check needs the tile's own terrain to have a floor gap (its
    // movement test is satisfied by see-through), and the downward check
    // needs the same of the tile above, which is also on a sky level (the
    // top level is never entered from above; see the caller). Returns
    // OVERMAP_HEIGHT when the top level fails.
    const auto open_sky_bottom = [&here]( const auto & pred ) {
        int bottom = OVERMAP_HEIGHT;
        for( int z = OVERMAP_HEIGHT - 1; z >= -OVERMAP_DEPTH; --z ) {
            const level_cache &cache = here.get_cache_ref( z );
            bool open = true;
            for( int x = 0; x < MAPSIZE_X && open; ++x ) {
                open = cache.transparent_cache_wo_fields[x].all();
            }
            // Cheap reject: a tile with a floor (per an up-to-date floor
            // cache) has no floor gap flag, so it can't be open sky.
            if( open && !cache.floor_cache_dirty ) {
                for( int x = 0; x < MAPSIZE_X && open; ++x ) {
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        if( cache.floor_cache[x][y] ) {
                            open = false;
                            break;
                        }
                    }
                }
            }
            for( int x = 0; x < MAPSIZE_X && open; ++x ) {
                for( int y = 0; y < MAPSIZE_Y; ++y ) {
                    const ter_t &ter = here.maptile_at( tripoint_bub_ms( x, y, z ) ).get_ter_t();
                    if( ter.id.is_null() || !( ter.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                                               ter.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) ) ) {
                        open = false;
                        break;
                    }
                }
            }
            const tripoint_bub_ms first( 0, 0, z );
            if( !open || !pred( first, 0 ) || !pred( first, 1 ) ||
                ( z < OVERMAP_HEIGHT - 1 && !pred( first, -1 ) ) ) {
                break;
            }
            bottom = z;
        }
        return bottom;
    };
    const auto visitor = [this]( const tripoint_bub_ms & loc ) {
        if( !occupied[loc.z() + OVERMAP_DEPTH][loc.x()][loc.y()] ) {
            return;
        }
        if( Creature *creature = this->creature_at<Creature>( loc, true ) ) {
            if( shared_ptr_fast<Creature> ptr = g->shared_from( *creature ) ) {
                const int n = zone_number_ * zone_tick_;
                creatures_by_zone_and_faction_[n][creature->get_monster_faction()].emplace_back( std::move( ptr ) );
                creature->set_reachable_zone( n );
            }
        }
    };

    // every tile the fill can ask about is inbounds on the reality bubble;
    // anywhere else, the original per-tile calls
    const bool fast_ok = reachability_fast_predicate &&
                         here.inbounds( tripoint_bub_ms( MAPSIZE_X - 1, MAPSIZE_Y - 1, OVERMAP_HEIGHT ) ) &&
                         here.inbounds( tripoint_bub_ms( 0, 0, -OVERMAP_DEPTH ) );
    fast_flood_predicate fast( here );
    // REACHABILITY_PARALLEL: once a flood has asked the tile test many times
    // (a big zone), answer it for every tile of every level at once on the
    // worker pool and read the answers from bit masks from then on. The test
    // only reads the map, nothing changes while the flood runs, and the flood
    // itself is unchanged, so it visits the same tiles in the same order.
    // Tiles with a vehicle part are answered on this thread (vehicle code is
    // not audited for thread safety). Level caches are fetched on this
    // thread first (fetching allocates a missing one; build_map_cache has
    // allocated all of them in any running game).
    using level_mask = std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X>;
    struct flood_masks {
        bool on = false;
        bool unavailable = false;
        int64_t calls = 0;
        std::array<bool, OVERMAP_LAYERS> level_ready{};
        // [direction + 1][level]
        std::array<level_mask, OVERMAP_LAYERS> dir[3];
        std::array<level_mask, OVERMAP_LAYERS> deferred;
    };
    static flood_masks masks;
    masks.on = false;
    masks.unavailable = !reachability_parallel;
    masks.calls = 0;
    masks.level_ready.fill( false );
    static const int64_t switch_after = [] {
        const char *v = std::getenv( "CATA_REACH_PARALLEL_MIN" );
        return v != nullptr ? static_cast<int64_t>( std::atoll( v ) ) : static_cast<int64_t>( 8000 );
    }();
    const auto dir_ok = []( int z, int direction ) {
        // Levels the flood can ask about in each direction (see
        // flood_fill_visit_10_connected: vertical spans only go to levels
        // below OVERMAP_HEIGHT).
        return direction == 0 || ( ( direction == 1 || direction == -1 ) && z < OVERMAP_HEIGHT );
    };
    // Answers for one whole level, built when the flood first asks about it.
    // Same values as predicate() above, computed column by column from the
    // level caches and per-type flag tables (one maptile lookup per tile and
    // per tile above) instead of one call per tile and direction:
    //   0: see-through without fields, or passable(); terrain that costs
    //      nothing to cross is never passable, so passable() is only asked
    //      about opaque tiles whose terrain can be crossed (a tile with a
    //      vehicle part is left to this thread, see below);
    //  +1: the tile's terrain is not null, has a floor gap, and (terrain
    //      crossable and furniture not blocking, or see-through);
    //  -1: the same with the terrain of the tile above and this tile's
    //      furniture and transparency (as predicate() reads them).
    // reachability_parallel_verify compares every bit with predicate().
    static std::vector<uint8_t> ter_bits;
    static std::vector<uint8_t> furn_ok;
    constexpr uint8_t TB_NULL = 1;
    constexpr uint8_t TB_GAP = 2;
    constexpr uint8_t TB_MOVE = 4;
    const auto build_level = [&]( int zi ) {
        const auto t0 = std::chrono::steady_clock::now();
        const int z = zi - OVERMAP_DEPTH;
        const level_cache &lc = *caches[zi];
        const bool any_veh = lc.get_veh_in_active_range();
        const bool has_above = z < OVERMAP_HEIGHT;
        constexpr int cols = 8;
        parallel_neutral::parallel_for( ( MAPSIZE_X + cols - 1 ) / cols, [&]( size_t chunk ) {
            for( int x = static_cast<int>( chunk ) * cols; x < std::min<int>( MAPSIZE_X,
                    static_cast<int>( chunk + 1 ) * cols ); ++x ) {
                // built locally and stored once: neighbouring columns share
                // cache lines and belong to other threads
                std::bitset<MAPSIZE_Y> out[3];
                std::bitset<MAPSIZE_Y> later;
                const std::bitset<MAPSIZE_Y> &see = lc.transparent_cache_wo_fields[x];
                for( int y = 0; y < MAPSIZE_Y; ++y ) {
                    const tripoint_bub_ms p( x, y, z );
                    const const_maptile here_tile = std::as_const( here ).maptile_at( p );
                    const uint8_t tb = ter_bits[here_tile.get_ter().to_i()];
                    const bool fok = furn_ok[here_tile.get_furn().to_i()];
                    const bool clear = see[y];
                    if( clear ) {
                        out[1].set( y );
                    } else if( tb & TB_MOVE ) {
                        if( any_veh && lc.get_veh_exists_at( p ) ) {
                            later.set( y );
                        } else if( here.passable( p ) ) {
                            out[1].set( y );
                        }
                    }
                    if( has_above ) {
                        if( !( tb & TB_NULL ) && ( tb & TB_GAP ) && ( ( ( tb & TB_MOVE ) && fok ) || clear ) ) {
                            out[2].set( y );
                        }
                        const uint8_t ab = ter_bits[std::as_const( here ).maptile_at( p + tripoint::above ).get_ter().to_i()];
                        if( !( ab & TB_NULL ) && ( ab & TB_GAP ) && ( ( ( ab & TB_MOVE ) && fok ) || clear ) ) {
                            out[0].set( y );
                        }
                    }
                }
                for( int d = 0; d < 3; ++d ) {
                    masks.dir[d][zi][x] = out[d];
                }
                masks.deferred[zi][x] = later;
            }
        } );
        // opaque tiles with a vehicle part: passable() on this thread
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            if( masks.deferred[zi][x].none() ) {
                continue;
            }
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                if( masks.deferred[zi][x][y] ) {
                    masks.dir[1][zi][x][y] = predicate( tripoint_bub_ms( x, y, z ), 0 );
                }
            }
        }
        if( reachability_parallel_verify ) {
            for( int x = 0; x < MAPSIZE_X; ++x ) {
                for( int y = 0; y < MAPSIZE_Y; ++y ) {
                    const tripoint_bub_ms p( x, y, z );
                    for( int d = 0; d < 3; ++d ) {
                        if( dir_ok( z, d - 1 ) &&
                            static_cast<bool>( masks.dir[d][zi][x][y] ) != predicate( p, d - 1 ) ) {
                            ++reachability_stats.verify_mismatches;
                        }
                    }
                }
            }
        }
        masks.level_ready[zi] = true;
        reachability_stats.mask_ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now() - t0 ).count();
    };
    const auto switch_on = [&]() {
        // Fetched here, on this thread, so the workers only read them. Every
        // build_map_cache() allocates all levels, so in a game none is new.
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            caches[z + OVERMAP_DEPTH] = &here.get_cache_ref( z );
        }
        if( ter_bits.size() != ter_t::count() ) {
            ter_bits.assign( ter_t::count(), 0 );
            for( size_t i = 0; i < ter_bits.size(); ++i ) {
                const ter_t &t = ter_id( static_cast<int>( i ) ).obj();
                ter_bits[i] = ( t.id.is_null() ? TB_NULL : 0 ) |
                              ( t.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                                t.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) ? TB_GAP : 0 ) |
                              ( t.movecost != 0 ? TB_MOVE : 0 );
            }
        }
        if( furn_ok.size() != furn_t::count() ) {
            furn_ok.assign( furn_t::count(), 0 );
            for( size_t i = 0; i < furn_ok.size(); ++i ) {
                furn_ok[i] = furn_id( static_cast<int>( i ) ).obj().movecost >= 0;
            }
        }
        masks.on = true;
        ++reachability_stats.parallel_switches;
    };
    const auto flood_predicate = [&]( const tripoint_bub_ms & loc, int direction ) {
        if( !masks.on && !masks.unavailable &&
            ( reachability_parallel_force || ++masks.calls > switch_after ) ) {
            switch_on();
        }
        if( masks.on && dir_ok( loc.z(), direction ) ) {
            const int zi = loc.z() + OVERMAP_DEPTH;
            if( !masks.level_ready[zi] ) {
                build_level( zi );
            }
            return static_cast<bool>( masks.dir[direction + 1][zi][loc.x()][loc.y()] );
        }
        return fast_ok ? fast( loc, direction ) : predicate( loc, direction );
    };
    const auto flood_t0 = std::chrono::steady_clock::now();

    const auto run_flood = [&]( auto pred ) {
        int sky_bottom = OVERMAP_HEIGHT;
        if( reachability_sky_shortcut && origin.posz() < OVERMAP_HEIGHT ) {
            if( !sky_memo.valid || sky_memo.epoch != reachability_epoch || sky_memo.where != &here ||
                sky_memo.origin != here.get_abs_sub() ) {
                sky_memo.bottom = open_sky_bottom( pred );
                sky_memo.valid = true;
                sky_memo.epoch = reachability_epoch;
                sky_memo.where = &here;
                sky_memo.origin = here.get_abs_sub();
            }
            sky_bottom = sky_memo.bottom;
        }
        if( sky_bottom > OVERMAP_HEIGHT - 1 ) {
            ff::flood_fill_visit_10_connected( origin.pos_bub(), pred, visitor );
        } else {
            ++reachability_sky_shortcut_floods;
            flood_fill_10_connected_open_sky( origin.pos_bub(), pred, visitor, sky_bottom,
            [&]() {
                // Every tile of the sky levels is visited; only occupied ones matter.
                for( int z = sky_bottom; z <= OVERMAP_HEIGHT - 1; ++z ) {
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        for( int x = 0; x < MAPSIZE_X; ++x ) {
                            if( occupied[z + OVERMAP_DEPTH][x][y] ) {
                                visitor( tripoint_bub_ms( x, y, z ) );
                            }
                        }
                    }
                }
            } );
        }
    };
    if( reachability_parallel ) {
        run_flood( std::ref( flood_predicate ) );
    } else if( fast_ok ) {
        run_flood( std::ref( fast ) );
    } else {
        run_flood( predicate );
    }
    ++reachability_stats.floods;
    reachability_stats.ns += std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::steady_clock::now() - flood_t0 ).count();
    if( zone_number_ == std::numeric_limits<int>::max() ) {
        zone_number_ = 1;
    } else {
        zone_number_++;
    }
}

template<typename T>
const T *creature_tracker::creature_at( const tripoint_bub_ms &p, bool allow_hallucination ) const
{
    return creature_at<T>( get_map().get_abs( p ), allow_hallucination );
}

template<typename T>
const T *creature_tracker::creature_at( const tripoint_abs_ms &p, bool allow_hallucination ) const
{
    return const_cast<creature_tracker *>( this )->creature_at<T>( p, allow_hallucination );
}

template const monster *creature_tracker::creature_at<monster>( const tripoint_bub_ms &,
        bool ) const;
template const monster *creature_tracker::creature_at<monster>( const tripoint_abs_ms &,
        bool ) const;
template monster *creature_tracker::creature_at<monster>( const tripoint_bub_ms &, bool );
template monster *creature_tracker::creature_at<monster>( const tripoint_abs_ms &, bool );
template const npc *creature_tracker::creature_at<npc>( const tripoint_bub_ms &, bool ) const;
template const npc *creature_tracker::creature_at<npc>( const tripoint_abs_ms &, bool ) const;
template npc *creature_tracker::creature_at<npc>( const tripoint_bub_ms &, bool );
template npc *creature_tracker::creature_at<npc>( const tripoint_abs_ms &, bool );
template const avatar *creature_tracker::creature_at<avatar>( const tripoint_bub_ms &, bool ) const;
template const avatar *creature_tracker::creature_at<avatar>( const tripoint_abs_ms &, bool ) const;
template avatar *creature_tracker::creature_at<avatar>( const tripoint_bub_ms &, bool );
template avatar *creature_tracker::creature_at<avatar>( const tripoint_abs_ms &, bool );
template const Character *creature_tracker::creature_at<Character>( const tripoint_bub_ms &,
        bool ) const;
template const Character *creature_tracker::creature_at<Character>( const tripoint_abs_ms &,
        bool ) const;
template Character *creature_tracker::creature_at<Character>( const tripoint_bub_ms &, bool );
template Character *creature_tracker::creature_at<Character>( const tripoint_abs_ms &, bool );
template const Creature *creature_tracker::creature_at<Creature>( const tripoint_bub_ms &,
        bool ) const;
template const Creature *creature_tracker::creature_at<Creature>( const tripoint_abs_ms &,
        bool ) const;
template Creature *creature_tracker::creature_at<Creature>( const tripoint_bub_ms &, bool );
template Creature *creature_tracker::creature_at<Creature>( const tripoint_abs_ms &, bool );
