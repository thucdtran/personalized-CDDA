#include "save_accel.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <cstdlib>
#include <exception>
#include <vector>

#include <thread>
#if defined(_WIN32) && !defined(_MSC_VER)
#   include "mingw.thread.h"
#endif

#include <zstd/common/xxhash.h>

namespace save_accel
{

static bool env_off( const char *name )
{
    const char *v = std::getenv( name );
    return v != nullptr && *v != '\0' && *v != '0';
}

static bool &skip_flag()
{
    static bool on = !env_off( "CATA_SAVE_NO_SKIP" );
    return on;
}

static bool &parallel_flag()
{
    static bool on = !env_off( "CATA_SAVE_NO_PARALLEL" );
    return on;
}

bool skip_unchanged()
{
    return skip_flag();
}

void set_skip_unchanged( bool on )
{
    skip_flag() = on;
}

bool parallel_compress()
{
    return parallel_flag();
}

void set_parallel_compress( bool on )
{
    parallel_flag() = on;
}

uint64_t content_hash( std::string_view content )
{
    return XXH64( content.data(), content.size(), 0x5ca1ab1eULL );
}

counters &overmap_counters()
{
    static counters c;
    return c;
}

counters &quad_counters()
{
    static counters c;
    return c;
}

void reset_counters()
{
    overmap_counters() = counters();
    quad_counters() = counters();
}

static int &thread_override()
{
    static int n = [] {
        const char *v = std::getenv( "CATA_SAVE_THREADS" );
        return v != nullptr ? std::max( 0, std::atoi( v ) ) : 0;
    }();
    return n;
}

int thread_setting()
{
    return thread_override();
}

int threads()
{
    if( thread_override() > 0 ) {
        return std::min( thread_override(), 64 );
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp( static_cast<int>( hw ), 1, 16 );
}

void set_threads( int n )
{
    thread_override() = std::max( 0, n );
}

void parallel_for( size_t n, const std::function<void( size_t )> &fn )
{
    const size_t workers = std::min<size_t>( static_cast<size_t>( threads() ), n );
    if( !parallel_compress() || workers < 2 ) {
        for( size_t i = 0; i < n; ++i ) {
            fn( i );
        }
        return;
    }
    std::atomic<size_t> next{ 0 };
    std::vector<std::exception_ptr> errors( workers );
    auto work = [&]( size_t w ) {
        try {
            for( size_t i = next++; i < n; i = next++ ) {
                fn( i );
            }
        } catch( ... ) {
            errors[w] = std::current_exception();
        }
    };
    std::vector<std::thread> threads;
    threads.reserve( workers - 1 );
    for( size_t w = 1; w < workers; ++w ) {
        threads.emplace_back( work, w );
    }
    work( 0 );
    for( std::thread &t : threads ) {
        t.join();
    }
    for( const std::exception_ptr &e : errors ) {
        if( e ) {
            std::rethrow_exception( e );
        }
    }
}

struct task_pool::impl {
    std::mutex m;
    std::condition_variable work_cv;
    std::condition_variable done_cv;
    std::deque<std::function<void()>> queue;
    int running = 0;
    bool stop = false;
    std::exception_ptr error;
    std::vector<std::thread> threads;

    // Runs one queued task if there is one; lock must be held, is released while running.
    bool run_one( std::unique_lock<std::mutex> &lock ) {
        if( queue.empty() ) {
            return false;
        }
        std::function<void()> task = std::move( queue.front() );
        queue.pop_front();
        ++running;
        lock.unlock();
        std::exception_ptr e;
        try {
            task();
        } catch( ... ) {
            e = std::current_exception();
        }
        lock.lock();
        --running;
        if( e && !error ) {
            error = e;
        }
        if( queue.empty() && running == 0 ) {
            done_cv.notify_all();
        }
        return true;
    }

    void worker() {
        std::unique_lock<std::mutex> lock( m );
        while( true ) {
            work_cv.wait( lock, [this] {
                return stop || !queue.empty();
            } );
            if( !run_one( lock ) && stop ) {
                return;
            }
        }
    }
};

task_pool::task_pool() : p( std::make_unique<impl>() )
{
    if( !parallel_compress() ) {
        return;
    }
    // The main thread keeps serialising (and helps in wait()), so it counts as one.
    const size_t workers = static_cast<size_t>( threads() - 1 );
    for( size_t i = 0; i < workers; ++i ) {
        p->threads.emplace_back( [this] {
            p->worker();
        } );
    }
}

task_pool::~task_pool()
{
    {
        std::lock_guard<std::mutex> lock( p->m );
        p->stop = true;
    }
    p->work_cv.notify_all();
    for( std::thread &t : p->threads ) {
        t.join();
    }
}

void task_pool::submit( std::function<void()> task )
{
    if( p->threads.empty() ) {
        task();
        return;
    }
    {
        std::lock_guard<std::mutex> lock( p->m );
        p->queue.push_back( std::move( task ) );
    }
    p->work_cv.notify_one();
}

void task_pool::wait()
{
    std::unique_lock<std::mutex> lock( p->m );
    while( p->run_one( lock ) ) {
    }
    p->done_cv.wait( lock, [this] {
        return p->queue.empty() && p->running == 0;
    } );
    if( p->error ) {
        std::exception_ptr e = p->error;
        p->error = nullptr;
        std::rethrow_exception( e );
    }
}

} // namespace save_accel
