#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <map>
#include <numeric>
#include <string>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "field.h"
#include "field_perf_probe.h"
#include "field_type.h"
#include "fire_burn.h"
#include "fire_fuel.h"
#include "game.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "options_helpers.h"
#include "overmapbuffer.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "submap.h"
#include "type_id.h"
#include "weather.h"

// A synthetic burning city for measuring map::process_fields(): a grid of
// brick houses with flat roofs (empty windows, open doors), every interior
// tile alight over two 2x4s, burning debris on a quarter of the streets and
// dust (rubble) on a third of them. Gas (smoke, hot air) builds up during a
// warm-up, then process_fields() is timed alone.
//
//   ./tests/cata_test "perf_fields_city"
//
// CATA_PERF_CITY_SIZES=2,4,6,8,10  houses per side (N-scaling, fitted k)
// CATA_PERF_CITY_WARMUP=40         unmeasured turns first
// CATA_PERF_CITY_TURNS=30          measured turns
// CATA_PERF_CITY_WIND=0            wind speed (direction 100 degrees)
// CATA_PERF_CITY_PROBE=1           also print the per-type / per-phase breakdown
// CATA_PERF_FIELD_REFERENCE=1      run the original field code (kill switch)
// CATA_PERF_FIELD_ALTERNATE=1      odd turns reference, even turns fast, same scene
// CATA_PERF_FLAT_ALTERNATE=1       blocks of 10 turns, the bubble's fields in
//                                  std::maps / field_blocks (flat fields) in turn
// CATA_PERF_CITY_GAS_ONLY=1        put the fires out after the warm-up (gas only)
// CATA_PERF_SWITCH_ALTERNATE=name  blocks of 10 turns with the named exact
//                                  fast path off / on in turn (same printout
//                                  as CATA_PERF_FLAT_ALTERNATE); names:
//                                  hot_unbreakable, fuel_summary
// CATA_PERF_CITY_WHATIF=hot_air    estimate: no hot air is created (whole run)
// CATA_PERF_CITY_WHATIF=gas        estimate: gas entries skip their processors
// CATA_PERF_CITY_WHATIF=puffs2     estimate: 2 hot air puffs per fire instead of 5
//                                  (both change the simulation: timing only)

// shared with field_process_equivalence_test.cpp
void build_burning_city( int houses, int windspeed );
uint64_t burning_city_digest();

static const field_type_str_id field_fd_dust( "fd_dust" );
static const field_type_str_id field_fd_fire( "fd_fire" );

static const itype_id itype_2x4( "2x4" );

static const oter_str_id oter_field( "field" );
static const oter_str_id oter_open_air( "open_air" );
static const oter_str_id oter_solid_earth( "solid_earth" );

static const ter_str_id ter_t_brick_wall( "t_brick_wall" );
static const ter_str_id ter_t_door_o( "t_door_o" );
static const ter_str_id ter_t_flat_roof( "t_flat_roof" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_pavement( "t_pavement" );
static const ter_str_id ter_t_window_empty( "t_window_empty" );

namespace
{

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

} // namespace

// Builds the city with `houses` x `houses` houses. Public so the equivalence
// test can reuse it.
void build_burning_city( int houses, int windspeed )
{
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 3 );
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        clear_fields( z );
    }
    clear_vehicles();
    set_time_to_day();
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    get_scent().reset();
    calendar::turn = calendar::turn_zero + 2_days + 12_hours;
    // Local wind depends on the overmap terrain (forest halves it). The
    // bubble sits wherever earlier tests left it, so make the terrain under
    // it the same every time.
    {
        const tripoint_abs_omt omt0 = project_to<coords::omt>( here.get_abs_sub() );
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            for( int dx = -1; dx <= MAPSIZE / 2 + 1; ++dx ) {
                for( int dy = -1; dy <= MAPSIZE / 2 + 1; ++dy ) {
                    overmap_buffer.ter_set( tripoint_abs_omt( omt0.x() + dx, omt0.y() + dy, z ),
                                            ( z == 0 ? oter_field : ( z > 0 ? oter_open_air : oter_solid_earth ) ).id() );
                }
            }
        }
    }
    weather_manager &weather = get_weather();
    weather.windspeed = windspeed;
    weather.winddirection = 100;

    const tripoint_bub_ms avatar_pos = get_avatar().pos_bub();
    const auto near_avatar = [&]( const tripoint_bub_ms & p ) {
        return std::abs( p.x() - avatar_pos.x() ) <= 2 && std::abs( p.y() - avatar_pos.y() ) <= 2 &&
               p.z() == avatar_pos.z();
    };
    const int pitch = 12;
    const int origin = ( MAPSIZE_X - houses * pitch ) / 2;
    // streets everywhere in the city area
    for( int x = origin - 2; x < origin + houses * pitch; ++x ) {
        for( int y = origin - 2; y < origin + houses * pitch; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            if( !here.inbounds( p ) ) {
                continue;
            }
            here.ter_set( p, ter_t_pavement );
        }
    }
    int n = 0;
    for( int hx = 0; hx < houses; ++hx ) {
        for( int hy = 0; hy < houses; ++hy ) {
            const int x0 = origin + hx * pitch;
            const int y0 = origin + hy * pitch;
            for( int dx = 0; dx < 10; ++dx ) {
                for( int dy = 0; dy < 10; ++dy ) {
                    const tripoint_bub_ms p( x0 + dx, y0 + dy, 0 );
                    const bool edge = dx == 0 || dy == 0 || dx == 9 || dy == 9;
                    here.ter_set( p + tripoint::above, ter_t_flat_roof );
                    if( edge ) {
                        ter_str_id t = ter_t_brick_wall;
                        if( ( dy == 0 || dy == 9 ) && ( dx == 3 || dx == 6 ) ) {
                            t = ter_t_window_empty;
                        } else if( dx == 0 && dy == 5 ) {
                            t = ter_t_door_o;
                        }
                        here.ter_set( p, t );
                        continue;
                    }
                    here.ter_set( p, ter_t_floor );
                    if( near_avatar( p ) ) {
                        continue;
                    }
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_item( p, item( itype_2x4 ) );
                    here.add_field( p, field_fd_fire, 1 + ( dx * 7 + dy + n ) % 3 );
                }
            }
            ++n;
        }
    }
    // streets: burning debris on a quarter, dust on a third
    for( int x = origin - 2; x < origin + houses * pitch; ++x ) {
        for( int y = origin - 2; y < origin + houses * pitch; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            if( !here.inbounds( p ) || here.ter( p ) != ter_t_pavement || near_avatar( p ) ) {
                continue;
            }
            const int h = ( x * 31 + y * 17 ) % 12;
            if( h < 3 ) {
                here.add_item( p, item( itype_2x4 ) );
                here.add_field( p, field_fd_fire, 1 + h % 2 );
            } else if( h < 7 ) {
                here.add_field( p, field_fd_dust, h == 6 ? 2 : 1 );
            }
        }
    }
    here.build_map_cache( 0, true );
}

// Order-sensitive digest of every field on every z-level plus the next roll.
uint64_t burning_city_digest()
{
    map &here = get_map();
    uint64_t h = 1469598103934665603ULL;
    const auto mix = [&h]( uint64_t v ) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                mix( static_cast<uint64_t>( p.x() * 1000 + p.y() * 10 + z ) );
                mix( static_cast<uint64_t>( fe.first.to_i() ) );
                mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
            }
        }
    }
    return h;
}

namespace
{

struct census {
    std::map<std::string, int> per_type;
    // type -> "intensity/out|in" -> count
    std::map<std::string, std::map<std::string, int>> detail;
    std::map<int, int> per_z;
    int entries = 0;
    int tiles = 0;
};

census take_census()
{
    census c;
    map &here = get_map();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            bool any = false;
            for( const auto &fe : here.field_at( p ) ) {
                any = true;
                c.per_type[fe.first.id().str()]++;
                c.detail[fe.first.id().str()][std::to_string( fe.second.get_field_intensity() ) +
                                              ( here.is_outside( p ) ? "/out" : "/in" )]++;
                c.per_z[z]++;
                c.entries++;
            }
            c.tiles += any;
        }
    }
    return c;
}

// CPU time of this thread: unlike wall time, not inflated when the machine
// is busy and the thread waits for a core.
double thread_cpu_ms()
{
    timespec ts{};
    clock_gettime( CLOCK_THREAD_CPUTIME_ID, &ts );
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

void set_bubble_flat( bool flat )
{
    set_flat_fields_enabled( flat );
    map &here = get_map();
    const tripoint_abs_sm origin = here.get_abs_sub();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                submap *sm = MAPBUFFER.lookup_submap( tripoint_abs_sm( origin.x() + x, origin.y() + y, z ) );
                if( sm != nullptr ) {
                    sm->set_flat_fields( flat );
                }
            }
        }
    }
}

double median( std::vector<double> v )
{
    std::sort( v.begin(), v.end() );
    return v.empty() ? 0.0 : v[v.size() / 2];
}

double fit_exponent( const std::vector<std::pair<double, double>> &pts )
{
    double mx = 0;
    double my = 0;
    for( const auto &p : pts ) {
        mx += p.first;
        my += p.second;
    }
    mx /= pts.size();
    my /= pts.size();
    double sxy = 0;
    double sxx = 0;
    for( const auto &p : pts ) {
        sxy += ( p.first - mx ) * ( p.second - my );
        sxx += ( p.first - mx ) * ( p.first - mx );
    }
    return sxx > 0 ? sxy / sxx : 0;
}

} // namespace

TEST_CASE( "perf_fields_city", "[.][perf][fields]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const std::vector<int> sizes = env_list( "CATA_PERF_CITY_SIZES", { 2, 4, 6, 8, 10 } );
    const int warmup = env_int( "CATA_PERF_CITY_WARMUP", 40 );
    const int turns = env_int( "CATA_PERF_CITY_TURNS", 30 );
    const int wind = env_int( "CATA_PERF_CITY_WIND", 0 );
    const bool want_probe = std::getenv( "CATA_PERF_CITY_PROBE" ) != nullptr;
    const bool reference = std::getenv( "CATA_PERF_FIELD_REFERENCE" ) != nullptr;
    const bool alternate = std::getenv( "CATA_PERF_FIELD_ALTERNATE" ) != nullptr;
    const bool flat_alternate = std::getenv( "CATA_PERF_FLAT_ALTERNATE" ) != nullptr;
    const char *const switch_name = std::getenv( "CATA_PERF_SWITCH_ALTERNATE" );
    const bool switch_alternate = switch_name != nullptr;
    const auto set_switch = [switch_name]( bool on ) {
        if( std::string( switch_name ) == "hot_unbreakable" ) {
            fire_fast_paths::hot_unbreakable = on;
        } else if( std::string( switch_name ) == "fuel_summary" ) {
            fire_fuel_summary::enabled = on;
        }
    };
    std::vector<std::pair<double, double>> fit;
    printf( "\n%-8s %8s %8s %8s %10s %10s %10s %10s %18s\n", "houses", "fire", "entries", "tiles",
            "ms/turn", "cpu med", "max ms", "us/entry", "digest" );
    const char *whatif = std::getenv( "CATA_PERF_CITY_WHATIF" );
    field_perf_probe whatif_probe;
    whatif_probe.timing = false;
    if( whatif ) {
        whatif_probe.what_if_no_hot_air = std::string( whatif ) == "hot_air";
        whatif_probe.what_if_no_gas_processing = std::string( whatif ) == "gas";
        if( std::string( whatif ).rfind( "puffs", 0 ) == 0 ) {
            whatif_probe.what_if_hot_air_puffs = std::atoi( whatif + 5 );
        }
        printf( "what-if run: %s (changes the simulation; timing only)\n", whatif );
    }
    for( const int houses : sizes ) {
        build_burning_city( houses, wind );
        map &here = get_map();
        set_field_fast_paths_enabled( !reference );
        set_field_perf_probe( whatif ? &whatif_probe : nullptr );
        rng_set_engine_seed( 4242 );
        for( int t = 0; t < warmup; ++t ) {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        if( std::getenv( "CATA_PERF_CITY_GAS_ONLY" ) ) {
            for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
                    if( here.get_field( p, field_fd_fire ) ) {
                        here.remove_field( p, field_fd_fire );
                    }
                }
            }
        }
        const census c = take_census();
        std::vector<double> ms;
        std::vector<double> cpu;
        std::vector<double> ms_ref;
        std::vector<double> ms_fast;
        std::vector<double> ms_map;
        std::vector<double> ms_flat;
        for( int t = 0; t < turns; ++t ) {
            if( alternate ) {
                set_field_fast_paths_enabled( t % 2 == 0 );
            }
            if( flat_alternate && t % 10 == 0 ) {
                set_bubble_flat( ( t / 10 ) % 2 == 1 );
            }
            if( switch_alternate && t % 10 == 0 ) {
                set_switch( ( t / 10 ) % 2 == 1 );
            }
            const double c0 = thread_cpu_ms();
            const auto t0 = std::chrono::steady_clock::now();
            here.process_fields();
            ms.push_back( std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                          t0 ).count() );
            cpu.push_back( thread_cpu_ms() - c0 );
            ( t % 2 == 0 ? ms_fast : ms_ref ).push_back( cpu.back() );
            if( flat_alternate || switch_alternate ) {
                ( ( t / 10 ) % 2 == 1 ? ms_flat : ms_map ).push_back( cpu.back() );
            }
            calendar::turn += 1_turns;
        }
        set_field_fast_paths_enabled( !reference );
        const double mean = std::accumulate( ms.begin(), ms.end(), 0.0 ) / ms.size();
        const double mx = *std::max_element( ms.begin(), ms.end() );
        const int fires = c.per_type.count( "fd_fire" ) ? c.per_type.at( "fd_fire" ) : 0;
        const uint64_t digest = burning_city_digest() ^ static_cast<uint64_t>( rng( 0, 1 << 30 ) );
        const double cpu_med = median( cpu );
        printf( "%-8d %8d %8d %8d %10.3f %10.3f %10.3f %10.3f %18llx\n", houses, fires, c.entries,
                c.tiles, mean, cpu_med, mx, cpu_med * 1000.0 / std::max( 1, c.entries ),
                static_cast<unsigned long long>( digest ) );
        if( flat_alternate || switch_alternate ) {
            if( flat_alternate ) {
                set_bubble_flat( true );
            }
            if( switch_alternate ) {
                set_switch( true );
            }
            printf( "  alternating blocks of 10 turns (cpu median): %s %.3f ms, %s %.3f ms, on/off %.3f\n",
                    flat_alternate ? "std::map storage" : "switch off", median( ms_map ),
                    flat_alternate ? "flat fields" : "switch on", median( ms_flat ),
                    median( ms_flat ) / median( ms_map ) );
            const auto pct = []( std::vector<double> v, double q ) {
                std::sort( v.begin(), v.end() );
                return v.empty() ? 0.0 : v[std::min( v.size() - 1, static_cast<size_t>( q * v.size() ) )];
            };
            for( const auto &e : {
                     std::make_pair( flat_alternate ? "std::map" : "off", &ms_map ), std::make_pair( flat_alternate ? "flat" : "on", &ms_flat )
                 } ) {
                printf( "    %-8s p50 %.3f  p95 %.3f  p99 %.3f  max %.3f ms (%zu turns)\n", e.first,
                        pct( *e.second, 0.5 ), pct( *e.second, 0.95 ), pct( *e.second, 0.99 ),
                        *std::max_element( e.second->begin(), e.second->end() ), e.second->size() );
            }
        }
        if( alternate ) {
            const double r = median( ms_ref );
            const double f = median( ms_fast );
            printf( "  alternating turns (cpu median): %s off %.3f ms, on %.3f ms, on/off %.3f\n",
                    "fast paths", r, f, f / r );
        }
        fit.emplace_back( std::log( static_cast<double>( std::max( 1, c.entries ) ) ),
                          std::log( cpu_med ) );
        if( want_probe ) {
            printf( "  census:" );
            for( const auto &e : c.per_type ) {
                printf( " %s=%d", e.first.c_str(), e.second );
            }
            for( const auto &t : c.detail ) {
                printf( "\n    %s:", t.first.c_str() );
                for( const auto &e : t.second ) {
                    printf( " %s=%d", e.first.c_str(), e.second );
                }
            }
            printf( "\n  per z:" );
            for( const auto &e : c.per_z ) {
                printf( " z%d=%d", e.first, e.second );
            }
            printf( "\n" );
            field_perf_probe probe;
            probe.what_if_no_hot_air = whatif_probe.what_if_no_hot_air;
            probe.what_if_no_gas_processing = whatif_probe.what_if_no_gas_processing;
            probe.what_if_hot_air_puffs = whatif_probe.what_if_hot_air_puffs;
            set_field_perf_probe( &probe );
            for( int t = 0; t < turns; ++t ) {
                here.process_fields();
                calendar::turn += 1_turns;
            }
            set_field_perf_probe( whatif ? &whatif_probe : nullptr );
            const double total = probe.total_ns / 1e6 / probe.calls;
            printf( "  probe on: %.3f ms/turn; submaps %.1f, tiles scanned %.0f, with fields %.0f per turn\n",
                    total, probe.submaps / static_cast<double>( probe.calls ),
                    probe.tiles_scanned / static_cast<double>( probe.calls ),
                    probe.tiles_with_fields / static_cast<double>( probe.calls ) );
            printf( "  %-16s %9s %9s %9s %11s %11s %8s %8s\n", "type", "entries", "newborn", "removed",
                    "process ms", "decay ms", "proc ns", "dec ns" );
            int64_t sum_ns = 0;
            for( size_t i = 0; i < probe.types.size(); ++i ) {
                const field_perf_probe::per_type &s = probe.types[i];
                if( s.entries + s.newborn + s.removed == 0 ) {
                    continue;
                }
                sum_ns += s.process_ns + s.decay_ns;
                const double calls = static_cast<double>( probe.calls );
                printf( "  %-16s %9.0f %9.0f %9.0f %11.3f %11.3f %8.0f %8.0f\n",
                        field_type_id( static_cast<int>( i ) ).id().str().c_str(), s.entries / calls,
                        s.newborn / calls, s.removed / calls, s.process_ns / 1e6 / calls, s.decay_ns / 1e6 / calls,
                        s.entries ? static_cast<double>( s.process_ns ) / s.entries : 0.0,
                        s.entries ? static_cast<double>( s.decay_ns ) / s.entries : 0.0 );
            }
            printf( "  timed in entries: %.3f ms/turn; rest (scan, newborn, removal, timer overhead): %.3f\n",
                    sum_ns / 1e6 / probe.calls, total - sum_ns / 1e6 / probe.calls );
        }
        set_field_perf_probe( nullptr );
        fflush( stdout );
    }
    if( fit.size() >= 2 ) {
        printf( "fitted exponent k (process_fields ms ~ field entries^k): %.2f\n", fit_exponent( fit ) );
    }
    set_field_fast_paths_enabled( true );
}
