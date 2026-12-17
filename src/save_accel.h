#pragma once
#ifndef CATA_SRC_SAVE_ACCEL_H
#define CATA_SRC_SAVE_ACCEL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

/**
 * Switches and helpers for making saves cheaper without changing what a save
 * loads as (personal fork, see tools/perf/README.md).
 *
 * - skip_unchanged: an overmap or submap quad whose freshly serialised text is
 *   byte-for-byte what this session last wrote to (or read from) its file is
 *   not written again. The file already holds exactly those bytes, so the
 *   world on disk is the same; only the zzip container is not appended to.
 * - parallel_compress: zstd compression of the serialised text is a pure
 *   function of (text, dictionary, level). It runs on worker threads while the
 *   main thread waits; serialisation and every file operation stay on the main
 *   thread in the original order, so the files written are byte-identical.
 *
 * Both default on. Environment variables CATA_SAVE_NO_SKIP=1 and
 * CATA_SAVE_NO_PARALLEL=1 turn them off (the reference path).
 * CATA_SAVE_THREADS=N sets the number of threads compressing, the main thread
 * included (default: hardware threads, at most 16; 1 = all on the main thread,
 * still ahead of the writes).
 */
namespace save_accel
{

bool skip_unchanged();
void set_skip_unchanged( bool on );
bool parallel_compress();
void set_parallel_compress( bool on );
/** Threads compressing, main thread included (CATA_SAVE_THREADS, else hardware). */
int threads();
/** 0 = back to CATA_SAVE_THREADS / hardware default. */
void set_threads( int n );
/** What set_threads() / CATA_SAVE_THREADS asked for (0 = hardware default). */
int thread_setting();

/** 64-bit content hash (XXH64) used to recognise unchanged serialised text. */
uint64_t content_hash( std::string_view content );

struct counters {
    int written = 0;
    int skipped = 0;
};
/** Overmap terrain + view files, counted together. */
counters &overmap_counters();
/** Submap quad files. */
counters &quad_counters();
void reset_counters();

/**
 * Runs fn( i ) for every i in [0, n), spread over worker threads, and returns
 * when all are done. fn must only touch its own inputs and outputs: no game
 * state, no debugmsg, no UI. Runs inline when n is small or parallelism is off.
 */
void parallel_for( size_t n, const std::function<void( size_t )> &fn );

/**
 * Worker threads for pure work (compression) that overlaps with the main
 * thread serialising the next file. Tasks must follow the parallel_for rules.
 * With parallel_compress() off, or one core, submit() runs the task inline.
 */
class task_pool
{
    public:
        task_pool();
        ~task_pool();
        task_pool( const task_pool & ) = delete;
        task_pool &operator=( const task_pool & ) = delete;
        void submit( std::function<void()> task );
        /** Runs queued tasks on this thread too until all are done; rethrows a task's exception. */
        void wait();
    private:
        struct impl;
        std::unique_ptr<impl> p;
};

} // namespace save_accel

#endif // CATA_SRC_SAVE_ACCEL_H
