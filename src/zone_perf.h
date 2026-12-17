#pragma once
#ifndef CATA_SRC_ZONE_PERF_H
#define CATA_SRC_ZONE_PERF_H

#include <string>

// Kill switch for the zone-activity speedups (zone_manager queries and loot
// sorting). When legacy is true the original code paths run instead; the
// equivalence tests run both and compare. Never set outside tests.
namespace zone_perf
{
// the loot-sorting and zone-query changes, all at once (CATA_ZONE_LEGACY=1)
extern bool legacy;

// Zone-job (multi-activity) changes, one switch each: when set, that change's
// old code path runs. Set from CATA_ZONE_LEGACY_<NAME>=1 by read_env(), or
// directly by tests. See tools/perf/ZONE_ACTIVITIES.md.
enum class change : int {
    // REQ_INVENTORY: a zone job's "are the materials anywhere?" check gives the
    // requirement only the stockpile items that can count for it, each tile
    // sorted out once per scan
    requirement_inventory,
    // CONSTRUCT_INVENTORY: a construction site that cannot be built with what is in
    // reach is found out with only the reachable items that can count for it
    construction_inventory,
    // DEST_CAPACITY: loot sorting sums a destination tile's free volume once per
    // stretch in which no item changes, not once per item considered
    dest_capacity,
    // SCAN_ZONE_MEMO: inside an unchanging stretch (filter_memo_scope) "a zone of
    // this type near here?" is answered once per place, and "does a filtered zone
    // in range take this item?" asks only the zones covering tiles in range
    scan_zone_memo,
    // BATCH_ZONE_PREFILTER: loot sorting's look for more to carry along passes over
    // items that cannot go to any zone type on the drop-off tiles before working
    // out where they go
    batch_zone_prefilter,
    // BATCH_ORDER: that look tests an item's zone before whether it fits (the
    // other order made a full carrier pay a pocket search for every item)
    batch_order,
    num_changes
};
bool old_path( change c );
void set_old_path( change c, bool old );
// every switch, legacy included
void set_all_old( bool old );
// reads CATA_ZONE_LEGACY and each CATA_ZONE_LEGACY_<NAME>
void read_env();
// which switches are set, for reports
std::string describe();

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
// Open around a multi-activity's scan of its work sites while nothing changes an
// item, a zone or what the worker carries: requirement checks inside it reuse
// what they found on each tile. invalidate() forgets it (call after anything
// that may change items). Nests.
class requirement_scan_scope
{
    public:
        requirement_scan_scope();
        ~requirement_scan_scope();
        requirement_scan_scope( const requirement_scan_scope & ) = delete;
        requirement_scan_scope &operator=( const requirement_scan_scope & ) = delete;
        static void invalidate();
};
} // namespace zone_perf

#endif // CATA_SRC_ZONE_PERF_H
