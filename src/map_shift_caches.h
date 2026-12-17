#pragma once
#ifndef CATA_SRC_MAP_SHIFT_CACHES_H
#define CATA_SRC_MAP_SHIFT_CACHES_H

class map;

// Personal fork: what a map shift (map::shift, game::update_map) keeps of the
// per-level transparency caches.
//
// true (the default) unless CATA_SHIFT_TRANSPARENCY_REBUILD is set at startup:
// map::shift moves the transparency and sight caches, the inputs they were last
// built from and their dirty bits with the map, and marks only the submaps it
// loads dirty; the rebuild then redoes those submaps and any whose inputs (the
// outside and vehicle caches, rebuilt in full) changed. false: every submap of
// every level is rebuilt after a shift, as before. Tests flip it to compare.
extern bool shift_keeps_transparency;

// true (the default) unless CATA_SCENE_UNIFORM_OFF is set at startup: the
// outside and floor cache builds skip a uniform submap (one terrain, no
// furniture) whose terrain would mark nothing, one check instead of one per
// tile; false: every tile checked, as before.
extern bool scene_uniform_shortcut;

// What game::update_map marks stale after a shift: everything
// map::invalidate_map_cache( zlev ) does, but with shift_keeps_transparency
// the transparency cache keeps the dirty submaps map::shift left it.
void invalidate_map_cache_after_shift( map &here, int zlev );

#endif // CATA_SRC_MAP_SHIFT_CACHES_H
