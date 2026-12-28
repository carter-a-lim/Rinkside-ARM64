//! EA SPORTS Hockey League's stat groups (C# `EashlStats.cs`): the groups the game asks for by
//! name (layouts from ZamboniDevelopment/Zamboni3's eashl-impl work), each 70 stats wide; a stat's
//! index is what the game reads, its name only labels it. Counted from the OTP reports of EASHL
//! games (reports_otp, a column per report field, and eashl_games).
//!
//! The game asks for a group once per position, in its own order and without saying which (key
//! scope "pos": 0 goalie, 1 defence, 3 left wing, 4 centre, 5 right wing, 9 every skater).
//!
//! SQL text: the column names are this file's fixed ones, each replaced by `0` when reports_otp
//! has no such column yet; the player id and the position are parameters. Every database connection
//! keeps each different text parsed and planned (db/mod.rs `Stmts`), so a group has one text for
//! every position, and that text reads the player's reports once (`count_sql`).

use std::collections::{BTreeSet, HashMap, HashSet};
use std::sync::{Mutex, OnceLock};

use blaze_proto::types::*;
use blaze_proto::tdf::ObjectType;

use crate::db::Db;
use crate::log::log_warn;
use crate::state::Server;

const WIDTH: usize = 70;
const ALL_SKATERS: i64 = 9;
/// Every position, the goalie's too (the lobby player card's line).
const ALL_POSITIONS: i64 = 10;
const USER: ObjectType = ObjectType { component: 0x7802, ty: 1 };
/// The most ids one stats request is answered for: a club's whole roster (50) and some. Each id is
/// a database query; the list is the client's.
pub const MAX_IDS: usize = 64;

#[derive(Clone, Copy)]
enum Kind {
    Games,
    Sum(&'static str),
    /// A counted game the pro did not win (the game reports wins, never losses).
    SkaterLoss,
    GoalieLoss,
    /// A skater's game not won that went to overtime or a shootout (games.ovrt / games.shoo).
    SkaterOvertimeLoss,
    /// The average over the last 10 games at this position. A grade outside 0..100 is left out: the
    /// game reports one that is no number as 0x80000000, and crashes on an average made from it (#538).
    Last10(&'static str, i64),
    /// The player level's XP (`level`), summed over the games since EashlLevelSince.
    Xp,
    /// One part of the latest such game's XP: "id" its game id, "game", "win", "grade", "stats".
    LastXp(&'static str),
}

#[derive(Clone, Copy)]
struct Stat(usize, &'static str, Kind);

struct Group {
    name: &'static str,
    pos_order: &'static [i64],
    stats: Vec<Stat>,
    width: usize,
    /// Asked for by club, not position (the club roster), counted over every skater position.
    unscoped: bool,
    /// Only the ranked (true) or unranked (false) games; None every game.
    ranked: Option<bool>,
    /// Every team game in reports_otp (Online Team Play with Club Rules on or off, Drop-In, club
    /// games) in place of only the EASHL ones (eashl_games, Club Rules on). The game type does not
    /// tell them apart: a Team Play game with Club Rules on reports gameType5, as a club game does.
    team_play: bool,
}

const POSITIONS: &[i64] = &[4, 3, 5, 1, 2, 0, 9];

fn tracker() -> Vec<Stat> {
    use Kind::*;
    vec![
        Stat(0, "SkaterGamesPlayed", Games), Stat(5, "SkaterWins", Sum("swin")), Stat(6, "SkaterLosses", SkaterLoss),
        Stat(7, "Goals", Sum("sgls")), Stat(8, "Assists", Sum("sass")), Stat(9, "GameWinningGoals", Sum("sgwg")),
        Stat(10, "PowerplayGoals", Sum("sppg")), Stat(11, "ShorthandedGoals", Sum("sshg")), Stat(12, "PlusMinus", Sum("splu")),
        Stat(13, "PenaltyMinutes", Sum("spim")), Stat(14, "Offsides", Sum("soff")), Stat(15, "Fights", Sum("sfgt")),
        Stat(16, "FightsWon", Sum("sftw")), Stat(17, "Faceoffs", Sum("sfot")), Stat(18, "FaceoffWins", Sum("sfow")),
        Stat(19, "Hits", Sum("shit")), Stat(20, "BlockedShots", Sum("sbs")), Stat(21, "Shots", Sum("ssht")),
        Stat(22, "DekeAttempts", Sum("sdkm")), Stat(23, "SuccessfulDekes", Sum("sdek")), Stat(24, "Turnovers", Sum("sgva")),
        Stat(25, "Takeaways", Sum("stak")), Stat(26, "GoodShots", Sum("sscc")), Stat(27, "GoalsScreeningGoalie", Sum("sscg")),
        Stat(28, "GoalieGamesPlayed", Games), Stat(33, "GoalieWins", Sum("gwin")), Stat(34, "GoalieLosses", GoalieLoss),
        Stat(35, "OvertimeLosses", Sum("got")), Stat(36, "ShotsAgainst", Sum("gsht")), Stat(37, "Saves", Sum("gsav")),
        Stat(38, "Shutouts", Sum("gso")), Stat(39, "ShutoutPeriods", Sum("gsop")), Stat(40, "GoalieMinutes", Sum("gmin")),
        Stat(41, "DesperationSaves", Sum("gdsv")), Stat(42, "BreakawayShots", Sum("gbsh")), Stat(43, "BreakawaySaves", Sum("gbsv")),
        Stat(44, "PenaltyShots", Sum("gpns")), Stat(45, "PenaltyShotSaves", Sum("gpsv")),
    ]
}

/// The club rules ratings: the average of the last 10 games' grades at that position.
fn ratings() -> Vec<Stat> {
    const NAMES: [[&str; 4]; 6] = [
        ["Rating_Skater_Overall", "Rating_Skater_Position", "Rating_Skater_TeamPlay", "Rating_Skater_Stats"],
        ["Rating_Goalie_Overall", "Rating_Goalie_Position", "Rating_Goalie_TeamPlay", "Rating_Goalie_Stats"],
        ["Rating_LW_Overall", "Rating_LW_Position", "Rating_LW_TeamPlay", "Rating_LW_Stats"],
        ["Rating_RW_Overall", "Rating_RW_Position", "Rating_RW_TeamPlay", "Rating_RW_Stats"],
        ["Rating_C_Overall", "Rating_C_Position", "Rating_C_TeamPlay", "Rating_C_Stats"],
        ["Rating_D_Overall", "Rating_D_Position", "Rating_D_TeamPlay", "Rating_D_Stats"],
    ];
    const SKATER: [&str; 4] = ["sovr", "spos", "stem", "ssta"];
    const GOALIE: [&str; 4] = ["govr", "gpos", "gtem", "gsta"];
    let at: [(usize, [&str; 4], i64); 6] = [(2, SKATER, ALL_SKATERS), (8, GOALIE, 0), (12, SKATER, 3), (16, SKATER, 5), (20, SKATER, 4), (24, SKATER, 1)];
    let mut stats = Vec::new();
    for (k, (index, cols, pos)) in at.into_iter().enumerate() {
        for i in 0..4 {
            stats.push(Stat(index + i, NAMES[k][i], Kind::Last10(cols[i], pos)));
        }
    }
    stats
}

/// The groups, in C#'s order (GetStatGroupList lists them so).
fn groups() -> &'static [Group] {
    static G: OnceLock<Vec<Group>> = OnceLock::new();
    G.get_or_init(|| {
        let g = |name, pos_order, stats, width, unscoped, ranked| Group { name, pos_order, stats, width, unscoped, ranked, team_play: false };
        use Kind::*;
        vec![
            // The Performance Tracker shows these two added together (its career): each game in one of them.
            g("StatPerformanceTracker", POSITIONS, tracker(), WIDTH, false, Some(false)),
            g("StatPerformanceTrackerRankedOTP", POSITIONS, tracker(), WIDTH, false, Some(true)),
            g("StatClubRulesPlayer", &[ALL_SKATERS], ratings(), WIDTH, false, None),
            // The club roster's columns: each member's skater career.
            g("ClubMemberStats", &[ALL_SKATERS], vec![Stat(0, "SkaterGamesPlayed", Games), Stat(1, "Goals", Sum("sgls")),
                Stat(2, "Assists", Sum("sass")), Stat(3, "PlusMinus", Sum("splu")), Stat(4, "PenaltyMinutes", Sum("spim")),
                Stat(5, "Hits", Sum("shit"))], 6, true, None),
            g("StatClubRulesPlayerPrev", &[ALL_SKATERS], ratings(), WIDTH, false, None),
            // The hub's "EASHL games played to date" and active clubs: asked for entity 0, no position.
            g("GlobalStats", &[], vec![Stat(0, "TotalClubGames", Games), Stat(1, "TotalActiveClubs", Games)], 3, false, None),
        ]
    })
}

fn group(name: &str) -> Option<&'static Group> {
    groups().iter().find(|g| g.name == name)
}

/// The roster's column headings (ClubMemberStats), laid out from the descriptions as a board's are.
const MEMBER_COLUMNS: [&str; 6] = ["GP", "G", "A", "+/-", "PIM", "HITS"];

pub fn key_scopes() -> KeyScopes {
    let item = |max: i64| KeyScopeItem { aggregate_key_value: 0, enable_aggregation: false, key_scope_values: Some(vec![(0, max)]) };
    // The club roster's member stats are kept per club (the game fills in the club id).
    KeyScopes { key_scopes_map: Some(vec![("club".into(), item(i32::MAX as i64)), ("pos".into(), item(10))]) }
}

/// A scope's value in a group: -2 the caller must give it (the roster gives its club id), -1 it may.
fn scopes(g: Option<&Group>) -> Vec<(String, i64)> {
    if g.is_some_and(|g| g.unscoped) { vec![("club".into(), -2)] } else { vec![("pos".into(), -1)] }
}

fn entity_type(g: Option<&Group>) -> ObjectType {
    if g.is_some_and(|g| g.pos_order.is_empty()) { ObjectType::default() } else { USER }
}

pub fn group_list() -> StatGroupList {
    StatGroupList { groups: Some(groups().iter().map(|g| StatGroupSummary {
        name: Some(g.name.into()), desc: Some(g.name.into()), metadata: Some(g.name.into()), key_scope_name_value_map: Some(scopes(Some(g))),
    }).collect()) }
}

pub fn group_response(name: &str) -> StatGroupResponse {
    let g = group(name);
    if g.is_none() {
        log_warn!("EashlStats", "EASHL: unknown stat group {name}");
    }
    let names: HashMap<usize, &str> = g.map(|g| g.stats.iter().map(|s| (s.0, s.1)).collect()).unwrap_or_default();
    let s = |v: &str| Some(v.to_string());
    let descs = (0..g.map_or(WIDTH, |g| g.width)).map(|i| {
        let stat = names.get(&i).map_or(format!("UNKNOWN_{i}"), |n| n.to_string());
        match MEMBER_COLUMNS.get(i).filter(|_| name == "ClubMemberStats") {
            Some(col) => StatDescSummary { category: s(name), default_value: s("0"), derived: false, format: s("%d"), kind: s("~num"),
                long_desc: s(col), metadata: s("center|62"), name: Some(stat), short_desc: s(col), r#type: 0 },
            None => StatDescSummary { category: s(name), default_value: s("0"), derived: false, format: s("%d"), kind: s(""),
                long_desc: Some(stat.clone()), metadata: Some(stat.clone()), name: Some(stat.clone()), short_desc: Some(stat), r#type: 1 },
        }
    }).collect();
    StatGroupResponse { name: s(name), desc: s(name), category_name: s(name), metadata: s(name), entity_type: entity_type(g),
        key_scope_name_value_map: Some(scopes(g)), stat_descs: Some(descs) }
}

/// The stats a group leaves undefined: 67, as the upstream work found the game wants them.
fn unset() -> Vec<i64> {
    vec![67; WIDTH]
}

/// The position each connection's next request of a group is for (C# `NextPos`).
fn next_pos() -> &'static Mutex<HashMap<u64, HashMap<&'static str, usize>>> {
    static N: OnceLock<Mutex<HashMap<u64, HashMap<&'static str, usize>>>> = OnceLock::new();
    N.get_or_init(Default::default)
}

/// The connection closed: its position counters go.
pub fn forget(conn: u64) {
    next_pos().lock().unwrap().remove(&conn);
}

fn position(conn: u64, g: &'static Group) -> i64 {
    let mut all = next_pos().lock().unwrap();
    let n = all.entry(conn).or_default().entry(g.name).or_default();
    let pos = g.pos_order[*n];
    *n = (*n + 1) % g.pos_order.len();
    pos
}

/// GetStatsByGroup's notification: each asked-for entity's values.
pub async fn values(srv: &Server, conn: u64, req: &GetStatsByGroupRequest) -> KeyScopedStatValues {
    let name = req.group_name.clone().unwrap_or_default();
    let g = group(&name);
    let scope = |k: &str| req.key_scope_name_value_map.iter().flatten().find(|(n, _)| n == k).map(|(_, v)| *v);
    let mut pos = -1;
    if let Some(g) = g.filter(|g| !g.pos_order.is_empty() && !g.unscoped) {
        pos = scope("pos").map(|p| p as i32 as i64).unwrap_or_else(|| position(conn, g));
    }
    let mut list = Vec::new();
    for &id in req.entity_ids.iter().flatten().take(MAX_IDS) {
        let mut v = unset();
        if let Some(g) = g {
            let got = if g.pos_order.is_empty() { global(srv, g).await } else { count(srv, id, if g.unscoped { ALL_SKATERS } else { pos }, g).await };
            match got {
                Ok(x) => v = x,
                Err(e) => log_warn!("EashlStats", "EASHL: stats {name} for {id}: {e}"),
            }
        }
        test_override(&name, &mut v);
        list.push(EntityStats { entity_id: id, entity_type: entity_type(g), period_offset: req.period_offset,
            stat_values: Some(v.iter().map(i64::to_string).collect()) });
    }
    let key = match scope("club") {
        Some(c) => format!("club={c}"),
        None if pos == -1 => "No_Scope_Defined".into(),
        None => format!("pos={pos}"),
    };
    KeyScopedStatValues { group_name: req.group_name.clone(), key_string: Some(key), last: true, view_id: req.view_id,
        stat_values: StatValues { entity_aggr_list: Some(vec![]), entity_stats_list: Some(list) } }
}

/// Test switch RINKSIDE_TEST_STATS="Group:index=value,index=value;Group2:...": those values for every player.
fn test_override(group: &str, values: &mut [i64]) {
    let Ok(spec) = std::env::var("RINKSIDE_TEST_STATS") else { return };
    for part in spec.split(';') {
        let Some((_, pairs)) = part.split_once(':').filter(|(g, _)| *g == group) else { continue };
        for pair in pairs.split(',') {
            let mut kv = pair.split('=');
            if let (Some(i), Some(v), None) = (kv.next(), kv.next(), kv.next()) {
                if let (Ok(i), Ok(v)) = (i.parse::<usize>(), v.parse::<i64>()) {
                    if i < values.len() {
                        values[i] = v;
                    }
                }
            }
        }
    }
}

/// GlobalStats: the EASHL games (each once) and the clubs.
async fn global(srv: &Server, g: &Group) -> Result<Vec<i64>, String> {
    let mut v = vec![0; g.width];
    let Some(db) = &srv.db else { return Ok(v) };
    if db.columns("reports_otp").await.map_err(|e| crate::db::describe(&e))?.contains("post") {
        let r = db.rows("SELECT COUNT(DISTINCT game_id) FROM reports_otp WHERE post IS NOT NULL AND game_id IN (SELECT game_id FROM eashl_games)", &[])
            .await.map_err(|e| crate::db::describe(&e))?;
        v[0] = r.first().map_or(0, |r| r.get(0));
    }
    v[1] = db.club_counts().await.map_err(|e| crate::db::describe(&e))?.0 as i64;
    Ok(v)
}

/// A skater's career line for the club screens' player boards: GP, G, A, PTS, +/-.
pub async fn career(srv: &Server, user: i64) -> Result<[i64; 5], String> {
    // StatPerformanceTracker over every game, ranked or not.
    let tracker = Group { name: "StatPerformanceTracker", pos_order: POSITIONS, stats: tracker(), width: WIDTH, unscoped: false, ranked: None, team_play: false };
    let v = count(srv, user, ALL_SKATERS, &tracker).await?;
    Ok([v[0], v[7], v[8], v[7] + v[8], v[12]])
}

/// The lobby player card's line (online/client/profile/otp_card.cpp; C# `EashlStats.TeamPlayLine`): the
/// player's team games (Online Team Play with Club Rules on or off, Drop-In, club games), every
/// finished one, at every position.
/// Not only the ranked ones: no Team Play game is ranked (only matchmade Online Versus is), so a
/// ranked filter left every card at 0-0-0. A skater's game not won is an overtime loss when it
/// went to overtime or a shootout; a goalie's is when the report says so (got).
pub struct OtpLine {
    pub games: i64,
    pub wins: i64,
    pub losses: i64,
    pub otl: i64,
    pub points: i64,
    pub goals: i64,
    pub assists: i64,
    /// The player level (`level`): one for skating and goaltending, from the XP of the team games
    /// since EashlLevelSince.
    pub xp: i64,
    pub level: PlayerLevel,
    /// The latest game that gave XP, its XP in parts (the post-match level card, online/client/profile/level_card.h).
    pub last: LastGameXp,
}

/// The latest game that gave XP: its id (0: none) and its XP for playing, winning, the grade, the stats.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct LastGameXp {
    pub game_id: i64,
    pub game: i64,
    pub win: i64,
    pub grade: i64,
    pub stats: i64,
}

pub async fn team_play_line(srv: &Server, user: i64) -> Result<OtpLine, String> {
    use Kind::*;
    let stats = vec![
        Stat(0, "GamesPlayed", Games), Stat(1, "SkaterWins", Sum("swin")), Stat(2, "GoalieWins", Sum("gwin")),
        Stat(3, "SkaterLosses", SkaterLoss), Stat(4, "SkaterOvertimeLosses", SkaterOvertimeLoss),
        Stat(5, "GoalieLosses", GoalieLoss), Stat(6, "GoalieOvertimeLosses", Sum("got")),
        Stat(7, "Goals", Sum("sgls")), Stat(8, "Assists", Sum("sass")), Stat(9, "LevelXp", Xp),
        Stat(10, "LastGame", LastXp("id")), Stat(11, "LastXpGame", LastXp("game")), Stat(12, "LastXpWin", LastXp("win")),
        Stat(13, "LastXpGrade", LastXp("grade")), Stat(14, "LastXpStats", LastXp("stats")),
    ];
    let g = Group { name: "OtpLine", pos_order: &[ALL_POSITIONS], stats, width: WIDTH, unscoped: false, ranked: None, team_play: true };
    let v = count(srv, user, ALL_POSITIONS, &g).await?;
    Ok(OtpLine { games: v[0], wins: v[1] + v[2], losses: v[3] - v[4] + v[5], otl: v[4] + v[6], points: v[7] + v[8], goals: v[7], assists: v[8], xp: v[9], level: level(v[9]),
        last: LastGameXp { game_id: v[10], game: v[11], win: v[12], grade: v[13], stats: v[14] } })
}

// ---- Player level (C# `EashlStats.Level`, same numbers; documentation/servers/blaze.md) ----
// Every finished team game since EashlLevelSince gives XP: 100 for the game, 50 for a win, the
// game's Club Rules overall grade (sovr / govr, 0..100) and up to 100 for what the player did (a
// skater: goal 15, assist 10, hit 2; a goalie: save 1, shutout 25). At most 350 a game. Level L to
// L+1 takes 400 + 20 (L - 1) XP.
pub const MAX_LEVEL: i32 = 100;

/// `into`: XP since this level began; `next`: XP this level takes (0 at MAX_LEVEL).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PlayerLevel {
    pub number: i32,
    pub into: i64,
    pub next: i64,
}

pub fn xp_for_level(level: i32) -> i64 {
    400 + 20 * (level as i64 - 1)
}

pub fn level(xp: i64) -> PlayerLevel {
    let mut xp = xp.max(0);
    let mut n = 1;
    while n < MAX_LEVEL && xp >= xp_for_level(n) {
        xp -= xp_for_level(n);
        n += 1;
    }
    if n == MAX_LEVEL { PlayerLevel { number: n, into: 0, next: 0 } } else { PlayerLevel { number: n, into: xp, next: xp_for_level(n) } }
}

/// EashlLevelSince as an SQL timestamp: "YYYY-MM-DD" or "YYYY-MM-DD HH:MM:SS" (a `T` too), UTC. Not
/// one of those: no game gives XP.
fn level_since(since: &str) -> String {
    let t = since.trim().replacen('T', " ", 1);
    let s = t.trim_end_matches('Z');
    let shape = |t: &str, pat: &str| t.len() == pat.len() && t.chars().zip(pat.chars()).all(|(c, p)| if p == '9' { c.is_ascii_digit() } else { c == p });
    if shape(s, "9999-99-99") {
        format!("{s} 00:00:00")
    } else if shape(s, "9999-99-99 99:99:99") {
        s.to_string()
    } else {
        log_warn!("EashlStats", "EashlLevelSince \"{since}\" is not a date: no game gives level XP");
        "9999-12-30 00:00:00".into()
    }
}

/// One report row's XP (the rules above), of count_sql's `mine`.
fn game_xp() -> String {
    format!("({} + {} + {} + {})", game_xp_part("game"), game_xp_part("win"), game_xp_part("grade"), game_xp_part("stats"))
}

/// One part of a report row's XP: "game" (100), "win" (50), "grade" (0..100), "stats" (0..100).
fn game_xp_part(part: &str) -> String {
    let n = |c: &str| format!("GREATEST(COALESCE({c}, 0), 0)");
    match part {
        "game" => "100".into(),
        "win" => format!("CASE WHEN (CASE WHEN post = 0 THEN {} ELSE {} END) > 0 THEN 50 ELSE 0 END", n("gwin"), n("swin")),
        "grade" => format!("LEAST(CASE WHEN post = 0 THEN {} ELSE {} END, 100)", n("govr"), n("sovr")),
        _ => format!("CASE WHEN post = 0 THEN LEAST({} + 25 * {}, 100) ELSE LEAST(15 * {} + 10 * {} + 2 * {}, 100) END",
            n("gsav"), n("gso"), n("sgls"), n("sass"), n("shit")),
    }
}

/// The report columns a stat reads.
fn stat_columns(kind: Kind) -> Vec<&'static str> {
    match kind {
        Kind::Games => vec![],
        Kind::Sum(c) | Kind::Last10(c, _) => vec![c],
        Kind::SkaterLoss | Kind::SkaterOvertimeLoss => vec!["swin"],
        Kind::GoalieLoss => vec!["gwin", "got"],
        Kind::Xp | Kind::LastXp(_) => vec!["swin", "gwin", "sovr", "govr", "gsav", "gso", "sgls", "sass", "shit"],
    }
}

/// `at_position` of the position asked for ($2).
const AT_ASKED: &str = "CASE $2::int WHEN 10 THEN TRUE WHEN 9 THEN post <> 0 ELSE $2::int IN (0, 1, 3, 4, 5) AND post = $2::int END";

fn at_position(pos: i64) -> String {
    match pos {
        ALL_POSITIONS => "TRUE".into(),
        ALL_SKATERS => "post <> 0".into(),
        0 | 1 | 3 | 4 | 5 => format!("post = {pos}"),
        _ => "FALSE".into(),
    }
}

async fn count(srv: &Server, user: i64, pos: i64, g: &Group) -> Result<Vec<i64>, String> {
    let mut v = unset();
    for s in &g.stats {
        v[s.0] = 0;
    }
    let Some(db) = &srv.db else { return Ok(v) };
    let d = |e: crate::db::Error| crate::db::describe(&e);
    let columns = db.columns("reports_otp").await.map_err(d)?;
    // No game has reported these yet: nothing to count.
    if !columns.contains("post") || !columns.contains("swin") {
        return Ok(v);
    }
    // Forfeits (forfeit_vote.rs): the table is made at the first one.
    let forfeits = !db.columns("forfeit_players").await.map_err(d)?.is_empty();
    let since = level_since(&srv.cfg.eashl_level_since);
    let sql = count_sql(&columns, &db_games_columns(db, g).await.map_err(d)?, g, forfeits, &since, None);
    let rows = db.rows(&sql, &[&user.to_string(), &pos.to_string()]).await.map_err(d)?;
    if let Some(r) = rows.first() {
        for (i, s) in g.stats.iter().enumerate() {
            v[s.0] = r.get(i);
        }
    }
    Ok(v)
}

/// A player on the club screens' Player Stats boards: every pro with an EASHL game as a skater or
/// as a goalie. Ratings are the last 10 games' averages (0: none).
#[derive(Clone, Debug, Default)]
pub struct BoardPlayer {
    pub id: i64,
    pub name: String,
    pub club: String,
    pub games: i64,
    pub wins: i64,
    pub losses: i64,
    pub otl: i64,
    pub goals: i64,
    pub assists: i64,
    pub plus_minus: i64,
    pub shots_against: i64,
    pub saves: i64,
    pub shutouts: i64,
    pub minutes: i64,
    /// Overall, position, team play, stats.
    pub ratings: [i64; 4],
    /// The player level's XP, every position's (team_play_line's).
    pub xp: i64,
}

/// The time a leaderboard counts: calendar weeks (from Monday) and months, in UTC.
#[derive(Clone, Copy, Debug, PartialEq)]
pub enum Period {
    All,
    Month,
    Week,
}

impl Period {
    pub const ALL: [Period; 3] = [Period::All, Period::Month, Period::Week];

    /// The start as SQL (created_at is UTC without a zone); None: everything counts.
    fn since(self) -> Option<&'static str> {
        match self {
            Period::All => None,
            Period::Month => Some("date_trunc('month', timezone('utc', now()))"),
            Period::Week => Some("date_trunc('week', timezone('utc', now()))"),
        }
    }
}

/// Everyone's line for the Player Stats boards in `period`, by the same query as one player's
/// (count_sql), so a board and a career never disagree. XP is always the total. The callers keep
/// it a while (stats.rs board_players).
pub async fn board_players(srv: &Server, goalies: bool, period: Period) -> Result<Vec<BoardPlayer>, String> {
    use Kind::*;
    let Some(db) = &srv.db else { return Ok(vec![]) };
    let d = |e: crate::db::Error| crate::db::describe(&e);
    let columns = db.columns("reports_otp").await.map_err(d)?;
    if !columns.contains("post") || !columns.contains("swin") {
        return Ok(vec![]);
    }
    let pos = if goalies { 0 } else { ALL_SKATERS };
    let kinds: [Kind; 16] = if goalies {
        [Games, Sum("gwin"), GoalieLoss, Sum("got"), Sum("sgls"), Sum("sass"), Sum("splu"), Sum("gsht"), Sum("gsav"), Sum("gso"), Sum("gmin"),
            Last10("govr", pos), Last10("gpos", pos), Last10("gtem", pos), Last10("gsta", pos), Games]
    } else {
        [Games, Sum("swin"), SkaterLoss, SkaterOvertimeLoss, Sum("sgls"), Sum("sass"), Sum("splu"), Games, Games, Games, Games,
            Last10("sovr", pos), Last10("spos", pos), Last10("stem", pos), Last10("ssta", pos), Games]
    };
    let stats = kinds.into_iter().enumerate().map(|(i, k)| Stat(i, "", k)).collect();
    let g = Group { name: "PlayerBoard", pos_order: &[], stats, width: WIDTH, unscoped: false, ranked: None, team_play: false };
    let xp = Group { name: "PlayerBoardXp", pos_order: &[], stats: vec![Stat(0, "", Xp)], width: WIDTH, unscoped: false, ranked: None, team_play: true };
    let forfeits = !db.columns("forfeit_players").await.map_err(d)?.is_empty();
    let games = db.columns("games").await.map_err(d)?;
    let since = level_since(&srv.cfg.eashl_level_since);
    let of = |g: &Group, pos: i64, from: Option<&str>| count_sql(&columns, &games, g, forfeits, &since, from).replace("$1::numeric", "u.user_id").replace("$2::int", &pos.to_string());
    let (one, xp) = (of(&g, pos, period.since()), of(&xp, ALL_POSITIONS, None));
    let at = at_position(pos);
    // A period's players: also those whose only games in it were walkovers or lost by being away.
    let who = match period.since() {
        None => format!("SELECT DISTINCT user_id FROM reports_otp WHERE {at} AND game_id IN (SELECT game_id FROM eashl_games)"),
        Some(from) => format!("SELECT user_id FROM reports_otp WHERE {at} AND created_at >= {from} AND game_id IN (SELECT game_id FROM eashl_games) \
            UNION SELECT user_id FROM eashl_walkovers WHERE {at} AND created_at >= {from} AND game_id IN (SELECT game_id FROM eashl_games) \
            UNION SELECT user_id FROM afk_losses WHERE {at} AND created_at >= {from} AND game_id IN (SELECT game_id FROM eashl_games)"),
    };
    let sql = format!("SELECT CAST(u.user_id AS BIGINT), COALESCE(k.name, m.name, u.user_id::text), COALESCE(c.name, ''), x.*, l.xp \
        FROM ({who}) u \
        LEFT JOIN known_users k ON k.blaze_id = u.user_id LEFT JOIN club_members m ON m.user_id = u.user_id LEFT JOIN clubs c ON c.club_id = m.club_id \
        CROSS JOIN LATERAL ({one}) AS x({}) CROSS JOIN LATERAL ({xp}) AS l(xp)", (0..16).map(|i| format!("s{i}")).collect::<Vec<_>>().join(", "));
    Ok(db.rows(&sql, &[]).await.map_err(d)?.iter().map(|r| {
        let v = |i: usize| r.get::<_, i64>(3 + i);
        let goalie = |i: usize| if goalies { v(i) } else { 0 };
        let otl = v(3);
        // A skater's losses count the overtime ones, a goalie's do not (team_play_line).
        let losses = if goalies { v(2) } else { v(2) - otl };
        BoardPlayer { id: r.get(0), name: r.get(1), club: r.get(2), games: v(0), wins: v(1), losses, otl, goals: v(4), assists: v(5),
            plus_minus: v(6), shots_against: goalie(7), saves: goalie(8), shutouts: goalie(9), minutes: goalie(10), ratings: [v(11), v(12), v(13), v(14)], xp: v(16) }
    }).filter(|p| p.games > 0).collect())
}

async fn db_games_columns(db: &Db, g: &Group) -> Result<HashSet<String>, crate::db::Error> {
    if g.ranked.is_some() || g.team_play { db.columns("games").await } else { Ok(HashSet::new()) }
}

/// The one query of a group's stats for one player ($1) at one position ($2). `mine` is the player's
/// games that count, at every position, with the columns the group reads; every stat is counted from
/// it. Never repeat its conditions in a stat: with 40 stats that took about 1.3 MB for each text
/// on each connection, and PostgreSQL ran out of memory (2026-12-23). `since`: when XP began;
/// `from` (Period::since): only games from then on count.
fn count_sql(columns: &HashSet<String>, games: &HashSet<String>, g: &Group, forfeits: bool, since: &str, from: Option<&str>) -> String {
    let col = |c: &str| if columns.contains(c) { c.to_string() } else { "0".into() };
    // A forfeited game (forfeit_vote.rs) ended early, so its reports say nothing true about who won:
    // a player in forfeit_players won or lost by the vote, a skater's win in swin, a goalie's in gwin,
    // and no overtime loss. Every other row reads its report.
    let forfeit_row = "(SELECT f.won FROM forfeit_players f WHERE f.game_id = reports_otp.game_id AND f.user_id = reports_otp.user_id)";
    let res = |c: &str| -> String {
        if !forfeits || !matches!(c, "swin" | "gwin" | "got") {
            return col(c);
        }
        let by_vote = match c {
            "swin" => format!("CASE WHEN {forfeit_row} AND post <> 0 THEN 1 ELSE 0 END"),
            "gwin" => format!("CASE WHEN {forfeit_row} AND post = 0 THEN 1 ELSE 0 END"),
            _ => "0".into(),
        };
        format!("(CASE WHEN {forfeit_row} IS NULL THEN COALESCE({}, 0) ELSE {by_vote} END)", col(c))
    };
    // An EASHL game's report counts for every pro in it, won or lost, once it has the pro's
    // position (post) and the game was played to the end: gendphase 0 on the rows of the players
    // who sent the report. A game that never reached its end (a crash or a desync wrecking the
    // lobby: only gendphase 1 or 3) counts for no one. Reports from before gendphase was stored:
    // someone in the game won.
    let mut result = if columns.contains("gendphase") { "gendphase = 0".to_string() }
        else { format!("COALESCE({}, 0) + COALESCE({}, 0) >= 1", col("swin"), col("gwin")) };
    // A forfeited game counts as played to the end.
    if forfeits {
        result = format!("({result} OR game_id IN (SELECT game_id FROM forfeit_players))");
    }
    // A pro who dropped out of a game that went on (quit or disc) has no result in it; in a forfeited
    // game the relay ends the match for everyone, so the vote's players keep theirs.
    let mut finished = format!("COALESCE({}, 0) = 0 AND COALESCE({}, 0) = 0", col("quit"), col("disc"));
    if forfeits {
        finished = format!("({finished} OR {forfeit_row} IS NOT NULL)");
    }
    let finished = format!(" AND {finished}");
    // A game is ranked by its report (games.rank).
    let ranked_games = if g.ranked.is_some() && !games.contains("rank") { "SELECT NULL::numeric WHERE FALSE" }
        else { "SELECT game_id FROM games WHERE COALESCE(rank, FALSE)" };
    let rank_filter = match g.ranked {
        Some(true) => format!(" AND game_id IN ({ranked_games})"),
        Some(false) => format!(" AND game_id NOT IN ({ranked_games})"),
        None => String::new(),
    };
    let eashl = if g.team_play { "" } else { "game_id IN (SELECT game_id FROM eashl_games) AND " };
    let played = format!("{eashl}post IS NOT NULL{finished} AND game_id IN \
        (SELECT game_id FROM reports_otp WHERE post IS NOT NULL AND {result}){rank_filter}");
    // A pro who came in during the match (a mid-match join) keeps a win but never takes a loss.
    let substitute = crate::state::midmatch_results::substitute_row();
    // Matches won because every opponent left (state/walkover.rs), but for one its reports count after all.
    // Each is a game and a win, a skater's or a goalie's.
    let walkover_wins = |only: &str| format!("(SELECT COUNT(*) FROM unreported WHERE {eashl}post IS NOT NULL{only} AND {AT_ASKED}{rank_filter})");
    // Matches lost by being away from the controller (afk_kick.rs), whatever was reported: a game and a loss each.
    let afk = |only: &str| format!("(SELECT COUNT(*) FROM away WHERE {eashl}post IS NOT NULL{only} AND {AT_ASKED}{rank_filter})");
    let select: Vec<String> = g.stats.iter().map(|s| {
        let x = match s.2 {
            Kind::Games => format!("COUNT(*) + {} + {}", walkover_wins(""), afk("")),
            Kind::Sum("swin") => format!("COALESCE(SUM(swin), 0) + {}", walkover_wins(" AND post <> 0")),
            Kind::Sum("gwin") => format!("COALESCE(SUM(gwin), 0) + {}", walkover_wins(" AND post = 0")),
            Kind::Sum(c) => format!("COALESCE(SUM({c}), 0)"),
            Kind::SkaterLoss => format!("COUNT(*) FILTER (WHERE post <> 0 AND COALESCE(swin, 0) = 0 AND NOT substitute) + {}", afk(" AND post <> 0")),
            Kind::SkaterOvertimeLoss => {
                let overtime = if games.contains("ovrt") && games.contains("shoo") {
                    "game_id IN (SELECT game_id FROM games WHERE ovrt > 0 OR shoo > 0)"
                } else {
                    "FALSE"
                };
                format!("COUNT(*) FILTER (WHERE post <> 0 AND COALESCE(swin, 0) = 0 AND {overtime} AND NOT substitute)")
            }
            Kind::GoalieLoss => format!("COUNT(*) FILTER (WHERE post = 0 AND COALESCE(gwin, 0) = 0 AND COALESCE(got, 0) = 0 AND NOT substitute) + {}", afk(" AND post = 0")),
            Kind::Xp => format!("COALESCE(SUM({}) FILTER (WHERE created_at >= TIMESTAMP '{since}'), 0) \
                + COALESCE((SELECT SUM(xp_game + xp_win) FROM unreported WHERE created_at >= TIMESTAMP '{since}'), 0)", game_xp()),
            Kind::LastXp(part) => format!("COALESCE((SELECT {part}_xp FROM latest), 0)"),
            Kind::Last10(c, p) => format!("COALESCE(ROUND((SELECT AVG({c}) FROM (SELECT {c} FROM mine WHERE {} AND COALESCE({c}, 0) BETWEEN 0 AND 100 \
                ORDER BY created_at DESC LIMIT 10) w)), 0)", at_position(p)),
        };
        format!("CAST({x} AS BIGINT)")
    }).collect();
    let read: BTreeSet<&str> = g.stats.iter().flat_map(|s| stat_columns(s.2)).collect();
    let read: String = read.iter().map(|c| format!(", {} AS {c}", res(c))).collect();
    // The latest game that gave XP, a walkover's too.
    let latest = if g.stats.iter().any(|s| matches!(s.2, Kind::LastXp(_))) {
        format!(", latest AS (SELECT * FROM (\
            SELECT game_id AS id_xp, {} AS game_xp, {} AS win_xp, {} AS grade_xp, {} AS stats_xp, created_at FROM mine WHERE {AT_ASKED} \
            UNION ALL SELECT game_id, xp_game, xp_win, 0, 0, created_at FROM unreported) l \
            WHERE created_at >= TIMESTAMP '{since}' ORDER BY created_at DESC, id_xp DESC LIMIT 1)",
            game_xp_part("game"), game_xp_part("win"), game_xp_part("grade"), game_xp_part("stats"))
    } else {
        String::new()
    };
    let from = from.map(|f| format!(" AND created_at >= {f}")).unwrap_or_default();
    format!("WITH away AS MATERIALIZED (SELECT * FROM afk_losses WHERE user_id = $1::numeric{from}), \
        mine AS MATERIALIZED (SELECT game_id, created_at, post, {substitute} AS substitute{read} \
        FROM reports_otp WHERE user_id = $1::numeric{from} AND game_id NOT IN (SELECT game_id FROM away) AND {played}), \
        unreported AS (SELECT * FROM eashl_walkovers WHERE user_id = $1::numeric{from} AND game_id NOT IN (SELECT game_id FROM mine) AND game_id NOT IN (SELECT game_id FROM away)){latest} \
        SELECT {} FROM mine WHERE {AT_ASKED} LIMIT 1", select.join(", "))
}
