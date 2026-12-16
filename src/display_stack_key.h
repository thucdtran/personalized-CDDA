#pragma once
#ifndef CATA_SRC_DISPLAY_STACK_KEY_H
#define CATA_SRC_DISPLAY_STACK_KEY_H

// Item list builders (AIM, the inventory / pickup / container examine menus)
// group items that display-stack. They used to compare each new item with
// every existing group, which is O(N^2) for piles of items that don't stack
// with each other (labelled or damaged items, clothing variants, rotting food,
// corpses). They now first compare item::display_stack_key(), a hash that
// items which stack always share, and only run the full comparison on
// matching keys; the inventory menus also index their entries by key while
// they are being filled (inventory_column::begin_bulk_add). The resulting
// lists are the same: tests/display_stack_key_test.cpp builds every list both
// ways and compares them.
//
// Kill switch: false restores the original comparisons everywhere. Defaults to
// true; the environment variable CATA_NO_DISPLAY_STACK_KEY=1 sets it to false
// at startup.
namespace display_stacking
{
extern bool use_keys;
} // namespace display_stacking

#endif // CATA_SRC_DISPLAY_STACK_KEY_H
