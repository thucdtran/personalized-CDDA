#pragma once
#ifndef CATA_SRC_SUNLIGHT_CACHE_H
#define CATA_SRC_SUNLIGHT_CACHE_H

// Personal fork: switch for the incremental sunlight pass (lightmap.cpp).

// true (the default): the slow sunlight path redoes only the tiles of a level
// whose inputs changed since that level's last pass (the transparency, floor
// and sunlight of the level above around the tile, and the tile's outside
// flag); false: every tile of the level, as before. Either way a level whose
// sunlight comes out the same keeps its revision. The reference path
// (light_cast_reference_mode) ignores it. Tests flip it to compare the two.
extern bool sunlight_incremental;

#endif // CATA_SRC_SUNLIGHT_CACHE_H
