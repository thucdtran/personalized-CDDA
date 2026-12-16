# Play-testing this branch on a Mac

You get a separate `Cataclysm-playtest.app`, built from this branch, that
keeps its saves in its own folder. Your official `Cataclysm.app` and its saves
are only read, never changed.

Works on Apple Silicon and Intel Macs, macOS 10.15 or newer.

## 1. One-time setup (about 10 minutes)

1. **Command Line Tools** (compiler, git, make). In Terminal:
   `xcode-select --install`. If it says they're already installed, that's fine.
2. **Homebrew** (supplies SDL3 and the other libraries): follow <https://brew.sh>,
   including the "Next steps" lines it prints at the end.
3. **Get the code** (about 1 GB):

   ```sh
   cd ~
   git clone -b claude/playtest-mac https://github.com/thucdtran/personalized-CDDA
   cd personalized-CDDA
   ```

   (`claude/playtest-mac` is the perf branch `claude/kind-maxwell-wrs7lx` plus
   these play-test tools.)

## 2. Build

```sh
tools/playtest/build-mac.sh
```

The script:

- checks for the Command Line Tools and Homebrew. If either is missing, it prints how to install it and stops.
- brew-installs `pkgconf freetype glslang sdl3 sdl3_image sdl3_ttf dylibbundler`, and for sound `sdl3_mixer libvorbis libogg`. If the sound libraries fail, it builds without sound.
- installs the prebuilt Metal shaders (see "Shaders" below).
- runs `make app` with `RELEASE=1 TILES=1 SOUND=1 LOCALIZE=0 USE_HOME_DIR=1 BACKTRACE=0`, one job per CPU core.
- renames the result to `Cataclysm-playtest.app`, in the clone folder.
- copies the tilesets and soundpacks from your `/Applications/Cataclysm.app` (read only). A source build otherwise has only the ASCII tileset. If your official app is somewhere else, add `--official-app /path/to/Cataclysm.app`.

**Time:** the first build takes about 15–30 min on an M1/M2/M3 and 45–90 min on
an older Intel Mac. It needs about 4 GB of free disk. After a `git pull`,
re-running the script recompiles only what changed, usually in a few minutes.

Other options:

| option | use |
|---|---|
| `--no-sound` | skip sound |
| `--curses` | text-only build that runs in Terminal (`./cataclysm`). No SDL or shaders needed, so use it if the graphical build fails |
| `--no-shaders` | build without the Metal shaders (see below) |
| `--userdir DIR` | use a different save folder |
| `-j N` | number of parallel compile jobs |

## 3. Your saves: play on a copy

Both the official app and this build use `USE_HOME_DIR=1`, which means
`~/Library/Application Support/Cataclysm/`. To keep your saves safe, the
play-test app is set up to use a **different folder**:

```
~/Library/Application Support/Cataclysm-playtest/
```

Copy a world into it:

```sh
tools/playtest/run-mac.sh --list-worlds                    # see world names
tools/playtest/run-mac.sh --copy-world "My World" --no-launch
```

The first run of `run-mac.sh` also copies your `config/` (options, keybindings,
tileset choice) plus any `gfx/`, `sound/`, `mods/`, `font/` and `templates/`
from the official folder, so the play-test build looks and plays like your
normal game. Your official folder is only read.

To copy by hand in Finder instead: press ⇧⌘G and go to
`~/Library/Application Support/Cataclysm/save/`. Option-drag (copy) the world
folder into `~/Library/Application Support/Cataclysm-playtest/save/`, making
that folder first if it doesn't exist.

> If you built with `--shared-userdir`, or launch `cataclysm-tiles` yourself
> without `--userdir`, the build uses your **real** saves. An older game
> version may not load saves made by a newer one, so back up first:
> `cp -R ~/Library/Application\ Support/Cataclysm ~/Desktop/Cataclysm-backup`

## 4. Launch

- Double-click `Cataclysm-playtest.app` in the clone folder, or run `open Cataclysm-playtest.app`. Don't move it into `/Applications`.
- Or run `tools/playtest/run-mac.sh`. Use this to set perf environment variables or pass game arguments, for example:

  ```sh
  CATA_PERF_STALL_MS=250 tools/playtest/run-mac.sh
  tools/playtest/run-mac.sh -- --record
  ```

## 5. Perf logs

Full details are in [`tools/perf/README.md`](../perf/README.md). Files go to
`~/Library/Application Support/Cataclysm-playtest/config/perf/`.

- **Stall logger:** start with `CATA_PERF_STALL_MS=250 tools/playtest/run-mac.sh`. Each turn slower than 250 ms writes `stall-<time>.txt`. You can also set the threshold in game under Debug menu → *Profiling hooks*.
- **Profile window:** Debug menu → Info → *Profiling hooks* → *Start profile window*. Do the slow thing, then stop it the same way. This writes `profile-<time>.txt`. From another Terminal, `kill -USR1 $(pgrep -n cataclysm)` toggles it.
- **Recording:** `tools/perf/replay.sh` can replay a recording. Start the game with `tools/playtest/run-mac.sh -- --record`, play until it's slow, quit, then zip `config/perf/recordings/<time>/` and send it over. Recordings include your world, so they can be large.
- **Stack sample of a hang:** `tools/perf/stack-sample.sh` works on macOS.
- `config/debug.log` names the renderer and GPU backend; look for `atlas upload:` lines.

## Shaders (why there's a `mac-shaders/` folder)

On macOS the graphical build draws sprites with Metal shaders. Compiling them
needs SDL_shadercross, which Homebrew doesn't package. The official release
compiles them on Linux in CI. `tools/playtest/mac-shaders/` holds the same
output, made by `tools/playtest/regen-mac-shaders.sh` with the same SDL 3.4.10
and shadercross commit as CI. `build-mac.sh` copies them into `data/shaders/`
and orders the file times so the build skips the shader step.

If the shader sources change after a pull and nobody has regenerated the
shaders, the script stops and tells you. You then have two choices:

- Run `regen-mac-shaders.sh` on Linux and pull again.
- Build with `--no-shaders`.
- Copy the shaders out of your official app (`cp /Applications/Cataclysm.app/Contents/Resources/data/shaders/*.{spv,msl} data/shaders/`, then `touch data/shaders/*.msl data/shaders/build-msl.stamp`). They match only if that release has the same shader sources as this branch.

With no shaders, or shaders that fail the game's start-up test draw, the game
turns the shader path off and draws with baked sprites. This is the same as
running with `CATA_DISABLE_SPRITE_SHADERS=1`. Everything still works, but
"Smooth filtered lighting" and colored-light tint stay off.
`config/debug.log` then says `shader load failed` or `shader variant path
disabled`.

## Troubleshooting

- **"SDL3 >= 3.4.0 is required"**: run `brew update && brew upgrade sdl3 sdl3_image sdl3_ttf`.
- **The app opens and closes at once**: run `tools/playtest/run-mac.sh` to see the error in Terminal. Also check `config/debug.log` in the play-test folder.
- **The graphical build fails**: build with `tools/playtest/build-mac.sh --curses`, then run `tools/playtest/run-mac.sh --curses`.
- **Start over**: `make clean`, then delete `Cataclysm-playtest.app`. Your save folders are untouched.
