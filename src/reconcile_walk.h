#pragma once
#ifndef CATA_SRC_RECONCILE_WALK_H
#define CATA_SRC_RECONCILE_WALK_H

// Personal fork: the item walk map::reconcile_loaded_items runs after every map
// shift (map_items.cpp).

// True when a test has registered a wakeup producer for some item type; then
// any item may want wakeups and the walk must look at every item.
bool item_wakeup_test_enumerators_registered();

// true (the default) unless CATA_RECONCILE_FULL_WALK is set at startup: the walk
// over map tiles builds an item_location only for items that can have reconcile
// work (crafts, and items holding a wakeup entry); false: for every item, as
// before. Tests flip it to compare the two.
extern bool reconcile_fast_walk;

#endif // CATA_SRC_RECONCILE_WALK_H
