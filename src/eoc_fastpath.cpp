#include "eoc_fastpath.h"

#include <array>
#include <cstdlib>

namespace eoc_fastpath
{
namespace
{
constexpr size_t num = static_cast<size_t>( path::num_paths );
constexpr std::array<const char *, num> env_names = {{
        "CATA_NO_EOC_NEAR_OM",
        "CATA_NO_EOC_CONST_IDS",
        "CATA_NO_EOC_EVENT_CTX",
        "CATA_NO_EOC_MATH_ARGS",
    }
};

std::array<bool, num> &switches()
{
    static std::array<bool, num> on = []() {
        std::array<bool, num> r{};
        for( size_t i = 0; i < num; ++i ) {
            const char *v = std::getenv( env_names[i] );
            r[i] = !( v != nullptr && v[0] == '1' );
        }
        return r;
    }();
    return on;
}
} // namespace

namespace
{
bool &verify_flag()
{
    static bool on = []() {
        const char *v = std::getenv( "CATA_EOC_NEAR_OM_VERIFY" );
        return v != nullptr && v[0] == '1';
    }();
    return on;
}
} // namespace

bool near_om_verify()
{
    return verify_flag();
}

void set_near_om_verify( bool on )
{
    verify_flag() = on;
}

long &near_om_verify_count()
{
    static long n = 0;
    return n;
}

long &near_om_mismatch_count()
{
    static long n = 0;
    return n;
}

bool enabled( path p )
{
    return switches()[static_cast<size_t>( p )];
}

void set_enabled( path p, bool on )
{
    switches()[static_cast<size_t>( p )] = on;
}

void set_all( bool on )
{
    for( bool &b : switches() ) {
        b = on;
    }
}
} // namespace eoc_fastpath
