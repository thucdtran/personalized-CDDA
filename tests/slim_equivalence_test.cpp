// SLIM vs FULL equivalence digests.
//
// Seeded, deterministic scenes that run through the optimised code paths
// (field / fire / gas processing, monster turns and reachability, light and
// sunlight caches, scent diffusion, item temperature and rot, AIM and
// inventory menu grouping, pickup, crafting inventory queries, zone sorting).
// Each check prints one line "<name> <16 hex digit hash>" of the resulting
// state and of the next RNG roll. Build this file into two binaries (or run one
// binary twice), run with the same --rng-seed, and diff the outputs:
//   CATA_SLIM_EQ_OUT=out.txt ./tests/cata_test --rng-seed 1 "[slim_equivalence]"
// Only uses API of the upstream base and normal game API (no kill switches or
// reference implementations), so it compiles unchanged in every variant.
// Assertions are weak on purpose: the diff of the output files is the check.

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "advanced_inv.h"
#include "advanced_inv_area.h"
#include "advanced_inv_listitem.h"
#include "advanced_inv_pane.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "character.h"
#include "clzones.h"
#include "color.h"
#include "coordinates.h"
#include "crafting_gui.h"
#include "crafting_gui_helpers.h"
#include "do_turn.h"
#include "creature_tracker.h"
#include "effect.h"
#include "field.h"
#include "flag.h"
#include "game.h"
#include "gamemode.h"
#include "inventory_ui.h"
#include "item.h"
#include "item_category.h"
#include "item_factory.h"
#include "item_location.h"
#include "item_pocket.h"
#include "itype.h"
#include "json.h"
#include "level_cache.h"
#include "map.h"
#include "map_entity_stack.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "messages.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "options.h"
#include "options_helpers.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "rng.h"
#include "scent_map.h"
#include "skill.h"
#include "sounds.h"
#include "string_formatter.h"
#include "surroundings_menu.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"
#include "units.h"
#include "veh_type.h"
#include "vehicle.h"
#include "visitable.h"
#include "vpart_position.h"
#include "weather.h"

static const faction_id faction_your_followers( "your_followers" );
static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );
static const field_type_str_id field_fd_toxic_gas( "fd_toxic_gas" );
static const furn_str_id furn_f_fireplace( "f_fireplace" );
static const mtype_id mon_zombie( "mon_zombie" );
static const mtype_id mon_zombie_dog( "mon_zombie_dog" );
static const scenttype_id scent_sc_human( "sc_human" );
static const ter_str_id ter_t_door_c( "t_door_c" );
static const ter_str_id ter_t_door_o( "t_door_o" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_wall( "t_wall" );
static const ter_str_id ter_t_window( "t_window" );
static const vproto_id vehicle_prototype_car( "car" );
static const vproto_id vehicle_prototype_cube_van( "cube_van" );

namespace
{

// --- output ---------------------------------------------------------------

struct fnv {
    uint64_t h = 1469598103934665603ULL;
    void mix( uint64_t v ) {
        h ^= v;
        h *= 1099511628211ULL;
    }
    void mix( const std::string &s ) {
        for( const char c : s ) {
            mix( static_cast<uint64_t>( static_cast<unsigned char>( c ) ) );
        }
        mix( 0xffULL );
    }
    void mixf( float f ) {
        uint32_t b;
        std::memcpy( &b, &f, sizeof( b ) );
        mix( b );
    }
};

uint64_t hash_lines( const std::vector<std::string> &v )
{
    fnv f;
    f.mix( v.size() );
    for( const std::string &s : v ) {
        f.mix( s );
    }
    return f.h;
}

void put_digest( const std::string &name, uint64_t h )
{
    static std::ofstream out;
    static bool opened = false;
    if( !opened ) {
        opened = true;
        if( const char *p = std::getenv( "CATA_SLIM_EQ_OUT" ) ) {
            out.open( p, std::ios::out | std::ios::trunc );
        }
    }
    const std::string line = string_format( "%s %016llx", name, static_cast<unsigned long long>( h ) );
    printf( "%s\n", line.c_str() );
    if( out.is_open() ) {
        out << line << "\n";
        out.flush();
    }
}

// the next draw is a function of the engine state alone; peek without drawing
uint64_t next_roll()
{
    cata_default_random_engine copy = rng_get_engine();
    return copy();
}

struct scene_timer {
    std::string name;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    explicit scene_timer( std::string n ) : name( std::move( n ) ) {}
    ~scene_timer() {
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now() - start ).count();
        printf( "[slim_equivalence] scene %s took %lld ms\n", name.c_str(), static_cast<long long>( ms ) );
    }
};

// --- world setup ----------------------------------------------------------

// The test harness never starts a game, so the game mode do_turn() needs is
// unset; reach the member without new API (explicit instantiation may name
// private members).
std::unique_ptr<special_game> &game_mode_of( game &gm );
template<std::unique_ptr<special_game> game::*M>
struct game_mode_access {
    friend std::unique_ptr<special_game> &game_mode_of( game &gm ) {
        return gm.*M;
    }
};
template struct game_mode_access<&game::gamemode>;

// Reseeds before and after clearing (both draw random numbers), then
// regenerates the weather, which keeps its state across scenes.
void reset_world( unsigned seed, const time_point &when )
{
    rng_set_engine_seed( seed );
    if( !game_mode_of( *g ) ) {
        game_mode_of( *g ) = std::make_unique<special_game>();
    }
    g->new_game = false;
    clear_avatar();
    clear_map_without_vision( -2, 2 );
    clear_vehicles();
    set_time( when );
    g->place_player( tripoint_bub_ms( 60, 60, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    zone_manager::get_manager().clear();
    Messages::clear_messages();
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    get_weather().clear_temp_cache();
}

// Sets debug options and refreshes the cached copies the game reads, also
// after the options are restored (members are destroyed in reverse order).
struct options_cache_refresh {
    options_cache_refresh() = default;
    options_cache_refresh( const options_cache_refresh & ) = delete;
    options_cache_refresh &operator=( const options_cache_refresh & ) = delete;
    ~options_cache_refresh() {
        options_manager::update_options_cache();
    }
};
struct debug_options {
    options_cache_refresh refresh;
    override_option sky;
    override_option heat;
    debug_options( bool sky_on, bool heat_on ) :
        sky( "REACHABILITY_SKY_SHORTCUT", sky_on ? "true" : "false" ),
        heat( "FOOD_NO_MATERIAL_DEFAULT_HEAT", heat_on ? "true" : "false" ) {
        options_manager::update_options_cache();
    }
};

std::string effects_str( const Creature &c )
{
    std::vector<std::string> v;
    for( const effect &e : c.get_effects() ) {
        v.push_back( string_format( "%s:%s:%d:%d", e.get_id().str(), e.get_bp().id().str(),
                                    to_turns<int>( e.get_duration() ), e.get_intensity() ) );
    }
    std::sort( v.begin(), v.end() );
    std::string out;
    for( const std::string &s : v ) {
        out += s + ";";
    }
    return out;
}

std::string monster_state( const monster &m )
{
    const map &here = get_map();
    std::string s = string_format( "%s %s hp %d moves %d anger %d morale %d friendly %d wandf %d wander %s aggro %d fx %s",
                                   m.type->id.str(), m.pos_bub().to_string(), m.get_hp(), m.get_moves(), m.anger, m.morale,
                                   m.friendly, m.wandf, here.get_bub( m.wander_pos ).to_string(),
                                   m.aggro_character ? 1 : 0, effects_str( m ) );
    if( m.has_dest() ) {
        s += " dest " + here.get_bub( m.get_dest() ).to_string();
    }
    return s;
}

uint64_t monsters_digest()
{
    std::vector<std::string> v;
    for( const monster &m : g->all_monsters() ) {
        v.push_back( monster_state( m ) );
    }
    std::sort( v.begin(), v.end() );
    return hash_lines( v );
}

std::string item_state( const item &i )
{
    std::string s = string_format( "%s c%d b%d d%d n%d", i.typeId().str(), i.charges, i.burnt,
                                   i.damage(), static_cast<int>( i.all_items_ptr().size() ) );
    if( i.is_comestible() || i.is_corpse() ) {
        s += string_format( " T%a rot%d", units::to_kelvin( i.temperature ),
                            to_turns<int>( i.get_rot() ) );
    }
    return s;
}

// fields and items over every level, vehicles sorted by position
void world_digest( const std::string &pfx, int zmin, int zmax )
{
    map &here = get_map();
    fnv f;
    fnv it;
    for( int z = zmin; z <= zmax; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                f.mix( p.to_string() + fe.first.id().str() );
                f.mix( fe.second.get_field_intensity() );
                f.mix( to_turns<int>( fe.second.get_field_age() ) );
            }
            if( here.has_items( p ) ) {
                it.mix( p.to_string() );
                for( const item &i : here.i_at( p ) ) {
                    it.mix( item_state( i ) );
                }
            }
        }
    }
    std::vector<std::string> vehs;
    for( const wrapped_vehicle &wv : here.get_vehicles() ) {
        std::string s = wv.v->name + " " + wv.v->pos_bub( here ).to_string();
        for( const vpart_reference &vp : wv.v->get_all_parts() ) {
            s += string_format( " %s:%d", vp.info().id.str(), vp.part().hp() );
            for( const item &i : vp.items() ) {
                s += "[" + item_state( i ) + "]";
            }
        }
        vehs.push_back( s );
    }
    std::sort( vehs.begin(), vehs.end() );
    put_digest( pfx + "_fields", f.h );
    put_digest( pfx + "_items", it.h );
    put_digest( pfx + "_vehicles", hash_lines( vehs ) );
}

uint64_t scent_digest()
{
    const scent_map &sc = get_scent();
    fnv f;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            f.mix( static_cast<uint64_t>( sc.get( p ) ) );
            f.mix( sc.get_type( p ).str() );
        }
    }
    return f.h;
}

// the light and vision caches of level z as any reader would see them
uint64_t light_digest( int z, int avatar_z )
{
    map &here = get_map();
    here.light_at( tripoint_bub_ms( 0, 0, z ) );
    const level_cache &c = here.access_cache( z );
    fnv f;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            for( int q = 0; q < 4; ++q ) {
                f.mixf( c.lm[x][y].values[q] );
                f.mixf( c.sun_lm[x][y].values[q] );
            }
            f.mixf( c.sm[x][y] );
            f.mixf( c.light_color_cache[x][y].r );
            f.mixf( c.light_color_cache[x][y].g );
            f.mixf( c.light_color_cache[x][y].b );
            f.mixf( c.transparency_cache[x][y] );
            f.mixf( c.seen_cache[x][y] );
            f.mix( ( c.outside_cache[x][y] ? 1 : 0 ) + ( c.floor_cache[x][y] ? 2 : 0 ) );
            if( z == avatar_z ) {
                f.mix( static_cast<uint64_t>( c.visibility_cache[x][y] ) );
            }
        }
    }
    return f.h;
}

// what do_turn and game::draw build
void build_vision( int z )
{
    map &here = get_map();
    here.build_map_cache( z );
    here.update_visibility_cache( z );
}

// --- scene 1: world turns -------------------------------------------------

void build_world_scene()
{
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    const itype_id kinds[] = { itype_id( "2x4" ), itype_id( "jeans" ), itype_id( "rock" ),
                               itype_id( "tshirt" ), itype_id( "apple" ), itype_id( "gum" ),
                               itype_id( "can_beans" ), itype_id( "cig" )
                             };
    const tripoint_bub_ms block = c + tripoint( 12, -6, 0 );
    int n = 0;
    for( int dx = 0; dx < 12; ++dx ) {
        for( int dy = 0; dy < 12; ++dy ) {
            const tripoint_bub_ms p = block + tripoint( dx, dy, 0 );
            for( int i = 0; i < 3; ++i ) {
                here.add_item( p, item( kinds[n++ % 8], calendar::turn ) );
            }
            if( ( dx + dy ) % 5 == 0 ) {
                item bottle( itype_id( "bottle_plastic" ) );
                bottle.put_in( item( itype_id( "water_clean" ), calendar::turn, 1 ), pocket_type::CONTAINER );
                here.add_item( p, bottle );
                item bag( itype_id( "bag_plastic" ) );
                bag.put_in( item( itype_id( "apple" ), calendar::turn ), pocket_type::CONTAINER );
                bag.put_in( item( itype_id( "gum" ), calendar::turn ), pocket_type::CONTAINER );
                here.add_item( p, bag );
            }
            if( ( dx + dy ) % 3 == 0 ) {
                here.add_field( p, field_fd_fire, 2 );
            }
        }
    }
    here.add_field( c + tripoint( -6, 4, 0 ), field_fd_smoke, 3 );
    for( int i = 0; i < 4; ++i ) {
        here.add_field( c + tripoint( -12 + i, -8, 0 ), field_fd_toxic_gas, 3 );
    }
    // a small building with an upper floor and half a roof, burning inside
    const tripoint_bub_ms b = c + tripoint( -20, 6, 0 );
    for( int x = 0; x < 11; ++x ) {
        for( int y = 0; y < 9; ++y ) {
            const bool edge = x == 0 || x == 10 || y == 0 || y == 8;
            if( edge && !( y == 0 && x == 5 ) ) {
                here.ter_set( b + tripoint( x, y, 0 ), x == 3 ? ter_t_window : ter_t_wall );
                if( ( x + y ) % 3 != 0 ) {
                    here.ter_set( b + tripoint( x, y, 1 ), ter_t_wall );
                }
            }
            if( !edge || ( x + y ) % 3 != 0 ) {
                here.ter_set( b + tripoint( x, y, 1 ), edge ? ter_t_wall : ter_t_floor );
            }
            if( x < 6 ) {
                here.ter_set( b + tripoint( x, y, 2 ), ter_t_floor );
            }
        }
    }
    for( int i = 0; i < 6; ++i ) {
        here.add_item( b + tripoint( 2 + i, 4, 0 ), item( kinds[i], calendar::turn ) );
    }
    here.add_field( b + tripoint( 4, 4, 0 ), field_fd_fire, 3 );
    const tripoint car_offsets[] = { tripoint( 15, -3, 0 ), tripoint( 18, 10, 0 ), tripoint( 0, 12, 0 ) };
    for( const tripoint &off : car_offsets ) {
        REQUIRE( here.add_vehicle( vehicle_prototype_car, c + off, 0_degrees, 50,
                                   veh_spawn_status::DEFAULT_LIGHT_DMG ) );
    }
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer", "mon_squirrel" };
    for( int i = 0; i < 8; ++i ) {
        spawn_test_monster( animals[i % 4], c + tripoint( -10 + 3 * i, -12 + ( i % 3 ), 0 ) );
    }
    for( const tripoint &off : {
             tripoint( -4, 8, 0 ), tripoint( 6, 9, 0 ), tripoint( -9, -2, 0 ), tripoint( 3, -10, 0 )
         } ) {
        spawn_test_monster( "mon_zombie", c + off );
    }
    here.build_map_cache( 0, true );
}

// turns: number of do_turn calls; digests every 10 turns when pfx is set
void run_world( const std::string &pfx, int turns )
{
    reset_world( 4242, calendar::turn_zero + 2_days + 12_hours );
    build_world_scene();
    rng_set_engine_seed( 4242 );
    avatar &u = get_avatar();
    const auto digest = [&]( int t ) {
        if( pfx.empty() ) {
            return;
        }
        const std::string p = string_format( "%s_t%02d", pfx, t );
        put_digest( p + "_rng", next_roll() );
        world_digest( p, -2, 2 );
        put_digest( p + "_monsters", monsters_digest() );
        fnv a;
        a.mix( u.pos_bub().to_string() + effects_str( u ) );
        a.mix( u.get_hp() );
        a.mix( u.get_stamina() );
        put_digest( p + "_avatar", a.h );
        put_digest( p + "_scent", scent_digest() );
        build_vision( 0 );
        put_digest( p + "_light_z0", light_digest( 0, 0 ) );
        put_digest( p + "_light_z1", light_digest( 1, 0 ) );
    };
    digest( 0 );
    const int monsters_before = static_cast<int>( g->num_creatures() );
    for( int t = 1; t <= turns; ++t ) {
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        try {
            g->do_turn();
        } catch( const std::runtime_error &e ) {
            FAIL( "do_turn asked for input: " << e.what() );
        }
        if( t % 10 == 0 ) {
            digest( t );
        }
    }
    CHECK( monsters_before > 10 );
}

} // namespace

TEST_CASE( "slim_equivalence_world_turns", "[.][slim_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    {
        // the first scene of a process differs (lazy statics draw random numbers)
        scene_timer tm( "world_warmup" );
        run_world( "", 10 );
    }
    for( const bool on : { false, true } ) {
        scene_timer tm( on ? "world_B" : "world_A" );
        debug_options opts( on, on );
        run_world( on ? "world_B" : "world_A", 40 );
    }
    const map &here = get_map();
    int fires = 0;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        fires += here.get_field_intensity( p, field_fd_fire ) > 0;
    }
    CHECK( fires > 0 );
}

// --- scene 2: light -------------------------------------------------------

namespace
{

void light_scene_setup( const time_point &when )
{
    reset_world( 4242, when );
    map &here = get_map();
    for( int x = 40; x < 55; ++x ) {
        for( int y = 40; y < 55; ++y ) {
            const bool edge = x == 40 || x == 54 || y == 40 || y == 54;
            if( edge && !( y == 54 && x == 47 ) ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ( x + y ) % 5 == 0 ? ter_t_window : ter_t_wall );
            }
            if( !( x > 45 && x < 49 && y > 45 && y < 49 ) ) {
                here.ter_set( tripoint_bub_ms( x, y, 1 ), ter_t_floor );
            }
            if( x < 48 ) {
                here.ter_set( tripoint_bub_ms( x, y, 2 ), ter_t_floor );
            }
        }
    }
    here.add_field( tripoint_bub_ms( 45, 45, 1 ), field_fd_fire, 3 );
    here.add_field( tripoint_bub_ms( 46, 51, 0 ), field_fd_fire, 2 );
    for( int i = 0; i < 300; ++i ) {
        const tripoint_bub_ms p( rng( 62, 110 ), rng( 20, 110 ), 0 );
        const int k = rng( 0, 5 );
        if( k == 0 ) {
            here.ter_set( p, ter_t_wall );
        } else if( k == 1 ) {
            here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
        } else {
            here.add_field( p, field_fd_fire, rng( 1, 3 ) );
        }
    }
}

// fields come and go, roofs burn away, walls appear
void light_mutate()
{
    map &here = get_map();
    for( int i = 0; i < 60; ++i ) {
        if( one_in( 6 ) ) {
            const tripoint_bub_ms up( rng( 38, 56 ), rng( 38, 56 ), rng( 0, 2 ) );
            const ter_str_id ters[] = { ter_t_floor, ter_t_open_air, ter_t_wall, ter_t_window };
            here.ter_set( up, up.z() == 0 ? ters[rng( 2, 3 )] : ters[rng( 0, 3 )] );
            continue;
        }
        const tripoint_bub_ms p( rng( 30, 110 ), rng( 20, 110 ), rng( 0, 1 ) );
        switch( rng( 0, 3 ) ) {
            case 0:
                here.remove_field( p, field_fd_fire );
                break;
            case 1:
                here.add_field( p, field_fd_smoke, rng( 1, 3 ) );
                break;
            case 2:
                here.remove_field( p, field_fd_smoke );
                break;
            default:
                here.add_field( p, field_fd_fire, rng( 1, 3 ) );
                break;
        }
    }
}

void put_light_digests( const std::string &pfx )
{
    for( int z = -1; z <= 2; ++z ) {
        put_digest( string_format( "%s_z%d", pfx, z ), light_digest( z, 0 ) );
    }
}

} // namespace

TEST_CASE( "slim_equivalence_light", "[.][slim_equivalence]" )
{
    scene_timer tm( "light" );
    const time_point day = calendar::turn_zero + 2_days;
    const std::pair<const char *, time_point> times[] = {
        { "noon", day + 12_hours }, { "dusk", day + 19_hours }, { "midnight", day }
    };
    for( const auto &[name, when] : times ) {
        light_scene_setup( when );
        map &here = get_map();
        here.rebuild_vision_caches_from_scratch( 0 );
        put_light_digests( string_format( "light_%s_r0", name ) );
        for( int round = 1; round <= 5; ++round ) {
            calendar::turn += 3_minutes;
            light_mutate();
            here.build_map_cache( 0, true );
            build_vision( 0 );
            put_light_digests( string_format( "light_%s_r%d", name, round ) );
        }
        put_digest( string_format( "light_%s_rng", name ), next_roll() );
    }
    clear_map_without_vision( -2, 2 );
}

// --- scene 3: monsters ----------------------------------------------------

TEST_CASE( "slim_equivalence_monsters", "[.][slim_equivalence]" )
{
    const std::vector<std::string> types = { "mon_zombie", "mon_feral_human_pipe", "mon_zombie_fat",
                                             "mon_dog", "mon_wolf", "mon_bear_cub", "mon_zombie_dog", "mon_feral_human_axe"
                                           };
    for( const bool sky : { false, true } ) {
        debug_options opts( sky, false );
        for( const unsigned seed : { 11U, 12U } ) {
            const std::string pfx = string_format( "monsters_sky%d_s%u", sky ? 1 : 0, seed );
            scene_timer tm( pfx );
            reset_world( seed, calendar::turn_zero + 2_days + 12_hours );
            map &here = get_map();
            const tripoint_bub_ms center( 60, 60, 0 );
            for( int d = -8; d <= 8; ++d ) {
                if( d % 4 != 0 ) {
                    here.ter_set( center + point( d, -6 ), ter_t_wall );
                    here.ter_set( center + point( -6, d ), ter_t_wall );
                }
            }
            for( int k = 0; k < 6; ++k ) {
                here.add_field( center + point( 9 - 3 * k, k % 2 ? 9 : -9 ), field_fd_fire, 2 );
            }
            here.build_map_cache( 0, true );
            int placed = 0;
            for( int i = 0; placed < 36 && i < 2000; ++i ) {
                const tripoint_bub_ms p = center + point( rng( -20, 20 ), rng( -20, 20 ) );
                if( rl_dist( p, center ) < 3 || !here.passable( p ) ||
                    get_creature_tracker().creature_at( p ) != nullptr ) {
                    continue;
                }
                spawn_test_monster( types[placed % types.size()], p );
                ++placed;
            }
            rng_set_engine_seed( seed );
            avatar &u = get_avatar();
            const uint64_t before = monsters_digest();
            uint64_t after = before;
            for( int step = 0; step < 8; ++step ) {
                for( monster &critter : g->all_monsters() ) {
                    u.set_all_parts_hp_to_max();
                    if( !critter.is_dead() ) {
                        critter.process_turn();
                    }
                    while( critter.get_moves() > 0 && !critter.is_dead() ) {
                        critter.plan( false );
                        critter.move();
                        critter.process_triggers();
                    }
                }
                g->cleanup_dead();
                after = monsters_digest();
                put_digest( string_format( "%s_step%d", pfx, step ), after );
                put_digest( string_format( "%s_step%d_rng", pfx, step ), next_roll() );
            }
            CHECK( before != after );
            clear_creatures();
        }
    }
}

// --- scene 4: items -------------------------------------------------------

namespace
{

item corpus_item( int i )
{
    const itype_id rod( "welding_rod_steel" );
    switch( i % 15 ) {
        case 0:
        case 1:
            return item( rod );
        case 2: {
            item it( rod );
            it.set_var( "label", std::string( "box " ) + std::to_string( i % 3 ) );
            return it;
        }
        case 3: {
            item it( itype_id( "jeans" ) );
            it.set_damage( ( i % 5 ) * 1000 );
            return it;
        }
        case 4: {
            item it( itype_id( "jeans" ) );
            it.set_favorite( i % 2 == 0 );
            if( i % 3 == 0 ) {
                it.set_flag( flag_FILTHY );
            }
            return it;
        }
        case 5: {
            item it( itype_id( "tshirt" ) );
            it.burnt = i % 3;
            return it;
        }
        case 6: {
            item it = item::make_corpse( i % 2 ? mon_zombie : mon_zombie_dog, calendar::turn );
            it.set_rot( ( i % 3 ) * 2_days );
            return it;
        }
        case 7:
            return item::make_corpse( mon_zombie, calendar::turn, i % 2 ? "Alice" : "Bob" );
        case 8: {
            item it( itype_id( "apple" ), calendar::turn );
            it.set_rot( ( i % 4 ) * 1_days );
            return it;
        }
        case 9:
            return item( itype_id( "test_9mm_ammo" ), calendar::turn, 5 );
        case 10: {
            item it( itype_id( "2x4" ) );
            it.set_degradation( ( i % 3 ) * 500 );
            return it;
        }
        case 11: {
            item bag( itype_id( "debug_backpack" ) );
            bag.put_in( item( i % 3 ? itype_id( "jeans" ) : rod ), pocket_type::CONTAINER );
            return bag;
        }
        case 12: {
            item it( itype_id( "knife_combat" ) );
            it.active = i % 2 == 0;
            return it;
        }
        default:
            return item( itype_id( "2x4" ) );
    }
}

std::vector<item> corpus( int n )
{
    std::vector<item> ret;
    for( int i = 0; i < n; ++i ) {
        ret.push_back( corpus_item( ( i * 7 ) % n ) );
    }
    return ret;
}

// stable numbers for the items of the scene: tiles around the avatar in a
// fixed order, nested contents, then carried items
std::map<const item *, int> index_items()
{
    std::map<const item *, int> idx;
    map &here = get_map();
    const auto add = [&idx]( const item & it ) {
        idx.emplace( &it, static_cast<int>( idx.size() ) );
        for( const item *n : it.all_items_ptr() ) {
            idx.emplace( n, static_cast<int>( idx.size() ) );
        }
    };
    for( int dy = -3; dy <= 3; ++dy ) {
        for( int dx = -3; dx <= 3; ++dx ) {
            for( const item &it : here.i_at( get_avatar().pos_bub() + point( dx, dy ) ) ) {
                add( it );
            }
        }
    }
    get_avatar().visit_items( [&]( const item_location & loc ) {
        idx.emplace( loc.get_item(), static_cast<int>( idx.size() ) );
        return VisitResponse::NEXT;
    } );
    return idx;
}

int index_of( const std::map<const item *, int> &idx, const item *it )
{
    const auto found = idx.find( it );
    return found == idx.end() ? -1 : found->second;
}

uint64_t pane_digest( advanced_inventory &advinv, const std::map<const item *, int> &idx,
                      size_t &rows )
{
    advinv.recalc_pane( advinv.get_src() );
    std::vector<std::string> v;
    for( const advanced_inv_listitem &it : advinv.get_pane( advinv.get_src() ).items ) {
        std::string s = string_format( "%s|%s|%d|%d|%u|%d|%d|%d|%d|%d|%s|", it.name,
                                       it.name_without_prefix, it.stacks, it.idx, it.contents_count, it.autopickup,
                                       it.from_vehicle, static_cast<int>( it.area ), units::to_milliliter( it.volume ),
                                       static_cast<int>( units::to_gram( it.weight ) ),
                                       it.cat ? it.cat->get_id().str() : "" );
        for( const item_location &loc : it.items ) {
            s += std::to_string( index_of( idx, loc.get_item() ) ) + ",";
        }
        v.push_back( s );
    }
    rows = v.size();
    return hash_lines( v );
}

class eq_selector : public inventory_selector
{
    public:
        using inventory_selector::inventory_selector;
        using inventory_selector::get_all_columns;
};
class eq_pickup : public pickup_selector
{
    public:
        using pickup_selector::pickup_selector;
        using inventory_selector::get_all_columns;
};
class eq_examiner : public inventory_examiner
{
    public:
        using inventory_examiner::inventory_examiner;
        using inventory_selector::get_all_columns;
};

template<typename Sel>
uint64_t menu_digest( const Sel &sel, const std::map<const item *, int> &idx )
{
    std::vector<std::string> v;
    for( const inventory_column *col : sel.get_all_columns() ) {
        v.emplace_back( "column" );
        for( inventory_entry *e : col->get_entries( []( const inventory_entry & ) {
        return true;
    }, true ) ) {
            const item_category *cat = e->get_category_ptr();
            std::string s = string_format( "%s|%d|%d|%d|%d|%s|", cat ? cat->get_id().str() : "",
                                           e->indent, e->chevron, e->collapsed, e->is_collated(),
                                           e->is_item() ? e->any_item()->tname( e->get_stack_size() ) : std::string() );
            for( const item_location &loc : e->locations ) {
                s += std::to_string( index_of( idx, loc.get_item() ) ) + ",";
            }
            v.push_back( s );
        }
    }
    return hash_lines( v );
}

void items_world()
{
    reset_world( 4242, calendar::turn_zero + 2_days + 12_hours );
    rng_set_engine_seed( 4242 );
}

} // namespace

TEST_CASE( "slim_equivalence_item_lists", "[.][slim_equivalence]" )
{
    scene_timer tm( "item_lists" );
    const int n = 15 * 10;
    map &here = get_map();
    size_t rows = 0;
    {
        items_world();
        int i = 0;
        for( item &it : corpus( n ) ) {
            here.add_item( get_avatar().pos_bub() + point( i % 3 - 1, ( i / 3 ) % 3 - 1 ), it );
            ++i;
        }
        const std::map<const item *, int> idx = index_items();
        advanced_inventory advinv;
        advinv.init();
        advinv.process_action( "ITEMS_E" );
        advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
        for( advanced_inv_sortby s : {
                 SORTBY_NONE, SORTBY_NAME, SORTBY_WEIGHT, SORTBY_VOLUME, SORTBY_CATEGORY, SORTBY_DAMAGE,
                 SORTBY_SPOILAGE, SORTBY_STACKS
             } ) {
            pane.sortby = s;
            put_digest( string_format( "aim_one_tile_sort%d", static_cast<int>( s ) ), pane_digest( advinv, idx,
                    rows ) );
            CHECK( rows > 5 );
        }
        pane.sortby = SORTBY_NONE;
        pane.set_filter( "jeans" );
        put_digest( "aim_one_tile_filter", pane_digest( advinv, idx, rows ) );
        pane.set_filter( "" );
        advinv.process_action( "ITEMS_AROUND" );
        put_digest( "aim_all_tiles", pane_digest( advinv, idx, rows ) );
        CHECK( rows > 20 );

        eq_pickup ps( get_avatar() );
        ps.add_map_items( get_avatar().pos_bub() + tripoint::east );
        put_digest( "menu_pickup_tile", menu_digest( ps, idx ) );
        eq_selector sel( get_avatar() );
        sel.add_nearby_items( 1 );
        put_digest( "menu_nearby", menu_digest( sel, idx ) );

        item_tab_data t;
        t.init( get_avatar(), here );
        std::vector<std::string> v;
        for( map_entity_stack<item> *s : t.item_list ) {
            std::string line = s->get_selected_name() + "|" + std::to_string( s->totalcount ) + "|";
            for( const auto &g : s->entities ) {
                line += g.pos.to_string() + ":" + std::to_string( g.count ) + ":" +
                        std::to_string( index_of( idx, g.entity ) ) + ",";
            }
            v.push_back( line );
        }
        put_digest( "surroundings_items", hash_lines( v ) );
        CHECK( v.size() > 10 );
    }
    {
        items_world();
        const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
        item &bag = here.add_item( p, item( itype_id( "debug_backpack" ) ) );
        for( item &it : corpus( n ) ) {
            REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
        }
        const std::map<const item *, int> idx = index_items();
        advanced_inventory advinv;
        advinv.init();
        advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
        pane.container = item_location( map_cursor( here.get_abs( p ) ), &bag );
        pane.container_base_loc = AIM_EAST;
        pane.set_area( advinv.get_one_square( AIM_CONTAINER ) );
        put_digest( "aim_container", pane_digest( advinv, idx, rows ) );
        CHECK( rows > 5 );
        item_location loc( map_cursor( here.get_abs( p ) ), &bag );
        eq_examiner ex( get_avatar(), loc );
        ex.add_contained_items( loc );
        put_digest( "menu_examine_container", menu_digest( ex, idx ) );
    }
    {
        items_world();
        avatar &u = get_avatar();
        u.worn.wear_item( u, item( itype_id( "debug_backpack" ) ), false, false );
        for( item &it : corpus( n ) ) {
            u.i_add( it );
        }
        const std::map<const item *, int> idx = index_items();
        advanced_inventory advinv;
        advinv.init();
        advinv.process_action( "ITEMS_INVENTORY" );
        put_digest( "aim_carried", pane_digest( advinv, idx, rows ) );
        CHECK( rows > 5 );
        eq_selector sel( u );
        sel.add_character_items( u );
        put_digest( "menu_carried", menu_digest( sel, idx ) );
    }
}

namespace
{

std::vector<std::string> pickup_outcome( avatar &u )
{
    std::vector<std::string> out;
    std::map<const item *, int> index;
    u.visit_items( [&]( const item_location & loc ) {
        const int i = static_cast<int>( index.size() );
        index[loc.get_item()] = i;
        out.push_back( string_format( "%d parent %d %s invlet=%d charges=%d '%s'", i,
                                      loc.has_parent() ? index_of( index, loc.parent_item().get_item() ) : -1,
                                      loc->typeId().str(), static_cast<int>( loc->invlet ), loc->charges, loc->tname( 1, false ) ) );
        return VisitResponse::NEXT;
    } );
    for( const char *type : { "seasoning_salt", "9mm", "socks", "water_clean" } ) {
        u.cache_visit_items_with( itype_id( type ), [&]( const item_location & loc ) {
            out.push_back( string_format( "cache %s %d", type, index_of( index, loc.get_item() ) ) );
        } );
    }
    for( int c = 1; c < 128; ++c ) {
        const itype_id assigned = u.get_itype_by_invlet( static_cast<char>( c ) );
        if( !assigned.is_null() ) {
            out.push_back( string_format( "%d=%s", c, assigned.str() ) );
        }
    }
    for( const item &it : get_map().i_at( u.pos_bub() ) ) {
        out.push_back( "ground " + it.typeId().str() + " " + std::to_string( it.charges ) );
    }
    for( const auto &m : Messages::recent_messages( 1000 ) ) {
        out.push_back( "msg " + m.second );
    }
    return out;
}

void pickup_scenario( const std::string &auto_assign )
{
    override_option opt( "AUTO_INV_ASSIGN", auto_assign );
    items_world();
    avatar &u = get_avatar();
    for( int c = 1; c < 128; ++c ) {
        item dummy( itype_id( "rock" ) );
        dummy.invlet = static_cast<char>( c );
        u.reassign_item( dummy, 0 );
    }
    for( const char *type : { "seasoning_salt", "9mm", "socks", "water_clean" } ) {
        ( void )u.cache_has_item_with( itype_id( type ) );
    }
    u.worn.wear_item( u, item( itype_id( "backpack" ) ), false, false );
    item jeans( itype_id( "jeans" ) );
    jeans.put_in( item( itype_id( "seasoning_salt" ) ), pocket_type::CONTAINER );
    u.worn.wear_item( u, jeans, false, false );
    u.worn.wear_item( u, item( itype_id( "debug_backpack" ) ), false, false );
    u.set_wielded_item( item( itype_id( "rock" ) ) );
    item_location box = u.i_add( item( itype_id( "box_small" ) ) );
    REQUIRE( box );
    for( item_pocket *p : box->get_container_pockets() ) {
        p->settings.whitelist_item( itype_id( "9mm" ) );
    }
    u.i_add( item( itype_id( "bottle_plastic" ) ) );
    item_location first_salt = u.i_add( item( itype_id( "seasoning_salt" ) ) );
    REQUIRE( first_salt );
    u.reassign_item( *first_salt, 'z' );
    for( int i = 0; i < 70; ++i ) {
        item salt( itype_id( "seasoning_salt" ) );
        if( i % 7 == 0 ) {
            salt.set_flag( flag_FILTHY );
        }
        if( i % 11 == 0 ) {
            salt.invlet = 'a';
        }
        u.i_add( salt );
    }
    int copies = 5;
    u.i_add( item( itype_id( "socks" ) ), copies );
    u.i_add( item( itype_id( "9mm" ), calendar::turn, 50 ) );
    u.i_add( item( itype_id( "water_clean" ), calendar::turn, 2 ) );
    map &here = get_map();
    for( int i = 0; i < 30; ++i ) {
        here.add_item( u.pos_bub(), item( itype_id( "seasoning_salt" ) ) );
    }
    here.add_item( u.pos_bub(), item( itype_id( "9mm" ), calendar::turn, 20 ) );
    here.add_item( u.pos_bub(), item( itype_id( "socks" ) ) );
    item bottle( itype_id( "bottle_plastic" ) );
    bottle.put_in( item( itype_id( "water_clean" ), calendar::turn, 1 ), pocket_type::CONTAINER );
    here.add_item( u.pos_bub(), bottle );
    std::vector<item_location> targets;
    for( item &it : here.i_at( u.pos_bub() ) ) {
        targets.emplace_back( map_cursor( u.pos_abs() ), &it );
    }
    const std::vector<int> quantities( targets.size(), 0 );
    u.assign_activity( pickup_activity_actor( targets, quantities, u.pos_bub(), false ) );
    for( int turn = 0; turn < 1000 && u.activity; ++turn ) {
        u.set_moves( 100 );
        u.activity.do_turn( u );
    }
    const std::vector<std::string> out = pickup_outcome( u );
    CHECK( out.size() > 100 );
    CHECK( here.i_at( u.pos_bub() ).empty() );
    put_digest( "pickup_" + auto_assign, hash_lines( out ) );
    put_digest( "pickup_" + auto_assign + "_rng", next_roll() );
}

} // namespace

TEST_CASE( "slim_equivalence_pickup_and_crafting", "[.][slim_equivalence]" )
{
    {
        scene_timer tm( "pickup" );
        for( const char *a : { "enabled", "favorites", "disabled" } ) {
            pickup_scenario( a );
        }
    }
    scene_timer tm( "crafting" );
    items_world();
    avatar &u = get_avatar();
    map &here = get_map();
    const tripoint_bub_ms c = u.pos_bub();
    for( const auto &[id, rec] : recipe_dict ) {
        u.learn_recipe( &rec, true );
    }
    for( const Skill &sk : Skill::skills ) {
        u.set_skill_level( sk.ident(), 4 );
    }
    u.worn.wear_item( u, item( itype_id( "debug_backpack" ) ), false, false );
    item cell( itype_id( "heavy_battery_cell" ) );
    cell.ammo_set( itype_id( "battery" ), cell.ammo_capacity( ammotype( "battery" ) ) );
    item grinder( itype_id( "angle_grinder" ) );
    grinder.put_in( cell, pocket_type::MAGAZINE_WELL );
    u.i_add( grinder );
    u.i_add( item( itype_id( "cordless_drill" ) ) );
    u.i_add( item( itype_id( "oxy_torch" ) ) );
    u.i_add( item( itype_id( "screwdriver" ) ) );
    item full_pot( itype_id( "pot" ) );
    full_pot.put_in( item( itype_id( "rock" ) ), pocket_type::CONTAINER );
    u.i_add( full_pot );
    for( int i = 0; i < 100; ++i ) {
        u.i_add( item( itype_id( "seasoning_salt" ) ) );
    }
    item box( itype_id( "box_medium_wood" ) );
    box.put_in( item( itype_id( "hammer" ) ), pocket_type::CONTAINER );
    box.put_in( item( itype_id( "soldering_iron" ) ), pocket_type::CONTAINER );
    box.put_in( item( itype_id( "pot" ) ), pocket_type::CONTAINER );
    here.add_item( c + tripoint::east, box );
    for( int i = 0; i < 100; ++i ) {
        here.add_item( c + tripoint::south, item( itype_id( i % 3 == 0 ? "2x4" : i % 3 == 1 ? "scrap" :
                                              "welding_rod_steel" ) ) );
    }
    here.add_item( c + tripoint::west, item( itype_id( "screwdriver" ) ) );
    u.invalidate_crafting_inventory();

    std::set<std::string> qual_names;
    for( const itype *t : item_controller->all() ) {
        for( const auto &q : t->qualities ) {
            qual_names.insert( q.first.str() );
        }
    }
    {
        temp_crafting_inventory::query_cache_scope scope;
        const temp_crafting_inventory &inv = u.crafting_inventory();
        std::vector<std::string> answers;
        int yes = 0;
        for( const std::string &q : qual_names ) {
            for( int level : { -1, 0, 1, 2, 3 } ) {
                for( int qty : { 1, 2, 1000 } ) {
                    for( int mode = 0; mode < 4; ++mode ) {
                        const bool a = inv.has_provider_quality( quality_id( q ), level, qty,
                                       mode & 1 ? &u : nullptr, mode & 2 ? quality_count::units : quality_count::providers );
                        yes += a;
                        answers.push_back( string_format( "%s %d %d %d %d", q, level, qty, mode, a ) );
                    }
                }
            }
        }
        put_digest( "crafting_qualities", hash_lines( answers ) );
        CHECK( yes > 50 );
    }
    std::set<std::string> cats;
    for( const auto &[id, rec] : recipe_dict ) {
        if( rec.category.is_valid() ) {
            cats.insert( rec.category.str() );
        }
    }
    std::vector<std::string> views( cats.begin(), cats.end() );
    for( const char *typed : { "salt", "c:steel", "t:hammer", "q:cutting", "p:fabrication" } ) {
        views.emplace_back( typed );
    }
    temp_crafting_inventory::query_cache_scope scope;
    u.invalidate_crafting_inventory();
    const recipe_subset &available = u.get_group_available_recipes();
    std::map<const recipe *, availability> cache;
    for( const std::string &view : views ) {
        std::vector<const recipe *> picking;
        if( view.rfind( "CC_", 0 ) == 0 ) {
            picking = recipes_from_cat( available, crafting_category_id( view ), "CSC_ALL" ).first;
        } else {
            const recipe_subset found = filter_recipes( available, view, u, {} );
            picking.assign( found.begin(), found.end() );
        }
        const recipe_list_data list = build_recipe_list( picking, false, false, u, false, nullptr,
                                      false, false, cache, available );
        const temp_crafting_inventory &inv = u.crafting_inventory();
        std::vector<std::string> shown;
        for( size_t i = 0; i < list.entries.size(); ++i ) {
            const recipe &r = *list.entries[i];
            const availability &a = list.available[i];
            std::string s = string_format( "%s %d %d%d%d%d%d%d%d%d%d %d %d", r.ident().str(), list.indent[i],
                                           a.can_craft_recipe, a.crafter_has_primary_skill, a.would_use_rotten,
                                           a.would_use_favorite, a.useless_practice, a.apparently_craftable, a.has_proficiencies,
                                           a.has_all_skills, a.is_nested_category, static_cast<int>( a.color() ),
                                           static_cast<int>( a.selected_color() ) );
            if( !r.is_nested() ) {
                const requirement_data &req = r.simple_requirements();
                for( const std::string &l : req.get_folded_tools_list( &u, 80, c_white, inv, 1 ) ) {
                    s += "|" + l;
                }
                for( const std::string &l : req.get_folded_components_list( &u, 80, c_white, inv,
                        r.get_component_filter( recipe_filter_flags::none ), 1 ) ) {
                    s += "|" + l;
                }
            }
            shown.push_back( s );
        }
        // the order of recipes that sort equal follows recipe addresses (recipe_subset
        // is a set of pointers), which differ between processes: compare the rows only
        std::sort( shown.begin(), shown.end() );
        put_digest( "crafting_menu_" + view, hash_lines( shown ) );
    }
}

// --- zone sort ------------------------------------------------------------

namespace
{

std::vector<std::string> zone_world()
{
    map &here = get_map();
    std::vector<std::string> out;
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        if( here.has_items( p ) ) {
            std::string line = p.to_string() + ":";
            for( const item &it : here.i_at( p ) ) {
                line += " " + it.typeId().str() + "*" + std::to_string( it.count() );
            }
            out.push_back( line );
        }
    }
    for( const wrapped_vehicle &wv : here.get_vehicles() ) {
        for( const vpart_reference &vp : wv.v->get_any_parts( "CARGO" ) ) {
            std::string line = "veh " + vp.pos_bub( here ).to_string() + ":";
            for( const item &it : vp.items() ) {
                line += " " + it.typeId().str() + "*" + std::to_string( it.count() );
            }
            out.push_back( line );
        }
    }
    std::sort( out.begin(), out.end() );
    std::string carried = "carried:";
    get_avatar().visit_items( [&carried]( const item_location & it ) {
        carried += " " + it->typeId().str() + "*" + std::to_string( it->count() );
        return VisitResponse::NEXT;
    } );
    out.push_back( carried );
    return out;
}

void zone_sort_scene( const std::string &name, int zones, int items, bool sortable, bool carts )
{
    scene_timer tm( name );
    items_world();
    g->place_player( tripoint_bub_ms( 60, 69, 0 ) );
    avatar &u = get_avatar();
    map &here = get_map();
    u.worn.wear_item( u, item( itype_id( "backpack" ) ), false, false );
    zone_manager &mgr = zone_manager::get_manager();
    const std::vector<std::pair<const char *, const char *>> taking = {
        { "LOOT_CLOTHING", "" }, { "LOOT_FOOD", "" }, { "LOOT_TOOLS", "" }, { "LOOT_SPARE_PARTS", "" },
        { "LOOT_WOOD", "" }, { "LOOT_CONTAINERS", "" }, { "LOOT_CUSTOM", "jeans" },
    };
    const std::vector<std::pair<const char *, const char *>> filler = {
        { "LOOT_BOOKS", "" }, { "LOOT_AMMO", "" }, { "LOOT_GUNS", "" }, { "LOOT_WEAPONS", "" },
        { "LOOT_CHEMICAL", "" }, { "LOOT_DRINK", "" }, { "LOOT_SEEDS", "" }, { "LOOT_CUSTOM", "katana" },
    };
    const std::vector<const char *> mix = { "jeans", "tshirt", "socks", "can_beans", "hammer", "scrap",
                                            "rock", "2x4", "bottle_plastic", "glass_shard", "welding_rod_steel", "pipe"
                                          };
    const tripoint_bub_ms pile_nw( 57, 70, 0 );
    std::vector<tripoint_bub_ms> pile;
    for( int dy = 0; dy < 7; ++dy ) {
        for( int dx = 0; dx < 7; ++dx ) {
            pile.push_back( pile_nw + tripoint( dx, dy, 0 ) );
        }
    }
    mapgen_place_zone( here.get_abs( pile_nw ), here.get_abs( pile.back() ),
                       zone_type_id( "LOOT_UNSORTED" ), faction_your_followers, "Unsorted" );
    for( int i = 0; i < zones; ++i ) {
        const int t = static_cast<int>( taking.size() );
        const auto &spec = sortable && i < t ? taking[i] : filler[( sortable ? i - t : i ) % filler.size()];
        const tripoint_bub_ms nw( 24 + 8 * ( i % 10 ), 22 + 8 * ( i / 10 ), 0 );
        mapgen_place_zone( here.get_abs( nw ), here.get_abs( nw + tripoint( 2, 2, 0 ) ),
                           zone_type_id( spec.first ), faction_your_followers,
                           std::string( spec.first ) + std::to_string( i ), spec.second );
    }
    if( carts ) {
        const std::vector<std::pair<const char *, const char *>> cart_zones = {
            { "LOOT_CUSTOM", "socks" }, { "LOOT_CUSTOM", "pipe" }, { "LOOT_CUSTOM", "c:books" },
        };
        for( size_t i = 0; i < cart_zones.size(); ++i ) {
            const tripoint_bub_ms pos( 70 + 3 * static_cast<int>( i ), 64, 0 );
            vehicle *cart = here.add_vehicle( vproto_id( "test_shopping_cart" ), pos, 0_degrees, 0,
                                              veh_spawn_status::UNDAMAGED );
            REQUIRE( cart != nullptr );
            cart->set_owner( u );
            mapgen_place_zone( here.get_abs( pos ), here.get_abs( pos ), zone_type_id( cart_zones[i].first ),
                               faction_your_followers, "cart" + std::to_string( i ), cart_zones[i].second );
        }
        here.check_vehicle_zones( 0 );
        mgr.cache_vzones();
    }
    mgr.cache_data();
    for( int i = 0; i < items; ++i ) {
        here.add_item( pile[i % pile.size()], item( itype_id( mix[( i / pile.size() ) % mix.size()] ),
                       calendar::turn_zero ) );
    }
    here.build_map_cache( 0, true );
    rng_set_engine_seed( 4243 );
    std::vector<std::string> steps;
    u.assign_activity( zone_sort_activity_actor() );
    bool finished = false;
    for( int t = 0; t < 4000; ++t ) {
        if( u.activity.is_null() && !u.is_auto_moving() ) {
            finished = true;
            break;
        }
        u.set_moves( u.get_speed() );
        if( u.is_auto_moving() ) {
            u.setpos( here, here.get_bub( *u.destination_point ) );
            here.build_map_cache( u.posz() );
            u.start_destination_activity();
            steps.push_back( string_format( "t%d arrive %s", t, u.pos_bub().to_string() ) );
        }
        while( u.get_moves() > 0 && u.activity ) {
            u.activity.do_turn( u );
            steps.push_back( string_format( "t%d moves %d pos %s act %s dest %d", t, u.get_moves(),
                                            u.pos_bub().to_string(), u.activity.id().str(), u.has_destination() ? 1 : 0 ) );
        }
        calendar::turn += 1_turns;
    }
    int left = 0;
    for( const tripoint_bub_ms &p : pile ) {
        left += static_cast<int>( here.i_at( p ).size() );
    }
    std::vector<std::string> msgs;
    for( const auto &m : Messages::recent_messages( 100000 ) ) {
        msgs.push_back( m.first + "|" + m.second );
    }
    CHECK( finished );
    CHECK( !steps.empty() );
    put_digest( name + "_steps", hash_lines( steps ) );
    put_digest( name + "_world", hash_lines( zone_world() ) );
    put_digest( name + "_messages", hash_lines( msgs ) );
    put_digest( name + "_left", static_cast<uint64_t>( left ) );
    put_digest( name + "_rng", next_roll() );
    printf( "[slim_equivalence] %s: %d of %d items left in the pile, %zu steps\n", name.c_str(), left,
            items, steps.size() );
    u.cancel_activity();
    u.clear_destination();
    zone_manager::get_manager().clear();
}

} // namespace

TEST_CASE( "slim_equivalence_zone_sort", "[.][slim_equivalence]" )
{
    zone_sort_scene( "zone_sort_categories", 20, 400, true, false );
    zone_sort_scene( "zone_sort_carts", 12, 250, true, true );
    zone_sort_scene( "zone_sort_only_carts", 20, 300, false, true );
}

// --- scene 5: scent -------------------------------------------------------

TEST_CASE( "slim_equivalence_scent", "[.][slim_equivalence]" )
{
    scene_timer tm( "scent" );
    items_world();
    map &here = get_map();
    avatar &u = get_avatar();
    scent_map &scent = get_scent();
    // a walled house with two doors and a window, the avatar walks in and out
    for( int x = 55; x <= 70; ++x ) {
        for( int y = 55; y <= 66; ++y ) {
            if( x == 55 || x == 70 || y == 55 || y == 66 ) {
                here.ter_set( tripoint_bub_ms( x, y, 0 ), ter_t_wall );
            }
        }
    }
    here.ter_set( tripoint_bub_ms( 62, 66, 0 ), ter_t_door_o );
    here.ter_set( tripoint_bub_ms( 70, 60, 0 ), ter_t_door_c );
    here.ter_set( tripoint_bub_ms( 55, 60, 0 ), ter_t_window );
    here.build_map_cache( 0, true );
    std::vector<tripoint_bub_ms> path;
    for( int y = 76; y >= 60; --y ) {
        path.emplace_back( 62, y, 0 );
    }
    for( int x = 63; x <= 69; ++x ) {
        path.emplace_back( x, 60, 0 );
    }
    u.setpos( here, path.front() );
    for( size_t i = 0; i < path.size() + 20; ++i ) {
        calendar::turn += 1_turns;
        if( i < path.size() ) {
            u.setpos( here, path[i] );
        }
        if( i == path.size() - 3 ) {
            here.ter_set( tripoint_bub_ms( 70, 60, 0 ), ter_t_door_o );
            here.ter_set( tripoint_bub_ms( 66, 55, 0 ), ter_t_floor );
        }
        scent.set( u.pos_bub(), 500, scent_sc_human );
        scent.update( u.pos_bub(), here );
        if( i % 5 == 4 ) {
            scent.decay();
            put_digest( string_format( "scent_step%02d", static_cast<int>( i ) ), scent_digest() );
        }
    }
    CHECK( scent.get( tripoint_bub_ms( 62, 70, 0 ) ) > 0 );
    CHECK( scent.get( tripoint_bub_ms( 60, 60, 0 ) ) > 0 );
}

// --- scene 6: item processing ---------------------------------------------

namespace
{

std::string serialize_exact( item &it )
{
    std::ostringstream os;
    JsonOut jsout( os );
    it.serialize( jsout );
    std::string out = std::regex_replace( os.str(), std::regex( "\"uid\":[0-9]+," ), "" );
    for( const item *nested : it.all_items_ptr() ) {
        out += string_format( " [%s T=%a]", nested->typeId().str(), units::to_kelvin( nested->temperature ) );
    }
    return out + string_format( " T=%a", units::to_kelvin( it.temperature ) );
}

} // namespace

TEST_CASE( "slim_equivalence_item_processing", "[.][slim_equivalence]" )
{
    for( const bool heat : { false, true } ) {
        const std::string pfx = heat ? "itemproc_heat" : "itemproc";
        scene_timer tm( pfx );
        debug_options opts( false, heat );
        items_world();
        map &here = get_map();
        avatar &u = get_avatar();
        const int fires[][3] = { { 50, 52, 3 }, { 59, 60, 2 }, { 60, 59, 1 }, { 71, 72, 3 }, { 36, 48, 3 } };
        for( const auto &f : fires ) {
            here.furn_set( tripoint_bub_ms( f[0], f[1], 0 ), furn_f_fireplace );
            here.add_field( tripoint_bub_ms( f[0], f[1], 0 ), field_fd_fire, f[2] );
        }
        for( int y = 44; y < 58; ++y ) {
            here.ter_set( tripoint_bub_ms( 55, y, 0 ), ter_t_wall );
        }
        here.build_map_cache( 0, true );
        const itype_id loose[] = { itype_id( "apple" ), itype_id( "gum" ), itype_id( "cig" ),
                                   itype_id( "can_beans" ), itype_id( "meat" )
                                 };
        for( int i = 0; i < 40; ++i ) {
            const tripoint_bub_ms p( 30 + ( i * 7 ) % 50, 40 + ( i * 11 ) % 40, 0 );
            here.add_item( p, item( loose[i % 5], calendar::turn ) );
            here.add_item( p, item( loose[( i + 2 ) % 5], calendar::turn - 3_hours ) );
            if( i % 7 == 0 ) {
                here.add_item( p, item::make_corpse( mon_zombie, calendar::turn - 1_hours ) );
            }
            if( i % 5 == 0 ) {
                item bag( itype_id( "bag_plastic" ), calendar::turn );
                bag.put_in( item( itype_id( "apple" ), calendar::turn ), pocket_type::CONTAINER );
                bag.put_in( item( itype_id( "gum" ), calendar::turn ), pocket_type::CONTAINER );
                here.add_item( p, bag );
            }
        }
        here.add_item( tripoint_bub_ms( 51, 52, 0 ), item( itype_id( "meat" ), calendar::turn ) );
        here.add_item( tripoint_bub_ms( 51, 52, 0 ), item( itype_id( "gum" ), calendar::turn ) );
        u.i_add( item( itype_id( "apple" ), calendar::turn ) );
        u.i_add( item( itype_id( "gum" ), calendar::turn ) );
        vehicle *van = here.add_vehicle( vehicle_prototype_cube_van, tripoint_bub_ms( 75, 50, 0 ),
                                         0_degrees, -1, veh_spawn_status::PRISTINE );
        REQUIRE( van != nullptr );
        van->engine_on = true;
        for( const vpart_reference &vp : van->get_any_parts( VPFLAG_CARGO ) ) {
            van->add_item( here, vp.part(), item( itype_id( "meat" ), calendar::turn ) );
            van->add_item( here, vp.part(), item( itype_id( "gum" ), calendar::turn ) );
        }
        rng_set_engine_seed( 4242 );
        for( int t = 1; t <= to_turns<int>( 30_minutes ); ++t ) {
            calendar::turn += 1_turns;
            get_weather().clear_temp_cache();
            here.process_items();
            u.process_items( &here );
            if( t % to_turns<int>( 10_minutes ) != 0 ) {
                continue;
            }
            std::vector<std::string> v;
            for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
                for( item &it : here.i_at( p ) ) {
                    v.push_back( p.to_string() + " " + serialize_exact( it ) );
                }
            }
            for( const vpart_reference &vp : van->get_any_parts( VPFLAG_CARGO ) ) {
                for( item &it : van->get_items( vp.part() ) ) {
                    v.push_back( "van " + serialize_exact( it ) );
                }
            }
            for( item_location &it : u.top_items_loc() ) {
                v.push_back( "carried " + serialize_exact( *it ) );
            }
            put_digest( string_format( "%s_t%d", pfx, t ), hash_lines( v ) );
            put_digest( string_format( "%s_t%d_rng", pfx, t ), next_roll() );
            CHECK( v.size() > 80 );
        }
        CHECK( units::to_kelvin( here.i_at( tripoint_bub_ms( 51, 52, 0 ) ).begin()->temperature ) >
               units::to_kelvin( get_weather().get_temperature( tripoint_bub_ms( 20, 100, 0 ) ) ) + 5 );
    }
}

namespace
{

// Long runs of identical items broken by odd ones out, a run of the first kind
// again after them, and interleaved near-identical items.
std::vector<item> identical_runs( int scale )
{
    std::vector<item> ret;
    const itype_id plank( "2x4" );
    const itype_id rod( "welding_rod_steel" );
    const auto add = [&ret]( const itype_id & id, int n ) {
        for( int i = 0; i < n; ++i ) {
            ret.emplace_back( id );
        }
    };
    add( plank, 12 * scale );
    ret.emplace_back( itype_id( "jeans" ) );
    add( plank, 6 * scale );
    add( itype_id( "rock" ), 4 * scale );
    for( int i = 0; i < 2 * scale; ++i ) {
        item it( plank );
        it.set_degradation( ( i % 2 ) * 500 );
        ret.push_back( it );
    }
    add( rod, 3 * scale );
    item labelled( rod );
    labelled.set_var( "label", std::string( "odd" ) );
    ret.push_back( labelled );
    add( rod, scale );
    add( plank, 2 * scale );
    return ret;
}

std::string npc_item_str( const item_location &loc )
{
    return string_format( "%s@%s", loc->typeId().str(), loc.pos_bub( get_map() ).to_string() );
}

std::vector<std::string> npc_scans( npc &guy )
{
    std::vector<std::string> v;
    const auto items = [&v]( const char *what, const std::vector<npc::scored_item> &r ) {
        v.emplace_back( what );
        for( const npc::scored_item &s : r ) {
            v.push_back( string_format( "%s:%.4f", npc_item_str( s.loc ), s.score ) );
        }
    };
    items( "food any", guy.find_nearby_food( npc::consume_filter::any ) );
    items( "food only", guy.find_nearby_food( npc::consume_filter::food_only ) );
    items( "drink only", guy.find_nearby_food( npc::consume_filter::drink_only ) );
    items( "clothing", guy.find_nearby_warm_clothing() );
    v.emplace_back( "water" );
    for( const npc::scored_water_source &s : guy.find_nearby_water_sources() ) {
        v.push_back( string_format( "%s:%d", s.pos.to_string(), s.dist ) );
    }
    return v;
}

// A stockpile of mostly junk with food and clothing scattered through it, part
// of it behind a wall, pools of water, and a shopping cart with food and a coat.
void npc_stockpile( const tripoint_bub_ms &c )
{
    map &here = get_map();
    const std::vector<itype_id> filler = { itype_id( "rock" ), itype_id( "scrap" ), itype_id( "stick" ) };
    int i = 0;
    for( const tripoint_bub_ms &p : here.points_in_radius( c, 6 ) ) {
        if( p == c ) {
            continue;
        }
        const int n = ( i * 7 ) % 13;
        for( int k = 0; k < n; ++k ) {
            here.add_item( p, item( filler[( i + k ) % filler.size()], calendar::turn ) );
        }
        if( i % 9 == 0 ) {
            here.add_item( p, item( itype_id( i % 2 ? "apple" : "bread" ), calendar::turn ) );
        }
        if( i % 11 == 0 ) {
            here.add_item( p, item( itype_id( i % 2 ? "tshirt" : "jeans" ), calendar::turn ) );
        }
        ++i;
    }
    for( int dy = -6; dy <= 6; ++dy ) {
        here.ter_set( c + point( 3, dy ), dy == 0 ? ter_str_id( "t_water_sh" ) : ter_t_wall );
    }
    here.ter_set( c + point( -4, -2 ), ter_str_id( "t_water_sh" ) );
    here.ter_set( c + point( 2, 5 ), ter_str_id( "t_water_sh" ) );
    here.ter_set( c + point( 5, 1 ), ter_str_id( "t_water_sh" ) );
    here.add_item( c + point( 5, 2 ), item( itype_id( "bread" ), calendar::turn ) );
    vehicle *cart = here.add_vehicle( vproto_id( "shopping_cart" ), c + point( -2, 3 ), 0_degrees,
                                      0, veh_spawn_status::UNDAMAGED );
    REQUIRE( cart != nullptr );
    const std::optional<vpart_reference> cargo = here.veh_at( c + point( -2, 3 ) ).cargo();
    REQUIRE( cargo );
    cart->add_item( here, cargo->part(), item( itype_id( "apple" ), calendar::turn ) );
    cart->add_item( here, cargo->part(), item( itype_id( "coat_winter" ), calendar::turn ) );
    cart->add_item( here, cargo->part(), item( itype_id( "rock" ), calendar::turn ) );
    here.invalidate_map_cache( c.z() );
    here.build_map_cache( c.z() );
}

} // namespace

TEST_CASE( "slim_equivalence_identical_piles", "[.][slim_equivalence]" )
{
    scene_timer tm( "identical_piles" );
    map &here = get_map();
    size_t rows = 0;
    for( const int scale : {
             1, 20
         } ) {
        const std::string sfx = std::to_string( scale );
        {
            items_world();
            const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
            for( item &it : identical_runs( scale ) ) {
                here.add_item( p, it );
            }
            for( item &it : identical_runs( 1 ) ) {
                here.add_item( p + tripoint::north, it );
            }
            const std::map<const item *, int> idx = index_items();
            advanced_inventory advinv;
            advinv.init();
            advinv.process_action( "ITEMS_E" );
            put_digest( "ident_aim_tile_" + sfx, pane_digest( advinv, idx, rows ) );
            CHECK( rows >= 6 );
            advinv.process_action( "ITEMS_AROUND" );
            put_digest( "ident_aim_all_" + sfx, pane_digest( advinv, idx, rows ) );
            eq_pickup ps( get_avatar() );
            ps.add_map_items( p );
            put_digest( "ident_menu_pickup_" + sfx, menu_digest( ps, idx ) );
            eq_selector sel( get_avatar() );
            sel.add_nearby_items( 1 );
            put_digest( "ident_menu_nearby_" + sfx, menu_digest( sel, idx ) );
        }
        {
            items_world();
            const tripoint_bub_ms p = get_avatar().pos_bub() + tripoint::east;
            item &bag = here.add_item( p, item( itype_id( "debug_backpack" ) ) );
            for( item &it : identical_runs( scale ) ) {
                REQUIRE( bag.put_in( it, pocket_type::CONTAINER ).success() );
            }
            const std::map<const item *, int> idx = index_items();
            advanced_inventory advinv;
            advinv.init();
            advanced_inventory_pane &pane = advinv.get_pane( advinv.get_src() );
            pane.container = item_location( map_cursor( here.get_abs( p ) ), &bag );
            pane.container_base_loc = AIM_EAST;
            pane.set_area( advinv.get_one_square( AIM_CONTAINER ) );
            put_digest( "ident_aim_container_" + sfx, pane_digest( advinv, idx, rows ) );
            CHECK( rows >= 4 );
            item_location loc( map_cursor( here.get_abs( p ) ), &bag );
            eq_examiner ex( get_avatar(), loc );
            ex.add_contained_items( loc );
            put_digest( "ident_menu_examine_" + sfx, menu_digest( ex, idx ) );
        }
        {
            items_world();
            avatar &u = get_avatar();
            u.worn.wear_item( u, item( itype_id( "debug_backpack" ) ), false, false );
            for( item &it : identical_runs( scale ) ) {
                u.i_add( it );
            }
            const std::map<const item *, int> idx = index_items();
            advanced_inventory advinv;
            advinv.init();
            advinv.process_action( "ITEMS_INVENTORY" );
            put_digest( "ident_aim_carried_" + sfx, pane_digest( advinv, idx, rows ) );
            eq_selector sel( u );
            sel.add_character_items( u );
            put_digest( "ident_menu_carried_" + sfx, menu_digest( sel, idx ) );
        }
    }
}

TEST_CASE( "slim_equivalence_npc_needs", "[.][slim_equivalence]" )
{
    scene_timer tm( "npc_needs" );
    override_option food_on( "NO_NPC_FOOD", "false" );
    map &here = get_map();
    // the scans themselves
    {
        reset_world( 9001, calendar::turn_zero + 12_hours );
        const tripoint_bub_ms c = get_avatar().pos_bub() + point( 0, 10 );
        npc &guy = spawn_npc( c.xy(), "test_talker" );
        clear_character( guy, true );
        guy.setpos( here, c );
        guy.set_hunger( 300 );
        guy.set_thirst( 300 );
        guy.set_stored_kcal( guy.get_healthy_kcal() / 2 );
        npc_stockpile( c );
        rng_set_engine_seed( 9001 );
        const std::vector<std::string> v = npc_scans( guy );
        put_digest( "npc_scans", hash_lines( v ) );
        put_digest( "npc_scans_rng", next_roll() );
        CHECK( v.size() > 10 );
    }
    // hungry, thirsty followers living next to the stockpile for a while
    for( const bool cold : {
             false, true
         } ) {
        const std::string pfx = cold ? "npc_turns_cold" : "npc_turns";
        reset_world( 4711, cold ? calendar::turn_zero + 30_days * 3 + 2_hours :
                     calendar::turn_zero + 12_hours );
        const tripoint_bub_ms c = get_avatar().pos_bub() + point( 0, 10 );
        npc_stockpile( c );
        std::vector<npc *> npcs;
        for( int i = 0; i < 3; ++i ) {
            const point_bub_ms at = c.xy() + point( i - 1, 1 );
            npc &guy = spawn_npc( at, "test_talker" );
            clear_character( guy, true );
            guy.setpos( here, tripoint_bub_ms( at, c.z() ) );
            guy.set_fac( faction_your_followers );
            guy.set_attitude( NPCATT_FOLLOW );
            guy.set_mission( NPC_MISSION_NULL );
            guy.set_hunger( 300 + 100 * i );
            guy.set_thirst( 300 + 50 * i );
            guy.set_stored_kcal( guy.get_healthy_kcal() / 2 );
            npcs.push_back( &guy );
        }
        rng_set_engine_seed( 4711 );
        const auto snapshot = [&]() {
            std::vector<std::string> v;
            for( const npc *guy : npcs ) {
                std::string s = string_format( "npc %s pos=%s moves=%d hunger=%d thirst=%d act=%s",
                                               guy->get_name(), guy->pos_bub().to_string(), guy->get_moves(),
                                               guy->get_hunger(), guy->get_thirst(), guy->activity.id().str() );
                guy->visit_items( [&s]( const item_location & it ) {
                    s += " " + it->typeId().str();
                    return VisitResponse::NEXT;
                } );
                v.push_back( s );
            }
            for( const tripoint_bub_ms &p : here.points_in_radius( c, 7 ) ) {
                for( const item &it : here.i_at( p ) ) {
                    v.push_back( p.to_string() + " " + it.typeId().str() + "/" + std::to_string( it.charges ) );
                }
            }
            return v;
        };
        for( int t = 0; t < 60; ++t ) {
            for( npc *guy : npcs ) {
                process_npc_turn( here, *guy );
            }
            calendar::turn += 1_turns;
            if( t % 20 == 19 ) {
                put_digest( string_format( "%s_t%02d", pfx, t + 1 ), hash_lines( snapshot() ) );
            }
        }
        std::vector<std::string> msgs;
        for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 0 ) ) {
            msgs.push_back( m.first + "|" + m.second );
        }
        put_digest( pfx + "_messages", hash_lines( msgs ) );
        put_digest( pfx + "_rng", next_roll() );
    }
}
