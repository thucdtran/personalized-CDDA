#pragma once
#ifndef CATA_SRC_NAME_PERF_H
#define CATA_SRC_NAME_PERF_H

// Faster name generation and name filtering, with the same output
// (tools/perf/NAMES.md):
// - lcmatch() compares pure-ASCII text and queries byte by byte instead of
//   converting both to UTF-32 (lowercasing, accent removal and pinyin are
//   identities on ASCII, so the answer is the same);
// - item filter strings ("-rod", "b:rod;steel") are compiled once, not once
//   per item tested;
// - recipe::result_name() remembers the undecorated name per recipe and
//   language instead of building a temporary item for every call;
// - the static item::tname( itype_id, quantity, segments ) does the same for
//   segments within tname::base_item_name (tool names in requirement lists
//   and the crafting menu's "t:" search);
// - the crafting menu sorts on names and availabilities looked up once per
//   recipe, not once per comparison.
//
// Kill switch: false restores the original code paths. Defaults to true; the
// environment variable CATA_NO_NAME_FASTPATH=1 sets it to false at startup.
// tests/names_equivalence_test.cpp builds the same strings both ways.
namespace name_fastpath
{
extern bool enabled;
} // namespace name_fastpath

// Drops recipe::result_name()'s remembered names (recipe_dictionary::reset()).
void clear_recipe_name_cache();
// Drops item::tname( itype_id, ... )'s remembered names (Item_factory::clear()).
void clear_type_tname_cache();

#endif // CATA_SRC_NAME_PERF_H
