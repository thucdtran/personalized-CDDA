#pragma once
#ifndef CATA_SRC_LOADING_UI_H
#define CATA_SRC_LOADING_UI_H

#include <string>

namespace loading_ui
{
void show( const std::string &context, const std::string &step );
void done();
// Drop the splash GPU texture. Must run while the renderer is live, before a
// device reset/loss invalidates or replaces it, so the texture is destroyed
// against a valid renderer. No-op when no loading session is active.
void release_gpu_resources();
/**
 * A background data load (background_load.h) ended.  If its result is @p used, the
 * next loading screen reuses the screen it chose, as a foreground load's screen would
 * still be open.
 */
void background_load_finished( bool used );
/** A background data load is starting: forget the previous one's progress. */
void background_load_started();
/**
 * Main thread, while waiting for a background data load: show the loading screen with
 * the worker's current step (and the screen it chose), one frame per call.
 */
void show_background_progress();
/** Close the screen show_background_progress() opened. */
void end_background_progress();
/** The worker's current step, as show_background_progress() shows it (for tests). */
std::string background_progress_text();
} // namespace loading_ui

#endif // CATA_SRC_LOADING_UI_H
