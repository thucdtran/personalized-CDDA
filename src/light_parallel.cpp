#include "light_parallel.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

int &light_parallel_threads()
{
    static int n = [] {
        const char *v = std::getenv( "CATA_LIGHT_THREADS" );
        return v != nullptr ? std::clamp( std::atoi( v ), 0, 64 ) : 0;
    }();
    return n;
}

namespace light_parallel
{
namespace
{

// Workers sleep on a condition variable between jobs. A job is published by
// bumping `generation`; each helper runs its share and decrements `pending`.
struct pool {
    std::mutex m;
    std::condition_variable start_cv;
    std::condition_variable done_cv;
    std::vector<std::thread> threads;
    const std::function<void( int )> *job = nullptr;
    int job_workers = 0;
    unsigned generation = 0;
    int pending = 0;
    bool stop = false;
    std::exception_ptr error;

    ~pool() {
        {
            std::lock_guard<std::mutex> lock( m );
            stop = true;
        }
        start_cv.notify_all();
        for( std::thread &t : threads ) {
            t.join();
        }
    }

    void helper( int index ) {
        unsigned seen = 0;
        std::unique_lock<std::mutex> lock( m );
        while( true ) {
            start_cv.wait( lock, [&] {
                return stop || generation != seen;
            } );
            if( stop ) {
                return;
            }
            seen = generation;
            // helper `index` is worker index + 1
            if( index + 1 >= job_workers ) {
                continue;
            }
            const std::function<void( int )> *fn = job;
            lock.unlock();
            std::exception_ptr e;
            try {
                ( *fn )( index + 1 );
            } catch( ... ) {
                e = std::current_exception();
            }
            lock.lock();
            if( e && !error ) {
                error = e;
            }
            if( --pending == 0 ) {
                done_cv.notify_all();
            }
        }
    }

    void ensure( int helpers ) {
        while( static_cast<int>( threads.size() ) < helpers ) {
            const int index = static_cast<int>( threads.size() );
            threads.emplace_back( [this, index] {
                helper( index );
            } );
        }
    }
};

pool &get_pool()
{
    static pool p;
    return p;
}

} // namespace

size_t &min_sources()
{
    static size_t n = 64;
    return n;
}

long long &buffered_cast_ns()
{
    static long long ns = 0;
    return ns;
}

void run( int workers, const std::function<void( int )> &fn )
{
    workers = std::clamp( workers, 1, 64 );
    if( workers == 1 ) {
        fn( 0 );
        return;
    }
    pool &p = get_pool();
    {
        std::lock_guard<std::mutex> lock( p.m );
        p.ensure( workers - 1 );
        p.job = &fn;
        p.job_workers = workers;
        p.pending = workers - 1;
        p.error = nullptr;
        ++p.generation;
    }
    p.start_cv.notify_all();
    std::exception_ptr own;
    try {
        fn( 0 );
    } catch( ... ) {
        own = std::current_exception();
    }
    std::exception_ptr helper_error;
    {
        std::unique_lock<std::mutex> lock( p.m );
        p.done_cv.wait( lock, [&] {
            return p.pending == 0;
        } );
        p.job = nullptr;
        helper_error = p.error;
    }
    if( own ) {
        std::rethrow_exception( own );
    }
    if( helper_error ) {
        std::rethrow_exception( helper_error );
    }
}

} // namespace light_parallel
