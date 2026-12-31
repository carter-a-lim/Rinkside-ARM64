"""GM Connected's league template with 32 NHL teams and the real 2026-27 schedule.

The template (tools/content/gmc_template.py) comes from an offline Be a GM league, which the game makes with 30 NHL
teams: Seattle and Vegas are not in it, Utah plays in the Pacific, and the schedule is the 2026-27 one without
Seattle's and Vegas's games. A game with the 32-team code (online/client/gm-connected/gmc32.h, documentation/online/gmc-32-teams.md) runs leagues
of 32 NHL and 32 AHL teams, numbered (keys):
    0-31   NHL: the roster's slots 0-31 (Utah in Arizona's slot 22, Seattle 30, Vegas 31)
    32-63  AHL: the roster's slots 32-61 (keys 30-59 before), 62 Coachella Valley (Seattle's), 63 Henderson (Vegas's)
    64-    the All-Star teams and the other leagues' clubs (keys 60- before, 4 more)
This turns a 30-team template into that:
- every team key moves (AHL +2, the others +4);
- Seattle and Vegas join with their roster's players, lines, contracts, strategies, GM data and draft picks;
- Coachella Valley and Henderson get the roster's players of the two clubs, topped up with free agents
  (Seattle's / Vegas's rights);
- the 2026-27 divisions (Seattle and Vegas in the Pacific, Utah in the Central);
- the real 2026-27 schedule, 84 games for every team (tools/content/data/nhl_schedule_2026_27.json);
- the draft picks numbered for 32 teams a year (224 picks a year).

    python tools/content/gmc_template32.py --template out/gmc-template.json.gz --db "<game>/_mods/db/nhlng.db" \\
        --meta "<game>/_compiled/db/nhlng-meta.xml" --out out/gmc-template32.json.gz
"""
import argparse
import collections
import datetime
import gzip
import json
import pathlib

import gmc_template as gt

HERE = pathlib.Path(__file__).resolve().parent
SCHEDULE = HERE / "data" / "nhl_schedule_2026_27.json"
OLD_NHL, NHL = 30, 32
SEATTLE, VEGAS = 30, 31
COACHELLA, HENDERSON = 62, 63
FARM_OF = {SEATTLE: COACHELLA, VEGAS: HENDERSON}
FARM_SLOT = {COACHELLA: 234, HENDERSON: 235}   # their roster slots (tools/content/bagm32_roster.py FARM)
PACIFIC, CENTRAL, WEST = 3, 4, 1
UTAH = 22
# NHL.com team codes -> roster slots (= NHL keys)
SLOT = {"ANA": 0, "WPG": 1, "BOS": 2, "BUF": 3, "CGY": 4, "CAR": 5, "CHI": 6, "COL": 7, "CBJ": 8, "DAL": 9,
        "DET": 10, "EDM": 11, "FLA": 12, "LAK": 13, "MIN": 14, "MTL": 15, "NSH": 16, "NJD": 17, "NYI": 18,
        "NYR": 19, "OTT": 20, "PHI": 21, "UTA": 22, "PIT": 23, "STL": 24, "SJS": 25, "TBL": 26, "TOR": 27,
        "VAN": 28, "WSH": 29, "SEA": 30, "VGK": 31}
PICKS_PER_ROUND = NHL
NHL_ROSTER = 23
FARM_SIZE = {"G": 3, "D": 8, "C": 5, "LW": 5, "RW": 5}  # Coachella Valley's / Henderson's free-agent rosters
POSITION = {0: "C", 1: "LW", 2: "RW", 3: "D", 4: "G"}
FARM_NAMES = {COACHELLA: ("COACHELLA VALLEY FIREBIRDS", "COACHELLA VALLEY", "CVF"),
              HENDERSON: ("HENDERSON SILVER KNIGHTS", "HENDERSON", "HSK")}


def key32(k):
    """A 30-team league's team key in the 32-team league."""
    if k is None or k < OLD_NHL:
        return k
    return k + 2 if k < 60 else k + 4


def remap_template(tpl):
    for t in tpl["teams"]:
        for f in ("teamId", "worldTeamID", "ahlAffiliate", "rivalTeamWorldID"):
            t[f] = key32(t[f])
        t["roster"]["teamId"] = key32(t["roster"]["teamId"])
    for p in tpl["players"]:
        b = p["bio"]
        for f in ("teamID", "proTeamID", "draftTeam"):
            b[f] = key32(b[f])
    for d in tpl["draftpicks"]:
        d["origTeamId"], d["owner"] = key32(d["origTeamId"]), key32(d["owner"])
    for r in tpl.get("rookies", []):
        r["draftTeam"] = key32(r["draftTeam"])
    for v in tpl.get("scoutvisit", []):
        v["teamid"] = key32(v["teamid"])
    for coll in ("gmdata", "staff", "strategies"):
        for r in tpl.get(coll, []):
            r["teamId"] = key32(r["teamId"])


def overall(p):
    a = p.get("attributesSkater") or p.get("attributesGoalie") or {}
    return a.get("p_overall", a.get("g_overall", 0))


def position(p):
    return POSITION.get(p["bio"]["position"], "C")


def dress(players):
    """The 20 a team dresses: 2 goalies, 6 defencemen and 12 forwards, the best of each (a position short is
    filled by the best of the rest)."""
    by = collections.defaultdict(list)
    for p in sorted(players, key=overall, reverse=True):
        by["G" if position(p) == "G" else "D" if position(p) == "D" else "F"].append(p)
    out = by["G"][:2] + by["D"][:6] + by["F"][:12]
    rest = [p for p in sorted(players, key=overall, reverse=True) if p not in out and position(p) != "G"]
    return out + rest[:20 - len(out)]


def roster_of(team_key, players, lines=None, dressed=None):
    """A team's roster record: `players` (player records) all on it, `dressed` (or dress()) dressed; `lines`
    {slot name: playerId} or a lineup made from the dressed players' positions and overalls."""
    ROSTER = gt.ROSTER_SIZE
    goalies = sorted((p for p in players if position(p) == "G"), key=overall, reverse=True)
    skaters = sorted((p for p in players if position(p) != "G"), key=overall, reverse=True)
    order = goalies + skaters
    dressed_players = dressed if dressed is not None else dress(players)
    ids = {p["bio"]["playerId"] for p in dressed_players}
    pad = lambda vals, fill=0: vals + [fill] * (ROSTER - len(vals))  # noqa: E731
    roster = {"numPlayers": len(order), "teamId": team_key,
              "playerID": pad([p["bio"]["playerId"] for p in order], -1),
              "rosterStatus": pad([1 if p["bio"]["playerId"] in ids else 0 for p in order]),
              "jerseys": pad([p["bio"]["jersey"] for p in order]),
              "playerStyles": pad([(p.get("attributesSkater") or {}).get("p_style",
                                   (p.get("attributesGoalie") or {}).get("g_style", 0)) for p in order]),
              "isCaptain": pad([0] * len(order)), "isAssistant": pad([0] * len(order))}
    if lines is None:
        lines = lineup(dressed_players)
    for slot in gt.LINE_SLOTS:
        roster[slot] = lines.get(slot, -1)
    return roster


def lineup(dressed):
    """Line slots for 18 skaters + 2 goalies: four lines and three pairs without a player twice (a centre
    short is played by another forward), the special teams and shootout from them."""
    pid = lambda p: p["bio"]["playerId"]  # noqa: E731
    best = sorted(dressed, key=overall, reverse=True)
    goalies = [p for p in best if position(p) == "G"]
    defence = [p for p in best if position(p) == "D"]
    forwards = [p for p in best if position(p) not in ("G", "D")]
    left = list(forwards)

    def pick(pos):
        for p in left:
            if position(p) == pos:
                left.remove(p)
                return p
        return left.pop(0)
    centres = [pick("C") for _ in range(4)]
    wings_l = [pick("LW") for _ in range(4)]
    wings_r = [pick("RW") for _ in range(4)]
    out = {"g1": pid(goalies[0]), "g2": pid(goalies[1])}
    for n in range(4):
        out[f"l{n + 1}c"], out[f"l{n + 1}lw"], out[f"l{n + 1}rw"] = pid(centres[n]), pid(wings_l[n]), pid(wings_r[n])
    for n in range(3):
        out[f"l{n + 1}ld"], out[f"l{n + 1}rd"] = pid(defence[2 * n]), pid(defence[2 * n + 1])
    c, lw, rw, d = ([pid(p) for p in x] for x in (centres, wings_l, wings_r, defence))
    for n, u in enumerate(("pp1", "pp2")):
        out[f"{u}c"], out[f"{u}lw"], out[f"{u}rw"], out[f"{u}ld"], out[f"{u}rd"] = c[n], lw[n], rw[n], d[2 * n], d[2 * n + 1]
    for n, u in enumerate(("pp4_1", "pp4_2")):
        out[f"{u}c"], out[f"{u}lw"], out[f"{u}ld"], out[f"{u}rd"] = c[n], lw[n], d[2 * n], d[2 * n + 1]
    for n, u in enumerate(("pk3_1", "pk3_2")):
        out[f"{u}c"], out[f"{u}ld"], out[f"{u}rd"] = c[n + 1], d[2 * n], d[2 * n + 1]
    for n, u in enumerate(("pk4_1", "pk4_2")):
        out[f"{u}c"], out[f"{u}lw"], out[f"{u}ld"], out[f"{u}rd"] = c[n + 1], rw[n + 1], d[2 * n], d[2 * n + 1]
    for n, u in enumerate(("ot_1", "ot_2", "ot_3")):
        out[f"{u}c"], out[f"{u}lw"], out[f"{u}ld"], out[f"{u}rd"] = c[n], lw[n], d[2 * n], d[2 * n + 1]
    for n, p in enumerate((c[0], lw[0], rw[0], c[1], lw[1])):
        out[f"s{n + 1}"] = p
    out["x1"], out["x2"] = c[0], lw[0]
    return out


REGULAR = [f"l{n}{s}" for n in range(1, 5) for s in ("c", "lw", "rw")] + \
    [f"l{n}{s}" for n in range(1, 4) for s in ("ld", "rd")] + ["g1", "g2"]


def lines_ok(lines, dressed, positions):
    """Lines a GM's game takes: 20 dressed (2 goalies), every slot one of them, the four lines, three pairs and
    two goalies 20 different players, the goalies in goal."""
    if len(dressed) != 20 or sum(positions.get(i) == "G" for i in dressed) != 2:
        return False
    if any(lines.get(s, -1) not in dressed for s in gt.LINE_SLOTS):
        return False
    regular = [lines[s] for s in REGULAR]
    return len(set(regular)) == 20 and positions[lines["g1"]] == positions[lines["g2"]] == "G"


def exhibition(E):
    """The roster database's (E) player lookups: link index -> link, game id -> bio, ratings, gear."""
    by_id = lambda table: {a["game_id"]: a for a in E[table]}  # noqa: E731
    return {"players": {p["index"]: p for p in E["exhibitionplayers"]}, "bio": by_id("exhibitionplayerbiotable"),
            "skaters": by_id("exhibitionskaterai"), "goalies": by_id("exhibitiongoalieai"),
            "sgear": by_id("exhibitionskaterequipment"), "ggear": by_id("exhibitiongoalieequipment")}


def player_record(X, r, player_id):
    """The template record of the player of roster row `r` (exhibition(E) lookups `X`), as `player_id` on
    `r`'s team (stored team -> key: the caller sets teamID / proTeamID); None without a bio or ratings.
    A bio with ratings but no exhibitionplayers link can be selected by worldPlayerID instead."""
    p = X["players"][r["playerindex"]] if "playerindex" in r else {"playerid": r["worldPlayerID"], "table": None}
    b = X["bio"].get(p["playerid"])
    if b is None:
        return None
    rec = {"bio": gt.bio_of(b, player_id, None)}
    rec["bio"].update(contStatus=max(rec["bio"]["contStatus"], 0),
                      draftTeam=b["draftteam"] if 0 <= b["draftteam"] < 62 else -1)
    if (b["position"] == gt.GOALIE_POSITION or p["table"] == gt.GOALIE) and p["playerid"] in X["goalies"]:
        rec["attributesGoalie"] = gt.goalie_of(X["goalies"][p["playerid"]])
        rec["equipmentGoalie"] = {k: X["ggear"].get(p["playerid"], {}).get(k, 0) for k in gt.GOALIE_GEAR}
    elif p["playerid"] in X["skaters"]:
        rec["attributesSkater"] = gt.skater_of(X["skaters"][p["playerid"]], b["position"])
        rec["equipmentSkater"] = {k: X["sgear"].get(p["playerid"], {}).get(k, 0) for k in gt.SKATER_GEAR}
    else:
        return None
    return rec


AHL_SLOTS = range(32, 62)   # the AHL clubs: roster slots = 32-team keys
CONTRACT = ("proTeamID", "contCurrVal", "contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way",
            "contNeedsEntryLevel", "contMultiYear", "contStatus")


def roster_append(roster, player):
    """Add an undressed player without changing the club's existing lines or captains."""
    b = player["bio"]
    slot = roster["numPlayers"]
    if slot >= len(roster["playerID"]):
        raise ValueError(f"team {roster['teamId']}: no roster room for player {b['worldPlayerID']}")
    for field, value in (("playerID", b["playerId"]), ("rosterStatus", 0), ("jerseys", b["jersey"]),
                         ("playerStyles", (player.get("attributesSkater") or {}).get("p_style",
                                           (player.get("attributesGoalie") or {}).get("g_style", 0))),
                         ("isCaptain", 0), ("isAssistant", 0)):
        roster[field][slot] = value
    roster["numPlayers"] += 1


def roster_from_rows(key, rows, players, X):
    """`key`'s roster record of `players` (template records), with the roster database rows' (`rows`) lines,
    dressed players and captains when they are whole, else made from positions and overalls (roster_of)."""
    pid = {p["bio"]["worldPlayerID"]: p["bio"]["playerId"] for p in players}
    world = lambda r: X["players"][r["playerindex"]]["playerid"]  # noqa: E731
    lines = {s: next((pid[world(r)] for r in rows if r.get(s) and world(r) in pid), -1) for s in gt.LINE_SLOTS}
    dressed_ids = {pid[world(r)] for r in rows if r["rosterstatus"] == 1 and world(r) in pid}
    own = lines_ok(lines, dressed_ids, {p["bio"]["playerId"]: position(p) for p in players})
    roster = roster_of(key, players, lines if own else None,
                       [p for p in players if p["bio"]["playerId"] in dressed_ids] if own else None)
    for r in rows:
        if world(r) in pid and r["captain"] in (1, 2):
            k = roster["playerID"].index(pid[world(r)])
            roster["isCaptain" if r["captain"] == 1 else "isAssistant"][k] = 1
    return roster


def ahl_from_roster(tpl, E):
    """Every AHL club whose league roster is mostly other clubs' players gets the roster database's. A 30-team Be a GM
    league made on the 2026-27 community roster (AHL clubs of 21-35 players; the game's 32-team leagues take them as
    they are) dresses every AHL club with 20 players of other leagues' clubs and leaves its own off the roster
    (Utica: 20 Finnish and Czech league players, its 28 on no roster). A player the league put on such a club goes
    back to his own (the database's club; another league's club by the key most of its players have) with his
    deal from the database; one an NHL club of the same organisation sent down stays on the farm roster."""
    X = exhibition(E)
    bio = X["bio"]
    world = lambda r: X["players"][r["playerindex"]]["playerid"]  # noqa: E731
    rows_of, slot_of = collections.defaultdict(list), {}
    for r in sorted(E["exhibitionrostertable"], key=lambda r: r["key"]):
        rows_of[r["team"]].append(r)
        slot_of.setdefault(world(r), r["team"])
    votes = collections.defaultdict(collections.Counter)
    for p in tpl["players"]:
        s = slot_of.get(p["bio"]["worldPlayerID"])
        if s is not None and s >= 62:
            votes[s][p["bio"]["teamID"]] += 1
    key_of = {s: c.most_common(1)[0][0] for s, c in votes.items()}
    teams = {t["teamId"]: t for t in tpl["teams"]}
    by_world = collections.defaultdict(list)
    for p in tpl["players"]:
        by_world[p["bio"]["worldPlayerID"]].append(p)
    def send_home(p):
        s = slot_of.get(p["bio"]["worldPlayerID"])
        b = bio.get(p["bio"]["worldPlayerID"])
        if b is not None:
            deal = gt.bio_of(b, p["bio"]["playerId"], None)
            p["bio"].update({f: deal[f] for f in CONTRACT})  # rights: a roster slot = a 32-team key
        p["bio"]["teamID"] = s if s is not None and s < 62 else key_of.get(s, -1)

    # Seattle's and Vegas's rights: the 30-team game reads a right of team 30 / 31 (the roster's Seattle / Vegas) as
    # its own AHL keys 30 / 31 (Utica's, Bakersfield's; 32 / 33 after remap_template): the database's again
    for p in tpl["players"]:
        b = bio.get(p["bio"]["worldPlayerID"])
        if b is not None and b["proteam"] in (SEATTLE, VEGAS) and p["bio"]["proTeamID"] in (key32(SEATTLE), key32(VEGAS)):
            p["bio"]["proTeamID"] = b["proteam"]

    # an NHL club's player the league left off its roster (Kim Saarinen, HPK with Seattle's rights: the 30-team
    # game read Seattle's rights as Utica's and put him on Anaheim): back to his own club
    for key in range(OLD_NHL):
        team = teams.get(key)
        if team is None:
            continue
        rostered = set(team["roster"]["playerID"])
        for p in tpl["players"]:
            if p["bio"]["teamID"] == key and p["bio"]["playerId"] not in rostered:
                send_home(p)
    fixed = []
    for slot in AHL_SLOTS:
        team = teams.get(slot)
        if team is None:
            continue
        rows = rows_of.get(slot, [])
        want = [world(r) for r in rows if by_world.get(world(r))]
        on = {p["bio"]["playerId"]: p for p in tpl["players"] if p["bio"]["teamID"] == slot}
        rostered = [on[i]["bio"]["worldPlayerID"] for i in team["roster"]["playerID"] if i in on]
        if 2 * sum(w in want for w in rostered) >= len(rostered):  # the league's roster is mostly the club's own
            continue
        members = [by_world[w][0] for w in want]
        member_ids = {p["bio"]["playerId"] for p in members}
        for p in on.values():
            if p["bio"]["playerId"] in member_ids:
                continue
            s = slot_of.get(p["bio"]["worldPlayerID"])
            if s is not None and s < 32 and p["bio"]["proTeamID"] == s:  # sent down by his own NHL club
                members.append(p)
                continue
            send_home(p)
        for p in members:
            p["bio"]["teamID"] = slot
        team["roster"] = roster_from_rows(slot, rows, members, X)
        fixed.append(team.get("fullname", str(slot)))
    if fixed:
        print(f"{len(fixed)} AHL clubs' rosters taken from the roster database (the league's were not): "
              + ", ".join(fixed[:4]) + (" ..." if len(fixed) > 4 else ""))


def list_farm_players(tpl):
    """An AHL club's players the league left off its roster list (a 30-team Be a GM league keeps some of a big
    club's own players on the club only): listed undressed, the club's lines and dressed players unchanged."""
    listed = 0
    for team in tpl["teams"]:
        if team["teamId"] not in AHL_SLOTS:
            continue
        on_list = set(team["roster"]["playerID"])
        for p in tpl["players"]:
            if p["bio"]["teamID"] == team["teamId"] and p["bio"]["playerId"] not in on_list:
                roster_append(team["roster"], p)
                listed += 1
    if listed:
        print(f"{listed} AHL players on a club but not on its roster list: listed, undressed")


def add_nhl_teams(tpl, E):
    """Seattle and Vegas from the roster database's exhibition tables (E): their teams, players and lines."""
    X = exhibition(E)
    teams = {t["index"]: t for t in E["exhibitionteams"]}
    strategies = {s["index"]: s for s in E["exhibitionteamstrategies"]}
    next_id = max(p["bio"]["playerId"] for p in tpl["players"]) + 1
    for slot in (SEATTLE, VEGAS):
        rows = sorted((r for r in E["exhibitionrostertable"] if r["team"] == slot), key=lambda r: r["key"])
        new_id, players = {}, []
        all_new = players
        for r in rows:
            # under contract (player_record: the roster's Seattle / Vegas players are unsigned, -1: the
            # league's first day took them all off the team and called the farm club up in their place)
            rec = player_record(X, r, next_id)
            if rec is None:
                continue
            rec["bio"].update(teamID=slot, proTeamID=slot)
            new_id[r["playerindex"]] = next_id
            next_id += 1
            players.append(rec)
        # an NHL roster holds 23 (more and the game's roster check stops the GM's games): the rest play for the
        # farm club (Seattle's 25 on the roster: 2 to Coachella Valley)
        if len(players) > NHL_ROSTER:
            keep_g = sorted((p for p in players if position(p) == "G"), key=overall, reverse=True)[:3]
            rest = sorted((p for p in players if position(p) != "G"), key=overall, reverse=True)
            keep = keep_g + rest[:NHL_ROSTER - len(keep_g)]
            for p in players:
                if p not in keep:
                    p["bio"]["teamID"] = FARM_OF[slot]
            players = [p for p in players if p in keep]
            tpl["players"] += [p for p in all_new if p not in players]
        tpl["players"] += players
        # the roster's own lines (rows mark their slot with 1), else made up
        lines = {s: next((new_id[r["playerindex"]] for r in rows if r.get(s) and r["playerindex"] in new_id), -1)
                 for s in gt.LINE_SLOTS}
        dressed_ids = {new_id[r["playerindex"]] for r in rows if r["rosterstatus"] == 1 and r["playerindex"] in new_id}
        kept = {p["bio"]["playerId"] for p in players}
        own = dressed_ids <= kept and lines_ok(lines, dressed_ids, {p["bio"]["playerId"]: position(p) for p in players})
        # the roster's own lines when they are whole, else made from the players' positions
        roster = roster_of(slot, players, lines if own else None,
                           [p for p in players if p["bio"]["playerId"] in dressed_ids] if own else None)
        for r in rows:  # captains
            if r["playerindex"] in new_id and new_id[r["playerindex"]] in kept and r["captain"] in (1, 2):
                k = roster["playerID"].index(new_id[r["playerindex"]])
                roster["isCaptain" if r["captain"] == 1 else "isAssistant"][k] = 1
        team = gt.team_of(teams[slot], roster)
        name = teams[slot]["fullname"]
        team.update(teamId=slot, worldTeamID=slot, fullname=name.upper(), cityname=teams[slot]["shortname"].upper(),
                    league=0, leagueGroup=0, conferenceGroup=WEST, divisionGroup=PACIFIC,
                    ahlAffiliate=FARM_OF[slot], rivalTeamWorldID=VEGAS if slot == SEATTLE else SEATTLE)
        tpl["teams"].append(team)
        st = strategies.get(slot) or strategies[0]
        tpl["strategies"].append(dict({k: v for k, v in st.items() if k != "index"}, teamId=slot))


def add_farm_teams(tpl, E):
    """Coachella Valley and Henderson: an AHL club's record with their names, the roster's players of the two
    clubs (roster slots 234 / 235, tools/content/bagm32_roster.py; the 30-team template leaves them out) and, for a
    position they are short of, free agents on Seattle's / Vegas's rights (two-way deals like the other farm
    clubs' players)."""
    X = exhibition(E)
    known = {p["bio"]["worldPlayerID"] for p in tpl["players"]}
    next_id = max(p["bio"]["playerId"] for p in tpl["players"]) + 1
    base = next(t for t in tpl["teams"] if t["teamId"] == key32(30 + 14))  # an AHL club (Ontario's place)
    farm_contract = collections.Counter()
    for p in tpl["players"]:
        b = p["bio"]
        if 32 <= b["teamID"] < 62 and 0 <= b["proTeamID"] < NHL and b["contCurr2Way"]:
            farm_contract[(b["contCurrVal"], b["contCurrLen"], b["contStatus"])] += 1
    val, length, status = farm_contract.most_common(1)[0][0] if farm_contract else (150, 1, 0)
    free = sorted((p for p in tpl["players"] if p["bio"]["teamID"] == -1 and p["bio"]["proTeamID"] == -1
                   and overall(p) > 0), key=overall, reverse=True)
    free, best = free[20:], free[:20]  # the best free agents stay free (for the GMs)
    used = set()
    for farm, parent in ((COACHELLA, SEATTLE), (HENDERSON, VEGAS)):
        team_players = [p for p in tpl["players"] if p["bio"]["teamID"] == farm]  # sent down from the NHL roster
        for r in sorted((r for r in E["exhibitionrostertable"] if r["team"] == FARM_SLOT[farm]),
                        key=lambda r: r["key"]):
            rec = player_record(X, r, next_id)
            if rec is None or rec["bio"]["worldPlayerID"] in known:
                continue
            rec["bio"].update(teamID=farm, proTeamID=parent)
            b = X["bio"][rec["bio"]["worldPlayerID"]]
            if 0 <= b["proteam"] < NHL:
                # A farm roster can include another club's prospect. A newly added player keeps his actual rights.
                deal = gt.bio_of(b, next_id, None)
                rec["bio"].update({f: deal[f] for f in CONTRACT}, isDraftable=0)
            known.add(rec["bio"]["worldPlayerID"])
            next_id += 1
            tpl["players"].append(rec)
            team_players.append(rec)
        for pos, n in FARM_SIZE.items():
            short = n - sum(1 for p in team_players if position(p) == pos)
            # a club without two goalies has no lineup: then the best free agents are taken too
            pool = free + best if pos == "G" else free
            pick = [p for p in pool if position(p) == pos and id(p) not in used][:max(short, 0)]
            for p in pick:
                used.add(id(p))
                p["bio"].update(teamID=farm, proTeamID=parent, contCurrVal=val, contCurrLen=length, contCurr2Way=1,
                                contStatus=status)
            team_players += pick
        team = json.loads(json.dumps(base))
        full, city, abbr = FARM_NAMES[farm]
        # no Coachella Valley / Henderson art in the game: the parent club's logo and colours, not another club's
        parent_team = next(t for t in tpl["teams"] if t["teamId"] == parent)
        team.update({k: parent_team[k] for k in ("artID", "priClrR", "priClrG", "priClrB", "secClrR", "secClrG",
                                                 "secClrB")})
        team.update(teamId=farm, worldTeamID=farm, fullname=full, cityname=city, artabbr=abbr, ahlAffiliate=-1,
                    rivalTeamWorldID=-1, roster=roster_of(farm, team_players))
        tpl["teams"].append(team)


def team_salary(tpl, key):
    return sum(p["bio"]["contCurrVal"] for p in tpl["players"] if p["bio"]["teamID"] == key) * gt.MONEY_UNIT


def ahl_rights_from_roster(tpl, E):
    """The offline league drops AHL rights and prospects without a club. Keep the roster's rights and
    deals for players on their roster club or still in that organisation, and add missing prospects unsigned."""
    X = exhibition(E)
    teams = {t["teamId"]: t for t in tpl["teams"]}
    known = {p["bio"]["worldPlayerID"] for p in tpl["players"]}
    next_id = max(p["bio"]["playerId"] for p in tpl["players"]) + 1
    links = collections.defaultdict(list)
    for p in X["players"].values():
        links[p["playerid"]].append(p["index"])
    # Other leagues' slots differ from their league keys. Existing players identify the club; European
    # clubs absent from the league use -1, like their other players in the offline template.
    votes = collections.defaultdict(collections.Counter)
    for p in tpl["players"]:
        b = X["bio"].get(p["bio"]["worldPlayerID"])
        if b and b["team"] >= 62 and (p["bio"]["teamID"] >= 64 or p["bio"]["teamID"] == -1):
            votes[b["team"]][p["bio"]["teamID"]] += 1
    club_keys = {t["index"]: -1 for t in E["exhibitionteams"]}
    club_keys.update({s: c.most_common(1)[0][0] for s, c in votes.items()})
    club_keys.update({s: s for s in range(62)})
    club_keys.update({-1: -1, 234: COACHELLA, 235: HENDERSON})
    restored = moved = added = 0
    for p in tpl["players"]:
        pb = p["bio"]
        b = X["bio"].get(pb["worldPlayerID"])
        if b is None or not 0 <= b["proteam"] < NHL or pb["proTeamID"] != -1:
            continue
        parent, club = b["proteam"], pb["teamID"]
        if club not in (club_keys.get(b["team"], -1), parent, teams[parent]["ahlAffiliate"]):
            moved += 1
            continue
        deal = gt.bio_of(b, pb["playerId"], None)
        pb.update({f: deal[f] for f in CONTRACT}, isDraftable=0)
        restored += 1
    for world, b in X["bio"].items():
        if not 0 <= b["proteam"] < NHL or world in known:
            continue
        if next_id >= 65535:
            raise ValueError("no free player id for missing rights players")
        rows = [{"playerindex": link} for link in links[world]] or [{"worldPlayerID": world}]
        rec = next((p for row in rows if (p := player_record(X, row, next_id)) is not None), None)
        if rec is None:
            raise ValueError(f"rights player {world}: no ratings/link")
        pb = rec["bio"]
        deal = gt.bio_of(b, next_id, None)
        pb.update({f: deal[f] for f in CONTRACT}, teamID=club_keys.get(b["team"], -1), isDraftable=0)
        # Keep the existing lines and dressed players when a missing player belongs on a league roster.
        if 32 <= pb["teamID"] < 64:
            roster_append(teams[pb["teamID"]]["roster"], rec)
        tpl["players"].append(rec)
        known.add(world)
        next_id += 1
        added += 1
    # A player with rights and no club, unsigned, is his team's unsigned pick (1), as the league makes a club's
    # unsigned player with rights: an unsigned player (-1) with no club is signed by any club in the preseason
    # (documentation/game/bagm-32-teams.md, "Prospects with rights and no club").
    for p in tpl["players"]:
        pb = p["bio"]
        if 0 <= pb["proTeamID"] < NHL and pb["teamID"] == -1 and pb["contStatus"] not in (0, 1):
            pb["contStatus"] = 1
    owned = {p["bio"]["playerId"] for p in tpl["players"] if 0 <= p["bio"]["proTeamID"] < NHL}
    tpl["freeagent"] = [r for r in tpl.get("freeagent", []) if r["playerId"] not in owned]
    for coll, field in (("rookies", "playerId"), ("scoutvisit", "playerid")):
        tpl[coll] = [r for r in tpl.get(coll, []) if r.get(field) not in owned or r.get("draftTeam", -1) >= 0]
    # Old service templates must not consume the one-time league repair before the corrected one is deployed.
    tpl["ahlRights"] = 1
    print(f"NHL rights: {restored} restored, {moved} left in another organisation, {added} missing players added")


def add_team_records(tpl):
    """GM data, staff and draft picks for Seattle and Vegas; every pick numbered for 32 teams a year."""
    by_team = {g["teamId"]: g for g in tpl["gmdata"]}
    staff = {s["teamId"]: s for s in tpl["staff"]}
    for slot in (SEATTLE, VEGAS):
        g = dict(by_team[UTAH], teamId=slot)
        g["salary"] = team_salary(tpl, slot)
        g["salarySpace"] = gt.GAME_SALARY_CAP - g["salary"]
        tpl["gmdata"].append(g)
        tpl["staff"].append(dict(staff[UTAH], teamId=slot))
    years = sorted({d["year"] for d in tpl["draftpicks"]})
    for year in years:
        for rnd in range(1, 8):
            for slot in (SEATTLE, VEGAS):
                tpl["draftpicks"].append({"competitionId": 0, "consoleKey": 0, "playerIndex": -1, "origTeamId": slot,
                                          "year": year, "round": rnd, "pickOverAll": 0, "owner": slot})
    for d in tpl["draftpicks"]:  # (year mod 6) x 224 + pick number, as the 32-team game numbers a new year's picks
        d["pickOverAll"] = (d["round"] - 1) * PICKS_PER_ROUND + d["origTeamId"]
        d["consoleKey"] = (d["year"] % 6) * 7 * PICKS_PER_ROUND + d["pickOverAll"]
    tpl["gmdata"].sort(key=lambda g: g["teamId"])
    tpl["staff"].sort(key=lambda s: s["teamId"])
    tpl["strategies"].sort(key=lambda s: s["teamId"])
    tpl["teams"].sort(key=lambda t: t["teamId"])


def divisions(tpl):
    for t in tpl["teams"]:
        if t["teamId"] == UTAH:
            t["divisionGroup"] = CENTRAL


def schedule(path=SCHEDULE):
    """The real 2026-27 regular season: [{league, homeTeamId, awayTeamId, month (0-11), day (0-30), round}]."""
    out = []
    for date, home, away in json.loads(pathlib.Path(path).read_text(encoding="utf-8"))["games"]:
        d = datetime.date.fromisoformat(date)
        out.append({"league": 0, "homeTeamId": SLOT[home], "awayTeamId": SLOT[away], "month": d.month - 1,
                    "day": d.day - 1, "round": 0})
    return out


def convert(tpl, E, sched=SCHEDULE):
    if tpl.get("nhlTeams") == NHL:
        # Repair a published template without rebuilding any rosters or lineups.
        ahl_rights_from_roster(tpl, E)
        return tpl
    remap_template(tpl)
    ahl_from_roster(tpl, E)
    list_farm_players(tpl)
    add_nhl_teams(tpl, E)
    add_farm_teams(tpl, E)
    ahl_rights_from_roster(tpl, E)
    add_team_records(tpl)
    divisions(tpl)
    tpl["schedule"] = schedule(sched)
    tpl["nhlTeams"] = NHL
    return tpl


def check(tpl):
    """Problems of a 32-team template (texts; empty when right)."""
    problems = []
    keys = sorted(t["teamId"] for t in tpl["teams"])
    if keys != list(range(64)):
        problems.append(f"teams are not keys 0-63: {keys}")
    games = collections.Counter()
    for g in tpl["schedule"]:
        games[g["homeTeamId"]] += 1
        games[g["awayTeamId"]] += 1
    if set(games) != set(range(NHL)) or set(games.values()) != {84}:
        problems.append(f"the schedule is not 84 games for 32 teams: {dict(games)}")
    on = collections.Counter(p["bio"]["teamID"] for p in tpl["players"])
    for t in tpl["teams"]:
        r = t["roster"]
        ids = [i for i in r["playerID"] if i >= 0]
        if len(ids) != r["numPlayers"] or on[t["teamId"]] != len(ids):
            problems.append(f"team {t['teamId']}: roster {len(ids)} / {r['numPlayers']}, players on it {on[t['teamId']]}")
        if sum(r["rosterStatus"]) != 20:
            problems.append(f"team {t['teamId']}: {sum(r['rosterStatus'])} dressed")
        if any(r[s] < 0 for s in ("g1", "g2", "l1c", "l1lw", "l1rw", "l1ld", "l1rd")):
            problems.append(f"team {t['teamId']}: empty first line")
    for coll in ("gmdata", "staff", "strategies"):
        if sorted(r["teamId"] for r in tpl[coll]) != list(range(NHL)):
            problems.append(f"{coll} is not 32 NHL teams")
    pk = collections.Counter(d["consoleKey"] for d in tpl["draftpicks"])
    if any(n > 1 for n in pk.values()) or len(tpl["draftpicks"]) > NHL * 42:
        problems.append("draft picks: keys doubled or too many")
    ids = collections.Counter(p["bio"]["playerId"] for p in tpl["players"])
    if any(n > 1 for n in ids.values()):
        problems.append("player ids doubled")
    return problems


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--template", required=True,
                    help="a 30-team template to convert, or a published 32-team template to repair rights only")
    ap.add_argument("--db", required=True, help="the roster database (<game>/_mods/db/nhlng.db)")
    ap.add_argument("--meta", required=True, help="<game>/_compiled/db/nhlng-meta.xml")
    ap.add_argument("--schedule", default=str(SCHEDULE))
    ap.add_argument("--out", required=True)
    args = ap.parse_args()
    opener = gzip.open if args.template.endswith(".gz") else open
    with opener(args.template, "rt", encoding="utf-8") as f:
        tpl = json.load(f)
    tpl = convert(tpl, gt.load(args.db, args.meta), args.schedule)
    problems = check(tpl)
    if problems:
        raise SystemExit("the 32-team template is not right:\n  " + "\n  ".join(problems))
    text = json.dumps(tpl, ensure_ascii=False, separators=(",", ":"))
    if args.out.endswith(".gz"):
        with gzip.open(args.out, "wt", encoding="utf-8") as f:
            f.write(text)
    else:
        pathlib.Path(args.out).write_text(text, encoding="utf-8")
    print(f"{len(tpl['teams'])} teams, {len(tpl['players'])} players, {len(tpl['schedule'])} games -> {args.out}")


if __name__ == "__main__":
    main()
