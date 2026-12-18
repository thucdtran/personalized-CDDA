# Portal storm dungeon: unsafe arrival

Players reported (r/cataclysmdda, 9 Dec 2026, "da hell is this new dungeon")
that entering the portal storm dungeon sometimes leaves you somewhere you can't
get out of. A developer replied that the function making sure you arrive on
solid ground "sometimes doesn't work" and was too inconsistent to track down.
Upstream has no issue or fix for it as of 18 Dec 2026 (closest are #89014 /
#89072, a different bug with the portable portal).

## How arrival works

`EOC_PORTAL_STORM_DUNGEON`
(`data/json/effects_on_condition/nether_eocs/portal_storm_effect_on_condition.json`):

1. `u_travel_to_dimension "portal_storm_dungeon_dimension"`: you keep your
   exact absolute position (x, y **and** z).
2. Teleport to the same x, y at z=0 (a "safe" teleport: refuses walls).
3. Only if you are standing on `t_open_air`: pick a random dungeon OMT up to
   10 OMTs away, take the first `t_floor_warped` in a 49x49 scan around its
   corner, teleport there.

The dungeon is a maze. Every z=0 OMT is one of 10 room layouts; doorways are
random (`Q` is wall 83% of the time, `O` 75%), walls are unbreakable, and two
layouts (weights 650 and 450 of 8100) have big open-air holes.

## Root causes

From the failing landings in the test below:

| Cause | What the player sees |
| --- | --- |
| Step 3 only handles open air. Landing on a warped wall or blocking furniture leaves you inside it. | Most common. Usually you can step out; sometimes the wall cell is boxed in or opens into a tiny pocket. |
| Step 2 refuses to land in a wall, so a player who entered from an upper floor stays at z=1 on the glass roof over the maze (not open air, so step 3 is skipped). | Stuck walking on a roof with no way down. |
| From a basement the same refusal leaves you at z=-1, which is open air over the void. Step 3 then searches for a dungeon OMT **at z=-1** (no `z` in `target_params`), finds none ("Unable to find and assign mission target ... within 10 tiles" debugmsg), leaves the location variable unset, and the teleport does nothing. | Hanging over the void; you fall when the levitation ends. This is the "landed in empty space" case. |
| Neither the direct landing nor step 3 checks that the floor connects to anything. Random doorways can all roll as walls. | Trapped in a sealed room (18-1330 tiles seen). |

Why it looked random: it depends on your exact square inside the OMT, the
room layout rolled there, each doorway's roll, and which floor you were on
when the storm took you. The entrance trap is always at OMT-local (11,11), so
trap entries land at an OMT centre, which is exactly where the pit layouts
have their holes (the screenshot in the Reddit post is the octagonal pit).

## Fix

* `u_teleport` / `npc_teleport` gain `"safe_floor": true` (and
  `"safe_floor_radius"`, default 60). It loads a map centred on the target
  and moves the creature to the nearest tile on the target's z that is
  passable, has a floor, has no trap or creature, and belongs to a walkable
  area reaching the edge of that map (so not a sealed pocket; a sealed room
  is never 60 tiles across). If the creature is already on such a tile it
  does nothing. `teleport::find_safe_floor` in `src/teleport.cpp` does the
  search. Documented in `doc/JSON/EFFECT_ON_CONDITION.md`.
* `EOC_PORTAL_STORM_DUNGEON`: step 3's search gets `"z": 0`, and arrival ends
  with a `safe_floor` teleport to your x, y at z=0.
* `EOC_PORTAL_STORM_DUNGEON_TELEPORTER` (next level) ends with the same step.

Landings that were already safe are not moved. The safety check loads (and
if needed generates) the dungeon around the landing spot a little earlier
than walking there would. Mapgen is unchanged: sealed rooms still exist, you
just never arrive in one.

Not covered: the "lost level" / abyss dimension and other dimensions use
their own arrival code.

## Test

`tests/portal_dungeon_landing_test.cpp`, tag `[portal_dungeon]`. Each landing:
start in the normal world, run the real `EOC_PORTAL_STORM_DUNGEON`, classify,
travel back and delete the dungeon so the next landing gets a fresh one.
Starts vary over 3x3 overmaps, a third at overmap edges/corners, z -2..+2, and
half of them at the entrance trap position. A landing is bad unless the
avatar is in the dungeon dimension, at z=0, on a passable non-open-air tile,
whose walkable area (8-way, judged on a map centred on the avatar) reaches 60
tiles out or contains a next-level teleporter, with no debugmsg.

Classes: `in_wall_*` / `in_furniture_*` (`_escapable`: a neighbour connects
out; `_pocket`: neighbours only reach a sealed area; `_enclosed`: no walkable
neighbour), `sealed_pocket`, `wrong_z`, `open_air`, `no_travel`.

RESULTS_PLACEHOLDER

## Rerunning on the Mac

```sh
make -j8 RELEASE=1 TILES=0 SOUND=0 LOCALIZE=0 TESTS=1 RUNTESTS=0   # or your usual build
# about 15 s per landing; split across processes with different seeds
PORTAL_DUNGEON_TRIALS=75 PORTAL_DUNGEON_SEED=1000000 \
  PORTAL_DUNGEON_CSV=/tmp/portal.csv \
  ./tests/cata_test --user-dir=/tmp/portal_ud "[portal_dungeon]"
# with the user's mods:
  ./tests/cata_test --user-dir=/tmp/portal_ud \
  --mods=magiclysm,xedra_evolved,mindovermatter,personal_portal_storms,no_npc_food,package_bionic_professions,bombastic_perks,perk_melee_system,MMA,Tamable_Wildlife,translate_dialogue \
  "[portal_dungeon]"
```

Each bad landing prints a `[portal_dungeon] BAD ...` line with its seed, start
and end; the summary prints counts per class. `stk_eoc` is not in this repo,
so it is not in the mod list.

To see the "before" numbers, run the same binary against a copy of `data/`
with the EOC file from `8b425d19`
(`git show 8b425d19:data/json/effects_on_condition/nether_eocs/portal_storm_effect_on_condition.json`);
the C++ part does nothing unless the JSON asks for `safe_floor`.
