// Equivalence checks for data-loading speedups: each test compares a faster
// loading path against the slower computation it replaced, on the loaded data.

#include <map>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "ammo.h"
#include "build_reqs.h"
#include "calendar.h"
#include "cata_catch.h"
#include "condition.h"
#include "dialogue_helpers.h"
#include "flexbuffer_json.h"
#include "iexamine_actors.h"
#include "item.h"
#include "item_factory.h"
#include "itype.h"
#include "json_loader.h"
#include "mapdata.h"
#include "mapgen_functions.h"
#include "mapgen_parameter.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "rng.h"
#include "type_id.h"

// get_changed_ids_from_update() skips mapgen pieces that only place items.  Run every
// blueprint with every parameter set the blueprint uses both ways, from the same RNG
// state, and require the same terrain and furniture census.
TEST_CASE( "blueprint_census_ignores_item_pieces", "[mapgen][recipe][load_equivalence]" )
{
    int compared = 0;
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
                const auto without_items = get_changed_ids_from_update( r.get_blueprint(), args,
                                           ter_str_id( "t_dirt" ).id(), false );
                CHECK( with_items.first == without_items.first );
                CHECK( with_items.second == without_items.second );
                ++compared;
            }
        }
    }
    CHECK( compared > 100 );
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
