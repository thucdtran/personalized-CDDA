#include "mapbuffer.h"

#include <chrono>
#include <cstdio>
#include <deque>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <functional>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cache_verify.h"
#include "cata_path.h"
#include "cata_utility.h"
#include "debug.h"
#include "filesystem.h"
#include "flexbuffer_json.h"
#include "game.h"
#include "input.h"
#include "json.h"
#include "json_loader.h"
#include "map.h"
#include "output.h"
#include "overmapbuffer.h"
#include "path_info.h"
#include "point.h"
#include "popup.h"
#include "save_accel.h"
#include "save_e.h"
#include "std_hash_fs_path.h"
#include "string_formatter.h"
#include "submap.h"
#include "translations.h"
#include "type_id.h"
#include "ui_manager.h"
#include "worldfactory.h"
#include "zzip.h"

#define dbg(x) DebugLog((x),D_MAP) << __FILE__ << ":" << __LINE__ << ": "

static std::string quad_file_name( const tripoint_abs_omt &om_addr )
{
    return string_format( "%d.%d.%d.map", om_addr.x(), om_addr.y(), om_addr.z() );
}

static cata_path find_dirname( const tripoint_abs_omt &om_addr )
{
    const tripoint_abs_seg segment_addr = project_to<coords::seg>( om_addr );
    std::string segment = string_format( "%d.%d.%d",
                                         segment_addr.x(),
                                         segment_addr.y(), segment_addr.z() );
    return PATH_INFO::current_dimension_save_path() / "maps" / segment;
}

mapbuffer MAPBUFFER;

mapbuffer::mapbuffer() = default;
mapbuffer::~mapbuffer() = default;

void mapbuffer::clear()
{
    submaps.clear();
    quad_hashes.clear();
    forget_disk_index();
}

// --- Known-missing cache (save_e.h, tools/perf/SAVE_E.md) ------------------------------------

void mapbuffer::forget_disk_index()
{
    disk_index.missing.clear();
    disk_index.regions.clear();
    disk_index.world = nullptr;
    disk_index.world_name.clear();
    disk_index.dimension.clear();
}

void mapbuffer::check_disk_index_context()
{
    // Where quads are read from (PATH_INFO::current_dimension_save_path(): the
    // world's folder and the dimension) and how: the answers hold only for these.
    const WORLD *world = world_generator->active_world;
    const bool compressed = world->has_compression_enabled();
    const dimension_id &dimension = g->get_dimension_prefix();
    if( world != disk_index.world || compressed != disk_index.compressed ||
        dimension.str() != disk_index.dimension || world->world_name != disk_index.world_name ) {
        disk_index.missing.clear();
        disk_index.regions.clear();
        disk_index.world = world;
        disk_index.world_name = world->world_name;
        disk_index.dimension = dimension.str();
        disk_index.compressed = compressed;
    }
}

bool mapbuffer::quad_on_disk_slow( const tripoint_abs_omt &om_addr )
{
    const cata_path dirname = find_dirname( om_addr );
    const std::string file_name = quad_file_name( om_addr );
    if( world_generator->active_world->has_compression_enabled() ) {
        cata_path zzip_name = dirname;
        zzip_name += zzip_suffix;
        if( !file_exist( zzip_name ) ) {
            return false;
        }
        std::optional<zzip> z = zzip::load( zzip_name.get_unrelative_path(),
                                            ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
        return z && z->has_file( std::filesystem::u8path( file_name ) );
    }
    return file_exist( dirname / file_name );
}

bool mapbuffer::known_not_on_disk( const tripoint_abs_omt &om_addr )
{
    if( !save_e::missing_cache_enabled() ) {
        return false;
    }
    save_e::missing_stats().asked++;
    check_disk_index_context();
    bool missing = disk_index.missing.count( om_addr ) != 0;
    if( !missing ) {
        const auto it = disk_index.regions.find( project_to<coords::seg>( om_addr ) );
        if( it != disk_index.regions.end() ) {
            missing = !it->second || it->second->count( om_addr ) == 0;
        }
    }
    if( !missing ) {
        return false;
    }
    if( cache_verify::on() ) {
        bool on_disk = false;
        cache_verify::check( [&]() {
            cache_verify::checked();
            on_disk = quad_on_disk_slow( om_addr );
            if( on_disk ) {
                cache_verify::mismatch( "known-missing submaps", "quad",
                                        string_format( "%s: cache says not on disk, the disk has it; read from disk",
                                                om_addr.to_string() ) );
            }
        } );
        if( on_disk ) {
            forget_on_disk( om_addr );
            return false;
        }
    }
    save_e::missing_stats().answered_from_cache++;
    return true;
}

void mapbuffer::note_not_on_disk( const tripoint_abs_omt &om_addr )
{
    save_e::missing_stats().found_missing++;
    if( !save_e::missing_cache_enabled() ) {
        return;
    }
    check_disk_index_context();
    disk_index.missing.insert( om_addr );
}

// Quad files are named by quad_file_name(); a name that does not read back to
// the same name is not one a lookup asks for.
static void add_quad_name( std::unordered_set<tripoint_abs_omt> &quads, const std::string &name )
{
    int x = 0;
    int y = 0;
    int z = 0;
    if( std::sscanf( name.c_str(), "%d.%d.%d.map", &x, &y, &z ) == 3 ) {
        const tripoint_abs_omt quad( x, y, z );
        if( quad_file_name( quad ) == name ) {
            quads.insert( quad );
        }
    }
}

void mapbuffer::note_region( const tripoint_abs_omt &om_addr, const zzip *z )
{
    if( !save_e::missing_cache_enabled() ) {
        return;
    }
    check_disk_index_context();
    const tripoint_abs_seg seg = project_to<coords::seg>( om_addr );
    if( disk_index.regions.count( seg ) != 0 ) {
        return;
    }
    std::optional<std::unordered_set<tripoint_abs_omt>> &entries = disk_index.regions[seg];
    if( z != nullptr ) {
        entries.emplace();
        for( const std::filesystem::path &entry : z->get_entries() ) {
            add_quad_name( *entries, entry.generic_u8string() );
        }
    }
    save_e::missing_stats().regions_indexed++;
}

void mapbuffer::note_region_dir( const tripoint_abs_omt &om_addr, const cata_path &dirname )
{
    if( !save_e::missing_cache_enabled() ) {
        return;
    }
    check_disk_index_context();
    const tripoint_abs_seg seg = project_to<coords::seg>( om_addr );
    if( disk_index.regions.count( seg ) != 0 ) {
        return;
    }
    // What the directory holds now: a quad file is in it exactly when
    // file_exist( dirname / quad_file_name() ) would say so.
    std::optional<std::unordered_set<tripoint_abs_omt>> entries;
    std::error_code ec;
    const std::filesystem::path dir = dirname.get_unrelative_path();
    const std::filesystem::file_type type = std::filesystem::status( dir, ec ).type();
    if( type == std::filesystem::file_type::directory ) {
        entries.emplace();
        std::filesystem::directory_iterator it( dir, ec );
        if( ec ) {
            return;
        }
        for( ; it != std::filesystem::directory_iterator(); it.increment( ec ) ) {
            if( ec ) {
                // a listing cut short says nothing: remember nothing
                return;
            }
            add_quad_name( *entries, it->path().filename().generic_u8string() );
        }
    } else if( type != std::filesystem::file_type::not_found ) {
        // there but not a directory, or cannot tell: remember nothing
        return;
    }
    disk_index.regions[seg] = std::move( entries );
    save_e::missing_stats().regions_indexed++;
}

void mapbuffer::forget_on_disk( const tripoint_abs_omt &om_addr )
{
    // Whether or not the cache is on: answers from before a switch-off must
    // not survive a write made while it was off (set_missing_cache also drops all).
    disk_index.missing.erase( om_addr );
    disk_index.regions.erase( project_to<coords::seg>( om_addr ) );
}

void mapbuffer::clear_outside_reality_bubble()
{
    map &here = get_map();
    auto it = submaps.begin();
    while( it != submaps.end() ) {
        if( here.inbounds( it->first ) ) {
            ++it;
        } else {
            it = submaps.erase( it );
        }
    }
}

bool mapbuffer::add_submap( const tripoint_abs_sm &p, std::unique_ptr<submap> &sm )
{
    if( submaps.count( p ) ) {
        return false;
    }

    submaps[p] = std::move( sm );

    return true;
}

bool mapbuffer::add_submap( const tripoint_abs_sm &p, submap *sm )
{
    // FIXME: get rid of this overload and make submap ownership semantics sane.
    std::unique_ptr<submap> temp( sm );
    bool result = add_submap( p, temp );
    if( !result ) {
        // NOLINTNEXTLINE( bugprone-unused-return-value )
        temp.release();
    }
    return result;
}

void mapbuffer::remove_submap( const tripoint_abs_sm &addr )
{
    auto m_target = submaps.find( addr );
    if( m_target == submaps.end() ) {
        debugmsg( "Tried to remove non-existing submap %s", addr.to_string() );
        return;
    }
    submaps.erase( m_target );
}

submap *mapbuffer::lookup_submap( const tripoint_abs_sm &p )
{
    dbg( D_INFO ) << "mapbuffer::lookup_submap( x[" << p.x() << "], y[" << p.y() << "], z["
                  << p.z() << "])";

    const auto iter = submaps.find( p );
    if( iter == submaps.end() ) {
        try {
            return unserialize_submaps( p );
        } catch( const std::exception &err ) {
            debugmsg( "Failed to load submap %s: %s", p.to_string(), err.what() );
        }
        return nullptr;
    }

    return iter->second.get();
}

bool mapbuffer::submap_exists( const tripoint_abs_sm &p )
{
    // Could so with a second check against a std::unordered_set<tripoint_abs_sm> of already checked existing but not loaded submaps before resorting to unserializing?
    const auto iter = submaps.find( p );
    if( iter == submaps.end() ) {
        try {
            return unserialize_submaps( p );
        } catch( const std::exception &err ) {
            debugmsg( "Failed to load submap %s: %s", p.to_string(), err.what() );
        }
        return false;
    }

    return true;
}

bool mapbuffer::submap_exists_approx( const tripoint_abs_sm &p )
{
    const auto iter = submaps.find( p );
    if( iter == submaps.end() ) {
        try {
            const tripoint_abs_omt om_addr = project_to<coords::omt>( p );
            if( known_not_on_disk( om_addr ) ) {
                return false;
            }
            const cata_path dirname = find_dirname( om_addr );
            std::string file_name = quad_file_name( om_addr );

            if( world_generator->active_world->has_compression_enabled() ) {
                cata_path zzip_name = dirname;
                zzip_name += zzip_suffix;
                save_e::missing_stats().stats++;
                if( !file_exist( zzip_name ) ) {
                    note_region( om_addr, nullptr );
                    note_not_on_disk( om_addr );
                    return false;
                }
                save_e::missing_stats().zzip_loads++;
                std::optional<zzip> z = zzip::load( zzip_name.get_unrelative_path(),
                                                    ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
                if( z ) {
                    note_region( om_addr, &*z );
                }
                const bool has = z && z->has_file( std::filesystem::u8path( file_name ) );
                if( z && !has ) {
                    note_not_on_disk( om_addr );
                }
                return has;
            } else {
                save_e::missing_stats().stats++;
                const bool has = file_exist( dirname / file_name );
                if( !has ) {
                    note_region_dir( om_addr, dirname );
                    note_not_on_disk( om_addr );
                }
                return has;
            }
        } catch( const std::exception &err ) {
            debugmsg( "Failed to load submap %s: %s", p.to_string(), err.what() );
        }
        return false;
    }

    return true;
}

void mapbuffer::save( bool delete_after_save )
{
    if( !save_accel::skip_unchanged() && !save_accel::parallel_compress() ) {
        save_reference( delete_after_save );
        return;
    }
    assure_dir_exist( PATH_INFO::current_dimension_save_path() / "maps" );
    int num_saved_submaps = 0;
    int num_total_submaps = submaps.size();

    map &here = get_map();

    static_popup popup;

    // Same walk as save_reference, but save_quad is split: serialise every quad
    // first, compress them in parallel, then do the file operations in order.
    std::set<tripoint_abs_omt> saved_submaps;
    std::list<tripoint_abs_sm> submaps_to_delete;
    static constexpr std::chrono::milliseconds update_interval( 500 );
    std::chrono::steady_clock::time_point last_update = std::chrono::steady_clock::now();
    // Serialised quads waiting to be written, in save order. A deque so that
    // worker threads can fill in an element while more are appended.
    std::deque<quad_job> jobs;
    std::vector<std::string> evicted;
    size_t pending_bytes = 0;
    // Segment zzips opened read-only for the existence checks; all closed
    // again before anything is written.
    std::map<std::string, std::optional<zzip>> zzips;
    const bool compress_ahead = world_generator->active_world->has_compression_enabled() &&
                                save_accel::parallel_compress();
    const std::filesystem::path dict = ( PATH_INFO::world_base_save_path() /
                                         "maps.dict" ).get_unrelative_path();
    // Declared after jobs: destroyed (and drained) before them.
    save_accel::task_pool pool;
    // Write what has been serialised so far, in order.
    auto flush = [&]() {
        pool.wait();
        zzips.clear();
        for( quad_job &job : jobs ) {
            commit_quad( job );
        }
        jobs.clear();
        pending_bytes = 0;
    };
    // Bounds the extra memory held at once (serialised text plus its compressed form).
    static constexpr size_t flush_bytes = 64 * 1024 * 1024;
    {
        for( auto &elem : submaps ) {
            std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
            if( last_update + update_interval < now ) {
                popup.message( _( "Please wait as the map saves [%d/%d]" ),
                               num_saved_submaps, num_total_submaps );
                ui_manager::redraw();
                refresh_display();
                inp_mngr.pump_events();
                last_update = now;
            }
            const tripoint_abs_omt om_addr = project_to<coords::omt>( elem.first );
            if( saved_submaps.count( om_addr ) != 0 ) {
                continue;
            }
            saved_submaps.insert( om_addr );

            const cata_path dirname = find_dirname( om_addr );
            const cata_path quad_path = dirname / quad_file_name( om_addr );

            bool inside_reality_bubble = here.inbounds( om_addr );
            if( delete_after_save || !inside_reality_bubble ) {
                // Leaves memory after this save: forget its hash too (it is
                // recorded again if the quad is read back).
                evicted.push_back( quad_path.generic_u8string() );
            }
            quad_job job = prepare_quad( dirname, quad_path, om_addr, submaps_to_delete,
                                         delete_after_save || !inside_reality_bubble, zzips );
            if( job.write ) {
                pending_bytes += job.content.size();
                jobs.push_back( std::move( job ) );
                if( compress_ahead ) {
                    // Compress on a worker while this thread serialises the next quad.
                    quad_job *j = &jobs.back();
                    pool.submit( [j, &dict]() {
                        j->compressed = zzip::compress_detached( j->content, dict, j->compressed_checksum );
                    } );
                }
                if( pending_bytes >= flush_bytes ) {
                    flush();
                }
            }
            num_saved_submaps += 4;
        }
    }
    flush();
    for( const std::string &key : evicted ) {
        quad_hashes.erase( key );
    }
    for( auto &elem : submaps_to_delete ) {
        remove_submap( elem );
    }
}

mapbuffer::quad_job mapbuffer::prepare_quad(
    const cata_path &dirname, const cata_path &filename, const tripoint_abs_omt &om_addr,
    std::list<tripoint_abs_sm> &submaps_to_delete, bool delete_after_save,
    std::map<std::string, std::optional<zzip>> &zzips )
{
    quad_job job;
    job.om_addr = om_addr;
    job.dirname = dirname;
    job.filename = filename;

    std::vector<point_rel_sm> offsets;
    std::vector<tripoint_abs_sm> submap_addrs;
    offsets.reserve( 4 );
    submap_addrs.reserve( 4 );
    offsets.push_back( point_rel_sm::zero );
    offsets.push_back( point_rel_sm::south );
    offsets.push_back( point_rel_sm::east );
    offsets.push_back( point_rel_sm::south_east );

    bool all_uniform = true;
    bool reverted_to_uniform = false;
    bool file_exists = false;
    // Size of what is stored for this quad now (zzip entry or plain file).
    size_t stored_size = 0;

    const bool compressed = world_generator->active_world->has_compression_enabled();
    const zzip *stored_in = nullptr;
    if( compressed ) {
        cata_path zzip_name = dirname;
        zzip_name += zzip_suffix;
        const std::string key = zzip_name.generic_u8string();
        auto it = zzips.find( key );
        if( it == zzips.end() ) {
            it = zzips.emplace( key, zzip::load( zzip_name.get_unrelative_path(),
                                                 ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() ) ).first;
        }
        std::optional<zzip> &z = it->second;
        if( !z ) {
            throw std::runtime_error( "Failed opening compressed save file " +
                                      zzip_name.generic_u8string() );
        }
        stored_in = &*z;
        file_exists = z->has_file( filename.get_relative_path().filename() );
        if( file_exists ) {
            stored_size = z->get_entry_size( filename.get_relative_path().filename() );
        }
    } else {
        file_exists = std::filesystem::exists( filename.get_unrelative_path() );
        if( file_exists ) {
            std::error_code ec;
            stored_size = std::filesystem::file_size( filename.get_unrelative_path(), ec );
            if( ec ) {
                stored_size = 0;
            }
        }
    }

    for( point_rel_sm &offsets_offset : offsets ) {
        tripoint_abs_sm submap_addr = project_to<coords::sm>( om_addr );
        submap_addr += offsets_offset.raw();
        submap_addrs.push_back( submap_addr );
        submap *sm = submaps[submap_addr].get();
        if( sm != nullptr ) {
            if( !sm->is_uniform() ) {
                all_uniform = false;
            } else if( sm->reverted ) {
                reverted_to_uniform = file_exists;
            }
        }
    }

    if( all_uniform ) {
        if( delete_after_save ) {
            for( auto &submap_addr : submap_addrs ) {
                if( submaps.count( submap_addr ) > 0 && submaps[submap_addr] != nullptr ) {
                    submaps_to_delete.push_back( submap_addr );
                }
            }
        }
        if( !reverted_to_uniform ) {
            return job;
        }
    }

    std::stringstream stringout;
    JsonOut jsout( stringout );
    jsout.start_array();
    for( auto &submap_addr : submap_addrs ) {
        if( submaps.count( submap_addr ) == 0 ) {
            continue;
        }

        submap *sm = submaps[submap_addr].get();

        if( sm == nullptr ) {
            continue;
        }

        jsout.start_object();

        jsout.member( "version", savegame_version );
        jsout.member( "coordinates" );

        jsout.start_array();
        jsout.write( submap_addr.x() );
        jsout.write( submap_addr.y() );
        jsout.write( submap_addr.z() );
        jsout.end_array();

        sm->store( jsout );

        jsout.end_object();

        if( delete_after_save ) {
            submaps_to_delete.push_back( submap_addr );
        }
    }

    jsout.end_array();

    job.content = std::move( stringout ).str();
    job.content_hash = save_accel::content_hash( job.content );
    job.write = true;
    job.delete_file = all_uniform && reverted_to_uniform;

    if( save_accel::skip_unchanged() && !job.delete_file && file_exists && stored_size > 0 ) {
        auto it = quad_hashes.find( filename.generic_u8string() );
        if( it != quad_hashes.end() && it->second.second == stored_size &&
            ( compressed || stored_size == job.content.size() ) &&
            it->second.first == job.content_hash ) {
            // The file already holds exactly these bytes.
            job.write = false;
            save_accel::quad_counters().skipped++;
            if( cache_verify::on() ) {
                cache_verify::check( [&]() {
                    // read back what is stored and compare
                    cache_verify::checked();
                    std::string stored;
                    if( stored_in != nullptr ) {
                        const std::vector<std::byte> bytes = stored_in->get_file(
                                filename.get_relative_path().filename() );
                        stored.assign( reinterpret_cast<const char *>( bytes.data() ), bytes.size() );
                    } else {
                        stored = read_whole_file( filename ).value_or( std::string() );
                    }
                    if( stored != job.content ) {
                        cache_verify::mismatch( "save skip-unchanged hashes", "map quad",
                                                string_format( "%s: hash says unchanged, but the stored %d bytes differ from the %d to save; written anyway",
                                                        filename.generic_u8string(), stored.size(), job.content.size() ) );
                        job.write = true;
                        save_accel::quad_counters().skipped--;
                    }
                } );
            }
        }
    }
    return job;
}

// The tail of save_quad: the same file operations in the same order.
void mapbuffer::commit_quad( quad_job &job )
{
    save_accel::quad_counters().written++;
    forget_on_disk( job.om_addr );
    const std::string key = job.filename.generic_u8string();
    std::optional<zzip> z;
    cata_path zzip_name = job.dirname;
    zzip_name += zzip_suffix;
    if( world_generator->active_world->has_compression_enabled() ) {
        z = zzip::load( zzip_name.get_unrelative_path(),
                        ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
        if( !z ) {
            throw std::runtime_error( "Failed opening compressed save file " +
                                      zzip_name.generic_u8string() );
        }
    }
    const std::filesystem::path entry_name = job.filename.get_relative_path().filename();
    if( z ) {
        if( job.compressed ) {
            z->add_file( entry_name, job.content, *job.compressed, job.compressed_checksum );
        } else {
            z->add_file( entry_name, job.content );
        }
        quad_hashes[key] = { job.content_hash, z->get_entry_size( entry_name ) };
    } else {
        // Don't create the directory if it would be empty
        assure_dir_exist( job.dirname );
        write_to_file( job.filename, [&]( std::ostream & fout ) {
            fout << job.content;
        } );
        quad_hashes[key] = { job.content_hash, job.content.size() };
    }

    if( job.delete_file ) {
        if( z ) {
            z->delete_files( { entry_name } );
        } else {
            std::filesystem::remove( job.filename.get_unrelative_path() );
        }
        quad_hashes.erase( key );
    }
    if( z ) {
        cata_path tmp_path = zzip_name + ".tmp";
        if( z->compact_to( tmp_path.get_unrelative_path(), 2.0 ) ) {
            z.reset();
            rename_file( tmp_path, zzip_name );
        }
    }
}

// The original save: serialise, compress and write one quad at a time.
void mapbuffer::save_reference( bool delete_after_save )
{
    // This path does not track what it writes; forget what we knew.
    quad_hashes.clear();
    assure_dir_exist( PATH_INFO::current_dimension_save_path() / "maps" );
    int num_saved_submaps = 0;
    int num_total_submaps = submaps.size();

    map &here = get_map();

    static_popup popup;

    // A set of already-saved submaps, in global overmap coordinates.
    std::set<tripoint_abs_omt> saved_submaps;
    std::list<tripoint_abs_sm> submaps_to_delete;
    static constexpr std::chrono::milliseconds update_interval( 500 );
    std::chrono::steady_clock::time_point last_update = std::chrono::steady_clock::now();

    for( auto &elem : submaps ) {
        std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
        if( last_update + update_interval < now ) {
            popup.message( _( "Please wait as the map saves [%d/%d]" ),
                           num_saved_submaps, num_total_submaps );
            ui_manager::redraw();
            refresh_display();
            inp_mngr.pump_events();
            last_update = now;
        }
        // Whatever the coordinates of the current submap are,
        // we're saving a 2x2 quad of submaps at a time.
        // Submaps are generated in quads, so we know if we have one member of a quad,
        // we have the rest of it, if that assumption is broken we have REAL problems.
        const tripoint_abs_omt om_addr = project_to<coords::omt>( elem.first );
        if( saved_submaps.count( om_addr ) != 0 ) {
            // Already handled this one.
            continue;
        }
        saved_submaps.insert( om_addr );

        // A segment is a chunk of 32x32 submap quads.
        // We're breaking them into subdirectories so there aren't too many files per directory.
        // Might want to make a set for this one too so it's only checked once per save().
        const cata_path dirname = find_dirname( om_addr );
        const cata_path quad_path = dirname / quad_file_name( om_addr );

        bool inside_reality_bubble = here.inbounds( om_addr );
        // delete_on_save deletes everything, otherwise delete submaps
        // outside the current map.
        save_quad( dirname, quad_path, om_addr, submaps_to_delete,
                   delete_after_save || !inside_reality_bubble );
        num_saved_submaps += 4;
    }
    for( auto &elem : submaps_to_delete ) {
        remove_submap( elem );
    }
}

void mapbuffer::save_quad(
    const cata_path &dirname, const cata_path &filename, const tripoint_abs_omt &om_addr,
    std::list<tripoint_abs_sm> &submaps_to_delete, bool delete_after_save )
{
    std::vector<point_rel_sm> offsets;
    std::vector<tripoint_abs_sm> submap_addrs;
    offsets.reserve( 4 );
    submap_addrs.reserve( 4 );
    offsets.push_back( point_rel_sm::zero );
    offsets.push_back( point_rel_sm::south );
    offsets.push_back( point_rel_sm::east );
    offsets.push_back( point_rel_sm::south_east );

    bool all_uniform = true;
    bool reverted_to_uniform = false;
    bool file_exists = false;

    std::optional<zzip> z;
    cata_path zzip_name = dirname;
    zzip_name += zzip_suffix;
    // The number of uniform submaps is so enormous that the filesystem overhead
    // for this step of just checking if the quad exists approaches 70% of the
    // total cost of saving the mapbuffer, in one test save I had.
    if( world_generator->active_world->has_compression_enabled() ) {
        z = zzip::load( zzip_name.get_unrelative_path(),
                        ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
        if( !z ) {
            throw std::runtime_error( "Failed opening compressed save file " +
                                      zzip_name.generic_u8string() );
        }
        file_exists = z->has_file( filename.get_relative_path().filename() );
    } else {
        file_exists = std::filesystem::exists( filename.get_unrelative_path() );
    }

    for( point_rel_sm &offsets_offset : offsets ) {
        tripoint_abs_sm submap_addr = project_to<coords::sm>( om_addr );
        submap_addr += offsets_offset.raw(); // TODO: Make += etc. available to relative parameters as well.
        submap_addrs.push_back( submap_addr );
        submap *sm = submaps[submap_addr].get();
        if( sm != nullptr ) {
            if( !sm->is_uniform() ) {
                all_uniform = false;
            } else if( sm->reverted ) {
                reverted_to_uniform = file_exists;
            }
        }
    }

    if( all_uniform ) {
        // Nothing to save - this quad will be regenerated faster than it would be re-read
        if( delete_after_save ) {
            for( auto &submap_addr : submap_addrs ) {
                if( submaps.count( submap_addr ) > 0 && submaps[submap_addr] != nullptr ) {
                    submaps_to_delete.push_back( submap_addr );
                }
            }
        }

        // deleting the file might fail on some platforms in some edge cases so force serialize this
        // uniform quad
        if( !reverted_to_uniform ) {
            return;
        }
    }

    std::stringstream stringout;
    JsonOut jsout( stringout );
    jsout.start_array();
    for( auto &submap_addr : submap_addrs ) {
        if( submaps.count( submap_addr ) == 0 ) {
            continue;
        }

        submap *sm = submaps[submap_addr].get();

        if( sm == nullptr ) {
            continue;
        }

        jsout.start_object();

        jsout.member( "version", savegame_version );
        jsout.member( "coordinates" );

        jsout.start_array();
        jsout.write( submap_addr.x() );
        jsout.write( submap_addr.y() );
        jsout.write( submap_addr.z() );
        jsout.end_array();

        sm->store( jsout );

        jsout.end_object();

        if( delete_after_save ) {
            submaps_to_delete.push_back( submap_addr );
        }
    }

    jsout.end_array();

    std::string s = std::move( stringout ).str();

    forget_on_disk( om_addr );
    if( z ) {
        z->add_file( filename.get_relative_path().filename(), s );
    } else {
        // Don't create the directory if it would be empty
        assure_dir_exist( dirname );
        write_to_file( filename, [&]( std::ostream & fout ) {
            fout << s;
        } );
    }

    if( all_uniform && reverted_to_uniform ) {
        if( z ) {
            z->delete_files( { filename.get_relative_path().filename() } );
        } else {
            std::filesystem::remove( filename.get_unrelative_path() );
        }
    }
    if( z ) {
        cata_path tmp_path = zzip_name + ".tmp";
        if( z->compact_to( tmp_path.get_unrelative_path(), 2.0 ) ) {
            z.reset();
            rename_file( tmp_path, zzip_name );
        }
    }
}

// We're reading in way too many entities here to mess around with creating sub-objects and
// seeking around in them, so we're using the json streaming API.
submap *mapbuffer::unserialize_submaps( const tripoint_abs_sm &p )
{
    // Map the tripoint to the submap quad that stores it.
    const tripoint_abs_omt om_addr = project_to<coords::omt>( p );
    if( known_not_on_disk( om_addr ) ) {
        // The disk would say what it said before: no file, nothing read.
        return nullptr;
    }
    const cata_path dirname = find_dirname( om_addr );
    std::string file_name = quad_file_name( om_addr );
    std::filesystem::path file_name_path = std::filesystem::u8path( file_name );
    cata_path quad_path = dirname / file_name;

    bool read = [&] {
        if( world_generator->active_world->has_compression_enabled() )
        {
            cata_path zzip_name = dirname;
            zzip_name += zzip_suffix;
            save_e::missing_stats().stats++;
            if( !file_exist( zzip_name ) ) {
                note_region( om_addr, nullptr );
                note_not_on_disk( om_addr );
                return false;
            }

            save_e::missing_stats().zzip_loads++;
            std::optional<zzip> z = zzip::load( zzip_name.get_unrelative_path(),
                                                ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
            if( !z ) {
                debugmsg( _fmt( "Failed to load submaps from {0}, could not open zzip.", zzip_name ) );
                return false;
            }
            note_region( om_addr, &*z );
            if( !z->has_file( file_name_path ) ) {
                note_not_on_disk( om_addr );
                return false;
            }
            std::vector<std::byte> contents = z->get_file( file_name_path );
            std::string_view string_contents{ reinterpret_cast<char *>( contents.data() ), contents.size() };
            // What the file holds now; lets the next save skip an unchanged rewrite.
            quad_hashes[quad_path.generic_u8string()] = { save_accel::content_hash( string_contents ),
                                                         z->get_entry_size( file_name_path )
                                                       };
            JsonValue jsin = json_loader::from_string( std::string( string_contents ) );
            try {
                deserialize( jsin );
            } catch( std::exception &err ) {
                debugmsg( _( "Failed to read from \"%1$s:%2$s\": %3$s" ), zzip_name.generic_u8string(), file_name,
                          err.what() );
                return false;
            }
            return true;
        } else
        {
            // read_from_file_optional_json, with the existence test split out
            save_e::missing_stats().stats++;
            if( !file_exist( quad_path.get_unrelative_path() ) ) {
                note_region_dir( om_addr, dirname );
                note_not_on_disk( om_addr );
                return false;
            }
            return read_from_file_json( quad_path, [this]( const JsonValue & jsin ) {
                deserialize( jsin );
            } );
        }
    }();

    if( !read ) {
        return nullptr;
    }

    // fill in uniform submaps that were not serialized. Note that failure as a result of it
    // not being uniform is OK and results in any missing uniform submaps being generated.
    oter_id const oid = overmap_buffer.ter( om_addr );
    generate_uniform_omt( project_to<coords::sm>( om_addr ), oid );
    if( submaps.count( p ) == 0 ) {
        debugmsg( "file %s did not contain the expected submap %s for non-uniform terrain %s",
                  quad_path.generic_u8string(), p.to_string(), oid.id().str() );
    }

    return submaps[ p ].get();
}

void mapbuffer::deserialize( const JsonArray &ja )
{
    for( JsonObject submap_json : ja ) {
        std::unique_ptr<submap> sm = std::make_unique<submap>();
        tripoint_abs_sm submap_coordinates;
        int version = 0;
        // We have to read version first because the iteration order of json members is undefined.
        if( submap_json.has_int( "version" ) ) {
            version = submap_json.get_int( "version" );
        }
        for( JsonMember submap_member : submap_json ) {
            std::string submap_member_name = submap_member.name();
            if( submap_member_name == "coordinates" ) {
                JsonArray coords_array = submap_member;
                tripoint_abs_sm loc{ coords_array.next_int(), coords_array.next_int(), coords_array.next_int() };
                submap_coordinates = loc;
            } else {
                sm->load( submap_member, submap_member_name, version );
            }
        }

        if( !add_submap( submap_coordinates, sm ) ) {
            debugmsg( "submap %s was already loaded", submap_coordinates.to_string() );
        }
    }
}
