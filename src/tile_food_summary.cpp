#include "tile_food_summary.h"

#include <optional>

#include "character.h"
#include "enums.h"
#include "item.h"
#include "item_location.h"
#include "itype.h"
#include "map.h"
#include "map_selector.h"
#include "mapdata.h"
#include "options.h"
#include "pocket_type.h"
#include "ret_val.h"
#include "stomach.h"
#include "translations.h"
#include "value_ptr.h"

namespace tile_food_summary
{

std::string consume_denial( const Character &you, const item_location &loc )
{
    map &here = get_map();
    const item &it = *loc;

    if( it.made_of_from_type( phase_id::LIQUID ) &&
        loc.where() != item_location::type::container &&
        !here.has_flag_furn( ter_furn_flag::TFLAG_LIQUIDCONT, loc.pos_bub( here ) ) ) {
        return _( "Can't drink spilt liquids." );
    }
    if( it.made_of_from_type( phase_id::GAS ) &&
        loc.where() != item_location::type::container ) {
        return _( "Can't consume spilt gasses." );
    }
    if( it.is_medication() && !you.can_use_heal_item( it ) && !it.is_craft() ) {
        return _( "Your biology is not compatible with that item." );
    }
    const ret_val<edible_rating> res =
        it.is_medical_tool() ? ret_val<edible_rating>::make_success() : you.can_eat( it );
    if( !res.success() ) {
        return res.str();
    }
    return std::string();
}

static void add_recursive( const Character &you, item_location loc, totals &out )
{
    item &it = *loc;
    // Same filter as the Eat menu's list (minus medical tools, which have no calories).
    if( it.is_comestible() && you.can_consume_as_is( it ) && consume_denial( you, loc ).empty() ) {
        const int n = it.count();
        out.kcal += you.compute_effective_nutrients( it ).kcal() * n;
        out.quench += it.get_comestible()->quench * n;
        out.count += n;
    }
    // Every container pocket, not only see-through ones: the tile's item list already names
    // what is inside an opaque wrapper (e.g. "wrapper > protein ration [3]").
    for( item *content : it.all_items_top( pocket_type::CONTAINER ) ) {
        add_recursive( you, item_location( loc, content ), out );
    }
}

totals sum_at( const Character &you, map &here, const tripoint_bub_ms &pos )
{
    totals out;
    const map_cursor cursor( &here, pos );
    for( item &it : here.i_at( pos ) ) {
        add_recursive( you, item_location( cursor, &it ), out );
    }
    return out;
}

static std::optional<bool> &session_override()
{
    static std::optional<bool> value;
    return value;
}

bool shown()
{
    const std::optional<bool> &value = session_override();
    return value ? *value : get_option<bool>( "LOOK_FOOD_TOTALS" );
}

void toggle_shown()
{
    session_override() = !shown();
}

} // namespace tile_food_summary
