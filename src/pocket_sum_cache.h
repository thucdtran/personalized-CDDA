#pragma once
#ifndef CATA_SRC_POCKET_SUM_CACHE_H
#define CATA_SRC_POCKET_SUM_CACHE_H

#include <cstdint>

class item_pocket;

// Cached per-pocket sums of the contents' volume, weight, weight with the
// pocket's weight multiplier, and number of charge-counted items.
//
// A cached sum is only used inside a pocket_sum_cache::scope. Every scope
// starts and ends by dropping all cached sums, so nothing done to items
// between scopes (by the game loop, UI, crafting, ...) can leave a sum stale.
// Inside a scope, sums are dropped by every item_pocket function that changes
// a pocket's contents, and kept up to date in place only for an item appended
// to a pocket of a worn or wielded item (whose sums no other pocket includes).
// Scopes wrap only code whose other changes to carried items don't touch
// weight or volume (Character::try_add, Pickup::do_pickup); anything else
// inside them that could is wrapped in a pocket_sum_cache::suspend.
namespace pocket_sum_cache
{
// false when CATA_NO_POCKET_SUM_CACHE is set: always recompute
extern bool enabled;
// true when CATA_POCKET_SUM_CACHE_VERIFY is set (and in tests): every use of a
// cached sum is compared with a fresh sum, a mismatch is reported with debugmsg,
// counted in verify_failures and replaced by the fresh sum
extern bool verify;
extern int verify_failures;

// current generation; a pocket's sums are valid only if stamped with it
extern std::uint64_t epoch;
// the pocket an append may update in place (see top_level_insert)
extern const item_pocket *top_level_target;

// Whether cached sums may be used right now.
bool active();
// Drops every cached sum.
void invalidate_all();

class scope
{
    public:
        scope();
        ~scope();
        scope( const scope & ) = delete;
        scope &operator=( const scope & ) = delete;
};

// Turns the cache off for code that may change carried items' weight or volume
// without going through item_pocket; all sums are dropped when it ends.
class suspend
{
    public:
        suspend();
        ~suspend();
        suspend( const suspend & ) = delete;
        suspend &operator=( const suspend & ) = delete;
};

// While alive, an item appended to `pocket` updates that pocket's sums instead of
// dropping all sums. Only for pockets of worn or wielded items: no other pocket's
// sums contain their weight or volume.
class top_level_insert
{
    public:
        explicit top_level_insert( const item_pocket *pocket );
        ~top_level_insert();
        top_level_insert( const top_level_insert & ) = delete;
        top_level_insert &operator=( const top_level_insert & ) = delete;
    private:
        const item_pocket *previous;
};
} // namespace pocket_sum_cache

#endif // CATA_SRC_POCKET_SUM_CACHE_H
