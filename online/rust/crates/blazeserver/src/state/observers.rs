//! Observers (C# `Observers.cs`; documentation/archive/netcode-research/observer-spec.md): a ticket for one hidden
//! copy that plays a relay-hosted match from the relay's input stream. Its name signs in once, and
//! only from an address that said its relay hello (the relay checks the token, which carries the
//! game, the expiry and the name under the shared key; Blaze checks the address). An in-game
//! spectator (C8) is a signed-in player watching from its own session under '@' + its gamertag.
//!
//! Who may watch which game, the observer's own entry, the RSWCH count and leaving are here too;
//! the GameManager calls that take an observer are in components/game_manager.rs.

use std::collections::{HashMap, HashSet};
use std::net::IpAddr;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use blaze_proto::types::*;
use hmac::{Hmac, Mac};
use sha2::Sha256;

use crate::config::Config;
use crate::links::gameserver;
use crate::log::log_info;
use crate::state::games::{self, attr, joined_reason, notify, set_attr, Game, GameEvent, Gm, Member, Topology};
use crate::state::{Player, Server};

/// A ticket's life.
const LIFETIME_S: i64 = 6 * 3600;
/// An unused ticket holds a place in its game's cap this long: the copy starts and walks its menus.
pub const PENDING_WINDOW: Duration = Duration::from_secs(300);
/// Seconds the relay holds frames back: none, for every game.
pub const DELAY_SECONDS: i32 = 0;
/// RSWCH is pushed at most once a second per game.
const WATCH_PUSH: Duration = Duration::from_secs(1);

pub struct Ticket {
    pub name: String,
    pub token: String,
    pub game_id: u64,
    /// Unix seconds.
    pub expires: i64,
    /// An in-game spectator's: used from the start (its session is signed in already).
    pub spectator: bool,
    used: AtomicBool,
    /// Addresses whose relay hello carried this ticket's token.
    hellos: Mutex<HashSet<IpAddr>>,
    hello_seen: tokio::sync::Notify,
    /// A mid-match joiner's events since the match began, sent once its own join completes.
    pub replay: Mutex<Option<Vec<GameEvent>>>,
    /// The players who started the match and left before this observer's game had loaded it. Its
    /// setup takes the recorded lobby of every starting player, and with one gone from its game it
    /// waited for theirs for ever (rig run w4g 2026-12-21), so it hears of them once loaded.
    held: Mutex<Option<Vec<(i64, PlayerRemovedReason)>>>,
}

impl Ticket {
    /// Tells the observer that a player left, or keeps it for `loaded`.
    pub fn player_left(&self, p: &Player, started: bool, id: i64, reason: PlayerRemovedReason) {
        if started {
            if let Some(held) = self.held.lock().unwrap().as_mut() {
                return held.push((id, reason));
            }
        }
        notify(p, games::N_PLAYER_REMOVED, &NotifyPlayerRemoved {
            game_id: self.game_id, player_id: id, player_removed_reason: reason, player_removed_title_context: 0 }, true);
    }
}

/// The relay starts this observer's match: its game has loaded.
pub fn loaded(g: &Game, name: &str) {
    for o in &g.observers {
        let Some(t) = o.player.observer().filter(|t| t.name == name) else { continue };
        let held = t.held.lock().unwrap().take().unwrap_or_default();
        for (id, reason) in held {
            t.player_left(&o.player, false, id, reason);
        }
    }
}

#[derive(Default)]
pub struct Observers {
    /// By upper-cased name (C# ignores case).
    tickets: Mutex<HashMap<String, Arc<Ticket>>>,
    next: AtomicU32,
    swept_at: Mutex<i64>,
}

/// "<gameId>:<expiryUnix>:<mac>:<name>", mac the first 32 hex characters of
/// HMAC-SHA256(key, "<gameId>:<expiryUnix>:<name>") (ObserverToken.cs, the relay's token.rs).
pub fn token(key: &str, game: u64, expiry: i64, name: &str) -> String {
    let mut m = Hmac::<Sha256>::new_from_slice(key.as_bytes()).expect("any key length");
    m.update(format!("{game}:{expiry}:{name}").as_bytes());
    let mac: String = m.finalize().into_bytes()[..16].iter().map(|b| format!("{b:02x}")).collect();
    format!("{game}:{expiry}:{mac}:{name}")
}

fn normal(ip: IpAddr) -> IpAddr {
    ip.to_canonical()
}

/// One machine's loopback addresses are one sender: a same-PC game signs in from 127.0.0.1 while
/// its stream comes from the address it binds.
fn said(t: &Ticket, from: IpAddr) -> bool {
    let from = normal(from);
    let h = t.hellos.lock().unwrap();
    h.contains(&from) || from.is_loopback() && h.iter().any(IpAddr::is_loopback)
}

impl Observers {
    /// A new ticket: the name given or a fresh "@Observer<n>". A spectator's is used from the start.
    pub fn mint(&self, key: &str, game_id: u64, now: i64, name: Option<String>, spectator: bool) -> Arc<Ticket> {
        let name = name.unwrap_or_else(|| format!("@Observer{}", self.next.fetch_add(1, Ordering::Relaxed) + 1));
        let expires = now + LIFETIME_S;
        let t = Arc::new(Ticket {
            token: token(key, game_id, expires, &name),
            name: name.clone(),
            game_id,
            expires,
            spectator,
            used: AtomicBool::new(spectator),
            hellos: Mutex::default(),
            hello_seen: tokio::sync::Notify::new(),
            replay: Mutex::default(),
            held: Mutex::new(Some(Vec::new())),
        });
        let mut tickets = self.tickets.lock().unwrap();
        // Expired tickets go at most once a minute, not on every mint.
        let mut swept = self.swept_at.lock().unwrap();
        if now - *swept >= 60 {
            *swept = now;
            tickets.retain(|_, t| t.expires > now);
        }
        tickets.insert(name.to_uppercase(), t.clone());
        t
    }

    fn get(&self, name: &str) -> Option<Arc<Ticket>> {
        self.tickets.lock().unwrap().get(&name.to_uppercase()).cloned()
    }

    /// A relay of `game_id` took a hello for this name from this address.
    pub fn note_hello(&self, game_id: u64, name: &str, from: IpAddr) {
        let Some(t) = self.get(name).filter(|t| t.game_id == game_id) else { return };
        t.hellos.lock().unwrap().insert(normal(from));
        t.hello_seen.notify_waiters();
    }

    /// Until this name's first relay hello (or one from this address already), or the limit.
    pub async fn wait_hello(&self, name: &str, from: IpAddr, limit: Duration) {
        let Some(t) = self.get(name) else { return };
        let seen = t.hello_seen.notified();
        tokio::pin!(seen);
        seen.as_mut().enable();
        if said(&t, from) || !t.hellos.lock().unwrap().is_empty() {
            return;
        }
        let _ = tokio::time::timeout(limit, seen).await;
    }

    /// The ticket of an unused, unexpired name whose relay hello came from this address, now used.
    pub fn try_login(&self, name: &str, now: i64, from: IpAddr) -> Option<Arc<Ticket>> {
        let t = self.get(name).filter(|t| t.expires > now && said(t, from))?;
        if t.used.swap(true, Ordering::SeqCst) {
            return None;
        }
        Some(t)
    }
}

/// What the observer's copy walks to reach the match: 1 Versus, 6 HUT, anything else team play.
pub fn mode(g: &Game) -> &'static str {
    match g.attr("OSDK_gameMode") {
        Some("1") => "versus",
        Some("6") => "hut",
        _ => "teamplay",
    }
}

/// A relay with an input stream (a dedicated game server): only its games take observers.
pub fn relay(g: &Game) -> Option<&(String, u16)> {
    g.instance.as_ref().filter(|_| g.topology == Topology::Dedicated)
}

/// The game index an observer gets: the last slot, or 12 (the alias, A2-12) when a player holds it, as
/// in every Versus match and full lobby.
pub fn slot(cfg: &Config, g: &Game) -> u8 {
    let last = g.slots().saturating_sub(1) as u8;
    let held = g.members.iter().any(|m| m.entry.slot_id == last);
    if cfg.observer_alias_slot || held { 12 } else { last }
}

/// A player who left the match and comes back is in its history too: its lobby and their leaving,
/// replayed to a mid-match observer, name that earlier self by an id, name and XUID of its own. Theirs
/// read "you left the game", and their copy did (the match loaded, "lost connection", a black screen).
pub struct Earlier(i64);

impl Earlier {
    pub fn of(p: &Player) -> Earlier {
        Earlier(p.user.blaze_id)
    }

    pub fn id(&self, id: i64) -> i64 {
        if id == self.0 { id ^ 0x4000_0000 } else { id }
    }

    fn entry(&self, e: &ReplicatedGamePlayer) -> ReplicatedGamePlayer {
        let mut e = e.clone();
        if e.player_id == self.0 {
            e.player_id = self.id(self.0);
            e.player_session_id = e.player_id as u32 as u64;
            e.external_id ^= 1 << 40;
            e.player_name = e.player_name.map(|n| format!("-{}", n.chars().take(14).collect::<String>()));
        }
        e
    }

    fn events(&self, events: Vec<GameEvent>) -> Vec<GameEvent> {
        events.into_iter().map(|e| match e {
            GameEvent::StateChanged { from, to, roster } => GameEvent::StateChanged { from, to,
                roster: roster.map(|r| r.iter().map(|p| self.entry(p)).collect()) },
            GameEvent::PlayerJoined(p) => GameEvent::PlayerJoined(self.entry(&p)),
            GameEvent::PlayerLeft(id, reason) => GameEvent::PlayerLeft(self.id(id), reason),
        }).collect()
    }
}

/// Observers in the game plus tickets for it minted lately and not yet signed in.
fn taken(g: &Game) -> usize {
    g.observers.len() + g.pending_observers.values().filter(|m| m.elapsed() < PENDING_WINDOW).count()
}

/// Why a game takes no new observer (the mint's HTTP status), or None when it takes one.
pub fn refusal(cfg: &Config, g: &Game) -> Option<u16> {
    refusal_for(cfg, g, false)
}

/// As `refusal`; `admitted`: the player may join this private or friends' game
/// (join_access::may_join), so its lobby settings do not keep them out.
pub fn refusal_for(cfg: &Config, g: &Game, admitted: bool) -> Option<u16> {
    if g.roster_save.active() { return Some(403); }
    let d = &g.data;
    if !matches!(d.game_state, GameState::INITIALIZING | GameState::PRE_GAME | GameState::IN_GAME) {
        return Some(409);
    }
    // Private or invite-only as the lobby had it. HYPOTHESIS (C#): how the game marks a friend game.
    let open = GameSettings::OpenToBrowsing.0 | GameSettings::OpenToMatchmaking.0 | GameSettings::OpenToJoinByPlayer.0;
    if g.lobby_settings.0 & open == 0 && !admitted {
        return Some(403);
    }
    if taken(g) >= cfg.max_observers_per_game.max(0) as usize {
        return Some(429);
    }
    None
}

/// A match a signed-in player may watch from its own game (C8).
pub fn spectatable(cfg: &Config, g: &Game) -> bool {
    spectatable_for(cfg, g, false)
}

/// Online modes with a match to watch: Versus and GM Connected (1), Team Play (3), EASHL (5) and HUT (6). A HUT
/// team is its owner's cards and a GM Connected one its league's players, which one player's game
/// sends to the relay for the spectators' (relay stream.rs, TEAMS).
pub fn known_teams(g: &Game) -> bool {
    matches!(g.attr("OSDK_gameMode"), Some("1" | "3" | "5" | "6"))
}

/// A match in progress someone may enter as a player: Team Play or EASHL. Never a head-to-head one (Versus, HUT), nor
/// a GM Connected league's, whose players are its members.
pub fn takes_players(g: &Game) -> bool {
    matches!(g.attr("OSDK_gameMode"), Some("3" | "5")) && !league(g)
}

/// A GM Connected league's match.
pub fn league(g: &Game) -> bool {
    !matches!(g.attr("MudCompetitionId"), None | Some("" | "0"))
}

pub fn spectatable_for(cfg: &Config, g: &Game, admitted: bool) -> bool {
    known_teams(g) && !cfg.observer_key.is_empty() && g.data.game_state == GameState::IN_GAME && relay(g).is_some() && refusal_for(cfg, g, admitted).is_none()
}

/// The settings an observer is told: always open (the framework leaves a game it finds locked).
pub fn settings(s: GameSettings) -> GameSettings {
    GameSettings(s.0 | GameSettings::OpenToBrowsing.0 | GameSettings::OpenToMatchmaking.0 | GameSettings::OpenToInvites.0
        | GameSettings::OpenToJoinByPlayer.0)
}

/// ServerGame.AddObserver: the observer joins its ticket's game in the observer slot, its side
/// pinned to the first (_GI "1"). Only it hears of it: one NotifyGameSetup with the players by slot,
/// then itself. Joining a match in progress, it is set up as the lobby was; the events since follow
/// once its own join completes. `connection`: a spectator's relay stream, in its setup only.
pub fn add(srv: &Arc<Server>, gm: &mut Gm, game_id: u64, p: &Arc<Player>, t: &Ticket, connection: &[(&str, String)]) -> Result<(), u32> {
    let g = gm.games.get_mut(&game_id).ok_or(games::GM_ERR_INVALID_GAME_ID)?;
    if relay(g).is_none() {
        return Err(games::GM_ERR_PERMISSION_DENIED);
    }
    let s = slot(&srv.cfg, g);
    // A player there would share the observer's game index.
    if g.members.iter().any(|m| m.entry.slot_id == s) {
        return Err(games::GM_ERR_GAME_FULL);
    }
    let mut entry = games::replicated_player(p, s, game_id, true);
    entry.player_attribs = Some(vec![("_GI".into(), "1".into())]);
    entry.player_name = Some(t.name.clone());
    let mut data = g.data.clone();
    data.game_settings = settings(data.game_settings);
    let a = data.game_attribs.get_or_insert_with(Vec::new);
    for (k, v) in connection {
        set_attr(a, k, v.clone());
    }
    // A match in progress: its game goes straight to the match's loading screen.
    if data.game_state == GameState::IN_GAME {
        set_attr(a, "RSGO", "1".into());
    }
    let replay = Earlier::of(p).events(g.since_lobby());
    let mut roster = g.roster();
    if let Some(GameEvent::StateChanged { from, roster: Some(at_start), .. }) = replay.first() {
        data.game_state = *from;
        roster = at_start.clone();
    }
    roster.sort_by_key(|r| r.slot_id);
    roster.push(entry.clone());
    log_info!("ServerGame", "game {game_id}: observer {} joined in slot {s}{}", p.name, if replay.is_empty() { String::new() } else {
        format!(", set up as {} with {} players and {} events to follow", games::state_name(data.game_state), roster.len() - 1, replay.len())
    });
    *t.replay.lock().unwrap() = Some(replay);
    g.observers.retain(|o| o.player.id() != p.id());
    g.observers.push(Member { player: p.clone(), entry });
    notify(p, games::N_GAME_SETUP, &NotifyGameSetup { game_data: data, game_roster: Some(roster), game_setup_reason: Some(joined_reason()), ..Default::default() }, true);
    watch_count_changed(srv, g);
    Ok(())
}

/// C9: RSWCH, how many watch, as a game attribute every member hears, at most once a second.
pub fn watch_count_changed(srv: &Arc<Server>, g: &mut Game) {
    if std::mem::replace(&mut g.watch_push_pending, true) {
        return;
    }
    let (srv2, id) = (srv.clone(), g.id());
    srv.link.spawn(async move {
        tokio::time::sleep(WATCH_PUSH).await;
        let mut gm = srv2.gm.lock().unwrap();
        let Some(g) = gm.games.get_mut(&id) else { return };
        g.watch_push_pending = false;
        let count = g.observers.len().to_string();
        if attr(&g.data.game_attribs, "RSWCH") == Some(count.as_str()) {
            return;
        }
        set_attr(g.data.game_attribs.get_or_insert_with(Vec::new), "RSWCH", count.clone());
        let change = NotifyGameAttribChange { game_attribs: Some(vec![("RSWCH".into(), count)]), game_id: id as u32 };
        for w in g.watchers() {
            notify(w, games::N_GAME_ATTRIB_CHANGE, &change, false);
        }
    });
}

/// The observer leaves its game: out of the observers, its relay stream closed, and an in-game
/// spectator's session a player's again. False when it was in no game.
pub fn leave(srv: &Arc<Server>, gm: &mut Gm, p: &Arc<Player>) -> bool {
    let Some(t) = p.observer() else { return false };
    let mut was = false;
    if let Some(g) = gm.games.get_mut(&t.game_id) {
        let before = g.observers.len();
        g.observers.retain(|o| o.player.id() != p.id());
        was = g.observers.len() != before;
        if was {
            watch_count_changed(srv, g);
        }
        gameserver::revoke(srv, g.uuid(), &t.name);
        super::midmatch_flow::spectator_left(srv, gm, t.game_id, p.id());
    }
    if t.spectator {
        *p.observer.lock().unwrap() = None;
    }
    was
}
