#pragma once
#ifndef CATA_SRC_WEATHER_DECAY_SWITCH_H
#define CATA_SRC_WEATHER_DECAY_SWITCH_H

/**
 * map::decay_fields_and_scent (called every turn while it rains) walks every outdoor field
 * entry and ages a *copy* of it (`field_entry cur = fp.second;`), which is then thrown away.
 * The walk changes nothing but a per-submap entry counter. With this switch on, that per-entry
 * walk is replaced by subtracting the tile's entry count, which is the same number
 * (field::field_count() is the size of the map the loop walks). Fields, counters, the error
 * check and scent decay are unchanged.
 *
 * (Rain therefore never ages fields. That looks like a bug, but fixing it changes behaviour,
 * so it is left as it is.)
 *
 * Kill switch: CATA_RAIN_DECAY_SKIP=0 (or rain_decay_skip_enabled = false).
 */
extern bool rain_decay_skip_enabled;

#endif // CATA_SRC_WEATHER_DECAY_SWITCH_H
