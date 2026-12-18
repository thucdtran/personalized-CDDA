#include "cata_allocator.h"
#include "op_census.h"

#ifndef __has_feature
#define __has_feature(x) 0
#endif

// snmalloc isn't compatible with any sanitizers.
#if !defined(__SANITIZE_ADDRESS__) && !__has_feature(address_sanitizer)
#define CATA_USE_SNMALLOC
#endif

#ifdef CATA_USE_SNMALLOC
// Disable asserts and slower debug code in the allocator.
#ifndef NDEBUG
#define NDEBUG
#endif
#define SNMALLOC_USE_WAIT_ON_ADDRESS 1
#ifdef __ANDROID__
#define MALLOC_USABLE_SIZE_QUALIFIER const
#endif
#if defined(__clang__) || defined(__GNUC__)
#define SNMALLOC_EXPORT __attribute__((visibility("default")))
#endif
#if defined(CATA_OP_CENSUS)
// Census builds (src/op_census.h) count every operator new on the main thread,
// then allocate exactly as snmalloc's own replacements do.
#include <algorithm>
#include <new>
#include <snmalloc/snmalloc.h>
#include <cstdlib>
namespace
{
// CATA_OP_CENSUS_SYSTEM_MALLOC=1: the C library's allocator instead of snmalloc,
// for valgrind (tools/perf/census-callgrind.sh), where snmalloc can't start.
// Decided at the first allocation (static initialisation, one thread) for good.
bool census_system_malloc()
{
    static const bool sys = []() {
        const char *e = std::getenv( "CATA_OP_CENSUS_SYSTEM_MALLOC" );
        return e != nullptr && e[0] == '1';
    }();
    return sys;
}
void *census_raw_alloc( std::size_t n )
{
    // NOLINTNEXTLINE(cata-no-malloc)
    return census_system_malloc() ? std::malloc( n ) : snmalloc::libc::malloc( n );
}
void *census_raw_aligned( std::size_t al, std::size_t n )
{
    if( census_system_malloc() ) {
        void *p = nullptr;
        return posix_memalign( &p, std::max( al, sizeof( void * ) ), n ) == 0 ? p : nullptr;
    }
    return snmalloc::libc::aligned_alloc( al, n );
}
void census_raw_free( void *p )
{
    if( census_system_malloc() ) {
        // NOLINTNEXTLINE(cata-no-malloc)
        std::free( p );
    } else {
        census_raw_free( p );
    }
}
inline void census_count_alloc( std::size_t n )
{
    if( op_census::t_row != nullptr ) {
        op_census::t_row[static_cast<int>( op_census::op::heap_alloc )] += 1;
        op_census::t_row[static_cast<int>( op_census::op::heap_bytes )] += n;
    }
}
void *census_new( std::size_t n )
{
    census_count_alloc( n );
    void *p = census_raw_alloc( n ? n : 1 );
    if( p == nullptr ) {
        throw std::bad_alloc();
    }
    return p;
}
void *census_new_nothrow( std::size_t n ) noexcept
{
    census_count_alloc( n );
    return census_raw_alloc( n ? n : 1 );
}
void *census_new_aligned( std::size_t n, std::align_val_t al )
{
    census_count_alloc( n );
    void *p = census_raw_aligned( static_cast<std::size_t>( al ), n ? n : 1 );
    if( p == nullptr ) {
        throw std::bad_alloc();
    }
    return p;
}
void *census_new_aligned_nothrow( std::size_t n, std::align_val_t al ) noexcept
{
    census_count_alloc( n );
    return census_raw_aligned( static_cast<std::size_t>( al ), n ? n : 1 );
}
} // namespace
SNMALLOC_EXPORT void *operator new( std::size_t n )
{
    return census_new( n );
}
SNMALLOC_EXPORT void *operator new[]( std::size_t n )
{
    return census_new( n );
}
SNMALLOC_EXPORT void *operator new( std::size_t n, const std::nothrow_t & ) noexcept
{
    return census_new_nothrow( n );
}
SNMALLOC_EXPORT void *operator new[]( std::size_t n, const std::nothrow_t & ) noexcept
{
    return census_new_nothrow( n );
}
SNMALLOC_EXPORT void *operator new( std::size_t n, std::align_val_t al )
{
    return census_new_aligned( n, al );
}
SNMALLOC_EXPORT void *operator new[]( std::size_t n, std::align_val_t al )
{
    return census_new_aligned( n, al );
}
SNMALLOC_EXPORT void *operator new( std::size_t n, std::align_val_t al,
                                    const std::nothrow_t & ) noexcept
{
    return census_new_aligned_nothrow( n, al );
}
SNMALLOC_EXPORT void *operator new[]( std::size_t n, std::align_val_t al,
                                      const std::nothrow_t & ) noexcept
{
    return census_new_aligned_nothrow( n, al );
}
SNMALLOC_EXPORT void operator delete( void *p ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete( void *p, std::size_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p, std::size_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete( void *p, const std::nothrow_t & ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p, const std::nothrow_t & ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete( void *p, std::align_val_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p, std::align_val_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete( void *p, std::size_t, std::align_val_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p, std::size_t, std::align_val_t ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete( void *p, std::align_val_t, const std::nothrow_t & ) noexcept
{
    census_raw_free( p );
}
SNMALLOC_EXPORT void operator delete[]( void *p, std::align_val_t, const std::nothrow_t & ) noexcept
{
    census_raw_free( p );
}
#else
#include <snmalloc/override/new.cc> // NOLINT(bugprone-suspicious-include)
#endif
#endif

#if defined(TILES) || defined(SDL_SOUND)
#define SDL_SET_MEMORY_FUNCTIONS
#include <SDL3/SDL_stdinc.h>
#endif

void cata::init_allocator()
{
#ifdef SDL_SET_MEMORY_FUNCTIONS
#ifdef CATA_USE_SNMALLOC
    SDL_SetMemoryFunctions(
        snmalloc::libc::malloc,
        snmalloc::libc::calloc,
        snmalloc::libc::realloc,
        snmalloc::libc::free );
#endif
#endif
}
