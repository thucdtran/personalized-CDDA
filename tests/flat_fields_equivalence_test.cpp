#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "effect.h"
#include "field.h"
#include "field_type.h"
#include "game.h"
#include "json.h"
#include "json_loader.h"
#include "level_cache.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "map_scale_constants.h"
#include "mapbuffer.h"
#include "monster.h"
#include "mtype.h"
#include "options_helpers.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "submap.h"
#include "type_id.h"
#include "weather.h"

// Flat field storage (field_block, src/field.h) must not change any outcome.
// Each scene is built from a fixed seed and run twice: with every bubble
// submap's fields in their own std::maps (the original storage, what
// CATA_NO_FLAT_FIELDS runs) and in field_blocks. After every turn, every field
// entry (type, intensity, alive, age, decay timer, causer), the scent map, the
// transparency and outside caches, the avatar's and monsters' effects and hit
// points, and the next world roll must be the same.
//
// A storage test also runs random operations (add, remove, find, iterate,
// insert and remove while iterating, copy, convert) on a block-backed field
// and a std::map-backed one side by side.

void build_burning_city( int houses, int windspeed );

static const field_type_str_id field_fd_fire( "fd_fire" );
static const field_type_str_id field_fd_smoke( "fd_smoke" );
static const field_type_str_id field_fd_toxic_gas( "fd_toxic_gas" );
static const field_type_str_id field_fd_tear_gas( "fd_tear_gas" );
static const field_type_str_id field_fd_acid( "fd_acid" );
static const field_type_str_id field_fd_blood( "fd_blood" );
static const field_type_str_id field_fd_electricity( "fd_electricity" );
static const field_type_str_id field_fd_dust( "fd_dust" );

static const furn_str_id furn_f_table( "f_table" );

static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const ter_str_id ter_t_brick_wall( "t_brick_wall" );
static const ter_str_id ter_t_concrete_roof( "t_concrete_roof" );

namespace
{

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

std::string causer_str( const field_entry &e )
{
    std::ostringstream os;
    JsonOut jo( os );
    e.get_effect_source().serialize( jo );
    return os.str();
}

std::string effects_str( const Creature &c )
{
    std::string s;
    for( const effect &e : c.get_effects() ) {
        s += e.get_id().str() + ":" + std::to_string( e.get_intensity() ) + ":" +
             std::to_string( to_turns<int>( e.get_duration() ) ) + ";";
    }
    return s;
}

struct turn_state {
    std::vector<std::tuple<int, int, int, int, int, int, int, int, std::string>> fields;
    std::vector<int> scent;
    std::vector<float> transparency;
    std::vector<char> outside;
    std::vector<std::string> creatures;
    int next_roll = 0;
    bool operator==( const turn_state &o ) const {
        return fields == o.fields && scent == o.scent && transparency == o.transparency &&
               outside == o.outside && creatures == o.creatures && next_roll == o.next_roll;
    }
};

turn_state take_state( bool caches )
{
    map &here = get_map();
    turn_state s;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                const field_entry &e = fe.second;
                s.fields.emplace_back( p.x(), p.y(), z, fe.first.to_i(), e.get_field_intensity(),
                                       e.is_field_alive() ? 1 : 0, to_turns<int>( e.get_field_age() ),
                                       to_turn<int>( e.get_decay_time() ), causer_str( e ) );
            }
        }
    }
    for( const tripoint_bub_ms &p : here.points_on_zlevel( 0 ) ) {
        s.scent.push_back( get_scent().get( p ) );
    }
    if( caches ) {
        for( int z = -1; z <= 1; ++z ) {
            here.build_map_cache( z );
            const level_cache &lc = here.access_cache( z );
            for( int x = 0; x < MAPSIZE_X; ++x ) {
                for( int y = 0; y < MAPSIZE_Y; ++y ) {
                    s.transparency.push_back( lc.transparency_cache[x][y] );
                    s.outside.push_back( lc.outside_cache[x][y] ? 1 : 0 );
                }
            }
        }
    }
    const avatar &u = get_avatar();
    s.creatures.push_back( "avatar " + std::to_string( u.get_hp() ) + " " + effects_str( u ) );
    for( const monster &m : g->all_monsters() ) {
        s.creatures.push_back( m.type->id.str() + " " + m.pos_bub().to_string() + " " +
                               std::to_string( m.get_hp() ) + " " + effects_str( m ) );
    }
    std::sort( s.creatures.begin() + 1, s.creatures.end() );
    cata_default_random_engine copy = rng_get_engine();
    s.next_roll = std::uniform_int_distribution<int>( 0, 1000000000 )( copy );
    return s;
}

// Every bubble submap through submap::store() and submap::load(), as a save
// and a load would: the fields continue from what was read back.
void save_load_roundtrip()
{
    map &here = get_map();
    const tripoint_abs_sm origin = here.get_abs_sub();
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                submap *sm = MAPBUFFER.lookup_submap( tripoint_abs_sm( origin.x() + x, origin.y() + y, z ) );
                if( sm == nullptr || sm->is_uniform() ) {
                    continue;
                }
                std::ostringstream os;
                JsonOut jo( os );
                jo.start_object();
                sm->store( jo );
                jo.end_object();
                submap fresh;
                JsonValue jv = json_loader::from_string( os.str() );
                JsonObject jobj = jv;
                for( JsonMember m : jobj ) {
                    fresh.load( m, m.name(), savegame_version );
                }
                int count = 0;
                for( int lx = 0; lx < SEEX; ++lx ) {
                    for( int ly = 0; ly < SEEY; ++ly ) {
                        const point_sm_ms l( lx, ly );
                        sm->get_field( l ) = fresh.get_field( l );
                        count += sm->get_field( l ).field_count();
                    }
                }
                sm->field_count = count;
            }
        }
    }
}

enum class scene { city, windy_city, levels, creatures, rare };

void build_scene_inner( scene kind );

void build_scene( scene kind )
{
    build_scene_inner( kind );
    // scent_map::reset() clears the scent but not the "has the player moved"
    // tracking that decides whether scent updates at all (scent stops after
    // 1000 turns without moving); it would carry over from whatever ran
    // before. Give every run the same start: the player "was" elsewhere.
    // Likewise the avatar's own scent strength, which drifts towards its
    // norm by one per turn and survives clear_avatar().
    map &h = get_map();
    get_scent().update( get_avatar().pos_bub() + tripoint( 1, 0, 0 ), h );
    get_scent().reset();
    get_avatar().scent = 500;
    // caches start from scratch (rebuilt incrementally from here on, as in
    // the game), not from whatever the last scene left
    map &here = h;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        here.set_transparency_cache_dirty( z );
        here.set_outside_cache_dirty( z );
        here.set_seen_cache_dirty( z );
    }
    for( int z = -1; z <= 1; ++z ) {
        here.build_map_cache( z );
    }
}

void build_scene_inner( scene kind )
{
    switch( kind ) {
        case scene::city:
            build_burning_city( 6, 0 );
            return;
        case scene::windy_city:
            build_burning_city( 4, 35 );
            return;
        default:
            break;
    }
    build_burning_city( 2, kind == scene::creatures ? 10 : 0 );
    map &here = get_map();
    const tripoint_bub_ms c( 40, 40, 0 );
    if( kind == scene::levels ) {
        // a room on z = 0 over a cellar (z = -1) and under an open floor
        // (z = 1): gas falls through the holes and rises through the roof's
        for( int dx = -5; dx <= 5; ++dx ) {
            for( int dy = -5; dy <= 5; ++dy ) {
                const bool edge = std::abs( dx ) == 5 || std::abs( dy ) == 5;
                for( int z = -1; z <= 0; ++z ) {
                    here.ter_set( c + tripoint( dx, dy, z ), edge ? ter_t_brick_wall : ter_t_floor );
                }
                here.ter_set( c + tripoint( dx, dy, 1 ), edge ? ter_t_brick_wall : ter_t_concrete_roof );
            }
        }
        for( const point &h : {
                 point( -2, -2 ), point( 3, 1 ), point( 0, 3 )
             } ) {
            here.ter_set( c + tripoint( h, 0 ), ter_t_open_air );
        }
        here.ter_set( c + tripoint( 1, -3, 1 ), ter_t_open_air );
        for( int i = 0; i < 6; ++i ) {
            here.add_field( c + tripoint( -3 + i, 1 - i % 3, 0 ), field_fd_smoke, 3 );
            here.add_field( c + tripoint( 2 - i, -2 + i % 2, 0 ), field_fd_toxic_gas, 2 + i % 2 );
        }
    } else if( kind == scene::creatures ) {
        // what game::do_turn() needs to replay (as in determinism_test.cpp)
        g->new_game = false;
        g->set_safe_mode( SAFE_MODE_OFF );
        sounds::reset_sounds();
        sounds::reset_markers();
        get_weather().set_nextweather( calendar::turn );
        get_weather().update_weather();
        avatar &u = get_avatar();
        // setpos(), not g->place_player(): placing the avatar this far from
        // the bubble's centre can shift the map, pulling in submaps from
        // outside the cleared area with whatever earlier tests left there
        u.setpos( here, c, false );
        u.set_moves( 0 );
        for( int i = 0; i < 4; ++i ) {
            spawn_test_monster( i % 2 ? "mon_zombie" : "mon_dog", c + tripoint( 2 + i, -1 + i % 2, 0 ) );
        }
        for( int dx = -3; dx <= 6; ++dx ) {
            for( int dy = -3; dy <= 3; ++dy ) {
                if( ( dx + dy ) % 2 == 0 ) {
                    here.add_field( c + tripoint( dx, dy, 0 ), field_fd_smoke, 2 + ( dx & 1 ) );
                } else if( dx % 3 == 0 ) {
                    here.add_field( c + tripoint( dx, dy, 0 ), field_fd_tear_gas, 2 );
                }
            }
        }
        here.add_field( c, field_fd_toxic_gas, 3 );
    } else {
        // the rare processors: acid (falls), blood (no gas), electricity,
        // dust, next to the fires and gas
        for( int i = 0; i < 8; ++i ) {
            here.add_field( c + tripoint( i, 2, 0 ), field_fd_acid, 1 + i % 3 );
            here.add_field( c + tripoint( i, 4, 0 ), field_fd_blood, 1 + i % 3 );
            here.add_field( c + tripoint( i, 6, 0 ), field_fd_electricity, 1 + i % 3 );
            here.add_field( c + tripoint( i, 8, 0 ), field_fd_dust, 1 + i % 2 );
            here.add_field( c + tripoint( i, 10, 1 ), field_fd_acid, 2 );
        }
    }
    here.build_map_cache( 0, true );
}

// Every bubble submap's terrain facts against a fresh computation.
int stale_terrain_facts()
{
    map &here = get_map();
    const tripoint_abs_sm origin = here.get_abs_sub();
    int stale = 0;
    for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
        for( int x = 0; x < MAPSIZE; ++x ) {
            for( int y = 0; y < MAPSIZE; ++y ) {
                const submap *sm = MAPBUFFER.lookup_submap( tripoint_abs_sm( origin.x() + x, origin.y() + y, z ) );
                if( sm == nullptr ) {
                    continue;
                }
                for( int lx = 0; lx < SEEX; ++lx ) {
                    for( int ly = 0; ly < SEEY; ++ly ) {
                        stale += sm->gas_passable( point_sm_ms( lx, ly ) ) !=
                                 sm->gas_passable_uncached( point_sm_ms( lx, ly ) );
                    }
                }
            }
        }
    }
    return stale;
}

// CATA_FLAT_TEST_TRACE=<prefix>: every measured run writes its world-RNG
// draws (with callers) to <prefix>.<n>, n = 1, 2, ... in run order, in the
// format tools/perf/rng-trace-diff.sh reads (as [determinism]'s traces).
int trace_run_counter = 0;

void write_trace( const std::string &file )
{
    std::ofstream o( file );
    o << "base " << rng_trace_base_offset() << "\n";
    for( const rng_trace_entry &e : rng_trace() ) {
        o << e.turn << " " << e.state;
        for( const std::ptrdiff_t fr : e.frames ) {
            o << " " << std::hex << fr << std::dec;
        }
        o << "\n";
    }
    rng_trace().clear();
}

std::vector<turn_state> run_scene( scene kind, bool flat, int turns, int roundtrip_at = -1 )
{
    rng_set_engine_seed( 777 );
    flat_fields_check::verify = true;
    set_bubble_flat( flat );
    build_scene( kind );
    set_bubble_flat( flat );
    map &here = get_map();
    std::vector<turn_state> states;
    const char *trace_prefix = std::getenv( "CATA_FLAT_TEST_TRACE" );
    rng_set_engine_seed( 4321 );
    if( trace_prefix ) {
        rng_trace().clear();
        rng_trace_enable( true );
    }
    for( int t = 0; t < turns; ++t ) {
        if( t == roundtrip_at ) {
            save_load_roundtrip();
        }
        if( kind == scene::levels && t == 8 ) {
            // terrain changes mid-run: a wall opens, a hole closes, a
            // table appears (the facts must follow)
            const tripoint_bub_ms c( 40, 40, 0 );
            here.ter_set( c + tripoint( 5, 0, 0 ), ter_t_floor );
            here.ter_set( c + tripoint( -2, -2, 0 ), ter_t_floor );
            here.furn_set( c + tripoint( 1, 1, 0 ), furn_f_table );
        }
        if( kind == scene::creatures ) {
            avatar &u = get_avatar();
            u.set_moves( 0 );
            u.set_all_parts_hp_to_max();
            g->do_turn();
        } else {
            here.process_fields();
            calendar::turn += 1_turns;
        }
        states.push_back( take_state( t % 5 == 0 || t == turns - 1 ) );
        if( flat ) {
            CHECK( stale_terrain_facts() == 0 );
        }
    }
    if( trace_prefix ) {
        rng_trace_enable( false );
        write_trace( std::string( trace_prefix ) + "." + std::to_string( ++trace_run_counter ) );
    }
    set_bubble_flat( true );
    CHECK( flat_fields_check::mismatches == 0 );
    flat_fields_check::verify = false;
    return states;
}

void check_same( const std::vector<turn_state> &a, const std::vector<turn_state> &b )
{
    REQUIRE( a.size() == b.size() );
    for( size_t t = 0; t < a.size(); ++t ) {
        CAPTURE( t );
        CHECK( a[t].fields.size() == b[t].fields.size() );
        CHECK( a[t].fields == b[t].fields );
        CHECK( a[t].scent == b[t].scent );
        CHECK( a[t].transparency == b[t].transparency );
        CHECK( a[t].outside == b[t].outside );
        CHECK( a[t].creatures == b[t].creatures );
        CHECK( a[t].next_roll == b[t].next_roll );
        if( !( a[t] == b[t] ) ) {
            break;
        }
    }
}

} // namespace

TEST_CASE( "flat_fields_storage_matches_map", "[field][flat_fields]" )
{
    std::vector<field_type_id> types;
    for( const field_type &ft : field_types::get_all() ) {
        if( ft.id != fd_null ) {
            types.push_back( ft.id.id() );
        }
    }
    REQUIRE( types.size() > 10 );
    field_block blk;
    std::vector<field> flat( 4 );
    std::vector<field> ref( 4 );
    for( int i = 0; i < 4; ++i ) {
        flat[i].set_storage( &blk, 17 + i );
    }
    const auto dump = []( const field & f ) {
        std::vector<std::tuple<int, int, int, int, int>> r;
        for( const auto &e : f ) {
            r.emplace_back( e.first.to_i(), e.second.get_field_type().to_i(), e.second.get_field_intensity(),
                            e.second.is_field_alive(), to_turns<int>( e.second.get_field_age() ) );
        }
        r.emplace_back( f.displayed_field_type().to_i(), f.field_count(), 0, 0, 0 );
        return r;
    };
    rng_set_engine_seed( 99 );
    for( int step = 0; step < 20000; ++step ) {
        const int i = rng( 0, 3 );
        const field_type_id t = types[rng( 0, std::min<int>( 20, types.size() ) - 1 )];
        const int op = rng( 0, 7 );
        CAPTURE( step, op, t.id().str() );
        if( op <= 2 ) {
            const int in = rng( -1, 4 );
            const time_duration age = time_duration::from_turns( rng( 0, 50 ) );
            CHECK( flat[i].add_field( t, in, age ) == ref[i].add_field( t, in, age ) );
        } else if( op == 3 ) {
            CHECK( flat[i].remove_field( t ) == ref[i].remove_field( t ) );
        } else if( op == 4 ) {
            field_entry *a = flat[i].find_field( t, step % 2 );
            field_entry *b = ref[i].find_field( t, step % 2 );
            REQUIRE( ( a == nullptr ) == ( b == nullptr ) );
            if( a ) {
                const int v = rng( -1, 4 );
                a->set_field_intensity( v );
                b->set_field_intensity( v );
            }
        } else if( op == 5 ) {
            // walk, adding a type and removing the current entry on the way
            auto fa = flat[i].begin();
            auto fb = ref[i].begin();
            while( fa != flat[i].end() && fb != ref[i].end() ) {
                REQUIRE( fa->first == fb->first );
                if( rng( 0, 3 ) == 0 ) {
                    flat[i].add_field( t, 1 );
                    ref[i].add_field( t, 1 );
                }
                if( rng( 0, 3 ) == 0 ) {
                    flat[i].remove_field( fa++ );
                    ref[i].remove_field( fb++ );
                } else {
                    ++fa;
                    ++fb;
                }
            }
            CHECK( ( fa == flat[i].end() ) == ( fb == ref[i].end() ) );
        } else if( op == 6 ) {
            const int j = rng( 0, 3 );
            flat[i] = flat[j];
            ref[i] = ref[j];
            const field copy = flat[i];
            CHECK( dump( copy ) == dump( ref[i] ) );
        } else if( rng( 0, 50 ) == 0 ) {
            flat[i].clear();
            ref[i].clear();
        }
        CHECK( dump( flat[i] ) == dump( ref[i] ) );
    }
    for( int i = 0; i < 4; ++i ) {
        flat[i].set_storage( nullptr, 0 );
        CHECK( dump( flat[i] ) == dump( ref[i] ) );
    }
}

TEST_CASE( "flat_fields_are_equivalent", "[field][fire][flat_fields]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const std::vector<std::tuple<scene, std::string, int>> scenes = {
        { scene::city, "6x6 burning city", 30 },
        { scene::windy_city, "4x4 burning city, wind 35", 30 },
        { scene::levels, "gas falling and rising between z-levels", 40 },
        { scene::creatures, "avatar and monsters standing in gas (do_turn)", 20 },
        { scene::rare, "acid, blood, electricity, dust", 30 },
    };
    // first runs in a process make lazy one-off random draws
    ( void )run_scene( scene::rare, false, 2 );
    ( void )run_scene( scene::rare, true, 2 );
    for( const auto &sc : scenes ) {
        CAPTURE( std::get<1>( sc ) );
        const int turns = std::get<2>( sc );
        // the first runs of a scene in a process make lazy one-off draws
        ( void )run_scene( std::get<0>( sc ), false, 3 );
        const std::vector<turn_state> a = run_scene( std::get<0>( sc ), false, turns );
        const std::vector<turn_state> a2 = run_scene( std::get<0>( sc ), false, turns );
        const std::vector<turn_state> b = run_scene( std::get<0>( sc ), true, turns );
        CHECK( a.back().fields.size() > 100 );
        INFO( "original storage, run twice" );
        check_same( a, a2 );
        INFO( "original storage vs flat" );
        check_same( a, b );
    }
    SECTION( "save and load mid-run" ) {
        const std::vector<turn_state> a = run_scene( scene::city, false, 25, 12 );
        const std::vector<turn_state> b = run_scene( scene::city, true, 25, 12 );
        check_same( a, b );
    }
}
