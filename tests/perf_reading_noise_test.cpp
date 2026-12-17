// Reading in a noisy world: the avatar reads a book (real ACT_READ, continuous) in a closed
// concrete room while the full simulation runs every turn. Noise sources can be combined:
//
//   ./tests/cata_test "perf_reading_noise"
//
// CATA_PERF_RN_CASES  comma list of cases to run (default: all), from
//                     quiet, rain, engine, fire, monsters20, monsters100, horde, npcs, all
// CATA_PERF_RN_TURNS  turns per case (default 600)
// CATA_PERF_MIN_PCT   cata_timer breakdown cutoff (default 1.0)
//
// Prints ms/turn and the per-phase breakdown, plus whether reading was interrupted and when.

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "character_id.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "field.h"
#include "game.h"
#include "horde_map.h"
#include "item.h"
#include "item_location.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "options_helpers.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "perf.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "reading_noise_scene.h"
#include "scent_map.h"
#include "sound_fire_memo.h"
#include "sounds.h"
#include "type_id.h"
#include "vehicle.h"
#include "vpart_position.h"
#include "weather.h"
#include "weather_decay_switch.h"

static const activity_id ACT_READ( "ACT_READ" );
static const field_type_str_id field_fd_fire( "fd_fire" );
static const itype_id itype_SICP( "SICP" );
static const ter_str_id ter_t_concrete_wall( "t_concrete_wall" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_wall_wood( "t_wall_wood" );
static const ter_str_id ter_t_pavement( "t_pavement" );
static const furn_str_id furn_f_bookcase( "f_bookcase" );
static const furn_str_id furn_f_table( "f_table" );
static const vproto_id vehicle_prototype_car( "car" );
static const weather_type_id weather_thunder( "thunder" );
static const weather_type_id weather_clear( "clear" );

namespace reading_noise
{

bool scene_config::any() const
{
    return rain || engine || fire || monsters > 0 || horde || npcs > 0;
}

std::string scene_config::name() const
{
    std::string s;
    auto add = [&s]( const std::string & p ) {
        s += s.empty() ? p : "+" + p;
    };
    if( rain ) {
        add( "rain" );
    }
    if( engine ) {
        add( "engine" );
    }
    if( fire ) {
        add( "fire" );
    }
    if( monsters > 0 ) {
        add( "monsters" + std::to_string( monsters ) );
    }
    if( horde ) {
        add( "horde" );
    }
    if( npcs > 0 ) {
        add( "npcs" + std::to_string( npcs ) );
    }
    return s.empty() ? "quiet" : s;
}

// Ids, not pointers: the game unloads and reloads NPC objects (e.g. g->reload_npcs() from
// overmap NPC movement), which leaves raw npc pointers dangling.
static std::vector<character_id> talking_npcs;
static item_location reader_book;

void build( const scene_config &cfg, unsigned seed )
{
    // Reset recipe from tests/determinism_test.cpp.
    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -2, 2 );
    // Fields on every level, not just -2..2: hot air from the burning house rises past z 2,
    // and earlier tests can leave fields anywhere. Those keep being processed every turn and
    // differ from scene to scene.
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        clear_fields( z );
    }
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 10_hours );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    clear_npcs();
    g->set_safe_mode( SAFE_MODE_OFF );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    overmap_buffer.clear_mongroups();
    // clear_mongroups() empties the horde maps, but unordered_map::clear() keeps the bucket
    // arrays, so iteration order (which move_hordes walks, deciding who moves first) depended
    // on what earlier scenes had put there. Start from fresh maps instead.
    {
        const point_abs_om u_om = project_to<coords::om>( get_avatar().pos_abs_sm().xy() );
        for( int dx = -2; dx <= 2; ++dx ) {
            for( int dy = -2; dy <= 2; ++dy ) {
                if( overmap *om = overmap_buffer.get_existing( u_om + point( dx, dy ) ) ) {
                    const point_abs_om loc = om->hordes.get_location();
                    om->hordes = horde_map();
                    om->hordes.set_location( loc );
                }
            }
        }
    }
    Messages::clear_messages();
    talking_npcs.clear();
    // The avatar outlives scenes, and so does its cached reachability zone. The tracker decides
    // whether a zone is current from the sign of a tick that flips on every invalidation, so a
    // zone left by an earlier scene (or test) can look current and skip the flood fill.
    // Monsters' "who can I reach" walks (e.g. a dog's parrot_at_danger) then visit different
    // creatures from run to run.
    get_avatar().set_reachable_zone( 0 );
    get_creature_tracker().invalidate_reachability_cache();
    // Every cache on every level the scene touches is rebuilt from this scene's map, not
    // carried over from the previous one: incremental rebuilds only redo what a writer marked
    // dirty, and an identical rebuild doesn't bump the revisions some caches key on.
    for( int z = -2; z <= 2; ++z ) {
        map &here = get_map();
        here.bump_geometry_revision( z );
        here.set_transparency_cache_dirty( z );
        here.set_outside_cache_dirty( z );
        here.set_floor_cache_dirty( z );
        here.set_seen_cache_dirty( z );
        here.set_lightmap_cache_dirty( z );
        here.set_pathfinding_cache_dirty( z );
    }
    rng_set_engine_seed( seed );
    get_weather().weather_override = cfg.rain ? weather_thunder : weather_clear;
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    // The natural light level is memoised until reset; without this, the caches built below
    // light the scene with the previous scene's weather (clear daylight under a thunderstorm,
    // or the reverse), and monsters see differently on the first turns.
    g->reset_light_level();

    map &here = get_map();
    avatar &u = get_avatar();
    const tripoint_bub_ms c = u.pos_bub();
    // Closed concrete reading room, 7x7 inside, roofless (daylight to read by).
    for( int dx = -4; dx <= 4; ++dx ) {
        for( int dy = -4; dy <= 4; ++dy ) {
            const bool edge = std::abs( dx ) == 4 || std::abs( dy ) == 4;
            here.ter_set( c + point( dx, dy ), edge ? ter_t_concrete_wall : ter_t_floor );
        }
    }
    here.furn_set( c + point( 2, 2 ), furn_f_table );
    if( cfg.engine ) {
        const tripoint_bub_ms vp = c + point( 14, 0 );
        for( int dx = -6; dx <= 6; ++dx ) {
            for( int dy = -6; dy <= 6; ++dy ) {
                here.ter_set( vp + point( dx, dy ), ter_t_pavement );
            }
        }
        vehicle *veh = here.add_vehicle( vehicle_prototype_car, vp, 0_degrees, 100,
                                         veh_spawn_status::UNDAMAGED );
        if( veh != nullptr ) {
            for( const vpart_reference &vpr : veh->get_avail_parts( "ENGINE" ) ) {
                vpr.part().enabled = true;
            }
            veh->engine_on = true;
        }
    }
    if( cfg.fire ) {
        // A wooden house with furniture, 25 tiles west, burning.
        const tripoint_bub_ms h = c + point( -30, -6 );
        for( int dx = 0; dx < 10; ++dx ) {
            for( int dy = 0; dy < 10; ++dy ) {
                const bool edge = dx == 0 || dy == 0 || dx == 9 || dy == 9;
                here.ter_set( h + point( dx, dy ), edge ? ter_t_wall_wood : ter_t_floor );
                if( !edge && ( dx + dy ) % 4 == 0 ) {
                    here.furn_set( h + point( dx, dy ), furn_f_bookcase );
                }
            }
        }
        for( int k = 0; k < 6; ++k ) {
            here.add_field( h + point( 1 + k, 1 + ( k * 3 ) % 8 ), field_fd_fire, 3 );
        }
    }
    if( cfg.npcs > 0 ) {
        for( int i = 0; i < cfg.npcs; ++i ) {
            const tripoint_bub_ms p = c + point( -8 - 2 * ( i % 5 ), 10 + 2 * ( i / 5 ) );
            npc &guy = spawn_npc( p.xy(), "thug" );
            guy.set_attitude( NPCATT_NULL );
            talking_npcs.push_back( guy.getID() );
        }
    }
    if( cfg.monsters > 0 ) {
        const std::vector<std::string> kinds = { "mon_zombie", "mon_zombie_fat", "mon_dog", "mon_zombie_tough" };
        int placed = 0;
        for( int i = 0; placed < cfg.monsters && i < 20000; ++i ) {
            const int dx = ( i * 37 ) % 81 - 40;
            const int dy = ( i * 53 ) % 81 - 40;
            if( std::max( std::abs( dx ), std::abs( dy ) ) < 12 ) {
                continue;
            }
            const tripoint_bub_ms p = c + point( dx, dy );
            if( !here.passable( p ) || here.field_at( p ).field_count() > 0 ||
                get_creature_tracker().creature_at<Creature>( p, true ) ) {
                continue;
            }
            spawn_test_monster( kinds[placed % kinds.size()], p );
            ++placed;
        }
    }
    if( cfg.horde ) {
        const tripoint_abs_ms u_abs = u.pos_abs();
        const std::vector<mtype_id> kinds = { mtype_id( "mon_zombie" ), mtype_id( "mon_zombie_fat" ) };
        for( int i = 0; i < 1500; ++i ) {
            const point d( ( i * 7919 ) % 700 - 350, ( i * 104729 ) % 700 - 350 );
            if( std::abs( d.x ) < 90 && std::abs( d.y ) < 90 ) {
                continue;
            }
            overmap_buffer.spawn_monster( u_abs + d, kinds[i % kinds.size()] );
        }
    }
    here.build_map_cache( 0, false );

    u.set_skill_level( skill_id( "computer" ), 0 );
    reader_book = u.i_add( item( itype_SICP ) );
    start_reading();
    rng_set_engine_seed( seed );
}

void start_reading()
{
    avatar &u = get_avatar();
    item_location book = reader_book;
    item_location no_ereader;
    u.assign_activity( read_activity_actor( u.time_to_read( *book, u ), book, no_ereader, true ) );
}

void per_turn( const scene_config &cfg, int t )
{
    avatar &u = get_avatar();
    u.set_all_parts_hp_to_max();
    u.set_stored_kcal( u.get_healthy_kcal() );
    u.set_thirst( 0 );
    u.set_sleepiness( 0 );
    u.set_stamina( u.get_stamina_max() );
    if( !reading() ) {
        // The reading session ended (or was interrupted): pick the book up again, as a player
        // would. Counted by the caller.
        start_reading();
    }
    for( size_t i = 0; i < talking_npcs.size(); ++i ) {
        // Conversation: each NPC speaks every few turns. (Index, not character id: ids keep
        // counting up between scenes in one process.)
        const npc *guy = g->find_npc( talking_npcs[i] );
        if( guy != nullptr && ( t + static_cast<int>( i ) ) % 4 == 0 ) {
            sounds::sound( guy->pos_bub(), 12, sounds::sound_t::speech, "\"So I told him...\"",
                           false, "speech", "male_01" );
        }
    }
    if( cfg.horde && t % 120 == 0 ) {
        // Something outside makes a racket the horde hears.
        sounds::sound( u.pos_bub() + point( 20, 20 ), 160, sounds::sound_t::alarm, "a car alarm", false,
                       "", "" );
    }
}

bool reading()
{
    return get_avatar().activity.id() == ACT_READ;
}

} // namespace reading_noise

namespace
{

int env_or( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v != nullptr ? std::atoi( v ) : def;
}

std::vector<reading_noise::scene_config> all_cases()
{
    using reading_noise::scene_config;
    std::vector<scene_config> v;
    v.push_back( scene_config{} );
    scene_config c;
    c.rain = true;
    v.push_back( c );
    c = scene_config{};
    c.engine = true;
    v.push_back( c );
    c = scene_config{};
    c.fire = true;
    v.push_back( c );
    c = scene_config{};
    c.monsters = 20;
    v.push_back( c );
    c.monsters = 100;
    v.push_back( c );
    c = scene_config{};
    c.monsters = 40;
    c.horde = true;
    v.push_back( c );
    c = scene_config{};
    c.npcs = 6;
    v.push_back( c );
    c = scene_config{ true, true, true, 60, true, 6 };
    v.push_back( c );
    return v;
}

bool wanted( const std::string &name )
{
    const char *only = std::getenv( "CATA_PERF_RN_CASES" );
    if( only == nullptr ) {
        return true;
    }
    std::stringstream ss( only );
    std::string item;
    while( std::getline( ss, item, ',' ) ) {
        if( item == name || ( item == "all" && name.find( '+' ) != std::string::npos ) ||
            ( item == "monsters20" && name == "monsters20" ) ) {
            return true;
        }
    }
    return false;
}

} // namespace

static void run_case( const reading_noise::scene_config &cfg, const std::string &label, int turns )
{
    const char *pct = std::getenv( "CATA_PERF_MIN_PCT" );
    reading_noise::build( cfg, 4242 );
    REQUIRE( reading_noise::reading() );
    std::vector<double> ms;
    int interrupted_at = -1;
    int restarts = 0;
    for( int t = 0; t < turns + 3; ++t ) {
        if( t == 3 ) {
            cata_timer::reset_stats();
        }
        if( !reading_noise::reading() ) {
            ++restarts;
        }
        reading_noise::per_turn( cfg, t );
        const auto t0 = std::chrono::steady_clock::now();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        const double d = std::chrono::duration<double, std::milli>( std::chrono::steady_clock::now() -
                         t0 ).count();
        if( t >= 3 ) {
            ms.push_back( d );
        }
        if( interrupted_at < 0 && !reading_noise::reading() ) {
            interrupted_at = t;
        }
    }
    double sum = 0;
    for( double v : ms ) {
        sum += v;
    }
    std::sort( ms.begin(), ms.end() );
    printf( "\n== reading, %s: %zu turns, mean %.3f ms/turn, p50 %.3f, p95 %.3f; first stop at turn %d, "
            "%d restarts\n", label.c_str(), ms.size(), sum / ms.size(), ms[ms.size() / 2],
            ms[ms.size() * 95 / 100], interrupted_at, restarts );
    printf( "%s", cata_timer::stats_report( pct ? std::atof( pct ) : 1.0 ).c_str() );
    fflush( stdout );
}

TEST_CASE( "perf_reading_noise", "[.][perf][sounds][reading]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_or( "CATA_PERF_RN_TURNS", 600 );
    // CATA_PERF_RN_AB=1: run every case twice in this process, this branch's kill switches all
    // off, then all on.
    const bool ab = std::getenv( "CATA_PERF_RN_AB" ) != nullptr;
    const bool old_decay = rain_decay_skip_enabled;
    const bool old_memo = sounds::fire_memo_enabled;
    for( const reading_noise::scene_config &cfg : all_cases() ) {
        if( !wanted( cfg.name() ) ) {
            continue;
        }
        for( int pass = 0; pass < ( ab ? 2 : 1 ); ++pass ) {
            std::string label = cfg.name();
            if( ab ) {
                rain_decay_skip_enabled = pass == 1;
                sounds::fire_memo_enabled = pass == 1;
                label += pass == 1 ? " [switches on]" : " [switches off]";
            }
            run_case( cfg, label, turns );
        }
    }
    rain_decay_skip_enabled = old_decay;
    sounds::fire_memo_enabled = old_memo;
    get_weather().weather_override = WEATHER_NULL;
}

// Probe for the intermittent garbage sound cluster (tools/perf/SOUNDS_HORDES.md): runs the
// everything-at-once scene and reports the first turn any monster has an absurd wander urge or
// target. CATA_PERF_RN_TURNS (default 150).
TEST_CASE( "reading_noise_garbage_probe", "[.][reading]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = env_or( "CATA_PERF_RN_TURNS", 150 );
    reading_noise::scene_config cfg;
    cfg.rain = true;
    cfg.engine = true;
    cfg.fire = true;
    cfg.monsters = 60;
    cfg.horde = true;
    cfg.npcs = 6;
    int bad_turn = -1;
    for( int run = 0; run < 2 && bad_turn < 0; ++run ) {
        reading_noise::build( cfg, 9001 );
        for( int t = 0; t < turns && bad_turn < 0; ++t ) {
            reading_noise::per_turn( cfg, t );
            try {
                g->do_turn();
            } catch( const std::runtime_error & ) {
            }
            const tripoint_abs_ms u = get_avatar().pos_abs();
            for( const monster &m : g->all_monsters() ) {
                if( std::abs( m.wandf ) > 1000000 || std::abs( m.wander_pos.x() - u.x() ) > 100000 ||
                    std::abs( m.wander_pos.y() - u.y() ) > 100000 ) {
                    printf( "GARBAGE run %d turn %d: %s wander %s urge %d\n", run, t, m.type->id.c_str(),
                            m.wander_pos.to_string().c_str(), m.wandf );
                    bad_turn = t;
                    break;
                }
            }
        }
    }
    printf( "PROBE %s\n", bad_turn < 0 ? "clean" : "GARBAGE" );
    CHECK( bad_turn < 0 );
}
