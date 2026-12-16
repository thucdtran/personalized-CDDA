#pragma once
#ifndef CATA_TESTS_BEFORE_COMPAT_H
#define CATA_TESTS_BEFORE_COMPAT_H

// BEFORE build only: test-side stand-ins for helpers the perf work added to the
// game (game::ensure_gamemode, cata_timer stats). No game code is changed.

#include <memory>
#include <string>

#include "game.h"
#include "gamemode.h"

namespace before_compat
{

// game::gamemode is private in this tree and nothing in the test harness sets
// it, but game::do_turn() calls gamemode->per_turn(). Reach the member through
// the explicit-instantiation access rule (access checks don't apply to the
// template arguments of an explicit instantiation).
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

// same as game::ensure_gamemode() in the perf branch
inline void ensure_gamemode()
{
    std::unique_ptr<special_game> &gm = ( *g ).*get_member( gamemode_tag() );
    if( !gm ) {
        gm = std::make_unique<special_game>();
    }
}

} // namespace before_compat

#endif // CATA_TESTS_BEFORE_COMPAT_H
