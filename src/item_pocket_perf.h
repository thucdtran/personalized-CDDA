#pragma once
#ifndef CATA_SRC_ITEM_POCKET_PERF_H
#define CATA_SRC_ITEM_POCKET_PERF_H

class item;
class item_pocket;

// Putting an item in a container (item_contents::insert_item) picks the pocket with
// item_pocket::can_contain, then item_pocket::insert_item asked can_contain again, with
// the same arguments and nothing changed in between.  The pocket and item just checked
// are noted here, so the second check is skipped.
//
// Kill switch: false restores the original code.  Defaults to true; the environment
// variable CATA_NO_POCKET_INSERT_ONE_CHECK=1 sets it to false at startup.
// tests/load_equivalence_test.cpp (pocket_insert_one_check_same_items) spawns every item
// group both ways.
namespace item_pocket_perf
{
extern bool insert_one_check;
// The pocket insert_item may skip can_contain for, and the item it was checked for.
// Set only for the one insert_item call that follows the check.
extern thread_local const item_pocket *prechecked_pocket;
extern thread_local const item *prechecked_item;
} // namespace item_pocket_perf

#endif // CATA_SRC_ITEM_POCKET_PERF_H
