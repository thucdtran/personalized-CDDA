#pragma once
#ifndef CATA_SRC_LOAD_CACHE_H
#define CATA_SRC_LOAD_CACHE_H

#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "debug_error_record.h"
#include "type_id.h"

class cata_path;
struct mapgen_arguments;

/**
 * Results derived purely from the loaded game data, kept between runs in
 * <config>/load_cache/<key>/, never in a save.  The key is a hash of everything the
 * load depends on (see compute_key()); when anything changes the key changes and
 * nothing old is used.
 *
 *  - Verification stamp: after a load's verification step ran, the key is recorded
 *    with the errors (debugmsgs) verification reported.  A later load with the same
 *    key skips verification and reports those errors again, in the same order.  If
 *    verification logged an error that can't be replayed (a plain D_ERROR log line),
 *    no stamp is written.  Off with CATA_NO_VERIFY_STAMP=1, for --check-mods, and
 *    while recording or replaying input.  CATA_NO_STAMP_ERROR_REPLAY=1: the old rule,
 *    a stamp only after a load that reported no error at all (stamps written after a
 *    load with errors are then ignored).
 *  - Blueprint census: the terrain/furniture counts behind faction camp blueprint
 *    requirements, for computations that drew no random numbers and reported no
 *    error.  Off with CATA_NO_BLUEPRINT_CACHE=1.  Written after any load that
 *    finished (with CATA_NO_STAMP_ERROR_REPLAY=1, only after one without errors).
 */
namespace load_cache
{

using ter_furn_census = std::pair<std::map<ter_id, int>, std::map<furn_id, int>>;

/** A data file or directory was loaded, in load order. */
void note_data_path( const std::string &src, const cata_path &path );
/** Data was unloaded; forget the paths and the current key. */
void reset();

/** Never skip verification this session (e.g. --check-mods). */
void disable_verification_stamp();

/** Start of finalization: work out the key if any cache is enabled. */
void begin_finalize();
/** End of finalization: write new cache entries if the load reported no error. */
void end_finalize();

/** The key for the current load, if one could be computed. */
std::optional<std::string> current_key();

/**
 * Whether verification can be skipped: a stamp exists for the current key.
 * Stamps without an item uid count (written before it was recorded) are not used.
 * @param runtime_itypes set to the runtime item types that verification created
 * when the stamp was recorded, so they can be recreated.
 * @param errors set to the debugmsgs verification reported then, to report again.
 * @param item_uids_used set to the item uids verification used up then.
 */
bool verification_stamp_matches( std::vector<std::string> &runtime_itypes,
                                 std::vector<debug_error_record::debugmsg_entry> &errors,
                                 int64_t &item_uids_used );
/**
 * Verification just ran to the end, reporting @p errors; record the stamp.
 * @param item_uids_used how many item uids verification used up (it makes items
 * to check them), so a load that skips verification can skip as many: the items
 * made later get the same uids, and play (which orders items by uid) is the same.
 */
void record_verification( const std::vector<std::string> &runtime_itypes,
                          const debug_error_record::recorder &errors, int64_t item_uids_used );

/**
 * Load error pop-ups once (CATA_NO_LOAD_ERRORS_ONCE: every time).  The debugmsg
 * pop-ups of a data load (its errors and the errors replayed with the verification
 * stamp) are collected while it runs (debug_error_record::deferred_prompts, only while
 * the switch is on) and shown when it ends only if they were not shown before for the
 * same key; the key directory then records that they were (errors_shown.json).  The
 * errors are logged every time; errors during play are not affected.
 */
extern bool load_error_popups_once;
bool load_error_popups_shown( const std::string &key );
/** Record that the load error pop-ups were shown for @p key. */
void note_load_error_popups_shown( const std::string &key );
/** Whether a load with @p key shows its error pop-ups (switch off, no key, or first). */
bool load_error_popups_due( const std::optional<std::string> &key );
/** At the end of a load: show @p prompts, or drop them if shown before for @p key. */
void finish_load_error_popups( debug_error_record::deferred_prompts &prompts,
                               const std::optional<std::string> &key );

std::optional<ter_furn_census> find_census( const update_mapgen_id &id,
        const mapgen_arguments &args );
void store_census( const update_mapgen_id &id, const mapgen_arguments &args,
                   const ter_furn_census &census );

// For tests.
/** Whether this load skipped verification because of a stamp. */
bool stamp_used_this_load();
/** This program's executable, as used in the key (also for starting a child process). */
std::optional<std::string> executable_path_for_testing();
/** Compute the key from the current inputs now, without storing it. */
std::optional<std::string> compute_key_now();
/**
 * The key a load of the active world's data would have (game::load_core_data() then
 * game::load_world_modfiles()), worked out from the world's mod list without loading
 * anything and without changing the recorded data paths.
 */
std::optional<std::string> predict_key_for_active_world();
/** Undo the last note_data_path(). */
void pop_data_path_for_testing();
/** The census entries for the current key, as read from disk (none if absent). */
std::map<std::string, ter_furn_census> read_census_file();
std::string census_key( const update_mapgen_id &id, const mapgen_arguments &args );
/** Drop the in-memory census so the next lookup reads the file again. */
void forget_loaded_census();

} // namespace load_cache

#endif // CATA_SRC_LOAD_CACHE_H
