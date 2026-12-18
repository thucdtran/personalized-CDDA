#!/usr/bin/env python3
"""Time switching characters and worlds through the curses build, driven by tmux.

Usage:
  tools/perf/switch-timing.py setup <cataclysm> <userdir> [--mods a,b,c]
      Make worlds W1 (characters A and B) and W2 (same mods, character C).
  tools/perf/switch-timing.py time <userdir> <label>=<cataclysm>[:ENV=1,ENV2=0] ... [--reps N]
      [--linger S]
      For each rep, each configuration in turn (interleaved): start the game, load A
      in W1, save and quit, load B in W1, save and quit, load C in W2.  Reports per
      step the wall time from the key press to the game screen, and the time from
      "save and quit" to the main menu, then p50/p95/max per configuration.

The menu "linger" (seconds between arriving at the main menu and picking the next
save, default 2) models a player moving through the menus; the background load runs
meanwhile.
"""
import json
import os
import shutil
import statistics
import subprocess
import sys
import time

SESSION = "swt"
ERRORS = []


def tmux(*args):
    return subprocess.run(["tmux", *args], capture_output=True, text=True).stdout


def screen():
    return tmux("capture-pane", "-p", "-t", SESSION)


def keys(*k):
    tmux("send-keys", "-t", SESSION, *k)


def wait_for(text, timeout=240, poll=0.02):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        s = screen()
        if text in s:
            return time.monotonic()
        if "warned" in s:
            keys("Space")
        if "An error has occurred" in s:
            # A debugmsg pop-up (reported in debug.log): continue.
            ERRORS.append(s.split("DEBUG :", 1)[-1].split("\n", 1)[0].strip())
            keys("Space")
            time.sleep(0.3)
        time.sleep(poll)
    raise RuntimeError("timeout waiting for %r; screen:\n%s" % (text, screen()))


def start(binary, userdir, env):
    tmux("kill-session", "-t", SESSION)
    envs = " ".join("%s=%s" % kv for kv in env.items())
    tmux("new-session", "-d", "-s", SESSION, "-x", "120", "-y", "40",
         "env %s %s --userdir %s/ ; sleep 600" % (envs, binary, userdir))
    wait_for("MOTD")


def save_quit():
    t0 = time.monotonic()
    keys("S")
    wait_for("Save and quit?")
    keys("Y")
    t1 = wait_for("MOTD")
    return t1 - t0


def menu_tab(name):
    # The tabs' hotkeys (main_menu.cpp vMenuItems).
    keys({"MOTD": "m", "New Game": "n", "Load": "a", "World": "w"}[name])
    time.sleep(0.2)


USERDIR = None


def last_world_index():
    # The Load tab starts at the last-played world (config/lastworld.json); worlds
    # are listed by name: W1, W2.
    try:
        with open(os.path.join(USERDIR, "config", "lastworld.json")) as fp:
            return {"W1": 0, "W2": 1}.get(json.load(fp).get("world_name"), 0)
    except OSError:
        return 0


def load(world_index, char_index):
    """Load tab -> world (index) -> character (index); returns wall seconds."""
    start_at = last_world_index()
    menu_tab("Load")
    time.sleep(0.2)
    for _ in range((world_index - start_at) % 2):
        keys("Down")
        time.sleep(0.1)
    keys("Enter")
    wait_for("Load character from")
    time.sleep(0.2)
    for _ in range(char_index):
        keys("Down")
        time.sleep(0.1)
    t0 = time.monotonic()
    keys("Enter")
    t1 = wait_for("Wield:", timeout=600)
    return t1 - t0


def new_character(world_index, has_saves):
    menu_tab("New Game")
    time.sleep(0.2)
    keys("Home")
    keys("Enter")      # Custom Character
    wait_for("World selection")
    time.sleep(0.3)
    keys("Home")
    for _ in range(world_index):
        keys("Down")
        time.sleep(0.1)
    keys("Enter")
    if has_saves:
        wait_for("anyway?")
        keys("Y")
    wait_for("SUMMARY", timeout=600)
    time.sleep(0.5)
    for _ in range(7):
        keys("Tab")
        time.sleep(0.4)
    wait_for("finished creating")
    keys("Y")
    wait_for("Wield:", timeout=600)
    time.sleep(1)
    save_quit()


def write_world(userdir, name, template):
    d = os.path.join(userdir, "save", name)
    os.makedirs(d, exist_ok=True)
    for f in ("worldoptions.json", "mods.json"):
        shutil.copy(os.path.join(template, f), os.path.join(d, f))


def setup(binary, userdir, mods):
    shutil.rmtree(userdir, ignore_errors=True)
    os.makedirs(userdir)
    # A throwaway world from "Play Now" gives worldoptions.json and mods.json.
    start(binary, userdir, {})
    menu_tab("New Game")
    keys("Home")
    for _ in range(3):
        keys("Down")
    keys("Enter")
    # Play Now: maybe a world creation screen, maybe a character summary, then the game.
    end = time.monotonic() + 600
    while time.monotonic() < end:
        s = screen()
        if "Wield:" in s:
            break
        if "finished creating" in s:
            keys("Y")
            time.sleep(1)
        elif "Create World" in s:
            keys("f")
            time.sleep(1)
        elif "SUMMARY" in s:
            keys("Tab")
            time.sleep(1)
        time.sleep(0.2)
    time.sleep(1)
    save_quit()
    keys("q")
    tmux("kill-session", "-t", SESSION)
    saves = os.path.join(userdir, "save")
    template = os.path.join(saves, os.listdir(saves)[0])
    tmpl = os.path.join(userdir, "template")
    os.makedirs(tmpl)
    for f in ("worldoptions.json", "mods.json"):
        shutil.copy(os.path.join(template, f), os.path.join(tmpl, f))
    if mods:
        with open(os.path.join(tmpl, "mods.json")) as fp:
            ml = json.load(fp)
        ml += [m for m in mods.split(",") if m not in ml]
        with open(os.path.join(tmpl, "mods.json"), "w") as fp:
            json.dump(ml, fp)
    shutil.rmtree(template)
    write_world(userdir, "W1", tmpl)
    write_world(userdir, "W2", tmpl)
    start(binary, userdir, {"CATA_NO_BG_LOAD": "1"})
    new_character(0, False)   # A in W1
    new_character(0, True)    # B in W1
    new_character(1, False)   # C in W2
    tmux("kill-session", "-t", SESSION)
    print("worlds:", os.listdir(saves))
    for w in ("W1", "W2"):
        print(w, sorted(f for f in os.listdir(os.path.join(saves, w)) if f.endswith(".sav.zzip")))


def pct(v, p):
    v = sorted(v)
    k = (len(v) - 1) * p
    lo = int(k)
    hi = min(lo + 1, len(v) - 1)
    return v[lo] + (v[hi] - v[lo]) * (k - lo)


def timing(userdir, configs, reps, linger):
    global USERDIR
    USERDIR = userdir
    results = {label: {} for label, _, _ in configs}
    for rep in range(reps):
        for label, binary, env in configs:
            start(binary, userdir, env)
            time.sleep(linger)
            r = {}
            r["first load A (W1)"] = load(0, 0)
            r["quit A to menu"] = save_quit()
            time.sleep(linger)
            r["load B (W1)"] = load(0, 1)
            r["quit B to menu"] = save_quit()
            time.sleep(linger)
            r["load C (W2)"] = load(1, 0)
            tmux("kill-session", "-t", SESSION)
            r["switch A->B total"] = r["quit A to menu"] + linger + r["load B (W1)"]
            r["switch B->C total"] = r["quit B to menu"] + linger + r["load C (W2)"]
            for k, v in r.items():
                results[label].setdefault(k, []).append(v)
            print("rep %d %s: %s" % (rep, label, ", ".join("%s %.2f" % kv for kv in r.items())),
                  flush=True)
            if ERRORS:
                print("  error pop-ups: %s" % "; ".join(ERRORS), flush=True)
                del ERRORS[:]
    print()
    print("| step | " + " | ".join("%s p50 / p95 / max (s)" % l for l, _, _ in configs) + " |")
    print("|---|" + "---|" * len(configs))
    for step in results[configs[0][0]]:
        row = [step]
        for label, _, _ in configs:
            v = results[label][step]
            row.append("%.2f / %.2f / %.2f" % (statistics.median(v), pct(v, 0.95), max(v)))
        print("| " + " | ".join(row) + " |")
    return results


def main():
    if sys.argv[1] == "setup":
        mods = ""
        if "--mods" in sys.argv:
            mods = sys.argv[sys.argv.index("--mods") + 1]
        setup(os.path.realpath(sys.argv[2]), os.path.realpath(sys.argv[3]), mods)
    elif sys.argv[1] == "time":
        userdir = os.path.realpath(sys.argv[2])
        reps = 3
        linger = 2.0
        configs = []
        args = sys.argv[3:]
        i = 0
        while i < len(args):
            a = args[i]
            if a == "--reps":
                reps = int(args[i + 1])
                i += 2
                continue
            if a == "--linger":
                linger = float(args[i + 1])
                i += 2
                continue
            label, rest = a.split("=", 1)
            binary, _, envs = rest.partition(":")
            env = dict(e.split("=", 1) for e in envs.split(",") if e)
            configs.append((label, os.path.realpath(binary), env))
            i += 1
        timing(userdir, configs, reps, linger)


if __name__ == "__main__":
    main()
