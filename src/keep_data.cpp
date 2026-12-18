#include "keep_data.h"

#include <algorithm>
#include <iterator>
#include <chrono>
#include <cstdlib>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "background_load.h"
#include "cache_verify.h"
#include "debug.h"
#include "generic_factory.h"
#include "init.h"
#include "item_factory.h"
#include "load_cache.h"
#include "mapgen.h"
#include "mongroup.h"
#include "requirements.h"
#include "scenario.h"
#include "string_formatter.h"
#include "trap.h"
#include "worldfactory.h"

#include <zstd/common/xxhash.h>

namespace keep_data
{
bool enabled = std::getenv( "CATA_KEEP_DATA" ) != nullptr &&
               std::string( std::getenv( "CATA_KEEP_DATA" ) ) != "0";
bool verify_own = std::getenv( "CATA_KEEP_DATA_VERIFY" ) != nullptr &&
                  std::string( std::getenv( "CATA_KEEP_DATA_VERIFY" ) ) != "0";

bool verify()
{
    return verify_own || cache_verify::all;
}

bool active()
{
    return enabled || verify();
}

namespace
{

struct held_t {
    // The load cache key of the loaded data; empty optional: nothing held.
    std::optional<std::string> key;
    // Each factory's version when the data was noted (after finalization).
    std::map<const generic_factory_base *, int64_t> versions;
    // Monster groups when noted: a lookup of an unknown group adds a placeholder.
    std::set<mongroup_id> monster_groups;
    // Verify mode: the digest of the kept data, taken before the fresh load.
    std::optional<std::string> kept_digest;
    std::string last_setup = "fresh";
    std::string last_refusal;
    int kept = 0;
};

held_t &held()
{
    static held_t h;
    return h;
}

std::string hex64( uint64_t v )
{
    return string_format( "%016llx", static_cast<unsigned long long>( v ) );
}

uint64_t hash_text( const std::string &s )
{
    return XXH64( s.data(), s.size(), 0x6b656570ULL );
}

// Factories whose version moved since the data was noted, "name old->new" each.
std::vector<std::string> changed_factories()
{
    std::vector<std::string> out;
    const held_t &h = held();
    for( const generic_factory_base *f : generic_factory_base::all_factories() ) {
        const auto it = h.versions.find( f );
        if( it == h.versions.end() ) {
            // Created after the data was noted (a function-local static first used
            // during play): only a problem if it holds something.
            if( f->registry_size() != 0 ) {
                out.push_back( string_format( "%s (new, %zu objects)", f->registry_type_name(),
                                              f->registry_size() ) );
            }
            continue;
        }
        if( it->second != f->registry_version() ) {
            out.push_back( string_format( "%s (version %lld -> %lld, %zu objects)",
                                          f->registry_type_name(), static_cast<long long>( it->second ),
                                          static_cast<long long>( f->registry_version() ), f->registry_size() ) );
        }
    }
    return out;
}

std::vector<std::string> split_lines( const std::string &s )
{
    std::vector<std::string> out;
    std::istringstream in( s );
    std::string line;
    while( std::getline( in, line ) ) {
        out.push_back( line );
    }
    return out;
}

} // namespace

void note_loaded()
{
    held_t &h = held();
    h.key.reset();
    h.versions.clear();
    h.kept_digest.reset();
    if( !active() || !DynamicDataLoader::get_instance().is_data_finalized() ) {
        return;
    }
    // The key computed when finalization began, if a load cache wanted it.
    std::optional<std::string> key = load_cache::current_key();
    if( !key ) {
        key = load_cache::compute_key_now();
    }
    if( !key ) {
        return;
    }
    h.key = key;
    for( const generic_factory_base *f : generic_factory_base::all_factories() ) {
        h.versions.emplace( f, f->registry_version() );
    }
    // What play changes in place, to put back for the next game.
    item_controller->snapshot_runtimes();
    requirement_data::snapshot_loaded();
    mapgen_snapshot_weights();
    h.monster_groups.clear();
    for( const auto &g : MonsterGroupManager::Get_all_Groups() ) {
        h.monster_groups.insert( g.first );
    }
}

void reset_for_new_game()
{
    const auto start = std::chrono::steady_clock::now();
    held_t &h = held();
    // Placeholder item types and monster groups for ids a save named, requirements
    // saved by fetch activities and save backlogs.
    item_controller->restore_runtimes();
    std::map<mongroup_id, MonsterGroup> &groups = MonsterGroupManager::Get_all_Groups();
    for( auto it = groups.begin(); it != groups.end(); ) {
        it = h.monster_groups.count( it->first ) ? std::next( it ) : groups.erase( it );
    }
    requirement_data::restore_loaded();
    // The order of mapgen weighted lists with computed weights.
    mapgen_restore_weights();
    // The item type the last trap placed stored on its trap type.
    trap::reset_trap_item_types();
    // Start dates chosen in character creation are written on the scenario.
    for( const scenario &sc : scenario::get_all() ) {
        sc.reset_calendar();
    }
    DebugLog( D_INFO, D_MAIN ) << "Keep data: per-game state reset in " <<
                               std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() -
                                       start ).count() << " ms";
}

void forget()
{
    held_t &h = held();
    h.key.reset();
    h.versions.clear();
}

bool holding()
{
    return active() && held().key.has_value() &&
           DynamicDataLoader::get_instance().is_data_finalized();
}

bool matches_world( WORLD *world )
{
    if( !holding() || world == nullptr ) {
        return false;
    }
    WORLD *const previous = world_generator->active_world;
    world_generator->set_active_world( world );
    const std::optional<std::string> key = load_cache::predict_key_for_active_world();
    world_generator->set_active_world( previous );
    return key && key == held().key;
}

bool try_keep()
{
    held_t &h = held();
    h.kept_digest.reset();
    h.last_refusal.clear();
    if( !active() ) {
        h.last_setup = "fresh";
        return false;
    }
    std::string refusal;
    const auto start = std::chrono::steady_clock::now();
    if( !holding() ) {
        refusal = "no finalized data held";
    } else {
        const std::optional<std::string> key = load_cache::predict_key_for_active_world();
        if( !key ) {
            refusal = "no key for this world's load";
        } else if( key != h.key ) {
            refusal = "load inputs differ (binary, data files, mods or options)";
        }
    }
    std::vector<std::string> changed;
    if( refusal.empty() ) {
        changed = changed_factories();
        if( !changed.empty() && !verify() ) {
            refusal = "game data changed during play: " + changed.front() +
                      ( changed.size() > 1 ? string_format( " and %zu more", changed.size() - 1 ) : "" );
        }
    }
    const long long check_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start ).count();
    if( !refusal.empty() ) {
        h.last_refusal = refusal;
        h.last_setup = "fresh";
        DebugLog( D_INFO, D_MAIN ) << "Keep data: loading fresh: " << refusal << " (check " <<
                                   check_ms << " ms)";
        return false;
    }
    if( verify() ) {
        // Report what the safety net would have refused, then compare digests.
        for( const std::string &c : changed ) {
            cache_verify::mismatch( "keep data", "changed during play", c );
        }
        // The data as a kept game would see it: per-game state put back first.
        reset_for_new_game();
        h.kept_digest = digest();
        h.last_setup = "verify";
        DebugLog( D_INFO, D_MAIN ) << "Keep data: verify: loading fresh to compare (check " <<
                                   check_ms << " ms)";
        return false;
    }
    h.last_setup = "kept";
    ++h.kept;
    DebugLog( D_INFO, D_MAIN ) << "Keep data: kept the loaded game data (check " << check_ms <<
                               " ms)";
    return true;
}

void after_fresh_load()
{
    held_t &h = held();
    if( !h.kept_digest ) {
        return;
    }
    const std::string fresh = digest();
    cache_verify::checked();
    const std::string d = diff( *h.kept_digest, fresh );
    h.kept_digest.reset();
    if( d.empty() ) {
        DebugLog( D_INFO, D_MAIN ) << "Keep data: verify: kept data matches the fresh load";
        return;
    }
    for( const std::string &line : split_lines( d ) ) {
        // "-gf <type> ..." / "+gf <type> ...": the kind is the registry's name.
        std::string kind = line.substr( 1 );
        const size_t sp1 = kind.find( ' ' );
        if( sp1 != std::string::npos ) {
            const size_t sp2 = kind.find( ' ', sp1 + 1 );
            kind = kind.substr( 0, sp2 );
        }
        cache_verify::mismatch( "keep data", kind.c_str(), line );
    }
}

std::string digest()
{
    std::string out;
    if( !DynamicDataLoader::get_instance().is_data_finalized() ) {
        return out;
    }
    // Every generic_factory: its name, size and ids, in construction order (the same
    // in every load of one run).
    for( const generic_factory_base *f : generic_factory_base::all_factories() ) {
        std::string ids;
        f->registry_ids( ids );
        out += string_format( "gf %s %zu %s\n", f->registry_type_name(), f->registry_size(),
                              hex64( hash_text( ids ) ) );
    }
    // The registries that are not generic factories, and the contents of the
    // biggest ones (background_load's digest, without its random engine line).
    {
        std::string ids;
        for( const itype *t : item_controller->all() ) {
            ids += t->get_id().str() + "\n";
        }
        out += string_format( "reg itypes %zu %s\n", item_controller->all().size(),
                              hex64( hash_text( ids ) ) );
    }
    {
        std::string ids;
        size_t n = 0;
        size_t inline_groups = 0;
        for( const item_group_id &g : item_controller->get_all_group_names() ) {
            // Inline groups are named from a counter that runs on across loads in one
            // process: count them, their names differ between two loads.
            if( g.str().rfind( "\u01F7 ", 0 ) == 0 ) {
                ++inline_groups;
            } else {
                ids += g.str() + "\n";
            }
            ++n;
        }
        ids += "inline " + std::to_string( inline_groups ) + "\n";
        out += string_format( "reg item_groups %zu %s\n", n, hex64( hash_text( ids ) ) );
    }
    {
        std::string ids;
        for( const auto &[id, g] : MonsterGroupManager::Get_all_Groups() ) {
            ids += id.str() + " " + std::to_string( g.monsters.size() ) + "\n";
        }
        out += string_format( "reg monster_groups %zu %s\n", MonsterGroupManager::Get_all_Groups().size(),
                              hex64( hash_text( ids ) ) );
    }
    {
        std::string ids;
        for( const auto &[id, m] : nested_mapgens ) {
            ids += id.str() + " " + std::to_string( m.funcs().size() ) + "\n";
        }
        out += string_format( "reg nested_mapgens %zu %s\n", nested_mapgens.size(),
                              hex64( hash_text( ids ) ) );
        ids.clear();
        for( const auto &[id, m] : update_mapgens ) {
            ids += id.str() + " " + std::to_string( m.funcs().size() ) + "\n";
        }
        out += string_format( "reg update_mapgens %zu %s\n", update_mapgens.size(),
                              hex64( hash_text( ids ) ) );
    }
    const std::vector<std::string> contents = split_lines( background_load::load_digest( "keep" ) );
    for( const std::string &line : contents ) {
        if( line.rfind( "== ", 0 ) == 0 || line.rfind( "rng ", 0 ) == 0 ) {
            continue;
        }
        out += "content " + line + "\n";
    }
    return out;
}

std::string diff( const std::string &a, const std::string &b )
{
    // Multiset difference: the registries come in the same order in both, but a
    // factory created between the two digests would shift a positional compare.
    std::multiset<std::string> la;
    std::multiset<std::string> lb;
    for( const std::string &l : split_lines( a ) ) {
        la.insert( l );
    }
    for( const std::string &l : split_lines( b ) ) {
        lb.insert( l );
    }
    std::vector<std::string> only_a;
    std::vector<std::string> only_b;
    std::set_difference( la.begin(), la.end(), lb.begin(), lb.end(), std::back_inserter( only_a ) );
    std::set_difference( lb.begin(), lb.end(), la.begin(), la.end(), std::back_inserter( only_b ) );
    std::string out;
    for( const std::string &l : only_a ) {
        out += "-" + l + "\n";
    }
    for( const std::string &l : only_b ) {
        out += "+" + l + "\n";
    }
    return out;
}

const std::string &last_setup()
{
    return held().last_setup;
}

const std::string &last_refusal()
{
    return held().last_refusal;
}

int kept_count()
{
    return held().kept;
}

} // namespace keep_data
