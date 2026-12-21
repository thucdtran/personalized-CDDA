// Reproduction / regression test for the portal storm dungeon arrival bug:
// after EOC_PORTAL_STORM_DUNGEON the avatar sometimes ends up somewhere they
// cannot get out of (inside a warped wall, in a sealed pocket, on open air,
// or off z=0).  See tools/PORTAL_DUNGEON_LANDING.md.
//
// The test runs the real arrival EOC from many seeds and start positions
// (several overmaps, near overmap edges, z from -2 to +2) and classifies
// every landing.  Knobs (environment variables):
//   PORTAL_DUNGEON_TRIALS   number of landings (default 10)
//
// The default is a smoke run of one site (about 2-3 minutes) so the regular
// suite stays fast. The full sweep is 300 landings (about 70 minutes), run
// weekly on its own:
//   PORTAL_DUNGEON_TRIALS=300 ./tests/cata_test '[portal_dungeon]'
//   PORTAL_DUNGEON_SEED     base seed (default 20261218)
//   PORTAL_DUNGEON_CSV      if set, write one CSV row per landing to this path
//   PORTAL_DUNGEON_FIRST    first trial index to run (default 0), to replay one landing
//   PORTAL_DUNGEON_DUMP     if set, print the z=0 map around every bad landing

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <queue>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "debug.h"
#include "dialogue.h"
#include "effect_on_condition.h"
#include "game.h"
#include "map.h"
#include "mapdata.h"
#include "map_scale_constants.h"
#include "path_info.h"
#include "player_helpers.h"
#include "point.h"
#include "rng.h"
#include "talker.h"
#include "trap.h"
#include "type_id.h"

static const dimension_id dimension_default( "default" );
static const dimension_id dimension_portal_storm_dungeon_dimension(
    "portal_storm_dungeon_dimension" );
static const effect_on_condition_id effect_on_condition_EOC_PORTAL_STORM_DUNGEON(
    "EOC_PORTAL_STORM_DUNGEON" );
static const ter_str_id ter_t_floor( "t_floor" );
static const ter_str_id ter_t_open_air( "t_open_air" );
static const trap_str_id tr_portal_dungeon_teleporter( "tr_portal_dungeon_teleporter" );

namespace
{

struct landing_result {
    std::string cls;     // "ok" or a failure class
    std::string ter;     // terrain under the avatar after arrival
    int region = 0;      // walkable tiles reachable from the arrival tile
    tripoint_abs_ms end;
    std::string dbg;     // captured debugmsg text, if any
};

int env_int( const char *name, int def )
{
    const char *v = std::getenv( name );
    return v ? std::atoi( v ) : def;
}

// Consecutive seeds give strongly correlated first draws from the default
// engine (minstd), so scramble them first.
unsigned int mix_seed( unsigned int h )
{
    h ^= h >> 16;
    h *= 0x7feb352dU;
    h ^= h >> 15;
    h *= 0x846ca68bU;
    h ^= h >> 16;
    return h;
}

bool walkable( const map &here, const tripoint_bub_ms &p )
{
    return here.inbounds( p ) && here.passable( p ) && here.has_floor( p ) &&
           here.ter( p ).id() != ter_t_open_air;
}

// Flood fill on z=0 (8-way, like player movement).  The arrival is "connected"
// if the walkable region reaches the edge band of the reality bubble (the
// dungeon maze continues beyond it) or contains a teleporter trap (an exit).
// A region that stays inside the bubble with no exit is a sealed pocket.
bool connected( const map &here, const tripoint_bub_ms &start, int &region )
{
    constexpr int band = 2;
    std::vector<char> seen( static_cast<size_t>( MAPSIZE_X ) * MAPSIZE_Y, 0 );
    std::queue<tripoint_bub_ms> q;
    q.push( start );
    seen[start.y() * MAPSIZE_X + start.x()] = 1;
    region = 0;
    bool escapes = false;
    while( !q.empty() ) {
        const tripoint_bub_ms p = q.front();
        q.pop();
        region++;
        if( p.x() < band || p.y() < band || p.x() >= MAPSIZE_X - band || p.y() >= MAPSIZE_Y - band ||
            here.tr_at( p ).id == tr_portal_dungeon_teleporter ) {
            escapes = true;
        }
        for( int dx = -1; dx <= 1; dx++ ) {
            for( int dy = -1; dy <= 1; dy++ ) {
                const tripoint_bub_ms n( p.x() + dx, p.y() + dy, p.z() );
                if( !here.inbounds( n ) ) {
                    continue;
                }
                char &s = seen[n.y() * MAPSIZE_X + n.x()];
                if( s || !walkable( here, n ) ) {
                    continue;
                }
                s = 1;
                q.push( n );
            }
        }
    }
    return escapes;
}

void dump_map( const tripoint_abs_ms &centre )
{
    map here;
    here.load( project_to<coords::sm>( centre ) - point( HALF_MAPSIZE, HALF_MAPSIZE ), false );
    const tripoint_bub_ms c = here.get_bub( centre );
    for( int y = 0; y < MAPSIZE_Y; y++ ) {
        std::string line;
        for( int x = 0; x < MAPSIZE_X; x++ ) {
            const tripoint_bub_ms p( x, y, c.z() );
            char ch = '?';
            if( p.xy() == c.xy() ) {
                ch = '@';
            } else if( here.tr_at( p ).id == tr_portal_dungeon_teleporter ) {
                ch = 'T';
            } else if( !here.has_floor( p ) ) {
                ch = ' ';
            } else if( !here.passable( p ) ) {
                ch = here.has_furn( p ) && here.ter( p ).obj().movecost > 0 ? '+' : '#';
            } else {
                ch = '.';
            }
            line += ch;
        }
        printf( "[portal_dungeon] map %s\n", line.c_str() );
    }
}

landing_result classify()
{
    landing_result r;
    avatar &u = get_avatar();
    r.end = u.pos_abs();
    // Judge the landing on a map centred on the avatar, so a walkable area is
    // only called connected if it runs at least ~60 tiles out in some direction
    // (a sealed room is never that big).
    map here;
    here.load( project_to<coords::sm>( r.end ) - point( HALF_MAPSIZE, HALF_MAPSIZE ), false );
    const tripoint_bub_ms p = here.get_bub( r.end );
    r.ter = here.ter( p ).id().str();
    if( here.has_furn( p ) ) {
        r.ter += "+" + here.furn( p ).id().str();
    }
    if( g->get_dimension_prefix() != dimension_portal_storm_dungeon_dimension ) {
        r.cls = "no_travel";
    } else if( p.z() != 0 ) {
        r.cls = "wrong_z";
    } else if( here.ter( p ).id() == ter_t_open_air ) {
        r.cls = "open_air";
    } else if( !here.passable( p ) ) {
        // Inside an impassable tile.  The avatar can still step onto a
        // neighbouring walkable tile, so also record whether that escapes.
        r.cls = here.has_furn( p ) && here.ter( p ).obj().movecost > 0 ? "in_furniture" : "in_wall";
        bool any = false;
        for( const tripoint_bub_ms &n : here.points_in_radius( p, 1 ) ) {
            int reg = 0;
            if( n != p && walkable( here, n ) ) {
                any = true;
                if( connected( here, n, reg ) ) {
                    r.region = reg;
                    r.cls += "_escapable";
                    break;
                }
                r.region = std::max( r.region, reg );
            }
        }
        if( r.cls.find( "_escapable" ) == std::string::npos ) {
            r.cls += any ? "_pocket" : "_enclosed";
        }
    } else if( !connected( here, p, r.region ) ) {
        r.cls = "sealed_pocket";
    } else {
        r.cls = "ok";
    }
    return r;
}

// Choose a tile at height z near (x, y) the avatar could plausibly stand on in
// the normal world.  Falls back to z=0 when that level has no floor nearby.
tripoint_bub_ms pick_start( map &here, int x, int y, int z )
{
    for( int radius = 0; radius < 30; radius++ ) {
        for( int dx = -radius; dx <= radius; dx++ ) {
            for( int dy = -radius; dy <= radius; dy++ ) {
                if( std::max( std::abs( dx ), std::abs( dy ) ) != radius ) {
                    continue;
                }
                const tripoint_bub_ms c( x + dx, y + dy, z );
                if( here.inbounds( c ) && here.passable( c ) && ( z == 0 || here.has_floor( c ) ) ) {
                    return c;
                }
            }
        }
    }
    // No building or basement here: put a floor under the avatar so upper-floor
    // and underground starts still get tested (only the position matters to
    // the arrival code).
    const tripoint_bub_ms c( x, y, z );
    here.ter_set( c, ter_t_floor );
    here.furn_set( c, furn_str_id::NULL_ID() );
    return c;
}

void leave_dungeon()
{
    if( g->get_dimension_prefix() != dimension_default ) {
        g->travel_to_dimension( dimension_default, {}, {}, std::nullopt, nullptr );
    }
    std::error_code ec;
    std::filesystem::remove_all( ( PATH_INFO::dimensions_save_path() /
                                   "portal_storm_dungeon_dimension" ).get_unrelative_path(), ec );
}

} // namespace

TEST_CASE( "portal_storm_dungeon_arrival_is_safe", "[portal_dungeon]" )
{
    const int trials = env_int( "PORTAL_DUNGEON_TRIALS", 10 );
    const int first = env_int( "PORTAL_DUNGEON_FIRST", 0 );
    const bool dump = std::getenv( "PORTAL_DUNGEON_DUMP" ) != nullptr;
    tripoint_abs_omt site;
    const int base_seed = env_int( "PORTAL_DUNGEON_SEED", 20261218 );
    constexpr int per_site = 10;
    const char *csv_path = std::getenv( "PORTAL_DUNGEON_CSV" );
    std::ofstream csv;
    if( csv_path ) {
        csv.open( csv_path );
        csv << "trial,seed,start_x,start_y,start_z,end_x,end_y,end_z,class,ter,region,debugmsg\n";
    }

    std::map<std::string, int> counts;
    int bad = 0;
    int debugmsgs = 0;
    map &here = get_map();
    avatar &u = get_avatar();

    for( int trial = first; trial < first + trials; trial++ ) {
        if( trial % per_site == 0 || trial == first ) {
            // New site: a different overmap position, a third of them right at
            // an overmap edge or corner.
            const int site_trial = trial - trial % per_site;
            rng_set_engine_seed( mix_seed( base_seed + 100000 + site_trial ) );
            const auto coord = []( bool edge ) {
                const int om = rng( -1, 1 );
                const int local = edge ? random_entry( std::vector<int> { 0, 1, OMAPX - 2, OMAPX - 1 } ) :
                                  rng( 2, OMAPX - 3 );
                return om * OMAPX + local;
            };
            const bool edge = site_trial % ( per_site * 3 ) == 0;
            const int sx = coord( edge );
            site = tripoint_abs_omt( sx, coord( edge || one_in( 3 ) ), 0 );
        }
        // Every landing starts from the same reality bubble around its site, so
        // a given trial index lands identically whatever earlier trials did.
        leave_dungeon();
        here.vertical_shift( 0 );
        g->place_player_overmap( site );
        const unsigned int seed = base_seed + trial;
        rng_set_engine_seed( mix_seed( seed ) );
        clear_avatar();
        const int z = random_entry( std::vector<int> { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, -1, -1, -1, -2 } );
        int x = MAPSIZE_X / 2 + rng( -30, 30 );
        int y = MAPSIZE_Y / 2 + rng( -30, 30 );
        // Half the landings imitate the tr_portal_dungeon_entrance trap: it is
        // always at OMT-local (11,11) with trap_radius 2, so those players
        // arrive near the centre of a dungeon OMT.
        const bool via_trap = one_in( 2 );
        if( via_trap ) {
            const tripoint_abs_omt omt( project_to<coords::omt>( here.get_abs(
                                            tripoint_bub_ms( x, y, 0 ) ) ) );
            const tripoint_bub_ms c = here.get_bub( project_to<coords::ms>( omt ) +
                                                    tripoint_rel_ms( 11 + rng( -2, 2 ), 11 + rng( -2, 2 ), 0 ) );
            x = c.x();
            y = c.y();
        }
        here.vertical_shift( 0 );
        const tripoint_bub_ms start = via_trap ? tripoint_bub_ms( x, y, 0 ) :
                                      pick_start( here, x, y, z );
        if( start.z() != 0 ) {
            here.vertical_shift( start.z() );
        }
        u.setpos( here, start, false );
        const tripoint_abs_ms start_abs = u.pos_abs();

        std::string dbg = capture_debugmsg_during( [&u]() {
            dialogue d( get_talker_for( u ), nullptr );
            effect_on_condition_EOC_PORTAL_STORM_DUNGEON->activate( d );
        } );
        landing_result r = classify();
        r.dbg = dbg;
        if( !dbg.empty() ) {
            debugmsgs++;
        }
        counts[r.cls]++;
        if( r.cls != "ok" || !dbg.empty() ) {
            bad++;
            printf( "[portal_dungeon] BAD trial=%d seed=%u trap=%d start=%s end=%s class=%s ter=%s region=%d dbg=%s\n",
                    trial, seed, via_trap ? 1 : 0, start_abs.to_string().c_str(), r.end.to_string().c_str(), r.cls.c_str(),
                    r.ter.c_str(), r.region, dbg.c_str() );
            if( dump ) {
                dump_map( r.end );
            }
        }
        if( csv.is_open() ) {
            std::string d = dbg;
            std::replace( d.begin(), d.end(), '\n', ' ' );
            std::replace( d.begin(), d.end(), ',', ';' );
            csv << trial << ',' << seed << ',' << start_abs.x() << ',' << start_abs.y() << ',' <<
                start_abs.z() << ',' << r.end.x() << ',' << r.end.y() << ',' << r.end.z() << ',' << r.cls <<
                ',' << r.ter << ',' << r.region << ',' << d << '\n';
        }
        // Back to the normal world with a fresh dungeon for the next landing.
        leave_dungeon();
    }
    leave_dungeon();
    here.vertical_shift( 0 );

    printf( "[portal_dungeon] trials %d..%d: %d landings, %d bad (%.2f%%), %d with debugmsg\n", first,
            first + trials - 1, trials, bad,
            trials ? 100.0 * bad / trials : 0.0, debugmsgs );
    for( const auto &kv : counts ) {
        printf( "[portal_dungeon]   %-14s %d\n", kv.first.c_str(), kv.second );
    }
    CHECK( bad == 0 );
}
