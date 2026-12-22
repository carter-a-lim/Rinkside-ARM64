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

use crate::components::eashl_stats;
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
/// EASHL's club boards, in the "Club" folder: every club by points (the season board is the same
/// table: there are no seasons yet).
const CLUB_FOLDER: &str = "Club";
const CLUB_BOARDS: [&str; 2] = ["ClubRankLB", "ClubRankSeasonalLB"];
/// Hockey Ultimate Team's Online Seasons > Leaderboards: every HUT club by division, then points.
const HUT_FOLDER: &str = "HUTSeasonalPlay";
const HUT_BOARD: &str = "HUTSeasonRankLB";
const USER: ObjectType = ObjectType { component: 0x7802, ty: 1 };
const CLUB: ObjectType = ObjectType { component: 11, ty: 1 };

fn is_club_board(name: &str) -> bool {
    CLUB_BOARDS.contains(&name)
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
            let all = entries(srv, r.board_name.as_deref().unwrap_or("")).await;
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
    let (folder, boards, desc): (&str, &[&str], &[&str]) = match folder.as_str() {
        CLUB_FOLDER => (CLUB_FOLDER, &CLUB_BOARDS, &["Club rankings", "Club season rankings"]),
        HUT_FOLDER => (HUT_FOLDER, &[HUT_BOARD], &["Online Seasons"]),
        _ => (FOLDER, &[BOARD], &["Elo rating"]),
    };
    let s = |v: &str| Some(v.to_string());
    let mut nodes = vec![LeaderboardTreeNode { node_id: 1, node_name: s(folder), root_name: s(folder), short_desc: s("RinkSide"),
        first_child: 2, next2_last: 1 + boards.len() as u32, last_node: false }];
    for (i, b) in boards.iter().enumerate() {
        nodes.push(LeaderboardTreeNode { node_id: 2 + i as u32, node_name: s(b), root_name: s(folder), short_desc: s(desc[i]),
            first_child: 0, next2_last: 0, last_node: i == boards.len() - 1 });
    }
    let conn = conn.clone();
    tokio::spawn(async move {
        tokio::time::sleep(LATER).await;
        for n in &nodes {
            conn.notify(STATS, NOTIFY_TREE, n, true);
        }
    });
}

/// A column: `kind` is what the game's leaderboard adaptor knows ("~num", "~nam", ...); the
/// metadata is "alignment|width".
fn column(name: &str, desc: &str, kind: &str, width: u32, align: &str) -> StatDescSummary {
    let s = |v: &str| Some(v.to_string());
    StatDescSummary { name: s(name), short_desc: s(desc), long_desc: s(desc), category: s("RinkSide"), default_value: s("0"),
        format: s("%d"), kind: s(kind), metadata: Some(format!("{align}|{width}")), r#type: 0, derived: false }
}

fn num(name: &str, desc: &str, width: u32) -> StatDescSummary {
    column(name, desc, "~num", width, "center")
}

fn group(board: &str, name: &str, desc: &str, size: usize, entity: ObjectType, columns: Vec<StatDescSummary>) -> Answer {
    let s = |v: &str| Some(v.to_string());
    Ok(LeaderboardGroupResponse { board_name: s(board), name: s(name), desc: s(desc), metadata: s(""), stat_name: s(if board == BOARD { "rating" } else { "points" }),
        ascending: false, leaderboard_size: size as i32, entity_type: entity, key_scope_name_value_list_map: Some(vec![]),
        stat_key_columns: Some(columns) }.to_struct())
}

async fn leaderboard_group(srv: &Arc<Server>, conn: &Conn, r: LeaderboardGroupRequest) -> Answer {
    let mut board = r.board_name.unwrap_or_default();
    if is_club_board(&board) {
        let size = match &srv.db {
            Some(db) => db.club_counts().await.map_err(|e| { log_warn!("StatsComponent", "club count: {}", crate::db::describe(&e)); Fail::Code(crate::net::dispatch::ERR_SYSTEM) })?.0 as usize,
            None => 0,
        };
        return group(&board, "Club rankings", "Club rankings", size, CLUB, vec![column("rank", "#", "~rnk", 50, "center"),
            column("name", "Club", "~nam", 200, "left"), num("points", "PTS", 62), num("wins", "W", 62), num("losses", "L", 62),
            num("otl", "OTL", 62), num("games", "GP", 62)]);
    }
    if board.is_empty() && last_folder().lock().unwrap().get(&conn.id).map(String::as_str) == Some(HUT_FOLDER) {
        board = HUT_BOARD.into();
    }
    if board == HUT_BOARD {
        let size = crate::hut::seasons::standings(srv).await.len();
        return group(HUT_BOARD, "Online Seasons", "HUT Online Seasons", size, USER, vec![column("rank", "#", "~rnk", 44, "center"),
            column("name", "Team", "~nam", 170, "left"), num("division", "DIV", 52), num("points", "PTS", 52),
            column("record", "Season", "~nam", 90, "center"), column("goals", "GF-GA", "~nam", 70, "center"),
            column("overall", "Overall", "~nam", 100, "center")]);
    }
    if is_player_board(&board) {
        return group(&board, "Players", "EASHL players", 0, USER, vec![column("rank", "#", "~rnk", 50, "center"),
            column("name", "Player", "~nam", 200, "left"), num("games", "GP", 62), num("goals", "G", 62), num("assists", "A", 62),
            num("points", "PTS", 62), num("plusminus", "+/-", 62)]);
    }
    let size = players(srv).await.len();
    // The board shows at most 8 columns: no draws (rare; on the website).
    group(BOARD, "RinkSide Elo", "Elo rating", size, USER, vec![column("rank", "#", "~rnk", 44, "center"),
        column("name", "Player", "~nam", 140, "left"), column("status", "Status", "~nam", 130, "left"),
        column("tier", "Rank", "~nam", 110, "left"), num("rating", "Elo", 56), num("wins", "W", 52), num("losses", "L", 52),
        num("games", "GP", 56)])
}

/// The match server's accounts, best rating first; asked for at most every 30 s (a screen paging
/// through rows asks once). One fetch at a time; a failed one keeps the last list.
async fn players(srv: &Server) -> Arc<Vec<PlayerRecord>> {
    static CACHE: OnceLock<tokio::sync::Mutex<Option<(Instant, Arc<Vec<PlayerRecord>>)>>> = OnceLock::new();
    let mut c = CACHE.get_or_init(Default::default).lock().await;
    if let Some((_, list)) = c.as_ref().filter(|(at, _)| at.elapsed() < Duration::from_secs(30)) {
        return list.clone();
    }
    let list = if srv.cfg.match_server_url.is_empty() {
        Arc::new(vec![])
    } else {
        match matchserver::players(&srv.cfg).await {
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
    if is_club_board(board) {
        let Some(db) = &srv.db else { return vec![] };
        return match db.club_standings().await {
            Ok(rows) => rows.into_iter().map(|(id, name, w, l, otl)| {
                let points = 2 * w + otl;
                Entry { id: id as i64, name, ranked: points.to_string(), stats: [points, w, l, otl, w + l + otl].iter().map(i32::to_string).collect() }
            }).collect(),
            Err(e) => {
                log_warn!("StatsComponent", "club standings: {}", crate::db::describe(&e));
                vec![]
            }
        };
    }
    // The leaderboard's player card (shared/frontend/branding_assets.cpp, WithRankCard) reads the Elo board's
    // cells by position: rank, player, then these. Keep this order. Status: what a signed-in
    // player is doing now (presence), else the match server's (RinkSide open), else Offline.
    let list = players(srv).await;
    let online: Vec<_> = list.iter().map(|p| srv.player_by_name(&p.name)).collect();
    let gm = srv.gm.lock().unwrap();
    list.iter().zip(online).map(|(p, me)| {
        let status = me.as_ref().map(|me| crate::state::presence::status_of(&gm, me))
            .or_else(|| p.status.clone()).unwrap_or_else(|| "Offline".into());
        Entry { id: me.map_or_else(|| entity_id(&p.name), |me| me.user.blaze_id), name: p.name.clone(), ranked: p.rating.to_string(),
            stats: vec![status, p.rank.clone(), p.rating.to_string(), p.wins.to_string(), p.losses.to_string(), p.games.to_string()] }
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
    if is_player_board(&board) {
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
