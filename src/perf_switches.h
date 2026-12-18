#pragma once
#ifndef CATA_SRC_PERF_SWITCHES_H
#define CATA_SRC_PERF_SWITCHES_H

#include <string>
#include <string_view>
#include <vector>

// Personal fork: one list of every performance switch, tuning knob and perf
// debug check (tools/perf/SWITCHES.md), shown and changed in the debug menu
// (Info -> "Performance switches").
//
// The registry does not own the values: each switch is still the plain bool or
// int the code reads (no lookup on hot paths), set at startup from its
// environment variable exactly as before. An entry knows how to read and write
// it, and what has to be flushed or rebuilt when it changes. Changes made here
// last for this session only; nothing is saved.
//
// Adding a switch: one line in the table in perf_switches.cpp (see SWITCHES.md).
namespace perf_switches
{

enum class kind : int {
    boolean,
    integer,
};

// When a change takes effect, and whether the menu may change it.
enum class applies : int {
    // at once; nothing caches what it selects
    now,
    // at once; the entry's setter flushes or rebuilds what depends on it
    flushed,
    // read when game data or a world loads: applies the next time one does
    next_load,
    // read once at startup: shown, not changeable in game
    startup,
    // a game option (Settings -> Debug): shown, changed there
    option,
};

// What a switch is, for code that sets many at once (the random-actions test
// turns every fast path off): a fast path's default is "on" (for an int, its
// flip_env value is the "on" setting and the default "off", e.g. light threads).
enum class role : int {
    fast_path,
    // verify modes and other self-checks
    check,
    // debug output, profiling, tooling
    debug,
    // a number that tunes, not a path (thread counts that change nothing, limits)
    tuning,
    // a fast path that is off by default until it has been played with (batch E,
    // src/mapcache_e.h): "on" is 1 whatever the default
    experimental,
};

// Where the current value came from.
enum class origin : int {
    defaults,
    env,
    menu,
    // changed by code (a test) since the registry was first read
    code,
};

struct entry {
    // the environment variable ("NAME=item" for an item of a list-valued
    // variable such as CATA_NO_FAST_MONSTER), or the option id
    const char *name;
    const char *label;
    const char *description;
    kind type;
    // the value when the variable is not set
    int default_value;
    applies when;
    int ( *get )();
    // nullptr: read-only
    void ( *set )( int );
    int min_value = 0;
    int max_value = 1;
    // a value of the variable that gives a non-default value (tests)
    const char *flip_env = "1";
    // flipping it changes the simulation on purpose (not an equivalence switch)
    bool changes_results = false;
    // false: a knob with no environment variable (tests set it in code)
    bool from_env = true;
    role kind_of = role::fast_path;
    // a batch E cache that is off by default until it has been played with
    // Verify caches on: for code that turns every fast path on (the
    // random-actions test), "on" is 1 whatever the default
    bool experimental = false;

    // filled in by the registry
    int startup_value = 0;
    bool env_set = false;
    bool set_from_menu = false;

    bool changeable() const {
        return set != nullptr && ( when == applies::now || when == applies::flushed ||
                                   when == applies::next_load );
    }
    // takes effect in the running game (now or flushed)
    bool runtime() const {
        return set != nullptr && ( when == applies::now || when == applies::flushed );
    }
};

// Every switch, in menu order. The first call records each one's startup value.
std::vector<entry> &all();
entry *find( std::string_view name );

// Sets a changeable entry (clamped to its range) as the menu does, flushing
// what depends on it; returns false for a read-only entry.
bool set( entry &e, int value );
// Every changed entry back to its startup value.
void reset_all();

origin origin_of( const entry &e );
const char *origin_name( origin o );
const char *applies_name( applies a );
std::string value_string( const entry &e, int value );

// The environment variable part of name ("CATA_NO_FAST_MONSTER" for
// "CATA_NO_FAST_MONSTER=tile_flags").
std::string env_variable( const entry &e );
// Whether the environment sets this entry (the variable, or for a list item,
// the item or "all" in the list).
bool env_sets( const entry &e );

// The debug menu page.
void debug_menu();

} // namespace perf_switches

#endif // CATA_SRC_PERF_SWITCHES_H
