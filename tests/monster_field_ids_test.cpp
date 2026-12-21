#include <functional>
#include <string>
#include <vector>

#include "calendar.h"
#include "cata_catch.h"
#include "coordinates.h"
#include "effect.h"
#include "field_perf.h"
#include "map.h"
#include "map_helpers.h"
#include "map_helpers_tests.h"
#include "monster.h"
#include "rng.h"
#include "rng_snapshot.h"
#include "string_formatter.h"
#include "type_id.h"

// Personal fork: CATA_NO_MONSTER_FIELD_IDS (tools/perf/SWITCHES.md, Fields).

namespace
{
// A zombie standing in one field for a few turns: its hp, moves and effects, what
// is left of the field, and the next number of the world engine.
std::string zombie_in_field( const std::string &field, const int intensity )
{
    static const tripoint_bub_ms where{ 5, 5, 0 };
    clear_map_without_vision();
    map &here = get_map();
    rng_set_engine_seed( 4242 );
    const field_type_id type( field );
    here.add_field( where, type, intensity );
    monster &zombie = spawn_test_monster( "mon_zombie", where );
    std::string out;
    for( int turn = 0; turn < 6; ++turn ) {
        here.creature_in_field( zombie );
        out += string_format( "hp %d moves %d intensity %d effects", zombie.get_hp(),
                              zombie.get_moves(), here.get_field_intensity( where, type ) );
        for( const std::reference_wrapper<const effect> &e : zombie.get_effects() ) {
            out += " " + e.get().get_id().str() + ":" + std::to_string( to_turns<int>
                    ( e.get().get_duration() ) );
        }
        out += "\n";
    }
    // NOLINTNEXTLINE(cata-determinism)
    cata_default_random_engine next = rng_snapshot_engines().world;
    out += "next " + std::to_string( next() ) + "\n";
    return out;
}
} // namespace

TEST_CASE( "monster_field_ids_same_effects", "[monster][field][load_equivalence]" )
{
    const bool was = field_perf::monster_field_ids;
    const rng_engines_snapshot start = rng_snapshot_engines();
    const std::vector<std::string> fields = {
        "fd_acid", "fd_sap", "fd_sludge", "fd_fire", "fd_smoke", "fd_tear_gas", "fd_relax_gas",
        "fd_dazzling", "fd_toxic_gas", "fd_nuke_gas", "fd_flame_burst", "fd_electricity",
        "fd_fatigue", "fd_incendiary", "fd_fungal_haze", "fd_fungicidal_gas", "fd_insecticidal_gas",
        "fd_blood"
    };
    // Blood does nothing to a zombie: the others mostly do, so their runs differ from it.
    std::vector<std::string> baseline;
    field_perf::monster_field_ids = false;
    for( int intensity = 1; intensity <= 3; ++intensity ) {
        baseline.push_back( zombie_in_field( "fd_blood", intensity ) );
    }
    int changed = 0;
    for( const std::string &field : fields ) {
        for( int intensity = 1; intensity <= 3; ++intensity ) {
            CAPTURE( field, intensity );
            field_perf::monster_field_ids = false;
            const std::string slow = zombie_in_field( field, intensity );
            field_perf::monster_field_ids = true;
            const std::string fast = zombie_in_field( field, intensity );
            CHECK( fast == slow );
            if( slow != baseline[intensity - 1] ) {
                ++changed;
            }
        }
    }
    field_perf::monster_field_ids = was;
    rng_restore_engines( start );
    // Most of these fields do something to a zombie, so the comparison means something.
    CHECK( changed > 10 );
}
