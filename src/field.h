#pragma once
#ifndef CATA_SRC_FIELD_H
#define CATA_SRC_FIELD_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <map>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "calendar.h"
#include "cata_lazy.h"
#include "color.h"
#include "effect_source.h"
#include "enums.h"
#include "field_type.h"
#include "map_scale_constants.h"
#include "type_id.h"

class Creature;
class field_block;

/**
 * Flat fields: the per-tile state of one field type in one submap's
 * field_block, one array per value (FLAT_DATA.md section 3.1). An entry in a
 * block keeps its address (so field_entry pointers work as before) but keeps
 * these values here, where the field loop reads them without touching the
 * entry objects.
 */
struct field_plane_data {
    std::array<int32_t, SEEX * SEEY> intensity;
    std::array<int32_t, SEEX * SEEY> age;     // turns
    std::array<int32_t, SEEX * SEEY> decay;   // turn; 0: not drawn yet
    std::array<uint8_t, SEEX * SEEY> alive;
    std::array<uint8_t, SEEX * SEEY> has_causer;

    // field_entry::is_field_alive()
    bool is_alive( int tile ) const {
        return intensity[tile] > 0 && alive[tile];
    }
    // field_entry::set_field_age()
    void set_age( int tile, int age_turns ) {
        decay[tile] = 0;
        age[tile] = age_turns;
    }
    // field_entry::set_field_intensity()
    void set_intensity( int tile, int v, int max_intensity ) {
        alive[tile] = v > 0;
        intensity[tile] = std::max( std::min( v, max_intensity ), 1 );
    }
    // field::add_field() on an existing entry, apart from its causer
    void add( int tile, int amount, int age_turns, int max_intensity ) {
        int prev_intensity = intensity[tile];
        if( !is_alive( tile ) ) {
            set_age( tile, age_turns );
            prev_intensity = 0;
        }
        set_intensity( tile, prev_intensity + amount, max_intensity );
    }
};

/**
 * An active or passive effect existing on a tile.
 * Each effect can vary in intensity and age (usually used as a time to live).
 */
class field_entry
{
    public:
        field_entry() : type( fd_null.id_or( INVALID_FIELD_TYPE_ID ) ), intensity( 1 ), age( 0_turns ),
            is_alive( false ) { }
        field_entry( const field_type_id &t, const int i, const time_duration &a,
                     effect_source source = effect_source() ) : type( t ),
            intensity( i ), age( a ), is_alive( true ) {
            set_causer( std::move( source ) );
        }
        // The causer lives in a side table keyed by the entry's address (it
        // is set on few entries, and keeping it out makes an entry 20 bytes
        // instead of 64): copies copy it, destruction drops it.
        field_entry( const field_entry &other );
        field_entry( field_entry &&other ) noexcept : field_entry( static_cast<const field_entry &>
                    ( other ) ) {}
        field_entry &operator=( const field_entry &other );
        field_entry &operator=( field_entry &&other ) noexcept {
            return *this = static_cast<const field_entry &>( other );
        }
        ~field_entry() {
            if( causer_flag() ) {
                drop_causer();
            }
        }

        nc_color color() const;

        std::string symbol() const;

        // return intensity level object corresponding to the current field intensity
        const field_intensity_level &get_intensity_level() const;

        //Returns the field_type_id of the current field entry.
        field_type_id get_field_type() const;

        // Allows you to modify the field_type_id of the current field entry.
        // This probably shouldn't be called outside of field::replace_field, as it
        // breaks the field drawing code and field lookup
        field_type_id set_field_type( const field_type_id &new_type );

        // Returns the maximum intensity of the current field entry.
        int get_max_field_intensity() const;
        // Returns the current intensity of the current field entry.
        int get_field_intensity() const {
            return home ? home->intensity[tile] : intensity;
        }
        // Allows you to modify the intensity of the current field entry.
        int set_field_intensity( int new_intensity );
        void mod_field_intensity( int mod );

        // Get the creature responsible for this field (if any). May be nullptr.
        Creature *get_causer() const;

        void set_causer( effect_source source );

        // Get direct access to the effect_source we're storing.
        effect_source get_effect_source() const;

        /// @returns @ref age.
        time_duration get_field_age() const {
            return home ? time_duration::from_turns( home->age[tile] ) : age;
        }
        /// Sets @ref age to the given value.
        /// @returns New value of @ref age.
        time_duration set_field_age( const time_duration &new_age );
        /// Adds given value to @ref age.
        /// @returns New value of @ref age.
        time_duration mod_field_age( const time_duration &mod_age ) {
            return set_field_age( get_field_age() + mod_age );
        }

        bool is_dangerous() const;
        bool is_mopsafe() const;

        //Returns the display name of the current field given its current intensity.
        //IE: light smoke, smoke, heavy smoke
        std::string name() const {
            return type.obj().get_name( get_field_intensity() - 1 );
        }

        //Returns true if this is an active field, false if it should be removed.
        bool is_field_alive() const {
            return home ? home->is_alive( tile ) : intensity > 0 && is_alive;
        }

        bool gas_can_spread() const {
            return is_field_alive() && type.obj().phase == phase_id::GAS && type.obj().percent_spread > 0;
        }

        void initialize_decay();
        void do_decay();
        /** do_decay() with the entry's type looked up already (the same type) */
        void do_decay( const field_type &ft );
        /** When the entry next loses intensity; time_point() (turn zero) if not drawn yet. */
        time_point get_decay_time() const {
            return home ? time_point::from_turn( home->decay[tile] ) : decay_time;
        }

        std::vector<field_effect> field_effects() const;

    private:
        // The field identifier.
        field_type_id type;
        // The intensity (higher is stronger), of the field entry.
        int intensity;
        // The age, of the field effect. 0 is permanent.
        time_duration age;
        // The time when the field will decay, initialized to 0.
        time_point decay_time;
        // True if this is an active field, false if it should be destroyed next check.
        bool is_alive;
        // The creature responsible for this field (if any) is in the side
        // table when this is set.
        bool has_causer = false;
        void drop_causer();
        // In a field_block: intensity, age, decay time and alive are in
        // home's arrays at tile (the members above are unused).
        field_plane_data *home = nullptr;
        int tile = 0;
        friend class field_block;
        bool causer_flag() const {
            return home ? home->has_causer[tile] != 0 : has_causer;
        }
        void set_causer_flag( bool v ) {
            if( home ) {
                home->has_causer[tile] = v;
            } else {
                has_causer = v;
            }
        }
        bool is_alive_raw() const {
            return home ? home->alive[tile] != 0 : is_alive;
        }
        void set_intensity_raw( int v ) {
            ( home ? home->intensity[tile] : intensity ) = v;
        }
        void set_alive_raw( bool v ) {
            if( home ) {
                home->alive[tile] = v;
            } else {
                is_alive = v;
            }
        }
        void set_age_raw( const time_duration &v ) {
            if( home ) {
                home->age[tile] = to_turns<int>( v );
            } else {
                age = v;
            }
        }
        void set_decay_raw( const time_point &v ) {
            if( home ) {
                home->decay[tile] = to_turn<int>( v );
            } else {
                decay_time = v;
            }
        }
};

/**
 * Flat field storage for one submap (FLAT_FIELDS: tools/perf/FLAT_DATA.md
 * section 3.1, split at submap boundaries because submaps own their fields).
 *
 * Every field type present in the submap gets a slot: one contiguous array of
 * SEEX * SEEY entries (in the same pair form as std::map's nodes), so a gas
 * entry's neighbours of the same type sit next to each other in memory instead
 * of in separately allocated tree nodes. Per tile, bit s of mask[tile] says
 * whether slot s holds an entry there. Entries never move while they exist, so
 * pointers to them stay valid exactly as long as a std::map node's would.
 * Slots are reused once empty; their order says nothing: iteration follows
 * the slots' type ids, i.e. the std::map's order.
 */
class field_block
{
    public:
        using value_type = std::pair<const field_type_id, field_entry>;
        static constexpr int tiles = SEEX * SEEY;
        static constexpr int max_slots = 64;

        field_block() = default;
        field_block( const field_block & ) = delete;
        field_block &operator=( const field_block & ) = delete;
        ~field_block();

        /** Slot holding type @p t, or -1. Slots are in type id order. */
        int find_slot( const field_type_id &t ) const {
            const int i = t.to_i();
            return i >= 0 && i < static_cast<int>( slot_of_type.size() ) ? slot_of_type[i] : -1;
        }
        bool has( int slot, int tile ) const {
            return slot >= 0 && ( ( mask[tile] >> slot ) & 1 ) != 0;
        }
        value_type &at( int slot, int tile ) {
            return slots[slot].entries[tile];
        }
        const value_type &at( int slot, int tile ) const {
            return slots[slot].entries[tile];
        }
        /** The values of slot @p slot's entries (see field_plane_data) */
        field_plane_data &plane( int slot ) {
            return *slots[slot].data;
        }
        const field_plane_data &plane( int slot ) const {
            return *slots[slot].data;
        }
        int slot_type( int slot ) const {
            return slots[slot].type.to_i();
        }
        /** The type id of the first entry at @p tile, -1 if none */
        int first_type( int tile ) const {
            const uint64_t m = mask[tile];
            return m == 0 ? -1 : slot_type( __builtin_ctzll( m ) );
        }
        /** The lowest type id above @p after_type present at @p tile, -1 if none */
        int next_type( int tile, int after_type ) const {
            // the first slot above the type (which may be gone from the block)
            const int s = find_slot( field_type_id( after_type ) );
            const int r = s >= 0 ? s + 1 : first_slot_from( after_type );
            const uint64_t m = r >= 64 ? 0 : mask[tile] & ( ~uint64_t( 0 ) << r );
            return m == 0 ? -1 : slot_type( __builtin_ctzll( m ) );
        }
        int count( int tile ) const {
            return __builtin_popcountll( mask[tile] );
        }
        /** Constructs the entry (there must be none of this type at the tile). */
        value_type &emplace( int tile, const field_type_id &t, const field_entry &e );
        void erase( int slot, int tile );

        std::array<uint64_t, tiles> mask{};

    private:
        // The arrays the field loop reads (data) are allocated apart from the
        // entry objects, which it doesn't touch.
        struct slot {
            field_type_id type = INVALID_FIELD_TYPE_ID;
            int count = 0;
            field_plane_data *data = nullptr;
            // constructed only where the mask says so
            value_type *entries = nullptr;
        };
        // sorted by type id; bit s of a mask word is slots[s]
        std::vector<slot> slots;
        std::vector<int8_t> slot_of_type;
        /** The first slot whose type id is not below @p type (slots.size() if none) */
        int first_slot_from( int type ) const {
            int r = 0;
            while( r < static_cast<int>( slots.size() ) && slot_type( r ) < type ) {
                ++r;
            }
            return r;
        }
        int make_slot( const field_type_id &t );
        void index_slots();
};

/**
 * A variable sized collection of field entries on a given map square.
 * It contains one (at most) entry of each field type (e. g. one smoke entry and one
 * fire entry, but not two fire entries).
 * Use @ref find_field to get the field entry of a specific type, or iterate over
 * all entries via @ref begin and @ref end (allows range based iteration).
 * There is @ref displayed_field_type to specific which field should be drawn on the map.
 *
 * Entries live either in the field's own std::map (standalone fields, copies,
 * and every field when flat fields are off: CATA_NO_FLAT_FIELDS) or in the
 * submap's field_block. Both behave the same: iteration in type id order,
 * entries inserted during iteration are visited if their type comes later,
 * pointers to entries stay valid until the entry is removed. Copying a field
 * copies its entries into the copy's own std::map.
 */
class field
{
    public:
        using value_type = std::pair<const field_type_id, field_entry>;

        template<bool Const>
        class iter
        {
                friend class field;
                using map_it = std::conditional_t<Const,
                      std::map<field_type_id, field_entry>::const_iterator,
                      std::map<field_type_id, field_entry>::iterator>;
                using block_ptr = std::conditional_t<Const, const field_block *, field_block *>;
                map_it mit{};
                block_ptr blk = nullptr;
                int tile = 0;
                // block: the current entry's type id (-1: end). The walk goes
                // on from it even if slots were added or removed meanwhile.
                int type = -1;
            public:
                using iterator_category = std::forward_iterator_tag;
                using value_type = field::value_type;
                using difference_type = std::ptrdiff_t;
                using reference = std::conditional_t<Const, const value_type &, value_type &>;
                using pointer = std::conditional_t<Const, const value_type *, value_type *>;

                iter() = default;
                explicit iter( map_it it ) : mit( it ) {}
                iter( block_ptr b, int t, int ty ) : blk( b ), tile( t ), type( ty ) {}
                // NOLINTNEXTLINE(google-explicit-constructor)
                operator iter<true>() const {
                    return blk ? iter<true>( blk, tile, type ) : iter<true>( mit );
                }
                reference operator*() const {
                    return blk ? blk->at( blk->find_slot( field_type_id( type ) ), tile ) : *mit;
                }
                pointer operator->() const {
                    return &**this;
                }
                iter &operator++() {
                    if( blk ) {
                        type = blk->next_type( tile, type );
                    } else {
                        ++mit;
                    }
                    return *this;
                }
                iter operator++( int ) {
                    iter ret = *this;
                    ++*this;
                    return ret;
                }
                bool operator==( const iter &o ) const {
                    return blk ? type == o.type : mit == o.mit;
                }
                bool operator!=( const iter &o ) const {
                    return !( *this == o );
                }
                /** block: the entry's type id; -1 at the end */
                int block_type() const {
                    return type;
                }
        };
        using iterator = iter<false>;
        using const_iterator = iter<true>;

        field();
        field( const field &other );
        field( field &&other ) noexcept;
        field &operator=( const field &other );
        field &operator=( field &&other ) noexcept;
        ~field() = default;

        /**
         * Returns a field entry corresponding to the field_type_id parameter passed in.
         * If no fields are found then nullptr is returned.
         * @param alive_only if true, returns non-null result only if field is alive
         */
        field_entry *find_field( const field_type_id &field_type_to_find, bool alive_only = true ) {
            if( !_displayed_field_type ) {
                return nullptr;
            }
            if( blk_ ) {
                const int s = blk_->find_slot( field_type_to_find );
                if( !blk_->has( s, tile_ ) ) {
                    return nullptr;
                }
                field_entry &e = blk_->at( s, tile_ ).second;
                return !alive_only || e.is_field_alive() ? &e : nullptr;
            }
            return find_field_in_map( field_type_to_find, alive_only );
        }
        /**
         * Returns a field entry corresponding to the field_type_id parameter passed in.
         * If no fields are found then nullptr is returned.
         * @param alive_only if true, returns non-null result only if field is alive
         */
        const field_entry *find_field( const field_type_id &field_type_to_find,
                                       bool alive_only = true ) const {
            return const_cast<field *>( this )->find_field( field_type_to_find, alive_only );
        }

        /**
         * Inserts the given field_type_id into the field list for a given tile if it does not already exist.
         * If you wish to modify an already existing field use find_field and modify the result.
         * Intensity defaults to 1, and age to 0 (permanent) if not specified.
         * The intensity is added to an existing field entry, but the age is only used for newly added entries.
         * @return false if the field_type_id already exists, true otherwise.
         */
        bool add_field( const field_type_id &field_type_to_add, int new_intensity = 1,
                        const time_duration &new_age = 0_turns, effect_source source = effect_source() );

        /**
         * Removes the field entry with a type equal to the field_type_id parameter.
         * Make sure to decrement the field counter in the submap if (and only if) the
         * function returns true.
         * @return True if the field was removed, false if it did not exist in the first place.
         */
        bool remove_field( const field_type_id &field_to_remove );
        /**
         * Make sure to decrement the field counter in the submap.
         * Removes the field entry, the iterator must point into this field and must be valid.
         */
        void remove_field( iterator it );

        /**
         * Removes all fields.
         * Don't forget to update field count in submap!
         */
        void clear();

        // Returns the number of fields existing on the current tile.
        unsigned int field_count() const;

        /**
         * Returns field type that should be drawn.
         */
        field_type_id displayed_field_type() const {
            return _displayed_field_type;
        }

        /**
         * Returns the intensity of the drawn tile
         */
        int displayed_intensity() const;

        description_affix displayed_description_affix() const;

        //Returns the vector iterator to begin searching through the list.
        iterator begin();
        const_iterator begin() const;

        //Returns the vector iterator to end searching through the list.
        iterator end();
        const_iterator end() const;

        /**
         * Returns the total move cost from all fields.
         */
        int total_move_cost() const;

        // Whether any individual field has a move cost below 0.
        bool any_negative_move_cost() const;

        /**
         * Moves this field's entries (unchanged: intensity, age, decay timer,
         * causer, alive) into @p blk at @p tile, or back into its own std::map
         * when @p blk is null. Used when a submap switches storage.
         */
        void set_storage( field_block *blk, int tile );
        bool in_block() const {
            return blk_ != nullptr;
        }

    private:
        field_entry *find_field_in_map( const field_type_id &field_type_to_find, bool alive_only );
        // the entries in either storage, in order (copies)
        std::vector<value_type> snapshot() const;
        void clear_storage();
        void insert_raw( const value_type &v );

        // A pointer lookup table of all field effects on the current tile.
        lazy<std::map<field_type_id, field_entry>> _field_type_list;
        //_displayed_field_type currently is equal to the last field added to the square. You can modify this behavior in the class functions if you wish.
        field_type_id _displayed_field_type;
        // flat storage (null: _field_type_list)
        field_block *blk_ = nullptr;
        int tile_ = 0;
};

/**
 * Flat field storage (field_block) for submaps' fields. On unless
 * CATA_NO_FLAT_FIELDS is set at startup. Changing it affects submaps created
 * afterwards; submap::set_flat_fields() converts an existing one.
 */
bool flat_fields_enabled();
void set_flat_fields_enabled( bool enabled );

/**
 * Tests (and CATA_FLAT_FIELDS_VERIFY=1): every terrain fact the field code
 * uses (submap::gas_passable()) is compared with a fresh computation;
 * differences are counted and reported with debugmsg.
 */
namespace flat_fields_check
{
extern bool verify;
extern uint64_t mismatches;
} // namespace flat_fields_check

// Kill switch for the field-processing fast paths (map::add_field, spread_gas,
// field_entry::do_decay). Off runs the original code, so tests can compare the
// two paths exactly. On by default.
void set_field_fast_paths_enabled( bool enabled );
bool field_fast_paths_enabled();

#endif // CATA_SRC_FIELD_H
