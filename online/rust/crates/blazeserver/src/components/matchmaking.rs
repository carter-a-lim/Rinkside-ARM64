//! Matchmaking (C# GameManager's queue): searches wait in a queue that every 5 s first fills open
//! lobbies of their mode, then pairs searches that agree on the match rules (mode, roster version,
//! club rules, practice club). The first of a pair hosts; the guest joins a second later. An EASHL
//! practice search nobody else of the club shares gets a game of its own.

use std::sync::atomic::Ordering;
use std::sync::Arc;
use std::time::Duration;

use blaze_proto::types::*;
use blaze_proto::{Message, Struct};

use crate::components::game_manager::{outdated_member, refuse_new_game, signed_in};
use crate::log::{log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_SYSTEM};
use crate::net::Conn;
use crate::state::games::{self, *};
use crate::state::{ranked, regions, Player, Server};

/// The rules two searches (or a search and an open game) must agree on.
const MATCH_RULES: [&str; 4] = ["OSDK_gameMode", "OSDK_rosterVersion", "ClubRules", "ClubIDPractice"];
/// A Versus search right after a team select split that left this player behind is refused once.
const SEARCH_AFTER_SPLIT: Duration = Duration::from_secs(30);

/// EASHL 3 on 3 club search: a goalie and three skaters a club.
const THREE_ON_THREE_PARTY: usize = 4;

/// Places a practice has at least. It asks for one per player, and the relay takes a game of 2 for a
/// head-to-head match: it does not start one with a single player and ends it when either leaves.
const PRACTICE_PLACES: u16 = 4;

/// No practice club is "" (a search may also say 0).
pub fn normal(rule: &str, v: &str) -> String {
    if rule == "ClubIDPractice" && v == "0" { String::new() } else { v.to_string() }
}

/// A rule's first desired value; "" when the search does not name it.
pub fn rule(r: &StartMatchmakingRequest, name: &str) -> String {
    let v = r.criteria_data.generic_rule_prefs_list.iter().flatten().find(|p| p.rule_name.as_deref() == Some(name))
        .and_then(|p| p.desired_values.as_ref()?.first().cloned()).unwrap_or_default();
    normal(name, &v)
}

/// A club search (mode 5) for 3 on 3. Any other Skaters value, or none (older games), is 5 on 5; no
/// other mode is searched by format.
pub fn club_three_on_three(r: &StartMatchmakingRequest) -> bool {
    rule(r, "OSDK_gameMode") == "5" && rule(r, "Skaters") == "3"
}

pub fn start_matchmaking(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = StartMatchmakingRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    crate::components::game_manager::refuse_observer(&p)?;
    refuse_new_game(srv, &p.name, "startMatchmaking")?;
    let with = companions(&p, r.group_id.id);
    let mut gm = srv.gm.lock().unwrap();
    // Searching again after a failed match: leave that game first.
    if let Some(g) = gm.game_of(&p) {
        remove(srv, &mut gm, g, &p, PlayerRemovedReason::PLAYER_LEFT, false);
    }
    if let Some(left) = gm.split.remove(&conn.id) {
        if rule(&r, "OSDK_gameMode") == "1" && left.elapsed() <= SEARCH_AFTER_SPLIT {
            log_info!("GameManager", "{}: search refused, it followed a team select split by {:.1} s", p.name, left.elapsed().as_secs_f64());
            return Err(Fail::Code(GM_ERR_NO_JOINABLE_GAMES));
        }
    }
    // A bigger party has no place in the game (the game shows its "no opponents" answer, as above).
    if club_three_on_three(&r) && 1 + with.len() > THREE_ON_THREE_PARTY {
        log_info!("GameManager", "{}: 3v3 club search refused, a party of {} (at most {THREE_ON_THREE_PARTY})", p.name, 1 + with.len());
        return Err(Fail::Code(GM_ERR_NO_JOINABLE_GAMES));
    }
    // C# reads the mode's first value unchecked: a search without one is ERR_SYSTEM.
    let mode = r.criteria_data.generic_rule_prefs_list.iter().flatten().find(|x| x.rule_name.as_deref() == Some("OSDK_gameMode"))
        .and_then(|x| x.desired_values.as_ref()?.first().cloned()).ok_or(Fail::Code(ERR_SYSTEM))?;
    let roster = rule(&r, "OSDK_rosterVersion");
    log_info!("GameManager", "{}: searching (mode {mode}, roster {})", p.name, roster.chars().take(6).collect::<String>());
    let club_rules = rule(&r, "ClubRules");
    let detail = (!club_rules.is_empty() && club_rules != "abstain").then(|| {
        let attribs: Vec<String> = r.game_attribs.iter().flatten().map(|(k, v)| format!("{k}={v}")).collect();
        let rules: Vec<String> = r.criteria_data.generic_rule_prefs_list.iter().flatten()
            .map(|x| format!("{}={}", x.rule_name.as_deref().unwrap_or(""), x.desired_values.iter().flatten().cloned().collect::<Vec<_>>().join("/"))).collect();
        (attribs, rules)
    });
    let (group, brings) = (r.group_id.id, with.len());
    let session = gm.enqueue(p.clone(), r, with);
    if brings > 0 || detail.is_some() {
        let (attribs, rules) = detail.unwrap_or_default();
        log_info!("GameManager", "{}: group {group} brings {brings}, attribs {}, rules {}", p.name, attribs.join(","), rules.join(","));
    }
    Ok(StartMatchmakingResponse { session_id: session }.to_struct())
}

/// A search made for a group (an EASHL club's lobby) brings the group's other members along, only
/// when its searcher is one of them: any search naming a group used to pull its members out of
/// their games.
fn companions(p: &Player, group: i64) -> Vec<Arc<Player>> {
    let members = if group <= 0 { Vec::new() } else { crate::components::playgroups::players_of(group as u64) };
    if members.iter().any(|m| m.id() == p.id()) { members.into_iter().filter(|m| m.id() != p.id()).collect() } else { Vec::new() }
}

/// The rest of a group whose searcher found the game follow them in, told so as the group's members
/// (indirect matchmaking), half a second apart.
async fn add_companions(srv: &Arc<Server>, game: u64, leader: &Queued) -> Result<(), String> {
    for m in &leader.companions {
        let there = srv.gm.lock().unwrap().games.get(&game).is_some_and(|g| g.has(m));
        if !m.conn.is_open() || there {
            continue;
        }
        log_info!("GameManager", "match: {} follows {}", m.name, leader.player.name);
        tokio::time::sleep(Duration::from_millis(500)).await;
        games::join(srv, game, m, group_reason(leader), None).await.map_err(|e| format!("error 0x{e:08X}"))?;
    }
    Ok(())
}

fn group_reason(leader: &Queued) -> GameSetupReason {
    GameSetupReason::IndirectMatchmakingSetupContext(Box::new(IndirectMatchmakingSetupContext {
        fit_score: 10, matchmaking_result: MatchmakingResult::SUCCESS_JOINED_EXISTING_GAME, max_possible_fit_score: 10,
        session_id: leader.session, user_group_id: leader.req.group_id, user_session_id: 0, ..Default::default()
    }))
}

fn failed(session: u32) -> NotifyMatchmakingFailed {
    NotifyMatchmakingFailed { matchmaking_result: MatchmakingResult::SESSION_TERMINATED, session_id: session as u64, ..Default::default() }
}

pub fn cancel_matchmaking(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let r = CancelMatchmakingRequest::from_struct(req)?;
    let p = signed_in(srv, conn)?;
    let mut gm = srv.gm.lock().unwrap();
    // No search left to cancel (matched, ended by draining, or refused): an error, as C# answers.
    let Some(q) = gm.queued(&p).map(|q| q.session) else {
        log_info!("GameManager", "{}: cancelMatchmaking {}, no search queued", p.name, r.matchmaking_session_id);
        return Err(Fail::Code(GM_ERR_UNKNOWN_MATCHMAKING_SESSION_ID));
    };
    gm.dequeue(p.id());
    notify(&p, N_MATCHMAKING_FAILED, &failed(q), true);
    Ok(Struct::new())
}

/// Draining: the searches still waiting end as a cancelled search does.
pub fn end_searches(srv: &Server) {
    let mut gm = srv.gm.lock().unwrap();
    for q in std::mem::take(&mut gm.queue) {
        log_info!("GameManager", "{}: search ended (draining)", q.player.name);
        notify(&q.player, N_MATCHMAKING_FAILED, &failed(q.session), true);
    }
}

/// A search taken out of the queue whose game could not be made or joined ends as a cancelled one.
fn search_failed(gm: &Gm, q: &Queued, game: Option<u64>) {
    if game.and_then(|g| gm.games.get(&g)).is_some_and(|g| g.has(&q.player)) {
        return;
    }
    notify(&q.player, N_MATCHMAKING_FAILED, &failed(q.session), true);
}

pub async fn run(srv: Arc<Server>) {
    let mut tick = tokio::time::interval(Duration::from_secs(5));
    tick.tick().await;
    loop {
        tick.tick().await;
        if srv.draining.load(Ordering::SeqCst) {
            continue;
        }
        let mut gm = srv.gm.lock().unwrap();
        if gm.queue.is_empty() {
            continue;
        }
        join_open_games(&srv, &mut gm);
        // A search whose game went away (crash, closed window) must not be matched.
        let all: Vec<Queued> = std::mem::take(&mut gm.queue).into_iter().filter(|q| q.player.conn.is_open()).collect();
        let mut groups: Vec<(String, Vec<Queued>)> = Vec::new();
        for q in all {
            // A club search also agrees on its format (3 on 3 or 5 on 5).
            let format = if club_three_on_three(&q.req) { "3" } else { "" };
            let key = MATCH_RULES.iter().map(|r| rule(&q.req, r)).collect::<Vec<_>>().join("|") + "|" + format;
            match groups.iter_mut().find(|(k, _)| *k == key) {
                Some((_, g)) => g.push(q),
                None => groups.push((key, vec![q])),
            }
        }
        for (_, mut users) in groups {
            while users.len() >= 2 {
                // An EASHL club game is two different clubs (OSDK_clubIdInverse is the club).
                let club = rule(&users[0].req, "OSDK_clubIdInverse");
                let Some(bi) = (1..users.len()).find(|&i| club.is_empty() || rule(&users[i].req, "OSDK_clubIdInverse") != club) else {
                    gm.queue.push(users.remove(0));
                    continue;
                };
                let b = users.remove(bi);
                let a = users.remove(0);
                // An EASHL practice is one club's game: every member who searched goes into it.
                let rest = if !rule(&a.req, "ClubIDPractice").is_empty() { std::mem::take(&mut users) } else { Vec::new() };
                let format = if club_three_on_three(&a.req) { " (3v3 club game)" } else { "" };
                log_info!("GameManager", "match: {} (host) vs {}{}{format}", a.player.name, b.player.name,
                    rest.iter().map(|r| format!(", {}", r.player.name)).collect::<String>());
                tokio::spawn(to_matchmaking_game(srv.clone(), a, Some(b), rest));
            }
            // A practice needs nobody else, but the game locks it seconds after it is made: a second pass lets
            // club mates who started together, one just before the first pass, still meet.
            if let Some(mut a) = users.pop_if(|q| !rule(&q.req, "ClubIDPractice").is_empty()) {
                if a.alone {
                    log_info!("GameManager", "match: {} practices alone", a.player.name);
                    tokio::spawn(to_matchmaking_game(srv.clone(), a, None, Vec::new()));
                } else {
                    a.alone = true;
                    users.push(a);
                }
            }
            gm.queue.extend(users);
        }
    }
}

/// A search first fills an open lobby of its mode (club and HUT searches never do, `open_for`).
fn join_open_games(srv: &Arc<Server>, gm: &mut Gm) {
    let mut i = 0;
    while i < gm.queue.len() {
        let q = &gm.queue[i];
        let open = q.player.conn.is_open().then(|| gm.games.values().find(|g| open_for(srv, gm, g, q)).map(Game::id)).flatten();
        let Some(id) = open else {
            i += 1;
            continue;
        };
        let q = gm.queue.remove(i);
        gm.games.get_mut(&id).unwrap().expected.extend(q.ids());
        log_info!("GameManager", "match: {} joins open game {id}", q.player.name);
        tokio::spawn(join_open_game(srv.clone(), id, q));
    }
}

fn open_for(srv: &Server, gm: &Gm, g: &Game, q: &Queued) -> bool {
    let d = &g.data;
    if d.game_settings.0 & GameSettings::OpenToMatchmaking.0 == 0 || !lobby(d.game_state) || outdated_member(srv, g).is_some() {
        return false;
    }
    // A club game is its two clubs' lobbies, never open to a third. The copies of a HUT game (6) trade their
    // teams only when a search made it: put into any other, a searcher gets "An error has occurred
    // transferring your Hockey Ultimate Team info to your opponent" (37 of 37 on production).
    if matches!(rule(&q.req, "OSDK_gameMode").as_str(), "5" | "6") || g.member_by_id(q.player.id()).is_some() {
        return false;
    }
    if super::game_manager::region_refuses(srv, g, &q.player) {
        return false;
    }
    // A Versus lobby whose opponent left team select may have nobody at the controller.
    if g.members.iter().any(|m| gm.split.contains_key(&m.player.conn.id)) || d.game_attribs.is_none() {
        return false;
    }
    if MATCH_RULES.iter().any(|r| normal(r, g.attr(r).unwrap_or("")) != rule(&q.req, r)) {
        return false;
    }
    // The players another search is bringing in have their seats: a third player used to take the one of
    // a pair's second player, who then got GAME_FULL.
    let coming = g.expected.iter().filter(|&&id| g.member_by_id(id).is_none()).count();
    g.members.len() + coming + q.size() <= g.player_capacity()
}

/// Its rank label, when the game is a ranked one.
async fn display(srv: &Server, game: u64, name: &str) -> Option<ranked::Display> {
    let ranked = srv.gm.lock().unwrap().games.get(&game).is_some_and(Game::is_ranked);
    if ranked { ranked::fetch(&srv.cfg, name).await } else { None }
}

async fn join(srv: &Arc<Server>, game: u64, q: &Queued, reason: GameSetupReason) -> Result<(), String> {
    let d = display(srv, game, &q.player.name).await;
    games::join(srv, game, &q.player, reason, d.as_ref()).await.map_err(|e| format!("error 0x{e:08X}"))
}

/// These searches are done with the game, joined or not: a seat one of them did not take is open again.
fn arrived<'a>(gm: &mut Gm, game: u64, searches: impl IntoIterator<Item = &'a Queued>) {
    if let Some(g) = gm.games.get_mut(&game) {
        let ids: Vec<i64> = searches.into_iter().flat_map(Queued::ids).collect();
        g.expected.retain(|id| !ids.contains(id));
    }
}

async fn join_open_game(srv: Arc<Server>, game: u64, q: Queued) {
    let r = async {
        join(&srv, game, &q, matchmaking_reason(q.session, MatchmakingResult::SUCCESS_JOINED_EXISTING_GAME)).await?;
        add_companions(&srv, game, &q).await
    }.await;
    arrived(&mut srv.gm.lock().unwrap(), game, [&q]);
    if let Err(e) = r {
        log_warn!("GameManager", "{} could not join game {game}: {e}", q.player.name);
        search_failed(&srv.gm.lock().unwrap(), &q, Some(game));
    }
}

/// A search asks for its topology: Team Play, Drop-In and club games a dedicated server; every
/// other online game too when VersusOnGameServer is on (game_manager::on_game_server); else the
/// configured one.
fn topology_for(srv: &Server, r: &StartMatchmakingRequest) -> Topology {
    let size = r.criteria_data.game_size_rule_prefs.max_player_capacity;
    if r.network_topology == GameNetworkTopology::CLIENT_SERVER_DEDICATED && size > 2 {
        return Topology::Dedicated;
    }
    if super::game_manager::on_game_server(srv, &rule(r, "OSDK_gameMode")) {
        return Topology::Dedicated;
    }
    Topology::parse(&srv.cfg.zamboni_topology)
}

/// The game a search makes (ServerGame.CreateMatchmadeAsync): its rules' first values as the game's
/// attributes (a rule named twice, unnamed or with no value is left out), sized as it asks.
fn matchmade_request(r: &StartMatchmakingRequest, topology: Topology) -> CreateGameRequest {
    let mut attribs: Vec<(String, String)> = Vec::new();
    for x in r.criteria_data.generic_rule_prefs_list.iter().flatten() {
        if let (Some(n), Some(v)) = (&x.rule_name, x.desired_values.as_ref().and_then(|v| v.first())) {
            if !attribs.iter().any(|(k, _)| k == n) {
                set_attr(&mut attribs, n, v.clone());
            }
        }
    }
    let mut slots = r.criteria_data.game_size_rule_prefs.max_player_capacity.max(2);
    if !rule(r, "ClubIDPractice").is_empty() {
        slots = slots.max(PRACTICE_PLACES);
    }
    if rule(r, "OSDK_gameMode") == "5" {
        if club_three_on_three(r) {
            // As a 3 on 3 lobby session has: 8 players. Its periods are a 5 on 5 club game's.
            slots = slots.min(THREE_ON_THREE_PLAYERS as u16);
        } else if attribs.iter().any(|(k, _)| k == "Skaters") {
            set_attr(&mut attribs, "Skaters", "5".into()); // "abstain" too
        }
    }
    CreateGameRequest {
        entry_criteria_map: r.entry_criteria_map.clone(),
        game_attribs: Some(attribs),
        game_entry_type: r.game_entry_type,
        game_protocol_version_string: r.game_protocol_version_string.clone(),
        game_settings: r.game_settings,
        host_network_address_list: Some(vec![]),
        ignore_entry_criteria_with_invite: r.ignore_entry_criteria_with_invite,
        joining_slot_type: SlotType::SLOT_PUBLIC,
        max_player_capacity: r.max_player_capacity,
        mesh_attribs: Some(vec![]),
        network_topology: if topology == Topology::Dedicated { GameNetworkTopology::CLIENT_SERVER_DEDICATED } else { GameNetworkTopology::CLIENT_SERVER_PEER_HOSTED },
        presence_mode: PresenceMode::PRESENCE_MODE_STANDARD,
        queue_capacity: 0,
        // 2 for Versus, up to 12 for Team Play and Drop-In (more searchers join it as an open game).
        slot_capacities: Some(vec![0, slots]),
        voip_network: VoipTopology::VOIP_DISABLED,
        ..Default::default()
    }
}

/// A head-to-head search (not a team mode's dedicated game) that plays on a game server.
fn head_to_head(srv: &Server, r: &StartMatchmakingRequest) -> bool {
    let size = r.criteria_data.game_size_rule_prefs.max_player_capacity;
    !(r.network_topology == GameNetworkTopology::CLIENT_SERVER_DEDICATED && size > 2)
        && super::game_manager::on_game_server(srv, &rule(r, "OSDK_gameMode"))
}

/// Peer hosted when either player is far from the server (`far` ms or more: another continent, the
/// far coast, a bad route), so long as the direct path is no longer than the way through the server.
/// Two players near the server play on it: there a late input repeats, peer hosted it freezes both.
fn plays_direct((direct, a, b): (i32, i32, i32), far: i32) -> bool {
    direct >= 0 && a >= 0 && b >= 0 && a.max(b) >= far && direct <= a + b
}

/// No direct answer from a pair that would play peer hosted with one: the pings of one probe can all
/// be lost while the routers open.
fn worth_another_probe((direct, a, b): (i32, i32, i32), far: i32) -> bool {
    direct < 0 && plays_direct((0, a, b), far)
}

/// `PeerIfFar`: peer hosted when both players are outside North America (PeerOnlyOutsideNorthAmerica)
/// and one is far from the server (PeerWhenFaster, PeerFarMs); else the game server. Takes up to a few seconds.
async fn peer_if_far(srv: &Server, a: &Queued, b: &Queued, topology: Topology) -> Topology {
    if !srv.cfg.peer_when_faster || srv.cfg.match_server_url.is_empty() {
        return topology;
    }
    let (na, nb) = (&a.player.name, &b.player.name);
    let (ra, rb) = (srv.regions.of(a.player.conn.peer.ip()), srv.regions.of(b.player.conn.peer.ip()));
    if srv.cfg.peer_only_outside_north_america && !(regions::outside_na(ra) && regions::outside_na(rb)) {
        log_info!("GameManager", "match: {na} vs {nb}: regions {ra}/{rb}, peer hosted only outside North America -> game server");
        return topology;
    }
    let far = srv.cfg.peer_far_ms;
    let probe = || crate::links::matchserver::peer_probe(&srv.cfg, a.player.user.external_id, b.player.user.external_id);
    let mut result = probe().await;
    if result.as_ref().is_ok_and(|r| worth_another_probe(*r, far)) {
        log_info!("GameManager", "match: {na} vs {nb}: no direct answer, probing again");
        // A second probe that cannot run leaves the first one's answer.
        result = probe().await.or(result);
    }
    match result {
        Err(why) => {
            log_info!("GameManager", "match: {na} vs {nb}: no direct probe ({why}), regions {ra}/{rb} -> game server");
            topology
        }
        Ok(r) => {
            let peer = plays_direct(r, far);
            let (direct, sa, sb) = r;
            log_info!(
                "GameManager",
                "match: {na} vs {nb}: direct {direct} ms, server {sa}/{sb} ms, far {far}, regions {ra}/{rb} -> {}",
                if peer { "peer hosted" } else { "game server" }
            );
            if peer { Topology::PeerHosted } else { topology }
        }
    }
}

async fn to_matchmaking_game(srv: Arc<Server>, host: Queued, guest: Option<Queued>, more: Vec<Queued>) {
    let mut made = None;
    let r: Result<(), String> = async {
        let mut topology = topology_for(&srv, &host.req);
        if let Some(guest) = guest.as_ref().filter(|_| topology == Topology::Dedicated && more.is_empty() && head_to_head(&srv, &host.req)) {
            topology = peer_if_far(&srv, &host, guest, topology).await;
        }
        let made_for = std::iter::once(&host).chain(&guest).chain(&more).flat_map(Queued::ids).collect();
        let id = games::create_linked(&srv, &host.player, matchmade_request(&host.req, topology), topology, made_for).await.ok_or("no slots")?;
        made = Some(id);
        join(&srv, id, &host, matchmaking_reason(host.session, MatchmakingResult::SUCCESS_CREATED_GAME)).await?;
        if let Some(guest) = &guest {
            tokio::time::sleep(Duration::from_secs(1)).await;
            join(&srv, id, guest, matchmaking_reason(guest.session, MatchmakingResult::SUCCESS_JOINED_EXISTING_GAME)).await?;
        }
        add_companions(&srv, id, &host).await?;
        if let Some(guest) = &guest {
            add_companions(&srv, id, guest).await?;
        }
        for joiner in &more {
            let room = srv.gm.lock().unwrap().games.get(&id).is_some_and(Game::has_space);
            if !joiner.player.conn.is_open() || !room {
                continue;
            }
            tokio::time::sleep(Duration::from_millis(500)).await;
            join(&srv, id, joiner, matchmaking_reason(joiner.session, MatchmakingResult::SUCCESS_JOINED_EXISTING_GAME)).await?;
            add_companions(&srv, id, joiner).await?;
        }
        Ok(())
    }.await;
    if let Some(id) = made {
        arrived(&mut srv.gm.lock().unwrap(), id, std::iter::once(&host).chain(&guest).chain(&more));
    }
    if let Err(e) = r {
        log_warn!("GameManager", "match: game for {} failed: {e}", host.player.name);
        let gm = srv.gm.lock().unwrap();
        for q in std::iter::once(&host).chain(&guest).chain(&more) {
            search_failed(&gm, q, made);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::{plays_direct, worth_another_probe};
    use crate::config::Config;

    // (direct, one player to the server, the other), ms: probes from production, 2026-12-12 to 22.
    #[test]
    fn two_players_near_the_server_play_on_it() {
        let far = Config::default().peer_far_ms;
        for p in [(11, 37, 27), (18, 30, 39), (5, 37, 34), (28, 42, 42), (33, 44, 53)] {
            assert!(!plays_direct(p, far), "{p:?}");
        }
    }

    #[test]
    fn a_player_far_from_the_server_plays_peer_hosted() {
        let far = Config::default().peer_far_ms;
        // Both in Europe; America and Europe; the far coast and the near one.
        for p in [(48, 121, 110), (9, 90, 101), (110, 24, 103), (144, 130, 31), (99, 22, 112), (67, 68, 23), (92, 77, 41)] {
            assert!(plays_direct(p, far), "{p:?}");
        }
        // No direct path, one longer than the way through the server, a ping not known.
        for p in [(-1, 120, 120), (190, 120, 30), (20, -1, 120)] {
            assert!(!plays_direct(p, far), "{p:?}");
        }
    }

    #[test]
    fn a_far_pair_is_probed_again_when_no_ping_came_back() {
        let far = Config::default().peer_far_ms;
        // 2026-12-22: 48 ms apart in every other match, one probe without an answer, and the
        // match was played on the server.
        assert!(worth_another_probe((-1, 110, 119), far));
        assert!(worth_another_probe((-1, 119, 30), far));
        assert!(!worth_another_probe((48, 110, 119), far));
        assert!(!worth_another_probe((-1, 37, 27), far));
        assert!(!worth_another_probe((-1, -1, 119), far));
    }
}
