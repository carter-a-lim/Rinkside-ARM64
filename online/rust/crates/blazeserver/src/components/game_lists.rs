//! Game lists (the game browser; C# GameManager's `GameList`): each subscription is its own list,
//! told only of the open games its criteria take, then kept up to date by the lobby pass: within
//! 100 ms of a change every list hears of the games that now match it and of those that no
//! longer do. A player keeps at most 16 lists (the oldest goes).
//!
//! A lobby room's list (getUserSetGameListSubscription, Community > Lobby) holds the games its
//! members are in, started or not, kept up to date the same way.

use std::collections::{HashMap, HashSet};
use std::sync::{Arc, LazyLock, Mutex};
use std::time::Duration;

use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::components::game_manager::signed_in;
use crate::components::matchmaking::normal;
use crate::log::{log_debug, log_info};
use crate::net::dispatch::Answer;
use crate::net::Conn;
use crate::state::games::*;
use crate::config::Config;
use crate::state::observers;
use crate::state::{Player, Server};

const MAX_LISTS_PER_PLAYER: usize = 16;

/// Each match's period and clock ("2nd 12:34") by game id, from the match server's presence
/// answer (its players' scoreboards).
static BOARDS: LazyLock<Mutex<HashMap<u64, String>>> = LazyLock::new(Default::default);

/// The presence answer's boards; the lists hear of a change at the next pass.
pub fn set_boards(srv: &Server, boards: HashMap<u64, String>) {
    let mut b = BOARDS.lock().unwrap();
    if *b != boards {
        *b = boards;
        srv.lobby_changed();
    }
}

/// A Team Play game's row in a lobby room (the room shows one member per game, rooms.rs): its
/// format, then how full a lobby is ("5v5  2/12") or where a match is ("5v5  2nd 12:34").
fn band(g: &Game) -> String {
    let format = match g.attr("Skaters") {
        Some("33") if crate::state::games::arcade_drop_in(&g.data.game_attribs) => "Arcade",
        Some("3") => "3v3",
        _ => "5v5",
    };
    let band = if g.data.game_state == GameState::IN_GAME {
        let board = BOARDS.lock().unwrap().get(&g.id()).cloned();
        format!("{format}  {}", board.as_deref().unwrap_or("In progress"))
    } else {
        let players = g.members.iter().filter(|m| m.player.observer().is_none()).count();
        format!("{format}  {players}/{}", capacity(g))
    };
    // Each new label once (the rigs check the rooms' counts by it).
    static SHOWN: LazyLock<Mutex<HashMap<u64, String>>> = LazyLock::new(Default::default);
    let mut shown = SHOWN.lock().unwrap();
    if shown.len() > 4096 {
        shown.clear();
    }
    if shown.get(&g.id()) != Some(&band) {
        log_info!("GameManager", "game {} band '{band}'", g.id());
        shown.insert(g.id(), band.clone());
    }
    band
}

/// The players a game takes (3 on 3: 8).
fn capacity(g: &Game) -> u32 {
    let d = &g.data;
    let caps: u32 = d.slot_capacities.iter().flatten().map(|&c| c as u32).sum();
    let caps = if caps == 0 { d.max_player_capacity as u32 } else { caps };
    if crate::state::games::is_three_on_three(&d.game_attribs) { caps.min(8) } else { caps }
}

/// An open game the list takes: same protocol, in its lobby with room, and every rule the list asks
/// to match exactly (OSDK_matchExact) has the game's value.
/// `members`: a room list's members' account ids, read once per list.
fn matches(cfg: &Config, l: &GameList, g: &Game, members: &HashSet<i64>) -> bool {
    // An observer's lists hold its ticket's game only, in any state (the first entry is the game it walks to).
    if let Some(t) = l.player.observer() {
        return g.id() == t.game_id;
    }
    // A room's list: every game a member is in, but an invite-only one (Create Game Session's
    // Private), which only the players in it see.
    if l.room != 0 {
        // A match in progress made from this room (its OSDK_roomId): its players left the room when
        // it started, so no member is in it, yet it can be watched and, with open positions, joined
        // (documentation/online/mid-match-join.md). Its settings are never OpenToBrowsing then;
        // spectatable goes by the lobby's (a private one is out).
        if g.data.game_state == GameState::IN_GAME && g.attr("OSDK_roomId") == Some(l.room.to_string().as_str())
            && observers::spectatable(cfg, g) {
            return true;
        }
        if g.data.game_settings.0 & GameSettings::OpenToBrowsing.0 == 0 && !g.has(&l.player) {
            return false;
        }
        return g.members.iter().any(|m| members.contains(&m.player.id()));
    }
    // C8: a match in progress that takes spectators is listed too; joining it watches it.
    let watchable = g.data.game_state == GameState::IN_GAME && observers::spectatable(cfg, g);
    if !watchable && (!lobby(g.data.game_state) || !g.has_space()) {
        return false;
    }
    let want = l.req.game_protocol_version_string.as_deref().unwrap_or("");
    if !want.is_empty() && Some(want) != g.data.game_protocol_version_string.as_deref() {
        return false;
    }
    l.req.list_criteria.generic_rule_prefs_list.iter().flatten().all(|r| {
        let (Some(name), Some(values)) = (&r.rule_name, r.desired_values.as_ref().filter(|v| !v.is_empty())) else { return true };
        if r.min_fit_threshold_name.as_deref() != Some("OSDK_matchExact") {
            return true;
        }
        let have = normal(name, g.attr(name).unwrap_or(""));
        values.iter().any(|v| normal(name, v) == have)
    })
}

fn matching(cfg: &Config, gm: &Gm, l: &GameList) -> Vec<u64> {
    let members: HashSet<i64> = if l.room != 0 && l.player.observer().is_none() {
        crate::components::rooms::players_of(l.room).iter().map(|p| p.id()).collect()
    } else {
        HashSet::new()
    };
    let games = gm.games.values().filter(|g| matches(cfg, l, g, &members)).map(Game::id);
    if l.room != 0 { games.collect() } else { games.take(l.req.list_capacity.max(1) as usize).collect() }
}

/// A Team Play game (mode 3 or 5) is labelled for the lobby rooms (`band`); C9: a
/// match in progress that takes spectators is marked RSLIVE, with RSMODE and RSWCH.
fn listed_attributes(cfg: &Config, g: &Game) -> Option<Vec<(String, String)>> {
    let mut a = g.data.game_attribs.clone();
    if matches!(g.attr("OSDK_gameMode"), Some("3" | "5")) && g.attr("band").is_none() {
        set_attr(a.get_or_insert_with(Vec::new), "band", band(g));
    }
    if g.data.game_state == GameState::IN_GAME && observers::spectatable(cfg, g) {
        let m = a.get_or_insert_with(Vec::new);
        set_attr(m, "RSLIVE", "1".into());
        set_attr(m, "RSMODE", observers::mode(g).into());
        set_attr(m, "RSGID", g.id().to_string()); // the game's Spectate names it (spectate_ui_assets.inc)
        set_attr(m, "RSWCH", g.observers.len().to_string());
        // A match that takes joins (RSMID "1") shows how many positions are open now (RSNOPEN;
        // "0": full, it can only be watched) and which (RSOPEN, "H:LW,A:G"). Not before the
        // game's first lineup reached the server: nothing is known to be open yet.
        if crate::state::midmatch_flow::takes_joins_cfg(cfg, g) && g.mid.lineup_known() {
            set_attr(m, "RSMID", "1".into());
            set_attr(m, "RSNOPEN", g.mid.open_count().to_string());
            let open = g.mid.vacant_text();
            if !open.is_empty() {
                set_attr(m, "RSOPEN", open);
            }
        }
    }
    a
}

fn browser_data(cfg: &Config, g: &Game, fit: u32) -> GameBrowserMatchData {
    let d = &g.data;
    GameBrowserMatchData {
        fit_score: fit,
        game_data: GameBrowserGameData {
            admin_player_list: d.admin_player_list.clone(),
            entry_criteria_map: d.entry_criteria_map.clone(),
            game_attribs: listed_attributes(cfg, g),
            game_id: d.game_id,
            game_name: d.game_name.clone(),
            game_protocol_version_string: d.game_protocol_version_string.clone(),
            game_roster: Some(g.members.iter().map(|m| GameBrowserPlayerData {
                account_locale: m.entry.account_locale,
                external_id: m.entry.external_id,
                player_attribs: m.entry.player_attribs.clone(),
                player_id: m.entry.player_id,
                player_name: m.entry.player_name.clone(),
                player_state: m.entry.player_state,
                team_index: m.entry.team_index,
            }).chain(g.joiners().map(|p| GameBrowserPlayerData {
                account_locale: p.user.account_locale,
                player_id: p.user.blaze_id,
                player_name: Some(p.name.clone()),
                ..Default::default()
            })).collect()),
            // A match in progress closes itself to browsing and joining; listed for watching or a
            // mid-match join, it shows its lobby's settings (the room screen's Join Game Session
            // refused it as "no longer available" before asking Blaze: run r54; C# had this).
            game_settings: if d.game_state == GameState::IN_GAME && observers::spectatable(cfg, g) { g.lobby_settings } else { d.game_settings },
            game_state: d.game_state,
            host_id: d.platform_host_info.player_id,
            host_network_address_list: d.host_network_address_list.clone(),
            network_topology: d.network_topology,
            persisted_game_id: d.persisted_game_id.clone(),
            ping_site_alias: d.ping_site_alias.clone(),
            player_counts: Some(vec![g.humans().count() as u16]),
            presence_mode: d.presence_mode,
            queue_capacity: d.queue_capacity,
            // C# fills the count with the capacity.
            queue_count: d.queue_capacity,
            slot_capacities: d.slot_capacities.clone().map(|mut caps| {
                if crate::state::games::is_three_on_three(&d.game_attribs) {
                    let mut left = 8;
                    for n in &mut caps { *n = (*n).min(left); left -= *n; }
                }
                caps
            }),
            voip_topology: VoipTopology::VOIP_DISABLED,
            ..Default::default()
        },
    }
}

/// One update: the games now on the list, and those that left it. `cache`: one pass's entries by
/// game and fit score, shared by every list that shows the game.
fn send(cfg: &Config, gm: &mut Gm, list: u32, games: Vec<u64>, cache: &mut HashMap<(u64, u32), GameBrowserMatchData>) {
    let Gm { lists, games: all, .. } = gm;
    let Some(l) = lists.get_mut(&list) else { return };
    let games: Vec<&Game> = games.iter().filter_map(|id| all.get(id)).collect();
    let now: HashSet<u64> = games.iter().map(|g| g.id()).collect();
    let removed: Vec<u64> = l.sent.iter().filter(|id| !now.contains(id)).copied().collect();
    l.sent = now;
    let best = l.player.ext.lock().unwrap().best_ping_site_alias.clone();
    let updated = games.iter().map(|g| {
        let fit = if g.data.ping_site_alias == best { 10 } else { 1 };
        cache.entry((g.id(), fit)).or_insert_with(|| browser_data(cfg, g, fit)).clone()
    }).collect();
    notify(&l.player, N_GAME_LIST_UPDATE, &NotifyGameListUpdate {
        is_final_update: 1, list_id: list, removed_game_list: Some(removed), updated_games: Some(updated),
    }, true);
}

/// A new list (past 16 of the player's the oldest goes) with the games it takes now; they follow
/// the answer `after` it, as one final update.
fn subscribe(srv: &Arc<Server>, p: &Arc<Player>, req: GetGameListRequest, room: u64, after: Duration) -> (u32, Vec<u64>) {
    let mut gm = srv.gm.lock().unwrap();
    gm.last_list += 1;
    let id = gm.last_list;
    let own: Vec<u32> = gm.lists.values().filter(|l| Arc::ptr_eq(&l.player, p)).map(|l| l.id).collect();
    for old in own.iter().take((own.len() + 1).saturating_sub(MAX_LISTS_PER_PLAYER)) {
        gm.lists.remove(old);
    }
    let list = GameList { id, player: p.clone(), req, sent: HashSet::new(), room };
    let games = matching(&srv.cfg, &gm, &list);
    gm.lists.insert(id, list);
    let (srv2, sent) = (srv.clone(), games.clone());
    tokio::spawn(async move {
        tokio::time::sleep(after).await;
        send(&srv2.cfg, &mut srv2.gm.lock().unwrap(), id, sent, &mut HashMap::new());
    });
    (id, games)
}

fn answer(id: u32, games: &[u64]) -> Answer {
    Ok(GetGameListResponse { list_id: id, max_possible_fit_score: 10, number_of_games_to_be_downloaded: games.len() as u32 }.to_struct())
}

pub fn get_game_list_subscription(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = GetGameListRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let (id, games) = subscribe(srv, &p, r, 0, Duration::from_millis(50));
    log_debug!("GameManager", "{}: game list {id}: {} games", p.name, games.len());
    answer(id, &games)
}

/// A lobby room's game list (C# answers it outside GameManager, in ZamboniCoreServer: the SDK gives
/// the command no response type, the game wants a GetGameListResponse).
pub fn get_user_set_game_list_subscription(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = GetUserSetGameListSubscriptionRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let set = r.user_set_id;
    let room = if set.ty.component == crate::components::rooms::ROOMS { set.id as u64 } else { u64::MAX };
    let (id, games) = subscribe(srv, &p, GetGameListRequest::default(), room, Duration::from_millis(100));
    log_info!("GameManager", "{}: game list {id} of user set {}/{}:{}: {} games", p.name, set.ty.component, set.ty.ty, set.id, games.len());
    answer(id, &games)
}

pub fn destroy_game_list(srv: &Server, conn: &Conn, req: &Struct) -> Answer {
    let r = DestroyGameListRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    // Only the caller's own list: ids count up from 1, so anyone could stop everyone's lists.
    if gm.lists.get(&r.list_id).is_some_and(|l| Arc::ptr_eq(&l.player, &p)) {
        gm.lists.remove(&r.list_id);
    }
    Ok(Struct::new())
}

fn connected(p: &Player) -> bool {
    p.conn.is_open()
}

/// The lobby pass: changes within 100 ms share one.
pub async fn run(srv: Arc<Server>) {
    loop {
        srv.lobby.notified().await;
        tokio::time::sleep(Duration::from_millis(100)).await;
        let mut gm = srv.gm.lock().unwrap();
        gm.lists.retain(|_, l| connected(&l.player));
        let mut cache = HashMap::new();
        let ids: Vec<u32> = gm.lists.keys().copied().collect();
        for id in ids {
            let games = matching(&srv.cfg, &gm, &gm.lists[&id]);
            send(&srv.cfg, &mut gm, id, games, &mut cache);
        }
        // The open positions and held claims inside each match too; only changed values are sent.
        for g in gm.games.values_mut() {
            crate::state::midmatch_flow::push_seats(&srv, g);
        }
    }
}
