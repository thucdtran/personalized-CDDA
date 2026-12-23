#include "cache_verify.h"

#include <cstdlib>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <utility>

#include "debug.h"

namespace cache_verify
{

static bool all_from_env()
{
    const char *v = std::getenv( "CATA_VERIFY_CACHES" );
    return v != nullptr && *v != '\0' && *v != '0';
}

bool all = all_from_env();

static const std::thread::id main_thread_id = std::this_thread::get_id();

bool main_thread()
{
    return std::this_thread::get_id() == main_thread_id;
}

long checks = 0;

namespace
{
long mismatches = 0;

std::map<std::pair<std::string, std::string>, long> &per_kind()
{
    static std::map<std::pair<std::string, std::string>, long> m;
    return m;
}
} // namespace

void mismatch( const char *cache, const char *kind, const std::string &details )
{
    ++mismatches;
    long &n = per_kind()[ { cache, kind }];
    if( n++ > 0 ) {
        return;
    }
    std::ostringstream bt;
#if defined(BACKTRACE)
    debug_write_backtrace( bt );
#else
    bt << "(no backtrace in this build)\n";
#endif
    DebugLog( D_ERROR, D_MAIN ) << "cache_verify: " << cache << " (" << kind <<
                                "): cached answer differs from the slow one: " << details <<
                                " [first of its kind; later ones are counted]\n" << bt.str();
}

void report( bool own_switch, const char *cache, const char *kind, const std::string &details )
{
    mismatch( cache, kind, details );
    if( own_switch ) {
        debugmsg( "%s (%s): %s", cache, kind, details );
    }
}

rng_kept::rng_kept() : kept( rng_snapshot_engines() ) {}

rng_kept::~rng_kept()
{
    rng_restore_engines( kept );
}

long mismatch_count()
{
    return mismatches;
}

long check_count()
{
    return checks;
}

void reset_counts()
{
    mismatches = 0;
    checks = 0;
    per_kind().clear();
}

long count( const std::string &cache, const std::string &kind )
{
    const auto found = per_kind().find( { cache, kind } );
    return found == per_kind().end() ? 0 : found->second;
}

namespace
{
// (cache, kind) of each open finding
const std::pair<const char *, const char *> open_list[] = {
    // a z-level-1 smoke field over a fire goes away without its submap's
    // transparency being marked dirty; seen in about one run in four,
    // depending on memory layout (never with ASLR off)
    { "transparency cache", "rebuild" },
};
} // namespace

long open_findings()
{
    long n = 0;
    for( const auto &o : open_list ) {
        n += count( o.first, o.second );
    }
    return n;
}

std::string open_findings_summary()
{
    std::string out;
    for( const auto &o : open_list ) {
        if( const long n = count( o.first, o.second ) ) {
            out += std::string( o.first ) + "/" + o.second + ": " + std::to_string( n ) + "\n";
        }
    }
    return out;
}

std::string summary()
{
    std::string out;
    for( const auto &e : per_kind() ) {
        out += e.first.first + "/" + e.first.second + ": " + std::to_string( e.second ) + "\n";
    }
    return out;
}

} // namespace cache_verify
