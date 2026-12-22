#pragma once
#ifndef CATA_SRC_FIELD_PERF_H
#define CATA_SRC_FIELD_PERF_H

// Personal fork: field speedups (tools/perf/SWITCHES.md).
namespace field_perf
{
// true (the default) unless CATA_NO_MONSTER_FIELD_IDS is set at startup: a monster
// standing in a field compares the field's type with the 17 types it reacts to
// (acid, fire, smoke, ...) using their int ids, converted once per load of the
// field types, instead of converting each type's string id at every comparison.
// The same conversions, so the same comparisons.  false: converted each time.
extern bool monster_field_ids;
} // namespace field_perf

#endif // CATA_SRC_FIELD_PERF_H
