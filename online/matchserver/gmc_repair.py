"""Two repairs of a league's player records (the Rust server's gmconnected/repair.rs): on a template as it loads
(`template`), and once on each league (`league`).

- Player id 0: the game takes a line slot that holds 0 as an empty one, even on player 0's own team, so player 0
  (Leo Carlsson in the official template) could never be dressed. He gets the next free id.
- An unsigned player on a league team: a custom roster can put a player the official league holds as an unsigned
  prospect (contStatus 1, no contract years) on an NHL or AHL team; the game leaves him off the team, so he went
  missing from the league (and a team holding one fails the roster check). He is signed for 3 seasons, as a
  drafted prospect is.
- A signed player paid under the league minimum (contStatus 0; 19 in the official template, 6 of them AHL-only
  players with no years and salary 0): on an NHL roster, or once the league calls him up, the game refuses every
  game of that team ("Your team has problems with its roster", problem 4) while Roster Moves shows nothing wrong. He
  is paid the minimum; one with no years gets a one-year two-way deal.
- An NHL team over the salary cap (New Jersey and Anaheim in the official template, by the game's count): the game
  refuses its games outside the regular season (problem 1), again while Roster Moves shows nothing wrong. Its counted
  salaries are lowered 1% at a time, not under the league minimum, until it has room for a call-up at the minimum. A
  league gets this as its own repair ('cap'), after 'players'.
- A player on an NHL team that the team's roster list leaves out (the game's first advance posts lists without some of a
  custom roster's players and never moves them): Trade Players listed him under another player's record, so skaters
  showed in the Goalies tab. He goes to the team's AHL affiliate ('unlisted', which gmconnected's roster update also
  runs on every roster the game posts); his rights stay the NHL team's.
- A veteran flagged as a rookie (rookie 1; 60 NHL players 26 and over in the official template): Stats Central's
  Rookie Skaters lists whoever has the flag. A player 26 by September 15 of the first season is no rookie (the Calder
  Trophy's age rule), and loses the flag ('rookies').
- A custom roster's player without a team was stored with contract status 0, which no free agent list shows and the game
  gives no team can sign: unsigned (-1), and in the free agent pool ('unsigned').
"""
import logging

log = logging.getLogger("gmconnected")

LEAGUE_TEAMS = 64
SIGNED_YEARS = 3  # an entry-level contract
MIN_CONTRACT_UNITS = 575_000 // 5000  # the league minimum, in contract units (gmconnected.MIN_CONTRACT_UNITS)
BY_PLAYER = ("rookies", "freeagent", "rfa", "contractoffers", "playerstats")
# The game's payroll (sub_82B5F038), in dollars: its NHL players' salaries, the part over BURIED of each one-way
# contract on its AHL affiliate, and PAYROLL_EXTRA; held to CAP (+$4,000) by sub_82B5F0E0.
CAP = 71_400_000
BURIED = 950_000
PAYROLL_EXTRA = 250_000
MONEY_UNIT = 5000
FIRST_SEASON = 115  # the first season's year on the game's calendar (gmconnected.SEASON_YEAR - GAME_YEAR_BASE)
ROOKIE_AGE = 26  # the age, on September 15 of the first season, from which a player is no rookie


def unrookie(b):
    """Clears bio `b`'s rookie flag when he is ROOKIE_AGE by September 15 of the first season. Whether it changed."""
    year = b.get("birthYear")
    if not isinstance(year, int) or b.get("rookie") != 1:
        return False
    if year >= 1900:
        year -= 1900
    age = FIRST_SEASON - year - ((b.get("birthMonth", 1), b.get("birthDay", 1)) > (9, 15))
    if age < ROOKIE_AGE:
        return False
    b["rookie"] = 0
    return True


def sign(b):
    """Fixes `b`'s (a bio's) contract in place when it is on a league team: a prospect without one (contStatus 1, no
    years) is signed for SIGNED_YEARS at the league minimum at least; a signed player (contStatus 0) paid under the league minimum gets the minimum,
    and one year, two-way, when he has no years. Whether it changed. Other statuses are the game's own (2-4:
    restricted free agents; 1 with years)."""
    if not 0 <= b.get("teamID", -1) < LEAGUE_TEAMS:
        return False
    years = b.get("contCurrLen", 0)
    if b.get("contStatus") == 1 and years < 1:
        b.update(contStatus=0, contCurrLen=SIGNED_YEARS, contMultiYear=1,
                 contCurrVal=max(b.get("contCurrVal", 0), MIN_CONTRACT_UNITS))
        return True
    if b.get("contStatus") != 0 or b.get("contCurrVal", 0) >= MIN_CONTRACT_UNITS:
        return False
    b["contCurrVal"] = MIN_CONTRACT_UNITS
    if years < 1:
        b.update(contCurrLen=1, contCurr2Way=1)
    return True


def cap_hit(b, val, team, aff):
    """What the game counts of `b` (a bio) paid `val` units on the payroll of NHL team `team`, `aff` its affiliate."""
    if b.get("contStatus") != 0:
        return 0
    t = b.get("teamID", -1)
    if t == team:
        return val * MONEY_UNIT
    if t == aff and aff >= 0 and not b.get("contCurr2Way", 0):
        return max(0, val * MONEY_UNIT - BURIED)
    return 0


def under_cap(bios, teams):
    """The new salaries ({index into bios: units}) that bring each NHL team of `teams` over the cap under it, with
    room for a call-up at the minimum."""
    vals = [b.get("contCurrVal", 0) for b in bios]
    for t in teams:
        if t.get("league") != 0:
            continue
        team, aff = t.get("teamId", -1), t.get("ahlAffiliate", -1)

        def payroll():
            return PAYROLL_EXTRA + sum(cap_hit(b, v, team, aff) for b, v in zip(bios, vals))
        if payroll() <= CAP:
            continue
        while payroll() > CAP - MIN_CONTRACT_UNITS * MONEY_UNIT:
            lowered = False
            for i, b in enumerate(bios):
                new = max(vals[i] * 99 // 100, MIN_CONTRACT_UNITS)
                if new != vals[i] and cap_hit(b, vals[i], team, aff) > 0:
                    vals[i] = new
                    lowered = True
            if not lowered:
                break
    return {i: v for i, (b, v) in enumerate(zip(bios, vals)) if v != b.get("contCurrVal", 0)}


def renumber_roster(roster, old, new):
    """A team roster with player `old` as `new`, in place: its player list and (when he is on it) its slots."""
    ids = roster.get("playerID")
    if not isinstance(ids, list) or old not in ids:
        return False
    roster["playerID"] = [new if i == old else i for i in ids]
    for k, v in roster.items():
        # every other field is a slot; on another team a slot holding 0 is an empty one, not him
        if k not in ("teamId", "numPlayers") and not isinstance(v, list) and v == old:
            roster[k] = new
    return True


def pick_owner(pick, stored=None):
    """An unmade 32-team pick with a farm owner. The 30-team template conversion
    shifted Seattle and Vegas like AHL keys. A stale post must not undo a later trade."""
    owner = pick.get("owner")
    selected = pick.get("playerIndex")
    if not isinstance(owner, int) or owner < 32 or (isinstance(selected, int) and selected >= 0):
        return None
    current = stored.get("owner") if stored else None
    if isinstance(current, int) and 0 <= current < 32:
        return current
    if owner in (32, 33):
        return owner - 2
    original = pick.get("origTeamId")
    return original if isinstance(original, int) and 0 <= original < 32 else None


def template(tpl):
    """The template repairs, in place: player 0's new id (None without a player 0)."""
    if tpl.get("nhlTeams") == 32:
        for pick in tpl.get("draftpicks", []):
            if (owner := pick_owner(pick)) is not None:
                pick["owner"] = owner
    players = tpl.get("players", [])
    for p in players:
        sign(p["bio"])
        unrookie(p["bio"])
    for i, v in under_cap([p["bio"] for p in players], tpl.get("teams", [])).items():
        players[i]["bio"]["contCurrVal"] = v
    if not any(p["bio"].get("playerId") == 0 for p in players):
        return None
    new = max(p["bio"].get("playerId", -1) for p in players) + 1
    for p in players:
        if p["bio"].get("playerId") == 0:
            p["bio"]["playerId"] = new
    for t in tpl.get("teams", []):
        if "roster" in t:
            renumber_roster(t["roster"], 0, new)
    for coll in BY_PLAYER:
        for d in tpl.get(coll, []):
            if d.get("playerId") == 0:
                d["playerId"] = new
    return new


def league(server, db, league_id, expanded):
    """The repairs on a league, each once; not while an advance is unfinished (its snapshot would bring the old
    records back)."""
    if db.execute("SELECT 1 FROM gmc_tick_info WHERE league = ?", (league_id,)).fetchone():
        return
    if expanded and not done(db, league_id, "pickowners"):
        fixed = [dict(p, owner=owner) for p in server.docs(db, league_id, "draftPick")
                 if (owner := pick_owner(p)) is not None]
        server.put(db, league_id, "draftPick", fixed)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'pickowners')", (league_id,))
    fix_players(server, db, league_id)
    # before 'cap': a player sent down counts on the payroll as an AHL player
    if not done(db, league_id, "unlisted"):
        n = len(send_down_unlisted(server, db, league_id, server.docs(db, league_id, "teams")))
        if n:
            log.info("gmc: league %d: %d players off their NHL roster sent to the AHL", league_id, n)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'unlisted')", (league_id,))
    fix_cap(server, db, league_id)
    fix_rookies(server, db, league_id)
    fix_unsigned(server, db, league_id)
    fix_join_mails(server, db, league_id)


def send_down_unlisted(server, db, league_id, teams):
    """Moves each player whose teamID is one of `teams`' NHL teams but who is not on that team's roster list to its AHL
    affiliate. A team with an empty list, or without an affiliate, is left alone. Who moved: (player, AHL team,
    jersey)."""
    listed = {}
    for t in teams:
        aff = t.get("ahlAffiliate", -1)
        ids = {i for i in (t.get("roster") or {}).get("playerID") or [] if isinstance(i, int) and i >= 0}
        if t.get("league") == 0 and 0 <= aff < LEAGUE_TEAMS and ids:
            listed[t["teamId"]] = (ids, aff)
    moved, who = [], []
    for p in server.docs(db, league_id, "players"):
        b = p["bio"]
        if b.get("teamID") in listed and b.get("playerId") not in listed[b["teamID"]][0]:
            farm = listed[b["teamID"]][1]
            who.append((b.get("playerId", -1), farm, b.get("jersey", 0)))
            moved.append(dict(p, bio=dict(b, teamID=farm)))
    server.put(db, league_id, "players", moved)
    return who


def done(db, league_id, name):
    return db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = ?", (league_id, name)).fetchone()


def fix_cap(server, db, league_id):
    if done(db, league_id, "cap"):
        return
    players = server.docs(db, league_id, "players")
    lowered = under_cap([p["bio"] for p in players], server.docs(db, league_id, "teams"))
    if lowered:
        server.put(db, league_id, "players",
                   [dict(players[i], bio=dict(players[i]["bio"], contCurrVal=v)) for i, v in lowered.items()])
        log.info("gmc: league %d: %d salaries lowered under the cap", league_id, len(lowered))
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'cap')", (league_id,))


def fix_rookies(server, db, league_id):
    if done(db, league_id, "rookies"):
        return
    cleared = []
    for p in server.docs(db, league_id, "players"):
        b = dict(p["bio"])
        if unrookie(b):
            cleared.append(dict(p, bio=b))
    if cleared:
        server.put(db, league_id, "players", cleared)
        log.info("gmc: league %d: %d veterans are no longer rookies", league_id, len(cleared))
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'rookies')", (league_id,))


def fix_unsigned(server, db, league_id):
    if done(db, league_id, "unsigned"):
        return
    bare = {"teamID": -1, "proTeamID": -1, "contStatus": 0, "contCurrVal": 0, "contCurrLen": 0}
    freed = [dict(p, bio=dict(p["bio"], contStatus=-1)) for p in server.docs(db, league_id, "players")
             if all(p["bio"].get(k) == v for k, v in bare.items()) and not p["bio"].get("isDraftable")]
    if freed:
        log.info("gmc: league %d: %d players without a team or contract made free agents", league_id, len(freed))
        server.add_free_agents(db, league_id, freed)
        server.put(db, league_id, "players", freed)
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'unsigned')", (league_id,))


def fix_injuries(server, db, league_id, today):
    """A league that has not advanced since injuries heal by date (heal_injuries, server of 2026-12-12) still has
    players out past their end date. `today` is the league's day."""
    if done(db, league_id, "injuries"):
        return
    server.heal_injuries(db, league_id, today)
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'injuries')", (league_id,))


def fix_join_mails(server, db, league_id):
    """A join request from before 0.32.9 is a pending member without a mail, which the commissioner never saw."""
    if done(db, league_id, "join_mails"):
        return
    mailed = {d.get("senderId") for d in server.docs(db, league_id, "mailBoxItem") if d.get("mailBoxItemType") == "join"}
    for m in server.members(db, league_id):
        if m.get("role") == "pending" and m.get("personaid") not in mailed:
            server.join_mail(db, league_id, m["personaid"], m.get("teamid", -1))
            log.info("gmc: league %d: %d's join request mailed to the commissioner", league_id, m["personaid"])
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'join_mails')", (league_id,))


def fix_players(server, db, league_id):
    if done(db, league_id, "players"):
        return
    players = server.docs(db, league_id, "players")
    top = max((p["bio"].get("playerId", -1) for p in players), default=-1)
    zero = None
    signed = []
    for p in players:
        b = dict(p["bio"])
        if b.get("playerId") == 0:
            zero = p
        elif sign(b):
            signed.append(dict(p, bio=b))
    server.put(db, league_id, "players", signed)
    if zero is not None:
        new = top + 1
        b = dict(zero["bio"], playerId=new)
        sign(b)
        drop(server, db, league_id, "players", ["0"])
        server.put(db, league_id, "players", [dict(zero, bio=b)])
        teams = []
        for t in server.docs(db, league_id, "teams"):
            r = dict(t.get("roster") or {})
            if renumber_roster(r, 0, new):
                teams.append(dict(t, roster=r))
        server.put(db, league_id, "teams", teams)
        for coll in BY_PLAYER:
            moved = {k: dict(d, playerId=new) for k, d in server.doc_map(db, league_id, coll).items()
                     if d.get("playerId") == 0}
            if moved:
                drop(server, db, league_id, coll, list(moved))
                server.put(db, league_id, coll, list(moved.values()))
        log.info("gmc: league %d: player 0 is now player %d", league_id, new)
    if signed:
        log.info("gmc: league %d: %d contracts on league teams fixed", league_id, len(signed))
    db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'players')", (league_id,))


def drop(server, db, league_id, coll, keys):
    server.store.cache.pop((league_id, coll), None)
    db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?",
                   [(league_id, coll, k) for k in keys])
