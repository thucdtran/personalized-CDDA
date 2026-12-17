#include "perf.h"

#include <algorithm>

#include "string_formatter.h"

cata_timer::timers_map &cata_timer::top_level_timer_map()
{
    // Per thread: the background data load (background_load.h) times its own phases.
    thread_local cata_timer::timers_map map;
    return map;
}

std::vector<cata_timer::timers_map::iterator> &cata_timer::timer_stack()
{
    thread_local std::vector<cata_timer::timers_map::iterator> stack;
    return stack;
}

namespace
{

void reset_recursively( cata_timer::timers_map &timers )
{
    for( auto &[name, stats] : timers ) {
        stats.duration = 0;
        stats.wait_accumulator = 0;
        stats.wait_duration = 0;
        stats.count = 0;
        reset_recursively( stats.child_timers );
    }
}

// Compute time, i.e. time not spent waiting for input.
uint64_t compute_time( const cata_timer::timer_stats &stats )
{
    if( stats.wait ) {
        return 0;
    }
    return stats.duration > stats.wait_duration ? stats.duration - stats.wait_duration : 0;
}

void report_recursively( std::string &out, const cata_timer::timer_stats &stats,
                         uint64_t parent_time, int depth, double min_percent )
{
    const uint64_t total = compute_time( stats );
    const double pct = parent_time == 0 ? 100.0 : 100.0 * static_cast<double>( total ) /
                       static_cast<double>( parent_time );
    out += string_format( "%*s%-*s %10.3f ms %6.1f%%  calls %8llu  avg %9.1f us\n",
                          depth * 2, "", std::max( 1, 44 - depth * 2 ), stats.name,
                          static_cast<double>( total ) / 1000.0, pct,
                          static_cast<unsigned long long>( stats.count ),
                          stats.count == 0 ? 0.0 : static_cast<double>( total ) / static_cast<double>( stats.count ) );

    std::vector<const cata_timer::timer_stats *> children;
    children.reserve( stats.child_timers.size() );
    for( const auto &[name, child] : stats.child_timers ) {
        if( child.count != 0 && !child.wait ) {
            children.push_back( &child );
        }
    }
    std::sort( children.begin(), children.end(), []( const auto * a, const auto * b ) {
        return compute_time( *a ) > compute_time( *b );
    } );

    uint64_t folded_time = 0;
    int folded = 0;
    uint64_t children_time = 0;
    for( const cata_timer::timer_stats *child : children ) {
        const uint64_t child_time = compute_time( *child );
        children_time += child_time;
        if( total != 0 && 100.0 * static_cast<double>( child_time ) / static_cast<double>( total ) <
            min_percent ) {
            folded_time += child_time;
            ++folded;
            continue;
        }
        report_recursively( out, *child, total, depth + 1, min_percent );
    }
    if( folded != 0 ) {
        out += string_format( "%*s(%d smaller timers) %10.3f ms\n", ( depth + 1 ) * 2, "", folded,
                              static_cast<double>( folded_time ) / 1000.0 );
    }
    if( !children.empty() && total > children_time ) {
        out += string_format( "%*s(self / untimed) %10.3f ms %6.1f%%\n", ( depth + 1 ) * 2, "",
                              static_cast<double>( total - children_time ) / 1000.0,
                              total == 0 ? 0.0 : 100.0 * static_cast<double>( total - children_time ) /
                              static_cast<double>( total ) );
    }
}

} // namespace

void cata_timer::reset_stats()
{
    reset_recursively( top_level_timer_map() );
}

uint64_t cata_timer::compute_time_us( std::string_view top_level_name )
{
    const timers_map &top = top_level_timer_map();
    const auto it = top.find( top_level_name );
    return it == top.end() ? 0 : compute_time( it->second );
}

uint64_t cata_timer::compute_time_us_path( const std::vector<std::string_view> &path )
{
    const timers_map *level = &top_level_timer_map();
    const timer_stats *found = nullptr;
    for( const std::string_view name : path ) {
        const auto it = level->find( name );
        if( it == level->end() ) {
            return 0;
        }
        found = &it->second;
        level = &found->child_timers;
    }
    return found == nullptr ? 0 : compute_time( *found );
}

std::string cata_timer::stats_report( double min_percent )
{
    std::string out;
    for( const auto &[name, stats] : top_level_timer_map() ) {
        if( stats.count != 0 && !stats.wait ) {
            report_recursively( out, stats, 0, 0, min_percent );
        }
    }
    return out;
}
