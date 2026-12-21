#pragma once
#ifndef CATA_SRC_ITEM_FACTORY_PERF_H
#define CATA_SRC_ITEM_FACTORY_PERF_H

// Faster armor setup when items finalize (Item_factory::finalize_post_armor), with the
// same armor data:
// - each armor portion's maximum sub-limb coverage per limb (armor_portion_data::
//   max_coverage) is summed in one pass over its sub-limbs, not once per covered limb
//   and again per material;
// - a new per-limb entry is moved into place, not copied.
//
// Kill switch: false restores the original code. Defaults to true; the environment
// variable CATA_NO_ARMOR_COVERAGE_ONCE=1 sets it to false at startup.
// tests/load_equivalence_test.cpp (armor_setup_same_data) loads the data both ways.
namespace item_factory_perf
{
extern bool armor_coverage_once;
} // namespace item_factory_perf

#endif // CATA_SRC_ITEM_FACTORY_PERF_H
