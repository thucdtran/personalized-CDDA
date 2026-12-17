#pragma once
#ifndef CATA_SRC_STACKING_FASTPATH_H
#define CATA_SRC_STACKING_FASTPATH_H

// item::aggregated_contents() (a container's name, e.g. "backpack with 16000
// steel welding rods") groups the contents by type and by category, comparing
// each item with each group's first item through item::stacks_with(). When
// both groups have the same first item, both comparisons are the same call;
// it is now made once and the result used for both.
// Same results: tests/stacking_fastpath_test.cpp compares both ways.
//
// Kill switch: false restores the original code. Defaults to true; the
// environment variable CATA_NO_STACKING_FASTPATH=1 sets it to false at startup.
namespace stacking_fastpath
{
extern bool enabled;
} // namespace stacking_fastpath

#endif // CATA_SRC_STACKING_FASTPATH_H
