// The waiting screen's frame cap (wait_ui in do_turn.h): popup-only frames are
// dropped when they come too soon, whole-screen redraws keep their game-time
// schedule, and the game itself plays the same.

#include <chrono>
#include <climits>
#include <cstdint>
#include <optional>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include "activity_actor_definitions.h"
#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "do_turn.h"
#include "game.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "player_helpers.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "weather.h"

namespace
{

using wait_ui::clock;

// Restores the cap's settings and its clock after a test.
struct cap_settings {
    bool enabled = wait_ui::cap_enabled;
    int ms = wait_ui::min_redraw_ms;
    ~cap_settings() {
        wait_ui::cap_enabled = enabled;
        wait_ui::min_redraw_ms = ms;
        wait_ui::fake_now.reset();
        wait_ui::reset();
    }
};

struct wait_result {
    std::vector<uint64_t> trace; // per turn: the next random number, peeked
    wait_ui::frame_counts counts;
    int turns = 0;
    time_point end_turn;
    int next_random = 0;
};

// Waits `hours` in a cleared map, with the cap's clock moving `ms_per_turn` per turn.
wait_result wait_hours( int hours, int ms_per_turn, const char *trace_file = nullptr )
{
    // the determinism test's scene reset (tests/determinism_test.cpp): what outlives
    // clearing the map, so two runs from the same seed play the same
    rng_set_engine_seed( 1234 );
    g->ensure_gamemode();
    clear_avatar();
    clear_map_without_vision( -1, 1 );
    clear_vehicles();
    set_time( calendar::turn_zero + 2_days + 9_hours );
    clear_creatures();
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    rng_set_engine_seed( 1234 );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    avatar &u = get_avatar();
    wait_ui::counts = {};
    wait_ui::reset();
    const clock::time_point base{};
    u.assign_activity( wait_activity_actor( time_duration::from_hours( hours ) ) );
    const time_point end = calendar::turn + time_duration::from_hours( hours );
    wait_result r;
    rng_trace().clear();
    rng_trace_enable( trace_file != nullptr );
    while( calendar::turn < end && r.turns < hours * 3600 + 600 ) {
        u.set_all_parts_hp_to_max();
        u.set_stored_kcal( u.get_healthy_kcal() );
        u.set_thirst( 0 );
        u.set_sleepiness( 0 );
        if( !u.activity ) {
            u.assign_activity( wait_activity_actor( end - calendar::turn ) );
        }
        wait_ui::fake_now = base + std::chrono::milliseconds( int64_t( ms_per_turn ) * r.turns );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        cata_default_random_engine peek = rng_get_engine();
        r.trace.push_back( peek() );
        ++r.turns;
    }
    rng_trace_enable( false );
    if( trace_file != nullptr ) {
        std::ofstream o( trace_file );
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
    u.cancel_activity();
    // the waiting screen sees the wait end, as on the game's next turn
    g->handle_progress_ui();
    r.counts = wait_ui::counts;
    r.end_turn = calendar::turn;
    r.next_random = rng( 0, INT_MAX );
    return r;
}

} // namespace

TEST_CASE( "wait_redraw_cap_drops_popup_frames_that_come_too_soon", "[wait_redraw]" )
{
    cap_settings restore;
    wait_ui::cap_enabled = true;
    wait_ui::min_redraw_ms = 250;
    const clock::time_point t0{};
    const auto at = [&]( int ms ) {
        wait_ui::fake_now = t0 + std::chrono::milliseconds( ms );
    };
    wait_ui::reset();
    wait_ui::counts = {};

    at( 0 );
    CHECK( wait_ui::allow_frame( false ) );   // the first frame of a wait is shown
    at( 100 );
    CHECK_FALSE( wait_ui::allow_frame( false ) );
    at( 249 );
    CHECK_FALSE( wait_ui::allow_frame( false ) );
    at( 250 );
    CHECK( wait_ui::allow_frame( false ) );
    at( 300 );
    CHECK( wait_ui::allow_frame( true ) );    // whole-screen redraws always go ahead...
    at( 450 );
    CHECK_FALSE( wait_ui::allow_frame( false ) ); // ...and restart the gap
    at( 550 );
    CHECK( wait_ui::allow_frame( false ) );
    CHECK( wait_ui::counts.skipped == 3 );

    wait_ui::reset();                         // a new wait shows its first frame at once
    at( 560 );
    CHECK( wait_ui::allow_frame( false ) );

    SECTION( "switched off, or a gap of 0, shows every frame" ) {
        at( 561 );
        wait_ui::cap_enabled = false;
        CHECK( wait_ui::allow_frame( false ) );
        wait_ui::cap_enabled = true;
        wait_ui::min_redraw_ms = 0;
        at( 562 );
        CHECK( wait_ui::allow_frame( false ) );
    }
}

TEST_CASE( "wait_redraw_cap_keeps_the_game_and_the_whole_screen_redraws", "[wait_redraw]" )
{
    cap_settings restore;
    const int hours = 4;

    wait_ui::cap_enabled = false;
    const char *tr = std::getenv( "CATA_WAIT_RNG_TRACE" );
    const std::string t1 = tr ? std::string( tr ) + ".1" : "";
    const std::string t2 = tr ? std::string( tr ) + ".2" : "";
    // A warm-up run first, not compared. A wait can load an overmap from disk partway
    // through (overmap::unserialize draws random numbers); which ones are already in
    // memory depends on the tests that ran before. After one run, both control runs
    // find the same overmaps loaded.
    wait_hours( hours, 1 );
    // both from one call site, so RNG traces of the two compare stack for stack
    std::vector<wait_result> control;
    for( const std::string &t : { t1, t2 } ) {
        control.push_back( wait_hours( hours, 1, tr ? t.c_str() : nullptr ) );
    }
    const wait_result &off = control[0];
    // control: the same run again gives the same game, so a difference below is the cap's
    const wait_result &off_again = control[1];
    for( size_t i = 0; i < off.trace.size() && i < off_again.trace.size(); ++i ) {
        if( off.trace[i] != off_again.trace[i] ) {
            WARN( "control runs diverge at turn " << i );
            break;
        }
    }
    REQUIRE( off_again.turns == off.turns );
    REQUIRE( off_again.counts.frames == off.counts.frames );
    REQUIRE( off_again.next_random == off.next_random );
    wait_ui::cap_enabled = true;
    wait_ui::min_redraw_ms = 250;
    // 1 ms of wall time per turn: a game minute takes 60 ms, so most popup frames
    // (one per game minute) come too soon
    const wait_result on = wait_hours( hours, 1 );

    INFO( "frames off " << off.counts.frames << ", on " << on.counts.frames <<
          ", skipped " << on.counts.skipped );
    // the waiting screen was drawn on the game-time schedule: a frame per game minute
    REQUIRE( off.counts.frames >= uint64_t( hours ) * 60 );
    CHECK( off.counts.skipped == 0 );
    // the same game: same turns, same random numbers afterwards
    CHECK( on.turns == off.turns );
    CHECK( on.end_turn == off.end_turn );
    CHECK( on.next_random == off.next_random );
    // whole-screen redraws (which also fill in map memory) are untouched
    CHECK( on.counts.map_redraws == off.counts.map_redraws );
    // popup-only frames: at most one per 250 ms of the hours * 3600 ms of wall time, plus
    // the whole-screen ones
    CHECK( on.counts.frames + on.counts.skipped == off.counts.frames );
    CHECK( on.counts.frames <= on.counts.map_redraws + uint64_t( hours ) * 3600 / 250 + 1 );
    CHECK( on.counts.frames < off.counts.frames );
}
