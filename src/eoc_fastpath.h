#pragma once
#ifndef CATA_SRC_EOC_FASTPATH_H
#define CATA_SRC_EOC_FASTPATH_H

// Kill switches for the effect-on-condition fast paths (personal fork,
// tools/perf/EOC.md). Each fast path gives exactly the same results as the
// original code, which is kept and runs when its switch is off;
// tests/eoc_fastpath_equivalence_test.cpp runs both and compares them.
// Every switch starts on unless its environment variable is set to 1:
//   near_om    CATA_NO_EOC_NEAR_OM=1     u_near_om_location / npc_near_om_location
//   const_ids  CATA_NO_EOC_CONST_IDS=1   u_has_trait, u_has_any_trait: constant names
//                                       resolved to ids at load
//   event_ctx  CATA_NO_EOC_EVENT_CTX=1   event EOCs: the event's context built once
//                                       per event, not once per EOC
//   math_args  CATA_NO_EOC_MATH_ARGS=1   math functions: arguments read by reference,
//                                       not copied, on every evaluation
namespace eoc_fastpath
{
enum class path : int {
    near_om,
    const_ids,
    event_ctx,
    math_args,
    num_paths
};

// CATA_EOC_NEAR_OM_VERIFY=1 (read once, at first use; flipping it mid-game is
// safe): every near_om answer taken from the memo or the snapshot is recomputed
// the original way; mismatches are counted and the first one is reported with
// debugmsg.
bool near_om_verify();
void set_near_om_verify( bool on );
// verifications run and mismatches found since start (tests)
long &near_om_verify_count();
long &near_om_mismatch_count();

bool enabled( path p );
void set_enabled( path p, bool on );
// all switches at once (tests)
void set_all( bool on );
} // namespace eoc_fastpath

#endif // CATA_SRC_EOC_FASTPATH_H
