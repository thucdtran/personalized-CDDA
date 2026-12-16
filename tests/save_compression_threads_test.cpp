#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "cata_path.h"
#include "coordinates.h"
#include "filesystem.h"
#include "item.h"
#include "map.h"
#include "map_helpers.h"
#include "mapbuffer.h"
#include "mmap_file.h"
#include "path_info.h"
#include "point.h"
#include "save_accel.h"
#include "rng.h"
#include "type_id.h"
#include "worldfactory.h"
#include "zzip.h"

// mapbuffer::save compresses quads on several threads and writes them afterwards in
// order. These tests check that what ends up on disk is byte for byte what the original
// one-quad-at-a-time path (CATA_SAVE_THREADS=1) writes.

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const itype_id itype_tshirt( "tshirt" );

namespace
{

std::string sample_text( int seed, size_t len )
{
    std::string s;
    s.reserve( len );
    unsigned int x = seed * 2654435761U + 1;
    while( s.size() < len ) {
        x = x * 1103515245U + 12345U;
        if( x % 7 == 0 ) {
            s += "{\"typeid\":\"rock\",\"charges\":1},";
        } else {
            s += static_cast<char>( 'a' + ( x >> 16 ) % 26 );
        }
    }
    return s;
}

// What a reader of a zzip can see: the header frame, every live entry's bytes at its
// offset, and the footer. The gap between the last entry and the footer is never read;
// zstd may leave scratch bytes there when it compresses in place (the one-thread path)
// that a copy of the finished frame does not, so it is left out.
std::string zzip_live_bytes( const std::filesystem::path &file )
{
    std::optional<zzip> z = zzip::load( file );
    REQUIRE( z );
    std::vector<zzip::entry_layout> layout = z->get_layout();
    std::sort( layout.begin(), layout.end(), []( const zzip::entry_layout & a,
    const zzip::entry_layout & b ) {
        return a.offset < b.offset;
    } );
    z.reset();
    std::shared_ptr<const mmap_file> f = mmap_file::map_file( file );
    const char *base = static_cast<const char *>( f->base() );
    const size_t len = f->len();
    // header: skippable frame (magic, size) holding the footer length and checksum
    constexpr size_t header_len = 8 + 16;
    REQUIRE( len >= header_len );
    uint64_t footer_len = 0;
    memcpy( &footer_len, base + 8, sizeof( footer_len ) );
    REQUIRE( footer_len <= len );
    std::string out = "size=" + std::to_string( len ) + ";";
    out.append( base, header_len );
    for( const zzip::entry_layout &e : layout ) {
        REQUIRE( e.offset + e.len <= len - footer_len );
        out += ";" + e.path.generic_string() + "@" + std::to_string( e.offset ) + ":";
        out.append( base + e.offset, e.len );
    }
    out += ";footer:";
    out.append( base + len - footer_len, footer_len );
    return out;
}

std::map<std::string, std::string> read_tree( const std::filesystem::path &root )
{
    std::map<std::string, std::string> files;
    for( const auto &entry : std::filesystem::recursive_directory_iterator( root ) ) {
        if( !entry.is_regular_file() ) {
            continue;
        }
        std::string bytes;
        if( entry.path().extension() == ".zzip" ) {
            bytes = zzip_live_bytes( entry.path() );
        } else {
            std::shared_ptr<const mmap_file> f = mmap_file::map_file( entry.path() );
            if( f->len() > 0 ) {
                bytes.assign( static_cast<const char *>( f->base() ), f->len() );
            }
        }
        files.emplace( std::filesystem::relative( entry.path(), root ).generic_string(),
                       std::move( bytes ) );
    }
    return files;
}

void replace_tree( const std::filesystem::path &dest, const std::filesystem::path &src )
{
    std::filesystem::remove_all( dest );
    std::filesystem::copy( src, dest, std::filesystem::copy_options::recursive );
}

// Also turns off the save_accel.h path (which has its own parallel compression and
// its own test, save_accel_test.cpp) so MAPBUFFER.save runs the batching path here.
struct scoped_save_threads {
    bool old_skip = save_accel::skip_unchanged();
    bool old_parallel = save_accel::parallel_compress();
    explicit scoped_save_threads( const char *n ) {
        save_accel::set_skip_unchanged( false );
        save_accel::set_parallel_compress( false );
        // NOLINTNEXTLINE(cata-tests-must-restore-global-state)
        setenv( "CATA_SAVE_THREADS", n, 1 );
    }
    ~scoped_save_threads() {
        unsetenv( "CATA_SAVE_THREADS" );
        save_accel::set_skip_unchanged( old_skip );
        save_accel::set_parallel_compress( old_parallel );
    }
};

} // namespace

TEST_CASE( "zzip_precompressed_add_matches_add_file", "[zzip][save]" )
{
    const std::filesystem::path dict =
        ( PATH_INFO::compression_folder_path() / "maps.dict" ).get_unrelative_path();
    REQUIRE( std::filesystem::exists( dict ) );

    for( const bool with_dictionary : { true, false } ) {
        CAPTURE( with_dictionary );
        const std::filesystem::path d = with_dictionary ? dict : std::filesystem::path();
        // Real files, as saves use: in-memory zzips leave their padding uninitialised.
        const std::filesystem::path dir =
            ( PATH_INFO::current_dimension_save_path() / "zzip_precompressed_test" ).get_unrelative_path();
        std::filesystem::remove_all( dir );
        std::filesystem::create_directories( dir );
        const std::filesystem::path path_a = dir / "a.zzip";
        const std::filesystem::path path_b = dir / "b.zzip";
        std::optional<zzip> a = zzip::load( path_a, d );
        std::optional<zzip> b = zzip::load( path_b, d );
        REQUIRE( a );
        REQUIRE( b );
        zzip_compressor compressor( d );

        // Empty, tiny, compressible, larger than zstd's block size, and rewrites of
        // names already in the archive (append + footer update).
        const std::vector<std::pair<std::string, std::string>> files = {
            { "empty.map", "" },
            { "tiny.map", "x" },
            { "a.map", sample_text( 1, 3000 ) },
            { "b.map", sample_text( 2, 300000 ) },
            { "a.map", sample_text( 3, 5000 ) },
            { "c.map", sample_text( 4, 70000 ) },
            { "b.map", "" },
        };
        for( const auto &[name, content] : files ) {
            CAPTURE( name, content.size() );
            REQUIRE( a->add_file( std::filesystem::u8path( name ), content ) );
            std::optional<std::string> compressed = compressor.compress( content );
            REQUIRE( compressed );
            REQUIRE( b->add_compressed_file( std::filesystem::u8path( name ), *compressed,
                                             content.size() ) );
            const std::string bytes_a = read_tree( dir ).at( "a.zzip" );
            const std::string bytes_b = read_tree( dir ).at( "b.zzip" );
            size_t first_diff = 0;
            while( first_diff < std::min( bytes_a.size(), bytes_b.size() ) &&
                   bytes_a[first_diff] == bytes_b[first_diff] ) {
                ++first_diff;
            }
            CAPTURE( bytes_a.size(), bytes_b.size(), first_diff );
            CHECK( bytes_a == bytes_b );
        }
        for( const auto &[name, content] : files ) {
            CHECK( b->get_file( std::filesystem::u8path( name ) ) ==
                   a->get_file( std::filesystem::u8path( name ) ) );
        }
        a.reset();
        b.reset();
        std::filesystem::remove_all( dir );
    }
}

TEST_CASE( "threaded_map_save_writes_identical_files", "[save][mapbuffer]" )
{
    REQUIRE( world_generator->active_world->has_compression_enabled() );
    clear_map_without_vision();
    map &here = get_map();
    // Varied content over many quads, so batches fill and compression has work to do.
    const std::vector<itype_id> kinds = { itype_rock, itype_2x4, itype_jeans, itype_tshirt };
    int n = 0;
    for( int x = 2; x < MAPSIZE_X - 2; x += 3 ) {
        for( int y = 2; y < MAPSIZE_Y - 2; y += 3 ) {
            for( int k = 0; k <= ( x + y ) % 5; ++k ) {
                here.add_item( tripoint_bub_ms( x, y, 0 ), item( kinds[n++ % kinds.size()],
                               calendar::turn ) );
            }
        }
    }

    const std::filesystem::path maps_dir =
        ( PATH_INFO::current_dimension_save_path() / "maps" ).get_unrelative_path();
    const std::filesystem::path scratch = maps_dir.parent_path() / "maps.threads_test";
    std::filesystem::remove_all( scratch );

    // Warm-up save: drops submaps outside the reality bubble, so the two saves
    // below start from the same mapbuffer.
    {
        scoped_save_threads one( "1" );
        MAPBUFFER.save();
    }
    std::filesystem::create_directories( scratch );
    std::filesystem::copy( maps_dir, scratch / "before", std::filesystem::copy_options::recursive );
    const std::map<std::string, std::string> before = read_tree( maps_dir );

    std::map<std::string, std::string> serial;
    {
        scoped_save_threads one( "1" );
        MAPBUFFER.save();
        serial = read_tree( maps_dir );
    }
    replace_tree( maps_dir, scratch / "before" );
    std::map<std::string, std::string> threaded;
    {
        scoped_save_threads four( "4" );
        MAPBUFFER.save();
        threaded = read_tree( maps_dir );
    }
    std::filesystem::remove_all( scratch );

    // The save really wrote something, into several archives.
    CHECK( serial != before );
    CHECK( serial.size() > 1 );
    REQUIRE( serial.size() == threaded.size() );
    for( const auto &[name, bytes] : serial ) {
        CAPTURE( name );
        const auto it = threaded.find( name );
        REQUIRE( it != threaded.end() );
        size_t first_diff = 0;
        while( first_diff < std::min( bytes.size(), it->second.size() ) &&
               bytes[first_diff] == it->second[first_diff] ) {
            ++first_diff;
        }
        CAPTURE( bytes.size(), it->second.size(), first_diff );
        CHECK( it->second.size() == bytes.size() );
        CHECK( it->second == bytes );
    }
}
