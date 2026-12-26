"""A league's advance (the Rust server's gmconnected/advance.rs; docs 1.8). The commissioner's game plays the period and
writes its results here, so an advance is only whole once that game says tickprocessing/end. `start` keeps a copy of
the league; when the game goes away before the end, the copy comes back (`undo`), and what the other GMs saved since is
done again.

The service once also moved the period here, at start and again at end: on top of the game's own move (update:
tickStart = the day after, its new date; and its date, state 0), every advance after the first skipped a period's games.
"""
import json
import logging
import time

import gmc_mailbox
import gmconnected  # a circle: only used inside the functions
from gmc_mailbox import as_id

log = logging.getLogger("gmconnected")

SILENT_SECONDS = 30 * 60  # the game writes all through an advance: one silent this long has crashed, or its PC sleeps
SEEN_EVERY = 30           # the running advance is marked as heard from this often at most
LOG_RECORDS = 1000        # a league's news, transactions and tweets kept (the game's own lists hold fewer)
TICK_TABLES = ("docs", "states", "info", "run", "writes")
LOG_COLLS = ("newsItems", "leaguetransaction", "tweets")


def running(db, league):
    """The running advance: (persona, session, seen, dead), None without one. Who started it, from which game (its
    ticket, hashed), when last heard from; dead: undone while that game was silent, it writes no more of it."""
    row = db.execute("SELECT persona, session, seen, dead, (SELECT at FROM gmc_tick_info i WHERE i.league = r.league) "
                     "FROM gmc_tick_run r WHERE league = ?", (league,)).fetchone()
    if row is None:
        return None
    persona, session, seen, dead, copied = row
    # An older server in between ends an advance, or starts the next, without this row: it is about neither.
    if copied is not None if dead else copied is None or copied > seen:
        log.warning("gmc: league %d: an advance by %d an older server went on from is forgotten", league, persona)
        for t in ("run", "writes"):
            db.execute(f"DELETE FROM gmc_tick_{t} WHERE league = ?", (league,))
        return None
    return persona, session, seen, dead


def clear(db, league):
    for t in TICK_TABLES:
        db.execute(f"DELETE FROM gmc_tick_{t} WHERE league = ?", (league,))


def conflict(message):
    return 409, {"error": message}


def league_request(server, db, league, rest, q, b, me, session):
    """A league request, with the advance's part around it."""
    server.store.who = me
    now = time.time()
    writes = gmconnected.writes(rest, b)
    other = None  # another member's save during the advance, to do again if it is undone
    run = running(db, league)
    if run is not None:
        persona, started_from, seen, dead = run
        same = persona == me and (not session or not started_from or session == started_from)
        if dead:
            if same and writes and rest not in ("tickprocessing/start", "tickprocessing/restore"):
                log.warning("gmc: league %d %s from %d refused: its advance was undone", league, rest, me)
                return conflict("the advance was undone")
            if persona == me and not same:
                db.execute("DELETE FROM gmc_tick_run WHERE league = ?", (league,))
        elif persona == me and not same:
            undo(server, db, league, "its game was closed")
        elif same:
            if now - seen > SEEN_EVERY:
                db.execute("UPDATE gmc_tick_run SET seen = ? WHERE league = ?", (now, league))
        elif now - seen > SILENT_SECONDS:
            undo(server, db, league, "its game went silent")
            db.execute("INSERT OR REPLACE INTO gmc_tick_run VALUES (?, ?, ?, ?, 1)", (league, persona, started_from, seen))
        elif writes and not rest.startswith(("member/", "voting/", "tickprocessing/")):
            mail = server.store.note_id(db, league, "mail", server.mail_top(db, league))
            other = (json.dumps(q, ensure_ascii=False), json.dumps(b, ensure_ascii=False), mail)
    if rest.startswith("tickprocessing/") and server.is_commish(db, league, me):
        return tick_route(server, db, league, rest[len("tickprocessing/"):], me, session)
    answer = server.league_route(db, league, rest, q, b, me)
    if other is not None and answer[0] < 300:
        db.execute("INSERT INTO gmc_tick_writes (league, persona, rest, query, body, mail) VALUES (?, ?, ?, ?, ?, ?)",
                   (league, me, rest, *other))
    return answer


def back_in_menus(server, me):
    """The game lists the leagues only from its menus: an advance it had running is over, without its end."""
    with server.store.lock:
        left = server.store.db.execute("SELECT league FROM gmc_tick_run WHERE persona = ?", (me,)).fetchall()
    for league, in left:
        with server.store.tx() as db:
            run = running(db, league)
            if run is None or run[0] != me:
                continue
            if run[3]:
                db.execute("DELETE FROM gmc_tick_run WHERE league = ?", (league,))
            else:
                undo(server, db, league, "its game left it")


def tick_route(server, db, league, step, me, session):
    """tickprocessing/<step>, from a commissioner."""
    run = running(db, league)
    live = run is not None and not run[3]
    if step == "start":
        if live and run[0] != me:  # one silent for SILENT_SECONDS was undone before this
            log.info("gmc: league %d advance from %d refused: %d is advancing it", league, me, run[0])
            return conflict("an advance is running")
        if live:
            undo(server, db, league, "a new one starts")
        elif run is None and server.store.has_copy(db, league):
            # A copy an older server made does not say what came after it: days of play may have.
            log.warning("gmc: league %d: the copy of an old unfinished advance dropped", league)
        clear(db, league)
        row = db.execute("SELECT info FROM gmc_leagues WHERE id = ?", (league,)).fetchone()
        if row is None:
            return 404, {"error": "no such league"}
        for t in ("docs", "states"):
            db.execute(f"INSERT INTO gmc_tick_{t} SELECT * FROM gmc_{t} WHERE league = ?", (league,))
        now = time.time()
        db.execute("INSERT INTO gmc_tick_info VALUES (?, ?, ?)", (league, row[0], now))
        db.execute("INSERT INTO gmc_tick_run VALUES (?, ?, ?, ?, 0)", (league, me, session, now))
        db.execute("UPDATE gmc_leagues SET advanced = ? WHERE id = ?", (now, league))  # drop_unused
        log.info("gmc: league %d advance by %d from day %s", league, me, day(server, db, league))
    elif step in ("end", "restore") and live and run[0] != me:
        # another commissioner's game, whose own start was refused, says its advance failed: not the running one's
        log.info("gmc: league %d %s from %d ignored: %d is advancing it", league, step, me, run[0])
        return conflict("an advance is running") if step == "end" else (200, {})
    elif step == "end":
        today = day(server, db, league)
        if isinstance(today, int):
            server.heal_injuries(db, league, today)
        server.finish_draft(db, league)
        clear(db, league)
        for coll in LOG_COLLS:
            server.delete_keys(db, league, coll, server.log_keys(db, league, coll)[:-LOG_RECORDS])
        log.info("gmc: league %d advance by %d done (day %s)", league, me, day(server, db, league))
    elif step == "restore":
        if server.store.has_copy(db, league):
            undo(server, db, league, "its game says it failed")
        else:
            log.info("gmc: league %d restore from %d: no advance to undo", league, me)
        clear(db, league)
    return 200, {}


def undo(server, db, league, why):
    """The league as it was when the advance started, then the other GMs' saves since, in their order."""
    row = db.execute("SELECT info FROM gmc_tick_info WHERE league = ?", (league,)).fetchone()
    if row is None:
        return clear(db, league)
    for t in ("docs", "states"):
        db.execute(f"DELETE FROM gmc_{t} WHERE league = ?", (league,))
        db.execute(f"INSERT INTO gmc_{t} SELECT * FROM gmc_tick_{t} WHERE league = ?", (league,))
    db.execute("UPDATE gmc_leagues SET info = ? WHERE id = ?", (row[0], league))
    saves = db.execute("SELECT persona, rest, query, body, mail FROM gmc_tick_writes WHERE league = ? ORDER BY id",
                       (league,)).fetchall()
    clear(db, league)
    server.store.forget_league(league)
    server.store.forget_added(league)  # the players it added are gone: the same request adds them again
    server.recount(db, league, json.loads(row[0]))
    me, lost = server.store.who, 0
    for persona, rest, q, b, mail in saves:
        # A mail he sent gets the id it had: his next save may name it.
        last = server.store.note_id(db, league, "mail", 0)
        db.execute("UPDATE gmc_counters SET value = ? WHERE league = ? AND name = 'mail'", (mail, league))
        db.execute("SAVEPOINT again")
        server.store.who = persona
        try:
            status = server.league_route(db, league, rest, json.loads(q), json.loads(b), persona)[0]
            failed = None if status < 300 else status
        except Exception as e:  # noqa: BLE001 - one save that fails must not keep the league half advanced
            failed = f"{type(e).__name__}: {e}"
        if failed is not None:
            db.execute("ROLLBACK TO again")
            server.store.forget_league(league)
            lost += 1
            log.warning("gmc: league %d: %s from %d not done again after the advance was undone: %s", league, rest,
                        persona, failed)
        db.execute("RELEASE again")
        server.store.note_id(db, league, "mail", last)
    server.store.who = me
    member_mail_again(server, db, league)
    log.warning("gmc: league %d advance undone, %s: restored to day %s, %d of %d saves by other members done again",
                league, why, day(server, db, league), len(saves) - lost, len(saves))


def member_mail_again(server, db, league):
    """Members are not in the copy: the mail of those who came or went since the start, put right."""
    members = server.members(db, league)
    waiting = {m["personaid"]: m.get("teamid", -1) for m in members if m.get("role") == "pending"}
    ids = {i for m in members for i in (m.get("id"), m.get("personaid"))}
    asked, gone = set(), []
    for k, d in server.doc_map(db, league, "mailBoxItem").items():
        kind, from_ = d.get("mailBoxItemType"), as_id(d.get("senderId"))
        if kind == gmc_mailbox.JOIN_MAIL:
            if from_ in waiting:
                asked.add(from_)
            else:
                gone.append(k)
            continue
        left = {n: (as_id(d.get(n)) or 0) > 0 and as_id(d.get(n)) not in ids for n in ("senderId", "recipientId")}
        if gmc_mailbox.is_offer(d) or kind == gmc_mailbox.WAIVER_CLAIM:
            if left["senderId"] or left["recipientId"]:
                gone.append(k)
        elif kind == gmc_mailbox.RFA_OFFER and (left["senderId"] or left["recipientId"] and not gmc_mailbox.for_advance(d)):
            gone.append(k)
    server.delete_keys(db, league, "mailBoxItem", gone)
    for who, team in waiting.items():
        if who not in asked:
            server.join_mail(db, league, who, team)


def day(server, db, league):
    """The league's day, None when it has none."""
    row = db.execute("SELECT info FROM gmc_leagues WHERE id = ?", (league,)).fetchone()
    return server.today(db, league, json.loads(row[0]) if row else {})


# --- rosters saved from an old copy ----------------------------------------------------------------------------

class Moves:
    """Who moved onto or off a team's list, and when each member last read it (in memory: a restart forgets both, and
    a roster is then taken as posted)."""

    def __init__(self):
        self.clock = 0
        self.reads = {}  # (league, team, persona) -> when
        self.moved = {}  # (league, team) -> {player: (on the team, by whom, when)}
        # (league, player) -> (team, by whom): left off the list he posted for that team, as sent down since he read it.
        # If his next save is the player himself on that team, it was a call-up.
        self.left_off = {}

    def read(self, league, team, who):
        self.clock += 1
        self.reads[league, team, who] = self.clock

    def note(self, league, team, player, on, by):
        if team >= 0:
            self.clock += 1
            self.moved.setdefault((league, team), {})[player] = (on, by, self.clock)

    def unseen(self, league, team, who):
        """The moves others made on `team` since `who` last read its roster: (player, on the team)."""
        read = self.reads.get((league, team, who))
        if read is None:
            return []
        return sorted((p, on) for p, (on, by, at) in self.moved.get((league, team), {}).items() if by != who and at > read)

    def forget(self, league):
        self.reads = {k: v for k, v in self.reads.items() if k[0] != league}
        self.moved = {k: v for k, v in self.moved.items() if k[0] != league}
        self.left_off = {k: v for k, v in self.left_off.items() if k[0] != league}


def listed(roster):
    ids = roster.get("playerID") if isinstance(roster, dict) else None
    return [p for p in map(as_id, ids) if p is not None and p >= 0] if isinstance(ids, list) else []


def take_off(r, player):
    """A player off a roster, in place: his place in each of its per-player lists goes, the ones behind him move up."""
    ids = r["playerID"]
    if player not in ids:
        return
    n, at = len(ids), ids.index(player)
    for k, v in r.items():
        if isinstance(v, list) and len(v) == n:
            r[k] = v[:at] + v[at + 1:] + [-1 if k == "playerID" else v[-1]]
    count(r)


def put_on(r, player, jersey):
    """A player onto a roster's first free place, in place; False when it is full."""
    ids = r.get("playerID") if isinstance(r, dict) else None
    if not isinstance(ids, list):
        return False
    if player in ids:
        return True
    n, at = len(ids), next((i for i, p in enumerate(ids) if (as_id(p) or 0) < 0), None)
    if at is None:
        return False
    new = {"playerID": player, "jerseys": jersey, "rosterStatus": 1}
    for k, v in r.items():
        if isinstance(v, list) and len(v) == n:
            r[k] = v[:at] + [new.get(k, 0)] + v[at + 1:]
    count(r)
    return True


def follow(server, db, league, moved):
    """The lists of players whose own records just moved them (player, from, to, jersey). The game posts a club's list
    first and the player after it: one who leaves an AHL team, where team/roster/update may have put him, leaves its
    list, and one called up from a list older than his send-down comes onto the club's."""
    if not moved:
        return
    moves, teams = server.store.moves, {t["teamId"]: t for t in server.docs(db, league, "teams")}
    farms = {as_id(t.get("ahlAffiliate")) for t in teams.values()} - {None, -1}
    rosters = {}
    for player, was, now, jersey in moved:
        back = moves.left_off.pop((league, player), None) == (now, server.store.who)
        for team, on, wanted in ((was, False, was in farms), (now, True, back)):
            roster = teams.get(team, {}).get("roster")
            if not wanted or not isinstance(roster, dict) or not isinstance(roster.get("playerID"), list):
                continue
            if (player in listed(roster)) == on:
                continue
            r = rosters.setdefault(team, dict(roster))
            put_on(r, player, jersey) if on else take_off(r, player)
    server.put(db, league, "teams", [dict(teams[t], roster=r) for t, r in rosters.items()])


def count(r):
    if "numPlayers" in r:
        r["numPlayers"] = len(listed(r))


def advancing(db, league, who):
    """Whether the request comes from the game whose advance runs."""
    run = running(db, league)
    return run is not None and not run[3] and run[0] == who


def merge_unseen(server, db, league, team, was, r):
    """A roster `r` posted for `team`, with the moves its poster had not seen (in place). Outside an advance no save moves
    a player between organisations, so one who is not on the stored list `was` but on another organisation's is left
    there."""
    me = server.store.who
    if not isinstance(r.get("playerID"), list) or advancing(db, league, me):
        return
    players = server.doc_map(db, league, "players")
    posted = listed(r)
    teams = server.docs(db, league, "teams")
    org = next((t["teamId"] for t in teams if t.get("ahlAffiliate") == team), team)
    for player, on in server.store.moves.unseen(league, team, me):
        p = players.get(str(player))
        if on == (player in posted) or p is None:
            continue
        b = p["bio"]
        here = b.get("teamID") == team
        if on:
            if not here or not put_on(r, player, b.get("jersey", 0)):
                continue
        elif here and player in was:  # back since: the advance that moved him was undone
            continue
        else:
            take_off(r, player)
            if b.get("proTeamID") == org:
                server.store.moves.left_off[league, player] = (team, me)
        log.info("gmc: league %d team %d: roster from %d is older than player %d's move, kept", league, team, me, player)
    for player in [p for p in listed(r) if p not in was]:
        p = players.get(str(player))
        owner = as_id(p["bio"].get("proTeamID")) if p is not None else None
        if owner is None or owner < 0 or owner == org:
            continue
        t = next((t for t in teams if t["teamId"] == owner), None)
        if t is None:
            continue
        farm = next((x for x in teams if x["teamId"] == t.get("ahlAffiliate")), {})
        if player in listed(t.get("roster")) or player in listed(farm.get("roster")):
            take_off(r, player)
            log.info("gmc: league %d team %d: roster from %d lists player %d of team %d, left out", league, team, me,
                     player, owner)
