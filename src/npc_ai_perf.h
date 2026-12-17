#pragma once
#ifndef CATA_SRC_NPC_AI_PERF_H
#define CATA_SRC_NPC_AI_PERF_H

// Personal fork: switches for the NPC AI fast paths (tools/perf/NPC_AI.md).
// Each fast path gives exactly the original results, RNG draws included;
// equivalence tests (tests/npc_ai_equivalence_test.cpp) flip these to compare.
namespace npc_ai_perf
{
// NPC routes remember the avoid test's answer per tile for one search
// (memoized_avoid() in pathfinding.h). Starts false when the environment
// variable CATA_NO_NPC_ROUTE_MEMO is set.
extern bool memo_avoid;
// multi-activity location pruning works out the tile-independent part of
// fine_detail_vision_mod() once per pruning instead of once per tile. Starts
// false when the environment variable CATA_NO_DARK_PRUNE_HOIST is set.
extern bool dark_prune_hoist;
} // namespace npc_ai_perf

#endif // CATA_SRC_NPC_AI_PERF_H
