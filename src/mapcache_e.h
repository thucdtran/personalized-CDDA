#pragma once
#ifndef CATA_SRC_MAPCACHE_E_H
#define CATA_SRC_MAPCACHE_E_H

#include <cstdlib>
#include <cstring>

// Personal fork, batch E (tools/perf/MAPCACHE_E.md): map caches that keep
// answers across turns. They are experimental: off by default until they have
// been played with Verify caches on. Turning every batch E cache on by default
// is this one line.
constexpr bool mapcache_e_default_on = false;

// A batch E switch's starting value: its variable =1 turns it on, =0 off,
// unset gives mapcache_e_default_on.
inline bool mapcache_e_switch( const char *env )
{
    const char *v = std::getenv( env );
    if( v == nullptr || *v == '\0' ) {
        return mapcache_e_default_on;
    }
    return std::strcmp( v, "0" ) != 0;
}

#endif // CATA_SRC_MAPCACHE_E_H
