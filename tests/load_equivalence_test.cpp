// Equivalence checks for data-loading speedups: each test compares a faster
// loading path against the slower computation it replaced, on the loaded data.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ammo.h"
#include "build_reqs.h"
#include "calendar.h"
#include "background_load.h"
#include "construction.h"
#include "cata_catch.h"
#include "condition.h"
#include "debug.h"
#include "fault.h"
#include "game.h"
#include "generic_factory.h"
#include "dialogue_helpers.h"
#include "flexbuffer_json.h"
#include "iexamine_actors.h"
#include "init.h"
#include "item.h"
#include "item_factory.h"
#include "item_factory_perf.h"
#include "itype.h"
#include "item_group.h"
#include "item_pocket_perf.h"
#include "iuse.h"
#include "json_loader.h"
#include "load_perf.h"
#include "load_cache.h"
#include "mapdata.h"
#include "mapgen.h"
#include "mapgen_functions.h"
#include "mapgen_parameter.h"
#include "mapgen_perf.h"
#include "mapgendata.h"
#include "options.h"
#include "path_info.h"
#include "cata_utility.h"
#include "filesystem.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "rng.h"
#include "rng_snapshot.h"
#include "trait_group.h"
#include "type_id.h"
#include "magic.h"
#include "monstergenerator.h"
#include "mtype.h"
#include "veh_type.h"
#include "vehicle.h"
#include "wound.h"

// get_changed_ids_from_update() runs mapgen in census mode: it skips pieces that only
// place items, doesn't evaluate parameter defaults whose values are given, and takes
// the only entry of single-entry nested lists without a random draw.  Run every
// blueprint with every parameter set it uses both ways, from the same RNG state, and
// require the same terrain and furniture census.  Census runs that still draw random
// numbers make a genuinely random choice; a normal run draws more numbers before it,
// so those are only counted, not compared.
TEST_CASE( "blueprint_census_ignores_item_pieces", "[mapgen][recipe][load_equivalence]" )
{
    int compared = 0;
    int random = 0;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        if( !r.is_blueprint() || r.get_blueprint().is_empty() ) {
            continue;
        }
        std::vector<mapgen_arguments> arg_sets;
        for( const auto &reqs : r.blueprint_build_reqs().reqs_by_parameters ) {
            arg_sets.push_back( reqs.first );
        }
        if( arg_sets.empty() ) {
            arg_sets.emplace_back();
        }
        for( const mapgen_arguments &args : arg_sets ) {
            CAPTURE( r.ident().str(), r.get_blueprint().str() );
            {
                const unsigned int seed = 12345u;
                rng_set_engine_seed( seed );
                const auto with_items = get_changed_ids_from_update( r.get_blueprint(), args,
                                        ter_str_id( "t_dirt" ).id(), true );
                rng_set_engine_seed( seed );
                const rng_state_snapshot before = rng_snapshot_state();
                const auto without_items = get_changed_ids_from_update( r.get_blueprint(), args,
                                           ter_str_id( "t_dirt" ).id(), false );
                if( !( rng_snapshot_state() == before ) ) {
                    ++random;
                    continue;
                }
                CHECK( with_items.first == without_items.first );
                CHECK( with_items.second == without_items.second );
                ++compared;
            }
        }
    }
    CHECK( compared > 100 );
    WARN( "census compared with full mapgen: " << compared << ", random: " << random );
}

// Item_factory::finalize_item_blacklist() now removes the recipes for blacklisted and
// migrated items in one pass each instead of one pass per item; none may remain.
TEST_CASE( "no_recipes_for_blacklisted_or_migrated_items", "[recipe][load_equivalence]" )
{
    int checked = 0;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        CAPTURE( r.ident().str(), r.result().str() );
        CHECK_FALSE( item_is_blacklisted( r.result() ) );
        if( !r.obsolete ) {
            CHECK( item_controller->migrate_id( r.result() ) == r.result() );
        }
        ++checked;
    }
    CHECK( checked > 1000 );
}

namespace
{

// The per-ammo-type search that ammunition_type::check_consistency() used before
// ammotypes_in_use() was computed once.
bool something_fires_old_way( const ammotype &id )
{
    const std::vector<const itype *> users = Item_factory::find( [&]( const itype & t ) {
        item maybe_ammo_user( t.get_id() );
        return maybe_ammo_user.ammo_types().count( id ) ||
               ( t.mod && t.mod->ammo_modifier.count( id ) );
    } );
    if( !users.empty() ) {
        return true;
    }
    const auto mortar_fires = []( const auto & ter_furn, const ammotype & ammo ) {
        if( !ter_furn.has_examine( "mortar" ) ) {
            return false;
        }
        for( const auto &examiner : ter_furn.get_examine() ) {
            const mortar_examine_actor *actor =
                dynamic_cast<const mortar_examine_actor *>( examiner.get() );
            if( actor ) {
                for( const ammotype &some_ammo : actor->get_ammotypes() ) {
                    if( some_ammo == ammo ) {
                        return true;
                    }
                }
            }
        }
        return false;
    };
    for( const ter_t &t : mapdata::terrain_data.get_all() ) {
        if( mortar_fires( t, id ) ) {
            return true;
        }
    }
    for( const furn_t &f : mapdata::furniture_data.get_all() ) {
        if( mortar_fires( f, id ) ) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE( "ammotypes_in_use_matches_per_type_search", "[ammo][load_equivalence]" )
{
    const std::set<ammotype> in_use = ammunition_type::ammotypes_in_use();
    // Every ammo type some item belongs to, plus everything reported in use.
    std::set<ammotype> candidates = in_use;
    for( const itype *t : item_controller->all() ) {
        if( t->ammo ) {
            candidates.insert( t->ammo->type );
        }
    }
    REQUIRE( candidates.size() > in_use.size() );
    for( const ammotype &id : candidates ) {
        CAPTURE( id.str() );
        CHECK( in_use.count( id ) == ( something_fires_old_way( id ) ? 1u : 0u ) );
    }
}

namespace
{

template<typename T>
T read_value( const std::string &json )
{
    T ret;
    JsonValue jv = json_loader::from_string( json );
    ret.deserialize( jv );
    return ret;
}

template<typename T>
bool fails_to_read( const std::string &json )
{
    try {
        read_value<T>( json );
    } catch( const JsonError & ) {
        return true;
    }
    return false;
}

} // namespace

// value_or_var skips alternatives that cannot match before trying them; every JSON
// shape must still resolve to the same alternative, value, and errors.
TEST_CASE( "value_or_var_alternatives_resolve_as_before", "[dialogue][load_equivalence]" )
{
    using dbl_vov = value_or_var<double, eoc_math>;
    using dur_vov = value_or_var<time_duration, eoc_math>;

    SECTION( "constants" ) {
        const dbl_vov d = read_value<dbl_vov>( "3.5" );
        REQUIRE( std::holds_alternative<double>( d.val ) );
        CHECK( std::get<double>( d.val ) == 3.5 );

        const dur_vov from_string = read_value<dur_vov>( R"("2 hours")" );
        REQUIRE( std::holds_alternative<time_duration>( from_string.val ) );
        CHECK( std::get<time_duration>( from_string.val ) == 2_hours );

        const dur_vov from_int = read_value<dur_vov>( "30" );
        REQUIRE( std::holds_alternative<time_duration>( from_int.val ) );
        CHECK( std::get<time_duration>( from_int.val ) == time_duration::from_turns( 30 ) );

        const dur_vov infinite = read_value<dur_vov>( R"("infinite")" );
        REQUIRE( std::holds_alternative<time_duration>( infinite.val ) );
        CHECK( std::get<time_duration>( infinite.val ) ==
               time_duration::from_turns( calendar::INDEFINITELY_LONG ) );
    }

    SECTION( "variables" ) {
        for( const std::string var : {
                 "u_val", "npc_val", "global_val", "var_val", "context_val"
             } ) {
            CAPTURE( var );
            const dbl_vov d = read_value<dbl_vov>( "{\"" + var + "\": \"foo\", \"default\": 2}" );
            REQUIRE( std::holds_alternative<var_info>( d.val ) );
            CHECK( std::get<var_info>( d.val ).name == "foo" );
            REQUIRE( d.default_val.has_value() );
            CHECK( *d.default_val == 2 );

            const dur_vov t = read_value<dur_vov>( "{\"" + var + "\": \"bar\", \"default\": \"1 h\"}" );
            REQUIRE( std::holds_alternative<var_info>( t.val ) );
            CHECK( std::get<var_info>( t.val ).name == "bar" );
            REQUIRE( t.default_val.has_value() );
            CHECK( *t.default_val == 1_hours );
        }
        const dbl_vov no_default = read_value<dbl_vov>( R"({"u_val": "foo"})" );
        REQUIRE( std::holds_alternative<var_info>( no_default.val ) );
        CHECK( !no_default.default_val.has_value() );
    }

    SECTION( "math" ) {
        const dbl_vov d = read_value<dbl_vov>( R"({"math": ["1 + 2"]})" );
        CHECK( std::holds_alternative<eoc_math>( d.val ) );
        const dur_vov t = read_value<dur_vov>( R"({"math": ["3"]})" );
        CHECK( std::holds_alternative<eoc_math>( t.val ) );
        // Parse the deferred expressions so they don't linger for later tests.
        finalize_conditions();
    }

    SECTION( "invalid values still throw" ) {
        CHECK( fails_to_read<dbl_vov>( R"("text")" ) );
        CHECK( fails_to_read<dbl_vov>( "[1, 2]" ) );
        CHECK( fails_to_read<dbl_vov>( R"({"not_a_var": "x"})" ) );
        CHECK( fails_to_read<dbl_vov>( "true" ) );
        CHECK( fails_to_read<dur_vov>( "1.5" ) );
        CHECK( fails_to_read<dur_vov>( "[1]" ) );
        CHECK( fails_to_read<dur_vov>( R"({"not_a_var": "x"})" ) );
        CHECK( fails_to_read<dur_vov>( R"("not a duration")" ) );
    }
}

namespace
{

template<typename T>
bool same_lists( const std::vector<std::vector<T>> &a, const std::vector<std::vector<T>> &b )
{
    return a == b;
}

} // namespace

// The blueprint census is cached without the turn (load_cache::census_key): a census
// that drew no random numbers must not depend on calendar::turn, in any season.
TEST_CASE( "blueprint_census_independent_of_turn", "[recipe][load_equivalence]" )
{
    const time_point saved_turn = calendar::turn;
    const std::vector<time_point> turns = {
        calendar::turn_zero,
        calendar::start_of_cataclysm,
        calendar::start_of_cataclysm + calendar::season_length() + 3_hours,
        calendar::start_of_cataclysm + 2 * calendar::season_length() + 15_hours,
        calendar::start_of_cataclysm + 3 * calendar::season_length() + 8_hours,
        calendar::start_of_cataclysm + 7 * calendar::season_length() + 2_days,
    };
    int compared = 0;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        if( !r.is_blueprint() || r.get_blueprint().is_empty() ) {
            continue;
        }
        for( const auto &reqs : r.blueprint_build_reqs().reqs_by_parameters ) {
            const mapgen_arguments args( reqs.first );
            CAPTURE( r.ident().str(), load_cache::census_key( r.get_blueprint(), args ) );
            std::optional<load_cache::ter_furn_census> first;
            bool random = false;
            for( const time_point &t : turns ) {
                calendar::turn = t;
                const rng_state_snapshot before = rng_snapshot_state();
                const load_cache::ter_furn_census c = get_changed_ids_from_update( r.get_blueprint(), args );
                if( !( rng_snapshot_state() == before ) ) {
                    random = true;
                    break;
                }
                if( !first ) {
                    first = c;
                } else {
                    CHECK( c == *first );
                }
            }
            if( !random ) {
                ++compared;
            }
        }
    }
    calendar::turn = saved_turn;
    CHECK( compared > 100 );
}

// Faction camp blueprint requirements come from a terrain/furniture census that is
// cached between runs (load_cache).  Every requirement set loaded must equal one built
// from a fresh census, and every cached census must equal a fresh one.  Run this twice
// with the same --user-dir: the second run loads the census from the cache.
TEST_CASE( "blueprint_census_cache_matches_fresh", "[recipe][load_equivalence]" )
{
    REQUIRE( load_cache::current_key().has_value() );
    const std::map<std::string, load_cache::ter_furn_census> on_disk = load_cache::read_census_file();
    int compared_reqs = 0;
    int compared_cached = 0;
    int random = 0;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        if( !r.is_blueprint() || r.get_blueprint().is_empty() ) {
            continue;
        }
        for( const auto &[args, loaded] : r.blueprint_build_reqs().reqs_by_parameters ) {
            CAPTURE( r.ident().str(), load_cache::census_key( r.get_blueprint(), args ) );
            const rng_state_snapshot before = rng_snapshot_state();
            const load_cache::ter_furn_census fresh = get_changed_ids_from_update( r.get_blueprint(), args );
            if( !( rng_snapshot_state() == before ) ) {
                // Depends on the random draw; never cached, recomputed on every load.
                CHECK( on_disk.count( load_cache::census_key( r.get_blueprint(), args ) ) == 0 );
                ++random;
                continue;
            }
            const auto cached = on_disk.find( load_cache::census_key( r.get_blueprint(), args ) );
            if( cached != on_disk.end() ) {
                CHECK( cached->second == fresh );
                ++compared_cached;
            }
            ++compared_reqs;
        }
    }
    CHECK( compared_reqs > 100 );
    // Written at the end of the first load with this data, read on later ones.
    if( std::getenv( "CATA_NO_BLUEPRINT_CACHE" ) == nullptr ) {
        CHECK( compared_cached > 100 );
    }
    WARN( "blueprint parameter sets compared: " << compared_reqs << ", against cache: " <<
          compared_cached << ", random (not cached): " << random );
}

namespace
{

template<typename T>
void describe_lists( const std::vector<std::vector<T>> &lists, std::string &out )
{
    for( const std::vector<T> &alternatives : lists ) {
        out += "[";
        for( const T &c : alternatives ) {
            out += c.to_string() + ";";
        }
        out += "]";
    }
}

} // namespace

// Digest of the final requirements of every blueprint whose census drew no random
// numbers.  Must be the same on a cold run, a warm run (census from the cache) and a
// run with CATA_NO_BLUEPRINT_CACHE=1; compare the printed values.
TEST_CASE( "blueprint_requirements_digest", "[recipe][load_equivalence]" )
{
    std::vector<std::string> lines;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        if( !r.is_blueprint() || r.get_blueprint().is_empty() ) {
            continue;
        }
        for( const auto &[args, reqs] : r.blueprint_build_reqs().reqs_by_parameters ) {
            const rng_state_snapshot before = rng_snapshot_state();
            get_changed_ids_from_update( r.get_blueprint(), args );
            if( !( rng_snapshot_state() == before ) ) {
                continue;
            }
            std::string line = r.ident().str() + " " + load_cache::census_key( r.get_blueprint(), args ) +
                               " t" + std::to_string( reqs.time );
            for( const auto &[skill, level] : reqs.skills ) {
                line += " " + skill.str() + "=" + std::to_string( level );
            }
            for( const auto &[req, n] : reqs.raw_reqs ) {
                line += " " + req.str() + "*" + std::to_string( n );
            }
            describe_lists( reqs.consolidated_reqs.get_tools(), line );
            describe_lists( reqs.consolidated_reqs.get_qualities(), line );
            describe_lists( reqs.consolidated_reqs.get_components(), line );
            lines.push_back( line );
        }
    }
    std::sort( lines.begin(), lines.end() );
    std::string all;
    for( const std::string &l : lines ) {
        all += l + "\n";
    }
    CHECK( lines.size() > 100 );
    WARN( "blueprint requirements digest: " << lines.size() << " sets, " <<
          std::hash<std::string>()( all ) );
}

// The cache key must change whenever an input of the load changes, and come back when
// the change is undone.
TEST_CASE( "load_cache_key_tracks_inputs", "[load_equivalence]" )
{
    const std::optional<std::string> k0 = load_cache::compute_key_now();
    REQUIRE( k0.has_value() );
    CHECK( load_cache::compute_key_now() == k0 );

    SECTION( "options" ) {
        options_manager::cOpt &opt = get_options().get_option( "SKIP_VERIFICATION" );
        const std::string old_value = opt.getValue( true );
        opt.setValue( old_value == "true" ? "false" : "true" );
        CHECK( load_cache::compute_key_now() != k0 );
        opt.setValue( old_value );
        CHECK( load_cache::compute_key_now() == k0 );
    }

    SECTION( "data files" ) {
        const cata_path dir = PATH_INFO::user_dir_path() / "load_cache_key_test";
        REQUIRE( assure_dir_exist( dir ) );
        const cata_path file = dir / "a.json";
        write_to_file( file, []( std::ostream & os ) {
            os << "[]";
        } );
        load_cache::note_data_path( "test", dir );
        const std::optional<std::string> k1 = load_cache::compute_key_now();
        CHECK( k1 != k0 );
        write_to_file( file, []( std::ostream & os ) {
            os << "[ ]";
        } );
        const std::optional<std::string> k2 = load_cache::compute_key_now();
        CHECK( k2 != k1 );
        write_to_file( file, []( std::ostream & os ) {
            os << "[]";
        } );
        CHECK( load_cache::compute_key_now() == k1 );
        write_to_file( dir / "b.txt", []( std::ostream & os ) {
            os << "x";
        } );
        CHECK( load_cache::compute_key_now() != k1 );
        load_cache::pop_data_path_for_testing();
        CHECK( load_cache::compute_key_now() == k0 );
        remove_file( dir / "a.json" );
        remove_file( dir / "b.txt" );
    }
}

// After a load the verification stamp exists (with CATA_NO_STAMP_ERROR_REPLAY=1: only
// after a load without errors), so the next load with the same inputs skips
// verification.  Item types created by verification are recreated on
// a skip; the count printed here must be the same on a cold and a warm run.
TEST_CASE( "verification_stamp_recorded_after_clean_load", "[load_equivalence]" )
{
    if( std::getenv( "CATA_NO_STAMP_ERROR_REPLAY" ) != nullptr && debug_has_error_been_observed() ) {
        WARN( "errors were reported during this run; no stamp is recorded" );
        return;
    }
    if( std::getenv( "CATA_NO_VERIFY_STAMP" ) != nullptr ) {
        return;
    }
    std::vector<std::string> runtime_itypes;
    std::vector<debug_error_record::debugmsg_entry> errors;
    int64_t item_uids_used = -1;
    CHECK( load_cache::verification_stamp_matches( runtime_itypes, errors, item_uids_used ) );
    // Verification makes items, so it uses up item uids; a skip skips as many.
    CHECK( item_uids_used > 0 );
    for( const std::string &id : runtime_itypes ) {
        CHECK( item::type_is_defined( itype_id( id ) ) );
    }
    std::set<std::string> ids;
    for( const itype *t : item_controller->all() ) {
        ids.insert( t->get_id().str() );
    }
    WARN( "item types loaded: " << ids.size() << ", recreated after skipping verification: " <<
          runtime_itypes.size() );
}

namespace
{

template<typename T>
void describe_alternatives( const std::vector<std::vector<T>> &lists, std::string &out )
{
    for( const std::vector<T> &alternatives : lists ) {
        out += "[";
        for( const T &c : alternatives ) {
            out += c.to_string() + ";";
        }
        out += "]";
    }
}

std::string describe_all_requirements()
{
    std::string out;
    for( const auto &[id, req] : requirement_data::all() ) {
        out += id.str() + "{";
        describe_alternatives( req.get_tools(), out );
        describe_alternatives( req.get_qualities(), out );
        describe_alternatives( req.get_components(), out );
        out += "}\n";
    }
    return out;
}

std::string describe_build_reqs( const build_reqs &reqs )
{
    std::string out = "t" + std::to_string( reqs.time );
    for( const auto &[skill, level] : reqs.skills ) {
        out += " " + skill.str() + "=" + std::to_string( level );
    }
    for( const auto &[req, n] : reqs.raw_reqs ) {
        out += " " + req.str() + "*" + std::to_string( n );
    }
    return out;
}

} // namespace

// Wound fixes run requirement_data::finalize() once instead of once per fix
// (wound_perf::one_pass): the passes after the first must change nothing.
TEST_CASE( "requirement_finalize_is_idempotent", "[requirement][load_equivalence]" )
{
    const std::string before = describe_all_requirements();
    requirement_data::finalize();
    const std::string after = describe_all_requirements();
    CHECK( requirement_data::all().size() > 1000 );
    CHECK( before == after );
}

// Remembered blueprint build routes (construction_perf::build_sequence_memo) give the
// same requirements as searching every time.
TEST_CASE( "build_sequence_memo_matches_search", "[recipe][construction][load_equivalence]" )
{
    const bool was = construction_perf::build_sequence_memo;
    int compared = 0;
    for( const auto &p : recipe_dict ) {
        const recipe &r = p.second;
        if( !r.is_blueprint() || r.get_blueprint().is_empty() ) {
            continue;
        }
        for( const auto &reqs : r.blueprint_build_reqs().reqs_by_parameters ) {
            const mapgen_arguments args( reqs.first );
            const load_cache::ter_furn_census census = get_changed_ids_from_update( r.get_blueprint(), args );
            CAPTURE( r.ident().str() );
            construction_perf::build_sequence_memo = false;
            const std::string searched = describe_build_reqs( get_build_reqs_for_furn_ter_ids( census ) );
            construction_perf::build_sequence_memo = true;
            const std::string remembered = describe_build_reqs( get_build_reqs_for_furn_ter_ids( census ) );
            const std::string again = describe_build_reqs( get_build_reqs_for_furn_ter_ids( census ) );
            CHECK( remembered == searched );
            CHECK( again == searched );
            ++compared;
        }
    }
    construction_perf::build_sequence_memo = was;
    CHECK( compared > 100 );
}

// Checking each map piece once and each nested mapgen's terrain once
// (mapgen_perf::check_pieces_once, nested_terrain_memo) reports the same messages.
TEST_CASE( "mapgen_checks_same_messages", "[mapgen][load_equivalence]" )
{
    const bool once_was = mapgen_perf::check_pieces_once;
    const bool memo_was = mapgen_perf::nested_terrain_memo;
    mapgen_perf::check_pieces_once = false;
    mapgen_perf::nested_terrain_memo = false;
    const std::string slow = capture_debugmsg_during( check_mapgen_definitions );
    mapgen_perf::check_pieces_once = true;
    mapgen_perf::nested_terrain_memo = true;
    const std::string fast = capture_debugmsg_during( check_mapgen_definitions );
    mapgen_perf::check_pieces_once = once_was;
    mapgen_perf::nested_terrain_memo = memo_was;
    CHECK( fast == slow );
}

namespace
{
std::string describe_requirement( const requirement_data &req )
{
    std::string out = "{";
    describe_alternatives( req.get_tools(), out );
    describe_alternatives( req.get_qualities(), out );
    describe_alternatives( req.get_components(), out );
    return out + "}";
}

// Everything the fault and wound fix finalizing builds or touches: every requirement set,
// each fix's own requirements, and the messages the load printed.
std::string describe_fix_load()
{
    std::string out = describe_all_requirements();
    for( const fault_fix &fix : faults::all_fixes() ) {
        out += "fault_fix " + fix.id.str() + describe_requirement( fix.get_requirements() ) + "\n";
    }
    std::set<wound_fix_id> wound_fixes;
    for( const wound_type &w : wound_type::get_all() ) {
        wound_fixes.insert( w.fixes.begin(), w.fixes.end() );
    }
    for( const wound_fix_id &fix : wound_fixes ) {
        out += "wound_fix " + fix.str() + describe_requirement( fix->get_requirements() ) + "\n";
    }
    return out;
}

std::string reload_and_describe_fixes()
{
    std::string messages = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    return describe_fix_load() + "messages:\n" + messages;
}
} // namespace

// Fault and wound fixes each ran a pass over every requirement set; now a fix runs one
// only until a pass changes nothing (fault_perf::one_pass, wound_perf::one_pass).  Loads
// the game data again with both off and then on, and compares what they built.
TEST_CASE( "fix_requirement_passes_same_data", "[requirement][load_equivalence]" )
{
    const bool fault_was = fault_perf::one_pass;
    const bool wound_was = wound_perf::one_pass;
    fault_perf::one_pass = false;
    wound_perf::one_pass = false;
    const std::string slow = reload_and_describe_fixes();
    fault_perf::one_pass = true;
    wound_perf::one_pass = true;
    const std::string fast = reload_and_describe_fixes();
    fault_perf::one_pass = fault_was;
    wound_perf::one_pass = wound_was;
    CHECK( faults::all_fixes().size() > 10 );
    CHECK( slow.size() > 100000 );
    CHECK( fast == slow );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 200 ? at - 200 : 0;
        INFO( "first difference near: " << slow.substr( from, 400 ) << "\n---\n" << fast.substr( from,
                400 ) );
        CHECK( false );
    }
}

namespace
{
// Exact, so a float that differs in its last bit shows.
std::string exact( float f )
{
    char buf[64];
    std::snprintf( buf, sizeof( buf ), "%a", static_cast<double>( f ) );
    return buf;
}

void describe_portion( const armor_portion_data &p, std::string &out )
{
    out += "{enc " + std::to_string( p.encumber ) + "/" + std::to_string( p.max_encumber ) +
           " vem " + exact( p.volume_encumber_modifier ) +
           " cov " + std::to_string( p.coverage ) + "/" + std::to_string( p.cover_melee ) + "/" +
           std::to_string( p.cover_ranged ) + "/" + std::to_string( p.cover_vitals ) +
           " thick " + exact( p.avg_thickness ) +
           " env " + std::to_string( p.env_resist ) + "/" + std::to_string( p.env_resist_w_filter ) +
           " prot " + std::to_string( p.best_protection_chance ) + "/" +
           std::to_string( p.worst_protection_chance ) +
           " flags " + std::to_string( p.has_unique_layering ) + std::to_string( p.rigid ) +
           std::to_string( p.rigid_layer_only ) + std::to_string( p.comfortable ) +
           " breath " + std::to_string( p.breathability ) + " mods " +
           std::to_string( p.encumber_modifiers.size() ) + " covers";
    if( p.covers ) {
        for( const bodypart_str_id &bp : *p.covers ) {
            out += " " + bp.str();
        }
    }
    out += " sub";
    for( const sub_bodypart_str_id &sbp : p.sub_coverage ) {
        out += " " + sbp.str();
    }
    out += " layers";
    for( const layer_level &l : p.layers ) {
        out += " " + std::to_string( static_cast<int>( l ) );
    }
    out += " mats";
    for( const part_material &m : p.materials ) {
        out += " " + m.id.str() + ":" + std::to_string( m.cover ) + ":" + exact( m.thickness ) + ":" +
               std::to_string( m.ignore_sheet_thickness );
    }
    out += "}";
}

std::string reload_and_describe_armor()
{
    std::string out = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    out += "\n";
    for( const itype *t : item_controller->all() ) {
        if( !t->armor ) {
            continue;
        }
        out += t->get_id().str() + " sub_coverage " + std::to_string( t->armor->has_sub_coverage ) +
               " data";
        for( const armor_portion_data &p : t->armor->data ) {
            describe_portion( p, out );
        }
        out += " sub_data";
        for( const armor_portion_data &p : t->armor->sub_data ) {
            describe_portion( p, out );
        }
        out += "\n";
    }
    return out;
}
} // namespace

// Armor setup with each portion's coverage summed once (item_factory_perf::
// armor_coverage_once) builds the same armor data, to the last bit of every float.
TEST_CASE( "armor_setup_same_data", "[item][armor][load_equivalence]" )
{
    const bool was = item_factory_perf::armor_coverage_once;
    item_factory_perf::armor_coverage_once = false;
    const std::string slow = reload_and_describe_armor();
    item_factory_perf::armor_coverage_once = true;
    const std::string fast = reload_and_describe_armor();
    item_factory_perf::armor_coverage_once = was;
    CHECK( std::count( slow.begin(), slow.end(), '\n' ) > 1000 );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 300 ? at - 300 : 0;
        INFO( "first difference near: " << slow.substr( from, 600 ) << "\n---\n" << fast.substr( from,
                600 ) );
        CHECK( fast == slow );
    }
}

namespace
{
std::vector<std::pair<std::string, std::string>> reload_and_describe_mapgen( std::string &messages )
{
    messages = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    return mapgen_perf::describe_json_mapgen_setups();
}
} // namespace

// Setting up json mapgens with each row symbol looked up once (mapgen_perf::
// row_symbol_cache) places the same pieces at the same places in the same order,
// and gives the same messages.
TEST_CASE( "mapgen_row_symbol_cache_same_setup", "[mapgen][load_equivalence]" )
{
    const bool was = mapgen_perf::row_symbol_cache;
    std::string slow_messages;
    std::string fast_messages;
    mapgen_perf::row_symbol_cache = false;
    const std::vector<std::pair<std::string, std::string>> slow =
        reload_and_describe_mapgen( slow_messages );
    mapgen_perf::row_symbol_cache = true;
    const std::vector<std::pair<std::string, std::string>> fast =
        reload_and_describe_mapgen( fast_messages );
    mapgen_perf::row_symbol_cache = was;

    CHECK( fast_messages == slow_messages );
    CHECK( slow.size() > 1000 );
    REQUIRE( fast.size() == slow.size() );
    size_t pieces = 0;
    int differing = 0;
    for( size_t i = 0; i < slow.size(); ++i ) {
        pieces += std::count( slow[i].second.begin(), slow[i].second.end(), '[' );
        if( fast[i] != slow[i] && ++differing <= 5 ) {
            INFO( slow[i].first << "\n" << slow[i].second.substr( 0, 600 ) << "\n---\n" <<
                  fast[i].first << "\n" << fast[i].second.substr( 0, 600 ) );
            CHECK( fast[i] == slow[i] );
        }
    }
    CHECK( pieces > 100000 );
    CHECK( differing == 0 );
}

namespace
{
std::string census_all_blueprints()
{
    std::string out;
    const std::string messages = capture_debugmsg_during( [&out]() {
        rng_set_engine_seed( 4242 );
        for( const std::pair<const recipe_id, recipe> &r : recipe_dict ) {
            if( !r.second.is_blueprint() ) {
                continue;
            }
            for( const auto &by_args : r.second.blueprint_build_reqs().reqs_by_parameters ) {
                const std::pair<std::map<ter_id, int>, std::map<furn_id, int>> census =
                    get_changed_ids_from_update( r.second.get_blueprint(), by_args.first );
                out += r.first.str() + ":";
                for( const std::pair<const ter_id, int> &t : census.first ) {
                    out += " " + t.first.id().str() + "=" + std::to_string( t.second );
                }
                out += " |";
                for( const std::pair<const furn_id, int> &f : census.second ) {
                    out += " " + f.first.id().str() + "=" + std::to_string( f.second );
                }
                out += "\n";
            }
        }
    } );
    // The engines' next numbers stand for their states.
    rng_state_snapshot after = rng_snapshot_state();
    out += "messages " + messages + "\nrng " + std::to_string( after.world() ) + " " +
           std::to_string( after.item_seed() ) + "\n";
    return out;
}
} // namespace

// The blueprint census on a scratch map whose submaps start uniform (mapgen_perf::
// census_uniform_map) counts the same terrain and furniture for every blueprint and
// parameter choice, reports the same messages and draws the same random numbers.
TEST_CASE( "census_uniform_map_same_counts", "[recipe][mapgen][load_equivalence]" )
{
    const bool was = mapgen_perf::census_uniform_map;
    mapgen_perf::census_uniform_map = false;
    const std::string slow = census_all_blueprints();
    mapgen_perf::census_uniform_map = true;
    const std::string fast = census_all_blueprints();
    mapgen_perf::census_uniform_map = was;
    CHECK( std::count( slow.begin(), slow.end(), '\n' ) > 100 );
    CHECK( std::count( slow.begin(), slow.end(), '=' ) > 500 );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 300 ? at - 300 : 0;
        INFO( "first difference near: " << slow.substr( from, 600 ) << "\n---\n" << fast.substr( from,
                600 ) );
        CHECK( fast == slow );
    }
}

static const item_group_id Item_spawn_data_EMPTY_GROUP( "EMPTY_GROUP" );

namespace
{
std::string reload_and_describe_item_actions()
{
    std::string out = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    out += "\nempty group defined " + std::to_string( item_group::group_is_defined(
                Item_spawn_data_EMPTY_GROUP ) ) + "\n";
    std::vector<const itype *> types = item_controller->all();
    std::sort( types.begin(), types.end(), []( const itype * a, const itype * b ) {
        return a->get_id() < b->get_id();
    } );
    for( const itype *t : types ) {
        if( t->use_methods.empty() ) {
            continue;
        }
        out += t->get_id().str();
        for( const std::pair<const std::string, use_function> &m : t->use_methods ) {
            out += " [" + m.first + " " + m.second.get_type() + " " + m.second.get_name() + "]";
        }
        out += "\n";
    }
    return out;
}
} // namespace

// Building the item action table once per data load (load_perf::item_actions_once)
// gives every item type the same use actions, and the same messages.
TEST_CASE( "item_actions_once_same_items", "[item][load_equivalence]" )
{
    const bool was = load_perf::item_actions_once;
    load_perf::item_actions_once = false;
    const std::string slow = reload_and_describe_item_actions();
    load_perf::item_actions_once = true;
    const std::string fast = reload_and_describe_item_actions();
    load_perf::item_actions_once = was;
    CHECK( std::count( slow.begin(), slow.end(), '\n' ) > 1000 );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 300 ? at - 300 : 0;
        INFO( "first difference near: " << slow.substr( from, 600 ) << "\n---\n" << fast.substr( from,
                600 ) );
        CHECK( fast == slow );
    }
}

// Checking nested-subcategory recipes against one set of every nested group's members
// (load_perf::nested_recipe_set) finds the same recipes outside any group as searching
// every recipe's groups.
TEST_CASE( "nested_recipe_set_same_result", "[recipe][load_equivalence]" )
{
    CHECK( load_perf::nested_subcategory_recipe_count() > 100 );
    CHECK( load_perf::nested_recipes_without_group( true ) ==
           load_perf::nested_recipes_without_group( false ) );
}

// Looking up the four modifier members once per object (load_perf::
// modifier_members_once) rejects a disabled modifier exactly when the original check
// does, and a full data load gives the same messages.
TEST_CASE( "modifier_members_once_same_errors", "[json][load_equivalence]" )
{
    const bool was = load_perf::modifier_members_once;
    const std::vector<std::string> objects = {
        R"({"a": 1})",
        R"({"a": 1, "b": 2, "c": 3, "d": 4, "e": 5})",
        R"({"a": 1, "extend": {"a": 2}})",
        R"({"a": 1, "delete": {"b": 2}})",
        R"({"a": 1, "b": 2, "c": 3, "d": 4, "relative": {"a": 2}})",
        R"({"a": 1, "proportional": {"c": 2}, "extend": {"a": 2}})",
    };
    const std::vector<std::string> features = { "extend", "delete", "relative", "proportional" };
    const std::vector<std::string> members = { "a", "b", "c", "z" };
    int thrown = 0;
    for( const std::string &text : objects ) {
        for( const std::string &feature : features ) {
            for( const std::string &member : members ) {
                bool threw[2] = { false, false };
                for( int fast = 0; fast < 2; ++fast ) {
                    load_perf::modifier_members_once = fast != 0;
                    JsonObject jo = json_loader::from_string( text ).get_object();
                    jo.allow_omitted_members();
                    try {
                        warn_disabled_feature( jo, feature, member, "test" );
                    } catch( const JsonError & ) {
                        threw[fast] = true;
                    }
                }
                INFO( text << " " << feature << " " << member );
                CHECK( threw[0] == threw[1] );
                thrown += threw[0];
            }
        }
    }
    CHECK( thrown == 5 );

    load_perf::modifier_members_once = false;
    const std::string slow = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    load_perf::modifier_members_once = true;
    const std::string fast = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    load_perf::modifier_members_once = was;
    CHECK( fast == slow );
}

namespace
{
// Item use actions, armor, monster and spell basics, and every vehicle prototype's
// parts, after a full reload, with the reload's messages.
std::string reload_and_describe_loaded_types()
{
    std::string out = reload_and_describe_item_actions();
    out += reload_and_describe_armor();
    for( const mtype &m : MonsterGenerator::generator().get_all_mtypes() ) {
        out += m.id.str() + " " + std::to_string( m.hp ) + " " + std::to_string( m.speed );
        for( const std::string &a : m.special_attacks_names ) {
            out += " " + a;
        }
        out += "\n";
    }
    for( const spell_type &sp : spell_type::get_all() ) {
        out += sp.id.str() + " " + sp.effect_name + " " + sp.effect_str + "\n";
    }
    for( const vehicle_prototype &proto : vehicles::get_all_prototypes() ) {
        out += proto.id.str();
        if( proto.blueprint ) {
            const vehicle &v = *proto.blueprint;
            for( int i = 0; i < v.part_count(); ++i ) {
                const vehicle_part &vp = v.part( i );
                out += " " + vp.info().id.str() + "@" + std::to_string( vp.mount.x() ) + "," +
                       std::to_string( vp.mount.y() );
            }
        }
        out += "\n";
    }
    return out;
}

void check_same_description( const std::string &slow, const std::string &fast )
{
    CHECK( std::count( slow.begin(), slow.end(), '\n' ) > 5000 );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 300 ? at - 300 : 0;
        INFO( "first difference near: " << slow.substr( from, 600 ) << "\n---\n" << fast.substr( from,
                600 ) );
        CHECK( fast == slow );
    }
}
} // namespace

// Moving each definition into its generic_factory list (load_perf::factory_move_insert)
// stores the same data as copying it.
TEST_CASE( "factory_move_insert_same_data", "[load_equivalence]" )
{
    const bool was = load_perf::factory_move_insert;
    load_perf::factory_move_insert = false;
    const std::string slow = reload_and_describe_loaded_types();
    load_perf::factory_move_insert = true;
    const std::string fast = reload_and_describe_loaded_types();
    load_perf::factory_move_insert = was;
    check_same_description( slow, fast );
}

// Giving dialogue responses and vehicle prototype parts room up front
// (load_perf::reserve_load_lists) loads the same data.
TEST_CASE( "reserve_load_lists_same_data", "[load_equivalence]" )
{
    const bool was = load_perf::reserve_load_lists;
    load_perf::reserve_load_lists = false;
    const std::string slow = reload_and_describe_loaded_types();
    load_perf::reserve_load_lists = true;
    const std::string fast = reload_and_describe_loaded_types();
    load_perf::reserve_load_lists = was;
    check_same_description( slow, fast );
}

namespace
{
// The item checks of verification (items::check_consistency): their messages and how
// many item uids they take.
std::pair<std::string, int64_t> item_checks( const bool seeded, const bool one_copy )
{
    const bool was_seeded = load_perf::item_check_seeded;
    const bool was_one_copy = load_perf::item_check_one_copy;
    load_perf::item_check_seeded = seeded;
    load_perf::item_check_one_copy = one_copy;
    const rng_engines_snapshot rng_before = rng_snapshot_engines();
    rng_set_engine_seed( 4242 );
    const int64_t uid_before = g->peek_next_item_uid();
    const std::string messages = capture_debugmsg_during( []() {
        items::check_consistency();
    } );
    const int64_t uids = g->peek_next_item_uid() - uid_before;
    rng_restore_engines( rng_before );
    load_perf::item_check_seeded = was_seeded;
    load_perf::item_check_one_copy = was_one_copy;
    return { messages, uids };
}
} // namespace

// Making one copy of a plain item entry's items (load_perf::item_check_one_copy) gives
// the same messages and takes the same item uids as making them all.  Seeding each check
// (load_perf::item_check_seeded) changes which items are rolled but, on this data, not
// the messages.
TEST_CASE( "item_check_one_copy_same_messages", "[item][load_equivalence]" )
{
    const std::pair<std::string, int64_t> original = item_checks( false, false );
    const std::pair<std::string, int64_t> seeded = item_checks( true, false );
    const std::pair<std::string, int64_t> one_copy = item_checks( true, true );
    CHECK( original.second > 100000 );
    INFO( "original messages:\n" << original.first << "\nseeded messages:\n" << seeded.first );
    CHECK( seeded.first == original.first );
    CHECK( one_copy.first == seeded.first );
    CHECK( one_copy.second == seeded.second );
    WARN( "item uids: original " << original.second << ", seeded " << seeded.second <<
          ", one copy " << one_copy.second );
}

namespace
{
void describe_spawned( const item &it, std::string &out, int depth )
{
    out += std::string( depth, ' ' ) + it.typeId().str() + " " + it.tname( 1, false ) + " c" +
           std::to_string( it.charges ) + " d" + std::to_string( it.damage() ) + " v" +
           ( it.has_itype_variant() ? it.itype_variant().id : std::string() ) + "\n";
    for( const item *inner : it.all_items_top() ) {
        describe_spawned( *inner, out, depth + 1 );
    }
}

// Every item group spawned once the normal way, each from a fixed seed, with the
// messages given.
std::string spawn_every_group()
{
    std::string out;
    const rng_engines_snapshot rng_before = rng_snapshot_engines();
    out += capture_debugmsg_during( [&out]() {
        std::vector<item_group_id> groups = item_controller->get_all_group_names();
        std::sort( groups.begin(), groups.end() );
        unsigned int seed = 1;
        for( const item_group_id &group : groups ) {
            rng_set_engine_seed( seed++ );
            out += group.str() + ":\n";
            for( const item &it : item_group::items_from( group, calendar::turn_zero ) ) {
                describe_spawned( it, out, 1 );
            }
        }
    } );
    rng_restore_engines( rng_before );
    return out;
}
} // namespace

// Keeping each spawn entry's item type (load_perf::item_spawn_type_cache) and testing
// for an empty trait group id first (load_perf::trait_group_empty_check) make the same
// items from the same random numbers.
TEST_CASE( "item_spawn_fast_paths_same_items", "[item][load_equivalence]" )
{
    CHECK_FALSE( trait_group::Trait_group_tag().is_valid() );
    const bool was_cache = load_perf::item_spawn_type_cache;
    const bool was_trait = load_perf::trait_group_empty_check;
    load_perf::item_spawn_type_cache = false;
    load_perf::trait_group_empty_check = false;
    const std::string slow = spawn_every_group();
    load_perf::item_spawn_type_cache = true;
    load_perf::trait_group_empty_check = true;
    const std::string fast = spawn_every_group();
    // and again, now that the entries have their types cached
    const std::string fast_again = spawn_every_group();
    load_perf::item_spawn_type_cache = was_cache;
    load_perf::trait_group_empty_check = was_trait;
    check_same_description( slow, fast );
    check_same_description( slow, fast_again );
}

// Checking once whether the chosen pocket can hold an item
// (item_pocket_perf::insert_one_check) puts the same items in the same containers, with
// the same messages and item uids, as checking again when inserting.
TEST_CASE( "pocket_insert_one_check_same_items", "[item][load_equivalence]" )
{
    const bool was = item_pocket_perf::insert_one_check;
    item_pocket_perf::insert_one_check = false;
    const std::string slow = spawn_every_group();
    const std::pair<std::string, int64_t> slow_checks = item_checks( true, true );
    item_pocket_perf::insert_one_check = true;
    const std::string fast = spawn_every_group();
    const std::pair<std::string, int64_t> fast_checks = item_checks( true, true );
    item_pocket_perf::insert_one_check = was;
    check_same_description( slow, fast );
    CHECK( fast_checks.first == slow_checks.first );
    CHECK( fast_checks.second == slow_checks.second );
}

namespace
{
std::string reload_and_describe_cached_ammos()
{
    std::string out = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    out += "\n";
    for( const itype *t : item_controller->all() ) {
        const std::map<ammotype, std::set<itype_id>> *lists[] = {
            t->magazine ? &t->magazine->cached_ammos : nullptr,
            t->gun ? &t->gun->cached_ammos : nullptr
        };
        for( const std::map<ammotype, std::set<itype_id>> *cached : lists ) {
            if( cached == nullptr ) {
                continue;
            }
            out += t->get_id().str();
            for( const auto &[am, ids] : *cached ) {
                out += " " + am.str() + ":";
                for( const itype_id &id : ids ) {
                    out += " " + id.str();
                }
            }
            out += "\n";
        }
    }
    return out;
}
} // namespace

// Listing each gun's and magazine's ammo items from one index by ammo type
// (item_factory_perf::ammo_index) gives the same lists as scanning every item type.
TEST_CASE( "ammo_index_same_cached_ammos", "[item][load_equivalence]" )
{
    const bool was = item_factory_perf::ammo_index;
    item_factory_perf::ammo_index = false;
    const std::string slow = reload_and_describe_cached_ammos();
    item_factory_perf::ammo_index = true;
    const std::string fast = reload_and_describe_cached_ammos();
    item_factory_perf::ammo_index = was;
    CHECK( std::count( slow.begin(), slow.end(), '\n' ) > 500 );
    CHECK( fast == slow );
}

// The whole armor setup (every armor type's per-limb data, sub-limb coverage included),
// written to the file CATA_ARMOR_DESCRIPTION_OUT names, to compare builds whose armor
// data types differ.
TEST_CASE( "armor_description_to_file", "[.][item][armor]" )
{
    const std::string description = reload_and_describe_armor();
    CHECK( std::count( description.begin(), description.end(), '\n' ) > 1000 );
    if( const char *path = std::getenv( "CATA_ARMOR_DESCRIPTION_OUT" ) ) {
        std::ofstream( path ) << description;
    }
}

namespace
{
// Every condition and effect parser chosen during a full reload, in order, then the
// reload's messages.
std::string reload_and_log_dispatch()
{
    std::vector<std::string> log;
    load_perf::json_dispatch_log = &log;
    const std::string messages = capture_debugmsg_during( []() {
        g->load_core_data();
        g->load_world_modfiles();
    } );
    load_perf::json_dispatch_log = nullptr;
    std::string out;
    for( const std::string &l : log ) {
        out += l + "\n";
    }
    return out + messages;
}
} // namespace

// Finding a condition's or effect's parser from the object's own keys
// (load_perf::json_key_dispatch) chooses the same parser, by the same key, for every
// condition and effect read, as asking every parser in turn.
TEST_CASE( "json_key_dispatch_same_parsers", "[load_equivalence]" )
{
    const bool was = load_perf::json_key_dispatch;
    load_perf::json_key_dispatch = false;
    const std::string slow = reload_and_log_dispatch();
    load_perf::json_key_dispatch = true;
    const std::string fast = reload_and_log_dispatch();
    load_perf::json_key_dispatch = was;
    CHECK( std::count( slow.begin(), slow.end(), 'e' ) > 1000 );
    check_same_description( slow, fast );
}

namespace
{
std::string trace_overlap_checks()
{
    std::string trace;
    mapgen_perf::overlap_trace_for_test = &trace;
    const std::string messages = capture_debugmsg_during( check_mapgen_definitions );
    mapgen_perf::overlap_trace_for_test = nullptr;
    return "messages " + messages + "\n" + trace;
}
} // namespace

// Building a mapgen's own terrain only when the overlap check needs it, and working out
// each nested variant's sibling data once with a lookup for the pairs (mapgen_perf::
// lazy_parent_terrain, sibling_overlap_memo), makes the same comparisons with the same
// outcomes: every parent-terrain lookup and every sibling pair's first overlap.
TEST_CASE( "mapgen_overlap_checks_same_decisions", "[mapgen][load_equivalence]" )
{
    const bool lazy_was = mapgen_perf::lazy_parent_terrain;
    const bool memo_was = mapgen_perf::sibling_overlap_memo;
    mapgen_perf::lazy_parent_terrain = false;
    mapgen_perf::sibling_overlap_memo = false;
    const std::string slow = trace_overlap_checks();
    mapgen_perf::lazy_parent_terrain = true;
    mapgen_perf::sibling_overlap_memo = true;
    const std::string fast = trace_overlap_checks();
    mapgen_perf::lazy_parent_terrain = lazy_was;
    mapgen_perf::sibling_overlap_memo = memo_was;

    const auto count = []( const std::string & s, const std::string & what ) {
        size_t n = 0;
        for( size_t at = s.find( what ); at != std::string::npos; at = s.find( what, at + 1 ) ) {
            ++n;
        }
        return n;
    };
    INFO( "parent lookups " << count( slow, "\np1 " ) << ", sibling pairs " << count( slow, "\np2 " ) <<
          ", pairs overlapping " << count( slow, "\np2 " ) - count( slow, " none\n" ) );
    CHECK( count( slow, "\np2 " ) > 100 );
    // Overlaps found, so the test compares where they are found, not only that none are.
    CHECK( count( slow, "\np2 " ) - count( slow, " none\n" ) > 10 );
    if( fast != slow ) {
        size_t at = 0;
        while( at < fast.size() && at < slow.size() && fast[at] == slow[at] ) {
            ++at;
        }
        const size_t from = at > 300 ? at - 300 : 0;
        INFO( "first difference near: " << slow.substr( from, 600 ) << "\n---\n" << fast.substr( from,
                600 ) );
        CHECK( fast == slow );
    }
}

// Recording each piece's phase as it is added and reading ASCII rows a byte per symbol
// (mapgen_perf::setup_trims) places the same pieces at the same places in the same
// order, with the same messages, with the row symbol cache on and off.
TEST_CASE( "mapgen_merge_once_same_parameters", "[mapgen][load_equivalence]" )
{
    // The description includes each map's parameters after finalizing.
    const bool was = mapgen_perf::merge_parameters_once;
    std::string slow_messages;
    std::string fast_messages;
    mapgen_perf::merge_parameters_once = false;
    const std::vector<std::pair<std::string, std::string>> slow =
        reload_and_describe_mapgen( slow_messages );
    mapgen_perf::merge_parameters_once = true;
    const std::vector<std::pair<std::string, std::string>> fast =
        reload_and_describe_mapgen( fast_messages );
    mapgen_perf::merge_parameters_once = was;
    CHECK( fast_messages == slow_messages );
    CHECK( slow.size() > 1000 );
    int with_params = 0;
    for( const std::pair<std::string, std::string> &one : slow ) {
        if( one.second.find( " param " ) != std::string::npos ) {
            ++with_params;
        }
    }
    CHECK( with_params > 50 );
    REQUIRE( fast.size() == slow.size() );
    int differing = 0;
    for( size_t i = 0; i < slow.size(); ++i ) {
        if( fast[i] != slow[i] && ++differing <= 5 ) {
            INFO( slow[i].first );
            CHECK( fast[i] == slow[i] );
        }
    }
    CHECK( differing == 0 );
}

TEST_CASE( "mapgen_setup_trims_same_setup", "[mapgen][load_equivalence]" )
{
    const bool trims_was = mapgen_perf::setup_trims;
    const bool cache_was = mapgen_perf::row_symbol_cache;
    for( const bool cache : { true, false } ) {
        CAPTURE( cache );
        mapgen_perf::row_symbol_cache = cache;
        std::string slow_messages;
        std::string fast_messages;
        mapgen_perf::setup_trims = false;
        const std::vector<std::pair<std::string, std::string>> slow =
            reload_and_describe_mapgen( slow_messages );
        mapgen_perf::setup_trims = true;
        const std::vector<std::pair<std::string, std::string>> fast =
            reload_and_describe_mapgen( fast_messages );
        CHECK( fast_messages == slow_messages );
        CHECK( slow.size() > 1000 );
        REQUIRE( fast.size() == slow.size() );
        int differing = 0;
        for( size_t i = 0; i < slow.size(); ++i ) {
            if( fast[i] != slow[i] && ++differing <= 5 ) {
                INFO( slow[i].first << "\n" << slow[i].second.substr( 0, 600 ) << "\n---\n" <<
                      fast[i].first << "\n" << fast[i].second.substr( 0, 600 ) );
                CHECK( fast[i] == slow[i] );
            }
        }
        CHECK( differing == 0 );
    }
    mapgen_perf::setup_trims = trims_was;
    mapgen_perf::row_symbol_cache = cache_was;
}

// Defined in src/init.cpp: DynamicDataLoader::check_consistency, which is protected.
namespace load_perf
{
void run_verification_checks_for_test();
} // namespace load_perf

namespace
{
// Verification's checks (DynamicDataLoader::check_consistency) from a fixed random
// state: their messages, how many item uids they take, and the next random numbers.
std::string verification_result( const bool in_parallel )
{
    const bool was = load_perf::parallel_verify;
    load_perf::parallel_verify = in_parallel;
    const rng_engines_snapshot rng_before = rng_snapshot_engines();
    rng_set_engine_seed( 4242 );
    const int64_t uid_before = g->peek_next_item_uid();
    std::string out = capture_debugmsg_during( []() {
        load_perf::run_verification_checks_for_test();
    } );
    out += "\nitem uids " + std::to_string( g->peek_next_item_uid() - uid_before );
    out += "\nnext random " + std::to_string( rng( 0, 1000000000 ) ) + " " +
           std::to_string( rng_item_seed() );
    rng_restore_engines( rng_before );
    load_perf::parallel_verify = was;
    return out;
}
} // namespace

// Running the mapgen definition checks on a second thread while the item checks run
// (load_perf::parallel_verify) gives the same messages in the same order, takes the same
// item uids and leaves the random engines in the same state.
TEST_CASE( "parallel_verify_same_result", "[load_equivalence]" )
{
    // The first verification in a process takes a few more item uids than later ones
    // (one-time setup makes items on the main thread), so compare after one.
    verification_result( false );
    const std::string serial = verification_result( false );
    const std::string parallel = verification_result( true );
    CHECK( background_load::extra_workers.load() == 0 );
    INFO( serial.substr( serial.size() > 600 ? serial.size() - 600 : 0 ) );
    CHECK( parallel == serial );
}
