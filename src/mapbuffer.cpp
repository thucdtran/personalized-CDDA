#include "mapbuffer.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <deque>
#include <cstddef>
#include <cstdlib>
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
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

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
            const cata_path dirname = find_dirname( om_addr );
            std::string file_name = quad_file_name( om_addr );

            if( world_generator->active_world->has_compression_enabled() ) {
                cata_path zzip_name = dirname;
                zzip_name += zzip_suffix;
                if( !file_exist( zzip_name ) ) {
                    return false;
                }
                std::optional<zzip> z = zzip::load( zzip_name.get_unrelative_path(),
                                                    ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
                return z && z->has_file( std::filesystem::u8path( file_name ) );
            } else {
                return file_exist( dirname / file_name );
            }
        } catch( const std::exception &err ) {
            debugmsg( "Failed to load submap %s: %s", p.to_string(), err.what() );
        }
        return false;
    }

    return true;
}

namespace
{

// One quad's save file, serialised but not yet written.
struct pending_quad_write {
    cata_path dirname;
    cata_path filename;
    cata_path zzip_name;
    bool compressed_world = false;
    // all_uniform && reverted_to_uniform: write it, then delete it again
    bool remove_after = false;
    std::string content;
    // content compressed off the main thread, if it was
    std::optional<std::string> compressed;
};

// While mapbuffer::save batches quads, save_quad queues its write here
// instead of writing. Only ever touched by the main thread.
std::vector<pending_quad_write> *pending_quad_writes = nullptr;

cata_path maps_dictionary_path()
{
    return PATH_INFO::world_base_save_path() / "maps.dict";
}

// Threads that compress quads during a save. 1 keeps the original one-at-a-time path.
// CATA_SAVE_THREADS overrides the default (hardware threads, at most 8).
int save_compression_threads()
{
    // NOLINTNEXTLINE(cata-tests-must-restore-global-state)
    if( const char *env = std::getenv( "CATA_SAVE_THREADS" ) ) {
        const int n = std::atoi( env );
        return std::clamp( n, 1, 64 );
    }
    const unsigned int hw = std::thread::hardware_concurrency();
    return std::clamp( static_cast<int>( hw ), 1, 8 );
}

// Compresses every queued quad. Each thread only reads its quads' content and writes
// their compressed member, with its own compressor; nothing else is shared. zstd gives
// the same bytes for the same input and settings, so the result does not depend on
// the number of threads or which thread compressed what.
void compress_pending_quads( std::vector<pending_quad_write> &pending,
                             std::vector<std::unique_ptr<zzip_compressor>> &compressors )
{
    std::atomic<size_t> next{ 0 };
    const auto work = [&pending, &next]( zzip_compressor & compressor ) {
        for( size_t i = next++; i < pending.size(); i = next++ ) {
            pending[i].compressed = compressor.compress( pending[i].content );
        }
    };
    const size_t helpers = std::min( compressors.size(), pending.size() ) - 1;
    std::vector<std::exception_ptr> errors( helpers );
    std::vector<std::thread> threads;
    threads.reserve( helpers );
    for( size_t t = 0; t < helpers; ++t ) {
        threads.emplace_back( [&work, &compressors, &errors, t]() {
            try {
                work( *compressors[t + 1] );
            } catch( ... ) {
                errors[t] = std::current_exception();
            }
        } );
    }
    std::exception_ptr main_error;
    try {
        work( *compressors[0] );
    } catch( ... ) {
        main_error = std::current_exception();
    }
    for( std::thread &th : threads ) {
        th.join();
    }
    if( main_error ) {
        std::rethrow_exception( main_error );
    }
    for( const std::exception_ptr &e : errors ) {
        if( e ) {
            std::rethrow_exception( e );
        }
    }
}

// The write half of mapbuffer::save_quad. `open` is the quad's zzip when the caller
// still has it open; otherwise it is opened here, as save_quad would have.
void write_quad( pending_quad_write &w, std::optional<zzip> *open )
{
    std::optional<zzip> local;
    std::optional<zzip> &z = open != nullptr ? *open : local;
    if( open == nullptr && w.compressed_world ) {
        z = zzip::load( w.zzip_name.get_unrelative_path(),
                        maps_dictionary_path().get_unrelative_path() );
        if( !z ) {
            throw std::runtime_error( "Failed opening compressed save file " +
                                      w.zzip_name.generic_u8string() );
        }
    }

    if( z ) {
        if( w.compressed ) {
            z->add_compressed_file( w.filename.get_relative_path().filename(), *w.compressed,
                                    w.content.size() );
        } else {
            z->add_file( w.filename.get_relative_path().filename(), w.content );
        }
    } else {
        // Don't create the directory if it would be empty
        assure_dir_exist( w.dirname );
        write_to_file( w.filename, [&]( std::ostream & fout ) {
            fout << w.content;
        } );
    }

    if( w.remove_after ) {
        if( z ) {
            z->delete_files( { w.filename.get_relative_path().filename() } );
        } else {
            std::filesystem::remove( w.filename.get_unrelative_path() );
        }
    }
    if( z ) {
        cata_path tmp_path = w.zzip_name + ".tmp";
        if( z->compact_to( tmp_path.get_unrelative_path(), 2.0 ) ) {
            z.reset();
            rename_file( tmp_path, w.zzip_name );
        }
    }
}

// Compresses the queued quads in parallel, then writes them in queue order, so every
// file operation happens in the same order as the one-at-a-time path.
void flush_pending_quads( std::vector<pending_quad_write> &pending,
                          std::vector<std::unique_ptr<zzip_compressor>> &compressors )
{
    if( pending.empty() ) {
        return;
    }
    compress_pending_quads( pending, compressors );
    for( pending_quad_write &w : pending ) {
        write_quad( w, nullptr );
    }
    pending.clear();
}

} // namespace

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
        }
    }
    return job;
}

// The tail of save_quad: the same file operations in the same order.
void mapbuffer::commit_quad( quad_job &job )
{
    save_accel::quad_counters().written++;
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

    // On compressed worlds, quads are serialised in batches; each batch is compressed on
    // several threads and then written in order (see flush_pending_quads). The files
    // written are byte for byte those of the one-at-a-time path (threads = 1).
    const int threads = save_compression_threads();
    const bool batch = threads > 1 && world_generator->active_world->has_compression_enabled();
    static constexpr size_t batch_size = 64;
    std::vector<pending_quad_write> pending;
    std::vector<std::unique_ptr<zzip_compressor>> compressors;
    struct stop_batching {
        ~stop_batching() {
            pending_quad_writes = nullptr;
        }
    } stop_batching_guard;
    if( batch ) {
        for( int t = 0; t < threads; ++t ) {
            compressors.push_back( std::make_unique<zzip_compressor>(
                                       maps_dictionary_path().get_unrelative_path() ) );
        }
        pending.reserve( batch_size );
        pending_quad_writes = &pending;
    }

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
        if( batch && pending.size() >= batch_size ) {
            flush_pending_quads( pending, compressors );
        }
    }
    if( batch ) {
        flush_pending_quads( pending, compressors );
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
                        maps_dictionary_path().get_unrelative_path() );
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

    pending_quad_write w;
    w.dirname = dirname;
    w.filename = filename;
    w.zzip_name = zzip_name;
    w.compressed_world = z.has_value();
    w.remove_after = all_uniform && reverted_to_uniform;
    w.content = std::move( stringout ).str();
    if( pending_quad_writes != nullptr ) {
        // mapbuffer::save compresses and writes it with the rest of its batch
        z.reset();
        pending_quad_writes->push_back( std::move( w ) );
    } else {
        write_quad( w, &z );
    }
}

// We're reading in way too many entities here to mess around with creating sub-objects and
// seeking around in them, so we're using the json streaming API.
submap *mapbuffer::unserialize_submaps( const tripoint_abs_sm &p )
{
    // Map the tripoint to the submap quad that stores it.
    const tripoint_abs_omt om_addr = project_to<coords::omt>( p );
    const cata_path dirname = find_dirname( om_addr );
    std::string file_name = quad_file_name( om_addr );
    std::filesystem::path file_name_path = std::filesystem::u8path( file_name );
    cata_path quad_path = dirname / file_name;

    bool read = [&] {
        if( world_generator->active_world->has_compression_enabled() )
        {
            cata_path zzip_name = dirname;
            zzip_name += zzip_suffix;
            if( !file_exist( zzip_name ) ) {
                return false;
            }

            std::optional<zzip> z = zzip::load( zzip_name.get_unrelative_path(),
                                                ( PATH_INFO::world_base_save_path() / "maps.dict" ).get_unrelative_path() );
            if( !z ) {
                debugmsg( _fmt( "Failed to load submaps from {0}, could not open zzip.", zzip_name ) );
                return false;
            }
            if( !z->has_file( file_name_path ) ) {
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
            return read_from_file_optional_json( quad_path, [this]( const JsonValue & jsin ) {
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
