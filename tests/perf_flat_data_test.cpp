#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "field_type.h"
#include "fire.h"
#include "fire_fuel.h"
#include "game.h"
#include "item.h"
#include "level_cache.h"
#include "map.h"
#include "map_scale_constants.h"
#include "options_helpers.h"
#include "overmapbuffer.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "submap.h"
#include "type_id.h"
#include "weather.h"

// Flat-data (struct-of-arrays) prototype for the field loop, see
// tools/perf/FLAT_DATA.md. Everything here lives in the test: the game's
// field storage is untouched. Hidden tests:
//
//   ./tests/cata_test "perf_flat_fields"        gas kernels: object code vs flat
//   ./tests/cata_test "perf_flat_fuel_summary"  fire: walking items vs a summary
//
// perf_flat_fields builds the burning city (perf_fields_city_test.cpp), warms
// it up with fire, then puts every fire out so that only gas is left (hot air,
// smoke, dust, splinters). From that one state it runs:
//   (i)   map::process_fields(), the game's code;
//   (ii)  EXACT: the same rules on flat per-level arrays, drawing the same
//         numbers from the world RNG in the same order; every turn's state
//         (type, intensity, age, decay timer, alive) must match (i);
//   (iii) RELAXED: counter-based RNG per (turn, tile, type), three-phase
//         Jacobi update, on 1..N threads; identical for every N, statistically
//         close to (i).
//
// CATA_PERF_FLAT_HOUSES=10   city size
// CATA_PERF_FLAT_WARMUP=40   turns with fire before the fires go out
// CATA_PERF_FLAT_TURNS=40    measured turns per variant
// CATA_PERF_FLAT_WIND=0      wind speed
// CATA_PERF_FLAT_THREADS=1,2,4  thread counts for RELAXED
// CATA_PERF_FLAT_REPS=1      repetitions (each rebuilds the scene)
// CATA_PERF_FLAT_INERT=8     (fuel test) inert items added per burning tile

void build_burning_city( int houses, int windspeed );

// The only processor every gas type in the scene has (map_field.cpp).
struct field_proc_data;
void field_processor_spread_gas( const tripoint_bub_ms &p, field_entry &cur, field_proc_data &pd );

namespace
{

// Private-member access for the prototype (explicit instantiation ignores
// access checks). A real implementation would live inside map/field.
template<typename Tag, typename Tag::type M>
struct flat_robber {
    friend typename Tag::type flat_get( Tag ) {
        return M;
    }
};
struct decay_tag {
    using type = time_point field_entry::*;
    friend type flat_get( decay_tag );
};
template struct flat_robber<decay_tag, &field_entry::decay_time>;
struct support_tag {
    using type = void ( map::* )( const tripoint_bub_ms & );
    friend type flat_get( support_tag );
};
template struct flat_robber<support_tag, &map::support_dirty>;
struct maxz_tag {
    using type = void ( map::* )( int );
    friend type flat_get( maxz_tag );
};
template struct flat_robber<maxz_tag, &map::invalidate_max_populated_zlev>;
struct cache_tag {
    using type = level_cache &( map::* )( int ) const;
    friend type flat_get( cache_tag );
};
template struct flat_robber<cache_tag, &map::get_cache>;

int decay_turn( const field_entry &e )
{
    return to_turn<int>( e.*flat_get( decay_tag() ) );
}

std::vector<int> env_list( const char *name, std::vector<int> def )
{
    const char *v = std::getenv( name );
    if( !v ) {
        return def;
    }
    std::vector<int> out;
    std::string s( v );
    size_t pos = 0;
    while( pos < s.size() ) {
        const size_t comma = s.find( ',', pos );
        out.push_back( std::atoi( s.substr( pos, comma - pos ).c_str() ) );
        pos = comma == std::string::npos ? s.size() : comma + 1;
    }
    return out;
}

int env_int( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : def;
}

double thread_cpu_ms()
{
    timespec ts{};
    clock_gettime( CLOCK_THREAD_CPUTIME_ID, &ts );
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

double wall_ms_since( const std::chrono::steady_clock::time_point &t0 )
{
    return std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() - t0 ).count();
}

double median( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[v.size() / 2];
}

struct digest {
    uint64_t h = 1469598103934665603ULL;
    void mix( uint64_t v ) {
        h ^= v;
        h *= 1099511628211ULL;
    }
};

constexpr int NZ = OVERMAP_DEPTH + OVERMAP_HEIGHT + 1;
constexpr int NSM = MAPSIZE * MAPSIZE;
constexpr int SMT = SEEX * SEEY;
constexpr int NT = NSM * SMT;
constexpr int MAX_SLOTS = 16;

// Tile index in the game's scan order: submap x, submap y, local x, local y.
// A linear walk over it visits tiles exactly as map::process_fields() does.
int tidx( int x, int y )
{
    return ( ( ( x / SEEX ) * MAPSIZE + y / SEEY ) * SEEX + x % SEEX ) * SEEY + y % SEEY;
}

// Per-type constants, one slot per gas type present (slots sorted by type id,
// so walking a tile's bit mask from the low bit is the std::map's order).
struct slot_info {
    field_type_id id;
    int max_intensity = 1;
    int half_life = 0;
    bool linear_half_life = false;
    int outdoor_speedup = 0;
    int percent_spread = 0;
    std::array<int, 8> scent{};
    uint8_t mod_flags = 0;
};

enum : uint8_t {
    MOD_ANY = 1, MOD_TRANSPARENCY = 2, MOD_DANGEROUS = 4, MOD_SUPPORT = 8
};

// One z-level. Terrain-derived arrays are computed once (in a game: at load
// and on terrain/vehicle changes); field planes are allocated on first use.
struct flat_level {
    // terrain-derived, per tile
    std::vector<uint8_t> passable;  // gas may enter (movecost > 0 or PERMEABLE)
    std::vector<uint8_t> outside;
    std::vector<uint8_t> sheltered;
    std::vector<uint8_t> can_down;  // valid_move( p, p - z, true, true )
    std::vector<uint8_t> can_up;
    std::vector<int16_t> wind;      // get_local_windpower() for the current weather
    // field state
    bool allocated = false;
    std::vector<uint16_t> mask;     // bit s: an entry of slot s exists (alive or not)
    std::array<std::vector<uint8_t>, MAX_SLOTS> inten;
    std::array<std::vector<uint8_t>, MAX_SLOTS> alive;
    std::array<std::vector<int32_t>, MAX_SLOTS> age;
    std::array<std::vector<int32_t>, MAX_SLOTS> decay;  // turn; 0 = not drawn yet
    std::array<int, NSM> smcount{};
    int count = 0;
    // per-turn bookkeeping (on_field_modified, scent)
    std::vector<uint8_t> mod;
    std::vector<int> mod_list;
    std::vector<uint8_t> scent_zero;  // by x * MAPSIZE_Y + y
    // RELAXED scratch
    std::array<std::vector<uint8_t>, MAX_SLOTS> dec;
    std::array<std::vector<uint8_t>, MAX_SLOTS> acc;
    std::array<std::vector<uint8_t>, MAX_SLOTS> in_cnt;
    std::array<std::vector<int32_t>, MAX_SLOTS> in_age;
    std::array<std::vector<int32_t>, MAX_SLOTS> af;
    std::vector<uint16_t> in_mask;

    void allocate( int slots, bool relaxed ) {
        if( !allocated ) {
            allocated = true;
            mask.assign( NT, 0 );
            for( int s = 0; s < slots; ++s ) {
                inten[s].assign( NT, 0 );
                alive[s].assign( NT, 0 );
                age[s].assign( NT, 0 );
                decay[s].assign( NT, 0 );
            }
            mod.assign( NT, 0 );
            scent_zero.assign( MAPSIZE_X * MAPSIZE_Y, 0 );
        }
        if( relaxed && dec[0].empty() ) {
            in_mask.assign( NT, 0 );
            for( int s = 0; s < slots; ++s ) {
                dec[s].assign( NT, 0xff );
                acc[s].assign( NT, 0 );
                in_cnt[s].assign( NT, 0 );
                in_age[s].assign( NT, 0 );
                af[s].assign( NT, 0 );
            }
        }
    }
    size_t bytes() const {
        size_t b = passable.size() * 5 + wind.size() * 2;
        if( allocated ) {
            b += mask.size() * 2 + mod.size() + scent_zero.size();
            for( int s = 0; s < MAX_SLOTS; ++s ) {
                b += inten[s].size() * 10;
            }
        }
        return b;
    }
};

struct flat_fields {
    int slots = 0;
    std::array<slot_info, MAX_SLOTS> info;
    std::map<int, int> slot_of;  // field_type_id int -> slot
    std::array<flat_level, NZ> lv;
    std::vector<int16_t> tx;
    std::vector<int16_t> ty;
    std::vector<std::array<int, 8>> nb;  // eight_horizontal_neighbors order, -1 out of bounds
    tripoint_bub_ms avatar;
    int winddirection = 0;
    int player_hits = 0;
    int64_t modified_calls = 0;

    flat_level &L( int z ) {
        return lv[z + OVERMAP_DEPTH];
    }
};

// ---------------------------------------------------------------------------
// Building the flat copy from the game's objects (the "derive at load" step).

bool build_flat( flat_fields &F, map &here, std::string &why )
{
    F.tx.assign( NT, 0 );
    F.ty.assign( NT, 0 );
    F.nb.assign( NT, {} );
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const int i = tidx( x, y );
            F.tx[i] = static_cast<int16_t>( x );
            F.ty[i] = static_cast<int16_t>( y );
            for( int k = 0; k < 8; ++k ) {
                const int nx = x + eight_horizontal_neighbors[k].x;
                const int ny = y + eight_horizontal_neighbors[k].y;
                F.nb[i][k] = nx < 0 || ny < 0 || nx >= MAPSIZE_X || ny >= MAPSIZE_Y ? -1 : tidx( nx, ny );
            }
        }
    }
    // the gas types present, sorted by id
    std::vector<int> ids;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                for( const auto &fe : here.field_at( tripoint_bub_ms( x, y, z ) ) ) {
                    ids.push_back( fe.first.to_i() );
                }
            }
        }
    }
    std::sort( ids.begin(), ids.end() );
    ids.erase( std::unique( ids.begin(), ids.end() ), ids.end() );
    if( static_cast<int>( ids.size() ) > MAX_SLOTS ) {
        why = "too many field types";
        return false;
    }
    F.slots = static_cast<int>( ids.size() );
    for( int s = 0; s < F.slots; ++s ) {
        const field_type_id id( ids[s] );
        const field_type &ft = id.obj();
        const auto &procs = ft.get_processors();
        if( ft.phase != phase_id::GAS || procs.size() != 1 || procs[0] != &field_processor_spread_gas ||
            ft.get_max_intensity() > 8 ) {
            why = "unsupported field type " + id.id().str();
            return false;
        }
        slot_info &si = F.info[s];
        si.id = id;
        si.max_intensity = ft.get_max_intensity();
        si.half_life = to_turns<int>( ft.half_life );
        si.linear_half_life = ft.linear_half_life;
        si.outdoor_speedup = to_turns<int>( ft.outdoor_age_speedup );
        si.percent_spread = ft.percent_spread;
        for( int i = 0; i < si.max_intensity; ++i ) {
            si.scent[i] = ft.get_intensity_level( i ).scent_neutralization;
        }
        si.mod_flags = MOD_ANY;
        if( ft.dirty_transparency_cache || !ft.is_transparent() ) {
            si.mod_flags |= MOD_TRANSPARENCY;
        }
        if( ft.is_dangerous() ) {
            si.mod_flags |= MOD_DANGEROUS;
        }
        if( here.supports_zlevels() && ft.accelerated_decay ) {
            si.mod_flags |= MOD_SUPPORT;
        }
        F.slot_of[ids[s]] = s;
    }
    const maptile oob = here.maptile_at( tripoint_bub_ms( -1, -1, 0 ) );
    if( oob.get_ter_t().movecost != 0 || oob.get_ter_t().has_flag( ter_furn_flag::TFLAG_PERMEABLE ) ) {
        why = "out-of-bounds tile is passable";
        return false;
    }
    weather_manager &weather = get_weather();
    F.winddirection = weather.winddirection;
    F.avatar = get_avatar().pos_bub();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        flat_level &L = F.L( z );
        L = flat_level();
        L.passable.assign( NT, 0 );
        L.outside.assign( NT, 0 );
        L.sheltered.assign( NT, 0 );
        L.can_down.assign( NT, 0 );
        L.can_up.assign( NT, 0 );
        L.wind.assign( NT, 0 );
        for( int smx = 0; smx < MAPSIZE; ++smx ) {
            for( int smy = 0; smy < MAPSIZE; ++smy ) {
                const tripoint_bub_sm sm( smx, smy, z );
                const oter_id &om_ter = overmap_buffer.ter( coords::project_to<coords::omt>(
                                            here.get_abs_sub() + rebase_rel( sm ) ) );
                for( int lx = 0; lx < SEEX; ++lx ) {
                    for( int ly = 0; ly < SEEY; ++ly ) {
                        const tripoint_bub_ms p( smx * SEEX + lx, smy * SEEY + ly, z );
                        const int i = tidx( p.x(), p.y() );
                        const maptile mt = here.maptile_at( p );
                        const ter_t &ter = mt.get_ter_t();
                        const furn_t &frn = mt.get_furn_t();
                        const int movecost = ter.movecost == 0 || frn.movecost < 0 ? 0 : ter.movecost + frn.movecost;
                        L.passable[i] = movecost > 0 || ter.has_flag( ter_furn_flag::TFLAG_PERMEABLE ) ||
                                        frn.has_flag( ter_furn_flag::TFLAG_PERMEABLE );
                        L.outside[i] = here.is_outside( p );
                        const bool shel = g->is_sheltered( p );
                        L.sheltered[i] = shel;
                        L.wind[i] = static_cast<int16_t>( get_local_windpower( weather.windspeed, om_ter,
                                                          here.get_abs( p ), weather.winddirection, shel ) );
                        if( z > -OVERMAP_DEPTH ) {
                            L.can_down[i] = here.valid_move( p, p + tripoint_rel_ms::below, true, true );
                        }
                        if( z < OVERMAP_HEIGHT ) {
                            L.can_up[i] = here.valid_move( p, p + tripoint_rel_ms::above, true, true );
                        }
                    }
                }
            }
        }
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const field &fld = here.field_at( tripoint_bub_ms( x, y, z ) );
                for( const auto &fe : fld ) {
                    L.allocate( F.slots, false );
                    const int i = tidx( x, y );
                    const int s = F.slot_of.at( fe.first.to_i() );
                    L.mask[i] |= 1 << s;
                    L.inten[s][i] = static_cast<uint8_t>( fe.second.get_field_intensity() );
                    L.alive[s][i] = fe.second.is_field_alive();
                    L.age[s][i] = to_turns<int>( fe.second.get_field_age() );
                    L.decay[s][i] = decay_turn( fe.second );
                    L.smcount[i / SMT]++;
                    L.count++;
                }
            }
        }
    }
    return true;
}

// The same digest over the game's objects and over the flat copy: every
// entry in scan-independent (z, x, y, type id) order with all of its state.
uint64_t object_digest( map &here )
{
    digest d;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                for( const auto &fe : here.field_at( tripoint_bub_ms( x, y, z ) ) ) {
                    d.mix( static_cast<uint64_t>( ( z + 20 ) * 1000000 + x * 1000 + y ) );
                    d.mix( static_cast<uint64_t>( fe.first.to_i() ) );
                    d.mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                    d.mix( static_cast<uint64_t>( fe.second.is_field_alive() ) );
                    d.mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
                    d.mix( static_cast<uint64_t>( decay_turn( fe.second ) ) );
                }
            }
        }
    }
    return d.h;
}

uint64_t flat_digest( flat_fields &F )
{
    digest d;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        flat_level &L = F.L( z );
        if( !L.allocated ) {
            continue;
        }
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const int i = tidx( x, y );
                for( unsigned m = L.mask[i]; m; m &= m - 1 ) {
                    const int s = __builtin_ctz( m );
                    d.mix( static_cast<uint64_t>( ( z + 20 ) * 1000000 + x * 1000 + y ) );
                    d.mix( static_cast<uint64_t>( F.info[s].id.to_i() ) );
                    d.mix( static_cast<uint64_t>( L.inten[s][i] ) );
                    d.mix( static_cast<uint64_t>( L.alive[s][i] ) );
                    d.mix( static_cast<uint64_t>( L.age[s][i] ) );
                    d.mix( static_cast<uint64_t>( L.decay[s][i] ) );
                }
            }
        }
    }
    return d.h;
}

// Per-type bulk statistics (alive entries only).
struct gas_stats {
    std::map<std::string, std::pair<long, long>> per_type;  // mass, tiles
};

gas_stats flat_stats( flat_fields &F )
{
    gas_stats st;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        flat_level &L = F.L( z );
        if( !L.allocated ) {
            continue;
        }
        for( int i = 0; i < NT; ++i ) {
            for( unsigned m = L.mask[i]; m; m &= m - 1 ) {
                const int s = __builtin_ctz( m );
                if( L.alive[s][i] ) {
                    auto &e = st.per_type[F.info[s].id.id().str()];
                    e.first += L.inten[s][i];
                    e.second++;
                }
            }
        }
    }
    return st;
}

// on_field_modified(), batched: dirty flags per tile, applied once per turn.
void mark_mod( flat_level &L, int i, uint8_t flags )
{
    if( !L.mod[i] ) {
        L.mod_list.push_back( i );
    }
    L.mod[i] |= flags;
}

void commit_turn( flat_fields &F, map &here )
{
    scent_map &scents = get_scent();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        flat_level &L = F.L( z );
        if( !L.allocated ) {
            continue;
        }
        if( !L.mod_list.empty() ) {
            ( here.*flat_get( maxz_tag() ) )( z );
            here.set_lightmap_cache_dirty( z );
            level_cache &lc = ( here.*flat_get( cache_tag() ) )( z );
            lc.field_revision = next_cache_generation();
            for( const int i : L.mod_list ) {
                const tripoint_bub_ms p( static_cast<int>( F.tx[i] ), static_cast<int>( F.ty[i] ), z );
                const uint8_t f = L.mod[i];
                lc.field_cache.set( static_cast<size_t>( p.x() / SEEX ) + ( p.y() / SEEX ) * MAPSIZE );
                if( f & MOD_TRANSPARENCY ) {
                    here.set_transparency_cache_dirty( p, true );
                }
                if( f & MOD_DANGEROUS ) {
                    here.set_pathfinding_cache_dirty( p );
                }
                if( f & MOD_SUPPORT ) {
                    ( here.*flat_get( support_tag() ) )( p );
                }
                L.mod[i] = 0;
            }
            L.mod_list.clear();
        }
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                uint8_t &sz = L.scent_zero[x * MAPSIZE_Y + y];
                if( sz ) {
                    sz = 0;
                    const tripoint_bub_ms p( x, y, z );
                    if( scents.inbounds( p ) ) {
                        scents.set_unsafe( p, 0 );
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// (ii) EXACT: map::process_fields() rules for gas, same world-RNG draws in the
// same order, on the flat arrays.

struct exact_kernel {
    flat_fields &F;
    int now = 0;

    void set_int( flat_level &L, int s, int i, int v ) const {
        L.alive[s][i] = v > 0;
        L.inten[s][i] = static_cast<uint8_t>( std::max( std::min( v, F.info[s].max_intensity ), 1 ) );
    }

    void do_decay( flat_level &L, int s, int i ) const {
        const slot_info &si = F.info[s];
        int32_t &age = L.age[s][i];
        age += 1;
        if( si.half_life > 0 && age > 0 ) {
            int32_t &dt = L.decay[s][i];
            if( dt == 0 ) {
                if( si.linear_half_life ) {
                    dt = now - age + si.half_life;
                } else {
                    // field_entry::initialize_decay(), same expression and draw
                    std::exponential_distribution<> d( 1.0f / ( M_LOG2E * static_cast<float>( si.half_life ) ) );
                    dt = to_turn<int>( calendar::turn - time_duration::from_turns( age ) +
                                       time_duration::from_turns( d( rng_get_engine() ) ) );
                }
            }
            if( dt <= now ) {
                age = 0;
                dt = 0;
                set_int( L, s, i, L.inten[s][i] - 1 );
            }
        }
    }

    bool can_spread_to( flat_level &D, int s, int cur, int d ) const {
        if( d < 0 ) {
            return false;
        }
        if( D.allocated && ( D.mask[d] >> s & 1 ) && D.alive[s][d] && D.inten[s][d] >= cur ) {
            return false;
        }
        return D.passable[d];
    }

    // map::gas_spread_to()
    void spread_to( flat_level &L, int i, flat_level &D, int dz, int d, int s ) {
        const int32_t age = L.age[s][i];
        const int cur = L.inten[s][i];
        const int32_t frac = age / cur;
        if( D.allocated && ( D.mask[d] >> s & 1 ) && D.alive[s][d] ) {
            set_int( D, s, d, D.inten[s][d] + 1 );
            set_int( L, s, i, cur - 1 );
            D.age[s][d] += frac;
            D.decay[s][d] = 0;
            L.age[s][i] = age - frac;
            L.decay[s][i] = 0;
            return;
        }
        // map::add_field( dst, type, 1, 0_turns )
        D.allocate( F.slots, false );
        if( D.mask[d] >> s & 1 ) {
            // a dead entry is revived (field::add_field returns false)
            D.age[s][d] = 0;
            D.decay[s][d] = 0;
            set_int( D, s, d, 1 );
        } else {
            D.mask[d] |= 1 << s;
            D.inten[s][d] = 1;
            D.alive[s][d] = 1;
            D.age[s][d] = 0;
            D.decay[s][d] = 0;
            D.smcount[d / SMT]++;
            D.count++;
        }
        if( F.tx[d] == F.avatar.x() && F.ty[d] == F.avatar.y() && dz == F.avatar.z() ) {
            F.player_hits++;  // creature_in_field(): not modelled, the test requires none
        }
        mark_mod( D, d, F.info[s].mod_flags );
        F.modified_calls++;
        D.age[s][d] = frac;
        D.decay[s][d] = 0;
        set_int( L, s, i, cur - 1 );
        L.age[s][i] = age - frac;
        L.decay[s][i] = 0;
    }

    // map::spread_gas_fast()
    void spread_gas( flat_level &L, int z, int i, int s ) {
        const slot_info &si = F.info[s];
        const int cur = L.inten[s][i];
        const int sn = si.scent[cur - 1];
        if( sn > 0 ) {
            const int x = F.tx[i];
            const int y = F.ty[i];
            for( int yy = std::max( 0, y - 1 ); yy <= std::min( MAPSIZE_Y - 1, y + 1 ); ++yy ) {
                for( int xx = std::max( 0, x - 1 ); xx <= std::min( MAPSIZE_X - 1, x + 1 ); ++xx ) {
                    L.scent_zero[xx * MAPSIZE_Y + yy] = 1;
                }
            }
        }
        if( L.outside[i] ) {
            L.age[s][i] += si.outdoor_speedup;
            L.decay[s][i] = 0;
        }
        if( cur <= 1 ) {
            return;
        }
        const bool sheltered = L.sheltered[i];
        const int windpower = L.wind[i];
        if( rng( 1, 100 - windpower ) > si.percent_spread ) {
            return;
        }
        if( z > -OVERMAP_DEPTH ) {
            flat_level &D = F.L( z - 1 );
            if( can_spread_to( D, s, cur, i ) && L.can_down[i] ) {
                spread_to( L, i, D, z - 1, i, s );
                return;
            }
        }
        const std::array<int, 8> &nb = F.nb[i];
        const size_t end_it = static_cast<size_t>( rng( 0, 7 ) );
        std::array<size_t, 8> spread{};
        size_t spread_count = 0;
        for( size_t k = ( end_it + 1 ) % 8, count = 0; count != 8; k = ( k + 1 ) % 8, count++ ) {
            if( can_spread_to( L, s, cur, nb[k] ) ) {
                spread[spread_count++] = k;
            }
        }
        if( spread_count != 0 && one_in( static_cast<int>( spread_count ) ) ) {
            if( sheltered || windpower < 5 ) {
                const size_t k = spread[rng( 0, static_cast<int>( spread_count ) - 1 )];
                spread_to( L, i, L, z, nb[k], s );
            } else {
                // get_wind_blockers(): maptiles compared by their submap-local
                // positions, an out-of-bounds tile reads as local (0,0)
                std::array<point, 3> blk = wind_blockers( F.tx[i], F.ty[i] );
                std::array<size_t, 8> nv{};
                size_t nvc = 0;
                for( size_t q = 0; q < spread_count; ++q ) {
                    const size_t k = spread[q];
                    const int n = nb[k];
                    const point lp( F.tx[n] % SEEX, F.ty[n] % SEEY );
                    if( ( lp != blk[0] && lp != blk[1] && lp != blk[2] ) ||
                        x_in_y( 1, std::max( 2, windpower ) ) ) {
                        nv[nvc++] = k;
                    }
                }
                if( nvc != 0 ) {
                    const size_t k = nv[rng( 0, static_cast<int>( nvc ) - 1 )];
                    spread_to( L, i, L, z, nb[k], s );
                }
            }
        } else if( z < OVERMAP_HEIGHT ) {
            flat_level &U = F.L( z + 1 );
            if( can_spread_to( U, s, cur, i ) && L.can_up[i] ) {
                spread_to( L, i, U, z + 1, i, s );
            }
        }
    }

    std::array<point, 3> wind_blockers( int x, int y ) const {
        static const std::array<std::pair<int, std::array<point, 3>>, 9> outputs = { {
                { 330, { point::east, point::north_east, point::south_east } },
                { 301, { point::south_east, point::east, point::south } },
                { 240, { point::south, point::south_west, point::south_east } },
                { 211, { point::south_west, point::west, point::south } },
                { 150, { point::west, point::north_west, point::south_west } },
                { 121, { point::north_west, point::north, point::west } },
                { 60, { point::north, point::north_west, point::north_east } },
                { 31, { point::north_east, point::east, point::north } },
                { 0, { point::east, point::north_east, point::south_east } }
            }
        };
        std::array<point, 3> out{};
        for( const auto &o : outputs ) {
            if( F.winddirection >= o.first ) {
                for( int j = 0; j < 3; ++j ) {
                    const int bx = x + o.second[j].x;
                    const int by = y + o.second[j].y;
                    out[j] = bx < 0 || by < 0 || bx >= MAPSIZE_X || by >= MAPSIZE_Y ? point::zero :
                             point( bx % SEEX, by % SEEY );
                }
                break;
            }
        }
        return out;
    }

    // map::process_fields() / process_fields_in_submap()
    void turn() {
        now = to_turn<int>( calendar::turn );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            flat_level &L = F.L( z );
            if( !L.allocated || L.count == 0 ) {
                continue;
            }
            for( int sm = 0; sm < NSM; ++sm ) {
                if( L.smcount[sm] == 0 ) {
                    continue;
                }
                const int i0 = sm * SMT;
                for( int i = i0; i < i0 + SMT; ++i ) {
                    for( unsigned m = L.mask[i]; m; m &= m - 1 ) {
                        const int s = __builtin_ctz( m );
                        const int prev = L.alive[s][i] ? L.inten[s][i] : 0;
                        if( prev == 0 ) {
                            mark_mod( L, i, F.info[s].mod_flags );
                            F.modified_calls++;
                            L.mask[i] &= ~( 1 << s );
                            L.smcount[sm]--;
                            L.count--;
                            continue;
                        }
                        if( L.age[s][i] != 0 ) {
                            spread_gas( L, z, i, s );
                        }
                        do_decay( L, s, i );
                        if( !L.alive[s][i] || L.inten[s][i] != prev ) {
                            mark_mod( L, i, F.info[s].mod_flags );
                            F.modified_calls++;
                        }
                    }
                }
            }
        }
    }
};

// ---------------------------------------------------------------------------
// (iii) RELAXED: per-decision counter RNG, decisions from the start-of-turn
// state (Jacobi), three phases that only write data their own tile owns.

uint64_t splitmix( uint64_t x )
{
    x += 0x9e3779b97f4a7c15ULL;
    x = ( x ^ ( x >> 30 ) ) * 0xbf58476d1ce4e5b9ULL;
    x = ( x ^ ( x >> 27 ) ) * 0x94d049bb133111ebULL;
    return x ^ ( x >> 31 );
}

struct tile_rng {
    uint64_t base;
    uint32_t k = 0;
    tile_rng( uint64_t key, int z, int i, int s ) : base( splitmix( key ^ ( static_cast<uint64_t>
                ( z + 64 ) << 40 ) ^ ( static_cast<uint64_t>( i ) << 8 ) ^ static_cast<uint64_t>( s ) ) ) {}
    uint64_t next() {
        return splitmix( base + ( ++k ) * 0x632be59bd9b4e019ULL );
    }
    int range( int lo, int hi ) {  // inclusive, Lemire's multiply-shift
        const uint64_t span = static_cast<uint64_t>( hi - lo + 1 );
        return lo + static_cast<int>( ( ( next() >> 32 ) * span ) >> 32 );
    }
    bool one_in( int n ) {
        return n <= 1 || range( 0, n - 1 ) == 0;
    }
    double unit() {
        return ( ( next() >> 11 ) + 0.5 ) * ( 1.0 / 9007199254740992.0 );
    }
};

class worker_pool
{
    public:
        explicit worker_pool( int n ) {
            for( int t = 1; t < n; ++t ) {
                th.emplace_back( [this]() {
                    work();
                } );
            }
        }
        ~worker_pool() {
            {
                std::lock_guard<std::mutex> lk( m );
                stop = true;
            }
            cv.notify_all();
            for( std::thread &t : th ) {
                t.join();
            }
        }
        // runs f on every thread (this one included) and waits for all
        void run( const std::function<void()> &f ) {
            {
                std::lock_guard<std::mutex> lk( m );
                job = &f;
                pending = static_cast<int>( th.size() );
                ++gen;
            }
            cv.notify_all();
            f();
            std::unique_lock<std::mutex> lk( m );
            done.wait( lk, [this]() {
                return pending == 0;
            } );
        }
        int size() const {
            return static_cast<int>( th.size() ) + 1;
        }
    private:
        void work() {
            int seen = 0;
            while( true ) {
                const std::function<void()> *f = nullptr;
                {
                    std::unique_lock<std::mutex> lk( m );
                    cv.wait( lk, [&]() {
                        return stop || gen != seen;
                    } );
                    if( stop ) {
                        return;
                    }
                    seen = gen;
                    f = job;
                }
                ( *f )();
                std::lock_guard<std::mutex> lk( m );
                if( --pending == 0 ) {
                    done.notify_one();
                }
            }
        }
        std::vector<std::thread> th;
        std::mutex m;
        std::condition_variable cv;
        std::condition_variable done;
        const std::function<void()> *job = nullptr;
        int pending = 0;
        int gen = 0;
        bool stop = false;
};

struct relaxed_kernel {
    flat_fields &F;
    worker_pool &pool;
    uint64_t seed;
    relaxed_kernel( flat_fields &f, worker_pool &p, uint64_t sd ) : F( f ), pool( p ), seed( sd ) {}
    int now = 0;
    uint64_t key = 0;
    std::vector<int> active;   // z * NSM + sm with entries
    double phase_ms[4] = {0, 0, 0, 0};
    unsigned scent_slots = 0;

    void set_int( flat_level &L, int s, int i, int v ) const {
        L.alive[s][i] = v > 0;
        L.inten[s][i] = static_cast<uint8_t>( std::max( std::min( v, F.info[s].max_intensity ), 1 ) );
    }
    bool live( const flat_level &L, int s, int i ) const {
        return L.allocated && ( L.mask[i] >> s & 1 ) && L.alive[s][i];
    }
    int start_int( const flat_level &L, int s, int i ) const {
        return live( L, s, i ) ? L.inten[s][i] : 0;
    }

    template<typename Fn>
    void parallel_over( size_t n, Fn fn ) {
        std::atomic<size_t> next( 0 );
        const std::function<void()> job = [&]() {
            for( size_t j = next++; j < n; j = next++ ) {
                fn( j );
            }
        };
        pool.run( job );
    }

    // Phase A: each live, not newborn entry decides where it would move.
    void decide( int item ) {
        const int z = item / NSM - OVERMAP_DEPTH;
        const int sm = item % NSM;
        flat_level &L = F.L( z );
        for( int i = sm * SMT; i < sm * SMT + SMT; ++i ) {
            for( unsigned m = L.mask[i]; m; m &= m - 1 ) {
                const int s = __builtin_ctz( m );
                L.dec[s][i] = 0xff;
                if( !L.alive[s][i] || L.age[s][i] == 0 || L.inten[s][i] <= 1 ) {
                    continue;
                }
                const slot_info &si = F.info[s];
                const int cur = L.inten[s][i];
                tile_rng r( key, z, i, s );
                const int windpower = L.wind[i];
                if( r.range( 1, 100 - windpower ) > si.percent_spread ) {
                    continue;
                }
                const int32_t age = L.age[s][i] + ( L.outside[i] ? si.outdoor_speedup : 0 );
                L.af[s][i] = age / cur;
                if( z > -OVERMAP_DEPTH && L.can_down[i] && start_int( F.L( z - 1 ), s, i ) < cur &&
                    F.L( z - 1 ).passable[i] ) {
                    L.dec[s][i] = 8;
                    continue;
                }
                const std::array<int, 8> &nb = F.nb[i];
                std::array<uint8_t, 8> cand{};
                int cc = 0;
                const int end_it = r.range( 0, 7 );
                for( int k = ( end_it + 1 ) % 8, count = 0; count != 8; k = ( k + 1 ) % 8, count++ ) {
                    const int n = nb[k];
                    if( n >= 0 && start_int( L, s, n ) < cur && L.passable[n] ) {
                        cand[cc++] = static_cast<uint8_t>( k );
                    }
                }
                if( cc != 0 && r.one_in( cc ) ) {
                    if( L.sheltered[i] || windpower < 5 ) {
                        L.dec[s][i] = cand[r.range( 0, cc - 1 )];
                    } else {
                        // into the wind only sometimes (global positions here)
                        const exact_kernel ek{ F };
                        const std::array<point, 3> blk = ek.wind_blockers( F.tx[i], F.ty[i] );
                        std::array<uint8_t, 8> nv{};
                        int nvc = 0;
                        for( int q = 0; q < cc; ++q ) {
                            const int n = nb[cand[q]];
                            const point lp( F.tx[n] % SEEX, F.ty[n] % SEEY );
                            if( ( lp != blk[0] && lp != blk[1] && lp != blk[2] ) || r.one_in( std::max( 2, windpower ) ) ) {
                                nv[nvc++] = cand[q];
                            }
                        }
                        if( nvc != 0 ) {
                            L.dec[s][i] = nv[r.range( 0, nvc - 1 )];
                        }
                    }
                } else if( z < OVERMAP_HEIGHT && L.can_up[i] && start_int( F.L( z + 1 ), s, i ) < cur &&
                           F.L( z + 1 ).passable[i] ) {
                    L.dec[s][i] = 9;
                }
            }
        }
    }

    // After phase A, per active submap (written by its own worker): the
    // entries that decided to move, and the scent-neutralising entries.
    std::vector<std::vector<uint32_t>> moves;
    std::vector<std::vector<uint32_t>> scent_src;
    std::vector<uint8_t> want;
    std::vector<int> apply_list;

    void collect( size_t j ) {
        const int item = active[j];
        const int z = item / NSM - OVERMAP_DEPTH;
        const int sm = item % NSM;
        flat_level &L = F.L( z );
        moves[j].clear();
        scent_src[j].clear();
        for( int i = sm * SMT; i < sm * SMT + SMT; ++i ) {
            for( unsigned m = L.mask[i]; m; m &= m - 1 ) {
                const int s = __builtin_ctz( m );
                if( L.dec[s][i] != 0xff ) {
                    moves[j].push_back( static_cast<uint32_t>( i ) << 4 | static_cast<uint32_t>( s ) );
                }
                if( ( scent_slots >> s & 1 ) && L.alive[s][i] && L.age[s][i] != 0 &&
                    F.info[s].scent[L.inten[s][i] - 1] > 0 ) {
                    scent_src[j].push_back( static_cast<uint32_t>( i ) );
                }
            }
        }
    }

    // Phase B (serial, short): moves in scan order of their source; a move is
    // accepted while the target, counting moves it already accepted this
    // turn, is weaker than the source's start-of-turn intensity and below
    // maximum. Only ~1 in 10 entries moves per turn, so this list is short.
    void resolve_serial() {
        for( size_t j = 0; j < active.size(); ++j ) {
            const int item = active[j];
            const int z = item / NSM - OVERMAP_DEPTH;
            flat_level &L = F.L( z );
            for( const uint32_t mv : moves[j] ) {
                const int i = static_cast<int>( mv >> 4 );
                const int s = static_cast<int>( mv & 15 );
                const int d = L.dec[s][i];
                const int tz = d == 8 ? z - 1 : d == 9 ? z + 1 : z;
                const int t = d >= 8 ? i : F.nb[i][d];
                flat_level &T = F.L( tz );
                T.allocate( F.slots, true );
                const int cur = start_int( T, s, t ) + T.in_cnt[s][t];
                if( cur < L.inten[s][i] && cur < F.info[s].max_intensity ) {
                    L.acc[s][i] = 1;
                    T.in_cnt[s][t]++;
                    T.in_age[s][t] += L.af[s][i];
                    T.in_mask[t] |= 1 << s;
                    want[( tz + OVERMAP_DEPTH ) * NSM + t / SMT] = 1;
                }
            }
            for( const uint32_t i : scent_src[j] ) {
                const int x = F.tx[i];
                const int y = F.ty[i];
                for( int yy = std::max( 0, y - 1 ); yy <= std::min( MAPSIZE_Y - 1, y + 1 ); ++yy ) {
                    for( int xx = std::max( 0, x - 1 ); xx <= std::min( MAPSIZE_X - 1, x + 1 ); ++xx ) {
                        L.scent_zero[xx * MAPSIZE_Y + yy] = 1;
                    }
                }
            }
        }
    }

    void do_decay( flat_level &L, int z, int s, int i, tile_rng &r ) const {
        const slot_info &si = F.info[s];
        int32_t &age = L.age[s][i];
        age += 1;
        if( si.half_life > 0 && age > 0 ) {
            int32_t &dt = L.decay[s][i];
            if( dt == 0 ) {
                if( si.linear_half_life ) {
                    dt = now - age + si.half_life;
                } else {
                    const double mean = M_LOG2E * static_cast<double>( si.half_life );
                    dt = now - age + static_cast<int>( -std::log( r.unit() ) * mean );
                }
            }
            if( dt <= now ) {
                age = 0;
                dt = 0;
                set_int( L, s, i, L.inten[s][i] - 1 );
            }
        }
        ( void )z;
    }

    // Phase C: every tile updates only its own entries.
    void apply( int item ) {
        const int z = item / NSM - OVERMAP_DEPTH;
        const int sm = item % NSM;
        flat_level &L = F.L( z );
        int delta = 0;
        for( int i = sm * SMT; i < sm * SMT + SMT; ++i ) {
            const unsigned todo = L.mask[i] | L.in_mask[i];
            L.in_mask[i] = 0;
            for( unsigned mm = todo; mm; mm &= mm - 1 ) {
                const int s = __builtin_ctz( mm );
                const bool present = L.mask[i] >> s & 1;
                const int in = L.in_cnt[s][i];
                const uint8_t flags = F.info[s].mod_flags;
                if( !present && in == 0 ) {
                    continue;
                }
                tile_rng r( key ^ 0x5bd1e995ULL, z, i, s );
                if( !present || !L.alive[s][i] ) {
                    if( in == 0 ) {
                        L.mask[i] &= ~( 1 << s );
                        --delta;
                    } else {
                        if( !present ) {
                            L.mask[i] |= 1 << s;
                            ++delta;
                        }
                        L.alive[s][i] = 1;
                        L.inten[s][i] = static_cast<uint8_t>( in );
                        L.age[s][i] = L.in_age[s][i];
                        L.decay[s][i] = 0;
                    }
                    L.mod[i] |= flags;
                    L.in_cnt[s][i] = 0;
                    L.acc[s][i] = 0;
                    continue;
                }
                const int prev = L.inten[s][i];
                if( L.age[s][i] != 0 ) {
                    if( L.outside[i] ) {
                        L.age[s][i] += F.info[s].outdoor_speedup;
                        L.decay[s][i] = 0;
                    }
                    if( L.acc[s][i] ) {
                        set_int( L, s, i, prev - 1 );
                        L.age[s][i] -= L.af[s][i];
                        L.decay[s][i] = 0;
                        L.acc[s][i] = 0;
                    }
                }
                if( in ) {
                    set_int( L, s, i, L.inten[s][i] + in );
                    L.age[s][i] += L.in_age[s][i];
                    L.decay[s][i] = 0;
                    L.in_cnt[s][i] = 0;
                }
                do_decay( L, z, s, i, r );
                if( !L.alive[s][i] || L.inten[s][i] != prev ) {
                    L.mod[i] |= flags;
                }
            }
        }
        L.smcount[sm] += delta;
    }

    void turn() {
        now = to_turn<int>( calendar::turn );
        key = splitmix( seed ^ static_cast<uint64_t>( now ) * 0x2545f4914f6cdd1dULL );
        scent_slots = 0;
        for( int s = 0; s < F.slots; ++s ) {
            for( int j = 0; j < F.info[s].max_intensity; ++j ) {
                if( F.info[s].scent[j] > 0 ) {
                    scent_slots |= 1u << s;
                }
            }
        }
        const auto t0 = std::chrono::steady_clock::now();
        active.clear();
        want.assign( static_cast<size_t>( NZ ) * NSM, 0 );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            flat_level &L = F.L( z );
            if( !L.allocated || L.count == 0 ) {
                continue;
            }
            L.allocate( F.slots, true );
            for( int sm = 0; sm < NSM; ++sm ) {
                if( L.smcount[sm] != 0 ) {
                    active.push_back( ( z + OVERMAP_DEPTH ) * NSM + sm );
                    want[( z + OVERMAP_DEPTH ) * NSM + sm] = 1;
                }
            }
        }
        if( moves.size() < active.size() ) {
            moves.resize( active.size() );
            scent_src.resize( active.size() );
        }
        phase_ms[0] += wall_ms_since( t0 );
        const auto t1 = std::chrono::steady_clock::now();
        parallel_over( active.size(), [this]( size_t j ) {
            decide( active[j] );
            collect( j );
        } );
        phase_ms[1] += wall_ms_since( t1 );
        const auto t2 = std::chrono::steady_clock::now();
        resolve_serial();
        apply_list.clear();
        for( size_t j = 0; j < want.size(); ++j ) {
            if( want[j] ) {
                apply_list.push_back( static_cast<int>( j ) );
            }
        }
        phase_ms[2] += wall_ms_since( t2 );
        const auto t3 = std::chrono::steady_clock::now();
        parallel_over( apply_list.size(), [this]( size_t j ) {
            apply( apply_list[j] );
        } );
        // per-level totals and the modified list (serial, cheap)
        for( flat_level &L : F.lv ) {
            if( !L.allocated ) {
                continue;
            }
            int c = 0;
            for( int sm = 0; sm < NSM; ++sm ) {
                c += L.smcount[sm];
            }
            L.count = c;
        }
        for( const int it : apply_list ) {
            flat_level &L = F.lv[it / NSM];
            const int sm = it % NSM;
            for( int i = sm * SMT; i < sm * SMT + SMT; ++i ) {
                if( L.mod[i] ) {
                    L.mod_list.push_back( i );
                }
            }
        }
        phase_ms[3] += wall_ms_since( t3 );
    }
};

// ---------------------------------------------------------------------------

void put_out_fires( map &here )
{
    const field_type_id fire( "fd_fire" );
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, z );
                if( here.field_at( p ).find_field( fire, false ) ) {
                    here.delete_field( p, fire );
                }
            }
        }
    }
}

void seed_scent()
{
    scent_map &sc = get_scent();
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            sc.set_unsafe( tripoint_bub_ms( x, y, 0 ), 500 );
        }
    }
}

uint64_t scent_digest()
{
    digest d;
    scent_map &sc = get_scent();
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            d.mix( static_cast<uint64_t>( sc.get_unsafe( tripoint_bub_ms( x, y, 0 ) ) + 1000 ) );
        }
    }
    return d.h;
}

struct run_result {
    std::vector<uint64_t> digests;
    std::vector<double> cpu;
    std::vector<double> wall;
    uint64_t scent = 0;
    int next_roll = 0;
};

} // namespace

TEST_CASE( "perf_flat_fields", "[.][perf][flat]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int houses = env_int( "CATA_PERF_FLAT_HOUSES", 10 );
    const int warmup = env_int( "CATA_PERF_FLAT_WARMUP", 40 );
    const int turns = env_int( "CATA_PERF_FLAT_TURNS", 40 );
    const int wind = env_int( "CATA_PERF_FLAT_WIND", 0 );
    const int reps = env_int( "CATA_PERF_FLAT_REPS", 1 );
    const std::vector<int> threads = env_list( "CATA_PERF_FLAT_THREADS", { 1, 2, 4 } );

    for( int rep = 0; rep < reps; ++rep ) {
        build_burning_city( houses, wind );
        map &here = get_map();
        set_field_fast_paths_enabled( true );
        rng_set_engine_seed( 4242 + rep );
        // full scene with fire, for the fire / gas split
        std::vector<double> full_cpu;
        for( int t = 0; t < warmup; ++t ) {
            const double c0 = thread_cpu_ms();
            here.process_fields();
            if( t >= warmup / 2 ) {
                full_cpu.push_back( thread_cpu_ms() - c0 );
            }
            calendar::turn += 1_turns;
        }
        put_out_fires( here );
        // the avatar out of the way: creature_in_field() is not modelled
        get_avatar().setpos( here, tripoint_bub_ms( 2, 2, -8 ), false );
        here.build_map_cache( 0, true );

        // state S
        const time_point turn0 = calendar::turn;
        const cata_default_random_engine rng0 = rng_get_engine();

        // (ii) EXACT on flat arrays
        flat_fields F;
        std::string why;
        const auto tb = std::chrono::steady_clock::now();
        REQUIRE( build_flat( F, here, why ) );
        const double build_ms = wall_ms_since( tb );
        INFO( why );
        REQUIRE( flat_digest( F ) == object_digest( here ) );
        int entries0 = 0;
        size_t bytes = 0;
        int levels = 0;
        for( flat_level &L : F.lv ) {
            entries0 += L.count;
            bytes += L.bytes();
            levels += L.allocated;
        }
        seed_scent();
        run_result ex;
        {
            exact_kernel K{ F };
            for( int t = 0; t < turns; ++t ) {
                const double c0 = thread_cpu_ms();
                const auto w0 = std::chrono::steady_clock::now();
                K.turn();
                commit_turn( F, here );
                ex.cpu.push_back( thread_cpu_ms() - c0 );
                ex.wall.push_back( wall_ms_since( w0 ) );
                calendar::turn += 1_turns;
                ex.digests.push_back( flat_digest( F ) );
            }
            ex.scent = scent_digest();
            ex.next_roll = rng( 0, 1 << 30 );
        }
        const gas_stats exact_stats = flat_stats( F );
        const int exact_entries = [&]() {
            int c = 0;
            for( flat_level &L : F.lv ) {
                c += L.count;
            }
            return c;
        }();

        // (iii) RELAXED on 1..N threads from the same state
        std::vector<std::pair<int, run_result>> relaxed;
        gas_stats relaxed_stats;
        double relaxed_phase[4] = {0, 0, 0, 0};
        for( const int nth : threads ) {
            calendar::turn = turn0;
            rng_get_engine() = rng0;
            flat_fields R;
            REQUIRE( build_flat( R, here, why ) );
            worker_pool pool( nth );
            relaxed_kernel K( R, pool, 0x1234abcdULL + static_cast<uint64_t>( rep ) );
            run_result rr;
            for( int t = 0; t < turns; ++t ) {
                const double c0 = thread_cpu_ms();
                const auto w0 = std::chrono::steady_clock::now();
                K.turn();
                commit_turn( R, here );
                rr.cpu.push_back( thread_cpu_ms() - c0 );
                rr.wall.push_back( wall_ms_since( w0 ) );
                calendar::turn += 1_turns;
                rr.digests.push_back( flat_digest( R ) );
            }
            if( relaxed.empty() ) {
                relaxed_stats = flat_stats( R );
                for( int j = 0; j < 4; ++j ) {
                    relaxed_phase[j] = K.phase_ms[j] / turns;
                }
            }
            relaxed.emplace_back( nth, rr );
        }

        // (i) the game's code, last, from the same state
        calendar::turn = turn0;
        rng_get_engine() = rng0;
        seed_scent();
        run_result obj;
        for( int t = 0; t < turns; ++t ) {
            const double c0 = thread_cpu_ms();
            const auto w0 = std::chrono::steady_clock::now();
            here.process_fields();
            obj.cpu.push_back( thread_cpu_ms() - c0 );
            obj.wall.push_back( wall_ms_since( w0 ) );
            calendar::turn += 1_turns;
            obj.digests.push_back( object_digest( here ) );
        }
        obj.scent = scent_digest();
        obj.next_roll = rng( 0, 1 << 30 );

        int first_diff = -1;
        for( int t = 0; t < turns; ++t ) {
            if( obj.digests[t] != ex.digests[t] ) {
                first_diff = t;
                break;
            }
        }
        printf( "\nrep %d: %dx%d houses, wind %d; with fire process_fields %.2f ms (cpu median)\n", rep,
                houses, houses, wind, median( full_cpu ) );
        printf( "gas-only scene: %d entries on %d levels; flat copy %.1f MB, built in %.1f ms (terrain arrays + fields)\n",
                entries0, levels, bytes / 1048576.0, build_ms );
        printf( "%-28s %10s %10s %12s\n", "variant", "cpu med", "wall med", "vs (i)" );
        const double base = median( obj.cpu );
        printf( "%-28s %10.3f %10.3f %12s\n", "(i) process_fields", base, median( obj.wall ), "1.00" );
        printf( "%-28s %10.3f %10.3f %11.2fx\n", "(ii) flat EXACT", median( ex.cpu ), median( ex.wall ),
                base / median( ex.cpu ) );
        for( auto &r : relaxed ) {
            char name[64];
            snprintf( name, sizeof( name ), "(iii) flat RELAXED %d thr", r.first );
            printf( "%-28s %10.3f %10.3f %11.2fx (wall)\n", name, median( r.second.cpu ),
                    median( r.second.wall ), median( obj.wall ) / median( r.second.wall ) );
        }
        printf( "RELAXED phases (1st run, wall ms/turn): lists %.3f, decide (par) %.3f, resolve (serial) %.3f, apply (par) %.3f\n",
                relaxed_phase[0], relaxed_phase[1], relaxed_phase[2], relaxed_phase[3] );
        printf( "EXACT vs (i): %s (first differing turn %d of %d); scent %s; next roll %d vs %d; player hits %d\n",
                first_diff < 0 ? "IDENTICAL every turn" : "DIFFERENT", first_diff, turns,
                ex.scent == obj.scent ? "same" : "DIFFERENT", ex.next_roll, obj.next_roll, F.player_hits );
        bool thread_same = true;
        for( auto &r : relaxed ) {
            thread_same = thread_same && r.second.digests == relaxed.front().second.digests;
        }
        printf( "RELAXED independent of thread count: %s\n", thread_same ? "yes" : "NO" );
        printf( "after %d turns (alive entries)  %-14s %10s %10s %10s %10s\n", turns, "type", "mass ex",
                "mass rel", "tiles ex", "tiles rel" );
        for( const auto &e : exact_stats.per_type ) {
            const auto it = relaxed_stats.per_type.find( e.first );
            const std::pair<long, long> r = it == relaxed_stats.per_type.end() ? std::pair<long, long>( 0, 0 ) :
                                            it->second;
            printf( "%32s %-14s %10ld %10ld %10ld %10ld\n", "", e.first.c_str(), e.second.first, r.first,
                    e.second.second, r.second );
        }
        printf( "entries now: exact %d\n", exact_entries );
        fflush( stdout );
        CHECK( first_diff < 0 );
        CHECK( ex.scent == obj.scent );
        CHECK( ex.next_roll == obj.next_roll );
        CHECK( F.player_hits == 0 );
        CHECK( thread_same );
    }
}

// ---------------------------------------------------------------------------
// Fire: what a per-tile fuel summary would save. A burning tile's item walk
// touches every item (will_explode_in_fire(), burn_amount()); items whose type
// burns to nothing at every intensity are skipped without any effect, so a
// summary listing only the other items (in colony order) is exact.

TEST_CASE( "perf_flat_fuel_summary", "[.][perf][flat]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int houses = env_int( "CATA_PERF_FLAT_HOUSES", 10 );
    const int inert = env_int( "CATA_PERF_FLAT_INERT", 8 );
    const int turns = env_int( "CATA_PERF_FLAT_TURNS", 20 );
    const std::vector<itype_id> inert_types = {
        itype_id( "steel_chunk" ), itype_id( "pipe" ), itype_id( "scrap" ), itype_id( "spike" ),
        itype_id( "steel_lump" ), itype_id( "sheet_metal_small" ), itype_id( "brick" ), itype_id( "hinge" )
    };
    const auto type_is_inert = []( const item & it ) {
        if( it.will_explode_in_fire() ) {
            return false;
        }
        for( int fi = 1; fi <= 3; ++fi ) {
            fire_data frd( fi );
            if( it.burn_amount( frd ) != 0.0f || frd.fuel_produced != 0.0f || frd.smoke_produced != 0.0f ) {
                return false;
            }
        }
        return !it.is_corpse() && !it.count_by_charges() && !it.is_craft();
    };
    for( const itype_id &t : inert_types ) {
        INFO( t.str() );
        CHECK( type_is_inert( item( t ) ) );
    }
    const field_type_id fire( "fd_fire" );
    printf( "\nsizeof( item ) %zu, sizeof( field_entry ) %zu, sizeof( field ) %zu\n", sizeof( item ),
            sizeof( field_entry ), sizeof( field ) );
    for( const int k : {
             0, inert
         } ) {
        build_burning_city( houses, 0 );
        map &here = get_map();
        int added = 0;
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, 0 );
                if( here.field_at( p ).find_field( fire ) ) {
                    for( int j = 0; j < k; ++j ) {
                        here.add_item( p, item( inert_types[( x + y + j ) % inert_types.size()] ) );
                        ++added;
                    }
                }
            }
        }
        rng_set_engine_seed( 777 );
        fire_fuel_summary::stats = fire_fuel_summary::counters();
        for( int t = 0; t < 10; ++t ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        std::vector<double> pf;
        // the fire fuel summary off and on, alternating turns (both leave
        // the same state, so this is one scene measured both ways)
        std::vector<double> pf_off;
        std::vector<double> pf_on;
        const bool summary_was = fire_fuel_summary::enabled;
        for( int t = 0; t < turns; ++t ) {
            const double c0 = thread_cpu_ms();
            here.process_fields();
            pf.push_back( thread_cpu_ms() - c0 );
            calendar::turn += 1_turns;
        }
        // blocks of 10 turns: the original walk renews every burning tile's
        // item stamp (i_at()), so the first turn of an "on" block rebuilds
        // every summary; it is left out
        for( int t = 0; t < 4 * turns; ++t ) {
            const bool on = ( t / 10 ) % 2 == 1;
            fire_fuel_summary::enabled = on;
            const double c0 = thread_cpu_ms();
            here.process_fields();
            const double ms = thread_cpu_ms() - c0;
            if( !on ) {
                pf_off.push_back( ms );
            } else if( t % 10 != 0 ) {
                pf_on.push_back( ms );
            }
            calendar::turn += 1_turns;
        }
        fire_fuel_summary::enabled = summary_was;
        // the burning tiles and their items now
        std::vector<tripoint_bub_ms> burning;
        size_t items = 0;
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, 0 );
                if( here.field_at( p ).find_field( fire ) ) {
                    burning.push_back( p );
                    items += here.i_at( p ).size();
                }
            }
        }
        // (a) the walk fire does today: every item on every burning tile
        std::vector<double> walk;
        std::vector<double> build;
        std::vector<double> cand_walk;
        std::vector<double> check;
        size_t candidates = 0;
        float sink = 0;
        for( int r = 0; r < 7; ++r ) {
            double c0 = thread_cpu_ms();
            for( const tripoint_bub_ms &p : burning ) {
                fire_data frd( 2 );
                for( const item &it : here.i_at( p ) ) {
                    if( !it.will_explode_in_fire() ) {
                        sink += it.burn_amount( frd );
                    }
                }
                sink += frd.fuel_produced;
            }
            walk.push_back( thread_cpu_ms() - c0 );
            // (b) building the summary: per tile the non-inert items, in order
            c0 = thread_cpu_ms();
            std::vector<std::vector<const item *>> summary( burning.size() );
            for( size_t j = 0; j < burning.size(); ++j ) {
                for( const item &it : here.i_at( burning[j] ) ) {
                    if( !type_is_inert( it ) ) {
                        summary[j].push_back( &it );
                    }
                }
            }
            build.push_back( thread_cpu_ms() - c0 );
            // (c) a turn with the summary: walk only the listed items
            c0 = thread_cpu_ms();
            candidates = 0;
            for( size_t j = 0; j < burning.size(); ++j ) {
                fire_data frd( 2 );
                for( const item *it : summary[j] ) {
                    if( !it->will_explode_in_fire() ) {
                        sink += it->burn_amount( frd );
                    }
                }
                candidates += summary[j].size();
                sink += frd.fuel_produced;
            }
            cand_walk.push_back( thread_cpu_ms() - c0 );
            // (d) tiles whose summary is empty: one counter read
            c0 = thread_cpu_ms();
            size_t empty = 0;
            for( const std::vector<const item *> &s : summary ) {
                empty += s.empty();
            }
            check.push_back( thread_cpu_ms() - c0 );
            sink += static_cast<float>( empty );
        }
        printf( "\nfuel summary, %d inert items added per burning tile (%d added): %zu burning tiles, %zu items on them, %zu not inert\n",
                k, added, burning.size(), items, candidates );
        printf( "  process_fields with fire: %.2f ms/turn (cpu median of %d)\n", median( pf ), turns );
        printf( "  alternating blocks of 10 turns, process_fields cpu median: summary off %.2f ms, on %.2f ms\n",
                median( pf_off ), median( pf_on ) );
        printf( "  fire fuel summary (CATA_NO_FIRE_FUEL_SUMMARY %s): reused %llu, rebuilt %llu, items skipped %llu\n",
                fire_fuel_summary::enabled ? "unset" : "set",
                static_cast<unsigned long long>( fire_fuel_summary::stats.reused ),
                static_cast<unsigned long long>( fire_fuel_summary::stats.rebuilt ),
                static_cast<unsigned long long>( fire_fuel_summary::stats.items_skipped ) );
        printf( "  walk every item (today):   %.3f ms\n", median( walk ) );
        printf( "  build summary (all tiles): %.3f ms   (a game rebuilds only tiles whose items changed)\n",
                median( build ) );
        printf( "  walk summary items only:   %.3f ms\n", median( cand_walk ) );
        printf( "  empty-summary checks:      %.4f ms   (sink %g)\n", median( check ),
                static_cast<double>( sink ) );
        fflush( stdout );
    }
}
