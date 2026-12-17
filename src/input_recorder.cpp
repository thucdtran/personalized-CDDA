#include "input_recorder.h"

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "cata_path.h"
#include "coordinates.h"
#include "debug.h"
#include "filesystem.h"
#include "get_version.h"
#include "input.h"
#include "path_info.h"
#include "perf_hooks.h"
#include "rng.h"
#include "string_formatter.h"
#include "worldfactory.h"

namespace input_recorder
{
namespace
{

enum class mode_t { off, record, replay };

mode_t mode = mode_t::off;
// Recording/replay of events only starts once a save begins loading.
bool active = false;

// Recording state.
std::filesystem::path bundle_dir;
std::ofstream log_out;
int next_index = 0;

// Replay state.
struct recorded_event {
    int turn = 0;
    tripoint_abs_ms pos;
    input_event ev;
};
std::vector<recorded_event> events;
size_t replay_pos = 0;
unsigned int replay_seed = 0;
int desyncs = 0;
int profile_from = -1;
bool exit_at_end = false;

std::string hex_encode( const std::string &s )
{
    static const char *digits = "0123456789abcdef";
    std::string out;
    out.reserve( s.size() * 2 );
    for( unsigned char c : s ) {
        out += digits[c >> 4];
        out += digits[c & 0xf];
    }
    return out.empty() ? "-" : out;
}

std::string hex_decode( const std::string &s )
{
    std::string out;
    if( s == "-" ) {
        return out;
    }
    for( size_t i = 0; i + 1 < s.size(); i += 2 ) {
        out += static_cast<char>( std::stoi( s.substr( i, 2 ), nullptr, 16 ) );
    }
    return out;
}

int current_turn()
{
    return to_turn<int>( calendar::turn );
}

std::string timestamp()
{
    const std::time_t now = std::time( nullptr );
    char buf[32];
    std::strftime( buf, sizeof( buf ), "%Y%m%d-%H%M%S", std::localtime( &now ) );
    return buf;
}

int modifier_bits( const input_event &ev )
{
    int bits = 0;
    for( keymod_t m : ev.modifiers ) {
        bits |= 1 << static_cast<int>( m );
    }
    return bits;
}

void write_event( const input_event &ev )
{
    const tripoint_abs_ms pos = get_avatar().pos_abs();
    // E <index> <turn> <x> <y> <z> <type> <mods> <seq,...> <mx> <my> <text> <edit> <edit_refresh>
    std::string seq;
    for( size_t i = 0; i < ev.sequence.size(); ++i ) {
        seq += ( i ? "," : "" ) + std::to_string( ev.sequence[i] );
    }
    log_out << "E " << next_index << ' ' << current_turn() << ' ' << pos.x() << ' ' << pos.y() << ' '
            << pos.z() << ' ' << static_cast<int>( ev.type ) << ' ' << modifier_bits( ev ) << ' '
            << ( seq.empty() ? "-" : seq ) << ' ' << ev.mouse_pos.x << ' ' << ev.mouse_pos.y << ' '
            << hex_encode( ev.text ) << ' ' << hex_encode( ev.edit ) << ' ' << ( ev.edit_refresh ? 1 : 0 )
            << '\n';
    log_out.flush();
}

bool parse_event( const std::string &line, recorded_event &out )
{
    std::istringstream in( line );
    std::string tag;
    int index = 0;
    int x = 0;
    int y = 0;
    int z = 0;
    int type = 0;
    int mods = 0;
    std::string seq;
    int mx = 0;
    int my = 0;
    std::string text;
    std::string edit;
    int edit_refresh = 0;
    if( !( in >> tag >> index >> out.turn >> x >> y >> z >> type >> mods >> seq >> mx >> my >> text >>
           edit >> edit_refresh ) || tag != "E" ) {
        return false;
    }
    out.pos = tripoint_abs_ms( x, y, z );
    out.ev = input_event();
    out.ev.type = static_cast<input_event_t>( type );
    for( int m = 0; m < 3; ++m ) {
        if( mods & ( 1 << m ) ) {
            out.ev.modifiers.insert( static_cast<keymod_t>( m ) );
        }
    }
    if( seq != "-" ) {
        std::istringstream ss( seq );
        std::string part;
        while( std::getline( ss, part, ',' ) ) {
            out.ev.sequence.push_back( std::stoi( part ) );
        }
    }
    out.ev.mouse_pos = point( mx, my );
    out.ev.text = hex_decode( text );
    out.ev.edit = hex_decode( edit );
    out.ev.edit_refresh = edit_refresh != 0;
    return true;
}

void copy_tree( const std::filesystem::path &from, const std::filesystem::path &to )
{
    std::error_code ec;
    std::filesystem::create_directories( to, ec );
    std::filesystem::copy( from, to, std::filesystem::copy_options::recursive |
                           std::filesystem::copy_options::overwrite_existing, ec );
    if( ec ) {
        DebugLog( D_WARNING, D_MAIN ) << "input_recorder: copying " << from << " failed: " << ec.message();
    }
}

void copy_file_if_exists( const cata_path &from, const std::filesystem::path &to_dir )
{
    const std::filesystem::path src = from.get_unrelative_path();
    std::error_code ec;
    if( std::filesystem::exists( src, ec ) ) {
        std::filesystem::create_directories( to_dir, ec );
        std::filesystem::copy_file( src, to_dir / src.filename(),
                                    std::filesystem::copy_options::overwrite_existing, ec );
    }
}

void finish_replay()
{
    std::string summary = string_format(
                              "replay finished: %zu events, %d position desyncs", events.size(), desyncs );
    if( perf_hooks::window_open() ) {
        summary += "; " + perf_hooks::toggle_window();
    }
    DebugLog( D_INFO, D_MAIN ) << "input_recorder: " << summary;
    fprintf( stderr, "%s\n", summary.c_str() );
    if( exit_at_end ) {
        std::exit( desyncs == 0 ? 0 : 3 );
    }
    // Hand control back to the player.
    mode = mode_t::off;
    active = false;
}

} // namespace

void enable_recording()
{
    mode = mode_t::record;
}

void enable_replay( const std::string &dir )
{
    mode = mode_t::replay;
    std::ifstream in( std::filesystem::path( dir ) / "input.log" );
    if( !in ) {
        fprintf( stderr, "input_recorder: cannot read %s/input.log\n", dir.c_str() );
        std::exit( 2 );
    }
    std::string line;
    while( std::getline( in, line ) ) {
        if( line.rfind( "SEED ", 0 ) == 0 ) {
            replay_seed = static_cast<unsigned int>( std::stoul( line.substr( 5 ) ) );
        } else if( line.rfind( "E ", 0 ) == 0 ) {
            recorded_event e;
            if( parse_event( line, e ) ) {
                events.push_back( std::move( e ) );
            }
        }
    }
    if( const char *v = std::getenv( "CATA_REPLAY_PROFILE_FROM" ) ) {
        profile_from = std::atoi( v );
    } else if( const char *v = std::getenv( "CATA_REPLAY_PROFILE" ) ) {
        profile_from = std::atoi( v ) != 0 ? 0 : -1;
    }
    exit_at_end = std::getenv( "CATA_REPLAY_EXIT" ) != nullptr;
    fprintf( stderr, "input_recorder: replaying %zu events (seed %u)\n", events.size(), replay_seed );
}

bool recording()
{
    return mode == mode_t::record && active;
}

bool replaying()
{
    return mode == mode_t::replay && active;
}

bool enabled()
{
    return mode != mode_t::off;
}

int event_index()
{
    return mode == mode_t::replay ? static_cast<int>( replay_pos ) : next_index;
}

void on_before_load_game( const WORLD &world, const save_t &save )
{
    if( mode == mode_t::record ) {
        if( log_out.is_open() ) {
            log_out.close();
        }
        bundle_dir = ( PATH_INFO::config_dir_path() / "perf" / "recordings" /
                       timestamp() ).get_unrelative_path();
        const std::filesystem::path userdir = bundle_dir / "userdir";
        const std::filesystem::path world_src = world.folder_path().get_unrelative_path();
        copy_tree( world_src, userdir / "save" / world_src.filename() );
        const std::filesystem::path config = userdir / "config";
        copy_file_if_exists( PATH_INFO::options(), config );
        copy_file_if_exists( PATH_INFO::user_keybindings(), config );
        copy_file_if_exists( PATH_INFO::autopickup(), config );
        copy_file_if_exists( PATH_INFO::panel_options(), config );

        unsigned int seed = static_cast<unsigned int>(
                                std::chrono::steady_clock::now().time_since_epoch().count() ) | 1u;
        rng_set_engine_seed( seed );

        log_out.open( bundle_dir / "input.log", std::ios::binary );
        log_out << "# cdda input recording v1\n"
                << "VERSION " << getVersionString() << '\n'
                << "WORLD " << world.world_name << '\n'
                << "SAVE " << save.decoded_name() << '\n'
                << "SEED " << seed << '\n';
        log_out.flush();
        next_index = 0;
        active = true;
        DebugLog( D_INFO, D_MAIN ) << "input_recorder: recording to " << bundle_dir;
    } else if( mode == mode_t::replay ) {
        if( replay_seed != 0 ) {
            rng_set_engine_seed( replay_seed );
        }
        replay_pos = 0;
        active = true;
        if( profile_from == 0 && !perf_hooks::window_open() ) {
            perf_hooks::toggle_window();
        }
    }
}

input_event get_input_event( input_manager &mgr, keyboard_mode preferred_keyboard_mode )
{
    if( !( mode == mode_t::replay && active ) ) {
        input_event ev = mgr.get_input_event( preferred_keyboard_mode );
        if( recording() && ev.type != input_event_t::timeout && ev.type != input_event_t::error ) {
            write_event( ev );
            ++next_index;
        }
        return ev;
    }

    if( replay_pos >= events.size() ) {
        finish_replay();
        return mgr.get_input_event( preferred_keyboard_mode );
    }
    const recorded_event &next = events[replay_pos];
    // Non-blocking poll (e.g. during an activity) and the key belongs to a later
    // turn: report "no input" until the game catches up.
    if( mgr.get_timeout() >= 0 && next.turn > current_turn() ) {
        input_event timeout;
        timeout.type = input_event_t::timeout;
        return timeout;
    }
    if( static_cast<int>( replay_pos ) == profile_from && !perf_hooks::window_open() ) {
        perf_hooks::toggle_window();
    }
    if( next.pos != get_avatar().pos_abs() || next.turn != current_turn() ) {
        ++desyncs;
        if( desyncs <= 20 ) {
            DebugLog( D_WARNING, D_MAIN ) << "input_recorder: desync at event " << replay_pos
                                          << " (recorded turn " << next.turn << ", now " << current_turn() << ")";
        }
    }
    ++replay_pos;
    return next.ev;
}

void marker( const std::string &text )
{
    if( recording() ) {
        log_out << "M " << next_index << ' ' << current_turn() << ' ' << text << '\n';
        log_out.flush();
    }
}

} // namespace input_recorder
