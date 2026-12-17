#pragma once
#ifndef CATA_SRC_VEHICLE_PERF_H
#define CATA_SRC_VEHICLE_PERF_H

#include <string>

// Kill switches for the per-turn vehicle fast paths (tools/perf/VEHICLES.md).
// Each is on by default and off when its environment variable is set; tests
// flip them to compare the fast path with the reference path.
namespace vehicle_perf
{
// has_part()/has_parts() test the part type's bitflag instead of its string
// flag set, for flags that have a bitflag (CATA_NO_VEH_FLAG_BITS)
extern bool flag_bits;
// vehicle::idle() looks for the player at the controls only when the vehicle
// has turrets, the one thing that reads it (CATA_NO_VEH_LAZY_CONTROLS)
extern bool lazy_controls;
// vehicle item processing skips the per-cargo-part recharger lookup when the
// vehicle has no recharger part at all (CATA_NO_VEH_RECHARGE_SKIP)
extern bool recharge_skip;
// map::do_vehicle_caching() computes each part's position once, not up to
// three times (CATA_NO_VEH_CACHING_POS_ONCE)
extern bool caching_pos_once;
// map::scent_blockers() visits the vehicles the way get_vehicles() does but
// without building its list, and takes each part's position from the
// vehicle's (CATA_NO_VEH_SCENT_WALK)
extern bool scent_walk;
// Determinism fix, not a speed-up: where vehicle code walked vehicles in heap
// address order (which differs between runs) and the order changed the
// outcome, use a run-independent order: the vehicles one move collides with in
// the order the collision scan met them, and the vehicle part cache rebuilt by
// position, so overlapping vehicles resolve the same way every run
// (CATA_NO_VEH_STABLE_ORDER restores address order)
extern bool stable_order;

// all speed switches at once (tests); not stable_order, which changes
// behaviour (from address order to a reproducible one)
void set_all( bool on );
// "name=on,name=off,..." for reports
std::string describe();
} // namespace vehicle_perf

#endif // CATA_SRC_VEHICLE_PERF_H
