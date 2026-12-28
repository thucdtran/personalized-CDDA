#pragma once
#ifndef CATA_SRC_APPARENT_LIGHT_H
#define CATA_SRC_APPARENT_LIGHT_H

#include <cstdint>

#include "coords_fwd.h"
#include "mdarray.h"

class map;
enum class lit_level : uint8_t;
struct visibility_variables;

// map::apparent_light_at for every tile of the level, reading what is common to
// them once
void apparent_light_of_level( const map &here, int zlev, const visibility_variables &cache,
                              cata::mdarray<lit_level, point_bub_ms> &out );

#endif // CATA_SRC_APPARENT_LIGHT_H
