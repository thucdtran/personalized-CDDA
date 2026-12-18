#pragma once
#ifndef CATA_SRC_KEEP_WORLD_H
#define CATA_SRC_KEEP_WORLD_H

#include <string>

/**
 * Personal fork, batch E (experimental, off by default): when a game is saved and
 * quit, keep the loaded overmaps (overmap_buffer) and submaps (MAPBUFFER) instead of
 * clearing them, and use them if the next game is in the same world, in the same
 * dimension, on kept game data (keep_data.h: the submaps' items point at the loaded
 * item types).  They are what the save just wrote, so reading them again from disk
 * gives the same (Verify checks that).  What belongs to a character is not kept:
 * each overmap's view (seen and explored tiles, notes, map extras) is read again
 * from the new character's files, and the overmap global state is read again from
 * the dimension data as a load does.
 *
 * Verify (CATA_KEEP_WORLD_VERIFY=1, or Verify caches): when kept buffers are used,
 * every kept overmap and submap is read again from disk into a scratch copy and the
 * two serializations compared; differences go to cache_verify::mismatch( "keep
 * world", ... ).
 */
namespace keep_world
{
// CATA_KEEP_WORLD=1
extern bool enabled;
// CATA_KEEP_WORLD_VERIFY=1
extern bool verify_own;
bool verify();

/**
 * turn_handler::cleanup_at_end(), after a save and quit: whether to keep the
 * buffers (the caller clears them otherwise).
 */
bool keep_at_game_end();
/** Clear the buffers if they are held.  Before the game data is unloaded too. */
void release( const char *why );
/** Whether buffers are held (from the last game, not yet used or released). */
bool holding();
/**
 * game::setup(), once the game data is ready: use the held buffers for this game
 * (same world, kept data) or release them.  Used: the overmap global state is
 * cleared (the load reads it again) and every overmap's view is reset.
 */
void at_setup();
/**
 * game::load(), once the character is read: read the character's own overmap views
 * into the kept overmaps; release if the character is in another dimension.
 */
void after_character_loaded();
/** Whether this game started on kept buffers. */
bool kept_this_game();
/** Tests: overmaps and submaps kept for this game. */
std::string last_summary();
} // namespace keep_world

#endif // CATA_SRC_KEEP_WORLD_H
