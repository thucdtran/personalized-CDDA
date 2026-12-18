#pragma once
#ifndef CATA_SRC_EVENT_STATISTICS_H
#define CATA_SRC_EVENT_STATISTICS_H

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "clone_ptr.h"
#include "translation.h"
#include "type_id.h"

class JsonObject;
class cata_variant;
class event_multiset;
class stats_tracker;
class stats_tracker_state;
enum class cata_variant_type : int;
enum class monotonically : int;

using event_fields_type = std::unordered_map<std::string, cata_variant_type>;

// event_transformations and event_statistics are both functions of events.
// They are intended to be calculated via a stats_tracker object.
// They can be defined in json, and are useful therein for the creation of
// scores and achievements.
// An event_transformation yields an event_multiset, while an event_statistic
// yields a single cata_variant value (usually an int).
// The values can be accessed in two ways:
// - By direct calculation, by calling stats_tracker::get_events or
//   stats_tracker::value_of.
// - On a 'live updating' basis, by calling stats_tracker::add_watcher.
//
// For details on how watching values is implemented, see the comment in
// event_statistics.cpp.

// Personal fork (tools/perf/ACHIEVEMENTS_LOAD.md): loading a save builds every
// achievement's watchers, and each watcher used to copy its source event set and
// recompute every event_transformation it depends on, again for every statistic
// that uses it (upstream #46782). With the fast path on (the default;
// CATA_NO_ACHIEVEMENTS_LOAD_FASTPATH=1 turns it off), event sets are read in
// place rather than copied, and while a load_scope is open each transformation
// is computed at most once per stats_tracker; the remembered results are dropped
// when the scope closes (or as soon as the tracker records an event). The
// results are exactly those of the original code, which still runs with the
// switch off (tests/achievements_load_equivalence_test.cpp).
namespace achievements_load
{
extern bool fastpath;

class load_scope
{
    public:
        load_scope();
        ~load_scope();
        load_scope( const load_scope & ) = delete;
        load_scope &operator=( const load_scope & ) = delete;
};

// a tracker's events changed: anything remembered about it is stale
void invalidate( const stats_tracker &stats );
// transformations computed / reused from the memo since start (tests)
long &computed_count();
long &reused_count();
} // namespace achievements_load

// A transformation from one multiset of events to another
class event_transformation
{
    public:
        event_multiset value( stats_tracker & ) const;
        std::unique_ptr<stats_tracker_state> watch( stats_tracker & ) const;

        void load( const JsonObject &, std::string_view );
        void check() const;
        static void load_transformation( const JsonObject &, const std::string & );
        static void finalize_all();
        static void check_consistency();
        static void reset();

        string_id<event_transformation> id;
        std::vector<std::pair<string_id<event_transformation>, mod_id>> src;
        bool was_loaded = false;

        event_fields_type fields() const;
        monotonically monotonicity() const;

        class impl;

    private:
        cata::clone_ptr<impl> impl_;
};

// A value computed from events somehow
class event_statistic
{
    public:
        cata_variant value( stats_tracker & ) const;
        std::unique_ptr<stats_tracker_state> watch( stats_tracker & ) const;

        void load( const JsonObject &, std::string_view );
        void check() const;
        static void load_statistic( const JsonObject &, const std::string & );
        static void finalize_all();
        static void check_consistency();
        static void reset();

        string_id<event_statistic> id;
        std::vector<std::pair<string_id<event_statistic>, mod_id>> src;
        bool was_loaded = false;

        const translation &description() const {
            return description_;
        }

        cata_variant_type type() const;
        monotonically monotonicity() const;

        class impl;

    private:
        translation description_;
        cata::clone_ptr<impl> impl_;
};

class score
{
    public:
        score() = default;
        // Returns translated description including value
        std::string description( stats_tracker & ) const;
        cata_variant value( stats_tracker & ) const;

        void load( const JsonObject &, std::string_view );
        void check() const;
        static void load_score( const JsonObject &, const std::string & );
        static void finalize_all();
        static void check_consistency();
        static const std::vector<score> &get_all();
        static void reset();

        string_id<score> id;
        std::vector<std::pair<string_id<score>, mod_id>> src;
        bool was_loaded = false;
    private:
        translation description_;
        string_id<event_statistic> stat_;
};

#endif // CATA_SRC_EVENT_STATISTICS_H
