//! online/matchserver/test_gmc_roster.py's OverlayTest and ReadRosterTest: the same league
//! (64 teams of 23, world id = league player id) and roster tables, here as `Tab`s with every
//! field of the roster tables' descriptions (unset ones 0, as the Python tests' `Row`).

use super::*;
use rinkside_datatools::pyjson::Value as PV;
use serde_json::json;

const GOALIE: i64 = 4;
const DEFENCE: i64 = 3;

fn shape() -> Vec<i64> {
    let mut s = vec![GOALIE; 3];
    s.extend([DEFENCE; 7]);
    for _ in 0..4 {
        s.extend([0, 1, 2]);
    }
    s.push(0);
    s
}

fn world_id(key: i64, n: i64) -> i64 {
    1000 + key * 40 + n
}

fn to_j(v: serde_json::Value) -> J {
    json::loads(v.to_string().as_bytes()).ok().expect("JSON")
}

/// test_gmc_roster.league (the schedule: 84 games for each NHL team, as gmc_template32.check wants)
fn league() -> J {
    let (mut teams, mut players) = (Vec::new(), Vec::new());
    for key in 0..64 {
        let mut ids: Vec<i64> = (0..23).map(|n| world_id(key, n)).collect();
        ids.extend([-1; 17]);
        teams.push(json!({"teamId": key, "fullname": format!("TEAM {key}"), "ahlAffiliate": if key < 32 { 32 + key } else { -1 },
                          "roster": {"numPlayers": 23, "teamId": key, "playerID": ids}}));
        for (n, pos) in shape().into_iter().enumerate() {
            let id = world_id(key, n as i64);
            let bio = json!({"playerId": id, "worldPlayerID": id, "teamID": key, "proTeamID": if key < 32 { key } else { -1 },
                "position": pos, "jersey": n, "contCurrVal": 100, "contStatus": 0, "firstname": "P", "lastname": format!("R{id}"),
                "contCurrLen": 0, "contCurr2Way": 0, "contExVal": 0, "contExLen": 0, "contEx2Way": 0});
            players.push(if pos == GOALIE { json!({"bio": bio, "attributesGoalie": {"g_overall": 60}}) }
                         else { json!({"bio": bio, "attributesSkater": {"p_overall": 60}}) });
        }
    }
    let schedule: Vec<serde_json::Value> = (0..32).flat_map(|h| (1..=42).map(move |k| json!({"league": 0, "homeTeamId": h,
        "awayTeamId": (h + k) % 32, "month": 9, "day": 0, "round": 0}))).collect();
    let nhl: Vec<i64> = (0..32).collect();
    to_j(json!({"teams": teams, "players": players, "schedule": schedule, "nhlTeams": 32,
        "gmdata": nhl.iter().map(|k| json!({"teamId": k, "salary": 0, "salarySpace": 0})).collect::<Vec<_>>(),
        "staff": nhl.iter().map(|k| json!({"teamId": k})).collect::<Vec<_>>(),
        "strategies": nhl.iter().map(|k| json!({"teamId": k})).collect::<Vec<_>>(), "draftpicks": []}))
}

/// Every field name of each roster table (tools/content/data/nhlng-roster-meta.xml).
fn columns() -> HashMap<String, Vec<String>> {
    let xml = std::fs::read_to_string(meta_path()).expect("meta");
    let attr = |l: &str| {
        let at = l.find(" name=\"").expect("name") + 7;
        l[at..at + l[at..].find('"').unwrap()].to_string()
    };
    let (mut out, mut table): (HashMap<String, Vec<String>>, String) = (HashMap::new(), String::new());
    for l in xml.lines().map(str::trim_start) {
        if l.starts_with("<table ") {
            table = attr(l);
            out.insert(table.clone(), Vec::new());
        } else if l.starts_with("<field ") {
            out.get_mut(&table).unwrap().push(attr(l));
        }
    }
    out
}

/// test_gmc_roster.roster: league()'s players on their teams (`changes`: world id -> key), plus `extra`
/// (world id, key, position, overall) the league has not, and `free` among the free agents.
fn roster(changes: &[(i64, i64)], extra: &[(i64, i64, i64, i64)], free: &[i64]) -> Tables {
    tables(&roster_rows(changes, extra, free))
}

const NAMES: [&str; 8] = ["exhibitionplayers", "exhibitionplayerbiotable", "exhibitionskaterai", "exhibitiongoalieai",
    "exhibitionskaterequipment", "exhibitiongoalieequipment", "exhibitionrostertable", "exhibitionfreeagents"];

type Row = Vec<(&'static str, PV)>;
type Rows = HashMap<&'static str, Vec<Row>>;

// Distinguish extra players from minimum-rated teammates in the 23-man cut.
fn extra_skater(w: i64, ovr: i64) -> Row {
    vec![("game_id", i(w)), ("c_overall", i(ovr)), ("c_defawareness", i(63)), ("c_stickchecking", i(63)),
         ("c_shotblocking", i(63)), ("c_offawareness", i(63)), ("c_passing", i(63)), ("c_speed", i(63))]
}

fn roster_rows(changes: &[(i64, i64)], extra: &[(i64, i64, i64, i64)], free: &[i64]) -> Rows {
    let mut rows: Rows = NAMES.iter().map(|n| (*n, Vec::new())).collect();
    let mut entries: Vec<(i64, i64, i64, i64)> =
        (0..64).flat_map(|k| shape().into_iter().enumerate().map(move |(n, pos)| (world_id(k, n as i64), k, pos, 60))).collect();
    entries.extend_from_slice(extra);
    let i = |v: i64| PV::Int(v as i128);
    for (w, key, pos, ovr) in entries {
        let slot = slot_of(changes.iter().find(|c| c.0 == w).map_or(key, |c| c.1));
        rows.get_mut("exhibitionplayers").unwrap().push(vec![("index", i(w)), ("playerid", i(w)), ("table", i((pos == GOALIE) as i64))]);
        rows.get_mut("exhibitionplayerbiotable").unwrap().push(vec![("game_id", i(w)), ("position", i(pos)),
            ("firstname", PV::Str("P".into())), ("lastname", PV::Str(format!("R{w}"))), ("team", i(slot)),
            ("proteam", i(if slot < 32 { slot } else { -1 })), ("draftteam", i(-1)), ("jersey", i(w % 99))]);
        rows.get_mut(if pos == GOALIE { "exhibitiongoalieai" } else { "exhibitionskaterai" }).unwrap()
            .push(if pos != GOALIE && extra.iter().any(|e| e.0 == w) { extra_skater(w, ovr) }
                  else { vec![("game_id", i(w)), ("c_overall", i(ovr))] });
        if free.contains(&w) {
            rows.get_mut("exhibitionfreeagents").unwrap().push(vec![("playerindex", i(w))]);
        } else {
            let r = rows.get_mut("exhibitionrostertable").unwrap();
            let k = r.len() as i64;
            r.push(vec![("key", i(k)), ("team", i(slot)), ("playerindex", i(w)), ("rosterstatus", i(1))]);
        }
    }
    rows
}

fn tables(rows: &Rows) -> Tables {
    let cols = columns();
    NAMES.iter().map(|n| {
        let c = cols[*n].clone();
        let t = rows[n].iter().map(|r| c.iter().map(|f| r.iter().find(|x| x.0 == f).map_or(PV::Int(0), |x| x.1.clone())).collect()).collect();
        (n.to_string(), Tab::from_rows(c, t))
    }).collect()
}

fn players(tpl: &J) -> &Vec<J> {
    tpl.g("players").as_arr().unwrap()
}

fn by_world(tpl: &J) -> HashMap<i64, &J> {
    players(tpl).iter().map(|p| (p.g("bio").g("worldPlayerID").as_id().unwrap(), p)).collect()
}

fn n(v: &J) -> i64 {
    v.as_id().unwrap()
}

fn rostered(tpl: &J, key: i64) -> HashSet<i64> {
    let team = tpl.g("teams").as_arr().unwrap().iter().find(|t| n(t.g("teamId")) == key).unwrap();
    team.g("roster").g("playerID").as_arr().unwrap().iter().map(n).filter(|i| *i >= 0).collect()
}

fn ok(tpl: &J, e: &Tables) -> (J, Summary) {
    match overlay(tpl, e) {
        Ok(x) => x,
        Err(Refused::Roster(m) | Refused::Fail(Fail(m))) => panic!("{m}"),
    }
}

fn teams_of(tpl: &J) -> HashMap<i64, i64> {
    by_world(tpl).into_iter().map(|(w, p)| (w, n(p.g("bio").g("teamID")))).collect()
}

#[test]
fn the_official_roster_changes_nothing() {
    let tpl = league();
    let (out, s) = ok(&tpl, &roster(&[], &[], &[]));
    assert_eq!((s.players, s.added, s.released), (64 * 23, 0, 0));
    assert_eq!(teams_of(&out), teams_of(&tpl));
    assert_eq!(check(&out).ok(), Some(vec![]));
    assert_eq!(json::dumps(&tpl, json::ANSWER), json::dumps(&league(), json::ANSWER), "the official template is not changed");
}

#[test]
fn a_fantasy_draft_moves_players_with_their_rights() {
    let (a, b) = (world_id(0, 3), world_id(1, 3));
    let (out, _) = ok(&league(), &roster(&[(a, 1), (b, 0)], &[], &[]));
    let p = by_world(&out);
    assert_eq!((n(p[&a].g("bio").g("teamID")), n(p[&a].g("bio").g("proTeamID"))), (1, 1));
    assert_eq!((n(p[&b].g("bio").g("teamID")), n(p[&b].g("bio").g("proTeamID"))), (0, 0));
    let id = n(p[&a].g("bio").g("playerId"));
    assert!(rostered(&out, 1).contains(&id) && !rostered(&out, 0).contains(&id));
    assert_eq!(n(p[&a].g("bio").g("contCurrVal")), 100, "his league contract goes with him");
    assert_eq!(p[&a].g("bio").g("lastname").as_str(), Some(format!("R{a}").as_str()), "the roster's looks");
}

#[test]
fn made_players_join_with_new_ids() {
    let made = 99000;
    let (out, s) = ok(&league(), &roster(&[], &[(made, 2, 0, 75)], &[]));
    assert_eq!(s.added, 1);
    let p = by_world(&out)[&made];
    assert_eq!(n(p.g("bio").g("teamID")), 2);
    let official: HashSet<i64> = players(&league()).iter().map(|q| n(q.g("bio").g("playerId"))).collect();
    assert!(!official.contains(&n(p.g("bio").g("playerId"))));
    assert_eq!(n(p.g("attributesSkater").g("p_overall")), 11, "47 overall from the roster attributes");
}

#[test]
fn released_players_become_free_agents_and_others_stay() {
    let (gone, abroad) = (world_id(4, 5), world_id(5, 5));
    let (out, s) = ok(&league(), &roster(&[(abroad, 100)], &[], &[gone]));
    let p = by_world(&out);
    assert_eq!(s.released, 1);
    assert_eq!((n(p[&gone].g("bio").g("teamID")), n(p[&gone].g("bio").g("contCurrVal"))), (-1, 0));
    assert_eq!(n(p[&abroad].g("bio").g("teamID")), 5, "a player on no league club stays where the league has him");
    assert!(rostered(&out, 5).contains(&n(p[&abroad].g("bio").g("playerId"))));
}

#[test]
fn the_rosters_free_agents_have_its_ratings() {
    // one released by the roster, one already without a team in the league
    let (gone, unsigned) = (world_id(4, 5), 90001);
    let mut tpl = league();
    let mut p = (*by_world(&tpl)[&gone]).clone();
    let b = bio_mut(&mut p).ok().expect("bio");
    for (k, v) in [("playerId", unsigned), ("worldPlayerID", unsigned), ("teamID", -1), ("proTeamID", -1), ("contStatus", -1)] {
        b.set(k, J::Int(v));
    }
    b.set("lastname", J::s(&format!("R{unsigned}")));
    let mut all = players(&tpl).clone();
    all.push(p);
    tpl.set("players", J::arr(all));
    let mut rows = roster_rows(&[], &[(unsigned, 0, DEFENCE, 47)], &[gone, unsigned]);
    for (w, value) in [(gone, 45), (unsigned, 47)] {
        let row = row_of(&mut rows, "exhibitionskaterai", "game_id", w);
        set(row, "c_speed", i(value));
    }
    let (out, summary) = ok(&tpl, &tables(&rows));
    assert_eq!((summary.released, summary.added), (1, 0));
    let p = by_world(&out);
    for (w, speed) in [(gone, 45), (unsigned, 47)] {
        assert_eq!(n(p[&w].g("attributesSkater").g("p_speed")), speed);
        assert_eq!(n(p[&w].g("attributesSkater").g("p_overall")), if w == gone { 0 } else { 27 });
        let b = p[&w].g("bio");
        assert_eq!((n(b.g("teamID")), n(b.g("contStatus")), n(b.g("playerId"))), (-1, -1, w));
    }
}

#[test]
fn an_nhl_team_keeps_23_and_sends_the_rest_down() {
    let movers: Vec<(i64, i64)> = (10..12).map(|k| (world_id(40, k), 3)).collect();
    let (out, _) = ok(&league(), &roster(&movers, &[], &[]));
    let on = |key: i64| players(&out).iter().filter(|p| n(p.g("bio").g("teamID")) == key).count();
    assert_eq!(on(3), 23);
    assert_eq!(on(35), 25, "the farm club takes two");
    assert_eq!(check(&out).ok(), Some(vec![]));
}

#[test]
fn a_team_without_two_goalies_is_refused() {
    let goalies: Vec<(i64, i64)> = (0..3).map(|k| (world_id(7, k), 8)).collect();
    match overlay(&league(), &roster(&goalies, &[], &[])) {
        Err(Refused::Roster(m)) => assert_eq!(m, "Team 7 has 0 goalies and 20 skaters (needs 2 and 18)"),
        _ => panic!("not refused"),
    }
}

#[test]
fn short_positions_play_out_of_position() {
    let defence: Vec<(i64, i64)> = (3..7).map(|k| (world_id(9, k), 41)).collect();
    let extra: Vec<(i64, i64, i64, i64)> = (0..4).map(|k| (99100 + k, 9, 0, 50)).collect();
    let (out, _) = ok(&league(), &roster(&defence, &extra, &[]));
    assert_eq!(check(&out).ok(), Some(vec![]));
}

fn i(v: i64) -> PV {
    PV::Int(v as i128)
}

fn set(row: &mut Row, k: &'static str, v: PV) {
    match row.iter_mut().find(|x| x.0 == k) {
        Some(x) => x.1 = v,
        None => row.push((k, v)),
    }
}

/// The row of `table` whose `k` is `w`.
fn row_of<'a>(rows: &'a mut Rows, table: &str, k: &str, w: i64) -> &'a mut Row {
    rows.get_mut(table).unwrap().iter_mut().find(|r| r.iter().any(|x| x.0 == k && x.1 == i(w))).unwrap()
}

fn bio_at(tpl: &mut J, w: i64) -> &mut J {
    let Some(J::Arr(ps)) = tpl.get_mut("players") else { panic!("players") };
    ps.iter_mut().find(|p| p.g("bio").g("worldPlayerID").as_id() == Some(w)).unwrap().get_mut("bio").unwrap()
}

/// test_gmc_roster.OverlayTest.renumbered: the roster of league() with player `w` under the id `new` (the
/// same man: his name and birth date), his old id's bio kept but on no roster row.
fn renumbered(tpl: &mut J, w: i64, new: i64) -> Rows {
    let born = (1994, 1, 7);
    let b = bio_at(tpl, w);
    for (k, v) in [("firstname", J::s("P")), ("lastname", J::s(format!("R{w}"))), ("birthYear", J::Int(born.0 - 1900)),
                   ("birthMonth", J::Int(born.1)), ("birthDay", J::Int(born.2)), ("juniorLeague", J::Int(-1)), ("juniorTeam", J::Int(-1))] {
        b.set(k, v);
    }
    let mut rows = roster_rows(&[], &[], &[]);
    set(row_of(&mut rows, "exhibitionrostertable", "playerindex", w), "playerindex", i(new));
    let old = row_of(&mut rows, "exhibitionplayerbiotable", "game_id", w);
    for (k, v) in [("year", born.0), ("month", born.1), ("day", born.2)] {
        set(old, k, i(v));
    }
    let mut copy = old.clone();
    for (k, v) in [("game_id", new), ("juniorleague", 3), ("juniorteam", 12)] {
        set(&mut copy, k, i(v));
    }
    rows.get_mut("exhibitionplayers").unwrap().push(vec![("index", i(new)), ("playerid", i(new)), ("table", i(0))]);
    rows.get_mut("exhibitionplayerbiotable").unwrap().push(copy);
    rows.get_mut("exhibitionskaterai").unwrap().push(vec![("game_id", i(new)), ("c_overall", i(82)), ("c_speed", i(57))]);
    rows
}

fn add_row(rows: &mut Rows, team: i64, w: i64) {
    let r = rows.get_mut("exhibitionrostertable").unwrap();
    let k = r.len() as i64;
    r.push(vec![("key", i(k)), ("team", i(team)), ("playerindex", i(w)), ("rosterstatus", i(1))]);
}

fn named<'a>(tpl: &'a J, last: &str) -> Vec<&'a J> {
    players(tpl).iter().filter(|p| p.g("bio").g("lastname").as_str() == Some(last)).collect()
}

#[test]
fn a_player_under_another_id_is_not_doubled() {
    let (mut tpl, w, new) = (league(), world_id(0, 5), 88000);
    let rows = renumbered(&mut tpl, w, new);
    let (out, s) = ok(&tpl, &tables(&rows));
    let same = named(&out, &format!("R{w}"));
    assert_eq!(same.len(), 1, "one player, not his roster copy and his league record");
    let b = same[0].g("bio");
    assert_eq!((n(b.g("playerId")), n(b.g("teamID"))), (w, 0), "his league record, on his team");
    assert_eq!(n(same[0].g("attributesSkater").g("p_speed")), 57, "with the roster's ratings");
    assert_eq!((n(b.g("juniorLeague")), n(b.g("juniorTeam"))), (-1, -1), "not the roster's junior club");
    assert_eq!(s.added, 0);
    let team0 = out.g("teams").as_arr().unwrap().iter().find(|t| n(t.g("teamId")) == 0).unwrap();
    assert_eq!(team0.g("roster").g("playerID").as_arr().unwrap().iter().filter(|x| n(x) == w).count(), 1);
    assert_eq!(check(&out).ok(), Some(vec![]));
}

#[test]
fn the_same_man_under_two_ids_is_one_player() {
    let (mut tpl, w, new) = (league(), world_id(0, 5), 88000);
    let mut rows = renumbered(&mut tpl, w, new);
    add_row(&mut rows, 1, w);
    let (out, s) = ok(&tpl, &tables(&rows));
    assert_eq!(s.added, 0);
    let teams: Vec<i64> = named(&out, &format!("R{w}")).iter().map(|p| n(p.g("bio").g("teamID"))).collect();
    assert_eq!(teams, vec![0], "the first row's (team 0)");
}

#[test]
fn an_id_the_roster_gives_another_man_keeps_its_league_record() {
    // A PS3 roster from elsewhere: league player a's id is another man there (b: his name and birth date),
    // and a himself is under another id. Neither league record takes the other's name or contract.
    let mut tpl = league();
    let (a, b, a_there) = (world_id(0, 5), world_id(9, 5), 88000);
    for (w, cont, born, first, last) in [(a, 111, (90, 1, 1), "Äb", "Jämsen"), (b, 222, (95, 5, 5), "Cd", "Ef")] {
        let x = bio_at(&mut tpl, w);
        for (k, v) in [("contCurrVal", J::Int(cont)), ("birthYear", J::Int(born.0)), ("birthMonth", J::Int(born.1)),
                       ("birthDay", J::Int(born.2)), ("firstname", J::s(first)), ("lastname", J::s(last))] {
            x.set(k, v);
        }
    }
    let mut rows = roster_rows(&[], &[], &[]);
    for (w, first, last, born) in [(a, "Cd", "Ef", (1995, 5, 5)), (b, "Zz", "Other", (1999, 9, 9))] {
        let r = row_of(&mut rows, "exhibitionplayerbiotable", "game_id", w);
        set(r, "firstname", PV::Str(first.into()));
        set(r, "lastname", PV::Str(last.into()));
        for (k, v) in [("year", born.0), ("month", born.1), ("day", born.2)] {
            set(r, k, i(v));
        }
    }
    let mut there = row_of(&mut rows, "exhibitionplayerbiotable", "game_id", a).clone();
    set(&mut there, "firstname", PV::Str("AB".into()));
    set(&mut there, "lastname", PV::Str("Jamsen".into()));
    for (k, v) in [("game_id", a_there), ("year", 1991), ("month", 2), ("day", 2), ("team", 4), ("proteam", 4)] {
        set(&mut there, k, i(v));
    }
    rows.get_mut("exhibitionplayers").unwrap().push(vec![("index", i(a_there)), ("playerid", i(a_there)), ("table", i(0))]);
    rows.get_mut("exhibitionplayerbiotable").unwrap().push(there);
    rows.get_mut("exhibitionskaterai").unwrap().push(extra_skater(a_there, 70));
    add_row(&mut rows, 4, a_there);
    let (out, _) = ok(&tpl, &tables(&rows));
    let q: HashMap<i64, &J> = players(&out).iter().map(|p| (n(p.g("bio").g("playerId")), p.g("bio"))).collect();
    let look = |w: i64| (q[&w].g("lastname").as_str().unwrap().to_string(), n(q[&w].g("contCurrVal")), n(q[&w].g("teamID")));
    assert_eq!(look(a), ("Jamsen".to_string(), 111, 4), "a's record: on team 4, where the roster has him (accents and case aside)");
    assert_eq!(look(b), ("Ef".to_string(), 222, 0), "b's record: on team 0, as the roster's id of a");
    assert_eq!(q.values().filter(|p| ["Ef", "Jamsen", "Jämsen"].contains(&p.g("lastname").as_str().unwrap_or(""))).count(), 2);
}

#[test]
fn two_league_players_of_one_name_and_birth_date_match_neither() {
    let (mut tpl, w, new) = (league(), world_id(0, 5), 88000);
    let mut rows = renumbered(&mut tpl, w, new);
    let his: Vec<(&str, J)> = ["firstname", "lastname", "birthYear", "birthMonth", "birthDay"].iter()
        .map(|k| (*k, bio_at(&mut tpl, w).g(k).clone())).collect();
    let twin = bio_at(&mut tpl, world_id(7, 5));
    for (k, v) in his {
        twin.set(k, v);
    }
    rows.get_mut("exhibitionrostertable").unwrap().retain(|r| !r.iter().any(|x| x.0 == "playerindex" && x.1 == i(world_id(7, 5))));
    let (_, s) = ok(&tpl, &tables(&rows));
    assert_eq!(s.added, 1);
}

#[test]
fn names_compare_as_python_plain() {
    // python: gmc_roster.plain of each
    for (text, want) in [(J::s("Jämsen"), "jamsen"), (J::s("A.J."), "aj"), (J::s("Łukasz"), "ukasz"), (J::s("ﬁnn"), "finn"),
                         (J::s("ÆØ ß"), ""), (J::s("O'Neil-Smith"), "oneilsmith"), (J::Null, ""), (J::Int(0), ""),
                         (J::Int(5), "5"), (J::s(" 1st "), "1st")] {
        assert_eq!(plain(Some(&text)), want, "{text:?}");
    }
    assert_eq!(plain(None), "");
}

#[test]
fn team_names_read_as_python_title_case() {
    assert_eq!(title(strip_marks("ANAHEIM DUCKS™")), "Anaheim Ducks");
    assert_eq!(title(strip_marks(" LOS ANGELES KINGS® ")), "Los Angeles Kings");
    assert_eq!(title("ST. JOHN'S ICECAPS 2ND"), "St. John'S Icecaps 2Nd");
}

#[test]
fn a_ps3_roster_save_reads() {
    let raw = std::fs::read(meta_path().with_file_name("player_gear.SYS-DATA")).expect("fixture");
    let tables = read_roster(&raw, &meta_path()).ok().expect("read");
    assert!(tables["exhibitionplayerbiotable"].recs().count() > 1000);
}

#[test]
fn other_files_are_refused() {
    let mut zeros = b"RosterFile".to_vec();
    zeros.resize(110, 0);
    let mut png = b"\x89PNG".to_vec();
    png.resize(104, 0);
    for (raw, why) in [(Vec::new(), "not a roster save (no RosterFile / PS3RosterFile magic)"),
                       (zeros, "file CRC mismatch: the roster save is damaged"),
                       (png, "not a roster save (no RosterFile / PS3RosterFile magic)"),
                       (vec![b'x'; 9 << 20], "the file is too big for a roster save")] {
        match read_roster(&raw, &meta_path()) {
            Err(Refused::Roster(m)) => assert_eq!(m, why),
            _ => panic!("{why}: not refused"),
        }
    }
}

// The companion Python run writes the expected player map from the same template and save.
#[test]
#[ignore = "set SKATER_CHECK to the verification directory"]
fn roster_overall_parity() {
    let dir = PathBuf::from(std::env::var_os("SKATER_CHECK").unwrap());
    let read = |name: &str| std::fs::read(dir.join(name)).unwrap();
    let mut tpl = json::loads(&read("template.json")).ok().unwrap();
    super::super::prepare(&mut tpl).unwrap();
    let tables = read_roster(&read("RosterFile"), &meta_path()).ok().unwrap();
    let (out, _) = ok(&tpl, &tables);
    let values = |t: &J| -> BTreeMap<i64, i64> {
        players(t).iter().filter_map(|p| Some((p.g("bio").g("playerId").as_id()?,
            p.g("attributesSkater").g("p_overall").as_id()?))).collect()
    };
    for (name, t) in [("official", &tpl), ("custom", &out)] {
        let expected: BTreeMap<i64, i64> = serde_json::from_slice(&read(&format!("{name}.json"))).unwrap();
        assert!(!expected.is_empty());
        assert_eq!(values(t), expected);
        println!("{name}: {} skaters matched", expected.len());
    }
}
