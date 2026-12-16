#pragma once
#ifndef CATA_SRC_SAVE_ACCEL_H
#define CATA_SRC_SAVE_ACCEL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

/**
 * Helpers for making saves cheaper without changing what a save loads as
 * (personal fork, see tools/perf/README.md).
 *
 * - Skipping unchanged files: an overmap or submap quad whose freshly
 *   serialised text is byte-for-byte what this session last wrote to (or read
 *   from) its file is not written again. The file already holds exactly those
 *   bytes, so the world on disk is the same; only the zzip container is not
 *   appended to.
 * - Parallel compression: zstd compression of the serialised text is a pure
 *   function of (text, dictionary, level). It runs on worker threads while the
 *   main thread serialises the next file; every file operation stays on the
 *   main thread in the original order, so the files written are byte-identical.
 *
 * CATA_SAVE_THREADS=N sets the number of threads compressing, the main thread
 * included (default: hardware threads, at most 16; 1 = all on the main thread).
 */
namespace save_accel
{

/** Threads compressing, main thread included (CATA_SAVE_THREADS, else hardware). */
int threads();

/** 64-bit content hash (XXH64) used to recognise unchanged serialised text. */
uint64_t content_hash( std::string_view content );

/**
 * Worker threads for pure work (compression) that overlaps with the main
 * thread serialising the next file. Tasks must only touch their own inputs and
 * outputs: no game state, no debugmsg, no UI. With one thread, submit() runs
 * the task inline.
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
