#pragma once
#ifndef CATA_SRC_TOOLKIT_H
#define CATA_SRC_TOOLKIT_H

// Personal-fork feature: named toolkits of tool qualities.
//
// An item joins a toolkit the way it gets a label: an item variable holding the
// toolkit's name.  Its key (TOGGLE_TOOLKIT) sits next to TOGGLE_FAVORITE and opens a
// menu to add, move or remove; the item's name is marked next to the favorite asterisk.
//
// Toolkits at home are not loaded while you are away, so a registry saved with the
// avatar remembers each tagged item's qualities and last position.  It is rebuilt
// from what is carried and what is on the loaded map whenever an item is tagged or
// untagged and when the qualities screen opens.

#include <map>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "calendar.h"
#include "coordinates.h"
#include "type_id.h"

class Character;
class JsonObject;
class JsonOut;
class item;
class map;

namespace toolkit
{

/** Item variable holding the toolkit name, like "item_label" holds a label. */
extern const std::string var_name;

bool has_toolkit( const item &it );
std::string toolkit_of( const item &it );
/** Empty @p name removes the item from its toolkit. */
void set_toolkit( item &it, const std::string &name );

struct level {
    int value = 0;
    // Only provided while the tool has enough charge (a "charged quality").
    bool needs_charge = false;
};

/** Below-zero levels: the tool can do the job, but poorly (e.g. a saw butchering). */
bool is_penalty( const level &l );

/** Whether @p a is a better source than @p b: higher level, then not needing charge. */
bool better( const level &a, const level &b );

struct source {
    level lvl;
    std::string item_name;
};

using quality_levels = std::map<quality_id, source, quality_id::LexCmp>;

/** Merge @p src into @p out for @p q if it beats what is there. */
void offer( quality_levels &out, const quality_id &q, const source &src );

/**
 * The qualities @p it's type gives (charged ones flagged), and with @p with_contents also
 * those of items stored in its container pockets, attributed to the inner item.
 */
void add_item_qualities( const item &it, bool with_contents, quality_levels &out );

/** Best level per quality across everything @p you wear, wield and carry. */
quality_levels on_person( const Character &you );

/** Every quality some item type can provide, for the "missing" view. */
std::vector<quality_id> all_known_qualities();

enum class compare_target : int {
    person,
    one_toolkit,
    everything
};

struct record {
    std::string toolkit;
    std::string item_name;
    // Unset while the item is carried.
    std::optional<tripoint_abs_ms> pos;
    time_point seen = calendar::turn_zero;
    quality_levels qualities;
};

class registry
{
    public:
        void clear();

        /**
         * Forget records for carried items and for positions inside the loaded map, then
         * add a record for each tagged item found carried by @p you or on @p here.
         */
        void rescan( Character &you, map &here );

        /**
         * Rename or delete a whole toolkit.  Records change at once; tagged items change
         * when next seen by rescan(), so items in unloaded areas catch up later.
         */
        void rename( const std::string &from, const std::string &to );
        void forget( const std::string &name );
        /** A name chosen for tagging is live again, even if it was renamed or deleted before. */
        void use_name( const std::string &name );
        /** Apply pending renames/deletions to @p it.  @return whether it changed. */
        bool apply_pending( item &it ) const;

        std::vector<std::string> toolkit_names() const;
        quality_levels levels_of( const std::string &toolkit ) const;
        quality_levels levels_of_all() const;
        /** Oldest time any of the toolkit's records was last confirmed. */
        std::optional<time_point> oldest_seen( const std::string &toolkit ) const;

        /** What item info compares against, per the saved setting. */
        quality_levels comparison_levels( const Character &you ) const;
        std::string comparison_name() const;

        const std::vector<record> &records() const {
            return records_;
        }

        compare_target target = compare_target::everything;
        std::string target_toolkit;
        bool show_missing = false;

        void serialize( JsonOut &json ) const;
        void deserialize( const JsonObject &jo );

    private:
        std::vector<record> records_;
        // old name -> new name, for tagged items not yet seen since a rename
        std::map<std::string, std::string> renamed_;
        // deleted names, for tagged items not yet seen since the deletion
        std::set<std::string> deleted_;
};

registry &get_registry();

struct comparison {
    // Qualities the compared set lacks entirely.
    std::vector<std::pair<quality_id, level>> added;
    // Qualities the item provides at a higher level: id, old level, new level.
    std::vector<std::tuple<quality_id, level, level>> improved;
};

comparison compare( const item &it, const quality_levels &against );

/**
 * One colored line for item info, e.g. "Toolkits: NEW sawing · hammering 1→2", or an
 * empty string when the item adds nothing.
 */
std::string compare_line( const item &it, const Character &you );

/**
 * Ask which toolkit @p items belong in: an existing one (the current one is marked), a new
 * one, or none.  Moves them all there and rescans.  @return whether anything changed.
 */
bool choose( const std::vector<item *> &items, Character &you );

/** The qualities screen: one row per quality, columns for on person and each toolkit. */
void show_screen( Character &you );

} // namespace toolkit

#endif // CATA_SRC_TOOLKIT_H
