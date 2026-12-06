"""Tests for tools/dashboard/build_dashboard.py.

A synthetic v3 log from the schema-doc encoder in tools/replay/test_replay_v3.py: a key pick, a
nothing, a menu pick of an added row and a wheel pick. Checks what the page is built on: which
decisions can be opened, the row columns the template reads by position, the kinds folded to
eight, names never taken from Huginn_All.csv for a dynamic form, and the embedded JSON surviving
an item name that would close the script element.

Run:  python -I tools/dashboard/test_build_dashboard.py     (exit 0 = pass)
"""
import importlib.util
import json
import re
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.dont_write_bytecode = True


def _load_by_path(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


trv3 = _load_by_path('test_replay_v3', HERE.parent / 'replay' / 'test_replay_v3.py')
bd = _load_by_path('build_dashboard', HERE / 'build_dashboard.py')

# The template's row columns (dashboard.template.html: F, K, FL, SLOT...).
F, K, FL, SLOT, FB, MU, SD, EXN, EXC, BR, AR, AK, BK, CAP, X = range(15)


def embedded(html):
    m = re.search(r'<script type="application/json" id="data">(.*?)</script>', html, re.S)
    return json.loads(m.group(1))


class Build(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        tmp = Path(cls.tmp.name)
        head, seg1, seg2 = trv3.make_session()
        cls.log = tmp / 'v3.jsonl'
        cls.log.write_text(trv3.encode([(head, seg1 + seg2)]), encoding='utf-8')
        cls.names = tmp / 'all.csv'
        cls.names.write_text('kind,formID,name\nPotion,0003EAE3,"Potion of Magicka"\n'
                             'Spell,FF000001,"Wrong Dynamic"\n', encoding='utf-8')
        cls.boot = tmp / 'boot.json'
        cls.boot.write_text(json.dumps({
            'needs': ['magicka_deficit', 'enemy_close'], 'cols': ['restore', 'restore_magicka'],
            'theta': [[0.5, 1.25], [0, -0.125]], 'created_utc': '2026-10-29 12:29:59',
            'model': {'spec': 'test'}}), encoding='utf-8')
        cls.out = tmp / 'out' / 'page.html'
        cls.data = bd.build([cls.log], cls.out, cls.boot, cls.names, nothing_every=1)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def test_every_decision_is_a_mark_in_time_order(self):
        marks = self.data['marks']
        self.assertEqual(len(marks), 4)
        self.assertEqual([m[0] for m in marks], sorted(m[0] for m in marks))
        self.assertEqual(self.data['counts'], {'key': 1, 'wheel': 1, 'menu': 1, 'nothing': 1})

    def test_one_context_shared_by_its_decisions(self):
        # The key, menu and wheel picks share ctx 10; the nothing has its own.
        self.assertEqual(len(self.data['ctxs']), 2)
        picks = [d for d in self.data['details'] if d['out'] != 'nothing']
        self.assertEqual({d['ctx'] for d in picks}, {picks[0]['ctx']})

    def test_row_columns_are_where_the_template_reads_them(self):
        ctx = next(c for c in self.data['ctxs'] if c['rows'])
        potion = ctx['rows'][0]
        self.assertEqual(self.data['forms'][potion[F]]['f'], '0003EAE3')
        self.assertEqual(self.data['kinds'][potion[K]], 'Potion')
        self.assertEqual(potion[SLOT], 0)
        self.assertEqual((potion[MU], potion[SD], potion[BR], potion[AR], potion[AK], potion[BK]),
                         (0.875, 0.25, 3, 1, 0, -1))
        self.assertEqual(self.data['needs'][potion[EXN]], 'magicka_deficit')
        self.assertEqual(self.data['cols'][potion[EXC]], 'restore_magicka')
        cooldown = ctx['rows'][3]
        self.assertEqual(self.data['filters'][cooldown[FB]], 'cooldown')
        learned = ctx['rows'][2]
        self.assertEqual(learned[EXN], -1)

    def test_a_cap_and_a_cross_feature_land_on_the_bootstrap_columns(self):
        cols = self.data['boot']['cols']
        ctx = next(c for c in self.data['ctxs'] if c['rows'])
        cap = dict(map(tuple, self.data['caps'][ctx['rows'][0][CAP]]))
        self.assertEqual(cap[self.data['cols'].index('restore_magicka')], 0.33)
        # The table starts with the bootstrap's names, so a column id indexes theta.
        self.assertEqual(self.data['cols'][:len(cols)], cols)
        self.assertEqual(self.data['needs'][:2], self.data['boot']['needs'])

    def test_kinds_fold_to_eight(self):
        self.assertEqual(len(bd.KIND_GROUPS), 8)
        self.assertEqual(bd.KIND_GROUPS[bd.kind_group('Ammo')], 'Weapon')
        self.assertEqual(bd.KIND_GROUPS[bd.kind_group('SoulGem')], 'Other')
        self.assertEqual(bd.KIND_GROUPS[bd.kind_group(None)], 'Other')

    def test_added_row_stays_with_its_decision(self):
        menu = next(d for d in self.data['details'] if d['out'] == 'menu')
        self.assertEqual(len(menu['add']), 1)
        ctx = self.data['ctxs'][menu['ctx']]
        self.assertEqual(menu['row'], len(ctx['rows']))

    def test_names(self):
        by_form = {f['f']: f['n'] for f in self.data['forms']}
        self.assertEqual(by_form['0003EAE3'], 'Potion of Magicka')
        self.assertEqual(bd.read_names(self.names, ['FF000001']), {})

    def test_a_dynamic_form_is_its_own_entry_per_load(self):
        a, b = bd.form_key('FF000123', ('l', 1)), bd.form_key('FF000123', ('l', 2))
        self.assertNotEqual(a, b)
        self.assertEqual(bd.form_key('0003EAE3', ('l', 1)), bd.form_key('0003EAE3', ('l', 2)))

    def test_page_data_parses_back_out_of_the_html(self):
        data = embedded(self.out.read_text(encoding='utf-8'))
        self.assertEqual(data['counts'], self.data['counts'])

    def test_a_name_cannot_close_the_script(self):
        html = bd.render({'forms': [{'f': '1', 'n': '</script><b>'}]})
        self.assertNotIn('</script><b>', html)
        self.assertEqual(embedded(html)['forms'][0]['n'], '</script><b>')

    def test_nothing_sampling_keeps_the_mark_and_drops_the_context(self):
        tables = bd.Tables()
        by_char, _ = bd.collect([self.log], tables, nothing_every=2)
        c = next(iter(by_char.values()))
        self.assertEqual(len(c.marks), 4)
        self.assertEqual(sum(1 for d in c.details if d['out'] == 'nothing'), 1)   # the 1st of every 2

    def test_no_bootstrap_leaves_figure_two_out(self):
        data = bd.build([self.log], self.out, Path(self.tmp.name) / 'missing.json', self.names, 1)
        self.assertIsNone(data['boot'])


if __name__ == '__main__':
    unittest.main()
