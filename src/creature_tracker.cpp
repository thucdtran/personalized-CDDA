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
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "cata_assert.h"
#include "debug.h"
#include "flood_fill.h"
#include "field.h"
#include "flood_fill_rows.h"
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
// Batch E (tools/perf/MONMOVE_E.md, flood_fill_rows.h): the flood runs a
// word at a time over tile-test rows kept across floods (reach_rows_cache).
// Same visits in the same order. EXPERIMENTAL, off by default on this branch:
// CATA_REACHABILITY_ROWS=1 (or the debug menu) turns it on.
bool reachability_rows = []() {
    const char *v = std::getenv( "CATA_REACHABILITY_ROWS" );
    return v == nullptr || *v == '\0' ? reachability_rows_default : *v != '0';
}();
void set_reachability_rows( bool on );
// Floods that took the row path (for tests).
int reachability_rows_floods = 0;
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

        static uint8_t ter_bits_of( size_t i ) {
            const ter_t &t = ter_id( static_cast<int>( i ) ).obj();
            return ( t.id.is_null() ? ter_null : 0 ) | ( t.movecost != 0 ? ter_moves : 0 ) |
                   ( t.has_flag( ter_furn_flag::TFLAG_NO_FLOOR ) ||
                     t.has_flag( ter_furn_flag::TFLAG_GOES_DOWN ) ? ter_gap : 0 );
        }
        static uint8_t furn_moves_of( size_t i ) {
            return furn_id( static_cast<int>( i ) ).obj().movecost >= 0;
        }

        static void build_tables() {
            if( ter_bits.size() != ter_t::count() ) {
                ter_bits.assign( ter_t::count(), 0 );
                for( size_t i = 0; i < ter_bits.size(); ++i ) {
                    ter_bits[i] = ter_bits_of( i );
                }
            } else if( cache_verify::on() ) {
                cache_verify::check( [&]() {
                    // kept while the type counts stay the same (a reload with other
                    // data of the same size would not rebuild them)
                    cache_verify::checked();
                    for( size_t i = 0; i < ter_bits.size(); ++i ) {
                        if( ter_bits[i] != ter_bits_of( i ) ) {
                            cache_verify::mismatch( "reachability tile tables", "terrain",
                                                    string_format( "%s: table %d, fresh %d",
                                                            ter_id( static_cast<int>( i ) ).id().str(), ter_bits[i], ter_bits_of( i ) ) );
                        }
                    }
                } );
            }
            if( furn_moves.size() != furn_t::count() ) {
                furn_moves.assign( furn_t::count(), 0 );
                for( size_t i = 0; i < furn_moves.size(); ++i ) {
                    furn_moves[i] = furn_moves_of( i );
                }
            } else if( cache_verify::on() ) {
                cache_verify::check( [&]() {
                    cache_verify::checked();
                    for( size_t i = 0; i < furn_moves.size(); ++i ) {
                        if( furn_moves[i] != furn_moves_of( i ) ) {
                            cache_verify::mismatch( "reachability tile tables", "furniture",
                                                    string_format( "%s: table %d, fresh %d",
                                                            furn_id( static_cast<int>( i ) ).id().str(), furn_moves[i], furn_moves_of( i ) ) );
                        }
                    }
                } );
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
 * Batch E (tools/perf/MONMOVE_E.md): the flood's tile test kept as rows of
 * bits across floods, for ff::flood_fill_visit_10_connected_rows.
 *
 * Every row holds exactly what fast_flood_predicate answers for its tiles
 * (it is filled by asking it). A row is kept until one of the things that
 * answer reads may have changed:
 *  - horizontal( z, y ): "transparent without fields" at the tile (the level
 *    cache bitset), or map::passable(): terrain, furniture, fields at the
 *    tile, the vehicle part there;
 *  - up( z, y ): terrain and furniture at the tile, transparency;
 *  - down( z, y ): furniture at the tile, terrain of the tile above,
 *    transparency.
 * At the start of every flood, each level is compared with what its rows
 * were built from:
 *  - the transparency bitset, against a copy: the rows of every changed bit;
 *  - each submap's pointer and terrain stamp (renewed by every terrain and
 *    furniture write; a new submap has a new stamp): its 12 rows, and the
 *    down rows of the level below (they read this level's terrain);
 *  - vehicles: the rows holding a vehicle tile now or at the last flood
 *    (part states such as open doors change without a tile changing);
 *  - fields, when some loaded field type can be impassable (they then change
 *    map::passable()): the rows of every submap holding fields now or at the
 *    last flood.
 * A different map or map position drops everything. Verify caches compares
 * every kept row with a fresh one, and the flood's order with the original.
 */
class reach_rows_cache
{
    public:
        void refresh( map &here ) {
            if( where != &here || origin != here.get_abs_sub() ) {
                for( level &l : levels ) {
                    l.valid = false;
                }
                where = &here;
                origin = here.get_abs_sub();
            }
            const bool fields_matter = monster_perf::any_impassable_field_type();
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                level &l = levels[z + OVERMAP_DEPTH];
                const level_cache &ch = here.get_cache_ref( z );
                if( !l.valid ) {
                    l.h_ok.reset();
                    l.up_ok.reset();
                    l.down_ok.reset();
                    l.transparent = ch.transparent_cache_wo_fields;
                    for( int sx = 0; sx < MAPSIZE; ++sx ) {
                        for( int sy = 0; sy < MAPSIZE; ++sy ) {
                            const submap *sm = submap_at( here, sx, sy, z );
                            const int i = sx * MAPSIZE + sy;
                            l.sm[i] = sm;
                            l.stamp[i] = sm ? sm->ter_stamp() : 0;
                        }
                    }
                    for( int sx = 0; sx < MAPSIZE; ++sx ) {
                        for( int sy = 0; sy < MAPSIZE; ++sy ) {
                            const int i = sx * MAPSIZE + sy;
                            l.had_fields[i] = fields_matter && impassable_field_on( l.sm[i] );
                        }
                    }
                    l.veh_rows = vehicle_rows( ch, z );
                    l.valid = true;
                    continue;
                }
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    const std::bitset<MAPSIZE_Y> diff = l.transparent[x] ^ ch.transparent_cache_wo_fields[x];
                    if( diff.any() ) {
                        for( int y = 0; y < MAPSIZE_Y; ++y ) {
                            if( diff[y] ) {
                                l.h_ok.reset( y );
                                l.up_ok.reset( y );
                                l.down_ok.reset( y );
                            }
                        }
                        l.transparent[x] = ch.transparent_cache_wo_fields[x];
                    }
                }
                for( int sx = 0; sx < MAPSIZE; ++sx ) {
                    for( int sy = 0; sy < MAPSIZE; ++sy ) {
                        const submap *sm = submap_at( here, sx, sy, z );
                        const int i = sx * MAPSIZE + sy;
                        const std::uint64_t stamp = sm ? sm->ter_stamp() : 0;
                        if( sm != l.sm[i] || stamp != l.stamp[i] ) {
                            for( int y = sy * SEEY; y < ( sy + 1 ) * SEEY; ++y ) {
                                l.h_ok.reset( y );
                                l.up_ok.reset( y );
                                l.down_ok.reset( y );
                                if( z > -OVERMAP_DEPTH ) {
                                    levels[z - 1 + OVERMAP_DEPTH].down_ok.reset( y );
                                }
                            }
                            l.sm[i] = sm;
                            l.stamp[i] = stamp;
                        }
                        const bool has_fields = fields_matter && impassable_field_on( sm );
                        if( has_fields || l.had_fields[i] ) {
                            for( int y = sy * SEEY; y < ( sy + 1 ) * SEEY; ++y ) {
                                l.h_ok.reset( y );
                            }
                        }
                        l.had_fields[i] = has_fields;
                    }
                }
                const std::bitset<MAPSIZE_Y> veh_now = vehicle_rows( ch, z );
                const std::bitset<MAPSIZE_Y> veh_rows = veh_now | l.veh_rows;
                if( veh_rows.any() ) {
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        if( veh_rows[y] ) {
                            l.h_ok.reset( y );
                        }
                    }
                }
                l.veh_rows = veh_now;
            }
        }

        void forget() {
            where = nullptr;
        }

        // the rows interface of ff::flood_fill_visit_10_connected_rows, over
        // the predicate of this flood and the occupied tiles it marked
        template<typename Predicate>
        struct view {
            reach_rows_cache &cache;
            Predicate &pred;
            const std::vector<std::array<ff::row_bits, MAPSIZE_Y>> &occupied_rows;

            const ff::row_bits &horizontal( int z, int y ) {
                level &l = cache.levels[z + OVERMAP_DEPTH];
                if( !l.h_ok[y] ) {
                    fill( l.h[y], z, y, 0 );
                    l.h_ok.set( y );
                }
                return l.h[y];
            }
            const ff::row_bits &up( int z, int y ) {
                level &l = cache.levels[z + OVERMAP_DEPTH];
                if( !l.up_ok[y] ) {
                    fill( l.up[y], z, y, 1 );
                    l.up_ok.set( y );
                }
                return l.up[y];
            }
            const ff::row_bits &down( int z, int y ) {
                level &l = cache.levels[z + OVERMAP_DEPTH];
                if( !l.down_ok[y] ) {
                    fill( l.down[y], z, y, -1 );
                    l.down_ok.set( y );
                }
                return l.down[y];
            }
            const ff::row_bits &occupied( int z, int y ) {
                return occupied_rows[z + OVERMAP_DEPTH][y];
            }
            void fill( ff::row_bits &r, int z, int y, int dir ) {
                r.fill( 0 );
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    if( pred( tripoint_bub_ms( x, y, z ), dir ) ) {
                        ff::row_set( r, x );
                    }
                }
            }
            // Verify caches: every kept row against a fresh one
            void verify() {
                for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                    level &l = cache.levels[z + OVERMAP_DEPTH];
                    for( int y = 0; y < MAPSIZE_Y; ++y ) {
                        const std::array<std::pair<const std::bitset<MAPSIZE_Y> *, const ff::row_bits *>, 3> kept = { {
                                { &l.h_ok, &l.h[y] }, { &l.up_ok, &l.up[y] }, { &l.down_ok, &l.down[y] }
                            }
                        };
                        for( int k = 0; k < 3; ++k ) {
                            if( !( *kept[k].first )[y] ) {
                                continue;
                            }
                            cache_verify::checked();
                            ff::row_bits fresh;
                            fill( fresh, z, y, k == 0 ? 0 : k == 1 ? 1 : -1 );
                            if( fresh != *kept[k].second ) {
                                int x = 0;
                                while( ff::row_test( fresh, x ) == ff::row_test( *kept[k].second, x ) ) {
                                    ++x;
                                }
                                cache_verify::mismatch( "reachability rows", k == 0 ? "horizontal" : k == 1 ? "up" : "down",
                                                        string_format( "tile (%d,%d,%d): kept %d, fresh %d", x, y, z,
                                                                ff::row_test( *kept[k].second, x ), ff::row_test( fresh, x ) ) );
                            }
                        }
                    }
                }
            }
        };

    private:
        struct level {
            bool valid = false;
            std::array<ff::row_bits, MAPSIZE_Y> h;
            std::array<ff::row_bits, MAPSIZE_Y> up;
            std::array<ff::row_bits, MAPSIZE_Y> down;
            std::bitset<MAPSIZE_Y> h_ok;
            std::bitset<MAPSIZE_Y> up_ok;
            std::bitset<MAPSIZE_Y> down_ok;
            std::array<std::bitset<MAPSIZE_Y>, MAPSIZE_X> transparent;
            std::array<const submap *, MAPSIZE * MAPSIZE> sm{};
            std::array<std::uint64_t, MAPSIZE * MAPSIZE> stamp{};
            std::array<bool, MAPSIZE * MAPSIZE> had_fields{};
            std::bitset<MAPSIZE_Y> veh_rows;
        };

        static const submap *submap_at( map &here, int sx, int sy, int z ) {
            return here.maptile_at( tripoint_bub_ms( sx * SEEX, sy * SEEY, z ) ).wrapped_submap();
        }

        // Whether some tile of the submap holds a field of a type that can be
        // impassable (only those can make map::passable() false: a tile's
        // fields block only when their move costs add up below 0).
        static bool impassable_field_on( const submap *sm ) {
            if( sm == nullptr || sm->field_count == 0 ) {
                return false;
            }
            const std::vector<char> &impassable = monster_perf::impassable_field_types();
            for( int x = 0; x < SEEX; ++x ) {
                for( int y = 0; y < SEEY; ++y ) {
                    const field &f = sm->get_field( point_sm_ms( x, y ) );
                    if( f.field_count() == 0 ) {
                        continue;
                    }
                    for( const std::pair<const field_type_id, field_entry> &fe : f ) {
                        const size_t t = static_cast<size_t>( fe.first.to_i() );
                        if( t < impassable.size() && impassable[t] ) {
                            return true;
                        }
                    }
                }
            }
            return false;
        }

        // the rows where map::veh_at() can find a vehicle
        static std::bitset<MAPSIZE_Y> vehicle_rows( const level_cache &ch, int z ) {
            std::bitset<MAPSIZE_Y> rows;
            if( !ch.get_veh_in_active_range() ) {
                return rows;
            }
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                for( int x = 0; x < MAPSIZE_X; ++x ) {
                    if( ch.get_veh_exists_at( tripoint_bub_ms( x, y, z ) ) ) {
                        rows.set( y );
                        break;
                    }
                }
            }
            return rows;
        }

        std::vector<level> levels = std::vector<level>( OVERMAP_LAYERS );
        const map *where = nullptr;
        tripoint_abs_sm origin;
};

reach_rows_cache &reach_rows()
{
    static reach_rows_cache cache;
    return cache;
}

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
    // the same tiles as rows over x, for the row flood (batch E)
    static std::vector<std::array<ff::row_bits, MAPSIZE_Y>> occupied_rows( OVERMAP_LAYERS );
    if( reachability_rows ) {
        for( std::array<ff::row_bits, MAPSIZE_Y> &level : occupied_rows ) {
            for( ff::row_bits &row : level ) {
                row.fill( 0 );
            }
        }
    }
    const auto mark = [&here]( const tripoint_abs_ms & where ) {
        const tripoint_bub_ms p = here.get_bub( where );
        if( p.x() >= 0 && p.x() < MAPSIZE_X && p.y() >= 0 && p.y() < MAPSIZE_Y &&
            p.z() >= -OVERMAP_DEPTH && p.z() <= OVERMAP_HEIGHT ) {
            occupied[p.z() + OVERMAP_DEPTH][p.x()].set( p.y() );
            if( reachability_rows ) {
                ff::row_set( occupied_rows[p.z() + OVERMAP_DEPTH][p.y()], p.x() );
            }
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
            } else if( cache_verify::on() ) {
                cache_verify::check( [&]() {
                    cache_verify::checked();
                    const int fresh = open_sky_bottom( pred );
                    if( fresh != sky_memo.bottom ) {
                        cache_verify::mismatch( "reachability open sky", "bottom",
                                                string_format( "remembered lowest open-sky level %d, fresh %d (epoch %u)",
                                                        sky_memo.bottom, fresh, reachability_epoch ) );
                    }
                } );
            }
            sky_bottom = sky_memo.bottom;
        }
        if( sky_bottom > OVERMAP_HEIGHT - 1 ) {
            if constexpr( std::is_same_v<decltype( pred ), std::reference_wrapper<fast_flood_predicate>> ) {
                if( reachability_rows ) {
                    ++reachability_rows_floods;
                    reach_rows_cache &rows = reach_rows();
                    rows.refresh( here );
                    reach_rows_cache::view<fast_flood_predicate> view{ rows, pred.get(), occupied_rows };
                    if( !cache_verify::on() ) {
                        ff::flood_fill_visit_10_connected_rows( origin.pos_bub(), view, visitor );
                        return;
                    }
                    cache_verify::check( [&]() {
                        view.verify();
                    } );
                    // the original's order of occupied tiles, then the rows'
                    std::vector<tripoint_bub_ms> want;
                    ff::flood_fill_visit_10_connected( origin.pos_bub(), pred,
                    [&want]( const tripoint_bub_ms & loc ) {
                        if( occupied[loc.z() + OVERMAP_DEPTH][loc.x()][loc.y()] ) {
                            want.push_back( loc );
                        }
                    } );
                    std::vector<tripoint_bub_ms> got;
                    ff::flood_fill_visit_10_connected_rows( origin.pos_bub(), view,
                    [&]( const tripoint_bub_ms & loc ) {
                        got.push_back( loc );
                        visitor( loc );
                    } );
                    cache_verify::checked();
                    if( got != want ) {
                        size_t i = 0;
                        while( i < got.size() && i < want.size() && got[i] == want[i] ) {
                            ++i;
                        }
                        cache_verify::mismatch( "reachability rows", "order",
                                                string_format( "flood from %s: %d occupied tiles in the original, %d with rows; first difference at %d",
                                                        origin.pos_bub().to_string(), want.size(), got.size(), i ) );
                    }
                    return;
                }
            }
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
    // every tile the fill can ask about is inbounds on the reality bubble;
    // anywhere else, the original per-tile calls
    if( reachability_fast_predicate &&
        here.inbounds( tripoint_bub_ms( MAPSIZE_X - 1, MAPSIZE_Y - 1, OVERMAP_HEIGHT ) ) &&
        here.inbounds( tripoint_bub_ms( 0, 0, -OVERMAP_DEPTH ) ) ) {
        fast_flood_predicate fast( here );
        run_flood( std::ref( fast ) );
    } else {
        run_flood( predicate );
    }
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

void set_reachability_rows( bool on )
{
    reachability_rows = on;
    reach_rows().forget();
}
