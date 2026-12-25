//! Joining the match in progress, the moving parts (documentation/online/mid-match-join.md; C#
//! MidMatchFlow.cs); MidMatch keeps the positions and the results. One join at a time goes out:
//! every copy hears who takes which position (the game attribute RSJOIN, "<team>:<lineup
//! entry>:<gamertag>"), and the relay is asked to make the joiner's game a player at the first
//! faceoff after that game says it plays live. The relay answers with the slot it took (joined),
//! or that the join was given up. The copies report their lineup at each faceoff (lineup), which
//! opens and closes positions.

use std::collections::HashMap;
use std::sync::Arc;

use blaze_proto::types::*;

use super::games::{self, attr, notify, set_attr, Game, Gm};
use super::midmatch::{Claim, Leave, MidMatch, SeatId};
use super::observers;
use super::Server;
use crate::links::gameserver;
use crate::log::log_info;

#[derive(Default)]
pub struct Flow {
    /// Whose RSJOIN is out.
    joining: Option<i64>,
    /// Placed by the relay, but no faceoff lineup has shown them in their seat yet: until one does,
    /// RSJOIN stays (a copy that saw it cleared before the slot's first input gives the join up)
    /// and their seat counts as theirs.
    entered: Option<(i64, SeatId)>,
    /// Relay slot -> a joiner in play.
    slots: HashMap<u8, i64>,
}

impl Flow {
    pub fn slot_of(&self, player: i64) -> Option<u8> {
        self.slots.iter().find(|(_, p)| **p == player).map(|(s, _)| *s)
    }
}

/// RINKSIDE_TEST_SEAT=<gamertag>:<position> (rigs, e.g. "Player3:H:RW"): mid-match joins on in
/// any mode, and that player's Watch asks for the position (game_manager::join_game).
pub fn test_seat() -> Option<&'static (String, String)> {
    static V: std::sync::OnceLock<Option<(String, String)>> = std::sync::OnceLock::new();
    V.get_or_init(|| {
        let v = std::env::var("RINKSIDE_TEST_SEAT").ok()?;
        let (name, seat) = v.split_once(':')?;
        (!name.is_empty() && !seat.is_empty()).then(|| (name.to_string(), seat.to_string()))
    }).as_ref()
}

/// Only Team Play and EASHL games (never Versus, HUT or a GM Connected game), position-locked (Club
/// Rules on, 5 on 5 or 3 on 3): the hand-over gives the
/// joiner a lineup entry and its position's skater. On a relay with an input stream.
pub fn takes_joins(srv: &Server, g: &Game) -> bool {
    takes_joins_cfg(&srv.cfg, g)
}

pub fn takes_joins_cfg(cfg: &crate::config::Config, g: &Game) -> bool {
    let test = test_seat().is_some();
    let team_play = observers::takes_players(g);
    !cfg.observer_key.is_empty() && (cfg.mid_match_joins || test) && ((team_play && g.attr("ClubRules") == Some("1")) || test)
        && observers::relay(g).is_some() && host_allows(g)
}

/// Create Session's "Allow Mid-Game Joining" (the game's session_settings.cpp); a client without the row sends nothing: on.
fn host_allows(g: &Game) -> bool {
    g.attr("MidJoins") != Some("0")
}

/// Every position is a human's: nobody comes in (a website Watch still watches).
pub fn full(srv: &Server, g: &Game) -> bool {
    takes_joins(srv, g) && g.mid.lineup_known() && g.mid.vacant().is_empty()
}

/// The game left (or entered) IN_GAME: each match its own record.
pub fn state_changed(srv: &Arc<Server>, g: &mut Game, from: GameState, to: GameState) {
    if to == GameState::IN_GAME && from != GameState::IN_GAME {
        // Rigs only: the match counts as an invite-only (friends) session from here, as a Private
        // session would, which the rig cannot get a second copy into (no room lists it).
        if std::env::var("RINKSIDE_TEST_FRIENDS_ONLY").is_ok_and(|v| v == "1") {
            g.lobby_settings = GameSettings(g.lobby_settings.0 & !(GameSettings::OpenToBrowsing.0
                | GameSettings::OpenToMatchmaking.0 | GameSettings::OpenToJoinByPlayer.0));
            log_info!("MidMatch", "game {}: friends only (RINKSIDE_TEST_FRIENDS_ONLY)", g.id());
        }
        g.mid = MidMatch::new(games::is_three_on_three(&g.data.game_attribs));
        g.flow = Flow::default();
        // Who plays where, for the joins and for a team that empties (walkover.rs), whatever the host allows.
        if takes_joins(srv, g) || matches!(g.attr("OSDK_gameMode"), Some("3" | "5")) {
            let ids: Vec<i64> = g.members.iter().map(|m| m.player.id()).collect();
            g.mid.begin(ids);
        }
    } else if from == GameState::IN_GAME && to != GameState::IN_GAME {
        end_match(srv, g);
    }
}

/// The match is over (it left IN_GAME, or the game is gone): waiting joins are cancelled and each
/// player's part is stored, once.
pub fn end_match(srv: &Arc<Server>, g: &mut Game) {
    let waiting = g.mid.end();
    if !waiting.is_empty() {
        log_info!("MidMatch", "game {}: the match ended with {} joins waiting; cancelled", g.id(), waiting.len());
    }
    if let Some(outcomes) = g.mid.try_settle() {
        super::midmatch_results::save(srv, g.id(), outcomes);
    }
}

/// A club game: only a member of the club that plays for the team may take a seat on it.
fn may_play_for(srv: &Server, g: &Game, player: i64) -> impl Fn(u8) -> bool {
    let club = g.attr("OSDK_gameMode") == Some("5");
    let clubs: Vec<(u8, Vec<i64>)> = if club { (0..2).map(|t| (t, g.mid.players_of(t))).collect() } else { vec![] };
    let of = |p: i64| crate::components::clubs::club_of(srv, p);
    let mine = if club { of(player) } else { None };
    let teams: Vec<u8> = clubs.iter().filter(|(_, ps)| mine.is_some() && ps.iter().any(|p| of(*p) == mine)).map(|(t, _)| *t).collect();
    move |team| !club || teams.contains(&team)
}

/// The claim behind a spectator's request or a join's RSSEAT (move: it replaces its pending claim).
pub fn claim_seat(srv: &Arc<Server>, gm: &mut Gm, id: u64, p: &Arc<super::Player>, seat: SeatId, moving: bool) -> Claim {
    let Some(g) = gm.games.get_mut(&id) else { return Claim::MatchOver };
    let result = if g.data.game_state != GameState::IN_GAME || !takes_joins(srv, g) {
        Claim::MatchOver
    } else if !super::join_access::may_join(srv, g, p) {
        Claim::WrongClub
    } else {
        let mpf = may_play_for(srv, g, p.id());
        if moving { g.mid.move_claim(p.id(), seat, mpf) } else { g.mid.claim(p.id(), seat, mpf) }
    };
    log_info!("MidMatch", "midmatch-join game={id} player={} seat={seat} outcome={result:?}", p.name);
    if result == Claim::Queued {
        next(srv, gm, id);
        srv.lobby_changed();
    }
    result
}

/// The next waiting player's join goes out, unless one is out already; with nobody waiting,
/// RSJOIN is cleared.
pub fn next(srv: &Arc<Server>, gm: &mut Gm, id: u64) {
    loop {
        let Some(g) = gm.games.get_mut(&id) else { return };
        if g.flow.joining.is_some() || g.flow.entered.is_some() {
            return;
        }
        let Some((player, seat)) = g.mid.queued().into_iter().next() else {
            push_attribute(g, "RSJOIN", "");
            return;
        };
        let Some(p) = srv.player_by_id(player) else {
            log_info!("MidMatch", "game {id}: player {player} waits for {seat} but is gone; cancelled");
            g.mid.leave(player);
            continue;
        };
        g.flow.joining = Some(player);
        // Out before the joiner's spectate answer is built, so its own copy has it in the game it joins.
        push_attribute(g, "RSJOIN", &format!("{}:{}:{}", seat.team, seat.entry(), p.name));
        let asked = relay(srv, g, &observer_name(&p), true);
        log_info!("MidMatch", "midmatch-join game={id} player={} seat={seat}: {}", p.name,
            if asked { "announced; the relay places them at the first faceoff once their game is live" } else { "announced; no relay took the request" });
        return;
    }
}

/// The relay made `name`'s game the player in `slot` (None: the join was given up).
pub fn joined(srv: &Arc<Server>, gm: &mut Gm, id: u64, name: &str, slot: Option<u8>) {
    let Some(p) = srv.player_by_name(name.trim_start_matches('@')) else { return };
    let Some(g) = gm.games.get_mut(&id) else { return };
    let pid = p.id();
    if g.flow.joining == Some(pid) {
        g.flow.joining = None;
    }
    if let Some(s) = slot {
        g.flow.slots.insert(s, pid);
    }
    match slot.and_then(|_| g.mid.enter(pid)) {
        Some(seat) => {
            g.flow.entered = Some((pid, seat));
            // Their game's report counts as any player's.
            super::results::note_participant(id, pid);
            log_info!("MidMatch", "midmatch-join game={id} player={name} seat={seat} slot={}: in play", slot.unwrap());
        }
        None => {
            g.mid.leave(pid);
            log_info!("MidMatch", "midmatch-join game={id} player={name}: {}; cancelled",
                if slot.is_none() { "the relay gave the join up" } else { "nothing waited for them" });
            next(srv, gm, id);
        }
    }
    srv.lobby_changed();
}

/// A player's game sent its lineup at a faceoff: "<team>:<entry>:<gamertag>,..." for the humans.
pub fn lineup(srv: &Arc<Server>, gm: &mut Gm, id: u64, text: &str) {
    let Some(g) = gm.games.get_mut(&id) else { return };
    let mut humans = vec![];
    for part in text.split(',').filter(|p| !p.is_empty()) {
        let f: Vec<&str> = part.splitn(3, ':').collect();
        let (Some(team), Some(entry)) = (f.first().and_then(|t| t.parse().ok()), f.get(1).and_then(|e| e.parse().ok())) else { continue };
        let (Some(seat), Some(name)) = (SeatId::from_entry(team, entry), f.get(2)) else { continue };
        if let Some(who) = g.watchers().find(|w| w.name == *name) {
            humans.push((who.id(), seat));
        }
    }
    // A joiner the copies have not shown in their seat yet still holds it; once a lineup shows
    // them there, every copy made the hand-over and the next join may go out.
    if let Some(e) = g.flow.entered {
        if humans.iter().any(|h| h.0 == e.0) {
            g.flow.entered = None;
            log_info!("MidMatch", "midmatch-join game={id}: the lineup shows the joiner in their seat");
        } else {
            humans.push(e);
        }
    }
    let cancelled = g.mid.lineup(&humans);
    for player in cancelled {
        log_info!("MidMatch", "midmatch-join game={id} player={player}: a human holds the seat now; cancelled");
        cancelled_join(srv, gm, id, player);
    }
    next(srv, gm, id);
    srv.lobby_changed();
}

/// A spectator's stream request: empty cancels; another seat replaces a pending claim only after
/// the new seat passes the same checks as a join-time claim.
pub fn seat_request(srv: &Arc<Server>, gm: &mut Gm, id: u64, name: &str, text: &str) {
    let Some(g) = gm.games.get(&id) else { return };
    let Some(p) = g.observers.iter().map(|o| o.player.clone()).find(|p| p.name == name.trim_start_matches('@')) else {
        log_info!("MidMatch", "midmatch-join game={id} player={name} request ignored: not a spectator");
        return;
    };
    if text.is_empty() {
        let g = gm.games.get_mut(&id).unwrap();
        if g.mid.queued_seat(p.id()).is_some() && g.mid.leave(p.id()) == Leave::CancelledQueue {
            log_info!("MidMatch", "midmatch-join game={id} player={name}: request cancelled");
            cancelled_join(srv, gm, id, p.id());
            push_seats(srv, gm.games.get_mut(&id).unwrap());
        }
        return;
    }
    let Some(seat) = SeatId::parse(text) else {
        log_info!("MidMatch", "midmatch-join game={id} player={name} seat={text}: request refused (invalid seat)");
        return;
    };
    let moving = g.mid.queued_seat(p.id()).is_some();
    // A claim whose join is out (RSJOIN names it) stays: the copies may be handing it over already.
    if moving && g.flow.joining == Some(p.id()) {
        log_info!("MidMatch", "midmatch-join game={id} player={name} seat={seat}: request refused (its join is under way)");
        return;
    }
    let result = claim_seat(srv, gm, id, &p, seat, moving);
    if result != Claim::Queued {
        log_info!("MidMatch", "midmatch-join game={id} player={name} seat={seat}: request refused ({result:?})");
    }
    if let Some(g) = gm.games.get_mut(&id) {
        push_seats(srv, g);
    }
}

/// RSOPEN (the positions open now) and RSWAIT (the claims held) to every member and spectator: a
/// spectator's pause menu lists the first and tells its own request by the second.
pub fn push_seats(srv: &Server, g: &mut Game) {
    if g.data.game_state != GameState::IN_GAME && attr(&g.data.game_attribs, "RSOPEN").unwrap_or("").is_empty()
        && attr(&g.data.game_attribs, "RSWAIT").unwrap_or("").is_empty() {
        return;
    }
    let live = g.data.game_state == GameState::IN_GAME && takes_joins(srv, g);
    // "-": the match takes joins and every position is a human's. "": no joins.
    let open = if !live || !g.mid.lineup_known() {
        String::new()
    } else {
        let v = g.mid.vacant_text();
        if v.is_empty() { "-".into() } else { v }
    };
    let wait = if live { g.mid.waiting_text(|id| srv.player_by_id(id).map(|p| p.name.clone())) } else { String::new() };
    if attr(&g.data.game_attribs, "RSOPEN").unwrap_or("") != open || attr(&g.data.game_attribs, "RSWAIT").unwrap_or("") != wait {
        super::presence::SEATS_CHANGED.notify_one();
    }
    push_attribute(g, "RSOPEN", &open);
    push_attribute(g, "RSWAIT", &wait);
}

/// A waiting player's join ended before the faceoff (they left, or the seat was taken): the relay
/// forgets them and the next one goes out.
pub fn cancelled_join(srv: &Arc<Server>, gm: &mut Gm, id: u64, player: i64) {
    let Some(g) = gm.games.get_mut(&id) else { return };
    if g.flow.joining != Some(player) {
        return;
    }
    g.flow.joining = None;
    if let Some(p) = srv.player_by_id(player) {
        relay(srv, g, &observer_name(&p), false);
    }
    next(srv, gm, id);
}

/// The relay saw the player in this slot leave: a joiner in play left the match (a loss). False
/// when no joiner played in it.
pub fn slot_left(srv: &Arc<Server>, gm: &mut Gm, id: u64, slot: u8) -> bool {
    let Some(g) = gm.games.get_mut(&id) else { return false };
    let Some(player) = g.flow.slots.remove(&slot) else { return false };
    let was_entered = g.flow.entered.is_some_and(|e| e.0 == player);
    if was_entered {
        g.flow.entered = None;
    }
    if g.mid.leave(player) == Leave::LeftPlay {
        log_info!("MidMatch", "game {id}: joiner {player} (slot {slot}) left the match in progress");
        super::walkover::settle(srv, g, g.played_seconds(srv), gm.forfeits.forfeited(id));
    }
    if was_entered {
        next(srv, gm, id);
    }
    joiner_gone(srv, gm, id, player);
    true
}

/// A joiner is out of play: the votes go on without them, and the match ends if nobody is left in it.
fn joiner_gone(srv: &Arc<Server>, gm: &mut Gm, id: u64, player: i64) {
    crate::components::vote_kick::left(srv, gm, id, player);
    crate::components::forfeit_vote::left(srv, gm, id, player);
    games::end_if_deserted(srv, gm, id);
    super::presence::SEATS_CHANGED.notify_one();  // or his next Join there is "you are in that game already"
    srv.lobby_changed();
}

/// A spectator left the game (or dropped): a waiting join is cancelled, a joiner in play left.
pub fn spectator_left(srv: &Arc<Server>, gm: &mut Gm, id: u64, player: i64) {
    let Some(g) = gm.games.get_mut(&id) else { return };
    let left = g.mid.leave(player);
    super::walkover::settle(srv, g, g.played_seconds(srv), gm.forfeits.forfeited(id));
    if let Some(slot) = g.flow.slot_of(player) {
        g.flow.slots.remove(&slot);
    }
    if g.flow.entered.is_some_and(|e| e.0 == player) {
        g.flow.entered = None;
        next(srv, gm, id);
    }
    match left {
        Leave::CancelledQueue => {
            log_info!("MidMatch", "game {id}: spectator {player} left before entering; the join is cancelled");
            cancelled_join(srv, gm, id, player);
        }
        Leave::LeftPlay => log_info!("MidMatch", "game {id}: joiner {player} left the match in progress"),
        Leave::None => {}
    }
    joiner_gone(srv, gm, id, player);
}

/// What the lobby lists (the website's, the launcher's, the in-game list) say about joining this
/// game: whether it can be joined now and why not, its access, the open positions, and whether it
/// can be watched (`watch`; a private game's password or a friend in it is still asked for).
pub fn join_info(srv: &Server, g: &Game) -> serde_json::Value {
    let access = super::join_access::access(g).name();
    let playing = g.data.game_state == GameState::IN_GAME;
    let why = if playing && observers::relay(g).is_none() {
        Some("the players are connected directly to each other")
    } else if observers::league(g) {
        Some("only its GM Connected league plays in it")
    } else if !observers::takes_players(g) {
        Some("it's a one-on-one game")
    } else if !playing {
        // A lobby is joined as always (the in-game list and the launcher send the player there).
        if g.has_space() { None } else { Some("the lobby is full") }
    } else if !takes_joins(srv, g) {
        Some(if !host_allows(g) { "the host turned off mid-game joining" } else if g.attr("ClubRules") == Some("1") { "this match takes no joins" } else { "only Club Rules matches can be joined in progress" })
    } else if !g.mid.lineup_known() {
        Some("waiting for the next faceoff")
    } else if g.mid.vacant().is_empty() {
        Some("every position is taken")
    } else {
        None
    };
    serde_json::json!({
        "ok": why.is_none(), "why": why.unwrap_or(""), "access": access, "in_progress": playing,
        "watch": observers::spectatable_for(&srv.cfg, g, true),
        "open": if playing && !takes_joins(srv, g) { vec![] } else { g.mid.vacant().iter().map(ToString::to_string).collect::<Vec<_>>() },
        "waiting": g.mid.queued().len(),
        "spectators": g.observers.iter().filter(|o| o.player.observer().is_some_and(|t| t.spectator)).map(|o| o.player.name.clone()).collect::<Vec<_>>(),
    })
}

/// The name the relay knows a spectator by (its observer ticket's).
fn observer_name(p: &super::Player) -> String {
    format!("@{}", p.name)
}

fn push_attribute(g: &mut Game, key: &str, value: &str) {
    if attr(&g.data.game_attribs, key).unwrap_or("") == value {
        return;
    }
    set_attr(g.data.game_attribs.get_or_insert_with(Vec::new), key, value.to_string());
    let change = NotifyGameAttribChange { game_attribs: Some(vec![(key.into(), value.into())]), game_id: g.id() as u32 };
    for w in g.watchers() {
        notify(w, games::N_GAME_ATTRIB_CHANGE, &change, false);
    }
}

/// The game's relay (in this process's node, or on a node): true when one took the request.
fn relay(srv: &Arc<Server>, g: &Game, name: &str, request: bool) -> bool {
    gameserver::promote(srv, g.uuid(), name, request)
}
