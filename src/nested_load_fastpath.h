#pragma once
#ifndef CATA_SRC_NESTED_LOAD_FASTPATH_H
#define CATA_SRC_NESTED_LOAD_FASTPATH_H

// Kill switch for the nested-container load fast paths (personal fork,
// tools/perf/NESTED_CONTAINERS.md). Loading an item rebuilds its pockets from
// the type and puts the saved contents back in (item_contents::combine); with
// many containers nested a few levels deep (MREs) that is most of a submap
// load. On, each fast path gives exactly the same items as the original code,
// which is kept and runs when this is false:
//  - (combine moving the read contents into the new pockets instead of copying
//    them was one; upstream #90143 now does that itself, always);
//  - item_pocket::is_compatible works the item's length out once, not twice;
//  - the size check of a load into an ammo pocket skips the scan of every item
//    type behind pocket_data::volume_capacity() when the item's own ammo type
//    already gives enough capacity (it is one of the terms of that maximum).
// Nothing is remembered between calls. tests/nested_containers_equivalence_test.cpp
// compares both paths. CATA_NO_NESTED_LOAD_FASTPATH=1 starts with it off.
namespace nested_load_fastpath
{
extern bool enabled;
} // namespace nested_load_fastpath

#endif // CATA_SRC_NESTED_LOAD_FASTPATH_H
