#pragma once
#ifndef CATA_SRC_BACKGROUND_LOAD_H
#define CATA_SRC_BACKGROUND_LOAD_H

#include <atomic>
#include <iosfwd>
#include <string>

struct WORLD;

/**
 * Loading the game data for the last-played world on a worker thread while the main
 * menu waits for input.  When the player loads that world (and nothing the load
 * depends on changed), game::setup() uses the prepared data instead of loading again.
 *
 * Exactness: the worker runs the same code as game::setup() would, from the same RNG
 * state (the menu draws no random numbers from the world engine, its sounds use the
 * cosmetic one: ui_draws_cosmetic(); any world draw on the main thread while the
 * worker's result is pending discards it).  Anything not safe off the main thread is
 * kept off it: no UI or input pumping (loading screens are skipped; any other UI call
 * discards the result), debug messages and log lines are held and replayed on the main
 * thread when the result is used, and the tileset's textures are created on the main
 * thread then (the worker parses it and decodes its images: prepare_tileset).
 * The main menu waits for the worker before anything that reads the game data or
 * changes what the load depends on (world, mods, options); browsing the Load tab's
 * worlds and characters does not wait (browse_while_loading).  The few structures both
 * threads may touch meanwhile are locked while a worker runs (worker_alive()): the
 * options table and the string_id intern table.  If the result is not used,
 * game::setup() loads normally (which first unloads it).
 *
 * The main menu starts it when it opens, also back from a game (again_after_game).
 * One extra thread, alive only while the main menu is open.
 * Off with CATA_NO_BG_LOAD=1, for --record/--replay, and in tests.
 */
namespace background_load
{

// Kill switch (CATA_NO_BG_LOAD_BROWSE): the main menu lets the player open the Load tab
// and browse worlds and characters while the worker runs, waiting only when a save is
// picked.  Off: it waits before any input but cursor movement, as before.
extern bool browse_while_loading;

/** Set from just before a worker starts until it has been joined. */
extern std::atomic<bool> worker_alive_flag;
/**
 * Other helper threads that may touch the same shared structures while alive (the
 * mapgen checks of a parallel verification, load_perf::parallel_verify).
 */
extern std::atomic<int> extra_workers;
/**
 * Whether a worker thread may be running.  Shared structures lock only then, so the
 * check costs one relaxed load otherwise.  The main thread sets and clears it around
 * the thread's life, so on both threads the answer is stable while it matters.
 */
inline bool worker_alive()
{
    return worker_alive_flag.load( std::memory_order_relaxed ) ||
           extra_workers.load( std::memory_order_relaxed ) > 0;
}

/** True on the background loading thread. */
bool on_worker();

/** Main menu: start loading the last-played world's data, if possible. */
void start_for_last_world();
// Kill switch (CATA_NO_BG_LOAD_AGAIN): the main menu also starts a background load
// when it opens back from a game, so the next load is as quick as the first.  (The
// menu reloads the core data when it opens, so the game's data is already unloaded
// then, as the worker would do first anyway.)  Off: only the first menu of a run
// starts one.
extern bool again_after_game;
/** game::setup(): a game is starting (the next main menu is back from a game). */
void note_game_setup();
/**
 * Why start_for_last_world() would not start a load for @p world now, @p after_game
 * or not (empty: it would).  Test mode aside.
 */
std::string start_refusal( const WORLD *world, bool after_game );
/**
 * Tests: start loading @p world's data on a worker as the main menu would, whatever
 * the switches and test mode say (false if a result is already pending).
 */
bool start_for_testing( WORLD *world );
// Kill switch (CATA_NO_BG_LOAD_NEW_WORLD): data for a world that has no saves is
// loaded in the background too.  The main menu's background load also starts for a
// last-played world without saves (a new character in it), and the world creation
// screen starts one for the world being made (speculate_for_new_world()), from a copy
// of it, restarted whenever its mods or options change; game::setup() uses the result
// when the world created has the same load inputs (load_cache key).  Off: only the
// last-played world, and only if it has saves.
extern bool new_world;
/**
 * World creation screen, at each input: make sure a background load runs for a copy
 * of @p world as it is now (mods, options).  Returns true while an outdated worker is
 * being stopped: call again soon (input timeout) to start the new one.
 */
bool speculate_for_new_world( const WORLD &world );
/** Tests: speculate_for_new_world() whatever test mode says. */
bool speculate_for_testing( const WORLD &world );
/** Whether the pending background load is a speculative one for a world being made. */
bool speculating();
/**
 * Stop a speculative background load and drop its result (waits for the worker,
 * which stops at its next file or loading step).  No-op if none is pending.
 */
void cancel_speculative();
/** Worker: throw if its load was cancelled (called between files and loading steps). */
void check_cancelled();
/** Main menu: wait for the worker to finish (no-op if none). */
void wait();
/** Whether a worker has been started and not yet waited for. */
bool running();
/** Whether the worker has finished its work (wait() then returns at once). */
bool finished();

// Kill switch (CATA_NO_BG_LOAD_PROGRESS): when the main menu has to wait for the
// worker, it shows the loading screen with the worker's current step.  Off: a static
// "Please wait" pop-up.
extern bool progress_screen;

// Kill switch (CATA_NO_BG_LOAD_EARLY_ERRORS): the worker's held error messages are
// reported as soon as it finishes, while the player is still at the main menu
// (report_if_finished()).  Off: when its result is used, after a save is picked.
extern bool early_messages;
/**
 * Main menu: if the worker has finished and its result can be used, report its held
 * log lines and messages now (the same messages, in the same order, as the result's
 * use would; it then reports nothing more).  Returns whether it reported.  If the
 * result is later not used after all (a different world or changed options), the
 * foreground load reports its own messages.
 */
bool report_if_finished();

/**
 * game::setup(): if data was prepared for @p world and is still valid, finish it on
 * this thread (held messages, tileset) and return true; the caller then skips loading.
 * Otherwise discard it and return false.
 */
bool take_prepared( const WORLD *world );

// Used by debug.cpp, ui_manager, popups and rng while on the worker.
/** Hold a debugmsg for replay on the main thread. */
void hold_debugmsg( const char *filename, const char *line, const char *funcname,
                    const std::string &text );
/** Stream that collects the worker's debug.log lines. */
std::ostream &held_log();
/** Something the worker must not do was attempted: its result will not be used. */
void mark_unusable( const char *why );
/** A random number was drawn on the main thread. */
void note_main_thread_rng_draw();
/** Whether rng should report main-thread draws (a result is pending). */
bool watching_rng();
// Kill switch (CATA_NO_BG_LOAD_COSMETIC_SOUNDS): while a result is pending, the main
// menu's sound effects pick their variant with the cosmetic random engine, not the
// world engine (a draw from that discards the result: with sound on, moving the cursor
// at the menu made the next load a foreground one).  Off: the world engine.
extern bool cosmetic_menu_sounds;
/** Whether a main-thread UI choice that is only cosmetic should use rng_cosmetic(). */
bool ui_draws_cosmetic();
/** Tileset loading was skipped on the worker; do it when the result is taken. */
void defer_tileset_load();
// Kill switch (CATA_NO_BG_LOAD_TILESET): the worker also parses the tilesets and
// decodes and bakes their atlas images (sdltiles.h tileset_prefetch), so only creating
// the textures is left for the main thread when the result is used.  Off: the main
// thread loads the whole tileset then.
extern bool prepare_tileset;
/** Worker, at the Tileset phase: do the tileset work that needs no renderer. */
void prepare_tileset_on_worker();

/**
 * If CATA_LOAD_DIGEST names a file, append a digest of the loaded game data, the
 * random number engines and (once a save is loaded) the avatar, labelled @p stage.
 * Comparing the file from a serial and a background load with the same --seed shows
 * whether they are the same (tools/perf/bg-load-equivalence.sh).
 */
void write_load_digest( const std::string &stage );
/** The text write_load_digest() appends. */
std::string load_digest( const std::string &stage );

} // namespace background_load

#endif // CATA_SRC_BACKGROUND_LOAD_H
