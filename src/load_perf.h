#pragma once
#ifndef CATA_SRC_LOAD_PERF_H
#define CATA_SRC_LOAD_PERF_H

#include <string>
#include <vector>

#include "type_id.h"

// Faster game data loading, with the same loaded data and the same messages.
// Each is a kill switch: false restores the original code. Each defaults to true;
// its environment variable set at startup makes it false.
// tests/load_equivalence_test.cpp loads the data both ways.
namespace load_perf
{
// CATA_NO_ITEM_ACTIONS_ONCE: the item action table (Item_factory::init) is built once
// per data load, not again for every item definition read.
extern bool item_actions_once;
// CATA_NO_NESTED_RECIPE_SET: finalizing recipes checks that every recipe in a nested
// subcategory belongs to a nested group with one set of all nested groups' members,
// not by searching every recipe's groups for each such recipe.
extern bool nested_recipe_set;
// CATA_NO_MODIFIER_MEMBERS_ONCE: before reading each field, generic_factory checks that
// "extend", "delete", "relative" or "proportional" don't name it where they aren't
// allowed.  Whether the object has any of those four is now looked up once per object,
// not four times per field.
extern bool modifier_members_once;
// CATA_NO_FACTORY_MOVE_INSERT: a definition read by generic_factory is moved into the
// factory's list instead of copied (and the local copy then destroyed).
extern bool factory_move_insert;
// CATA_NO_RESERVE_LOAD_LISTS: lists whose final size is known up front get room for it
// before they are filled: a dialogue topic's responses, a vehicle prototype's parts.
extern bool reserve_load_lists;
// CATA_NO_ITEM_CHECK_SEEDED: verifying item groups seeds the random engines from each
// spawn check's own context before it spawns, so a check's items (and any messages that
// depend on a random pick) don't depend on the checks made before it.  The engines are
// put back after verification as before.  Changes which items the checks roll.
extern bool item_check_seeded;
// CATA_NO_ITEM_CHECK_ONE_COPY: a plain item entry without a container, checked with its
// maximized count, makes copies only until one is made without a message; the item uids
// the others would take are skipped.  Only with item_check_seeded.
extern bool item_check_one_copy;
// CATA_NO_ITEM_SPAWN_TYPE_CACHE: an item group entry that spawns an item works out its
// item type once (and again if its id changes), instead of turning its id text into an
// itype_id and looking the type up for every item, and makes its "modifier for ..."
// message context once instead of for every item.
extern bool item_spawn_type_cache;
// CATA_NO_TRAIT_GROUP_EMPTY_CHECK: making an item checks whether its type has a trait
// group by first testing for an empty id, which is never a valid group, before looking
// it up.
extern bool trait_group_empty_check;
// CATA_NO_JSON_KEY_DISPATCH: reading a condition or a dialogue effect finds its parser
// from the object's own keys (key_dispatch_index) instead of asking every parser in the
// table, in order, whether its key is present.  Same parser chosen.
extern bool json_key_dispatch;
// Test only: when not null, each condition and effect parser chosen while reading is
// appended ("c" or "e", the table index, and whether by the beta key).
extern std::vector<std::string> *json_dispatch_log;
// CATA_NO_PARALLEL_VERIFY: verification runs the mapgen definition checks on a helper
// thread while the item checks run, and reports their messages at their own step, in
// the same order as before.
extern bool parallel_verify;
// The recipes of a nested subcategory that are in no nested group, in recipe id order,
// found with the set (use_set) or by the original search.  For the equivalence test.
std::vector<recipe_id> nested_recipes_without_group( bool use_set );
// How many recipes are in a nested subcategory.
int nested_subcategory_recipe_count();
} // namespace load_perf

#endif // CATA_SRC_LOAD_PERF_H
