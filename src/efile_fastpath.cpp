#include "efile_fastpath.h"

#include <cstdlib>

namespace efile_fastpath
{

static int override_value = -1;
static int memo_depth = 0;
static uint64_t memo_gen = 0;

bool enabled()
{
    if( override_value >= 0 ) {
        return override_value == 1;
    }
    static const bool on = std::getenv( "CATA_NO_EFILE_FASTPATH" ) == nullptr;
    return on;
}

void set_override( int v )
{
    override_value = v;
}

memo_scope::memo_scope() : active( enabled() )
{
    if( active ) {
        if( memo_depth == 0 ) {
            ++memo_gen;
        }
        ++memo_depth;
    }
}

memo_scope::~memo_scope()
{
    if( active ) {
        --memo_depth;
    }
}

bool memo_active()
{
    return memo_depth > 0;
}

uint64_t memo_generation()
{
    return memo_gen;
}

} // namespace efile_fastpath
