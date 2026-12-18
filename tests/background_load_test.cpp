// The background data load at the main menu (background_load.h): what the main
// thread may do while the worker runs, and what the player sees.

#include <atomic>
#include <string>
#include <thread>
#include <vector>

#include "background_load.h"
#include "cata_catch.h"
#include "options.h"
#include "string_id.h"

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
