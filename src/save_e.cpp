#include "save_e.h"

#include <cstdlib>

#include "mapbuffer.h"

namespace save_e
{

bool env_or_default( const char *name )
{
    const char *v = std::getenv( name );
    if( v == nullptr || *v == '\0' ) {
        return default_on;
    }
    return *v != '0';
}

bool actualize_fastpath = std::getenv( "CATA_NO_LOAD_ACTUALIZE_FASTPATH" ) == nullptr;
bool overmap_load_fastpath = std::getenv( "CATA_NO_OVERMAP_LOAD_FASTPATH" ) == nullptr;
bool overmap_save_fastpath = std::getenv( "CATA_NO_OVERMAP_SAVE_FASTPATH" ) == nullptr;
bool overmap_save_split = std::getenv( "CATA_NO_OVERMAP_SAVE_SPLIT" ) == nullptr;

namespace
{
bool missing_cache = env_or_default( "CATA_SAVE_E_MISSING" );
missing_counters counters;
} // namespace

bool missing_cache_enabled()
{
    return missing_cache;
}

void set_missing_cache( bool on )
{
    missing_cache = on;
    MAPBUFFER.forget_disk_index();
}

missing_counters &missing_stats()
{
    return counters;
}

void reset_missing_stats()
{
    counters = missing_counters();
}

} // namespace save_e
