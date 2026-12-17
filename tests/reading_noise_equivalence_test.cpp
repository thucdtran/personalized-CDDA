// Per-turn digest equivalence for the changes motivated by the reading-in-noise scenes
// (tests/perf_reading_noise_test.cpp). For every kill switch, the same scene is run from the
// same seed with the switch off and on, after a warm-up run and a control (two runs with the
// switch off must match). After every turn a digest records:
//   the next RNG value (drawn from a copy of the engine, so the run itself is not disturbed),
//   the avatar's activity (id, moves left), the turn reading was interrupted, the message log,
//   monster positions, wander targets, urge, HP, anger and morale, NPC positions and attitude,
//   overmap horde entities in iteration order, every field in the bubble, the scent grid.
// The digests must match turn for turn.

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "coordinates.h"
#include "field.h"
#include "game.h"
#include "horde_entity.h"
#include "horde_map.h"
#include "map.h"
#include "map_helpers.h"
#include "map_scale_constants.h"
#include "messages.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "options_helpers.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "player_activity.h"
#include "point.h"
#include "reading_noise_scene.h"
#include "rng.h"
#include "scent_map.h"
#include "sound_fire_memo.h"
#include "type_id.h"
#include "weather.h"
#include "weather_decay_switch.h"
#include "weather_type.h"

namespace
{

std::string digest_turn( int interrupted_at )
{
    std::ostringstream os;
    cata_default_random_engine peek = rng_get_engine();
    os << "turn " << to_turns<int>( calendar::turn - calendar::turn_zero ) << " rng " << peek() << '\n';
    const avatar &u = get_avatar();
    os << "avatar " << u.pos_bub().to_string() << ' ' << u.activity.id().str() << ' ' <<
       u.activity.moves_left << " interrupted " << interrupted_at << '\n';
    os << "messages " << Messages::size() << '\n';
    for( const std::pair<std::string, std::string> &m : Messages::recent_messages( 5 ) ) {
        os << "  " << m.first << ' ' << m.second << '\n';
    }
    std::vector<std::string> mons;
    for( const monster &m : g->all_monsters() ) {
        std::ostringstream ms;
        ms << m.type->id.str() << ' ' << m.pos_bub().to_string() << ' ' << m.wander_pos.to_string() << ' '
           << m.wandf << ' ' << m.get_hp() << ' ' << m.anger << ' ' << m.morale << ' ' << m.get_moves();
        mons.push_back( ms.str() );
    }
    std::sort( mons.begin(), mons.end() );
    for( const std::string &m : mons ) {
        os << m << '\n';
    }
    for( const npc &guy : g->all_npcs() ) {
        os << "npc " << guy.pos_bub().to_string() << ' ' << static_cast<int>( guy.get_attitude() ) << ' '
           << guy.activity.id().str() << '\n';
    }
    const point_abs_om u_om = project_to<coords::om>( u.pos_abs_sm().xy() );
    for( int dx = -1; dx <= 1; ++dx ) {
        for( int dy = -1; dy <= 1; ++dy ) {
            overmap *om = overmap_buffer.get_existing( u_om + point( dx, dy ) );
            if( om == nullptr ) {
                continue;
            }
            // Active entities only: after a horde signal, idle per-submap maps can be left empty
            // (signal_sm extracts from them), and horde_map's iterator assumes they never are, so
            // walking the idle view can read past the end. move_hordes walks the active view too.
            for( const auto &e : om->hordes.get_view( horde_map_flavors::active ) ) {
                os << e.first.to_string() << ' ' << e.second.destination.to_string() << ' '
                   << e.second.tracking_intensity << ' ' << e.second.moves << '\n';
            }
        }
    }
    map &here = get_map();
    for( int z = -1; z <= 1; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, z );
                const field &f = here.field_at( p );
                if( f.field_count() == 0 ) {
                    continue;
                }
                os << p.to_string();
                for( const auto &fe : f ) {
                    os << ' ' << fe.first.id().str() << ':' << fe.second.get_field_intensity() << ':'
                       << to_turns<int>( fe.second.get_field_age() );
                }
                os << '\n';
            }
        }
    }
    long long scent_sum = 0;
    long long scent_weighted = 0;
    for( int x = 0; x < MAPSIZE_X; ++x ) {
        for( int y = 0; y < MAPSIZE_Y; ++y ) {
            const int v = get_scent().get( tripoint_bub_ms( x, y, u.posz() ) );
            scent_sum += v;
            scent_weighted += static_cast<long long>( v ) * ( x * 131 + y );
        }
    }
    os << "scent " << scent_sum << ' ' << scent_weighted << '\n';
    return os.str();
}

// CATA_RN_RNG_TRACE=<prefix>: write every world-RNG draw of each run to <prefix>.<n>
// (tools/perf/rng-trace-diff.sh finds the first differing draw and symbolises both callers).
int trace_run_counter = 0;

void write_trace()
{
    const char *pfx = std::getenv( "CATA_RN_RNG_TRACE" );
    if( pfx == nullptr ) {
        return;
    }
    rng_trace_enable( false );
    std::ofstream o( std::string( pfx ) + "." + std::to_string( trace_run_counter++ ) );
    o << "base " << rng_trace_base_offset() << "\n";
    for( const rng_trace_entry &e : rng_trace() ) {
        o << e.turn << " " << e.state;
        for( const std::ptrdiff_t fr : e.frames ) {
            o << " " << std::hex << fr << std::dec;
        }
        o << "\n";
    }
    rng_trace().clear();
}

std::vector<std::string> run_scene( const reading_noise::scene_config &cfg, int turns )
{
    reading_noise::build( cfg, 9001 );
    REQUIRE( reading_noise::reading() );
    rng_trace().clear();
    rng_trace_enable( std::getenv( "CATA_RN_RNG_TRACE" ) != nullptr );
    const on_out_of_scope trace_out( []() {
        write_trace();
    } );
    std::vector<std::string> out;
    int interrupted_at = -1;
    for( int t = 0; t < turns; ++t ) {
        reading_noise::per_turn( cfg, t );
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        if( interrupted_at < 0 && !reading_noise::reading() ) {
            interrupted_at = t;
        }
        out.push_back( digest_turn( interrupted_at ) );
    }
    return out;
}

// Index of the first differing turn and both digests, or "" when equal.
std::string first_difference( const std::vector<std::string> &a, const std::vector<std::string> &b )
{
    for( size_t i = 0; i < std::min( a.size(), b.size() ); ++i ) {
        if( a[i] != b[i] ) {
            std::istringstream as( a[i] );
            std::istringstream bs( b[i] );
            std::string la;
            std::string lb;
            int line = 0;
            while( std::getline( as, la ) && std::getline( bs, lb ) && la == lb ) {
                ++line;
            }
            std::string more_a;
            std::string more_b;
            for( int k = 0; k < 6 && std::getline( as, la ); ++k ) {
                more_a += "\n   " + la;
            }
            for( int k = 0; k < 6 && std::getline( bs, lb ); ++k ) {
                more_b += "\n   " + lb;
            }
            return "turn " + std::to_string( i ) + ", digest line " + std::to_string( line ) + "\nA: " + la +
                   more_a + "\nB: " + lb + more_b;
        }
    }
    return a.size() == b.size() ? "" : "length";
}

struct kill_switch {
    const char *name;
    bool *flag;
};

void check_switch( const kill_switch &ks, const reading_noise::scene_config &cfg, int turns )
{
    const bool old = *ks.flag;
    const on_out_of_scope restore( [&]() {
        *ks.flag = old;
    } );
    CAPTURE( ks.name, cfg.name() );
    // An attempt is two runs with the switch off (the control) and one with it on. It counts
    // only if the control matches: busy scenes (fire + monsters) occasionally replay
    // differently within one process for reasons unrelated to any switch (see
    // SOUNDS_HORDES.md, "In-process replay"). A control that differs says nothing about the
    // switch, so that attempt is repeated, up to three times. The switch passes when an attempt
    // has all three runs identical turn for turn. A switch that changes behaviour differs in
    // every attempt and fails. One call site for all runs, so RNG traces (CATA_RN_RNG_TRACE)
    // stay comparable stack for stack.
    *ks.flag = true;
    run_scene( cfg, turns ); // warm-up
    std::vector<std::string> notes;
    bool passed = false;
    for( int attempt = 0; attempt < 3 && !passed; ++attempt ) {
        std::vector<std::vector<std::string>> runs;
        for( int r = 0; r < 3; ++r ) {
            *ks.flag = r == 2;
            runs.push_back( run_scene( cfg, turns ) );
        }
        const std::string control = first_difference( runs[0], runs[1] );
        const std::string diff = first_difference( runs[0], runs[2] );
        if( control.empty() && diff.empty() ) {
            passed = true;
        } else if( !control.empty() ) {
            notes.push_back( "attempt " + std::to_string( attempt ) + ": control differs, " + control );
        } else {
            notes.push_back( "attempt " + std::to_string( attempt ) + ": SWITCH differs, " + diff );
        }
    }
    std::string history;
    for( const std::string &n : notes ) {
        history += n + "\n";
    }
    CAPTURE( history );
    CHECK( passed );
}

} // namespace

// Scenes that replay identically within one process (checked by the control in check_switch).
// Some combinations (fire + monsters + horde) carry state between scenes that the harness can't
// reset; the full combination is compared across processes instead:
// tools/perf/reading-noise-ab.sh.
static std::vector<reading_noise::scene_config> single_source_scenes()
{
    std::vector<reading_noise::scene_config> v;
    reading_noise::scene_config c;
    c.rain = true;
    c.fire = true;
    v.push_back( c );
    c = reading_noise::scene_config{};
    c.engine = true;
    c.fire = true;
    v.push_back( c );
    c = reading_noise::scene_config{};
    c.fire = true;
    c.monsters = 40;
    v.push_back( c );
    c = reading_noise::scene_config{};
    c.fire = true;
    c.npcs = 4;
    v.push_back( c );
    c = reading_noise::scene_config{};
    c.monsters = 40;
    c.horde = true;
    v.push_back( c );
    return v;
}

TEST_CASE( "reading_noise_kill_switches_match", "[sounds][reading][weather]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const time_point start = calendar::turn;
    const on_out_of_scope cleanup( [start]() {
        calendar::turn = start;
        get_weather().weather_override = WEATHER_NULL;
        overmap_buffer.clear_mongroups();
        clear_creatures();
        clear_npcs();
        clear_map();
    } );
    const std::vector<kill_switch> switches = {
        { "CATA_RAIN_DECAY_SKIP", &rain_decay_skip_enabled },
        { "CATA_SOUND_FIRE_MEMO", &sounds::fire_memo_enabled },
    };
    for( const kill_switch &ks : switches ) {
        for( const reading_noise::scene_config &cfg : single_source_scenes() ) {
            check_switch( ks, cfg, 120 );
        }
    }
}

// Cross-process A/B for the full combination (tools/perf/reading-noise-ab.sh): one warm-up run,
// then per-turn digests of one run are written to CATA_RN_DIGEST_OUT. Kill switches come from
// the environment as in the game.
TEST_CASE( "reading_noise_digest_dump", "[.][reading]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const char *out = std::getenv( "CATA_RN_DIGEST_OUT" );
    REQUIRE( out != nullptr );
    const int turns = std::getenv( "CATA_RN_TURNS" ) ? std::atoi( std::getenv( "CATA_RN_TURNS" ) ) : 300;
    reading_noise::scene_config cfg;
    cfg.rain = true;
    cfg.engine = true;
    cfg.fire = true;
    cfg.monsters = 60;
    cfg.horde = true;
    cfg.npcs = 6;
    std::vector<std::vector<std::string>> runs;
    for( int r = 0; r < 2; ++r ) {
        runs.push_back( run_scene( cfg, turns ) );
    }
    std::ofstream o( out );
    for( size_t t = 0; t < runs[1].size(); ++t ) {
        o << "=== turn " << t << "\n" << runs[1][t];
    }
}

// Diagnostic: which scene ingredients replay deterministically within one process.
TEST_CASE( "reading_noise_determinism_by_source", "[.][reading]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = std::getenv( "CATA_RN_TURNS" ) ? std::atoi( std::getenv( "CATA_RN_TURNS" ) ) : 150;
    // The full combination, then the full combination without each ingredient in turn.
    std::vector<reading_noise::scene_config> cfgs;
    for( int k = 0; k < 7; ++k ) {
        reading_noise::scene_config c;
        c.rain = k != 1;
        c.engine = k != 2;
        c.fire = k != 3;
        c.monsters = k != 4 ? 40 : 0;
        c.horde = k != 5;
        c.npcs = k != 6 ? 4 : 0;
        cfgs.push_back( c );
    }
    for( const reading_noise::scene_config &c : cfgs ) {
        std::vector<std::vector<std::string>> runs;
        for( int r = 0; r < 3; ++r ) {
            runs.push_back( run_scene( c, turns ) );
        }
        const std::string d12 = first_difference( runs[1], runs[2] );
        const std::string d01 = first_difference( runs[0], runs[1] );
        if( const char *dumpdir = std::getenv( "CATA_RN_DIFF_DIR" ) ) {
            for( size_t t = 0; t < std::min( runs[0].size(), runs[1].size() ); ++t ) {
                if( runs[0][t] != runs[1][t] ) {
                    for( int r = 0; r < 2; ++r ) {
                        std::ofstream o( std::string( dumpdir ) + "/" + c.name() + ".run" + std::to_string( r ) );
                        o << runs[r][t];
                    }
                    break;
                }
            }
        }
        if( std::getenv( "CATA_RN_VERBOSE" ) ) {
            printf( "%s\n  run1 vs run2: %s\n  run0 vs run1: %s\n", c.name().c_str(), d12.c_str(), d01.c_str() );
        }
        printf( "%-40s run1 vs run2: %s | run0 vs run1: %s\n", c.name().c_str(),
                d12.empty() ? "same" : d12.substr( 0, d12.find( '\n' ) ).c_str(),
                d01.empty() ? "same" : d01.substr( 0, d01.find( '\n' ) ).c_str() );
    }
}
