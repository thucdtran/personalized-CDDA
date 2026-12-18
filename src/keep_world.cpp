#include "keep_world.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include "cache_verify.h"
#include "coordinates.h"
#include "debug.h"
#include "filesystem.h"
#include "game.h"
#include "json.h"
#include "keep_data.h"
#include "mapbuffer.h"
#include "omdata.h"
#include "overmap.h"
#include "overmapbuffer.h"
#include "path_info.h"
#include "string_formatter.h"
#include "submap.h"
#include "type_id.h"
#include "worldfactory.h"
#include "zzip.h"

namespace keep_world
{
bool enabled = std::getenv( "CATA_KEEP_WORLD" ) != nullptr &&
               std::string( std::getenv( "CATA_KEEP_WORLD" ) ) != "0";
bool verify_own = std::getenv( "CATA_KEEP_WORLD_VERIFY" ) != nullptr &&
                  std::string( std::getenv( "CATA_KEEP_WORLD_VERIFY" ) ) != "0";

bool verify()
{
    return verify_own || cache_verify::all;
}

namespace
{
struct held_t {
    bool holding = false;
    bool kept_this_game = false;
    std::string world;
    dimension_id dimension;
    std::string summary;
};

held_t &held()
{
    static held_t h;
    return h;
}

bool active()
{
    return enabled || verify();
}

void clear_buffers()
{
    MAPBUFFER.clear();
    overmap_buffer.clear();
}

bool terrain_on_disk( const point_abs_om &loc )
{
    const std::string name = overmapbuffer::terrain_filename( loc );
    if( world_generator->active_world->has_compression_enabled() ) {
        const cata_path zzip_path = PATH_INFO::current_dimension_save_path() / zzip_overmap_directory /
                                    std::filesystem::u8path( name ) + zzip_suffix;
        if( !file_exist( zzip_path ) ) {
            return false;
        }
        std::optional<zzip> z = zzip::load( zzip_path.get_unrelative_path(),
                                            ( PATH_INFO::world_base_save_path() / "overmaps.dict" ).get_unrelative_path() );
        return z && z->has_file( std::filesystem::u8path( name ) );
    }
    return file_exist( PATH_INFO::current_dimension_save_path() / name );
}

// The serialization's values and keys as a sorted list: some members are unordered
// containers (an overmap's city tiles), written in hash order, so two objects with the
// same contents can serialize in a different order.  Order-insensitive; a value moved
// between members with the same tokens would not show.
std::vector<std::string> json_tokens( const std::string &json )
{
    std::vector<std::string> out;
    std::string cur;
    bool in_string = false;
    for( size_t i = 0; i < json.size(); ++i ) {
        const char c = json[i];
        if( in_string ) {
            cur += c;
            if( c == '\\' && i + 1 < json.size() ) {
                cur += json[++i];
            } else if( c == '"' ) {
                in_string = false;
            }
            continue;
        }
        if( c == '"' ) {
            in_string = true;
            cur += c;
        } else if( c == ',' || c == ':' || c == '[' || c == ']' || c == '{' || c == '}' ||
                   c == '\n' || c == ' ' ) {
            if( !cur.empty() ) {
                out.push_back( cur );
                cur.clear();
            }
            if( c != ',' && c != '\n' && c != ' ' ) {
                out.emplace_back( 1, c );
            }
        } else {
            cur += c;
        }
    }
    if( !cur.empty() ) {
        out.push_back( cur );
    }
    // An item's uid is given anew whenever it is read: drop the values.
    for( size_t i = 0; i + 1 < out.size(); ++i ) {
        if( out[i] == "\"uid\"" && out[i + 1] == ":" && i + 2 < out.size() ) {
            out[i + 2].clear();
        }
    }
    std::sort( out.begin(), out.end() );
    return out;
}

bool same_contents( const std::string &a, const std::string &b )
{
    return a == b || json_tokens( a ) == json_tokens( b );
}

// Where two serializations first differ, with some context from each.
std::string first_difference( const std::string &a, const std::string &b )
{
    size_t i = 0;
    while( i < a.size() && i < b.size() && a[i] == b[i] ) {
        ++i;
    }
    const size_t from = i > 60 ? i - 60 : 0;
    return string_format( "sizes %zu / %zu, first difference at %zu: kept ...%s... file ...%s...",
                          a.size(), b.size(), i, a.substr( from, 160 ), b.substr( from, 160 ) );
}

std::string submap_json( const submap &sm )
{
    std::ostringstream out;
    JsonOut jsout( out );
    sm.store( jsout );
    return out.str();
}

// Verify: read every kept overmap and submap again from disk and compare.
void verify_against_disk()
{
    int overmaps = 0;
    int overmaps_skipped = 0;
    for( overmap *om : overmap_buffer.loaded_overmaps() ) {
        const point_abs_om loc = om->pos();
        if( !terrain_on_disk( loc ) ) {
            ++overmaps_skipped;
            continue;
        }
        // Several MB: not on the stack.
        std::unique_ptr<overmap> fresh = std::make_unique<overmap>( loc );
        fresh->open_existing_for_verify();
        cache_verify::checked();
        ++overmaps;
        const std::string kept = om->terrain_json();
        const std::string read = fresh->terrain_json();
        if( !same_contents( kept, read ) ) {
            cache_verify::mismatch( "keep world", "overmap",
                                    string_format( "overmap %s differs from its file: %s", loc.to_string(),
                                            first_difference( kept, read ) ) );
        }
    }
    int submaps = 0;
    int submaps_skipped = 0;
    {
        mapbuffer fresh_buffer;
        for( auto &[p, sm] : MAPBUFFER ) {
            if( !sm ) {
                continue;
            }
            submap *fresh = nullptr;
            const tripoint_abs_sm at = p;
            capture_debugmsg_during( [&]() {
                fresh = fresh_buffer.lookup_submap( at );
            } );
            if( fresh == nullptr ) {
                // Not on disk (uniform quads are not saved): generated again on use.
                ++submaps_skipped;
                continue;
            }
            cache_verify::checked();
            ++submaps;
            const std::string kept = submap_json( *sm );
            const std::string read = submap_json( *fresh );
            if( !same_contents( kept, read ) ) {
                cache_verify::mismatch( "keep world", "submap",
                                        string_format( "submap %s differs from its file: %s", at.to_string(),
                                                first_difference( kept, read ) ) );
            }
        }
    }
    DebugLog( D_INFO, D_MAIN ) << string_format(
                                   "Keep world: verify compared %d overmaps (%d not on disk) and %d submaps (%d not on disk) with their files",
                                   overmaps, overmaps_skipped, submaps, submaps_skipped );
}
} // namespace

bool keep_at_game_end()
{
    held_t &h = held();
    h.kept_this_game = false;
    if( !active() || g->uquit != QUIT_SAVED || !keep_data::holding() ||
        world_generator->active_world == nullptr ) {
        h.holding = false;
        return false;
    }
    h.holding = true;
    h.world = world_generator->active_world->world_name;
    h.dimension = g->get_dimension_prefix();
    DebugLog( D_INFO, D_MAIN ) << "Keep world: kept " << overmap_buffer.loaded_overmaps().size() <<
                               " overmaps and the loaded submaps of " << h.world;
    return true;
}

void release( const char *why )
{
    held_t &h = held();
    if( !h.holding ) {
        return;
    }
    h.holding = false;
    h.kept_this_game = false;
    clear_buffers();
    DebugLog( D_INFO, D_MAIN ) << "Keep world: released (" << why << ")";
}

bool holding()
{
    return held().holding;
}

void at_setup()
{
    held_t &h = held();
    h.kept_this_game = false;
    h.summary.clear();
    if( !h.holding ) {
        return;
    }
    const char *why = nullptr;
    if( !active() ) {
        why = "switched off";
    } else if( keep_data::last_setup() != "kept" ) {
        why = "the game data was loaded again";
    } else if( world_generator->active_world == nullptr ||
               world_generator->active_world->world_name != h.world ) {
        why = "another world";
    }
    if( why != nullptr ) {
        release( why );
        return;
    }
    const auto start = std::chrono::steady_clock::now();
    // Basecamps hold their companions and NPCs their faction and missions: pointers
    // into the last game's faction and mission lists, which setup() has cleared.
    // A submap with a camp: keep nothing.  An overmap with NPCs or camps: read it
    // again from disk (the load makes them anew).
    for( auto &[p, sm] : MAPBUFFER ) {
        if( sm && sm->camp ) {
            release( "a kept submap has a basecamp" );
            return;
        }
    }
    size_t dropped = 0;
    for( overmap *om : overmap_buffer.loaded_overmaps() ) {
        if( !om->get_npcs().empty() || !om->get_camps().empty() ) {
            overmap_buffer.drop_overmap( om->pos() );
            ++dropped;
        }
    }
    if( verify() ) {
        verify_against_disk();
    }
    // As after clearing: the load reads the global state from the dimension data.
    overmap_buffer.global_state.clear();
    for( overmap *om : overmap_buffer.loaded_overmaps() ) {
        om->reload_view();
    }
    h.holding = false;
    h.kept_this_game = true;
    h.summary = string_format( "%zu overmaps (%zu with NPCs or camps read again)",
                               overmap_buffer.loaded_overmaps().size(), dropped );
    DebugLog( D_INFO, D_MAIN ) << "Keep world: using the kept " << h.summary << " of " << h.world <<
                               " (" << std::chrono::duration_cast<std::chrono::milliseconds>(
                                   std::chrono::steady_clock::now() - start ).count() << " ms)";
}

void after_character_loaded()
{
    held_t &h = held();
    if( !h.kept_this_game ) {
        return;
    }
    if( g->get_dimension_prefix() != h.dimension ) {
        // Another dimension's maps: drop the kept ones, keep the global state the
        // character's load just read.
        const overmap_global_state state = overmap_buffer.global_state;
        clear_buffers();
        overmap_buffer.global_state = state;
        h.kept_this_game = false;
        DebugLog( D_INFO, D_MAIN ) << "Keep world: released (the character is in another dimension)";
        return;
    }
    for( overmap *om : overmap_buffer.loaded_overmaps() ) {
        om->reload_view();
    }
}

bool kept_this_game()
{
    return held().kept_this_game;
}

std::string last_summary()
{
    return held().summary;
}

} // namespace keep_world
