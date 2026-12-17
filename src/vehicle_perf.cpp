#include "vehicle_perf.h"

#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace vehicle_perf
{

bool flag_bits = std::getenv( "CATA_NO_VEH_FLAG_BITS" ) == nullptr;
bool lazy_controls = std::getenv( "CATA_NO_VEH_LAZY_CONTROLS" ) == nullptr;
bool recharge_skip = std::getenv( "CATA_NO_VEH_RECHARGE_SKIP" ) == nullptr;
bool caching_pos_once = std::getenv( "CATA_NO_VEH_CACHING_POS_ONCE" ) == nullptr;
bool scent_walk = std::getenv( "CATA_NO_VEH_SCENT_WALK" ) == nullptr;
bool stable_order = std::getenv( "CATA_NO_VEH_STABLE_ORDER" ) == nullptr;

static std::vector<std::pair<const char *, bool *>> &switches()
{
    static std::vector<std::pair<const char *, bool *>> s = {
        { "flag_bits", &flag_bits },
        { "lazy_controls", &lazy_controls },
        { "recharge_skip", &recharge_skip },
        { "caching_pos_once", &caching_pos_once },
        { "scent_walk", &scent_walk },
    };
    return s;
}

void set_all( bool on )
{
    for( const std::pair<const char *, bool *> &s : switches() ) {
        *s.second = on;
    }
}

std::string describe()
{
    std::string out;
    for( const std::pair<const char *, bool *> &s : switches() ) {
        if( !out.empty() ) {
            out += ",";
        }
        out += std::string( s.first ) + ( *s.second ? "=on" : "=off" );
    }
    out += std::string( ",stable_order" ) + ( stable_order ? "=on" : "=off" );
    return out;
}

} // namespace vehicle_perf
