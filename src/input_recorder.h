#pragma once
#ifndef CATA_SRC_INPUT_RECORDER_H
#define CATA_SRC_INPUT_RECORDER_H

#include <string>

#include "input_enums.h"

class input_manager;
class save_t;
struct WORLD;

/**
 * Record a play session and replay it later (personal fork tooling).
 *
 * Record: start the game with `--record` (or env CATA_RECORD=1) and load a save.
 * Just before the save loads, the recorder:
 *   - snapshots the world folder and your options/keybindings into a bundle at
 *     <config dir>/perf/recordings/<timestamp>/userdir/
 *   - reseeds the RNG with a fresh seed and writes it to the bundle
 *   - from then on, appends every input event (tagged with the game turn and the
 *     avatar position) to <bundle>/input.log, flushed as it goes.
 * Play until something is slow, then quit. Hand over the bundle directory.
 *
 * Replay: tools/perf/replay.sh <bundle> (it copies the bundle's userdir to a temp
 * dir and runs `cataclysm --userdir <tmp> --world <name> --replay <bundle>`).
 * Recorded keys are delivered only once the game reaches the turn they were pressed
 * on, so wall-clock-dependent polling during activities doesn't desync the stream.
 * Position mismatches are counted and reported as desyncs. The replay isn't
 * guaranteed bit-exact; it's meant to put the game back in the slow situation.
 *
 * Replay environment knobs:
 *   CATA_REPLAY_EXIT=1         exit when the recording runs out (default: hand
 *                              control back to the keyboard)
 *   CATA_REPLAY_PROFILE=1      open a profile window for the whole replay
 *   CATA_REPLAY_PROFILE_FROM=N open the profile window at event N (see the
 *                              "M ... stall" markers in input.log for good N)
 *   CATA_PERF_STALL_MS=ms      stall logger (see perf_hooks.h)
 */
namespace input_recorder
{

/** Enable recording into a new bundle under <config>/perf/recordings/. */
void enable_recording();
/** Enable replay of the bundle at @p bundle_dir. */
void enable_replay( const std::string &bundle_dir );

bool recording();
bool replaying();
/** Recording or replay was requested for this session (true before the world loads). */
bool enabled();

/** Called by main_menu::load_game before the save is read. */
void on_before_load_game( const WORLD &world, const save_t &save );

/**
 * Drop-in replacement for inp_mngr.get_input_event(): records the event, or
 * substitutes the next recorded one when replaying.
 */
input_event get_input_event( input_manager &mgr,
                             keyboard_mode preferred_keyboard_mode = keyboard_mode::keycode );

/** Append a free-form marker line (e.g. a stall) to the recording. */
void marker( const std::string &text );

/** Index of the next event to be recorded or replayed. */
int event_index();

} // namespace input_recorder

#endif // CATA_SRC_INPUT_RECORDER_H
