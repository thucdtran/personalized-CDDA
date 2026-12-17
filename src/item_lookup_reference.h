#pragma once
#ifndef CATA_SRC_ITEM_LOOKUP_REFERENCE_H
#define CATA_SRC_ITEM_LOOKUP_REFERENCE_H

// Kill switch for the fast paths of repeated per-item lookups (item::weight and
// friends). When use_reference is true the original, unoptimised code runs
// instead. Tests flip it to compare both paths on the same items; the game
// never sets it. Not thread safe: only flip it from single-threaded test code.
namespace item_lookup_reference
{
extern bool use_reference;

// RAII helper for tests: run the reference paths while in scope.
struct scope {
    bool prev;
    explicit scope( bool reference ) : prev( use_reference ) {
        use_reference = reference;
    }
    ~scope() {
        use_reference = prev;
    }
    scope( const scope & ) = delete;
    scope &operator=( const scope & ) = delete;
};
} // namespace item_lookup_reference

#endif // CATA_SRC_ITEM_LOOKUP_REFERENCE_H
