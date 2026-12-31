//! GameManager (4): making and joining games, their state, settings, sessions, player attributes
//! and mesh reports, and leaving them (C# `Components/Blaze/GameManager.cs`). Matchmaking is in
//! matchmaking.rs, game lists in game_lists.rs, the game model in state/games.rs.
//!
//! Who may call what is BlazePolicy's: a call about a game from outside it is refused; one from a
//! member who is neither host nor admin is refused only with `EnforceGameManagerRoles` (off by
//! default, as in C#), else logged. Observers (state/observers.rs) change nothing about a game and
//! are never named to its players: their calls about it are answered and dropped, they join only
//! their ticket's game, and only they hear of their own entry.

use std::sync::Arc;

use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::log::{log_debug, log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_AUTHENTICATION_REQUIRED, ERR_SYSTEM};
use crate::net::Conn;
use crate::state::games::{self, *};
use crate::state::midmatch::{Claim, SeatId};
use crate::state::midmatch_flow;
use crate::state::private_roster;
use crate::state::observers::{self, Ticket};
use crate::state::{regions, Player, Server};

pub fn signed_in(srv: &Server, conn: &Conn) -> Result<Arc<Player>, Fail> {
    srv.player_of(conn).ok_or(Fail::Code(ERR_AUTHENTICATION_REQUIRED))
}

/// The caller when it is an observer, with its ticket.
fn observer_caller(srv: &Server, conn: &Conn) -> Option<(Arc<Player>, Arc<Ticket>)> {
    let p = srv.player_of(conn)?;
    let t = p.observer()?;
    Some((p, t))
}

/// Observers make no games and search for none.
pub fn refuse_observer(p: &Player) -> Result<(), Fail> {
    if p.observer().is_some() { Err(Fail::Code(GM_ERR_PERMISSION_DENIED)) } else { Ok(()) }
}

/// Slots.RefuseNewGame: no new game while draining, or for a game the match server calls outdated.
/// The error carries no text (the ticker and the match server's notice say why).
pub fn refuse_new_game(srv: &Server, name: &str, rpc: &str) -> Result<(), Fail> {
    let why = if srv.draining.load(std::sync::atomic::Ordering::SeqCst) {
        "draining"
    } else if srv.is_outdated(name) {
        "outdated"
    } else {
        return Ok(());
    };
    log_info!("Slots", "{name}: {rpc} refused ({why})");
    Err(Fail::Code(GM_ERR_PROTOCOL_MISMATCH))
}

/// A member the match server calls outdated. Players in a match are not signed out until it ends,
/// so a game made before a release can still be open on it; nobody may join it.
pub fn outdated_member(srv: &Server, g: &Game) -> Option<String> {
    g.members.iter().find(|m| srv.is_outdated(&m.player.name)).map(|m| m.player.name.clone())
}

// ---- BlazePolicy: a rule answers None when the call is allowed, else why not ----

fn host_only(member: bool, privileged: bool) -> Option<&'static str> {
    if !member { Some("not-member") } else if !privileged { Some("not-admin") } else { None }
}

fn remove_rule(sender: i64, target: i64, member: bool, privileged: bool) -> Option<&'static str> {
    if sender == target { (!member).then_some("not-member") } else { host_only(member, privileged) }
}

/// A member reports its own links; another player's loss only from the topology host or about it.
fn mesh_rule(sender: i64, target: i64, topology_host: i64, member: bool, disconnected: bool) -> Option<&'static str> {
    if !member {
        Some("not-member")
    } else if disconnected && target != sender && sender != topology_host && target != topology_host {
        Some("not-host")
    } else {
        None
    }
}

/// The caller's account id, whether it is in the game, and whether it is host or admin.
fn standing(game: &Game, p: &Player) -> (i64, bool, bool) {
    let id = p.id();
    let d = &game.data;
    let privileged = d.admin_player_list.as_ref().is_some_and(|a| a.contains(&id)) || id == d.topology_host_info.player_id
        || id == d.platform_host_info.player_id;
    (id, game.has(p), privileged)
}

/// Security fix 1: refused calls are logged without names or addresses.
fn refused(srv: &Server, rpc: &str, game: u64, reason: Option<&str>) -> bool {
    let Some(reason) = reason else { return false };
    let enforce = reason == "not-member" || srv.cfg.enforce_game_manager_roles;
    log_warn!("GameManager", "gm-auth rpc={rpc} game={game} reason={reason} action={}", if enforce { "refused" } else { "logged" });
    enforce
}

fn check_host_only(srv: &Server, rpc: &str, game: &Game, p: &Player) -> Result<(), Fail> {
    let (_, member, privileged) = standing(game, p);
    if refused(srv, rpc, game.id(), host_only(member, privileged)) { Err(Fail::Code(GM_ERR_PERMISSION_DENIED)) } else { Ok(()) }
}

/// Every online game (any OSDK game mode: Versus in all its forms, the Online Shootout, HUT, Play a
/// Friend and its co-op) plays on a dedicated game server when VersusOnGameServer is on. The
/// 2-player comm then needs the games' late-input repeat (online/client/netplay/versus_repeat.cpp, on by default).
pub(crate) fn on_game_server(srv: &Server, mode: &str) -> bool {
    srv.cfg.versus_on_game_server && !mode.is_empty()
}

/// PeerOnlyOutsideNorthAmerica keeps this player out of the game: a two-player game peer hosted
/// because both its players were outside North America (peer_if_far), one of whom left. Another
/// player's place there is only for one who is outside it too.
pub(crate) fn region_refuses(srv: &Server, g: &Game, p: &Player) -> bool {
    srv.cfg.peer_only_outside_north_america && g.asked_peer && g.data.max_player_capacity == 2
        && on_game_server(srv, g.attr("OSDK_gameMode").unwrap_or("")) && !regions::outside_na(srv.regions.of(p.conn.peer.ip()))
}

/// A GM Connected league game (MudCompetitionId) plays Team Play as the game makes it: OTP Club
/// Rules off, standard penalties.
fn league_game_rules(a: &mut Option<Vec<(String, String)>>) {
    let Some(v) = a.as_mut() else { return };
    let get = |v: &Vec<(String, String)>, k: &str| v.iter().find(|(x, _)| x == k).map(|(_, y)| y.clone());
    if get(v, "MudCompetitionId").is_none_or(|l| l.is_empty() || l == "0") || get(v, "OSDK_gameMode").as_deref() != Some("3") {
        return;
    }
    if get(v, "ClubRules").as_deref() == Some("1") {
        set_attr(v, "ClubRules", "0".into());
    }
    if get(v, "Ejections").as_deref() == Some("0") {
        set_attr(v, "Ejections", "1".into());
    }
}

/// A lobby Team Play session with OTP Club Rules on (mode 3, ClubRules 1, no practice club) is the
/// lobby's drop-in, which the game only sets up as such when ranked.
fn lobby_drop_in_settings(a: &Option<Vec<(String, String)>>, s: GameSettings) -> GameSettings {
    let practice = attr(a, "ClubIDPractice");
    if attr(a, "OSDK_gameMode") == Some("3") && attr(a, "ClubRules") == Some("1") && practice.is_none_or(|p| p.is_empty() || p == "0") {
        GameSettings(s.0 | GameSettings::Ranked.0)
    } else {
        s
    }
}

fn log_create(rpc: &str, host: &Player, r: &CreateGameRequest) {
    let slots: Vec<String> = r.slot_capacities.iter().flatten().map(u16::to_string).collect();
    let attribs: Vec<String> = r.game_attribs.iter().flatten().map(|(k, v)| format!("{k}={v}")).collect();
    log_info!("GameManager", "{}: {rpc} (topology {}, slots {}, settings {}, attribs {})", host.name, r.network_topology.0, slots.join("/"),
        r.game_settings.0, attribs.join(","));
}

fn leave_current_game(srv: &Arc<Server>, gm: &mut Gm, p: &Arc<Player>) {
    if let Some(g) = gm.game_of(p) {
        remove(srv, gm, g, p, PlayerRemovedReason::PLAYER_LEFT, false);
    }
}

fn code(e: u32) -> Fail {
    Fail::Code(e)
}

/// A new game with its creator in it: the instance (relayed, dedicated) asked for, then the join.
async fn make(srv: &Arc<Server>, host: &Arc<Player>, r: CreateGameRequest, topology: Topology, reason: GameSetupReason) -> Result<u64, Fail> {
    {
        let mut gm = srv.gm.lock().unwrap();
        leave_current_game(srv, &mut gm, host);
    }
    let id = games::create_linked(srv, host, r, topology, Vec::new()).await.ok_or(code(ERR_SYSTEM))?;
    games::join(srv, id, host, reason, None).await.map_err(code)?;
    Ok(id)
}

pub async fn create_game(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let mut r = CreateGameRequest::from_struct(req)?;
    let host = signed_in(srv, conn)?;
    refuse_observer(&host)?;
    refuse_new_game(srv, &host.name, "createGame")?;
    r.game_attribs = sorted(r.game_attribs.take());
    league_game_rules(&mut r.game_attribs);
    r.game_settings = lobby_drop_in_settings(&r.game_attribs, r.game_settings);
    log_create("createGame", &host, &r);
    let mut topology = Topology::parse(&srv.cfg.zamboni_topology);
    if attr(&r.game_attribs, "OSDK_gameMode").is_some_and(|m| on_game_server(srv, m)) {
        topology = Topology::Dedicated;
        // A head-to-head lobby is made before anyone knows who joins, and a game refuses to change
        // its topology later: its host's own distance decides (as matchmaking's peer_if_far).
        let ping = if srv.cfg.test_ping_ms >= 0 { srv.cfg.test_ping_ms } else { conn.ping() };
        let slots: u32 = r.slot_capacities.iter().flatten().map(|&c| u32::from(c)).sum();
        if srv.cfg.peer_when_faster && slots == 2 && ping >= srv.cfg.peer_far_ms {
            // Whoever joins may be in North America: with that rule on, the game server.
            let peer = !srv.cfg.peer_only_outside_north_america;
            log_info!("GameManager", "{}: region {}, {ping} ms from the server, far {} -> {}", host.name, srv.regions.of(conn.peer.ip()),
                srv.cfg.peer_far_ms, if peer { "peer hosted" } else { "game server (the opponent's region is not known yet)" });
            if peer {
                topology = Topology::PeerHosted;
            }
        }
    }
    let id = make(srv, &host, r, topology, created_reason()).await?;
    Ok(CreateGameResponse { game_id: id }.to_struct())
}

/// An EASHL club lobby or a Team Play host asking for a dedicated game.
pub async fn reset_dedicated_server(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let mut r = CreateGameRequest::from_struct(req)?;
    let host = signed_in(srv, conn)?;
    refuse_observer(&host)?;
    refuse_new_game(srv, &host.name, "resetDedicatedServer")?;
    r.game_attribs = sorted(r.game_attribs.take());
    league_game_rules(&mut r.game_attribs);
    r.game_settings = lobby_drop_in_settings(&r.game_attribs, r.game_settings);
    log_create("resetDedicatedServer", &host, &r);
    let id = make(srv, &host, r, Topology::Dedicated, reset_server_reason()).await?;
    Ok(JoinGameResponse { game_id: id, ..Default::default() }.to_struct())
}

/// A website Watch names the game id with "RSWP" in the top half of the inviter's external id.
const GAME_ID_INVITER_TAG: u64 = 0x52535750;

fn website_watch(r: &JoinGameRequest) -> bool {
    r.user.external_id >> 32 == GAME_ID_INVITER_TAG
}

/// A friend's invite (or joining a friend) names the player, not the game.
fn find_by_inviter(srv: &Server, gm: &Gm, r: &JoinGameRequest) -> Option<u64> {
    if r.game_id != 0 || (r.join_method != JoinMethod::JOIN_BY_INVITES && r.join_method != JoinMethod::JOIN_BY_PLAYER) {
        return None;
    }
    let u = &r.user;
    if website_watch(r) {
        let id = u.external_id as u32 as u64;
        return gm.games.contains_key(&id).then_some(id);
    }
    let p = srv.players().into_iter().find(|p| (u.external_id != 0 && p.user.external_id == u.external_id)
        || (u.blaze_id != 0 && p.user.blaze_id == u.blaze_id))?;
    gm.game_of(&p)
}

/// A game joining from a friend's invite may name the game by part of the host's XNKID.
fn find_by_xnet_session(gm: &Gm, id: u32) -> Option<u64> {
    gm.games.values().find(|g| {
        let s = g.data.xnet_session.as_deref().unwrap_or_default();
        s.len() >= 8 && [0, 4].iter().any(|&at| {
            let w = [s[at], s[at + 1], s[at + 2], s[at + 3]];
            u32::from_be_bytes(w) == id || u32::from_le_bytes(w) == id
        })
    }).map(Game::id)
}

/// One line per join attempt into a match in progress, for telemetry to count.
fn log_in_game_join(game: &Game, r: &JoinGameRequest, outcome: &str) {
    let mode = game.attr("OSDK_gameMode").filter(|m| m.len() <= 4 && m.bytes().all(|b| b.is_ascii_digit())).unwrap_or("?");
    let slots: u32 = game.data.slot_capacities.iter().flatten().map(|&c| c as u32).sum();
    log_info!("GameManager", "ingame-join game={} mode={mode} topology={} method={} players={}/{slots} outcome={outcome}", game.id(),
        game.data.network_topology.0, r.join_method.0, game.members.len());
}

fn joined(id: u64) -> Answer {
    Ok(JoinGameResponse { game_id: id, join_state: JoinState::JOINED_GAME }.to_struct())
}

/// Two games only play over their direct path once a probe had them ping each other; without one, a
/// peer hosted lobby's traffic all goes through the tunnel. Matchmaking probes before it makes the
/// game, a lobby once its second player is in (not waited for: the games change path by themselves).
fn open_direct_path(srv: &Arc<Server>, id: u64) {
    if !srv.cfg.peer_when_faster || srv.cfg.match_server_url.is_empty() {
        return;
    }
    let pair = match srv.gm.lock().unwrap().games.get(&id) {
        Some(g) if g.topology == Topology::PeerHosted && g.data.max_player_capacity == 2 && g.members.len() == 2 =>
            [0, 1].map(|i| g.members[i].player.user.external_id),
        _ => return,
    };
    let srv = srv.clone();
    tokio::spawn(async move {
        // Twice at most: the pings of one probe can all be lost while the routers open.
        for _ in 0..2 {
            match crate::links::matchserver::peer_probe(&srv.cfg, pair[0], pair[1]).await {
                Ok((direct, a, b)) => {
                    log_info!("GameManager", "game {id}: peer hosted, direct {direct} ms, server {a}/{b} ms");
                    if direct >= 0 {
                        return;
                    }
                }
                Err(why) => return log_info!("GameManager", "game {id}: peer hosted, no direct probe ({why})"),
            }
        }
    });
}

pub async fn join_game(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = JoinGameRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    // An observer joins the game its ticket names, whichever it asked for.
    if let Some(t) = p.observer() {
        let mut gm = srv.gm.lock().unwrap();
        observers::add(srv, &mut gm, t.game_id, &p, &t, &[]).map_err(code)?;
        return joined(t.game_id);
    }
    let (id, in_game) = {
        let mut gm = srv.gm.lock().unwrap();
        let found = if private_roster::tagged(r.user.external_id) {
            gm.games.values().find(|g| lobby(g.data.game_state) && g.roster_save.allows(p.user.external_id, r.user.external_id)).map(Game::id)
        } else { Some(r.game_id as u64).filter(|id| gm.games.contains_key(id))
            .or_else(|| find_by_inviter(srv, &gm, &r)).or_else(|| find_by_xnet_session(&gm, r.game_id)) };
        log_info!("GameManager", "{}: joinGame {:08X} (method {}, user {:016X}) -> {}", conn.id, r.game_id, r.join_method.0, r.user.external_id,
            found.map_or("no such game".to_string(), |g| format!("game {g}")));
        let id = found.ok_or(code(GM_ERR_INVALID_GAME_ID))?;
        let game = &gm.games[&id];
        if game.roster_save.active() && !game.roster_save.allows(p.user.external_id, r.user.external_id) {
            return Err(code(GM_ERR_GAME_ENTRY_CRITERIA_FAILED));
        }
        if let Some(old) = outdated_member(srv, game) {
            log_info!("Slots", "{}: joinGame {id} refused (member {old} is outdated)", p.name);
            return Err(code(GM_ERR_PROTOCOL_MISMATCH));
        }
        // Reached from a friend's invite or session (not the game browser): a friends' game
        // takes them (join_access). Not a Watch or Join pressed on a page: the match server grants those to friends.
        if !website_watch(&r) && found != Some(r.game_id as u64) && game.data.game_state == GameState::IN_GAME {
            srv.join_grants.add(&p.name, id);
        }
        let admitted = crate::state::join_access::may_join(srv, game, &p);
        // A position asked for in an EASHL match in progress (RSSEAT, e.g. "H:LW"; or the rigs'
        // RINKSIDE_TEST_SEAT for that player): held now, played from the next faceoff. Until then
        // they watch the match.
        let test = midmatch_flow::test_seat().filter(|t| t.0 == p.name && game.data.game_state == GameState::IN_GAME).map(|t| t.1.clone());
        let asked = r.player_attribs.as_ref().and_then(|a| a.iter().find(|(k, _)| k == "RSSEAT")).map(|(_, v)| v.clone()).or(test);
        if let Some(asked) = asked {
            join_seat(srv, &mut gm, id, &p, &asked, &r)?;
            return joined(id);
        }
        // A full match takes nobody from the lobby; the website's Watch still watches it.
        if game.data.game_state == GameState::IN_GAME && !website_watch(&r) && midmatch_flow::full(srv, game) {
            log_info!("GameManager", "{}: joinGame {id} refused (every position is taken)", p.name);
            return Err(code(GM_ERR_GAME_FULL));
        }
        // C8: a player in no game joining a match in progress that takes spectators watches it.
        if gm.game_of(&p).is_none() && r.game_protocol_version_string == game.data.game_protocol_version_string
            && observers::spectatable_for(&srv.cfg, game, admitted) {
            spectate(srv, &mut gm, id, &p, None)?;
            return joined(id);
        }
        // Never a player in it instead: a match being played that can't be watched stays closed to them, and so
        // does a head-to-head or a league's match, whichever player hosts it.
        if game.data.game_state == GameState::IN_GAME
            && (website_watch(&r) || !observers::takes_players(game)) {
            log_info!("GameManager", "{}: joinGame {id} refused (the match can't be watched)", p.name);
            return Err(code(GM_ERR_GAME_IN_PROGRESS));
        }
        refuse_new_game(srv, &p.name, "joinGame")?;
        if region_refuses(srv, game, &p) {
            log_info!("GameManager", "{}: joinGame {id} refused (region {}, the game is peer hosted: only outside North America)",
                p.name, srv.regions.of(p.conn.peer.ip()));
            return Err(code(GM_ERR_GAME_ENTRY_CRITERIA_FAILED));
        }
        let in_game = game.data.game_state == GameState::IN_GAME;
        if in_game && srv.cfg.refuse_in_game_joins {
            log_in_game_join(game, &r, "refused");
            return Err(code(GM_ERR_GAME_IN_PROGRESS));
        }
        let checked = if r.game_protocol_version_string != game.data.game_protocol_version_string {
            Err(GM_ERR_PROTOCOL_MISMATCH)
        } else if !game.has_space() {
            Err(GM_ERR_GAME_FULL)
        } else {
            Ok(())
        };
        if let Err(e) = checked {
            if in_game {
                log_in_game_join(game, &r, &format!("failed-{}", if e == GM_ERR_PROTOCOL_MISMATCH { "GAMEMANAGER_ERR_GAME_PROTOCOL_VERSION_MISMATCH" } else { "GAMEMANAGER_ERR_GAME_FULL" }));
            }
            return Err(code(e));
        }
        (id, in_game)
    };
    let done = games::join_invited(srv, id, &p, joined_reason(), None, r.user.external_id).await;
    if in_game {
        let outcome = match done {
            Ok(()) => "joined".to_string(),
            Err(GM_ERR_INVALID_GAME_ID) => "failed-GAMEMANAGER_ERR_INVALID_GAME_ID".to_string(),
            Err(_) => "failed-GAMEMANAGER_ERR_GAME_FULL".to_string(),
        };
        if let Some(g) = srv.gm.lock().unwrap().games.get(&id) {
            log_in_game_join(g, &r, &outcome);
        }
    }
    done.map_err(code)?;
    open_direct_path(srv, id);
    joined(id)
}

/// C8: the player watches the match from its own game as an observer: '@' + gamertag in its own
/// setup, which alone carries its relay stream (RSOBS token, RSREL address, RSDLY delay, RSMODE).
/// The answers a refused seat gets, for the lobby's message.
fn seat_refusal(c: Claim) -> u32 {
    match c {
        Claim::MatchOver => GM_ERR_INVALID_GAME_STATE_ACTION,
        Claim::Taken => GM_ERR_SLOT_OCCUPIED,
        Claim::AlreadyIn => GM_ERR_ALREADY_GAME_MEMBER,
        Claim::WrongClub => GM_ERR_GAME_ENTRY_CRITERIA_FAILED,
        _ => GM_ERR_JOIN_PLAYER_FAILED,
    }
}

/// A join that names its position: claimed now (the list it was picked from may be old), then the
/// player watches as a spectator until the faceoff it enters at.
fn join_seat(srv: &Arc<Server>, gm: &mut Gm, id: u64, p: &Arc<Player>, asked: &str, r: &JoinGameRequest) -> Result<(), Fail> {
    let seat = SeatId::parse(asked).ok_or(code(GM_ERR_JOIN_PLAYER_FAILED))?;
    if gm.game_of(p).is_some() || p.observer().is_some() {
        return Err(code(GM_ERR_ALREADY_GAME_MEMBER));
    }
    if r.game_protocol_version_string != gm.games[&id].data.game_protocol_version_string {
        return Err(code(GM_ERR_PROTOCOL_MISMATCH));
    }
    let result = midmatch_flow::claim_seat(srv, gm, id, p, seat, false);
    if result != Claim::Queued {
        return Err(code(seat_refusal(result)));
    }
    // claim_seat announced RSJOIN before the spectate answer, which carries it to the joiner's copy.
    if let Err(e) = spectate(srv, gm, id, p, Some(seat)) {
        if let Some(g) = gm.games.get_mut(&id) {
            g.mid.leave(p.id());
        }
        midmatch_flow::cancelled_join(srv, gm, id, p.id());
        return Err(e);
    }
    Ok(())
}

fn spectate(srv: &Arc<Server>, gm: &mut Gm, id: u64, p: &Arc<Player>, seat: Option<SeatId>) -> Result<(), Fail> {
    let g = &gm.games[&id];
    let admitted = crate::state::join_access::may_join(srv, g, p);
    if observers::refusal_for(&srv.cfg, g, admitted).is_some() {
        return Err(code(GM_ERR_GAME_FULL));
    }
    let (host, port) = observers::relay(g).cloned().ok_or(code(GM_ERR_PERMISSION_DENIED))?;
    let mode = observers::mode(g);
    let t = srv.observers.mint(&srv.cfg.observer_key, id, now_s(), Some(format!("@{}", p.name)), true);
    *p.observer.lock().unwrap() = Some(t.clone());
    let mut connection = vec![("RSOBS", t.token.clone()), ("RSREL", format!("{host}:{port}")), ("RSDLY", observers::DELAY_SECONDS.to_string()),
        ("RSMODE", mode.to_string())];
    // The position that is theirs at the next faceoff, and who joins next (a change pushed while
    // this copy still joins is lost).
    if let Some(seat) = seat {
        connection.push(("RSSEAT", seat.to_string()));
    }
    if let Some(join) = g.attr("RSJOIN").filter(|j| !j.is_empty()) {
        connection.push(("RSJOIN", join.to_string()));
    }
    if let Err(e) = observers::add(srv, gm, id, p, &t, &connection) {
        *p.observer.lock().unwrap() = None;
        return Err(code(e));
    }
    log_info!("GameManager", "{}: spectating game {id} ({} s behind)", p.name, observers::DELAY_SECONDS);
    Ok(())
}

pub fn advance_game_state(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = AdvanceGameStateRequest::from_struct(req)?;
    if observer_caller(srv, conn).is_some() {
        return Ok(Struct::new());
    }
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    let Some(game) = gm.games.get_mut(&(r.game_id as u64)) else { return Ok(Struct::new()) };
    check_host_only(srv, "AdvanceGameState", game, &p)?;
    if game.roster_save.loading() && !lobby(r.new_game_state) {
        return Err(code(GM_ERR_INVALID_GAME_STATE_ACTION));
    }
    if r.new_game_state == GameState::IN_GAME && game.data.game_state != GameState::IN_GAME {
        let names: Vec<&str> = game.members.iter().map(|m| m.player.name.as_str()).collect();
        crate::state::events::push(srv, serde_json::json!({"kind": "match_started", "game": game.id(),
            "mode": crate::state::presence::mode_of(game), "players": names}));
    }
    game.note_state(game.data.game_state, r.new_game_state);
    let from = game.data.game_state;
    game.data.game_state = r.new_game_state;
    midmatch_flow::state_changed(srv, game, from, r.new_game_state);
    if r.new_game_state == GameState::IN_GAME {
        game.in_game_since.get_or_insert_with(std::time::Instant::now);
    } else {
        game.last_played = game.played_seconds(srv).or(game.last_played);
        game.in_game_since = None;
        game.match_started_at = None;
    }
    let change = NotifyGameStateChange { game_id: r.game_id as u64, new_game_state: r.new_game_state };
    for w in game.watchers() {
        notify(w, N_GAME_STATE_CHANGE, &change, true);
    }
    // A game that started (or went back to its lobby) leaves (or rejoins) game browsers.
    srv.lobby_changed();
    Ok(Struct::new())
}

pub fn set_game_settings(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = SetGameSettingsRequest::from_struct(req)?;
    if observer_caller(srv, conn).is_some() {
        return Ok(Struct::new());
    }
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    let Some(game) = gm.games.get_mut(&(r.game_id as u64)) else { return Ok(Struct::new()) };
    check_host_only(srv, "SetGameSettings", game, &p)?;
    let settings = lobby_drop_in_settings(&game.data.game_attribs, r.game_settings);
    if game.roster_save.active() && (private_roster::public(settings)
        || (game.roster_save.loading() && settings.0 & GameSettings::OpenToInvites.0 == 0)) {
        return Err(code(GM_ERR_INVALID_GAME_STATE_ACTION));
    }
    game.data.game_settings = settings;
    // The lobby's settings, unless this closes the game (no OpenTo* flag).
    if settings.0 & (GameSettings::OpenToBrowsing.0 | GameSettings::OpenToMatchmaking.0 | GameSettings::OpenToInvites.0 | GameSettings::OpenToJoinByPlayer.0) != 0 {
        game.lobby_settings = settings;
    }
    private_roster::refresh(game);
    let change = NotifyGameSettingsChange { game_settings: settings, game_id: r.game_id };
    for m in &game.members {
        notify(&m.player, N_GAME_SETTINGS_CHANGE, &change, false);
    }
    let open = NotifyGameSettingsChange { game_settings: observers::settings(settings), game_id: r.game_id };
    for o in &game.observers {
        notify(&o.player, N_GAME_SETTINGS_CHANGE, &open, false);
    }
    srv.lobby_changed();
    Ok(Struct::new())
}

pub fn set_player_attributes(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = SetPlayerAttributesRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    // An observer's own entry only, its side staying pinned; only it hears of the change.
    if let Some(t) = p.observer() {
        let Some(own) = gm.games.get_mut(&t.game_id).filter(|_| r.player_id == p.user.blaze_id)
            .and_then(|g| g.observers.iter_mut().find(|o| o.player.id() == p.id())) else { return Ok(Struct::new()) };
        let mut attrs = sorted(r.player_attributes).unwrap_or_default();
        set_attr(&mut attrs, "_GI", "1".into());
        own.entry.player_attribs = Some(attrs.clone());
        notify(&p, N_PLAYER_ATTRIB_CHANGE, &NotifyPlayerAttribChange { player_attribs: Some(attrs), game_id: t.game_id, player_id: r.player_id }, false);
        return Ok(Struct::new());
    }
    let game = gm.games.get_mut(&(r.game_id as u64)).ok_or(code(GM_ERR_INVALID_GAME_ID))?;
    let (caller, member, privileged) = standing(game, &p);
    if refused(srv, "SetPlayerAttributes", game.id(), remove_rule(caller, r.player_id, member, privileged)) {
        return Err(code(GM_ERR_PERMISSION_DENIED));
    }
    // C# indexes the roster and the request's map unchecked: ERR_SYSTEM.
    let incoming = r.player_attributes.ok_or(code(ERR_SYSTEM))?;
    let entry = &mut game.members.iter_mut().find(|m| m.player.id() == r.player_id).ok_or(code(ERR_SYSTEM))?.entry;
    let attrs = super::super::state::ranked::preserve(entry.player_attribs.as_deref().unwrap_or_default(), incoming);
    entry.player_attribs = Some(attrs.clone());
    let change = NotifyPlayerAttribChange { player_attribs: Some(attrs), game_id: game.id(), player_id: r.player_id };
    for w in game.watchers() {
        notify(w, N_PLAYER_ATTRIB_CHANGE, &change, false);
    }
    Ok(Struct::new())
}

fn status_name(s: PlayerNetConnectionStatus) -> String {
    match s {
        PlayerNetConnectionStatus::CONNECTED => "CONNECTED".into(),
        PlayerNetConnectionStatus::ESTABLISHING_CONNECTION => "ESTABLISHING_CONNECTION".into(),
        PlayerNetConnectionStatus::DISCONNECTED => "DISCONNECTED".into(),
        s => s.0.to_string(),
    }
}

pub fn update_mesh_connection(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = UpdateMeshConnectionRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    if let Some(t) = p.observer() {
        observer_mesh(&mut gm, &p, &t, r.mesh_connection_status_list.unwrap_or_default());
        return Ok(Struct::new());
    }
    let gid = r.game_id as u64;
    let Some(game) = gm.games.get(&gid) else { return Ok(Struct::new()) };
    let (sender, member, _) = standing(game, &p);
    for s in r.mesh_connection_status_list.ok_or(code(ERR_SYSTEM))? {
        // The game server reports itself as 123.
        let target = if s.target_player == 123 { p.user.blaze_id } else { s.target_player };
        let Some(game) = gm.games.get_mut(&gid) else { break };
        let disconnected = s.player_net_connection_status == PlayerNetConnectionStatus::DISCONNECTED;
        if refused(srv, "UpdateMeshConnection", gid, mesh_rule(sender, target, game.data.topology_host_info.player_id, member, disconnected)) {
            continue;
        }
        let target_name = game.member_by_id(target).map(|m| m.player.name.clone()).or_else(|| srv.player_by_id(target).map(|t| t.name.clone()))
            .unwrap_or_else(|| target.to_string());
        log_info!("GameManager", "{}: connection to {target_name} {} (game {})", p.name, status_name(s.player_net_connection_status), r.game_id);
        match s.player_net_connection_status {
            PlayerNetConnectionStatus::CONNECTED => {
                if let Some(m) = game.members.iter_mut().find(|m| m.player.id() == target) {
                    m.entry.player_state = PlayerState::ACTIVE_CONNECTED;
                    let state = NotifyGamePlayerStateChange { game_id: r.game_id, player_id: target, player_state: PlayerState::ACTIVE_CONNECTED };
                    for w in game.watchers() {
                        notify(w, N_GAME_PLAYER_STATE_CHANGE, &state, false);
                    }
                }
                let done = NotifyPlayerJoinCompleted { game_id: r.game_id, player_id: target };
                for w in game.watchers() {
                    notify(w, N_PLAYER_JOIN_COMPLETED, &done, false);
                }
            }
            PlayerNetConnectionStatus::ESTABLISHING_CONNECTION => {
                let state = NotifyGamePlayerStateChange { game_id: r.game_id, player_id: target, player_state: PlayerState::ACTIVE_CONNECTING };
                for w in game.watchers() {
                    notify(w, N_GAME_PLAYER_STATE_CHANGE, &state, false);
                }
            }
            PlayerNetConnectionStatus::DISCONNECTED => {
                // A dedicated game's players link only to its server: one player's failed link
                // says nothing about another.
                if game.topology == Topology::Dedicated && target != p.user.blaze_id {
                    log_info!("GameManager", "game {}: ignored, a dedicated game's players are not linked to each other", r.game_id);
                    continue;
                }
                // Only a member is taken out (C# removed whoever had the id, from a game it was not in).
                if let Some(lost) = game.member_by_id(target).map(|m| m.player.clone()) {
                    remove(srv, &mut gm, gid, &lost, PlayerRemovedReason::PLAYER_CONN_LOST, false);
                }
            }
            other => log_debug!("GameManager", "Unknown player connection status: {}", other.0),
        }
    }
    Ok(Struct::new())
}

/// An observer's own connection (to itself, or to the game server 123) only: CONNECTED completes
/// its join, which only it hears, then (joined mid-match) what the players heard since their lobby,
/// in order. Nothing it reports removes anyone.
fn observer_mesh(gm: &mut Gm, p: &Arc<Player>, t: &Ticket, list: Vec<PlayerConnectionStatus>) {
    let me = p.user.blaze_id;
    let Some(g) = gm.games.get_mut(&t.game_id) else { return };
    let gid = g.id();
    let Some(own) = g.observers.iter_mut().find(|o| o.player.id() == p.id()) else { return };
    for s in list {
        let target = if s.target_player == GAME_SERVER_ID { me } else { s.target_player };
        if target != me || s.player_net_connection_status != PlayerNetConnectionStatus::CONNECTED {
            continue;
        }
        own.entry.player_state = PlayerState::ACTIVE_CONNECTED;
        notify(p, N_GAME_PLAYER_STATE_CHANGE, &NotifyGamePlayerStateChange { game_id: gid as u32, player_id: me, player_state: PlayerState::ACTIVE_CONNECTED }, false);
        notify(p, N_PLAYER_JOIN_COMPLETED, &NotifyPlayerJoinCompleted { game_id: gid as u32, player_id: me }, false);
        // HYPOTHESIS (C#): its game then walks setup and loads as theirs did.
        let replay = t.replay.lock().unwrap().take().unwrap_or_default();
        let started = |id: i64| matches!(replay.first(), Some(GameEvent::StateChanged { roster: Some(r), .. }) if r.iter().any(|p| p.player_id == id));
        for e in replay.iter().cloned() {
            match e {
                GameEvent::StateChanged { to, .. } => notify(p, N_GAME_STATE_CHANGE, &NotifyGameStateChange { game_id: gid, new_game_state: to }, true),
                GameEvent::PlayerLeft(id, reason) => t.player_left(p, started(id), id, reason),
                // HYPOTHESIS (C#): joining and its completion back to back stand for that player's connect.
                GameEvent::PlayerJoined(entry) => {
                    let id = entry.player_id;
                    notify(p, N_PLAYER_JOINING, &NotifyPlayerJoining { game_id: gid, joining_player: entry }, true);
                    notify(p, N_PLAYER_JOIN_COMPLETED, &NotifyPlayerJoinCompleted { game_id: gid as u32, player_id: id }, true);
                }
            }
        }
    }
}

pub fn remove_player(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = RemovePlayerRequest::from_struct(req)?;
    let sender = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    let gid = r.game_id as u64;
    let told = NotifyPlayerRemoved { player_removed_title_context: 0, game_id: gid, player_id: r.player_id, player_removed_reason: r.player_removed_reason };
    // An observer may only leave, and only it hears that it did.
    if let Some(t) = sender.observer() {
        if r.player_id != sender.user.blaze_id {
            return Err(code(GM_ERR_PERMISSION_DENIED));
        }
        if observers::leave(srv, &mut gm, &sender) {
            notify(&sender, N_PLAYER_REMOVED, &NotifyPlayerRemoved { game_id: t.game_id, ..told }, false);
        }
        return Ok(Struct::new());
    }
    let Some(game) = gm.games.get(&gid) else {
        notify(&sender, N_PLAYER_REMOVED, &told, false);
        return Err(code(GM_ERR_INVALID_GAME_ID));
    };
    let (sender_id, member, privileged) = standing(game, &sender);
    // Leaving a game the player is already out of: told so, so its leave completes.
    if !member && r.player_id == sender_id {
        notify(&sender, N_PLAYER_REMOVED, &told, false);
        return Ok(Struct::new());
    }
    if refused(srv, "RemovePlayer", gid, remove_rule(sender_id, r.player_id, member, privileged)) {
        return Err(code(GM_ERR_PERMISSION_DENIED));
    }
    // Only a member can be removed (C# removed any signed-in player, or threw for one offline).
    if let Some(target) = game.member_by_id(r.player_id).map(|m| m.player.clone()) {
        // A player removed by someone else is not charged with leaving.
        remove(srv, &mut gm, gid, &target, r.player_removed_reason, r.player_id != sender_id);
    }
    Ok(Struct::new())
}

/// updateGameSession and finalizeGameCreation: the host's Xbox session for the game.
pub fn update_game_session(srv: &Arc<Server>, conn: &Conn, req: &Struct, finalize: bool) -> Answer {
    let r = UpdateGameSessionRequest::from_struct(req)?;
    if observer_caller(srv, conn).is_some() {
        return Ok(Struct::new());
    }
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    let Some(game) = gm.games.get_mut(&(r.game_id as u64)) else { return Ok(Struct::new()) };
    check_host_only(srv, if finalize { "FinalizeGameCreation" } else { "UpdateGameSession" }, game, &p)?;
    game.data.xnet_nonce = r.xnet_nonce.clone();
    game.data.xnet_session = r.xnet_session.clone();
    if finalize {
        let hex: String = r.xnet_session.iter().flatten().map(|b| format!("{b:02X}")).collect();
        log_info!("GameManager", "game {:08X}: xbox session {hex}", r.game_id);
    }
    let update = GameSessionUpdatedNotification { game_id: r.game_id, xnet_nonce: r.xnet_nonce, xnet_session: r.xnet_session };
    for w in game.watchers() {
        notify(w, N_GAME_SESSION_UPDATED, &update, false);
    }
    Ok(Struct::new())
}
