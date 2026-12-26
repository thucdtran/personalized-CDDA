#pragma once
#ifndef CATA_SRC_PRESENT_STATS_H
#define CATA_SRC_PRESENT_STATS_H

#include <cstdint>

// Frames sent to the screen, and the wall time spent sending them (in a tiles build
// with vsync, a present waits for the display).  Counted by the tiles build's
// refresh_display(); the waiting screen logs them per wait (wait_ui in do_turn.h).
namespace present_stats
{
inline uint64_t presents = 0;
inline double present_ms = 0.0;
} // namespace present_stats

#endif // CATA_SRC_PRESENT_STATS_H
