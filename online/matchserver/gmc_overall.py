"""Exact skater overalls. Only goalies use the original stale-overall fit."""
from pathlib import Path
import sys

# The package ships the content helpers beside this file.
sys.path.append(str(Path(__file__).resolve().parents[2] / "tools/content"))
from skater_overall import SKATER_RATINGS, stored_overall


def refresh_skater(p):
    """Use the first rating set served to the game, with the same fallback as served_player.
    Replace the section instead of mutating attributes shared with the league or template."""
    a = p.get("attributesSkater")
    if not isinstance(a, dict) or not isinstance(p.get("bio"), dict):
        return
    prefix = "delta_p_" if any(v for k, v in a.items() if k.startswith("delta_p_")) else "p_"
    value = stored_overall(p["bio"].get("position"), [a.get(prefix + k) for k in SKATER_RATINGS])
    if value is not None and a.get("p_overall") != value:
        p["attributesSkater"] = dict(a, p_overall=value)


GOALIE = ("aggression", "agility", "positioning", "breakaway", "durability", "endurance", "5hole", "gsh", "gsl",
          "passing", "poise", "pokecheck", "puckplayfrequency", "reboundcontrol", "shotrecover", "speed", "ssh", "ssl",
          "vision")
# A stored overall this far from the fit is stale: the fit is off by about 1 on the official template, and the
# official players' own overalls stay as they are.
STALE_BY = 5
MAX_OVERALL = 63  # stored 0-63 (shown + 36)
# A little ridge on the ratings' weights: ratings that move together (a rank-deficient group) still fit.
RIDGE = 1e-3


def _int(v):
    return int(v) if isinstance(v, int) else None


def _rated(p):
    a = p.get("attributesGoalie")
    if not isinstance(a, dict):
        return None
    x = []
    for n in GOALIE:
        v = _int(a.get("g_" + n))
        if v is None:
            return None
        x.append(float(v))
    x.append(1.0)
    pos, overall = _int(p.get("bio", {}).get("position")), _int(a.get("g_overall"))
    if pos is None or overall is None:
        return None
    style = _int(a.get("g_style"))
    return pos, -1 if style is None else style, x, overall


def _solve(rows):
    """Least squares X w = y (normal equations with RIDGE, Gaussian elimination with partial pivoting)."""
    n = len(rows[0][0])
    m = [[0.0] * (n + 1) for _ in range(n)]
    for x, y in rows:
        for i in range(n):
            for j in range(n):
                m[i][j] += x[i] * x[j]
            m[i][n] += x[i] * y
    for i in range(n - 1):
        m[i][i] += RIDGE * len(rows)
    for c in range(n):
        p = c
        for r in range(c + 1, n):
            if abs(m[r][c]) >= abs(m[p][c]):  # the last of equals, as Rust's max_by
                p = r
        if abs(m[p][c]) < 1e-9:
            return None
        m[c], m[p] = m[p], m[c]
        for r in range(n):
            if r != c:
                f = m[r][c] / m[c][c]
                for k in range(c, n + 1):
                    m[r][k] -= f * m[c][k]
    return [m[i][n] / m[i][i] for i in range(n)]


class Fits:
    def __init__(self, players):
        """The fits of players' overalls (those above 0) on their ratings; a group needs 3 players a rating."""
        groups = {}
        for r in filter(None, map(_rated, players)):
            pos, style, x, overall = r
            if overall <= 0:
                continue
            for g in ((pos, style), (pos, None), (None, None)):
                groups.setdefault(g, []).append((x, float(overall)))
        self.fits = {}
        for g, rows in groups.items():
            if len(rows) >= 3 * len(rows[0][0]):
                w = _solve(rows)
                if w is not None:
                    self.fits[g] = w

    def overall(self, p):
        """The overall p's ratings make, None without ratings or a fit."""
        r = _rated(p)
        if r is None:
            return None
        pos, style, x, _ = r
        w = next((self.fits[g] for g in ((pos, style), (pos, None), (None, None))
                  if g in self.fits), None)
        if w is None:
            return None
        return min(max(round(sum(a * b for a, b in zip(w, x))), 0), MAX_OVERALL)

    def fix_stale(self, p, official=None):
        """Gives p the overall his ratings make when his stored one is more than STALE_BY away; whether it did.
        A player with official's ratings (the league's record of him) keeps the official overall's."""
        r, v = _rated(p), self.overall(p)
        if r is None or v is None or abs(v - r[3]) <= STALE_BY:
            return False
        o = _rated(official) if official is not None else None
        if o is not None and o[2] == r[2]:
            return False
        p["attributesGoalie"] = dict(p["attributesGoalie"], g_overall=v)
        return True
