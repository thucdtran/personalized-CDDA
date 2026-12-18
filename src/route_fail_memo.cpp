#include "route_fail_memo.h"

#include <cstdlib>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>

#include "cache_verify.h"
#include "creature.h"
#include "game.h"
#include "level_cache.h"
#include "map.h"
#include "memory_fast.h"
#include "monster.h"
#include "monster_perf.h"
#include "mtype.h"
#include "pathfinding.h"
#include "string_formatter.h"


namespace
{
bool env_default()
{
    const char *v = std::getenv( "CATA_ROUTE_FAIL_MEMO" );
    if( v == nullptr || *v == '\0' ) {
        return route_fail_memo::default_enabled;
    }
    return *v != '0';
}
} // namespace

bool route_fail_memo::enabled = env_default();
std::uint64_t route_fail_memo::pf_cache_writes[OVERMAP_LAYERS] = {};
std::uint64_t route_fail_memo::outside_cache_writes[OVERMAP_LAYERS] = {};
route_fail_memo::search_trace *route_fail_memo::active = nullptr;

namespace
{
constexpr size_t words = ( static_cast<size_t>( MAPSIZE_X ) * MAPSIZE_Y + 63 ) / 64;

// What the monster brings to its avoid test and its search: its type (flags,
// size, bash skill, pathfinding settings, blocking field lists) and the state
// that changes without a type change.
struct monster_state {
    const mtype *type = nullptr;
    creature_size size = creature_size::medium;
    bool flies = false;
    bool digging = false;
    // fields matter (some loaded field type can block a monster type or be
    // impassable), and the monster's immunity to each impassable type
    bool fields_matter = false;
    std::vector<bool> immune;

    bool operator==( const monster_state &o ) const {
        return type == o.type && size == o.size && flies == o.flies && digging == o.digging &&
               fields_matter == o.fields_matter && immune == o.immune;
    }
};

monster_state state_of( const monster &mon )
{
    monster_state s;
    s.type = mon.type;
    s.size = mon.get_size();
    s.flies = mon.flies();
    s.digging = mon.digging();
    s.fields_matter = monster_perf::route_field_immunity( mon, s.immune );
    return s;
}

// Everything else a search on one level reads, as of a moment.
struct map_state {
    const map *where = nullptr;
    tripoint_abs_sm origin;
    std::uint64_t geometry = 0;
    std::uint64_t fields = 0;
    std::uint64_t pf_writes = 0;
    std::uint64_t outside_writes = 0;

    bool operator==( const map_state &o ) const {
        return where == o.where && origin == o.origin && geometry == o.geometry &&
               fields == o.fields && pf_writes == o.pf_writes && outside_writes == o.outside_writes;
    }
};

map_state state_of( const map &here, int z, bool fields_matter )
{
    const level_cache &ch = here.get_cache_ref( z );
    map_state s;
    s.where = &here;
    s.origin = here.get_abs_sub();
    s.geometry = ch.geometry_revision;
    s.fields = fields_matter ? ch.field_revision : 0;
    s.pf_writes = route_fail_memo::pf_cache_writes[z + OVERMAP_DEPTH];
    s.outside_writes = route_fail_memo::outside_cache_writes[z + OVERMAP_DEPTH];
    return s;
}

// The search reads vehicles (veh_at, vehicle floors, passability, bashing
// and doors of vehicle parts) only through the level's vehicle cache; with no
// vehicle tile in the box or next to it, it reads "no vehicle" everywhere.
bool vehicle_near( const map &here, int z, const tripoint_bub_ms &box_min,
                   const tripoint_bub_ms &box_max )
{
    const level_cache &ch = here.get_cache_ref( z );
    if( !ch.get_veh_in_active_range() ) {
        return false;
    }
    const int x0 = std::max( 0, box_min.x() - 1 );
    const int x1 = std::min( MAPSIZE_X - 1, box_max.x() );
    const int y0 = std::max( 0, box_min.y() - 1 );
    const int y1 = std::min( MAPSIZE_Y - 1, box_max.y() );
    for( int x = x0; x <= x1; ++x ) {
        for( int y = y0; y <= y1; ++y ) {
            if( ch.get_veh_exists_at( tripoint_bub_ms( x, y, z ) ) ) {
                return true;
            }
        }
    }
    return false;
}

// The search reads the outside cache (doors that open only from inside); it
// must be built, not waiting for a rebuild that would change it.
bool lazy_caches_clean( const map &here, int z )
{
    return !here.get_cache_ref( z ).outside_cache_dirty;
}

struct entry {
    weak_ptr_fast<monster> who;
    tripoint_bub_ms to;
    int radius = 0;
    tripoint_bub_ms box_min;
    tripoint_bub_ms box_max;
    monster_state mon;
    map_state where;
    std::vector<std::uint64_t> expanded;
};

std::unordered_map<const monster *, entry> &memo()
{
    static std::unordered_map<const monster *, entry> m;
    return m;
}

long hit_count = 0;
long store_count = 0;
// lookups that found an entry it couldn't use, by reason; and searches that
// weren't remembered, by reason (summary())
std::map<std::string, long> &miss_counts()
{
    static std::map<std::string, long> m;
    return m;
}
void count_miss( const char *why )
{
    ++miss_counts()[why];
}

bool bit_at( const std::vector<std::uint64_t> &bits, int x, int y )
{
    const int i = x * MAPSIZE_Y + y;
    return ( bits[static_cast<size_t>( i ) >> 6] >> ( i & 63 ) ) & 1;
}

// A search that avoided tiles for creatures near the monster explored a graph
// with those tiles taken out. It proves nothing about a later search (the
// creatures will have moved) unless putting them back can't lead anywhere new:
// every neighbour of such a tile, inside the box, was expanded, blocked for
// this monster, or itself avoided for a creature; and none of them leads to
// another level (ledges and pits, which the search would climb down).
bool creature_tiles_closed( const map &here, const route_fail_memo::search_trace &t )
{
    const pathfinding_cache &pf = here.get_pathfinding_cache_ref( t.from.z() );
    for( size_t w = 0; w < t.creature.size(); ++w ) {
        std::uint64_t bits = t.creature[w];
        while( bits != 0 ) {
            const int b = __builtin_ctzll( bits );
            bits &= bits - 1;
            const int i = static_cast<int>( w * 64 ) + b;
            const int x = i / MAPSIZE_Y;
            const int y = i % MAPSIZE_Y;
            if( pf.special[x][y] & ( PathfindingFlag::Air | PathfindingFlag::DangerousTrap ) ) {
                return false;
            }
            for( int dx = -1; dx <= 1; ++dx ) {
                for( int dy = -1; dy <= 1; ++dy ) {
                    const int nx = x + dx;
                    const int ny = y + dy;
                    if( ( dx == 0 && dy == 0 ) || nx < t.box_min.x() || nx >= t.box_max.x() ||
                        ny < t.box_min.y() || ny >= t.box_max.y() ) {
                        // route() never enters a tile outside its box
                        continue;
                    }
                    if( !bit_at( t.expanded, nx, ny ) && !bit_at( t.blocked, nx, ny ) &&
                        !bit_at( t.creature, nx, ny ) ) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

bool expanded_at( const std::vector<std::uint64_t> &bits, const tripoint_bub_ms &p )
{
    if( p.x() < 0 || p.x() >= MAPSIZE_X || p.y() < 0 || p.y() >= MAPSIZE_Y ) {
        return false;
    }
    const int i = p.x() * MAPSIZE_Y + p.y();
    return ( bits[static_cast<size_t>( i ) >> 6] >> ( i & 63 ) ) & 1;
}

// Why a remembered failure no longer proves anything, or nullptr when it
// does: the new search can only reach tiles the old one expanded.
const char *stale_reason( const map &here, const entry &e, const route_fail_memo::search_trace &t )
{
    const shared_ptr_fast<monster> who = e.who.lock();
    if( who.get() != t.who ) {
        return "monster";
    }
    if( e.to != t.to || e.radius != t.radius || t.from.z() != t.to.z() ||
        e.box_min.z() != t.box_min.z() || e.box_max.z() != t.box_max.z() ) {
        return "target";
    }
    // the new box inside the old one: every tile the new search may enter the
    // old one could enter too
    if( t.box_min.x() < e.box_min.x() || t.box_min.y() < e.box_min.y() ||
        t.box_max.x() > e.box_max.x() || t.box_max.y() > e.box_max.y() ) {
        return "box";
    }
    if( !expanded_at( e.expanded, t.from ) ) {
        return "start";
    }
    const monster_state ms = state_of( *t.who );
    if( !( ms == e.mon ) ) {
        return "monster state";
    }
    const map_state now = state_of( here, t.from.z(), ms.fields_matter );
    if( !( now == e.where ) ) {
        return now.where != e.where.where || now.origin != e.where.origin ? "map: moved" :
               now.geometry != e.where.geometry ? "map: terrain" :
               now.fields != e.where.fields ? "map: fields" :
               now.pf_writes != e.where.pf_writes ? "map: pathfinding cache" : "map: outside cache";
    }
    if( !lazy_caches_clean( here, t.from.z() ) ) {
        return "outside cache";
    }
    if( vehicle_near( here, t.from.z(), t.box_min, t.box_max ) ) {
        return "vehicle";
    }
    return nullptr;
}
} // namespace

void route_fail_memo::search_trace::begin( const monster &mon, const tripoint_bub_ms &start )
{
    who = &mon;
    from = start;
    expanded.assign( words, 0 );
    blocked.assign( words, 0 );
    creature.assign( words, 0 );
}

void route_fail_memo::clear()
{
    memo().clear();
}

void route_fail_memo::set_enabled( bool on )
{
    enabled = on;
    clear();
}

bool route_fail_memo::eligible( const monster &mon )
{
    // SUNDEATH: sunlight. One-dimensional and AQUATIC: whether the monster
    // itself stands on a vehicle.
    return !mon.has_flag( mon_flag_SUNDEATH ) &&
           !mon.has_flag( mon_flag_ONE_DIMENSIONAL_X ) && !mon.has_flag( mon_flag_ONE_DIMENSIONAL_Y ) &&
           !mon.has_flag( mon_flag_ONE_DIMENSIONAL_Z ) && !mon.has_flag( mon_flag_AQUATIC );
}

bool route_fail_memo::before_search( const map &here, search_trace &trace,
                                     const tripoint_bub_ms &from, const tripoint_bub_ms &to, int radius,
                                     const tripoint_bub_ms &box_min, const tripoint_bub_ms &box_max )
{
    if( trace.from != from ) {
        // not the search begin() was told about
        trace.who = nullptr;
    }
    trace.to = to;
    trace.radius = radius;
    trace.box_min = box_min;
    trace.box_max = box_max;

    if( trace.who == nullptr || from.z() != to.z() || &here != &reality_bubble() ) {
        return false;
    }
    std::unordered_map<const monster *, entry> &m = memo();
    const auto it = m.find( trace.who );
    if( it == m.end() ) {
        count_miss( "lookup: none" );
        return false;
    }
    if( const char *why = stale_reason( here, it->second, trace ) ) {
        count_miss( why );
        return false;
    }
    if( cache_verify::on() ) {
        // search anyway; after_search() checks it found nothing
        trace.predicted_empty = true;
        return false;
    }
    ++hit_count;
    trace.skipped = true;
    return true;
}

void route_fail_memo::after_search( const map &here, search_trace &trace, bool found )
{
    if( trace.predicted_empty ) {
        cache_verify::checked();
        if( found ) {
            cache_verify::mismatch( "monster failed-route memo", "route found",
                                    string_format( "%s from %s to %s (radius %d): the memo said no route, the search found one",
                                            trace.who->type->id.str(), trace.from.to_string(), trace.to.to_string(),
                                            trace.radius ) );
        }
    }
    if( trace.skipped || trace.who == nullptr ) {
        return;
    }
    std::unordered_map<const monster *, entry> &m = memo();
    const int z = trace.from.z();
    const char *why = found ? "store: route found" : &here != &reality_bubble() ? "store: map" :
                      !trace.searched ? "store: no search" : !trace.exhausted ? "store: max_length" :
                      trace.other_level ? "store: other level" : trace.from.z() != trace.to.z() ? "store: z" :
                      !lazy_caches_clean( here, z ) ? "store: outside cache" :
                      vehicle_near( here, z, trace.box_min, trace.box_max ) ? "store: vehicle" :
                      !creature_tiles_closed( here, trace ) ? "store: creature tiles open" : nullptr;
    if( why != nullptr ) {
        count_miss( why );
        // nothing to remember; a route found or a search cut short leaves the
        // last complete failure in place, still checked before every use
        return;
    }
    const shared_ptr_fast<monster> who = g->shared_from( *trace.who );
    if( !who ) {
        return;
    }
    if( m.size() > 4096 ) {
        for( auto it = m.begin(); it != m.end(); ) {
            it = it->second.who.expired() ? m.erase( it ) : std::next( it );
        }
    }
    entry &e = m[trace.who];
    e.who = who;
    e.to = trace.to;
    e.radius = trace.radius;
    e.box_min = trace.box_min;
    e.box_max = trace.box_max;
    e.mon = state_of( *trace.who );
    e.where = state_of( here, z, e.mon.fields_matter );
    e.expanded = std::move( trace.expanded );
    ++store_count;
}

long route_fail_memo::hits()
{
    return hit_count;
}

long route_fail_memo::stored()
{
    return store_count;
}

void route_fail_memo::reset_counts()
{
    hit_count = 0;
    store_count = 0;
    miss_counts().clear();
}

std::string route_fail_memo::summary()
{
    std::string out = string_format( "%ld hits, %ld stored", hit_count, store_count );
    for( const std::pair<const std::string, long> &m : miss_counts() ) {
        out += string_format( "; %s %ld", m.first, m.second );
    }
    return out;
}
