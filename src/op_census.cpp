#include "op_census.h"

#if defined(CATA_OP_CENSUS)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <new>
#include <sstream>
#include <string>
#include <vector>

#include "avatar.h"
#include "calendar.h"
#include "creature.h"
#include "monster.h"
#include "mtype.h"

#if defined(__linux__)
#include <linux/perf_event.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <unistd.h>
#elif defined(__APPLE__)
#include <libproc.h>
#include <sys/resource.h>
#include <unistd.h>
#endif

namespace op_census
{

thread_local uint64_t *t_row = nullptr;

namespace
{

using clock_type = std::chrono::steady_clock;

const char *const op_names[] = {
#define CATA_OP_CENSUS_NAME( name, desc ) #name,
    CATA_OP_CENSUS_OPS( CATA_OP_CENSUS_NAME )
#undef CATA_OP_CENSUS_NAME
};
const char *const op_descs[] = {
#define CATA_OP_CENSUS_DESC( name, desc ) desc,
    CATA_OP_CENSUS_OPS( CATA_OP_CENSUS_DESC )
#undef CATA_OP_CENSUS_DESC
};
const char *const stage_names[] = {
#define CATA_OP_CENSUS_NAME( name, desc ) #name,
    CATA_OP_CENSUS_STAGES( CATA_OP_CENSUS_NAME )
#undef CATA_OP_CENSUS_NAME
};
const char *const stage_descs[] = {
#define CATA_OP_CENSUS_DESC( name, desc ) desc,
    CATA_OP_CENSUS_STAGES( CATA_OP_CENSUS_DESC )
#undef CATA_OP_CENSUS_DESC
};

// ops that are not a function of the game state (the allocator and the standard
// library decide them); left out of the determinism signature
bool deterministic_op( int o )
{
    return o != static_cast<int>( op::heap_alloc ) && o != static_cast<int>( op::heap_bytes );
}

// ---- instruction counter -------------------------------------------------

struct instr_counter {
    bool tried = false;
    bool ok = false;
#if defined(__linux__)
    int fd = -1;
#endif
    uint64_t read() {
        if( !tried ) {
            tried = true;
            open();
        }
        if( !ok ) {
            return 0;
        }
#if defined(__linux__)
        uint64_t v = 0;
        if( ::read( fd, &v, sizeof( v ) ) != static_cast<ssize_t>( sizeof( v ) ) ) {
            return 0;
        }
        return v;
#elif defined(__APPLE__)
        rusage_info_v4 ri{};
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        if( proc_pid_rusage( getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>( &ri ) ) != 0 ) {
            return 0;
        }
        return ri.ri_instructions;
#else
        return 0;
#endif
    }
    void open() {
        if( const char *e = std::getenv( "CATA_OP_CENSUS_NO_INSTR" ) ) {
            if( e[0] == '1' ) {
                return;
            }
        }
#if defined(__linux__)
        perf_event_attr pe{};
        pe.type = PERF_TYPE_HARDWARE;
        pe.size = sizeof( pe );
        pe.config = PERF_COUNT_HW_INSTRUCTIONS;
        pe.disabled = 0;
        pe.exclude_kernel = 1;
        pe.exclude_hv = 1;
        // this thread only (worker threads are not counted)
        const long r = syscall( SYS_perf_event_open, &pe, 0, -1, -1, 0 );
        if( r >= 0 ) {
            fd = static_cast<int>( r );
            ok = true;
        }
#elif defined(__APPLE__)
        rusage_info_v4 ri{};
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        ok = proc_pid_rusage( getpid(), RUSAGE_INFO_V4, reinterpret_cast<rusage_info_t *>( &ri ) ) == 0 &&
             ri.ri_instructions != 0;
#endif
    }
};

instr_counter &instr()
{
    static instr_counter c;
    return c;
}

uint64_t now_ns()
{
    return static_cast<uint64_t>( std::chrono::duration_cast<std::chrono::nanoseconds>(
                                      clock_type::now().time_since_epoch() ).count() );
}

// ---- log histogram for per-monster distributions ------------------------

// Values below 32 are exact; above, 16 buckets per power of two (about 4%).
struct histogram {
    static constexpr int sub = 16;
    std::vector<uint64_t> buckets;
    uint64_t n = 0;
    uint64_t max = 0;
    long double sum = 0;
    static int index( uint64_t v ) {
        if( v < 32 ) {
            return static_cast<int>( v );
        }
        int msb = 63;
        while( !( v >> msb ) ) {
            --msb;
        }
        const int frac = static_cast<int>( ( v >> ( msb - 4 ) ) & 15 );
        return 32 + ( msb - 5 ) * sub + frac;
    }
    static uint64_t lower( int i ) {
        if( i < 32 ) {
            return static_cast<uint64_t>( i );
        }
        const int msb = ( i - 32 ) / sub + 5;
        const int frac = ( i - 32 ) % sub;
        return ( uint64_t{ 1 } << msb ) + ( static_cast<uint64_t>( frac ) << ( msb - 4 ) );
    }
    void add( uint64_t v ) {
        const int i = index( v );
        if( static_cast<int>( buckets.size() ) <= i ) {
            buckets.resize( i + 1 );
        }
        ++buckets[i];
        ++n;
        max = std::max( max, v );
        sum += v;
    }
    uint64_t pct( double q ) const {
        if( n == 0 ) {
            return 0;
        }
        const uint64_t want = static_cast<uint64_t>( q * static_cast<double>( n - 1 ) ) + 1;
        uint64_t seen = 0;
        for( size_t i = 0; i < buckets.size(); ++i ) {
            seen += buckets[i];
            if( seen >= want ) {
                return std::min( lower( static_cast<int>( i ) ), max );
            }
        }
        return max;
    }
};

// ---- state ---------------------------------------------------------------

struct matrix {
    std::array<std::array<uint64_t, num_ops>, num_stages> c{};
    std::array<uint64_t, num_stages> time_ns{};
    std::array<uint64_t, num_stages> instr{};
    std::array<uint64_t, num_stages> entries{};
    void clear() {
        *this = matrix();
    }
    std::array<uint64_t, num_ops> op_totals() const {
        std::array<uint64_t, num_ops> t{};
        for( const auto &row : c ) {
            for( int o = 0; o < num_ops; ++o ) {
                t[o] += row[o];
            }
        }
        return t;
    }
};

struct turn_rec {
    int turn = 0;
    uint64_t time_ns = 0;
    uint64_t instr = 0;
    std::array<uint64_t, num_ops> ops{};
    std::array<uint64_t, num_stages> stage_ns{};
};

struct monster_top {
    uint64_t key = 0;
    uint64_t time_ns = 0;
    uint64_t instr = 0;
    int turn = 0;
    std::string species;
    std::string state;
    std::array<uint64_t, num_ops> ops{};
};

struct species_agg {
    uint64_t turns = 0;
    uint64_t time_ns = 0;
    uint64_t instr = 0;
    uint64_t max_key = 0;
    std::array<uint64_t, num_ops> ops{};
    int special_attacks = 0;
};

struct command_rec {
    std::string name;
    int turns = 0;
    uint64_t time_ns = 0;
    uint64_t instr = 0;
    matrix m;
};

struct state {
    bool enabled = true;
    bool scene = false;
    std::string scene_name;
    matrix m;
    int cur = 0;
    uint64_t last_ns = 0;
    uint64_t last_instr = 0;
    int turns = 0;

    // turn scope
    int turn_depth = 0;
    uint64_t turn_start_ns = 0;
    uint64_t turn_start_instr = 0;
    std::array<uint64_t, num_ops> turn_start_ops{};
    std::array<uint64_t, num_stages> turn_start_stage_ns{};
    std::vector<turn_rec> per_turn;

    // monster scope
    bool in_monster = false;
    uint64_t mon_start_ns = 0;
    uint64_t mon_start_instr = 0;
    std::array<uint64_t, num_ops> mon_start_ops{};
    histogram mon_time;
    histogram mon_instr;
    histogram mon_work;
    std::array<histogram, num_ops> mon_ops;
    std::vector<monster_top> top;
    std::map<std::string, species_agg> species;
    uint64_t monster_turns = 0;

    // commands
    bool in_command = false;
    command_rec cmd;
    matrix cmd_start;
    int cmd_start_turns = 0;
    uint64_t cmd_start_ns = 0;
    uint64_t cmd_start_instr = 0;
    int cmd_prev_stage = 0;
    std::vector<command_rec> commands;
};

state &st()
{
    static state s;
    static bool init = false;
    if( !init ) {
        init = true;
        if( const char *e = std::getenv( "CATA_OP_CENSUS" ) ) {
            s.enabled = e[0] != '0';
        }
    }
    return s;
}

void update_row()
{
    state &s = st();
    t_row = s.enabled && s.scene ? s.m.c[s.cur].data() : nullptr;
}

// Flush time and instructions since the last switch to the current stage.
void flush()
{
    state &s = st();
    const uint64_t t = now_ns();
    const uint64_t i = instr().read();
    s.m.time_ns[s.cur] += t - s.last_ns;
    s.m.instr[s.cur] += i - s.last_instr;
    s.last_ns = t;
    s.last_instr = i;
}

// Forget the time and instructions since the last switch (the census's own bookkeeping).
void skip()
{
    state &s = st();
    s.last_ns = now_ns();
    s.last_instr = instr().read();
}

// While alive, nothing is counted on this thread (the census's own allocations).
struct pause_counting {
    uint64_t *saved;
    pause_counting() : saved( t_row ) {
        t_row = nullptr;
    }
    ~pause_counting() {
        t_row = saved;
    }
    pause_counting( const pause_counting & ) = delete;
    pause_counting &operator=( const pause_counting & ) = delete;
};

bool counting()
{
    const state &s = st();
    return s.enabled && s.scene && t_row != nullptr;
}

// "work": every op except the bookkeeping ones (turns, rng, allocations)
uint64_t work_of( const std::array<uint64_t, num_ops> &d )
{
    uint64_t w = 0;
    for( int o = 0; o < num_ops; ++o ) {
        switch( static_cast<op>( o ) ) {
            case op::turns:
            case op::rng_draw:
            case op::rng_item_seed:
            case op::heap_alloc:
            case op::heap_bytes:
            case op::monster_turn:
                break;
            default:
                w += d[o];
        }
    }
    return w;
}

std::string json_str( const std::string &in )
{
    std::string out = "\"";
    for( const char c : in ) {
        if( c == '"' || c == '\\' ) {
            out += '\\';
            out += c;
        } else if( static_cast<unsigned char>( c ) < 0x20 ) {
            char buf[8];
            std::snprintf( buf, sizeof( buf ), "\\u%04x", static_cast<unsigned int>( static_cast<unsigned char>( c ) ) );
            out += buf;
        } else {
            out += c;
        }
    }
    return out + "\"";
}

void write_ops_object( std::ostream &o, const std::array<uint64_t, num_ops> &ops )
{
    o << "{";
    bool first = true;
    for( int i = 0; i < num_ops; ++i ) {
        if( ops[i] == 0 ) {
            continue;
        }
        o << ( first ? "" : "," ) << "\"" << op_names[i] << "\":" << ops[i];
        first = false;
    }
    o << "}";
}

void write_stages( std::ostream &o, const matrix &m )
{
    o << "[";
    bool first = true;
    for( int s = 0; s < num_stages; ++s ) {
        bool any = m.entries[s] != 0 || m.time_ns[s] != 0;
        for( int i = 0; i < num_ops && !any; ++i ) {
            any = m.c[s][i] != 0;
        }
        if( !any ) {
            continue;
        }
        o << ( first ? "" : "," ) << "\n    {\"stage\":\"" << stage_names[s] << "\",\"entries\":" <<
          m.entries[s] << ",\"time_ns\":" << m.time_ns[s] << ",\"instructions\":" << m.instr[s] <<
          ",\"ops\":";
        write_ops_object( o, m.c[s] );
        o << "}";
        first = false;
    }
    o << "]";
}

void write_csv_rows( std::ostream &o, const std::string &scope, const matrix &m )
{
    for( int s = 0; s < num_stages; ++s ) {
        if( m.entries[s] != 0 || m.time_ns[s] != 0 ) {
            o << scope << "," << stage_names[s] << ",(stage)," << m.entries[s] << "," << m.time_ns[s] << "," <<
              m.instr[s] << "\n";
        }
        for( int i = 0; i < num_ops; ++i ) {
            if( m.c[s][i] != 0 ) {
                o << scope << "," << stage_names[s] << "," << op_names[i] << "," << m.c[s][i] << ",,\n";
            }
        }
    }
}

matrix diff( const matrix &a, const matrix &b )
{
    matrix d;
    for( int s = 0; s < num_stages; ++s ) {
        for( int i = 0; i < num_ops; ++i ) {
            d.c[s][i] = a.c[s][i] - b.c[s][i];
        }
        d.time_ns[s] = a.time_ns[s] - b.time_ns[s];
        d.instr[s] = a.instr[s] - b.instr[s];
        d.entries[s] = a.entries[s] - b.entries[s];
    }
    return d;
}

std::string monster_state( const monster &m )
{
    std::ostringstream o;
    const Creature::Attitude att = m.attitude_to( get_player_character() );
    o << "att=" << ( att == Creature::Attitude::HOSTILE ? "hostile" :
                     att == Creature::Attitude::FRIENDLY ? "friendly" : "neutral" );
    o << " friendly=" << m.friendly << " anger=" << m.anger << " morale=" << m.morale;
    o << " wander=" << ( m.is_wandering() ? 1 : 0 ) << " dest=" << ( m.has_dest() ? 1 : 0 );
    o << " specials=" << m.type->special_attacks.size();
    o << " effects=" << m.get_effects().size();
    o << " speed=" << m.get_speed() << " dead=" << ( m.is_dead() ? 1 : 0 );
    return o.str();
}

} // namespace

void set_enabled( bool on )
{
    state &s = st();
    if( s.scene ) {
        flush();
    }
    s.enabled = on;
    update_row();
}

bool enabled()
{
    return st().enabled;
}

int switch_stage( int next )
{
    state &s = st();
    const int prev = s.cur;
    if( s.scene && s.enabled ) {
        flush();
        ++s.m.entries[next];
    }
    s.cur = next;
    update_row();
    return prev;
}

turn_scope::turn_scope() : prev( 0 )
{
    state &s = st();
    prev = switch_stage( static_cast<int>( stage::turn_other ) );
    ++s.turn_depth;
    if( s.turn_depth == 1 && counting() ) {
        add( op::turns );
        s.turn_start_ns = s.last_ns;
        s.turn_start_instr = s.last_instr;
        s.turn_start_ops = s.m.op_totals();
        s.turn_start_stage_ns = s.m.time_ns;
    }
}

turn_scope::~turn_scope()
{
    state &s = st();
    switch_stage( prev );
    --s.turn_depth;
    if( s.turn_depth == 0 && counting() ) {
        pause_counting pause;
        ++s.turns;
        turn_rec r;
        r.turn = to_turns<int>( calendar::turn - calendar::turn_zero );
        r.time_ns = s.last_ns - s.turn_start_ns;
        r.instr = s.last_instr - s.turn_start_instr;
        const std::array<uint64_t, num_ops> now = s.m.op_totals();
        for( int i = 0; i < num_ops; ++i ) {
            r.ops[i] = now[i] - s.turn_start_ops[i];
        }
        for( int i = 0; i < num_stages; ++i ) {
            r.stage_ns[i] = s.m.time_ns[i] - s.turn_start_stage_ns[i];
        }
        s.per_turn.push_back( r );
        skip();
    }
}

void monster_begin( const monster & )
{
    state &s = st();
    if( !counting() ) {
        return;
    }
    flush();
    s.in_monster = true;
    s.mon_start_ns = s.last_ns;
    s.mon_start_instr = s.last_instr;
    s.mon_start_ops = s.m.op_totals();
}

void monster_end( const monster &m )
{
    state &s = st();
    if( !s.in_monster || !counting() ) {
        s.in_monster = false;
        return;
    }
    s.in_monster = false;
    flush();
    pause_counting pause;
    const uint64_t t = s.last_ns - s.mon_start_ns;
    const uint64_t in = s.last_instr - s.mon_start_instr;
    const std::array<uint64_t, num_ops> now = s.m.op_totals();
    std::array<uint64_t, num_ops> d{};
    for( int i = 0; i < num_ops; ++i ) {
        d[i] = now[i] - s.mon_start_ops[i];
    }
    const uint64_t work = work_of( d );
    ++s.monster_turns;
    s.mon_time.add( t );
    s.mon_instr.add( in );
    s.mon_work.add( work );
    for( int i = 0; i < num_ops; ++i ) {
        s.mon_ops[i].add( d[i] );
    }
    const std::string sp = m.type->id.str();
    species_agg &a = s.species[sp];
    ++a.turns;
    a.time_ns += t;
    a.instr += in;
    a.special_attacks = static_cast<int>( m.type->special_attacks.size() );
    for( int i = 0; i < num_ops; ++i ) {
        a.ops[i] += d[i];
    }
    // rank by instructions where available, else by deterministic work count
    const uint64_t key = instr().ok ? in : work;
    a.max_key = std::max( a.max_key, key );
    if( s.top.size() < 10 || key > s.top.back().key ) {
        monster_top mt;
        mt.key = key;
        mt.time_ns = t;
        mt.instr = in;
        mt.turn = to_turns<int>( calendar::turn - calendar::turn_zero );
        mt.species = sp;
        mt.state = monster_state( m );
        mt.ops = d;
        s.top.push_back( mt );
        std::stable_sort( s.top.begin(), s.top.end(), []( const monster_top & x, const monster_top & y ) {
            return x.key > y.key;
        } );
        if( s.top.size() > 10 ) {
            s.top.pop_back();
        }
    }
    // the census's own bookkeeping above is not the game's
    skip();
}

void begin_scene( const std::string &name )
{
    state &s = st();
    const bool enabled = s.enabled;
    const int cur = s.cur;
    const int depth = s.turn_depth;
    s = state();
    s.enabled = enabled;
    s.cur = cur;
    s.turn_depth = depth;
    s.scene = true;
    s.scene_name = name;
    s.last_ns = now_ns();
    s.last_instr = instr().read();
    update_row();
}

bool scene_open()
{
    return st().scene;
}

uint64_t total( op o )
{
    const state &s = st();
    uint64_t t = 0;
    for( const auto &row : s.m.c ) {
        t += row[static_cast<int>( o )];
    }
    return t;
}

std::string counts_signature()
{
    const state &s = st();
    std::ostringstream o;
    for( int st_i = 0; st_i < num_stages; ++st_i ) {
        for( int i = 0; i < num_ops; ++i ) {
            if( deterministic_op( i ) && s.m.c[st_i][i] != 0 ) {
                o << stage_names[st_i] << "." << op_names[i] << "=" << s.m.c[st_i][i] << ";";
            }
        }
        if( s.m.entries[st_i] != 0 ) {
            o << stage_names[st_i] << ".entries=" << s.m.entries[st_i] << ";";
        }
    }
    for( const turn_rec &r : s.per_turn ) {
        o << "|" << r.turn;
        for( int i = 0; i < num_ops; ++i ) {
            if( deterministic_op( i ) && r.ops[i] != 0 ) {
                o << "," << i << ":" << r.ops[i];
            }
        }
    }
    o << "|monsters=" << s.monster_turns << ",work_p50=" << s.mon_work.pct( 0.5 ) << ",work_max=" <<
      s.mon_work.max;
    return o.str();
}

void begin_command( const std::string &name )
{
    state &s = st();
    if( !s.scene ) {
        return;
    }
    if( s.enabled ) {
        flush();
    }
    pause_counting pause;
    s.in_command = true;
    s.cmd = command_rec();
    s.cmd.name = name;
    s.cmd_start = s.m;
    s.cmd_start_turns = s.turns;
    s.cmd_start_ns = s.last_ns;
    s.cmd_start_instr = s.last_instr;
    s.cmd_prev_stage = switch_stage( static_cast<int>( stage::command ) );
}

void end_command()
{
    state &s = st();
    if( !s.in_command ) {
        return;
    }
    switch_stage( s.cmd_prev_stage );
    pause_counting pause;
    s.in_command = false;
    s.cmd.turns = s.turns - s.cmd_start_turns;
    s.cmd.time_ns = s.last_ns - s.cmd_start_ns;
    s.cmd.instr = s.last_instr - s.cmd_start_instr;
    s.cmd.m = diff( s.m, s.cmd_start );
    s.commands.push_back( s.cmd );
}

std::string end_scene()
{
    state &s = st();
    if( !s.scene ) {
        return std::string();
    }
    if( s.in_command ) {
        end_command();
    }
    if( s.enabled ) {
        flush();
    }
    s.scene = false;
    update_row();

    const std::array<uint64_t, num_ops> totals = s.m.op_totals();
    uint64_t total_ns = 0;
    uint64_t total_instr = 0;
    for( int i = 0; i < num_stages; ++i ) {
        total_ns += s.m.time_ns[i];
        total_instr += s.m.instr[i];
    }
    uint64_t turn_ns = 0;
    uint64_t turn_instr = 0;
    for( const turn_rec &r : s.per_turn ) {
        turn_ns += r.time_ns;
        turn_instr += r.instr;
    }

    std::ostringstream o;
    o << "{\n  \"scene\":" << json_str( s.scene_name ) << ",\n";
    o << "  \"turns\":" << s.turns << ",\n";
    o << "  \"instructions_available\":" << ( instr().ok ? "true" : "false" ) << ",\n";
#if defined(__APPLE__)
    o << "  \"platform\":\"macos\",\n";
#elif defined(__linux__)
    o << "  \"platform\":\"linux\",\n";
#else
    o << "  \"platform\":\"other\",\n";
#endif
    o << "  \"time_ns\":" << total_ns << ",\n  \"instructions\":" << total_instr << ",\n";
    o << "  \"turn_time_ns\":" << turn_ns << ",\n  \"turn_instructions\":" << turn_instr << ",\n";
    o << "  \"op_descriptions\":{";
    for( int i = 0; i < num_ops; ++i ) {
        o << ( i ? "," : "" ) << "\"" << op_names[i] << "\":" << json_str( op_descs[i] );
    }
    o << "},\n  \"stage_descriptions\":{";
    for( int i = 0; i < num_stages; ++i ) {
        o << ( i ? "," : "" ) << "\"" << stage_names[i] << "\":" << json_str( stage_descs[i] );
    }
    o << "},\n  \"totals\":";
    write_ops_object( o, totals );
    o << ",\n  \"stages\":";
    write_stages( o, s.m );

    // per turn, merged into at most 2000 rows
    {
        const size_t n = s.per_turn.size();
        const size_t bucket = std::max<size_t>( 1, ( n + 1999 ) / 2000 );
        std::vector<int> cols;
        for( int i = 0; i < num_ops; ++i ) {
            if( totals[i] != 0 ) {
                cols.push_back( i );
            }
        }
        std::vector<int> scols;
        for( int i = 0; i < num_stages; ++i ) {
            if( s.m.time_ns[i] != 0 ) {
                scols.push_back( i );
            }
        }
        o << ",\n  \"per_turn\":{\"turns_per_row\":" << bucket << ",\"columns\":[\"turn\",\"time_ns\",\"instructions\"";
        for( const int st_i : scols ) {
            o << ",\"t:" << stage_names[st_i] << "\"";
        }
        for( const int c : cols ) {
            o << ",\"" << op_names[c] << "\"";
        }
        o << "],\"rows\":[";
        for( size_t b = 0; b < n; b += bucket ) {
            turn_rec acc;
            acc.turn = s.per_turn[b].turn;
            for( size_t j = b; j < std::min( n, b + bucket ); ++j ) {
                const turn_rec &r = s.per_turn[j];
                acc.time_ns += r.time_ns;
                acc.instr += r.instr;
                for( int i = 0; i < num_ops; ++i ) {
                    acc.ops[i] += r.ops[i];
                }
                for( int i = 0; i < num_stages; ++i ) {
                    acc.stage_ns[i] += r.stage_ns[i];
                }
            }
            o << ( b ? "," : "" ) << "\n    [" << acc.turn << "," << acc.time_ns << "," << acc.instr;
            for( const int st_i : scols ) {
                o << "," << acc.stage_ns[st_i];
            }
            for( const int c : cols ) {
                o << "," << acc.ops[c];
            }
            o << "]";
        }
        o << "]}";
    }

    // monsters
    o << ",\n  \"monsters\":{\"monster_turns\":" << s.monster_turns;
    const auto dist = [&]( const char *name, const histogram & h ) {
        o << ",\"" << name << "\":{\"p50\":" << h.pct( 0.5 ) << ",\"p95\":" << h.pct( 0.95 ) <<
          ",\"p99\":" << h.pct( 0.99 ) << ",\"max\":" << h.max << ",\"mean\":" <<
          ( h.n ? static_cast<double>( h.sum / h.n ) : 0.0 ) << "}";
    };
    o << ",\"per_monster_turn\":{\"_\":0";
    dist( "time_ns", s.mon_time );
    dist( "instructions", s.mon_instr );
    dist( "work_ops", s.mon_work );
    for( int i = 0; i < num_ops; ++i ) {
        if( s.mon_ops[i].max != 0 ) {
            dist( op_names[i], s.mon_ops[i] );
        }
    }
    o << "},\n   \"top\":[";
    for( size_t i = 0; i < s.top.size(); ++i ) {
        const monster_top &t = s.top[i];
        o << ( i ? "," : "" ) << "\n    {\"species\":" << json_str( t.species ) << ",\"turn\":" << t.turn <<
          ",\"time_ns\":" << t.time_ns << ",\"instructions\":" << t.instr << ",\"work_ops\":" <<
          work_of( t.ops ) << ",\"state\":" << json_str( t.state ) << ",\"ops\":";
        write_ops_object( o, t.ops );
        o << "}";
    }
    o << "],\n   \"species\":[";
    {
        std::vector<std::pair<std::string, const species_agg *>> sp;
        for( const auto &kv : s.species ) {
            sp.emplace_back( kv.first, &kv.second );
        }
        std::stable_sort( sp.begin(), sp.end(), []( const auto & a, const auto & b ) {
            return a.second->instr != b.second->instr ? a.second->instr > b.second->instr :
                   work_of( a.second->ops ) > work_of( b.second->ops );
        } );
        for( size_t i = 0; i < sp.size(); ++i ) {
            const species_agg &a = *sp[i].second;
            o << ( i ? "," : "" ) << "\n    {\"species\":" << json_str( sp[i].first ) << ",\"monster_turns\":" <<
              a.turns << ",\"special_attacks\":" << a.special_attacks << ",\"time_ns\":" << a.time_ns <<
              ",\"instructions\":" << a.instr << ",\"work_ops\":" << work_of( a.ops ) << ",\"ops\":";
            write_ops_object( o, a.ops );
            o << "}";
        }
    }
    o << "]}";

    // commands
    o << ",\n  \"commands\":[";
    for( size_t i = 0; i < s.commands.size(); ++i ) {
        const command_rec &c = s.commands[i];
        o << ( i ? "," : "" ) << "\n   {\"command\":" << json_str( c.name ) << ",\"turns\":" << c.turns <<
          ",\"time_ns\":" << c.time_ns << ",\"instructions\":" << c.instr << ",\"totals\":";
        write_ops_object( o, c.m.op_totals() );
        o << ",\"stages\":";
        write_stages( o, c.m );
        o << "}";
    }
    o << "]\n}\n";

    const std::string out = o.str();
    if( const char *dir = std::getenv( "CATA_CENSUS_OUT" ) ) {
        std::string base = std::string( dir ) + "/" + s.scene_name;
        std::ofstream( base + ".json" ) << out;
        std::ofstream csv( base + ".csv" );
        csv << "scope,stage,operation,count,time_ns,instructions\n";
        write_csv_rows( csv, "scene", s.m );
        for( const command_rec &c : s.commands ) {
            write_csv_rows( csv, "command:" + c.name, c.m );
        }
    }
    return out;
}

const char *op_name( op o )
{
    return op_names[static_cast<int>( o )];
}

const char *stage_name( stage s )
{
    return stage_names[static_cast<int>( s )];
}

bool instructions_available()
{
    instr().read();
    return instr().ok;
}

} // namespace op_census

// ---- allocation counting (census builds only) ----------------------------
// gcc sees these replacements free memory that other code in this file got from
// operator new, which is exactly what they are meant to do
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
// Main-thread counts go through t_row like every other op. Replacing the global
// allocation functions is the only way to see allocations made inside the
// standard library; the replacements call malloc/free exactly as the default ones do.

namespace
{
void *census_alloc( std::size_t n )
{
    if( op_census::t_row != nullptr ) {
        op_census::t_row[static_cast<int>( op_census::op::heap_alloc )] += 1;
        op_census::t_row[static_cast<int>( op_census::op::heap_bytes )] += n;
    }
    // NOLINTNEXTLINE(cata-no-malloc)
    void *p = std::malloc( n ? n : 1 );
    return p;
}
void *census_alloc_aligned( std::size_t n, std::size_t al )
{
    if( op_census::t_row != nullptr ) {
        op_census::t_row[static_cast<int>( op_census::op::heap_alloc )] += 1;
        op_census::t_row[static_cast<int>( op_census::op::heap_bytes )] += n;
    }
    void *p = nullptr;
    if( al < sizeof( void * ) ) {
        al = sizeof( void * );
    }
    if( posix_memalign( &p, al, n ? n : 1 ) != 0 ) {
        return nullptr;
    }
    return p;
}
} // namespace

void *operator new( std::size_t n )
{
    void *p = census_alloc( n );
    if( !p ) {
        throw std::bad_alloc();
    }
    return p;
}
void *operator new[]( std::size_t n )
{
    void *p = census_alloc( n );
    if( !p ) {
        throw std::bad_alloc();
    }
    return p;
}
void *operator new( std::size_t n, const std::nothrow_t & ) noexcept
{
    return census_alloc( n );
}
void *operator new[]( std::size_t n, const std::nothrow_t & ) noexcept
{
    return census_alloc( n );
}
void *operator new( std::size_t n, std::align_val_t al )
{
    void *p = census_alloc_aligned( n, static_cast<std::size_t>( al ) );
    if( !p ) {
        throw std::bad_alloc();
    }
    return p;
}
void *operator new[]( std::size_t n, std::align_val_t al )
{
    void *p = census_alloc_aligned( n, static_cast<std::size_t>( al ) );
    if( !p ) {
        throw std::bad_alloc();
    }
    return p;
}
void *operator new( std::size_t n, std::align_val_t al, const std::nothrow_t & ) noexcept
{
    return census_alloc_aligned( n, static_cast<std::size_t>( al ) );
}
void *operator new[]( std::size_t n, std::align_val_t al, const std::nothrow_t & ) noexcept
{
    return census_alloc_aligned( n, static_cast<std::size_t>( al ) );
}
// NOLINTBEGIN(cata-no-malloc)
void operator delete( void *p ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p ) noexcept
{
    std::free( p );
}
void operator delete( void *p, std::size_t ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p, std::size_t ) noexcept
{
    std::free( p );
}
void operator delete( void *p, const std::nothrow_t & ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p, const std::nothrow_t & ) noexcept
{
    std::free( p );
}
void operator delete( void *p, std::align_val_t ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p, std::align_val_t ) noexcept
{
    std::free( p );
}
void operator delete( void *p, std::size_t, std::align_val_t ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p, std::size_t, std::align_val_t ) noexcept
{
    std::free( p );
}
void operator delete( void *p, std::align_val_t, const std::nothrow_t & ) noexcept
{
    std::free( p );
}
void operator delete[]( void *p, std::align_val_t, const std::nothrow_t & ) noexcept
{
    std::free( p );
}
// NOLINTEND(cata-no-malloc)

#endif // CATA_OP_CENSUS
