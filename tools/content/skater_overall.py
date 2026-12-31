"""The skater tables in shared/gameplay/skater_overall.cpp and worth2.brk, for roster tools and servers."""
from pathlib import Path

SKATER_RATINGS = ("acceleration aggression agility balance bodychecking defawareness deking discipline durability "
                  "endurance faceoffs fightingskill handeye offawareness passing poise puckcontrol shotblocking "
                  "slapaccuracy slapshotpower speed stickchecking strength wristaccuracy wristshotpower").split()

# Six rows per position. Each row has the range, category share and then
# (one-based slot, weight) pairs. Each category has 100 total attribute weight.
def _tables():
    rows = []
    for line in Path(__file__).with_name("skater-overall.csv").read_text().splitlines():
        low, high, share, *terms = map(int, line.split(","))
        pairs = tuple(zip(terms[::2], terms[1::2]))
        if len(terms) % 2 or sum(w for _, w in pairs) != 100:
            raise ValueError("Invalid skater category")
        rows.append((low, high, share, pairs))
    if len(rows) != 12:
        raise ValueError("Expected two six-part skater tables")
    return rows[:6], rows[6:]


FORWARD, DEFENSE = _tables()


def stored_overall(position, ratings):
    """Six-bit ratings in game order in and six-bit overall out. Missing data uses the caller's fallback."""
    if (type(position) is not int or position not in (0, 1, 2, 3) or len(ratings) != 25
            or any(type(v) is not int or not 0 <= v <= 63 for v in ratings)):
        return None
    total = 0
    for i, (low, high, share, terms) in enumerate(DEFENSE if position == 3 else FORWARD):
        value = sum((ratings[slot - 1] + 36) * weight for slot, weight in terms)
        score = max(0, (value - low * 100) * 10 // (high - low))
        if i not in (1, 3) or value <= high * 100:
            score = min(999, score)
        total += share * score
    return min(99, max(36, total // 1000)) - 36
