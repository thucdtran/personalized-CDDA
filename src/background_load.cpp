#include "background_load.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "cached_options.h"
#include "calendar.h"
#include "debug.h"
#include "debug_error_record.h"
#include "game.h"
#include "init.h"
#include "input_recorder.h"
#include "keep_data.h"
#include "load_cache.h"
#include "loading_ui.h"
#include "mod_manager.h"
#include "options.h"
#include "avatar.h"
#include "item_factory.h"
#include "itype.h"
#include "mapdata.h"
#include "monstergenerator.h"
#include "mtype.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "rng.h"
#include "string_formatter.h"
#include "worldfactory.h"

#if defined(TILES)
#include "sdltiles.h"
#endif

namespace background_load
{
// read when the main menu starts a background load (perf_switches.cpp)
bool enabled = std::getenv( "CATA_NO_BG_LOAD" ) == nullptr;
bool browse_while_loading = std::getenv( "CATA_NO_BG_LOAD_BROWSE" ) == nullptr;
bool progress_screen = std::getenv( "CATA_NO_BG_LOAD_PROGRESS" ) == nullptr;
bool early_messages = std::getenv( "CATA_NO_BG_LOAD_EARLY_ERRORS" ) == nullptr;
bool prepare_tileset = std::getenv( "CATA_NO_BG_LOAD_TILESET" ) == nullptr;
bool again_after_game = std::getenv( "CATA_NO_BG_LOAD_AGAIN" ) == nullptr;
bool cosmetic_menu_sounds = std::getenv( "CATA_NO_BG_LOAD_COSMETIC_SOUNDS" ) == nullptr;
bool new_world = std::getenv( "CATA_NO_BG_LOAD_NEW_WORLD" ) == nullptr;
std::atomic<bool> worker_alive_flag{ false };

namespace
{

thread_local bool tl_on_worker = false;

struct held_message {
    std::string filename;
    std::string line;
    std::string funcname;
    std::string text;
};

// While set (on the worker), held debugmsgs go here instead.
thread_local std::vector<held_message> *tl_divert = nullptr;

struct state_t {
    std::thread worker;
    // Set when a worker was started, cleared when its result is taken or dropped.
    std::atomic<bool> pending{ false };
    std::atomic<bool> unusable{ false };
    std::atomic<bool> main_rng_drawn{ false };
    // Set by the worker as its last action.
    std::atomic<bool> worker_done{ false };
    const WORLD *world = nullptr;
    // Written by the worker, read after join.
    bool loaded = false;
    std::string failure;
    std::string unusable_reason;
    std::optional<std::string> key;
    bool tileset_deferred = false;
#if defined(TILES)
    // The tileset loads prepared on the worker (sdltiles.h): planned on the main
    // thread at start, run by the worker at the Tileset phase.
    std::shared_ptr<tileset_prefetch> tileset_work;
    bool tileset_prepared = false;
#endif
    // The held messages and log were reported when the worker finished.
    bool reported = false;
    // A speculative load for a world being created: the worker loads a copy of it
    // (spec_world), taken when the inputs were spec_mods and spec_options.
    bool speculative = false;
    std::unique_ptr<WORLD> spec_world;
    std::vector<mod_id> spec_mods;
    std::map<std::string, std::string> spec_options;
    // The active world before a speculative load set its copy active.
    WORLD *spec_previous_active = nullptr;
    std::atomic<bool> cancel_requested{ false };
    std::mutex held_mutex;
    std::vector<held_message> held_messages;
    std::ostringstream held_log_stream;
};

state_t &state()
{
    static state_t s;
    return s;
}

void run_worker()
{
    tl_on_worker = true;
    state_t &s = state();
    try {
        // What game::setup() does before and around loading the data.
        calendar::set_eternal_season( ::get_option<bool>( "ETERNAL_SEASON" ) );
        calendar::set_season_length( ::get_option<int>( "SEASON_LENGTH" ) );
        g->load_core_data();
        g->load_world_modfiles();
        s.key = load_cache::compute_key_now();
        s.loaded = true;
    } catch( const std::exception &e ) {
        s.failure = e.what();
    } catch( ... ) {
        s.failure = "unknown exception";
    }
    tl_on_worker = false;
    s.worker_done = true;
}

void join()
{
    state_t &s = state();
    if( s.worker.joinable() ) {
        s.worker.join();
    }
    worker_alive_flag = false;
}

void drop_held()
{
    state_t &s = state();
    std::lock_guard<std::mutex> lock( s.held_mutex );
    s.held_messages.clear();
    s.held_log_stream.str( std::string() );
}

} // namespace

bool on_worker()
{
    return tl_on_worker;
}

namespace
{

void start( WORLD *world )
{
    state_t &s = state();
    s.world = world;
    s.speculative = false;
    s.cancel_requested = false;
    s.loaded = false;
    s.failure.clear();
    s.unusable_reason.clear();
    s.key.reset();
    s.tileset_deferred = false;
    s.unusable = false;
    s.main_rng_drawn = false;
    s.worker_done = false;
    s.reported = false;
    drop_held();
#if defined(TILES)
    s.tileset_prepared = false;
    s.tileset_work = prepare_tileset ? tileset_prefetch_plan() : nullptr;
#endif
    loading_ui::background_load_started();
    // game::setup() runs with the world active; so does the worker.
    world_generator->set_active_world( world );
    s.pending = true;
    worker_alive_flag = true;
    s.worker = std::thread( run_worker );
}

} // namespace

namespace
{
// game::setup() ran in this run: the main menu is opening back from a game.
bool game_set_up = false;
} // namespace

void note_game_setup()
{
    game_set_up = true;
}

std::string start_refusal( const WORLD *world, const bool after_game )
{
    if( !enabled ) {
        return "switched off";
    }
    if( input_recorder::enabled() ) {
        return "recording or replaying input";
    }
    if( state().pending ) {
        return "a result is pending";
    }
    if( after_game && !again_after_game ) {
        return "back from a game (CATA_NO_BG_LOAD_AGAIN)";
    }
    if( world == nullptr ) {
        return new_world ? "no last-played world" : "no world with saves";
    }
    if( world->world_saves.empty() && !new_world ) {
        return "no world with saves";
    }
    for( const mod_id &m : world->active_mod_order ) {
        if( !m.is_valid() ) {
            // Loading would ask the player what to do about the missing mod.
            return "a mod is missing";
        }
    }
    if( keep_data::matches_world( const_cast<WORLD *>( world ) ) ) {
        // The data loaded for the last game is what this world loads (keep_data.h).
        return "the kept game data is this world's";
    }
    return std::string();
}

void start_for_last_world()
{
    if( test_mode ) {
        return;
    }
    // No last-played world (a first start with worlds copied in, or it was deleted):
    // get_world() would report an error.
    const std::string &last = world_generator->last_world_name;
    WORLD *world = world_generator->has_world( last ) ? world_generator->get_world( last ) : nullptr;
    const std::string refusal = start_refusal( world, game_set_up );
    if( !refusal.empty() ) {
        DebugLog( D_INFO, D_MAIN ) << "Background data load not started: " << refusal;
        return;
    }
    start( world );
}

bool start_for_testing( WORLD *world )
{
    if( state().pending || world == nullptr ) {
        return false;
    }
    start( world );
    return true;
}

void wait()
{
    join();
}

bool running()
{
    return state().worker.joinable();
}

bool finished()
{
    return state().worker_done.load();
}

namespace
{

// Write the worker's held log lines, then report its held messages, in order.
void report_held( const char *log_heading )
{
    state_t &s = state();
    std::vector<held_message> messages;
    std::string log_text;
    {
        std::lock_guard<std::mutex> lock( s.held_mutex );
        messages.swap( s.held_messages );
        log_text = s.held_log_stream.str();
        s.held_log_stream.str( std::string() );
    }
    DebugLog( D_INFO, D_MAIN ) << log_heading << log_text;
    // As at the end of a load in the foreground: pop-ups once per load inputs.
    std::optional<debug_error_record::deferred_prompts> popups;
    if( load_cache::load_error_popups_once ) {
        popups.emplace();
    }
    for( const held_message &m : messages ) {
        realDebugmsg( m.filename.c_str(), m.line.c_str(), m.funcname.c_str(), m.text );
    }
    if( popups ) {
        load_cache::finish_load_error_popups( *popups, s.key );
    }
}

} // namespace

bool report_if_finished()
{
    state_t &s = state();
    if( !early_messages || !s.pending || s.reported || !s.worker_done ) {
        return false;
    }
    join();
    if( !s.loaded || s.unusable ) {
        // Not usable: take_prepared() discards it and the foreground load reports.
        return false;
    }
    s.reported = true;
    report_held( "Background data load finished; its log follows:" );
    return true;
}

bool take_prepared( const WORLD *world )
{
    state_t &s = state();
    if( !s.pending ) {
        return false;
    }
    join();
    std::string reason;
    if( !s.loaded ) {
        reason = "load failed: " + s.failure;
    } else if( s.unusable ) {
        reason = "worker attempted " + s.unusable_reason;
    } else if( s.main_rng_drawn ) {
        reason = "random numbers were drawn on the main thread meanwhile";
    } else if( world != s.world && !s.speculative ) {
        reason = "a different world is being loaded";
    } else {
        const std::optional<std::string> key_now = load_cache::compute_key_now();
        if( !s.key || key_now != s.key ) {
            reason = "load inputs changed (options, mods or files)";
        }
    }
    s.pending = false;
    s.speculative = false;
    if( s.spec_world && world_generator->active_world != s.spec_world.get() ) {
        // The worker is done with its copy of the world being created.
        s.spec_world.reset();
    }
    loading_ui::background_load_finished( reason.empty() );
    if( !reason.empty() ) {
        drop_held();
#if defined(TILES)
        s.tileset_work.reset();
#endif
        DebugLog( D_INFO, D_MAIN ) << "Background data load not used: " << reason;
        return false;
    }
    if( s.reported ) {
        DebugLog( D_INFO, D_MAIN ) <<
                                   "Background data load used (its log and messages were reported when it finished)";
    } else {
        report_held( "Background data load used; its log follows:" );
    }
#if defined(TILES)
    if( s.tileset_deferred ) {
        const std::string prepared = s.tileset_prepared && s.tileset_work ?
                                     tileset_prefetch_summary( *s.tileset_work ) : "nothing prepared";
        if( s.tileset_prepared && s.tileset_work ) {
            tileset_prefetch_offer( *s.tileset_work );
        }
        const auto tileset_start = std::chrono::steady_clock::now();
        load_tileset();
        tileset_prefetch_drop();
        DebugLog( D_INFO, D_MAIN ) << "Deferred tileset load: " <<
                                   std::chrono::duration_cast<std::chrono::milliseconds>( std::chrono::steady_clock::now() -
                                           tileset_start ).count() << " ms (worker prepared: " << prepared << ")";
    }
    s.tileset_work.reset();
#endif
    return true;
}

namespace
{
std::map<std::string, std::string> option_values( const WORLD &world )
{
    std::map<std::string, std::string> out;
    for( const auto &o : world.WORLD_OPTIONS ) {
        out.emplace( o.first, o.second.getValue( true ) );
    }
    return out;
}

// Join a worker that was asked to stop and forget its result.
void drop_speculative()
{
    state_t &s = state();
    join();
    s.pending = false;
    s.speculative = false;
    s.cancel_requested = false;
    drop_held();
#if defined(TILES)
    s.tileset_work.reset();
#endif
    loading_ui::background_load_finished( false );
    if( world_generator->active_world == s.spec_world.get() ) {
        world_generator->set_active_world( s.spec_previous_active );
    }
    s.spec_world.reset();
}
} // namespace

bool speculating()
{
    const state_t &s = state();
    return s.pending && s.speculative;
}

void cancel_speculative()
{
    state_t &s = state();
    if( !s.pending || !s.speculative ) {
        return;
    }
    s.cancel_requested = true;
    drop_speculative();
    DebugLog( D_INFO, D_MAIN ) << "Background data load for the new world cancelled";
}

void check_cancelled()
{
    if( tl_on_worker && state().cancel_requested.load( std::memory_order_relaxed ) ) {
        throw std::runtime_error( "cancelled" );
    }
}

namespace
{
bool speculate( const WORLD &world, const bool testing )
{
    state_t &s = state();
    if( !enabled || !new_world || ( test_mode && !testing ) || input_recorder::enabled() ) {
        return false;
    }
    if( s.pending && !s.speculative ) {
        // The main menu's load for the last world: the menu waited for it before
        // opening the world creation screen; its result stays for a later game.
        return false;
    }
    const std::map<std::string, std::string> options = option_values( world );
    if( s.pending ) {
        if( s.spec_mods == world.active_mod_order && s.spec_options == options ) {
            return false;
        }
        // Outdated: ask it to stop, start the new one once it has.
        s.cancel_requested = true;
        if( !s.worker_done ) {
            return true;
        }
        drop_speculative();
    }
    for( const mod_id &m : world.active_mod_order ) {
        if( !m.is_valid() ) {
            return false;
        }
    }
    // Named: WORLD() would pick a random name (a random number and a snippet).  A
    // folder that exists for no world, so no world's own mods are loaded (the world
    // being made has none yet).
    s.spec_world = std::make_unique<WORLD>( ".bg-load-new-world" );
    s.spec_world->WORLD_OPTIONS = world.WORLD_OPTIONS;
    s.spec_world->active_mod_order = world.active_mod_order;
    s.spec_mods = world.active_mod_order;
    s.spec_options = options;
    s.spec_previous_active = world_generator->active_world;
    start( s.spec_world.get() );
    s.speculative = true;
    DebugLog( D_INFO, D_MAIN ) << "Background data load started for the world being created";
    return false;
}
} // namespace

bool speculate_for_new_world( const WORLD &world )
{
    return speculate( world, false );
}

bool speculate_for_testing( const WORLD &world )
{
    return speculate( world, true );
}

void hold_debugmsg( const char *filename, const char *line, const char *funcname,
                    const std::string &text )
{
    if( tl_divert != nullptr ) {
        tl_divert->push_back( { filename, line, funcname, text } );
        return;
    }
    state_t &s = state();
    std::lock_guard<std::mutex> lock( s.held_mutex );
    s.held_messages.push_back( { filename, line, funcname, text } );
}

std::ostream &held_log()
{
    return state().held_log_stream;
}

void mark_unusable( const char *why )
{
    state_t &s = state();
    if( !s.unusable.exchange( true ) ) {
        s.unusable_reason = why;
    }
}

void note_main_thread_rng_draw()
{
    state().main_rng_drawn = true;
}

bool watching_rng()
{
    return state().pending.load( std::memory_order_relaxed );
}

bool ui_draws_cosmetic()
{
    return cosmetic_menu_sounds && watching_rng() && !on_worker();
}

void defer_tileset_load()
{
    state().tileset_deferred = true;
}

void prepare_tileset_on_worker()
{
#if defined(TILES)
    state_t &s = state();
    if( !tl_on_worker || !s.tileset_work ) {
        return;
    }
    // A load that reports errors is left to the main thread, which reports them
    // where it always has (after the held messages).
    std::vector<held_message> diverted;
    tl_divert = &diverted;
    bool failed = false;
    try {
        tileset_prefetch_run( *s.tileset_work );
    } catch( const std::exception &e ) {
        failed = true;
        held_log() << "\nTileset not prepared on the worker: " << e.what();
    } catch( ... ) {
        failed = true;
    }
    tl_divert = nullptr;
    if( failed || !diverted.empty() ) {
        s.tileset_work.reset();
        return;
    }
    s.tileset_prepared = true;
#endif
}

namespace
{

std::string hashed( const std::string &label, size_t count, const std::string &text )
{
    return string_format( "%s %zu %zu\n", label, count, std::hash<std::string>()( text ) );
}

// Ids and counts only: to_string() would build items, drawing random numbers.
std::string describe( const tool_comp &c )
{
    return c.type.str() + ":" + std::to_string( c.count );
}
std::string describe( const item_comp &c )
{
    return c.type.str() + ":" + std::to_string( c.count );
}
std::string describe( const quality_requirement &c )
{
    return c.type.str() + ":" + std::to_string( c.level ) + ":" + std::to_string( c.count );
}

template<typename T>
void add_lists( const std::vector<std::vector<T>> &lists, std::string &out )
{
    for( const std::vector<T> &alternatives : lists ) {
        out += "[";
        for( const T &c : alternatives ) {
            out += describe( c ) + ";";
        }
        out += "]";
    }
}

} // namespace

std::string load_digest( const std::string &stage )
{
    std::string out = "== " + stage + "\n";
    {
        const rng_state_snapshot rng = rng_snapshot_state();
        std::ostringstream os;
        os << "rng world " << rng.world << " item_seed " << rng.item_seed << "\n";
        out += os.str();
    }
    if( DynamicDataLoader::get_instance().is_data_finalized() ) {
        std::string text;
        size_t n = 0;
        for( const itype *t : item_controller->all() ) {
            text += string_format( "%s %d %d %d %zu|", t->get_id().str(), to_gram( t->weight ),
                                   to_milliliter( t->volume ), static_cast<int>( units::to_cent( t->price ) ),
                                   t->get_flags().size() );
            ++n;
        }
        out += hashed( "itypes", n, text );
        text.clear();
        n = 0;
        for( const auto &p : recipe_dict ) {
            const recipe &r = p.second;
            text += r.ident().str() + " " + r.result().str() + " " + std::to_string( r.difficulty );
            const requirement_data req = r.simple_requirements();
            add_lists( req.get_tools(), text );
            add_lists( req.get_qualities(), text );
            add_lists( req.get_components(), text );
            text += "|";
            ++n;
        }
        out += hashed( "recipes", n, text );
        text.clear();
        n = 0;
        for( const auto &p : requirement_data::all() ) {
            text += p.first.str();
            add_lists( p.second.get_tools(), text );
            add_lists( p.second.get_qualities(), text );
            add_lists( p.second.get_components(), text );
            text += "|";
            ++n;
        }
        out += hashed( "requirements", n, text );
        text.clear();
        n = 0;
        for( const mtype &m : MonsterGenerator::generator().get_all_mtypes() ) {
            text += string_format( "%s %d %d|", m.id.str(), m.hp, m.speed );
            ++n;
        }
        out += hashed( "monsters", n, text );
        text.clear();
        n = 0;
        for( const ter_t &t : mapdata::terrain_data.get_all() ) {
            text += string_format( "%s %d|", t.id.str(), t.movecost );
            ++n;
        }
        out += hashed( "terrain", n, text );
        text.clear();
        n = 0;
        for( const furn_t &f : mapdata::furniture_data.get_all() ) {
            text += string_format( "%s %d|", f.id.str(), f.movecost );
            ++n;
        }
        out += hashed( "furniture", n, text );
    }
    if( stage == "save loaded" ) {
        const avatar &u = get_avatar();
        out += string_format( "avatar %s %s turn %d\n", u.get_name(), u.pos_abs().to_string(),
                              to_turns<int>( calendar::turn - calendar::turn_zero ) );
    }
    return out;
}

void write_load_digest( const std::string &stage )
{
    const char *path = std::getenv( "CATA_LOAD_DIGEST" );
    if( path == nullptr ) {
        return;
    }
    std::ofstream f( path, std::ios::app );
    f << load_digest( stage );
    if( const char *trace_path = std::getenv( "CATA_LOAD_RNG_TRACE" ) ) {
        // Every world-engine draw so far, in the format tools/perf/rng-trace-diff.sh reads.
        std::ofstream t( std::string( trace_path ) + "." + stage.substr( 0, stage.find( ' ' ) ) );
        t << "base " << rng_trace_base_offset() << "\n";
        for( const rng_trace_entry &e : rng_trace() ) {
            t << e.turn << " " << e.state;
            for( const std::ptrdiff_t fr : e.frames ) {
                t << " " << std::hex << fr << std::dec;
            }
            t << "\n";
        }
    }
}

} // namespace background_load
