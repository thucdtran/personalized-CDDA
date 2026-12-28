#pragma once
#ifndef CATA_SRC_PERF_BENCH_H
#define CATA_SRC_PERF_BENCH_H

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>

/**
 * Frame time instrumentation and a scripted benchmark, both off unless the
 * environment variable CATA_PERF_BENCH is set.  See doc/c++/PERF_BENCH.md.
 *
 * Unlike cata_timer this keeps per-frame samples, which percentiles need.
 */
namespace perf_bench
{

enum class section : int {
    // whole of ui_manager redraw, map view included
    ui,
    // cata_tiles::draw
    tiles,
    // parts of cata_tiles::draw
    tiles_points,
    tiles_lightmap,
    tiles_layers,
    tiles_memorize,
    // refresh_display: composite the display buffer and present
    refresh,
    // SDL_RenderPresent alone
    present,
    num
};

namespace detail
{
extern bool active;
extern std::array<int64_t, static_cast<size_t>( section::num )> totals_ns;
extern std::array<int, static_cast<size_t>( section::num )> depth;
} // namespace detail

inline bool active()
{
    return detail::active;
}

// Adds the enclosed wall time to a section.  Nested timers of one section count
// once.  Costs one predictable branch when the benchmark is off.
class section_timer
{
    public:
        explicit section_timer( const section s ) : index_( static_cast<size_t>( s ) ),
            timing_( detail::active ) {
            if( timing_ && detail::depth[index_]++ == 0 ) {
                start_ = std::chrono::steady_clock::now();
            }
        }
        ~section_timer() {
            stop();
        }
        void stop() {
            if( timing_ ) {
                timing_ = false;
                if( --detail::depth[index_] == 0 ) {
                    detail::totals_ns[index_] += std::chrono::duration_cast<std::chrono::nanoseconds>(
                                                     std::chrono::steady_clock::now() - start_ ).count();
                }
            }
        }
        section_timer( const section_timer & ) = delete;
        section_timer &operator=( const section_timer & ) = delete;

    private:
        size_t index_;
        bool timing_;
        std::chrono::steady_clock::time_point start_;
};

// clock for idle tile animations; the benchmark freezes it so that two draws of
// one world state show the same animation frame
std::chrono::steady_clock::time_point animation_now();

// CATA_PERF_BENCH is set
bool requested();
// Build the scene, play it, write the CSV.  Returns the process exit code.
int run();
// Called by game::handle_action in place of reading input
bool scripted_action();

} // namespace perf_bench

#endif // CATA_SRC_PERF_BENCH_H
