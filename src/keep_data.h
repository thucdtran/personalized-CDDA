#pragma once
#ifndef CATA_SRC_KEEP_DATA_H
#define CATA_SRC_KEEP_DATA_H

#include <string>

struct WORLD;

/**
 * Personal fork, batch E (experimental, off by default): keep the finalized game data
 * in memory across games.  When the next game's load inputs (load_cache key: binary,
 * data files, mods, world and game options) are those of the data already loaded,
 * game::setup() skips unloading and loading it again, and the main menu does not
 * reload the core data when it opens back from a game.  Per-game state that lives in
 * the data (tools/perf/KEEP_DATA.md, "What is reset") is reset explicitly instead.
 *
 * Safety net: every generic_factory's version is recorded when the data is
 * finalized; if any factory had objects inserted or replaced afterwards (during play),
 * the data is not kept and loads fresh.
 *
 * Verify (CATA_KEEP_DATA_VERIFY=1, or Verify caches): where the data would be kept,
 * a digest of it is taken, then it is loaded fresh as without the switch and the
 * fresh digest compared; each difference goes to cache_verify::mismatch() ("keep
 * data").  The game then runs on the fresh data.
 */
namespace keep_data
{
// CATA_KEEP_DATA=1
extern bool enabled;
// CATA_KEEP_DATA_VERIFY=1
extern bool verify_own;
bool verify();
/** enabled or verifying: the main menu holds on to loaded data. */
bool active();

/** game::setup() loaded the data (in the foreground or the background): remember it. */
void note_loaded();
/** DynamicDataLoader::unload_data(): nothing is held any more. */
void forget();
/** Finalized data is held (and active()). */
bool holding();
/**
 * Whether the held data is what a load of @p world would give (sets the world active
 * for the check and restores the previous one).  Main menu: no background load then.
 */
bool matches_world( WORLD *world );

/**
 * game::setup(), before loading: whether the held data can be used for the active
 * world.  True: the data was kept and its per-game state reset; skip the load.
 * In verify mode it returns false after taking the kept data's digest; call
 * after_fresh_load() once the fresh load finished.
 */
bool try_keep();
/** game::setup() on kept data: put back what play changes in the data (see KEEP_DATA.md). */
void reset_for_new_game();
/** game::setup() after a fresh load: compare with the kept digest (verify mode). */
void after_fresh_load();

/** A digest of the loaded game data, one line per registry (tests, verify). */
std::string digest();
/** Lines of @p a and @p b that differ, as "-line" / "+line" (empty: none). */
std::string diff( const std::string &a, const std::string &b );

// Tests and the log.
/** How the last game::setup() got its data: "kept", "fresh", "background", "verify". */
const std::string &last_setup();
/** Why the last try_keep() did not keep (empty if it kept or did not try). */
const std::string &last_refusal();
/** Number of games started on kept data this run. */
int kept_count();
} // namespace keep_data

#endif // CATA_SRC_KEEP_DATA_H
