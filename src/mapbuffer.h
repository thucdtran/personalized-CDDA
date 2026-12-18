#pragma once
#ifndef CATA_SRC_MAPBUFFER_H
#define CATA_SRC_MAPBUFFER_H

#include <cstddef>
#include <cstdint>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "cata_path.h"
#include "coordinates.h"

class JsonArray;
class submap;
class zzip;

/**
 * Store, buffer, save and load the entire world map.
 */
class mapbuffer
{
    public:
        mapbuffer();
        ~mapbuffer();

        /** Store all submaps in this instance into savefiles.
         * @param delete_after_save If true, the saved submaps are removed
         * from the mapbuffer (and deleted).
         **/
        void save( bool delete_after_save = false );

        /** Delete all buffered submaps. **/
        void clear();

        /** Delete all buffered submaps except those inside the reality bubble.
         *
         * This exists for the sake of the tests to reduce their memory
         * consumption; it's probably not sane to use in general gameplay.
         */
        void clear_outside_reality_bubble();

        /** Add a new submap to the buffer.
         *
         * @param p The absolute world position in submap coordinates.
         * Same as the ones in @ref lookup_submap.
         * @param sm The submap. If the submap has been added, the unique_ptr
         * is released (set to NULL).
         * @return true if the submap has been stored here. False if there
         * is already a submap with the specified coordinates. The submap
         * is not stored and the given unique_ptr retains ownsership.
         */
        bool add_submap( const tripoint_abs_sm &p, std::unique_ptr<submap> &sm );
        // Old overload that we should stop using, but it's complicated
        bool add_submap( const tripoint_abs_sm &p, submap *sm );

        /** Get a submap stored in this buffer.
         *
         * @param p The absolute world position in submap coordinates.
         * Same as the ones in @ref add_submap.
         * @return NULL if the submap is not in the mapbuffer
         * and could not be loaded. The mapbuffer takes care of the returned
         * submap object, don't delete it on your own.
         */
        submap *lookup_submap( const tripoint_abs_sm &p );
        // Cheaper version of the above for when you only care about whether the
        // submap exists or not.
        bool submap_exists( const tripoint_abs_sm &p );

        // Cheaper version of the above for when you don't mind some false results
        bool submap_exists_approx( const tripoint_abs_sm &p );

        /** Drop the known-missing cache (save_e.h); the next questions go to disk. */
        void forget_disk_index();
        /** Quads and regions the known-missing cache holds; for tests. */
        size_t disk_index_size() const {
            return disk_index.missing.size() + disk_index.regions.size();
        }

        /** Entries in the skip-unchanged cache (see save_accel.h); for tests. */
        size_t save_cache_size() const {
            return quad_hashes.size();
        }

    private:
        using submap_map_t = std::map<tripoint_abs_sm, std::unique_ptr<submap>>;

    public:
        inline submap_map_t::iterator begin() {
            return submaps.begin();
        }
        inline submap_map_t::iterator end() {
            return submaps.end();
        }

    private:
        // There's a very good reason this is private,
        // if not handled carefully, this can erase in-use submaps and crash the game.
        void remove_submap( const tripoint_abs_sm &addr );
        submap *unserialize_submaps( const tripoint_abs_sm &p );
        bool submap_file_exists( const tripoint_abs_sm &p );
        // Known-missing cache (save_e.h, tools/perf/SAVE_E.md).
        // Whether the cache knows the quad is not on disk; on Verify, also asks
        // the disk and answers what the disk says.
        bool known_not_on_disk( const tripoint_abs_omt &om_addr );
        // What the disk says, the way submap_exists_approx asks it.
        bool quad_on_disk_slow( const tripoint_abs_omt &om_addr );
        // Record answers the disk gave (no-ops while the cache is off).
        void note_not_on_disk( const tripoint_abs_omt &om_addr );
        void note_region( const tripoint_abs_omt &om_addr, const zzip *z );
        // plain files: the quad files in the region's directory
        void note_region_dir( const tripoint_abs_omt &om_addr, const cata_path &dirname );
        // A quad file (or its region's zzip) is about to change.
        void forget_on_disk( const tripoint_abs_omt &om_addr );
        // Checks the save directory and compression setting the cache was
        // filled under, and drops the cache if either changed.
        void check_disk_index_context();
        void deserialize( const JsonArray &ja );
        void save_quad(
            const cata_path &dirname, const cata_path &filename,
            const tripoint_abs_omt &om_addr, std::list<tripoint_abs_sm> &submaps_to_delete,
            bool delete_after_save );
        // Split form of save_quad (see save_accel.h): prepare serialises on the
        // main thread, compression may run off-thread, commit does the same file
        // operations save_quad does, in the same order.
        struct quad_job {
            tripoint_abs_omt om_addr;
            cata_path dirname;
            cata_path filename;
            std::string content;
            std::optional<std::string> compressed;
            uint64_t compressed_checksum = 0;
            uint64_t content_hash = 0;
            bool write = false;
            bool delete_file = false;
        };
        void save_reference( bool delete_after_save );
        quad_job prepare_quad( const cata_path &dirname, const cata_path &filename,
                               const tripoint_abs_omt &om_addr, std::list<tripoint_abs_sm> &submaps_to_delete,
                               bool delete_after_save, std::map<std::string, std::optional<zzip>> &zzips );
        void commit_quad( quad_job &job );
        submap_map_t submaps; // NOLINT(cata-serialize)
        // Quad file path -> hash of the text this session last wrote to / read from
        // it, plus the zzip entry (or file) size as a sanity check.
        // NOLINTNEXTLINE(cata-serialize)
        std::unordered_map<std::string, std::pair<uint64_t, size_t>> quad_hashes;
        // Known-missing cache: what the disk said about quads not in memory.
        struct disk_index_t {
            // What the save path depends on, when the cache was filled: the
            // world (and its name), the dimension, and the compression setting.
            const void *world = nullptr;
            std::string world_name;
            std::string dimension;
            bool compressed = false;
            // quads known not to be on disk
            std::unordered_set<tripoint_abs_omt> missing;
            // the quads each region holds: its zzip's entries (compressed worlds)
            // or its directory's files (plain), or nullopt when it has no zzip
            // or no directory
            std::unordered_map<tripoint_abs_seg, std::optional<std::unordered_set<tripoint_abs_omt>>> regions;
        };
        disk_index_t disk_index; // NOLINT(cata-serialize)
};

extern mapbuffer MAPBUFFER;

#endif // CATA_SRC_MAPBUFFER_H
