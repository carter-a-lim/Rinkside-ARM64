//! StatsComponent and the EASHL report path (port document, section 12): the stat groups, the
//! leaderboard tree, the Elo board from the stand-in match server's `/api/players`, the club and
//! player boards; with the database, an EASHL club game's two reports onto both clubs' records,
//! its `/api/server/club-game` post, a Drop-In's player lines onto the records, a lobby never
//! started recording nothing, and the stats counted from those reports; HUT's board (`hut_board`).

use std::net::SocketAddr;
use std::time::Duration;

use blaze_proto::tdf::{Struct, Value};
use serde_json::json;

use crate::client::{self, Client};
use crate::conformance::Report;
use crate::dbchecks::{int_map, sign, var, REPORT};
use crate::fakematch::FakeMatch;
use crate::pg::Pg;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);
const USER: (i128, i128) = (0x7802, 1);
/// Report variables' TDF ids (schema.json tdf_ids).
const OTP_PLAYER: u32 = 3041490925;
const CLUB_PLAYER: u32 = 4140599304;
const CLUB_PLAYER_STATS: u32 = 1354969768;
const CLUB_REPORT: u32 = 352393223;

fn e<E: std::fmt::Display>(x: E) -> String {
    x.to_string()
}

pub fn ok(c: &mut Client, name: &str, body: Struct) -> Result<Struct, String> {
    let r = c.call(name, &body).map_err(e)?;
    if r.error != 0 {
        return Err(format!("{name}: {}", error_name(r.error)));
    }
    Ok(r.body)
}

fn strs(v: Option<&[Value]>) -> Vec<String> {
    v.unwrap_or(&[]).iter().map(|x| x.as_str().unwrap_or("?").to_string()).collect()
}

/// A board's column names.
pub fn columns(group: &Struct) -> Vec<String> {
    group.list("LIST").unwrap_or(&[]).iter().filter_map(Value::as_struct).map(|c| c.str("NAME").unwrap_or("").to_string()).collect()
}

fn otype(s: &Struct, name: &str) -> (i128, i128) {
    match s.get(name) {
        Some(Value::ObjectType(o)) => (o.component as i128, o.ty as i128),
        _ => (-1, -1),
    }
}

/// getStatsByGroup's notification: (KEY, each entity's (id, values)).
pub fn stats(c: &mut Client, group: &str, ids: &[i128], scope: &[(&str, i128)]) -> Result<(String, Vec<(i128, Vec<String>)>), String> {
    let mut req = Struct::new().with("NAME", group).with("EID", client::ints(ids)).with("VID", 7u32);
    if !scope.is_empty() {
        req = req.with("KSUM", client::str_int_map(scope));
    }
    ok(c, "StatsComponent.getStatsByGroup", req)?;
    let n = c.wait_note("StatsComponent.GetStatsAsyncNotification", 10 * S, |n| n.str("GRNM") == Some(group))
        .ok_or(format!("{group}: no stats notification"))?;
    let list = n.strukt("STS").and_then(|s| s.list("STAT")).unwrap_or(&[]).iter().filter_map(Value::as_struct)
        .map(|s| (s.int("EID").unwrap_or(-1), strs(s.list("STAT")))).collect();
    Ok((n.str("KEY").unwrap_or("").to_string(), list))
}

/// getLeaderboardTreeAsync's nodes (NDID, NAME, LAST).
fn tree(c: &mut Client, folder: &str) -> Result<Vec<(i128, String, bool)>, String> {
    ok(c, "StatsComponent.getLeaderboardTreeAsync", Struct::new().with("NAME", folder))?;
    let mut nodes = Vec::new();
    while let Some(n) = c.wait_note("StatsComponent.GetLeaderboardTreeNotification", 5 * S, |_| true) {
        let last = n.int("LAST") == Some(1);
        nodes.push((n.int("NDID").unwrap_or(-1), n.str("NAME").unwrap_or("").to_string(), last));
        if last {
            break;
        }
    }
    Ok(nodes)
}

/// The "Club" folder's nodes, by id from 1: (NAME, first child, end of the children).
pub fn club_tree(c: &mut Client) -> Result<Vec<(String, i128, i128)>, String> {
    folder_tree(c, "Club")
}

/// The main folder's.
pub fn main_tree(c: &mut Client) -> Result<Vec<(String, i128, i128)>, String> {
    folder_tree(c, "")
}

fn folder_tree(c: &mut Client, folder: &str) -> Result<Vec<(String, i128, i128)>, String> {
    ok(c, "StatsComponent.getLeaderboardTreeAsync", Struct::new().with("NAME", folder))?;
    let mut nodes = Vec::new();
    while let Some(n) = c.wait_note("StatsComponent.GetLeaderboardTreeNotification", 5 * S, |_| true) {
        nodes.push((n.str("NAME").unwrap_or("").to_string(), n.int("CHDS").unwrap_or(0), n.int("CHDE").unwrap_or(0)));
        if n.int("NDID") != Some(nodes.len() as i128) {
            return Err(format!("node {:?} in place {}", n.int("NDID"), nodes.len()));
        }
        if n.int("LAST") == Some(1) {
            break;
        }
    }
    Ok(nodes)
}

/// The board the game finds at a place (board, index, variation), as its leaderboard adaptor walks
/// the tree: a node's children are first..end, the end not included; "" outside them.
pub fn leaf(nodes: &[(String, i128, i128)], path: &[usize]) -> String {
    let mut at = 1i128;
    for &i in path {
        let Some((_, first, end)) = nodes.get(at as usize - 1) else { return String::new() };
        if first + i as i128 >= *end {
            return String::new();
        }
        at = first + i as i128;
    }
    nodes.get(at as usize - 1).map(|n| n.0.clone()).unwrap_or_default()
}

/// A board's rows: (ENID, ENAM, RANK, RSTA, STAT).
pub fn rows(b: &Struct) -> Vec<(i128, String, i128, String, Vec<String>)> {
    b.list("LDLS").unwrap_or(&[]).iter().filter_map(Value::as_struct).map(|r| (r.int("ENID").unwrap_or(-1),
        r.str("ENAM").unwrap_or("").to_string(), r.int("RANK").unwrap_or(-1), r.str("RSTA").unwrap_or("").to_string(), strs(r.list("STAT")))).collect()
}

pub fn board(c: &mut Client, name: &str) -> Result<Vec<(i128, String, i128, String, Vec<String>)>, String> {
    Ok(rows(&ok(c, "StatsComponent.getLeaderboard", Struct::new().with("NAME", name).with("STRT", 0).with("COUN", 0))?))
}

/// StatsComponent.EntityId for a player not signed in.
fn fnv_id(name: &str) -> i128 {
    let mut h: u32 = 2166136261;
    for b in name.to_lowercase().bytes() {
        h = (h ^ b as u32).wrapping_mul(16777619);
    }
    (0x0001_0000_0000_0000i64 | h as i64) as i128
}

/// Database off or on: the stat groups' layouts, the leaderboard tree, the Elo board and the
/// boards' layouts.
pub fn run(report: &Report, core: SocketAddr, fake: &FakeMatch) {
    report.section("stats", || {
        let mut c = sign_one(core, "stats_me", 5001)?;
        let me = c.id as i128;
        let ks = ok(&mut c, "StatsComponent.getKeyScopesMap", Struct::new())?;
        let items: Vec<(String, Vec<(i128, i128)>)> = ks.map("KSIT").unwrap_or(&[]).iter().map(|(k, v)| (k.as_str().unwrap_or("").to_string(),
            v.as_struct().and_then(|s| s.map("KSVL")).unwrap_or(&[]).iter().map(|(a, b)| (a.as_int().unwrap_or(-1), b.as_int().unwrap_or(-1))).collect())).collect();
        report.check("stats: getKeyScopesMap: club 0..2^31-1, pos 0..10", items == vec![("club".into(), vec![(0, i32::MAX as i128)]), ("pos".into(), vec![(0, 10)])],
            format!("{items:?}"));
        let gl = ok(&mut c, "StatsComponent.getStatGroupList", Struct::new())?;
        let groups: Vec<(String, Vec<(String, i128)>)> = gl.list("GRPS").unwrap_or(&[]).iter().filter_map(Value::as_struct)
            .map(|g| (g.str("NAME").unwrap_or("").to_string(), g.map("KSUM").unwrap_or(&[]).iter()
                .map(|(k, v)| (k.as_str().unwrap_or("").to_string(), v.as_int().unwrap_or(0))).collect())).collect();
        let names: Vec<&str> = groups.iter().map(|g| g.0.as_str()).collect();
        report.check("stats: getStatGroupList: the six EASHL groups in order, the roster's scoped by club",
            names == ["StatPerformanceTracker", "StatPerformanceTrackerRankedOTP", "StatClubRulesPlayer", "ClubMemberStats", "StatClubRulesPlayerPrev", "GlobalStats"]
            && groups.iter().all(|(n, k)| *k == vec![if n == "ClubMemberStats" { ("club".to_string(), -2) } else { ("pos".to_string(), -1) }]),
            format!("{groups:?}"));
        let g = ok(&mut c, "StatsComponent.getStatGroup", Struct::new().with("NAME", "StatPerformanceTracker"))?;
        let descs: Vec<&Struct> = g.list("STAT").unwrap_or(&[]).iter().filter_map(Value::as_struct).collect();
        report.check("stats: getStatGroup StatPerformanceTracker: 70 stats, Goals at 7, unnamed UNKNOWN_n, user entities",
            descs.len() == 70 && descs[7].str("NAME") == Some("Goals") && descs[1].str("NAME") == Some("UNKNOWN_1") && descs[7].int("TYPE") == Some(1)
            && otype(&g, "ETYP") == USER, format!("{} stats", descs.len()));
        let g = ok(&mut c, "StatsComponent.getStatGroup", Struct::new().with("NAME", "ClubMemberStats"))?;
        let descs: Vec<&Struct> = g.list("STAT").unwrap_or(&[]).iter().filter_map(Value::as_struct).collect();
        let heads: Vec<&str> = descs.iter().map(|d| d.str("SDSC").unwrap_or("")).collect();
        report.check("stats: getStatGroup ClubMemberStats: the roster's six columns", heads == ["GP", "G", "A", "+/-", "PIM", "HITS"]
            && descs.iter().all(|d| d.str("KIND") == Some("~num") && d.str("META") == Some("center|62")), format!("{heads:?}"));
        let g = ok(&mut c, "StatsComponent.getStatGroup", Struct::new().with("NAME", "GlobalStats"))?;
        report.check("stats: getStatGroup GlobalStats: 3 wide, no entity type", g.list("STAT").map(<[Value]>::len) == Some(3) && otype(&g, "ETYP") == (0, 0),
            format!("{:?}", otype(&g, "ETYP")));

        // The position follows the group's order per connection, unless the request names it.
        let (k1, v1) = stats(&mut c, "StatPerformanceTracker", &[me], &[])?;
        let (k2, _) = stats(&mut c, "StatPerformanceTracker", &[me], &[])?;
        let (k3, _) = stats(&mut c, "StatPerformanceTracker", &[me], &[("pos", 0)])?;
        let vals = v1.first().map(|(_, v)| v.clone()).unwrap_or_default();
        report.check("stats: getStatsByGroup: centre, then left wing, then the asked position; counted stats 0, the rest 67",
            k1 == "pos=4" && k2 == "pos=3" && k3 == "pos=0" && v1.first().map(|x| x.0) == Some(me) && vals.len() == 70 && vals[0] == "0" && vals[1] == "67",
            format!("{k1} {k2} {k3}, {} values", vals.len()));
        let (k, v) = stats(&mut c, "ClubMemberStats", &[me], &[("club", 77)])?;
        report.check("stats: ClubMemberStats by club: key club=77", k == "club=77" && v.len() == 1, k);
        let (k, v) = stats(&mut c, "GlobalStats", &[0], &[])?;
        report.check("stats: GlobalStats for entity 0: no scope, 3 values", k == "No_Scope_Defined" && v.first().is_some_and(|x| x.1.len() == 3), format!("{k} {v:?}"));
        let (k, v) = stats(&mut c, "NoSuchGroup", &[me], &[])?;
        report.check("stats: an unknown group: every value 67", k == "No_Scope_Defined" && v.first().is_some_and(|x| x.1.len() == 70 && x.1.iter().all(|s| s == "67")), k);
        let r = c.call("StatsComponent.getStatsByGroupAsync", &Struct::new().with("NAME", "GlobalStats").with("EID", client::ints(&[0]))).map_err(e)?;
        let n = c.wait_note("StatsComponent.GetStatsAsyncNotification", 10 * S, |n| n.str("GRNM") == Some("GlobalStats"));
        report.check("stats: getStatsByGroupAsync: the same notification", r.error == 0 && n.is_some(), error_name(r.error));

        // The leaderboard tree, then the default board of that folder.
        let t = main_tree(&mut c)?;
        report.check("stats: leaderboard tree: main, Ranked Versus by period", t.len() == 8 && t[0].0 == "main" && leaf(&t, &[0, 0, 0]) == "RinkSide_Elo"
            && leaf(&t, &[0, 1, 0]) == "RinkSide_Elo_month" && leaf(&t, &[0, 2, 0]) == "RinkSide_Elo_week" && leaf(&t, &[0, 3, 0]).is_empty(), format!("{t:?}"));
        let t = club_tree(&mut c)?;
        let at = |path: &[usize]| leaf(&t, path);
        report.check("stats: leaderboard tree Club: the club screens find their boards by place", t.len() == 50 && at(&[0, 0, 0]) == "ClubRankSeasonalLB"
            && at(&[0, 1, 0]) == "ClubRankLB" && at(&[0, 2, 0]) == "ClubRank_region_canada_west" && at(&[0, 2, 14]) == "ClubRank_region_australia"
            && at(&[1, 0, 0]) == "ClubPlayerPointsLB" && at(&[1, 0, 3]) == "ClubPlayerWinsLB" && at(&[1, 1, 0]) == "ClubPlayerPointsLB_month" && at(&[1, 2, 3]) == "ClubPlayerWinsLB_week" && at(&[1, 3, 0]) == "ClubGoalieWinsLB"
            && at(&[1, 3, 2]) == "ClubGoalieShutoutsLB" && at(&[1, 5, 1]) == "ClubGoalieSavesLB_week" && at(&[1, 3, 3]).is_empty() && at(&[1, 6, 0]).is_empty() && at(&[0, 2, 15]).is_empty(), format!("{t:?}"));
        let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", "ClubRankLB"))?;
        report.check("stats: getLeaderboardGroup ClubRankLB: clubs by points, 7 columns", otype(&g, "ETYP") == (11, 1) && g.str("SNAM") == Some("points")
            && g.list("LIST").map(<[Value]>::len) == Some(7), format!("{:?} {:?}", otype(&g, "ETYP"), g.str("SNAM")));
        let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", "ClubInviteLB"))?;
        report.check("stats: getLeaderboardGroup of a club screen's player board", g.str("NAME") == Some("Players") && g.str("BNAM") == Some("ClubInviteLB")
            && g.list("LIST").map(<[Value]>::len) == Some(7), format!("{:?}", g.str("NAME")));
        let t = tree(&mut c, "HUTSeasonalPlay")?;
        let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("LBID", -1))?;
        report.check("stats: after the HUT folder the default board is HUT's", t.len() == 2 && g.str("BNAM") == Some("HUTSeasonRankLB")
            && g.list("LIST").map(<[Value]>::len) == Some(8), format!("{:?}", g.str("BNAM")));
        let r = rows(&ok(&mut c, "StatsComponent.getFilteredLeaderboard", Struct::new().with("NAME", "ClubInviteLB").with("IDLS", client::ints(&[me])))?);
        report.check("stats: a player board row: the player's name and a new player's zeros",
            r.len() == 1 && r[0].0 == me && r[0].1 == "stats_me" && r[0].3 == "0" && r[0].4 == ["1", "stats_me", "0", "0", "0", "0", "0"], format!("{r:?}"));

        // The Elo board: the match server's accounts in its order.
        fake.state.lock().unwrap().players = vec![
            json!({"username": "elo_top", "rating": 1650, "games": 10, "wins": 7, "losses": 3, "draws": 0, "rank": "Gold", "status": "In RinkSide"}),
            json!({"username": "stats_me", "rating": 1500, "games": 4, "wins": 2, "losses": 2, "draws": 0}),
            json!({"username": "Elo_Off", "rating": 1400, "games": 1, "wins": 0, "losses": 1, "draws": 0, "rank": "Bronze", "status": null}),
        ];
        tree(&mut c, "")?;
        let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("LBID", -1))?;
        report.check("stats: the Elo board's group: RinkSide_Elo, every account, 8 columns", g.str("BNAM") == Some("RinkSide_Elo") && g.str("SNAM") == Some("rating")
            && g.int("LBSZ") == Some(3) && g.list("LIST").map(<[Value]>::len) == Some(8), format!("{:?} {:?}", g.str("BNAM"), g.int("LBSZ")));
        let b = board(&mut c, "RinkSide_Elo")?;
        let want = vec![
            (fnv_id("elo_top"), "elo_top".to_string(), 1, "1650".to_string(), ["1", "elo_top", "In RinkSide", "Gold", "1650", "7", "3", "10"].map(String::from).to_vec()),
            (me, "stats_me".into(), 2, "1500".into(), ["2", "stats_me", "In menus", "Unranked", "1500", "2", "2", "4"].map(String::from).to_vec()),
            (fnv_id("Elo_Off"), "Elo_Off".into(), 3, "1400".into(), ["3", "Elo_Off", "Offline", "Bronze", "1400", "0", "1", "1"].map(String::from).to_vec()),
        ];
        report.check("stats: the Elo board: ranks, the signed-in player's id and status, a stable id from the name for the others", b == want, format!("{b:?}"));
        let r = rows(&ok(&mut c, "StatsComponent.getCenteredLeaderboard", Struct::new().with("NAME", "RinkSide_Elo").with("CENT", me).with("COUN", 1))?);
        report.check("stats: getCenteredLeaderboard on the player", r.len() == 1 && r[0].0 == me && r[0].2 == 2, format!("{r:?}"));
        let r = rows(&ok(&mut c, "StatsComponent.getLeaderboard", Struct::new().with("NAME", "RinkSide_Elo").with("STRT", 3).with("COUN", 5))?);
        report.check("stats: getLeaderboard from rank 3", r.len() == 1 && r[0].2 == 3, format!("{r:?}"));
        let r = rows(&ok(&mut c, "StatsComponent.getFilteredLeaderboard", Struct::new().with("NAME", "RinkSide_Elo")
            .with("IDLS", client::ints(&[fnv_id("Elo_Off"), 12345])))?);
        report.check("stats: getFilteredLeaderboard: the listed ids only, ranked in the board", r.len() == 1 && r[0].1 == "Elo_Off" && r[0].2 == 3, format!("{r:?}"));
        Ok(())
    });
}

fn sign_one(core: SocketAddr, name: &str, xuid: u64) -> Result<Client, String> {
    sign(core, (name, xuid)).map(|(c, _)| c)
}

fn club(c: &mut Client, name: &str, abbr: &str) -> Result<i128, String> {
    let settings = Struct::new().with("CLDS", "harness").with("CLRG", 1u32).with("HSPW", false).with("JONA", 2).with("LANG", "en")
        .with("NUQN", abbr).with("PTNA", 2).with("PSWD", "").with("TMID", 5u32);
    ok(c, "ClubsComponent.createClub", Struct::new().with("CNAM", name).with("CSET", settings))?.int("CLID").ok_or("createClub: no CLID".into())
}

/// An EASHL game (ClubRules set) of `mode`, the second player joined, started when `play`.
fn eashl_game(host: &mut Client, guest: &mut Client, mode: &str, play: bool) -> Result<i128, String> {
    eashl_game_of(host, guest, mode, play, "0")
}

/// ... `practice`: the club whose practice it is, "0" for a match.
fn eashl_game_of(host: &mut Client, guest: &mut Client, mode: &str, play: bool, practice: &str) -> Result<i128, String> {
    // client::create_game's request with ClubRules among the attributes (`with` adds, it does not replace).
    let mut req = Struct::new();
    for (t, v) in client::create_game(mode, 12).fields {
        req.fields.push((t, if t == blaze_proto::tdf::tag("ATTR") {
            client::str_map(&[("ClubIDPractice", practice), ("ClubRules", "1"), ("OSDK_gameMode", mode), ("OSDK_rosterVersion", "harness")])
        } else { v }));
    }
    let gid = ok(host, "GameManager.createGame", req)?.int("GID").unwrap_or(-1);
    ok(guest, "GameManager.joinGame", Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8).with("ATTR", client::str_map(&[])))?;
    if play {
        ok(host, "GameManager.advanceGameState", Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME))?;
    }
    Ok(gid)
}

fn leave(c: &mut Client, gid: i128) -> Result<(), String> {
    let id = c.id;
    ok(c, "GameManager.removePlayer", Struct::new().with("GID", gid).with("PID", id).with("REAS", REMOVED_PLAYER_LEFT)).map(drop)
}

/// A report of game `gid` (`gtyp`) with these lines, a club report when `clubs` is given, and
/// overtime.
fn submit(c: &mut Client, gid: i128, gtyp: &str, lines: Vec<(u64, Struct)>, clubs: Option<Vec<(u64, Struct)>>, overtime: bool) -> Result<(), String> {
    let mut rep = Struct::new().with("GAMR", Struct::new().with("GTIM", 3600).with("TYPE", "harness").with("OVRT", overtime as i32))
        .with("PLYR", int_map(lines));
    if let Some(cl) = clubs {
        rep = rep.with("TAMR", var(CLUB_REPORT, "TAMR", Struct::new().with("CBID", int_map(cl))));
    }
    ok(c, "GameReportingComponent.submitGameReport", Struct::new().with("FNSH", 1u8).with("RPRT", Struct::new()
        .with("GAME", var(REPORT, "GAME", rep)).with("GRID", Value::Int(gid)).with("GTYP", gtyp))).map(drop)
}

/// A pro's line: name, team, score, and the stats (position, win, goals, assists, +/-, overall)
/// as a club game's (`club`) or a Drop-In's player report.
#[allow(clippy::too_many_arguments)]
fn pro(name: &str, team: i32, score: i32, wins: i32, losses: i32, (post, swin, sgls, sass, splu, sovr): (i32, i32, i32, i32, i32, i32), club: bool) -> Struct {
    let st = Struct::new().with("POST", post).with("SWIN", swin).with("SGLS", sgls).with("SASS", sass).with("SPLU", splu).with("SOVR", sovr);
    let cprt = if club { var(CLUB_PLAYER, "CPRT", Struct::new().with("CCPR", var(CLUB_PLAYER_STATS, "CCPR", st))) } else { var(OTP_PLAYER, "CPRT", st) };
    Struct::new().with("GTAG", name).with("TEAM", team).with("HOME", team == 0).with("SCOR", score).with("WINS", wins).with("LOSS", losses).with("CPRT", cprt)
}

fn club_line(id: i128, home: bool, score: i32) -> Struct {
    Struct::new().with("CCID", Value::Int(id)).with("CHOM", home as i64).with("CSCR", score as i64)
}

/// A club game played and agreed on by both: `ca` (home) scores `gf`, `cb` `ga`.
fn club_game(home: &mut Client, away: &mut Client, (ca, cb): (i128, i128), gf: i32, ga: i32, overtime: bool) -> Result<(), String> {
    let (h, a) = (home.id as u64, away.id as u64);
    let gid = eashl_game(home, away, "5", true)?;
    for c in [&mut *home, &mut *away] {
        submit(c, gid, "gameType5", vec![(h, pro("ea_home", 0, gf, 0, 0, (4, 1, 0, 0, 0, 0), true)), (a, pro("ea_away", 1, ga, 0, 0, (1, 0, 0, 0, 0, 0), true))],
            Some(vec![(ca as u64, club_line(ca, true, gf)), (cb as u64, club_line(cb, false, ga))]), overtime)?;
    }
    leave(away, gid)?;
    leave(home, gid)
}

/// EASHL's Online Seasons, after one overtime win of `ca` over `cb`: what could fail is a game not
/// counted (or twice, or on the all-time record only), a season that does not end on its tenth
/// game, a wrong division after it, the career lost, the boards or division sizes mixing EASHL
/// with HUT, a hub's default board being another folder's, and a rank card without its rank.
fn club_seasons(report: &Report, home: &mut Client, away: &mut Client, pg: &Pg, (ca, cb): (i128, i128)) -> Result<(), String> {
    let ints = |s: &Struct, tags: &[&str]| tags.iter().map(|t| s.int(t).unwrap_or(-99)).collect::<Vec<i128>>();
    let now = |c: &mut Client, id: i128| ok(c, "SportsSeasonsComponent.getCurrentSeasonInfo", Struct::new().with("MID", Value::Int(id)).with("SEAS", 2));
    let career = |c: &mut Client, id: i128| ok(c, "SportsSeasonsComponent.getOverallSeasonInfo", Struct::new().with("MID", Value::Int(id)).with("SEAS", 2));
    let (ha, hb) = (now(home, ca)?, now(home, cb)?);
    // season, division id (11 - division), W, L, OTL, GP, points, goals for and against, projected
    let tags = ["SEA", "CDIV", "WIN", "LOSS", "OTL", "GP", "SPTS", "GL", "GA", "PPTS"];
    report.check("EASHL season: the club game counts for both clubs, in division 10", ints(&ha, &tags) == [1, 1, 1, 0, 0, 1, 2, 3, 2, 20]
        && ints(&hb, &tags) == [1, 1, 0, 0, 1, 1, 1, 2, 3, 10], format!("{:?} {:?}", ints(&ha, &tags), ints(&hb, &tags)));

    let cfg = ok(home, "SportsSeasonsComponent.getSeasonConfig", Struct::new().with("SEAS", 2))?;
    report.check("EASHL season: the config is EASHL's: season id 2, ten games, ten divisions, no coins", cfg.int("SID") == Some(2) && cfg.int("MGMS") == Some(10)
        && cfg.list("DIVL").is_some_and(|l| l.len() == 10 && l.iter().all(|d| matches!(d, Value::Struct(d) if d.int("RWTT").unwrap_or(0) == 0)))
        // The World Table's bars: a cup every division is in.
        && cfg.list("CUPL").is_some_and(|c| c.len() == 1 && matches!(&c[0], Value::Struct(c) if c.int("ID") == Some(1)))
        && cfg.list("DIVL").is_some_and(|l| l.iter().all(|d| matches!(d, Value::Struct(d) if d.int("CID") == Some(1)))),
        format!("{:?} {:?}", cfg.int("SID"), cfg.int("MGMS")));

    // Games from before seasons counted: on the all-time record, not in the season.
    pg.sql(&format!("UPDATE clubs SET wins = wins + 20, losses = losses + 5 WHERE club_id = {ca}")).map_err(e)?;
    let o = career(home, ca)?;
    report.check("EASHL season: older games stay in the overall record only", ints(&o, &["WIN", "LOSS", "OTL", "BDIV", "STA"]) == [21, 5, 0, -1, 0]
        && now(home, ca)?.int("GP") == Some(1), format!("{:?}", ints(&o, &["WIN", "LOSS", "OTL", "BDIV", "STA"])));

    // Nine more: ca wins them all but two (8-2, 16 points: the title and promotion); cb takes 2 wins, 7 losses and the overtime loss.
    for i in 0..9 {
        let (gf, ga) = if i < 2 { (0, 1) } else { (2, 1) };
        club_game(home, away, (ca, cb), gf, ga, false)?;
    }
    let (ha, oa) = (now(home, ca)?, career(home, ca)?);
    let after = ["CDIV", "PDIV", "BDIV", "BPTS", "PRO", "REL", "HOL", "TITW", "STA", "WIN", "LOSS", "OTL"];
    report.check("EASHL season: the tenth game ends it: title, promotion to division 9, season 2 from 0-0-0", ints(&ha, &["SEA", "CDIV", "GP", "PWIN", "PLOS"]) == [2, 2, 0, 8, 2]
        && ints(&oa, &after) == [2, 1, 1, 16, 1, 0, 0, 1, 2, 28, 7, 0], format!("{:?} {:?}", ints(&ha, &["SEA", "CDIV", "GP", "PWIN", "PLOS"]), ints(&oa, &after)));
    let ob = career(home, cb)?;
    report.check("EASHL season: 5 points in division 10: held there (nothing below it)", ints(&ob, &after) == [1, 1, 1, 5, 0, 0, 1, 0, 8, 2, 7, 1],
        format!("{:?}", ints(&ob, &after)));

    // One game from the end in division 9 with 5 points: a loss relegates.
    let stored = pg.sql(&format!("SELECT season FROM clubs WHERE club_id = {ca}")).map_err(e)?;
    pg.sql(&format!("UPDATE clubs SET wins = wins + 2, losses = losses + 6, otl = otl + 1, \
        season = (season::jsonb || '{{\"Wins\": 2, \"Losses\": 6, \"OvertimeLosses\": 1}}')::text WHERE club_id = {ca}")).map_err(e)?;
    club_game(home, away, (ca, cb), 0, 3, false)?;
    let oa = career(home, ca)?;
    report.check("EASHL season: too few points in division 9: relegated, the best finish kept at division 9", ints(&oa, &after) == [1, 2, 2, 5, 1, 1, 0, 1, 6, 30, 14, 1],
        format!("{:?} (was {stored})", ints(&oa, &after)));
    pg.sql(&format!("UPDATE clubs SET season = '{}' WHERE club_id = {ca}", stored.trim())).map_err(e)?;

    // The boards: ca in division 9 first; the hub's own folder; a region.
    let row = |b: &[(i128, String, i128, String, Vec<String>)], id: i128| b.iter().find(|r| r.0 == id).map(|r| r.4.clone()).unwrap_or_default();
    let b = board(home, "ClubRankSeasonalLB")?;
    report.check("EASHL boards: the season board by division, then points", b.first().is_some_and(|r| r.0 == ca)
        // then the summary card's: OTL, season, leagues, cups, titles, up, down, best division, the badge's
        && row(&b, ca) == ["1", "EASHL Home", "30-14-1", "Division 9", "0", "0", "0", "0", "0", "2", "0", "0", "0", "1", "1", "0", "10", "2"]
        && row(&b, cb)[3..] == ["Division 10", "2", "1", "0", "1", "0", "2", "0", "0", "0", "0", "0", "0", "10", "1"],
        format!("{:?} {:?}", row(&b, ca), row(&b, cb)));
    for (folder, want, cols) in [("ClubsSeasonalPlay", "ClubRankSeasonalLB", 18), ("Club", "ClubRankLB", 7)] {
        let t = tree(home, folder)?;
        let g = ok(home, "StatsComponent.getLeaderboardGroup", Struct::new().with("LBID", -1))?;
        report.check(&format!("EASHL boards: after the {folder} folder the default board is {want}"), t.first().is_some_and(|n| n.1 == folder)
            && g.str("BNAM") == Some(want) && otype(&g, "ETYP") == (11, 1) && g.list("LIST").map(<[Value]>::len) == Some(cols), format!("{t:?} {:?}", g.str("BNAM")));
    }
    // A club's ranking record is read from the columns named wins, losses and ties.
    for name in ["ClubRankLB", "ClubRankSeasonalLB"] {
        let g = ok(home, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", name))?;
        let names = columns(&g);
        report.check(&format!("EASHL boards: {name} has the club card's columns wins, losses, ties"), ["wins", "losses", "ties"].iter().all(|n| names.iter().any(|c| c == n)), format!("{names:?}"));
    }
    // The club card's Monthly Rank: division as sent, rank this season and all-time; no other id has one.
    let mine = |c: &mut Client, id: i128| c.call("OSDKSeasonalPlayComponent.4", &Struct::new().with("MID", Value::Int(id)).with("MTYP", 2).with("SID", 2u32)).map_err(e);
    let (r, none) = (mine(home, cb)?, mine(home, 999_999)?);
    let b = board(home, "ClubRankLB")?;
    report.check("EASHL season: a club's own season details: division 10, its ranks on both boards; an error for no club", r.error == 0 && none.error != 0
        && ints(&r.body, &["DIV", "DRNK", "ORNK", "SID"]) == [1, row(&board(home, "ClubRankSeasonalLB")?, cb)[0].parse().unwrap_or(-1), row(&b, cb)[0].parse().unwrap_or(-1), 2],
        format!("{:?} {}", ints(&r.body, &["DIV", "DRNK", "ORNK", "SID"]), error_name(none.error)));

    // Player Stats: what could fail is a board that disagrees with the career row, cells in another
    // order than the columns, a goalies' board with skaters on it, and the leader's row in place of
    // the asking player's when they are not on it.
    let g = ok(home, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", "ClubPlayerPointsLB"))?;
    let me = home.id as i128;
    let b = board(home, "ClubPlayerPointsLB")?;
    let career = rows(&ok(home, "StatsComponent.getFilteredLeaderboard", Struct::new().with("NAME", "ClubInviteLB").with("IDLS", client::ints(&[me])))?);
    let r = row(&b, me);
    report.check("EASHL Player Stats: a pro's row is their career's, with the card's cells for its columns", otype(&g, "ETYP") == (0x7802, 1)
        && r.len() == columns(&g).len() && r.len() == 15 && career.len() == 1 && r[2..7] == career[0].4[2..7] && r[8] == "EASHL Home" && r[9] == "ea_home"
        && r[10].contains("   LVL "), format!("{r:?} career {career:?}"));
    report.check("EASHL Player Stats: by points", b.windows(2).all(|w| w[0].3.parse::<i64>().unwrap_or(-1) >= w[1].3.parse::<i64>().unwrap_or(-1)) && b.len() >= 2, format!("{b:?}"));
    let goalies = board(home, "ClubGoalieSavesLB")?;
    let own = rows(&ok(home, "StatsComponent.getCenteredLeaderboard", Struct::new().with("NAME", "ClubGoalieSavesLB").with("CENT", me).with("COUN", 1))?);
    report.check("EASHL Player Stats: a pro never in net is not on the goalies' board; their own row is zeros, last", goalies.iter().all(|r| r.0 != me)
        && own.len() == 1 && own[0].0 == me && own[0].2 == goalies.len() as i128 + 1 && own[0].4[1..9] == ["ea_home", "0", "0", "0", "0", ".000", "0.00", "0"], format!("{own:?}, {} goalies", goalies.len()));

    let (west, prairies) = (board(home, "ClubRank_region_canada_west")?, board(home, "ClubRank_region_canada_prairies")?);
    report.check("EASHL boards: a region's board holds its clubs only", west.iter().any(|r| r.0 == ca) && west.iter().any(|r| r.0 == cb) && prairies.is_empty(),
        format!("{} west, {} prairies", west.len(), prairies.len()));
    let own = |c: &mut Client, id: i128| ok(c, "StatsComponent.getCenteredLeaderboard", Struct::new().with("NAME", "ClubRank_region_canada_west").with("CENT", Value::Int(id)).with("COUN", 1)).map(|b| rows(&b));
    let (r, none) = (own(home, cb)?, own(home, 999_999)?);
    report.check("EASHL boards: a club's own row on its region's board; none on another's", r.len() == 1 && r[0].0 == cb && none.is_empty(), format!("{r:?} {none:?}"));
    let sizes = ok(home, "SportsSeasonsComponent.getDivisionSizes", Struct::new().with("SID", 2))?;
    let clubs: i64 = pg.sql("SELECT count(*) FROM clubs").map_err(e)?.trim().parse().unwrap_or(-1);
    let dmap: Vec<(i128, i128)> = sizes.map("DMAP").map(|m| m.iter().filter_map(|(k, v)| Some((k.as_int()?, v.as_int()?))).collect()).unwrap_or_default();
    report.check("EASHL season: the division sizes count the EASHL clubs", dmap.contains(&(2, 1)) && dmap.contains(&(1, clubs as i128 - 1)), format!("{dmap:?}, {clubs} clubs"));

    Ok(())
}

/// With the database (GameReportTrust Log): the EASHL report path and the stats it feeds.
pub fn db(report: &Report, core: SocketAddr, fake: &FakeMatch, pg: &Pg) {
    report.section("db: EASHL", || {
        let mut home = sign_one(core, "ea_home", 5101)?;
        let mut away = sign_one(core, "ea_away", 5102)?;
        let (h, a) = (home.id, away.id);
        let ca = club(&mut home, "EASHL Home", "EAH")?;
        let cb = club(&mut away, "EASHL Away", "EAA")?;
        let record = |id: i128| pg.sql(&format!("SELECT wins || '-' || losses || '-' || otl || '|' || last_result || '|' || last_oppo || '|' || last_oppo_name FROM clubs WHERE club_id = {id}"))
            .unwrap_or_else(|e| e);

        // A club game: each club's score in the club report, the pros' stats in club player reports.
        let gid = eashl_game(&mut home, &mut away, "5", true)?;
        let lines = || vec![(h as u64, pro("ea_home", 0, 3, 0, 0, (4, 1, 2, 1, 1, 80), true)), (a as u64, pro("ea_away", 1, 2, 0, 0, (1, 0, 1, 0, -1, 60), true))];
        let clubs = || Some(vec![(ca as u64, club_line(ca, true, 3)), (cb as u64, club_line(cb, false, 2))]);
        submit(&mut home, gid, "gameType5", lines(), clubs(), true)?;
        let noted = pg.sql(&format!("SELECT count(*) FROM eashl_games WHERE game_id = {gid}")).map_err(e)?;
        report.check("EASHL: the game is noted in eashl_games", noted == "1", noted);
        let one = record(ca);
        report.check("EASHL: one club's report alone records nothing (Log)", one.starts_with("0-0-0|"), one);
        submit(&mut away, gid, "gameType5", lines(), clubs(), true)?;
        let (ra, rb) = (record(ca), record(cb));
        report.check("EASHL: both clubs agree: the winner's record and last game", ra == format!("1-0-0|W|{cb}|EASHL Away"), ra);
        report.check("EASHL: the loser in overtime: an overtime loss", rb == format!("0-0-1|OTL|{ca}|EASHL Home"), rb);
        let post = fake.wait("/api/server/club-game", 15 * S, |c| c.body["home"]["id"] == ca as i64);
        report.check("EASHL: the club game posted to the match server, keyed by its match id", post.as_ref().is_some_and(|c|
            c.body["home"] == json!({"id": ca as i64, "name": "EASHL Home", "score": 3}) && c.body["away"] == json!({"id": cb as i64, "name": "EASHL Away", "score": 2})
            && c.body["overtime"] == true && c.headers.get("x-server-key").is_some()
            && c.body["game_id"].as_str().is_some_and(|g| !g.is_empty() && c.headers.get("idempotency-key").map(String::as_str) == Some(g))),
            format!("{:?}", post.as_ref().map(|c| &c.body)));
        submit(&mut home, gid, "gameType5", lines(), clubs(), true)?;
        std::thread::sleep(2 * S);
        let again = record(ca);
        let posts = fake.calls("/api/server/club-game").len();
        report.check("EASHL: a third report counts nothing again", again.starts_with("1-0-0|") && posts == 1, format!("{again}, {posts} posts"));

        // The stats those reports feed.
        let (k, v) = stats(&mut home, "StatPerformanceTracker", &[h as i128, a as i128], &[("pos", 4)])?;
        let mine = v.iter().find(|x| x.0 == h as i128).map(|x| x.1.clone()).unwrap_or_default();
        let theirs = v.iter().find(|x| x.0 == a as i128).map(|x| x.1.clone()).unwrap_or_default();
        report.check("EASHL stats: a centre's game, win, goals, assists, +/- (club player report)", k == "pos=4" && mine.len() == 70
            && [&mine[0], &mine[5], &mine[6], &mine[7], &mine[8], &mine[12]] == ["1", "1", "0", "2", "1", "1"], format!("{:?}", mine.get(..13)));
        report.check("EASHL stats: a defenceman has no games at centre", theirs.first().map(String::as_str) == Some("0"), format!("{:?}", theirs.first()));
        let (_, v) = stats(&mut away, "StatPerformanceTracker", &[a as i128], &[("pos", 1)])?;
        let d = v.first().map(|x| x.1.clone()).unwrap_or_default();
        report.check("EASHL stats: at defence: a game, a loss, a goal, -1", d.len() == 70 && [&d[0], &d[5], &d[6], &d[7], &d[12]] == ["1", "0", "1", "1", "-1"],
            format!("{:?}", d.get(..13)));
        let (_, v) = stats(&mut home, "StatPerformanceTrackerRankedOTP", &[h as i128], &[("pos", 4)])?;
        report.check("EASHL stats: no ranked games", v.first().is_some_and(|x| x.1[0] == "0"), format!("{:?}", v.first().map(|x| &x.1[0])));
        let (_, v) = stats(&mut home, "StatClubRulesPlayer", &[h as i128], &[])?;
        report.check("EASHL stats: the skater rating over the last games", v.first().is_some_and(|x| x.1[2] == "80"), format!("{:?}", v.first().map(|x| &x.1[2])));
        let (k, v) = stats(&mut home, "ClubMemberStats", &[h as i128], &[("club", ca)])?;
        report.check("EASHL stats: the roster's career columns", k == format!("club={ca}") && v.first().is_some_and(|x| x.1[..4] == ["1", "2", "1", "1"]),
            format!("{:?}", v.first().map(|x| &x.1[..6])));
        let clubs_now = pg.sql("SELECT count(*) FROM clubs").map_err(e)?;
        let (_, v) = stats(&mut home, "GlobalStats", &[0], &[])?;
        report.check("EASHL stats: GlobalStats: the EASHL games played and the clubs", v.first().is_some_and(|x| x.1 == ["1", clubs_now.as_str(), "0"]),
            format!("{:?}, {clubs_now} clubs", v.first().map(|x| &x.1)));

        // The club boards from the records, and a player board's career line.
        let b = board(&mut home, "ClubRankLB")?;
        let ra = b.iter().find(|r| r.0 == ca);
        let rb = b.iter().find(|r| r.0 == cb);
        report.check("EASHL boards: ClubRankLB by points, with each club's record", b.first().is_some_and(|r| r.0 == ca)
            && ra.is_some_and(|r| r.3 == "2" && r.4 == ["1", "EASHL Home", "2", "1", "0", "0", "1"])
            && rb.is_some_and(|r| r.2 == 2 && r.4 == ["2", "EASHL Away", "1", "0", "0", "1", "1"]), format!("{ra:?} {rb:?}"));
        let g = ok(&mut home, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", "ClubRankSeasonalLB"))?;
        report.check("EASHL boards: the club board's size is every club", g.int("LBSZ").map(|n| n.to_string()) == Some(clubs_now.clone()), format!("{:?}", g.int("LBSZ")));
        let r = rows(&ok(&mut home, "StatsComponent.getFilteredLeaderboard", Struct::new().with("NAME", "ClubInviteLB").with("IDLS", client::ints(&[h as i128])))?);
        report.check("EASHL boards: a player board row: the career (GP G A PTS +/-)", r.first().is_some_and(|r| r.3 == "3" && r.4 == ["1", "ea_home", "1", "2", "1", "3", "1"]),
            format!("{r:?}"));
        leave(&mut away, gid)?;
        leave(&mut home, gid)?;

        // A Drop-In between two clubs' players: no club report, so no club's record moves.
        let gid = eashl_game(&mut home, &mut away, "3", true)?;
        let lines = || vec![(h as u64, pro("ea_home", 0, 4, 1, 0, (4, 1, 1, 0, 1, 70), false)), (a as u64, pro("ea_away", 1, 1, 0, 1, (1, 0, 0, 0, -1, 50), false))];
        submit(&mut home, gid, "gameType3", lines(), None, false)?;
        submit(&mut away, gid, "gameType3", lines(), None, false)?;
        let (ra, rb) = (record(ca), record(cb));
        report.check("EASHL Drop-In: only a club game moves a club's record: both unchanged, no club-game post", ra.starts_with("1-0-0|W|") && rb.starts_with("0-0-1|OTL|")
            && fake.calls("/api/server/club-game").len() == 1, format!("{ra} / {rb}"));
        let (_, v) = stats(&mut home, "StatPerformanceTracker", &[h as i128], &[("pos", 4)])?;
        report.check("EASHL Drop-In: the OTP player report counts too", v.first().is_some_and(|x| x.1[0] == "2" && x.1[7] == "3"), format!("{:?}", v.first().map(|x| &x.1[..9])));
        // The game now and then reports a grade that is no number (0x80000000): averaged in, the EASHL hub
        // looks its letter up far outside the table and the game crashes (#538).
        for bad in ["2147483648", "-2147483648"] {
            pg.sql(&format!("UPDATE reports_otp SET sovr = {bad} WHERE game_id = {gid} AND user_id = {h}")).map_err(e)?;
            let (_, v) = stats(&mut home, "StatClubRulesPlayer", &[h as i128], &[])?;
            report.check(&format!("EASHL stats: a grade of {bad} is left out of the ratings"), v.first().is_some_and(|x| x.1[2] == "80" && x.1[20] == "80"),
                format!("{:?}", v.first().map(|x| (&x.1[2], &x.1[20]))));
        }
        pg.sql(&format!("UPDATE reports_otp SET sovr = 70 WHERE game_id = {gid} AND user_id = {h}")).map_err(e)?;
        leave(&mut away, gid)?;
        leave(&mut home, gid)?;

        // A club's practice: its report is answered, and counts nowhere.
        let gid = eashl_game_of(&mut home, &mut away, "3", true, &ca.to_string())?;
        for c in [&mut home, &mut away] {
            submit(c, gid, "gameType3", lines(), None, false)?;
        }
        let kept = pg.sql(&format!("SELECT (SELECT count(*) FROM eashl_games WHERE game_id = {gid}) + (SELECT count(*) FROM reports_otp WHERE game_id = {gid})")).map_err(e)?;
        report.check("EASHL practice: its report is answered but not stored or counted", kept == "0", format!("{kept} rows"));
        leave(&mut away, gid)?;
        leave(&mut home, gid)?;

        // A lobby that never started: noted, nothing recorded.
        let gid = eashl_game(&mut home, &mut away, "5", false)?;
        let lines = vec![(h as u64, pro("ea_home", 0, 1, 0, 0, (4, 1, 1, 0, 0, 0), true)), (a as u64, pro("ea_away", 1, 0, 0, 0, (1, 0, 0, 0, 0, 0), true))];
        for c in [&mut home, &mut away] {
            submit(c, gid, "gameType5", lines.clone(), Some(vec![(ca as u64, club_line(ca, true, 1)), (cb as u64, club_line(cb, false, 0))]), false)?;
        }
        let noted = pg.sql(&format!("SELECT count(*) FROM eashl_games WHERE game_id = {gid}")).map_err(e)?;
        let ra = record(ca);
        report.check("EASHL: a lobby never started is noted but records nothing", noted == "1" && ra.starts_with("1-0-0|"), format!("{noted}, {ra}"));
        leave(&mut away, gid)?;
        leave(&mut home, gid)?;

        // Ten more club games. Before the walkovers: C# has no table of those.
        club_seasons(report, &mut home, &mut away, pg, (ca, cb))?;

        // Matches every opponent left (state/walkover.rs): one as a centre, one as a goalie, one kept from before `post`,
        // and one on a game whose report counts already.
        let reported = pg.sql(&format!("SELECT min(game_id) FROM reports_otp WHERE user_id = {h} AND post IS NOT NULL")).map_err(e)?;
        let centre = |c: &mut Client| stats(c, "StatPerformanceTracker", &[h as i128], &[("pos", 4)])
            .map(|(_, v)| v.first().map(|x| [0, 5, 6].map(|i| x.1[i].parse::<i64>().unwrap_or(-1))).unwrap_or_default());
        let before = centre(&mut home)?;
        pg.sql(&format!("INSERT INTO eashl_games (game_id, created) VALUES (900001, 0), (900002, 0), (900003, 0); \
            INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, post) VALUES (900001, {h}, 50, 25, 4), (900002, {h}, 50, 25, 0), \
            (900003, {h}, 50, 25, NULL), ({reported}, {h}, 50, 25, 4)")).map_err(e)?;
        let after = centre(&mut home)?;
        report.check("EASHL walkover: a centre's game and win, no loss", after == [before[0] + 1, before[1] + 1, before[2]], format!("{before:?} {after:?}"));
        let (_, v) = stats(&mut home, "StatPerformanceTracker", &[h as i128], &[("pos", 0)])?;
        report.check("EASHL walkover: a goalie's game and win, no loss", v.first().is_some_and(|x| [&x.1[28], &x.1[33], &x.1[34]] == ["1", "1", "0"]),
            format!("{:?}", v.first().map(|x| &x.1[28..36])));
        let (_, v) = stats(&mut home, "StatPerformanceTrackerRankedOTP", &[h as i128], &[("pos", 4)])?;
        report.check("EASHL walkover: not a ranked game", v.first().is_some_and(|x| x.1[0] == "0" && x.1[5] == "0"), format!("{:?}", v.first().map(|x| &x.1[..9])));

        // Matches lost by being away from the controller (components/afk_kick.rs): one as a centre, one as a goalie, and one
        // whose walkover was recorded before, which is the loss alone.
        pg.sql(&format!("INSERT INTO eashl_games (game_id, created) VALUES (900004, 0), (900005, 0); \
            INSERT INTO afk_losses (game_id, user_id, post) VALUES (900004, {h}, 4), (900005, {h}, 0), (900001, {h}, 4)")).map_err(e)?;
        let away = centre(&mut home)?;
        report.check("EASHL away: a centre's game and loss, and no win in a match won by walkover before", away == [after[0] + 1, after[1] - 1, after[2] + 2],
            format!("{after:?} {away:?}"));
        let (_, v) = stats(&mut home, "StatPerformanceTracker", &[h as i128], &[("pos", 0)])?;
        report.check("EASHL away: a goalie's game and loss", v.first().is_some_and(|x| [&x.1[28], &x.1[33], &x.1[34]] == ["2", "1", "1"]),
            format!("{:?}", v.first().map(|x| &x.1[28..36])));
        Ok(())
    });
}

/// With HUT on (dbchecks::hut's server, its club named): the Online Seasons board.
pub fn hut_board(report: &Report, c: &mut Client, user: i128, team: &str) {
    report.section("HUT board", || {
        tree(c, "HUTSeasonalPlay")?;
        let g = ok(c, "StatsComponent.getLeaderboardGroup", Struct::new().with("LBID", -1))?;
        report.check("HUT board: the group counts every HUT club", g.str("BNAM") == Some("HUTSeasonRankLB") && g.int("LBSZ") == Some(1), format!("{:?}", g.int("LBSZ")));
        let b = board(c, "HUTSeasonRankLB")?;
        report.check("HUT board: the club by division, points and record", b == vec![(user, team.to_string(), 1, "0".to_string(),
            ["1", team, "0-0-0", "Division 10", "0", "0", "0", "0"].map(String::from).to_vec())], format!("{b:?}"));
        Ok(())
    });
}
