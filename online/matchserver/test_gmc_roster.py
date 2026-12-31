"""Tests for gmc_roster.py and gmc_custom.py (GM Connected leagues from a commissioner's own roster save).

    python -m unittest discover -s online/matchserver -v
"""
import json
import os
import pathlib
import sys
import tempfile
import unittest
import urllib.error
import urllib.request

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gmc_roster  # noqa: E402
import gmconnected  # noqa: E402
import matchserver  # noqa: E402
import gmc_template as gt  # noqa: E402
import gmc_template32 as g32  # noqa: E402

GOALIE, DEFENCE = 4, 3
SHAPE = [GOALIE] * 3 + [DEFENCE] * 7 + [0, 1, 2] * 4 + [0]  # 23: 3 G, 7 D, 13 forwards
ME, OTHER = 0x0009000000000001, 0x0009000000000002


class Row(dict):
    """A roster table row: the fields a test does not set are 0."""
    def __missing__(self, key):
        return 0


def world_id(key, n):
    return 1000 + key * 40 + n


def league():
    """The official template: 64 teams of 23 (world id = league player id), the real schedule."""
    teams, players = [], []
    for key in range(64):
        ids = [world_id(key, n) for n in range(23)]
        roster = {"numPlayers": 23, "teamId": key, "playerID": ids + [-1] * 17}
        teams.append({"teamId": key, "fullname": f"TEAM {key}", "ahlAffiliate": 32 + key if key < 32 else -1,
                      "roster": roster})
        for n, pos in enumerate(SHAPE):
            bio = {"playerId": ids[n], "worldPlayerID": ids[n], "teamID": key, "proTeamID": key if key < 32 else -1,
                   "position": pos, "jersey": n, "contCurrVal": 300, "contStatus": 0, "firstname": "P", "lastname": f"R{ids[n]}"}
            bio.update({k: 0 for k in ("contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way")})
            rating = {"g_overall": 60} if pos == GOALIE else {"p_overall": 60}
            players.append({"bio": bio, "attributesGoalie" if pos == GOALIE else "attributesSkater": rating})
    nhl = range(32)
    return {"teams": teams, "players": players, "schedule": g32.schedule(), "nhlTeams": 32,
            "gmdata": [{"teamId": k, "salary": 0, "salarySpace": 0} for k in nhl],
            "staff": [{"teamId": k} for k in nhl], "strategies": [{"teamId": k} for k in nhl], "draftpicks": []}


def extra_skater(w, ovr):
    # Distinguish extra players from minimum-rated teammates in the 23-man cut.
    return Row(game_id=w, c_overall=ovr, c_defawareness=63, c_stickchecking=63,
               c_shotblocking=63, c_offawareness=63, c_passing=63, c_speed=63)


def roster(changes=None, extra=(), free=()):
    """A roster save's tables of league(): every player on his team (changes: {world id: slot}), plus `extra`
    [(world id, slot, position, overall)] players the league has not, and `free` players in its free agents."""
    changes = changes or {}
    E = {t: [] for t in ("exhibitionplayers", "exhibitionplayerbiotable", "exhibitionskaterai", "exhibitiongoalieai",
                         "exhibitionskaterequipment", "exhibitiongoalieequipment", "exhibitionrostertable",
                         "exhibitionfreeagents")}
    added = {r[0] for r in extra}
    entries = [(world_id(k, n), k, pos, 60) for k in range(64) for n, pos in enumerate(SHAPE)] + list(extra)
    for w, key, pos, ovr in entries:
        slot = gmc_roster.slot_of(changes.get(w, key))
        E["exhibitionplayers"].append(Row(index=w, playerid=w, table=1 if pos == GOALIE else 0))
        E["exhibitionplayerbiotable"].append(Row(game_id=w, position=pos, firstname="P", lastname=f"R{w}", team=slot,
                                                 proteam=slot if slot < 32 else -1, draftteam=-1, jersey=w % 99))
        E["exhibitiongoalieai" if pos == GOALIE else "exhibitionskaterai"].append(
            extra_skater(w, ovr) if w in added and pos != GOALIE else Row(game_id=w, c_overall=ovr))
        if w in free:
            E["exhibitionfreeagents"].append(Row(playerindex=w))
        else:
            E["exhibitionrostertable"].append(Row(key=len(E["exhibitionrostertable"]), team=slot, playerindex=w,
                                                  rosterstatus=1))
    return E


def by_world(tpl):
    return {p["bio"]["worldPlayerID"]: p for p in tpl["players"]}


def rostered(tpl, key):
    team = next(t for t in tpl["teams"] if t["teamId"] == key)
    return {i for i in team["roster"]["playerID"] if i >= 0}


class OverlayTest(unittest.TestCase):
    def test_the_official_roster_changes_nothing(self):
        tpl = league()
        out, summary = gmc_roster.overlay(tpl, roster())
        self.assertEqual(summary, {"players": 64 * 23, "added": 0, "released": 0})
        self.assertEqual({w: p["bio"]["teamID"] for w, p in by_world(out).items()},
                         {w: p["bio"]["teamID"] for w, p in by_world(tpl).items()})
        self.assertEqual(g32.check(out), [])
        self.assertEqual(tpl, league(), "the official template is not changed")

    def test_a_fantasy_draft_moves_players_with_their_rights(self):
        a, b = world_id(0, 3), world_id(1, 3)  # two defencemen trade places
        out, _ = gmc_roster.overlay(league(), roster({a: 1, b: 0}))
        p = by_world(out)
        self.assertEqual((p[a]["bio"]["teamID"], p[a]["bio"]["proTeamID"]), (1, 1))
        self.assertEqual((p[b]["bio"]["teamID"], p[b]["bio"]["proTeamID"]), (0, 0))
        self.assertIn(p[a]["bio"]["playerId"], rostered(out, 1))
        self.assertNotIn(p[a]["bio"]["playerId"], rostered(out, 0))
        self.assertEqual(p[a]["bio"]["contCurrVal"], 300, "his league contract goes with him")
        self.assertEqual(p[a]["bio"]["lastname"], f"R{a}", "the roster's looks")

    def test_made_players_join_with_new_ids(self):
        made = 99000
        out, summary = gmc_roster.overlay(league(), roster(extra=[(made, 2, 0, 75)]))
        self.assertEqual(summary["added"], 1)
        p = by_world(out)[made]
        self.assertEqual(p["bio"]["teamID"], 2)
        self.assertNotIn(p["bio"]["playerId"], {q["bio"]["playerId"] for q in league()["players"]})
        self.assertEqual(p["attributesSkater"]["p_overall"], 11, "47 overall from the roster attributes")

    def test_released_players_become_free_agents_and_others_stay(self):
        gone, abroad = world_id(4, 5), world_id(5, 5)
        E = roster({abroad: 100}, free=[gone])  # one released, one on a European club (slot 100)
        out, summary = gmc_roster.overlay(league(), E)
        p = by_world(out)
        self.assertEqual(summary["released"], 1)
        self.assertEqual((p[gone]["bio"]["teamID"], p[gone]["bio"]["contCurrVal"]), (-1, 0))
        self.assertEqual(p[abroad]["bio"]["teamID"], 5, "a player on no league club stays where the league has him")
        self.assertIn(p[abroad]["bio"]["playerId"], rostered(out, 5))

    def test_the_rosters_free_agents_have_its_ratings(self):
        # one released by the roster, one already without a team in the league
        gone, unsigned = world_id(4, 5), 90001
        tpl = league()
        tpl["players"].append({"bio": dict(by_world(tpl)[gone]["bio"], playerId=unsigned, worldPlayerID=unsigned,
                                           lastname=f"R{unsigned}", teamID=-1, proTeamID=-1, contStatus=-1),
                               "attributesSkater": {"p_overall": 60}})
        E = roster(extra=[(unsigned, 0, DEFENCE, 47)], free=[gone, unsigned])
        for a in E["exhibitionskaterai"]:
            if a["game_id"] in (gone, unsigned):
                a.update({"c_" + k: 45 if a["game_id"] == gone else 47 for k in gt.SKATER_RATINGS})
        out, summary = gmc_roster.overlay(tpl, E)
        p = by_world(out)
        self.assertEqual((summary["released"], summary["added"]), (1, 0))
        self.assertEqual([p[w]["attributesSkater"]["p_overall"] for w in (gone, unsigned)], [40, 44])
        self.assertEqual([(p[w]["bio"]["teamID"], p[w]["bio"]["contStatus"], p[w]["bio"]["playerId"])
                          for w in (gone, unsigned)], [(-1, -1, gone), (-1, -1, unsigned)])

    def renumbered(self, tpl, w, new, born=(1994, 1, 7)):
        """The roster save of league() with player `w` under the id `new` (the same man: his name and birth
        date), his old id's bio kept but on no roster row: how a roster saved in the game had some players."""
        for p in tpl["players"]:
            if p["bio"]["worldPlayerID"] == w:
                p["bio"].update(firstname="P", lastname=f"R{w}", birthYear=born[0] - 1900, birthMonth=born[1],
                                birthDay=born[2], juniorLeague=-1, juniorTeam=-1)
        E = roster()
        row = next(r for r in E["exhibitionrostertable"] if r["playerindex"] == w)
        row["playerindex"] = new
        old = next(b for b in E["exhibitionplayerbiotable"] if b["game_id"] == w)
        old.update(year=born[0], month=born[1], day=born[2])  # the tables' full year (gmc_template.year)
        E["exhibitionplayers"].append(Row(index=new, playerid=new, table=0))
        E["exhibitionplayerbiotable"].append(Row(old, game_id=new, juniorleague=3, juniorteam=12))
        E["exhibitionskaterai"].append(Row(game_id=new, c_overall=82, c_speed=57))
        return E

    def test_a_player_under_another_id_is_not_doubled(self):
        tpl, w, new = league(), world_id(0, 5), 88000
        E = self.renumbered(tpl, w, new)
        out, summary = gmc_roster.overlay(tpl, E)
        same = [p for p in out["players"] if p["bio"]["lastname"] == f"R{w}"]
        self.assertEqual(len(same), 1, "one player, not his roster copy and his league record")
        p = same[0]
        self.assertEqual((p["bio"]["playerId"], p["bio"]["teamID"]), (w, 0), "his league record, on his team")
        self.assertEqual(p["attributesSkater"]["p_speed"], 57, "with the roster's ratings")
        self.assertEqual((p["bio"]["juniorLeague"], p["bio"]["juniorTeam"]), (-1, -1), "not the roster's junior club")
        self.assertEqual(summary["added"], 0)
        self.assertEqual(sum(i == w for i in next(t for t in out["teams"] if t["teamId"] == 0)["roster"]["playerID"]), 1)
        self.assertEqual(g32.check(out), [])

    def test_the_same_man_under_two_ids_is_one_player(self):
        tpl, w, new = league(), world_id(0, 5), 88000
        E = self.renumbered(tpl, w, new)
        E["exhibitionrostertable"].append(Row(key=len(E["exhibitionrostertable"]), team=1, playerindex=w, rosterstatus=1))
        out, summary = gmc_roster.overlay(tpl, E)
        self.assertEqual(summary["added"], 0)
        self.assertEqual([p["bio"]["teamID"] for p in out["players"] if p["bio"]["lastname"] == f"R{w}"], [0],
                         "the first row's (team 0)")

    def test_an_id_the_roster_gives_another_man_keeps_its_league_record(self):
        # A PS3 roster from elsewhere: league player a's id is another man there (b: his name and birth date),
        # and a himself is under another id. Neither league record takes the other's name or contract.
        tpl = league()
        a, b, a_there = world_id(0, 5), world_id(9, 5), 88000
        recs = by_world(tpl)
        recs[a]["bio"].update(contCurrVal=311, birthYear=90, birthMonth=1, birthDay=1, firstname="Äb", lastname="Jämsen")
        recs[b]["bio"].update(contCurrVal=222, birthYear=95, birthMonth=5, birthDay=5, firstname="Cd", lastname="Ef")
        E = roster()
        bios = {x["game_id"]: x for x in E["exhibitionplayerbiotable"]}
        bios[a].update(firstname="Cd", lastname="Ef", year=1995, month=5, day=5)  # b, on team 0
        bios[b].update(firstname="Zz", lastname="Other", year=1999, month=9, day=9)  # nobody of the league
        E["exhibitionplayers"].append(Row(index=a_there, playerid=a_there, table=0))
        E["exhibitionplayerbiotable"].append(Row(bios[a], game_id=a_there, firstname="AB", lastname="Jamsen",
                                                 year=1991, month=2, day=2, team=4, proteam=4))
        E["exhibitionskaterai"].append(extra_skater(a_there, 70))
        E["exhibitionrostertable"].append(Row(key=len(E["exhibitionrostertable"]), team=4, playerindex=a_there,
                                              rosterstatus=1))
        out, _ = gmc_roster.overlay(tpl, E)
        q = {p["bio"]["playerId"]: p["bio"] for p in out["players"]}
        self.assertEqual((q[a]["lastname"], q[a]["contCurrVal"], q[a]["teamID"]), ("Jamsen", 311, 4),
                         "a's record: on team 4, where the roster has him (accents and case aside)")
        self.assertEqual((q[b]["lastname"], q[b]["contCurrVal"], q[b]["teamID"]), ("Ef", 222, 0),
                         "b's record: on team 0, as the roster's id of a")
        self.assertEqual(sum(p["lastname"] in ("Ef", "Jamsen", "Jämsen") for p in q.values()), 2)

    def test_two_league_players_of_one_name_and_birth_date_match_neither(self):
        tpl, w, new = league(), world_id(0, 5), 88000
        E = self.renumbered(tpl, w, new)
        twin = next(p for p in tpl["players"] if p["bio"]["worldPlayerID"] == world_id(7, 5))
        twin["bio"].update({k: by_world(tpl)[w]["bio"][k] for k in ("firstname", "lastname", "birthYear",
                                                                     "birthMonth", "birthDay")})
        E["exhibitionrostertable"] = [r for r in E["exhibitionrostertable"] if r["playerindex"] != world_id(7, 5)]
        _, summary = gmc_roster.overlay(tpl, E)
        self.assertEqual(summary["added"], 1)

    def test_an_nhl_team_keeps_23_and_sends_the_rest_down(self):
        movers = [world_id(40, n) for n in range(10, 12)]  # two of AHL club 40's defencemen go up to team 3
        out, _ = gmc_roster.overlay(league(), roster({w: 3 for w in movers}))
        on = [p for p in out["players"] if p["bio"]["teamID"] == 3]
        self.assertEqual(len(on), 23)
        self.assertEqual(sum(p["bio"]["teamID"] == 35 for p in out["players"]), 25, "the farm club takes two")
        self.assertEqual(g32.check(out), [])

    def test_a_team_without_two_goalies_is_refused(self):
        goalies = [world_id(7, n) for n in range(3)]
        with self.assertRaisesRegex(gmc_roster.RosterError, "Team 7 has 0 goalies"):
            gmc_roster.overlay(league(), roster({w: 8 for w in goalies}))

    def test_short_positions_play_out_of_position(self):
        defence = [world_id(9, n) for n in range(3, 7)]  # four of team 9's seven defencemen leave
        out, _ = gmc_roster.overlay(league(), roster({w: 41 for w in defence}, extra=[
            (99100 + n, 9, 0, 50) for n in range(4)]))  # four forwards come
        self.assertEqual(g32.check(out), [])


class ReadRosterTest(unittest.TestCase):
    def test_a_ps3_roster_save_reads(self):
        raw = (gmc_roster.CONTENT / "data" / "player_gear.SYS-DATA").read_bytes()
        tables = gmc_roster.read_roster(raw)
        self.assertGreater(len(tables["exhibitionplayerbiotable"]), 1000)

    def test_other_files_are_refused(self):
        for raw in (b"", b"RosterFile" + b"\0" * 100, b"\x89PNG" + b"\0" * 100, b"x" * (9 << 20)):
            with self.assertRaises(gmc_roster.RosterError):
                gmc_roster.read_roster(raw)


class CustomLeagueTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        path = os.path.join(self.tmp.name, "tpl.json")
        pathlib.Path(path).write_text(json.dumps(league()), encoding="utf-8")
        self.svc = gmconnected.GmConnected(os.path.join(self.tmp.name, "gmc.db"), path, lambda h, ip: None)
        self.real_read = gmc_roster.read_roster
        self.moved = world_id(0, 3)
        gmc_roster.read_roster = lambda raw: roster({self.moved: 1})

    def tearDown(self):
        gmc_roster.read_roster = self.real_read
        self.svc.store.close()
        self.tmp.cleanup()

    def team_of(self, league_id, world):
        players = self.svc.store.reader.execute(
            "SELECT doc FROM gmc_docs WHERE league = ? AND coll = 'players'", (league_id,)).fetchall()
        bios = [json.loads(d[0])["bio"] for d in players]
        return next(b["teamID"] for b in bios if b["worldPlayerID"] == world)

    def test_the_commissioners_roster_makes_his_leagues(self):
        info = self.svc.custom.upload(ME, "My draft.ros", b"roster")
        self.assertEqual(info["name"], "My draft.ros")
        self.assertEqual(self.svc.custom.info(OTHER), None)
        mine = self.svc.create({"name": "Draft league", "teamid": 1}, ME)
        theirs = self.svc.create({"name": "Plain league", "teamid": 1}, OTHER)
        self.assertEqual(self.team_of(mine, self.moved), 1)
        self.assertEqual(self.team_of(theirs, self.moved), 0)
        # Team Select before a league exists shows the player's roster
        ids = {p["bio"]["worldPlayerID"] for p in
               self.svc.template_route("team/1/players", {}, {}, ME)[1]["players"]}
        self.assertIn(self.moved, ids)
        self.svc.custom.remove(ME)
        again = self.svc.create({"name": "Back to official", "teamid": 1}, ME)
        self.assertEqual(self.team_of(again, self.moved), 0)
        self.assertEqual(self.team_of(mine, self.moved), 1, "a league made before keeps its players")

    def test_a_roster_that_cannot_make_a_league_is_not_kept(self):
        gmc_roster.read_roster = lambda raw: roster({world_id(7, n): 8 for n in range(3)})
        with self.assertRaises(gmc_roster.RosterError):
            self.svc.custom.upload(ME, "broken", b"roster")
        self.assertIsNone(self.svc.custom.info(ME))


class RosterApiTest(unittest.TestCase):
    def test_upload_show_and_remove(self):
        tmp = tempfile.TemporaryDirectory()
        path = os.path.join(tmp.name, "tpl.json")
        pathlib.Path(path).write_text(json.dumps(league()), encoding="utf-8")
        server = matchserver.MatchServer(os.path.join(tmp.name, "t.db"), "127.0.0.1", 0, tunnel_port=0,
                                         gmc_template=path)
        server.start()
        real_read = gmc_roster.read_roster
        try:
            server.accounts.register("user_1", "correct horse", "127.0.0.1")
            token, _ = server.accounts.login("user_1", "correct horse")
            # The league service knows a renamed player by the name he signed up with (Accounts.xuid).
            uid = server.accounts._db.execute("SELECT id FROM users WHERE username = 'user_1'").fetchone()[0]
            server.accounts.rename(uid, "user_2")

            def call(method, body=None, query=""):
                req = urllib.request.Request(f"http://127.0.0.1:{server.http_port}/api/gmc/roster{query}",
                                             data=body, method=method, headers={"Authorization": f"Bearer {token}"})
                try:
                    with urllib.request.urlopen(req, timeout=10) as r:
                        return r.status, json.loads(r.read())
                except urllib.error.HTTPError as e:
                    return e.code, json.loads(e.read())

            self.assertEqual(call("GET"), (200, {"roster": None}))
            status, body = call("POST", b"not a roster", "?name=junk")
            self.assertEqual(status, 400)
            self.assertIn("not a roster save", json.dumps(body))
            gmc_roster.read_roster = lambda raw: roster({world_id(0, 3): 1})
            status, body = call("POST", b"roster", "?name=Draft%201")
            self.assertEqual((status, body["roster"]["name"]), (200, "Draft 1"))
            persona = matchserver.xuid_for("user_1")
            self.assertIsNotNone(server.gmc.custom.template(persona))
            self.assertEqual(call("GET")[1]["roster"]["name"], "Draft 1")
            self.assertEqual(call("DELETE"), (200, {}))
            self.assertEqual(call("GET"), (200, {"roster": None}))
        finally:
            gmc_roster.read_roster = real_read
            server.stop()
            server.accounts._db.close()
            server.gmc.store.close()
            tmp.cleanup()


if __name__ == "__main__":
    unittest.main()
