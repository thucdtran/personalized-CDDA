#include "field.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <new>
#include <random>
#include <unordered_map>
#include <utility>

#include "calendar.h"
#include "debug.h"
#include "effect_source.h"
#include "rng.h"

class Creature;

static const field_type_str_id field_fd_fire( "fd_fire" );

static bool field_fast_paths = true;

void set_field_fast_paths_enabled( bool enabled )
{
    field_fast_paths = enabled;
}

bool field_fast_paths_enabled()
{
    return field_fast_paths;
}

std::string field_entry::symbol() const
{
    return get_field_type()->get_symbol( get_field_intensity() - 1 );
}

nc_color field_entry::color() const
{
    return get_intensity_level().color;
}

const field_intensity_level &field_entry::get_intensity_level() const
{
    return get_field_type()->get_intensity_level( get_field_intensity() - 1 );
}

bool field_entry::is_dangerous() const
{
    return get_intensity_level().dangerous;
}

bool field_entry::is_mopsafe() const
{
    return !get_intensity_level().dangerous || get_field_type()->mopsafe;
}

field_type_id field_entry::get_field_type() const
{
    return type;
}

field_type_id field_entry::set_field_type( const field_type_id &new_type )
{
    type = new_type;
    return type;
}

int field_entry::get_max_field_intensity() const
{
    return type.obj().get_max_intensity();
}

int field_entry::set_field_intensity( int new_intensity )
{
    set_alive_raw( new_intensity > 0 );
    const int v = std::max( std::min( new_intensity, get_max_field_intensity() ), 1 );
    set_intensity_raw( v );
    return v;

}

void field_entry::mod_field_intensity( int mod )
{
    set_field_intensity( get_field_intensity() + mod );
}


namespace
{
// field_entry's causers (see field_entry::has_causer), by entry address
std::unordered_map<const field_entry *, effect_source> &field_causers()
{
    static std::unordered_map<const field_entry *, effect_source> causers;
    return causers;
}

bool is_empty_source( const effect_source &s )
{
    return !s.get_character_id() && !s.get_faction_id() && !s.get_mfaction_id();
}
} // namespace

field_entry::field_entry( const field_entry &other ) : type( other.type ),
    intensity( other.get_field_intensity() ), age( other.get_field_age() ),
    decay_time( other.get_decay_time() ), is_alive( other.is_alive_raw() )
{
    if( other.causer_flag() ) {
        set_causer( other.get_effect_source() );
    }
}

field_entry &field_entry::operator=( const field_entry &other )
{
    if( this == &other ) {
        return *this;
    }
    type = other.type;
    set_intensity_raw( other.get_field_intensity() );
    set_age_raw( other.get_field_age() );
    set_decay_raw( other.get_decay_time() );
    set_alive_raw( other.is_alive_raw() );
    set_causer( other.get_effect_source() );
    return *this;
}

void field_entry::drop_causer()
{
    field_causers().erase( this );
    set_causer_flag( false );
}

Creature *field_entry::get_causer() const
{
    return get_effect_source().resolve_creature();
}

void field_entry::set_causer( effect_source source )
{
    if( is_empty_source( source ) ) {
        if( causer_flag() ) {
            drop_causer();
        }
        return;
    }
    field_causers()[this] = std::move( source );
    set_causer_flag( true );
}

effect_source field_entry::get_effect_source() const
{
    if( !causer_flag() ) {
        return effect_source();
    }
    return field_causers().at( this );
}

time_duration field_entry::set_field_age( const time_duration &new_age )
{
    set_decay_raw( time_point() );
    set_age_raw( new_age );
    return new_age;
}

void field_entry::initialize_decay()
{
    if( type.obj().linear_half_life ) {
        set_decay_raw( calendar::turn - get_field_age() + type.obj().half_life );
    } else {
        std::exponential_distribution<> d( 1.0f / ( M_LOG2E * to_turns<float>
                                           ( type.obj().half_life ) ) );
        set_decay_raw( calendar::turn - get_field_age() + time_duration::from_turns( d(
                           rng_get_engine() ) ) );
    }
}

void field_entry::do_decay()
{
    do_decay( type.obj() );
}

void field_entry::do_decay( const field_type &ft )
{
    // Bypass set_field_age() so we don't reset decay_time;
    const time_duration new_age = get_field_age() + 1_turns;
    set_age_raw( new_age );
    if( ft.half_life > 0_turns && new_age > 0_turns ) {
        // Legacy handling for fire because it's weird and complicated.
        // (Fast path: compare the type's own string id, which needs no
        // string_id -> int_id lookup.)
        if( field_fast_paths ? ft.id == field_fd_fire : type == field_fd_fire ) {
            if( to_turns<int>( type->half_life ) < dice( 2, to_turns<int>( new_age ) ) ) {
                set_field_age( 0_turns );
                set_field_intensity( get_field_intensity() - 1 );
            }
            return;
        }
        if( get_decay_time() == calendar::turn_zero ) {
            initialize_decay();
        }
        if( get_decay_time() <= calendar::turn ) {
            set_field_age( 0_turns );
            set_field_intensity( get_field_intensity() - 1 );
        }
    }
}

static bool flat_fields = std::getenv( "CATA_NO_FLAT_FIELDS" ) == nullptr;

bool flat_fields_enabled()
{
    return flat_fields;
}

void set_flat_fields_enabled( bool enabled )
{
    flat_fields = enabled;
}

// ---------------------------------------------------------------------------
// field_block

field_block::~field_block()
{
    for( slot &s : slots ) {
        const int si = static_cast<int>( &s - slots.data() );
        for( int t = 0; t < tiles; ++t ) {
            if( has( si, t ) ) {
                s.entries[t].~value_type();
            }
        }
        ::operator delete( static_cast<void *>( s.entries ) );
        delete s.data;
    }
}

void field_block::index_slots()
{
    for( int8_t &v : slot_of_type ) {
        v = -1;
    }
    for( size_t i = 0; i < slots.size(); ++i ) {
        const int ti = slots[i].type.to_i();
        if( static_cast<int>( slot_of_type.size() ) <= ti ) {
            slot_of_type.resize( ti + 1, -1 );
        }
        slot_of_type[ti] = static_cast<int8_t>( i );
    }
}

int field_block::make_slot( const field_type_id &t )
{
    if( static_cast<int>( slots.size() ) >= max_slots ) {
        debugmsg( "more than %d field types in one submap", max_slots );
        return -1;
    }
    // keep the slots in type id order: insert at r, move the mask bits of
    // slots r.. one up
    int r = 0;
    while( r < static_cast<int>( slots.size() ) && slot_type( r ) < t.to_i() ) {
        ++r;
    }
    const uint64_t low = ( uint64_t( 1 ) << r ) - 1;
    for( uint64_t &m : mask ) {
        m = ( m & low ) | ( ( m & ~low ) << 1 );
    }
    slot s;
    s.type = t;
    s.data = new field_plane_data;
    s.entries = static_cast<value_type *>( ::operator new( sizeof( value_type ) * tiles ) );
    slots.insert( slots.begin() + r, s );
    index_slots();
    return r;
}

field_block::value_type &field_block::emplace( int tile, const field_type_id &t,
        const field_entry &e )
{
    int si = find_slot( t );
    if( si < 0 ) {
        si = make_slot( t );
    }
    slot &s = slots[si];
    value_type *v = new( &s.entries[tile] ) value_type( t, e );
    // the values move into the slot's arrays
    field_entry &fe = v->second;
    field_plane_data &d = *s.data;
    d.intensity[tile] = fe.intensity;
    d.age[tile] = to_turns<int>( fe.age );
    d.decay[tile] = to_turn<int>( fe.decay_time );
    d.alive[tile] = fe.is_alive ? 1 : 0;
    d.has_causer[tile] = fe.has_causer ? 1 : 0;
    fe.home = &d;
    fe.tile = tile;
    mask[tile] |= uint64_t( 1 ) << si;
    ++s.count;
    return *v;
}

void field_block::erase( int si, int tile )
{
    slot &s = slots[si];
    s.entries[tile].~value_type();
    mask[tile] &= ~( uint64_t( 1 ) << si );
    if( --s.count == 0 ) {
        // nothing in the slot can be referenced any more: drop it and move
        // the mask bits of the slots above it one down
        ::operator delete( static_cast<void *>( s.entries ) );
        delete s.data;
        slots.erase( slots.begin() + si );
        const uint64_t low = ( uint64_t( 1 ) << si ) - 1;
        for( uint64_t &m : mask ) {
            m = ( m & low ) | ( ( m >> 1 ) & ~low );
        }
        index_slots();
    }
}

// ---------------------------------------------------------------------------
// field

field::field()
    : _displayed_field_type( fd_null.id_or( INVALID_FIELD_TYPE_ID ) )
{
}

field::field( const field &other )
    : _displayed_field_type( other._displayed_field_type )
{
    for( const value_type &v : other ) {
        _field_type_list->emplace( v.first, v.second );
    }
}

field::field( field &&other ) noexcept
    : field( static_cast<const field &>( other ) )
{
}

field &field::operator=( const field &other )
{
    if( this == &other ) {
        return *this;
    }
    // copy first: other may share this field's block
    const std::vector<value_type> entries = other.snapshot();
    clear_storage();
    for( const value_type &v : entries ) {
        insert_raw( v );
    }
    _displayed_field_type = other._displayed_field_type;
    return *this;
}

field &field::operator=( field &&other ) noexcept
{
    return *this = static_cast<const field &>( other );
}

std::vector<field::value_type> field::snapshot() const
{
    std::vector<value_type> ret;
    for( const value_type &v : *this ) {
        ret.emplace_back( v.first, v.second );
    }
    return ret;
}

void field::clear_storage()
{
    if( blk_ ) {
        // (erasing a slot's last entry moves the slots above it down: read
        // the mask word afresh each time)
        while( blk_->mask[tile_] != 0 ) {
            blk_->erase( __builtin_ctzll( blk_->mask[tile_] ), tile_ );
        }
    } else {
        _field_type_list->clear();
    }
}

void field::insert_raw( const value_type &v )
{
    if( blk_ ) {
        blk_->emplace( tile_, v.first, v.second );
    } else {
        _field_type_list->emplace( v.first, v.second );
    }
}

void field::set_storage( field_block *blk, int tile )
{
    if( blk == blk_ && ( blk == nullptr || tile == tile_ ) ) {
        return;
    }
    const std::vector<value_type> entries = snapshot();
    clear_storage();
    blk_ = blk;
    tile_ = tile;
    for( const value_type &v : entries ) {
        insert_raw( v );
    }
}

field_entry *field::find_field_in_map( const field_type_id &field_type_to_find,
                                       const bool alive_only )
{
    const auto it = _field_type_list->find( field_type_to_find );
    if( it != _field_type_list->end() && ( !alive_only || it->second.is_field_alive() ) ) {
        return &it->second;
    }
    return nullptr;
}

/*
Function: add_field
Inserts the given field_type_id into the field list for a given tile if it does not already exist.
Returns false if the field_type_id already exists, true otherwise.
If the field already exists, it will return false BUT it will add the intensity/age to the current values for upkeep.
If you wish to modify an already existing field use find_field and modify the result.
Intensity defaults to 1, and age to 0 (permanent) if not specified.
*/
bool field::add_field( const field_type_id &field_type_to_add, const int new_intensity,
                       const time_duration &new_age, effect_source source )
{
    // sanity check, we don't want to store fd_null
    if( !field_type_to_add ) {
        return false;
    }
    if( blk_ ) {
        const int s = blk_->find_slot( field_type_to_add );
        if( blk_->has( s, tile_ ) ) {
            // the code below for an existing entry, on the slot's arrays
            // (set_field_age(), set_field_intensity()); only a causer to set
            // or drop touches the entry
            field_plane_data &d = blk_->plane( s );
            int prev_intensity = d.intensity[tile_];
            if( !( d.intensity[tile_] > 0 && d.alive[tile_] ) ) {
                d.decay[tile_] = 0;
                d.age[tile_] = to_turns<int>( new_age );
                prev_intensity = 0;
            }
            const int v = prev_intensity + new_intensity;
            d.alive[tile_] = v > 0;
            d.intensity[tile_] = std::max( std::min( v, field_type_to_add.obj().get_max_intensity() ), 1 );
            if( d.has_causer[tile_] || !is_empty_source( source ) ) {
                blk_->at( s, tile_ ).second.set_causer( source );
            }
            return false;
        }
    }
    field_entry *existing = nullptr;
    if( blk_ ) {
        const int s = blk_->find_slot( field_type_to_add );
        if( blk_->has( s, tile_ ) ) {
            existing = &blk_->at( s, tile_ ).second;
        }
    } else {
        auto it = _field_type_list->find( field_type_to_add );
        if( it != _field_type_list->end() ) {
            existing = &it->second;
        }
    }
    if( existing != nullptr ) {
        //Already exists, but lets update it. This is tentative.
        int prev_intensity = existing->get_field_intensity();
        if( !existing->is_field_alive() ) {
            existing->set_field_age( new_age );
            prev_intensity = 0;
        }
        existing->set_field_intensity( prev_intensity + new_intensity );
        existing->set_causer( source );
        return false;
    }
    if( !_displayed_field_type ||
        field_type_to_add.obj().priority >= _displayed_field_type.obj().priority ) {
        _displayed_field_type = field_type_to_add;
    }
    if( blk_ ) {
        blk_->emplace( tile_, field_type_to_add, field_entry( field_type_to_add, new_intensity, new_age,
                       source ) );
    } else {
        _field_type_list[field_type_to_add] = field_entry( field_type_to_add, new_intensity, new_age,
                                              source );
    }
    return true;
}

bool field::remove_field( const field_type_id &field_to_remove )
{
    if( blk_ ) {
        const int s = blk_->find_slot( field_to_remove );
        if( !blk_->has( s, tile_ ) ) {
            return false;
        }
        remove_field( iterator( blk_, tile_, field_to_remove.to_i() ) );
        return true;
    }
    const auto it = _field_type_list->find( field_to_remove );
    if( it == _field_type_list->end() ) {
        return false;
    }
    remove_field( iterator( it ) );
    return true;
}

void field::remove_field( iterator const it )
{
    if( blk_ ) {
        blk_->erase( blk_->find_slot( field_type_id( it.type ) ), tile_ );
    } else {
        _field_type_list->erase( it.mit );
    }
    _displayed_field_type = fd_null;
    for( auto &fld : *this ) {
        if( !_displayed_field_type || fld.first.obj().priority >= _displayed_field_type.obj().priority ) {
            _displayed_field_type = fld.first;
        }
    }
}

void field::clear()
{
    clear_storage();
    _displayed_field_type = fd_null;
}

/*
Function: field_count
Returns the number of fields existing on the current tile.
*/
unsigned int field::field_count() const
{
    if( blk_ ) {
        return blk_->count( tile_ );
    }
    return _field_type_list->size();
}

field::iterator field::begin()
{
    if( blk_ ) {
        return iterator( blk_, tile_, blk_->first_type( tile_ ) );
    }
    return iterator( _field_type_list->begin() );
}

field::const_iterator field::begin() const
{
    if( blk_ ) {
        return const_iterator( blk_, tile_, blk_->first_type( tile_ ) );
    }
    return const_iterator( _field_type_list->cbegin() );
}

field::iterator field::end()
{
    if( blk_ ) {
        return iterator( blk_, tile_, -1 );
    }
    return iterator( _field_type_list->end() );
}

field::const_iterator field::end() const
{
    if( blk_ ) {
        return const_iterator( blk_, tile_, -1 );
    }
    return const_iterator( _field_type_list->cend() );
}

description_affix field::displayed_description_affix() const
{
    return _displayed_field_type.obj().desc_affix;
}

int field::displayed_intensity() const
{
    return find_field( _displayed_field_type, false )->get_field_intensity();
}

int field::total_move_cost() const
{
    int current_cost = 0;
    for( const auto &fld : *this ) {
        current_cost += fld.second.get_intensity_level().move_cost;
    }
    return current_cost;
}

bool field::any_negative_move_cost() const
{
    for( const auto &fld : *this ) {
        if( fld.second.get_intensity_level().move_cost < 0 ) {
            return true;
        }
    }
    return false;
}

std::vector<field_effect> field_entry::field_effects() const
{
    return type->get_intensity_level( get_field_intensity() - 1 ).field_effects;
}
