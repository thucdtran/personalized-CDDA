#include "parallel_neutral.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdlib>
#include <mutex>
#include <thread>
#include <vector>

#if defined(__MINGW32__) && !defined(_GLIBCXX_HAS_GTHREADS)
#   include "mingw.condition_variable.h"
#   include "mingw.mutex.h"
#   include "mingw.thread.h"
#endif

bool reachability_parallel = false;
bool reachability_parallel_force = false;
bool reachability_parallel_verify = false;
reachability_flood_stats reachability_stats;

namespace parallel_neutral
{

namespace
{

int &thread_override()
{
    static int n = [] {
        const char *v = std::getenv( "CATA_PARALLEL_THREADS" );
        return v != nullptr ? std::max( 0, std::atoi( v ) ) : 0;
    }();
    return n;
}

// Workers sleep on a condition variable between jobs. A job is a function
// and an index range handed out through an atomic counter; the caller works
// on the same job and then waits for the workers that picked indices up.
class pool
{
    public:
        explicit pool( int workers ) {
            for( int i = 0; i < workers; ++i ) {
                threads_.emplace_back( [this] {
                    run();
                } );
            }
        }
        ~pool() {
            {
                std::lock_guard<std::mutex> lk( m_ );
                quit_ = true;
                ++generation_;
            }
            cv_.notify_all();
            for( std::thread &t : threads_ ) {
                t.join();
            }
        }
        size_t size() const {
            return threads_.size();
        }
        void run_job( size_t n, const std::function<void( size_t )> &fn ) {
            {
                std::lock_guard<std::mutex> lk( m_ );
                fn_ = &fn;
                n_ = n;
                next_.store( 0 );
                busy_ = threads_.size();
                ++generation_;
            }
            cv_.notify_all();
            work();
            std::unique_lock<std::mutex> lk( m_ );
            done_cv_.wait( lk, [this] {
                return busy_ == 0;
            } );
            fn_ = nullptr;
        }

    private:
        void work() {
            for( size_t i = next_++; i < n_; i = next_++ ) {
                ( *fn_ )( i );
            }
        }
        void run() {
            uint64_t seen = 0;
            while( true ) {
                {
                    std::unique_lock<std::mutex> lk( m_ );
                    cv_.wait( lk, [&] {
                        return generation_ != seen;
                    } );
                    seen = generation_;
                    if( quit_ ) {
                        return;
                    }
                }
                work();
                {
                    std::lock_guard<std::mutex> lk( m_ );
                    --busy_;
                }
                done_cv_.notify_one();
            }
        }

        std::vector<std::thread> threads_;
        std::mutex m_;
        std::condition_variable cv_;
        std::condition_variable done_cv_;
        const std::function<void( size_t )> *fn_ = nullptr;
        size_t n_ = 0;
        std::atomic<size_t> next_{ 0 };
        size_t busy_ = 0;
        uint64_t generation_ = 0;
        bool quit_ = false;
};

std::unique_ptr<pool> &the_pool()
{
    static std::unique_ptr<pool> p;
    return p;
}

} // namespace

int threads()
{
    if( thread_override() > 0 ) {
        return std::min( thread_override(), 64 );
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp( static_cast<int>( hw ), 1, 8 );
}

void set_threads( int n )
{
    thread_override() = std::max( 0, n );
}

void parallel_for( size_t n, const std::function<void( size_t )> &fn )
{
    const int t = threads();
    if( t < 2 || n < 2 ) {
        for( size_t i = 0; i < n; ++i ) {
            fn( i );
        }
        return;
    }
    std::unique_ptr<pool> &p = the_pool();
    if( !p || p->size() != static_cast<size_t>( t - 1 ) ) {
        p.reset();
        p = std::make_unique<pool>( t - 1 );
    }
    p->run_job( n, fn );
}

} // namespace parallel_neutral
