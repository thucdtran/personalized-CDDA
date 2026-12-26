#include "crafting_gui_helpers.h"

#include <algorithm>
#include <array>
#include <bitset>
#include <chrono>
#include <cstdlib>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include "cache_verify.h"
#include "cached_options.h"
#include "input_context.h"
#include "calendar.h"
#include "cata_utility.h"
#include "catacharset.h"
#include "character_id.h"
#include "character.h"
#include "crafting.h"
#include "display.h"
#include "flag.h"
#include "flat_set.h"
#include "game_constants.h"
#include "item.h"
#include "item_factory.h"
#include "iteminfo_query.h"
#include "itype.h"
#include "localized_comparator.h"
#include "name_perf.h"
#include "output.h"
#include "recipe.h"
#include "recipe_dictionary.h"
#include "requirements.h"
#include "rng_snapshot.h"
#include "skill.h"
#include "string_formatter.h"
#include "temp_crafting_inventory.h"
#include "translations.h"
#include "type_id.h"
#include "uistate.h"

bool cannot_gain_skill_or_prof( const Character &crafter, const recipe &recp )
{
    if( recp.skill_used &&
        static_cast<int>( crafter.get_skill_level( recp.skill_used ) ) <= recp.get_skill_cap() ) {
        return false;
    }
    for( const proficiency_id &prof : recp.used_proficiencies() ) {
        if( !crafter.has_proficiency( prof ) ) {
            return false;
        }
    }
    return true;
}

const book_proficiency_bonuses &availability::get_book_bonuses() const
{
    if( !cached_book_bonuses ) {
        cached_book_bonuses = crafter.book_bonuses_nearby();
    }
    return *cached_book_bonuses;
}

float availability::get_proficiency_time_maluses() const
{
    if( proficiency_time_maluses < 0 ) {
        proficiency_time_maluses = rec->proficiency_time_maluses(
                                       crafter, get_book_bonuses() );
    }

    return proficiency_time_maluses;
}

float availability::get_max_proficiency_time_maluses() const
{
    if( max_proficiency_time_maluses < 0 ) {
        max_proficiency_time_maluses = rec->max_proficiency_time_maluses( crafter );
    }

    return max_proficiency_time_maluses;
}

float availability::get_proficiency_skill_maluses() const
{
    if( proficiency_skill_maluses < 0 ) {
        proficiency_skill_maluses = rec->proficiency_skill_maluses(
                                        crafter, get_book_bonuses() );
    }

    return proficiency_skill_maluses;
}

float availability::get_max_proficiency_skill_maluses() const
{
    if( max_proficiency_skill_maluses < 0 ) {
        max_proficiency_skill_maluses = rec->max_proficiency_skill_maluses( crafter );
    }

    return max_proficiency_skill_maluses;
}

namespace
{
// all the craftability answer needs before any inventory query
struct recipe_gate {
    bool has_all_skills = false;
    bool crafter_has_primary_skill = false;
    bool has_proficiencies = false;
    bool base_requirements = false;
    bool npc_cannot_craft = false;
};
} // namespace

static recipe_gate gate_recipe( const Character &crafter, const recipe &recp,
                                bool camp_crafting )
{
    recipe_gate g;
    if( recp.skill_used.is_null() ) {
        g.has_all_skills = true;
        g.crafter_has_primary_skill = true;
    } else {
        const float difficulty = recp.get_difficulty( crafter );
        g.has_all_skills = crafter.get_skill_level( recp.skill_used ) >= difficulty;
        g.crafter_has_primary_skill = crafter.get_knowledge_level( recp.skill_used ) >=
                                      static_cast<int>( difficulty * 0.8f );
    }
    g.has_proficiencies = recp.character_has_required_proficiencies( crafter );
    g.base_requirements = ( !recp.is_practice() || g.has_all_skills ) && g.has_proficiencies &&
                          recp.character_meets_requirements( crafter );
    std::string npc_reason;
    g.npc_cannot_craft = !camp_crafting && crafter.is_npc() && !recp.npc_can_craft( npc_reason );
    return g;
}

static const temp_crafting_inventory &inventory_for( const Character &crafter, bool camp_crafting,
        temp_crafting_inventory *inventory_override )
{
    return camp_crafting ? *inventory_override : crafter.crafting_inventory();
}

static craft_flags flags_for( bool camp_crafting )
{
    return camp_crafting ? craft_flags::none : craft_flags::start_only;
}

// `filter_draws`: where to log the draws of the get_component_filter() call, if made
static bool craftable_now( Character &crafter, const recipe &recp, const recipe_gate &g,
                           int batch_size, bool camp_crafting,
                           temp_crafting_inventory *inventory_override,
                           rng_draw_log *filter_draws = nullptr )
{
    if( g.npc_cannot_craft || !g.base_requirements ) {
        return false;
    }
    if( recp.is_nested() ) {
        return availability::check_can_craft_nested( crafter, recp, camp_crafting,
                inventory_override );
    }
    const temp_crafting_inventory &inv = inventory_for( crafter, camp_crafting, inventory_override );
    rng_record_draws( filter_draws );
    std::function<bool( const item & )> filter = recp.get_component_filter( recipe_filter_flags::none );
    rng_record_draws( nullptr );
    return recp.deduped_requirements().can_make_with_inventory(
               &crafter, inv, filter, batch_size, flags_for( camp_crafting ) );
}

// Verify caches: an availability's three lazy answers as the eager path found
// them at construction, by recipe, crafter, batch size and camp crafting
// (kept out of the class so its size and layout stay as they were)
static std::map<std::tuple<const recipe *, const Character *, int, bool>, std::array<bool, 3>>
        &secondary_at_construction()
{
    static std::map<std::tuple<const recipe *, const Character *, int, bool>, std::array<bool, 3>>
            table;
    return table;
}

availability::availability( Character &_crafter, const recipe *recp, int batch_size,
                            bool camp_crafting, temp_crafting_inventory *inventory_override ) :
    crafter( _crafter )
{
    rec = recp;
    inv_override = inventory_override;

    // built here, before anything else asks for it, as before
    ( void )inventory_for( crafter, camp_crafting, inventory_override );

    const bool is_nested = recp->is_nested();
    const bool is_practice = recp->is_practice();

    const recipe_gate gate = gate_recipe( crafter, *recp, camp_crafting );
    has_all_skills = gate.has_all_skills;
    crafter_has_primary_skill = gate.crafter_has_primary_skill;
    has_proficiencies = gate.has_proficiencies;

    rng_draw_log filter_draws;
    can_craft_recipe = craftable_now( crafter, *recp, gate, batch_size, camp_crafting,
                                      inventory_override, &filter_draws );

    this->batch_size = batch_size;
    this->camp_crafting = camp_crafting;
    gate_npc_cannot_craft = gate.npc_cannot_craft;
    gate_base_requirements = gate.base_requirements;
    if( lazy_enabled() && cache_verify::on() && cache_verify::main_thread() ) {
        cache_verify::check( [&]() {
            // what the eager path would have found now, without its draws
            const rng_engines_snapshot kept = rng_snapshot_engines();
            availability eager = *this;
            eager.compute_secondary( false );
            rng_restore_engines( kept );
            secondary_at_construction()[ { rec, &crafter, batch_size, camp_crafting }] = {
                eager.would_use_rotten_, eager.would_use_favorite_, eager.apparently_craftable_
            };
        } );
    }
    if( !lazy_enabled() ) {
        compute_secondary( false );
    } else if( !is_nested ) {
        // the get_component_filter() calls compute_secondary() would make here: each
        // builds the same temporary items whatever the flags
        const int filter_calls = can_craft_recipe ? 2 :
                                 !gate.npc_cannot_craft && gate.base_requirements ? 1 : 0;
        // (filter_calls > 0 means craftable_now() passed the gate and logged its call)
        if( filter_calls > 0 ) {
            const bool replayable = filter_draws.complete() && filter_draws.draws.empty();
            for( int i = 0; i < filter_calls; ++i ) {
                if( replayable ) {
                    rng_replay_draws( filter_draws );
                } else {
                    ( void )recp->get_component_filter( recipe_filter_flags::none );
                }
            }
        }
    }

    useless_practice = is_practice && cannot_gain_skill_or_prof( crafter, *recp );
    is_nested_category = is_nested;

    // Idk whats going on here so i will leave it for now
    for( const auto &[skill, skill_lvl] : recp->required_skills ) {
        if( crafter.get_skill_level( skill ) < skill_lvl ) {
            has_all_skills = false;
            break;
        }
    }
}

bool &availability::lazy_enabled()
{
    static bool on = std::getenv( "CATA_NO_LAZY_AVAILABILITY" ) == nullptr;
    return on;
}

void availability::compute_secondary( bool rng_neutral ) const
{
    if( secondary_known ) {
        return;
    }
    secondary_known = true;
    const bool is_nested = rec->is_nested();
    if( is_nested || ( !can_craft_recipe && ( gate_npc_cannot_craft || !gate_base_requirements ) ) ) {
        return;
    }
    std::optional<rng_engines_snapshot> before;
    if( rng_neutral ) {
        before = rng_snapshot_engines();
    }
    const temp_crafting_inventory &inv = inventory_for( crafter, camp_crafting, inv_override );
    const craft_flags flag = flags_for( camp_crafting );
    if( can_craft_recipe ) {
        const deduped_requirement_data &req_data = rec->deduped_requirements();

        const auto no_rotten_filter = rec->get_component_filter( recipe_filter_flags::no_rotten );
        const auto no_favorite_filter = rec->get_component_filter( recipe_filter_flags::no_favorite );

        would_use_rotten_ =
            !req_data.can_make_with_inventory(
                &crafter, inv, no_rotten_filter,
                batch_size, flag
            );

        would_use_favorite_ =
            !req_data.can_make_with_inventory(
                &crafter, inv, no_favorite_filter,
                batch_size, flag
            );
    } else {
        const auto all_items_filter = rec->get_component_filter( recipe_filter_flags::none );

        apparently_craftable_ =
            rec->simple_requirements().can_make_with_inventory(
                &crafter, inv, all_items_filter,
                batch_size, flag
            );
    }
    if( before ) {
        rng_restore_engines( *before );
    }
    if( cache_verify::on() ) {
        cache_verify::check( [&]() {
            auto &table = secondary_at_construction();
            const auto found = table.find( { rec, &crafter, batch_size, camp_crafting } );
            if( found == table.end() ) {
                return;
            }
            cache_verify::checked();
            const std::array<bool, 3> was = found->second;
            table.erase( found );
            const std::array<bool, 3> now{ would_use_rotten_, would_use_favorite_, apparently_craftable_ };
            if( now != was ) {
                cache_verify::mismatch( "crafting lazy availability", "secondary",
                                        string_format( "%s: rotten/favorite/apparently craftable at construction %d%d%d, later %d%d%d",
                                                rec->ident().str(), was[0], was[1], was[2], now[0], now[1], now[2] ) );
            }
        } );
    }
}

bool availability::would_use_rotten() const
{
    compute_secondary( true );
    return would_use_rotten_;
}

bool availability::would_use_favorite() const
{
    compute_secondary( true );
    return would_use_favorite_;
}

bool availability::apparently_craftable() const
{
    compute_secondary( true );
    return apparently_craftable_;
}

nc_color availability::selected_color() const
{
    if( !can_craft_recipe && is_nested_category ) {
        return h_blue;
    } else if( !can_craft_recipe ) {
        return h_dark_gray;
    } else if( !crafter_has_primary_skill && is_nested_category ) {
        return h_magenta;
    } else if( !crafter_has_primary_skill ) {
        return h_light_red;
    } else if( is_nested_category ) {
        return h_light_blue;
    } else if( would_use_rotten() || useless_practice ) {
        return has_all_skills ? h_brown : h_red;
    } else if( would_use_favorite() ) {
        return has_all_skills ? h_pink : h_red;
    } else {
        return has_all_skills ? h_white : h_yellow;
    }
}

nc_color availability::color( bool ignore_missing_skills ) const
{
    if( !can_craft_recipe && is_nested_category ) {
        return c_blue;
    } else if( !can_craft_recipe ) {
        return c_dark_gray;
    } else if( !crafter_has_primary_skill && is_nested_category ) {
        return c_magenta;
    } else if( !crafter_has_primary_skill ) {
        return c_light_red;
    } else if( is_nested_category ) {
        return c_light_blue;
    } else if( would_use_rotten() || useless_practice ) {
        return has_all_skills || ignore_missing_skills ? c_brown : c_red;
    } else if( would_use_favorite() ) {
        return has_all_skills ? c_pink : c_red;
    } else {
        return has_all_skills || ignore_missing_skills ? c_white : c_yellow;
    }
}

bool availability::check_can_craft_nested( Character &_crafter, const recipe &r,
        bool camp_crafting, temp_crafting_inventory *inventory_override )
{
    for( const recipe_id &nested_r : r.nested_category_data ) {
        const recipe &child = nested_r.obj();
        if( craftable_now( _crafter, child, gate_recipe( _crafter, child, camp_crafting ), 1,
                           camp_crafting, inventory_override ) ) {
            return true;
        }
    }
    return false;
}

const availability &cached_availability( std::map<const recipe *, availability> &cache,
        Character &crafter, const recipe &rec, bool camp_crafting,
        temp_crafting_inventory *inventory_override )
{
    return cache.try_emplace( &rec, crafter, &rec, 1, camp_crafting,
                              inventory_override ).first->second;
}

craft_confirm_result can_start_craft(
    const recipe &rec,
    const availability &avail,
    const Character &crafter,
    int batch_size )
{
    if( !avail.can_craft_recipe || !avail.crafter_has_primary_skill ) {
        return craft_confirm_result::cannot_craft;
    }
    if( rec.makes_amount() * batch_size > MAX_ITEM_IN_SQUARE ) {
        return craft_confirm_result::too_many_results;
    }
    if( crafter.lighting_craft_speed_multiplier( rec ) <= 0.0f ) {
        return craft_confirm_result::too_dark;
    }
    return craft_confirm_result::ok;
}

// recipe_sort_compare() with the result names supplied by the caller.  get_name( r ) must return
// r->result_name().
template<typename NameFn>
static bool recipe_sort_compare_impl(
    const recipe *a, const recipe *b,
    const availability &avail_a, const availability &avail_b,
    const Character &crafter, const crafting_cost_context &ctx,
    bool a_read, bool b_read,
    bool unread_first, const NameFn &get_name )
{
    if( unread_first ) {
        if( a_read != b_read ) {
            return !a_read;
        }
    }
    if( avail_a.can_craft_recipe != avail_b.can_craft_recipe ) {
        return avail_a.can_craft_recipe;
    }
    if( b->difficulty != a->difficulty ) {
        return b->difficulty < a->difficulty;
    }
    const std::string &a_name = get_name( a );
    const std::string &b_name = get_name( b );
    if( a_name != b_name ) {
        return localized_compare( a_name, b_name );
    }
    return b->time_to_craft( crafter, ctx ) < a->time_to_craft( crafter, ctx );
}

bool recipe_sort_compare(
    const recipe *a, const recipe *b,
    const availability &avail_a, const availability &avail_b,
    const Character &crafter, const crafting_cost_context &ctx,
    bool a_read, bool b_read,
    bool unread_first )
{
    // names built only when reached, a's first, as before
    return recipe_sort_compare_impl( a, b, avail_a, avail_b, crafter, ctx, a_read, b_read,
    unread_first, []( const recipe * r ) {
        return r->result_name();
    } );
}

static std::string craft_success_chance_string( const recipe &recp, const Character &guy )
{
    float chance = 100.f * ( 1.f - guy.recipe_success_chance( recp ) );
    std::string color;
    if( chance > 75 ) {
        color = "yellow";
    } else if( chance > 50 ) {
        color = "light_gray";
    } else if( chance > 25 ) {
        color = "green";
    } else {
        color = "cyan";
    }

    return string_format( _( "Minor Failure Chance: <color_%s>%2.2f%%</color>" ), color, chance );
}

static std::string cata_fail_chance_string( const recipe &recp, const Character &guy )
{
    float chance = 100.f * guy.item_destruction_chance( recp );
    std::string color;
    if( chance > 50 ) {
        color = "i_red";
    } else if( chance > 20 ) {
        color = "red";
    } else if( chance > 5 ) {
        color = "yellow";
    } else {
        color = "light_gray";
    }

    return string_format( _( "Catastrophic Failure Chance: <color_%s>%2.2f%%</color>" ), color,
                          chance );
}

std::vector<std::string> recipe_info(
    const recipe &recp,
    const availability &avail,
    Character &guy,
    std::string_view qry_comps,
    const int batch_size,
    const int fold_width,
    const nc_color &color,
    const std::vector<Character *> &crafting_group )
{
    std::ostringstream oss;
    oss << string_format( _( "Crafter: %s\n" ), guy.name_and_maybe_activity() );

    oss << string_format( _( "Primary skill: %s\n" ), recp.primary_skill_string( guy ) );
    if( !avail.crafter_has_primary_skill ) {
        if( recp.is_practice() ) {
            oss << _( "<color_red>Crafter cannot practice this because they "
                      "lack the theoretical knowledge for it.</color>\n" );
        } else {
            oss << _( "<color_red>Crafter cannot craft this because they "
                      "lack the theoretical knowledge to understand the recipe.</color>\n" );
        }
    }

    if( !recp.required_skills.empty() ) {
        oss << string_format( _( "Other skills: %s\n" ), recp.required_skills_string( guy ) );
    }

    const std::string req_profs = recp.required_proficiencies_string( &guy );
    if( !req_profs.empty() ) {
        oss << string_format( _( "Proficiencies Required: %s\n" ), req_profs );
    }
    const std::string used_profs = recp.used_proficiencies_string( &guy );
    if( !used_profs.empty() ) {
        oss << string_format( _( "Proficiencies Used: %s\n" ), used_profs );
    }
    const std::string missing_profs = recp.missing_proficiencies_string( &guy );
    if( !missing_profs.empty() ) {
        oss << string_format( _( "Proficiencies Missing: %s\n" ), missing_profs );
    }

    oss << craft_success_chance_string( recp, guy ) << "\n";
    oss << cata_fail_chance_string( recp, guy ) << "\n";

    if( !recp.is_nested() ) {
        const int expected_turns = guy.expected_time_to_craft( recp, batch_size )
                                   / to_moves<int>( 1_turns );
        oss << string_format( _( "Time to complete: <color_cyan>%s</color>\n" ),
                              to_string( time_duration::from_turns( expected_turns ) ) );

    }

    const std::string batch_savings = recp.batch_savings_string();
    if( !batch_savings.empty() ) {
        oss << string_format( _( "Batch time savings: <color_cyan>%s</color>\n" ), batch_savings );
    }

    oss << string_format( _( "Activity level: <color_cyan>%s</color>\n" ),
                          display::activity_level_str( recp.exertion_level() ) );

    const int makes = recp.makes_amount();
    if( makes > 1 ) {
        oss << string_format( _( "Recipe makes: <color_cyan>%d</color>\n" ), makes );
    }

    oss << string_format( _( "Craftable in the dark?  <color_cyan>%s</color>\n" ),
                          recp.has_flag( "BLIND_EASY" ) ? _( "Easy" ) :
                          recp.has_flag( "BLIND_HARD" ) ? _( "Hard" ) :
                          _( "Impossible" ) );

    const temp_crafting_inventory &crafting_inv = avail.inv_override ? *avail.inv_override :
            guy.crafting_inventory();
    if( recp.result() ) {
        const int nearby_amount = crafting_inv.count_item( recp.result() );
        std::string nearby_string;
        if( nearby_amount == 0 ) {
            nearby_string = "<color_light_gray>0</color>";
        } else if( nearby_amount > 9000 ) {
            // at some point you get too many to count at a glance and just know you have a lot
            nearby_string = _( "<color_red>It's Over 9000!!!</color>" );
        } else {
            nearby_string = string_format( "<color_yellow>%d</color>", nearby_amount );
        }
        oss << string_format( _( "Nearby: %s\n" ), nearby_string );
    }

    const bool can_craft_this = avail.can_craft_recipe;
    if( can_craft_this && avail.would_use_rotten() ) {
        oss << _( "<color_red>Will use rotten ingredients</color>\n" );
    }
    if( can_craft_this && avail.would_use_favorite() ) {
        oss << _( "<color_red>Will use favorited ingredients</color>\n" );
    }
    const bool too_complex = recp.deduped_requirements().is_too_complex();
    if( can_craft_this && too_complex ) {
        oss << _( "Due to the complex overlapping requirements, this "
                  "recipe <color_yellow>may appear to be craftable "
                  "when it is not</color>.\n" );
    }
    std::string reason;
    bool npc_cant = avail.crafter.is_npc() && !recp.npc_can_craft( reason ) && !avail.inv_override ;
    if( !can_craft_this && avail.apparently_craftable() && !recp.is_nested() && !npc_cant ) {
        oss << _( "<color_red>Cannot be crafted because the same item is needed "
                  "for multiple components.</color>\n" );
    }

    if( !can_craft_this && npc_cant ) {
        oss << colorize( reason, c_red ) << "\n";
    }

    const bool disp_prof_msg = avail.has_proficiencies && !recp.is_nested();
    const float time_maluses = avail.get_proficiency_time_maluses();
    const float max_time_malus = avail.get_max_proficiency_time_maluses();
    const float skill_maluses = avail.get_proficiency_skill_maluses();
    const float max_skill_malus = avail.get_max_proficiency_skill_maluses();
    if( disp_prof_msg && time_maluses < max_time_malus && skill_maluses < max_skill_malus ) {
        oss << string_format( _( "<color_green>This recipe will be %.2fx faster than normal, "
                                 "and your effective skill will be %.2f levels higher than normal, because of "
                                 "the proficiencies the crafter has.</color>\n" ),
                              max_time_malus / time_maluses, max_skill_malus - skill_maluses );
    } else if( disp_prof_msg && time_maluses < max_time_malus ) {
        oss << string_format( _( "<color_green>This recipe will be %.2fx faster than normal, "
                                 "because of the proficiencies the crafter has.</color>\n" ), max_time_malus / time_maluses );
    } else if( disp_prof_msg && skill_maluses < max_skill_malus ) {
        oss << string_format(
                _( "<color_green>Your effective skill will be %.2f levels higher than normal, "
                   "because of the proficiencies the crafter has.</color>\n" ), max_skill_malus - skill_maluses );
    }
    if( !can_craft_this && !avail.has_proficiencies ) {
        oss << _( "<color_red>Cannot be crafted because the crafter lacks"
                  " the required proficiencies.</color>\n" );
    }

    if( recp.has_byproducts() ) {
        oss << _( "Byproducts:\n" );
        for( const std::pair<const itype_id, int> &bp : recp.get_byproducts() ) {
            const itype *t = item::find_type( bp.first );
            int amount = bp.second * batch_size;
            if( t->count_by_charges() ) {
                oss << string_format( "> %s (%d)\n", t->nname( 1 ), amount );
            } else {
                oss << string_format( "> %d %s\n", amount,
                                      t->nname( static_cast<unsigned int>( amount ) ) );
            }
        }
    }

    std::vector<std::string> result = foldstring( oss.str(), fold_width );

    if( !recp.is_nested() ) {
        const requirement_data &req = recp.simple_requirements();
        const std::vector<std::string> tools = req.get_folded_tools_list(
                &guy, fold_width, color, crafting_inv, batch_size );
        const std::vector<std::string> comps = req.get_folded_components_list(
                &guy, fold_width, color, crafting_inv, recp.get_component_filter(), batch_size, qry_comps );
        result.insert( result.end(), tools.begin(), tools.end() );
        result.insert( result.end(), comps.begin(), comps.end() );
    }

    oss = std::ostringstream();
    if( !guy.knows_recipe( &recp ) ) {
        oss << _( "Recipe not memorized yet\n" );
        const std::set<itype_id> books_with_recipe = guy.get_books_for_recipe( crafting_inv, &recp );
        if( !books_with_recipe.empty() ) {
            const std::string enumerated_books = enumerate_as_string( books_with_recipe,
            []( const itype_id & type_id ) {
                return colorize( item::nname( type_id ), c_cyan );
            } );
            oss << string_format( _( "Written in: %s\n" ), enumerated_books );
        }
        std::vector<const Character *> knowing_helpers;
        for( const Character *helper : crafting_group ) {
            // guy.getID() != helper->getID(): guy doesn't know the recipe anyway, but this should be faster
            if( guy.getID() != helper->getID() && helper->knows_recipe( &recp ) ) {
                knowing_helpers.push_back( helper );
            }
        }
        if( !knowing_helpers.empty() ) {
            const std::string enumerated_helpers = enumerate_as_string( knowing_helpers,
            []( const Character * helper ) {
                return colorize( helper->is_avatar() ? _( "You" ) : helper->get_name(), c_cyan );
            } );
            oss << string_format( _( "Known by: %s\n" ), enumerated_helpers );
        }
    }
    std::vector<std::string> tmp = foldstring( oss.str(), fold_width );
    result.insert( result.end(), tmp.begin(), tmp.end() );

    return result;
}

std::string practice_recipe_description( const recipe &recp,
        const Character &crafter )
{
    std::ostringstream oss;
    oss << recp.get_description( crafter ) << "\n\n";
    if( !recp.practice_data ) {
        return oss.str();
    }
    if( recp.practice_data->min_difficulty != recp.practice_data->max_difficulty ) {
        std::string txt = string_format( _( "Difficulty range: %d to %d" ),
                                         recp.practice_data->min_difficulty, recp.practice_data->max_difficulty );
        oss << txt << "\n";
    }
    if( recp.skill_used ) {
        const int player_skill_level = crafter.get_all_skills().get_skill_level( recp.skill_used );
        if( player_skill_level < recp.practice_data->min_difficulty ) {
            std::string txt = string_format(
                                  _( "The crafter does not possess the minimum <color_cyan>%s</color> skill level required to practice this." ),
                                  recp.skill_used->name() );
            txt = string_format( "<color_red>%s</color>", txt );
            oss << txt << "\n";
        }
        if( recp.practice_data->skill_limit != MAX_SKILL ) {
            std::string txt = string_format(
                                  _( "This practice action will not increase your <color_cyan>%s</color> skill above %d." ),
                                  recp.skill_used->name(), recp.practice_data->skill_limit );
            if( player_skill_level >= recp.practice_data->skill_limit ) {
                txt = string_format( "<color_brown>%s</color>", txt );
            }
            oss << txt << "\n";
        }
    }
    return oss.str();
}

static bool query_is_yes( std::string_view query )
{
    const std::string_view subquery = query.substr( 2 );

    return subquery == "yes" || subquery == "y" || subquery == "1" ||
           subquery == "true" || subquery == "t" || subquery == "on" ||
           subquery == _( "yes" );
}

recipe_subset filter_recipes( const recipe_subset &available_recipes,
                              std::string_view qry, const Character &crafter,
                              const std::function<void( size_t, size_t )> &progress_callback )
{
    size_t qry_begin = 0;
    size_t qry_end = 0;
    // The subset filtered so far.  Until the first filter applies it is available_recipes
    // itself, which is not copied (a copy of every known recipe on each keystroke).
    recipe_subset filtered_recipes;
    bool filtered = false;
    if( !name_fastpath::enabled ) {
        filtered_recipes = available_recipes;
        filtered = true;
    }
    const auto src = [&]() -> const recipe_subset & {
        return filtered ? filtered_recipes : available_recipes;
    };
    const auto set = [&]( recipe_subset && r ) {
        filtered_recipes = std::move( r );
        filtered = true;
    };
    do {
        // Find next ','
        qry_end = qry.find_first_of( ',', qry_begin );

        std::string qry_filter_str = trim( qry.substr( qry_begin, qry_end - qry_begin ) );
        // Process filter
        if( qry_filter_str.size() > 2 && qry_filter_str[1] == ':' ) {
            switch( qry_filter_str[0] ) {
                case 't':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::tool, progress_callback ) );
                    break;

                case 'c':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::component, progress_callback ) );
                    break;

                case 's':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::skill, progress_callback ) );
                    break;

                case 'p':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::primary_skill, progress_callback ) );
                    break;

                case 'Q':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::quality, progress_callback ) );
                    break;

                case 'q':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::quality_result, progress_callback ) );
                    break;

                case 'L':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::length, progress_callback ) );
                    break;

                case 'V':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::volume, progress_callback ) );
                    break;

                case 'M':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::mass, progress_callback ) );
                    break;

                case 'v':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::covers, progress_callback ) );
                    break;

                case 'e':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::layer, progress_callback ) );
                    break;

                case 'd':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::description_result, progress_callback ) );
                    break;

                case 'm': {
                    // get_learned_recipes lists NO nested_recipes
                    const recipe_subset &learned = crafter.get_learned_recipes();
                    recipe_subset temp_subset;
                    if( query_is_yes( qry_filter_str ) ) {
                        temp_subset = available_recipes.intersection( learned );
                    } else {
                        // nested_recipes cannot be learned so don't show them
                        temp_subset = available_recipes.difference( learned )
                                      .difference( recipe_dict.all_nested() );
                    }
                    set( src().intersection( temp_subset ) );
                    break;
                }

                case 'P':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::proficiency, progress_callback ) );
                    break;

                case 'b':
                    set( src().reduce( qry_filter_str.substr( 2 ), crafter,
                                       recipe_subset::search_type::book, progress_callback ) );
                    break;

                case 'l':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::difficulty, progress_callback ) );
                    break;

                case 'r': {
                    // TODO: this replaces filtered_recipes instead of intersecting,
                    // which breaks comma-chaining when r: appears after other filters.
                    // Prior filters in the chain are lost. Fix in a separate PR.
                    recipe_subset result;
                    for( const itype *e : item_controller->all() ) {
                        if( lcmatch( e->nname( 1 ), qry_filter_str.substr( 2 ) ) ) {
                            result.include( recipe_subset( available_recipes,
                                                           available_recipes.recipes_that_produce( e->get_id() ) ) );
                        }
                    }
                    set( std::move( result ) );

                    break;
                }

                case 'a':
                    set( src().reduce( qry_filter_str.substr( 2 ),
                                       recipe_subset::search_type::activity_level, progress_callback ) );
                    break;
                default:
                    break;
            }
        } else if( qry_filter_str.size() > 1 && qry_filter_str[0] == '-' ) {
            set( src().reduce( qry_filter_str.substr( 1 ),
                               recipe_subset::search_type::exclude_name, progress_callback ) );
        } else {
            set( src().reduce( qry_filter_str,
                               recipe_subset::search_type::name,
                               std::function<void( size_t, size_t )> {} ) );
        }

        qry_begin = qry_end + 1;
    } while( qry_end != std::string::npos );
    if( !filtered ) {
        return available_recipes;
    }
    return filtered_recipes;
}

bool &crafting_session_caches::estimate_cache_enabled()
{
    static bool on = std::getenv( "CATA_NO_CRAFT_ESTIMATE_CACHE" ) == nullptr;
    return on;
}

int64_t crafting_session_caches::expected_time_to_craft( const Character &crafter,
        const recipe &r, int batch_size )
{
    if( !estimate_cache_enabled() ) {
        return crafter.expected_time_to_craft( r, batch_size );
    }
    const auto key = std::make_tuple( &crafter, &r, batch_size );
    const auto found = expected_moves.find( key );
    if( found != expected_moves.end() ) {
        if( cache_verify::on() && cache_verify::main_thread() ) {
            cache_verify::check( [&]() {
                cache_verify::checked();
                cache_verify::rng_kept keep;
                const int64_t fresh = crafter.expected_time_to_craft( r, batch_size );
                if( fresh != found->second ) {
                    cache_verify::mismatch( "crafting estimate cache", "time",
                                            string_format( "%s x%d: remembered %d moves, fresh %d", r.ident().str(), batch_size,
                                                    found->second, fresh ) );
                }
            } );
        }
        return found->second;
    }
    const int64_t moves = crafter.expected_time_to_craft( r, batch_size );
    expected_moves.emplace( key, moves );
    return moves;
}

float crafting_session_caches::recipe_success_chance( const Character &crafter, const recipe &r )
{
    if( !estimate_cache_enabled() ) {
        return crafter.recipe_success_chance( r );
    }
    const auto key = std::make_pair( &crafter, &r );
    const auto found = success_chances.find( key );
    if( found != success_chances.end() ) {
        if( cache_verify::on() && cache_verify::main_thread() ) {
            cache_verify::check( [&]() {
                cache_verify::checked();
                cache_verify::rng_kept keep;
                const float fresh = crafter.recipe_success_chance( r );
                if( fresh != found->second ) {
                    cache_verify::mismatch( "crafting estimate cache", "success chance",
                                            string_format( "%s: remembered %g, fresh %g", r.ident().str(), found->second, fresh ) );
                }
            } );
        }
        return found->second;
    }
    const float chance = crafter.recipe_success_chance( r );
    success_chances.emplace( key, chance );
    return chance;
}

bool &recipe_filter_memo::enabled()
{
    static bool on = std::getenv( "CATA_NO_INCREMENTAL_RECIPE_FILTER" ) == nullptr;
    return on;
}

// the one term of a query that filter_recipes() treats as a plain name search, and
// whose matches shrink as it grows (lcmatch: lowercase substring of the name, or of
// the name without accents; pinyin matching is not known to)
static std::optional<std::string> plain_name_term( std::string_view qry )
{
    if( use_pinyin_search || qry.find( ',' ) != std::string_view::npos ) {
        return std::nullopt;
    }
    std::string term = trim( qry );
    if( ( term.size() > 2 && term[1] == ':' ) || ( term.size() > 1 && term[0] == '-' ) ) {
        return std::nullopt;
    }
    for( const char c : term ) {
        if( static_cast<unsigned char>( c ) >= 0x80 ) {
            return std::nullopt;
        }
    }
    return term;
}

recipe_subset recipe_filter_memo::filter( const recipe_subset &available_recipes,
        std::string_view qry, const Character &crafter,
        const std::function<void( size_t, size_t )> &progress_callback )
{
    const std::optional<std::string> term = enabled() ? plain_name_term( qry ) : std::nullopt;
    if( !term ) {
        return filter_recipes( available_recipes, qry, crafter, progress_callback );
    }
    // answers hold for the same recipes (and language, constant within a session)
    uint64_t fp = 1469598103934665603ULL ^ available_recipes.size();
    for( const recipe *r : available_recipes ) {
        fp = ( fp ^ reinterpret_cast<uintptr_t>( r ) ) * 1099511628211ULL;
    }
    if( fp != source_fingerprint ) {
        by_term.clear();
        source_fingerprint = fp;
    }
    // the longest earlier term this one extends: its matches hold all of ours
    const std::vector<const recipe *> *base = nullptr;
    size_t base_term_size = 0;
    for( const auto &[t, matches] : by_term ) {
        if( t.size() <= term->size() && term->compare( 0, t.size(), t ) == 0 &&
            ( base == nullptr || t.size() > base_term_size ) ) {
            base = &matches;
            base_term_size = t.size();
        }
    }
    // recipe_subset::search( term, search_type::name ), with its input polling
    std::vector<const recipe *> found;
    input_context ctxt;
    ctxt.register_action( "QUIT" );
    std::chrono::steady_clock::time_point next_input_check = std::chrono::steady_clock::now();
    auto base_it = base ? base->begin() : std::vector<const recipe *>::const_iterator();
    bool cut_short = false;
    for( const recipe *r : available_recipes ) {
        if( !test_mode && std::chrono::steady_clock::now() > next_input_check ) {
            next_input_check = std::chrono::steady_clock::now() + std::chrono::milliseconds( 250 );
            if( ctxt.handle_input( 1 ) == "QUIT" ) {
                cut_short = true;
                break;
            }
        }
        if( !*r || r->obsolete ) {
            continue;
        }
        // the result_name() call of the name search, made for every recipe as there
        const std::string name = r->result_name();
        bool candidate = true;
        if( base ) {
            while( base_it != base->end() && std::less<const recipe *>()( *base_it, r ) ) {
                ++base_it;
            }
            candidate = base_it != base->end() && *base_it == r;
        }
        if( candidate && lcmatch( name, *term ) ) {
            found.push_back( r );
        }
    }
    if( !cut_short ) {
        by_term[*term] = found;
        if( base != nullptr && cache_verify::on() && cache_verify::main_thread() ) {
            cache_verify::check( [&]() {
                // narrowed from an earlier term's matches: filtering everything gives the same
                cache_verify::checked();
                const recipe_subset fresh = filter_recipes( available_recipes, qry, crafter, nullptr );
                const std::set<const recipe *> a( found.begin(), found.end() );
                const std::set<const recipe *> b( fresh.begin(), fresh.end() );
                if( a != b ) {
                    cache_verify::mismatch( "crafting incremental filter", "matches",
                                            string_format( "\"%s\": %d narrowed, %d filtered in full", std::string( qry ),
                                                    a.size(), b.size() ) );
                }
            } );
        }
    }
    return recipe_subset( available_recipes, found );
}

const std::vector<SearchPrefix> prefixes = {
    //~ Example result description search term
    { 'q', to_translation( "metal sawing" ), to_translation( "<color_cyan>quality</color> of resulting item" ) },
    { 'd', to_translation( "reach attack" ), to_translation( "<color_cyan>full description</color> of resulting item (slow)" ) },
    { 'c', to_translation( "plank" ), to_translation( "<color_cyan>component</color> required to craft" ) },
    { 'p', to_translation( "tailoring" ), to_translation( "<color_cyan>primary skill</color> used to craft" ) },
    { 's', to_translation( "food handling" ), to_translation( "<color_cyan>any skill</color> used to craft" ) },
    { 'Q', to_translation( "fine bolt turning" ), to_translation( "<color_cyan>quality</color> required to craft" ) },
    { 't', to_translation( "soldering iron" ), to_translation( "<color_cyan>tool</color> required to craft" ) },
    { 'm', to_translation( "yes" ), to_translation( "recipe <color_cyan>memorized</color> (or not)" ) },
    { 'P', to_translation( "Blacksmithing" ), to_translation( "<color_cyan>proficiency</color> used to craft" ) },
    { 'b', to_translation( "chemistry textbook" ), to_translation( "<color_cyan>source</color> of the recipe" ) },
    { 'l', to_translation( "5" ), to_translation( "<color_cyan>difficulty</color> of the recipe as a number or range" ) },
    { 'r', to_translation( "buttermilk" ), to_translation( "recipe's (<color_cyan>by</color>)<color_cyan>products</color>" ) },
    { 'L', to_translation( "122 cm" ), to_translation( "result can contain item of <color_cyan>length</color>" ) },
    { 'V', to_translation( "450 ml" ), to_translation( "result can contain item of <color_cyan>volume</color>" ) },
    { 'M', to_translation( "250 kg" ), to_translation( "result can contain item of <color_cyan>mass</color>" ) },
    { 'v', to_translation( "head" ), to_translation( "<color_cyan>body part</color> the result covers" ) },
    { 'e', to_translation( "close to skin" ), to_translation( "<color_cyan>layer</color> the result covers" ) },
    { 'a', to_translation( "brisk" ), to_translation( "recipe's <color_cyan>activity level</color>" ) }
};

const translation filter_help_start = to_translation(
        "The default is to search result names.  Some single-character prefixes "
        "can be used with a colon <color_red>:</color> to search in other ways.  Additional filters "
        "are separated by commas <color_red>,</color>.\n"
        "Filtering by difficulty can accept range; "
        "<color_yellow>l</color><color_white>:5~10</color> for all recipes from difficulty 5 to 10.\n"
        "\n\n"
        "<color_white>Examples:</color>\n" );

// --- Recipe result info ---

static void insert_block_separator( std::vector<iteminfo> &info_vec,
                                    const std::string &title, int panel_width )
{
    info_vec.emplace_back( "DESCRIPTION", "--" );
    info_vec.emplace_back( "DESCRIPTION", std::string( center_text_pos( title, 0,
                           panel_width ), ' ' ) +
                           "<bold>" + title + "</bold>" );
    info_vec.emplace_back( "DESCRIPTION", "--" );
}

static void result_item_header( item &dummy_item, int quantity_per_batch,
                                std::vector<iteminfo> &info, const std::string &classification,
                                bool uses_charges, const recipe &rec, int batch_size,
                                const std::string &description = {} )
{
    int total_quantity = quantity_per_batch * batch_size;
    if( uses_charges ) {
        std::string display_name = ( description.empty() ? dummy_item.display_name() : description );
        dummy_item.charges = total_quantity;
        info.emplace_back( "DESCRIPTION",
                           "<bold>" + classification + ": </bold>" + display_name );
        dummy_item.charges /= total_quantity;
    } else {
        std::string display_name = ( description.empty() ? dummy_item.display_name(
                                         total_quantity ) : description );
        info.emplace_back( "DESCRIPTION",
                           "<bold>" + classification + ": </bold>" + display_name +
                           ( total_quantity == 1 ? "" : string_format( " (%d)", total_quantity ) ) );
    }
    if( dummy_item.has_flag( flag_VARSIZE ) &&
        dummy_item.has_flag( flag_FIT ) ) {
        std::vector<std::vector<item_comp> > item_component_reqs =
            rec.simple_requirements().get_components();
        bool has_varsize_components = false;
        for( const std::vector<item_comp> &component_options : item_component_reqs ) {
            for( const item_comp &component : component_options ) {
                const itype *type = item::find_type( component.type );
                if( type->has_flag( flag_VARSIZE ) ) {
                    has_varsize_components = true;
                    break;
                }
            }
            if( has_varsize_components ) {
                break;
            }
        }
        if( has_varsize_components ) {
            info.emplace_back( "DESCRIPTION",
                               _( "<bold>Note:</bold> If crafted from poorly-fitting components, the resulting item may also be poorly-fitted." ) );
        }
    }
}

static void result_item_details( item &dummy_item, int quantity_per_batch,
                                 std::vector<iteminfo> &details_info, const std::string &classification,
                                 bool uses_charges, const recipe &rec, int batch_size,
                                 const std::string &description = {},
                                 const iteminfo_query *query = nullptr )
{
    std::vector<iteminfo> temp_info;
    int total_quantity = quantity_per_batch * batch_size;
    result_item_header( dummy_item, quantity_per_batch, details_info, classification, uses_charges,
                        rec, batch_size, description );
    const iteminfo_query *q = query ? query : &iteminfo_query::all;
    if( uses_charges ) {
        dummy_item.charges *= total_quantity;
        dummy_item.info( temp_info, q, 1 );
        dummy_item.charges /= total_quantity;
    } else {
        dummy_item.info( temp_info, q, total_quantity );
    }
    details_info.insert( std::end( details_info ), std::begin( temp_info ), std::end( temp_info ) );
}

static void result_byproducts( const recipe &rec,
                               std::vector<iteminfo> &summary_info, std::vector<iteminfo> &details_info,
                               int batch_size, int panel_width )
{
    const std::string byproduct_string = _( "Byproduct" );

    for( const std::pair<const itype_id, int> &bp : rec.get_byproducts() ) {
        insert_block_separator( details_info, byproduct_string, panel_width );
        item dummy_item = item( bp.first );
        bool uses_charges = dummy_item.count_by_charges();
        result_item_header( dummy_item, bp.second, summary_info, _( "With byproduct" ), uses_charges,
                            rec, batch_size );
        result_item_details( dummy_item, bp.second, details_info, byproduct_string, uses_charges,
                             rec, batch_size );
    }
}

item get_recipe_result_item( const recipe &rec, Character &crafter )
{
    item dummy_result = item( rec.result(), calendar::turn, item::default_charges_tag{} );
    if( !rec.variant().empty() ) {
        dummy_result.set_itype_variant( rec.variant() );
    }
    if( dummy_result.has_flag( flag_VARSIZE ) && !dummy_result.has_flag( flag_FIT ) ) {
        item::sizing general_fit = dummy_result.get_sizing( crafter );
        if( general_fit == item::sizing::small_sized_small_char ||
            general_fit == item::sizing::human_sized_human_char ||
            general_fit == item::sizing::big_sized_big_char ||
            general_fit == item::sizing::ignore ) {
            dummy_result.set_flag( flag_FIT );
        }
    }
    if( dummy_result.count_by_charges() ) {
        dummy_result.charges = 1;
    }
    dummy_result.set_var( "recipe_exemplar", rec.ident().str() );
    return dummy_result;
}

// Build an iteminfo_query that hides sections irrelevant for crafting decisions,
// based on the result item type.  Always hidden: price, disassembly,
// "you know nothing you could craft with it".  Conditionally hidden: melee stats
// (unless it's a weapon), gun stats (unless it's a gun), armor stats (unless armor).
static const iteminfo_query &crafting_query_for_item( const item &it )
{
    // Sections always hidden during crafting
    static const std::vector<iteminfo_parts> always_hide = {
        iteminfo_parts::BASE_PRICE,
        iteminfo_parts::BASE_BARTER,
        iteminfo_parts::DESCRIPTION,
        iteminfo_parts::DESCRIPTION_COMPONENTS_DISASSEMBLE,
        iteminfo_parts::DESCRIPTION_CONTENTS,
        iteminfo_parts::DESCRIPTION_APPLICABLE_RECIPES,
        iteminfo_parts::DESCRIPTION_REPAIREDWITH,
    };

    static const std::vector<iteminfo_parts> melee_parts = {
        iteminfo_parts::BASE_DAMAGE,
        iteminfo_parts::BASE_TOHIT,
        iteminfo_parts::BASE_MOVES,
        iteminfo_parts::BASE_DPS,
        iteminfo_parts::BASE_STAMINA,
        iteminfo_parts::BASE_DPSTAM,
        iteminfo_parts::DESCRIPTION_MELEEDMG,
        iteminfo_parts::DESCRIPTION_MELEEDMG_CRIT,
        iteminfo_parts::DESCRIPTION_MELEEDMG_TYPES,
        iteminfo_parts::DESCRIPTION_MELEEDMG_MOVES,
        iteminfo_parts::DESCRIPTION_TECHNIQUES,
        iteminfo_parts::DESCRIPTION_APPLICABLEMARTIALARTS,
    };

    // Default: hide always_hide + melee
    static const iteminfo_query q_default = [&]() {
        std::vector<iteminfo_parts> hide = always_hide;
        hide.insert( hide.end(), melee_parts.begin(), melee_parts.end() );
        return iteminfo_query( iteminfo_query::all & ~iteminfo_query( hide ) );
    }
    ();

    // Weapons: hide always_hide only (keep melee)
    static const iteminfo_query q_melee = iteminfo_query(
            iteminfo_query::all & ~iteminfo_query( always_hide ) );

    if( it.is_melee() ) {
        return q_melee;
    }
    return q_default;
}

std::vector<iteminfo> recipe_result_info( const recipe &rec, Character &crafter,
        int batch_size, int panel_width, bool full_info )
{
    std::vector<iteminfo> info;
    std::vector<iteminfo> details_info;

    item dummy_result = get_recipe_result_item( rec, crafter );
    std::string result_description;
    if( dummy_result.is_null() ) {
        result_description = rec.get_description( crafter );
    }
    bool result_uses_charges = dummy_result.count_by_charges();
    int const makes_amount = rec.makes_amount();
    item dummy_container;

    const iteminfo_query *query = full_info ? nullptr : &crafting_query_for_item( dummy_result );

    const std::string result_string = _( "Result" );
    const std::string recipe_output_string = _( "Recipe Outputs" );
    const std::string recipe_result_string = _( "Recipe Result" );
    const std::string container_string = _( "Container" );
    const std::string in_container_string = _( "In sealed container" );
    const std::string container_info_string = _( "Container Information" );

    if( rec.container_id() == itype_id::NULL_ID() && !rec.has_byproducts() ) {
        insert_block_separator( details_info, recipe_result_string, panel_width );
        result_item_details( dummy_result, makes_amount, details_info, result_string,
                             result_uses_charges, rec, batch_size, result_description, query );
    } else {
        insert_block_separator( info, recipe_output_string, panel_width );
        if( rec.container_id() != itype_id::NULL_ID() ) {
            dummy_container = item( rec.container_id(), calendar::turn, item::default_charges_tag{} );
            result_item_header( dummy_result, makes_amount, info, recipe_result_string,
                                result_uses_charges, rec, batch_size );
            result_item_header( dummy_container, 1, info, in_container_string, false, rec, batch_size );
            insert_block_separator( details_info, recipe_result_string, panel_width );
            result_item_details( dummy_result, makes_amount, details_info, recipe_result_string,
                                 result_uses_charges, rec, batch_size, {}, query );
            insert_block_separator( details_info, container_info_string, panel_width );
            result_item_details( dummy_container, 1, details_info, container_string, false,
                                 rec, batch_size, {}, query );
        } else {
            result_item_header( dummy_result, makes_amount, info, recipe_result_string,
                                result_uses_charges, rec, batch_size );
            insert_block_separator( details_info, recipe_result_string, panel_width );
            result_item_details( dummy_result, makes_amount, details_info, recipe_result_string,
                                 result_uses_charges, rec, batch_size, {}, query );
        }
        if( rec.has_byproducts() ) {
            result_byproducts( rec, info, details_info, batch_size, panel_width );
        }
        info.emplace_back( "DESCRIPTION", "  " );
    }
    info.insert( std::end( info ), std::begin( details_info ), std::end( details_info ) );
    return info;
}

void color_result_info_by_reach( std::vector<iteminfo> &info, const recipe &rec,
                                 const Character &crafter )
{
    const itype_id result = rec.result();
    if( !result ) {
        return;
    }
    const temp_crafting_inventory &inv = crafter.crafting_inventory();
    const int nearby = inv.count_item( result );
    for( const std::string &label : {
             std::string( _( "Result" ) ), std::string( _( "Recipe Result" ) )
         } ) {
        // iteminfo keeps its text with the tags already turned into colors
        const std::string head = replace_colors( "<bold>" + label + ": </bold>" );
        const auto line = std::find_if( info.begin(), info.end(), [&head]( const iteminfo & i ) {
            return i.sType == "DESCRIPTION" && string_starts_with( i.sName, head );
        } );
        if( line != info.end() ) {
            //~ %d: how many of the recipe's result crafting can reach already
            line->sName += ", " + colorize( string_format( _( "%d nearby" ), nearby ),
                                           nearby > 0 ? c_yellow : c_light_gray );
            break;
        }
    }
    std::map<quality_id, itype::item_quality> gives = result->qualities;
    for( const auto &[q, iq] : result->charged_qualities ) {
        gives.emplace( q, iq );
    }
    for( const auto &[q, iq] : gives ) {
        const int level = iq.level;
        // the level and name as item::qualities_info marks them
        const std::string marked = replace_colors( string_format( "<info>%d %s</info>", level,
                                   q->name ) );
        const auto line = std::find_if( info.begin(), info.end(), [&marked]( const iteminfo & i ) {
            return i.sType == "QUALITIES" && i.sFmt.find( marked ) != std::string::npos;
        } );
        if( line == info.end() ) {
            continue;
        }
        // bionics, mutations and body parts aren't items in the inventory
        const int best = std::max( inv.max_quality( q ), crafter.max_quality( q ) );
        nc_color col;
        std::string note;
        if( best <= 0 ) {
            col = c_light_green;
            //~ after a tool quality the crafted item has: nothing within reach has it
            note = _( "new" );
        } else if( best < level ) {
            col = c_yellow;
            //~ %d: the best level of this quality within reach, below the crafted item's
            note = string_format( _( "you have %d" ), best );
        } else {
            // as good a level within reach: an upgrade only if this crafts faster
            const float have_speed = best_quality_speed_modifier( inv, crafter, q, level );
            if( iq.speed < have_speed - 0.005f ) {
                col = c_yellow;
                //~ %1$d: the best level within reach; %2$s: how many times faster this item crafts, e.g. "3.3"
                note = string_format( _( "you have %1$d, this is %2$s× faster" ), best,
                                      string_format( "%.2g", have_speed / iq.speed ) );
            } else {
                col = c_dark_gray;
                //~ %d: the best level of this quality within reach, at least the crafted item's
                note = string_format( _( "you have %d" ), best );
            }
        }
        std::string &s = line->sFmt;
        s.replace( s.find( marked ), marked.size(),
                   colorize( string_format( "%d %s", level, q->name ), col ) );
        s += " " + colorize( "(" + note + ")", col );
    }
}

// --- Recipe list pipeline ---

// The sort's crafting_cost_context (book bonuses nearby: a walk of the crafting
// inventory, drawing nothing), built once per crafter for the whole session: the
// crafting inventory does not change while the menu is open.  It used to be rebuilt
// for every list and every expanded nested group.  CATA_NO_SORT_CONTEXT_CACHE=1
// rebuilds it every time, as before.
bool sort_context_cache_enabled = std::getenv( "CATA_NO_SORT_CONTEXT_CACHE" ) == nullptr;

static const crafting_cost_context &session_sort_context( const Character &crafter,
        crafting_session_caches &session )
{
    if( !sort_context_cache_enabled ) {
        session.sort_contexts.erase( &crafter );
    }
    auto found = session.sort_contexts.find( &crafter );
    if( found == session.sort_contexts.end() ) {
        found = session.sort_contexts.emplace( &crafter,
                                               crafting_cost_context{ crafter.book_bonuses_nearby(), {} } ).first;
    } else if( cache_verify::on() ) {
        cache_verify::check( [&]() {
            // book bonuses nearby, asked again: the same factor for every proficiency
            cache_verify::checked();
            const book_proficiency_bonuses fresh = crafter.book_bonuses_nearby();
            for( const proficiency &p : proficiency::get_all() ) {
                if( fresh.fail_factor( p.prof_id() ) != found->second.books.fail_factor( p.prof_id() ) ||
                    fresh.time_factor( p.prof_id() ) != found->second.books.time_factor( p.prof_id() ) ) {
                    cache_verify::mismatch( "crafting sort context", "book bonuses",
                                            string_format( "%s: proficiency %s factors differ", crafter.get_name(),
                                                    p.prof_id().str() ) );
                    break;
                }
            }
        } );
    }
    return found->second;
}

static void recursively_expand_recipes( std::vector<const recipe *> &current,
                                        std::vector<int> &indent,
                                        std::map<const recipe *, availability> &availability_cache, int i,
                                        Character &crafter, bool unread_recipes_first, bool highlight_unread_recipes,
                                        const recipe_subset &available_recipes, const std::set<recipe_id> &hidden_recipes,
                                        bool camp_crafting, temp_crafting_inventory *inventory_override,
                                        crafting_session_caches &session )
{
    std::vector<const recipe *> tmp;
    for( const recipe_id &nested : current[i]->nested_category_data ) {

        if( available_recipes.contains( &nested.obj() )
            && hidden_recipes.find( nested ) == hidden_recipes.end()
          ) {
            tmp.push_back( &nested.obj() );
            indent.insert( indent.begin() + i + 1, indent[i] + 2 );
            cached_availability( availability_cache, crafter, nested.obj(), camp_crafting,
                                 inventory_override );
        }
    }

    const bool want_unread = highlight_unread_recipes && unread_recipes_first;
    const crafting_cost_context &sort_ctx = session_sort_context( crafter, session );
    std::stable_sort( tmp.begin(), tmp.end(), [
                       &crafter, &availability_cache, want_unread, &sort_ctx
    ]( const recipe * const a, const recipe * const b ) {
        const bool a_read = !want_unread || uistate.read_recipes.count( a->ident() );
        const bool b_read = !want_unread || uistate.read_recipes.count( b->ident() );
        return recipe_sort_compare( a, b,
                                    availability_cache.at( a ), availability_cache.at( b ),
                                    crafter, sort_ctx, a_read, b_read, want_unread );
    } );

    current.insert( current.begin() + i + 1, tmp.begin(), tmp.end() );
}

// TODO: Make this more efficient
static void expand_recipes( std::vector<const recipe *> &current,
                            std::vector<int> &indent,
                            std::map<const recipe *, availability> &availability_cache,
                            Character &crafter, bool unread_recipes_first, bool highlight_unread_recipes,
                            const recipe_subset &available_recipes, const std::set<recipe_id> &hidden_recipes,
                            bool camp_crafting, temp_crafting_inventory *inventory_override,
                            crafting_session_caches &session )
{
    for( size_t i = 0; i < current.size(); ++i ) {
        if( current[i]->is_nested()
            && uistate.expanded_recipes.find( current[i]->ident() ) != uistate.expanded_recipes.end()
          ) {
            recursively_expand_recipes( current, indent, availability_cache, i, crafter,
                                        unread_recipes_first, highlight_unread_recipes, available_recipes,
                                        hidden_recipes, camp_crafting, inventory_override, session );
        }
    }
}

std::string list_nested( Character &crafter, const recipe *rec,
                         const recipe_subset &available_recipes,
                         int indent_level )
{
    std::string description;
    availability avail( crafter, rec );
    if( rec->is_nested() ) {
        description += colorize( std::string( indent_level,
                                              ' ' ) + rec->result_name() + ":\n", avail.color() );
        for( const recipe_id &r : rec->nested_category_data ) {
            description += list_nested( crafter, &r.obj(), available_recipes, indent_level + 2 );
        }
    } else if( available_recipes.contains( rec ) ) {
        description += colorize( std::string( indent_level,
                                              ' ' ) + rec->result_name() + "\n", avail.color() );
    }

    return description;
}

recipe_list_data build_recipe_list(
    std::vector<const recipe *> picking,
    bool skip_hidden_filter,
    bool skip_sort,
    Character &crafter,
    bool camp_crafting,
    temp_crafting_inventory *inventory_override,
    bool highlight_unread,
    bool unread_first,
    std::map<const recipe *, availability> &availability_cache,
    const recipe_subset &available_recipes,
    crafting_session_caches *session_caches )
{
    recipe_list_data result;
    std::unique_ptr<crafting_session_caches> local_caches;
    if( !session_caches ) {
        local_caches = std::make_unique<crafting_session_caches>();
    }
    crafting_session_caches &session = session_caches ? *session_caches : *local_caches;

    if( skip_hidden_filter ) {
        result.entries = std::move( picking );
    } else {
        // available_recipes.contains() compares idents with every recipe in turn; the same
        // question answered from a set of the idents, built on first use.
        std::unordered_set<recipe_id> available_idents;
        bool have_idents = false;
        const auto available_contains = [&]( const recipe * r ) {
            if( !name_fastpath::enabled ) {
                return available_recipes.contains( r );
            }
            if( !have_idents ) {
                for( const recipe *e : available_recipes ) {
                    available_idents.insert( e->ident() );
                }
                have_idents = true;
            }
            return available_idents.count( r->ident() ) > 0;
        };
        for( const recipe *r : picking ) {
            if( uistate.hidden_recipes.find( r->ident() ) != uistate.hidden_recipes.end() ) {
                continue;
            }
            // Hide nested groups with no available child recipes
            if( r->is_nested() ) {
                bool has_child = false;
                for( const recipe_id &child : r->nested_category_data ) {
                    if( available_contains( &child.obj() ) ) {
                        has_child = true;
                        break;
                    }
                }
                if( !has_child ) {
                    continue;
                }
            }
            result.entries.push_back( r );
        }
        result.num_hidden = picking.size() - result.entries.size();
    }

    // Cache availability on first display
    for( const recipe *e : result.entries ) {
        cached_availability( availability_cache, crafter, *e, camp_crafting, inventory_override );
    }

    if( !skip_sort ) {
        const bool want_unread = highlight_unread && unread_first;
        const crafting_cost_context &sort_ctx = session_sort_context( crafter, session );
        if( name_fastpath::enabled ) {
            // The same comparison, with each recipe's availability, read state and name looked
            // up once instead of on every comparison.
            struct sort_entry {
                const recipe *r;
                const availability *avail;
                bool read;
                std::string name;
            };
            std::vector<sort_entry> keyed;
            keyed.reserve( result.entries.size() );
            for( const recipe *r : result.entries ) {
                keyed.push_back( { r, &availability_cache.at( r ),
                                   !want_unread || uistate.read_recipes.count( r->ident() ) > 0,
                                   r->result_name() } );
            }
            std::stable_sort( keyed.begin(), keyed.end(), [&crafter, want_unread, &sort_ctx](
            const sort_entry & a, const sort_entry & b ) {
                return recipe_sort_compare_impl( a.r, b.r, *a.avail, *b.avail, crafter, sort_ctx,
                                                 a.read, b.read, want_unread,
                [&a, &b]( const recipe * r ) -> const std::string & {
                    // only ever asked about a.r or b.r (equal names if they are the same)
                    return r == a.r ? a.name : b.name;
                } );
            } );
            for( size_t i = 0; i < keyed.size(); ++i ) {
                result.entries[i] = keyed[i].r;
            }
        } else {
            std::stable_sort( result.entries.begin(), result.entries.end(), [
                           &crafter, &availability_cache, want_unread, &sort_ctx
            ]( const recipe * const a, const recipe * const b ) {
                const bool a_read = !want_unread || uistate.read_recipes.count( a->ident() );
                const bool b_read = !want_unread || uistate.read_recipes.count( b->ident() );
                return recipe_sort_compare( a, b,
                                            availability_cache.at( a ), availability_cache.at( b ),
                                            crafter, sort_ctx, a_read, b_read, want_unread );
            } );
        }
    }

    // Set up indents and expand nested categories (must happen after sort)
    result.indent.assign( result.entries.size(), 0 );
    expand_recipes( result.entries, result.indent, availability_cache, crafter,
                    unread_first, highlight_unread, available_recipes, uistate.hidden_recipes,
                    camp_crafting, inventory_override, session );

    // Build the parallel availability vector
    result.available.reserve( result.entries.size() );
    std::transform( result.entries.begin(), result.entries.end(),
    std::back_inserter( result.available ), [&]( const recipe * e ) {
        return availability_cache.at( e );
    } );

    return result;
}

std::string approx_craft_time( int turns )
{
    if( turns <= 0 ) {
        return _( "no time" );
    }
    const int min = turns / 60;
    const int hr = min / 60;

    if( min == 0 ) {
        return _( "under a minute" );
    }
    if( min < 5 ) {
        const int m = ( turns + 59 ) / 60;
        return string_format( n_gettext( "about %d minute", "about %d minutes", m ), m );
    }
    if( min < 30 ) {
        const int m = ( ( min + 4 ) / 5 ) * 5;
        return string_format( n_gettext( "about %d minute", "about %d minutes", m ), m );
    }
    if( min < 60 ) {
        const int m = ( ( min + 9 ) / 10 ) * 10;
        if( m >= 60 ) {
            return _( "about 1 hour" );
        }
        return string_format( n_gettext( "about %d minute", "about %d minutes", m ), m );
    }
    if( hr < 3 ) {
        const int total_q = ( min + 14 ) / 15;
        const int h = total_q / 4;
        const int q = total_q % 4;
        if( q == 0 ) {
            return string_format( n_gettext( "about %d hour", "about %d hours", h ), h );
        }
        if( q == 2 ) {
            return string_format( _( "about %d.5 hours" ), h );
        }
        return string_format( _( "about %d h %d min" ), h, q * 15 );
    }
    if( hr < 6 ) {
        const int half_h = ( min + 29 ) / 30;
        const int h = half_h / 2;
        if( half_h % 2 ) {
            return string_format( _( "about %d.5 hours" ), h );
        }
        return string_format( n_gettext( "about %d hour", "about %d hours", h ), h );
    }
    if( hr < 18 ) {
        const int h = ( min + 59 ) / 60;
        return string_format( n_gettext( "about %d hour", "about %d hours", h ), h );
    }
    if( hr < 48 ) {
        const int h = ( ( hr + 3 ) / 4 ) * 4;
        if( h <= 24 ) {
            return _( "about a day" );
        }
        return string_format( _( "about %d hours" ), h );
    }
    const int d = ( hr + 23 ) / 24;
    return string_format( n_gettext( "about %d day", "about %d days", d ), d );
}

nc_color activity_level_color( float exertion )
{
    if( exertion >= 6.0f ) {
        return c_red;
    } else if( exertion >= 4.0f ) {
        return c_yellow;
    } else if( exertion >= 2.0f ) {
        return c_light_gray;
    }
    return c_green;
}

const std::string &find_tool_group_name( const std::vector<tool_comp> &alts )
{
    static std::map<std::vector<itype_id>, std::string> cache;
    static bool built = false;
    static const std::string empty;
    if( !built ) {
        for( const auto &pair : requirement_data::all() ) {
            const requirement_data &rdata = pair.second;
            if( !rdata.has_display_name() ) {
                continue;
            }
            for( const auto &tg : rdata.get_tools() ) {
                std::vector<itype_id> ids;
                ids.reserve( tg.size() );
                for( const tool_comp &tc : tg ) {
                    ids.push_back( tc.type );
                }
                std::sort( ids.begin(), ids.end() );
                cache.try_emplace( std::move( ids ), rdata.display_name() );
            }
        }
        built = true;
    }
    std::vector<itype_id> ids;
    ids.reserve( alts.size() );
    for( const tool_comp &tc : alts ) {
        ids.push_back( tc.type );
    }
    std::sort( ids.begin(), ids.end() );
    auto it = cache.find( ids );
    return it != cache.end() ? it->second : empty;
}
