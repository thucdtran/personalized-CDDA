#pragma once
#ifndef CATA_SRC_MAPGEN_PERF_H
#define CATA_SRC_MAPGEN_PERF_H

// Personal fork: generation speedups (tools/perf/MAPGEN.md).

// true (the default) unless CATA_MAPGEN_EAGER_CACHES is set at startup: marking
// a level's lightmap dirty, asking for its vehicle zones, and adding a submap
// with no vehicles to the vehicle list leave a level with no cache yet as it
// is (a new cache starts dirty and holds no vehicles), so mapgen's scratch maps
// don't allocate and clear a multi-megabyte cache per level. false: the cache
// is allocated, as before.
extern bool mapgen_lazy_caches;

#endif // CATA_SRC_MAPGEN_PERF_H
