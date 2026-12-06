"""The dashboard's tally of the old engine's shadow pages, kept for old logs.

From 0.24.17 to 0.24.56 the old engine (D2, "engine A") ran in shadow beside the live
ranking: the selection log v3 carried, on each eligible row, its key on A's page and on the
live ranking's memoryless page (`ak`, `bk`, -1 = off) and the row's rank under each (`ar`,
`br`). 0.24.57 retired the engine and tools/shadow/ with it; selection log v4 has none of
these columns, so on a v4 log every pick counts as one the shadow did not cover.

pick_class, shadow_ran and Cell are copied from tools/shadow/shadow_compare.py as it stood at
1d3b19ae (0.24.56), so the dashboard reads the logs of that period as it did.

Standard library only.
"""

import statistics

MENU_VIAS = ('inventory menu', 'favorites menu', 'magic menu', 'menu (just closed)')
SHOWN = 16


def pick_class(d):
    """'key' (a Huginn key or the Huginn wheel), 'reach' (a menu reach-in) or None (nothing, a
    repeat, a vanilla hotkey or the player's own wheel: neither side of the comparison)."""
    if d.get('out') == 'nothing' or d.get('repeat') or d.get('chosen') is None:
        return None
    if d.get('out') in ('key', 'wheel'):
        return 'key'
    if d.get('out') == 'menu' and d.get('via') in MENU_VIAS:
        return 'reach'
    return None


def shadow_ran(d):
    """The run behind the pick's context ran the shadow: some row carries A's page key."""
    ctx = d.get('ctx') or {}
    return any(r.get('ak') is not None for r in ctx.get('rows', []))


class Cell:
    """One line of the table."""

    def __init__(self):
        self.n = self.on_a = self.on_b0 = self.a_only = self.b0_only = self.live = 0
        self.a_better = self.b_better = self.same = 0
        self.ar, self.br = [], []

    def add(self, c):
        # A row the run never ranked carries no key: off both pages.
        on_a = c.get('ak') is not None and c['ak'] >= 0
        on_b0 = c.get('bk') is not None and c['bk'] >= 0
        self.n += 1
        self.on_a += on_a
        self.on_b0 += on_b0
        self.a_only += on_a and not on_b0
        self.b0_only += on_b0 and not on_a
        self.live += bool(c.get('flags', 0) & SHOWN)
        ar, br = c.get('ar'), c.get('br')
        if ar is not None and br is not None:
            self.ar.append(ar)
            self.br.append(br)
            if ar < br:
                self.a_better += 1
            elif br < ar:
                self.b_better += 1
            else:
                self.same += 1

    def as_dict(self):
        return {'n': self.n, 'onA': self.on_a, 'onB0': self.on_b0, 'aOnly': self.a_only, 'b0Only': self.b0_only,
                'live': self.live, 'aBetter': self.a_better, 'bBetter': self.b_better, 'same': self.same,
                'medianAr': statistics.median(self.ar) if self.ar else None,
                'medianBr': statistics.median(self.br) if self.br else None}
