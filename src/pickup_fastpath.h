#pragma once
#ifndef CATA_SRC_PICKUP_FASTPATH_H
#define CATA_SRC_PICKUP_FASTPATH_H

// Kill switch for the shortcuts taken when adding items to a character
// (Character::try_add, item::on_pickup, avatar invlet assignment, best_pocket).
// Each shortcut gives the same result as the search it replaces; setting this
// to true runs the original searches instead. Tests use it to compare both.
namespace pickup_fastpath
{
extern bool reference_path;
} // namespace pickup_fastpath

#endif // CATA_SRC_PICKUP_FASTPATH_H
