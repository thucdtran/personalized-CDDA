#pragma once
#ifndef CATA_SRC_LIGHT_PARALLEL_H
#define CATA_SRC_LIGHT_PARALLEL_H

#include <cstddef>
#include <functional>

// Personal fork: casting the buffered light sources of map::generate_lightmap
// on several threads (tools/perf/LIGHTING_PARALLEL.md).
//
// 0 (the default): the original serial loop. N >= 1: the sources are cast by
// N workers (the calling thread is one of them) into private buffers that are
// then max-reduced; N == 1 runs the same code on the calling thread only.
// The result is bit-identical to the serial loop for every N. Set from the
// environment variable CATA_LIGHT_THREADS at start; tests change it.
int &light_parallel_threads();

namespace light_parallel
{
// Runs fn( w ) for w in [0, workers) on a persistent pool, the calling thread
// taking w == 0, and returns when all have finished. workers is clamped to
// [1, 64]. Not reentrant: call only from the main thread.
void run( int workers, const std::function<void( int )> &fn );

// Time spent applying the buffered light sources (serial or parallel) since
// start, in nanoseconds; perf tests read and reset it.
long long &buffered_cast_ns();

// Levels with fewer buffered light sources than this take the serial loop
// (default 64; tests set 0 to force the parallel path).
size_t &min_sources();
} // namespace light_parallel

#endif // CATA_SRC_LIGHT_PARALLEL_H
