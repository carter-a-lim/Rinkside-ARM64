"""Check a Live Start made with Career > Be a GM > New on a disposable profile.

Failure cases: a standard preseason save, wrong year/day or phase, missing, duplicated
or future results, incorrect OT splits, statistics on the wrong league keys, a missing
club or player, mismatched rights, duplicate roster assignments, and broken lines.
Run against the actual Dynasty file after saving and again after reloading and saving.
The JSON report is the repeatable artifact. No profile files are changed.
"""
import argparse
import collections
import datetime
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'content'))
import gmc_template


def check(save, meta, today, advanced=None):
    db = gmc_template.load_save(save, meta)
    state = {(r['tier'], r['type']): r['value'] for r in db['leaguestates']}
    day = datetime.date(1900, 1, 1) + datetime.timedelta(days=state[0, 0])
    assert day == today.replace(year=today.year - 11), (day, today)
    assert state[0, 1] == 0 and state[0, 2] == 2 and state[0, 20] == state[1, 20] == 32
    # The guest stores its 950 x 56 byte event log outside the compressed
    # league database. A stale head replays months of work on the next advance.
    raw = save.read_bytes()
    log = len(raw) - 367068
    events = [struct.unpack_from('>ihBBii', raw, log + i*56) for i in range(950)]
    pending = [date for key, _, kind, status, date, _ in events
               if key >= 0 and status == 2 and kind == 3]
    assert pending and min(pending) == int(day.strftime('%Y%m%d')), 'stale daily GM events'
    scores = {g['index']: g for g in db['leaguegamestats']}
    assert len(scores) == len(db['leaguegamestats'])
    counts = collections.Counter()
    results = collections.Counter()
    finals = collections.Counter()
    preseason = 0
    for game in db['leaguescheduletable']:
        date = datetime.date(state[0, 13] + (game['month'] < 7), game['month'] + 1, game['day'] + 1)
        score = scores.pop(game['index'], None)
        assert (date >= day or score) and (date <= day or not score), (date, game, score)
        if game['round'] == 6:
            assert score and game['league'] == 0 and date <= day
            preseason += 1
            continue
        assert game['round'] == 0
        if score:
            finals[game['league']] += 1
            assert score['scorehome'] != score['scoreaway']
        for side, other in [('home', 'away'), ('away', 'home')]:
            club = game[side]
            counts[club] += 1
            if score:
                outcome = 'so' if score['shootout'] else 'ot' if score['otgame'] else ''
                outcome += 'w' if score['score'+side] > score['score'+other] else 'l'
                results[club, outcome] += 1
                for stat, key, who in [('gf', 'score', side), ('ga', 'score', other),
                                       ('shotsagainst', 'shots', other), ('ppt', 'ppchances', side),
                                       ('tsh', 'ppchances', other), ('ppgf', 'ppgoals', side),
                                       ('ppga', 'ppgoals', other), ('shgf', 'shgoals', side),
                                       ('shga', 'shgoals', other)]:
                    value = score[key + who]
                    if key == 'score' and score['shootout']:
                        value = min(score['scorehome'], score['scoreaway'])
                    results[club, stat] += value
                assert score['shots'+side] > 0
    assert preseason and not scores and len(counts) == 64
    assert all(counts[i] == (84 if i < 32 else 72) for i in range(64))
    teams = db['leagueteamseasonstats']
    assert len(teams) == 64 and len({t['team_id'] for t in teams}) == 64
    for team in teams:
        for field in ['w', 'l', 'otw', 'otl', 'sow', 'sol', 'gf', 'ga', 'ppt', 'tsh', 'ppgf', 'ppga',
                      'shgf', 'shga', 'shotsagainst']:
            assert team['reg_'+field] == results[team['team_id'], field], team
    players = {p['index']: p for p in db['leagueplayerbiotable']}
    active = collections.Counter()
    assignments = set()
    dressed = collections.Counter()
    for row in db['leaguerostertable']:
        team = row['team']
        if team >= 64:
            continue
        p = players[row['playerindex']]
        assert p['team'] == team and p['index'] not in assignments, p['lastname']
        assert row['key'] // 40 == team
        active[team] += 1
        assignments.add(p['index'])
        if row['rosterstatus'] == 1:
            dressed[team, p['position'] == 4] += 1
        if team < 32:
            assert p['proteam'] == team and p['contractstatus'] == 0
    assert all(dressed[i, True] == 2 and dressed[i, False] == 18 for i in range(64)), dressed
    assert all(20 <= active[t] <= (23 if t < 32 else 40) for t in range(64))
    stats = db['leagueplayerseasonstats']
    assert len({p['key'] for p in stats}) == len(stats)
    assert all(players[r['index']]['position'] == 4 if r['type'] else
               players[r['index']]['position'] != 4 for r in stats)
    assert all(r['f18'] == r['f06'] + r['f07'] for r in stats if r['type'] == 0)
    assert all(r['key'] == r['index'] * 150 + r['league'] for r in stats)
    lines = collections.Counter((p['league'], p['type']) for p in stats)
    goals = {}
    for league in range(2):
        if finals[league]:
            assert lines[league, 0] and lines[league, 1]
        # Compare league totals because a traded player keeps one season line.
        scored = sum(t['reg_gf'] for t in teams if t['league'] == league)
        credited = sum(p['f06'] for p in stats if p['league'] == league)
        assert scored == credited, ('player goals disagree with game results', league, scored, credited)
        goals[league] = scored
    result = dict(date=str(day), team=state[0, 4], preseason=preseason, finals=dict(finals), goals=goals,
                  players=len(assignments), stat_lines=len(stats), next_event=min(pending), save=save.name)
    if advanced:
        later = gmc_template.load_save(advanced, meta)
        updated = {(r['tier'], r['type']): r['value'] for r in later['leaguestates']}
        assert updated[0, 0] > state[0, 0] and updated[0, 4] == state[0, 4]
        assert updated[0, 96] == 0 and later['leaguegmlogic'], 'GM initialization skipped'
        played = {r['index']: r for r in later['leaguegamestats']}
        for r in db['leaguegamestats']:
            assert played.pop(r['index']) == r, ('imported result changed', r)
        assert played, 'advance through at least one scheduled game'
        for r in later['leaguescheduletable']:
            if r['index'] in played:
                date = datetime.date(state[0, 13] + (r['month'] < 7), r['month'] + 1, r['day'] + 1)
                assert date >= day, r
        result.update(days_advanced=updated[0, 0] - state[0, 0], new_results=len(played))
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('save', type=Path)
    parser.add_argument('--meta', type=Path, default=Path('out/game/_mods/db/nhlng-meta.xml'))
    parser.add_argument('--date', type=datetime.date.fromisoformat, default=datetime.date.today())
    parser.add_argument('--advanced', type=Path, help='A second save after simulating several days')
    parser.add_argument('--report', type=Path, required=True)
    args = parser.parse_args()
    result = json.dumps(check(args.save, args.meta, args.date, args.advanced), indent=2)
    args.report.write_text(result + '\n')
    print(result)
