"""Grants for the save generator: items, key items, probes, gear (owned and equipped), Skells and fuel, given
through the game's own grant functions by the XCX_DEV_GRANT hook (runtime/dev_grant.c), plus what a
made save must then hold (st.expect, in the report).

Recipe keys (docs/save-generator.md):
    "items":     ["material:303x5", "26:303x5", "collectible:195", "precious:1x3", "battle:1"]
                 kind or type (26 to 31) : id [x count]
    "key_items": [103]                                   Important Items (type 29); 103 is the Skell License
    "probes":    ["2x5", "3x2"]                          Data Probes (type 28, ITM_BeaconList ids)
    "gear":      ["cross:armor:40", "cross:weapon:18", "Elma:armor:45", "bag:skell-weapon:135"]
                 who (cross, a member's name or pc id: granted and equipped; bag: granted only) : kind : table id
    "skells":    ["license", "formula", 60]              presets (DEF_DlList rows) or names; the last one is Cross's
    "fuel":      "full" or a number                      the gauge of each party member's Skell

What the game data says (2.0.0):
- An item is (type, id). The item box keeps one list per kind in the game data object; an entry's first word packs
  id (bits 0-12), type (13-18) and count (19 and up; 1 for gear). Gear entries are 0x40 bytes with a serial at +8,
  stackable entries 12 bytes.
- Ground armor: type = AMR_PcList's slot column (1 head .. 5 legs). Ground weapons: 5 + WPN_PcList's weapon column
  (6 ranged, 7 melee). Skell armor: 9 + AMR_DlList's slot column. Skell weapons: type 18 (WPN_DlList).
  Materials 26, collectibles 27, data probes 28, important items 29, precious resources 30, battle items 31.
- Equipped gear: seven slot records of 0x34 bytes from +0xC8 of each character entry (0 Cross, then pc_id), holding
  the box item's id, its serial << 6 | type, and its own fields.
"""
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from didyoumean import fail, is_number, number, unknown  # noqa: E402
from gameconst import (  # noqa: E402
    CHAR_BASE, CHAR_SIZE, EQUIP_SLOTS, EQUIP_REC, LICENSE_ITEM, SKELL_PRESETS)

KINDS = {'material': 26, 'collectible': 27, 'probe': 28, 'key': 29, 'important': 29, 'precious': 30, 'battle': 31}
GEAR_KINDS = ('armor', 'weapon', 'skell-armor', 'skell-weapon')
EQUIP_SLOT = {6: 0, 7: 1, 2: 2, 1: 3, 3: 4, 4: 5, 5: 6}   # type -> slot record index (the equipment menu's order)
DEF_FRAME, CHR_LEVEL, CHR_FUEL = '162DC154', '195A67F5', '6A3D06FE'
TABLES = {'armor': 'AMR_PcList', 'weapon': 'WPN_PcList', 'skell-armor': 'AMR_DlList', 'skell-weapon': 'WPN_DlList',
          26: 'ITM_MaterialList', 27: 'ITM_CollectList', 28: 'ITM_BeaconList', 29: 'ITM_PreciousList',
          30: 'ITM_RareRscList', 31: 'ITM_BattleItem'}
FUEL_MAX = 999999936     # the last float below the 1e9 where runtime/dev_grant.c stops
WORDS = 'item', 'equip', 'skell', 'fuel'     # what the lines start with


def _count(s):
    m = re.fullmatch(r'([0-9]{1,10})(?:x([0-9]{1,10}))?', s.strip())
    if not m:
        fail('"%s" is not <id>[x<count>]' % s)
    return int(m.group(1)), int(m.group(2) or 1)


class Grants:
    def __init__(self, tables, members):
        self.t = tables
        self.members = members           # name (lower) -> pc_id
        self._rows = {}
        self.presets = []
        self.lines, self.expect, self.notes = [], {'items': [], 'equip': [], 'skells': 0, 'fuel': None}, []

    def rows(self, table):
        if table not in self._rows:
            self._rows[table] = {r['_id']: r for r in self.t.rows(table)}
        return self._rows[table]

    def _check_id(self, typ, i):
        tn = TABLES[typ]
        if i not in self.rows(tn):
            fail('%s has no row %d' % (tn, i))

    def item(self, typ, i, n=1):
        if typ in TABLES:
            self._check_id(typ, i)      # gear was looked up by gear_type
        if not 0 < n <= 999:
            fail('count %d of item %d:%d: 1 to 999' % (n, typ, i))
        self.lines.append('item %d %d %d' % (typ, i, n))
        self.expect['items'].append({'type': typ, 'id': i, 'count': n})

    def gear_type(self, kind, i):
        if kind not in GEAR_KINDS:
            unknown('gear kind', kind, GEAR_KINDS)
        r = self.rows(TABLES[kind]).get(i)
        if not r:
            fail('%s has no row %d' % (TABLES[kind], i))
        if kind == 'armor':
            return r['CC31335A']
        if kind == 'weapon':
            return 5 + r['4EAEE32C']
        if kind == 'skell-armor':
            return 9 + r['CC31335A']
        return 18

    def who(self, s):
        s = s.strip().lower()
        if s in ('cross', '0'):
            return 0
        if s == 'bag':
            return None
        if is_number(s) and 1 <= int(s) <= 22:
            return int(s)
        if s in self.members:
            return self.members[s]
        unknown('character', s, ['cross', 'bag'] + [n for n in self.members], 'or a pc id')

    def add_items(self, specs):
        for spec in specs:
            kind, _, rest = str(spec).partition(':')
            kind = kind.strip()
            typ = (number('item type (gear goes through --gear)', kind, 26, 31) if is_number(kind)
                   else KINDS.get(kind.lower()))
            if typ is None and rest:
                unknown('item kind', kind, KINDS, 'or a type number')
            if typ is None or not rest:
                fail('item "%s" is not <kind or type>:<id>[x<count>] (kinds %s)' % (
                    spec, ', '.join(KINDS)))
            self.item(typ, *_count(rest))

    def add_gear(self, specs):
        for spec in specs:
            parts = str(spec).split(':')
            if len(parts) != 3:
                fail('gear "%s" is not <who>:<kind>:<id>' % spec)
            who, kind, i = self.who(parts[0]), parts[1].strip().lower(), number('gear id', parts[2], 1, 65535)
            typ = self.gear_type(kind, i)
            self.item(typ, i)
            if who is None:
                continue
            if typ not in EQUIP_SLOT:
                fail('%s is Skell gear: it comes on a Skell preset, or goes to the bag' % spec)
            self.lines.append('equip %d %d %d' % (who, typ, i))
            at = CHAR_BASE + who * CHAR_SIZE + EQUIP_SLOTS + EQUIP_SLOT[typ] * EQUIP_REC
            self.expect['equip'].append({'who': who, 'type': typ, 'id': i, 'offset': at})
            if who and kind == 'weapon':
                self.notes.append('gear %s: a weapon on a member is not checked against the class (the menu would '
                                  'refuse other weapon kinds)' % spec)

    def preset(self, s):
        s = str(s).strip().lower()
        p = SKELL_PRESETS.get(s) if not is_number(s) else int(s)
        if p is None or p not in self.rows('DEF_DlList'):
            unknown('Skell', s, SKELL_PRESETS, 'or a DEF_DlList preset id; savegen.py skells lists them')
        return p

    def add_skells(self, specs):
        for s in specs:
            self.presets.append(self.preset(s))
            self.lines.append('skell %d' % self.presets[-1])
            self.expect['skells'] += 1

    def add_fuel(self, v):
        v = str(v).strip().lower()
        if v == 'full':
            self.lines.append('fuel full')
        else:
            if not re.fullmatch(r'[0-9]{1,10}(\.[0-9]{1,6})?', v):
                fail('fuel %s: full or a number' % v[:40])
            if float(v) > FUEL_MAX:
                fail('fuel %s: at most %d' % (v[:40], FUEL_MAX))
            cap = min((self.skell_max(p) for p in self.presets), default=None)
            if cap is not None and float(v) > cap:
                self.notes.append('fuel %s is over the maximum of a granted frame: %d written' % (v, cap))
                v = str(cap)
            self.lines.append('fuel %s' % v)
        self.expect['fuel'] = v

    def skell_max(self, preset):
        return self.rows('CHR_DlList')[self.rows('DEF_DlList')[preset][DEF_FRAME]][CHR_FUEL]

    def skell_table(self):
        """(preset, frame, frame level, fuel max) of every Skell preset."""
        chr_ = self.rows('CHR_DlList')
        out = []
        for p, r in sorted(self.rows('DEF_DlList').items()):
            f = chr_.get(r[DEF_FRAME])
            if f:
                out.append((p, r[DEF_FRAME], f[CHR_LEVEL], f[CHR_FUEL]))
        return out


def apply(st, tables, members, items=(), key_items=(), probes=(), gear=(), skells=(), fuel=None):
    """Add grant lines and checks to a savegen State (st.grants, st.expect, st.notes)."""
    g = Grants(tables, members)
    g.add_items(items)
    if skells and not any(_count(str(k))[0] == LICENSE_ITEM for k in key_items):
        key_items = list(key_items) + [str(LICENSE_ITEM)]   # the License mission's reward, as a player would hold it
    for k in key_items:
        g.item(29, *_count(str(k)))
    for p in probes:
        g.item(28, *_count(str(p)))
    g.add_gear(gear)
    g.add_skells(skells)
    if fuel not in (None, ''):
        if not skells:
            st.notes.append('fuel without a Skell in the recipe: it fills the base save\'s Skells, if any')
        g.add_fuel(fuel)
    st.grants += g.lines
    st.expect = g.expect
    st.notes += g.notes
