#include "load_cache.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <ostream>
#include <set>
#include <system_error>
#include <unordered_map>

#include "cached_options.h"
#include "calendar.h"
#include "cata_path.h"
#include "cata_utility.h"
#include "cata_variant.h"
#include "debug.h"
#include "filesystem.h"
#include "flexbuffer_json.h"
#include "get_version.h"
#include "input_recorder.h"
#include "json.h"
#include "mapdata.h"
#include "mapgendata.h"
#include "mod_manager.h"
#include "options.h"
#include "path_info.h"
#include "string_formatter.h"
#include "worldfactory.h"

#include <zstd/common/xxhash.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#include "platform_win.h"
#endif

namespace load_cache
{
// read when game data starts loading (perf_switches.cpp)
bool verification_stamp_enabled = std::getenv( "CATA_NO_VERIFY_STAMP" ) == nullptr;
bool blueprint_cache_enabled = std::getenv( "CATA_NO_BLUEPRINT_CACHE" ) == nullptr;
bool stamp_error_replay_enabled = std::getenv( "CATA_NO_STAMP_ERROR_REPLAY" ) == nullptr;
bool load_error_popups_once = std::getenv( "CATA_NO_LOAD_ERRORS_ONCE" ) == nullptr;

namespace
{

// Bump when the key's inputs or the file formats change.
constexpr const char *format_version = "load_cache v1";
// Number of key directories kept (different mod lists, versions, ...).
constexpr size_t max_kept_keys = 8;


struct state_t {
    std::vector<std::pair<std::string, cata_path>> data_paths;
    std::optional<std::string> key;
    bool verification_stamp_disabled = false;
    bool stamp_used = false;
    bool census_loaded = false;
    std::map<std::string, ter_furn_census> census;
    bool census_dirty = false;
};

state_t &state()
{
    static state_t s;
    return s;
}

std::string hex64( uint64_t v )
{
    return string_format( "%016llx", static_cast<unsigned long long>( v ) );
}

std::optional<std::filesystem::path> executable_path()
{
#if defined(__linux__)
    std::error_code ec;
    std::filesystem::path p = std::filesystem::read_symlink( "/proc/self/exe", ec );
    if( ec ) {
        return std::nullopt;
    }
    return p;
#elif defined(__APPLE__)
    uint32_t size = 0;
    _NSGetExecutablePath( nullptr, &size );
    std::string buf( size, '\0' );
    if( _NSGetExecutablePath( buf.data(), &size ) != 0 ) {
        return std::nullopt;
    }
    buf.resize( std::char_traits<char>::length( buf.c_str() ) );
    return std::filesystem::path( buf );
#elif defined(_WIN32)
    std::wstring buf( 32768, L'\0' );
    const DWORD len = GetModuleFileNameW( nullptr, buf.data(), static_cast<DWORD>( buf.size() ) );
    if( len == 0 || len >= buf.size() ) {
        return std::nullopt;
    }
    buf.resize( len );
    return std::filesystem::path( buf );
#else
    return std::nullopt;
#endif
}

// Size and modification time of a file, or nullopt.
std::optional<std::string> size_and_mtime( const std::filesystem::path &p )
{
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size( p, ec );
    if( ec ) {
        return std::nullopt;
    }
    const auto mtime = std::filesystem::last_write_time( p, ec );
    if( ec ) {
        return std::nullopt;
    }
    return string_format( "%llu:%lld", static_cast<unsigned long long>( size ),
                          static_cast<long long>( mtime.time_since_epoch().count() ) );
}

// Every regular file under @p root (or @p root itself), sorted by path.
std::vector<std::filesystem::path> files_under( const std::filesystem::path &root, bool &ok )
{
    std::vector<std::filesystem::path> files;
    std::error_code ec;
    if( std::filesystem::is_regular_file( root, ec ) ) {
        files.push_back( root );
        return files;
    }
    if( !std::filesystem::is_directory( root, ec ) ) {
        return files;
    }
    std::filesystem::recursive_directory_iterator it( root,
            std::filesystem::directory_options::follow_directory_symlink, ec );
    if( ec ) {
        ok = false;
        return files;
    }
    for( ; it != std::filesystem::recursive_directory_iterator(); it.increment( ec ) ) {
        if( ec ) {
            ok = false;
            return files;
        }
        if( it->is_regular_file( ec ) ) {
            files.push_back( it->path() );
        }
    }
    std::sort( files.begin(), files.end() );
    return files;
}

// Contents of every file under @p root: path relative to root, size, content hash.
bool describe_tree_contents( const std::filesystem::path &root, std::string &out )
{
    std::error_code ec;
    if( !std::filesystem::exists( root, ec ) && !ec ) {
        // Nothing is loaded from a path that doesn't exist, whatever it is called
        // (e.g. a world's own mods folder, whose path contains the world name).
        out += "absent\n";
        return true;
    }
    bool ok = true;
    out += "tree " + root.generic_string() + "\n";
    for( const std::filesystem::path &f : files_under( root, ok ) ) {
        std::optional<std::string> content = read_whole_file( f );
        if( !content ) {
            return false;
        }
        out += f.lexically_relative( root ).generic_string() + " " +
               std::to_string( content->size() ) + " " +
               hex64( XXH64( content->data(), content->size(), 0 ) ) + "\n";
    }
    return ok;
}

// Size and modification time of every file under @p root (for large trees that
// only matter indirectly, e.g. translations).
bool describe_tree_metadata( const std::filesystem::path &root, std::string &out )
{
    bool ok = true;
    out += "meta " + root.generic_string() + "\n";
    for( const std::filesystem::path &f : files_under( root, ok ) ) {
        std::optional<std::string> sm = size_and_mtime( f );
        if( !sm ) {
            return false;
        }
        out += f.lexically_relative( root ).generic_string() + " " + *sm + "\n";
    }
    return ok;
}

void describe_options( const options_manager::options_container &opts, const char *label,
                       std::string &out )
{
    std::vector<std::pair<std::string, std::string>> sorted;
    sorted.reserve( opts.size() );
    for( const auto &o : opts ) {
        sorted.emplace_back( o.first, o.second.getValue( true ) );
    }
    std::sort( sorted.begin(), sorted.end() );
    out += label;
    out += "\n";
    for( const auto &o : sorted ) {
        out += o.first + "=" + o.second + "\n";
    }
}

std::optional<std::string> compute_key()
{
    const std::optional<std::filesystem::path> exe = executable_path();
    if( !exe ) {
        return std::nullopt;
    }
    const std::optional<std::string> exe_id = size_and_mtime( *exe );
    if( !exe_id ) {
        return std::nullopt;
    }
    std::string desc;
    desc += format_version;
    desc += "\nversion ";
    desc += getVersionString();
    desc += "\nexe " + exe->generic_string() + " " + *exe_id;
    desc += string_format( "\ntest_mode %d", test_mode ? 1 : 0 );
    desc += "\nbase " + PATH_INFO::base_path().generic_u8string();
    desc += "\ndata " + PATH_INFO::datadir();
    desc += "\nuser " + PATH_INFO::user_dir();
    desc += "\nconfig " + PATH_INFO::config_dir();
    desc += "\n";

    if( world_generator && world_generator->active_world ) {
        const WORLD &w = *world_generator->active_world;
        desc += "mods";
        for( const mod_id &m : w.active_mod_order ) {
            desc += " " + m.str();
        }
        desc += "\n";
        describe_options( w.WORLD_OPTIONS, "world options", desc );
    } else {
        desc += "no world\n";
    }
    describe_options( get_options().get_raw_options(), "options", desc );

    for( const auto &[src, path] : state().data_paths ) {
        desc += "src " + src + "\n";
        if( !describe_tree_contents( path.get_unrelative_path(), desc ) ) {
            return std::nullopt;
        }
    }
    // Static data read before any world is loaded.
    for( const char *sub : {
             "core", "raw"
         } ) {
        if( !describe_tree_contents( PATH_INFO::datadir_path().get_unrelative_path() / sub, desc ) ) {
            return std::nullopt;
        }
    }
    if( !describe_tree_metadata( PATH_INFO::langdir_path().get_unrelative_path(), desc ) ) {
        return std::nullopt;
    }
    return hex64( XXH64( desc.data(), desc.size(), 0x10adcac4eULL ) ) +
           hex64( XXH64( desc.data(), desc.size(), 0x5eed2 ) );
}

cata_path key_dir( const std::string &key )
{
    return PATH_INFO::config_dir_path() / "load_cache" / key;
}

// Keep the most recently used key directories only.
void prune_old_keys()
{
    const std::filesystem::path root = ( PATH_INFO::config_dir_path() /
                                         "load_cache" ).get_unrelative_path();
    std::error_code ec;
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> dirs;
    for( const auto &e : std::filesystem::directory_iterator( root, ec ) ) {
        if( e.is_directory( ec ) ) {
            dirs.emplace_back( e.last_write_time( ec ), e.path() );
        }
    }
    if( dirs.size() <= max_kept_keys ) {
        return;
    }
    std::sort( dirs.begin(), dirs.end() );
    for( size_t i = 0; i + max_kept_keys < dirs.size(); ++i ) {
        std::filesystem::remove_all( dirs[i].second, ec );
    }
}

bool write_key_file( const std::string &key, const std::string &name,
                     const std::function<void( JsonOut & )> &writer )
{
    const cata_path dir = key_dir( key );
    if( !assure_dir_exist( dir ) ) {
        return false;
    }
    const bool ok = write_to_file( dir / name, [&]( std::ostream & fout ) {
        JsonOut jsout( fout );
        writer( jsout );
    }, nullptr );
    // Mark the key as recently used.
    std::error_code ec;
    std::filesystem::last_write_time( dir.get_unrelative_path(),
                                      std::filesystem::file_time_type::clock::now(), ec );
    prune_old_keys();
    return ok;
}

void load_census()
{
    state_t &s = state();
    if( s.census_loaded ) {
        return;
    }
    s.census_loaded = true;
    s.census = read_census_file();
}

} // namespace

void note_data_path( const std::string &src, const cata_path &path )
{
    state().data_paths.emplace_back( src, path );
}

void reset()
{
    state_t &s = state();
    s.data_paths.clear();
    s.key.reset();
    s.stamp_used = false;
    s.census_loaded = false;
    s.census.clear();
    s.census_dirty = false;
}

void disable_verification_stamp()
{
    state().verification_stamp_disabled = true;
}

void begin_finalize()
{
    state_t &s = state();
    s.key.reset();
    s.stamp_used = false;
    s.census_loaded = false;
    s.census.clear();
    s.census_dirty = false;
    if( verification_stamp_enabled || blueprint_cache_enabled ) {
        s.key = compute_key();
        DebugLog( D_INFO, D_MAIN ) << "load_cache: key " << s.key.value_or( "(none)" );
    }
}

void end_finalize()
{
    state_t &s = state();
    // Entries are stored only for computations that reported no error (recipe.cpp),
    // so errors elsewhere in the load don't stop the file being written.
    if( s.key && s.census_dirty &&
        ( stamp_error_replay_enabled || !debug_has_error_been_observed() ) ) {
        write_key_file( *s.key, "blueprint_census.json", [&]( JsonOut & jsout ) {
            jsout.start_object();
            jsout.member( "key", *s.key );
            jsout.member( "entries" );
            jsout.start_array();
            for( const auto &[k, census] : s.census ) {
                jsout.start_object();
                jsout.member( "k", k );
                jsout.member( "ter" );
                jsout.start_array();
                for( const auto &[t, n] : census.first ) {
                    jsout.start_array();
                    jsout.write( t.id().str() );
                    jsout.write( n );
                    jsout.end_array();
                }
                jsout.end_array();
                jsout.member( "furn" );
                jsout.start_array();
                for( const auto &[f, n] : census.second ) {
                    jsout.start_array();
                    jsout.write( f.id().str() );
                    jsout.write( n );
                    jsout.end_array();
                }
                jsout.end_array();
                jsout.end_object();
            }
            jsout.end_array();
            jsout.end_object();
        } );
    }
    s.census_dirty = false;
}

bool stamp_used_this_load()
{
    return state().stamp_used;
}

std::optional<std::string> executable_path_for_testing()
{
    const std::optional<std::filesystem::path> p = executable_path();
    if( !p ) {
        return std::nullopt;
    }
    return p->string();
}

std::optional<std::string> compute_key_now()
{
    return compute_key();
}

std::optional<std::string> predict_key_for_active_world()
{
    if( !world_generator || !world_generator->active_world ) {
        return std::nullopt;
    }
    // The paths game::load_core_data() and game::load_world_modfiles() note, in order.
    // The mod list as load_world_modfiles() makes it: no duplicates, a core mod first
    // if there is none (it changes the world's list in place; this copy does not).
    std::vector<mod_id> mods;
    std::set<mod_id> found;
    for( const mod_id &m : world_generator->active_world->active_mod_order ) {
        if( found.insert( m ).second ) {
            mods.push_back( m );
        }
    }
    if( std::none_of( mods.begin(), mods.end(), []( const mod_id & m ) {
    return m.is_valid() && m->core;
} ) ) {
        // load_world_modfiles() would add the default core mod: let a load decide.
        return std::nullopt;
    }
    std::vector<std::pair<std::string, cata_path>> paths;
    paths.emplace_back( "core", PATH_INFO::jsondir() );
    for( const mod_id &m : mods ) {
        if( m.is_valid() ) {
            paths.emplace_back( m.str(), m->path );
        }
    }
    for( const mod_id &m : mods ) {
        if( m.is_valid() ) {
            paths.emplace_back( m.str(), m->path / "mod_interactions" );
        }
    }
    paths.emplace_back( "custom", PATH_INFO::world_base_save_path() / "mods" );
    paths.emplace_back( "custom", PATH_INFO::world_base_save_path() / "mods" / "mod_interactions" );
    state_t &s = state();
    std::swap( paths, s.data_paths );
    std::optional<std::string> key = compute_key();
    std::swap( paths, s.data_paths );
    return key;
}

void pop_data_path_for_testing()
{
    if( !state().data_paths.empty() ) {
        state().data_paths.pop_back();
    }
}

std::optional<std::string> current_key()
{
    return state().key;
}

bool verification_stamp_matches( std::vector<std::string> &runtime_itypes,
                                 std::vector<debug_error_record::debugmsg_entry> &errors,
                                 int64_t &item_uids_used )
{
    state_t &s = state();
    if( !verification_stamp_enabled || s.verification_stamp_disabled || !s.key ||
        input_recorder::enabled() ) {
        return false;
    }
    bool matched = false;
    int64_t uids = -1;
    std::vector<std::string> ids;
    std::vector<debug_error_record::debugmsg_entry> msgs;
    bool clean = true;
    try {
        read_from_file_optional_json( key_dir( *s.key ) / "verified.json", [&]( const JsonValue & jv ) {
            JsonObject jo = jv.get_object();
            if( jo.get_string( "key" ) != *s.key ) {
                return;
            }
            for( const std::string id : jo.get_array( "runtime_itypes" ) ) {
                ids.push_back( id );
            }
            // Absent in older stamps: a load skipping verification with those
            // would give items other uids than a verified load, so they are not used.
            if( !jo.has_int( "item_uids_used" ) ) {
                jo.allow_omitted_members();
                return;
            }
            uids = jo.get_int64( "item_uids_used" );
            // Absent in stamps written before errors were recorded: those were
            // written only after loads without errors.
            clean = jo.get_bool( "clean_load", true );
            if( jo.has_array( "errors" ) ) {
                for( JsonObject e : jo.get_array( "errors" ) ) {
                    msgs.push_back( { e.get_string( "file" ), e.get_string( "line" ),
                                      e.get_string( "func" ), e.get_string( "text" )
                                    } );
                }
            }
            matched = true;
        } );
    } catch( const std::exception &e ) {
        DebugLog( D_INFO, D_MAIN ) << "load_cache: ignoring unreadable stamp: " << e.what();
        return false;
    }
    if( matched && !stamp_error_replay_enabled && !clean ) {
        // The old rule: a stamp only from a load without any error.
        DebugLog( D_INFO, D_MAIN ) << "load_cache: stamp from a load with errors, error replay is off";
        return false;
    }
    if( matched ) {
        runtime_itypes = std::move( ids );
        errors = std::move( msgs );
        item_uids_used = uids;
        s.stamp_used = true;
    }
    return matched;
}

void record_verification( const std::vector<std::string> &runtime_itypes,
                          const debug_error_record::recorder &errors, int64_t item_uids_used )
{
    const state_t &s = state();
    if( !verification_stamp_enabled || s.verification_stamp_disabled || !s.key ) {
        return;
    }
    if( stamp_error_replay_enabled ? errors.unreplayable : debug_has_error_been_observed() ) {
        return;
    }
    write_key_file( *s.key, "verified.json", [&]( JsonOut & jsout ) {
        jsout.start_object();
        jsout.member( "key", *s.key );
        jsout.member( "runtime_itypes", runtime_itypes );
        jsout.member( "item_uids_used", item_uids_used );
        // Whether the load reported no error at all (before and during verification):
        // only such stamps are used with CATA_NO_STAMP_ERROR_REPLAY=1.
        jsout.member( "clean_load", !debug_has_error_been_observed() );
        jsout.member( "errors" );
        jsout.start_array();
        for( const debug_error_record::debugmsg_entry &e : errors.debugmsgs ) {
            jsout.start_object();
            jsout.member( "file", e.filename );
            jsout.member( "line", e.line );
            jsout.member( "func", e.funcname );
            jsout.member( "text", e.text );
            jsout.end_object();
        }
        jsout.end_array();
        jsout.end_object();
    } );
}

bool load_error_popups_due( const std::optional<std::string> &key )
{
    return !load_error_popups_once || !key || !load_error_popups_shown( *key );
}

bool load_error_popups_shown( const std::string &key )
{
    return file_exist( key_dir( key ) / "errors_shown.json" );
}

void note_load_error_popups_shown( const std::string &key )
{
    write_key_file( key, "errors_shown.json", [&]( JsonOut & jsout ) {
        jsout.start_object();
        jsout.member( "key", key );
        jsout.end_object();
    } );
}

void finish_load_error_popups( debug_error_record::deferred_prompts &prompts,
                               const std::optional<std::string> &key )
{
    prompts.stop();
    if( prompts.empty() ) {
        return;
    }
    if( !load_error_popups_due( key ) ) {
        DebugLog( D_INFO, D_MAIN ) << "Load errors: " << prompts.size() <<
                                   " pop-up(s) not shown, shown before for the same data (in this log above; CATA_NO_LOAD_ERRORS_ONCE shows them every time)";
        prompts.drop();
        return;
    }
    prompts.show();
    if( key ) {
        note_load_error_popups_shown( *key );
    }
}

std::string census_key( const update_mapgen_id &id, const mapgen_arguments &args )
{
    std::vector<std::pair<std::string, std::string>> sorted;
    for( const auto &[name, value] : args.map ) {
        sorted.emplace_back( name, io::enum_to_string( value.type() ) + ":" + value.get_string() );
    }
    std::sort( sorted.begin(), sorted.end() );
    // The scratch map's mapgendata records the current turn; include it.
    std::string k = id.str() + "@" + std::to_string( to_turns<int64_t>( calendar::turn -
                    calendar::turn_zero ) );
    for( const auto &[name, value] : sorted ) {
        k += "|" + name + "=" + value;
    }
    return k;
}

std::optional<ter_furn_census> find_census( const update_mapgen_id &id,
        const mapgen_arguments &args )
{
    if( !blueprint_cache_enabled || !state().key ) {
        return std::nullopt;
    }
    load_census();
    const auto it = state().census.find( census_key( id, args ) );
    if( it == state().census.end() ) {
        return std::nullopt;
    }
    return it->second;
}

void store_census( const update_mapgen_id &id, const mapgen_arguments &args,
                   const ter_furn_census &census )
{
    state_t &s = state();
    if( !blueprint_cache_enabled || !s.key ) {
        return;
    }
    load_census();
    s.census[census_key( id, args )] = census;
    s.census_dirty = true;
}

std::map<std::string, ter_furn_census> read_census_file()
{
    std::map<std::string, ter_furn_census> result;
    const state_t &s = state();
    if( !s.key ) {
        return result;
    }
    try {
        read_from_file_optional_json( key_dir( *s.key ) / "blueprint_census.json",
        [&]( const JsonValue & jv ) {
            JsonObject jo = jv.get_object();
            if( jo.get_string( "key" ) != *s.key ) {
                return;
            }
            std::map<std::string, ter_furn_census> read;
            for( JsonObject entry : jo.get_array( "entries" ) ) {
                ter_furn_census census;
                for( JsonArray pair : entry.get_array( "ter" ) ) {
                    const ter_str_id t( pair.get_string( 0 ) );
                    if( !t.is_valid() ) {
                        return;
                    }
                    census.first[t.id()] = pair.get_int( 1 );
                }
                for( JsonArray pair : entry.get_array( "furn" ) ) {
                    const furn_str_id f( pair.get_string( 0 ) );
                    if( !f.is_valid() ) {
                        return;
                    }
                    census.second[f.id()] = pair.get_int( 1 );
                }
                read[entry.get_string( "k" )] = census;
            }
            result = std::move( read );
        } );
    } catch( const std::exception &e ) {
        DebugLog( D_INFO, D_MAIN ) << "load_cache: ignoring unreadable blueprint cache: " << e.what();
        result.clear();
    }
    return result;
}

void forget_loaded_census()
{
    state_t &s = state();
    s.census_loaded = false;
    s.census.clear();
    s.census_dirty = false;
}

} // namespace load_cache
