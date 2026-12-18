#include <mutex>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "background_load.h"
#include "string_id.h"

namespace
{
using InternMapType = std::unordered_map<std::string, int>;
using ReverseLookupVecType = std::vector<const std::string *>;
} // namespace

static InternMapType &get_intern_map()
{
    static InternMapType map{};
    return map;
}

static ReverseLookupVecType &get_reverse_lookup_vec()
{
    static ReverseLookupVecType vec{};
    return vec;
}

// A background data load at the main menu (background_load.h) interns ids on its
// worker while the main thread may intern or look them up; the tables are locked
// while a worker runs.  Interned strings never move, so a returned reference stays
// valid after unlocking.
static std::shared_mutex &intern_mutex()
{
    static std::shared_mutex m;
    return m;
}

template<typename S>
static int universal_string_id_intern_unlocked( S &&s )
{
    int next_id = get_reverse_lookup_vec().size();
    const auto &pair = get_intern_map().emplace( std::forward<S>( s ), next_id );
    if( pair.second ) { // inserted
        get_reverse_lookup_vec().push_back( &pair.first->first );
    }
    return pair.first->second;
}

template<typename S>
static int universal_string_id_intern( S &&s )
{
    if( !background_load::worker_alive() ) {
        return universal_string_id_intern_unlocked( std::forward<S>( s ) );
    }
    {
        const std::shared_lock<std::shared_mutex> lock( intern_mutex() );
        const InternMapType &map = get_intern_map();
        const auto it = map.find( s );
        if( it != map.end() ) {
            return it->second;
        }
    }
    const std::unique_lock<std::shared_mutex> lock( intern_mutex() );
    return universal_string_id_intern_unlocked( std::forward<S>( s ) );
}

int string_identity_static::string_id_intern( const std::string &s )
{
    return universal_string_id_intern( s );
}

int string_identity_static::string_id_intern( std::string &s )
{
    return universal_string_id_intern( s );
}

int string_identity_static::string_id_intern( std::string &&s )
{
    return universal_string_id_intern( std::move( s ) );
}

const std::string &string_identity_static::get_interned_string( int id )
{
    if( background_load::worker_alive() ) {
        const std::shared_lock<std::shared_mutex> lock( intern_mutex() );
        return *get_reverse_lookup_vec()[id];
    }
    return *get_reverse_lookup_vec()[id];
}

int string_identity_static::empty_interned_string()
{
    static int empty_string_id = string_id_intern( "" );
    return empty_string_id;
}
