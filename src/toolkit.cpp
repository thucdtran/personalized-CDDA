#include "toolkit.h"

#include <algorithm>
#include <set>
#include <string>
#include <tuple>
#include <utility>

#include "character.h"
#include "color.h"
#include "coordinates.h"
#include "item.h"
#include "item_factory.h"
#include "item_location.h"
#include "itype.h"
#include "json.h"
#include "map.h"
#include "map_scale_constants.h"
#include "output.h"
#include "point.h"
#include "requirements.h"
#include "string_formatter.h"
#include "string_input_popup.h"
#include "translations.h"
#include "uilist.h"
#include "visitable.h"

namespace toolkit
{

const std::string var_name = "item_toolkit";

bool has_toolkit( const item &it )
{
    return it.has_var( var_name );
}

std::string toolkit_of( const item &it )
{
    return it.get_var( var_name );
}

void set_toolkit( item &it, const std::string &name )
{
    if( name.empty() ) {
        it.erase_var( var_name );
    } else {
        it.set_var( var_name, name );
    }
}

bool is_penalty( const level &l )
{
    return l.value < 0;
}

bool better( const level &a, const level &b )
{
    if( a.value != b.value ) {
        return a.value > b.value;
    }
    return !a.needs_charge && b.needs_charge;
}

void offer( quality_levels &out, const quality_id &q, const source &src )
{
    auto it = out.find( q );
    if( it == out.end() ) {
        out.emplace( q, src );
    } else if( better( src.lvl, it->second.lvl ) ) {
        it->second = src;
    }
}

static void add_type_qualities( const item &it, quality_levels &out )
{
    // Penalty levels (below 0, e.g. a saw's -90 butchering) still count: the tool can do
    // the job, just badly, which beats not having the quality at all.
    const std::string name = it.label( 1 );
    for( const auto &q : it.type->qualities ) {
        offer( out, q.first, source{ level{ q.second.level, false }, name } );
    }
    for( const auto &q : it.type->charged_qualities ) {
        offer( out, q.first, source{ level{ q.second.level, true }, name } );
    }
}

void add_item_qualities( const item &it, bool with_contents, quality_levels &out )
{
    add_type_qualities( it, out );
    if( with_contents ) {
        for( const item *content : it.all_items_ptr( pocket_type::CONTAINER ) ) {
            add_type_qualities( *content, out );
        }
    }
}

quality_levels on_person( const Character &you )
{
    quality_levels out;
    you.visit_items( [&out]( const item_location & loc ) {
        add_type_qualities( *loc, out );
        return VisitResponse::NEXT;
    } );
    return out;
}

std::vector<quality_id> all_known_qualities()
{
    std::set<quality_id, quality_id::LexCmp> ids;
    for( const itype *t : item_controller->all() ) {
        for( const auto &q : t->qualities ) {
            ids.insert( q.first );
        }
        for( const auto &q : t->charged_qualities ) {
            ids.insert( q.first );
        }
    }
    return std::vector<quality_id>( ids.begin(), ids.end() );
}

// ---- registry ----

void registry::clear()
{
    records_.clear();
    renamed_.clear();
    deleted_.clear();
    target = compare_target::everything;
    target_toolkit.clear();
    show_missing = false;
}

static record make_record( const item &it, const std::optional<tripoint_abs_ms> &pos )
{
    record r;
    r.toolkit = toolkit_of( it );
    r.item_name = it.label( 1 );
    r.pos = pos;
    r.seen = calendar::turn;
    add_item_qualities( it, true, r.qualities );
    return r;
}

void registry::rename( const std::string &from, const std::string &to )
{
    if( from == to || to.empty() ) {
        return;
    }
    for( record &r : records_ ) {
        if( r.toolkit == from ) {
            r.toolkit = to;
        }
    }
    for( auto &entry : renamed_ ) {
        if( entry.second == from ) {
            entry.second = to;
        }
    }
    renamed_[from] = to;
    use_name( to );
    if( target_toolkit == from ) {
        target_toolkit = to;
    }
}

void registry::forget( const std::string &name )
{
    records_.erase( std::remove_if( records_.begin(), records_.end(), [&name]( const record & r ) {
        return r.toolkit == name;
    } ), records_.end() );
    for( auto it = renamed_.begin(); it != renamed_.end(); ) {
        if( it->second == name ) {
            deleted_.insert( it->first );
            it = renamed_.erase( it );
        } else {
            ++it;
        }
    }
    renamed_.erase( name );
    deleted_.insert( name );
    if( target == compare_target::one_toolkit && target_toolkit == name ) {
        target = compare_target::everything;
        target_toolkit.clear();
    }
}

void registry::use_name( const std::string &name )
{
    renamed_.erase( name );
    deleted_.erase( name );
}

bool registry::apply_pending( item &it ) const
{
    if( !has_toolkit( it ) ) {
        return false;
    }
    const std::string name = toolkit_of( it );
    if( deleted_.count( name ) ) {
        set_toolkit( it, "" );
        return true;
    }
    auto found = renamed_.find( name );
    if( found != renamed_.end() ) {
        set_toolkit( it, found->second );
        return true;
    }
    return false;
}

void registry::rescan( Character &you, map &here )
{
    std::vector<record> kept;
    for( record &r : records_ ) {
        if( r.pos && !here.inbounds( *r.pos ) ) {
            kept.push_back( std::move( r ) );
        }
    }

    you.visit_items( [this, &kept]( const item_location & loc ) {
        item_location mutable_loc( loc );
        item &it = *mutable_loc;
        apply_pending( it );
        if( has_toolkit( it ) ) {
            kept.push_back( make_record( it, std::nullopt ) );
        }
        return VisitResponse::NEXT;
    } );

    const int z_min = here.supports_zlevels() ? -OVERMAP_DEPTH : here.get_abs_sub().z();
    const int z_max = here.supports_zlevels() ? OVERMAP_HEIGHT : here.get_abs_sub().z();
    for( int z = z_min; z <= z_max; ++z ) {
        for( int x = 0; x < MAPSIZE_X; ++x ) {
            for( int y = 0; y < MAPSIZE_Y; ++y ) {
                const tripoint_bub_ms p( x, y, z );
                if( !here.has_items( p ) ) {
                    continue;
                }
                const tripoint_abs_ms abs = here.get_abs( p );
                for( const item &top : here.i_at( p ) ) {
                    top.visit_items( [this, &kept, &abs]( item * node, item * ) {
                        apply_pending( *node );
                        if( has_toolkit( *node ) ) {
                            kept.push_back( make_record( *node, abs ) );
                        }
                        return VisitResponse::NEXT;
                    } );
                }
            }
        }
    }
    records_ = std::move( kept );
}

std::vector<std::string> registry::toolkit_names() const
{
    std::set<std::string> names;
    for( const record &r : records_ ) {
        names.insert( r.toolkit );
    }
    return std::vector<std::string>( names.begin(), names.end() );
}

quality_levels registry::levels_of( const std::string &toolkit ) const
{
    quality_levels out;
    for( const record &r : records_ ) {
        if( r.toolkit == toolkit ) {
            for( const auto &q : r.qualities ) {
                offer( out, q.first, q.second );
            }
        }
    }
    return out;
}

quality_levels registry::levels_of_all() const
{
    quality_levels out;
    for( const record &r : records_ ) {
        for( const auto &q : r.qualities ) {
            offer( out, q.first, q.second );
        }
    }
    return out;
}

std::optional<time_point> registry::oldest_seen( const std::string &toolkit ) const
{
    std::optional<time_point> out;
    for( const record &r : records_ ) {
        if( r.toolkit == toolkit && ( !out || r.seen < *out ) ) {
            out = r.seen;
        }
    }
    return out;
}

quality_levels registry::comparison_levels( const Character &you ) const
{
    switch( target ) {
        case compare_target::person:
            return on_person( you );
        case compare_target::one_toolkit:
            return levels_of( target_toolkit );
        case compare_target::everything:
        default: {
            quality_levels out = levels_of_all();
            for( const auto &q : on_person( you ) ) {
                offer( out, q.first, q.second );
            }
            return out;
        }
    }
}

std::string registry::comparison_name() const
{
    switch( target ) {
        case compare_target::person:
            return _( "on you" );
        case compare_target::one_toolkit:
            return target_toolkit;
        case compare_target::everything:
        default:
            return _( "you and all toolkits" );
    }
}

static void write_levels( JsonOut &json, const quality_levels &levels )
{
    json.start_array();
    for( const auto &q : levels ) {
        json.start_array();
        json.write( q.first.str() );
        json.write( q.second.lvl.value );
        json.write( q.second.lvl.needs_charge );
        json.write( q.second.item_name );
        json.end_array();
    }
    json.end_array();
}

void registry::serialize( JsonOut &json ) const
{
    json.start_object();
    json.member( "target", static_cast<int>( target ) );
    json.member( "target_toolkit", target_toolkit );
    json.member( "show_missing", show_missing );
    json.member( "renamed", renamed_ );
    json.member( "deleted", deleted_ );
    json.member( "records" );
    json.start_array();
    for( const record &r : records_ ) {
        json.start_object();
        json.member( "toolkit", r.toolkit );
        json.member( "name", r.item_name );
        if( r.pos ) {
            json.member( "pos", *r.pos );
        }
        json.member( "seen", r.seen );
        json.member( "qualities" );
        write_levels( json, r.qualities );
        json.end_object();
    }
    json.end_array();
    json.end_object();
}

void registry::deserialize( const JsonObject &jo )
{
    clear();
    jo.allow_omitted_members();
    int t = static_cast<int>( compare_target::everything );
    jo.read( "target", t );
    target = static_cast<compare_target>( std::clamp( t, 0, 2 ) );
    jo.read( "target_toolkit", target_toolkit );
    jo.read( "show_missing", show_missing );
    jo.read( "renamed", renamed_ );
    jo.read( "deleted", deleted_ );
    for( JsonObject ro : jo.get_array( "records" ) ) {
        ro.allow_omitted_members();
        record r;
        ro.read( "toolkit", r.toolkit );
        ro.read( "name", r.item_name );
        if( ro.has_member( "pos" ) ) {
            tripoint_abs_ms p;
            ro.read( "pos", p );
            r.pos = p;
        }
        ro.read( "seen", r.seen );
        for( JsonArray qa : ro.get_array( "qualities" ) ) {
            const quality_id id( qa.get_string( 0 ) );
            if( !id.is_valid() ) {
                continue;
            }
            source s;
            s.lvl.value = qa.get_int( 1 );
            s.lvl.needs_charge = qa[2].get_bool();
            s.item_name = qa.get_string( 3 );
            r.qualities.emplace( id, s );
        }
        records_.push_back( std::move( r ) );
    }
}

registry &get_registry()
{
    static registry instance;
    return instance;
}

// ---- comparison ----

comparison compare( const item &it, const quality_levels &against )
{
    quality_levels mine;
    add_item_qualities( it, false, mine );
    comparison out;
    for( const auto &q : mine ) {
        auto found = against.find( q.first );
        if( found == against.end() ) {
            out.added.emplace_back( q.first, q.second.lvl );
        } else if( q.second.lvl.value > found->second.lvl.value ) {
            out.improved.emplace_back( q.first, found->second.lvl, q.second.lvl );
        }
    }
    return out;
}

static std::string level_text( const level &l )
{
    std::string ret = std::to_string( l.value );
    if( is_penalty( l ) ) {
        ret += _( " (penalty)" );
    }
    if( l.needs_charge ) {
        ret += _( " (needs charge)" );
    }
    return ret;
}

std::string compare_line( const item &it, const Character &you )
{
    if( it.type->qualities.empty() && it.type->charged_qualities.empty() ) {
        return std::string();
    }
    const registry &reg = get_registry();
    const comparison c = compare( it, reg.comparison_levels( you ) );
    if( c.added.empty() && c.improved.empty() ) {
        return std::string();
    }
    std::vector<std::string> parts;
    for( const auto &a : c.added ) {
        parts.push_back( string_format( _( "<good>NEW</good> %s %s" ),
                                        a.first.obj().name.translated(), level_text( a.second ) ) );
    }
    for( const auto &i : c.improved ) {
        parts.push_back( string_format( _( "%s <good>%d→%s</good>" ), std::get<0>( i ).obj().name.translated(),
                                        std::get<1>( i ).value, level_text( std::get<2>( i ) ) ) );
    }
    std::string joined;
    for( const std::string &p : parts ) {
        if( !joined.empty() ) {
            joined += " · ";
        }
        joined += p;
    }
    //~ %1$s: what the item is compared against, %2$s: list of new or improved qualities
    return string_format( _( "Versus <info>%1$s</info>: %2$s" ), reg.comparison_name(), joined );
}

// ---- tagging ----

static std::optional<std::string> ask_name( const std::string &title, const std::string &initial )
{
    string_input_popup popup;
    popup.title( title ).width( 30 ).max_length( 30 ).text( initial );
    const std::string name = popup.query_string();
    if( popup.canceled() || name.empty() ) {
        return std::nullopt;
    }
    return name;
}

bool choose( const std::vector<item *> &items, Character &you )
{
    if( items.empty() || items.front() == nullptr ) {
        return false;
    }
    registry &reg = get_registry();
    const std::string current = toolkit_of( *items.front() );
    const std::vector<std::string> names = reg.toolkit_names();

    uilist menu;
    menu.text = current.empty() ? _( "Add to which toolkit?" ) :
                string_format( _( "In toolkit <info>%s</info>.  Move to:" ), current );
    for( size_t i = 0; i < names.size(); ++i ) {
        const bool is_current = names[i] == current;
        menu.addentry( static_cast<int>( i ), !is_current, -1,
                       is_current ? string_format( _( "%s (current)" ), names[i] ) : names[i] );
    }
    const int new_entry = static_cast<int>( names.size() );
    const int remove_entry = new_entry + 1;
    menu.addentry( new_entry, true, 'n', _( "New toolkit…" ) );
    if( !current.empty() ) {
        menu.addentry( remove_entry, true, 'r', _( "Remove from toolkit" ) );
    }
    menu.query();

    std::string name;
    if( menu.ret >= 0 && menu.ret < new_entry ) {
        name = names[menu.ret];
    } else if( menu.ret == new_entry ) {
        std::optional<std::string> typed = ask_name( _( "New toolkit name:" ), std::string() );
        if( !typed ) {
            return false;
        }
        name = *typed;
    } else if( menu.ret != remove_entry || current.empty() ) {
        return false;
    }
    if( !name.empty() ) {
        reg.use_name( name );
    }
    for( item *it : items ) {
        if( it != nullptr ) {
            set_toolkit( *it, name );
        }
    }
    reg.rescan( you, get_map() );
    return true;
}

static void manage_toolkits( Character &you )
{
    registry &reg = get_registry();
    const std::vector<std::string> names = reg.toolkit_names();
    if( names.empty() ) {
        return;
    }
    uilist pick;
    pick.text = _( "Which toolkit?" );
    for( size_t i = 0; i < names.size(); ++i ) {
        pick.addentry( static_cast<int>( i ), true, -1, names[i] );
    }
    pick.query();
    if( pick.ret < 0 || pick.ret >= static_cast<int>( names.size() ) ) {
        return;
    }
    const std::string name = names[pick.ret];

    uilist action;
    action.text = string_format( _( "Toolkit <info>%s</info>" ), name );
    action.addentry( 0, true, 'r', _( "Rename" ) );
    action.addentry( 1, true, 'd', _( "Delete (untag its items)" ) );
    action.query();
    if( action.ret == 0 ) {
        std::optional<std::string> typed = ask_name( _( "Rename toolkit to:" ), name );
        if( typed && *typed != name ) {
            reg.rename( name, *typed );
        }
    } else if( action.ret == 1 ) {
        if( !query_yn( _( "Delete toolkit %s?  Its items stay where they are but are no longer tagged; items you are not near are untagged when you next are." ),
                       name ) ) {
            return;
        }
        reg.forget( name );
    } else {
        return;
    }
    // Apply to everything nearby now; the rest catches up on later rescans.
    reg.rescan( you, get_map() );
}

// ---- screen ----

static std::string cell_text( const quality_levels &levels, const quality_id &q )
{
    auto it = levels.find( q );
    if( it == levels.end() ) {
        return "-";
    }
    std::string ret = std::to_string( it->second.lvl.value );
    if( is_penalty( it->second.lvl ) ) {
        ret += "!";
    }
    if( it->second.lvl.needs_charge ) {
        ret += "*";
    }
    return ret;
}

static std::string pad( const std::string &s, int width )
{
    const int w = utf8_width( s );
    return w >= width ? s + " " : s + std::string( width - w, ' ' );
}

void show_screen( Character &you )
{
    registry &reg = get_registry();
    reg.rescan( you, get_map() );

    // Row entries use their index; the two settings sit far above any row count.
    enum : int { ENTRY_TARGET = 1000000, ENTRY_MISSING = 1000001, ENTRY_MANAGE = 1000002 };
    constexpr int name_width = 24;
    constexpr int col_width = 12;
    int selected = 0;

    while( true ) {
        const std::vector<std::string> names = reg.toolkit_names();
        std::vector<std::pair<std::string, quality_levels>> columns;
        columns.emplace_back( _( "On you" ), on_person( you ) );
        for( const std::string &n : names ) {
            columns.emplace_back( n, reg.levels_of( n ) );
        }

        std::vector<quality_id> rows;
        if( reg.show_missing ) {
            rows = all_known_qualities();
        } else {
            std::set<quality_id, quality_id::LexCmp> present;
            for( const auto &c : columns ) {
                for( const auto &q : c.second ) {
                    present.insert( q.first );
                }
            }
            rows.assign( present.begin(), present.end() );
        }

        uilist menu;
        menu.title = _( "Tool qualities" );
        menu.desc_enabled = true;
        std::string header = pad( _( "Quality" ), name_width );
        for( const auto &c : columns ) {
            header += pad( c.first.substr( 0, col_width - 1 ), col_width );
        }
        menu.text = string_format( "%s\n<color_dark_gray>%s</color>", header,
                                   _( "* needs charge, ! penalty (works, but poorly).  Toolkits are as last seen; open this near them to refresh." ) );

        menu.addentry_desc( ENTRY_TARGET, true, 'c',
                            string_format( _( "Compare examined items against: %s" ), reg.comparison_name() ),
                            _( "Item info shows which qualities an item would add or improve, compared to this." ) );
        menu.addentry_desc( ENTRY_MISSING, true, 'm',
                            string_format( _( "Show qualities nobody has: %s" ),
                                           reg.show_missing ? _( "yes" ) : _( "no" ) ),
                            _( "List every quality some item could give, including ones you lack." ) );
        menu.addentry_desc( ENTRY_MANAGE, !names.empty(), 't', _( "Rename or delete a toolkit…" ),
                            _( "To move or remove a single item, use the toolkit key on it in your inventory, the advanced inventory or its item menu." ) );

        for( size_t i = 0; i < rows.size(); ++i ) {
            const quality_id &q = rows[i];
            std::string line = pad( q.obj().name.translated(), name_width );
            std::string desc;
            bool anywhere = false;
            for( const auto &c : columns ) {
                line += pad( cell_text( c.second, q ), col_width );
                auto found = c.second.find( q );
                if( found != c.second.end() ) {
                    anywhere = true;
                    desc += string_format( _( "%s: %s (level %s)\n" ), c.first, found->second.item_name,
                                           level_text( found->second.lvl ) );
                }
            }
            for( const std::string &n : names ) {
                if( std::optional<time_point> seen = reg.oldest_seen( n ) ) {
                    desc += string_format( _( "%s last seen %s ago.\n" ), n,
                                           to_string_approx( calendar::turn - *seen ) );
                }
            }
            if( !anywhere ) {
                desc = _( "Nothing you have gives this quality." );
            }
            menu.addentry_desc( static_cast<int>( i ), true, -1, line, desc );
            if( !anywhere ) {
                menu.entries.back().text_color = c_light_red;
            }
        }
        menu.selected = std::min<int>( selected, static_cast<int>( menu.entries.size() ) - 1 );
        menu.query();
        selected = menu.selected;

        if( menu.ret == ENTRY_TARGET ) {
            uilist pick;
            pick.text = _( "Compare examined items against:" );
            pick.addentry( 0, true, -1, _( "Everything (you and all toolkits)" ) );
            pick.addentry( 1, true, -1, _( "Only what you carry" ) );
            for( size_t i = 0; i < names.size(); ++i ) {
                pick.addentry( 2 + static_cast<int>( i ), true, -1, names[i] );
            }
            pick.query();
            if( pick.ret == 0 ) {
                reg.target = compare_target::everything;
            } else if( pick.ret == 1 ) {
                reg.target = compare_target::person;
            } else if( pick.ret >= 2 && pick.ret < 2 + static_cast<int>( names.size() ) ) {
                reg.target = compare_target::one_toolkit;
                reg.target_toolkit = names[pick.ret - 2];
            }
        } else if( menu.ret == ENTRY_MISSING ) {
            reg.show_missing = !reg.show_missing;
        } else if( menu.ret == ENTRY_MANAGE ) {
            manage_toolkits( you );
        } else if( menu.ret < 0 ) {
            break;
        }
        // Choosing a quality row just keeps the screen open.
    }
}

} // namespace toolkit
