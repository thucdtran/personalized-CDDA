// The background data load at the main menu (background_load.h): what the main
// thread may do while the worker runs, and what the player sees.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "background_load.h"
#include "cata_catch.h"
#include "debug.h"
#include "game.h"
#include "load_cache.h"
#include "loading_ui.h"
#include "options.h"
#include "rng.h"
#include "string_id.h"
#include "worldfactory.h"

namespace
{

struct test_tag {};
using test_id = string_id<test_tag>;

// Marks a worker as running for the scope (the shared tables lock), as the main
// menu does around the worker thread.
struct worker_alive_scope {
    worker_alive_scope() {
        background_load::worker_alive_flag = true;
    }
    ~worker_alive_scope() {
        background_load::worker_alive_flag = false;
    }
};

std::string read_file( const std::filesystem::path &p )
{
    std::ifstream in( p, std::ios::binary );
    return std::string( std::istreambuf_iterator<char>( in ), std::istreambuf_iterator<char>() );
}

void write_file( const std::filesystem::path &p, const std::string &text )
{
    std::filesystem::create_directories( p.parent_path() );
    std::ofstream out( p, std::ios::binary );
    out << text;
}

// A mod whose data loads with errors (reported while loading and by verification),
// so there are held messages to replay.
const std::string fixture_mod = "test_bg_load_errors";

void write_fixture_mod( const std::filesystem::path &user_dir )
{
    const std::filesystem::path mod_dir = user_dir / "mods" / fixture_mod;
    write_file( mod_dir / "modinfo.json", R"([
  {
    "type": "MOD_INFO",
    "id": ")" + fixture_mod + R"(",
    "name": "Background load fixture",
    "authors": [ "tests" ],
    "description": "Data with errors, on purpose.",
    "category": "content",
    "dependencies": [ "dda" ]
  }
]
)" );
    write_file( mod_dir / "data.json", R"([
  {
    "type": "scenario",
    "id": "test_bg_load_scenario",
    "name": "Background load fixture",
    "points": 0,
    "description": "A scenario listing a profession twice.",
    "allowed_locs": [ "sloc_shelter_safe" ],
    "start_name": "Evac Shelter",
    "professions": [ "unemployed", "unemployed" ]
  },
  {
    "type": "skill",
    "id": "test_bg_load_skill",
    "name": { "str": "background load fixture" },
    "description": "A skill requiring a trait that doesn't exist.",
    "display_category": "display_interaction",
    "sort_rank": 99998,
    "requires_any_traits": [ "TEST_BG_LOAD_NO_SUCH_TRAIT" ]
  }
]
)" );
}

// The child's report: "key value" lines.
std::string report_value( const std::string &report, const std::string &key )
{
    std::istringstream in( report );
    std::string line;
    while( std::getline( in, line ) ) {
        if( line.rfind( key + " ", 0 ) == 0 ) {
            return line.substr( key.size() + 1 );
        }
    }
    return "";
}

// Runs the hidden test @p child_test in a child cata_test with the fixture mod and
// returns its report (empty if it didn't run).
std::string run_child( const std::string &child_test, const std::string &env = "" )
{
    const std::optional<std::string> exe = load_cache::executable_path_for_testing();
    if( !exe ) {
        return "";
    }
    const std::filesystem::path user_dir = "background_load_test_user";
    std::filesystem::remove_all( user_dir );
    write_fixture_mod( user_dir );
    const std::filesystem::path out = user_dir.string() + ".out";
    const std::filesystem::path log = user_dir.string() + ".log";
    std::filesystem::remove( out );
    const std::string cmd = "env " + env + " CATA_TEST_NO_TEST_DATA=1 CATA_BG_LOAD_OUT='" +
                            out.string() + "' '" + *exe + "' --rng-seed 1 --user-dir '" + user_dir.string() +
                            "' --mods " + fixture_mod + " '" + child_test + "' > '" + log.string() + "' 2>&1";
    // Exits with 1: the fixture's errors are logged while the test harness loads.
    const int status = std::system( cmd.c_str() );
    ( void )status;
    std::string report = read_file( out );
    if( report.empty() ) {
        report = "child log:\n" + read_file( log );
    }
    std::filesystem::remove( out );
    std::filesystem::remove( log );
    std::filesystem::remove_all( user_dir );
    return report;
}

struct load_outcome {
    std::string digest;
    std::string messages;
};

// What game::setup() does to load the data in the foreground.
load_outcome load_in_foreground( unsigned int seed )
{
    load_outcome r;
    rng_set_engine_seed( seed );
    r.messages = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    r.digest = background_load::load_digest( "loaded" );
    return r;
}

} // namespace

// While the worker runs, the main menu keeps drawing and the Load tab lists worlds and
// characters.  Both threads may intern and look up string ids, and look up options
// while the worker adds external ones (mods' EXTERNAL_OPTION): the tables lock then.
// Without the locks this test fails under the address or thread sanitizer, or
// crashes: the intern table and the options table rehash while the other thread reads.
TEST_CASE( "background_load_shared_tables_threadsafe", "[background_load]" )
{
    constexpr int per_thread = 20000;
    std::vector<test_id> worker_ids;
    std::vector<test_id> main_ids;
    worker_ids.reserve( per_thread );
    main_ids.reserve( per_thread );
    options_manager &opts = get_options();
    const std::string prefix = "BG_LOAD_TEST_OPTION_";
    {
        worker_alive_scope alive;
        std::atomic<bool> go{ false };
        std::thread worker( [&]() {
            while( !go ) {
                std::this_thread::yield();
            }
            for( int i = 0; i < per_thread; ++i ) {
                worker_ids.emplace_back( "bg_load_test_worker_" + std::to_string( i ) );
                if( i % 200 == 0 ) {
                    // the main thread reads options all the while
                    opts.add_external( prefix + std::to_string( i ), "external_options", "int" );
                }
            }
        } );
        go = true;
        int seen_options = 0;
        for( int i = 0; i < per_thread; ++i ) {
            main_ids.emplace_back( "bg_load_test_main_" + std::to_string( i ) );
            // ids interned by both threads, and looked up while the other one interns
            CHECK( test_id( "bg_load_test_shared_" + std::to_string( i % 100 ) ).str() ==
                   "bg_load_test_shared_" + std::to_string( i % 100 ) );
            if( opts.has_option( "SEASONAL_TITLE" ) ) {
                ++seen_options;
            }
            if( i % 50 == 0 ) {
                ( void )get_option<bool>( "SEASONAL_TITLE" );
            }
        }
        worker.join();
        CHECK( seen_options == per_thread );
    }
    for( int i = 0; i < per_thread; ++i ) {
        CHECK( worker_ids[i].str() == "bg_load_test_worker_" + std::to_string( i ) );
        CHECK( main_ids[i].str() == "bg_load_test_main_" + std::to_string( i ) );
        CHECK( test_id( "bg_load_test_worker_" + std::to_string( i ) ) == worker_ids[i] );
    }
    for( int i = 0; i < per_thread; i += 200 ) {
        CHECK( opts.has_option( prefix + std::to_string( i ) ) );
    }
}

// Run in a child process by background_load_matches_foreground: the data loaded on a
// worker, while this thread watches its progress as the waiting main menu does, must be
// the same as loading it in the foreground from the same random state, with the same
// messages in the same order.
TEST_CASE( "background_load_child_report", "[.][bg_load_child]" )
{
    const char *out_path = std::getenv( "CATA_BG_LOAD_OUT" );
    REQUIRE( out_path != nullptr );
    std::ofstream out( out_path );
    WORLD *world = world_generator->active_world;
    REQUIRE( world != nullptr );
    const unsigned int seed = 4242;

    const load_outcome fg = load_in_foreground( seed );

    rng_set_engine_seed( seed );
    REQUIRE( background_load::start_for_testing( world ) );
    std::set<std::string> steps;
    while( !background_load::finished() ) {
        steps.insert( loading_ui::background_progress_text() );
        std::this_thread::sleep_for( std::chrono::milliseconds( 1 ) );
    }
    background_load::wait();
    // The main menu reports the worker's messages as soon as it finishes (unless
    // CATA_NO_BG_LOAD_EARLY_ERRORS), then the result is used when a save is picked.
    bool reported = false;
    const std::string early = capture_debugmsg_during( [&]() {
        reported = background_load::report_if_finished();
    } );
    load_outcome bg;
    bool used = false;
    const std::string at_use = capture_debugmsg_during( [&]() {
        used = background_load::take_prepared( world );
    } );
    bg.messages = early + at_use;
    bg.digest = background_load::load_digest( "loaded" );

    out << "used " << used << "\n";
    out << "reported_early " << reported << "\n";
    out << "early_messages_nonempty " << !early.empty() << "\n";
    out << "messages_at_use_nonempty " << !at_use.empty() << "\n";
    out << "same_digest " << ( fg.digest == bg.digest ) << "\n";
    out << "same_messages " << ( fg.messages == bg.messages ) << "\n";
    out << "messages_nonempty " << !fg.messages.empty() << "\n";
    bool saw_files = false;
    bool saw_finalizing = false;
    for( const std::string &step : steps ) {
        saw_files |= step.find( "Loading files" ) != std::string::npos;
        saw_finalizing |= step.find( "Finalizing" ) != std::string::npos;
    }
    out << "progress_steps " << steps.size() << "\n";
    out << "saw_files " << saw_files << "\n";
    out << "saw_finalizing " << saw_finalizing << "\n";
    out << "fg_digest\n" << fg.digest << "bg_digest\n" << bg.digest;
    out << "fg_messages\n" << fg.messages << "\nbg_messages\n" << bg.messages << "\n";
}

TEST_CASE( "background_load_matches_foreground", "[background_load][load_equivalence]" )
{
    const std::string report = run_child( "background_load_child_report" );
    if( report.empty() ) {
        // No SKIP() before Catch 3.3: warn and pass.
        WARN( "skipped: this program's path is unknown, no child test process" );
        return;
    }
    CAPTURE( report );
    CHECK( report_value( report, "used" ) == "1" );
    CHECK( report_value( report, "same_digest" ) == "1" );
    CHECK( report_value( report, "same_messages" ) == "1" );
    CHECK( report_value( report, "messages_nonempty" ) == "1" );
    // The waiting menu sees the worker's steps as they happen (B: progress screen).
    CHECK( report_value( report, "saw_files" ) == "1" );
    CHECK( report_value( report, "saw_finalizing" ) == "1" );
    // C: the messages are all reported when the worker finishes, none at use.
    CHECK( report_value( report, "reported_early" ) == "1" );
    CHECK( report_value( report, "early_messages_nonempty" ) == "1" );
    CHECK( report_value( report, "messages_at_use_nonempty" ) == "0" );
}

TEST_CASE( "background_load_messages_at_use_when_switched_off", "[background_load]" )
{
    const std::string report = run_child( "background_load_child_report",
                                          "CATA_NO_BG_LOAD_EARLY_ERRORS=1" );
    if( report.empty() ) {
        WARN( "skipped: this program's path is unknown, no child test process" );
        return;
    }
    CAPTURE( report );
    CHECK( report_value( report, "used" ) == "1" );
    CHECK( report_value( report, "same_digest" ) == "1" );
    CHECK( report_value( report, "same_messages" ) == "1" );
    CHECK( report_value( report, "reported_early" ) == "0" );
    CHECK( report_value( report, "early_messages_nonempty" ) == "0" );
    CHECK( report_value( report, "messages_at_use_nonempty" ) == "1" );
}
