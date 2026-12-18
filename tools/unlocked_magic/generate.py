#!/usr/bin/env python3
"""Generate data/mods/Unlocked_Magic from the magic mods' own trait data.

Personal-fork mod: removes the "pick one" locks between magic schools,
attunements and classes.  Everything is still learned the mods' own way
(spellbooks, the attunement altar, the dream riddles); only the rule that one
choice shuts out the others is gone.  The EOC overrides are copies of the
mods' own definitions with only the lock changed.  Rerun after the magic mods
change:

    python3 tools/unlocked_magic/generate.py

Mind Over Matter's paths and Arcana's schools don't lock each other out, so
they need nothing here.
"""
import copy
import glob
import json
import os
import shutil
import subprocess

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


def load_by_id(path):
    with open(path, encoding='utf-8') as f:
        return {e['id']: e for e in json.load(f) if 'id' in e}


# Per supported mod: which traits are classes (their mutual cancels are
# dropped) and which of the mod's own learning EOCs are loosened.
def magiclysm():
    base = mod_dir('Magiclysm')
    t = load_traits(glob.glob(os.path.join(base, 'mutations', 'magic_classes', '*.json')))
    classes = [i for i in t if i != 'SPELLCASTING_DEFAULT_TRAIT']
    attune = {i for i in t if 'prereqs' in t[i]}
    # The attunement altar offers an attunement only to a mage with no other
    # attunement.  Keep every other requirement (both schools, 12 spells and
    # 200 levels in each, a mastery proficiency, not Magic Empty).
    eocs = load_by_id(os.path.join(base, 'effect_on_conditions', 'attunement_choices.json'))
    out = []
    for i, e in sorted(eocs.items()):
        if not i.startswith('EOC_GIVE_ATTUNEMENT_'):
            continue
        e = copy.deepcopy(e)
        n = 0
        for c in e['condition']['and']:
            lst = c.get('not', {}).get('u_has_any_trait') if isinstance(c, dict) else None
            if lst and attune & set(lst):
                c['not']['u_has_any_trait'] = [x for x in lst if x not in attune]
                n += 1
        assert n == 1, i
        out.append(e)
    return {'mod': 'magiclysm', 'traits': t, 'classes': classes, 'eocs': out}


def both(a, b):
    return "u_has_trait('%s') + u_has_trait('%s')" % (a, b)


def xedra():
    base = mod_dir('Xedra_Evolved')
    t = load_traits([os.path.join(base, 'mutations', 'classes.json')])
    classes = [i for i in t if 'ATTUNEMENT' in t[i].get('flags', [])]
    give = load_by_id(os.path.join(base, 'eocs', 'give_a_class_eoc.json'))
    riddles = load_by_id(os.path.join(base, 'eocs', 'eoc_riddles.json'))
    pairs = {'eater_dreamer_sequence': ('EATER', 'DREAMER'),
             'inventor_dreamsmith_sequence': ('INVENTOR', 'DREAMSMITH')}
    out = []

    # The dreams come while you lack a class of either pair, not only while
    # you have none of them.
    e = copy.deepcopy(give['EOC_XE_ALLOW_MAGIC_SEQUENCE'])
    assert 'EATER' in json.dumps(e['condition']['and'][0])
    e['condition']['and'][0] = {'or': [{'math': ['%s < 2' % both(*p)]} for p in pairs.values()]}
    out.append(e)

    # On waking, start the sequence of a pair you don't fully have yet, also
    # after an earlier sequence finished (it leaves the counter at -99999).
    e = copy.deepcopy(give['EOC_XE_ALLOW_GIVING_CLASS'])
    assert len(e['effect']) == 2
    for branch, (var, pair) in zip(e['effect'], pairs.items()):
        assert pair[0] in json.dumps(branch['if'])
        branch['if'] = {'and': [{'math': ['%s < 2' % both(*pair)]},
                                {'math': ['allow_sequence == 1']}] +
                               [{'math': ['%s <= 0' % v]} for v in pairs]}
        branch['then'] = [{'math': ['allow_sequence = 0']}, {'math': ['%s = 1' % var]}]
    out.append(e)

    # The nightly dreams carry on while you lack either class of the pair.
    for cid, (a, b) in (('EOC_XE_MAGIC_SEQUENCE_EATER_DREAMER_COUNTER', pairs['eater_dreamer_sequence']),
                        ('EOC_XE_MAGIC_SEQUENCE_INVENTOR_DREAMSMITH_COUNTER',
                         pairs['inventor_dreamsmith_sequence'])):
        e = copy.deepcopy(give[cid])
        k = [x for x in e['effect'] if 'if' in x]
        assert len(k) == 1 and a in json.dumps(k[0]['if'])
        k[0]['if'] = {'math': ['%s < 2' % both(a, b)]}
        out.append(e)

    # The final riddle offers both classes; with one already, it gives the other.
    for rid, (a, b) in (('EOC_XE_RUN_RIDDLE_EATER_DREAMER', ('EATER', 'DREAMER')),
                        ('EOC_XE_RUN_RIDDLE_INVENTOR_DREAMSMITH', ('INVENTOR', 'DREAMSMITH'))):
        e = copy.deepcopy(riddles[rid])
        assert 'weighted_list_eocs' in e['effect']
        for c in (a, b):
            assert 'EOC_XE_GIVE_CLASS_' + c in give or 'EOC_XE_GIVE_CLASS_' + c in riddles
        e['effect'] = [{
            'if': {'u_has_trait': b},
            'then': {'run_eocs': ['EOC_XE_GIVE_CLASS_' + a]},
            'else': {'if': {'u_has_trait': a},
                     'then': {'run_eocs': ['EOC_XE_GIVE_CLASS_' + b]},
                     'else': e['effect']},
        }]
        out.append(e)
    return {'mod': 'xedra_evolved', 'traits': t, 'classes': classes, 'eocs': out}


def overrides(spec):
    """copy-from each class trait, dropping the other classes from its cancels."""
    t = spec['traits']
    classes = set(spec['classes'])
    out = []
    for i in sorted(classes):
        cancels = t[i].get('cancels', [])
        kept = [c for c in cancels if c not in classes]
        if kept != cancels:
            out.append({'type': 'mutation', 'id': i, 'copy-from': i, 'cancels': kept})
    return out


def write(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, 'w', encoding='utf-8') as f:
        json.dump(data, f, indent=2, ensure_ascii=False)
        f.write('\n')
    # The game's build lints JSON (LINTJSON=1) and fails on unformatted files.
    formatter = os.path.join(REPO, 'tools', 'format', 'json_formatter.cgi')
    if os.path.exists(formatter):
        subprocess.run([formatter, path], check=False, stdout=subprocess.DEVNULL)
    else:
        print('warning: run `make tools/format/json_formatter.cgi` and regenerate, '
              'or the build will reformat', path)


def main():
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)
    write(os.path.join(OUT, 'modinfo.json'), [{
        'type': 'MOD_INFO', 'id': 'unlocked_magic',
        'name': 'Unlocked Magic (personal)',
        'authors': ['personal fork'],
        'description': 'Magic schools, attunements and classes no longer lock each other out.  '
                       'You still learn them the usual way: opposing Magiclysm schools, more '
                       'than one attunement at the altar, and both Dreamer and Eater (and both '
                       'Dreamsmith and Mad Genius) through further dream riddles.',
        'category': 'content',
        'dependencies': ['dda'],
    }])
    for spec in (magiclysm(), xedra()):
        d = os.path.join(OUT, 'mod_interactions', spec['mod'])
        ov = overrides(spec)
        write(os.path.join(d, 'unlocked_traits.json'), ov)
        write(os.path.join(d, 'unlocked_learning.json'), spec['eocs'])
        print(spec['mod'], 'trait overrides', len(ov), 'eoc overrides', len(spec['eocs']))


if __name__ == '__main__':
    main()
