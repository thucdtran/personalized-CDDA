// Random actions, every fast path on against every fast path off
// (tools/perf/SWITCHES.md).
//
// A populated map (a house with furniture and stockpiled items, a fire, an NPC,
// animals, a car) and a seeded run of random actions: pick up, drop, wield, eat,
// craft, disassemble, seal and open containers, bash and burn terrain, smash
// furniture, drive and damage the car, let time pass (rot, thaw, fire spread,
// monsters and the NPC acting), walk, and save and reload the map. After every
// action the game runs a turn, and the world is digested: next random number,
// avatar (position, HP, moves, stamina, effects), inventories, map items, fields,
// terrain and furniture, monsters, the NPC, vehicles.
//
// The same seed runs three times: every fast path on (the game's defaults), every
// fast path off (each registered fast path set to its original code), and every
// fast path on with Verify caches (CATA_VERIFY_CACHES). All three must give the
// same digest after every step, and Verify caches must find no stale cache.
// On a difference the test reports the first step and part that differs, and
// which single fast path turned off alone reproduces the "off" run there.
//
//   ./tests/cata_test "[random_actions]"            short (120 steps, seed 1)
//   ./tests/cata_test "[random_actions_long]"       long (3000 steps, seeds 1-3)
//   CATA_RANDOM_ACTIONS_STEPS=n CATA_RANDOM_ACTIONS_SEEDS=a,b ...  override both
//   ./tests/cata_test --mods=magiclysm,mindovermatter,xedra_evolved "[random_actions]"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

#include "activity_tracker.h"
#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "coordinates.h"
#include "creature_tracker.h"
#include "effect.h"
#include "faction.h"
#include "field.h"
#include "game.h"
#include "item.h"
#include "item_location.h"
#include "item_pocket.h"
#include "itype.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "mapbuffer.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "options_helpers.h"
#include "perf_switches.h"
#include "player_activity.h"
#include "player_helpers.h"
#include "point.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "string_formatter.h"
#include "temp_crafting_inventory.h"
#include "type_id.h"
#include "veh_type.h"
#include "vehicle.h"
#include "vpart_position.h"
#include "weather.h"
#include "weather_gen.h"

static const field_type_str_id field_fd_fire( "fd_fire" );

static const faction_id faction_your_followers( "your_followers" );

static const furn_str_id furn_f_locker( "f_locker" );
static const furn_str_id furn_f_table( "f_table" );

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_9mm( "9mm" );
static const itype_id itype_apple( "apple" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_bottle_plastic( "bottle_plastic" );
static const itype_id itype_bread( "bread" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_crowbar( "crowbar" );
static const itype_id itype_glass_shard( "glass_shard" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_lighter( "lighter" );
static const itype_id itype_log( "log" );
static const itype_id itype_meat( "meat" );
static const itype_id itype_meat_cooked( "meat_cooked" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_scrap( "scrap" );
static const itype_id itype_socks( "socks" );
static const itype_id itype_stick( "stick" );
static const itype_id itype_tshirt( "tshirt" );
static const itype_id itype_water_clean( "water_clean" );

static const ter_str_id ter_t_door_c( "t_door_c" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_wall( "t_wall" );
static const ter_str_id ter_t_window( "t_window" );

static const vproto_id vehicle_prototype_car( "car" );

namespace
{

using perf_switches::entry;

enum class run_mode { fast, slow, verify };

const char *mode_name( run_mode m )
{
    return m == run_mode::fast ? "all fast paths on" : m == run_mode::slow ?
           "all fast paths off" : "fast paths on, Verify caches";
}

// The value that turns a fast path on or off (see perf_switches::role).
int fast_path_value( const entry &e, bool on )
{
    if( e.type == perf_switches::kind::integer ) {
        return on ? std::clamp( std::atoi( e.flip_env ), e.min_value, e.max_value ) : e.default_value;
    }
    return on ? e.default_value : 1 - e.default_value;
}

bool is_fast_path( const entry &e )
{
    return e.runtime() && !e.changes_results && e.kind_of == perf_switches::role::fast_path;
}

// Diagnostics (random_actions_order_probe): fast paths flipped the other way
// in every run, by name
std::vector<std::string> &probe_flipped()
{
    static std::vector<std::string> names;
    return names;
}

// every fast path on or off; `except` (if any) and probe_flipped() the other way
void set_fast_paths( bool on, const entry *except = nullptr )
{
    const std::vector<std::string> &flipped = probe_flipped();
    for( entry &e : perf_switches::all() ) {
        if( is_fast_path( e ) ) {
            const bool flip = &e == except ||
                              std::find( flipped.begin(), flipped.end(), e.name ) != flipped.end();
            REQUIRE( perf_switches::set( e, fast_path_value( e, flip ? !on : on ) ) );
        }
    }
}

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
    }
};

void mix_item( fnv &f, const item &it )
{
    f.mix( it.typeId().str() );
    f.mix( static_cast<uint64_t>( it.charges ) );
    f.mix( static_cast<uint64_t>( it.damage() ) );
    f.mix( static_cast<uint64_t>( it.burnt ) );
    f.mix( static_cast<uint64_t>( to_turns<int>( it.get_rot() ) ) );
    f.mix( static_cast<uint64_t>( std::lround( units::to_kelvin( it.temperature ) * 100 ) ) );
    f.mix( static_cast<uint64_t>( to_milligram( it.weight() ) ) );
    for( const item *c : it.all_items_top() ) {
        f.mix( 0xc0ffeeULL );
        mix_item( f, *c );
    }
    for( const item_pocket *p : it.get_container_pockets() ) {
        f.mix( p->sealed() ? 1 : 2 );
    }
}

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

void mix_character( fnv &f, const Character &c )
{
    f.mix( c.pos_abs().to_string() );
    f.mix( static_cast<uint64_t>( c.get_hp() ) );
    f.mix( static_cast<uint64_t>( c.get_moves() ) );
    f.mix( static_cast<uint64_t>( c.get_stamina() ) );
    f.mix( static_cast<uint64_t>( c.get_stored_kcal() ) );
    f.mix( effects_str( c ) );
    f.mix( c.activity ? c.activity.id().str() : std::string( "-" ) );
    for( const item_location &it : const_cast<Character &>( c ).top_items_loc() ) {
        mix_item( f, *it );
    }
    const item_location w = const_cast<Character &>( c ).get_wielded_item();
    f.mix( w ? w->typeId().str() : std::string( "-" ) );
}

// The state behind the digest, as text (one fact per line), to show what
// differs when two runs part.
void describe_item( std::vector<std::string> &out, const std::string &where, const item &it,
                    int depth = 0 )
{
    std::string sealed;
    for( const item_pocket *p : it.get_container_pockets() ) {
        sealed += p->sealed() ? "S" : "-";
    }
    out.push_back( string_format( "%s %s%s charges %d damage %d burnt %d rot %d temp %.2f weight %d mg pockets %s",
                                  where, std::string( depth * 2, ' ' ), it.typeId().str(), it.charges, it.damage(), it.burnt,
                                  to_turns<int>( it.get_rot() ), units::to_kelvin( it.temperature ),
                                  static_cast<int>( to_milligram( it.weight() ) ), sealed ) );
    for( const item *c : it.all_items_top() ) {
        describe_item( out, where, *c, depth + 1 );
    }
}

std::vector<std::string> describe_world()
{
    std::vector<std::string> out;
    for( Character *c : std::vector<Character *> { &get_avatar() } ) {
        out.push_back( string_format( "avatar at %s hp %d moves %d stamina %d kcal %d activity %s effects %s",
                                      c->pos_abs().to_string(), c->get_hp(), c->get_moves(), c->get_stamina(),
                                      c->get_stored_kcal(), c->activity ? c->activity.id().str() : "-", effects_str( *c ) ) );
        for( const item_location &it : c->top_items_loc() ) {
            describe_item( out, "avatar carries", *it );
        }
    }
    map &here = get_map();
    for( int z = -1; z <= 1; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const item &i : here.i_at( p ) ) {
                describe_item( out, "item at " + p.to_string(), i );
            }
        }
    }
    std::vector<std::string> mons;
    for( const monster &m : g->all_monsters() ) {
        mons.push_back( string_format( "monster at %s %s hp %d moves %d effects %s",
                                       m.pos_abs().to_string(), m.type->id.str(), m.get_hp(), m.get_moves(), effects_str( m ) ) );
    }
    std::sort( mons.begin(), mons.end() );
    out.insert( out.end(), mons.begin(), mons.end() );
    for( int z = -1; z <= 1; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            for( const auto &fe : here.field_at( p ) ) {
                out.push_back( string_format( "field at %s %s intensity %d age %d", p.to_string(),
                                              fe.first.id().str(), fe.second.get_field_intensity(),
                                              to_turns<int>( fe.second.get_field_age() ) ) );
            }
        }
    }
    return out;
}

struct step_digest {
    std::string action;
    uint64_t rng = 0;
    uint64_t avatar = 0;
    uint64_t npcs = 0;
    uint64_t items = 0;
    uint64_t fields = 0;
    uint64_t terrain = 0;
    uint64_t monsters = 0;
    uint64_t vehicles = 0;

    auto parts() const {
        return std::tie( rng, avatar, npcs, items, fields, terrain, monsters, vehicles );
    }
    bool operator==( const step_digest &o ) const {
        return parts() == o.parts();
    }
    std::string differs_in( const step_digest &o ) const {
        std::string out;
        const auto add = [&]( const char *n, uint64_t a, uint64_t b ) {
            if( a != b ) {
                out += std::string( out.empty() ? "" : ", " ) + n;
            }
        };
        add( "next random number", rng, o.rng );
        add( "avatar", avatar, o.avatar );
        add( "NPCs", npcs, o.npcs );
        add( "map items", items, o.items );
        add( "fields", fields, o.fields );
        add( "terrain/furniture", terrain, o.terrain );
        add( "monsters", monsters, o.monsters );
        add( "vehicles", vehicles, o.vehicles );
        return out;
    }
};

step_digest digest( const std::string &action )
{
    map &here = get_map();
    step_digest d;
    d.action = action;
    {
        cata_default_random_engine copy = rng_get_engine();
        d.rng = copy();
    }
    fnv a;
    mix_character( a, get_avatar() );
    d.avatar = a.h;
    fnv n;
    for( const npc &guy : g->all_npcs() ) {
        mix_character( n, guy );
    }
    d.npcs = n.h;
    fnv it;
    fnv fl;
    fnv tr;
    for( int z = -1; z <= 1; ++z ) {
        for( const tripoint_bub_ms &p : here.points_on_zlevel( z ) ) {
            const uint64_t key = static_cast<uint64_t>( p.x() * 1000 + p.y() * 10 + z + 10 );
            tr.mix( key );
            tr.mix( static_cast<uint64_t>( here.ter( p ).to_i() ) );
            tr.mix( static_cast<uint64_t>( here.furn( p ).to_i() ) );
            for( const auto &fe : here.field_at( p ) ) {
                fl.mix( key );
                fl.mix( fe.first.id().str() );
                fl.mix( static_cast<uint64_t>( fe.second.get_field_intensity() ) );
                fl.mix( static_cast<uint64_t>( to_turns<int>( fe.second.get_field_age() ) ) );
            }
            if( here.has_items( p ) ) {
                it.mix( key );
                for( const item &i : here.i_at( p ) ) {
                    mix_item( it, i );
                }
            }
        }
    }
    d.items = it.h;
    d.fields = fl.h;
    d.terrain = tr.h;
    std::vector<std::tuple<std::string, std::string, int, int, std::string>> mons;
    for( const monster &m : g->all_monsters() ) {
        mons.emplace_back( m.pos_abs().to_string(), m.type->id.str(), m.get_hp(), m.get_moves(),
                           effects_str( m ) );
    }
    std::sort( mons.begin(), mons.end() );
    fnv mo;
    for( const auto &t : mons ) {
        mo.mix( std::get<0>( t ) );
        mo.mix( std::get<1>( t ) );
        mo.mix( static_cast<uint64_t>( std::get<2>( t ) ) );
        mo.mix( static_cast<uint64_t>( std::get<3>( t ) ) );
        mo.mix( std::get<4>( t ) );
    }
    d.monsters = mo.h;
    fnv ve;
    std::vector<std::string> vehs;
    for( const wrapped_vehicle &wv : here.get_vehicles() ) {
        const vehicle &v = *wv.v;
        std::string s = v.pos_abs().to_string() + " " + std::to_string( v.velocity ) + " " +
                        std::to_string( v.face.dir().value() );
        for( const vpart_reference &vp : v.get_all_parts() ) {
            s += " " + vp.part().info().id.str() + ":" + std::to_string( vp.part().damage() );
        }
        vehs.push_back( s );
    }
    std::sort( vehs.begin(), vehs.end() );
    for( const std::string &s : vehs ) {
        ve.mix( s );
    }
    d.vehicles = ve.h;
    return d;
}

// Recipes the test can craft from components alone (no tools, qualities,
// proficiencies or skill), in recipe id order.
std::vector<const recipe *> simple_recipes()
{
    std::vector<const recipe *> out;
    for( const auto &e : recipe_dict ) {
        const recipe &r = e.second;
        if( r.obsolete || r.is_practice() || r.is_nested() || r.is_blueprint() || r.difficulty != 0 ||
            !r.required_proficiencies().empty() || !r.result() || r.result()->phase != phase_id::SOLID ) {
            continue;
        }
        const requirement_data &req = r.simple_requirements();
        if( !req.get_tools().empty() || !req.get_qualities().empty() || req.get_components().empty() ) {
            continue;
        }
        bool simple = true;
        for( const std::vector<item_comp> &alt : req.get_components() ) {
            // one choice per slot: no "which component?" question
            if( alt.size() != 1 || !alt.front().type.is_valid() || alt.front().count > 10 ||
                alt.front().type->phase != phase_id::SOLID || item::count_by_charges( alt.front().type ) ) {
                simple = false;
                break;
            }
        }
        if( simple ) {
            out.push_back( &r );
        }
        if( out.size() >= 8 ) {
            break;
        }
    }
    return out;
}

// Crafting and disassembly ask where to put the result when the hands are full.
void free_hands( avatar &u )
{
    const item_location w = u.get_wielded_item();
    if( w ) {
        item held = *w;
        u.remove_weapon();
        u.i_add_or_drop( held );
    }
}

// Runs an activity the way crafting_test does, up to a bound.
void drive_activity( avatar &u, int max_dispatches )
{
    for( int i = 0; i < max_dispatches && u.activity; ++i ) {
        u.set_moves( 100 );
        u.activity.do_turn( u );
    }
    if( u.activity ) {
        u.cancel_activity();
    }
}

void build_scene( unsigned int seed, const tripoint_bub_ms &c )
{
    map &here = get_map();
    avatar &u = get_avatar();
    // the house: walls, a door, a window, a table and a locker
    for( int x = 3; x <= 13; ++x ) {
        for( int y = -5; y <= 5; ++y ) {
            const tripoint_bub_ms p = c + tripoint( x, y, 0 );
            const bool edge = x == 3 || x == 13 || y == -5 || y == 5;
            here.ter_set( p, edge ? ter_t_wall : ter_t_floor );
        }
    }
    here.ter_set( c + tripoint( 3, 0, 0 ), ter_t_door_c );
    here.ter_set( c + tripoint( 8, -5, 0 ), ter_t_window );
    here.furn_set( c + tripoint( 5, -2, 0 ), furn_f_table );
    here.furn_set( c + tripoint( 11, 3, 0 ), furn_f_locker );

    const itype_id stock[] = { itype_apple, itype_bread, itype_meat, itype_meat_cooked, itype_can_beans,
                               itype_2x4, itype_stick, itype_log, itype_rock, itype_scrap, itype_nail,
                               itype_jeans, itype_tshirt, itype_socks, itype_glass_shard
                             };
    std::mt19937 pick( seed );
    for( int x = 4; x <= 12; ++x ) {
        for( int y = -4; y <= 4; ++y ) {
            const tripoint_bub_ms p = c + tripoint( x, y, 0 );
            const int n = static_cast<int>( pick() % 4 );
            for( int i = 0; i < n; ++i ) {
                here.add_item_or_charges( p, item( stock[pick() % std::size( stock )] ) );
            }
        }
    }
    item bottle( itype_bottle_plastic );
    bottle.put_in( item( itype_water_clean, calendar::turn, 2 ), pocket_type::CONTAINER );
    here.add_item_or_charges( c + tripoint( 5, -2, 0 ), bottle );
    here.add_item_or_charges( c + tripoint( 11, 3, 0 ), item( itype_9mm, calendar::turn, 30 ) );

    // the avatar: a backpack with tools and food
    item pack( itype_backpack );
    pack.put_in( item( itype_hammer ), pocket_type::CONTAINER );
    pack.put_in( item( itype_knife_hunting ), pocket_type::CONTAINER );
    pack.put_in( item( itype_crowbar ), pocket_type::CONTAINER );
    pack.put_in( item( itype_lighter ), pocket_type::CONTAINER );
    pack.put_in( item( itype_can_beans ), pocket_type::CONTAINER );
    pack.put_in( item( itype_apple ), pocket_type::CONTAINER );
    u.wear_item( pack, false );
    u.i_add( item( itype_2x4 ) );

    // a fire outside, on a pile of wood
    for( int i = 0; i < 4; ++i ) {
        here.add_item_or_charges( c + tripoint( -8, -8, 0 ), item( itype_2x4 ) );
    }
    here.add_field( c + tripoint( -8, -8, 0 ), field_fd_fire, 2 );

    REQUIRE( here.add_vehicle( vehicle_prototype_car, c + tripoint( -12, 10, 0 ), 0_degrees, 70,
                               veh_spawn_status::DEFAULT_LIGHT_DMG ) );
    const char *const animals[] = { "mon_chicken", "mon_rabbit", "mon_deer", "mon_squirrel" };
    for( int i = 0; i < 6; ++i ) {
        spawn_test_monster( animals[i % 4], c + tripoint( -10 + 4 * i, -14 + ( i % 3 ), 0 ) );
    }
    // a follower (a test_talker left as it is walks up to talk, which opens a dialogue)
    npc &guy = spawn_npc( ( c + tripoint( -4, 6, 0 ) ).xy(), "test_talker" );
    guy.set_fac( faction_your_followers );
    guy.set_attitude( NPCATT_FOLLOW );
    guy.set_mission( NPC_MISSION_NULL );
    guy.i_add( item( itype_apple ) );
    here.build_map_cache( 0, true );
}

struct actions {
    std::mt19937 pick;
    tripoint_bub_ms c;
    std::vector<const recipe *> recipes;

    int roll( int lo, int hi ) {
        return lo + static_cast<int>( pick() % static_cast<unsigned>( hi - lo + 1 ) );
    }
    tripoint_bub_ms house_tile() {
        return c + tripoint( roll( 3, 13 ), roll( -5, 5 ), 0 );
    }
    tripoint_bub_ms near_avatar() {
        return get_avatar().pos_bub() + tripoint( roll( -1, 1 ), roll( -1, 1 ), 0 );
    }

    // one action; returns its name
    std::string act() {
        avatar &u = get_avatar();
        map &here = get_map();
        const int what = roll( 0, 15 );
        switch( what ) {
            case 0: {
                // pick up something near the avatar (or in the house)
                const tripoint_bub_ms p = roll( 0, 1 ) ? near_avatar() : house_tile();
                map_stack st = here.i_at( p );
                if( st.empty() ) {
                    return "pick up: nothing";
                }
                const int n = roll( 0, static_cast<int>( st.size() ) - 1 );
                auto it = st.begin();
                std::advance( it, n );
                item taken = *it;
                here.i_rem( p, it );
                u.i_add_or_drop( taken );
                return "pick up " + taken.typeId().str();
            }
            case 1: {
                std::vector<item_location> inv = u.top_items_loc();
                if( inv.empty() ) {
                    return "drop: nothing";
                }
                item_location loc = inv[roll( 0, static_cast<int>( inv.size() ) - 1 )];
                if( loc.get_item() == u.get_wielded_item().get_item() || u.is_worn( *loc ) ) {
                    return "drop: worn or wielded";
                }
                const std::string name = loc->typeId().str();
                here.add_item_or_charges( near_avatar(), *loc );
                loc.remove_item();
                return "drop " + name;
            }
            case 2: {
                std::vector<item_location> inv = u.top_items_loc();
                if( inv.empty() ) {
                    return "wield: nothing";
                }
                item_location loc = inv[roll( 0, static_cast<int>( inv.size() ) - 1 )];
                if( u.is_worn( *loc ) ) {
                    return "wield: worn";
                }
                const std::string name = loc->typeId().str();
                u.wield( loc );
                return "wield " + name;
            }
            case 3: {
                std::vector<item_location> food;
                for( item_location &loc : u.top_items_loc() ) {
                    loc->visit_items( [&]( item * i, item * ) {
                        if( i->is_comestible() && !i->has_flag( flag_id( "INEDIBLE" ) ) ) {
                            food.emplace_back( loc, i );
                        }
                        return VisitResponse::NEXT;
                    } );
                }
                if( food.empty() ) {
                    return "eat: nothing";
                }
                item_location f = food[roll( 0, static_cast<int>( food.size() ) - 1 )];
                const std::string name = f->typeId().str();
                u.set_stored_kcal( u.get_healthy_kcal() / 2 );
                u.consume( f, true );
                return "eat " + name;
            }
            case 4: {
                if( recipes.empty() ) {
                    return "craft: no simple recipe";
                }
                const recipe &r = *recipes[roll( 0, static_cast<int>( recipes.size() ) - 1 )];
                // components lying in reach would bring up "from the ground or
                // from your inventory?"
                const temp_crafting_inventory &around = u.crafting_inventory();
                for( const std::vector<item_comp> &alt : r.simple_requirements().get_components() ) {
                    if( around.amount_of( alt.front().type ) > u.amount_of( alt.front().type ) ) {
                        return "craft: components lying nearby";
                    }
                }
                for( const std::vector<item_comp> &alt : r.simple_requirements().get_components() ) {
                    const item_comp &comp = alt.front();
                    if( item::count_by_charges( comp.type ) ) {
                        u.i_add( item( comp.type, calendar::turn, comp.count ) );
                    } else {
                        for( int i = 0; i < comp.count; ++i ) {
                            u.i_add( item( comp.type ) );
                        }
                    }
                }
                u.learn_recipe( &r );
                if( !u.can_make( &r, 1 ) ) {
                    // (light, skills, stats: make_craft() would debugmsg)
                    return "craft " + r.ident().str() + ": can't make";
                }
                free_hands( u );
                u.make_craft( r.ident(), 1 );
                drive_activity( u, 400 );
                return "craft " + r.ident().str();
            }
            case 5: {
                const temp_crafting_inventory inv( u.crafting_inventory() );
                std::vector<item_location> can;
                for( item_location &loc : u.top_items_loc() ) {
                    if( !u.is_worn( *loc ) && !recipe_dictionary::get_uncraft( loc->typeId() ).is_null() &&
                        u.can_disassemble( *loc, inv ).success() ) {
                        can.push_back( loc );
                    }
                }
                if( can.empty() ) {
                    return "disassemble: nothing";
                }
                item_location loc = can[roll( 0, static_cast<int>( can.size() ) - 1 )];
                const std::string name = loc->typeId().str();
                free_hands( u );
                u.disassemble( loc, false );
                drive_activity( u, 400 );
                return "disassemble " + name;
            }
            case 6: {
                // seal or open a container, carried or on the ground
                std::vector<item *> conts;
                for( item_location &loc : u.top_items_loc() ) {
                    conts.push_back( loc.get_item() );
                }
                for( item &i : here.i_at( house_tile() ) ) {
                    conts.push_back( &i );
                }
                for( item *i : conts ) {
                    for( item_pocket *p : i->get_container_pockets() ) {
                        if( p->sealable() ) {
                            if( p->sealed() ) {
                                p->unseal();
                                return "open " + i->typeId().str();
                            }
                            p->seal();
                            return "seal " + i->typeId().str();
                        }
                    }
                }
                return "seal: nothing sealable";
            }
            case 7: {
                const tripoint_bub_ms p = house_tile();
                here.bash( p, roll( 10, 120 ) );
                return "bash " + p.to_string();
            }
            case 8: {
                const tripoint_bub_ms p = house_tile();
                here.add_field( p, field_fd_fire, roll( 1, 3 ) );
                return "set fire " + p.to_string();
            }
            case 9: {
                const tripoint_bub_ms p = roll( 0, 1 ) ? c + tripoint( 5, -2, 0 ) : c + tripoint( 11, 3, 0 );
                here.bash( p, 300, false, true );
                return "smash furniture " + p.to_string();
            }
            case 10: {
                VehicleList vehs = here.get_vehicles();
                if( vehs.empty() ) {
                    return "drive: no vehicle";
                }
                vehicle &v = *vehs.front().v;
                v.velocity = roll( -300, 1500 );
                v.cruise_velocity = v.velocity;
                return "drive at " + std::to_string( v.velocity );
            }
            case 11: {
                VehicleList vehs = here.get_vehicles();
                if( vehs.empty() || vehs.front().v->part_count() == 0 ) {
                    return "damage vehicle: none";
                }
                vehicle &v = *vehs.front().v;
                const int part = roll( 0, v.part_count() - 1 );
                v.damage( here, part, roll( 10, 300 ) );
                return "damage vehicle part " + std::to_string( part );
            }
            case 12: {
                const int turns = roll( 10, 60 );
                for( int i = 0; i < turns; ++i ) {
                    keep_going();
                    g->do_turn();
                }
                return "wait " + std::to_string( turns ) + " turns";
            }
            case 13: {
                REQUIRE( g->save() );
                // the map's vehicle lists point into the submaps about to go
                for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
                    here.clear_vehicle_list( z );
                }
                here.clear_vehicle_level_caches();
                MAPBUFFER.clear();
                here.load( here.get_abs_sub(), true );
                here.build_map_cache( 0, true );
                return "save and reload";
            }
            case 14: {
                const tripoint_bub_ms p = near_avatar();
                const bool in_centre_submap = p.x() >= 61 && p.x() <= 70 && p.y() >= 61 && p.y() <= 70;
                if( in_centre_submap && here.passable( p ) && !get_creature_tracker().creature_at( p ) ) {
                    g->place_player( p );
                    return "walk to " + p.to_string();
                }
                return "walk: blocked";
            }
            default:
                return "nothing";
        }
    }

    // the avatar stays out of the input loop and alive; the NPC too
    static void keep_going() {
        avatar &u = get_avatar();
        u.set_moves( 0 );
        u.set_all_parts_hp_to_max();
        u.set_stamina( u.get_stamina_max() );
        u.set_thirst( 0 );
        u.set_sleepiness( 0 );
        for( npc &guy : g->all_npcs() ) {
            guy.set_all_parts_hp_to_max();
        }
    }
};

std::vector<step_digest> run( unsigned int seed, int steps, run_mode mode,
                              const entry *except = nullptr, int stop_after = -1,
                              std::vector<std::string> *final_state = nullptr )
{
    perf_switches::reset_all();
    set_fast_paths( mode != run_mode::slow, except );
    if( mode == run_mode::verify ) {
        REQUIRE( perf_switches::set( *perf_switches::find( "CATA_VERIFY_CACHES" ), 1 ) );
    }
    cache_verify::reset_counts();

    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    // the run's time first: clear_avatar() has the avatar eat, and when it last
    // ate decides its hunger later (before, that was when the last run ended)
    set_time( calendar::turn_zero + 30_days + 10_hours );
    clear_avatar();
    // what the last run ate (clear_avatar() keeps it): eating the same food
    // again soon changes how it is taken
    get_avatar().consumption_history.clear();
    // how active the avatar was (clear_avatar() keeps the history: the last
    // run's activity, or the game start's, sets this run's metabolism)
    get_avatar().activity_history = activity_tracker();
    // every run starts from the same map position (walking may have shifted it)
    map &here = get_map();
    if( here.get_abs_sub() != tripoint_abs_sm( 0, 0, 0 ) ) {
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.clear_vehicle_list( z );
        }
        here.load( tripoint_abs_sm( 0, 0, 0 ), true );
    }
    // NPCs first: a dying NPC drops what it carries (what the last run left
    // it) on the map, which is cleared after
    clear_npcs();
    clear_map_without_vision( -1, 1 );
    clear_vehicles();
    set_time( calendar::turn_zero + 30_days + 10_hours );
    // the middle of the centre submap: walking stays inside it, so the map
    // never shifts (a shift generates submaps the first run then keeps)
    g->place_player( tripoint_bub_ms( 66, 66, 0 ) );
    clear_creatures();
    g->set_safe_mode( SAFE_MODE_OFF );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    rng_set_engine_seed( seed );
    // The wind direction is a static of the weather generator: drawn on the
    // first weather update in the process (from whatever state the random
    // engine had then: game data loading, verification or not, ...) and kept,
    // changing rarely, across games. Draw it again from this run's seed, as
    // the first update of a game would, or each run inherits it from the
    // last run (and from the load).
    weather_generator::current_winddir = 1000;
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();

    const tripoint_bub_ms c = get_avatar().pos_bub();
    build_scene( seed, c );
    actions a{ std::mt19937( seed * 7919U + 17U ), c, simple_recipes() };

    rng_set_engine_seed( seed );
    std::vector<step_digest> out;
    out.push_back( digest( "start" ) );
    for( int s = 0; s < steps && ( stop_after < 0 || s <= stop_after ); ++s ) {
        std::string name;
        try {
            name = a.act();
            actions::keep_going();
            g->do_turn();
        } catch( const std::runtime_error &e ) {
            name += std::string( " (asked for input: " ) + e.what() + ")";
        }
        out.push_back( digest( name ) );
    }
    if( final_state != nullptr ) {
        *final_state = describe_world();
    }
    perf_switches::reset_all();
    return out;
}

std::vector<unsigned int> seeds_from_env( std::vector<unsigned int> def )
{
    if( const char *v = std::getenv( "CATA_RANDOM_ACTIONS_SEEDS" ) ) {
        def.clear();
        std::stringstream ss( v );
        std::string s;
        while( std::getline( ss, s, ',' ) ) {
            def.push_back( static_cast<unsigned int>( std::stoul( s ) ) );
        }
    }
    return def;
}

int steps_from_env( int def )
{
    const char *v = std::getenv( "CATA_RANDOM_ACTIONS_STEPS" );
    return v != nullptr ? std::max( 1, std::atoi( v ) ) : def;
}

// The first step where `b` differs from `a`, or -1.
int first_difference( const std::vector<step_digest> &a, const std::vector<step_digest> &b )
{
    for( size_t i = 0; i < std::min( a.size(), b.size() ); ++i ) {
        if( !( a[i] == b[i] ) ) {
            return static_cast<int>( i );
        }
    }
    return a.size() == b.size() ? -1 : static_cast<int>( std::min( a.size(), b.size() ) );
}

void check_seed( unsigned int seed, int steps )
{
    CAPTURE( seed );
    CAPTURE( steps );
    override_option no_autosave( "AUTOSAVE", "false" );
    // warm-up: state the harness can't reset settles (see determinism_test.cpp)
    run( seed, std::min( steps, 20 ), run_mode::fast );
    const std::vector<step_digest> fast = run( seed, steps, run_mode::fast );
    const std::vector<step_digest> slow = run( seed, steps, run_mode::slow );
    const std::vector<step_digest> verified = run( seed, steps, run_mode::verify );
    const long open = cache_verify::open_findings();
    const std::string open_summary = cache_verify::open_findings_summary();
    const long mismatches = cache_verify::mismatch_count() - open;
    const long checks = cache_verify::check_count();
    const std::string summary = cache_verify::summary();
    cache_verify::reset_counts();

    std::map<std::string, int> kinds;
    for( const step_digest &d : fast ) {
        kinds[d.action.substr( 0, d.action.find( ' ' ) )]++;
    }
    std::string mix;
    for( const auto &k : kinds ) {
        mix += k.first + ":" + std::to_string( k.second ) + " ";
    }
    INFO( "actions: " << mix );

    const auto report = [&]( const std::vector<step_digest> &other, run_mode m ) {
        const int at = first_difference( fast, other );
        if( at < 0 ) {
            return;
        }
        std::string trail;
        for( int i = std::max( 0, at - 3 ); i <= at && i < static_cast<int>( fast.size() ); ++i ) {
            trail += string_format( "\n  step %d: %s", i, fast[i].action );
        }
        // the same two runs again, from this point in the process: a difference
        // that doesn't come back depends on what the process did before, not
        // on the switches
        std::vector<std::string> a_state;
        std::vector<std::string> b_state;
        const std::vector<step_digest> a_again = run( seed, at, run_mode::fast, nullptr, -1, &a_state );
        const std::vector<step_digest> b_again = run( seed, at, m, nullptr, -1, &b_state );
        const bool reproducible = !( a_again.back() == b_again.back() );
        std::string culprit;
        if( m == run_mode::slow && reproducible ) {
            // which fast path, alone off, gives the "off" run's step
            for( const entry &e : perf_switches::all() ) {
                if( !is_fast_path( e ) ) {
                    continue;
                }
                const std::vector<step_digest> one = run( seed, steps, run_mode::fast, &e, at );
                if( static_cast<int>( one.size() ) > at && one[at] == b_again.back() ) {
                    culprit += std::string( culprit.empty() ? "" : ", " ) + e.name;
                }
            }
        }
        std::string lines;
        int shown = 0;
        for( size_t i = 0; i < std::max( a_state.size(), b_state.size() ) && shown < 8; ++i ) {
            const std::string a_line = i < a_state.size() ? a_state[i] : "(none)";
            const std::string b_line = i < b_state.size() ? b_state[i] : "(none)";
            if( a_line != b_line ) {
                lines += "\n  on:  " + a_line + "\n  " + std::string( m == run_mode::slow ? "off" : "ver" ) + ": " +
                         b_line;
                ++shown;
            }
        }
        FAIL_CHECK( string_format( "%s differs from all fast paths on at step %d (%s): %s%s\n"
                                   "  run again from here: %s\n"
                                   "  fast paths whose switch alone reproduces it: %s\n"
                                   "  first differing facts (avatar, map items, monsters, fields):%s",
                                   mode_name( m ), at, at < static_cast<int>( other.size() ) ?
                                   fast[at].differs_in( other[at] ) : "length", other[std::min<size_t>( at, other.size() - 1 )].action,
                                   trail, reproducible ? "differs again" :
                                   "the same (depends on what ran before, not on the switches)",
                                   !reproducible ? "(not searched)" : culprit.empty() ? "(none alone)" : culprit, lines.empty() ? " (none: avatar effects or another part)" : lines ) );
    };
    report( slow, run_mode::slow );
    report( verified, run_mode::verify );
    CAPTURE( summary );
    if( open > 0 ) {
        WARN( "open finding (tools/perf/SWITCHES.md): " << open_summary );
    }
    CHECK( mismatches == 0 );
    CHECK( checks > 0 );
    // the run did things
    CHECK( fast.front().items != fast.back().items );
    CHECK( kinds.size() > 10 );
}

} // namespace

TEST_CASE( "random_actions_fast_paths_on_and_off_agree", "[random_actions]" )
{
    for( const unsigned int seed : seeds_from_env( { 1 } ) ) {
        check_seed( seed, steps_from_env( 120 ) );
    }
}

// What a run does must not depend on state the process carries from before:
// the game data load (with or without verification, which draws on the world
// engine), earlier runs, the clock, the avatar's activity history. Two runs of one seed with that state
// disturbed in between must agree step for step. (The wind direction, a
// static of the weather generator, made the same seed play differently
// depending on whether the load verified the data.)
TEST_CASE( "random_actions_runs_do_not_depend_on_leftover_state", "[random_actions]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const unsigned int seed = 1;
    // long enough to eat and digest (the activity history changes digestion)
    const int steps = 95;
    const std::vector<step_digest> a = run( seed, steps, run_mode::fast );
    for( const int dir : { 135, 270 } ) {
        CAPTURE( dir );
        // what an earlier load or game might have left behind
        weather_generator::current_winddir = dir;
        set_time( calendar::turn_zero + 400_days + 3_hours );
        static_cast<void>( rng( 0, 100 ) );
        get_avatar().activity_history.log_activity( 8.0f );
        get_avatar().activity_history.new_turn();
        const std::vector<step_digest> b = run( seed, steps, run_mode::fast );
        const int at = first_difference( a, b );
        CAPTURE( at );
        CHECK( at < 0 );
        if( at >= 0 && at < static_cast<int>( b.size() ) ) {
            INFO( a[at].differs_in( b[at] ) << ": " << a[at].action );
            CHECK( a[at] == b[at] );
        }
    }
}

TEST_CASE( "random_actions_fast_paths_on_and_off_agree_long", "[.][random_actions_long]" )
{
    for( const unsigned int seed : seeds_from_env( { 1, 2, 3 } ) ) {
        check_seed( seed, steps_from_env( 3000 ) );
    }
}

// Diagnostics: the same seed in several modes and orders, printing the avatar
// at one step, to tell a fast-path difference from one that depends on what
// ran before. CATA_PROBE_SEED, CATA_PROBE_STEP, CATA_PROBE_ORDER=fsfsvfs
// (f fast, s slow, v verify), CATA_PROBE_BEFORE=n steps of seed 1 first.
// CATA_PROBE_PLAN=f20,f120,s120,v120,f92,s92 replays check_seed()'s runs (mode
// and steps each); CATA_PROBE_AT=n prints step n's digest; CATA_PROBE_FLIP=a,b
// turns those fast paths the other way in every run (pairs, for bisection);
// CATA_PROBE_LIST=1 lists the fast paths; CATA_PROBE_STATE=1 prints the world;
// CATA_PROBE_STEPS=1 prints every step's digest and CATA_PROBE_TRACE=file
// appends every world engine draw (to compare processes).
TEST_CASE( "random_actions_order_probe", "[.][random_actions_probe]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const auto env_int = []( const char *n, int d ) {
        const char *v = std::getenv( n );
        return v ? std::atoi( v ) : d;
    };
    const unsigned int seed = env_int( "CATA_PROBE_SEED", 2 );
    const int step = env_int( "CATA_PROBE_STEP", 122 );
    const char *order_env = std::getenv( "CATA_PROBE_ORDER" );
    const std::string order = order_env ? order_env : "fsfsvfs";
    if( const int before = env_int( "CATA_PROBE_BEFORE", 0 ) ) {
        // CATA_PROBE_BEFORE_ORDER: the modes seed 1 runs in first (default f)
        const char *bo = std::getenv( "CATA_PROBE_BEFORE_ORDER" );
        for( const char c : std::string( bo ? bo : "f" ) ) {
            run( 1, before, c == 's' ? run_mode::slow : c == 'v' ? run_mode::verify : run_mode::fast );
        }
    }
    if( std::getenv( "CATA_PROBE_LIST" ) ) {
        for( const entry &e : perf_switches::all() ) {
            if( is_fast_path( e ) ) {
                printf( "FASTPATH %s\n", e.name );
            }
        }
    }
    // CATA_PROBE_FLIP=a,b,...: these fast paths the other way in every run
    // (off in f and v runs, on in s runs)
    if( const char *fl = std::getenv( "CATA_PROBE_FLIP" ) ) {
        std::stringstream ss( fl );
        std::string n;
        while( std::getline( ss, n, ',' ) ) {
            if( !n.empty() ) {
                probe_flipped().push_back( n );
            }
        }
    }
    // CATA_PROBE_PLAN=f20,f150,s150,...: each run's mode and steps (instead
    // of CATA_PROBE_ORDER and CATA_PROBE_STEP); every run is compared with the
    // first at the steps both have
    std::vector<std::pair<char, int>> plan;
    if( const char *pl = std::getenv( "CATA_PROBE_PLAN" ) ) {
        std::stringstream ss( pl );
        std::string n;
        while( std::getline( ss, n, ',' ) ) {
            if( n.size() > 1 ) {
                plan.emplace_back( n[0], std::atoi( n.c_str() + 1 ) );
            }
        }
    } else {
        for( const char c : order ) {
            plan.emplace_back( c, step );
        }
    }
    std::vector<step_digest> first;
    for( const std::pair<char, int> &pc : plan ) {
        const char c = pc.first;
        const run_mode m = c == 's' ? run_mode::slow : c == 'v' ? run_mode::verify : run_mode::fast;
        std::vector<std::string> state;
        // CATA_PROBE_TRACE=file: every draw on the world engine in these runs
        // (state before the draw, turn, call stack offsets), to compare processes
        const char *trace_file = std::getenv( "CATA_PROBE_TRACE" );
        rng_trace().clear();
        rng_trace_enable( trace_file != nullptr );
        const std::vector<step_digest> d = run( seed, pc.second, m, nullptr, -1, &state );
        rng_trace_enable( false );
        if( trace_file != nullptr ) {
            std::ofstream o( trace_file, std::ios::app );
            o << "run " << c << pc.second << "\n";
            for( const rng_trace_entry &e : rng_trace() ) {
                o << e.turn << " " << e.state;
                for( const std::ptrdiff_t f : e.frames ) {
                    o << " " << std::hex << f << std::dec;
                }
                o << "\n";
            }
        }
        if( first.empty() ) {
            first = d;
        }
        const avatar &u = get_avatar();
        const item_location w = const_cast<avatar &>( u ).get_wielded_item();
        const std::vector<step_digest> common( first.begin(), first.begin() + std::min( first.size(),
                                               d.size() ) );
        const std::vector<step_digest> d_common( d.begin(), d.begin() + common.size() );
        const int at = first_difference( common, d_common );
        // CATA_PROBE_AT: the step whose digest is printed (default: the last)
        const step_digest &pd = d[std::min<size_t>( env_int( "CATA_PROBE_AT", d.size() - 1 ), d.size() - 1 )];
        printf( "PROBE %c%d avatar %016llx rng %016llx items %016llx fields %016llx wielded %s; first difference from the first run: %d %s | %s\n",
                c, pc.second, static_cast<unsigned long long>( pd.avatar ),
                static_cast<unsigned long long>( pd.rng ), static_cast<unsigned long long>( pd.items ),
                static_cast<unsigned long long>( pd.fields ),
                w ? w->typeId().str().c_str() : "-", at, at >= 0 && at < static_cast<int>( d.size() ) ?
                first[at].differs_in( d[at] ).c_str() : "", state.empty() ? "" : state.front().c_str() );
        if( std::getenv( "CATA_PROBE_STEPS" ) ) {
            for( size_t i = 0; i < d.size(); ++i ) {
                printf( "STEP %c%d %zu rng %016llx avatar %016llx items %016llx fields %016llx terrain %016llx monsters %016llx npcs %016llx %s\n",
                        c, pc.second, i, static_cast<unsigned long long>( d[i].rng ),
                        static_cast<unsigned long long>( d[i].avatar ), static_cast<unsigned long long>( d[i].items ),
                        static_cast<unsigned long long>( d[i].fields ), static_cast<unsigned long long>( d[i].terrain ),
                        static_cast<unsigned long long>( d[i].monsters ), static_cast<unsigned long long>( d[i].npcs ),
                        d[i].action.c_str() );
            }
        }
        if( std::getenv( "CATA_PROBE_STATE" ) ) {
            for( const std::string &l : state ) {
                printf( "STATE %c %s\n", c, l.c_str() );
            }
        }
    }
    probe_flipped().clear();
}
