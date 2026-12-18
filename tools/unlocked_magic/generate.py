#!/usr/bin/env python3
"""Generate data/mods/Unlocked_Magic from the magic mods' own trait data.

Personal-fork mod: removes the "pick one" locks between magic schools,
attunements and classes, and adds a codex item per supported mod that adds or
removes any of them. Rerun after the magic mods change:

    python3 tools/unlocked_magic/generate.py

Arcana isn't in this repository; its classes are listed below by hand.
"""
import glob
import json
import os
import re

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(REPO, 'data', 'mods', 'Unlocked_Magic')


def load_traits(paths):
    traits = {}
    for path in paths:
        with open(path, encoding='utf-8') as f:
            for e in json.load(f):
                if e.get('type') == 'mutation':
                    traits[e['id']] = e
    return traits


def name_of(e):
    n = e.get('name', e['id'])
    return n.get('str', e['id']) if isinstance(n, dict) else n


def mod_dir(name):
    return os.path.join(REPO, 'data', 'mods', name)


# Per supported mod: which traits are classes, which opt-out traits a class
# replaces when granted, and menu groups.
def magiclysm():
    base = mod_dir('Magiclysm')
    t = load_traits(glob.glob(os.path.join(base, 'mutations', 'magic_classes', '*.json')))
    schools = [i for i in t if i != 'SPELLCASTING_DEFAULT_TRAIT' and 'prereqs' not in t[i]]
    attune = [i for i in t if 'prereqs' in t[i]]
    return {
        'mod': 'magiclysm', 'tag': 'MAGICLYSM', 'title': 'Magiclysm',
        'traits': t,
        'groups': [('Schools', schools), ('Attunements', attune)],
        'replaces': {},
    }


def xedra():
    base = mod_dir('Xedra_Evolved')
    t = load_traits([os.path.join(base, 'mutations', 'classes.json')])
    classes = [i for i in t if 'ATTUNEMENT' in t[i].get('flags', [])]
    return {
        'mod': 'xedra_evolved', 'tag': 'XEDRA', 'title': 'Xedra Evolved',
        'traits': t,
        'groups': [('Classes', classes)],
        'replaces': {'XE_NETHER_SORCERY': ['XE_NO_NETHER_SORCERY']},
    }


def mindovermatter():
    base = mod_dir('MindOverMatter')
    t = load_traits([os.path.join(base, 'mutations', 'traits.json')])
    paths = [i for i in t if t[i].get('cancels') == ['PSYCHIC_KNACK']]
    return {
        'mod': 'mindovermatter', 'tag': 'MOM', 'title': 'Mind Over Matter',
        'traits': t,
        'groups': [('Psionic paths', paths)],
        # granting a path wakes a latent psion, as the mod itself does
        'replaces': {p: ['PSYCHIC_KNACK'] for p in paths},
        # paths don't lock each other out; nothing to unlock
        'no_overrides': True,
    }


def arcana():
    names = {
        'PATTERN_SORCERY': 'Pattern Sorcery',
        'VEIL_PARAGON_SORCERY': 'Arcane Blessing',
        'ARCANA_BLOOD_MAGIC': 'Blood Magic',
        'ARCANA_SUMMONING': 'Evocation',
        'ARCANA_SANGUINE_MARKS': 'Sanguine Marks',
        'ARCANA_BRIARWITCH': 'Briarwitchery',
    }
    t = {i: {'id': i, 'name': n} for i, n in names.items()}
    return {
        'mod': 'Arcana', 'tag': 'ARCANA', 'title': 'Arcana',
        'traits': t,
        'groups': [('Schools', list(names))],
        'replaces': {'ARCANA_BLOOD_MAGIC': ['ARCANA_NO_BLOOD_MAGIC'],
                     'ARCANA_SUMMONING': ['ARCANA_NO_SUMMONING']},
        # Arcana's schools don't lock each other out
        'no_overrides': True,
    }


def overrides(spec):
    """copy-from each class trait, dropping the other classes from its cancels."""
    if spec.get('no_overrides'):
        return []
    t = spec['traits']
    classes = {i for _, ids in spec['groups'] for i in ids}
    out = []
    for i in sorted(classes):
        cancels = t[i].get('cancels', [])
        kept = [c for c in cancels if c not in classes]
        if kept != cancels:
            out.append({'type': 'mutation', 'id': i, 'copy-from': i, 'cancels': kept})
    return out


def eoc_id(spec, *parts):
    return '_'.join(['EOC_UNLOCKED_MAGIC', spec['tag']] + [re.sub(r'\W', '_', p).upper() for p in parts])


def codex(spec):
    t = spec['traits']
    tag = spec['tag']
    item_id = 'unlocked_magic_codex_' + tag.lower()
    var = 'unlocked_magic_codex_' + tag.lower() + '_given'
    objs = []

    def grant_effects(i):
        eff = [{'u_add_trait': i}]
        for r in spec['replaces'].get(i, []):
            eff.insert(0, {'u_lose_trait': r})
        return eff

    all_ids = []
    groups_menu = []
    for gname, ids in spec['groups']:
        toggles = []
        for i in ids:
            n = name_of(t[i])
            tid = eoc_id(spec, 'TOGGLE', i)
            objs.append({
                'type': 'effect_on_condition', 'id': tid,
                'effect': [{
                    'if': {'u_has_trait': i},
                    'then': [{'u_lose_trait': i},
                             {'u_message': 'You let go of %s.' % n, 'type': 'neutral'}],
                    'else': grant_effects(i) + [
                        {'u_message': 'You now have %s.' % n, 'type': 'good'}],
                }],
            })
            toggles.append((tid, n))
            all_ids.append(i)
        gid = eoc_id(spec, 'MENU', gname)
        objs.append({
            'type': 'effect_on_condition', 'id': gid,
            'effect': [{
                'run_eoc_selector': [x[0] for x in toggles],
                'names': ['%s (add or remove)' % x[1] for x in toggles],
                'descriptions': ['Adds %s if you don\'t have it, removes it if you do.  Adding also '
                                 'teaches its starting spells.' % x[1] for x in toggles],
                'title': '%s: %s' % (spec['title'], gname),
                'allow_cancel': True,
            }],
        })
        groups_menu.append((gid, gname))

    grant_all = eoc_id(spec, 'GRANT_ALL')
    eff = []
    for i in all_ids:
        eff.append({'if': {'not': {'u_has_trait': i}}, 'then': grant_effects(i)})
    eff.append({'u_message': 'Every %s class is now yours.' % spec['title'], 'type': 'good'})
    objs.append({'type': 'effect_on_condition', 'id': grant_all, 'effect': eff})

    menu = eoc_id(spec, 'MENU')
    objs.append({
        'type': 'effect_on_condition', 'id': menu,
        'effect': [{
            'run_eoc_selector': [g[0] for g in groups_menu] + [grant_all],
            'names': [g[1] for g in groups_menu] + ['Grant everything'],
            'descriptions': ['Pick which %s to add or remove.' % g[1].lower() for g in groups_menu] +
                            ['Adds every %s class you don\'t have yet.' % spec['title']],
            'title': 'Codex of %s' % spec['title'],
            'allow_cancel': True,
        }],
    })
    objs.append({
        'type': 'ITEM', 'id': item_id, 'category': 'books',
        'name': {'str': 'codex of %s' % spec['title'], 'str_pl': 'codices of %s' % spec['title']},
        'description': 'A personal codex with every %s class and attunement in it.  Use it to add '
                       'or remove any of them; none of them lock out the others.' % spec['title'],
        'weight': '100 g', 'volume': '250 ml', 'price': '0 cent',
        'material': ['paper'], 'symbol': '?', 'color': 'light_blue',
        'use_action': {'type': 'effect_on_conditions',
                       'description': 'Choose classes',
                       'effect_on_conditions': [menu]},
    })
    # one codex per character, also for saves started before the mod
    objs.append({
        'type': 'effect_on_condition', 'id': eoc_id(spec, 'GIVE_CODEX'),
        'recurrence': ['1 s', '1 s'],
        'global': False,
        'condition': {'math': ['u_%s == 0' % var]},
        'deactivate_condition': {'math': ['u_%s == 1' % var]},
        'effect': [{'u_spawn_item': item_id},
                   {'math': ['u_%s = 1' % var]},
                   {'u_message': 'A codex of %s appears in your hands.' % spec['title'], 'type': 'good'}],
    })
    return objs


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        json.dump(data, f, indent=2, ensure_ascii=False)
        f.write('\n')


def main():
    write(os.path.join(OUT, 'modinfo.json'), [{
        'type': 'MOD_INFO', 'id': 'unlocked_magic',
        'name': 'Unlocked Magic (personal)',
        'authors': ['personal fork'],
        'description': 'Magic schools, attunements and classes no longer lock each other out, '
                       'and a codex per magic mod adds or removes any of them.  Supports '
                       'Magiclysm, Xedra Evolved, Mind Over Matter and Arcana.  Load it after them.',
        'category': 'content',
        'dependencies': ['dda'],
    }])
    for spec in (magiclysm(), xedra(), mindovermatter(), arcana()):
        d = os.path.join(OUT, 'mod_interactions', spec['mod'])
        ov = overrides(spec)
        if ov:
            write(os.path.join(d, 'unlocked_traits.json'), ov)
        write(os.path.join(d, 'codex.json'), codex(spec))
        print(spec['mod'], 'classes', sum(len(g[1]) for g in spec['groups']), 'overrides', len(ov))


if __name__ == '__main__':
    main()
