#pragma once
#ifndef CATA_SRC_TILESET_PERF_H
#define CATA_SRC_TILESET_PERF_H

#if defined(TILES)
#include "sdl_wrappers.h"

// Faster tileset baking, with the same sprites:
// - finding each sprite's opaque bounds reads a pixel's alpha with the surface's alpha
//   mask, looked up once per sprite, instead of asking SDL for all four channels of
//   every pixel (SDL_GetRGBA, which looks the pixel format up in a locked global table
//   each time).  Most of the tileset step was there.
//
// Kill switch: false restores the original code. Defaults to true; the environment
// variable CATA_NO_OPAQUE_SCAN_BY_MASK=1 sets it to false at startup.
// tests/tileset_opaque_scan_test.cpp scans every sprite both ways.
namespace tileset_perf
{
extern bool opaque_scan_by_mask;

// The tightest box around a sprite's non-transparent pixels, relative to `rect`;
// {0, 0, 0, 0} for a fully transparent sprite.  `surf` is 32 bits per pixel.
SDL_Rect compute_opaque_rect( const SDL_Surface_Ptr &surf, const SDL_Rect &rect );
} // namespace tileset_perf
#endif // TILES

#endif // CATA_SRC_TILESET_PERF_H
