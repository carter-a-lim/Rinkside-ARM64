//! Only metadata goes through Blaze. A guest accepts before joining, so reserve their
//! place under the same lock as join and advanceGameState. A connected member stays
//! pending until their game thread confirms the native checksum or they leave.
use std::collections::HashMap;
use std::sync::Arc;
use std::time::{Duration, Instant};

use blaze_proto::types::*;
use super::{games::{self, Game}, observers, Player, Server};

pub const CONTROL: u32 = 0x72737472; // rstr
const TIMEOUT: Duration = Duration::from_secs(100);

#[derive(Default)]
pub struct Session {
    menu: Option<&'static str>,
    live: String,
    version: String,
    // Guest XUID -> synthetic invite id and expiry. None once admitted.
    pending: HashMap<u64, (u64, Option<Instant>)>,
}

pub fn tagged(id: u64) -> bool { id >> 48 == 0x5252 }

pub fn public(settings: GameSettings) -> bool {
    settings.0 & (GameSettings::OpenToBrowsing.0 | GameSettings::OpenToMatchmaking.0 | GameSettings::OpenToJoinByPlayer.0) != 0
}

impl Session {
    pub fn active(&self) -> bool { !self.version.is_empty() }
    pub fn allows(&self, xuid: u64, tag: u64) -> bool {
        self.pending.get(&xuid).is_some_and(|&(key, until)| key == tag && until.is_some_and(|t| t > Instant::now()))
    }
    pub fn loading(&self) -> bool {
        self.pending.values().any(|(_, t)| t.is_none_or(|t| t > Instant::now()))
    }
    pub fn admit(&mut self, xuid: u64, tag: u64) -> bool {
        if !self.active() { return !tagged(tag); }
        if !self.allows(xuid, tag) { return false; }
        self.pending.insert(xuid, (tag, None));
        true
    }
}

fn eligible(g: &Game) -> bool {
    let absent = |k| matches!(g.attr(k), None | Some("" | "0"));
    !g.matchmade && games::lobby(g.data.game_state) && !observers::league(g)
        && absent("ClubIDPractice") && !public(g.lobby_settings)
        && g.data.game_settings.0 & GameSettings::OpenToInvites.0 != 0
        && match g.attr("OSDK_gameMode") {
            Some("1") => absent("OSDK_roomId") && g.slots() == 2,
            // Club rules replace real players with created pros.
            Some("3") => matches!(g.attr("ClubRules"), None | Some("0" | "abstain")),
            _ => false,
        }
}

fn change(g: &mut Game, attrs: Vec<(String, String)>) {
    for (k, v) in &attrs {
        games::set_attr(g.data.game_attribs.get_or_insert_with(Vec::new), k, v.clone());
    }
    let n = NotifyGameAttribChange { game_id: g.id() as u32, game_attribs: Some(attrs) };
    for p in g.watchers() { games::notify(p, games::N_GAME_ATTRIB_CHANGE, &n, false); }
}

// A host can switch a Team Play lobby between public and private, and a
// cancelled invite or departing guest can leave them alone again.
pub fn refresh(g: &mut Game) {
    let Some(previous) = g.roster_save.menu else { return };
    let role = if !eligible(g) { "hidden" }
        else if g.members.len() == 1 && !g.roster_save.loading()
            && g.observers.is_empty() && g.pending_observers.is_empty() { "choose" }
        else { "locked" };
    if role == previous { return; }
    g.roster_save.menu = Some(role);
    if let Some(host) = g.members.iter().find(|m| m.player.user.blaze_id == g.data.platform_host_info.player_id) {
        games::notify(&host.player, games::N_GAME_ATTRIB_CHANGE, &NotifyGameAttribChange {
            game_id: g.id() as u32, game_attribs: Some(vec![("RSHost".into(), role.into())]),
        }, false);
    }
}

fn update(g: &mut Game) {
    let count = g.roster_save.pending.len().to_string();
    crate::log::log_debug!("PrivateRoster", "game {} pending roster loads: {count}", g.id());
    change(g, vec![("RSLoad".into(), count)]);
}

pub fn left(g: &mut Game, xuid: u64) {
    if g.roster_save.pending.remove(&xuid).is_some() { update(g); }
    refresh(g);
}

pub fn request(srv: &Arc<Server>, p: &Player, id: u64, text: &str) {
    let mut gm = srv.gm.lock().unwrap();
    let Some(g) = gm.games.get_mut(&id) else { return };
    if !g.has(p) || !games::lobby(g.data.game_state) { return; }
    let me = p.user.external_id;
    if let Some(version) = text.strip_prefix("ready ") {
        if g.roster_save.active() && version == g.roster_save.version
            && g.roster_save.pending.get(&me).is_some_and(|(_, t)| t.is_none()) {
            left(g, me);
        }
        return;
    }
    if g.data.platform_host_info.player_id != p.user.blaze_id || g.matchmade { return; }
    if text == "board" {
        g.roster_save.menu = Some("hidden");
        refresh(g);
        return;
    }
    if !eligible(g) { return; }
    if text.starts_with("set ") || text == "off" {
        if g.members.len() != 1 || !g.observers.is_empty() || !g.pending_observers.is_empty() || g.roster_save.loading() {
            refresh(g);
            return;
        }
        if !g.roster_save.active() {
            g.roster_save.live = g.attr("OSDK_rosterVersion").unwrap_or_default().to_owned();
        }
        let v = text.strip_prefix("set ").unwrap_or("");
        if text != "off" && (v.is_empty() || v.len() > 63 || !v.bytes().all(|b| b.is_ascii_graphic())) { return; }
        let version = if v.is_empty() { g.roster_save.live.clone() } else { v.to_owned() };
        g.roster_save.version = v.into();
        change(g, vec![("OSDK_rosterVersion".into(), version), ("RSRoster".into(), v.into())]);
    } else if g.roster_save.active() {
        let mut words = text.split_whitespace();
        let (Some(action), Some(xuid), Some(tag)) = (words.next(), words.next().and_then(|s| s.parse::<u64>().ok()),
            words.next().and_then(|s| s.parse::<u64>().ok())) else { return };
        if !tagged(tag) { return; }
        if action == "cancel" {
            if g.roster_save.allows(xuid, tag) { left(g, xuid); }
            return;
        }
        // The native save list can stay open while the guest names a slot.
        // Refresh only an unclaimed reservation for this exact invitation.
        if action == "saving" {
            if g.roster_save.allows(xuid, tag) {
                g.roster_save.pending.insert(xuid, (tag, Some(Instant::now() + TIMEOUT)));
            }
            return;
        }
        if action != "hold" || g.members.iter().any(|m| m.player.user.external_id == xuid)
            || g.roster_save.pending.contains_key(&xuid) || g.members.len() + g.roster_save.pending.len() >= g.slots()
            || !srv.players().iter().any(|guest| guest.user.external_id == xuid) { return; }
        g.roster_save.pending.insert(xuid, (tag, Some(Instant::now() + TIMEOUT)));
        refresh(g);
        update(g);
        // A distinct key for each acceptance so concurrent accepts cannot overwrite an ack.
        games::notify(p, games::N_GAME_ATTRIB_CHANGE, &NotifyGameAttribChange {
            game_id: id as u32, game_attribs: Some(vec![(format!("RH{xuid:x}"), tag.to_string())]),
        }, false);
        let probe = srv.clone();
        tokio::spawn(async move {
            if !probe.cfg.match_server_url.is_empty() {
                let _ = crate::links::matchserver::peer_probe(&probe.cfg, me, xuid).await;
            }
        });
        let srv = srv.clone();
        tokio::spawn(async move {
            let mut delay = TIMEOUT;
            loop {
                tokio::time::sleep(delay).await;
                let mut gm = srv.gm.lock().unwrap();
                let Some(game) = gm.games.get_mut(&id) else { return };
                let Some(&(key, expiry)) = game.roster_save.pending.get(&xuid) else { return };
                if key != tag { return; }
                if let Some(until) = expiry {
                    if let Some(left) = until.checked_duration_since(Instant::now()) {
                        delay = left;
                        continue;
                    }
                    left(game, xuid);
                } else if let Some(guest) = game.members.iter().find(|m| m.player.user.external_id == xuid).map(|m| m.player.clone()) {
                    // Never release the start lock with an unverified member still in the lobby.
                    games::remove(&srv, &mut gm, id, &guest, PlayerRemovedReason::PLAYER_RESERVATION_TIMEOUT, false);
                }
                return;
            }
        });
    }
}
