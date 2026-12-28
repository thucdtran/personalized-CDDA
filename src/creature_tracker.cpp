#include "creature_tracker.h"

#include <algorithm>
#include <array>
#include <bitset>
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
#include "map_scale_constants.h"
#include "mapdata.h"
#include "maptile_fwd.h"
#include "mongroup.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "point.h"
#include "string_formatter.h"
#include "submap.h"  // IWYU pragma: keep
#include "type_id.h"

class Character;

static const efftype_id effect_ridden( "ridden" );

#define dbg(x) DebugLog((x),D_GAME) << __FILE__ << ":" << __LINE__ << ": "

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

monster *creature_tracker::living_monster_at( const tripoint_abs_ms &p ) const
{
    monster *const there = monsters_by_location.get( p );
    return there == nullptr || there->is_dead() ? nullptr : there;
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
    monsters_by_location.set( critter.pos_abs(), critter_ptr );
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
        monsters_by_location.erase( old_pos );
        monsters_by_location.set( new_pos, *iter );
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
        monsters_by_location.erase( pos_iter );
        return;
    }

    // When it's not in the map at its current location, it might still be there under,
    // another location, so look for it.
    const auto iter = std::find_if( monsters_by_location.begin(), monsters_by_location.end(),
    [&]( const decltype( monsters_by_location )::value_type & v ) {
        return v.second.get() == &critter;
    } );
    if( iter != monsters_by_location.end() ) {
        monsters_by_location.erase( iter );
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
    monsters_by_location.clear();
    removed_this_turn_.clear();
    creatures_by_zone_and_faction_.clear();
    invalidate_reachability_cache();
}

void creature_tracker::rebuild_cache()
{
    monsters_by_location.clear();
    for( const shared_ptr_fast<monster> &mon_ptr : monsters_list ) {
        monsters_by_location.set( mon_ptr->pos_abs(), mon_ptr );
    }
}

bool creature_tracker::is_present( Creature *creature ) const
{
    if( creature->is_monster() ) {
        const monster *const there = monsters_by_location.get( creature->pos_abs() );
        return static_cast<const Creature *>( there ) == creature && !there->is_dead();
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
        monsters_by_location.erase( first_iter );
    }

    shared_ptr_fast<monster> second_ptr;
    if( second_iter != monsters_by_location.end() ) {
        second_ptr = second_iter->second;
        monsters_by_location.erase( second_iter );
    }
    // implied: (first_ptr != second_ptr) or (first_ptr == nullptr && second_ptr == nullptr)

    const tripoint_abs_ms temp = second.pos_abs();
    second.spawn( first.pos_abs() );
    first.spawn( temp );

    // If the pointers have been taken out of the list, put them back in.
    if( first_ptr ) {
        monsters_by_location.set( first.pos_abs(), first_ptr );
    }
    if( second_ptr ) {
        monsters_by_location.set( second.pos_abs(), second_ptr );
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
    if( monster *const mon_ptr = living_monster_at( p ) ) {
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
            return dynamic_cast<T *>( mon_ptr );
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

namespace
{

/**
 * What the reachability fill asks about tiles, for flood_fill_visit_10_connected_rows.
 * The fill covers most of the reality bubble, open sky included, so the answers are
 * worked out for a row of submaps at a time.  Only lives for one fill, during which
 * the map does not change.
 */
class reachability_rows
{
    public:
        reachability_rows( map &here,
                           std::function<const submap *( const tripoint_rel_sm & )> submap_at )
            : here( here ), submap_at( std::move( submap_at ) ),
              levels( OVERMAP_LAYERS ), occupied( OVERMAP_LAYERS ) {
        }

        void occupy( const tripoint_bub_ms &p ) {
            if( here.inbounds( p ) ) {
                occupied[p.z() + OVERMAP_DEPTH][p.y()].set( p.x() );
            }
        }

        // the tiles that can be part of a zone
        const ff::tile_row &open( const int y, const int z ) {
            return read_tiles( y, z ).open[y % SEEY];
        }

        // the tiles into which a zone continues from the level below (dz 1) or above (dz -1)
        ff::tile_row enterable( const int y, const int z, const int dz ) {
            // the level whose terrain has to be open for the two to connect
            const int upper_z = dz == 1 ? z : z + 1;
            if( upper_z > OVERMAP_HEIGHT ) {
                return {};
            }
            const ff::tile_row &opens_down = read_openings( y, upper_z ).rows[y % SEEY];
            const ff::tile_row &transparent = read_tiles( y, z ).transparent[y % SEEY];
            ff::tile_row ret = opens_down & transparent;
            const ff::tile_row opaque = opens_down & ~transparent;
            for( int x = opaque.next( 0 ); x < MAPSIZE_X; x = opaque.next( x + 1 ) ) {
                if( here.maptile_at( tripoint_bub_ms( x, y, upper_z ) ).get_ter_t().movecost != 0 &&
                    here.maptile_at( tripoint_bub_ms( x, y, z ) ).get_furn_t().movecost >= 0 ) {
                    ret.set( x );
                }
            }
            return ret;
        }

        // most tiles are empty: only those with a creature need a visit
        const ff::tile_row &of_interest( const int y, const int z ) const {
            return occupied[z + OVERMAP_DEPTH][y];
        }

    private:
        struct tiles {
            bool known = false;
            std::array<ff::tile_row, SEEY> transparent;
            std::array<ff::tile_row, SEEY> open;
        };
        struct openings {
            bool known = false;
            std::array<ff::tile_row, SEEY> rows;
        };
        struct level {
            std::array<tiles, MAPSIZE> tiles_at;
            std::array<openings, MAPSIZE> openings_at;
        };

        const tiles &read_tiles( const int y, const int z ) {
            tiles &ret = levels[z + OVERMAP_DEPTH].tiles_at[y / SEEY];
            if( ret.known ) {
                return ret;
            }
            ret.known = true;
            const int first_y = y / SEEY * SEEY;
            const auto &transparent = here.get_cache_ref( z ).transparent_cache_wo_fields;
            const std::bitset<MAPSIZE_Y> column_of_submap( ( 1ULL << SEEY ) - 1 );
            for( int x = 0; x < MAPSIZE_X; ++x ) {
                const unsigned long long column =
                    ( ( transparent[x] >> first_y ) & column_of_submap ).to_ullong();
                for( int dy = 0; dy < SEEY; ++dy ) {
                    if( ( column >> dy ) & 1 ) {
                        ret.transparent[dy].set( x );
                    }
                }
            }
            for( int dy = 0; dy < SEEY; ++dy ) {
                ret.open[dy] = ret.transparent[dy];
                const ff::tile_row opaque = ~ret.transparent[dy];
                for( int x = opaque.next( 0 ); x < MAPSIZE_X; x = opaque.next( x + 1 ) ) {
                    if( here.passable( tripoint_bub_ms( x, first_y + dy, z ) ) ) {
                        ret.open[dy].set( x );
                    }
                }
            }
            return ret;
        }

        static bool opens_down( const ter_t &ter ) {
            return !ter.id.is_null() && ( ter.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                                          ter.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) );
        }

        const openings &read_openings( const int y, const int z ) {
            openings &ret = levels[z + OVERMAP_DEPTH].openings_at[y / SEEY];
            if( ret.known ) {
                return ret;
            }
            ret.known = true;
            for( int sm_x = 0; sm_x < MAPSIZE; ++sm_x ) {
                const submap *const from = submap_at( tripoint_rel_sm( sm_x, y / SEEY, z ) );
                if( from == nullptr ) {
                    continue;
                }
                const int first_x = sm_x * SEEX;
                if( from->is_uniform() ) {
                    if( opens_down( from->get_ter( point_sm_ms::zero ).obj() ) ) {
                        for( ff::tile_row &row : ret.rows ) {
                            row |= ff::tile_row::range( first_x, first_x + SEEX - 1 );
                        }
                    }
                    continue;
                }
                for( int dx = 0; dx < SEEX; ++dx ) {
                    for( int dy = 0; dy < SEEY; ++dy ) {
                        if( opens_down( from->get_ter( point_sm_ms( dx, dy ) ).obj() ) ) {
                            ret.rows[dy].set( first_x + dx );
                        }
                    }
                }
            }
            return ret;
        }

        map &here;
        std::function<const submap *( const tripoint_rel_sm & )> submap_at;
        std::vector<level> levels;
        std::vector<std::array<ff::tile_row, MAPSIZE_Y>> occupied;
};

} // namespace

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

    map &here = get_map();
    reachability_rows rows( here, [&here]( const tripoint_rel_sm & p ) {
        return here.get_submap_at_grid( p );
    } );
    for( const monster_location_map::value_type &v : monsters_by_location ) {
        rows.occupy( here.get_bub( v.first ) );
    }
    rows.occupy( get_avatar().pos_bub( here ) );
    for( const shared_ptr_fast<npc> &guy : active_npc ) {
        rows.occupy( guy->pos_bub( here ) );
    }

    ff::flood_fill_visit_10_connected_rows( origin.pos_bub(), rows,
    [this]( const tripoint_bub_ms & loc ) {
        if( Creature *creature = this->creature_at<Creature>( loc, true ) ) {
            if( shared_ptr_fast<Creature> ptr = g->shared_from( *creature ) ) {
                const int n = zone_number_ * zone_tick_;
                creatures_by_zone_and_faction_[n][creature->get_monster_faction()].emplace_back( std::move( ptr ) );
                creature->set_reachable_zone( n );
            }
        }
    } );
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
