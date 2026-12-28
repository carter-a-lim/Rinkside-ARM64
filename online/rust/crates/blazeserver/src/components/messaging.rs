//! MessagingComponent (15): the game's text chat and the club room's control messages (C#
//! `Components/Blaze/MessagingComponent.cs`). A line goes to the sender's game, a lobby room, or
//! the users it names; never stored, its text never logged (it does go to the match server's
//! Discord webhook feed, state/events.rs, which only the webhook keeps). Chat is held to one line per 400 ms and 200
//! characters. A playgroup or room hears only from its own members (C# let anyone message any of
//! them). Vote kick lines ('vkck') go to vote_kick.rs and forfeit lines ('frft') to forfeit_vote.rs, never to anyone. A spectator
//! reads its match's chat and writes in it as "(Spectator) <name>"; nothing else it sends reaches anyone. A chat line from a player an admin muted or banned (the match server's
//! Moderation, through the presence answer) goes to no one; they get a RinkSide line saying so, at
//! most every 30 s.

use std::collections::HashMap;
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use blaze_proto::tdf::{ObjectId, ObjectType};
use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::log::{log_debug, log_info};
use crate::net::dispatch::Answer;
use crate::net::Conn;
use crate::state::{Player, Server, USER_SESSIONS};

const MESSAGING: u16 = 15;
const NOTIFY_MESSAGE: u16 = 1;
const CHAT: u32 = 0x67636874; // 'gcht'
const CONTROL: u32 = 0x7063746C; // 'pctl'
const VOTE_KICK: u32 = 0x766B636B; // 'vkck'
const TEXT: u32 = 0xFF02;
/// The sender asks for its own copy.
const ECHO: u32 = 2;
const MAX_TEXT: usize = 200;
const MIN_INTERVAL: Duration = Duration::from_millis(400);
const PLAYGROUPS: u16 = 6;
const ROOMS: u16 = 21;

static NEXT_ID: AtomicU32 = AtomicU32::new(0);
/// Account id -> its last chat line (C# keeps them for the process's life; so does this).
// ponytail: one entry per player who ever chatted; prune at sign-out if the map ever matters.
static LAST_SENT: Mutex<Option<HashMap<i64, Instant>>> = Mutex::new(None);
/// Account id -> when it was last told its chat is muted (Moderation.ShouldNotify).
static LAST_NOTICE: Mutex<Option<HashMap<i64, Instant>>> = Mutex::new(None);
const NOTICE_EVERY: Duration = Duration::from_secs(30);
pub const MUTED_NOTICE: &str = "You are muted by an admin: your messages are not sent.";

/// A chat line from "RinkSide" to one player (the game shows it in the game room).
pub fn notice(to: &Player, text: &str) {
    let message = ChatServerMessage {
        message_id: NEXT_ID.fetch_add(1, Ordering::Relaxed).wrapping_add(1),
        payload: ChatClientMessage {
            r#type: CHAT,
            attr_map: Some(vec![(TEXT, text.to_string())]),
            target_ids: Some(vec![]),
            ..Default::default()
        },
        source: ObjectId { ty: ObjectType { component: USER_SESSIONS, ty: 1 }, id: 0 },
        source_name: Some("RinkSide".into()),
        timestamp: crate::state::games::now_s() as u32,
        ..Default::default()
    };
    to.conn.notify(MESSAGING, NOTIFY_MESSAGE, &message, false);
}

/// Where a chat line goes, for the webhook's events: a game (with its mode), a lobby room or a
/// club lobby (playgroup), and its id. Takes the game lock: call it without.
fn place_of(srv: &Server, r: &ChatClientMessage, sender: &Player) -> (&'static str, u64, &'static str) {
    let first = r.target_ids.iter().flatten().next().copied().unwrap_or(0);
    match r.target_type.component {
        PLAYGROUPS => ("club", first, ""),
        ROOMS => ("room", first, ""),
        _ => {
            let gm = srv.gm.lock().unwrap();
            match gm.playing_in(sender).or_else(|| gm.watched_by(sender)).and_then(|g| gm.games.get(&g)) {
                Some(g) => ("game", g.id(), crate::state::presence::mode_of(g)),
                None => ("game", 0, ""),
            }
        }
    }
}

fn chat_event(srv: &Server, sender: &Player, place: (&str, u64, &str), text: &str, blocked: Option<&str>) {
    let (place, target, mode) = place;
    crate::state::events::push(srv, serde_json::json!({
        "kind": "chat", "name": sender.name, "xuid": sender.user.external_id, "where": place, "target": target,
        "mode": mode, "text": text, "blocked": blocked,
    }));
}

// The host asks for an absolute format. Serialize with joins and the
// close-for-lineups settings change, and never trust a roster from the UI.
fn format_request(srv: &Server, sender: &Player, text: &str) {
    use crate::state::games::{self, set_attr};
    let mut gm = srv.gm.lock().unwrap();
    let Some(id) = gm.game_of(sender) else { return };
    let Some(g) = gm.games.get_mut(&id) else { return };
    if !g.has(sender) || g.slots() != 12 || g.matchmade || !games::lobby(g.data.game_state)
        || g.attr("OSDK_gameMode") != Some("3") || g.attr("ClubRules") != Some("1")
        || !matches!(g.attr("Skaters"), Some("3" | "5"))
        || g.data.game_settings.0 & (GameSettings::OpenToInvites.0 | GameSettings::OpenToBrowsing.0
            | GameSettings::OpenToJoinByPlayer.0 | GameSettings::OpenToMatchmaking.0) == 0 {
        return;
    }
    let host = g.data.platform_host_info.player_id == sender.user.blaze_id;
    if text == "board" {
        g.format_clients.insert(sender.conn.id);
        let role = if host { "host" } else { "guest" };
        games::notify(sender, games::N_GAME_ATTRIB_CHANGE, &NotifyGameAttribChange {
            game_id: id as u32, game_attribs: Some(vec![("RSFmt".into(), role.into())]),
        }, false);
        return;
    }
    if !host || !matches!(text, "3" | "5") || g.attr("Skaters") == Some(text) { return; }
    if text == "3" && g.members.len() > 8 {
        notice(sender, "3v3 needs eight players or fewer.");
        return;
    }
    if g.members.iter().any(|m| !g.format_clients.contains(&m.player.conn.id)) {
        notice(sender, "All players must reach Side Select with an updated client first.");
        return;
    }
    if g.last_format.is_some_and(|t| t.elapsed() < Duration::from_secs(4)) {
        notice(sender, "Wait for the last format change to finish.");
        return;
    }
    g.last_format = Some(Instant::now());
    set_attr(g.data.game_attribs.get_or_insert_with(Vec::new), "Skaters", text.into());
    let update = NotifyGameAttribChange {
        game_id: id as u32, game_attribs: Some(vec![("Skaters".into(), text.into())]),
    };
    for p in g.watchers() {
        games::notify(p, games::N_GAME_ATTRIB_CHANGE, &update, false);
    }
    log_info!("GameManager", "game {id}: host switched to {text}v{text}, {} players", g.members.len());
}

pub fn send_message(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let mut r = ChatClientMessage::from_struct(req)?;
    let id = NEXT_ID.fetch_add(1, Ordering::Relaxed).wrapping_add(1);
    let response = SendMessageResponse { message_id: id, message_ids: Some(vec![id]) }.to_struct();
    let targets = || r.target_ids.iter().flatten().map(u64::to_string).collect::<Vec<_>>().join(",");
    log_debug!("MessagingComponent", "message: type {:08X} flags {:X} to {:X}/{} [{}]", r.r#type, r.flags, r.target_type.component, r.target_type.ty, targets());
    let Some(sender) = srv.player_of(conn) else { return Ok(response) };
    // One who came in during the match plays in it as the others do; an observer only watches.
    let observer = sender.observer().is_some() && srv.gm.lock().unwrap().playing_in(&sender).is_none();
    // A chat line, for the webhook.
    let logged = (r.r#type == CHAT).then(|| place_of(srv, &r, &sender));
    if r.r#type == CONTROL {
        let attrs: Vec<String> = r.attr_map.iter().flatten().map(|(k, v)| format!("{k:X}={v}")).collect();
        log_info!("MessagingComponent", "room control from {} to {:X}/{} [{}]: {}", sender.name, r.target_type.component, r.target_type.ty, targets(), attrs.join(" "));
    }
    let Some(attrs) = r.attr_map.as_mut() else { return Ok(response) };
    // Security fix 11: nothing an observer sends reaches anyone else but its lines in the match's chat.
    let spectator_line = observer && r.r#type == CHAT && !matches!(r.target_type.component, PLAYGROUPS | ROOMS);
    if observer && !spectator_line && r.flags & ECHO == 0 {
        return Ok(response);
    }
    if r.r#type == crate::state::private_roster::CONTROL {
        if !observer {
            if let (Some(id), Some((_, text))) = (r.target_ids.iter().flatten().next(), attrs.iter().find(|(k, _)| *k == TEXT)) {
                crate::state::private_roster::request(srv, &sender, *id, text);
            }
        }
        return Ok(response);
    }
    if r.r#type == 0x72666D74 { // 'rfmt', Side Select only
        if !observer {
            if let Some((_, text)) = attrs.iter().find(|(k, _)| *k == TEXT) {
                format_request(srv, &sender, text);
            }
        }
        return Ok(response);
    }
    // Vote kick: for the server only, never passed on.
    if r.r#type == VOTE_KICK {
        // A banned player calls no votes; a chat-muted one still may.
        if !observer && !srv.is_banned(&sender.name) {
            let text = attrs.iter().find(|(k, _)| *k == TEXT).map(|(_, v)| v.as_str());
            crate::components::vote_kick::received(srv, &sender, text);
        }
        return Ok(response);
    }
    // Forfeit votes (forfeit_vote.rs): for the server only too.
    if r.r#type == crate::components::forfeit_vote::FORFEIT_TYPE {
        if !observer && !srv.is_banned(&sender.name) {
            let text = attrs.iter().find(|(k, _)| *k == TEXT).map(|(_, v)| v.as_str());
            crate::components::forfeit_vote::received(srv, &sender, text);
        }
        return Ok(response);
    }
    // A player away from the controller in an online match (afk_kick.rs): for the server only too.
    if r.r#type == crate::components::afk_kick::AFK_TYPE {
        if !observer {
            let text = attrs.iter().find(|(k, _)| *k == TEXT).map(|(_, v)| v.as_str());
            crate::components::afk_kick::received(srv, &sender, text);
        }
        return Ok(response);
    }
    let me = sender.id();
    if r.r#type == CHAT && srv.is_chat_muted(&sender.name) {
        let now = Instant::now();
        let mut last = LAST_NOTICE.lock().unwrap();
        let last = last.get_or_insert_with(HashMap::new);
        if !last.get(&me).is_some_and(|t| now - *t < NOTICE_EVERY) {
            last.insert(me, now);
            log_info!("MessagingComponent", "{}: game chat not sent, muted by an admin", sender.name);
            notice(&sender, MUTED_NOTICE);
        }
        if let (Some(place), Some(text)) = (logged, attrs.iter().find(|(k, _)| *k == TEXT).map(|(_, v)| v.as_str()).filter(|t| !t.trim().is_empty())) {
            let why = if srv.is_banned(&sender.name) { "banned" } else { "muted by an admin" };
            chat_event(srv, &sender, place, text, Some(why));
        }
        return Ok(response);
    }
    let mut to: Vec<Arc<Player>> = if observer && !spectator_line { vec![sender.clone()] } else { match r.target_type.component {
        // A playgroup's members (EASHL's club lobby: its chat and the 'pctl' lineup messages the
        // room's arbitrator answers), or a lobby room's: only a group or room the sender is in.
        PLAYGROUPS | ROOMS => r.target_ids.iter().flatten().flat_map(|&id| {
            let members = if r.target_type.component == PLAYGROUPS { crate::components::playgroups::players_of(id) } else { crate::components::rooms::players_of(id) };
            if members.iter().any(|p| p.id() == me) { members } else { Vec::new() }
        }).collect(),
        // Users by their ids: a club's alerts to a player.
        USER_SESSIONS if r.r#type != CHAT => r.target_ids.iter().flatten().filter_map(|&u| srv.player_by_id(u as i64)).collect(),
        _ => {
            let gm = srv.gm.lock().unwrap();
            match gm.playing_in(&sender).or_else(|| gm.watched_by(&sender)).and_then(|g| gm.games.get(&g)) {
                Some(g) if r.r#type == CHAT => g.watchers().cloned().collect(),
                Some(g) => g.humans().cloned().collect(),
                None => return Ok(response),
            }
        }
    } };
    if r.flags & ECHO == 0 {
        to.retain(|p| p.id() != me);
    }
    if r.r#type == CHAT {
        let Some(text) = attrs.iter_mut().find(|(k, _)| *k == TEXT).map(|(_, v)| v).filter(|t| !t.trim().is_empty()) else {
            return Ok(response);
        };
        let now = Instant::now();
        let mut last = LAST_SENT.lock().unwrap();
        let last = last.get_or_insert_with(HashMap::new);
        if last.get(&me).is_some_and(|t| now - *t < MIN_INTERVAL) {
            return Ok(response);
        }
        last.insert(me, now);
        if let Some((cut, _)) = text.char_indices().nth(MAX_TEXT) {
            text.truncate(cut);
        }
        if let Some(place) = logged {
            chat_event(srv, &sender, place, text, None);
        }
    }
    // C# holds the attributes in a SortedDictionary.
    attrs.sort_by_key(|(k, _)| *k);
    let message = ChatServerMessage {
        flags: r.flags,
        message_id: id,
        source: ObjectId { ty: ObjectType { component: USER_SESSIONS, ty: 1 }, id: me },
        source_name: Some(if spectator_line { format!("(Spectator) {}", sender.name) } else { sender.name.clone() }),
        timestamp: crate::state::games::now_s() as u32,
        payload: r,
    };
    let mut seen = std::collections::HashSet::new();
    for p in to.into_iter().filter(|p| seen.insert(p.id())) {
        p.conn.notify(MESSAGING, NOTIFY_MESSAGE, &message, false);
    }
    Ok(response)
}

pub fn fetch_messages() -> Answer {
    Ok(FetchMessageResponse::default().to_struct())
}
