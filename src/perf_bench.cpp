#include "perf_bench.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_utility.h"
#include "character.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "debug.h"
#include "field.h"
#include "field_type.h"
#include "game.h"
#include "item.h"
#include "main_menu.h"
#include "map.h"
#include "map_memory.h"
#include "map_iterator.h"
#include "mod_manager.h"
#include "monster.h"
#include "mtype.h"
#include "overmapbuffer.h"
#include "point.h"
#include "rng.h"
#include "type_id.h"
#include "ui_manager.h"
#include "weather.h"
#include "weather_type.h"
#include "worldfactory.h"

#if defined(TILES)
#include "cata_tiles.h"
#include "sdl_wrappers.h"
#include "sdltiles.h"
#endif

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_cotton_patchwork( "cotton_patchwork" );
static const itype_id itype_rock( "rock" );

static const mod_id mod_dda( "dda" );

static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_zombie_child( "mon_zombie_child" );
static const mtype_id mon_zombie_cop( "mon_zombie_cop" );
static const mtype_id mon_zombie_dog( "mon_zombie_dog" );
static const mtype_id mon_zombie_fat( "mon_zombie_fat" );
static const mtype_id mon_zombie_tough( "mon_zombie_tough" );

static const trait_id trait_DEBUG_NODMG( "DEBUG_NODMG" );
static const trait_id trait_DEBUG_NOTEMP( "DEBUG_NOTEMP" );
static const trait_id trait_DEBUG_STAMINA( "DEBUG_STAMINA" );

static const weather_type_id weather_clear( "clear" );

namespace perf_bench
{

namespace detail
{
bool active = false;
std::array<int64_t, static_cast<size_t>( section::num )> totals_ns = {};
std::array<int, static_cast<size_t>( section::num )> depth = {};
} // namespace detail

namespace
{

constexpr size_t num_sections = static_cast<size_t>( section::num );
using section_array = std::array<int64_t, num_sections>;
using bench_clock = std::chrono::steady_clock;

const char *env( const char *name, const char *fallback )
{
    const char *const value = std::getenv( name );
    return value && *value ? value : fallback;
}

int env_int( const char *name, const int fallback )
{
    return std::atoi( env( name, std::to_string( fallback ).c_str() ) );
}

int64_t ns_since( const bench_clock::time_point &start )
{
    return std::chrono::duration_cast<std::chrono::nanoseconds>( bench_clock::now() - start ).count();
}

// Counters the instrumented SDL build publishes (tools/perf/sdl3_counters.patch).
// All zero with stock SDL.
struct sdl_counters {
    std::array<int64_t, 5> v = {};
    static constexpr std::array<const char *, 5> names = { {
            "draws", "flushes", "flush_ns", "targets", "cmds"
        }
    };
    static sdl_counters read() {
        sdl_counters ret;
#if defined(TILES)
        const SDL_PropertiesID props = SDL_GetGlobalProperties();
        for( size_t i = 0; i < names.size(); ++i ) {
            ret.v[i] = SDL_GetNumberProperty( props, ( std::string( "cata.perf." ) + names[i] ).c_str(), 0 );
        }
#endif
        return ret;
    }
};
constexpr std::array<const char *, 5> sdl_counters::names;

struct frame_row {
    int turn = 0;
    // turn: frame drawn by do_turn.  rebuild: same world, draw points rebuilt as
    // after a turn.  idle: same world, nothing changed (animation frame)
    const char *kind = "";
    int variant = 0;
    int64_t sim_ns = 0;
    section_array ns = {};
    int64_t gpu_wait_ns = 0;
    sdl_counters sdl;
    int64_t pixels_differing = -1;
    int max_channel_delta = -1;
};

struct bench_state {
    int warmup = 10;
    int turns = 100;
    int reps = 2;
    bool parity = false;
    std::string dump_dir;
    std::vector<int> variants;
    int turn = 0;
    bool recording = false;
    // time spent inside scripted_action, none of it simulation
    int64_t excluded_ns = 0;
    point_rel_ms heading = point_rel_ms::east;
    std::vector<frame_row> rows;
    std::vector<uint64_t> state_hashes;
    std::map<int, uint64_t> frame_hashes;
};
std::unique_ptr<bench_state> bench;

// Let queued GPU work finish between timed frames, so that a software
// rasterizer's threads do not compete with the next frame's CPU work.  The wait
// is a lower bound for raster time, not part of any CPU section.
int64_t drain_gpu()
{
    const bench_clock::time_point start = bench_clock::now();
#if defined(TILES)
    perf_bench_wait_for_gpu();
#endif
    return ns_since( start );
}

void apply_variant( const int variant )
{
    // no rendering experiments yet: every variant draws the same
    static_cast<void>( variant );
}

template<typename F>
frame_row measure_frame( const char *kind, const int variant, F &&draw )
{
    frame_row row;
    row.turn = bench->turn;
    row.kind = kind;
    row.variant = variant;
    const section_array before = detail::totals_ns;
    const sdl_counters sdl_before = sdl_counters::read();
    draw();
    for( size_t i = 0; i < num_sections; ++i ) {
        row.ns[i] = detail::totals_ns[i] - before[i];
    }
    row.sdl = sdl_counters::read();
    for( size_t i = 0; i < row.sdl.v.size(); ++i ) {
        row.sdl.v[i] -= sdl_before.v[i];
    }
    row.gpu_wait_ns = drain_gpu();
    return row;
}

void draw_world( const bool rebuild_points )
{
#if defined(TILES)
    if( rebuild_points ) {
        tilecontext->set_draw_cache_dirty();
    }
#else
    static_cast<void>( rebuild_points );
#endif
    g->invalidate_main_ui_adaptor();
    ui_manager::redraw_invalidated();
    refresh_display();
}

void mix( uint64_t &hash, const uint64_t value )
{
    hash ^= value + 0x9e3779b97f4a7c15ULL + ( hash << 6 ) + ( hash >> 2 );
}

// identifies the simulated state, to prove two runs simulated the same thing
uint64_t hash_world()
{
    uint64_t hash = 0;
    const tripoint_abs_ms where = get_avatar().pos_abs();
    mix( hash, where.x() );
    mix( hash, where.y() );
    uint64_t critters = 0;
    for( const monster &critter : g->all_monsters() ) {
        // order independent
        uint64_t one = std::hash<std::string> {}( critter.type->id.str() );
        mix( one, critter.pos_abs().x() );
        mix( one, critter.pos_abs().y() );
        mix( one, critter.get_hp() );
        critters += one;
    }
    mix( hash, critters );
    map &here = get_map();
    uint64_t fields = 0;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        for( const auto &f : here.field_at( p ) ) {
            fields += f.second.get_field_intensity() * ( 1 + p.x() + 1000 * p.y() );
        }
    }
    mix( hash, fields );
    // map memory is written by drawing
    for( const tripoint_bub_ms &p : here.points_on_zlevel( where.z() ) ) {
        const memorized_tile &mt = get_avatar().get_memorized_tile( here.get_abs( p ) );
        mix( hash, std::hash<std::string> {}( mt.get_ter_id() ) );
        mix( hash, mt.get_ter_subtile() );
        mix( hash, mt.get_ter_rotation() );
        mix( hash, std::hash<std::string> {}( mt.get_dec_id() ) );
        mix( hash, mt.get_dec_subtile() );
        mix( hash, mt.get_dec_rotation() );
    }
    return hash;
}

#if defined(TILES)
void compare_variants()
{
    std::vector<uint32_t> reference;
    const cata_default_random_engine engine = rng_get_engine();
    for( const int variant : bench->variants ) {
        apply_variant( variant );
        rng_get_engine() = engine;
        frame_row row = measure_frame( "parity", variant, []() {
            draw_world( true );
        } );
        std::vector<uint32_t> pixels;
        if( !read_display_buffer( pixels ) ) {
            std::cerr << "perf_bench: cannot read the display buffer\n";
            return;
        }
        if( !bench->dump_dir.empty() && bench->turn % 25 == 0 ) {
            save_screenshot( bench->dump_dir + "/turn" + std::to_string( bench->turn ) + "_v" +
                             std::to_string( variant ) + ".png" );
        }
        if( reference.empty() ) {
            // compared between builds, where the variants cannot be
            uint64_t &frame_hash = bench->frame_hashes[bench->turn];
            for( const uint32_t pixel : pixels ) {
                mix( frame_hash, pixel );
            }
            reference = std::move( pixels );
            continue;
        }
        row.pixels_differing = 0;
        row.max_channel_delta = 0;
        size_t first = 0;
        for( size_t i = 0; i < pixels.size() && i < reference.size(); ++i ) {
            if( pixels[i] == reference[i] ) {
                continue;
            }
            first = row.pixels_differing == 0 ? i : first;
            ++row.pixels_differing;
            for( int shift = 0; shift < 32; shift += 8 ) {
                const int a = ( pixels[i] >> shift ) & 0xff;
                const int b = ( reference[i] >> shift ) & 0xff;
                row.max_channel_delta = std::max( row.max_channel_delta, std::abs( a - b ) );
            }
        }
        if( row.pixels_differing > 0 ) {
            std::cerr << "perf_bench: turn " << bench->turn << " variant " << variant << ": "
                      << row.pixels_differing << " pixels differ, the first at index " << first << "\n";
        }
        bench->rows.push_back( row );
    }
}
#endif

bool can_enter( const tripoint_bub_ms &p )
{
    map &here = get_map();
    return here.inbounds( p ) && here.passable( p ) && !here.veh_at( p ) &&
           !get_creature_tracker().creature_at( p ) &&
           !here.has_flag( ter_furn_flag::TFLAG_SWIMMABLE, p );
}

// Walk east, sliding round obstacles and turning back at dead ends.  Uses
// place_player, which shifts the map as walking does but asks no questions.
void step_player()
{
    avatar &you = get_avatar();
    const tripoint_bub_ms from = you.pos_bub();
    for( int attempt = 0; attempt < 2; ++attempt ) {
        for( const point_rel_ms &d : {
                 bench->heading, bench->heading + point::north, bench->heading + point::south
             } ) {
            if( can_enter( from + d ) ) {
                g->place_player( from + d );
                you.set_moves( 0 );
                return;
            }
        }
        for( const point &d : {
                 point::north, point::south
             } ) {
            if( attempt == 1 && can_enter( from + d ) ) {
                g->place_player( from + d );
                you.set_moves( 0 );
                return;
            }
        }
        bench->heading = point_rel_ms( -bench->heading.x(), 0 );
    }
    you.set_moves( 0 );
}

std::vector<tripoint_bub_ms> shuffled_points( const int min_dist, const int max_dist )
{
    const tripoint_bub_ms center = get_avatar().pos_bub();
    std::vector<tripoint_bub_ms> points;
    for( const tripoint_bub_ms &p : get_map().points_in_radius( center, max_dist ) ) {
        if( square_dist( p, center ) >= min_dist ) {
            points.push_back( p );
        }
    }
    std::shuffle( points.begin(), points.end(), rng_get_engine() );
    return points;
}

void build_scene( const unsigned int seed, const bool night )
{
    avatar &you = get_avatar();
    map &here = get_map();

    for( const trait_id &t : {
             trait_DEBUG_NODMG, trait_DEBUG_NOTEMP, trait_DEBUG_STAMINA
         } ) {
        you.set_mutation( t );
    }
    g->safe_mode = SAFE_MODE_OFF;

    // move to the centre of the nearest city
    const city_reference nearest = overmap_buffer.closest_city( here.get_abs_sub() );
    if( nearest ) {
        g->place_player_overmap( project_to<coords::omt>( nearest.abs_sm_pos ) );
    }
    calendar::turn = calendar::turn - time_past_midnight( calendar::turn ) +
                     ( night ? 23_hours : 12_hours );
    get_weather().weather_override = weather_clear;
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();

    rng_set_engine_seed( seed );
    for( const tripoint_bub_ms &p : closest_points_first( you.pos_bub(), 40 ) ) {
        if( can_enter( p ) && here.is_outside( p ) ) {
            g->place_player( p );
            break;
        }
    }

    const std::array<mtype_id, 6> monsters = { {
            mon_zombie, mon_zombie_fat, mon_zombie_tough, mon_zombie_dog, mon_zombie_child, mon_zombie_cop
        }
    };
    int placed = 0;
    for( const tripoint_bub_ms &p : shuffled_points( 6, 45 ) ) {
        if( placed >= 120 ) {
            break;
        }
        if( can_enter( p ) && g->place_critter_at( monsters[placed % monsters.size()], p ) ) {
            ++placed;
        }
    }
    const std::array<itype_id, 5> items = { {
            itype_2x4, itype_rock, itype_cotton_patchwork, itype_backpack, itype_can_beans
        }
    };
    int dropped = 0;
    for( const tripoint_bub_ms &p : shuffled_points( 1, 45 ) ) {
        if( dropped >= 600 ) {
            break;
        }
        if( here.passable( p ) && !here.veh_at( p ) ) {
            here.add_item_or_charges( p, item( items[dropped % items.size()], calendar::turn ) );
            ++dropped;
        }
    }
    // set nearby building interiors alight, plus a few open fires on the way
    int fires = 0;
    for( const tripoint_bub_ms &p : shuffled_points( 5, 30 ) ) {
        if( fires >= 40 ) {
            break;
        }
        if( here.passable( p ) && ( !here.is_outside( p ) || fires % 4 == 0 ) ) {
            here.add_item_or_charges( p, item( itype_2x4, calendar::turn ) );
            here.add_field( p, fd_fire, 3 );
            ++fires;
        }
    }
    std::cerr << "perf_bench: scene has " << placed << " placed monsters, " << dropped << " items, "
              << fires << " fires at " << to_string( calendar::turn ) << "\n";
}

bool write_csv( const std::string &path )
{
    std::ofstream out( path );
    out << "turn,kind,variant,sim_us,ui_us,tiles_us,points_us,lightmap_us,layers_us,memorize_us,"
        "refresh_us,present_us,gpu_wait_us";
    for( const char *name : sdl_counters::names ) {
        out << ",sdl_" << name;
    }
    out << ",pixels_differing,max_channel_delta,world_hash,frame_hash\n";
    for( const frame_row &r : bench->rows ) {
        out << r.turn << ',' << r.kind << ',' << r.variant << ',' << r.sim_ns / 1000.0;
        for( const int64_t ns : r.ns ) {
            out << ',' << ns / 1000.0;
        }
        out << ',' << r.gpu_wait_ns / 1000.0;
        for( const int64_t v : r.sdl.v ) {
            out << ',' << v;
        }
        out << ',' << r.pixels_differing << ',' << r.max_channel_delta << ','
            << ( static_cast<size_t>( r.turn ) < bench->state_hashes.size() ?
                 bench->state_hashes[r.turn] : 0 ) << ','
            << bench->frame_hashes[r.turn] << '\n';
    }
    return static_cast<bool>( out );
}

} // namespace

bench_clock::time_point animation_now()
{
    if( detail::active && bench ) {
        // one second per turn from a fixed origin
        return bench_clock::time_point( std::chrono::seconds( 1000 + bench->turn ) );
    }
    return bench_clock::now();
}

bool requested()
{
    static const bool ret = std::getenv( "CATA_PERF_BENCH" ) != nullptr;
    return ret;
}

bool scripted_action()
{
    const bench_clock::time_point start = bench_clock::now();
    // As get_player_input: the frame ui_manager::redraw just built is shown,
    // then animation frames follow until a key arrives.
    get_map().update_visibility_cache( get_avatar().posz() );
    refresh_display();
    if( bench->recording ) {
        // the turn's own frame: everything in it was timed since do_turn began
        bench->rows.back().gpu_wait_ns = drain_gpu();
        const section_array turn_totals = detail::totals_ns;
        // drawing may draw random numbers; the simulation must not notice
        const cata_default_random_engine engine = rng_get_engine();
        // Alternate which variant goes first so neither always finds warm caches
        std::vector<int> order = bench->variants;
        for( int rep = 0; rep < bench->reps; ++rep ) {
            for( const int variant : order ) {
                apply_variant( variant );
                bench->rows.push_back( measure_frame( "rebuild", variant, []() {
                    draw_world( true );
                } ) );
                bench->rows.push_back( measure_frame( "idle", variant, []() {
                    draw_world( false );
                } ) );
            }
            std::reverse( order.begin(), order.end() );
        }
#if defined(TILES)
        if( bench->parity ) {
            compare_variants();
        }
#endif
        apply_variant( bench->variants.front() );
        // the extra frames belong to their own rows, not to the turn's
        detail::totals_ns = turn_totals;
        rng_get_engine() = engine;
    }
    bench->excluded_ns += ns_since( start );
    step_player();
    return true;
}

int run()
{
    bench = std::make_unique<bench_state>();
    bench->warmup = env_int( "CATA_BENCH_WARMUP", bench->warmup );
    bench->turns = env_int( "CATA_BENCH_TURNS", bench->turns );
    bench->reps = env_int( "CATA_BENCH_REPS", bench->reps );
    bench->parity = env_int( "CATA_BENCH_PARITY", 0 ) != 0;
    bench->dump_dir = env( "CATA_BENCH_DUMP", "" );
    // comma separated bit sets, see apply_variant
    for( const std::string &v : string_split( std::string( env( "CATA_BENCH_VARIANTS", "0" ) ),
            ',' ) ) {
        bench->variants.push_back( std::atoi( v.c_str() ) );
    }
    const unsigned int seed = env_int( "CATA_BENCH_SEED", 12345 );
    const bool night = std::strcmp( env( "CATA_BENCH_SCENE", "day" ), "night" ) == 0;
    const std::string csv = env( "CATA_BENCH_CSV", "/tmp/cdda_perf.csv" );

    rng_set_engine_seed( seed );
    WORLD *const world = world_generator->make_new_world( "perf_bench", { mod_dda } );
    world_generator->set_active_world( world );
    if( !main_menu::start_game_now() ) {
        std::cerr << "perf_bench: cannot start a game\n";
        return 1;
    }
    build_scene( seed, night );

    shared_ptr_fast<ui_adaptor> ui = g->create_or_get_main_ui_adaptor();
    detail::active = true;
    apply_variant( bench->variants.front() );
    for( int i = -bench->warmup; i < bench->turns; ++i ) {
        bench->recording = i >= 0;
        bench->turn = std::max( i, 0 );
        const size_t turn_row = bench->rows.size();
        if( bench->recording ) {
            frame_row row;
            row.turn = i;
            row.kind = "turn";
            row.variant = bench->variants.front();
            bench->rows.push_back( row );
            bench->state_hashes.push_back( hash_world() );
        }
        const section_array before = detail::totals_ns;
        bench->excluded_ns = 0;
        const bench_clock::time_point start = bench_clock::now();
        const bool over = g->do_turn();
        const int64_t turn_ns = ns_since( start );
        if( over ) {
            std::cerr << "perf_bench: the game ended early, at turn " << i << "\n";
            return 1;
        }
        if( bench->recording ) {
            frame_row &row = bench->rows[turn_row];
            for( size_t s = 0; s < num_sections; ++s ) {
                row.ns[s] = detail::totals_ns[s] - before[s];
            }
            row.sim_ns = turn_ns - bench->excluded_ns - row.ns[static_cast<size_t>( section::ui )];
        }
    }
    detail::active = false;
    if( !write_csv( csv ) ) {
        std::cerr << "perf_bench: cannot write " << csv << "\n";
        return 1;
    }
    std::cerr << "perf_bench: wrote " << bench->rows.size() << " rows to " << csv << "\n";
    return 0;
}

} // namespace perf_bench
