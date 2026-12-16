#include "save_accel.h"

#include <algorithm>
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

uint64_t content_hash( std::string_view content )
{
    return XXH64( content.data(), content.size(), 0x5ca1ab1eULL );
}

static int thread_override()
{
    static const int n = [] {
        const char *v = std::getenv( "CATA_SAVE_THREADS" );
        return v != nullptr ? std::max( 0, std::atoi( v ) ) : 0;
    }();
    return n;
}

int threads()
{
    if( thread_override() > 0 ) {
        return std::min( thread_override(), 64 );
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp( static_cast<int>( hw ), 1, 16 );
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
