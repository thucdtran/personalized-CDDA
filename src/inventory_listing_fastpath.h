#pragma once
#ifndef CATA_SRC_INVENTORY_LISTING_FASTPATH_H
#define CATA_SRC_INVENTORY_LISTING_FASTPATH_H

// Inventory menus (examine container, pickup, inventory) list each item with
// inventory_selector::add_entry_rec, which builds two temporary columns, a
// pocket map and a bulk index per item to collect its contents, even for items
// that hold nothing. An item whose pockets are all empty adds no children, so
// those menus now skip that work for it. The lists are identical:
// tests/display_stack_key_test.cpp builds every menu both ways and compares.
//
// Kill switch: false restores the original per-item work. Defaults to true;
// the environment variable CATA_NO_LISTING_LEAF_SKIP=1 sets it to false at
// startup.
namespace inventory_listing
{
extern bool skip_childless;
} // namespace inventory_listing

#endif // CATA_SRC_INVENTORY_LISTING_FASTPATH_H
