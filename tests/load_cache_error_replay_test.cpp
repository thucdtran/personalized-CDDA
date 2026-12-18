// The verification stamp (load_cache) after a load that reported errors.
//
// Errors in the game data no longer stop the stamp being written: the errors that
// verification reported are stored with it and reported again when a later load
// skips verification.  CATA_NO_STAMP_ERROR_REPLAY=1 restores the old rule (no stamp
// after a load with errors).
//
// Each load here is a child cata_test process (a whole game data load, like a game
// start) with its own user directory, holding a small mod with deliberate errors:
//  - its modinfo.json fails the text style check (reported at startup, when mods
//    are discovered, outside the data load: not stamped, reported by every start);
//  - its scenario lists a profession twice (reported by verification:
//    scenario::check);
//  - its skill requires a trait that doesn't exist (reported by verification,
//    Skill::check_consistency, which also drops the trait: a stamped load must too).
// The child reports whether the stamp was used and a digest of the loaded data; its
// log shows which errors were reported.

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

#include "avatar.h"
#include "background_load.h"
#include "cata_catch.h"
#include "cata_scope_helpers.h"
#include "debug.h"
#include "debug_error_record.h"
#include "load_cache.h"
#include "path_info.h"
#include "profession.h"
#include "scenario.h"
#include "skill.h"
#include "type_id.h"

namespace
{

const std::string fixture_mod = "test_load_errors";
const std::string fixture_scenario = "test_load_errors_scenario";
const std::string dup_profession_error = "Duplicate profession unemployed in scenario " +
        fixture_scenario;
const std::string modinfo_error = "insufficient spaces";
const std::string fixture_skill = "test_load_errors_skill";
const std::string missing_trait_error = "trait TEST_LOAD_ERRORS_NO_SUCH_TRAIT does not exist";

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

int count_of( const std::string &haystack, const std::string &needle )
{
    int n = 0;
    for( size_t pos = haystack.find( needle ); pos != std::string::npos;
         pos = haystack.find( needle, pos + needle.size() ) ) {
        ++n;
    }
    return n;
}

// Every verified.json under the user directory's load cache.
std::vector<std::filesystem::path> stamps_under( const std::filesystem::path &user_dir )
{
    std::vector<std::filesystem::path> found;
    std::error_code ec;
    const std::filesystem::path root = user_dir / "config" / "load_cache";
    for( const auto &e : std::filesystem::recursive_directory_iterator( root, ec ) ) {
        if( e.path().filename() == "verified.json" ) {
            found.push_back( e.path() );
        }
    }
    return found;
}

struct child_result {
    bool ran = false;
    bool stamp_used = false;
    // The child's report without the "stamp_used" line and the random number engine
    // state (verification draws random numbers; skipping it leaves them undrawn, as
    // it always has).
    std::string data_digest;
    // Everything the child logged.
    std::string log;
};

child_result run_child( const std::string &exe, const std::filesystem::path &user_dir,
                        bool replay_switch_off )
{
    const std::filesystem::path out = user_dir.string() + ".out";
    const std::filesystem::path log = user_dir.string() + ".log";
    std::filesystem::remove( out );
    std::filesystem::remove( log );
    // Without test_data: only dda and the fixture mod load (faster).
    const std::string cmd = std::string( "env -u CATA_NO_VERIFY_STAMP" ) +
                            ( replay_switch_off ? " CATA_NO_STAMP_ERROR_REPLAY=1" : " -u CATA_NO_STAMP_ERROR_REPLAY" ) +
                            " CATA_TEST_NO_TEST_DATA=1 CATA_LOAD_ERRORS_OUT='" + out.string() + "' '" + exe +
                            "' --rng-seed 1 --user-dir '" + user_dir.string() + "' --mods " + fixture_mod +
                            " load_cache_error_child_report > '" + log.string() + "' 2>&1";
    CAPTURE( cmd );
    // The child exits with 1: an error was logged while it loaded the data.
    const int status = std::system( cmd.c_str() );
    child_result r;
    CAPTURE( status );
    r.log = read_file( log );
    std::istringstream in( read_file( out ) );
    std::string line;
    while( std::getline( in, line ) ) {
        r.ran = true;
        if( line == "stamp_used 1" ) {
            r.stamp_used = true;
        } else if( line.rfind( "stamp_used ", 0 ) == 0 || line.rfind( "rng ", 0 ) == 0 ) {
            continue;
        } else {
            r.data_digest += line + "\n";
        }
    }
    std::filesystem::remove( out );
    std::filesystem::remove( log );
    return r;
}

} // namespace

// Run in a child process by verification_stamp_replays_errors: reports this load.
TEST_CASE( "load_cache_error_child_report", "[.][load_cache_error_child]" )
{
    const char *out = std::getenv( "CATA_LOAD_ERRORS_OUT" );
    REQUIRE( out != nullptr );
    std::ofstream o( out );
    o << "stamp_used " << ( load_cache::stamp_used_this_load() ? 1 : 0 ) << "\n";
    o << background_load::load_digest( "loaded" );
    o << "scenarios " << scenario::get_all().size() << " professions " <<
      profession::get_all().size() << "\n";
    const string_id<scenario> fixture( fixture_scenario );
    o << "fixture scenario " << ( fixture.is_valid() ? fixture->permitted_professions().size() : 0 )
      << "\n";
    // The skill's only required trait doesn't exist: once verification dropped it,
    // the skill needs no trait.
    const skill_id sk( fixture_skill );
    o << "fixture skill usable " << ( sk.is_valid() && sk->can_chr_use( get_avatar() ) ? 1 : 0 ) <<
      "\n";
}

TEST_CASE( "verification_stamp_replays_errors", "[load_equivalence][load_cache]" )
{
    const std::optional<std::string> exe = load_cache::executable_path_for_testing();
    if( !exe ) {
        // No SKIP() before Catch 3.3: warn and pass.
        WARN( "skipped: this program's path is unknown, no child test process" );
        return;
    }
    const std::filesystem::path user_dir = "load_cache_error_replay_user";
    std::filesystem::remove_all( user_dir );
    const std::filesystem::path mod_dir = user_dir / "mods" / fixture_mod;
    write_file( mod_dir / "modinfo.json", R"([
  {
    "type": "MOD_INFO",
    "id": ")" + fixture_mod + R"(",
    "name": "Load error fixture",
    "authors": [ "tests" ],
    "description": "Data with errors. On purpose.",
    "category": "content",
    "dependencies": [ "dda" ]
  }
]
)" );
    write_file( mod_dir / "scenario.json", R"([
  {
    "type": "scenario",
    "id": ")" + fixture_scenario + R"(",
    "name": "Load error fixture",
    "points": 0,
    "description": "A scenario listing a profession twice.",
    "allowed_locs": [ "sloc_shelter_safe" ],
    "start_name": "Evac Shelter",
    "professions": [ "unemployed", "unemployed" ]
  }
]
)" );
    write_file( mod_dir / "skill.json", R"([
  {
    "type": "skill",
    "id": ")" + fixture_skill + R"(",
    "name": { "str": "load error fixture" },
    "description": "A skill requiring a trait that doesn't exist.",
    "display_category": "display_interaction",
    "sort_rank": 99999,
    "requires_any_traits": [ "TEST_LOAD_ERRORS_NO_SUCH_TRAIT" ]
  }
]
)" );

    // Load 1: no stamp yet.  Verification runs, reports the duplicate profession, and
    // the stamp is written with that error.
    const child_result first = run_child( *exe, user_dir, false );
    CAPTURE( first.log );
    REQUIRE( first.ran );
    CHECK_FALSE( first.stamp_used );
    CHECK( count_of( first.log, dup_profession_error ) == 1 );
    CHECK( count_of( first.log, missing_trait_error ) == 1 );
    CHECK( count_of( first.data_digest, "fixture skill usable 1" ) == 1 );
    const int modinfo_errors = count_of( first.log, modinfo_error );
    CHECK( modinfo_errors >= 1 );
    std::vector<std::filesystem::path> stamps = stamps_under( user_dir );
    REQUIRE( stamps.size() == 1 );
    const std::string stamp = read_file( stamps.front() );
    CHECK( count_of( stamp, dup_profession_error ) == 1 );
    CHECK( count_of( stamp, missing_trait_error ) == 1 );
    // Only verification's errors are stored; the modinfo one is reported anyway.
    CHECK( count_of( stamp, modinfo_error ) == 0 );

    // Load 2: the stamp is used; the same errors are reported, the same data loaded.
    {
        const child_result second = run_child( *exe, user_dir, false );
        CAPTURE( second.log );
        REQUIRE( second.ran );
        CHECK( second.stamp_used );
        CHECK( count_of( second.log, dup_profession_error ) == 1 );
        CHECK( count_of( second.log, missing_trait_error ) == 1 );
        CHECK( count_of( second.log, modinfo_error ) == modinfo_errors );
        CHECK( second.data_digest == first.data_digest );
        CHECK( count_of( second.log, "Verifying skipped" ) == 1 );
    }

    // CATA_NO_STAMP_ERROR_REPLAY=1.  Load 3: a stamp with errors exists; it is not
    // used, verification runs.
    {
        const child_result third = run_child( *exe, user_dir, true );
        CAPTURE( third.log );
        REQUIRE( third.ran );
        CHECK_FALSE( third.stamp_used );
        CHECK( count_of( third.log, dup_profession_error ) == 1 );
        CHECK( count_of( third.log, missing_trait_error ) == 1 );
        CHECK( count_of( third.log, modinfo_error ) == modinfo_errors );
        CHECK( third.data_digest == first.data_digest );

        // Load 4: no stamp; verification runs and no stamp is written.
        std::filesystem::remove_all( user_dir / "config" / "load_cache" );
        const child_result fourth = run_child( *exe, user_dir, true );
        CAPTURE( fourth.log );
        REQUIRE( fourth.ran );
        CHECK_FALSE( fourth.stamp_used );
        CHECK( count_of( fourth.log, dup_profession_error ) == 1 );
        CHECK( count_of( fourth.log, missing_trait_error ) == 1 );
        CHECK( fourth.data_digest == first.data_digest );
        CHECK( stamps_under( user_dir ).empty() );
    }

    std::filesystem::remove_all( user_dir );
}

// Load error pop-ups once per load inputs (CATA_NO_LOAD_ERRORS_ONCE): a load shows its
// error pop-ups only if none were shown before for its load cache key.  The errors
// themselves are unaffected: tests capture them and see them observed as before
// (test mode shows no pop-ups, so nothing is ever collected).
TEST_CASE( "load_error_popups_once_per_key", "[load_cache]" )
{
    const std::string key = "load_error_popups_once_test_key";
    const std::filesystem::path dir = ( PATH_INFO::config_dir_path() / "load_cache" /
                                        key ).get_unrelative_path();
    std::filesystem::remove_all( dir );
    restore_on_out_of_scope restore( load_cache::load_error_popups_once );
    load_cache::load_error_popups_once = true;

    CHECK( load_cache::load_error_popups_due( key ) );
    CHECK( load_cache::load_error_popups_due( std::nullopt ) );
    load_cache::note_load_error_popups_shown( key );
    CHECK( load_cache::load_error_popups_shown( key ) );
    CHECK_FALSE( load_cache::load_error_popups_due( key ) );
    CHECK( load_cache::load_error_popups_due( std::string( "another_key" ) ) );
    load_cache::load_error_popups_once = false;
    CHECK( load_cache::load_error_popups_due( key ) );
    load_cache::load_error_popups_once = true;

    {
        debug_error_record::deferred_prompts popups;
        const std::string captured = capture_debugmsg_during( []() {
            debugmsg( "load_error_popups_once_test_message" );
        } );
        CHECK( captured.find( "load_error_popups_once_test_message" ) != std::string::npos );
        CHECK( popups.empty() );
        load_cache::finish_load_error_popups( popups, key );
    }
    std::filesystem::remove_all( dir );
}

// A save load shows each kind of error pop-up once: the first from each source line,
// noting how many more there were; "excessive repetition" ones go too.
TEST_CASE( "save_load_popups_collapse_per_site", "[load_cache]" )
{
    debug_error_record::deferred_prompts popups;
    // Test mode collects nothing: fill it by hand, as realDebugmsg() would outside tests.
    const auto add = [&]( const std::string & file, const std::string & line,
    const std::string & text, bool forced ) {
        popups.prompts.push_back( { { file, line, "f", text }, forced } );
    };
    add( "src/map_ter_furn.cpp", "288", "terrain A", false );
    add( "src/map_ter_furn.cpp", "288", "terrain A", false );
    add( "src/other.cpp", "10", "other", false );
    add( "src/map_ter_furn.cpp", "288", "terrain B", false );
    add( "src/map_ter_furn.cpp", "288", "Excessive error repetition detected.  terrain B", true );
    add( "src/other.cpp", "11", "different line", false );
    popups.collapse_per_site();
    REQUIRE( popups.size() == 3 );
    CHECK( popups.prompts[0].msg.text ==
           "terrain A\n\n(2 more like this were not shown; all are in debug.log)" );
    CHECK( popups.prompts[1].msg.text == "other" );
    CHECK( popups.prompts[2].msg.text == "different line" );
    popups.drop();
}
