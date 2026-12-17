#pragma once
#ifndef CATA_SRC_ITEM_WEIGHT_EPOCH_H
#define CATA_SRC_ITEM_WEIGHT_EPOCH_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <utility>

// Change tracking for cached pocket weights (see tools/perf/ITEM_WEIGHT_CACHE.md).
//
// item_pocket caches the summed weight of its contents. A cache entry is valid
// only while item_weight_epoch::value equals the value it was stamped with.
// Every change to anything item::weight() reads, on any item anywhere, bumps
// the value, so a cached sum can never outlive a change to the items it
// covers, however deeply they are nested (items have no parent pointers, so
// a targeted invalidation is not possible). What bumps it:
//  * writes to item::charges (item_charges below);
//  * any change to the sequence of a pocket's item list, an item's pocket list
//    or its attached pockets (weight_tracked below), including moving from
//    them, and any assignment to an item or a pocket;
//  * item type and corpse changes, the "weight"/"integral_weight" item vars,
//    the weight-relevant hot flags, item deserialization, and item type
//    reloads (explicit calls next to those writes).
namespace item_weight_epoch
{
inline uint64_t value = 1;
inline void bump()
{
    ++value;
}
// Kill switch: false when the environment sets CATA_ITEM_WEIGHT_CACHE=0.
// Tests may flip it with set_cache_enabled() to compare against the uncached
// computation.
bool cache_enabled();
void set_cache_enabled( bool enabled );
// Verification mode, CATA_ITEM_WEIGHT_CACHE_VERIFY=1: every cache hit is
// recomputed and a mismatch raises a debugmsg (which fails a test run).
bool cache_verify();
void set_cache_verify( bool verify );
} // namespace item_weight_epoch

// item::charges. Reads like an int; every write bumps the epoch.
class item_charges
{
    public:
        item_charges() = default;
        explicit item_charges( int v ) : value_( v ) {}
        // a new item is in no container yet: copying needs no bump
        item_charges( const item_charges & ) = default;
        item_charges &operator=( const item_charges &rhs ) {
            value_ = rhs.value_;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator=( int v ) {
            value_ = v;
            item_weight_epoch::bump();
            return *this;
        }
        // NOLINTNEXTLINE(google-explicit-constructor)
        operator int() const {
            return value_;
        }
        item_charges &operator+=( int v ) {
            value_ += v;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator-=( int v ) {
            value_ -= v;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator*=( int v ) {
            value_ *= v;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator/=( int v ) {
            value_ /= v;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator++() {
            ++value_;
            item_weight_epoch::bump();
            return *this;
        }
        item_charges &operator--() {
            --value_;
            item_weight_epoch::bump();
            return *this;
        }
        int operator++( int ) {
            item_weight_epoch::bump();
            return value_++;
        }
        int operator--( int ) {
            item_weight_epoch::bump();
            return value_--;
        }
        // For an item that is in no container and that nothing caches (a
        // scratch prototype): set without bumping.
        void set_untracked( int v ) {
            value_ = v;
        }
    private:
        int value_ = 0;
};

// fmt (string_format, add_msg, debugmsg) formats it as its int value
inline int format_as( const item_charges &c )
{
    return c;
}

template<>
struct std::hash<item_charges> {
    std::size_t operator()( const item_charges &c ) const noexcept {
        return std::hash<int>()( c );
    }
};

// A container of items (or of pockets) whose every change to the sequence
// (insert, erase, splice, clear, sort, assignment, moving from it...) bumps
// the epoch. Element access is free; changes to an element bump through that
// element's own tracked members.
template<typename C>
class weight_tracked
{
    public:
        using container_type = C;
        using value_type = typename C::value_type;
        using size_type = typename C::size_type;
        using difference_type = typename C::difference_type;
        using reference = typename C::reference;
        using const_reference = typename C::const_reference;
        using iterator = typename C::iterator;
        using const_iterator = typename C::const_iterator;
        using reverse_iterator = typename C::reverse_iterator;
        using const_reverse_iterator = typename C::const_reverse_iterator;

        weight_tracked() = default;
        explicit weight_tracked( const C &c ) : c_( c ) {}
        explicit weight_tracked( C &&c ) : c_( std::move( c ) ) {}
        weight_tracked( const weight_tracked & ) = default;
        // the moved-from container changes
        weight_tracked( weight_tracked &&rhs ) noexcept : c_( std::move( rhs.c_ ) ) {
            item_weight_epoch::bump();
        }
        weight_tracked &operator=( const weight_tracked &rhs ) {
            item_weight_epoch::bump();
            if( this != &rhs ) {
                c_ = rhs.c_;
            }
            return *this;
        }
        weight_tracked &operator=( weight_tracked &&rhs ) noexcept {
            item_weight_epoch::bump();
            c_ = std::move( rhs.c_ );
            return *this;
        }
        weight_tracked &operator=( const C &rhs ) {
            item_weight_epoch::bump();
            c_ = rhs;
            return *this;
        }
        weight_tracked &operator=( C &&rhs ) {
            item_weight_epoch::bump();
            c_ = std::move( rhs );
            return *this;
        }

        // ---- const access: no bump ----
        const_iterator begin() const {
            return c_.begin();
        }
        const_iterator end() const {
            return c_.end();
        }
        const_iterator cbegin() const {
            return c_.cbegin();
        }
        const_iterator cend() const {
            return c_.cend();
        }
        const_reverse_iterator rbegin() const {
            return c_.rbegin();
        }
        const_reverse_iterator rend() const {
            return c_.rend();
        }
        const_reverse_iterator crbegin() const {
            return c_.crbegin();
        }
        const_reverse_iterator crend() const {
            return c_.crend();
        }
        bool empty() const {
            return c_.empty();
        }
        size_type size() const {
            return c_.size();
        }
        const_reference front() const {
            return c_.front();
        }
        const_reference back() const {
            return c_.back();
        }
        const_reference operator[]( size_type i ) const {
            return c_[i];
        }
        const C &get() const {
            return c_;
        }
        // NOLINTNEXTLINE(google-explicit-constructor)
        operator const C &() const {
            return c_;
        }
        bool operator==( const weight_tracked &rhs ) const {
            return c_ == rhs.c_;
        }
        bool operator!=( const weight_tracked &rhs ) const {
            return c_ != rhs.c_;
        }

        // ---- non-const element access: no bump ----
        // Reaching an element doesn't change it. Changing one goes through its
        // own tracked members (item: charges, the setters that bump, its
        // tracked pocket lists, assignment; item_pocket: its item list,
        // assignment), and those bump.
        iterator begin() {
            return c_.begin();
        }
        iterator end() {
            return c_.end();
        }
        reverse_iterator rbegin() {
            return c_.rbegin();
        }
        reverse_iterator rend() {
            return c_.rend();
        }
        reference front() {
            return c_.front();
        }
        reference back() {
            return c_.back();
        }
        reference operator[]( size_type i ) {
            return c_[i];
        }

        // ---- changes to the sequence: bump ----
        template<typename... A>
        decltype( auto ) insert( A &&... a ) {
            item_weight_epoch::bump();
            return c_.insert( std::forward<A>( a )... );
        }
        template<typename... A>
        decltype( auto ) emplace( A &&... a ) {
            item_weight_epoch::bump();
            return c_.emplace( std::forward<A>( a )... );
        }
        template<typename... A>
        decltype( auto ) emplace_back( A &&... a ) {
            item_weight_epoch::bump();
            return c_.emplace_back( std::forward<A>( a )... );
        }
        template<typename... A>
        decltype( auto ) emplace_front( A &&... a ) {
            item_weight_epoch::bump();
            return c_.emplace_front( std::forward<A>( a )... );
        }
        void push_back( const value_type &v ) {
            item_weight_epoch::bump();
            c_.push_back( v );
        }
        void push_back( value_type &&v ) {
            item_weight_epoch::bump();
            c_.push_back( std::move( v ) );
        }
        void push_front( const value_type &v ) {
            item_weight_epoch::bump();
            c_.push_front( v );
        }
        void push_front( value_type &&v ) {
            item_weight_epoch::bump();
            c_.push_front( std::move( v ) );
        }
        void pop_back() {
            item_weight_epoch::bump();
            c_.pop_back();
        }
        void pop_front() {
            item_weight_epoch::bump();
            c_.pop_front();
        }
        template<typename... A>
        decltype( auto ) erase( A &&... a ) {
            item_weight_epoch::bump();
            return c_.erase( std::forward<A>( a )... );
        }
        void clear() {
            item_weight_epoch::bump();
            c_.clear();
        }
        template<typename... A>
        void splice( const_iterator pos, weight_tracked &other, A &&... a ) {
            item_weight_epoch::bump();
            c_.splice( pos, other.c_, std::forward<A>( a )... );
        }
        template<typename... A>
        void splice( const_iterator pos, weight_tracked &&other, A &&... a ) {
            item_weight_epoch::bump();
            c_.splice( pos, other.c_, std::forward<A>( a )... );
        }
        template<typename... A>
        void splice( const_iterator pos, C &other, A &&... a ) {
            item_weight_epoch::bump();
            c_.splice( pos, other, std::forward<A>( a )... );
        }
        template<typename... A>
        decltype( auto ) remove_if( A &&... a ) {
            item_weight_epoch::bump();
            return c_.remove_if( std::forward<A>( a )... );
        }
        template<typename... A>
        void sort( A &&... a ) {
            item_weight_epoch::bump();
            c_.sort( std::forward<A>( a )... );
        }
        template<typename... A>
        void resize( A &&... a ) {
            item_weight_epoch::bump();
            c_.resize( std::forward<A>( a )... );
        }
        void reserve( size_type n ) {
            c_.reserve( n );
        }
        template<typename... A>
        void assign( A &&... a ) {
            item_weight_epoch::bump();
            c_.assign( std::forward<A>( a )... );
        }
        void swap( weight_tracked &rhs ) noexcept {
            item_weight_epoch::bump();
            c_.swap( rhs.c_ );
        }
        // Raw access for code that bumps the epoch itself and owns the
        // consequences (item_pocket::insert_item's incremental cache update).
        C &untracked() {
            return c_;
        }

    private:
        C c_;
};

#endif // CATA_SRC_ITEM_WEIGHT_EPOCH_H
