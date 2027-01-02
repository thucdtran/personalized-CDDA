# Upstream decisions

One row per upstream PR the digest flags (`tools/upstream_digest.py`, output in
UPSTREAM_DIGEST.md). The sync session adds rows as **pending**, with a
recommendation in Notes; only Thuc changes the Decision.

Decision words:
- **pending**: not decided yet.
- **accept**: take it as it is.
- **switch**: take it, with a world setting to turn it off. The setting
  defaults to upstream's behaviour.
- **hold**: don't take it yet. When upstream is next merged into main, revert it
  there, and look again later.

## Wound system (new, still settling)

Shared note: upstream is replacing how wounds work. Cuts, stabs, bruises,
bionic and gunshot wounds become wound types with timers. Cleaning,
bandaging and other fixes add or replace timers, and a wound heals or worsens
when its timer runs out. In two weeks it has had a string of follow-up fixes:
- #90068: multiple timer fixes
- #90079: wound fixes couldn't be used
- #90080: bionic wounds not removed
- #90109: sidebar and medical menu display
- #90095: timers weren't saved

On 12-26 and 12-27 three more arrived: #90111 (more timer features),
#89902 (wound tiers become numbers) and #90138 (MoM headaches). More are
likely, so it's not finished. On 12-28 two more: #90154 (MoM headache
timer flags) and #90129 (any bandage treats small wounds).
On 12-29 three more: #90141 (serious wounds need specific treatments),
#90174 (scarlet atmosphere wounds clear) and #90167 (Armus serum vs torso
gunshots).
On 12-31 #90210 (wound pain and penalties ease in smoothly, many fixes,
and a 1000-line wound test).
On 01-01 three more: #90183 (more wound timers clear the wound), #90179
(supernatural healing uses wound timers) and #90215 (mods can extend wound
values).
On 01-02 #90224 (damage types can opt out of deriving wounds). **Recommendation: hold the whole
group.** Take it together once a week or so passes with no new wound fix
PRs. Taking only part of it would leave a half-converted system.

| PR | Decision | Summary | Notes |
| --- | --- | --- | --- |
| #89982 | pending | Wounds get timers and flags: cleaning and bandaging now start or replace timers that decide when a wound heals, instead of applying instantly. | The core of the new system (code). Hold with the group. |
| #90059 | pending | Cleaning and bandaging cuts, stabs and bruises moves onto the timer system. | Removes the old instant fixes. Hold with the group. |
| #90063 | pending | Bionic wounds no longer heal on their own; they need treatment. | Data follow-up. Hold with the group. |
| #90080 | pending | Bionic wound fixes now remove the wound they treat. | A fix to #90063, a sign it's still settling. Hold with the group. |
| #89948 | pending | Gunshot wounds: being shot gives a glancing, soft-tissue, arteriovenous or large wound, plus head versions, that bleeds until you stop it with pressure, bandages or an emergency bandage, then heals open. | The largest player-visible part (931 lines of data). Hold with the group. |
| #90095 | pending | Wound timers are saved with the game, so treatment progress survives save and load. | Moved here from "code work": it fixes data loss in the group. Hold with the group. |
| #90112 | pending | Removes the regeneration mutations' special wound-cleaning effects (and the MoM and Xedra versions); the new timers replace them. | Removes behaviour some mutations had. Hold with the group. |
| #90111 | pending | More wound timer features: a timer can run scripts when it ends, and a new flag lets a wound kill the character when its timer runs out. | Code (wound.cpp, bodypart.cpp). The kill flag makes untreated wounds deadly once data uses it. Hold with the group. |
| #89902 | pending | Wound tiers change from words to numbers; cut, stab and other wounds are re-tiered. | Data rework of the same system (383 lines). Hold with the group. |
| #90138 | pending | MoM headaches now ease on their own over time, as intended. | A fix to how MoM's headaches use wound timers. Hold with the group, since it needs the timer flags. |
| #90154 | pending | MoM headaches: the headache wound's timers get the main-timer and delete flags, so headaches clear when their timer ends. | Another fix to #90138, so still settling. Hold with the group. |
| #90129 | pending | Small wounds can be bandaged with any one bandage (adhesive, regular or makeshift), not only adhesive or listed wound bandages. | Data for the new wound fixes. Hold with the group. |
| #90141 | pending | Serious cuts, bashes, stabs and gunshot wounds need a specific treatment (e.g. flushing a life-threatening gash with a syringe and clean water); a plain rinse or bandage only helps a little. | Large data change to the same system. Hold with the group. |
| #90174 | pending | Scarlet atmosphere wounds now go away when their timer ends. | Another DELETE_WOUND follow-up, a sign it's still settling. Hold with the group. |
| #90167 | pending | The Armus resilience serum prevents catastrophic torso gunshot wounds. | Moved here from "content"; needs #89948 gunshot wounds. Hold with the group. |
| #90210 | pending | A wound's pain and limb penalties now change gradually as it heals or worsens, some pain lingers after a fix, and many wound bugs are fixed. | Code (wound.cpp, bodypart.cpp, character_health.cpp) plus a large new wound test. Still settling. Hold with the group. |
| #90183 | pending | Treated cut, stab, bash and gunshot wounds now go away when their treatment timer ends. | Another DELETE_WOUND follow-up across five wound files. Hold with the group. |
| #90179 | pending | Supernatural wound healing (regeneration traits and mods) now clears 2 to 5 wounds over one to six days instead of drawing on a healing pool. | Rewrites the healing EoC (981 lines removed). Hold with the group. |
| #90215 | pending | No change for players: mods can extend a wound's modifier values. | Small code change. Hold with the group. |
| #90224 | pending | No change for players yet: a damage type can be set not to roll wounds for the type it derives from (every type keeps the old behaviour by default). | Small code change. Hold with the group. |

## Other flagged PRs

| PR | Decision | Summary | Notes |
| --- | --- | --- | --- |
| #89934 | pending | Pouring, filling and transferring liquids is rewritten as an activity. | Large (35 files). It already needed a follow-up fix (#90055, liquid handling with open containers, a duplicate siphon drain and a segfault). Recommend hold a few days, then take it together with #90055. |
| #89959 | pending | Civilian guns spawn with legal-capacity magazines; military spawns adjusted. | Spawn balance, with fewer high-capacity mags around. Recommend accept. |
| #89951 | pending | Body code accounts for more limbs (rest of the head, mouth, eyes), in base data and mods. | Mostly plumbing, but it can change which limb an effect hits. Recommend accept. |
| #90024 | pending | Spells flagged "angers the target" make an NPC hostile if it sees you cast one on it. | Sensible and small. Recommend accept. |
| #89965 | pending | Autodrive can drive over tiles that only hold spilled liquid. | Fixes autodrive refusing puddles. Recommend accept. |
| #90038 | pending | The warning about missing default mods asks once instead of twice. | Interface only; the script flagged it for the word "remove". Recommend accept. |
| #90011 | pending | Footstep splashes in shallow water. | **Already reverted** by #90042, so the pair adds nothing. Recommend accept (net no change). |
| #89963 | pending | Speed-dependent wheel splashes in shallow water. | **Already reverted** by #90070, so the pair adds nothing. Recommend accept (net no change). |
| #90008 | pending | Shoggoths get a grab and an acidic engulf attack. | Moved here from "content": a harder monster. Recommend accept. |
| #90039 | pending | New mutation in the Alpha and Yuggoth trees that prevents CBM installation. | Moved here from "content". Fixed once already (#90054). Recommend accept with #90054. |
| #90078 | pending | MoM teleportation sickness: its effects move into EoCs that mods override, with conditions split per trait. | Should play the same; it touches portal dependence, and Personal Portal Storms is in the world. Recommend accept. |
| #90033 | pending | MoM: Telepathic Shield makes you immune to the Crowned Ones' telepathy. | Recommend accept. |
| #90115 | pending | Auto-travel resumes through the new travel activity (follow-up to #90006, the travel handler move). | Should play the same; it fixes resuming. Recommend accept, together with #90006. |
| #90131 | pending | Tools made only of rock top out at grinding level 1 (was 2). | Moved here from "content": rock tools can no longer do level-2 grinding steps. Recommend accept. |
| #90086 | pending | Better hub armour is worth more in trade; hub armour that needs a mech data system is worth less. | Moved here from "content": trade balance. Recommend accept. |
| #90046 | pending | No change for players: body parts are looked up by name instead of by number (143 files). | Code only, already in the sync branch; it broke four spots in the fork's caches and tests (fixed 12-28). One new "invalid body part id" debug message in the tests is being traced. Main needs the same fork fixes when it takes this. Recommend accept. |
| #90003 | pending | Groundwork for placing specials at planned spots in a dimension ("overmap landmarks"); in the base game, two specials lose their city distance and size limits. | Part 1 of a series, mostly test data and code. Recommend hold until more parts land, then decide. |
| #90125 | pending | Melee weapons and tools get new faults (e.g. loose or damaged heads) and proper repair steps for them. | Content, 437 lines. Recommend accept. |
| #90135 | pending | Grenades and explosives no longer show a "Shrapnel" size in their info (debug mode shows safe range instead); crafting tool lists tidied. | Moved here from flagged code: interface and debug text. Recommend accept. |
| #90136 | pending | Missing metalworking proficiencies now cost much more skill (1–2 levels) but less time (×1.2, was ×1.5–2). | Crafting balance. Recommend accept. |
| #90139 | pending | New Reverberation dimension areas: container yards, with weather and an anomalous MP3 tie-in. | Content in the portal dimensions. Recommend accept. |
| #90149 | pending | New "Rifle-butt Strike" technique for rifles (melee 2, rifle 3): a chance to stagger the target. | New combat option. Recommend accept. |
| #90145 | pending | New whetstone set tool, found in houses and tool spawns. | Moved here from "content". Recommend accept. |
| #90056 | pending | Perfect Alpha trait gets a morale effect. | Moved here from "content". Recommend accept. |
| #90180 | pending | You can only take a vehicle's controls while inside it on the controls tile; driving now also lets go cleanly if the controls are gone. | Small rewrite of vehicle control in game.cpp. It touches nothing the fork changed (the fork's boarding fix is elsewhere). Recommend accept. |
| #90176 | pending | New monster: the turkey vulture. | Moved here from "content". Recommend accept. |
| #90181 | pending | Ball bearings can no longer be crafted; the old recipe now makes a separate "steel ball" slingshot ammo, and basecamps craft steel balls instead. | Small item and recipe split. Recommend accept. |
| #90190 | pending | Boiling weak glue from bones now needs edible bones, so zombie bones no longer work. | Moved here from "content". Recommend accept. |
| #90213 | pending | Searching inside items now also looks in e-file storage by default, so files on devices count where contents are checked. | Code: the default pocket set for item visiting grows. The fork's item caches and pocket sums sit nearby; the daily tests check them. Recommend accept. |
| #90186 | pending | Atlatls are worth much less (7.50 to 1.50 USD) and traders avoid them. | Trade balance. Recommend accept. |
| #90193 | pending | Butchering gives raw tendons, which must be processed into sinew; sinew thread is a separate item. | Moved here from "content": an extra crafting step. Recommend accept. |
| #90143 | pending | Mostly no change for players: item handling is faster. Stacks in a pocket merge through a new path, so which stack absorbs a new item can differ. | Code, already in the sync branch with the fork's caches re-applied (01-01). It replaces two fork speed-ups (moving loaded contents, the reconcile walk). Main needs the same merge work. Recommend accept. |
| #90091 | pending | Parrots check for danger with one roll per turn instead of one per nearby creature, and the cub threat check no longer always passes. | Moved here from "bug fixes": fewer parrot warnings. It replaces a fork speed-up for the same code. Recommend accept. |
| #90159 | pending | Buckshot can no longer be crafted (its recipes are removed), and dragon's breath shells' pellets do no damage (they still set fires and hit for a little). | Removes crafting options. Recommend accept, or hold if you rely on crafting buckshot. |
| #90169 | pending | New ballistic carrier; ballistic vests get more encumbrance (1 to 4) and some warmth. | Armour balance. Recommend accept. |
| #90074 | pending | Lens helmet and its accessories are re-priced, and some go into a "useless to survivors" group. | Trade balance. Recommend accept. |
| #90142 | pending | Budget steel now triggers the iron allergy, worn or wielded. | Recommend accept. |
| #89995 | pending | No change for players: corpse reanimation times (7 to 48 hours) move into monster data. | Defaults keep the old times. Recommend accept. |
| #90170 | pending | Missions can send you to planned overmap landmarks; mission route reveals only reach two overmaps away. | Pass 2 of the landmark series (#90003). Recommend hold with #90003 until the series settles. |
| #90028 | pending | The refugee center, Tacoma ranch, Hub 01 and the Exodii base are no longer scattered on every overmap: each appears once, at a planned spot a few overmaps from the start (the refugee center 2 overmaps out, never on the starting overmap or its neighbours). Missions point to these spots. | Moved here from "content": a big worldgen change. Upstream's own comment says the coordinates are "half intended until autotravel/highway placement improvements". Part 3 of the landmark series (#90003, #90170). Recommend hold; switch if you want it early (behind a world setting, default upstream). |
| #89050 | pending | PVC pipe bombs: a new craftable pipe bomb made from PVC pipe, with spawns and uncrafting. | Moved here from "content". Recommend accept. |
| #90155 | pending | Innawood: a bronze hammer recipe that doesn't need a bronze knife first. | Fixes a circular recipe. Recommend accept. |

### Xedra Evolved (in the world)

| PR | Decision | Summary | Notes |
| --- | --- | --- | --- |
| #90044 | pending | NPCs within 45 tiles who see you shapeshift turn hostile. | A real penalty if you play a shapeshifter. Recommend switch. |
| #89989 | pending | NPCs can notice you draining their ruach and get angry, with new dialogue. | Same kind of penalty, for lilin. Recommend switch. |
| #90069 | pending | Anathema events only happen to tier-5 vampires (blood drinkers); others no longer get warnings or spawns. | A fix for non-vampires. Recommend accept. |
| #90025 | pending | Lilin disease powers move from scripts to effects. | Meant to play the same; the formulas are rewritten, so numbers could shift. Recommend accept. |
| #89991 | pending | Lilin get a trait that stops them from being frightened as easily. | One line. Recommend accept. |
| #90116 | pending | Balthazar never loses power in Xedra Evolved, gaining a little every 3 days. | Recommend accept. |
| #90047 | pending | Fae meat counts as meat in cooking recipes, with name changes for dishes made from it. | Recommend accept. |
| #89986 | pending | Paraclesian traits become scenario-only. | Affects character creation only. Recommend accept. |
| #89956 | pending | Fixes to the Gracken scenario. | Recommend accept. |
| #90148 | pending | Fixes a typo that stopped Arvore and Salamander spells from gaining passive XP. | A bug fix. Recommend accept. |
| #90162 | pending | Anathema escaping is now a spell instead of a scripted event; the messages stay the same. | Should play the same. Recommend accept. |
| #90043 | pending | Asking followers for ruach as a lilin now has a chance to fail, with more dialogue, and followers may leave. | Recommend accept. |
| #89957 | pending | Paraclesian starts get new scenario offsets and a new "Paraclesian Birth" scenario. | Character creation only. Recommend accept. |
