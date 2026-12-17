#pragma once
#ifndef CATA_SRC_EOC_PROFILE_H
#define CATA_SRC_EOC_PROFILE_H

#include <cstddef>
#include <string>

// Personal fork, tools/perf/EOC.md.
namespace effect_on_conditions
{
/**
 * Opt-in per-EOC timing: with the environment variable CATA_EOC_PROFILE=1 every
 * activation is timed by EOC id (inclusive of the EOCs it runs in turn).
 * profile_report() formats the table, most expensive first; profile_reset()
 * empties it. Off by default; when off, activate() only tests one static bool.
 */
bool profile_enabled();
// the switch itself (perf_switches.cpp); flipping it mid-game only starts or
// stops timing
bool &profile_flag();
void profile_reset();
std::string profile_report( size_t max_rows = 40 );
} // namespace effect_on_conditions

#endif // CATA_SRC_EOC_PROFILE_H
