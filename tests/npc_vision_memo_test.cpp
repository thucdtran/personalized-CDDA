// Personal fork: the NPC vision memo (src/npc_vision_memo.h, kill switch
// CATA_NO_NPC_VISION_MEMO=1) must give exactly what the original code gives.
//
// 1. Answers: inside a memo scope, every NPC's get_vision_threshold and
//    sight_range at many light levels, and monster::attitude towards it for
//    every monster, are bit-identical to the answers with no scope.
// 2. Game: a hall of NPCs (night vision traits, light amp head rig, damaged
//    eyes, mutations monsters react to, hostile NPCs) with monsters outside and
//    coming in through a gap, by day, at dusk and at night, played from the same
//    seed with the memo off, on, on with Verify caches, and flipped through the
//    perf switch registry mid-run. Every NPC's position, hp, moves, attitude,
//    danger assessment, combat memory, target, friend count, every monster's
//    position, hp and attitude to the avatar, and the next random number, after
//    every turn, must match.

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "avatar.h"
#include "cache_verify.h"
#include "calendar.h"
#include "cata_catch.h"
#include "character.h"
#include "creature.h"
#include "game.h"
#include "map.h"
#include "monster.h"
#include "mtype.h"
#include "npc.h"
#include "npc_vision_memo.h"
#include "npc_vision_scene.h"
#include "options_helpers.h"
#include "perf_switches.h"
#include "rng.h"
#include "scent_map.h"
#include "sounds.h"
#include "weather.h"

static const limb_score_id limb_score_night_vis( "night_vis" );

static const mtype_id mon_tindalos( "mon_tindalos" );

namespace
{

struct memo_mode {
    explicit memo_mode( bool on ) : old( npc_vision_memo::enabled ) {
        npc_vision_memo::enabled = on;
    }
    ~memo_mode() {
        npc_vision_memo::enabled = old;
    }
    memo_mode( const memo_mode & ) = delete;
    memo_mode &operator=( const memo_mode & ) = delete;
    bool old;
};

uint64_t mix( uint64_t h, int64_t v )
{
    return ( h ^ static_cast<uint64_t>( v ) ) * 1099511628211ULL;
}

uint64_t mix_f( uint64_t h, float f )
{
    uint32_t bits;
    std::memcpy( &bits, &f, sizeof( bits ) );
    return mix( h, bits );
}

uint64_t mix_point( uint64_t h, const tripoint_abs_ms &p )
{
    return mix( mix( mix( h, p.x() ), p.y() ), p.z() );
}

uint64_t mix_str( uint64_t h, const std::string &s )
{
    for( const char ch : s ) {
        h = mix( h, ch );
    }
    return mix( h, -7 );
}

uint64_t digest_world()
{
    uint64_t h = 14695981039346656037ULL;
    const avatar &u = get_avatar();
    for( npc &guy : g->all_npcs() ) {
        h = mix( mix_point( h, guy.pos_abs() ), guy.get_hp() );
        h = mix( mix( h, guy.get_moves() ), static_cast<int64_t>( guy.get_attitude() ) );
        h = mix_f( mix_f( h, guy.danger_assessment() ), guy.mem_combat.assess_enemy );
        h = mix_f( mix_f( h, guy.mem_combat.assess_ally ), guy.mem_combat.my_health );
        h = mix( mix( h, guy.mem_combat.panic ), guy.mem_combat.swarm_count );
        h = mix( h, static_cast<int64_t>( guy.get_cached_friends().size() ) );
        const Creature *target = guy.current_target();
        h = target ? mix_point( h, target->pos_abs() ) : mix( h, -1 );
        h = mix_str( h, guy.get_intention().goal );
        h = mix( h, static_cast<int64_t>( guy.path.size() ) );
        h = mix( h, guy.is_dead() ? 1 : 0 );
    }
    for( monster &m : g->all_monsters() ) {
        h = mix( mix_point( h, m.pos_abs() ), m.get_hp() );
        h = mix( h, static_cast<int64_t>( m.attitude( &u ) ) );
    }
    // the next random number, without drawing it
    cata_default_random_engine peek = rng_get_engine();
    h = mix( h, static_cast<int64_t>( peek() ) );
    return mix( h, static_cast<int64_t>( g->num_creatures() ) );
}

enum class flip_kind { none, registry };

std::vector<uint64_t> play( const time_point &when, const int turns, const bool memo,
                            const flip_kind flip, const unsigned seed )
{
    const memo_mode mode( memo );
    rng_set_engine_seed( seed );
    g->new_game = false;
    sounds::reset_sounds();
    sounds::reset_markers();
    get_scent().reset();
    set_time( when );
    npc_vision_scene::options o;
    o.npcs = 24;
    o.monsters = 30;
    o.open_door = true;
    o.variety = true;
    npc_vision_scene::build( o );
    rng_set_engine_seed( seed );
    get_weather().set_nextweather( calendar::turn );
    get_weather().update_weather();
    rng_set_engine_seed( seed );
    perf_switches::entry *e = flip == flip_kind::registry ?
                              perf_switches::find( "CATA_NO_NPC_VISION_MEMO" ) : nullptr;
    std::vector<uint64_t> out;
    for( int t = 0; t < turns; ++t ) {
        if( e != nullptr && ( t == turns / 3 || t == 2 * turns / 3 ) ) {
            REQUIRE( perf_switches::set( *e, e->get() ? 0 : 1 ) );
        }
        npc_vision_scene::keep_avatar();
        try {
            g->do_turn();
        } catch( const std::runtime_error & ) {
        }
        out.push_back( digest_world() );
    }
    if( e != nullptr ) {
        perf_switches::reset_all();
    }
    clear_creatures();
    clear_npcs();
    return out;
}

void compare( const std::vector<uint64_t> &ref, const std::vector<uint64_t> &run )
{
    REQUIRE( ref.size() == run.size() );
    for( size_t t = 0; t < ref.size(); ++t ) {
        if( ref[t] != run[t] ) {
            FAIL_CHECK( "diverges after turn " << t );
            return;
        }
    }
}

} // namespace

TEST_CASE( "npc_vision_memo_answers_match", "[npc_vision][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    rng_set_engine_seed( 99 );
    npc_vision_scene::options o;
    o.npcs = 24;
    o.monsters = 30;
    o.open_door = true;
    o.variety = true;
    o.tindalos = true;
    const memo_mode on( true );
    int compared = 0;
    int distinct_thresholds = 0;
    // the hound ignores the NPCs with TINDALOS_IGNORE (an ignored_by mutation) only
    int tindalos_ignores = 0;
    int tindalos_other = 0;
    for( const time_point &when : {
             calendar::turn_zero + 3_days + 12_hours,
             sunset( calendar::turn_zero + 3_days ),
             calendar::turn_zero + 3_days + 23_hours
         } ) {
        set_time( when );
        npc_vision_scene::build( o );
        map &here = get_map();
        const float lights[] = { 0.0f, 0.5f, 1.0f, LIGHT_AMBIENT_MINIMAL, LIGHT_AMBIENT_LOW, 7.0f,
                                 LIGHT_AMBIENT_LIT, 40.0f, default_daylight_level(), 100.0f
                               };
        std::vector<float> seen;
        bool damaged_eyes = false;
        for( npc &guy : g->all_npcs() ) {
            damaged_eyes |= guy.get_limb_score( limb_score_night_vis ) < 1.0f;
            const float self = here.ambient_light_at( guy.pos_bub() );
            // no scope: the original answers
            std::vector<float> ref_thr;
            std::vector<int> ref_sight;
            std::vector<int> ref_att;
            for( const float l : lights ) {
                ref_thr.push_back( guy.get_vision_threshold( l ) );
                ref_sight.push_back( guy.sight_range( l ) );
            }
            ref_thr.push_back( guy.get_vision_threshold( self ) );
            for( monster &m : g->all_monsters() ) {
                ref_att.push_back( static_cast<int>( m.attitude( &guy ) ) );
                if( m.type->id == mon_tindalos ) {
                    ( ref_att.back() == MATT_IGNORE ? tindalos_ignores : tindalos_other ) += 1;
                }
            }
            if( std::find( seen.begin(), seen.end(), ref_thr.back() ) == seen.end() ) {
                seen.push_back( ref_thr.back() );
            }
            // twice inside one scope: filled, then remembered
            npc_vision_memo::scope memo( guy );
            for( int pass = 0; pass < 2; ++pass ) {
                size_t i = 0;
                for( const float l : lights ) {
                    const float thr = guy.get_vision_threshold( l );
                    CHECK( std::memcmp( &thr, &ref_thr[i], sizeof( float ) ) == 0 );
                    CHECK( guy.sight_range( l ) == ref_sight[i] );
                    ++i;
                    ++compared;
                }
                const float thr = guy.get_vision_threshold( self );
                CHECK( std::memcmp( &thr, &ref_thr[i], sizeof( float ) ) == 0 );
                size_t j = 0;
                for( monster &m : g->all_monsters() ) {
                    CHECK( static_cast<int>( m.attitude( &guy ) ) == ref_att[j++] );
                }
            }
            REQUIRE( npc_vision_memo::for_( &guy ) != nullptr );
            CHECK( npc_vision_memo::for_( &guy )->have_range );
        }
        CHECK( npc_vision_memo::active == nullptr );
        // the scene covers damaged eyes and differing night vision
        CHECK( damaged_eyes );
        distinct_thresholds += static_cast<int>( seen.size() );
        clear_creatures();
        clear_npcs();
    }
    CHECK( tindalos_ignores > 0 );
    CHECK( tindalos_other > 0 );
    CHECK( compared > 500 );
    CHECK( distinct_thresholds > 6 );
}

TEST_CASE( "npc_vision_memo_same_game", "[npc_vision][perf_equivalence]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    const int turns = 45;
    const unsigned seed = 5151;
    const time_point day = calendar::turn_zero + 3_days + 12_hours;
    const time_point dusk = sunset( calendar::turn_zero + 3_days );
    const time_point night = calendar::turn_zero + 3_days + 23_hours;
    for( const time_point &when : {
             day, dusk, night
         } ) {
        CAPTURE( to_string( when ) );
        // warm-up: the first scene of a process carries lazily built state
        play( when, turns, false, flip_kind::none, seed );
        const std::vector<uint64_t> ref = play( when, turns, false, flip_kind::none, seed );
        const std::vector<uint64_t> ref2 = play( when, turns, false, flip_kind::none, seed );
        // the scene must replay identically, or the comparison means nothing
        size_t first_diff = 0;
        while( first_diff < ref.size() && ref[first_diff] == ref2[first_diff] ) {
            ++first_diff;
        }
        CAPTURE( first_diff );
        REQUIRE( ref == ref2 );
        INFO( "memo on" );
        compare( ref, play( when, turns, true, flip_kind::none, seed ) );
        INFO( "memo flipped mid-run through the registry" );
        compare( ref, play( when, turns, true, flip_kind::registry, seed ) );
        compare( ref, play( when, turns, false, flip_kind::registry, seed ) );
        INFO( "memo on, Verify caches" );
        {
            perf_switches::entry *v = perf_switches::find( "CATA_VERIFY_CACHES" );
            REQUIRE( v != nullptr );
            REQUIRE( perf_switches::set( *v, 1 ) );
            cache_verify::reset_counts();
            const std::vector<uint64_t> verified = play( when, turns, true, flip_kind::none, seed );
            const long mismatches = cache_verify::count( "NPC vision memo", "vision range" ) +
                                    cache_verify::count( "NPC vision memo", "sight_range" ) +
                                    cache_verify::count( "NPC vision memo", "relation mutations" );
            const long checks = cache_verify::check_count();
            perf_switches::reset_all();
            CAPTURE( cache_verify::summary() );
            CHECK( mismatches == 0 );
            CHECK( checks > 1000 );
            compare( ref, verified );
        }
    }
}

// The verify check catches a memo kept past a change of its inputs.
TEST_CASE( "npc_vision_memo_verify_catches_stale", "[cache_verify]" )
{
    override_option no_autosave( "AUTOSAVE", "false" );
    set_time( calendar::turn_zero + 3_days + 23_hours );
    npc_vision_scene::options o;
    o.npcs = 1;
    o.monsters = 0;
    npc_vision_scene::build( o );
    npc *found = nullptr;
    for( npc &n : g->all_npcs() ) {
        found = &n;
    }
    REQUIRE( found != nullptr );
    npc &guy = *found;
    const memo_mode on( true );
    perf_switches::entry *v = perf_switches::find( "CATA_VERIFY_CACHES" );
    REQUIRE( v != nullptr );
    REQUIRE( perf_switches::set( *v, 1 ) );
    cache_verify::reset_counts();
    {
        npc_vision_memo::scope memo( guy );
        const float before = guy.get_vision_threshold( 1.0f );
        guy.get_vision_threshold( 1.0f );
        CHECK( cache_verify::mismatch_count() == 0 );
        // night vision changes behind the memo's back
        guy.set_mutation( trait_id( "NIGHTVISION3" ) );
        guy.recalc_sight_limits();
        CHECK( guy.get_vision_threshold( 1.0f ) == before );
        CHECK( cache_verify::count( "NPC vision memo", "vision range" ) > 0 );
        // invalidate() lets go
        memo.invalidate();
        CHECK( guy.get_vision_threshold( 1.0f ) != before );
    }
    perf_switches::reset_all();
    cache_verify::reset_counts();
    clear_npcs();
}
