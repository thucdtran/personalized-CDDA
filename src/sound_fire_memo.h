#pragma once
#ifndef CATA_SRC_SOUND_FIRE_MEMO_H
#define CATA_SRC_SOUND_FIRE_MEMO_H

#include "coordinates.h"

namespace sounds
{

/**
 * monster::hear_sound ignores sounds that come from a large uncontained fire, which it
 * decides by scanning the 9 tiles around the source for fd_fire. That answer depends only on
 * the source and the map's fields, neither of which changes while process_sounds hands one
 * sound cluster to every monster. While a memo is active (process_sounds sets one per
 * cluster), hear_sound computes the answer for the first listener that needs it and reuses it
 * for the rest. Outside process_sounds no memo is active and hear_sound scans as before.
 *
 * Kill switch: CATA_SOUND_FIRE_MEMO=0 (or fire_memo_enabled = false) scans for every listener.
 */
struct fire_memo {
    tripoint_bub_ms source;
    bool known = false;
    bool probably_a_fire = false;
};

extern fire_memo *active_fire_memo;
extern bool fire_memo_enabled;

} // namespace sounds

#endif // CATA_SRC_SOUND_FIRE_MEMO_H
