//! Presence to the match server (C# `Presence.cs`): every 5 s when it changed or a match is on, else every 20 s,
//! `{players, rooms, games, slot, draining}`: each signed-in player's status ("In menus",
//! "Queue: Ranked", "Lobby: Team Play", "Playing Versus"), the lobby rooms with who is in them,
//! and the games going on (an EASHL club game's players grouped by club, with the database on).
//! The answer's `outdated` and `banned` names are kept and those players signed out, unless they are
//! playing; its `chat_muted` names (and the banned) get no game chat through (messaging.rs).
//! Its `boards` (each match's period and clock) go on the lobby rooms' rows (game_lists.rs `band`).

use std::collections::{BTreeMap, HashMap};
use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::time::{Duration, Instant};

use blaze_proto::types::{DisconnectReason, GameSettings, GameState, UserSessionDisconnectReason};
use serde_json::{json, Value as Json};

use crate::components::matchmaking::{club_three_on_three, rule};
use crate::links::matchserver;
use crate::log::{log_info, log_warn};
use crate::state::games::Gm;
use crate::state::{Player, Server, NOTIFY_USER_SESSION_DISCONNECTED, USER_SESSIONS};

const RESEND: Duration = Duration::from_secs(20);
/// A club game's grouping (two database reads) is reused this long while its players stay the same.
const CLUB_GROUPS_FOR: Duration = Duration::from_secs(60);

/// A search's or a game's mode. A game's Drop-In says its format (Skaters); a search's says none. A
/// club game and its search say 3v3; "EASHL Club" alone is 5v5.
fn mode_name(mode: &str, club_rules: &str, ranked: bool, skaters: Option<&str>) -> &'static str {
    match mode {
        "1" => if ranked { "Ranked" } else { "Versus" },
        "3" if club_rules.is_empty() || club_rules == "abstain" => "Team Play",
        "3" => match skaters {
            None => "EASHL Drop-In",
            Some("33") if club_rules == "1" => "EASHL Drop-In (Arcade Threes)",
            Some("3") => "EASHL Drop-In (3v3)",
            Some(_) => "EASHL Drop-In (5v5)",
        },
        "5" if skaters == Some("3") => "EASHL Club (3v3)",
        "5" => "EASHL Club",
        "6" => "HUT",
        _ => "Online",
    }
}

/// A game's mode, as the website and the webhook's events name it.
pub fn mode_of(g: &crate::state::games::Game) -> &'static str {
    mode_name(g.attr("OSDK_gameMode").unwrap_or(""), g.attr("ClubRules").unwrap_or(""), g.is_ranked(), Some(g.attr("Skaters").unwrap_or("")))
}

pub fn status_of(gm: &Gm, p: &Player) -> String {
    if let Some(q) = gm.queued(p) {
        let ranked = q.req.game_settings.0 & GameSettings::Ranked.0 != 0;
        let skaters = club_three_on_three(&q.req).then_some("3");
        return format!("Queue: {}", mode_name(&rule(&q.req, "OSDK_gameMode"), &rule(&q.req, "ClubRules"), ranked, skaters));
    }
    if let Some(g) = gm.playing_in(p).and_then(|id| gm.games.get(&id)) {
        let mode = mode_name(g.attr("OSDK_gameMode").unwrap_or(""), g.attr("ClubRules").unwrap_or(""), g.is_ranked(), Some(g.attr("Skaters").unwrap_or("")));
        return if g.data.game_state == GameState::IN_GAME { format!("Playing {mode}") } else { format!("Lobby: {mode}") };
    }
    "In menus".to_string()
}

/// An EASHL club game's named players (id, name), for grouping by club.
fn club_games(gm: &Gm) -> Vec<(u64, Vec<(i64, String)>)> {
    gm.games.values().filter(|g| g.attr("OSDK_gameMode") == Some("5")).map(|g| (g.id(), g.members.iter()
        .filter_map(|m| m.entry.player_name.clone().filter(|n| !n.is_empty()).map(|n| (m.entry.player_id, n))).collect::<Vec<_>>()))
        .filter(|(_, p)| !p.is_empty()).collect()
}

/// The players by club, clubs first by id, then those in none; each club's players by name.
async fn club_groups(db: &crate::db::Db, players: &[(i64, String)]) -> Result<Json, String> {
    let ids: Vec<i64> = players.iter().map(|(id, _)| *id).collect();
    let member: HashMap<i64, u32> = db.members_of(&ids).await.map_err(|e| e.to_string())?.into_iter().map(|m| (m.user_id, m.club_id)).collect();
    let mut clubs: Vec<u32> = member.values().copied().collect();
    clubs.sort_unstable();
    clubs.dedup();
    let names: HashMap<u32, String> = db.clubs(&clubs).await.map_err(|e| e.to_string())?.into_iter().map(|c| (c.id, c.name)).collect();
    let mut groups: BTreeMap<(bool, u32), Vec<&str>> = BTreeMap::new();
    for (id, name) in players {
        let club = member.get(id).copied().unwrap_or(0);
        groups.entry((club == 0, club)).or_default().push(name);
    }
    Ok(Json::Array(groups.into_iter().map(|((_, club), mut names_in)| {
        names_in.sort_by_key(|n| n.to_lowercase());
        json!({"name": if club == 0 { "" } else { names.get(&club).map_or("", String::as_str) }, "players": names_in})
    }).collect()))
}

/// The games going on, for the website.
fn games(srv: &Server, gm: &Gm) -> Vec<Json> {
    gm.games.values().filter_map(|g| {
        // With those who came in during the match: a match whose starters have all left goes on, and is joined.
        let mut players: Vec<&str> = g.members.iter().filter_map(|m| m.entry.player_name.as_deref())
            .chain(g.joiners().map(|p| p.name.as_str())).filter(|n| !n.is_empty()).collect();
        if players.is_empty() {
            return None;
        }
        players.sort_by_key(|n| n.to_lowercase());
        // Who plays where, from the lineup at the last faceoff. Without Club Rules an entry is only the join order.
        let club_rules = g.attr("ClubRules") == Some("1");
        let seats: serde_json::Map<String, Json> = g.mid.held().filter_map(|(id, seat)| {
            let name = g.humans().find(|p| p.id() == id)?.name.clone();
            let side = if seat.team == 0 { "home" } else { "away" };
            Some((name, json!({"side": side, "position": club_rules.then(|| format!("{:?}", seat.seat))})))
        }).collect();
        let d = &g.data;
        let caps: u32 = d.slot_capacities.iter().flatten().map(|&c| c as u32).sum();
        Some(json!({
            "id": d.game_id.to_string(),
            "mode": mode_name(g.attr("OSDK_gameMode").unwrap_or(""), g.attr("ClubRules").unwrap_or(""), g.is_ranked(), Some(g.attr("Skaters").unwrap_or(""))),
            "playing": d.game_state == GameState::IN_GAME,
            "minutes": g.in_game_since.map_or(0, |t| t.elapsed().as_secs() / 60),
            "capacity": if super::games::arcade_drop_in(&d.game_attribs) { g.player_capacity() as u32 }
                else if d.slot_capacities.as_ref().is_some_and(|c| !c.is_empty()) { caps } else { d.max_player_capacity as u32 },
            "players": players,
            "clubs": null,
            "seats": seats,
            "join": super::midmatch_flow::join_info(srv, g),
        }))
    }).collect()
}

/// A match's open or held positions changed: the lobby lists hear of it now, not at the next tick.
pub static SEATS_CHANGED: tokio::sync::Notify = tokio::sync::Notify::const_new();

pub async fn run(srv: Arc<Server>) {
    if srv.cfg.match_server_url.is_empty() || srv.cfg.match_server_key.is_empty() {
        return;
    }
    let mut last = String::new();
    let mut last_at: Option<Instant> = None;
    let mut club_cache: HashMap<u64, (String, Instant, Json)> = HashMap::new();
    let mut tick = tokio::time::interval(Duration::from_secs(5));
    tick.tick().await;
    loop {
        tokio::select! {
            _ = tick.tick() => {}
            _ = SEATS_CHANGED.notified() => {}
        }
        let (mut body, club) = {
            let gm = srv.gm.lock().unwrap();
            // Observers are no players.
            let players: BTreeMap<String, String> = srv.players().iter()
                .filter(|p| !p.name.is_empty() && !p.name.starts_with('@'))
                .map(|p| (p.name.clone(), status_of(&gm, p))).collect();
            (json!({"players": players, "rooms": crate::components::rooms::presence_snapshot(), "games": games(&srv, &gm), "slot": srv.cfg.slot,
                "draining": srv.draining.load(Ordering::SeqCst)}), club_games(&gm))
        };
        if let Some(db) = &srv.db {
            club_cache.retain(|id, _| club.iter().any(|(g, _)| g == id));
            for (game, players) in club {
                let mut key: Vec<String> = players.iter().map(|(id, n)| format!("{id}:{n}")).collect();
                key.sort();
                let key = key.join(",");
                let groups = match club_cache.get(&game) {
                    Some((k, at, g)) if *k == key && at.elapsed() < CLUB_GROUPS_FOR => Some(g.clone()),
                    _ => match club_groups(db, &players).await {
                        Ok(g) => {
                            club_cache.insert(game, (key, Instant::now(), g.clone()));
                            Some(g)
                        }
                        Err(e) => {
                            log_warn!("Presence", "presence: clubs of game {game} not read: {e}");
                            None
                        }
                    },
                };
                if let (Some(g), Some(entry)) = (groups, body["games"].as_array_mut().and_then(|a| a.iter_mut().find(|x| x["id"] == game.to_string()))) {
                    entry["clubs"] = g;
                }
            }
        }
        // A match's clock in the lobby rooms comes back in the answer: every 5 s while one is on.
        let playing = body["games"].as_array().is_some_and(|a| a.iter().any(|g| g["playing"] == true));
        let body = body.to_string();
        if !playing && body == last && last_at.is_some_and(|t| t.elapsed() < RESEND) {
            continue;
        }
        match matchserver::post_presence(&srv.cfg, body.clone()).await {
            Ok(reply) => {
                last = body;
                last_at = Some(Instant::now());
                listed(&srv, &reply);
            }
            Err(e) => log_warn!("Presence", "presence not sent: {e}"),
        }
    }
}

/// The names under `key` in the presence answer (upper-cased); anything but a list of names is
/// nobody, so an older match server without the key mutes and bans nobody.
fn names(reply: &Json, key: &str) -> Vec<String> {
    reply.get(key).and_then(Json::as_array)
        .map(|a| a.iter().filter_map(|x| x.as_str()).filter(|s| !s.is_empty()).map(String::from).collect())
        .unwrap_or_default()
}

/// Slots.SetOutdated, Moderation.Set and Presence.SignOutListed. Each outdated or banned player
/// signed in and not playing is told "signed out" (the game leaves online), then disconnected 2 s
/// later; one playing goes once its match ends. The match server refuses their next sign-in.
fn listed(srv: &Arc<Server>, reply: &str) {
    let reply = serde_json::from_str::<Json>(reply).unwrap_or(Json::Null);
    let upper = |v: &[String]| v.iter().map(|n| n.to_uppercase()).collect::<std::collections::HashSet<_>>();
    let outdated = names(&reply, "outdated");
    let banned = names(&reply, "banned");
    *srv.outdated.lock().unwrap() = upper(&outdated);
    *srv.chat_muted.lock().unwrap() = upper(&names(&reply, "chat_muted"));
    let boards = reply.get("boards").and_then(Json::as_object).map(|b| b.iter()
        .filter_map(|(id, text)| Some((id.parse::<u64>().ok()?, text.as_str()?.chars().take(16).collect::<String>())))
        .collect()).unwrap_or_default();
    crate::components::game_lists::set_boards(srv, boards);
    let banned_upper = upper(&banned);
    *srv.banned.lock().unwrap() = banned_upper.clone();
    let mut seen = std::collections::HashSet::new();
    for name in banned.into_iter().chain(outdated) {
        if !seen.insert(name.to_uppercase()) {
            continue;
        }
        let Some(p) = srv.player_by_name(&name) else { continue };
        let playing = {
            let gm = srv.gm.lock().unwrap();
            gm.playing_in(&p).and_then(|id| gm.games.get(&id)).is_some_and(|g| g.data.game_state == GameState::IN_GAME)
        };
        if playing {
            continue;
        }
        let why = if banned_upper.contains(&name.to_uppercase()) { "the account is banned" } else { "a newer release of RinkSide is out" };
        log_info!("Presence", "{name}: signed out, {why}");
        tokio::spawn(async move {
            let why = UserSessionDisconnectReason { disconnect_reason: DisconnectReason::DUPLICATE_LOGIN };
            p.conn.notify(USER_SESSIONS, NOTIFY_USER_SESSION_DISCONNECTED, &why, true);
            tokio::time::sleep(Duration::from_secs(2)).await;
            p.conn.close();
        });
    }
}
