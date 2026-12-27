#pragma once
#ifndef CATA_SRC_DO_TURN_H
#define CATA_SRC_DO_TURN_H

#include <chrono>
#include <cstdint>
#include <optional>

class map;
class npc;

void handle_key_blocking_activity();

// The waiting screen (sleeping, waiting, long activities) is redrawn on a game-time
// schedule: the progress popup once per game minute, and the whole screen every few
// game minutes (30 while asleep).  With fast turns that is dozens of frames a second,
// and in a tiles build every frame's present waits for the display (vsync).
//
// The cap drops popup-only frames that come sooner than min_redraw_ms (wall clock)
// after the last frame shown.  Whole-screen redraws keep their schedule: drawing the
// map also records what the player sees in map memory, so they must not move.  The
// game turn, its random numbers and the map memory are the same either way; only the
// number of frames changes.
namespace wait_ui
{
using clock = std::chrono::steady_clock;
// CATA_NO_WAIT_REDRAW_CAP=1 turns the cap off
extern bool cap_enabled;
// CATA_WAIT_REDRAW_MS: the shortest gap between frames, default 250 (4 a second); 0 = no cap
extern int min_redraw_ms;
void set_min_redraw_ms( int ms );
// Test hook: when set, the cap reads this time instead of the steady clock.
extern std::optional<clock::time_point> fake_now;

struct frame_counts {
    uint64_t frames = 0;       // waiting-screen frames presented
    uint64_t map_redraws = 0;  // of those, whole-screen redraws
    uint64_t skipped = 0;      // popup-only frames the cap dropped
};
extern frame_counts counts;

// Whether a waiting-screen frame due now is shown.  A forced frame (the first of a
// wait, or a whole-screen redraw) always is, and restarts the gap.
bool allow_frame( bool forced );
// Forget the last frame (the wait ended).
void reset();
} // namespace wait_ui

struct npc_turn_result {
    // spent no moves for the whole retry budget and was rebooted ("faints")
    bool spun_out = false;
};

// one NPC's share of a game turn, exactly as the game loop runs it
npc_turn_result process_npc_turn( map &m, npc &guy );

#endif // CATA_SRC_DO_TURN_H
