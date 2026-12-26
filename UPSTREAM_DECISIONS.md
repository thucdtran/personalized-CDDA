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

More are likely, so it's not finished. **Recommendation: hold the whole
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
