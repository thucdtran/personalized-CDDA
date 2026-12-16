#pragma once
#ifndef CATA_SRC_PERF_HOOKS_H
#define CATA_SRC_PERF_HOOKS_H

#include <string>

/**
 * Runtime hooks for profiling a running game (personal fork tooling).
 *
 * Profile window: start a window, do the slow thing, stop the window. On stop,
 * the cata_timer breakdown accumulated during the window (per turn phase: total,
 * calls, average) plus per-turn statistics is written to
 * <config dir>/perf/profile-<timestamp>.txt.
 *   - In game: debug menu -> Info -> "Profiling hooks".
 *   - From outside (POSIX): `kill -USR1 <pid>` toggles the window. The toggle takes
 *     effect at the next key press or turn boundary, i.e. before the next action runs.
 *
 * Stall logger: when enabled (env CATA_PERF_STALL_MS=<ms> or via the debug menu),
 * any single turn whose compute time (excluding time waiting for input) exceeds the
 * threshold has its own cata_timer breakdown written to <config dir>/perf/stall-*.txt.
 * While a profile window is open, slow turns are only counted, not dumped.
 *
 * For function-level detail use tools/perf/attach-profile.sh alongside this.
 */
namespace perf_hooks
{

/** Read environment settings and install the signal handler. Call once at startup. */
void init();

/** Called by the main loop immediately before / after each game::do_turn(). */
void before_turn();
void after_turn();

/** Cheap check for an asynchronous toggle request (signal). Safe to call often. */
void poll();

/** Open a window if none is open, otherwise close it and write the report. */
std::string toggle_window();
bool window_open();

/** Stall threshold in milliseconds, 0 = disabled. */
int stall_threshold_ms();
void set_stall_threshold_ms( int ms );

/** Interactive debug menu for the above. */
void debug_menu();

} // namespace perf_hooks

#endif // CATA_SRC_PERF_HOOKS_H
