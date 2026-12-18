#pragma once
#ifndef CATA_SRC_OVERMAP_ZOOM_H
#define CATA_SRC_OVERMAP_ZOOM_H

// Personal fork (tools/perf/OVERMAP_UI.md): the overmap's zoom steps, and the
// farthest one a tileset gets. uistate.overmap_tileset_zoom is 16 at 1:1 and
// halves or doubles per step, 4 at the farthest and 64 at the nearest; zooming
// out past the farthest wraps to the nearest, and in past the nearest to the
// farthest. A tileset only zooms out while an overmap tile stays at least
// min_tile_px wide and high on screen: ASCIITiles (10 px) stops at 8 (5 px)
// instead of 4 (2 px, ~520k tiles on a 1080p view); Larwick Overmap (16 px,
// 4 px at the last step) and 32 px tilesets keep every step.
// CATA_NO_OM_ZOOM_CAP=1 restores 4 for every tileset.

namespace overmap_zoom
{

constexpr int farthest = 4;
constexpr int nearest = 64;
constexpr int min_tile_px = 4;

// on-screen size of a `tileset_px` tileset tile at `zoom`, as
// cata_tiles::set_draw_scale works it out
inline int tile_px( const int tileset_px, const float pixelscale, const int zoom )
{
    const int mult = static_cast<int>( pixelscale * zoom );
    return tileset_px * mult / 16;
}

// farthest zoom step at which a tileset tile of `w` x `h` px stays at least
// min_tile_px on screen; `capped` false gives `farthest`
inline int farthest_for( const int w, const int h, const float pixelscale, const bool capped )
{
    if( !capped || w <= 0 || h <= 0 ) {
        return farthest;
    }
    int zoom = farthest;
    while( zoom < 16 && ( tile_px( w, pixelscale, zoom ) < min_tile_px ||
                          tile_px( h, pixelscale, zoom ) < min_tile_px ) ) {
        zoom *= 2;
    }
    return zoom;
}

inline int zoom_out( const int zoom, const int farthest_zoom )
{
    return zoom > farthest_zoom ? zoom / 2 : nearest;
}

inline int zoom_in( const int zoom, const int farthest_zoom )
{
    return zoom >= nearest ? farthest_zoom : zoom * 2;
}

// a saved or carried-over zoom the tileset can't reach becomes its farthest
inline int clamp( const int zoom, const int farthest_zoom )
{
    return zoom < farthest_zoom ? farthest_zoom : zoom;
}

} // namespace overmap_zoom

#endif // CATA_SRC_OVERMAP_ZOOM_H
