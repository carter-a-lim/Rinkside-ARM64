//! StatsComponent (7, C# `Components/Blaze/StatsComponent.cs`): EASHL's stat groups
//! (eashl_stats.rs) and the leaderboards: Community > Leaderboards, one board of every account by
//! the match server's Elo rating (`/api/players`, kept 30 s); EASHL's club boards from the club
//! records; Hockey Ultimate Team's Online Seasons board; the club screens' player boards.

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use blaze_proto::types::*;
use blaze_proto::tdf::ObjectType;
use blaze_proto::{Message, Struct};

use crate::components::eashl_stats::{self, BoardPlayer, Period};
use crate::links::matchserver::{self, PlayerRecord};
use crate::log::log_warn;
use crate::net::dispatch::{Answer, Fail, ERR_COMMAND_NOT_FOUND};
use crate::net::Conn;
use crate::state::Server;

const STATS: u16 = 7;
const NOTIFY_STATS: u16 = 50;
const NOTIFY_TREE: u16 = 51;
/// Notifications follow the (empty) answer.
const LATER: Duration = Duration::from_millis(50);

const FOLDER: &str = "main";
const BOARD: &str = "RinkSide_Elo";
/// A period's board is the all-time one's name with this at the end: RinkSide_Elo_week (the rating
/// gained in it), ClubPlayerPointsLB_month.
fn suffix(p: Period) -> &'static str {
    match p {
        Period::All => "",
        Period::Month => "_month",
        Period::Week => "_week",
    }
}

fn period_name(p: Period) -> &'static str {
    match p {
        Period::All => "All-Time",
        Period::Month => "This Month",
        Period::Week => "This Week",
    }
}

/// A board's all-time name and its period.
fn period_of(name: &str) -> (&str, Period) {
    [Period::Month, Period::Week].into_iter().find_map(|p| name.strip_suffix(suffix(p)).map(|n| (n, p))).unwrap_or((name, Period::All))
}
/// EASHL's club boards, in the "Club" folder: every club by all-time points, and by its Online
/// Season (division, then points). The EASHL Seasons hub's Leaderboards asks for its own folder:
/// the season board. A region's board (ClubRank_region_<name>) is the season one with the clubs of
/// that region.
const CLUB_FOLDER: &str = "Club";
const CLUB_SEASON_FOLDER: &str = "ClubsSeasonalPlay";
const CLUB_SEASON_BOARD: &str = "ClubRankSeasonalLB";
const REGION_BOARD: &str = "ClubRank_region_";
/// The regions' board names by ClubSettings region, 1 first (guest sub_8313CD30).
const REGIONS: [&str; 15] = ["canada_west", "canada_prairies", "canada_central", "canada_east", "usa_west", "usa_southwest", "usa_midwest",
    "usa_southeast", "usa_northeast", "europe_west", "europe_east", "europe_south", "europe_north", "europe_central", "australia"];
const REGION_NAMES: [&str; 15] = ["Canada West", "Canada Prairies", "Canada Central", "Canada East", "USA West", "USA Southwest", "USA Midwest",
    "USA Southeast", "USA Northeast", "Europe West", "Europe East", "Europe South", "Europe North", "Europe Central", "Australia"];
const CLUB_BOARDS: [&str; 2] = ["ClubRankLB", "ClubRankSeasonalLB"];
/// Hockey Ultimate Team's Online Seasons > Leaderboards: every HUT club by division, then points.
const HUT_FOLDER: &str = "HUTSeasonalPlay";
const HUT_BOARD: &str = "HUTSeasonRankLB";
/// Hockey Ultimate Team's hub > Stats > Leaderboards asks for the "HUT" folder: the same board.
/// Answered with another folder's tree, the screen waited on its spinner for good.
const HUT_STATS_FOLDER: &str = "HUT";

fn is_hut_folder(name: &str) -> bool {
    name == HUT_FOLDER || name == HUT_STATS_FOLDER
}
const USER: ObjectType = ObjectType { component: 0x7802, ty: 1 };
const CLUB: ObjectType = ObjectType { component: 11, ty: 1 };

fn is_club_board(name: &str) -> bool {
    CLUB_BOARDS.contains(&name) || name.starts_with(REGION_BOARD)
}

/// The clubs of a season board: all, or its region's.
async fn club_seasons(srv: &Server, board: &str) -> Vec<crate::hut::seasons::ClubSeason> {
    let mut all = crate::hut::seasons::club_standings(srv).await;
    if let Some(name) = board.strip_prefix(REGION_BOARD) {
        let region = REGIONS.iter().position(|r| *r == name).map_or(-1, |i| i as i64 + 1);
        all.retain(|c| c.region == region);
    }
    all
}

/// The club screens' player boards (ClubInviteLB: who asked to join): asked for by the players'
/// ids, each a row with their EASHL career.
fn is_player_board(name: &str) -> bool {
    name.starts_with("Club") && !is_club_board(name)
}

/// The folder each connection asked for last: a leaderboard screen then asks for the default
/// group (no board name) and shows the board that answer names.
fn last_folder() -> &'static Mutex<HashMap<u64, String>> {
    static L: OnceLock<Mutex<HashMap<u64, String>>> = OnceLock::new();
    L.get_or_init(Default::default)
}

/// The connection closed: what it asked for goes.
pub fn forget(conn: u64) {
    last_folder().lock().unwrap().remove(&conn);
    eashl_stats::forget(conn);
}

pub async fn dispatch(srv: &Arc<Server>, conn: &Arc<Conn>, command: u16, req: &Struct) -> Answer {
    match command {
        3 => Ok(eashl_stats::group_list().to_struct()),
        4 => {
            let r = GetStatGroupRequest::from_struct(req)?;
            Ok(eashl_stats::group_response(r.name.as_deref().unwrap_or("")).to_struct())
        }
        // The values come as a notification after the (empty) answer.
        5 | 16 => {
            let r = GetStatsByGroupRequest::from_struct(req)?;
            let (srv, conn) = (srv.clone(), conn.clone());
            tokio::spawn(async move {
                let v = eashl_stats::values(&srv, conn.id, &r).await;
                tokio::time::sleep(LATER).await;
                conn.notify(STATS, NOTIFY_STATS, &v, true);
            });
            Ok(Struct::new())
        }
        10 => leaderboard_group(srv, conn, LeaderboardGroupRequest::from_struct(req)?).await,
        12 => {
            let r = LeaderboardStatsRequest::from_struct(req)?;
            // Ranks start at 1 (0 also means the top).
            Ok(rows(&entries(srv, r.board_name.as_deref().unwrap_or("")).await, r.rank_start.saturating_sub(1).max(0), r.count).to_struct())
        }
        13 => {
            let r = CenteredLeaderboardStatsRequest::from_struct(req)?;
            let board = r.board_name.as_deref().unwrap_or("");
            let all = entries(srv, board).await;
            // A player with no game on a Player Stats board has the row under everyone's, not the leader's.
            if let Some((b, _)) = player_board(board).filter(|_| r.center != 0 && all.iter().all(|e| e.id != r.center)) {
                let name = srv.player_by_id(r.center).and_then(|p| p.user.name.clone()).unwrap_or_default();
                let me = player_row(b, BoardPlayer { id: r.center, name, ..Default::default() });
                return Ok(LeaderboardStatValues { rows: Some(vec![row(&me, all.len() as i32 + 1)]) }.to_struct());
            }
            // Nor has a club another region's leader's as its own.
            if board.starts_with(REGION_BOARD) && all.iter().all(|e| e.id != r.center) {
                return Ok(LeaderboardStatValues { rows: Some(vec![]) }.to_struct());
            }
            let at = all.iter().position(|e| e.id == r.center).unwrap_or(0) as i32;
            let count = if r.count <= 0 { 10 } else { r.count };
            Ok(rows(&all, (at - count / 2).max(0), count).to_struct())
        }
        14 => filtered(srv, FilteredLeaderboardStatsRequest::from_struct(req)?).await,
        15 => Ok(eashl_stats::key_scopes().to_struct()),
        17 => {
            let r = GetLeaderboardTreeRequest::from_struct(req)?;
            tree(conn, r.folder_name.unwrap_or_default());
            Ok(Struct::new())
        }
        _ => Err(Fail::Code(ERR_COMMAND_NOT_FOUND)),
    }
}

/// The tree comes as notifications after the (empty) answer: the folder, then its boards.
fn tree(conn: &Arc<Conn>, folder: String) {
    last_folder().lock().unwrap().insert(conn.id, folder.clone());
    if folder == CLUB_FOLDER {
        return send_tree(conn, club_tree());
    }
    if folder != CLUB_SEASON_FOLDER && !is_hut_folder(&folder) {
        return send_tree(conn, main_tree());
    }
    let (folder, boards, desc): (&str, &[&str], &[&str]) = match folder.as_str() {
        CLUB_SEASON_FOLDER => (CLUB_SEASON_FOLDER, &[CLUB_SEASON_BOARD], &["Online Seasons"]),
        f => (if f == HUT_FOLDER { HUT_FOLDER } else { HUT_STATS_FOLDER }, &[HUT_BOARD], &["Online Seasons"]),
    };
    let s = |v: &str| Some(v.to_string());
    let mut nodes = vec![LeaderboardTreeNode { node_id: 1, node_name: s(folder), root_name: s(folder), short_desc: s("RinkSide"),
        first_child: 2, next2_last: 1 + boards.len() as u32, last_node: false }];
    for (i, b) in boards.iter().enumerate() {
        nodes.push(LeaderboardTreeNode { node_id: 2 + i as u32, node_name: s(b), root_name: s(folder), short_desc: s(desc[i]),
            first_child: 0, next2_last: 0, last_node: i == boards.len() - 1 });
    }
    send_tree(conn, nodes);
}

fn send_tree(conn: &Arc<Conn>, nodes: Vec<LeaderboardTreeNode>) {
    let conn = conn.clone();
    tokio::spawn(async move {
        tokio::time::sleep(LATER).await;
        for n in &nodes {
            conn.notify(STATS, NOTIFY_TREE, n, true);
        }
    });
}

/// A board of a real tree: its name, and its indices (the first dropdown) with their variations (the
/// second), each a board's name and the text shown.
type TreeBoard = (&'static str, Vec<(String, Vec<(String, &'static str)>)>);

/// The main folder: Ranked Versus by rating, or by the rating gained this month or week.
fn main_tree() -> Vec<LeaderboardTreeNode> {
    real_tree(FOLDER, &[("Ranked Versus", Period::ALL.map(|p| (period_name(p).to_string(), vec![(format!("{BOARD}{}", suffix(p)), "Elo rating")])).to_vec())])
}

/// The "Club" folder: the club screens load a board by its place in the tree (guest
/// OSDK_LeaderboardAdaptor: LoadLeaderboard(board, index, variation)), the indices and variations
/// being the screen's two dropdowns. Board 0 is Club Standings', 1 Player Stats'; the scripts know
/// index 0 of the first as the season and 2 as the countries. Player Stats' index is the position
/// and the period.
fn club_tree() -> Vec<LeaderboardTreeNode> {
    let regions: Vec<(String, &str)> = REGIONS.iter().zip(REGION_NAMES).map(|(r, n)| (format!("{REGION_BOARD}{r}"), n)).collect();
    let one = |board: &str, name: &'static str| vec![(board.to_string(), name)];
    let players = |goalies: bool, p: Period| (format!("{} {}", if goalies { "Goalies" } else { "Skaters" }, period_name(p)),
        PLAYER_BOARDS.iter().filter(|b| b.goalies == goalies).map(|b| (format!("{}{}", b.board, suffix(p)), b.name)).collect::<Vec<_>>());
    real_tree(CLUB_FOLDER, &[
        ("ClubStandings", vec![("Season".into(), one(CLUB_SEASON_BOARD, "This Season")), ("All-Time".into(), one(CLUB_BOARDS[0], "All-Time")), ("Region".into(), regions)]),
        ("PlayerStats", [false, true].into_iter().flat_map(|g| Period::ALL.map(|p| players(g, p))).collect()),
    ])
}

fn real_tree(folder: &str, boards: &[TreeBoard]) -> Vec<LeaderboardTreeNode> {
    // Breadth first: a node's children are the ids from first_child up to next2_last, not included
    // (the season folders' trees above count it in: the game finds no board of theirs by its place
    // and asks for the default group, which their screens are answered by).
    let node = |id: u32, name: &str, desc: &str, first: u32, n: usize| LeaderboardTreeNode { node_id: id, node_name: Some(name.into()),
        root_name: Some(folder.into()), short_desc: Some(desc.into()), first_child: if n > 0 { first } else { 0 },
        next2_last: if n > 0 { first + n as u32 } else { 0 }, last_node: false };
    let mut nodes = vec![node(1, folder, "RinkSide", 2, boards.len())];
    let mut next = 2 + boards.len() as u32;
    for (name, indices) in boards {
        nodes.push(node(nodes.len() as u32 + 1, name, name, next, indices.len()));
        next += indices.len() as u32;
    }
    for (name, variations) in boards.iter().flat_map(|b| &b.1) {
        nodes.push(node(nodes.len() as u32 + 1, name, name, next, variations.len()));
        next += variations.len() as u32;
    }
    for (board, name) in boards.iter().flat_map(|b| &b.1).flat_map(|i| &i.1) {
        nodes.push(node(nodes.len() as u32 + 1, board, name, 0, 0));
    }
    nodes.last_mut().unwrap().last_node = true;
    nodes
}

/// A Player Stats board: every pro with an EASHL game, by one of their totals.
pub struct PlayerBoard {
    pub board: &'static str,
    pub name: &'static str,
    pub goalies: bool,
    by: fn(&BoardPlayer) -> i64,
}

pub const PLAYER_BOARDS: [PlayerBoard; 7] = [
    PlayerBoard { board: "ClubPlayerPointsLB", name: "Points", goalies: false, by: |p| p.goals + p.assists },
    PlayerBoard { board: "ClubPlayerGoalsLB", name: "Goals", goalies: false, by: |p| p.goals },
    PlayerBoard { board: "ClubPlayerAssistsLB", name: "Assists", goalies: false, by: |p| p.assists },
    PlayerBoard { board: "ClubPlayerWinsLB", name: "Wins", goalies: false, by: |p| p.wins },
    PlayerBoard { board: "ClubGoalieWinsLB", name: "Wins", goalies: true, by: |p| p.wins },
    PlayerBoard { board: "ClubGoalieSavesLB", name: "Save %", goalies: true, by: |p| per_mille(p.saves, p.shots_against) },
    PlayerBoard { board: "ClubGoalieShutoutsLB", name: "Shutouts", goalies: true, by: |p| p.shutouts },
];

const SAVES_BOARD: &str = "ClubGoalieSavesLB";

fn player_board(name: &str) -> Option<(&'static PlayerBoard, Period)> {
    let (name, period) = period_of(name);
    PLAYER_BOARDS.iter().find(|b| b.board == name).map(|b| (b, period))
}

/// The games it takes to lead a board: a save percentage of one game says nothing. Those with
/// fewer are listed under everyone who has them.
fn qualifying_games(b: &PlayerBoard, p: Period) -> i64 {
    match p {
        _ if b.board != SAVES_BOARD => 1,
        Period::Week => 3,
        Period::Month => 5,
        Period::All => 10,
    }
}

/// A save percentage in thousandths, rounded; 0 without a shot.
fn per_mille(saves: i64, shots: i64) -> i64 {
    if shots > 0 { (2000 * saves + shots) / (2 * shots) } else { 0 }
}

/// Everyone on the skaters' or the goalies' boards. Counting them all reads every report, so one
/// count is kept a minute; one at a time, and a failed one keeps the last list.
async fn board_players(srv: &Server, goalies: bool, period: Period) -> Arc<Vec<BoardPlayer>> {
    type Kept = tokio::sync::Mutex<Option<(Instant, Arc<Vec<BoardPlayer>>)>>;
    static CACHE: OnceLock<[Kept; 6]> = OnceLock::new();
    let mut c = CACHE.get_or_init(Default::default)[period as usize * 2 + goalies as usize].lock().await;
    if let Some((_, list)) = c.as_ref().filter(|(at, _)| at.elapsed() < Duration::from_secs(60)) {
        return list.clone();
    }
    let list = match eashl_stats::board_players(srv, goalies, period).await {
        Ok(l) => Arc::new(l),
        Err(e) => {
            log_warn!("StatsComponent", "player boards: {e}");
            c.as_ref().map(|(_, l)| l.clone()).unwrap_or_default()
        }
    };
    *c = Some((Instant::now(), list.clone()));
    list
}

/// A Player Stats board's players: by its total, then points (a goalie's wins), fewer games, the name.
async fn ranked_players(srv: &Server, b: &PlayerBoard, period: Period) -> Vec<BoardPlayer> {
    let mut all: Vec<BoardPlayer> = board_players(srv, b.goalies, period).await.to_vec();
    let then = |p: &BoardPlayer| if b.goalies { p.wins } else { p.goals + p.assists };
    let least = qualifying_games(b, period);
    all.sort_by(|x, y| (y.games >= least).cmp(&(x.games >= least)).then((b.by)(y).cmp(&(b.by)(x))).then(then(y).cmp(&then(x)))
        .then(x.games.cmp(&y.games)).then(x.name.cmp(&y.name)));
    all
}

/// The same as rows; the columns are player_columns'.
async fn player_entries(srv: &Server, b: &PlayerBoard, period: Period) -> Vec<Entry> {
    ranked_players(srv, b, period).await.into_iter().map(|p| player_row(b, p)).collect()
}

/// Every Player Stats board's first `limit` rows, for the match server (`GET /<id>/boards`: the website's
/// boards and the leaders' name colours). `leaders`: how many of the first three lead it (a
/// total of 0 or too few games leads nothing).
pub async fn boards_json(srv: &Server, limit: usize) -> serde_json::Value {
    let mut out = Vec::new();
    for period in Period::ALL {
        for b in &PLAYER_BOARDS {
            let all = ranked_players(srv, b, period).await;
            let least = qualifying_games(b, period);
            let leaders = all.iter().take(3).take_while(|p| p.games >= least && (b.by)(p) > 0).count();
            let rows: Vec<_> = all.iter().take(limit).map(|p| {
                let (save, gaa) = goalie_averages(p);
                serde_json::json!({"name": p.name, "club": p.club, "games": p.games, "wins": p.wins, "losses": p.losses, "otl": p.otl, "goals": p.goals,
                    "assists": p.assists, "points": p.goals + p.assists, "plus_minus": p.plus_minus, "save_pct": save, "gaa": gaa, "shutouts": p.shutouts})
            }).collect();
            out.push(serde_json::json!({"period": suffix(period).trim_start_matches('_'), "board": b.board, "name": b.name, "goalies": b.goalies,
                "min_games": least, "leaders": leaders, "rows": rows}));
        }
    }
    serde_json::json!({"boards": out})
}

/// A goalie's save percentage and goals against average as shown.
fn goalie_averages(p: &BoardPlayer) -> (String, String) {
    let sv = per_mille(p.saves, p.shots_against);
    let save = if sv >= 1000 { "1.000".into() } else { format!(".{sv:03}") };
    // Goals against a 60 minutes game, in hundredths, rounded.
    let gaa = if p.minutes > 0 { (12000 * (p.shots_against - p.saves) + p.minutes) / (2 * p.minutes) } else { 0 };
    (save, format!("{}.{:02}", gaa / 100, gaa % 100))
}

fn player_row(b: &PlayerBoard, p: BoardPlayer) -> Entry {
    let n = |v: i64| v.to_string();
    let (save, gaa) = goalie_averages(&p);
    let mut stats = if b.goalies { vec![n(p.games), n(p.wins), n(p.losses), n(p.otl), save, gaa, n(p.shutouts)] }
        else { vec![n(p.games), n(p.goals), n(p.assists), n(p.goals + p.assists), n(p.plus_minus), n(p.wins)] };
    stats.push(p.club.clone());
    stats.push(p.name.clone());
    // The lobby's player card in one line, where the pro's last name was (online/client/lobby/lobby_pictures.cpp).
    stats.push(format!("{}-{}-{}   LVL {}", p.wins, p.losses, p.otl, eashl_stats::level(p.xp).number));
    stats.extend(p.ratings.map(n));
    Entry { id: p.id, name: p.name.clone(), ranked: (b.by)(&p).to_string(), stats }
}

/// A Player Stats board's columns, then the ones only its summary card shows (the Create-A-Pro
/// card, leaderboardCreatedCard's ENUM_ numbers).
fn player_columns(b: &PlayerBoard) -> Vec<StatDescSummary> {
    let mut c = vec![column("rank", "#", "~rnk", 44, "center"), card(column("name", "Player", "~nam", 170, "left"), 2)];
    if b.goalies {
        c.extend([num("games", "GP", 50), card(num("wins", "W", 50), 16), card(num("losses", "L", 50), 17), card(num("otl", "OTL", 50), 18),
            card(column("savepct", "SV%", "~nam", 62, "center"), 20), card(column("gaa", "GAA", "~nam", 62, "center"), 19), card(num("shutouts", "SO", 50), 21)]);
    } else {
        c.extend([num("games", "GP", 54), card(num("goals", "G", 54), 13), card(num("assists", "A", 54), 14), card(num("points", "PTS", 58), 15),
            num("plusminus", "+/-", 54), card(num("wins", "W", 54), 27)]);
    }
    c.extend([hidden("club", "~nam", 9), hidden("firstname", "~nam", 22), hidden("lastname", "~nam", 23), hidden("overall", "~num", 12), hidden("position", "~num", 24),
        hidden("teamplay", "~num", 25), hidden("stats", "~num", 26)]);
    c
}

/// A column: `kind` is what the game's leaderboard adaptor knows ("~num", "~nam", ...); the
/// metadata is "alignment|width|link|entity link|hidden|property" (guest sub_82F49640: fields 0 to
/// 5). A summary card finds its values by the property number (`card`), a hidden column being one
/// only the card shows (`hidden`).
fn column(name: &str, desc: &str, kind: &str, width: u32, align: &str) -> StatDescSummary {
    let s = |v: &str| Some(v.to_string());
    StatDescSummary { name: s(name), short_desc: s(desc), long_desc: s(desc), category: s("RinkSide"), default_value: s("0"),
        format: s("%d"), kind: s(kind), metadata: Some(format!("{align}|{width}")), r#type: 0, derived: false }
}

/// The same column, its value also the summary card's `property`.
fn card(c: StatDescSummary, property: u32) -> StatDescSummary {
    StatDescSummary { metadata: c.metadata.map(|m| format!("{m}|0|0|0|{property}")), ..c }
}

fn hidden(name: &str, kind: &str, property: u32) -> StatDescSummary {
    let c = column(name, "", kind, 1, "center");
    StatDescSummary { metadata: Some(format!("center|1|0|0|1|{property}")), ..c }
}

fn num(name: &str, desc: &str, width: u32) -> StatDescSummary {
    column(name, desc, "~num", width, "center")
}

fn group(board: &str, name: &str, desc: &str, size: usize, entity: ObjectType, columns: Vec<StatDescSummary>) -> Answer {
    let s = |v: &str| Some(v.to_string());
    Ok(LeaderboardGroupResponse { board_name: s(board), name: s(name), desc: s(desc), metadata: s(""), stat_name: s(if period_of(board).0 == BOARD { "rating" } else { "points" }),
        ascending: false, leaderboard_size: size as i32, entity_type: entity, key_scope_name_value_list_map: Some(vec![]),
        stat_key_columns: Some(columns) }.to_struct())
}

/// EASHL's season boards: HUT's columns, and what the season summary card shows of a club
/// (LeaderboardSeasonsCard's ID_ numbers; no playoffs here, so no cups: 7 and 8).
fn club_season_columns() -> Vec<StatDescSummary> {
    let mut c = season_columns("Club").into_iter().map(|c| match c.name.as_deref() {
        Some("name") => card(c, 1),
        Some("wins") => card(c, 2),
        Some("losses") => card(c, 3),
        _ => c,
    }).collect::<Vec<_>>();
    c.extend([("ties", 4), ("season", 5), ("leagues", 6), ("cupswon", 7), ("cupsentered", 8), ("titles", 9), ("promotions", 10), ("relegations", 11),
        ("best", 12), ("currentdivision", 13)].map(|(n, p)| hidden(n, "~num", p)));
    c
}

/// A season board's columns (HUT's and EASHL's; seasons.rs season_columns fills them).
fn season_columns(who: &str) -> Vec<StatDescSummary> {
    vec![column("rank", "#", "~rnk", 44, "center"), column("name", who, "~nam", 160, "left"), column("overall", "Overall", "~nam", 90, "center"),
        column("division", "Division", "~nam", 110, "left"), num("points", "PTS", 52), num("wins", "W", 48), num("losses", "L", 48), num("games", "GP", 48)]
}

async fn leaderboard_group(srv: &Arc<Server>, conn: &Conn, r: LeaderboardGroupRequest) -> Answer {
    let mut board = r.board_name.unwrap_or_default();
    if board.is_empty() {
        let last = last_folder().lock().unwrap().get(&conn.id).cloned().unwrap_or_default();
        board = match last.as_str() {
            f if is_hut_folder(f) => HUT_BOARD.into(),
            CLUB_SEASON_FOLDER => CLUB_SEASON_BOARD.into(),
            CLUB_FOLDER => CLUB_BOARDS[0].into(),
            _ => board,
        };
    }
    if is_club_board(&board) && board != CLUB_BOARDS[0] {
        let size = club_seasons(srv, &board).await.len();
        return group(&board, "Online Seasons", "EASHL Online Seasons", size, CLUB, club_season_columns());
    }
    if is_club_board(&board) {
        let size = match &srv.db {
            Some(db) => db.club_counts().await.map_err(|e| { log_warn!("StatsComponent", "club count: {}", crate::db::describe(&e)); Fail::Code(crate::net::dispatch::ERR_SYSTEM) })?.0 as usize,
            None => 0,
        };
        // A club's ranking reads its record from the columns named wins, losses and ties (guest
        // sub_82F48EF0), here and on the season boards.
        return group(&board, "Club rankings", "Club rankings", size, CLUB, vec![column("rank", "#", "~rnk", 50, "center"),
            column("name", "Club", "~nam", 200, "left"), num("points", "PTS", 62), num("wins", "W", 62), num("losses", "L", 62),
            num("ties", "OTL", 62), num("games", "GP", 62)]);
    }
    if board == HUT_BOARD {
        let size = crate::hut::seasons::standings(srv).await.len();
        return group(HUT_BOARD, "Online Seasons", "HUT Online Seasons", size, USER, season_columns("Team"));
    }
    if let Some((b, period)) = player_board(&board) {
        let size = board_players(srv, b.goalies, period).await.len();
        return group(&board, b.name, "EASHL player stats", size, USER, player_columns(b));
    }
    if is_player_board(&board) {
        return group(&board, "Players", "EASHL players", 0, USER, vec![column("rank", "#", "~rnk", 50, "center"),
            column("name", "Player", "~nam", 200, "left"), num("games", "GP", 62), num("goals", "G", 62), num("assists", "A", 62),
            num("points", "PTS", 62), num("plusminus", "+/-", 62)]);
    }
    // The board shows at most 8 columns: no draws (rare; on the website). The player card reads them
    // by position, so a period's board has what was gained in the status' place.
    let (name, period) = period_of(&board);
    let period = if name == BOARD { period } else { Period::All };
    let size = players(srv, period).await.len();
    let third = if period == Period::All { column("status", "Status", "~nam", 130, "left") } else { column("change", "Gained", "~nam", 130, "center") };
    group(if period == Period::All { BOARD } else { &board }, "RinkSide Elo", if period == Period::All { "Elo rating" } else { period_name(period) },
        size, USER, vec![column("rank", "#", "~rnk", 44, "center"), column("name", "Player", "~nam", 140, "left"), third,
        column("tier", "Rank", "~nam", 110, "left"), num("rating", "Elo", 56), num("wins", "W", 52), num("losses", "L", 52),
        num("games", "GP", 56)])
}

/// The match server's accounts, best rating first, or a period's by the rating gained in it;
/// asked for at most every 30 s (a screen paging through rows asks once). One fetch at a time; a
/// failed one keeps the last list.
async fn players(srv: &Server, period: Period) -> Arc<Vec<PlayerRecord>> {
    type Kept = tokio::sync::Mutex<Option<(Instant, Arc<Vec<PlayerRecord>>)>>;
    static CACHE: OnceLock<[Kept; 3]> = OnceLock::new();
    let mut c = CACHE.get_or_init(Default::default)[period as usize].lock().await;
    if let Some((_, list)) = c.as_ref().filter(|(at, _)| at.elapsed() < Duration::from_secs(30)) {
        return list.clone();
    }
    let list = if srv.cfg.match_server_url.is_empty() {
        Arc::new(vec![])
    } else {
        let got = match period {
            Period::All => matchserver::players(&srv.cfg).await,
            p => matchserver::ranked_period(&srv.cfg, suffix(p).trim_start_matches('_')).await,
        };
        match got {
            Ok(l) => Arc::new(l),
            Err(e) => {
                log_warn!("MatchServerClient", "match server players: {e}");
                c.as_ref().map(|(_, l)| l.clone()).unwrap_or_default()
            }
        }
    };
    *c = Some((Instant::now(), list.clone()));
    list
}

/// A board's row before ranking: an entity, its name, its ranked stat and the other columns.
struct Entry {
    id: i64,
    name: String,
    ranked: String,
    stats: Vec<String>,
}

/// The id of a player not signed in (one who is has their own): a stable one made from the name (FNV-1a).
fn entity_id(name: &str) -> i64 {
    let mut hash: u32 = 2166136261;
    for b in name.to_lowercase().bytes() {
        hash = (hash ^ b as u32).wrapping_mul(16777619);
    }
    0x0001_0000_0000_0000 | hash as i64
}

async fn entries(srv: &Server, board: &str) -> Vec<Entry> {
    if board == HUT_BOARD {
        return crate::hut::seasons::standings(srv).await.into_iter().map(|s| {
            let (ranked, stats) = s.board();
            Entry { id: s.user, name: s.name, ranked, stats }
        }).collect();
    }
    if let Some((b, period)) = player_board(board) {
        return player_entries(srv, b, period).await;
    }
    if is_club_board(board) && board != CLUB_BOARDS[0] {
        return club_seasons(srv, board).await.into_iter().map(|c| {
            let (ranked, stats) = c.board();
            Entry { id: c.id as i64, name: c.name, ranked, stats }
        }).collect();
    }
    if is_club_board(board) {
        let Some(db) = &srv.db else { return vec![] };
        return match db.club_standings().await {
            Ok(rows) => rows.into_iter().map(|c| {
                let (id, name, w, l, otl) = (c.id, c.name, c.wins, c.losses, c.otl);
                let points = 2 * w + otl;
                Entry { id: id as i64, name, ranked: points.to_string(), stats: [points, w, l, otl, w + l + otl].iter().map(i32::to_string).collect() }
            }).collect(),
            Err(e) => {
                log_warn!("StatsComponent", "club standings: {}", crate::db::describe(&e));
                vec![]
            }
        };
    }
    // The leaderboard's player card (HUT's board as well: Standing::board) (shared/frontend/branding_assets.cpp, WithRankCard) reads the Elo board's
    // cells by position: rank, player, then these. Keep this order. Status: what a signed-in
    // player is doing now (presence), else the match server's (RinkSide open), else Offline.
    let period = match period_of(board) {
        (BOARD, p) => p,
        _ => Period::All,
    };
    let list = players(srv, period).await;
    let online: Vec<_> = list.iter().map(|p| srv.player_by_name(&p.name)).collect();
    let gm = srv.gm.lock().unwrap();
    list.iter().zip(online).map(|(p, me)| {
        let third = if let Some(c) = p.change { format!("{c:+}") } else { me.as_ref().map(|me| crate::state::presence::status_of(&gm, me))
            .or_else(|| p.status.clone()).unwrap_or_else(|| "Offline".into()) };
        Entry { id: me.map_or_else(|| entity_id(&p.name), |me| me.user.blaze_id), name: p.name.clone(), ranked: p.change.unwrap_or(p.rating).to_string(),
            stats: vec![third, p.rank.clone(), p.rating.to_string(), p.wins.to_string(), p.losses.to_string(), p.games.to_string()] }
    }).collect()
}

fn row(e: &Entry, rank: i32) -> LeaderboardStatValuesRow {
    let mut other = vec![rank.to_string(), e.name.clone()];
    other.extend(e.stats.iter().cloned());
    LeaderboardStatValuesRow { entity_id: e.id, entity_name: Some(e.name.clone()), rank, ranked_stat: Some(e.ranked.clone()),
        other_stats: Some(other), other_raw_stats: Some(vec![]), ..Default::default() }
}

fn rows(all: &[Entry], first: i32, count: i32) -> LeaderboardStatValues {
    let n = all.len() as i32;
    let first = first.clamp(0, n);
    let count = (if count <= 0 { 50 } else { count }).clamp(0, n - first);
    LeaderboardStatValues { rows: Some(all[first as usize..(first + count) as usize].iter().enumerate()
        .map(|(i, e)| row(e, first + i as i32 + 1)).collect()) }
}

async fn filtered(srv: &Arc<Server>, r: FilteredLeaderboardStatsRequest) -> Answer {
    let board = r.board_name.unwrap_or_default();
    let ids = r.list_of_ids.unwrap_or_default();
    if is_player_board(&board) && player_board(&board).is_none() {
        let mut out = Vec::new();
        for &id in ids.iter().take(eashl_stats::MAX_IDS) {
            out.push(row(&player_entry(srv, id).await, out.len() as i32 + 1));
        }
        return Ok(LeaderboardStatValues { rows: Some(out) }.to_struct());
    }
    let all = entries(srv, &board).await;
    Ok(LeaderboardStatValues { rows: Some(all.iter().enumerate().filter(|(_, e)| ids.contains(&e.id))
        .map(|(i, e)| row(e, i as i32 + 1)).collect()) }.to_struct())
}

/// A player board's row: the player's name (signed in, a club member, or who sent a petition) and
/// their EASHL career, zeros for a new player.
async fn player_entry(srv: &Server, id: i64) -> Entry {
    let mut name = srv.player_by_id(id).and_then(|p| p.user.name.clone());
    if let (None, Some(db)) = (&name, &srv.db) {
        name = db.members_of(&[id]).await.ok().and_then(|m| m.into_iter().next()).map(|m| m.name);
        if name.is_none() {
            name = db.rows("SELECT sender_name FROM club_messages WHERE sender_id = $1::bigint ORDER BY time DESC", &[&id.to_string()]).await
                .ok().and_then(|r| r.first().map(|r| r.get(0)));
        }
    }
    let career = eashl_stats::career(srv, id).await.unwrap_or_default();
    Entry { id, name: name.unwrap_or_else(|| id.to_string()), ranked: career[3].to_string(), stats: career.iter().map(i64::to_string).collect() }
}
