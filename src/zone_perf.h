#pragma once
#ifndef CATA_SRC_ZONE_PERF_H
#define CATA_SRC_ZONE_PERF_H

// Kill switch for the zone-activity speedups (zone_manager queries and loot
// sorting). When legacy is true the original code paths run instead; the
// equivalence tests run both and compare. Never set outside tests.
namespace zone_perf
{
extern bool legacy;

// While one of these is alive, zone queries remember each filtered zone's
// answer (LOOT_CUSTOM / LOOT_ITEM_GROUP) per item instead of re-running the
// filter on every query, and where each zone type's tiles are cached instead
// of building and hashing the lookup key again. Only open one around code that
// changes no item, zone or vehicle (pure scans): an answer is only valid while
// both are unchanged. Rebuilding a zone cache drops everything remembered.
// Nests.
class filter_memo_scope
{
    public:
        filter_memo_scope();
        ~filter_memo_scope();
        filter_memo_scope( const filter_memo_scope & ) = delete;
        filter_memo_scope &operator=( const filter_memo_scope & ) = delete;
};
} // namespace zone_perf

#endif // CATA_SRC_ZONE_PERF_H
