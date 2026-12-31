"""GM Connected's league service (EA's was a web service the game reaches over plain HTTP).

The game asks <server>:80/nhl16_hm/2016/... with zlib-deflated JSON (Content-Encoding: deflate)
and reads JSON back. The field names are the game's own (its serializers, read from the code);
the league's logic (simulating, AI GMs, the calendar) runs in the commissioner's game, which
writes its results here; this keeps the leagues and answers what is asked.

Who is asking: our game build adds X-RinkSide-Ticket (the launcher's game ticket, checked like
the tunnel's) and X-RinkSide-Xuid to each request (online/client/gm-connected/league_transport.cpp, LeagueHeaders).

A new league is a copy of the template (tools/content/gmc_template.py: the 2026-27 roster pack), or of its creator's
custom roster's (gmc_custom.py: the official template with a roster save's players, gmc_roster.py).
"""
import collections
import ctypes
import datetime
import gzip
import hashlib
import json
import logging
import re
import sqlite3
import threading
import time
import urllib.parse
import zlib

import gmc_advance
from gmc_overall import refresh_skater
import gmc_lines
import gmc_mailbox
import gmc_voting
import gmc_repair
from gmc_custom import CustomRosters
from gmc_mailbox import (JOIN_MAIL, NO_MEMBER, RFA_OFFER, TRADE_ACCEPTED, TRADE_COMMISH_REJECT, TRADE_DONE, TRADE_REQUEST,
                         WAIVER_CLAIM, WAIVER_REQUEST, as_id)

log = logging.getLogger("gmconnected")

PREFIX = re.compile(r"^/nhl16_hm/+\d+/+")


# A new league's states (type, tier) -> value: what the game's own league creation (offline Be a GM,
# the same code) sets for the NHL (tier 1 = its AHL side). EA's template carried them; a GM Connected
# game only sends the ones its creation screen changes, and without the others the league is broken
# (state 79 = 1 makes the salary logic that every advance uses: a crash without it). Read with
# NHL_GMC_TRACE=1 (online/client/gm-connected/gmc_trace.cpp, "state set") on 2026-11-02.
DEFAULT_STATES = {
    (0, 0): 42256, (0, 1): 42256, (1, 0): 6, (1, 1): 0,  # today (2015-09-11, a day number), the phase
    (2, 0): 1, (2, 1): 2, (3, 0): 1, (3, 1): 2097152, (4, 0): 0, (4, 1): 51, (5, 0): 50462976,
    (5, 1): 50462976, (6, 0): 117835012, (6, 1): 117835012, (7, 0): 185207048, (7, 1): 185207048,
    (8, 0): 252579084, (8, 1): 252579084, (9, 0): 84148480, (9, 1): 84148480, (10, 0): 218892552,
    (10, 1): 218892552, (11, 0): 201851904, (11, 1): 201851904, (12, 0): 2048, (12, 1): 2048, (13, 0): 2015,
    (14, 0): 0, (14, 1): 0, (15, 0): 575000, (15, 1): 575000, (16, 0): 14280000, (16, 1): 14280000,
    (17, 0): 925000, (17, 1): 925000, (18, 0): 52800000, (18, 1): 52800000, (19, 0): 71400000,
    (19, 1): 71400000, (20, 0): 30, (20, 1): 30, (21, 0): 0, (21, 1): 30, (23, 0): 78, (23, 1): 72,
    (24, 0): 78, (24, 1): 72, (25, 0): 0, (25, 1): 0, (26, 0): 3, (26, 1): 3, (27, 0): 8, (27, 1): 9,
    (28, 0): 0, (28, 1): 0, (29, 0): 0, (29, 1): 0, (30, 0): 0, (30, 1): 0, (31, 0): 3, (31, 1): 3, (32, 0): 3,
    (32, 1): 3, (33, 0): 3, (33, 1): 3, (34, 0): 3, (34, 1): 3, (35, 0): 3, (35, 1): 3, (36, 0): 3, (36, 1): 3,
    (37, 0): 16, (37, 1): 16, (38, 0): 0, (38, 1): 1, (39, 0): 998, (39, 1): 998, (40, 0): 0, (40, 1): 0,
    (41, 0): 1, (41, 1): 0, (42, 0): 0, (42, 1): 0, (43, 0): 1, (43, 1): 1, (44, 0): 1, (44, 1): 0, (45, 0): 1,
    (45, 1): 1, (48, 0): 2, (48, 1): 2, (49, 0): 2, (49, 1): 2, (50, 0): 0, (50, 1): 0, (51, 0): 1, (51, 1): 1,
    (53, 0): 630751232, (54, 0): 2, (54, 1): 0, (55, 0): 60, (56, 0): 61, (57, 0): 62, (58, 0): 63, (64, 0): 0,
    (64, 1): 0, (67, 0): 0, (67, 1): 0, (68, 0): 1, (68, 1): 1, (69, 0): 1, (69, 1): 1, (70, 0): 1, (70, 1): 1,
    (71, 0): 0, (71, 1): 0, (72, 0): 0, (72, 1): 0, (73, 0): 0, (73, 1): 0, (74, 0): 0, (74, 1): 0, (75, 0): 1,
    (75, 1): 1, (76, 0): 1, (76, 1): 1, (77, 0): 1, (77, 1): 1, (78, 0): 1, (78, 1): 1, (79, 0): 1, (79, 1): 1,
    (80, 0): 1, (80, 1): 1, (81, 0): 4, (81, 1): 4, (82, 0): 0, (82, 1): 0, (83, 0): 0, (83, 1): 1, (84, 0): 0,
    (84, 1): 0, (85, 0): 2, (85, 1): 2, (86, 0): 1, (86, 1): 1, (87, 0): 1, (87, 1): 1, (88, 0): 0, (88, 1): 0,
    (90, 0): 0, (90, 1): 0, (91, 0): 1, (91, 1): 1, (92, 0): 0, (92, 1): 0, (93, 0): 1, (93, 1): 1, (94, 0): 1,
    (94, 1): 1, (95, 0): 1, (95, 1): 1, (96, 0): 1, (96, 1): 1, (97, 0): 1, (97, 1): 1, (98, 0): 1, (98, 1): 1,
    (99, 0): 1000000, (99, 1): 1000000, (100, 0): 0, (100, 1): 0, (101, 0): 2147483647, (101, 1): 2147483647,
    (102, 0): 0, (102, 1): 0, (103, 0): 1055424512, (103, 1): 1055424512, (104, 0): 0, (104, 1): 0,
    (105, 0): 0, (105, 1): 0,
}
# A league of 32 NHL and 32 AHL teams (tools/content/gmc_template32.py, a game with online/client/gm-connected/gmc32.h): the
# NHL's and the AHL's team counts (20), the AHL's first key (21), the creating team's AHL key (4, tier 1:
# Anaheim's San Diego, key 51 + 2), the All-Star and Top Prospects keys (55-58, 4 later), 84 games (23 / 24).
STATES_32 = {(20, 0): 32, (20, 1): 32, (21, 1): 32, (4, 1): 53, (55, 0): 64, (56, 0): 65, (57, 0): 66,
             (58, 0): 67, (23, 0): 84, (24, 0): 84}


class Store:
    """The leagues, in SQLite: leagues (info, settings), members, states, and every other record
    as a JSON document in a collection (players by playerId, teams by teamId, ...)."""

    # Leagues whose records stay parsed in memory: a league is ~30 MB parsed (doc_map), and the
    # server (2 GB, shared with Blaze) swapped with every league ever opened kept.
    CACHED_LEAGUES = 6

    def __init__(self, path):
        self.db = sqlite3.connect(path, check_same_thread=False, isolation_level=None)
        self.lock = threading.RLock()
        # (league, collection) -> {stored key: record}, parsed. A write updates the records it
        # wrote: dropping the whole collection made every player update of an advance parse the
        # league's 4,000 players again (a second each on the server, under the one lock every
        # league's requests wait on: other players' requests passed the game's 15 s and it said
        # "the RinkSide server is not available").
        self.cache = {}
        self.recent = collections.OrderedDict()  # league -> None, the least recently used first
        self.who = 0  # the persona whose request this is (under the lock)
        self.moves = gmc_advance.Moves()
        self.added = {}  # (league, persona) -> the last players he added: (the request's hash, when, their ids)
        self.db.executescript("""
            PRAGMA journal_mode=WAL;
            -- The WAL file shrinks back to this after a checkpoint (an advance's writes grew it).
            PRAGMA journal_size_limit=67108864;
            CREATE TABLE IF NOT EXISTS gmc_leagues (id INTEGER PRIMARY KEY AUTOINCREMENT, info TEXT NOT NULL,
                settings TEXT NOT NULL, created REAL NOT NULL, advanced REAL);
            CREATE TABLE IF NOT EXISTS gmc_members (league INTEGER NOT NULL, persona INTEGER NOT NULL,
                doc TEXT NOT NULL, PRIMARY KEY (league, persona));
            CREATE TABLE IF NOT EXISTS gmc_states (league INTEGER NOT NULL, type INTEGER NOT NULL,
                tier INTEGER NOT NULL, value INTEGER NOT NULL, PRIMARY KEY (league, type, tier));
            CREATE TABLE IF NOT EXISTS gmc_docs (league INTEGER NOT NULL, coll TEXT NOT NULL, key TEXT NOT NULL,
                doc TEXT NOT NULL, PRIMARY KEY (league, coll, key));
            -- A league as it was when its advance started (tickprocessing/restore puts it back).
            CREATE TABLE IF NOT EXISTS gmc_tick_docs (league INTEGER NOT NULL, coll TEXT NOT NULL, key TEXT NOT NULL,
                doc TEXT NOT NULL, PRIMARY KEY (league, coll, key));
            CREATE TABLE IF NOT EXISTS gmc_tick_states (league INTEGER NOT NULL, type INTEGER NOT NULL,
                tier INTEGER NOT NULL, value INTEGER NOT NULL, PRIMARY KEY (league, type, tier));
            CREATE TABLE IF NOT EXISTS gmc_tick_info (league INTEGER PRIMARY KEY, info TEXT NOT NULL, at REAL);
            -- Leagues whose records have had a one-time fix (name: e.g. 'years').
            CREATE TABLE IF NOT EXISTS gmc_fixes (league INTEGER NOT NULL, name TEXT NOT NULL,
                PRIMARY KEY (league, name));
            -- A member's invite to a friend (League Invite Friends): the friend joins at once, even
            -- when the league takes join requests only.
            CREATE TABLE IF NOT EXISTS gmc_invites (league INTEGER NOT NULL, persona INTEGER NOT NULL,
                sender INTEGER NOT NULL, at REAL NOT NULL, PRIMARY KEY (league, persona));
            -- The running advance, and what the other members saved since it started (gmc_advance.py).
            CREATE TABLE IF NOT EXISTS gmc_tick_run (league INTEGER PRIMARY KEY, persona INTEGER NOT NULL,
                session TEXT NOT NULL, seen REAL NOT NULL, dead INTEGER NOT NULL);
            CREATE TABLE IF NOT EXISTS gmc_tick_writes (id INTEGER PRIMARY KEY AUTOINCREMENT, league INTEGER NOT NULL,
                persona INTEGER NOT NULL, rest TEXT NOT NULL, query TEXT NOT NULL, body TEXT NOT NULL,
                mail INTEGER NOT NULL);
            -- The last mail and member id given (next_id).
            CREATE TABLE IF NOT EXISTS gmc_counters (league INTEGER NOT NULL, name TEXT NOT NULL, value INTEGER NOT NULL,
                PRIMARY KEY (league, name));
            -- Mail a member deleted that others still see (gmc_mailbox.mail_delete).
            CREATE TABLE IF NOT EXISTS gmc_mail_hidden (league INTEGER NOT NULL, mail INTEGER NOT NULL,
                persona INTEGER NOT NULL, PRIMARY KEY (league, mail, persona));
            -- The yes votes for a new commissioner (gmc_voting.py), by the mail that asks for them.
            CREATE TABLE IF NOT EXISTS gmc_votes (league INTEGER NOT NULL, mail INTEGER NOT NULL,
                persona INTEGER NOT NULL, PRIMARY KEY (league, mail, persona));
        """)
        if "at" not in {r[1] for r in self.db.execute("PRAGMA table_info(gmc_tick_info)")}:
            self.db.execute("ALTER TABLE gmc_tick_info ADD COLUMN at REAL")
        if "advanced" not in {r[1] for r in self.db.execute("PRAGMA table_info(gmc_leagues)")}:
            # Nothing kept when a league made before last advanced: its unused time starts now, so none goes
            # the day this ships (GmConnected.drop_unused).
            self.db.execute("ALTER TABLE gmc_leagues ADD COLUMN advanced REAL")
            self.db.execute("UPDATE gmc_leagues SET advanced = ?", (time.time(),))
        if not self.db.execute("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'gmc_seen'").fetchone():
            # When each member last played (gmc_voting.py). Nothing kept it before this: a
            # commissioner's absence is counted from now.
            self.db.execute("CREATE TABLE gmc_seen (league INTEGER NOT NULL, persona INTEGER NOT NULL, at REAL NOT NULL, "
                            "PRIMARY KEY (league, persona))")
            self.db.execute("INSERT INTO gmc_seen SELECT league, persona, ? FROM gmc_members", (time.time(),))
        self.drop_stale_snapshots()
        # The game tunnel's reads (GmConnected.league_mates, note_invite) on a connection of their own:
        # WAL lets it read while a league request writes, so no invite waits on the lock.
        self.reader = sqlite3.connect(path, check_same_thread=False, isolation_level=None)

    def drop_stale_snapshots(self):
        """An advance's snapshot (gmc_advance.tick_route) is only read by a restore of that advance, and the next
        advance's start replaces it: one whose advance never ended (the commissioner's game closed)
        and that is TICK_SNAPSHOT_DAYS old goes. One kept from before the snapshots had a time is
        given the time now."""
        now = time.time()
        with self.tx() as db:
            db.execute("UPDATE gmc_tick_info SET at = ? WHERE at IS NULL", (now,))
            stale = [r[0] for r in db.execute("SELECT league FROM gmc_tick_info WHERE at < ?",
                                              (now - TICK_SNAPSHOT_DAYS * 86400,))]
            for league in stale:
                gmc_advance.clear(db, league)
        if stale:
            log.info("gmc: dropped the advance snapshots of leagues %s (older than %d days)",
                     ", ".join(map(str, stale)), TICK_SNAPSHOT_DAYS)

    def drop_league(self, db, league):
        """Every record of a league, in `db` (a tx), and its parsed records."""
        db.execute("DELETE FROM gmc_leagues WHERE id = ?", (league,))
        for table in LEAGUE_TABLES:
            db.execute(f"DELETE FROM {table} WHERE league = ?", (league,))
        self.forget_league(league)
        self.recent.pop(league, None)
        self.moves.forget(league)
        self.forget_added(league)

    def forget_league(self, league):
        for key in [k for k in self.cache if k[0] == league]:
            del self.cache[key]

    def forget_added(self, league):
        for key in [k for k in self.added if k[0] == league]:
            del self.added[key]

    def next_id(self, db, league, name, floor):
        """The next id of `name` ("mail", "member") in a league, above `floor` (the highest one held). Ids only grow: a
        mail or a member that is gone never shares its id with a later one."""
        return self.note_id(db, league, name, self.note_id(db, league, name, floor) + 1)

    def note_id(self, db, league, name, at_least):
        """Raises a counter to `at_least` when it is lower; its value."""
        db.execute("INSERT INTO gmc_counters VALUES (?, ?, ?) ON CONFLICT (league, name) "
                   "DO UPDATE SET value = MAX(value, excluded.value)", (league, name, at_least))
        return db.execute("SELECT value FROM gmc_counters WHERE league = ? AND name = ?", (league, name)).fetchone()[0]

    def advancing(self, db, league):
        """Whether an advance is running. (A copy without a gmc_tick_run row is an older server's leftover.)"""
        return db.execute("SELECT 1 FROM gmc_tick_run WHERE league = ? AND dead = 0", (league,)).fetchone() is not None

    def has_copy(self, db, league):
        """Whether the league as an advance found it is still held."""
        return db.execute("SELECT 1 FROM gmc_tick_info WHERE league = ?", (league,)).fetchone() is not None

    def close(self):
        self.reader.close()
        self.db.close()

    def tx(self):
        return _Tx(self)

    def used(self, league):
        """Keep the most recently used leagues' records parsed; forget the others'."""
        self.recent[league] = None
        self.recent.move_to_end(league)
        evicted = False
        while len(self.recent) > self.CACHED_LEAGUES:
            old, _ = self.recent.popitem(last=False)
            for key in [k for k in self.cache if k[0] == old]:
                del self.cache[key]
            evicted = True
        if evicted:
            release_memory()


_malloc_trim = None


def release_memory():
    """Hands memory that big requests and dropped caches freed back to the OS. glibc keeps freed
    heap memory for reuse, so without this the process only ever grows (measured on Linux,
    2026-11-12: everything six league uploads freed came back). A no-op off glibc."""
    global _malloc_trim
    if _malloc_trim is None:
        try:
            _malloc_trim = ctypes.CDLL("libc.so.6").malloc_trim
        except OSError:
            _malloc_trim = False
    if _malloc_trim:
        _malloc_trim(0)


class _Tx:
    def __init__(self, store):
        self.store = store

    # The one lock every league request waits on: a BEGIN or COMMIT that raised (a full disk, a
    # transaction left open) once kept it held, and GM Connected answered no one again until the
    # server restarted. It is released whatever happens, and a failed COMMIT is rolled back.
    def __enter__(self):
        self.store.lock.acquire()
        try:
            if self.store.db.in_transaction:
                self.store.db.execute("ROLLBACK")
            self.store.db.execute("BEGIN")
            self.changes = self.store.db.total_changes
        except BaseException:
            self.store.lock.release()
            raise
        return self.store.db

    def __exit__(self, kind, *_):
        try:
            if kind:
                # Only a write can have put uncommitted records in the parsed cache: a bad read (a
                # malformed query) once dropped every league's, and each re-parsed under the lock.
                if self.store.db.total_changes != self.changes:
                    self.store.cache.clear()
                self.store.db.execute("ROLLBACK")
            else:
                try:
                    self.store.db.execute("COMMIT")
                except BaseException:
                    self.store.cache.clear()
                    if self.store.db.in_transaction:
                        self.store.db.execute("ROLLBACK")
                    raise
        finally:
            self.store.lock.release()


# The league's record collections: the endpoint name -> the records' root key (the game's descriptor;
# the collection is stored under it), and the fields that make a record's identity.
COLLECTIONS = {
    "gmdata": ("gmdata", ("teamId",)),
    "scoutstaff": ("staff", ("teamId",)),
    "scoutmisc": ("scoutmisc", ("leagueScoutMiscDataId",)),
    "rookies": ("rookies", ("playerId",)),
    "leaguetasks": ("tasks", ("id",)),
    "scoutvisit": ("scoutvisit", ("consolekey",)),
    "draftpick": ("draftPick", ("consoleKey",)),
    "freeagent": ("freeagent", ("playerId",)),
    "freeagentmisc": ("freeagentmisc", ("index",)),
    "cbainfo": ("cbainfo", ("leaguePlayerBuyoutId",)),
    "cbainfos": ("cbainfo", ("leaguePlayerBuyoutId",)),
    "contractoffers": ("contractoffers", ("playerId", "teamId")),
    "leaguetransaction": ("leaguetransaction", None),
    "playerstreak": ("playerstreak", ("consoleKey",)),
    "retirement": ("retirement", ("playerArtId", "firstName", "lastName")),
    "retirements": ("retirement", ("playerArtId", "firstName", "lastName")),
    "rfa": ("rfa", ("playerId",)),
    "rfas": ("rfa", ("playerId",)),
    "tradeblock": ("tradeblock", ("consoleKey",)),
    # a team's draft priorities: {consoleKey (the prospect's player id), rank, teamId}, one list per team
    "draftlist": ("draftList", ("teamId", "consoleKey")),
    # what the game works out at a season's end and posts (playerworth/add, gmlogic/add): the role thresholds
    # (consoleKey 0-47 -> keyValue) and its GM logic values. Unkept, playerworth/list came back empty and
    # every player's ROLE was the first of his position (1st, Top 2, Elite).
    "playerworth": ("playerworth", ("consoleKey",)),
    "gmlogic": ("gmlogic", ("leagueGMLogicIndex",)),
    "newsitem": ("newsItems", None),
    "leaguetweet": ("tweets", None),
    "mailboxitem": ("mailBoxItem", None),
}
ROOT_IDS = {root: ids for root, ids in COLLECTIONS.values()}
# The role thresholds (playerworth, consoleKey = index) a 32-team rig league's game posted at its first draft, served
# until a league's game posts its own: the game posts them at a season's end only.
PLAYER_WORTH = (999, 881, 850, 830, 810, 777, 0, 999, 895, 850, 811, 800, 780, 756, 739, 729, 0, 999, 879, 847, 805,
                780, 750, 0, 925, 865, 840, 820, 793, 0, 917, 872, 830, 805, 790, 768, 747, 734, 0, 898, 863, 826, 792,
                765, 0, 91, 87, 85)
# Lists that would not fit the game's 200 KB reply buffer with every field written out. The game does not read a
# left-out field as 0: with rookies compact, every WHL prospect (juniorLeague 0) was a QMJHL one in Scout Assignment
# (WHL: 0 prospects) and the Scouting Report showed blank rows. Rookies (~1,100, 188 KB) and draft picks (1,344,
# 160 KB) fit whole.
COMPACT = {"scoutvisit", "freeagent"}
# A league's awards (awards_route): player awards, team awards.
AWARD_COLLS = {"player": "playerAwards", "team": "teamAwards"}
# The template's collection names that differ from their root key.
TEMPLATE_COLLECTIONS = {"draftpicks": "draftPick"}


def doc_key(coll, doc, fallback):
    """A record's identity in its collection (an update replaces it)."""
    if coll == "arenas":
        return str(doc["arenaid"])
    if coll == "teamstats":
        return f"{doc.get('team_id')}|{doc.get('year')}|{doc.get('league')}|{doc.get('periodType')}"
    if coll == "playerstats":
        return (f"{doc.get('playerId')}|{doc.get('team')}|{doc.get('year')}|{doc.get('league')}|"
                f"{doc.get('type')}|{doc.get('periodType')}")
    if coll == "gamestats":
        return str(doc.get("gameId"))
    if coll == "players":
        return str(doc.get("bio", {}).get("playerId", fallback))
    if coll in ("teams", "strategies", "teamsettings"):
        return str(doc["teamId"])
    if coll == "draftOrder":
        return str(doc["year"])
    if coll in AWARD_COLLS.values():  # one winner an award, season and league: a retried advance posts it again
        return f"{doc.get('awardId')}|{doc.get('year')}|{doc.get('league')}"
    ids = ROOT_IDS.get(coll)
    if ids and all(k in doc for k in ids):
        return "|".join(str(doc[k]) for k in ids)
    if ids is None and coll in ROOT_IDS:  # a log: every record is new
        return f"#{fallback}"
    for k in ("teamId", "playerId", "playerID", "id", "gameId", "consoleKey", "key", "index"):
        if k in doc:
            return f"{k}={doc[k]}"
    return str(fallback)


ROSTER_FIELDS = ("numPlayers", "teamId")
DRESSED = 20  # 18 skaters and 2 goalies
REGULAR_SLOTS = {"D": [f"l{n}{s}" for n in (1, 2, 3) for s in ("ld", "rd")],
                 "F": [f"l{n}{s}" for n in (1, 2, 3, 4) for s in ("c", "lw", "rw")],
                 "G": ["g1", "g2"]}


def slot_position(slot):
    if slot in ("g1", "g2"):
        return "G"
    if slot.endswith(("ld", "rd")):
        return "D"
    return "F"


def slot_unit(slot):
    for suffix in ("ld", "rd", "lw", "rw", "c"):
        if slot.endswith(suffix) and slot != suffix:
            return slot[: -len(suffix)]
    return slot[:1]  # g1/g2, s1..s5 (the shootout), x1/x2 (the extra attackers)


POSITION_GROUP = {0: "F", 1: "F", 2: "F", 3: "D", 4: "G"}  # bio position -> line slot group


def served_roster(roster, injured=frozenset(), positions=None):
    """A roster as the game reads it. Every line slot must hold one of the team's dressed players:
    one it is not given is player 0 (to the game an empty slot, even on the team player 0 plays for:
    Anaheim's lines were refused), and so is an empty slot in the
    roster the game itself uploads after a tick (the second four-man penalty kill's defence pair
    when a defenceman is scratched). A GM's game then never starts ("Your team has problems with
    its roster", sub_831A3360 -> sub_82B7CE50). Such a slot gets a dressed player of its position
    from the regular lines who is not already in that unit.
    The game also only puts dressed players (rosterStatus 1) on its lines, and a team without
    exactly 18 dressed skaters and 2 dressed goalies fails the same check (sub_82B7D9E8; a league
    made before rosterStatus was right has teams with 3): the players of the regular lines and
    the two goalies are then the dressed ones."""
    if not roster or "playerID" not in roster:
        return roster
    roster = dict(roster)
    ids = [p for p in roster["playerID"] if p >= 0]
    # A slot holding 0 is an empty one to the game, even on player 0's team; an injured player
    # cannot be dressed (sub_82B7D790 -> sub_82B54290: lines state 3, the same refusal).
    usable = set(ids) - {0} - set(injured)
    status = list(roster.get("rosterStatus") or [])
    status += [1] * (len(ids) - len(status))
    # The regular lines first: a slot that is empty (or holds someone off the team, or a player
    # twice) gets a player of the team not on them, a dressed one if there is one.
    regular_slots = [s for slots in REGULAR_SLOTS.values() for s in slots]
    seen = set()
    for slot in regular_slots:
        p = roster.get(slot)
        if p in usable and p not in seen:
            seen.add(p)
            continue
        goalie_slot = slot_position(slot) == "G"
        goalies = {roster.get(s) for s in REGULAR_SLOTS["G"]} - {roster.get(slot)}
        free = [q for q in ids if q in usable and q not in seen and q not in
                {roster.get(s) for s in regular_slots if s != slot} and (goalie_slot or q not in goalies)]
        want = slot_position(slot)
        free.sort(key=lambda q: (POSITION_GROUP.get((positions or {}).get(q), want) != want,
                                 status[ids.index(q)] != 1))
        if free:
            roster[slot] = free[0]
            seen.add(free[0])
    regular = {roster.get(s) for s in regular_slots} & usable
    count = sum(1 for s in status[: len(ids)] if s == 1)
    unfit_dressed = any(status[i] == 1 and p not in usable for i, p in enumerate(ids))
    if len(regular) == DRESSED and (count != DRESSED or unfit_dressed):
        status[: len(ids)] = [1 if p in regular else 0 for p in ids]
    dressed = {p for i, p in enumerate(ids) if status[i] == 1} & usable
    slots = [k for k, v in roster.items() if isinstance(v, int) and k not in ROSTER_FIELDS]
    slots += [s for s in ("x1", "x2") if s not in roster]
    for slot in [s for s in slots if roster.get(s, -1) not in dressed]:
        unit = slot_unit(slot)
        used = {roster.get(s) for s in slots if s != slot and slot_unit(s) == unit}
        position = slot_position(slot)
        goalies = {roster.get(s) for s in REGULAR_SLOTS["G"]}
        others = [p for p in sorted(dressed) if (p in goalies) == (position == "G")]
        order = [roster.get(s) for s in REGULAR_SLOTS[position]]
        if position != "G":
            order += [roster.get(s) for s in REGULAR_SLOTS["D" if position == "F" else "F"]]
        pick = next((p for p in order + others if p in dressed and p not in used), None)
        if pick is not None:
            roster[slot] = pick
    roster["rosterStatus"] = status
    return roster


def game_slot(g):
    """A scheduled game's identity apart from its id."""
    return (g.get("year"), g.get("month"), g.get("day"), g.get("homeTeamId"), g.get("awayTeamId"),
            g.get("league"), g.get("round"))


def own(doc, league):
    """A record as this league's (the template's records say competition 0)."""
    for k in ("competitionId", "competitionid"):
        if k in doc and doc[k] != league:
            return dict(doc, **{k: league})
    return doc


# A list's query filters -> the record fields (lower case) they compare.
FILTERS = {"owner": ("owner",), "origteam": ("origteamid",), "year": ("year",), "round": ("round",),
           "player": ("playerindex", "playerid"), "team": ("teamid", "team"), "teamid": ("teamid",),
           "playerid": ("playerid",), "status": ("status",), "league": ("league",),
           "mailboxitemtype": ("mailboxitemtype",), "isqualifying": ("isqualifying",),
           # leaguetasks/list: the advance runs every task it gets for the league it asks for (sub_82AF6260 compares the
           # task and the day only), so an NHL task listed under tier=1 too ran twice: two years off every contract
           "tier": ("tier",), "task": ("task",)}
# A league request path holding one of these words changes the league (the game's own request names).
WRITE_WORDS = frozenset(("add", "addupdate", "addorupdate", "update", "delete", "deleteall", "deleteolddata", "drop",
                         "approve", "accept", "join", "processtick", "promoterookies", "resetalltargets",
                         "increasevisitnum", "gen", "tickprocessing", "becomecommissioner", "approvecommissioner"))


def writes(rest, b):
    """Whether a league request (the path after the league) changes the league: what only its members may ask."""
    return (any(s.lower() in WRITE_WORDS for s in rest.split("/"))
            or bool(b) and re.fullmatch(r"team/\d+/roster", rest) is not None)


def matches(doc, q):
    """A list's query filters (owner=, team=, player=, year=, ...) against a record (any key case)."""
    low = {k.lower(): v for k, v in doc.items()}
    for k, v in q.items():
        k = k.lower()
        answer = low.get("rejectacceptstatus")
        if (k.startswith("rejectacceptstatus") and isinstance(answer, int)
                and re.fullmatch(r"[+-]?[0-9]+", str(v))):  # contract offers: a range of the player's answer
            if k.endswith("start") and answer < int(v) or k.endswith("end") and answer > int(v):
                return False
            continue
        have = [low[x] for x in FILTERS.get(k, ()) if x in low]
        # rfa/list: the offer sheets not withdrawn. The game's word for "active" or "resolved", in no record itself
        if have and k == "status" and v == "not_void":
            if have[0] == "void":
                return False
            continue
        # a flag is stored as true or 1 and asked for as 1
        if have and str(int(have[0]) if isinstance(have[0], int) else have[0]) != str(v):
            return False
    return True


class GmConnected:
    def __init__(self, store_path, template_path, identify, name_of=None):
        """identify(headers, ip) -> persona id (XUID) or None (not signed in); name_of(headers) -> his account's name,
        for the log."""
        self.store = Store(store_path)
        self.template_path = template_path
        self._template = None
        self._template_used = 0.0
        self._template_lock = threading.Lock()
        self._nhl_teams = None  # kept when the template is dropped: every request checks it
        self.custom = CustomRosters(self.store, self.template, prepare_template)
        self.identify = identify
        self.name_of = name_of
        self._by_conn = {}  # connection (ip:port) -> (persona, its last ticket) (identify_request)
        self._big_body = threading.Lock()  # one big request body parsed and served at a time (handle)
        self._active = {}  # persona -> when it last asked the league service (in_league)
        self.drop_unused()
        self._check_unused_later(UNUSED_CHECK_SECONDS)

    def template(self):
        """The league template, parsed. Only league creation, Team Select and a new season's schedule
        read it, so it is dropped after TEMPLATE_IDLE_SECONDS unused and parsed again (~0.3 s) when next
        needed, instead of holding tens of MB for good."""
        with self._template_lock:
            self._template_used = time.monotonic()
            if self._template is None:
                opener = gzip.open if str(self.template_path).endswith(".gz") else open
                with opener(self.template_path, "rt", encoding="utf-8") as f:
                    tpl = prepare_template(json.load(f))
                self._template = tpl
                self._nhl_teams = tpl.get("nhlTeams", 30)
                self._drop_template_later(TEMPLATE_IDLE_SECONDS)
            return self._template

    def _drop_template_later(self, delay):
        timer = threading.Timer(delay, self._drop_idle_template)
        timer.daemon = True
        timer.start()

    def _drop_idle_template(self):
        with self._template_lock:
            if self._template is None:
                return
            idle = time.monotonic() - self._template_used
            if idle < TEMPLATE_IDLE_SECONDS:
                self._drop_template_later(TEMPLATE_IDLE_SECONDS - idle)
                return
            self._template = None
        release_memory()

    def _check_unused_later(self, delay):
        def check():
            try:
                self.drop_unused()
            except Exception:  # noqa: BLE001 - the next check must still come
                log.exception("gmc: unused leagues")
            self._check_unused_later(UNUSED_CHECK_SECONDS)
        timer = threading.Timer(delay, check)
        timer.daemon = True
        timer.start()

    def drop_unused(self, now=None):
        """Deletes the leagues not advanced for UNUSED_DAYS (since they were made, when never advanced): each is
        megabytes on the disk the accounts share. Returns their ids."""
        before = (now or time.time()) - UNUSED_DAYS * 86400
        with self.store.tx() as db:
            old = [r[0] for r in db.execute("SELECT id FROM gmc_leagues WHERE COALESCE(advanced, created) < ?",
                                            (before,))]
        for league in old:  # one at a time: other leagues' requests wait on the lock in between
            with self.store.tx() as db:
                self.store.drop_league(db, league)
        if old:
            log.info("gmc: deleted leagues %s (not advanced for %d days)", ", ".join(map(str, old)), UNUSED_DAYS)
            release_memory()
        return old

    def commissioner_leagues(self, persona):
        """The leagues a player is the commissioner of (the launcher lists them to delete): id, name, members,
        season, when made, last advanced and when unused it goes (drop_unused)."""
        out = []
        with self.store.tx() as db:
            rows = db.execute("SELECT l.id, l.info, l.created, COALESCE(l.advanced, l.created), m.doc FROM gmc_leagues l "
                              "JOIN gmc_members m ON m.league = l.id AND m.persona = ? ORDER BY l.id",
                              (persona,)).fetchall()
            for league, info, created, advanced, doc in rows:
                if json.loads(doc).get("role") != "commish":
                    continue
                info = json.loads(info)
                members = db.execute("SELECT COUNT(*) FROM gmc_members WHERE league = ?", (league,)).fetchone()[0]
                out.append({"id": league, "name": info.get("name", ""), "members": members,
                            "season": info.get("season", 0), "created": created, "advanced": advanced,
                            "deletes_at": advanced + UNUSED_DAYS * 86400})
        return out

    def delete_league(self, league, persona):
        """A league deleted by its commissioner: None, else why not ("no such league", "commissioner only")."""
        with self.store.tx() as db:
            if db.execute("SELECT 1 FROM gmc_leagues WHERE id = ?", (league,)).fetchone() is None:
                return "no such league"
            mine = db.execute("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?",
                              (league, persona)).fetchone()
            if mine is None or json.loads(mine[0]).get("role") != "commish":
                return "commissioner only"
            self.store.drop_league(db, league)
        log.info("gmc: league %d deleted by its commissioner %d", league, persona)
        release_memory()
        return None

    def template_for(self, persona):
        """The template a player's new league starts from: his custom roster's, else the official one."""
        return self.custom.template(persona) or self.template()

    def nhl_teams(self):
        """The template's NHL team count (30, or 32 with Seattle and Vegas)."""
        if self._nhl_teams is None:
            self.template()
        return self._nhl_teams

    def in_league(self, persona, now=None):
        """Whether a player (XUID) is in GM Connected: the game asks the league service on every
        screen of it, so a request within ACTIVE_SECONDS means they are still there (RinkSide and
        the website show "Playing GM Connected" instead of "In menus")."""
        when = self._active.get(persona)
        return when is not None and (now or time.time()) - when < ACTIVE_SECONDS

    def league_mates(self, a, b):
        """Whether two players (XUIDs) are members of one league: a GM's head-to-head game
        invites the other team's GM (XInviteSend), friends or not (matchserver.Tunnel)."""
        return self.store.reader.execute(
            "SELECT 1 FROM gmc_members x JOIN gmc_members y ON x.league = y.league "
            "WHERE x.persona = ? AND y.persona = ? LIMIT 1", (a, b)).fetchone() is not None

    def note_invite(self, sender, invitee, text):
        """A member's GM Connected invite to a friend (the game's Invite Friends sends a message that
        names the league: TXT_MUD_FRIEND_INVITE_BODY). Records it for the sender's leagues the text
        names (the sender's only league when it names none) and returns their names. Never waits for
        a league request (the tunnel calls it): one in progress, it is recorded on a thread once done."""
        text = (text or "").casefold()
        rows = self.store.reader.execute(
            "SELECT l.id, l.info, m.doc FROM gmc_leagues l JOIN gmc_members m ON m.league = l.id "
            "WHERE m.persona = ?", (sender,)).fetchall()
        mine = [(league, json.loads(info).get("name") or "") for league, info, doc in rows
                if json.loads(doc).get("role") != "pending"]
        named = [(league, name) for league, name in mine if name and name.casefold() in text]
        # The longest name the text holds ("Pros" and "Pros 2" both match "... Pros 2 ...").
        if named:
            longest = max(len(name) for _, name in named)
            named = [(league, name) for league, name in named if len(name) == longest]
        elif len(mine) == 1:
            named = mine
        if not named:
            return []
        if self.store.lock.acquire(blocking=False):
            try:
                self.record_invite(sender, invitee, named)
            finally:
                self.store.lock.release()
        else:
            threading.Thread(target=self.record_invite, args=(sender, invitee, named), daemon=True,
                             name="gmc-invite").start()
        return [name for _, name in named]

    def record_invite(self, sender, invitee, named):
        with self.store.tx() as db:
            for league, _ in named:
                db.execute("INSERT OR REPLACE INTO gmc_invites VALUES (?, ?, ?, ?)",
                           (league, invitee, sender, time.time()))
                # A join request already waiting is taken.
                row = db.execute("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?",
                                 (league, invitee)).fetchone()
                if row and json.loads(row[0]).get("role") == "pending":
                    self.save_member(db, league, dict(json.loads(row[0]), role="gm"))
                    info = db.execute("SELECT info FROM gmc_leagues WHERE id = ?", (league,)).fetchone()
                    self.recount(db, league, json.loads(info[0]))
        log.info("gmc: %d invited %d to league %s", sender, invitee, ", ".join(str(league) for league, _ in named))

    def invited(self, db, league, persona):
        return db.execute("SELECT 1 FROM gmc_invites WHERE league = ? AND persona = ?",
                          (league, persona)).fetchone() is not None

    # --- HTTP ------------------------------------------------------------------------------------
    def handle(self, method, path, headers, raw, ip, conn=None):
        """(status, JSON-able or str) for one request. `conn`: the game's connection (ip:port)
        when known (identify_request)."""
        me = self.identify_request(headers, ip, conn)
        if me is None:
            log.info("gmc: %s %s from %s refused: no ticket", method, path.split("?", 1)[0], ip)
            return 401, {"error": "not signed in"}
        # A league of 32 NHL teams needs a game that runs them (online/client/gm-connected/gmc32.h): an older one would
        # break it. It says the RinkSide server is not available until it is updated.
        teams = self.nhl_teams()
        if teams > 30 and (headers.get("X-RinkSide-Gmc") or "") != str(teams):
            log.info("gmc: %s %s from %d refused: the game has no %d-team GM Connected", method,
                     path.split("?", 1)[0], me, teams)
            return 426, {"error": "update the game"}
        self._active[me] = time.time()
        body = raw or b""
        deflated = bool(body) and (headers.get("Content-Encoding") or "").lower() == "deflate"
        if deflated:
            small = inflate(body, BIG_BODY)
            big = small is None
            body = body if big else small
        else:
            big = len(body) > BIG_BODY
        # A big body parses to many times its size (32 MB of "{}," is 11 million dicts, ~750 MB):
        # one at a time, until its request is done (its records stay alive until then).
        if big and not self._big_body.acquire(timeout=BIG_BODY_WAIT_SECONDS):
            log.warning("gmc: %s %s from %d refused: another big request is in progress", method,
                        path.split("?", 1)[0], me)
            return 503, {"error": "busy"}
        try:
            if big and deflated:
                body = inflate(body, MAX_BODY)
                if body is None:
                    log.warning("gmc: %s %s from %d refused: over %d bytes inflated", method, path, me, MAX_BODY)
                    return 413, {"error": "too large"}
            # one ticket a game: the launcher gets it as it starts the game
            ticket = headers.get("X-RinkSide-Ticket") or ""
            session = hashlib.sha256(ticket.encode("utf-8", "surrogateescape")).hexdigest()[:16] if ticket else ""
            return self.handle_body(method, path, body, me, session)
        finally:
            if big:
                self._big_body.release()

    def handle_body(self, method, path, body, me, session=""):
        try:
            b = json.loads(body) if body else {}
        except ValueError:
            b = {}
        url = urllib.parse.urlsplit(path)
        q = dict(urllib.parse.parse_qsl(url.query))
        p = PREFIX.sub("", re.sub(r"/{2,}", "/", url.path))
        if log.isEnabledFor(logging.DEBUG):  # matchserver.py -v; str() of a big upload takes 100+ ms
            log.debug("gmc: %s %s %s %s", method, p, q, str(b)[:300])
        started = time.monotonic()
        try:
            return self.route(method, p, q, b, me, session)
        except Exception:  # noqa: BLE001 - one bad request must not stop the service
            log.exception("gmc %s %s from %s", method, path, me)
            return 500, {"error": "server"}
        finally:
            # The game waits 15 s for a reply (then asks twice more, then says the server is not
            # available): a request near that is worth knowing about.
            took = time.monotonic() - started
            if took >= SLOW_REQUEST_SECONDS:
                log.warning("gmc: slow request (%.1f s) %s %s from %s", took, method, p, me)

    def identify_request(self, headers, ip, conn=None):
        """The request's player: its ticket. Games before 0.22 sent the ticket on a connection's first
        request only (online/client/gm-connected/league_transport.cpp now adds it to every request start), and the proxy keeps a
        connection open: a ticketless request is the player whose ticket last came on that connection
        (`conn`, ip:port), for CONN_IDENTITY_SECONDS after that ticket. Only a ticket renews it, so a
        ticket that expired or a banned account loses the connection too. Without `conn` there is no
        fallback: by address alone, everyone behind one address was that player for hours."""
        me = self.identify(headers, ip)
        now = time.time()
        if me is not None:
            if conn:
                if len(self._by_conn) > MAX_CONNS:
                    self._by_conn = {c: v for c, v in self._by_conn.items() if now - v[1] < CONN_IDENTITY_SECONDS}
                known = self._by_conn.get(conn)
                self._by_conn[conn] = (me, now)
                if self.name_of is not None and (known is None or known[0] != me):
                    log.info("gmc: %s is %d", self.name_of(headers), me)  # the other lines name players by XUID only
            return me
        seen = self._by_conn.get(conn) if conn else None
        if seen and now - seen[1] < CONN_IDENTITY_SECONDS:
            return seen[0]
        return None

    # --- the endpoints ---------------------------------------------------------------------------
    def route(self, method, p, q, b, me, session=""):
        if p == "protected/global/yeartunable":
            return 200, {"values": LEAGUE_LENGTHS, "defaultvalue": DEFAULT_LEAGUE_LENGTH}
        if p == "protected/global/TemplateTeamMetaInfo":
            # Every reply's records sit under the descriptor's root container (here an array).
            return 200, {"templateteammetadata": self.team_meta(b, me)}
        if p == "global/competition/list":
            gmc_advance.back_in_menus(self, me)
            return 200, {"competition": self.leagues(me, q.get("memberOnly") == "true")}
        if p == "protected/global/competition/add":
            league = self.create(b, me)
            return (200, {"competitionId": league}) if league is not None else (403, {"error": "no more leagues"})
        m = re.match(r"protected/competition/(\d+)/(.*)$", p)
        if not m:
            return 200, {}
        league, rest = int(m.group(1)), m.group(2)
        if league == 0:  # no league yet: Team Select shows the template's teams
            return self.template_route(rest, q, b, me)
        with self.store.tx() as db:
            return gmc_advance.league_request(self, db, league, rest, q, b, me, session)

    def template_route(self, rest, q, b, me):
        tpl = self.template_for(me)
        if rest == "team/info":
            ids = set(b.get("listTeamId") or [])
            return 200, {"teams": [{k: v for k, v in t.items() if k != "roster"} for t in tpl["teams"] if not ids or t["teamId"] in ids]}
        m = re.match(r"team/(-?\d+)/players$", rest)
        if m:
            return 200, {"players": org_page(tpl["players"], int(m.group(1)), q)}
        return 200, {}

    def leagues(self, me, member_only):
        with self.store.tx() as db:
            if member_only:
                rows = db.execute("SELECT l.info FROM gmc_leagues l JOIN gmc_members m ON m.league = l.id "
                                  "WHERE m.persona = ? AND json_extract(m.doc, '$.role') IS NOT 'pending'",
                                  (me,)).fetchall()
            else:  # Search Leagues: the leagues the player was invited to first
                rows = db.execute("SELECT l.info FROM gmc_leagues l LEFT JOIN gmc_invites i "
                                  "ON i.league = l.id AND i.persona = ? ORDER BY i.at IS NULL, i.at DESC, l.id",
                                  (me,)).fetchall()
        return [json.loads(r[0]) for r in rows]

    def default_states(self):
        """A new league's states for the template: DEFAULT_STATES, with a 32-team template's counts and keys
        (STATES_32)."""
        states = dict(DEFAULT_STATES)
        if self.nhl_teams() == 32:
            states.update(STATES_32)
        return states

    def create(self, b, me):
        """A new league, its creator its commissioner; None (refused) for a name that is not a short text
        or a player already the commissioner of MAX_LEAGUES_EACH (each is megabytes on the disk the accounts
        share, made under the lock every league waits on; delete_league and drop_unused free a place)."""
        name = b.get("name", "") if isinstance(b, dict) else None
        if not isinstance(name, str) or len(name) > MAX_LEAGUE_NAME:
            log.info("gmc: league from %d refused: its name is not a text of %d at most", me, MAX_LEAGUE_NAME)
            return None
        custom = self.custom.template(me)
        tpl = custom or self.template()
        with self.store.tx() as db:
            mine = sum(1 for (doc,) in db.execute("SELECT doc FROM gmc_members WHERE persona = ?", (me,))
                       if json.loads(doc).get("role") == "commish")
            if mine >= MAX_LEAGUES_EACH:
                log.info("gmc: league from %d refused: already the commissioner of %d", me, mine)
                return None
            made = time.time()
            cur = db.execute("INSERT INTO gmc_leagues (info, settings, created, advanced) VALUES ('{}', '{}', ?, ?)",
                             (made, made))
            league = cur.lastrowid
            settings = dict(b.get("settings") or {}, competitionId=league)
            info = {"name": name, "creationDate": time.strftime("%Y-%m-%d"), "competitionId": league,
                    "mbrs": 1, "teams": tpl.get("nhlTeams", 30), "season": 0}
            db.execute("UPDATE gmc_leagues SET info = ?, settings = ? WHERE id = ?",
                       (json.dumps(info), json.dumps(settings), league))
            member = {"competitionid": league, "id": 1, "teamid": b.get("teamid", 0), "personaid": me,
                      "countcpugamestarted": 0, "countcpugameended": 0, "counthumangamestarted": 0,
                      "counthumangameended": 0, "role": "commish"}
            db.execute("INSERT INTO gmc_members VALUES (?, ?, ?)", (league, me, json.dumps(member)))
            self.fill_league(db, league, tpl)
            if custom is not None:  # its rights are the roster's: the official template's repair is not for it
                db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'ahlrights')", (league,))
        log.info("gmc: league %d %r created by %d%s", league, b.get("name"), me,
                 f" (custom roster {self.custom.info(me)['name']!r})" if custom is not None else "")
        return league

    def fill_league(self, db, league, tpl=None):
        """A league's states and records as the template (`tpl`, else the official one) starts them (the
        schedule is made on the first schedule/list)."""
        tpl = tpl or self.template()
        db.executemany("INSERT OR REPLACE INTO gmc_states VALUES (?, ?, ?, ?)",
                       [(league, t, tier, v) for (t, tier), v in self.default_states().items()])
        for name, records in tpl.items():
            if name == "schedule" or not isinstance(records, list):
                continue
            coll = TEMPLATE_COLLECTIONS.get(name, name)
            rows = [(league, coll, doc_key(coll, d, i), json.dumps(d, ensure_ascii=False))
                    for i, d in enumerate(records)]
            db.executemany("INSERT OR REPLACE INTO gmc_docs VALUES (?, ?, ?, ?)", rows)
            self.store.cache.pop((league, coll), None)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'years')", (league,))

    def restart_for_template(self):
        """Leagues made with a 30-team template when the template has 32 (a game with 32 NHL teams cannot
        run them: their AHL keys, team counts and draft picks are the old ones): each starts again from the
        template's first day, with its name, settings, GMs and their teams (NHL keys 0-29 are the same),
        invites and news kept; its season so far (results, trades, signings, mail) is gone. Run at start,
        once per league. Returns the leagues restarted."""
        teams = self.nhl_teams()
        if teams != 32:
            return []
        done = []
        with self.store.tx() as db:
            for league, info in db.execute("SELECT id, info FROM gmc_leagues").fetchall():
                info = json.loads(info)
                if info.get("teams", 30) == teams:
                    continue
                news = db.execute("SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'newsItems'",
                                  (league,)).fetchall()
                for table in ("gmc_states", "gmc_docs", "gmc_tick_docs", "gmc_tick_states", "gmc_tick_info",
                              "gmc_fixes"):
                    db.execute(f"DELETE FROM {table} WHERE league = ?", (league,))
                self.fill_league(db, league)
                db.executemany("INSERT OR REPLACE INTO gmc_docs VALUES (?, 'newsItems', ?, ?)",
                               [(league, k, d) for k, d in news])
                # the first period and date, as the game's Create League screen posts them for a new league
                # (update, states/update): entering a league does not, and the old season's period would stay
                info = {k: v for k, v in info.items() if not k.startswith("tick")}
                info.update(FIRST_PERIOD, teams=teams, season=0)
                db.execute("INSERT OR REPLACE INTO gmc_states VALUES (?, 0, 0, ?)", (league, day_number(game_date(2015, 8, 25))))
                db.execute("UPDATE gmc_leagues SET info = ? WHERE id = ?", (json.dumps(info), league))
                for coll in list(self.store.cache):
                    if coll[0] == league:
                        self.store.cache.pop(coll, None)
                done.append(league)
        if done:
            log.warning("gmc: %d leagues restarted with %d NHL teams: %s", len(done), teams, done)
        return done

    def team_meta(self, b, me=None):
        """Team Select's summary of each NHL team (the template the player's league would start from)."""
        tpl = self.template_for(me) if me is not None else self.template()
        by_team = {}
        for pl in tpl["players"]:
            by_team.setdefault(pl["bio"]["teamID"], []).append(pl)
        teams = {t["teamId"]: t for t in tpl["teams"]}
        out = []
        for t in tpl["teams"][:tpl.get("nhlTeams", 30)]:
            aff = teams.get(t.get("ahlAffiliate", -1))
            out.append(team_summary(t, by_team.get(t["teamId"], []), aff, by_team.get(aff["teamId"], []) if aff else []))
        return out

    # --- the schedule ------------------------------------------------------------------------------
    def make_schedule(self, db, league, year):
        """The regular season starting in `year` (the template's games; months from August on are
        `year`, the rest the next year)."""
        self.clear_schedule(db, league)
        games = []
        for n, g in enumerate(self.template().get("schedule", [])):
            games.append(dict(g, year=year if g["month"] >= SEASON_FIRST_MONTH else year + 1, status=0,
                              competitionId=league, gameId=n))
        self.put_games(db, league, games)
        log.info("gmc: league %d schedule for %d: %d games", league, year, len(games))

    def clear_schedule(self, db, league):
        """No games, and no played games' results: those are by game id (gamestats), and a new schedule's
        ids start at 0 again, so last season's results made this season's box scores "already in"."""
        for coll in ("schedule", "gamestats"):
            db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", (league, coll))
            self.store.cache.pop((league, coll), None)

    def put_games(self, db, league, games):
        rows = [(league, str(g["gameId"]), json.dumps(g)) for g in games]
        db.executemany("INSERT OR REPLACE INTO gmc_docs VALUES (?, 'schedule', ?, ?)", rows)
        self.cached_put(league, "schedule", ((key, g) for (_, key, _), g in zip(rows, games)))

    def games(self, db, league):
        return sorted(self.docs(db, league, "schedule"), key=lambda g: (g["year"], g["month"], g["day"], g["gameId"]))

    def schedule_route(self, db, league, rest, q, b):
        if rest == "list":
            games = self.games(db, league)
            if not games and "startYear" in q:
                self.make_schedule(db, league, int(q["startYear"]))
                games = self.games(db, league)
            if "startYear" in q:
                lo = (int(q["startYear"]), int(q.get("startMonth", 0)), int(q.get("startDay", 0)))
                hi = (int(q.get("endYear", 9999)), int(q.get("endMonth", 11)), int(q.get("endDay", 31)))
                games = [g for g in games if lo <= (g["year"], g["month"], g["day"]) <= hi]
            return 200, {"schedule": games}
        m = re.match(r"gen/year/(\d+)$", rest)
        if m:
            self.make_schedule(db, league, int(m.group(1)))
            return 200, {}
        if rest == "delete":
            self.clear_schedule(db, league)
            return 200, {}
        m = re.match(r"update/game/(\d+)/status/(\d+)$", rest)
        if m:
            row = db.execute("SELECT doc FROM gmc_docs WHERE league = ? AND coll = 'schedule' AND key = ?",
                             (league, m.group(1))).fetchone()
            if row:
                g = json.loads(row[0])
                g["status"] = int(m.group(2))
                self.put_games(db, league, [g])
            return 200, {}
        if rest.startswith("add/game") or rest == "update/game":
            items = b.get("schedule") if isinstance(b, dict) else None
            items = items if isinstance(items, list) else [b] if isinstance(b, dict) and b else []
            current = self.docs(db, league, "schedule")
            known = {g["gameId"] for g in current}
            # The game sends the season's schedule (each game with gameId 0) once a season starts:
            # a game already here (the same day, teams, league and round) keeps its id.
            same = {game_slot(g): g["gameId"] for g in current}
            nxt = max(known, default=-1) + 1
            out = []
            for g in items:
                if rest == "update/game" and (g.get("homeTeamId", 0) < 0 or g.get("awayTeamId", 0) < 0):
                    # As a season starts the game updates one it no longer has: teams -16 and -16, gameId 0, the rest
                    # stale memory. Stored, it took the place of the new season's first game.
                    log.info("gmc: league %d schedule/%s: a game without teams, not stored", league, rest)
                    continue
                g = dict(g, competitionId=league)
                if rest.startswith("add/game"):
                    if game_slot(g) in same:
                        g["gameId"] = same[game_slot(g)]
                    elif g.get("gameId") is None or g.get("gameId", -1) < 0 or g["gameId"] in known:
                        g["gameId"] = nxt
                    nxt = max(nxt, g["gameId"] + 1)  # the first game onto an empty schedule keeps its id 0
                    same[game_slot(g)] = g["gameId"]
                    known.add(g["gameId"])
                out.append(g)
            self.put_games(db, league, out)
            return 200, {"schedule": out} if rest.startswith("add/game") else {}
        log.info("gmc: unhandled schedule/%s %s", rest, q)
        return 200, {}

    def doc_map(self, db, league, coll):
        """The collection's records by stored key (shared, parsed once: callers copy before
        changing one)."""
        key = (league, coll)
        self.store.used(league)
        if key not in self.store.cache:
            rows = db.execute("SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = ?", (league, coll)).fetchall()
            # One parse for the collection: its records then share their field names' strings (parsed
            # one by one, a league's players took 52 MB instead of 22).
            docs = json.loads("[" + ",".join(d for _, d in rows) + "]")
            if coll == "players":
                for p in docs:
                    refresh_skater(p)
            self.store.cache[key] = dict(zip((k for k, _ in rows), docs))
        return self.store.cache[key]

    def docs(self, db, league, coll):
        """The collection's records (shared: callers copy before changing one)."""
        return list(self.doc_map(db, league, coll).values())

    def log_keys(self, db, league, coll):
        """A log's stored keys ("#0", "#1", ...), the oldest record first. The table gives them as text ("#10" before
        "#9")."""
        return sorted(self.doc_map(db, league, coll), key=lambda k: (int(k[1:]) if k[1:].isdecimal() else -1, k))

    def delete_keys(self, db, league, coll, keys):
        """Records deleted from the table and from the collection's parsed copy."""
        db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?", [(league, coll, k) for k in keys])
        cached = self.store.cache.get((league, coll), {})
        for k in keys:
            cached.pop(k, None)

    def cached_put(self, league, coll, keyed):
        """Records just written ((stored key, record) pairs) into the collection's parsed copy."""
        cached = self.store.cache.get((league, coll))
        if cached is not None:
            for key, doc in keyed:
                cached[key] = doc

    def injured(self, db, league):
        """The league's players who cannot play now (an injury with days left)."""
        return {p["bio"]["playerId"] for p in self.docs(db, league, "players")
                if p["bio"].get("injuryDaysLeft", 0) > 0 and not p["bio"].get("isInjuryPlayable")}

    def positions(self, db, league):
        """Each of the league's players' bio position (0 C, 1 LW, 2 RW, 3 D, 4 G)."""
        return {p["bio"]["playerId"]: p["bio"].get("position") for p in self.docs(db, league, "players")}

    def stamped_news(self, db, league, items, me):
        """News as the game posts it has no id, sender or time (newsItemId 0, senderId -1, a
        creation date of 0s): the service gives each its own id, the poster and the time."""
        top = max((d.get("newsItemId", 0) for d in self.docs(db, league, "newsItems")), default=0)
        now = datetime.datetime.now(datetime.timezone.utc)
        out = []
        for i, x in enumerate(items):
            x = dict(x)
            if not x.get("newsItemId"):
                x["newsItemId"] = top + 1 + i
            if x.get("senderId", -1) == -1 and me and x.get("msgtype") != 5:
                x["senderId"] = me
            if not x.get("creationYear"):
                # the game counts the month and the day from 0 (3 Nov showed as 4/12)
                x.update(creationYear=now.year, creationMonth=now.month - 1, creationDay=now.day - 1,
                         creationHour=now.hour, creationMinute=now.minute, creationSecond=now.second)
            out.append(x)
        return out

    def put(self, db, league, coll, items):
        if not items:
            return
        if coll in ROOT_IDS and ROOT_IDS[coll] is None:
            # a log (mail, news): each record a new key "#n" past the last one; past the count, a record added
            # after a deletion took the key of one still there and replaced it (a mail lost for every one read)
            n = 1 + db.execute("SELECT COALESCE(MAX(CAST(SUBSTR(key, 2) AS INTEGER)), -1) FROM gmc_docs "
                               "WHERE league = ? AND coll = ? AND key LIKE '#%'", (league, coll)).fetchone()[0]
        else:
            n = db.execute("SELECT COUNT(*) FROM gmc_docs WHERE league = ? AND coll = ?", (league, coll)).fetchone()[0]
        if coll == "players":
            items = [dict(p) for p in items]
            for p in items:
                refresh_skater(p)
        keys = [doc_key(coll, d, n + i) for i, d in enumerate(items)]
        db.executemany("INSERT OR REPLACE INTO gmc_docs VALUES (?, ?, ?, ?)",
                       [(league, coll, k, json.dumps(d, ensure_ascii=False)) for k, d in zip(keys, items)])
        self.cached_put(league, coll, zip(keys, items))

    def fix_years(self, db, league):
        """A league made before the years were fixed: its players' and draft picks' years as the game reads
        them (YEAR_FIXES), once."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'years'", (league,)).fetchone():
            return
        n = 0
        for table in ("gmc_docs", "gmc_tick_docs"):
            for coll, fix in YEAR_FIXES.items():
                rows = db.execute(f"SELECT key, doc FROM {table} WHERE league = ? AND coll = ?", (league, coll)).fetchall()
                out = []
                for key, doc in rows:
                    d = json.loads(doc)
                    if fix(d):
                        out.append((json.dumps(d, ensure_ascii=False), league, coll, key))
                db.executemany(f"UPDATE {table} SET doc = ? WHERE league = ? AND coll = ? AND key = ?", out)
                n += len(out)
                self.store.cache.pop((league, coll), None)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'years')", (league,))
        if n:
            log.info("gmc: league %d: years of %d records fixed", league, n)

    def fix_free_agents(self, db, league):
        """The league's free agent pool (the freeagent records: what each unsigned player asks for, and
        whether he is still available), once. EA's template had one; ours had none, and Free Agents
        listed nobody. The game keeps it from then on: it reprices the records as it advances, marks a
        signed player's record signed (availableStatus 0) and deletes the ones CPU teams sign."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'freeagents'", (league,)).fetchone():
            return
        if not self.docs(db, league, "freeagent"):
            pool = [p for p in self.docs(db, league, "players")
                    if p["bio"].get("contStatus") == UNSIGNED and signable(p["bio"])]
            pool.sort(key=overall, reverse=True)
            year = self.season_year(db, league)
            self.put(db, league, "freeagent", [free_agent_record(p, league, n, year) for n, p in enumerate(pool)])
            log.info("gmc: league %d: %d free agents", league, len(pool))
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'freeagents')", (league,))

    def season_year(self, db, league):
        """The year the league's season began in: the game keeps it in state 13, else by the league's day (state 0; the
        season turns over in July)."""
        states = dict(db.execute("SELECT type, value FROM gmc_states WHERE league = ? AND type IN (0, 13) AND tier = 0",
                                 (league,)))
        year, day = states.get(13), states.get(0)
        if isinstance(year, int) and year >= SEASON_YEAR:
            return year
        if not isinstance(day, int) or day <= 0:
            return SEASON_YEAR
        try:
            d = datetime.date(1900, 1, 1) + datetime.timedelta(days=day)
        except OverflowError:
            return SEASON_YEAR
        return d.year - (d.month < 7)

    def add_free_agents(self, db, league, players):
        """A pool record for each of `players` that is a free agent and has none. The pool is made once, and
        the game never adds to it: a player it releases as it advances (a team over the 50-contract limit
        lets AHL players go) or one a CPU team signed (his record deleted) and let go was missing from Free
        Agents. Returns how many records were made."""
        have = {r.get("playerId") for r in self.docs(db, league, "freeagent")}
        new = [p for p in players if p["bio"].get("playerId") not in have
               and p["bio"].get("contStatus") == UNSIGNED and signable(p["bio"])]
        if not new:
            return 0
        new.sort(key=overall, reverse=True)
        year = self.season_year(db, league)
        self.put(db, league, "freeagent", [free_agent_record(p, league, len(have) + n, year) for n, p in enumerate(new)])
        return len(new)

    def fix_released_free_agents(self, db, league):
        """Pool records for the players released before add_free_agents ran on player updates, once."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'releasedfreeagents'", (league,)).fetchone():
            return
        n = self.add_free_agents(db, league, self.docs(db, league, "players"))
        if n:
            log.info("gmc: league %d: %d released players added to the free agent pool", league, n)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'releasedfreeagents')", (league,))

    def fix_free_agent_kinds(self, db, league):
        """A pool made before its records said a player's position and status as the game reads them
        (free_agent_record), once: posType and rightSideFlag from the player's position (every forward was a
        centre: the C tab listed them all, the LW tab the defencemen, the D tab the goalies), and an unsigned
        player's restrictedStatus -1 (0 listed every free agent as an RFA and none as a UFA)."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'freeagentkinds'", (league,)).fetchone():
            return
        players = self.doc_map(db, league, "players")
        fixed = []
        for rec in self.docs(db, league, "freeagent"):
            p = players.get(str(rec.get("playerId")))
            if p is None:
                continue
            b = p["bio"]
            kind = free_agent_kind(b)
            if rec.get("restrictedStatus") == 0 and b.get("contStatus") == UNSIGNED:
                kind["restrictedStatus"] = UNSIGNED
            else:
                kind.pop("restrictedStatus")
            if any(rec.get(k) != v for k, v in kind.items()):
                fixed.append(dict(rec, **kind))
        self.put(db, league, "freeagent", fixed)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'freeagentkinds')", (league,))
        if fixed:
            log.info("gmc: league %d: %d free agent records' position and status fixed", league, len(fixed))

    def fix_draftable(self, db, league):
        """Players still marked draftable whom the coming draft's class leaves out for good (not_draftable),
        once: no longer draftable, and their undrafted rookie records and scout visits gone (the Scouting Report
        showed a blank row for either)."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'draftable'", (league,)).fetchone():
            return
        year = self.coming_draft(db, league)
        fixed = [] if year is None else [dict(p, bio=dict(p["bio"], isDraftable=0))
                                         for p in self.docs(db, league, "players") if not_draftable(p["bio"], year)]
        self.put(db, league, "players", fixed)
        gone = {p["bio"]["playerId"] for p in fixed}
        for coll, field in (("rookies", "playerId"), ("scoutvisit", "playerid")):
            keys = [k for k, d in self.doc_map(db, league, coll).items()
                    if d.get(field) in gone and d.get("draftTeam", -1) < 0]
            if keys:
                self.store.cache.pop((league, coll), None)
                db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?",
                               [(league, coll, k) for k in keys])
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'draftable')", (league,))
        if fixed:
            log.info("gmc: league %d: %d players no longer draftable", league, len(fixed))

    def fix_junior_teams(self, db, league):
        """CHL players' junior clubs (bio juniorTeam) as the roster's clubs, once (roster_junior_team)."""
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'juniorteams'", (league,)).fetchone():
            return
        fixed = [dict(p, bio=dict(p["bio"], juniorTeam=roster_junior_team(p["bio"])))
                 for p in self.docs(db, league, "players") if roster_junior_team(p["bio"]) != p["bio"].get("juniorTeam")]
        self.put(db, league, "players", fixed)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'juniorteams')", (league,))
        if fixed:
            log.info("gmc: league %d: %d players' junior clubs fixed", league, len(fixed))

    def fix_ahl_rights(self, db, league):
        """Restore lost rights only with an unchanged signed deal, no free-agent history, and the same
        organisation or the template roster club. Later seasons cannot prove a player was never released or re-signed: leave them alone.
        An active advance must finish or restore before this repair, so rollback cannot undo its marker.
        """
        if db.execute("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = 'ahlrights'", (league,)).fetchone():
            return
        tpl = self.template()
        if not tpl.get("ahlRights") or db.execute("SELECT 1 FROM gmc_tick_info WHERE league = ?", (league,)).fetchone():
            return
        info = json.loads(db.execute("SELECT info FROM gmc_leagues WHERE id = ?", (league,)).fetchone()[0])
        fields = ("contCurrVal", "contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way",
                  "contNeedsEntryLevel", "contMultiYear", "contStatus")
        by_world = collections.defaultdict(list)
        for p in tpl.get("players", []):
            if p["bio"].get("worldPlayerID", -1) >= 0:
                by_world[p["bio"]["worldPlayerID"]].append(p["bio"])
        teams = {t["teamId"]: t for t in self.docs(db, league, "teams")}
        pool = {r.get("playerId") for r in self.docs(db, league, "freeagent")}
        fixed, skipped = [], 0
        for p in self.docs(db, league, "players"):
            b = p["bio"]
            matches = by_world.get(b.get("worldPlayerID"), [])
            if b.get("proTeamID") != -1 or len(matches) != 1:
                continue
            source = matches[0]
            parent, club = source.get("proTeamID", -1), b.get("teamID", -1)
            if not 0 <= parent < tpl.get("nhlTeams", 30):
                continue
            own = (source.get("teamID", -1), parent, teams.get(parent, {}).get("ahlAffiliate", -2))
            if (info.get("season") != 0 or b.get("playerId") in pool or b.get("contStatus") not in (0, 1)
                    or any(f not in b or f not in source or b[f] != source[f] for f in fields)
                    or club not in own):
                skipped += 1
                continue
            fixed.append(dict(p, bio=dict(b, **{f: source[f] for f in fields}, proTeamID=parent)))
        self.put(db, league, "players", fixed)
        db.execute("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'ahlrights')", (league,))
        log.info("gmc: league %d: NHL rights restored for %d players, %d left unchanged by safety guards",
                 league, len(fixed), skipped)

    def league_route(self, db, league, rest, q, b, me):
        row = db.execute("SELECT info, settings FROM gmc_leagues WHERE id = ?", (league,)).fetchone()
        if row is None:
            return 404, {"error": "no such league"}
        mine = db.execute("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", (league, me)).fetchone()
        role = json.loads(mine[0]).get("role") if mine else None
        if role in (None, "pending") and writes(rest, b) and not re.fullmatch(r"member/-?\d+/join", rest):
            log.info("gmc: league %d %s from %d refused: not a member", league, rest, me)
            return 403, {"error": "not a member of this league"}
        if role not in (None, "pending") and self.note_seen(db, league, me) and role == "commish":
            gmc_voting.commissioner_back(self, db, league)
        if role != "commish" and self.commish_only(db, league, rest, me):
            log.info("gmc: league %d %s from %d refused: not its commissioner", league, rest, me)
            return 403, {"error": "commissioner only"}
        self.fix_years(db, league)
        self.fix_ahl_rights(db, league)
        self.fix_free_agents(db, league)
        self.fix_free_agent_kinds(db, league)
        self.fix_released_free_agents(db, league)
        self.fix_draftable(db, league)
        self.fix_junior_teams(db, league)
        info, settings = json.loads(row[0]), json.loads(row[1])
        expanded = info.get("teams") == 32
        gmc_repair.league(self, db, league, expanded)
        day = self.today(db, league, info)
        if isinstance(day, int):
            gmc_repair.fix_injuries(self, db, league, day)
        if rest == "info":
            return 200, {"competition": info}
        if rest == "update":
            info.update({k: v for k, v in b.items() if k != "competitionId"})
            db.execute("UPDATE gmc_leagues SET info = ? WHERE id = ?", (json.dumps(info), league))
            self.set_today(db, league, info)
            return 200, {}
        if rest == "settings/info":
            return 200, settings
        if rest == "settings/update":
            settings.update(b.get("settings") or b)
            db.execute("UPDATE gmc_leagues SET settings = ? WHERE id = ?", (json.dumps(settings), league))
            return 200, {}
        if rest == "creationcomplete":
            return 200, {}
        if rest in ("team/roster/update", "team/roster/org/update") or re.fullmatch(r"team/\d+/roster(/update)?", rest) and b:
            return self.roster_update(db, league, b)
        if rest == "team/roster":  # every asked team's roster
            ids = b.get("listTeamId") or []
            teams = {t["teamId"]: t for t in self.docs(db, league, "teams")}
            for i in ids:
                self.store.moves.read(league, i, me)
            hurt, where = self.injured(db, league), self.positions(db, league)
            return 200, {"rosters": [served_roster(teams[i]["roster"], hurt, where)
                                     for i in ids if i in teams and "roster" in teams[i]]}
        m = re.match(r"team/(\d+)/roster$", rest)
        if m:
            self.store.moves.read(league, int(m.group(1)), me)
            team = next((t for t in self.docs(db, league, "teams") if t["teamId"] == int(m.group(1))), None)
            return 200, served_roster((team or {}).get("roster", {}), self.injured(db, league), self.positions(db, league))
        if rest == "teamstrategy/list":
            ids = set(b.get("listTeamId") or [])
            # A Build an AI File upload also stores that screen's own fields; listed, they make the game fail to
            # read the reply, so no game with that team can start.
            screen = ("name", "iscustomstrategyvalid", "iscpugameAllowed")
            return 200, {"teamstrategy": [dict({k: v for k, v in st.items() if k not in screen}, competitionId=league)
                                          for st in self.docs(db, league, "strategies")
                                          if not ids or st["teamId"] in ids]}
        if rest == "arena/info":
            ids = b.get("arenaIds")
            if ids is None and "arenaId" in q:
                ids = [int(q["arenaId"])]
            arenas = {a["arenaid"]: a for a in self.docs(db, league, "arenas")}
            if "arenaId" in q:  # one arena: the record alone (the game rejected it in a list)
                return 200, arenas.get(int(q["arenaId"]), {})
            return 200, {"arenas": [arenas[i] for i in ids or arenas if i in arenas]}
        if rest.startswith("schedule/"):
            return self.schedule_route(db, league, rest[len("schedule/"):], q, b)
        if rest == "states/list":
            want = b.get("states") or []
            if want:
                out = []
                for s in want:
                    r = db.execute("SELECT value FROM gmc_states WHERE league = ? AND type = ? AND tier = ?",
                                   (league, s.get("type"), s.get("tier"))).fetchone()
                    if r is not None:
                        out.append({"value": r[0], "type": s.get("type"), "tier": s.get("tier")})
            else:
                out = [{"value": v, "type": t, "tier": r} for t, r, v in db.execute(
                    "SELECT type, tier, value FROM gmc_states WHERE league = ?", (league,))]
            return 200, {"states": out}
        if rest == "states/update":
            db.executemany("INSERT OR REPLACE INTO gmc_states VALUES (?, ?, ?, ?)",
                           [(league, s.get("type"), s.get("tier"), s.get("value", 0)) for s in b.get("states") or []])
            return 200, {}
        if rest.startswith("member/"):
            return self.member_route(db, league, rest, q, b, me, info)
        if rest == "team/info":
            ids = set(b.get("listTeamId") or [])
            # Without the rosters (team/<id>/roster has them): the game reads a reply into a 50 KB buffer.
            teams = [{k: v for k, v in t.items() if k != "roster"} for t in self.docs(db, league, "teams")
                     if not ids or t.get("teamId") in ids]
            return 200, {"teams": sorted(teams, key=lambda t: t["teamId"])}
        # "Enable CPU and Sim Games vs. Your Team": the game reads the setting before it flips it, and gives up
        # (the menu just closes) when the reply has no record.
        m = re.fullmatch(r"team/(\d+)/teamsettings/(info|update)", rest)
        if m:
            team = int(m.group(1))
            if m.group(2) == "update":
                if not any(x.get("personaid") == me and (x.get("teamid") == team or x.get("role") == "commish")
                           for x in self.members(db, league)):
                    return 403, {"error": "not this team's GM"}
                allowed = bool((b or {}).get("iscpugameAllowed"))
                self.put(db, league, "teamsettings",
                         [{"competitionId": league, "teamId": team, "iscpugameAllowed": allowed}])
                log.info("gmc: league %d: team %d CPU games %s", league, team, "allowed" if allowed else "off")
                return 200, {}
            saved = self.doc_map(db, league, "teamsettings").get(m.group(1)) or {}
            return 200, {"competitionId": league, "teamId": team, "iscpugameAllowed": bool(saved.get("iscpugameAllowed"))}
        # "Build an AI File": the team's strategy. The game loads the screen from teambyaisettings/info and saves
        # it from teambyaisettings/update (the same fields teamstrategy/list serves, stored in `strategies`);
        # unanswered, the upload was never stored nor served and the screen opened on defaults every time.
        m = re.fullmatch(r"team/(\d+)/teambyaisettings/(info|update)", rest)
        if m:
            team = int(m.group(1))
            if m.group(2) == "update":
                if not any(x.get("personaid") == me and (x.get("teamid") == team or x.get("role") == "commish")
                           for x in self.members(db, league)):
                    return 403, {"error": "not this team's GM"}
                self.put(db, league, "strategies", [dict(b or {}, teamId=team, competitionId=league)])
                log.info("gmc: league %d: team %d saved its Build Your AI strategy", league, team)
                return 200, {}
            saved = self.doc_map(db, league, "strategies").get(m.group(1)) or {}
            return 200, dict(saved, competitionId=league) if saved else {}
        m = re.fullmatch(r"team/(\d+)/update", rest)
        if m and isinstance(b, dict):
            # a team's record as the game keeps it (in the playoffs, its finalists' "playoff" rounds): its numbers. Its
            # names come back with the trademark signs lost (DALLAS STARS\ufffd), so the stored text stays.
            team = self.doc_map(db, league, "teams").get(m.group(1))
            if team is not None:
                self.put(db, league, "teams", [dict(team, **{k: v for k, v in b.items()
                                                             if isinstance(v, int) and k in team and k != "teamId"})])
            return 200, {}
        m = re.match(r"team/(-?\d+)/players$", rest)
        if m:
            return 200, {"players": org_page(self.docs(db, league, "players"), int(m.group(1)), q)}
        if rest == "injury/update":  # the game's own end-of-tick request for its injuries: unanswered, none healed
            day = self.today(db, league, info)
            if isinstance(day, int):
                self.heal_injuries(db, league, day)
            return 200, {}
        if rest.startswith("player/"):
            return self.player_route(db, league, rest, q, b)
        if rest.startswith("stats/") or "/boxscore/" in rest:
            return self.stats_route(db, league, rest, q, b)
        if rest.startswith(("trades/", "waiver/")) or rest == "rfaoffer/add" or rest.endswith("/processtick"):
            return self.trade_route(db, league, rest, q, b, me)
        if rest.startswith("awards/"):
            return self.awards_route(db, league, rest, q, b)
        if rest == "freeagent/topranked/list":  # the hub's Top Free Agents: names and overalls only, read into 10 KB
            best = sorted((p for p in self.docs(db, league, "players") if p["bio"].get("contStatus") == UNSIGNED
                           and p["bio"].get("teamID", -1) < 0 and signable(p["bio"])), key=overall, reverse=True)
            return 200, {"freeagents": [{"firstname": p["bio"].get("firstname", ""), "lastname": p["bio"].get("lastname", ""),
                                         "overallRtg": overall(p)} for p in best[:TOP_FREE_AGENTS]]}
        if rest == "fa/list":
            return 200, {"players": self.free_agents(db, league, q)}
        if rest == "fa/resign/list":
            return 200, {"players": self.players_page(db, league, q, contract_year)}
        m = re.fullmatch(r"mailboxitem/(-?\d+)/delete", rest)
        if m:  # one item (the collection route took the id for a team and emptied the whole mailbox)
            return self.delete_mail(db, league, int(m.group(1)), me, role == "commish")
        if rest == "voting/becomecommissioner":
            return gmc_voting.ask(self, db, league, me)
        m = re.fullmatch(r"voting/(-?\d+)/approvecommissioner", rest)
        if m:
            return gmc_voting.approve(self, db, league, int(m.group(1)), me)
        if rest == "delete":  # Leave League by the only member: the game leaves to the menu, the league goes with him
            if any(x.get("role") != "pending" and x["personaid"] != me for x in self.members(db, league)):
                log.info("gmc: league %d delete from %d refused: it has other members", league, me)
                return 403, {"error": "not the last member"}
            self.store.drop_league(db, league)
            log.info("gmc: league %d deleted: %d was its last member", league, me)
            return 200, {}
        return self.collection_route(db, league, rest, q, b, me, role == "commish", expanded)

    def roster_update(self, db, league, b):
        """The GM's (or the advance's) rosters: {"teamIds": [...], "rosters": [...]} or one roster."""
        rosters = b.get("rosters") if isinstance(b.get("rosters"), list) else [b]
        ids = b.get("teamIds") or []
        teams = {t["teamId"]: t for t in self.docs(db, league, "teams")}
        who, changed = self.store.who, []
        for i, roster in enumerate(rosters):
            team = ids[i] if i < len(ids) else roster.get("teamId")
            if team not in teams or not isinstance(roster, dict):
                continue
            base = teams[team].get("roster", {})
            r = dict(base, teamId=team, **roster)
            was = gmc_advance.listed(base)
            gmc_advance.merge_unseen(self, db, league, team, was, r)
            if gmc_advance.advancing(db, league, who):
                if gmc_lines.has_gm(self.members(db, league), team):
                    where = self.positions(db, league)
                    gmc_lines.keep(base, r, lambda p: POSITION_GROUP.get(where.get(p)), slot_position, slot_unit,
                                   ROSTER_FIELDS)
            elif base.get("playerID"):
                gmc_lines.finish_swap(served_roster(base, self.injured(db, league), self.positions(db, league)), r)
            now = gmc_advance.listed(r)
            for p in now:
                if p not in was:
                    self.store.moves.note(league, team, p, True, who)
            for p in was:
                if p not in now:
                    self.store.moves.note(league, team, p, False, who)
            self.store.moves.read(league, team, who)
            changed.append(dict(teams[team], roster=r))
        self.put(db, league, "teams", changed)
        # a player sent down shows on his AHL team when the game did not post that team's roster itself
        posted, farms = {t["teamId"] for t in changed}, {}
        for player, farm, jersey in gmc_repair.send_down_unlisted(self, db, league, changed):
            if farm in posted or not isinstance(teams.get(farm, {}).get("roster"), dict):
                continue
            r = farms.setdefault(farm, dict(teams[farm]["roster"]))
            if gmc_advance.put_on(r, player, jersey):
                self.store.moves.note(league, farm, player, True, who)
        self.put(db, league, "teams", [dict(teams[farm], roster=r) for farm, r in farms.items()])
        return 200, {}

    def is_commish(self, db, league, me):
        row = db.execute("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", (league, me)).fetchone()
        return row is not None and json.loads(row[0]).get("role") == "commish"

    def commish_only(self, db, league, rest, me):
        """What only a commissioner's game asks: the league's info and settings, an advance (and the new
        season's schedule and the retirements and resets it makes), approving a join or a trade, removing
        or moving another member. A GM may leave and move himself, but not make himself commissioner.
        A whole collection's deleteall is checked where it is done (collection_route)."""
        if rest in ("update", "delete", "settings/update", "schedule/delete", "player/delete", "stats/game/delete",
                    "stats/player/periodType/latest/delete") or rest.startswith(("tickprocessing/", "schedule/gen/")):
            return True
        if re.fullmatch(r"(?:member|trades)/-?\d+/approve", rest):
            return True
        m = re.fullmatch(r"member/(-?\d+)/(?:delete|team/-?\d+/update/role/(\w+))", rest)
        if m:
            target = next((x for x in self.members(db, league) if x["id"] == int(m.group(1))), None)
            return target is not None and (target.get("personaid") != me or m.group(2) == "commish")
        return False

    # --- free agents -------------------------------------------------------------------------------
    def free_agents(self, db, league, q):
        """fa/list?ufa=-1&rfa=2&firstResult=&maxResults=: one page of the league's free agents, the
        players whose contract status (bio contStatus) is one of the two asked for (-1: unsigned, 2:
        restricted), by player id. Every Free Agents screen and the trade screens' free agents read
        this (the game pages it until a page comes back short); unanswered, they were all empty.
        An unsigned player a team holds the rights to (a drafted prospect: proTeamID) or one the Entry Draft
        can still pick (isDraftable) is nobody's to sign: they were listed, every team's unsigned prospects
        open to all (an RFA is listed: his team keeps his rights and may match)."""
        wanted = {int(v) for k, v in q.items() if k in ("ufa", "rfa") and re.fullmatch(r"-?\d+", v)}
        return self.players_page(db, league, q, lambda b: b.get("contStatus") in wanted and signable(b))

    def players_page(self, db, league, q, takes):
        """One page of the league's players whose bio `takes`, by player id. The game asks for the next page until
        one comes back short."""
        mine = sorted((p for p in self.docs(db, league, "players") if takes(p["bio"])), key=lambda p: p["bio"]["playerId"])
        first = int(q.get("firstResult", 0))
        return [served_player(p) for p in mine[first:first + int(q.get("maxResults", 100))]]

    # --- trades --------------------------------------------------------------------------------------
    # A trade is a mailbox item ({..., locString TXT_UNICORN_TRADE, metaData: a JSON list of the
    # traded items {teamid (the team giving it), playerid, draftRound, draftYear, draftTeam, itemType
    # (1 a player, 2 a draft pick), cpuTrade, retainedSal}}). trades/cpu/add: one the CPU team took
    # ("your new players will arrive during the next game period"); trades/add: one offered to
    # another GM (trades/<id>/accept, a commissioner's trades/<id>/approve). An advance asks the
    # service to process the accepted ones (mailboxitem/processtick with trade_gm_accept among its
    # types): they become trade_accept, which the advance then lists and carries out itself. Left
    # unanswered, no trade ever went through. A waiver is the same shape (waiver/add, locString
    # TXT_UNICORN_WAIVER, the game posts it at the end of a tick): it goes into the mailbox of the
    # member the game named (the commissioner), of the type the game's own processtick lists
    # (waiver_request). It was unhandled, so no waiver ever reached a mailbox. A GM claims one with
    # waiver/<id>/accept: a claim mail from him (waiver_accept), which the advance's waiver step carries
    # out. It was unhandled, so no claim ever reached an advance (player report 2026-12-20).
    def trade_route(self, db, league, rest, q, b, me):
        if rest.endswith("/processtick"):
            if rest == "mailboxitem/processtick":
                self.process_mail(db, league, set(b.get("listString") or []) if isinstance(b, dict) else set())
            return 200, {}
        m = re.fullmatch(r"trades(/cpu(?:/user|/cpu)?)?/add", rest)
        if m:
            base = dict(b) if isinstance(b, dict) else {}
            everyone = self.members(db, league)
            kind = TRADE_REQUEST
            advance = self.store.advancing(db, league) and self.is_commish(db, league, me)
            if not advance and m.group(1) in (None, "/cpu"):
                base["senderId"] = self.mail_sender(db, league, me)
            if m.group(1) is None:  # to the GM of the one other team in it: the member the game named, if that is who he is
                to = gmc_mailbox.asked(everyone, base, me)
                if to is None:
                    log.info("gmc: league %d trade from %d refused: not between his team and its recipient's", league, me)
                    return 403, {"error": "not your trade"}
                base["recipientId"] = to
            elif m.group(1) == "/cpu":  # with a CPU team: agreed as it is made. One that takes from another GM is an offer
                mine, teams = gmc_mailbox.team_of(everyone, me), gmc_mailbox.trade_teams(base)
                his = gmc_mailbox.giving(base)
                if not advance and (his is None or mine not in his or len(his) > 2):
                    log.info("gmc: league %d trade from %d refused: not his team's", league, me)
                    return 403, {"error": "not your trade"}
                to = gmc_mailbox.offer_to(everyone, teams - {mine})
                if to is not None and not advance:
                    base["recipientId"] = to
                else:
                    kind = TRADE_ACCEPTED
            elif m.group(1):
                # The advance's own trades for CPU teams. These name teams, not members: senderId the CPU team,
                # recipientId the other one, whose GM is asked. The newest offer of a CPU team replaces its last.
                if not self.is_commish(db, league, me):
                    log.info("gmc: league %d %s from %d refused: not its commissioner", league, rest, me)
                    return 403, {"error": "commissioner only"}
                from_, to = as_id(base.get("senderId")), as_id(base.get("recipientId"))
                gm = gmc_mailbox.offer_to(everyone, [to]) if rest == "trades/cpu/user/add" and to is not None else None
                base.update(senderId=NO_MEMBER, recipientId=NO_MEMBER if gm is None else gm)
                if gm is None:
                    kind = TRADE_ACCEPTED
                else:
                    self.delete_keys(db, league, "mailBoxItem", [
                        k for k, d in self.doc_map(db, league, "mailBoxItem").items()
                        if gmc_mailbox.is_offer(d) and d.get("senderId") == NO_MEMBER
                        and d.get("metaData") != base.get("metaData") and {from_, to} <= gmc_mailbox.trade_teams(d)])
            held = self.repeated_mail(db, league, base, me, kind)
            if held is not None:
                log.info("gmc: league %d trade %s from %s posted again: the one held", league,
                         held.get("mailBoxItemId"), me)
                return 200, mail_answer(held)
            item = self.new_mail(db, league, base, me, kind)
            log.info("gmc: league %d trade %d (%s) from %s: %s", league, item["mailBoxItemId"],
                     item["mailBoxItemType"], me, item.get("metaData"))
            return 200, mail_answer(item)
        if rest == "rfaoffer/add":
            # An offer sheet for a restricted free agent; its terms are the rfas records. It was unhandled, so the
            # player's GM never heard of it and no advance settled it.
            base = dict(b) if isinstance(b, dict) else {}
            if not (self.store.advancing(db, league) and self.is_commish(db, league, me)):
                everyone = self.members(db, league)
                mine = gmc_mailbox.team_of(everyone, me)
                if mine < 0 or gmc_mailbox.giving(base, "offerteamid") != {mine}:
                    log.info("gmc: league %d offer sheet from %d refused: not his team's", league, me)
                    return 403, {"error": "not your offer"}
                base["senderId"] = self.mail_sender(db, league, me)
                # the GM who may match it is the one who runs the player's team; a CPU team's, the advance answers
                players = [as_id(p.get("playerid")) for p in gmc_mailbox.meta(base)]
                p = self.doc_map(db, league, "players").get(str(players[0])) if len(players) == 1 else None
                team = as_id(p["bio"].get("proTeamID", -1)) if p else None
                if team is None or team < 0 or team == mine:
                    log.info("gmc: league %d offer sheet from %d refused: no other team's player %s", league, me, players)
                    return 403, {"error": "not a player to offer to"}
                gms = [x["id"] for x in gmc_mailbox.active(everyone) if as_id(x.get("teamid")) == team]
                if as_id(base.get("recipientId")) not in gms:
                    base["recipientId"] = gms[0] if gms else -1
            to = as_id(base.get("recipientId"))
            to_gm = to is not None and to >= 0
            base["recipientType"] = "gm" if to_gm else "commish"
            held = self.repeated_mail(db, league, base, me, RFA_OFFER)
            if held is not None:
                return 200, mail_answer(held)
            item = self.new_mail(db, league, base, me, RFA_OFFER)
            if to_gm:
                self.new_mail(db, league, dict(base, recipientType="commish"), me, RFA_OFFER)
            log.info("gmc: league %d offer sheet %d from %s: %s", league, item["mailBoxItemId"], me, item.get("metaData"))
            return 200, mail_answer(item)
        m = re.fullmatch(r"waiver/add", rest)
        if m:
            base = b if isinstance(b, dict) else {}
            if not self.is_commish(db, league, me):
                everyone = self.members(db, league)
                mine = gmc_mailbox.team_of(everyone, me)
                teams = gmc_mailbox.giving(base)
                if mine < 0 or teams != {mine}:
                    # Pregame cleanup (sub_82A281C8) can send a waiver for the CPU opponent. A 403
                    # aborts game setup. Acknowledge it without putting anyone up for claims.
                    cpu = gmc_mailbox.cpu_waiver(everyone, base) if mine >= 0 and teams else None
                    if cpu is not None:
                        team, player = cpu
                        p = self.doc_map(db, league, "players").get(str(player))
                        if p and p["bio"].get("proTeamID") == team:
                            log.info("gmc: league %d ignored pregame waiver from %d for CPU team %d, player %d",
                                     league, me, team, player)
                            return 200, {}
                    log.info("gmc: league %d waiver from %d refused: not his team's player", league, me)
                    return 403, {"error": "not your player"}
            held = self.repeated_mail(db, league, base, me, WAIVER_REQUEST)
            if held is not None:
                return 200, mail_answer(held)
            item = self.new_mail(db, league, base, me, WAIVER_REQUEST)
            log.info("gmc: league %d waiver mail %d from %s: %s", league, item["mailBoxItemId"],
                     me, item.get("metaData"))
            return 200, mail_answer(item)
        m = re.fullmatch(r"waiver/(-?\d+)/accept", rest)
        if m:
            waiver = self.mail_by_id(db, league, int(m.group(1)))
            if waiver is None or waiver.get("mailBoxItemType") != WAIVER_REQUEST:
                log.info("gmc: league %d claim on waiver %s from %s: no such waiver", league, m.group(1), me)
                return 404, {"error": "no such waiver"}
            claimer = next((x for x in self.members(db, league) if x["personaid"] == me
                            and x.get("role") != "pending" and isinstance(x.get("teamid"), int) and x["teamid"] >= 0), None)
            if claimer is None:
                log.info("gmc: league %d claim on waiver %s from %s refused: no team", league, m.group(1), me)
                return 403, {"error": "no team"}
            held = any(d.get("mailBoxItemType") == WAIVER_CLAIM and d.get("senderId") == claimer["id"]
                       and d.get("metaData") == waiver.get("metaData") for d in self.docs(db, league, "mailBoxItem"))
            if not held:
                claim = self.new_mail(db, league, {
                    "mailBoxItemId": -1, "locString": waiver.get("locString", ""), "senderType": "",
                    "senderId": claimer["id"], "recipientType": "", "recipientId": claimer["id"], "status": "read",
                    "metaData": waiver.get("metaData", "")}, me, WAIVER_CLAIM)
                log.info("gmc: league %d waiver %s claimed by %s (team %s): claim %d", league, m.group(1), me,
                         claimer.get("teamid"), claim["mailBoxItemId"])
            return 200, {}
        m = re.fullmatch(r"trades/(-?\d+)/(accept|approve)", rest)
        if m:
            # An offer, or a trade already accepted: one withdrawn, turned down or carried out is no trade to accept (the
            # answer was 200, and the game then posted its own copy of it, which the next advance carried out).
            item = self.mail_by_id(db, league, int(m.group(1)))
            if item is None or not gmc_mailbox.is_offer(item) and item.get("mailBoxItemType") != TRADE_ACCEPTED:
                log.info("gmc: league %d trade %s %s from %s refused: no such trade", league, m.group(1), m.group(2), me)
                return 404, {"error": "no such trade"}
            if m.group(2) == "accept" and not gmc_mailbox.may_accept(self.members(db, league), item, me):
                # only the GM the offer went to accepts it (the sender accepted his own offers for the other GM)
                log.info("gmc: league %d trade %s accept from %s refused: not its recipient", league, m.group(1), me)
                return 403, {"error": "not your trade"}
            accepted = dict(item, mailBoxItemType=TRADE_ACCEPTED)
            if m.group(2) == "accept":
                # a new notice for the commissioner, who may turn it down before the advance: the hub only
                # fetches unread mail, and the GM who accepted had read it
                accepted["status"] = "unread"
            self.replace_mail(db, league, accepted)
            log.info("gmc: league %d trade %s %sed", league, m.group(1), m.group(2))
            return 200, {}
        log.info("gmc: unhandled %s %s %s", rest, q, str(b)[:200])
        return 200, {}

    def awards_route(self, db, league, rest, q, b):
        """A season's awards, which the commissioner's game posts at its end (awards/<player|team>/add, one record
        each) and Stats Central > Awards lists (awards/<kind>/list, ?awardId=&year=, &count=true; or
        awards/team/awardId/<a>/year/<y>/list). The reply's records sit under "awards" (sub_8319C048)."""
        m = re.fullmatch(r"awards/(player|team)/add", rest)
        if m:
            coll = AWARD_COLLS[m.group(1)]
            items = b.get("awards") if isinstance(b, dict) and isinstance(b.get("awards"), list) else [b]
            items = [x for x in items if isinstance(x, dict) and "awardId" in x]
            known = self.doc_map(db, league, coll)
            top = max((d.get("leagueAwardId", 0) for d in known.values()), default=0)
            out = []
            for x in items:
                old = known.get(doc_key(coll, x, 0))
                if old is not None:
                    award_id = old["leagueAwardId"]
                else:
                    top += 1
                    award_id = top
                out.append(dict(x, competitionId=league, leagueAwardId=award_id))
            self.put(db, league, coll, out)
            return 200, {}
        m = re.fullmatch(r"awards/(player|team)(?:/awardId/(-?\d+)/year/(-?\d+))?/list", rest)
        if m:
            award, year = m.group(2) or q.get("awardId"), m.group(3) or q.get("year")
            out = sorted((d for d in self.docs(db, league, AWARD_COLLS[m.group(1)])
                          if (award is None or d.get("awardId") == int(award)) and (year is None or d.get("year") == int(year))),
                         key=lambda d: d.get("year", 0))
            # when they no longer fit the game's buffer, the oldest seasons' go
            out = sorted(out[len(out) - newest_that_fit("awards", out):], key=lambda d: d.get("leagueAwardId", 0))
            if q.get("count") == "true":
                return 200, {"number": len(out)}
            return 200, {"awards": out} if out else {}
        log.info("gmc: unhandled %s %s %s", rest, q, str(b)[:200])
        return 200, {}

    def delete_mail(self, db, league, mail_id, me, commish):
        """mailboxitem/<id>/delete: one member's delete (gmc_mailbox.mail_delete)."""
        item = self.mail_by_id(db, league, mail_id)
        what = gmc_mailbox.mail_delete(self, db, league, item, me, commish) if item is not None else "delete"
        if what == "refuse":
            trade = gmc_mailbox.is_offer(item) or item.get("mailBoxItemType") == TRADE_ACCEPTED
            log.info("gmc: league %d mail %d delete from %d refused: not his mail", league, mail_id, me)
            return 403, {"error": "not your trade" if trade else "not your mail"}
        if what == "reject":
            # the advance never carries it out, and its two GMs get the game's own reject mail
            self.replace_mail(db, league, dict(item, mailBoxItemType=TRADE_COMMISH_REJECT, status="unread"))
            log.info("gmc: league %d trade %d turned down by the commissioner %d", league, mail_id, me)
        if what == "hide":
            db.execute("INSERT OR IGNORE INTO gmc_mail_hidden VALUES (?, ?, ?)", (league, mail_id, me))
        if what != "delete":
            return 200, {}
        request = self.join_request(db, league, mail_id)
        if request is not None:  # declined: the asker is no longer waiting in the league
            if not commish:
                return 403, {"error": "commissioner only"}
            who = request.get("senderId")
            row = db.execute("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", (league, who)).fetchone()
            if row and json.loads(row[0]).get("role") == "pending":
                db.execute("DELETE FROM gmc_members WHERE league = ? AND persona = ?", (league, who))
                log.info("gmc: league %d: %d declined %d", league, me, who)
        # an offer sheet the advance settled is no longer the GM's to match
        settled = item if item is not None and gmc_mailbox.for_advance(item) else None
        self.store.note_id(db, league, "mail", self.mail_top(db, league))  # a deleted mail's id is not given again
        self.delete_keys(db, league, "mailBoxItem", [
            k for k, d in self.doc_map(db, league, "mailBoxItem").items() if d.get("mailBoxItemId") == mail_id
            or settled is not None and d.get("mailBoxItemType") == RFA_OFFER and d.get("metaData") == settled.get("metaData")])
        db.execute("DELETE FROM gmc_mail_hidden WHERE league = ? AND mail = ?", (league, mail_id))
        db.execute("DELETE FROM gmc_votes WHERE league = ? AND mail = ?", (league, mail_id))
        return 200, {}

    def mail_top(self, db, league):
        """The highest mail id the league holds."""
        return max((as_id(d.get("mailBoxItemId")) or 0 for d in self.docs(db, league, "mailBoxItem")), default=0)

    def mail_by_id(self, db, league, item_id):
        return next((d for d in self.docs(db, league, "mailBoxItem") if d.get("mailBoxItemId") == item_id), None)

    def replace_mail(self, db, league, item):
        """A changed mailbox item, stored in its place (the mailbox is a log: put() adds a record)."""
        mail = self.doc_map(db, league, "mailBoxItem")
        key = next((k for k, d in mail.items() if d.get("mailBoxItemId") == item.get("mailBoxItemId")), None)
        if key is None:
            self.put(db, league, "mailBoxItem", [item])
            return
        db.execute("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'mailBoxItem' AND key = ?",
                   (json.dumps(item, ensure_ascii=False), league, key))
        mail[key] = item

    def mail_sender(self, db, league, me):
        """The sender a new mail from me names: his member id (the mailbox names a sender by it; a persona showed
        "Unknown User"), else the persona."""
        return next((x["id"] for x in self.members(db, league)
                     if x["personaid"] == me and x.get("role") != "pending"), me)

    def repeated_mail(self, db, league, base, me, kind):
        """The mail base would make, already held: the game's retry of an add it read as failed."""
        if not me:
            return None
        sender = as_id(base.get("senderId"))
        if sender in (None, -1):
            sender = self.mail_sender(db, league, me)
        now = time.time()
        for d in reversed(self.docs(db, league, "mailBoxItem")):
            at = sent_at(d)
            if (d.get("mailBoxItemType") == kind and d.get("senderId") == sender
                    and d.get("recipientId") == base.get("recipientId") and d.get("metaData") == base.get("metaData")
                    and (kind != RFA_OFFER or d.get("recipientType") == base.get("recipientType"))
                    and at is not None and abs(now - at) <= MAIL_REPEAT_SECONDS):
                return d
        return None

    def new_mail(self, db, league, item, me, kind):
        """A new mailbox item: its own id, this league's, the time now, the asker as its sender, unread (the
        hub only fetches mail through mailboxitem/list?status=unread: an empty status never showed)."""
        mail_id = self.store.next_id(db, league, "mail", self.mail_top(db, league))
        item = dict(item, mailBoxItemType=kind, competitionId=league, mailBoxItemId=mail_id)
        item.update(sent_now())
        if item.get("senderId", -1) == -1 and me:
            item["senderId"] = self.mail_sender(db, league, me)
        if not item.get("status"):
            item["status"] = "unread"
        self.put(db, league, "mailBoxItem", [item])
        return item

    def process_mail(self, db, league, kinds):
        """mailboxitem/processtick: the accepted trades become trade_accept (the advance lists those and
        moves the players). Contract offers need nothing: the advance decides them, signs the player
        and marks his free agent record signed (availableStatus 0) itself.

        The advance's waiver step (each day of it) lists the waivers and the claims, moves each claimed player,
        then asks this with both types (sub_83170E78): a claim kept would be carried out again the next day. The
        waivers stay: the game deletes one itself once its player has left the team."""
        if WAIVER_CLAIM in kinds:
            mail = self.doc_map(db, league, "mailBoxItem")
            gone = [k for k, d in mail.items() if d.get("mailBoxItemType") == WAIVER_CLAIM]
            db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = 'mailBoxItem' AND key = ?",
                           [(league, k) for k in gone])
            for k in gone:
                del mail[k]
            if gone:
                log.info("gmc: league %d %d waiver claims processed", league, len(gone))
        if TRADE_ACCEPTED not in kinds:
            return
        done = [dict(d, mailBoxItemType=TRADE_DONE) for d in self.docs(db, league, "mailBoxItem")
                if d.get("mailBoxItemType") == TRADE_ACCEPTED]
        for d in done:
            self.replace_mail(db, league, d)
            log.info("gmc: league %d trade %d goes through", league, d["mailBoxItemId"])

    def set_today(self, db, league, info):
        """The league's date (state 0: a day number) is the start of its current period: a GM
        Connected game leaves it to the server (it writes -1). An advance moves the period on, and
        the game then plays the new period from that date."""
        if "tickStartYear" not in info:
            return
        today = day_number(game_date(info["tickStartYear"], info["tickStartMonth"], info["tickStartDay"]))
        db.execute("INSERT OR REPLACE INTO gmc_states VALUES (?, 0, 0, ?)", (league, today))

    # --- members -----------------------------------------------------------------------------------
    # A member: {competitionid, id, teamid (-1 none), personaid (the player's XUID), the game
    # counts, role ("commish", "gm", "member", "pending" while a join request waits)}.
    def members(self, db, league):
        return [json.loads(r[0]) for r in db.execute("SELECT doc FROM gmc_members WHERE league = ?", (league,))]

    def save_member(self, db, league, member):
        db.execute("INSERT OR REPLACE INTO gmc_members VALUES (?, ?, ?)",
                   (league, member["personaid"], json.dumps(member)))

    def recount(self, db, league, info):
        info["mbrs"] = sum(1 for m in self.members(db, league) if m.get("role") != "pending")
        db.execute("UPDATE gmc_leagues SET info = ? WHERE id = ?", (json.dumps(info), league))

    @staticmethod
    def as_seen(members):
        """Members as the game reads them: a commissioner who runs a team is listed twice, as the
        commissioner and as that team's GM (the game's roles are one each: as "commish" alone the
        creator could not play his team's games, as "gm" alone he could not advance the league)."""
        out = []
        for m in members:
            out.append(m)
            if m.get("role") == "commish" and m.get("teamid", -1) >= 0:
                out.append(dict(m, role="gm"))
        return out

    def member_route(self, db, league, rest, q, b, me, info):
        members = self.members(db, league)
        by_id = {m["id"]: m for m in members}
        members = self.as_seen(members)
        if rest == "member/list":
            role = q.get("role")
            # A team's member is also listed as a "player": League Members takes each row's member id from that
            # record (without one it asks member/-1/info and offers nothing), and offers Kick and Leave only when
            # the role=player query for the member's team returns exactly one record. A team two members ran
            # (joins before one GM a team) keeps a "player" record for each in the plain list, and the
            # role=player query returns one a team (its lowest id), so both can be kicked.
            players = [dict(x, role="player") for x in by_id.values()
                       if x.get("role") != "pending" and x.get("teamid", -1) >= 0]
            if role == "player":
                members, teams_listed = [], set()
                for x in sorted(players, key=lambda x: x["id"]):
                    if x["teamid"] not in teams_listed:
                        teams_listed.add(x["teamid"])
                        members.append(x)
            elif role:
                members = [m for m in members if m.get("role") == role]
            else:  # a join request is the commissioner's mail until he accepts it
                members = [m for m in members if m.get("role") != "pending"] + players
            if "teamId" in q:
                members = [m for m in members if m.get("teamid") == int(q["teamId"])]
            return 200, {"member": members}
        if rest == "member/info":
            # The player's own records, the commissioner's last: the game takes its rights from
            # the last (with "gm" last Advance Schedule Period was greyed out) and its team menus
            # from a "gm" one (with "commish" alone GM Options, Make Trade, ... were gone).
            mine = [m for m in members if m.get("personaid") == me]
            return 200, {"member": sorted(mine, key=lambda m: m.get("role") == "commish")}
        m = re.match(r"member/(-?\d+)/info$", rest)
        if m:
            who = int(m.group(1))
            return 200, {"member": [x for x in members if who in (x["id"], x.get("personaid"))]}
        m = re.match(r"member/(-?\d+)/join$", rest)
        if m:
            # member/<team>/join: the team the player asks to be a GM of (-1: none)
            mine = next((x for x in members if x.get("personaid") == me), None)
            if mine is None:
                team = int(m.group(1))
                # only a member's invite lets a player straight in (a team can have several GMs); anyone else
                # asks the commissioner
                open_to_me = self.invited(db, league, me)
                new_id = self.store.next_id(db, league, "member", max(by_id, default=0))
                mine = {"competitionid": league, "id": new_id, "teamid": team, "personaid": me,
                        "countcpugamestarted": 0, "countcpugameended": 0, "counthumangamestarted": 0,
                        "counthumangameended": 0, "role": "gm" if open_to_me else "pending"}
                self.save_member(db, league, mine)
                self.recount(db, league, info)
                if not open_to_me:
                    self.join_mail(db, league, me, team)
                log.info("gmc: %d joined league %d (%s)", me, league, mine["role"])
            elif mine.get("role") == "pending":
                # asked again: a request from before 0.32.9 had no mail, so the commissioner gets one now
                self.join_mail(db, league, me, mine.get("teamid", -1))
            return 200, {"member": [mine]}
        m = re.match(r"member/(-?\d+)/approve$", rest)
        request = self.join_request(db, league, int(m.group(1))) if m else None
        if request is not None:  # the game approves a join request by its mail's id
            who = request.get("senderId")
            self.drop_join_mails(db, league, who)
            waiting = next((x for x in by_id.values() if x.get("personaid") == who and x.get("role") == "pending"), None)
            if waiting is not None:
                self.save_member(db, league, dict(waiting, role="gm"))
                self.recount(db, league, info)
                log.info("gmc: league %d: %d accepted %d", league, me, who)
            return 200, {}
        if m:
            # Only a waiting member without a mail is approved by his own id: a repeated approve names a mail that is
            # gone, whose id can be another member's (it made the commissioner a GM, and the league had none).
            target = by_id.get(int(m.group(1)), {})
            if target.get("role") == "pending" and not any(
                    d.get("mailBoxItemType") == JOIN_MAIL and d.get("senderId") == target["personaid"]
                    for d in self.docs(db, league, "mailBoxItem")):
                self.save_member(db, league, dict(target, role="gm"))
                self.recount(db, league, info)
            else:
                log.info("gmc: league %d approve %s from %d: no such join request", league, m.group(1), me)
            return 200, {}
        m = re.match(r"member/(-?\d+)/delete$", rest)
        if m and int(m.group(1)) in by_id:
            who = by_id[int(m.group(1))]["personaid"]
            self.store.note_id(db, league, "member", max(by_id))  # his id is not given again
            db.execute("DELETE FROM gmc_members WHERE league = ? AND persona = ?", (league, who))
            # kicked or gone: an old invite must not let him straight back in
            db.execute("DELETE FROM gmc_invites WHERE league = ? AND persona = ?", (league, who))
            self.drop_join_mails(db, league, who)
            gmc_mailbox.member_gone(self, db, league, by_id[int(m.group(1))])
            self.recount(db, league, info)
            log.info("gmc: league %d: %d left (by %d)", league, who, me)
            return 200, {}
        m = re.match(r"member/(-?\d+)/team/(-?\d+)/update/role/(\w+)$", rest)
        if m and int(m.group(1)) in by_id:
            target = dict(by_id[int(m.group(1))], teamid=int(m.group(2)), role=m.group(3))
            self.save_member(db, league, target)
            return 200, {}
        # A GM's game started or ended (member -1: the one asking), vs the CPU or a GM.
        m = re.match(r"member/(-?\d+)/team/(-?\d+)/isCpugame/(\w+)/game(Started|Ended)/update$", rest)
        if m:
            who = int(m.group(1))
            target = by_id.get(who) if who >= 0 else next((x for x in members if x.get("personaid") == me), None)
            if target is not None:
                key = f"count{'cpu' if m.group(3).lower() == 'true' else 'human'}game{m.group(4).lower()}"
                self.save_member(db, league, dict(target, **{key: target.get(key, 0) + 1}))
            return 200, {}
        log.info("gmc: unhandled %s %s %s", rest, q, str(b)[:200])
        return 200, {}

    def note_seen(self, db, league, me):
        """Whether it was written down now: nothing was heard of him for an hour or more."""
        now = time.time()
        if not db.execute("SELECT 1 FROM gmc_seen WHERE league = ? AND persona = ? AND at > ?",
                          (league, me, now - SEEN_EVERY)).fetchone():
            db.execute("INSERT OR REPLACE INTO gmc_seen VALUES (?, ?, ?)", (league, me, now))
            return True
        return False

    def join_mail(self, db, league, me, team):
        """A join request in the commissioner's mailbox: the game shows it with the team (metaData) the sender
        asked for, and its Accept sends member/<mailBoxItemId>/approve."""
        commish = next((m for m in self.members(db, league) if m.get("role") == "commish"), {})
        item = {"mailBoxItemId": -1, "locString": "TXT_JOIN_REQUEST", "senderType": "member", "senderId": me,
                "recipientType": "commish", "recipientId": commish.get("personaid", -1), "status": "unread",
                "metaData": str(team)}
        self.drop_join_mails(db, league, me)
        self.new_mail(db, league, item, me, JOIN_MAIL)

    def join_request(self, db, league, mail_id):
        return next((d for d in self.docs(db, league, "mailBoxItem")
                     if d.get("mailBoxItemId") == mail_id and d.get("mailBoxItemType") == JOIN_MAIL), None)

    def drop_join_mails(self, db, league, who):
        mail = self.doc_map(db, league, "mailBoxItem")
        gone = [k for k, d in mail.items() if d.get("mailBoxItemType") == JOIN_MAIL and d.get("senderId") == who]
        db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = 'mailBoxItem' AND key = ?",
                       [(league, k) for k in gone])
        for k in gone:
            del mail[k]

    # --- the league's days (an advance: gmc_advance.py) --------------------------------------------
    def heal_injuries(self, db, league, today):
        """Injuries end on their end date. The advance counts an injured player's injuryDaysLeft down only now and
        then (prod 2026-12-08: in league 70, 41 of 49 injured players were past their imsInjuryStatusEndDate and
        still out; one was out 20+ games for an 8-day injury), so each advance's end heals the players whose injury
        ended by today and trims the others' days left to their end date (never lengthening the game's count)."""
        changed, healed = [], 0
        for p in self.docs(db, league, "players"):
            b = p.get("bio") or {}
            left = b.get("injuryDaysLeft") or 0
            if not isinstance(left, int) or left <= 0:
                continue
            end = b.get("imsInjuryStatusEndDate") or 0
            if end <= 0:
                if (b.get("injuryDate") or 0) <= 0:
                    continue
                end = b["injuryDate"] + (b.get("injuryOrigDays") or 0)
            to_end = end - today
            if to_end >= left:
                continue
            if to_end <= 0:
                b = dict(b, **{k: 0 for k in HEALTHY_INJURY})
                healed += 1
            else:
                b = dict(b, injuryDaysLeft=to_end)
            changed.append(dict(p, bio=b))
        if changed:
            self.put(db, league, "players", changed)
            log.info("gmc: league %d day %d: %d injured players back, %d with fewer days left", league, today, healed,
                     len(changed) - healed)

    def today(self, db, league, info):
        """The league's date (state 0), else its period's start; None when it has neither."""
        row = db.execute("SELECT value FROM gmc_states WHERE league = ? AND type = 0 AND tier = 0", (league,)).fetchone()
        if row and row[0] > 0:
            return row[0]
        if "tickStartYear" in info:
            return day_number(game_date(info["tickStartYear"], info["tickStartMonth"], info["tickStartDay"]))
        return None

    # --- stats -----------------------------------------------------------------------------------
    def leaders(self, db, league, kind, period, year, org, q):
        """The hub's leader tabs (the game's GetPlayerStats, sub_8312D0E0): the players ranked by the stat the
        request's minimum is on, best first. The game reads exactly `playerId` and `value`; another key fails
        the reply. The minimum is not applied: it is the last value of the game's previous list, so last
        season's would empty the new season's tabs."""
        stat = "wins" if "withWins" in q else next(
            (s for k, s in (("minGoals", "goals"), ("minAssists", "assists"), ("minPoints", "points")) if k in q), "games")
        line_type = 0 if kind == "goalie" else 1
        lines = {}  # a traded player has a line per team; the one with the most games holds his season totals
        for d in self.docs(db, league, "playerstats"):
            if (d.get("periodType"), d.get("type"), d.get("year"), d.get("league")) == (period, line_type, year, org):
                old = lines.get(d.get("playerId"))
                if old is None or d.get("games", 0) >= old.get("games", 0):
                    lines[d.get("playerId")] = d
        ranked = sorted((-d.get(stat, 0), d.get("games", 0), pid) for pid, d in lines.items() if d.get(stat, 0) > 0)
        if "maxRanked" in q:
            ranked = ranked[:max(0, int(q["maxRanked"]))]
        return {"stats": [{"playerId": pid, "value": -v} for v, _, pid in ranked]} if ranked else {}

    # A played or simulated game's box score (periodType/<season|playoffs>/game/<id>/boxscore/update)
    # carries both teams' updated season lines and the players' lines: they replace the stored
    # ones, and the stats lists read them back ({"stats": [...]}).
    def stats_route(self, db, league, rest, q, b):
        m = re.match(r"periodType/(\w+)/game/(\d+)/boxscore/update$", rest)
        if m:
            period, game = m.group(1), int(m.group(2))
            # Every copy in a played game sends its box score, each with the season lines it worked
            # out: the second one counted the game again (league 69, 2026-11-17: one loss to Dallas
            # left both teams' lines at two games, goals and shots doubled). A game keeps its first.
            result = b.get("gameresult") if isinstance(b, dict) else None
            if isinstance(result, dict) and str(result.get("gameid", game)) in self.doc_map(db, league, "gamestats"):
                log.info("gmc: league %d game %s: box score already in, this copy's ignored", league,
                         result.get("gameid", game))
                return 200, {}
            teams, players = [], []
            for key, value in (b.items() if isinstance(b, dict) else []):
                if key.endswith("teamstats") and isinstance(value, dict):
                    teams.append(dict(value, periodType=period))
                elif key.endswith("playerstats") or key.endswith("goaliestats"):
                    players += [dict(p, periodType=period) for p in value if isinstance(p, dict)]
                elif key == "gameresult" and isinstance(value, dict):
                    # The hub's stats/game/list says which games of the period were played.
                    record = {GAME_RESULT.get(k, k): v for k, v in value.items() if k != "id"}
                    self.put(db, league, "gamestats", [dict(record, gameId=value.get("gameid", game),
                                                            competitionid=league)])
                elif key in ("gamestats", "gamestat") and isinstance(value, (dict, list)):
                    for g in value if isinstance(value, list) else [value]:
                        self.put(db, league, "gamestats", [dict(g, gameId=g.get("gameId", game), competitionid=league)])
            self.put(db, league, "teamstats", teams)
            self.put(db, league, "playerstats", players)
            return 200, {}
        m = re.match(r"stats/team/key(?:/(\d+))?/periodType/(\w+)$", rest)
        if m:
            keys = [int(m.group(1))] if m.group(1) else (b.get("consoleKeys") or [])
            # a key is team x 150 + season x 6 + league: season 2's records (year 1) are keys + 6
            wanted = {(k // TEAM_STATS_KEY, k % TEAM_STATS_KEY // TEAM_STATS_SEASON, k % TEAM_STATS_SEASON)
                      for k in keys}
            out = [{k: v for k, v in d.items() if k != "periodType"} for d in self.docs(db, league, "teamstats")
                   if d.get("periodType") == m.group(2) and
                   (not wanted or (d.get("team_id"), d.get("year", 0), d.get("league", 0)) in wanted)]
            if m.group(1):  # one team (stats/team/key/<key>/...): its record alone, as for one arena
                return 200, out[0] if out else {}
            return 200, {"stats": out} if out else {}
        m = re.match(r"stats/player(?:/(\d+))?/periodType/(\w+)(?:/year/(-?\d+))?(?:/type/(\w+))?$", rest)
        if m:
            player, period, year = m.group(1), m.group(2), m.group(3)
            league_q = q.get("league")
            wanted = set(b.get("listPlayerId") or []) if isinstance(b, dict) else set()
            out = [d for d in self.docs(db, league, "playerstats") if d.get("periodType") == period
                   and (player is None or d.get("playerId") == int(player))
                   and (not wanted or d.get("playerId") in wanted)
                   and (year is None or d.get("year") == int(year))
                   and (league_q is None or d.get("league") == int(league_q))]
            if m.group(4) != "split":
                # A traded player has a line per team; his new team's has his season totals (the game posts
                # them so). A "single" or "aggregate" reply with more lines than players asked for was refused
                # (league service error 2: no game could be simmed).
                best = {}
                for d in out:
                    k = (d.get("playerId"), d.get("year"), d.get("league"), d.get("type"))
                    if k not in best or d.get("games", 0) >= best[k].get("games", 0):
                        best[k] = d
                out = list(best.values())
            out = [{k: v for k, v in d.items() if k != "periodType"} for d in out]
            if player is not None:  # one player: the record alone
                return 200, out[0] if out else {}
            return 200, {"stats": out} if out else {}
        m = re.match(r"stats/player/(skater|goalie)/periodType/(\w+)/year/(-?\d+)/league/(\d+)$", rest)
        if m:
            return 200, self.leaders(db, league, m.group(1), m.group(2), int(m.group(3)), int(m.group(4)), q)
        if rest == "stats/game/list":
            want = {g.get("gameId") for g in b.get("gamestats") or [] if isinstance(g, dict)}
            return 200, {"gamestats": [g for g in self.docs(db, league, "gamestats") if not want or g.get("gameId") in want]}
        if rest in ("stats/game/delete", "stats/player/periodType/latest/delete"):
            coll = "gamestats" if "game" in rest else "playerstats"
            db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", (league, coll))
            self.store.cache.pop((league, coll), None)
            return 200, {}
        log.info("gmc: unhandled %s %s", rest, q)
        return 200, {}

    # --- players ---------------------------------------------------------------------------------
    def add_players(self, db, league, records):
        """Players the game made (playerId 0, or no id: 65535 / -1): each the next free id (below 65535,
        the game's "no player"); ids it sent keep theirs. The ids in the records' order."""
        # The game sends a request again when it read no answer: the same new players are the ones already added.
        body = hashlib.sha256(json.dumps(records, ensure_ascii=False).encode("utf-8", "surrogatepass")).digest()
        who, now = self.store.who, time.time()
        last = self.store.added.get((league, who))
        if last is not None and last[0] == body and now - last[1] < MAIL_REPEAT_SECONDS:
            log.info("gmc: league %d: %d players from %d are already added", league, len(last[2]), who)
            return last[2]
        known = self.doc_map(db, league, "players")
        top = max((int(k) for k in known if k.isdigit()), default=0)
        ids, out = [], []
        for rec in records:
            if not isinstance(rec, dict) or not isinstance(rec.get("bio"), dict):
                continue
            pid = rec["bio"].get("playerId", 0)
            if not isinstance(pid, int) or not 0 < pid < NO_PLAYER:
                top += 1
                pid = top
                rec = dict(rec, bio=dict(rec["bio"], playerId=pid))
            ids.append(pid)
            out.append(rec)
        self.put_players(db, league, out)
        self.store.added[league, who] = (body, now, ids)
        return ids

    def put_players(self, db, league, records):
        """Add or update players (a record's sections replace the stored ones)."""
        known = self.doc_map(db, league, "players")  # stored by str(playerId) (doc_key)
        out, moved = [], []
        for rec in records:
            if not isinstance(rec, dict) or "playerId" not in rec.get("bio", {}):
                continue
            merged = dict(known.get(str(rec["bio"]["playerId"]), {}))
            for section, value in rec.items():
                if isinstance(value, dict):
                    old = merged.get(section, {})
                    value = dict(value)
                    # The game sends a player's overall as 0 (it works it out as it plays): the
                    # stored one stays (else every player read back 36 overall).
                    for k in OVERALLS:
                        if value.get(k) == 0 and old.get(k):
                            value[k] = old[k]
                    merged[section] = dict(old, **value)
                else:
                    merged[section] = value
            # a prospect the game makes or updates may carry a CHL club as a league key, as the template's did
            merged["bio"] = dict(merged["bio"], juniorTeam=roster_junior_team(merged["bio"]))
            pid = as_id(merged["bio"]["playerId"])
            was, now = (as_id(b.get("teamID", -1)) for b in (known.get(str(pid), {}).get("bio", {}), merged["bio"]))
            if was != now and pid is not None:
                was, now = -1 if was is None else was, -1 if now is None else now
                self.store.moves.note(league, was, pid, False, self.store.who)
                self.store.moves.note(league, now, pid, True, self.store.who)
                moved.append((pid, was, now, merged["bio"].get("jersey", 0)))
            out.append(merged)
        gmc_advance.follow(self, db, league, moved)
        self.put(db, league, "players", out)
        n = self.add_free_agents(db, league, out)
        if n:
            log.info("gmc: league %d: %d released players added to the free agent pool", league, n)
        return out

    def player_route(self, db, league, rest, q, b):
        m = re.match(r"player/(\d+)/info$", rest)
        if m:
            # by key (players are stored by str(playerId)): a draft class's prospects are asked for one by one
            rec = self.doc_map(db, league, "players").get(str(int(m.group(1))))
            out = served_player(rec) if rec else {}
            size = len(json.dumps(out, ensure_ascii=False, separators=(",", ":")).encode("utf-8", "surrogatepass"))
            if size >= PLAYER_BUFFER:
                log.warning("gmc: league %d player %d is %d bytes: a game before 0.33.16 cannot read him", league,
                            int(m.group(1)), size)
            return 200, out
        if re.match(r"player/[^/]+/add$", rest):
            # new players (a new season's prospects: playerId 0): each gets the next free id, and the game
            # reads the ids back in the order it sent them ({"playerIds": [...]}, LeaguePlayerInfoWriter)
            records = b.get("players") if isinstance(b.get("players"), list) else [b]
            return 200, {"playerIds": self.add_players(db, league, records)}
        if re.match(r"player/(\d+)/update$", rest):
            self.put_players(db, league, b.get("players") if isinstance(b.get("players"), list) else [b])
            return 200, {}
        if rest.startswith("player/update/"):
            self.put_players(db, league, b.get("players") or [])
            return 200, {}
        if rest == "player/delete":
            gone = {str(x) for x in b.get("listPlayerId") or []}
            if gone:
                self.store.cache.pop((league, "players"), None)
                db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = 'players' AND key = ?",
                               [(league, x) for x in gone])
                gmc_mailbox.players_gone(self, db, league, gone)
            return 200, {}
        m = re.fullmatch(r"player/contract/remaining/(\d+)/list", rest)
        if m:
            return 200, {"players": contract_remaining(self.docs(db, league, "players"), int(m.group(1)))}
        m = re.fullmatch(r"player/rookies/(\d+)/promoterookies", rest)
        if m:
            # During an advance this is *before* the last Set Draft Priority period.
            # The commissioner's game posts the picks itself on the following tick.
            if not self.store.advancing(db, league):
                self.run_draft(db, league, int(m.group(1)) + 1 - 1900)
            return 200, {}
        m = re.fullmatch(r"player/draftable/(\d+)", rest)
        if m:  # the Entry Draft's class (the year as the game keeps it, years since 1900): player ids
            return 200, {"players": [x["bio"]["playerId"] for x in draft_class(self.docs(db, league, "players"),
                                                                                int(m.group(1)))]}
        if rest == "player/injured/list":
            return 200, {"players": [injury_record(x["bio"]) for x in self.docs(db, league, "players")
                                     if x["bio"].get("injuryDaysLeft", 0) > 0 or x["bio"].get("imsInjuryStatus", 0)]}
        log.info("gmc: unhandled %s %s", rest, q)
        return 200, {}

    def finish_draft(self, db, league):
        """Expire the board only when the game actually assigned picks in this advance."""
        row = db.execute("""SELECT p.doc FROM gmc_tick_docs t JOIN gmc_docs p USING (league, coll, key)
                            WHERE t.league = ? AND t.coll = 'draftPick' AND p.doc != t.doc
                            AND json_extract(t.doc, '$.year') = json_extract(p.doc, '$.year')
                            AND json_extract(t.doc, '$.playerIndex') = -1
                            AND json_extract(p.doc, '$.playerIndex') >= 0 LIMIT 1""", (league,)).fetchone()
        if row:
            self.clear_draft_class(db, league, json.loads(row[0])["year"])

    def clear_draft_class(self, db, league, year):
        aged_out = [dict(p, bio=dict(p["bio"], isDraftable=0)) for p in self.docs(db, league, "players")
                    if not_draftable(p["bio"], year + 1)]
        self.put(db, league, "players", aged_out)
        db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = 'draftList'", (league,))
        self.store.cache.pop((league, "draftList"), None)

    def run_draft(self, db, league, year):
        """The Entry Draft of `year` (years since 1900), made by the service as EA's was: each pick in order
        (draftpick pickOverAll) takes the first player of its owner's draft list (draftlist: the game posts
        every team's, the CPU teams' too) still there, else the best of the class (draft_class). A drafted
        player: the owner's rights (proTeamID), draftTeam / draftYear / draftRound / draftPosition, no
        longer draftable. Made once (a pick with a player means it was)."""
        picks = [d for d in self.docs(db, league, "draftPick") if d.get("year") == year]
        if not picks or any(d.get("playerIndex", -1) >= 0 for d in picks):
            return []
        if not any(d.get("year") == year for d in self.docs(db, league, "draftOrder")):
            picks = self.standings_order(db, league, picks)  # nobody opened the order: worst team first
        picks.sort(key=lambda d: d.get("pickOverAll", 0))
        board = [p["bio"]["playerId"] for p in draft_class(self.docs(db, league, "players"), year)]
        left = set(board)
        lists = collections.defaultdict(list)
        for d in sorted(self.docs(db, league, "draftList"), key=lambda d: d.get("rank", 0)):
            lists[d.get("teamId")].append(d.get("consoleKey"))
        players = self.doc_map(db, league, "players")
        # goalies an organisation holds (its own and its prospects): the off-season's roster check releases
        # goalies past 6 and fails on a drafted one, which undid every advance after the draft
        goalies = collections.Counter(p["bio"].get("proTeamID") for p in players.values()
                                      if p["bio"].get("position") == GOALIE and p["bio"].get("proTeamID", -1) >= 0)
        drafted_goalies = collections.Counter()

        def allowed(owner, pid):
            rec = players.get(str(pid))
            if not rec or rec["bio"].get("position") != GOALIE:
                return True
            return drafted_goalies[owner] < DRAFT_GOALIES and goalies[owner] < ORG_GOALIES

        made, changed = [], []
        for pick in picks:
            owner = pick.get("owner", pick.get("origTeamId"))
            choice = next((i for i in lists.get(owner, []) if i in left and allowed(owner, i)), None)
            if choice is None:
                choice = next((i for i in board if i in left and allowed(owner, i)), None)
            if choice is None:
                break
            left.discard(choice)
            made.append(dict(pick, playerIndex=choice))
            rec = players.get(str(choice))
            if rec and rec["bio"].get("position") == GOALIE:
                drafted_goalies[owner] += 1
                goalies[owner] += 1
            if rec:
                # as the league's drafted prospects are: the owner's rights on an entry deal (3 seasons),
                # still with their junior club (teamID -1); a prospect without a contract (contStatus 1, no
                # length) failed the off-season's roster check and every advance after the draft was undone
                bio = dict(rec["bio"], proTeamID=owner, draftTeam=owner, draftYear=year, draftRound=pick.get("round", 1),
                           draftPosition=pick.get("pickOverAll", 0) + 1, isDraftable=0, contStatus=0,
                           contCurrLen=ENTRY_LEVEL_SEASONS, contCurrVal=max(rec["bio"].get("contCurrVal", 0),
                                                                            MIN_CONTRACT_UNITS),
                           contCurr2Way=1, wiYearFirstSigned=year - 1)
                changed.append(dict(rec, bio=bio))
        self.put(db, league, "draftPick", made)
        drafted = {p["bio"]["playerId"] for p in changed}
        self.put(db, league, "players", changed)
        rookies = [dict(r, draftTeam=next(p["bio"]["draftTeam"] for p in changed if p["bio"]["playerId"] == r["playerId"]))
                   for r in self.docs(db, league, "rookies") if r.get("playerId") in drafted]
        self.put(db, league, "rookies", rookies)
        self.clear_draft_class(db, league, year)
        log.info("gmc: league %d Entry Draft %d: %d picks made", league, 1900 + year, len(made))
        return made

    def coming_draft(self, db, league):
        """The year of the draft that comes next (the earliest with picks to make), None without one."""
        return min((d.get("year") for d in self.docs(db, league, "draftPick") if d.get("playerIndex", -1) < 0),
                   default=None)

    def standings_order(self, db, league, picks):
        """The picks numbered by the season's standings, worst team first in every round (the game posts
        its own order, with its lottery, when a GM opens View Draft Order: team/-1/draftpick/update)."""
        points = {}
        stats = [d for d in self.docs(db, league, "teamstats") if d.get("periodType") == "season" and d.get("league", 0) == 0]
        # Team stats count seasons from 0: the draft of 2016 (116) comes after season 0. The latest one held up to it.
        last = picks[0].get("year", 0) - (SEASON_YEAR - GAME_YEAR_BASE + 1)
        season = max((d.get("year", 0) for d in stats if d.get("year", 0) <= last), default=0)
        for d in stats:
            if d.get("year", 0) == season:
                wins = d.get("homewins", 0) + d.get("awaywins", 0)
                extra = sum(d.get(k, 0) for k in ("homeotlosses", "awayotlosses", "homesolosses", "awaysolosses"))
                points[d.get("team_id")] = 2 * wins + extra
        teams = sorted({d.get("origTeamId") for d in picks}, key=lambda t: (points.get(t, 0), t))
        rank = {t: n for n, t in enumerate(teams)}
        out = [dict(d, pickOverAll=(d.get("round", 1) - 1) * len(teams) + rank[d.get("origTeamId")]) for d in picks]
        self.put(db, league, "draftPick", out)
        return out

    def default_draft_list(self, db, league, team):
        """A team's draft priorities when it has none (the game makes every team's once a season, at the
        draft lists' period; a league whose lists were lost before teamId was part of a list's identity
        kept the last team's only). Use rookie evaluations for projection, then overall for ties.
        Keep the separate scouting class in its original order."""
        year = self.coming_draft(db, league)
        if year is None:
            return []
        board = draft_class(self.docs(db, league, "players"), year)
        values = {r.get("playerId"): r.get("adjTradEval", 0) for r in self.docs(db, league, "rookies")}
        board.sort(key=lambda p: values.get(p["bio"]["playerId"], 0), reverse=True)
        return [{"consoleKey": p["bio"]["playerId"], "rank": n + 1, "teamId": team}
                for n, p in enumerate(board)]

    # --- every other collection ------------------------------------------------------------------
    def collection_route(self, db, league, rest, q, b, me=None, commish=False, expanded=False):
        parts = rest.split("/")
        # team/<n>/draftpick/<verb> (the draft's order, its picks): the draft picks themselves
        if len(parts) == 4 and parts[0] == "team" and parts[2].lower() == "draftpick":
            parts = parts[2:]
            if parts[-1] == "update" and isinstance(b, dict):  # the game's own order of these years' drafts
                years = {x.get("year") for x in b.get("draftPick") or [] if isinstance(x, dict)}
                self.put(db, league, "draftOrder", [{"year": y} for y in years if y is not None])
        name = parts[0].lower()
        if name not in COLLECTIONS:
            log.info("gmc: unhandled %s %s %s", rest, q, str(b)[:200])
            return 200, {}
        root, ids = COLLECTIONS[name]
        verb = parts[-1]
        # Scout Assignment posts the team's scout record: scoutstaff/update/target (the prospects it would scout),
        # scoutstaff/update/assignment (the new assignment). Both were dropped and no scout ever had an assignment.
        if name == "scoutstaff" and len(parts) == 3 and parts[1] == "update":
            verb = "update"
        if rest == "draftpick/deleteolddata":
            # the off-season after the Entry Draft, once the game has read the drafted players' picks: the drafts
            # already made go (the years before the coming one). Kept, the next season's trade screens still
            # offered the used picks.
            picks = self.doc_map(db, league, root)
            coming = self.coming_draft(db, league)
            gone = [k for k, d in picks.items() if coming is not None and d.get("year", 0) < coming]
            if gone:
                self.store.cache.pop((league, root), None)
                db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?",
                               [(league, root, k) for k in gone])
            return 200, {}
        if rest == "scoutmisc/update/seasoncompletevalue" and q.get("pct", "").isdigit():
            # how far the season is (per mille, as seasonCompletionPct): scouting's accuracy follows it
            self.put(db, league, root, [dict(d, seasonCompletionPct=int(q["pct"])) for d in self.docs(db, league, root)])
            return 200, {}
        # <name>/<team>/<verb> (tradeblock/29/list): that team's records
        team = int(parts[1]) if len(parts) == 3 and re.fullmatch(r"-?\d+", parts[1]) else None
        if team is not None:
            q = dict(q, teamid=str(team))
        # <name>/player/<id>/<verb> (draftpick/player/5/delete): that player's records
        if len(parts) == 4 and parts[1] == "player" and re.fullmatch(r"-?\d+", parts[2]):
            q = dict(q, player=parts[2])
        if verb == "list":
            stored = self.doc_map(db, league, root)
            records = [stored[k] for k in self.log_keys(db, league, root)] if ids is None else stored.values()
            if root == "leaguetransaction":
                # The game posts every transaction with the id 1000 and shows the highest id first; its sort
                # (sub_83129678) scrambles equal ids. Each gets its place in the log.
                records = [dict(stored[k], leaguetransactionId=int(k[1:])) for k in self.log_keys(db, league, root)]
            records = [d for d in records if matches(d, q)]
            if root == "mailBoxItem":
                records = gmc_mailbox.own_mail(self, db, league, records, me, commish)
            if root == "draftList" and not records and team is None and q.get("teamId", "").lstrip("-").isdigit():
                records = self.default_draft_list(db, league, int(q["teamId"]))
            if root == "draftList":
                records.sort(key=lambda d: d.get("rank", 0))
            if root == "playerworth" and not records:  # before the league's first draft
                records = [{"consoleKey": k, "keyValue": v} for k, v in enumerate(PLAYER_WORTH)]
            if root == "draftPick":
                # the trade screens list a team's picks as served: stored by key text, 2020's came before 2016's
                records.sort(key=lambda d: (d.get("year", 0), d.get("round", 0), d.get("pickOverAll", 0)))
            if q.get("count") == "true":  # a count: the game reads its "number" alone
                return 200, {"number": len(records)}
            first = int(q.get("firstResult", q.get("firstresult", 0)))
            count = q.get("maxResults") or q.get("maxRecords") or q.get("numrecords")
            records = records[first:first + int(count)] if count else records[first:]
            if not count:
                records = records[len(records) - newest_that_fit(root, records):]
            records = [own(d, league) for d in records]
            if root in COMPACT:  # big lists: zero fields left out (the game's records start at 0)
                records = [{k: v for k, v in d.items() if v != 0} for d in records]
            # An empty list is no list ({"newsItems": []} crashed the hub; {} is what EA's said).
            return 200, {root: records} if records else {}
        if verb in ("add", "update", "addupdate", "addOrUpdate", "Update"):
            items = b.get(root) if isinstance(b, dict) else None
            if items is None and isinstance(b, dict):
                items = next((v for v in b.values() if isinstance(v, list)), [b] if b else [])
            items = [dict(x, competitionId=league) if "competitionId" in x else x for x in items if isinstance(x, dict)]
            if root == "draftPick":  # the game keys picks its own way: a pick is its year, round and team
                stored = {(d.get("year"), d.get("round"), d.get("origTeamId")): d for d in self.docs(db, league, root)}
                for x in items:
                    old = stored.get((x.get("year"), x.get("round"), x.get("origTeamId")))
                    if old:
                        x["consoleKey"] = old["consoleKey"]
                    if expanded and (owner := gmc_repair.pick_owner(x, old)) is not None:
                        x["owner"] = owner
            if rest == "scoutstaff/update/target":
                # its assignment fields are placeholders (league 0, defence, no end): it undid a saved assignment
                items = [{k: v for k, v in x.items() if k == "teamId" or k.startswith("scoutTarget")} for x in items]
            if ids:  # an update changes the stored record's fields
                known = {doc_key(root, d, 0): d for d in self.docs(db, league, root)}
                items = [dict(known.get(doc_key(root, x, 0), {}), **x) for x in items]
            if root == "newsItems" and verb == "add":
                items = self.stamped_news(db, league, items, me)
            if root == "mailBoxItem" and not commish:
                # A GM's game posts his own mail, and none that an advance carries out: those have routes of their own.
                from_, kept = self.mail_sender(db, league, me), []
                for x in items:
                    if not gmc_mailbox.members_own(x, verb):
                        log.info("gmc: league %d %r mail from %d dropped: not his to post", league, x.get("mailBoxItemType"), me)
                    else:
                        kept.append(dict(x, senderId=from_, mailBoxItemId=-1))
                items = kept
            if root == "mailBoxItem" and verb == "add":
                held = self.docs(db, league, root)
                items = [x for x in items if not gmc_mailbox.is_accept_copy(held, x)]
                if not (commish and self.store.advancing(db, league)):
                    # The accepting GM's game posts its own copy of the trade next to trades/<id>/accept. The copy alone
                    # accepts an offer he holds, and is nothing without one (the offer was withdrawn or turned down).
                    copies = [x for x in items if x.get("mailBoxItemType") == TRADE_ACCEPTED]
                    items = [x for x in items if x.get("mailBoxItemType") != TRADE_ACCEPTED]
                    for x in copies:
                        offer = next((d for d in held if gmc_mailbox.is_offer(d) and d.get("metaData") == x.get("metaData")), None)
                        if offer is not None and gmc_mailbox.may_accept(self.members(db, league), offer, me):
                            log.info("gmc: league %d trade %s accepted by %s's own copy", league, offer["mailBoxItemId"], me)
                            self.replace_mail(db, league, dict(offer, mailBoxItemType=TRADE_ACCEPTED, status="unread"))
                        else:
                            log.info("gmc: league %d accepted trade posted by %s dropped: no such offer to him", league, me)
            if root == "mailBoxItem":
                # The game's own mail (an advance's "your offer was accepted") comes without an id:
                # one each, so the mailbox can delete it.
                top = self.mail_top(db, league)
                for x in items:
                    if x.get("mailBoxItemId", -1) in (-1, None):
                        x["mailBoxItemId"] = self.store.next_id(db, league, "mail", top)
                    elif as_id(x["mailBoxItemId"]) is not None:
                        self.store.note_id(db, league, "mail", as_id(x["mailBoxItemId"]))
                    # ... and without the time it was sent ("I am happy to accept your offer" showed a date
                    # of -1073742226): now, as the service's own mail
                    if verb == "add" and not sent_time_ok(x):
                        x.update(sent_now())
            self.put(db, league, root, items)
            return 200, {}
        if verb in ("delete", "deleteall", "drop"):
            # a team's or a player's records (tradeblock/29/delete): what the same list would show, not the
            # whole collection (every team's trade block went)
            filtered = verb == "delete" and not b and any(k.lower() in FILTERS for k in q)
            if not filtered and (verb == "deleteall" or not b):
                if verb != "delete" and not commish:  # the advance's resets (freeagent/deleteall, scoutvisit/deleteall)
                    log.info("gmc: league %d %s from %s refused: not its commissioner", league, rest, me)
                    return 403, {"error": "commissioner only"}
                db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", (league, root))
                self.store.cache.pop((league, root), None)
                return 200, {}
            stored = self.doc_map(db, league, root)
            if filtered:
                gone = [k for k, d in stored.items() if matches(d, q)]
            else:
                gone_players = {x for k, v in b.items() if k.lower().startswith("listplayer") for x in v}
                # settled contract offers go as plain player ids: {"contractoffers": [100, 101]}
                gone_players |= {x for k, v in b.items() if k.lower() == root.lower() and isinstance(v, list)
                                 for x in v if as_id(x) is not None}
                gone_keys = {doc_key(root, x, 0) for v in b.values() if isinstance(v, list) for x in v
                             if isinstance(x, dict)}
                gone = [k for k, d in stored.items() if matches(d, q)
                        and (d.get("playerId") in gone_players or doc_key(root, d, 0) in gone_keys)]
            # only the records that go (rewriting the rest made each of an advance's signings rewrite the pool)
            db.executemany("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?",
                           [(league, root, k) for k in gone])
            for k in gone:
                del stored[k]
            return 200, {}
        log.info("gmc: unhandled %s %s %s", rest, q, str(b)[:200])
        return 200, {}


def inflate(data, limit):
    """zlib (or raw deflate) data inflated; None past `limit` bytes (a few KB can inflate to gigabytes)."""
    try:
        out = zlib.decompressobj().decompress(data, limit + 1)
    except zlib.error:
        out = zlib.decompressobj(-zlib.MAX_WBITS).decompress(data, limit + 1)
    return out if len(out) <= limit else None


def game_date(year, month, day):
    """A date in the game's terms (month and day count from 0)."""
    return datetime.date(year, month + 1, day + 1)


def day_number(d):
    """The game's day number of a date (days since 1900-01-01: 2015-09-11 is 42256)."""
    return (d - datetime.date(1900, 1, 1)).days


def served_player(p):
    """A player as the game reads him. A record keeps four 33-byte rating sets from +130 (overall
    and 32 ratings, sub_82B003C0); the game reads delta_p_* into the first and p_* into the second,
    and works out a skater's overall (sub_82B1FAC8 -> sub_82A6C870), team stars and line choices
    from the first. A template player with his ratings only in p_* / g_* (every delta_ 0) came out
    0 (36 on screen, half a star per team): the first set gets those ratings then.
    The game reads traits as 32 flags (a list); a template's are a bit mask, which it dropped."""
    out = p
    for sec in ("attributesSkater", "attributesGoalie"):
        a = out.get(sec)
        if not a:
            continue
        b = a
        delta, base = ("delta_p_", "p_") if sec == "attributesSkater" else ("delta_g_", "g_")
        if not any(a.get(k) for k in a if k.startswith(delta)):
            b = dict(b, **{k: a.get(base + k[len(delta):], 0) for k in a if k.startswith(delta)})
        if isinstance(a.get("traits"), int):
            b = dict(b, traits=[(a["traits"] >> n) & 1 for n in range(32)])
        if b is not a:
            out = dict(out, **{sec: b})
    return out


def org_page(players, org, q):
    """One page of team/<org>/players: the players of an organisation (bio proTeamID: an NHL team's
    players, its AHL affiliate's and its unsigned prospects; -1 = nobody's), by player id.

    The game loads a list page by page and takes the organisation of the next page (and the one it
    marks loaded) from the last player of the page it got, so every player of a page must be of
    the organisation asked for."""
    mine = sorted((x for x in players if x["bio"].get("proTeamID", -1) == org), key=lambda x: x["bio"]["playerId"])
    first = int(q.get("firstResult", 0))
    return [served_player(x) for x in mine[first:first + int(q.get("maxResults", 100))]]


# player/draftable/<year>: the game reads the class into an 8,000-byte reply (sub_82B2F0B0, descriptor
# DraftablePlayers: "players", ids 1-65534) and asks for each prospect's record itself (player/<id>/info).
# The class is every eligible prospect that fits there: the Scouting Report lists every draftable player (bio
# isDraftable) up to the coming draft and shows one the class lacks as a blank row (no name, 0.00 m, age 2016).
# The 1,000 cap left out 96 of a 32-team league's first class (1,096).
DRAFT_CLASS_BYTES = 7900    # the reply ({"players":[...]}), with room to spare
TOP_FREE_AGENTS = 20        # the hub's Top Free Agents (freeagent/topranked/list)
PLAYER_BUFFER = 5120        # what a game before the 2026-12 client fix reads of player/<id>/info
NO_PLAYER = 65535           # the game's "no player" id (16 bits)
ENTRY_LEVEL_SEASONS = 3     # a drafted player's entry deal
DRAFT_GOALIES = 1           # goalies a team drafts in one draft at most
ORG_GOALIES = 5             # ... and none past this many in its organisation
DRAFT_CLASS_YEARS = 3       # prospects first eligible up to this many drafts back who were never drafted


def draft_class(players, year):
    """player/draftable/<year>: the players the Entry Draft of `year` (years since 1900) can pick: draftable
    prospects nobody holds the rights to (bio isDraftable, proTeamID -1, draftTeam -1) eligible by then
    (draftYear from year - DRAFT_CLASS_YEARS to year), the best first. The game
    makes the picks itself (its draft lists, then the CPU's choices) and posts them (draftpick/update,
    player updates)."""
    def eligible(p):
        b = p["bio"]
        return (b.get("isDraftable") and b.get("proTeamID", -1) < 0 and b.get("draftTeam", -1) < 0
                and year - DRAFT_CLASS_YEARS <= b.get("draftYear", -1) <= year)

    out, size = [], len('{"players":[]}')
    for p in sorted((p for p in players if eligible(p)), key=overall, reverse=True):
        size += len(str(p["bio"]["playerId"])) + 1
        if size > DRAFT_CLASS_BYTES:
            break
        out.append(p)
    return out


def not_draftable(b, year):
    """A bio still marked draftable that the class of `year`'s draft (draft_class) leaves out for good: a team
    holds his rights or drafted him, or his last draft has gone by. The Scouting Report listed such a player as
    a blank row (the template has 12: Seattle's and Vegas's prospects, drafted juniors, one born in 1994)."""
    return bool(b.get("isDraftable")) and (b.get("proTeamID", -1) >= 0 or b.get("draftTeam", -1) >= 0
                                           or b.get("draftYear", -1) < year - DRAFT_CLASS_YEARS)


OVERALLS = ("p_overall", "g_overall")
# A box score's gameresult -> the game's gamestats record (stats/game/list).
GAME_RESULT = {"gameid": "gameId", "engoalsaway": "engaway", "engoalshome": "enghome",
               "penaltycountaway": "penaway", "penaltycounthome": "penhome",
               "penaltyminuteaway": "penminaway", "penaltyminutehome": "penminhome",
               "ppchancesaway": "ppcaway", "ppchanceshome": "pphome", "ppgoalsaway": "ppgaway",
               "ppgoalshome": "ppghome", "shgoalsaway": "shgaway", "shgoalshome": "shghome"}
TEAM_STATS_KEY = 150        # stats/team/key: a team's console key is its id times this
TEAM_STATS_SEASON = 6       # ... plus its season (year 0, 1, ...) times this, plus its league
SEASON_FIRST_MONTH = 7      # August (months count from 0): a season's games before it are next year's
RATING_BASE = 36            # the game's tables (and so these records) keep a rating as value - 36
MONEY_UNIT = 5000           # contract values count $5,000 (tools/content/gmc_template.py)
SALARY_CAP = 71_400_000     # the game's own cap
GOALIE, DEFENSE = 4, 3      # bio position: 0 C, 1 LW, 2 RW, 3 D, 4 G
# bio position -> a free agent's posType: 0 centre, 1 wing (rightSideFlag 1: the right), 2 defence, 3 goalie
# (leaguefreeagentdata.postype is 0-3). With 0 / 1 / 2 for forward / defence / goalie, Free Agents' C tab listed
# every forward, LW the defencemen, D the goalies, RW and G nobody.
POS_TYPE = {0: 0, 1: 1, 2: 1, 3: 2, 4: 3}
RIGHT_WING = 2
MIN_CONTRACT_UNITS = 575_000 // 5000    # the league minimum (state 15), in contract units
SEASON_YEAR = 2015          # the game's calendar (birth years are on it too)
# A new league's first period (26-27 Sep 2015, month and day from 0): what the game's Create League screen
# posts (update) before its date (state 0, 42271)
FIRST_PERIOD = {"tickStartYear": 2015, "tickStartMonth": 8, "tickStartDay": 25,
                "tickEndYear": 2015, "tickEndMonth": 8, "tickEndDay": 26}
ACTIVE_SECONDS = 10 * 60  # a GM Connected request this recent: the player is in GM Connected (in_league)
MAX_LEAGUES_EACH = 10       # leagues one player may be the commissioner of (create)
MAX_LEAGUE_NAME = 64        # characters of a league's name (it is in every player's Search Leagues list)
# A connection's ticket names its ticketless requests this long after it came: past Caddy's idle
# timeout (5 min) the connection is gone, and a new one reusing the port gets no one's identity.
CONN_IDENTITY_SECONDS = 15 * 60
MAX_CONNS = 4096            # remembered connections before the idle ones are dropped
TICK_SNAPSHOT_DAYS = 7      # an advance's snapshot whose advance never ended is dropped at startup after this
UNUSED_DAYS = 90            # a league not advanced for this long is deleted (drop_unused)
UNUSED_CHECK_SECONDS = 86400  # ... checked at start and this often
# The tables with a "league" column (gmc_leagues is by id): Store.drop_league.
LEAGUE_TABLES = ("gmc_members", "gmc_states", "gmc_docs", "gmc_tick_docs", "gmc_tick_states", "gmc_tick_info",
                 "gmc_fixes", "gmc_invites", "gmc_counters", "gmc_mail_hidden", "gmc_seen", "gmc_tick_run",
                 "gmc_tick_writes", "gmc_votes")
# A request inflated. An advance uploads every team's players: the largest league's are 15.6 MB
# stored (2026-11-11), so this leaves about twice that while bounding what one parse can cost (a
# dict per 3 bytes of "{},"; it was 64 MB).
MAX_BODY = 32 << 20
BIG_BODY = 1 << 20          # a request body (inflated) past this waits for any other big one (handle)
BIG_BODY_WAIT_SECONDS = 10  # ... this long at most, then 503 (the game waits 15 s and asks again)
SLOW_REQUEST_SECONDS = 3.0  # logged (the game gives up on a reply after 15 s)
TRIM_AFTER_BYTES = 256 << 10  # a league request this big (compressed) frees enough to hand back (release_memory)
TEMPLATE_IDLE_SECONDS = 600   # the parsed template (tens of MB) is dropped after this long unused
# what the game's template holds for a healthy player (heal_injuries; eye and scar fields are not the injury)
HEALTHY_INJURY = ("imsInjuryStatus", "injurySeverity", "imsInjuryStatusEndDate", "injuryDate", "injuryOrigDays",
                  "injurylongterm", "injuryDaysLeft", "isInjuryPlayable", "injuryDailyMinutes")
SEEN_EVERY = 3600           # a member's last request is written down this often at most (note_seen)
GAME_YEAR_BASE = 1900       # a record's years count from 1900 (the game adds it when it reads one)
# A player's years as the game's records keep them (years since 1900; -1 = none). The game adds 1900 to these
# when it reads a player (sub_831D0FF8) and takes it off when it writes one (sub_831E0800); a template made
# with full years had every age past two million and every pick in the year 3916.
BIO_YEARS = ("birthYear", "ufaYear", "draftYear", "wiYearFirstSigned", "wiYearProDebut", "wiYearWaiverEligible")
# Create League's GM Connected Length (protected/global/yeartunable: {values: up to 10 numbers, defaultvalue}).
# A value is the game's length choice, shown as label value - 4 of its settings text list (rig-read 2026-11-05):
# 0 "25", 1 "5", 2 "10", 3 "15", 4 "20" seasons (5-11 are "1".."7", then season phases). {} showed "undefined".
LEAGUE_LENGTHS = [1, 2, 3, 4, 0]   # 5, 10, 15, 20, 25 seasons
DEFAULT_LEAGUE_LENGTH = 0          # 25 seasons


def record_year(v):
    """A year as a record keeps it: a full year (1900 on) less 1900; -1 and years since 1900 stay."""
    return v - GAME_YEAR_BASE if isinstance(v, int) and v >= GAME_YEAR_BASE else v


def prepare_template(tpl):
    """A template as loaded: its years as the game reads them."""
    for p in tpl.get("players", []):
        player_years(p)
        refresh_skater(p)
    for d in tpl.get("draftpicks", []):
        pick_years(d)
    gmc_repair.template(tpl)
    return tpl


def player_years(p):
    """`p` (a player record) with its years as the game reads them; True when one changed."""
    bio = p.get("bio") or {}
    changed = False
    for k in BIO_YEARS:
        v = bio.get(k)
        if isinstance(v, int) and v >= GAME_YEAR_BASE:
            bio[k] = v - GAME_YEAR_BASE
            changed = True
    return changed


def pick_years(d):
    """A draft pick with its year as the game reads it (the game shows year + 1900); True when it changed."""
    v = d.get("year")
    if isinstance(v, int) and v >= GAME_YEAR_BASE:
        d["year"] = v - GAME_YEAR_BASE
        return True
    return False


YEAR_FIXES = {"players": player_years, "draftPick": pick_years}


def overall(p):
    a = p.get("attributesSkater") or p.get("attributesGoalie") or {}
    return a.get("p_overall", a.get("g_overall", 0)) + RATING_BASE


AVAILABLE = 1  # a free agent record's availableStatus that Free Agents lists (0, 2, 3: left out; rig-checked)
UNSIGNED = -1  # bio contStatus of a player with no contract (2: a restricted free agent)
RESTRICTED = (2, 3, 4)  # bio contStatus of a restricted free agent (2 tendered)
NHL_TEAM_COUNT = 30  # playerInterestRank / playerInterestInTeam: one per NHL team


def contract_remaining(players, years):
    """player/contract/remaining/<years>/list: Upcoming Free Agents' players (sub_82B26AC8 reads it in GM
    Connected; offline it is a database query). Each signed player with `years` seasons left on his
    contract, as {playerId, contStatus, ufaYear, teamID, position}. The game sorts them itself: UFA when
    the current year + years reaches ufaYear + 1900, else RFA; NHL or AHL by team; contStatus 1 left
    out. Unanswered, the screen was empty for every filter."""
    out = []
    for p in players:
        b = p["bio"]
        if b.get("contStatus", 0) == UNSIGNED or b.get("contCurrLen", 0) != years:
            continue
        out.append({"playerId": b["playerId"], "contStatus": b.get("contStatus", 0),
                    "ufaYear": record_year(b.get("ufaYear", -1)), "teamID": b.get("teamID", -1),
                    "position": b.get("position", 0)})
    return sorted(out, key=lambda r: r["playerId"])


def contract_year(b):
    """fa/resign/list: whose contract the summer's advance takes a year off (sub_82B49E28), as the offline game's own
    query picks them (sub_82B383B0): every signed player with years left, and a tendered restricted free agent with
    none. The game starts an extension or makes a free agent of one who has no years left then. Unanswered, no
    contract in GM Connected ever ran out. Not one of no NHL organisation (an AHL club's own player, the European
    leagues'): the game makes free agents of an organisation's players only, so he would be left neither signed nor
    free."""
    status, years = b.get("contStatus", UNSIGNED), b.get("contCurrLen", 0)
    return b.get("proTeamID", -1) >= 0 and (status == 0 and years > 0 or status == 2 and years == 0)


SENT_FIELDS = ("creationYear", "creationMonth", "creationDay", "creationHour", "creationMinute", "creationSecond")
SENT_RANGES = ((2000, 9999), (0, 11), (0, 30), (0, 23), (0, 59), (0, 59))  # month and day count from 0


def sent_now():
    """A mailbox item's creation time: now (UTC; month and day from 0)."""
    now = datetime.datetime.now(datetime.timezone.utc)
    return dict(zip(SENT_FIELDS, (now.year, now.month - 1, now.day - 1, now.hour, now.minute, now.second)))


def sent_at(item):
    """The UTC time (seconds) of a mail item's sent_now fields, None when they don't name one."""
    try:
        v = [item[k] for k in SENT_FIELDS]
        return datetime.datetime(v[0], v[1] + 1, v[2] + 1, v[3], v[4], v[5], tzinfo=datetime.timezone.utc).timestamp()
    except (KeyError, TypeError, ValueError, OverflowError):
        return None


# The game retries a trades/add or waiver/add it read as failed (three tries, 170 ms apart): the same mail from the
# same sender within this many seconds is that retry. The third try comes a little over 30 s after the first when each
# waits its full 15 s for an answer.
MAIL_REPEAT_SECONDS = 60
# The game reads a trades/add or waiver/add answer into a buffer of about 1 KB: a longer one (a trade of 6 or more
# pieces) read as a failure (player reports 2026-12-15..17).
MAIL_ANSWER_BYTES = 1000


def mail_answer(item):
    """The answer to an add: the new mail, without its metaData when the whole would not fit the game's buffer (the
    game holds the pieces it sent; the mailbox lists them in full)."""
    if len(json.dumps(item, ensure_ascii=False, separators=(",", ":")).encode()) <= MAIL_ANSWER_BYTES:
        return item
    return {k: v for k, v in item.items() if k != "metaData"}


# The game's buffer for a list it asks for whole, and the most records it holds: a longer answer reads as "error:
# connection", and these lists grow with every advance.
LIST_BUFFERS = {"newsItems": (102_400, None), "awards": (102_400, None), "leaguetransaction": (307_200, 500),
                "mailBoxItem": (122_880, None)}


def newest_that_fit(root, records):
    """How many of a list's last records its game buffer holds."""
    if root not in LIST_BUFFERS:
        return len(records)
    size, most = LIST_BUFFERS[root]
    left, n = size - 256, 0
    for d in reversed(records[-most:] if most else records):
        left -= len(json.dumps(d, ensure_ascii=False).encode("utf-8", "surrogatepass")) + 1
        if left < 0:
            break
        n += 1
    return n


def sent_time_ok(item):
    """Whether a mailbox item has a creation time the game can show."""
    return all(isinstance(item.get(k), int) and lo <= item[k] <= hi for k, (lo, hi) in zip(SENT_FIELDS, SENT_RANGES))


def signable(b):
    """A player (bio) other teams may sign: not an unsigned prospect a team holds the rights to, nor one the
    Entry Draft can still pick."""
    if b.get("contStatus") != UNSIGNED:
        return True
    return b.get("proTeamID", -1) < 0 and not b.get("isDraftable")


def free_agent_kind(b):
    """A free agent record's position and status for a player (bio): posType / rightSideFlag (POS_TYPE), and
    restrictedStatus, the game's contract status (-1 unrestricted, 2-4 restricted, as bio contStatus and the
    contract screens read it: sub_82A8F938 labels -1 and 5 UFA, 2 RFA tendered, 3 and 4 RFA)."""
    status = b.get("contStatus", UNSIGNED)
    return {"posType": POS_TYPE.get(b.get("position"), 0), "rightSideFlag": int(b.get("position") == RIGHT_WING),
            "restrictedStatus": status if status in RESTRICTED else UNSIGNED}


# player/injured/list (GetAllInjuredPlayers) reads flat injury records under "players" (sub_83198208: playerId, teamId
# and these). Whole player records failed the read (error 10000) and Scout Assignment said the server was not
# available whenever the league had an injured player.
INJURY_FIELDS = ("imsInjuryStatus", "injurySeverity", "imsInjuryStatusEndDate", "injuryDate", "injuryOrigDays",
                 "injurylongterm", "injuryDaysLeft", "injuryDailyMinutes", "injuryEyeLeftEndDate",
                 "injuryEyeRightEndDate", "injuryScarEndDate", "injuryScarType")


def injury_record(b):
    rec = {"playerId": b["playerId"], "teamId": b.get("teamID", -1), "injuryPlayable": b.get("isInjuryPlayable", 0)}
    rec.update({k: b.get(k, 0) for k in INJURY_FIELDS})
    return rec


# A CHL player's junior club (bio juniorTeam): the game shows the roster's club of that index (exhibitionteams: OHL
# 154-173, QMJHL 174-191, WHL 192-213). The template's CHL players have the Be a GM league's keys (64-123, the same
# order), so a QMJHL prospect's Team was Mannheim or SaiPa.
CHL_LEAGUE_KEYS = range(64, 124)
CHL_TO_ROSTER = 90
CHL_LEAGUES = (9, 10, 11)   # bio juniorLeague: OHL, QMJHL, WHL


def roster_junior_team(b):
    jt = b.get("juniorTeam", -1)
    return jt + CHL_TO_ROSTER if b.get("juniorLeague") in CHL_LEAGUES and jt in CHL_LEAGUE_KEYS else jt


def free_agent_record(p, league, rank, year):
    """A freeagent record (the game's descriptor) for an unsigned player: available, signed by nobody,
    asking his last contract's money for a year, equally interested in every team. His age is that of the season
    beginning in `year`."""
    b = p["bio"]
    asking = max(b.get("contCurrVal", 0), MIN_CONTRACT_UNITS)
    rec = {"playerId": b["playerId"], "competitionId": league, "salary": asking, "adjTradEval": 0,
           "tradeQualityTier": 0, "tradeAgeTier": 0,
           "age": year - GAME_YEAR_BASE - record_year(b.get("birthYear", year - GAME_YEAR_BASE - 25)),
           "overallRtg": overall(p), "potentialRtg": overall(p), "fromZone": 0,
           "expectedCash": asking, "expectedYears": 1, "entryLevelOnly": 0,
           "twoWayInterest": 0, "originalTeamId": -1, "signedTeamId": -1, "availableStatus": AVAILABLE,
           "seasonCompletionMod": 0, "qualifyDate": 0, "responseReviewDate": 0, "signedDate": 0,
           "hasNonQualifyingOffer": 0, "playerRole": 0, "sortPosition": rank}
    rec.update(free_agent_kind(b))
    rec.update({f"importanceFactors{n}": 0 for n in range(8)})
    rec.update({f"playerInterestRank{n}": n for n in range(NHL_TEAM_COUNT)})
    rec.update({f"playerInterestInTeam{n}": 50 for n in range(NHL_TEAM_COUNT)})
    return rec


def average(ps, best=None):
    """The rounded mean overall of the best `best` players (all when None)."""
    vals = sorted((overall(p) for p in ps), reverse=True)[:best]
    return round(sum(vals) / len(vals)) if vals else 0


# Team Select's OFF / DEF / GOA stars: the game reads ratingOffense / ratingDefense / ratingGoalTending
# as half stars (0..10, 5 stars at 10; rig-checked). A team's mean overall (12 best forwards, 6 best
# defensemen, its best goalie) makes them: a star every 4 points above 65, so 85+ is 5 stars and
# today's NHL teams come out at 3 to 5.
STARS_FROM = 65
OVERALL_PER_HALF_STAR = 2


def half_stars(mean_overall):
    """A team's mean overall as Team Select's half stars (0..10)."""
    return max(0, min(10, round((mean_overall - STARS_FROM) / OVERALL_PER_HALF_STAR)))


def mean_overall(ps, best=None):
    """The mean overall of the best `best` players (all when None); 0 for nobody."""
    vals = sorted((overall(p) for p in ps), reverse=True)[:best]
    return sum(vals) / len(vals) if vals else 0


def team_summary(t, players, affiliate=None, affiliate_players=()):
    """TemplateTeamMetaInfo's record of a team (Team Select's panel)."""
    signed = [p for p in players if p["bio"].get("contCurrVal", 0) > 0]
    forwards = [p for p in players if p["bio"]["position"] < DEFENSE]
    defense = [p for p in players if p["bio"]["position"] == DEFENSE]
    goalies = [p for p in players if p["bio"]["position"] == GOALIE]
    top = sorted(players, key=overall, reverse=True)[:3]
    names = [f"{p['bio']['firstname'][:1]}. {p['bio']['lastname']}" for p in top] + ["", "", ""]
    payroll = sum(p["bio"].get("contCurrVal", 0) for p in signed) * MONEY_UNIT
    ages = [SEASON_YEAR - GAME_YEAR_BASE - record_year(p["bio"]["birthYear"]) for p in players]
    # The dressed lineup decides the ratings: 12 forwards, 6 defensemen, the starting goalie.
    return {
        "teamfullname": t["fullname"], "teamshortname": t["cityname"], "teamabbreviatedname": t["artabbr"],
        "teamname1": t["cityname"], "teamname2": t["fullname"], "teamfirstcolour": "", "teamsecondcolour": "",
        "topnameone": names[0], "topnametwo": names[1], "topnamethree": names[2],
        "affiliatename": affiliate["fullname"] if affiliate else "",
        "leagueId": t["league"], "teamId": t["teamId"], "assetId": t["artID"],
        "ratingOverall": average(sorted(forwards, key=overall, reverse=True)[:12]
                                 + sorted(defense, key=overall, reverse=True)[:6]
                                 + sorted(goalies, key=overall, reverse=True)[:1]),
        "ratingOffense": half_stars(mean_overall(forwards, 12)),
        "ratingDefense": half_stars(mean_overall(defense, 6)),
        "ratingGoalTending": half_stars(mean_overall(goalies, 1)),
        "playersUnderContract": len(signed), "salarySpace": max(0, SALARY_CAP - payroll), "capValue": payroll,
        "numForwards": len(forwards), "numDefense": len(defense), "numGoalies": len(goalies),
        "affiliateAssetId": affiliate["artID"] if affiliate else -1,
        "affiliateRating": average(affiliate_players, 19) if affiliate else 0,
        "averageAge": round(sum(ages) / len(ages), 1) if ages else 0.0,
    }
