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
} // namespace item_processing_fastpath

// The original tile-by-tile get_heat_radiation(), kept as the reference the
// fast version is tested against (src/game.cpp).
units::temperature_delta get_heat_radiation_reference( const tripoint_bub_ms &location );

#endif // CATA_SRC_ITEM_PROCESSING_FASTPATH_H
