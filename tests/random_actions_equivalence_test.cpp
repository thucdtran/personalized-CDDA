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
#include <functional>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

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
    if( e.kind_of == perf_switches::role::experimental ) {
        // off by default (batch E): on is 1
        return on ? 1 : 0;
    }
    if( e.type == perf_switches::kind::integer ) {
        return on ? std::clamp( std::atoi( e.flip_env ), e.min_value, e.max_value ) : e.default_value;
    }
    return on ? e.default_value : 1 - e.default_value;
}

bool is_fast_path( const entry &e )
{
    return e.runtime() && !e.changes_results && ( e.kind_of == perf_switches::role::fast_path ||
            e.kind_of == perf_switches::role::experimental );
}

// every fast path on or off; `except` (if any) the other way
void set_fast_paths( bool on, const entry *except = nullptr )
{
    for( entry &e : perf_switches::all() ) {
        if( is_fast_path( e ) ) {
            REQUIRE( perf_switches::set( e, fast_path_value( e, &e == except ? !on : on ) ) );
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
                              const entry *except = nullptr, int stop_after = -1 )
{
    perf_switches::reset_all();
    set_fast_paths( mode != run_mode::slow, except );
    if( mode == run_mode::verify ) {
        REQUIRE( perf_switches::set( *perf_switches::find( "CATA_VERIFY_CACHES" ), 1 ) );
    }
    cache_verify::reset_counts();

    rng_set_engine_seed( seed );
    g->ensure_gamemode();
    clear_avatar();
    // every run starts from the same map position (walking may have shifted it)
    map &here = get_map();
    if( here.get_abs_sub() != tripoint_abs_sm( 0, 0, 0 ) ) {
        for( int z = -OVERMAP_DEPTH; z <= OVERMAP_HEIGHT; ++z ) {
            here.clear_vehicle_list( z );
        }
        here.load( tripoint_abs_sm( 0, 0, 0 ), true );
    }
    clear_map_without_vision( -1, 1 );
    clear_vehicles();
    clear_npcs();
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
        std::string culprit;
        if( m == run_mode::slow ) {
            // which fast path, alone off, gives the "off" run's step
            for( const entry &e : perf_switches::all() ) {
                if( !is_fast_path( e ) ) {
                    continue;
                }
                const std::vector<step_digest> one = run( seed, steps, run_mode::fast, &e, at );
                if( static_cast<int>( one.size() ) > at && one[at] == other[at] ) {
                    culprit += std::string( culprit.empty() ? "" : ", " ) + e.name;
                }
            }
        }
        FAIL_CHECK( string_format( "%s differs from all fast paths on at step %d (%s): %s%s\n"
                                   "  fast paths whose switch alone reproduces it: %s",
                                   mode_name( m ), at, at < static_cast<int>( other.size() ) ?
                                   fast[at].differs_in( other[at] ) : "length", other[std::min<size_t>( at, other.size() - 1 )].action,
                                   trail, culprit.empty() ? "(none alone)" : culprit ) );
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

TEST_CASE( "random_actions_fast_paths_on_and_off_agree_long", "[.][random_actions_long]" )
{
    for( const unsigned int seed : seeds_from_env( { 1, 2, 3 } ) ) {
        check_seed( seed, steps_from_env( 3000 ) );
    }
}
