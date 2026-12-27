# Waiting screen: a wall-clock frame cap

While you sleep, wait or do a long activity, `game::handle_progress_ui` redraws on a
game-time schedule:

- the progress popup once per game minute;
- the whole screen every 5 game minutes (30 asleep; every turn while autodriving,
  every 5 turns in first aid).

With turns at well under a millisecond during a wait, that is dozens of frames a second.
In a tiles build each frame ends in a present, and the renderer is created with vsync, so
each present waits for the display: up to 16.7 ms at 60 Hz, 8.3 ms at 120 Hz.

Bright Nights caps redraws during waits at 4 frames a second (BN #10996). This fork does
the same for the **popup-only** frames only (`CATA_NO_WAIT_REDRAW_CAP=1` turns it off,
`CATA_WAIT_REDRAW_MS` sets the gap, 250 by default). Whole-screen redraws keep their
game-time schedule, because drawing the map also fills in map memory (what you remember
seeing); moving them would change saved game state.

## What stays the same

`tests/wait_redraw_cap_test.cpp`:

- `wait_redraw_cap_drops_popup_frames_that_come_too_soon`: the gate on a fake clock. The
  first frame of a wait and every whole-screen redraw always go ahead and restart the
  gap; popup frames inside the gap are dropped.
- `wait_redraw_cap_keeps_the_game_and_the_whole_screen_redraws`: a 4-hour wait through
  `game::do_turn`, with the cap's clock at 1 ms per turn.
  - A cap-off run is repeated as a control. It must match itself in turns, next random
    number and frame count; this checks the scene reset is complete.
  - The capped run must match it in turns and next random number.
  - It must have the same number of whole-screen redraws, and fewer frames.
  - `CATA_WAIT_RNG_TRACE=<prefix>` writes the RNG traces of the two control runs for
    `rng-trace-diff.sh`.

The switch is also covered by `perf_switches_flip_mid_run`.

## Measured (container, tiles build, headless)

Method:

1. A recording: a new default world (Evacuee, evac shelter), all monsters killed through
   the debug menu, "Wait till noon" (4 game hours, 14,400 turns), save and quit. Recorded
   with the curses build in tmux (`--record`).
2. Replayed by `tools/perf/wait-redraw-ab.sh` with the tiles build. The SDL dummy video
   driver gives the software renderer.
3. A headless present never waits, so `CATA_DEBUG_EMULATE_VSYNC_HZ` makes each present
   wait for the next tick of a 60 or 120 Hz clock, as vsync does.
4. Times are the game's own "Waiting screen:" log line. 3 runs each (two interleaved
   sets, then one from the script), on a 4-core cloud VM.

| emulated display | cap off: wait (median, range), presents, ms presenting | cap on: wait (median, range), presents, ms presenting | wait change |
|---|---|---|---|
| no vsync | 2.9 s (2.7–3.0), 240, 63–68 | 3.1 s (2.6–3.2), 48, 12–13 | none (noise) |
| 60 Hz | 5.4 s (5.1–5.4), 240, 1768–1890 | 3.3 s (3.1–3.5), 48, 244–426 | −39% |
| 120 Hz | 5.1 s (4.6–5.2), 240, 1285–1520 | 3.7 s (3.2–3.9), 48, 181–238 | −27% |

- With vsync, the cap takes a quarter to a third off the wait (1.4–2.1 s of a 4-hour wait).
- Without vsync it changes nothing measurable: drawing a frame costs little CPU.
- What remains with the cap is the 48 whole-screen redraws, kept for map memory.
- The popup frames shown dropped from 192 to 0 here. Whole-screen redraws came about
  every 60 ms (5 game minutes), so every popup frame between two of them fell inside
  the 250 ms gap. Turns that took longer would let some popup frames through.

**Not measured here:** a real display. On a Mac the GPU renderer's present cost replaces
the emulated wait. After any long wait, the game's `debug.log` there has the same
"Waiting screen:" line: wait time, frames, frames dropped, presents and ms presenting.
Compare it with `CATA_NO_WAIT_REDRAW_CAP=1`.

## Reproducing

Build SDL3 3.4, SDL3_ttf and SDL3_image if the system has none. On Linux without X11
dev packages, configure SDL with `-DSDL_UNIX_CONSOLE_BUILD=ON -DSDL_X11=OFF
-DSDL_WAYLAND=OFF`. Then:

```bash
PKG_CONFIG_PATH=<prefix>/lib/pkgconfig make -j4 RELEASE=1 TILES=1 SOUND=0 cataclysm-tiles
```

```bash
tools/perf/wait-redraw-ab.sh <bundle dir> 2
```
