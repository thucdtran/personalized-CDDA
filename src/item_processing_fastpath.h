#pragma once
#ifndef CATA_SRC_ITEM_PROCESSING_FASTPATH_H
#define CATA_SRC_ITEM_PROCESSING_FASTPATH_H

// Kill switch for the per-turn item processing fast paths (personal fork).
// Each fast path is meant to give exactly the same results as the original
// code it replaces; the original code is kept and runs when this is false.
// tests/item_processing_equivalence_test.cpp runs both and compares them.
// The environment variable CATA_NO_ITEM_FASTPATH=1 starts with it off.
#include "coords_fwd.h"
#include "units.h"

namespace item_processing_fastpath
{
extern bool enabled;
// Stockpile fast paths, one switch each (also off when `enabled` is off):
// heat_ter_memo: the heat-radiation scan reuses the last terrain id's
//   heat_radiation instead of looking the terrain up on every tile.
//   CATA_NO_HEAT_TER_MEMO=1 turns it off.
// lazy_watertight: map and vehicle item processing only work out whether an
//   item sits in a watertight container when the answer can matter (the item
//   can decay in air, which needs a transform). CATA_NO_LAZY_WATERTIGHT=1
//   turns it off.
extern bool heat_ter_memo;
extern bool lazy_watertight;
} // namespace item_processing_fastpath

// The original tile-by-tile get_heat_radiation(), kept as the reference the
// fast version is tested against (src/game.cpp).
units::temperature_delta get_heat_radiation_reference( const tripoint_bub_ms &location );

#endif // CATA_SRC_ITEM_PROCESSING_FASTPATH_H
