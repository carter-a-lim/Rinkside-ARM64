"""What a GM Connected league's database holds, for tools/e2e/gmc_advance.ps1. The last two change the league.

    py tools/e2e/gmc_league.py state <gmconnected.db>              one JSON line: day, period, members, mail, advance running
    py tools/e2e/gmc_league.py check <gmconnected.db> <dump.json>  the same plus every roster and line to <dump.json>,
                                                                   a digest of all records, and "problems"
    py tools/e2e/gmc_league.py meet <gmconnected.db> <team> <team> the two teams' next game day becomes a game between
                                                                   them, and their opponents of that day meet instead
    py tools/e2e/gmc_league.py relines <gmconnected.db> <team>...  the first two lines' left wings change places

The newest league is read. "problems" is what must never be true, whatever was played:
  - a player on two teams, on a team twice, or whose own record names another team than the roster they are on;
  - a line or goalie slot held by a player who is not on the team, or one player in two slots of the same kind;
  - another number of players on a team than its numPlayers says;
  - outside an advance, a game of the season before the league's day without a result.
"""
import collections
import datetime
import hashlib
import json
import sqlite3
import sys
import urllib.request

LINES = [f"l{n}{p}" for n in (1, 2, 3, 4) for p in ("lw", "c", "rw")] + [f"l{n}{p}" for n in (1, 2, 3) for p in ("ld", "rd")]
GOALIES = ["g1", "g2"]


def docs(db, league, coll):
    return [json.loads(r[0]) for r in db.execute("SELECT doc FROM gmc_docs WHERE league = ? AND coll = ?", (league, coll))]


def state(db):
    row = db.execute("SELECT MAX(id) FROM gmc_leagues").fetchone()
    if row[0] is None:
        return {"league": 0, "day": 0, "advancing": False, "members": [], "mail": []}
    league = row[0]
    day = db.execute("SELECT value FROM gmc_states WHERE league = ? AND type = 0 AND tier = 0", (league,)).fetchone()
    members = [json.loads(r[0]) for r in db.execute("SELECT doc FROM gmc_members WHERE league = ?", (league,))]
    return {
        "league": league,
        "day": day[0] if day else 0,
        "advancing": bool(db.execute("SELECT COUNT(*) FROM gmc_tick_run WHERE league = ?", (league,)).fetchone()[0]),
        "period": period(db, league),
        "members": [{"team": m.get("teamid"), "role": m.get("role")} for m in members],
        "mail": [{"id": m.get("mailBoxItemId"), "type": m.get("mailBoxItemType"), "status": m.get("status"),
                  "data": m.get("metaData")} for m in docs(db, league, "mailBoxItem")],
    }


def period(db, league):
    """The length setting, the current period's first and last day (as "day"), and the games with a result."""
    info, settings = (json.loads(d) for d in db.execute("SELECT info, settings FROM gmc_leagues WHERE id = ?", (league,)).fetchone())
    ends = [day_of(info, f"tick{e}") if f"tick{e}Year" in info else 0 for e in ("Start", "End")]
    results = db.execute("SELECT COUNT(*) FROM gmc_docs WHERE league = ? AND coll = 'gamestats'", (league,)).fetchone()[0]
    return {"length": settings.get("gametimeticklength"), "start": ends[0], "end": ends[1], "results": results}


def day_of(doc, prefix=""):
    """A date of the game (months and days from 0) as a day number."""
    year, month, day = (doc[prefix + k if prefix else k.lower()] for k in ("Year", "Month", "Day"))
    return (datetime.date(year, month + 1, day + 1) - datetime.date(1900, 1, 1)).days


def digest(db, league):
    h = hashlib.sha256()
    for row in db.execute("SELECT coll, key, doc FROM gmc_docs WHERE league = ? ORDER BY coll, key", (league,)):
        h.update("\0".join(row).encode("utf-8", "surrogatepass"))
    for row in db.execute("SELECT type, tier, value FROM gmc_states WHERE league = ? ORDER BY type, tier", (league,)):
        h.update(repr(row).encode())
    return h.hexdigest()


def check(db):
    out = state(db)
    league, problems, teams = out["league"], [], {}
    players = {p["bio"]["playerId"]: p["bio"] for p in docs(db, league, "players")}
    on = collections.defaultdict(list)
    for t in sorted(docs(db, league, "teams"), key=lambda t: t["teamId"]):
        r, team = t["roster"], t["teamId"]
        ids = [i for i in r["playerID"] if i >= 0]
        for i in ids:
            on[i].append(team)
        lines = {s: r[s] for s in LINES + GOALIES if r.get(s, 0) > 0}
        teams[team] = {"players": ids, "dressed": sum(1 for x in r["rosterStatus"] if x), "lines": lines}
        if len(ids) != r["numPlayers"]:
            problems.append(f"team {team}: {len(ids)} players, numPlayers {r['numPlayers']}")
        for slot, i in lines.items():
            if i not in ids:
                problems.append(f"team {team}: {slot} is player {i}, not one of the team's")
        # A club short of a lineup (12 forwards, 6 defensemen, 2 goalies), as in the summer when contracts end, plays some
        # of its players twice.
        fit = collections.Counter("FFFDG"[players[i]["position"]] for i in ids if i in players and not players[i].get("injuryDaysLeft"))
        full = fit["F"] >= 12 and fit["D"] >= 6 and fit["G"] >= 2
        for kind in (LINES, GOALIES):
            for i, n in collections.Counter(lines[s] for s in kind if s in lines).items():
                if n > 1 and full:
                    problems.append(f"team {team}: player {i} is in {n} line slots")
    for i, where in on.items():
        if len(where) > 1:
            problems.append(f"player {i} is on teams {where}")
        elif i not in players:
            problems.append(f"player {i} of team {where[0]} has no record")
        elif players[i]["teamID"] != where[0]:
            problems.append(f"player {i} is on team {where[0]}, but the record says {players[i]['teamID']}")
    if not out["advancing"]:
        results = {g["gameId"]: g for g in docs(db, league, "gamestats")}
        games = [g for g in docs(db, league, "schedule") if g.get("league", 0) == 0 and 0 <= g["month"] < 12]
        wins = collections.Counter()
        for g in games:
            r = results.get(g["gameId"])
            if r and g["round"]:
                wins[g["round"], g["homeTeamId" if r["scorehome"] > r["scoreaway"] else "awayTeamId"]] += 1
        # A playoff series is over at four wins; what is left of its seven games is not played.
        over = lambda g: g["round"] and max(wins[g["round"], g[t]] for t in ("homeTeamId", "awayTeamId")) >= 4
        missing = [g["gameId"] for g in games if day_of(g) < out["day"] and g["gameId"] not in results and not over(g)]
        if missing:
            problems.append(f"{len(missing)} games before day {out['day']} have no result: {missing[:5]}")
        early = [g["gameId"] for g in games if day_of(g) >= out["day"] and g["gameId"] in results]
        if early:
            problems.append(f"{len(early)} games from day {out['day']} on have a result already: {early[:5]}")
        # A club's money: the share of the season's payroll that is spent goes with the season's days (the lowest payroll
        # is above 45 million; after the season only what was paid is left to look at).
        season = [day_of(g) for g in games if not g["round"]]
        last = max((day_of(g) for g in games), default=0)
        if season and min(season) < out["day"] <= last:
            gone = min(1, (out["day"] - min(season)) / (max(season) + 1 - min(season)))
            for m in docs(db, league, "gmdata"):
                total = m["salaryToDate"] + m["salary"]
                if m["teamId"] < 32 and total and abs(m["salaryToDate"] / total - gone) > 0.1:
                    problems.append(f"team {m['teamId']}: {m['salaryToDate'] / total:.0%} of its payroll spent after {gone:.0%} of the season")
                elif m["teamId"] < 32 and m["salaryToDate"] < 45e6 * (gone - 0.05):
                    problems.append(f"team {m['teamId']}: only {m['salaryToDate']} spent after {gone:.0%} of the season")
    # A record that names a team whose roster lacks the player: they play nowhere, but nothing breaks on it.
    unlisted = [i for i, b in players.items() if 0 <= b["teamID"] < 64 and i not in on]
    injured = [i for i, b in players.items() if b.get("injuryDaysLeft", 0) > 0]
    out.update(teams=teams, injured=injured, problems=problems, unlisted=unlisted, digest=digest(db, league))
    return out


def meet(db, a, b):
    """The schedule is made by the game, so two given teams may not meet for months. Every team keeps its game days."""
    now = state(db)
    league, today, days = now["league"], now["day"], collections.defaultdict(dict)
    for g in docs(db, league, "schedule"):
        if g.get("league", 0) == 0:  # a played one keeps status 0 in some seasons: the date decides
            date = datetime.date(g["year"], g["month"] + 1, g["day"] + 1)  # the game counts both from 0
            if (date - datetime.date(1900, 1, 1)).days >= today:
                for side in ("homeTeamId", "awayTeamId"):
                    days[date][g[side]] = g
    date = min(d for d, teams in days.items() if a in teams and b in teams)
    g, other = days[date][a], days[date][b]
    if g is not other:
        opponent = "awayTeamId" if g["homeTeamId"] == a else "homeTeamId"
        side = "homeTeamId" if other["homeTeamId"] == b else "awayTeamId"
        g[opponent], other[side] = b, g[opponent]
        ask = as_player1(league)
        for doc in (g, other):
            ask("schedule/update/game", doc)
    # How far down each GM's list of games it is: the hub shows them from the league's day on.
    row = {str(t): sum(1 for d, teams in days.items() if d < date and t in teams) for t in (a, b)}
    return {"game": g["gameId"], "date": date.isoformat(), "row": row}


def relines(db, teams):
    """The first two lines' left wings of each team change places."""
    league = state(db)["league"]
    ask = as_player1(league)
    for team in teams:
        r = ask("team/roster", {"listTeamId": [team]})["rosters"][0]
        r["l1lw"], r["l2lw"] = r["l2lw"], r["l1lw"]
        r.pop("teamId", None)
        ask("team/roster/update", {"teamIds": [team], "rosters": [r]})
        now = ask("team/roster", {"listTeamId": [team]})["rosters"][0]
        print(f"team {team}: l1lw is now {now['l1lw']}, l2lw {now['l2lw']}" + ("" if now["l1lw"] == r["l1lw"] else " (NOT STORED)"))


def as_player1(league):
    """The league service as online_test.ps1's commissioner asks it. Not the database: the service keeps records in memory."""
    api = "http://127.0.0.1:8470/api"
    token = post(f"{api}/login", {"username": "Player1", "password": "online-test"})["token"]
    ticket = post(f"{api}/game-ticket", {}, {"Authorization": f"Bearer {token}"})["ticket"]
    return lambda path, body: post(f"http://127.0.0.1:80/nhl16_hm/2016/protected/competition/{league}/{path}", body,
                                   {"X-RinkSide-Ticket": ticket, "X-RinkSide-Gmc": "32"})


def post(url, body, headers={}):
    r = urllib.request.Request(url, json.dumps(body).encode(), {"Content-Type": "application/json", **headers})
    return json.loads(urllib.request.urlopen(r, timeout=10).read() or b"{}")


def main():
    db = sqlite3.connect(f"file:{sys.argv[2]}?mode=ro", uri=True, timeout=10)
    db.execute("BEGIN")  # one moment of the league, while the server writes it
    if sys.argv[1] == "state":
        print(json.dumps(state(db)))
        return
    if sys.argv[1] == "meet":
        print(json.dumps(meet(db, int(sys.argv[3]), int(sys.argv[4]))))
        return
    if sys.argv[1] == "save":  # a copy to go on from later (gmc_advance.ps1 -FromDb)
        db.rollback()
        with sqlite3.connect(sys.argv[3]) as copy:
            db.backup(copy)
        copy.close()
        return
    if sys.argv[1] == "relines":
        relines(db, [int(t) for t in sys.argv[3:]])
        return
    out = check(db)
    with open(sys.argv[3], "w", encoding="utf-8") as f:
        json.dump(out, f, indent=1)
    # Two managed teams and the summary for the rig; the rest is in the dump.
    out["teams"] = {k: v for k, v in out["teams"].items() if k in [m["team"] for m in out["members"]]}
    print(json.dumps(out))


main()
