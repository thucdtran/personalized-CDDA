#pragma once
#ifndef CATA_SRC_CHAR_FLAG_SOURCES_H
#define CATA_SRC_CHAR_FLAG_SOURCES_H

#include "type_id.h"

// Personal fork, batch E (tools/perf/MONMOVE_E.md): which character flags a
// body part or a martial arts buff can grant at all, from the loaded data.
//
// Character::has_flag asks traits, bionics, effects, body parts and martial
// arts buffs in turn. The last two are walks (every body part with its
// conditional flags; every effect, each looked up as a buff by name) and are
// asked again for every flag, every call: when monsters fight the player,
// "is the player invisible" and "is the player immune to pain" are asked
// thousands of times per turn. A flag that no body part type and no buff
// lists can't come from them, so the walk can be skipped. The tables are
// rebuilt whenever the body part or buff data change (each factory's version).
//
// EXPERIMENTAL: off by default on this branch (`default_enabled`).
namespace char_flag_sources
{
constexpr bool default_enabled = false;
extern bool enabled;

// Some body part type has the flag, or lists it as a conditional flag.
bool body_part_may_grant( const json_character_flag &flag );
// Some martial arts buff has the flag.
bool ma_buff_may_grant( const json_character_flag &flag );
} // namespace char_flag_sources

// Batch E, with the tables above: Character::get_pain asks once whether the
// character is immune to pain, instead of once per wound (each wound asked
// has_flag( PAIN_IMMUNE ), the same answer every time). Keeps no state.
// EXPERIMENTAL: off by default on this branch (`default_enabled`).
namespace wound_pain_hoist
{
constexpr bool default_enabled = false;
extern bool enabled;
} // namespace wound_pain_hoist

#endif // CATA_SRC_CHAR_FLAG_SOURCES_H
