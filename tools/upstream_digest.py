#!/usr/bin/env python3
"""Upstream digest: the upstream PRs waiting on claude/upstream-sync that main
(claude/kind-maxwell-wrs7lx) doesn't have yet, sorted by what they change for a
player, with the ones that change gameplay flagged for a decision.

The fork takes upstream only by choice: claude/upstream-sync tracks CleverRaven
master but is never merged into main by itself.  This lists what that choice is
about.  It sorts by the files each PR touches and words in its title; the sync
session then reads each flagged PR and says in plain words what it changes.

Usage (from the repository root):
    tools/upstream_digest.py [--main REF] [--sync REF] [--mods a,b,c] [--decisions FILE]

Prints markdown.  --decisions names UPSTREAM_DECISIONS.md: PRs already decided
there are marked with their decision instead of being flagged again.

UPSTREAM_DECISIONS.md (kept on claude/upstream-sync) is a table, one row per
flagged PR:

    | PR | Decision | Summary | Notes |
    | #90120 | pending | ... | ... |

Decisions: pending (not decided), accept (take it as it is), switch (take it, with
a world setting to turn it off; the setting defaults to upstream's behaviour), hold
(don't take it yet: when upstream is next merged into main, revert it there, and
look again later).
"""

import argparse
import glob
import json
import os
import re
import subprocess
import sys

UPSTREAM_URL = "https://github.com/CleverRaven/Cataclysm-DDA/pull/"

# Mods in the main world ("Union Park"); a mod-only PR matters only for these.
DEFAULT_MODS = ("dda,no_npc_food,personal_portal_storms,bombastic_perks,extra_mut_scens,"
                "perk_melee_system,MMA,stk_eoc,translate_dialogue,contained_fungus,"
                "stats_through_skills_eoc,Tamable_Wildlife,xedra_evolved,innawood,"
                "xedra_evolved_innawoods,Arcana,package_bionic_professions,"
                "mindovermatter,unlocked_magic")

# Title words for a change in how the game plays (checked before the fix words)
MECHANIC_WORDS = re.compile(
    r"\b(remov\w*|obsolet\w*|nerf\w*|buff\w*|rebalanc\w*|balanc\w*|rework\w*|overhaul\w*|"
    r"disabl\w*|no longer|can no longer|only|instead|deprecat\w*|migrat\w*|"
    r"require\w*|restrict\w*|penalt\w*|harder|easier|faster|slower|reduc\w*|"
    r"increas\w*|lower\w*|rais\w*|limit\w*|cap\b|caps\b|kill\w*|death|die\b|"
    r"make\b|makes\b|change\w*|tweak\w*|adjust\w*|move\w* .* to)\b", re.I)
FIX_WORDS = re.compile(r"\b(fix\w*|crash\w*|segfault|typo\w*|bug\w*|regression|revert\w*|"
                       r"spelling|grammar|clang-tidy|lint\w*|warning\w*|uninitiali[sz]ed)\b", re.I)
ADD_WORDS = re.compile(r"\b(add\w*|new|more|introduc\w*|implement\w*|allow\w*|give\w*|"
                       r"switch\w*|let\w*|support\w*)\b", re.I)
REMOVE_WORDS = re.compile(r"\b(remov\w*|obsolet\w*|delet\w*|nuke\w*|cut\b|drop\w*|"
                          r"no longer|can no longer)\b", re.I)
# Code work that says it keeps behaviour: refactors, moves, plumbing
REFACTOR_WORDS = re.compile(r"\b(refactor\w*|clean\w*|move\w*|rename\w*|replace\w*|"
                            r"item_location|deserializ\w*|serializ\w*|static definition|"
                            r"limbification|jsonif\w*|de-eocif\w*|translat\w*|debugmsg\w*|"
                            r"code|crusade|handler|internal\w*|perf\w*|optimi[sz]\w*)\b", re.I)

# Paths that don't change how the game plays
INFRA = re.compile(r"^(doc/|tests/|tools/|build-scripts/|\.github/|lang/|msvc-|android/|"
                   r"object_creator/|utilities/|CMake|Makefile|\.clang|\.gitignore|"
                   r"data/json/ui/|data/font/|gfx/|data/sound/|data/raw/|"
                   r"data/changelog\.txt|data/json/obsoletion_and_migration_[^/]*/.*\.md|"
                   r"UPSTREAM_SYNC\.md|UPSTREAM_DECISIONS\.md|README|CONTRIBUTING|LICENSE|"
                   r"[^/]+\.md$)")
# Source files that are interface, build or tooling rather than game rules
SRC_UI = re.compile(r"^src/(.*(ui|menu|gui|window|panel|sdl|curses|cursesport|tiles|cata_tiles|"
                    r"output|imgui|font|color|input|keybind|options|wcwidth|translations?|"
                    r"debug|filesystem|path_info|json|flexbuffer|zzip|platform|main)\w*\.(cpp|h)|"
                    r"third-party/.*)$")
# Game data that is lore, text or looks, not rules
DATA_FLAVOUR = re.compile(r"^data/(json/(snippets|npcs/.*talk|names|speech|tips|"
                          r"overmap_terrain|furniture_and_terrain/.*looks)|core/tips|"
                          r"help)", re.I)


# A data-only PR changing this many lines of rules data is flagged even without telling
# words: big data changes are where new systems arrive (#89948, gunshot wounds: 931)
LARGE_DATA_LINES = 300


def mod_ids():
    """Mod folder under data/mods -> lower-case mod id, from each modinfo.json."""
    ids = {}
    for info in glob.glob("data/mods/*/modinfo.json") + glob.glob("data/mods/*/*/modinfo.json"):
        folder = info.split("/")[2]
        try:
            with open(info, encoding="utf-8") as f:
                data = json.load(f)
        except (OSError, ValueError):
            continue
        for o in data if isinstance(data, list) else [data]:
            if isinstance(o, dict) and o.get("type") == "MOD_INFO" and "id" in o:
                ids.setdefault(folder, set()).add(o["id"].lower())
    return ids


def git(*args):
    return subprocess.run(("git",) + args, check=True, capture_output=True,
                          text=True).stdout


def upstream_tip(sync):
    """The CleverRaven master commit most recently merged into the sync branch."""
    for line in git("log", "--merges", "--format=%H %P|%s", sync).splitlines():
        hashes, subject = line.split("|", 1)
        parts = hashes.split()
        if "CleverRaven master" in subject and len(parts) >= 3:
            return parts[2]
    sys.exit("upstream_digest: no 'Merge CleverRaven master' commit on " + sync)


def pr_number(subject):
    m = re.search(r"\(#(\d+)\)\s*$", subject) or re.search(r"Merge pull request #(\d+)", subject)
    return int(m.group(1)) if m else None


def changed_files(commit, parents):
    """[(status letter, path, lines added + removed)]"""
    base = parents[0] if parents else commit + "^"
    lines = {}
    for line in git("diff", "--numstat", "--no-renames", base, commit).splitlines():
        added, removed, path = line.split("\t", 2)
        lines[path] = ( int(added) if added.isdigit() else 0 ) + ( int(removed) if removed.isdigit() else 0 )
    files = []
    for line in git("diff", "--name-status", "--no-renames", base, commit).splitlines():
        status, path = line.split("\t", 1)
        files.append((status[0], path, lines.get(path, 0)))
    return files


def read_decisions(path):
    """PR number -> decision word, from lines like '| #90120 | accept | ... |'."""
    decided = {}
    if not path:
        return decided
    try:
        with open(path, encoding="utf-8") as f:
            for line in f:
                m = re.match(r"\|\s*#(\d+)\s*\|\s*(\w+)", line)
                if m and m.group(2).lower() != "pending":
                    decided[int(m.group(1))] = m.group(2).lower()
    except FileNotFoundError:
        pass
    return decided


def classify(title, files, mods, folder_ids):
    """(kind, detail).  Kinds to decide on: new (adds a mechanic), change (changes
    rules or balance), remove (removes or migrates content), mod (changes a mod in
    the world).  Others: check (code work said to keep behaviour), content, fix, ui,
    infra."""
    paths = [p for _, p, _ in files]
    game = [p for p in paths if not INFRA.match(p)]
    if not game:
        return "infra", ""
    mod_dirs = {p.split("/")[2] for p in game if p.startswith("data/mods/")}
    core = [p for p in game if not p.startswith("data/mods/")]
    if not core:
        used = sorted(d for d in mod_dirs if folder_ids.get(d, {d.lower()}) & mods)
        if used:
            return "mod", ", ".join(used)
        return "infra", "mods not in the world: " + ", ".join(sorted(mod_dirs))
    rules_src = [p for p in core if p.startswith("src/") and not SRC_UI.match(p)]
    rules_data = [p for p in core if p.startswith("data/") and not DATA_FLAVOUR.match(p)]
    removed = [p for s, p, _ in files if s == "D" and p.startswith("data/json/")]
    data_lines = sum(n for _, p, n in files if p in rules_data)
    obsoleted = [p for p in core if "obsoletion" in p]
    if not rules_src and not rules_data:
        return "ui", ""
    fix = FIX_WORDS.search(title)
    if obsoleted or removed or ( REMOVE_WORDS.search(title) and not fix ):
        return "remove", "removes or migrates content" if obsoleted or removed else ""
    if fix:
        return "fix", ""
    if rules_src and ADD_WORDS.search(title):
        return "new", "adds game code"
    if rules_src and REFACTOR_WORDS.search(title):
        return "check", ""
    if rules_src:
        return "change", "changes game code"
    if MECHANIC_WORDS.search(title):
        return "change", "changes game data"
    if data_lines >= LARGE_DATA_LINES:
        return "change", f"changes {data_lines} lines of game data"
    return "content", ""


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--main", default="origin/claude/kind-maxwell-wrs7lx")
    ap.add_argument("--sync", default="origin/claude/upstream-sync")
    ap.add_argument("--mods", default=DEFAULT_MODS)
    ap.add_argument("--decisions", default="UPSTREAM_DECISIONS.md")
    args = ap.parse_args()
    mods = {m.strip().lower() for m in args.mods.split(",")}
    decided = read_decisions(args.decisions)
    folder_ids = mod_ids()

    tip = upstream_tip(args.sync)
    # One entry per upstream PR: the first-parent chain of upstream master is its
    # squash commits and its "Merge pull request" commits.
    entries = []
    for line in git("rev-list", "--first-parent", "--format=%H %P|%as|%s", tip,
                    "^" + args.main).splitlines():
        if line.startswith("commit "):
            continue
        hashes, date, subject = line.split("|", 2)
        commit, *parents = hashes.split()
        n = pr_number(subject)
        title = subject
        if subject.startswith("Merge pull request"):
            # the PR's title is the merge commit's body
            body = git("log", "-1", "--format=%b", commit).strip().splitlines()
            title = body[0] if body else subject
        files = changed_files(commit, parents)
        kind, detail = classify(title, files, mods, folder_ids)
        entries.append({"n": n, "commit": commit[:9], "date": date, "title": title,
                        "kind": kind, "detail": detail, "files": len(files)})

    def link(e):
        return f"[#{e['n']}]({UPSTREAM_URL}{e['n']})" if e["n"] else f"`{e['commit']}`"

    print(f"Upstream `{tip[:9]}` against main `{git('rev-parse', '--short=9', args.main).strip()}`:"
          f" {len(entries)} upstream changes waiting.\n")
    labels = {"new": "new mechanic", "change": "changes rules", "remove": "removes content",
              "mod": "mod in the world"}
    review = [e for e in entries if e["kind"] in labels]
    pending = [e for e in review if e["n"] not in decided]
    already = [e for e in review if e["n"] in decided]
    print(f"### To decide ({len(pending)})\n")
    if pending:
        print("| PR | Date | Title | Kind | Why |")
        print("| --- | --- | --- | --- | --- |")
        for e in pending:
            print(f"| {link(e)} | {e['date']} | {e['title']} | {labels[e['kind']]} | {e['detail']} |")
    else:
        print("Nothing new to decide.")
    if already:
        print(f"\n### Already decided ({len(already)})\n")
        for e in already:
            print(f"- {link(e)} {e['title']}: **{decided[e['n']]}**")
    for kind, heading in (("check", "Code work said to keep behaviour (check for side effects)"),
                          ("content", "Content added or changed, no rules change flagged"),
                          ("fix", "Bug fixes"),
                          ("ui", "Interface and text"),
                          ("infra", "Build, tests, docs and mods not in the world")):
        group = [e for e in entries if e["kind"] == kind]
        if not group:
            continue
        print(f"\n### {heading} ({len(group)})\n")
        for e in group:
            extra = f" ({e['detail']})" if e["detail"] else ""
            print(f"- {link(e)} {e['title']}{extra}")


if __name__ == "__main__":
    main()
