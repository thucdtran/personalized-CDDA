#pragma once
#ifndef CATA_TESTS_PERF_BENCH_COMPAT_H
#define CATA_TESTS_PERF_BENCH_COMPAT_H

// Shims that let tests/perf_bench_test.cpp compile against older commits as
// well as the current one, so tools/perf/bench.sh can copy that one file into
// any tree it compares. Only test-side code: nothing here changes the game.

#include <memory>
#include <type_traits>
#include <utility>

#include "game.h"
#include "gamemode.h"

// Trees older than the crafting menu's session caches have no such struct;
// this declaration names the real one where it exists.
struct crafting_session_caches;

namespace bench_compat
{

template<typename T, typename = void>
struct is_complete : std::false_type {};
template<typename T>
struct is_complete<T, std::void_t<decltype( sizeof( T ) )>> : std::true_type {};

// stands in for crafting_session_caches in trees that lack it
struct no_session_caches {};

// game::gamemode is private, and older trees have no game::ensure_gamemode().
// game::do_turn() calls gamemode->per_turn(), and the test harness never
// starts a game, so the bench sets it the way ensure_gamemode() does. The
// member is reached through the explicit-instantiation access rule (access
// checks don't apply to the template arguments of an explicit instantiation).
struct gamemode_tag {
    using type = std::unique_ptr<special_game> game::*;
    friend type get_member( gamemode_tag );
};
template<typename Tag, typename Tag::type M>
struct member_access {
    friend typename Tag::type get_member( Tag ) {
        return M;
    }
};
template struct member_access<gamemode_tag, &game::gamemode>;

inline void ensure_gamemode()
{
    std::unique_ptr<special_game> &gm = ( *g ).*get_member( gamemode_tag() );
    if( !gm ) {
        gm = std::make_unique<special_game>();
    }
}

// game::unload_npcs() is private too: the NPCs leave the bubble (on_unload
// stamps last_updated) without being deleted, the way a map shift drops them.
struct unload_npcs_tag {
    using type = void ( game::* )();
    friend type get_member( unload_npcs_tag );
};
template struct member_access<unload_npcs_tag, &game::unload_npcs>;

inline void unload_npcs()
{
    ( ( *g ).*get_member( unload_npcs_tag() ) )();
}

} // namespace bench_compat

#endif // CATA_TESTS_PERF_BENCH_COMPAT_H
