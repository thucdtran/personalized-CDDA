// Equivalence tests for the save speed-ups in save_accel.h (personal fork).
//
// - Parallel compression must write byte-identical files: zzip::add_file with
//   a frame from compress_detached (any thread) == add_file compressing itself,
//   and a whole game save with it on == the reference save, byte for byte.
// - Skipping unchanged overmaps / submap quads must leave every stored file
//   with exactly the content the reference save writes (zzip containers may
//   differ only in not having appended a duplicate copy).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cata_catch.h"
#include "calendar.h"
#include "cata_path.h"
#include "coordinates.h"
#include "filesystem.h"
#include "avatar.h"
#include "game.h"
#include "item.h"
#include "json.h"
#include "map.h"
#include "map_helpers.h"
#include "mapbuffer.h"
#include "map_helpers_tests.h"
#include "mmap_file.h"
#include "path_info.h"
#include "player_helpers.h"
#include "pocket_type.h"
#include "point.h"
#include "rng.h"
#include "save_accel.h"
#include "type_id.h"
#include "worldfactory.h"
#include "zzip.h"

static const itype_id itype_2x4( "2x4" );
static const itype_id itype_backpack( "backpack" );
static const itype_id itype_can_beans( "can_beans" );
static const itype_id itype_jeans( "jeans" );
static const itype_id itype_rock( "rock" );
static const mtype_id mon_zombie( "mon_zombie" );

namespace
{

std::string mem_bytes( const std::shared_ptr<mmap_file> &f )
{
    return std::string( static_cast<const char *>( f->base() ), f->len() );
}

// A zzip is read only through: the footer-length frame at the start, the
// footer at the end (located by that frame), and each live entry at the offset
// the footer gives. When zstd compresses in place it may leave scratch bytes in
// the unused slack after the last entry; nothing ever reads them. This returns
// the file with every byte outside those regions zeroed, so two zzips compare
// equal exactly when everything a reader can see is identical.
std::string zzip_visible_bytes( const std::string &bytes, const std::vector<zzip::entry_layout> &layout )
{
    constexpr size_t frame = 24; // skippable frame header (8) + footer len (8) + checksum (8)
    REQUIRE( bytes.size() >= frame );
    uint64_t footer_len = 0;
    for( int i = 7; i >= 0; --i ) {
        footer_len = ( footer_len << 8 ) | static_cast<unsigned char>( bytes[8 + i] );
    }
    REQUIRE( footer_len <= bytes.size() );
    std::string out( bytes.size(), '\0' );
    auto keep = [&]( size_t from, size_t len ) {
        REQUIRE( from + len <= bytes.size() );
        std::copy( bytes.begin() + from, bytes.begin() + from + len, out.begin() + from );
    };
    keep( 0, frame );
    keep( bytes.size() - footer_len, footer_len );
    for( const zzip::entry_layout &e : layout ) {
        keep( e.offset, e.len );
    }
    return out;
}

std::string layout_string( std::vector<zzip::entry_layout> layout )
{
    std::sort( layout.begin(), layout.end(), []( const zzip::entry_layout & a,
    const zzip::entry_layout & b ) {
        return a.offset < b.offset;
    } );
    std::string s;
    for( const zzip::entry_layout &e : layout ) {
        s += e.path.generic_u8string() + "@" + std::to_string( e.offset ) + "+" + std::to_string(
                 e.len ) + " ";
    }
    return s;
}

// Offset of the first differing byte, or -1 when identical (keeps failure
// output readable: these are binary).
long first_difference( const std::string &a, const std::string &b )
{
    const size_t n = std::min( a.size(), b.size() );
    for( size_t i = 0; i < n; ++i ) {
        if( a[i] != b[i] ) {
            return static_cast<long>( i );
        }
    }
    return a.size() == b.size() ? -1 : static_cast<long>( n );
}

// Text that looks a bit like a submap quad, deterministic.
std::string sample_text( int n, int seed )
{
    std::string s = "[{\"version\":37,\"coordinates\":[" + std::to_string( seed ) + ",0,0],\"items\":[";
    for( int i = 0; i < n; ++i ) {
        s += "{\"typeid\":\"" + std::string( i % 3 ? "rock" : "2x4" ) + "\",\"bday\":" +
             std::to_string( ( i * 7919 + seed ) % 100000 ) + "},";
    }
    s += "{}]}]";
    return s;
}

std::filesystem::path dict_path( const char *name )
{
    return ( PATH_INFO::world_base_save_path() / name ).get_unrelative_path();
}

// Both off is the original code.
struct save_switches {
    bool old_skip = save_accel::skip_unchanged();
    bool old_parallel = save_accel::parallel_compress();
    save_switches( bool skip, bool parallel ) {
        save_accel::set_skip_unchanged( skip );
        save_accel::set_parallel_compress( parallel );
    }
    ~save_switches() {
        save_accel::set_skip_unchanged( old_skip );
        save_accel::set_parallel_compress( old_parallel );
    }
};

// Files this optimisation writes: submap quads, overmap terrain, overmap views.
bool in_scope( const std::filesystem::path &rel )
{
    const std::string s = rel.generic_u8string();
    return s.rfind( "maps/", 0 ) == 0 || s.find( "/maps/" ) != std::string::npos ||
           s.rfind( "overmaps/", 0 ) == 0 || s.find( "/overmaps/" ) != std::string::npos ||
           rel.filename().generic_u8string().find( ".seen." ) != std::string::npos ||
           rel.filename().generic_u8string().rfind( "o.", 0 ) == 0;
}

std::filesystem::path world_dir()
{
    return PATH_INFO::world_base_save_path().get_unrelative_path();
}

std::map<std::string, std::string> read_scope( const std::filesystem::path &root )
{
    std::map<std::string, std::string> out;
    for( const auto &e : std::filesystem::recursive_directory_iterator( root ) ) {
        if( !e.is_regular_file() ) {
            continue;
        }
        const std::filesystem::path rel = std::filesystem::relative( e.path(), root );
        if( !in_scope( rel ) || rel.extension() == ".tmp" ) {
            continue;
        }
        std::ifstream f( e.path(), std::ios::binary );
        out[rel.generic_u8string()] = std::string( std::istreambuf_iterator<char>( f ), {} );
    }
    return out;
}

std::filesystem::path dict_for( const std::string &rel )
{
    return dict_path( rel.find( "overmaps/" ) != std::string::npos ? "overmaps.dict" : "maps.dict" );
}

// read_scope with zzips reduced to what a reader can see (zzip_visible_bytes).
std::map<std::string, std::string> visible_scope( const std::filesystem::path &root )
{
    std::map<std::string, std::string> out = read_scope( root );
    for( auto &f : out ) {
        const std::filesystem::path rel = std::filesystem::u8path( f.first );
        if( rel.extension() == ".zzip" ) {
            std::optional<zzip> z = zzip::load( root / rel, dict_for( f.first ) );
            REQUIRE( z );
            f.second = layout_string( z->get_layout() ) + "|" + zzip_visible_bytes( f.second,
                       z->get_layout() );
        }
    }
    return out;
}

// What a zzip holds: entry name -> decompressed content.
std::map<std::string, std::string> zzip_contents( const std::filesystem::path &file,
        const std::filesystem::path &dict )
{
    std::map<std::string, std::string> out;
    std::optional<zzip> z = zzip::load( file, dict );
    REQUIRE( z );
    for( const std::filesystem::path &p : z->get_entries() ) {
        std::vector<std::byte> b = z->get_file( p );
        out[p.generic_u8string()] = std::string( reinterpret_cast<const char *>( b.data() ), b.size() );
    }
    return out;
}

// Logical content of every in-scope file: zzips expanded, plain files as is.
std::map<std::string, std::string> logical_scope( const std::filesystem::path &root )
{
    std::map<std::string, std::string> out;
    for( const auto &f : read_scope( root ) ) {
        const std::filesystem::path rel = std::filesystem::u8path( f.first );
        if( rel.extension() == ".zzip" ) {
            for( const auto &entry : zzip_contents( root / rel, dict_for( f.first ) ) ) {
                out[f.first + ":" + entry.first] = entry.second;
            }
        } else {
            out[f.first] = f.second;
        }
    }
    return out;
}

void snapshot( const std::filesystem::path &to )
{
    std::filesystem::remove_all( to );
    std::filesystem::create_directories( to.parent_path() );
    std::filesystem::copy( world_dir(), to, std::filesystem::copy_options::recursive );
}

void restore( const std::filesystem::path &from )
{
    std::filesystem::remove_all( world_dir() );
    std::filesystem::copy( from, world_dir(), std::filesystem::copy_options::recursive );
}

void compare_maps( const std::map<std::string, std::string> &a,
                   const std::map<std::string, std::string> &b )
{
    std::vector<std::string> ka;
    std::vector<std::string> kb;
    for( const auto &e : a ) {
        ka.push_back( e.first );
    }
    for( const auto &e : b ) {
        kb.push_back( e.first );
    }
    REQUIRE( ka == kb );
    int different = 0;
    for( const auto &e : a ) {
        if( e.second != b.at( e.first ) ) {
            ++different;
            CAPTURE( e.first );
            CHECK( e.second.size() == b.at( e.first ).size() );
        }
    }
    CHECK( different == 0 );
}

} // namespace

TEST_CASE( "save_accel_detached_compression_is_byte_identical", "[save][zzip]" )
{
    // With the maps dictionary and with none.
    const std::filesystem::path maps_dict = std::filesystem::u8path( "data/raw/compression/maps.dict" );
    REQUIRE( std::filesystem::exists( maps_dict ) );
    const std::filesystem::path dict = GENERATE_COPY( maps_dict, std::filesystem::path() );
    CAPTURE( dict.generic_u8string() );
    std::vector<std::string> texts;
    for( int i = 0; i < 24; ++i ) {
        texts.push_back( sample_text( i * i * 17, i ) );
    }
    texts.emplace_back();
    texts.push_back( std::string( 300000, 'x' ) );

    // Compress on worker threads, like the save does.
    std::vector<std::optional<std::string>> frames( texts.size() );
    std::vector<uint64_t> checksums( texts.size() );
    {
        save_switches sw( false, true );
        save_accel::parallel_for( texts.size(), [&]( size_t i ) {
            frames[i] = zzip::compress_detached( texts[i], dict, checksums[i] );
        } );
    }

    std::shared_ptr<mmap_file> ref_file = mmap_file::map_writeable_memory( 0 );
    std::shared_ptr<mmap_file> new_file = mmap_file::map_writeable_memory( 0 );
    std::optional<zzip> ref = zzip::load( ref_file, dict );
    std::optional<zzip> acc = zzip::load( new_file, dict );
    REQUIRE( ref );
    REQUIRE( acc );
    for( size_t i = 0; i < texts.size(); ++i ) {
        REQUIRE( frames[i] );
        // Same name twice in a row too: appending over an existing entry.
        const std::filesystem::path name = std::filesystem::u8path( "q" + std::to_string( i % 20 ) );
        CHECK( ref->add_file( name, texts[i] ) );
        CHECK( acc->add_file( name, texts[i], *frames[i], checksums[i] ) );
        CAPTURE( i, texts[i].size(), frames[i]->size(), ref_file->len(), new_file->len() );
        CHECK( layout_string( ref->get_layout() ) == layout_string( acc->get_layout() ) );
        CHECK( first_difference( zzip_visible_bytes( mem_bytes( ref_file ), ref->get_layout() ),
                                 zzip_visible_bytes( mem_bytes( new_file ), acc->get_layout() ) ) == -1 );
    }
    CHECK( ref_file->len() == new_file->len() );
    // After compaction there is no slack left: the files are byte-identical outright.
    std::shared_ptr<mmap_file> ref_compact = mmap_file::map_writeable_memory( 0 );
    std::shared_ptr<mmap_file> new_compact = mmap_file::map_writeable_memory( 0 );
    REQUIRE( ref->compact_to( ref_compact ) );
    REQUIRE( acc->compact_to( new_compact ) );
    CHECK( ref_compact->len() == new_compact->len() );
    CHECK( first_difference( mem_bytes( ref_compact ), mem_bytes( new_compact ) ) == -1 );
}

// One game save, reference vs accelerated, compared file by file.
static void check_game_save_matches_reference()
{
    clear_avatar();
    clear_map_without_vision();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    // Stuff in a few submaps so quads are not uniform.
    for( int i = 0; i < 600; ++i ) {
        const tripoint_bub_ms p = c + tripoint( ( i % 30 ) - 15, ( i / 30 ) % 20 - 10, 0 );
        here.add_item( p, item( i % 3 == 0 ? itype_2x4 : i % 3 == 1 ? itype_rock : itype_jeans ) );
    }
    const std::filesystem::path scratch = std::filesystem::u8path( PATH_INFO::user_dir() ) /
                                          "save_accel_scratch";
    const std::filesystem::path s0 = scratch / "s0";
    const std::filesystem::path s1 = scratch / "s1";

    {
        // Settle: evict out-of-bubble submaps, create every file once.
        save_switches sw( false, false );
        REQUIRE( g->save() );
    }
    snapshot( s0 );

    std::map<std::string, std::string> reference;
    {
        save_switches sw( false, false );
        REQUIRE( g->save() );
        reference = visible_scope( world_dir() );
    }
    REQUIRE( !reference.empty() );

    // Any number of compressing threads: the same files.
    for( int threads : { 1, 2, 4 } ) {
        restore( s0 );
        CAPTURE( threads );
        INFO( "parallel compression only: every file identical (zzips: all readable bytes)" );
        save_switches sw( false, true );
        save_accel::set_threads( threads );
        const bool saved = g->save();
        save_accel::set_threads( 0 );
        REQUIRE( saved );
        compare_maps( visible_scope( world_dir() ), reference );
    }
    const std::map<std::string, std::string> reference_logical = logical_scope( world_dir() );

    {
        INFO( "skip unchanged on top: same content, unchanged files not rewritten" );
        save_switches sw( true, true );
        save_accel::reset_counters();
        REQUIRE( g->save() );
        CHECK( save_accel::quad_counters().skipped > 0 );
        CHECK( save_accel::overmap_counters().skipped > 0 );
        compare_maps( logical_scope( world_dir() ), reference_logical );
    }

    // Change one tile, then: accelerated save from S1 vs reference save from S1.
    here.add_item( c + tripoint( 3, 3, 0 ), item( itype_rock ) );
    snapshot( s1 );
    std::map<std::string, std::string> accelerated;
    {
        save_switches sw( true, true );
        save_accel::reset_counters();
        REQUIRE( g->save() );
        CHECK( save_accel::quad_counters().skipped > 0 );
        CHECK( save_accel::quad_counters().written > 0 );
        accelerated = logical_scope( world_dir() );
    }
    restore( s1 );
    {
        save_switches sw( false, false );
        REQUIRE( g->save() );
        compare_maps( accelerated, logical_scope( world_dir() ) );
    }
    std::filesystem::remove_all( scratch );
}

TEST_CASE( "save_accel_game_save_matches_reference", "[save]" )
{
    REQUIRE( world_generator->active_world->has_compression_enabled() );
    check_game_save_matches_reference();
}

// Worlds with compression off: plain files, nothing to compress, skipping only.
TEST_CASE( "save_accel_game_save_matches_reference_uncompressed", "[save]" )
{
    REQUIRE( world_generator->active_world->set_compression_enabled( false ) );
    REQUIRE( !world_generator->active_world->has_compression_enabled() );
    check_game_save_matches_reference();
    REQUIRE( world_generator->active_world->set_compression_enabled( true ) );
    REQUIRE( world_generator->active_world->has_compression_enabled() );
}

// JsonOut::write( std::string_view ) now writes unescaped runs in one call.
// The per-character version it replaced, verbatim, as the reference:
static void reference_write_string( std::ostream &stream, std::string_view val )
{
    stream.put( '"' );
    for( const char &i : val ) {
        unsigned char ch = i;
        if( ch == '"' ) {
            stream.write( "\\\"", 2 );
        } else if( ch == '\\' ) {
            stream.write( "\\\\", 2 );
        } else if( ch == '/' ) {
            // don't technically need to escape this
            stream.put( '/' );
        } else if( ch == '\b' ) {
            stream.write( "\\b", 2 );
        } else if( ch == '\f' ) {
            stream.write( "\\f", 2 );
        } else if( ch == '\n' ) {
            stream.write( "\\n", 2 );
        } else if( ch == '\r' ) {
            stream.write( "\\r", 2 );
        } else if( ch == '\t' ) {
            stream.write( "\\t", 2 );
        } else if( ch < 0x20 ) {
            // convert to "\uxxxx" unicode escape
            stream.write( "\\u00", 4 );
            stream.put( ( ch < 0x10 ) ? '0' : '1' );
            char remainder = ch & 0x0F;
            if( remainder < 0x0A ) {
                stream.put( '0' + remainder );
            } else {
                stream.put( 'A' + ( remainder - 0x0A ) );
            }
        } else {
            stream.put( ch );
        }
    }
    stream.put( '"' );
}

TEST_CASE( "save_accel_json_string_escaping_matches_reference", "[save][json]" )
{
    std::vector<std::string> inputs = { "", "a", "plain text", "\"", "\\", "/", "a/b\\c\"d",
                                        "\xe6\xb5\x8b\xe8\xaf\x95 utf-8", "tab\tnew\nline\r", std::string( 1, '\0' ),
                                        std::string( "x\0y", 3 )
                                      };
    // every byte alone, at the start, middle and end of a run
    for( int b = 0; b < 256; ++b ) {
        const std::string c( 1, static_cast<char>( b ) );
        inputs.push_back( c );
        inputs.push_back( c + "abc" );
        inputs.push_back( "abc" + c + "def" );
        inputs.push_back( "abc" + c );
        inputs.push_back( c + c );
    }
    // pseudo-random strings biased towards characters that need escaping
    uint32_t state = 12345;
    for( int n = 0; n < 2000; ++n ) {
        std::string s;
        const int len = n % 97;
        for( int i = 0; i < len; ++i ) {
            state = state * 1664525u + 1013904223u;
            const uint32_t r = state >> 24;
            s.push_back( static_cast<char>( r % 4 == 0 ? r % 40 : r ) );
        }
        inputs.push_back( s );
    }
    for( const std::string &in : inputs ) {
        std::ostringstream ref;
        ref.imbue( std::locale::classic() );
        reference_write_string( ref, in );
        std::ostringstream out;
        JsonOut jsout( out );
        jsout.write( std::string_view( in ) );
        CAPTURE( in );
        CHECK( out.str() == ref.str() );
    }
    // and inside a structure, where separators come into play
    std::ostringstream ref;
    ref << "[";
    std::ostringstream out;
    {
        JsonOut jsout( out );
        jsout.start_array();
        for( size_t i = 0; i < inputs.size(); ++i ) {
            if( i ) {
                ref << ",";
            }
            reference_write_string( ref, inputs[i] );
            jsout.write( std::string_view( inputs[i] ) );
        }
        jsout.end_array();
    }
    ref << "]";
    CHECK( out.str() == ref.str() );
}

// Item JSON as the save writes it (via io::JsonObjectOutputArchive), for a
// fixed set of items, with the per-run "uid" removed.
static std::string item_json_sample()
{
    // Item creation draws random numbers (snippets etc.): fix them.
    rng_set_engine_seed( 4242 );
    const time_point t = calendar::turn_zero + 3_days + 5_hours;
    calendar::turn = t;
    std::vector<item> items;
    items.emplace_back( itype_rock, t );
    items.emplace_back( itype_2x4, t );
    items.emplace_back( itype_can_beans, t );
    item jeans( itype_jeans, t );
    REQUIRE( jeans.put_in( item( itype_rock, t ), pocket_type::CONTAINER ).success() );
    items.push_back( jeans );
    item pack( itype_backpack, t );
    REQUIRE( pack.put_in( jeans, pocket_type::CONTAINER ).success() );
    REQUIRE( pack.put_in( item( itype_can_beans, t ), pocket_type::CONTAINER ).success() );
    items.push_back( pack );
    items.push_back( item::make_corpse( mon_zombie, t ) );
    item odd( itype_rock, t );
    odd.set_var( "note \"quoted\"", "a/b\\c" );
    odd.set_damage( 1000 );
    odd.active = true;
    items.push_back( odd );
    std::ostringstream os;
    {
        JsonOut jsout( os );
        jsout.start_array();
        for( const item &it : items ) {
            jsout.write( it );
        }
        jsout.end_array();
    }
    return std::regex_replace( os.str(), std::regex( "\"uid\":[0-9]+," ), "" );
}

// io::JsonObjectOutputArchive takes member names as string_view now (it took
// const std::string &, building a string per member per item). The expected
// text below was produced by the build before that change.
// 01-01: upstream #89995 stores a corpse's reanimation window as item vars
// ("maximium" is upstream's spelling); added to the corpse below.
TEST_CASE( "save_accel_item_json_matches_previous_build", "[save][json]" )
{
    const std::string got = item_json_sample();
    if( std::getenv( "CATA_SAVE_PRINT_GOLDEN" ) ) {
        printf( "GOLDEN_BEGIN%sGOLDEN_END\n", got.c_str() );
    }
    const std::string expected =
        R"golden([{"typeid":"rock","charges":1,"bday":277200,"template_traits":[],"ethereal":false},{"typei)golden"
        R"golden(d":"2x4","bday":277200,"template_traits":[],"ethereal":false},{"typeid":"can_beans","bday")golden"
        R"golden(:277200,"active":true,"last_temp_check":277200,"template_traits":[],"ethereal":false},{"ty)golden"
        R"golden(peid":"jeans","snip_id":"jeans3","bday":277200,"template_traits":[],"ethereal":false,"cont)golden"
        R"golden(ents":{"contents":[{"pocket_type":0,"contents":[{"typeid":"rock","charges":1,"bday":277200)golden"
        R"golden(,"template_traits":[],"ethereal":false}],"_sealed":false,"no_rigid":[]},{"pocket_type":0,")golden"
        R"golden(contents":[],"_sealed":false,"no_rigid":[]},{"pocket_type":0,"contents":[],"_sealed":false)golden"
        R"golden(,"no_rigid":[]},{"pocket_type":0,"contents":[],"_sealed":false,"no_rigid":[]},{"pocket_typ)golden"
        R"golden(e":8,"contents":[],"_sealed":false,"no_rigid":[]}],"additional_pockets":[]}},{"typeid":"ba)golden"
        R"golden(ckpack","bday":277200,"template_traits":[],"ethereal":false,"contents":{"contents":[{"pock)golden"
        R"golden(et_type":0,"contents":[{"typeid":"can_beans","bday":277200,"active":true,"last_temp_check")golden"
        R"golden(:277200,"template_traits":[],"ethereal":false},{"typeid":"jeans","snip_id":"jeans3","bday")golden"
        R"golden(:277200,"template_traits":[],"ethereal":false,"contents":{"contents":[{"pocket_type":0,"co)golden"
        R"golden(ntents":[{"typeid":"rock","charges":1,"bday":277200,"template_traits":[],"ethereal":false})golden"
        R"golden(],"_sealed":false,"no_rigid":[]},{"pocket_type":0,"contents":[],"_sealed":false,"no_rigid")golden"
        R"golden(:[]},{"pocket_type":0,"contents":[],"_sealed":false,"no_rigid":[]},{"pocket_type":0,"conte)golden"
        R"golden(nts":[],"_sealed":false,"no_rigid":[]},{"pocket_type":8,"contents":[],"_sealed":false,"no_)golden"
        R"golden(rigid":[]}],"additional_pockets":[]}}],"_sealed":false,"no_rigid":[]},{"pocket_type":0,"co)golden"
        R"golden(ntents":[],"_sealed":false,"no_rigid":[]},{"pocket_type":0,"contents":[],"_sealed":false,")golden"
        R"golden(no_rigid":[]},{"pocket_type":0,"contents":[],"_sealed":false,"no_rigid":[]},{"pocket_type")golden"
        R"golden(:8,"contents":[],"_sealed":false,"no_rigid":[]}],"additional_pockets":[]}},{"typeid":"corp)golden"
        R"golden(se","bday":277200,"item_vars":{"maximium_reanimation_hours":48.000000,"minimum_reanim)golden"
        R"golden(ation_hours":7.000000,"upgrade_time":-1.000000},"active":true,"last_temp_check":2)golden"
        R"golden(77200,"template_traits":[],"ethereal":false,"corpse":"mon_zombie"},{"typeid":"rock","charg)golden"
        R"golden(es":1,"bday":277200,"item_vars":{"note \"quoted\"":{"str":"a/b\\c"}},"active":true,"templa)golden"
        R"golden(te_traits":[],"ethereal":false}])golden";
    // Which description snippet an item rolls depends on the random stream,
    // which the determinism changes moved; the format is what is compared here.
    const auto without_snippets = []( const std::string & s ) {
        return std::regex_replace( s, std::regex( "\"snip_id\":\"[^\"]*\"" ), "\"snip_id\":\"\"" );
    };
    CHECK( without_snippets( got ) == without_snippets( expected ) );
}

// The skip-unchanged cache holds one entry per quad file this session wrote or
// read, and drops it when the quad leaves memory (saved from outside the
// reality bubble, or delete_after_save). Going somewhere and saving must not
// leave entries behind for quads that are no longer loaded.
TEST_CASE( "save_accel_cache_dropped_for_evicted_quads", "[save]" )
{
    clear_avatar();
    clear_map_without_vision();
    map &here = get_map();
    const tripoint_bub_ms c = get_avatar().pos_bub();
    for( int i = 0; i < 50; ++i ) {
        here.add_item( c + tripoint( i % 10, i / 10, 0 ), item( itype_rock ) );
    }
    REQUIRE( g->save() );
    REQUIRE( g->save() );
    const size_t settled = MAPBUFFER.save_cache_size();
    CHECK( settled > 0 );
    // Load far-away submaps (as NPCs, vehicles or camps do), then save:
    // they are written and evicted.
    {
        tinymap far;
        far.load( project_to<coords::omt>( get_avatar().pos_abs() ) + tripoint( 40, 40, 0 ), false );
    }
    save_accel::reset_counters();
    REQUIRE( g->save() );
    CHECK( save_accel::quad_counters().written > 0 );
    CHECK( MAPBUFFER.save_cache_size() == settled );
}
