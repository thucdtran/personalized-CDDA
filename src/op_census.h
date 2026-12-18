#pragma once
#ifndef CATA_SRC_OP_CENSUS_H
#define CATA_SRC_OP_CENSUS_H

/**
 * Operation census (personal fork perf tooling): named counters at the key
 * operations of a game turn, per turn stage, with time and (where the OS lets
 * us) retired instructions per stage, per-monster distributions and per-command
 * totals. See tools/perf/TURN_ANATOMY.md.
 *
 * Compile-time opt-in: `make OP_CENSUS=1` writes src/op_census_config.h, which
 * defines CATA_OP_CENSUS. Without it every macro below expands to nothing, so
 * normal builds carry no code and no data for it.
 *
 * Never changes the game: counting reads no game state it could change, draws no
 * random numbers and allocates only outside counted scopes' game objects. The
 * [op_census] tests check that a seed gives the same world with counting on and
 * off, and the same counts twice.
 */

#if defined(__has_include)
#  if __has_include("op_census_config.h")
#    include "op_census_config.h"
#  endif
#endif

#if defined(CATA_OP_CENSUS)

#include <cstdint>
#include <string>

#include "op_census_ops.h"

class monster;

namespace op_census
{

enum class op : int {
#define CATA_OP_CENSUS_ENUM( name, desc ) name,
    CATA_OP_CENSUS_OPS( CATA_OP_CENSUS_ENUM )
#undef CATA_OP_CENSUS_ENUM
    num
};

enum class stage : int {
#define CATA_OP_CENSUS_ENUM( name, desc ) name,
    CATA_OP_CENSUS_STAGES( CATA_OP_CENSUS_ENUM )
#undef CATA_OP_CENSUS_ENUM
    num
};

constexpr int num_ops = static_cast<int>( op::num );
constexpr int num_stages = static_cast<int>( stage::num );

// Points at the current stage's row of counters while counting on this thread,
// else nullptr (other threads, counting off).
extern thread_local uint64_t *t_row;

inline void add( op o, uint64_t n = 1 )
{
    if( t_row != nullptr ) {
        t_row[static_cast<int>( o )] += n;
    }
}

/** Counting on or off (census builds start with it on; env CATA_OP_CENSUS=0 turns it off). */
void set_enabled( bool on );
bool enabled();

/** Make the current stage @p s; returns the previous one. Records time and instructions. */
int switch_stage( int s );

class stage_scope
{
    public:
        explicit stage_scope( stage s ) : prev( switch_stage( static_cast<int>( s ) ) ) {}
        ~stage_scope() {
            switch_stage( prev );
        }
        stage_scope( const stage_scope & ) = delete;
        stage_scope &operator=( const stage_scope & ) = delete;
    private:
        int prev;
};

/** Around game::do_turn: per-turn records. */
class turn_scope
{
    public:
        turn_scope();
        ~turn_scope();
        turn_scope( const turn_scope & ) = delete;
        turn_scope &operator=( const turn_scope & ) = delete;
    private:
        int prev;
};

/**
 * Redundancy probes: counts @p distinct the first time key (a, b, c, d) is seen in
 * this turn, and @p repeat when key was also seen last turn (pass op::num to skip).
 */
void note_key( op distinct, op repeat, uint64_t a, uint64_t b, uint64_t c, uint64_t d );
/** A position as one key word. */
inline uint64_t pack( int x, int y, int z )
{
    return ( static_cast<uint64_t>( static_cast<uint32_t>( x ) & 0xfffffU ) << 40 ) |
           ( static_cast<uint64_t>( static_cast<uint32_t>( y ) & 0xfffffU ) << 20 ) |
           ( static_cast<uint64_t>( static_cast<uint32_t>( z ) & 0xfffffU ) );
}

/** Around one monster's turn in monmove(): per-monster distributions. */
void monster_begin( const monster &m );
void monster_end( const monster &m );

/**
 * Scenes and commands (driven by tests/perf_census_test.cpp and the bench scenes).
 * begin_scene resets every counter; end_scene writes <dir>/<name>.json and .csv when
 * CATA_CENSUS_OUT=<dir> is set, and returns the JSON text either way.
 */
void begin_scene( const std::string &name );
std::string end_scene();
bool scene_open();

/** A command scope: everything until end_command is attributed to it, turns included. */
void begin_command( const std::string &name );
void end_command();

/** Total of one op since begin_scene, all stages. */
uint64_t total( op o );
/** Deterministic counts only (no time, instructions or allocations), for tests. */
std::string counts_signature();

const char *op_name( op o );
const char *stage_name( stage s );
/** Whether retired-instruction counts are available on this machine. */
bool instructions_available();

} // namespace op_census

#define CATA_OP_COUNT( name ) ::op_census::add( ::op_census::op::name )
#define CATA_OP_ADD( name, n ) ::op_census::add( ::op_census::op::name, static_cast<uint64_t>( n ) )
#define CATA_OP_STAGE_CAT2( a, b ) a##b
#define CATA_OP_STAGE_CAT( a, b ) CATA_OP_STAGE_CAT2( a, b )
#define CATA_OP_STAGE( name ) \
    ::op_census::stage_scope CATA_OP_STAGE_CAT( op_census_stage_, __LINE__ )( ::op_census::stage::name )
#define CATA_OP_TURN() ::op_census::turn_scope op_census_turn_scope
#define CATA_OP_KEY( distinct, repeat, a, b, c, d ) \
    ::op_census::note_key( ::op_census::op::distinct, ::op_census::op::repeat, \
                           static_cast<uint64_t>( a ), static_cast<uint64_t>( b ), \
                           static_cast<uint64_t>( c ), static_cast<uint64_t>( d ) )
#define CATA_OP_MONSTER_BEGIN( m ) ::op_census::monster_begin( m )
#define CATA_OP_MONSTER_END( m ) ::op_census::monster_end( m )
#define CATA_OP_ONLY( ... ) __VA_ARGS__

#else // !CATA_OP_CENSUS

#define CATA_OP_COUNT( name ) static_cast<void>( 0 )
#define CATA_OP_ADD( name, n ) static_cast<void>( 0 )
#define CATA_OP_STAGE( name ) static_cast<void>( 0 )
#define CATA_OP_TURN() static_cast<void>( 0 )
#define CATA_OP_KEY( distinct, repeat, a, b, c, d ) static_cast<void>( 0 )
#define CATA_OP_MONSTER_BEGIN( m ) static_cast<void>( 0 )
#define CATA_OP_MONSTER_END( m ) static_cast<void>( 0 )
#define CATA_OP_ONLY( ... )

#endif // CATA_OP_CENSUS

#endif // CATA_SRC_OP_CENSUS_H
