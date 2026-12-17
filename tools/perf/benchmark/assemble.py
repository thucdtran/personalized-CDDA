#!/usr/bin/env python3
"""Parse the before/after benchmark outputs into a table (+ JSON)."""
import glob
import json
import os
import re
import statistics
import sys

S = os.environ.get('BENCH_DIR', '.')
RES = S + '/res'


def lines_of(binary, run, rep):
    p = f'{RES}/{binary}/{run}_{rep}.txt'
    if not os.path.exists(p):
        return None
    return open(p, errors='replace').read().split('\n')


def probe_value(lines, label, n, after_header=None):
    """value at N=n on the probe line starting with label (after a header line)"""
    start = 0
    if after_header:
        for i, l in enumerate(lines):
            if after_header in l:
                start = i
                break
        else:
            return None
    for l in lines[start:]:
        if l.strip().startswith(label.strip()):
            m = re.search(r'N=%s\s+([0-9.]+)\s*(ms|us)' % n, l)
            if m:
                v = float(m.group(1))
                return v / 1000.0 if m.group(2) == 'us' else v
    return None


def zone_value(lines, sortable, field):
    for l in lines:
        m = re.search(r'Z=20 N=20000 %s scan\s+([0-9.]+) ms\s+per-turn\s+([0-9.]+) ms' % sortable, l)
        if m:
            return float(m.group(1)) if field == 'scan' else float(m.group(2))
    return None


def npc_value(lines, what, n, k, field):
    for l in lines:
        if l.startswith(what) and re.search(r'N=%d\s+K=%d\s' % (n, k), l):
            if field == 'start':
                return float(re.search(r'start\s+([0-9.]+)', l).group(1))
            return float(re.search(r'%s\s+([0-9.]+)' % field, l).group(1))
    return None


def kv_value(lines, n, key):
    for l in lines:
        if re.match(r'N=%d\s' % n, l):
            m = re.search(re.escape(key) + r'\s+([0-9.]+)', l)
            if m:
                return float(m.group(1))
    return None


# (id, group, label, unit, run, getter, n, profile-key, notes)
R = []


def add(id_, group, label, unit, run, getter, n, prof, notes=''):
    R.append(dict(id=id_, group=group, label=label, unit=unit, run=run, get=getter, n=n,
                  prof=prof, notes=notes))


P = probe_value
# ---- items
add('items_pickup_50_16k', 'items', 'pickup activity: 50 items from the ground, 16k carried', 'ms per action (50 items)',
    'pickup', lambda L: P(L, 'pickup activity 50 from ground', 16000), 16000, 'pickup')
add('items_i_add_one_16k', 'items', 'add one item to inventory, 16k carried', 'ms per action',
    'pickup', lambda L: P(L, 'i_add one item, N carried', 16000), 16000, 'pickup_iadd')
add('items_carry_16k_total', 'items', 'carry 16k items: i_add 16k one by one (total)', 'ms total',
    'pickup', lambda L: P(L, 'carry N: i_add N onto empty backpack', 16000), 16000, 'pickup_iadd')
add('items_inventory_menu_16k', 'items', 'inventory menu build (#87034), 16k salt carried', 'ms per action',
    'salt', lambda L: P(L, 'inventory menu: add_character_items', 16000), 16000, 'salt_inv')
add('items_nearby_list_16k', 'items', 'nearby item list, 16k salt on 9 tiles', 'ms per action',
    'salt', lambda L: P(L, 'nearby list: add_nearby_items(1)', 16000), 16000, 'salt_near')
for k_label, k_key in [('identical rods', 'identical'), ('10 kinds', '10kinds'),
                       ('distinct (labelled) rods', 'distinct')]:
    add(f'items_aim_open_tile_16k_{k_key}', 'items', f'AIM open one tile, 16k {k_label}', 'ms per action',
        'aim', (lambda kl: lambda L: P(L, f'AIM open tile, {kl}', 16000))(k_label), 16000, 'aim_pane')
add('items_aim_filter_16k_distinct', 'items', 'AIM filter "rod", 16k distinct rods', 'ms per action',
    'aim', lambda L: P(L, 'AIM filter "rod", distinct (labelled) rods', 16000), 16000, 'aim_pane')
add('items_aim_move_16k_10kinds', 'items', 'AIM move 1 item + refresh, 16k of 10 kinds', 'ms per action',
    'aim', lambda L: P(L, 'AIM move 1 item + refresh, 10 kinds', 16000), 16000, 'aim_pane')
add('items_aim_9tiles_16k_distinct', 'items', 'AIM open all 9 tiles, 16k distinct rods', 'ms per action',
    'aim', lambda L: P(L, 'AIM open all 9 tiles, distinct rods', 16000), 16000, 'aim_pane')
add('items_aim_container_16k_distinct', 'items', 'AIM open container, 16k distinct rods', 'ms per action',
    'aim', lambda L: P(L, 'AIM open container, distinct rods', 16000), 16000, 'aim_pane')
add('items_examine_container_16k', 'items', 'examine container menu, 16k identical', 'ms per action',
    'aim3', lambda L: P(L, 'examine container: add_contained_items, identical', 16000), 16000, 'aim_examine')
add('items_examine_container_16k_distinct', 'items', 'examine container menu, 16k distinct', 'ms per action',
    'aim3', lambda L: P(L, 'examine container: add_contained_items, distinct', 16000), 16000, 'aim_examine')
add('items_vlist_16k_10kinds', 'items', 'V list open, 16k of 10 kinds on 9 tiles', 'ms per action',
    'aim3', lambda L: P(L, 'V list: item_tab_data::init, 10 kinds', 16000), 16000, 'aim_vlist')
add('items_vlist_16k_distinct', 'items', 'V list open, 16k distinct on 9 tiles', 'ms per action',
    'aim3', lambda L: P(L, 'V list: item_tab_data::init, distinct', 16000), 16000, 'aim_vlist')
add('items_pickup_menu_16k', 'items', 'pickup menu (g), 16k identical on 1 tile', 'ms per action',
    'aim3', lambda L: P(L, 'pickup menu: add_map_items, identical', 16000), 16000, 'aim_pickmenu')
add('items_pickup_menu_16k_distinct', 'items', 'pickup menu (g), 16k distinct on 1 tile', 'ms per action',
    'aim3', lambda L: P(L, 'pickup menu: add_map_items, distinct', 16000), 16000, 'aim_pickmenu')
add('items_zone_sort_20k_turn', 'items', 'zone sort (sortable), 20k items, 20 zones', 'ms per turn',
    'zone1', lambda L: zone_value(L, 'sortable', 'turn'), 20000, 'zone1')
add('items_zone_sort_20k_scan', 'items', 'zone sort first scan, 20k items, 20 zones', 'ms per action',
    'zone1', lambda L: zone_value(L, 'sortable', 'scan'), 20000, 'zone1')
add('items_zone_unsortable_20k_scan', 'items', 'zone sort scan, 20k items with nowhere to go', 'ms per action',
    'zone0', lambda L: zone_value(L, 'unsortable', 'scan'), 20000, 'zone0',
    'the activity finds nothing to move, so it ends after the scan')
add('items_drop_4000_one_tile', 'items', 'drop 4000 items onto one tile one by one (total)', 'ms total',
    'items', lambda L: P(L, 'insert N rods onto one tile', 4000), 4000, None)
add('items_turn_nearby_16k', 'items', 'world turn while waiting, 16k items nearby', 'ms per turn',
    'items', lambda L: P(L, 'game turn (waiting), N rods lying nearby', 16000), 16000, None)
add('items_turn_carried_16k', 'items', 'world turn while waiting, 16k items carried', 'ms per turn',
    'items', lambda L: P(L, 'game turn (waiting), N rods carried', 16000), 16000, None)
add('items_crowded_add_6000', 'items', 'add one item to a tile holding ~6000 items (per add)', 'ms per action',
    'crowded', lambda L: crowded_first(L), 6000, None)
add('items_spawn_onto_crowded', 'items', 'spawn_items onto a crowded tile (per item, largest N)', 'ms per action',
    'crowded', lambda L: crowded_memo(L, 'spawn_items of'), None, None)

# ---- crafting
for lay, key in [('salt carried', 'salt_carried'), ('salt nearby', 'salt_nearby'), ('rods boxed', 'rods_boxed')]:
    add(f'craft_menu_open_16k_{key}', 'crafting', f'crafting menu open (FOOD tab), 16k {lay}', 'ms per action',
        'menu', (lambda l: lambda L: P(L, f'open (FOOD tab), {l}', 16000))(lay), 16000, 'menu')
    add(f'craft_menu_tab_16k_{key}', 'crafting', f'crafting menu tab switch FOOD->ARMOR, 16k {lay}', 'ms per action',
        'menu', (lambda l: lambda L: P(L, f'tab switch FOOD->ARMOR, {l}', 16000))(lay), 16000, 'menu')
    add(f'craft_menu_filter_16k_{key}', 'crafting', f'crafting menu type filter "salt" (4 keys), 16k {lay}', 'ms per action',
        'menu', (lambda l: lambda L: P(L, f'type filter "salt" (4 keys), {l}', 16000))(lay), 16000, 'menu')
    add(f'craft_menu_frame_16k_{key}', 'crafting', f'crafting menu info panel frame, 16k {lay}', 'ms per action',
        'menu', (lambda l: lambda L: P(L, f'info panel frame, {l}', 16000))(lay), 16000, 'menu')
add('craft_tab_87034_food_16k_carried', 'crafting', '#87034 crafting tab FOOD, 16k salt carried', 'ms per action',
    'salt', lambda L: P(L, 'crafting tab switch FOOD, N carried', 16000), 16000, 'salt_tab')
add('craft_tab_87034_armor_16k_carried', 'crafting', '#87034 crafting tab ARMOR, 16k salt carried', 'ms per action',
    'salt', lambda L: P(L, 'crafting tab switch ARMOR, N carried', 16000), 16000, 'salt_tab')
add('craft_tab_89633_armor_16k_boxed', 'crafting', '#89633 crafting tab ARMOR, 16k rods in wooden boxes', 'ms per action',
    'boxes', lambda L: P(L, 'crafting tab switch ARMOR, N rods in wooden boxes', 16000), 16000, 'boxes')
add('craft_tab_89633_armor_16k_loose', 'crafting', '#89633 crafting tab ARMOR, 16k rods loose', 'ms per action',
    'boxes', lambda L: P(L, 'crafting tab switch ARMOR, N rods loose nearby', 16000), 16000, 'boxes')
add('craft_inventory_rebuild_16k', 'crafting', 'crafting inventory rebuild, 16k items in reach', 'ms per action',
    'items', lambda L: P(L, 'crafting_inventory() rebuild, N rods within reach', 16000), 16000, None)
add('craft_inventory_amount_of_16k', 'crafting', 'crafting inventory amount_of query, 16k items', 'ms per action',
    'items', lambda L: P(L, 'crafting_inventory().amount_of(rod)', 16000), 16000, None)
add('craft_start_20k', 'crafting', 'start a craft (make_craft cudgel), 20k items around', 'ms per action',
    'craftstart', lambda L: kv_value(L, 20000, 'start craft (make_craft)'), 20000, 'craftstart')
add('craft_can_start_batch20_20k', 'crafting', 'can_start_craft batch 20, fresh inventory, 20k items', 'ms per action',
    'craftstart', lambda L: kv_value(L, 20000, 'can_start_craft batch20 (fresh inv)'), 20000, 'craftstart')
add('craft_batch_time_20k', 'crafting', 'expected_time_to_craft batch 20, 20k items', 'ms per action',
    'craftstart', lambda L: kv_value(L, 20000, 'batch20'), 20000, 'craftstart')
add('craft_start_5k', 'crafting', 'start a craft (make_craft cudgel), 5k items around', 'ms per action',
    'craftstart', lambda L: kv_value(L, 5000, 'start craft (make_craft)'), 5000, 'craftstart')

# ---- NPC crafting
for n in (1000, 5000, 20000):
    for k in (1, 2, 4, 8):
        if n != 20000 and k not in (8,):
            continue
        add(f'npc_craft_{n // 1000}k_K{k}', 'npc_craft', f'{k} NPC(s) crafting, {n // 1000}k-item stockpile (fed)',
            'ms per turn', 'npcturns', (lambda n_, k_: lambda L: npc_value(L, 'craft (tools in pile)', n_, k_, 'mean'))(n, k),
            n, 'npcturns', 'mean over 60 game turns from the start of the crafts')
add('npc_craft_20k_K8_first15', 'npc_craft', '8 NPCs starting crafts, 20k stockpile: first 15 turns', 'ms per turn',
    'npcturns', lambda L: npc_value(L, 'craft (tools in pile)', 20000, 8, 'first15'), 20000, 'npcturns')
add('npc_craft_start_20k', 'npc_craft', 'NPC make_craft (start), 20k stockpile, per NPC', 'ms per action',
    'npcturns', lambda L: npc_value(L, 'craft (tools in pile)', 20000, 8, 'start'), 20000, 'npcturns')
for k in (1, 4, 8):
    add(f'npc_fetch_20k_K{k}', 'npc_craft', f'{k} NPC(s) fetching a tool from a 20k loot zone, then crafting', 'ms per turn',
        'npcfetch', (lambda k_: lambda L: npc_value(L, 'craft (fetch knife)', 20000, k_, 'mean'))(k), 20000, 'npcfetch',
        'mean over 60 turns: plan, walk, pick up, craft')
add('npc_fetch_20k_K8_first15', 'npc_craft', '8 NPCs planning a fetch, 20k loot zone: first 15 turns', 'ms per turn',
    'npcfetch', lambda L: npc_value(L, 'craft (fetch knife)', 20000, 8, 'first15'), 20000, 'npcfetch')
add('npc_fetch_5k_K8', 'npc_craft', '8 NPCs fetching a tool from a 5k loot zone, then crafting', 'ms per turn',
    'npcfetch', lambda L: npc_value(L, 'craft (fetch knife)', 5000, 8, 'mean'), 5000, 'npcfetch')
for k in (1, 3):
    add(f'npc_helpers_20k_K{k}', 'npc_craft', f'avatar crafting with {k} helper NPC(s), 20k stockpile', 'ms per turn',
        'helpers', (lambda k_: lambda L: npc_value(L, 'avatar craft + helpers', 20000, k_, 'mean'))(k), 20000, 'npcturns')
for key, lab in [('can_do (fresh inv)', 'multi-activity craft check (can_do), fresh inventory'),
                 ('can_do (cached inv)', 'multi-activity craft check (can_do), inventory cached'),
                 ('crafting_inventory rebuild', 'NPC crafting inventory rebuild at the craft spot'),
                 ('fetch requirements_map', 'fetch planning: requirements_map over the loot zone')]:
    for n in (5000, 20000):
        add('npc_probe_%s_%dk' % (re.sub(r'[^a-z]+', '_', key).strip('_'), n // 1000), 'npc_craft',
            f'{lab}, {n // 1000}k items', 'ms per action', 'npcprobes',
            (lambda k_, n_: lambda L: kv_value(L, n_, k_))(key, n), n,
            'npcfetch' if 'fetch' in key else 'npcturns')
for n, k in ((5000, 8), (20000, 1), (20000, 4), (20000, 8)):
    add(f'npc_hungry_{n // 1000}k_K{k}', 'npc_craft', f'{k} hungry NPC(s) crafting next to a {n // 1000}k stockpile with food',
        'ms per turn', 'npchungry', (lambda n_, k_: lambda L: npc_value(L, 'craft (tools in pile)', n_, k_, 'mean'))(n, k),
        n, 'npchungry', 'hungry NPCs re-scan every item within 6 tiles for food on 1 turn in 3')


def crowded_first(L):
    # "per-add cost" section, first probe line, largest N
    for i, l in enumerate(L):
        if 'per-add cost' in l:
            for l2 in L[i + 1:]:
                pts = re.findall(r'N=(\d+)\s+([0-9.]+) us', l2)
                if pts:
                    return float(pts[-1][1]) / 1000.0
    return None


def crowded_memo(L, header):
    for i, l in enumerate(L):
        if header in l:
            vals = []
            for l2 in L[i + 1:i + 3]:
                pts = re.findall(r'N=(\d+)\s+([0-9.]+) us', l2)
                if pts:
                    vals.append((l2.strip().startswith('memo on'), float(pts[-1][1]) / 1000.0))
            on = [v for o, v in vals if o]
            off = [v for o, v in vals if not o]
            return on[0] if on else (off[0] if off else None)
    return None


def collect():
    out = []
    for r in R:
        vals = {}
        for b in ('before', 'after'):
            vs = []
            for rep in range(1, 10):
                L = lines_of(b, r['run'], rep)
                if L is None:
                    continue
                try:
                    v = r['get'](L)
                except Exception:
                    v = None
                if v is not None:
                    vs.append(v)
            vals[b] = vs
        out.append((r, vals))
    return out


# ---- profile buckets (HEAD, perf record -g --call-graph fp)
PROF = S + '/prof'
BUCKETS = {
    'pickup': ('pickup', ['pickup_activity_actor::do_turn'], [
        ('pocket search: best_pocket / can_contain re-sum pocket volume+weight', 'best_pocket'),
        ('can_stash_partial: stack scan of carried items', 'can_stash_partial|has_item_stacks_with'),
        ('insert into pocket', r'item_pocket::add'),
    ]),
    'pickup_iadd': ('pickup', [r'Character::i_add\('], [
        ('pocket search: best_pocket / can_contain re-sum pocket volume+weight', 'best_pocket'),
        ('can_stash_partial: stack scan of carried items', 'can_stash_partial|has_item_stacks_with'),
        ('insert into pocket', r'item_pocket::add'),
    ]),
    'salt_inv': ('salt', ['add_character_items'], [
        ('contents aggregation (stacks_with over a container\'s contents)', 'aggregated_contents'),
        ('item names (tname)', r'item::tname'),
        ('display-stack grouping (stacks_with / display_stacked_with)', 'stacks_with|display_stacked_with'),
        ('entry bookkeeping (add_entry, caches)', 'add_entry|update_cache'),
    ]),
    'salt_near': ('salt', ['add_nearby_items'], [
        ('display-stack grouping (stacks_with / display_stacked_with)', 'stacks_with|display_stacked_with'),
        ('item names (tname)', r'item::tname'),
        ('contents aggregation', 'aggregated_contents'),
        ('entry bookkeeping (add_entry, caches)', 'add_entry|update_cache'),
    ]),
    'aim_pane': ('aim', ['recalc_pane'], [
        ('item names (tname)', r'item::tname'),
        ('display-stack grouping (stack keys / stacks_with)', 'i_stacked|stacks_with|display_stack|item_list_to_stack'),
        ('auto-pickup rule check per entry', 'auto_pickup'),
        ('list entries (advanced_inv_listitem)', 'advanced_inv_listitem'),
        ('sort / filter', 'sort|filter'),
    ]),
    'aim_examine': ('aim3', [r'add_contained_items\(item_location&\)'], [
        ('entry cache: update_cache builds item names (tname)', 'update_cache'),
        ('item names (tname)', r'item::tname'),
        ('display-stack grouping', 'stacks_with|display_stacked_with'),
        ('entry bookkeeping (add_entry)', 'add_entry'),
    ]),
    'aim_vlist': ('aim3', ['item_tab_data::init'], [
        ('item names (tname)', r'item::tname'),
        ('visibility per tile (sees, radius 60)', r'Character::sees|pl_sees'),
        ('grouping by name (add_item_recursive)', 'add_item_recursive'),
        ('filter / sort', 'apply_filter|sort'),
    ]),
    'aim_pickmenu': ('aim3', [r'add_map_items'], [
        ('entry cache: update_cache builds item names (tname)', 'update_cache'),
        ('display-stack grouping', 'stacks_with|display_stacked_with'),
        ('item names (tname)', r'item::tname'),
        ('entry bookkeeping (add_entry)', 'add_entry'),
    ]),
    'zone1': ('zone1', ['zone_sort_activity_actor::do_turn'], [
        ('carry check per item (best_pocket on the backpack)', 'carry_gate_check|can_add|best_pocket'),
        ('destination zone lookup per item (custom filters match names)', 'get_near_zone_type_for_item|near_points'),
        ('skip checks (sort_skip_item)', 'sort_skip_item'),
        ('moving items', 'move_item|drop_on_map|i_add|pick_up'),
        ('pathing', 'route|pathfind'),
    ]),
    'zone0': ('zone0', ['zone_sort_activity_actor'], [
        ('destination zone lookup per item (custom filters match names)', 'get_near_zone_type_for_item|near_points'),
        ('skip checks (sort_skip_item)', 'sort_skip_item'),
        ('carry check per item (best_pocket)', 'carry_gate_check|can_add|best_pocket'),
        ('item visiting', 'visit'),
    ]),
    'menu': ('menu', ['crafting_menu_model'], [
        ('recipe sort: result_name() builds a temporary item per comparison', 'result_name'),
        ('availability: requirement checks against the inventory', 'can_make_with_inventory|craftable_now|check_can_craft_nested'),
        ('crafting inventory build + query index', 'form_from_map|crafting_inventory|cached_index'),
        ('book bonuses scan of nearby items', 'book_bonuses_nearby'),
        ('recipe filter matching', 'filter_recipes'),
        ('info panel (time, success chance)', 'expected_time_to_craft|recipe_success_chance|get_books_for_recipe'),
    ]),
    'salt_tab': ('salt', [r'availability::availability|get_group_available_recipes'], [
        ('availability: requirement checks against the inventory', 'can_make_with_inventory|craftable_now|check_can_craft_nested'),
        ('recipe set (get_available_recipes)', 'get_group_available_recipes|get_available_recipes'),
        ('crafting inventory build + query index', 'form_from_map|crafting_inventory|cached_index'),
    ]),
    'boxes': ('boxes', [r'availability::availability|get_group_available_recipes'], [
        ('availability: requirement checks against the inventory', 'can_make_with_inventory|craftable_now|check_can_craft_nested'),
        ('recipe set (get_available_recipes)', 'get_group_available_recipes|get_available_recipes'),
        ('crafting inventory build + query index', 'form_from_map|crafting_inventory|cached_index'),
    ]),
    'craftstart': ('craftstart', [r'make_craft|expected_time_to_craft|can_start_craft'], [
        ('component checks: amount_of walks every item', r'has_comps<item_comp>|amount_of_internal|has_components'),
        ('tool-quality checks: has_quality walks every item', r'has_comps<quality_requirement>|has_provider_quality|has_quality_internal'),
        ('tool checks', r'has_comps<tool_comp>'),
        ('crafting inventory build (form_from_map)', 'form_from_map|Character::crafting_inventory'),
        ('book bonuses scan of nearby items', 'book_bonuses_nearby'),
        ('component selection / consumption', 'select_|consume_'),
    ]),
    'npcturns': ('npcturns', ['game::do_turn'], [
        ('multi-activity craft check: NPC crafting inventory build + requirements', 'multi_activity_can_do'),
        ('workbench speed: best_nearby_lifting_assist scans items nearby', 'best_nearby_lifting_assist|workbench_crafting_speed'),
        ('craft progress (craft_activity_actor)', 'craft_activity_actor'),
        ('NPC AI cache / danger / vision', 'regen_ai_cache|assess_danger|Creature::sees|Character::sees'),
        ('other NPC turn', r'npc::|process_npc_turn'),
        ('monsters / world', 'monmove|process_|update_'),
    ]),
    'npcfetch': ('npcfetch', ['game::do_turn'], [
        ('fetch planning: requirement inventory over the loot zone (fill_requirement_inventory)', 'fill_requirement_inventory|are_requirements_nearby'),
        ('fetch planning: fetchable_items_at (item_location per item)', 'fetchable_items_at'),
        ('fetch planning: per-item quality/type matching (requirements_map)', 'requirements_map'),
        ('multi-activity craft check (crafting inventory build)', 'multi_activity_can_do'),
        ('workbench speed: best_nearby_lifting_assist', 'best_nearby_lifting_assist'),
        ('craft progress', 'craft_activity_actor'),
        ('pathing / walking', 'route|pathfind|move_to|travel'),
        ('other NPC turn', r'npc::|process_npc_turn'),
    ]),
    'npchungry': ('npchungry', ['game::do_turn'], [
        ('food search: find_nearby_food rates every item within 6 tiles', 'find_nearby_food'),
        ('multi-activity craft check', 'multi_activity_can_do'),
        ('craft progress', 'craft_activity_actor'),
        ('NPC AI cache / danger / vision', 'regen_ai_cache|assess_danger|Creature::sees|Character::sees'),
        ('other NPC turn', r'npc::|process_npc_turn'),
    ]),
}


def load_folded(path):
    out = []
    for line in open(path):
        st, _, c = line.rstrip('\n').rpartition(' ')
        try:
            out.append((st.split(';'), int(c)))
        except ValueError:
            pass
    return out


_folded_cache = {}


def breakdown(key):
    if key not in BUCKETS:
        return None, 0
    fname, under, buckets = BUCKETS[key]
    path = f'{PROF}/{fname}.folded'
    if not os.path.exists(path):
        return None, 0
    if path not in _folded_cache:
        _folded_cache[path] = load_folded(path)
    U = [re.compile(u) for u in under]
    Bs = [(n, re.compile(r)) for n, r in buckets]
    tot = 0
    cnt = {n: 0 for n, _ in buckets}
    cnt['other'] = 0
    for frames, c in _folded_cache[path]:
        if not any(u.search(f) for u in U for f in frames):
            continue
        tot += c
        for n, r in Bs:
            if any(r.search(f) for f in frames):
                cnt[n] += c
                break
        else:
            cnt['other'] += c
    if not tot:
        return None, 0
    return [{'bucket': n, 'pct': round(100.0 * v / tot, 1)} for n, v in cnt.items() if v], tot




def build_json():
    scen = []
    for r, vals in collect():
        b = statistics.median(vals['before']) if vals['before'] else None
        a = statistics.median(vals['after']) if vals['after'] else None
        bd, nsamp = breakdown(r['prof']) if r['prof'] else (None, 0)
        notes = r['notes']
        reps = f"median of {len(vals['before'])} BEFORE / {len(vals['after'])} AFTER runs"
        notes = (notes + '; ' if notes else '') + reps
        if bd:
            notes += f'; breakdown from {nsamp} perf samples on HEAD'
        scen.append({
            'id': r['id'], 'group': r['group'], 'label': r['label'], 'unit': r['unit'],
            'before_ms': None if b is None else round(b, 4),
            'after_ms': None if a is None else round(a, 4),
            'speedup': None if not (a and b) else round(b / a, 2),
            'n': r['n'],
            'remaining_breakdown': bd or [],
            'notes': notes,
        })
    return {
        'machine': {'cpus': os.cpu_count(),
                    'note': 'cloud VM, Intel Xeon @ 2.10GHz, 4 vCPUs, 15 GB; both builds RELEASE=1 TILES=0 '
                            'BACKTRACE=1 with -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer, gcc 13.3; '
                            'BEFORE = 6d6f18f3 (fork base) + perf test files, AFTER = 2ad732a2; runs alternate '
                            'BEFORE/AFTER on an otherwise idle machine'},
        'scenarios': scen,
    }


if __name__ == '__main__' and len(sys.argv) > 1 and sys.argv[1] == 'json':
    json.dump(build_json(), open(sys.argv[2], 'w'), indent=1)
    print('wrote', sys.argv[2])
    sys.exit(0)


if __name__ == '__main__':  # table
    for r, vals in collect():
        b = statistics.median(vals['before']) if vals['before'] else None
        a = statistics.median(vals['after']) if vals['after'] else None
        sp = (b / a) if (a and b) else None
        print(f"{r['id']:40s} before {b if b is None else round(b, 3)!s:>10} after {a if a is None else round(a, 3)!s:>10}  x{sp and round(sp, 2)}  n={len(vals['before'])}/{len(vals['after'])}")


