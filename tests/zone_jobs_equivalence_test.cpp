// The zone-job speedups (zone_perf::change) must not change behaviour. These
// tests run each change's old code path and its new one on identical scenes and
// compare everything observable; the full-run test also repeats the new path on
// the same seed.

#include <climits>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "achievement.h"
#include "activity_item_handling.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "construction.h"
#include "do_turn.h"
#include "enum_conversions.h"
#include "item.h"
#include "item_location.h"
#include "item_pocket.h"
#include "map.h"
#include "map_scale_constants.h"
#include "messages.h"
#include "npc.h"
#include "player_activity.h"
#include "point.h"
#include "requirements.h"
#include "ret_val.h"
#include "rng.h"
#include "stats_tracker.h"
#include "string_formatter.h"
#include "type_id.h"
#include "visitable.h"
#include "zone_jobs_fixture.h"
#include "zone_perf.h"

static const activity_id ACT_MULTIPLE_CONSTRUCTION( "ACT_MULTIPLE_CONSTRUCTION" );
static const activity_id ACT_MULTIPLE_FARM( "ACT_MULTIPLE_FARM" );

static const construction_str_id construction_constr_wall_wood( "constr_wall_wood" );

static const itype_id itype_ax( "ax" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_hammer( "hammer" );
static const itype_id itype_knife_hunting( "knife_hunting" );
static const itype_id itype_nail( "nail" );
static const itype_id itype_welder( "welder" );
static const itype_id itype_wood_panel( "wood_panel" );

static const quality_id qual_AXE( "AXE" );
static const quality_id qual_BUTCHER( "BUTCHER" );
static const quality_id qual_CUT( "CUT" );
static const quality_id qual_DIG( "DIG" );
static const quality_id qual_HAMMER( "HAMMER" );

namespace
{

using zone_jobs_fixture::job;

struct switches_guard {
    explicit switches_guard( bool old ) {
        zone_perf::set_all_old( old );
    }
    ~switches_guard() {
        zone_perf::set_all_old( false );
    }
    switches_guard( const switches_guard & ) = delete;
    switches_guard &operator=( const switches_guard & ) = delete;
};

void check_same( const std::vector<std::string> &got, const std::vector<std::string> &want,
                 const char *what )
{
    CAPTURE( what );
    CHECK( got.size() == want.size() );
    for( size_t i = 0; i < std::min( got.size(), want.size() ); ++i ) {
        if( got[i] != want[i] ) {
            CAPTURE( i );
            CHECK( got[i] == want[i] );
            return;
        }
    }
}

template<typename T>
std::string flags_of( const std::vector<std::vector<T>> &lines )
{
    std::string out;
    for( const std::vector<T> &line : lines ) {
        out += "[";
        for( const T &c : line ) {
            out += std::to_string( static_cast<int>( c.available ) ) + " ";
        }
        out += "]";
    }
    return out;
}

// the answer and every availability mark the check leaves on the requirement
std::string check_and_flags( const std::vector<tripoint_bub_ms> &spots, const requirement_id &req,
                             Character &who, const activity_id &act, bool in_loot_zones,
                             const tripoint_bub_ms &src )
{
    const bool ok = multi_activity_actor::are_requirements_nearby( spots, req, who, act,
                    in_loot_zones, src );
    const requirement_data &r = req.obj();
    return string_format( "%d %s %s %s", ok ? 1 : 0, flags_of( r.get_components() ),
                          flags_of( r.get_qualities() ), flags_of( r.get_tools() ) );
}

// a stockpile with providers loose, nested in containers and scattered among junk
void stock_extras( const zone_jobs_fixture::scene &s )
{
    const bool materials = s.kind != job::construct_missing;
    map &here = get_map();
    item pack( itype_backpack );
    REQUIRE( pack.put_in( item( itype_knife_hunting ), pocket_type::CONTAINER ).success() );
    if( materials ) {
        REQUIRE( pack.put_in( item( itype_nail, calendar::turn, 30 ), pocket_type::CONTAINER ).success() );
    }
    here.add_item( s.pile[3], pack );
    item box( itype_backpack );
    REQUIRE( box.put_in( item( itype_hammer ), pocket_type::CONTAINER ).success() );
    here.add_item( s.pile[7], box );
    here.add_item( s.pile[11], item( itype_ax ) );
    if( materials ) {
        here.add_item( s.pile[12], item( itype_wood_panel ) );
        here.add_item( s.pile[12], item( itype_wood_panel ) );
        here.add_item_or_charges( s.pile[20], item( itype_nail, calendar::turn, 25 ) );
    }
}

std::vector<requirement_id> requirements_to_check()
{
    using multi_activity_actor::synthesize_requirements;
    std::vector<requirement_id> reqs;
    reqs.push_back( construction_constr_wall_wood->requirements );
    reqs.push_back( synthesize_requirements( {}, { { quality_requirement( qual_DIG, 1, 1 ) } }, {} ) );
    reqs.push_back( synthesize_requirements( {}, { { quality_requirement( qual_AXE, 1, 1 ) } }, {} ) );
    reqs.push_back( synthesize_requirements( {}, {
        { quality_requirement( qual_CUT, 1, 1 ) }, { quality_requirement( qual_BUTCHER, 1, 1 ) }
    }, {} ) );
    reqs.push_back( synthesize_requirements( { { item_comp( itype_nail, 40 ) } },
    { { quality_requirement( qual_HAMMER, 1, 2 ) } }, {} ) );
    reqs.push_back( synthesize_requirements( { { item_comp( itype_nail, 70 ) } }, {}, {} ) );
    reqs.push_back( synthesize_requirements( { { item_comp( itype_wood_panel, 2 ), item_comp( itype_nail, 5 ) } },
    {}, {} ) );
    // a tool line: not filtered
    reqs.push_back( synthesize_requirements( {}, {}, { { tool_comp( itype_welder, 10 ) } } ) );
    return reqs;
}

std::vector<std::string> nearby_answers( const zone_jobs_fixture::scene &s, Character &who )
{
    std::vector<std::vector<tripoint_bub_ms>> spot_lists;
    spot_lists.push_back( s.pile );
    spot_lists.emplace_back( s.pile.begin(), s.pile.begin() + 10 );
    std::vector<tripoint_bub_ms> doubled = s.pile;
    doubled.insert( doubled.end(), s.pile.begin() + 5, s.pile.begin() + 15 );
    spot_lists.push_back( doubled );
    spot_lists.push_back( s.sites );
    std::vector<std::string> out;
    for( const requirement_id &req : requirements_to_check() ) {
        for( const std::vector<tripoint_bub_ms> &spots : spot_lists ) {
            for( const bool in_loot : { true, false } ) {
                for( const activity_id &act : { ACT_MULTIPLE_FARM, ACT_MULTIPLE_CONSTRUCTION } ) {
                    // alone, then twice inside one scan (the second from the scan's tiles)
                    out.push_back( check_and_flags( spots, req, who, act, in_loot, s.sites.front() ) );
                    const zone_perf::requirement_scan_scope scan;
                    out.push_back( check_and_flags( spots, req, who, act, in_loot, s.sites.front() ) );
                    out.push_back( check_and_flags( spots, req, who, act, in_loot, s.sites.back() ) );
                }
            }
        }
    }
    return out;
}

std::string describe( const item &it )
{
    return string_format( "%s*%d", it.typeId().str(), it.count() );
}

std::vector<std::string> world_snapshot( const std::vector<Character *> &chars )
{
    map &here = get_map();
    std::vector<std::string> out;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const tripoint_bub_ms p( x, y, 0 );
            std::string line = string_format( "%d,%d %s %s:", x, y, here.ter( p ).id().str(),
                                              here.furn( p ).id().str() );
            if( !here.has_items( p ) && here.ter( p ).id().str() == "t_floor" ) {
                continue;
            }
            for( const item &it : here.i_at( p ) ) {
                line += " " + describe( it );
            }
            out.push_back( line );
        }
    }
    for( Character *c : chars ) {
        std::string carried = c->disp_name() + " carried:";
        c->visit_items( [&carried]( const item_location & it ) {
            carried += " " + describe( *it );
            return VisitResponse::NEXT;
        } );
        out.push_back( carried );
    }
    return out;
}

struct job_trace {
    std::vector<std::string> steps;
    std::vector<std::string> world;
    std::vector<std::string> messages;
    int next_roll = 0;
    int done = 0;
};

job_trace run_traced( bool old, job kind, bool use_npc, int items, int sites, int turns )
{
    const switches_guard guard( old );
    // the fixture moves on to the next noon: start every run on the same day
    calendar::turn = calendar::turn_zero;
    // one-off messages (a conduct lost on the first tree felled) depend on what ran
    // before: every run starts untracked
    get_stats().clear();
    get_achievements().clear();
    rng_set_engine_seed( 9001 );
    zone_jobs_fixture::scene s = zone_jobs_fixture::build( kind, items, sites, use_npc );
    stock_extras( s );
    // making an NPC draws on the RNG differently on the first one made in a run
    rng_set_engine_seed( 9002 );
    Messages::clear_messages();
    map &here = get_map();
    Character &who = zone_jobs_fixture::worker( s );
    job_trace tr;
    zone_jobs_fixture::start( s );
    for( int t = 0; t < turns; ++t ) {
        if( use_npc ) {
            process_npc_turn( here, *s.worker );
        } else {
            if( who.activity.is_null() && !who.is_auto_moving() ) {
                break;
            }
            who.set_moves( who.get_speed() );
            if( who.is_auto_moving() ) {
                who.setpos( here, here.get_bub( *who.destination_point ) );
                here.build_map_cache( who.posz() );
                who.start_destination_activity();
            }
            while( who.get_moves() > 0 && who.activity ) {
                who.activity.do_turn( who );
            }
        }
        std::string backlog;
        for( const player_activity &a : who.backlog ) {
            backlog += a.id().str() + " ";
        }
        tr.steps.push_back( string_format( "t%d moves %d pos %d,%d act %s backlog %s dest %d done %d", t,
                                           who.get_moves(), who.pos_bub().x(), who.pos_bub().y(), who.activity.id().str(), backlog,
                                           who.has_destination() ? 1 : 0, zone_jobs_fixture::done( s ) ) );
        calendar::turn += 1_turns;
    }
    tr.done = zone_jobs_fixture::done( s );
    tr.world = world_snapshot( { &get_avatar(), &who } );
    for( const auto &m : Messages::recent_messages( 100000 ) ) {
        tr.messages.push_back( m.first + "|" + m.second );
    }
    tr.next_roll = rng( 0, INT_MAX - 1 );
    who.cancel_activity();
    who.backlog.clear();
    who.clear_destination();
    return tr;
}

void compare_job( job kind, bool use_npc, int turns, int min_done )
{
    CAPTURE( zone_jobs_fixture::job_name( kind ), use_npc );
    const job_trace old_run = run_traced( true, kind, use_npc, 1500, 6, turns );
    const job_trace new_run = run_traced( false, kind, use_npc, 1500, 6, turns );
    const job_trace again = run_traced( false, kind, use_npc, 1500, 6, turns );
    check_same( new_run.steps, old_run.steps, "steps" );
    check_same( new_run.world, old_run.world, "world" );
    check_same( new_run.messages, old_run.messages, "messages" );
    CHECK( new_run.next_roll == old_run.next_roll );
    CHECK( old_run.done >= min_done );
    CHECK( new_run.done == old_run.done );
    // same seed, new path, again
    check_same( again.steps, new_run.steps, "steps, repeat" );
    check_same( again.world, new_run.world, "world, repeat" );
    CHECK( again.next_roll == new_run.next_roll );
}

} // namespace

TEST_CASE( "zone_job_requirement_check_matches_legacy", "[zones][activities]" )
{
    for( const bool use_npc : { false, true } ) {
        CAPTURE( use_npc );
        // one scene for both paths: the check changes nothing
        rng_set_engine_seed( 31 );
        zone_jobs_fixture::scene s = zone_jobs_fixture::build( job::farm, 1500, 6, use_npc );
        stock_extras( s );
        Character &who = zone_jobs_fixture::worker( s );
        std::vector<std::string> answers[2];
        for( const bool old : { true, false } ) {
            const switches_guard guard( old );
            answers[old ? 0 : 1] = nearby_answers( s, who );
        }
        CHECK( answers[0].size() == 384 );
        // both answers occur
        CHECK( std::count_if( answers[0].begin(), answers[0].end(), []( const std::string & a ) {
            return a[0] == '1';
        } ) > 50 );
        CHECK( std::count_if( answers[0].begin(), answers[0].end(), []( const std::string & a ) {
            return a[0] == '0';
        } ) > 50 );
        check_same( answers[1], answers[0], "answers and availability marks" );
    }
}

// what a construction site check answers, and the marks it leaves
static std::vector<std::string> construction_site_answers( zone_jobs_fixture::scene &s,
        Character &who )
{
    std::vector<std::string> out;
    const requirement_data &wall = construction_constr_wall_wood->requirements.obj();
    for( const tripoint_bub_ms &site : s.sites ) {
        for( const bool in_scan : { true, false } ) {
            std::optional<zone_perf::requirement_scan_scope> scan;
            if( in_scan ) {
                scan.emplace();
            }
            who.invalidate_crafting_inventory();
            const activity_reason_info info =
                multi_build_construction_activity_actor().multi_activity_can_do( who, site );
            out.push_back( string_format( "%d,%d scan %d: %s can %d con %s | %s %s", site.x(), site.y(),
                                          in_scan ? 1 : 0, io::enum_to_string( info.reason ), info.can_do ? 1 : 0,
                                          info.con_idx ? info.con_idx->id().str() : "-", flags_of( wall.get_components() ),
                                          flags_of( wall.get_qualities() ) ) );
        }
    }
    return out;
}

TEST_CASE( "zone_job_construction_check_matches_legacy", "[zones][activities][construction]" )
{
    for( const job kind : { job::construct_missing, job::construct_fetch } ) {
        for( const bool use_npc : { false, true } ) {
            CAPTURE( zone_jobs_fixture::job_name( kind ), use_npc );
            calendar::turn = calendar::turn_zero;
            rng_set_engine_seed( 77 );
            // sites within reach of the pile, and the pile's own tiles
            zone_jobs_fixture::scene s = zone_jobs_fixture::build( kind, 2000, 30, use_npc );
            stock_extras( s );
            Character &who = zone_jobs_fixture::worker( s );
            std::vector<std::string> answers[2];
            for( const bool old : { true, false } ) {
                const switches_guard guard( old );
                answers[old ? 0 : 1] = construction_site_answers( s, who );
            }
            CHECK( answers[0].size() == 60 );
            check_same( answers[1], answers[0], "site checks" );
        }
    }
}

TEST_CASE( "zone_jobs_match_legacy", "[zones][activities]" )
{
    for( const bool use_npc : { false, true } ) {
        compare_job( job::construct_missing, use_npc, 300, 0 );
        compare_job( job::construct_fetch, use_npc, 4000, 1 );
        compare_job( job::farm, use_npc, 1500, 6 );
        compare_job( job::chop_trees, use_npc, 3500, 1 );
        // a chicken takes longer than this: fetching the knife and starting
        compare_job( job::butcher, use_npc, 600, 0 );
    }
}
