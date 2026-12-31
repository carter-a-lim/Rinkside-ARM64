//! Games (C# `ServerGame`, and `ServerManager`'s games and matchmaking queue): who is in which game,
//! the replicated game data and roster, and the notifications a join, a leave and a game's end
//! send, in C#'s order. One lock (`Server::gm`) holds every game, search and game list; nothing
//! under it waits (notifications only queue frames).
//!
//! A player is in one game at a time: joining one leaves any other (C# let a join lag a leave and
//! a disconnect left only one game).
//!
//! A relayed or dedicated game asks its game server link (links/gameserver.rs) for an instance
//! while it is made, and the link for each player's place on it as they join; both waits happen
//! outside the lock. A game the link gives no instance plays peer hosted, as in C#. Observers
//! (observers.rs) watch a dedicated game from its relay: they hear about the game, are never its
//! players, and a mid-match one replays the events since the game left its lobby.

use std::collections::{BTreeMap, HashMap, HashSet, VecDeque};
use std::sync::Arc;
use std::time::Instant;

use blaze_proto::tdf::{ObjectId, ObjectType};
use blaze_proto::types::*;

use crate::links::gameserver;
use crate::log::{log_info, log_warn};
use crate::state::{Player, Server, NOTIFY_EXTENDED_DATA_UPDATE, USER_SESSIONS};

pub const GAME_MANAGER: u16 = 4;
pub const N_MATCHMAKING_FAILED: u16 = 10;
pub const N_GAME_REMOVED: u16 = 16;
pub const N_GAME_SETUP: u16 = 20;
pub const N_PLAYER_JOINING: u16 = 21;
pub const N_PLAYER_JOIN_COMPLETED: u16 = 30;
pub const N_PLAYER_REMOVED: u16 = 40;
pub const N_GAME_ATTRIB_CHANGE: u16 = 80;
pub const N_PLAYER_ATTRIB_CHANGE: u16 = 90;
pub const N_GAME_STATE_CHANGE: u16 = 100;
pub const N_GAME_SETTINGS_CHANGE: u16 = 110;
pub const N_GAME_SESSION_UPDATED: u16 = 115;
pub const N_GAME_PLAYER_STATE_CHANGE: u16 = 116;
pub const N_GAME_LIST_UPDATE: u16 = 201;
pub const N_ADMIN_LIST_CHANGE: u16 = 202;

pub const GM_ERR_INVALID_GAME_ID: u32 = 131076;
pub const GM_ERR_GAME_FULL: u32 = 262148;
pub const GM_ERR_PROTOCOL_MISMATCH: u32 = 655364;
pub const GM_ERR_GAME_IN_PROGRESS: u32 = 720900;
pub const GM_ERR_PERMISSION_DENIED: u32 = 1966084;
pub const GM_ERR_INVALID_GAME_STATE_ACTION: u32 = 393220;
pub const GM_ERR_SLOT_OCCUPIED: u32 = 917508;
pub const GM_ERR_ALREADY_GAME_MEMBER: u32 = 6750212;
pub const GM_ERR_JOIN_PLAYER_FAILED: u32 = 7077892;
pub const GM_ERR_GAME_ENTRY_CRITERIA_FAILED: u32 = 7274500;
pub const GM_ERR_UNKNOWN_MATCHMAKING_SESSION_ID: u32 = 13172740;
pub const GM_ERR_NO_JOINABLE_GAMES: u32 = 13303812;

/// A peer-hosted Versus game's IN_GAME to its puck drop: loading and the intro (C#, measured).
const PEER_LOAD_AND_INTRO_SECONDS: f64 = 45.0;
/// EASHL 3 on 3: eight players at most whatever the slots (GameManager.ThreeOnThreePlayers).
pub const THREE_ON_THREE_PLAYERS: usize = 8;
const ACCOUNT_LOCALE: u32 = 1701729619;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Topology {
    PeerHosted,
    Relayed,
    Dedicated,
}

impl Topology {
    /// `ZamboniTopology` as the config names it (Enum.TryParse: anything else is PeerHosted).
    pub fn parse(s: &str) -> Topology {
        match s {
            "Relayed" => Topology::Relayed,
            "Dedicated" => Topology::Dedicated,
            _ => Topology::PeerHosted,
        }
    }

    fn blaze(self) -> GameNetworkTopology {
        match self {
            Topology::Dedicated => GameNetworkTopology::CLIENT_SERVER_DEDICATED,
            _ => GameNetworkTopology::CLIENT_SERVER_PEER_HOSTED,
        }
    }

    pub fn name(self) -> &'static str {
        match self {
            Topology::PeerHosted => "PeerHosted",
            Topology::Relayed => "Relayed",
            Topology::Dedicated => "Dedicated",
        }
    }
}

pub struct Member {
    pub player: Arc<Player>,
    pub entry: ReplicatedGamePlayer,
}

/// What a game's members heard after their setup (ServerGame.GameEvent): a mid-match observer is
/// set up as the game left its lobby and then hears these in order.
#[derive(Clone)]
pub enum GameEvent {
    /// `roster`: the players when the game left its lobby (on that change only).
    StateChanged { from: GameState, to: GameState, roster: Option<Vec<ReplicatedGamePlayer>> },
    PlayerJoined(ReplicatedGamePlayer),
    PlayerLeft(i64, PlayerRemovedReason),
}

/// Only the events since the match began are replayed; at most this many are kept.
const MAX_EVENTS: usize = 256;

pub struct Game {
    pub roster_save: super::private_roster::Session,
    pub format_clients: HashSet<u64>,
    pub last_format: Option<Instant>,
    pub data: ReplicatedGameData,
    /// The players with their roster entries, in join order.
    pub members: Vec<Member>,
    /// Observers with the entry their own setup named them by (never players).
    pub observers: Vec<Member>,
    /// Minted observer names not signed in yet (upper-cased), with when (they hold a place).
    pub pending_observers: HashMap<String, Instant>,
    pub topology: Topology,
    /// Made peer hosted, not for want of a game server instance (create_linked).
    pub asked_peer: bool,
    /// The game server instance (host, port) of a relayed or dedicated game.
    pub instance: Option<(String, u16)>,
    /// Made by matchmaking (only such Versus games are ranked).
    pub matchmade: bool,
    /// The players a search is bringing in (ids): their seats are no other search's.
    pub expected: Vec<i64>,
    /// The settings as the lobby had them (the host closes every game to go to lineups).
    pub lobby_settings: GameSettings,
    pub in_game_since: Option<Instant>,
    /// Play began on the game's dedicated server (its puck drop, reported by the relay).
    pub match_started_at: Option<Instant>,
    pub last_played: Option<f64>,
    events: VecDeque<GameEvent>,
    /// Joining the match in progress: positions and parts (midmatch.rs), and its joins' way to
    /// the copies and the relay (midmatch_flow.rs). Afresh each time the game enters IN_GAME.
    pub mid: super::midmatch::MidMatch,
    pub flow: super::midmatch_flow::Flow,
    /// An RSWCH push is waiting (at most one a second).
    pub watch_push_pending: bool,
    topology_reported: bool,
}

impl Game {
    pub fn id(&self) -> u64 {
        self.data.game_id
    }

    pub fn attr(&self, k: &str) -> Option<&str> {
        attr(&self.data.game_attribs, k)
    }

    pub fn has(&self, p: &Player) -> bool {
        self.members.iter().any(|m| std::ptr::eq(&*m.player, p))
    }

    pub fn member_by_id(&self, account: i64) -> Option<&Member> {
        self.members.iter().find(|m| m.player.id() == account)
    }

    /// Who hears about the game: its players, then its observers.
    pub fn watchers(&self) -> impl Iterator<Item = &Arc<Player>> {
        self.members.iter().chain(&self.observers).map(|m| &m.player)
    }

    /// Those who came in during the match and are in it (observers to Blaze, midmatch_flow.rs).
    pub fn joiners(&self) -> impl Iterator<Item = &Arc<Player>> {
        self.observers.iter().map(|o| &o.player).filter(|p| self.mid.plays(p.id()))
    }

    /// Everyone playing: the members and the joiners.
    pub fn humans(&self) -> impl Iterator<Item = &Arc<Player>> {
        self.members.iter().map(|m| &m.player).chain(self.joiners())
    }

    /// A human's slot on the game's relay.
    pub fn relay_slot(&self, id: i64) -> Option<u8> {
        self.member_by_id(id).map(|m| m.entry.slot_id).or_else(|| self.flow.slot_of(id))
    }

    pub fn uuid(&self) -> &str {
        self.data.uuid.as_deref().unwrap_or("")
    }

    /// Was this player in the game when its match began?
    pub fn started_match(&self, id: i64) -> bool {
        matches!(self.since_lobby().first(), Some(GameEvent::StateChanged { roster: Some(r), .. }) if r.iter().any(|p| p.player_id == id))
    }

    pub fn slots(&self) -> usize {
        self.data.slot_capacities.as_deref().unwrap_or_default().iter().map(|&c| c as usize).sum()
    }

    fn observer_slots(&self) -> HashSet<u8> {
        self.observers.iter().map(|o| o.entry.slot_id).collect()
    }

    /// Places for players: the slots less those observers sit in (at most 8 in EASHL 3 on 3).
    pub fn player_capacity(&self) -> usize {
        let slots = self.slots();
        let players = slots - self.observer_slots().iter().filter(|&&s| (s as usize) < slots).count();
        if is_three_on_three(&self.data.game_attribs) { players.min(THREE_ON_THREE_PLAYERS) } else { players }
    }

    pub fn has_space(&self) -> bool {
        self.player_capacity() > self.members.len()
    }

    pub fn roster(&self) -> Vec<ReplicatedGamePlayer> {
        self.members.iter().map(|m| m.entry.clone()).collect()
    }

    /// Real seconds of play so far: on a dedicated server this Blaze or a node runs, from its puck
    /// drop (0 while the games load); on a peer-hosted game from IN_GAME less loading and the intro.
    pub fn played_seconds(&self, srv: &Server) -> Option<f64> {
        let since = self.in_game_since?;
        if self.topology == Topology::Dedicated && (srv.cfg.start_local_game_server_provider || srv.cfg.provider_link == "NodeLink") {
            return Some(self.match_started_at.map_or(0.0, |t| t.elapsed().as_secs_f64()));
        }
        Some((since.elapsed().as_secs_f64() - PEER_LOAD_AND_INTRO_SECONDS).max(0.0))
    }

    /// A state change for the replay: leaving the lobby starts the log afresh, with the roster then.
    pub fn note_state(&mut self, from: GameState, to: GameState) {
        let start = lobby(from) && !lobby(to);
        if start {
            self.events.clear();
        }
        let roster = start.then(|| self.roster());
        self.note(GameEvent::StateChanged { from, to, roster });
    }

    fn note(&mut self, e: GameEvent) {
        if self.events.len() >= MAX_EVENTS {
            self.events.pop_front();
        }
        self.events.push_back(e);
    }

    /// The events since the game last left its lobby, that change first; none in the lobby.
    pub fn since_lobby(&self) -> Vec<GameEvent> {
        if lobby(self.data.game_state) {
            return Vec::new();
        }
        let start = self.events.iter().rposition(|e| matches!(e, GameEvent::StateChanged { roster: Some(_), .. }));
        start.map(|i| self.events.iter().skip(i).cloned().collect()).unwrap_or_default()
    }

    /// Only matchmade Online Versus with the Ranked flag is rated (ResultForwarder.IsRanked).
    pub fn is_ranked(&self) -> bool {
        self.matchmade && self.data.game_settings.0 & GameSettings::Ranked.0 != 0 && self.attr("OSDK_gameMode") == Some("1")
    }

    pub fn is_eashl(&self) -> bool {
        self.attr("ClubRules").is_some_and(|r| !r.is_empty() && r != "abstain")
    }

    /// An EASHL club's practice: it has Club Rules on like a match, but is no result.
    pub fn is_practice(&self) -> bool {
        !matches!(self.attr("ClubIDPractice"), None | Some("" | "0"))
    }

    pub fn is_ultimate_team(&self) -> bool {
        self.attr("OSDK_gameMode") == Some("6")
    }
}

pub struct Queued {
    pub player: Arc<Player>,
    pub session: u32,
    pub req: StartMatchmakingRequest,
    /// A group's other members who follow the searcher in (playgroups: none until they are ported).
    pub companions: Vec<Arc<Player>>,
    /// A practice search a queue pass found alone.
    pub alone: bool,
}

impl Queued {
    pub fn size(&self) -> usize {
        1 + self.companions.len()
    }

    /// The searcher and who it brings.
    pub fn ids(&self) -> impl Iterator<Item = i64> + '_ {
        std::iter::once(&self.player).chain(&self.companions).map(|p| p.id())
    }
}

pub struct GameList {
    pub id: u32,
    pub player: Arc<Player>,
    pub req: GetGameListRequest,
    pub sent: HashSet<u64>,
    /// A user set's list (getUserSetGameListSubscription): the games of a lobby room's members
    /// (u64::MAX: a set that is no room, so none). 0: a criteria list.
    pub room: u64,
}

#[derive(Default)]
pub struct Gm {
    pub games: BTreeMap<u64, Game>,
    last_game_id: u64,
    /// Connection id -> the game its player is in.
    member_of: HashMap<u64, u64>,
    /// Searches, oldest first; one per player.
    pub queue: Vec<Queued>,
    last_session: u32,
    pub lists: BTreeMap<u32, GameList>,
    pub last_list: u32,
    /// Connection id -> when a matchmade Versus game split in team select with this player left
    /// behind (ServerGame.NoteTeamSelectSplit). Cleared by its next search.
    pub split: HashMap<u64, Instant>,
    /// Vote kicks going on, and who may not start one yet.
    pub votes: crate::components::vote_kick::Votes,
    /// Forfeit votes going on, and the games that forfeited.
    pub forfeits: crate::components::forfeit_vote::Forfeits,
}

impl Gm {
    pub fn game_of(&self, p: &Player) -> Option<u64> {
        self.member_of.get(&p.conn.id).copied().filter(|id| self.games.get(id).is_some_and(|g| g.has(p)))
    }

    /// The game the player plays in, as a member or as one who came in during the match.
    pub fn playing_in(&self, p: &Player) -> Option<u64> {
        self.game_of(p).or_else(|| p.observer().map(|t| t.game_id).filter(|id| self.games.get(id).is_some_and(|g| g.joiners().any(|j| j.id() == p.id()))))
    }

    /// The game the player only watches.
    pub fn watched_by(&self, p: &Player) -> Option<u64> {
        p.observer().map(|t| t.game_id).filter(|id| self.games.get(id).is_some_and(|g| g.observers.iter().any(|o| o.player.id() == p.id())))
    }

    pub fn queued(&self, p: &Player) -> Option<&Queued> {
        self.queue.iter().find(|q| std::ptr::eq(&*q.player, p))
    }

    /// A new search replaces the player's old one.
    pub fn enqueue(&mut self, player: Arc<Player>, req: StartMatchmakingRequest, companions: Vec<Arc<Player>>) -> u32 {
        self.last_session = self.last_session.wrapping_add(1);
        let id = player.id();
        self.queue.retain(|q| q.player.id() != id);
        self.queue.push(Queued { player, session: self.last_session, req, companions, alone: false });
        self.last_session
    }

    pub fn dequeue(&mut self, account: i64) -> Option<Queued> {
        let i = self.queue.iter().position(|q| q.player.id() == account)?;
        Some(self.queue.remove(i))
    }
}

// ---- attribute maps (C# SortedDictionary<string, string>: kept sorted by key) ----

pub fn attr<'a>(m: &'a Option<Vec<(String, String)>>, k: &str) -> Option<&'a str> {
    m.as_ref()?.iter().find(|(x, _)| x == k).map(|(_, v)| v.as_str())
}

pub fn set_attr(m: &mut Vec<(String, String)>, k: &str, v: String) {
    match m.binary_search_by(|(x, _)| x.as_str().cmp(k)) {
        Ok(i) => m[i].1 = v,
        Err(i) => m.insert(i, (k.to_string(), v)),
    }
}

/// A map off the wire as a SortedDictionary holds it: sorted, a repeated key's last value.
pub fn sorted(m: Option<Vec<(String, String)>>) -> Option<Vec<(String, String)>> {
    m.map(|v| {
        let b: BTreeMap<String, String> = v.into_iter().collect();
        b.into_iter().collect()
    })
}

/// Arcade is a fixed Drop-In format. Unlike standard 3v3 there is no expansion to 5v5.
pub fn arcade_drop_in(a: &Option<Vec<(String, String)>>) -> bool {
    attr(a, "OSDK_gameMode") == Some("3") && attr(a, "ClubRules") == Some("1") &&
        attr(a, "Skaters") == Some("33") && matches!(attr(a, "ClubIDPractice"), None | Some("" | "0"))
}

pub fn is_three_on_three(a: &Option<Vec<(String, String)>>) -> bool {
    arcade_drop_in(a) || is_three_on_three_session(a) || (attr(a, "OSDK_gameMode") == Some("5") && attr(a, "Skaters") == Some("3"))
}

/// The lobby session's kind only: its host can change the format; a club game's is its search's.
fn is_three_on_three_session(a: &Option<Vec<(String, String)>>) -> bool {
    attr(a, "OSDK_gameMode") == Some("3") && attr(a, "ClubRules") == Some("1") && attr(a, "Skaters") == Some("3")
}

/// Rules a search sent "abstain" for get the values a Versus search sends; NHL_TEST_PERIOD_LENGTH
/// (rigs) sets every game's period length.
fn with_rule_values(a: Option<Vec<(String, String)>>) -> Option<Vec<(String, String)>> {
    let a = sorted(a);
    let arcade = arcade_drop_in(&a);
    let mut a = a?;
    // Only server-issued private roster state may reach a joining client.
    a.retain(|(k, _)| !matches!(k.as_str(), "RSHost" | "RSRoster" | "RSLoad") && !k.starts_with("RH"));
    for (rule, value) in [("PeriodLength", "5"), ("Rules", "1"), ("Injuries", "1"), ("Fighting", "1"), ("Penalties", "1")] {
        if a.iter().any(|(k, v)| k == rule && v == "abstain") {
            set_attr(&mut a, rule, value.to_string());
        }
    }
    if arcade {
        set_attr(&mut a, "PeriodLength", "3".to_string());
    }
    let test = std::env::var("NHL_TEST_PERIOD_LENGTH").ok().and_then(|m| m.parse::<i32>().ok()).filter(|&m| m > 0);
    if let (Some(minutes), true) = (test, a.iter().any(|(k, _)| k == "PeriodLength")) {
        set_attr(&mut a, "PeriodLength", minutes.to_string());
    }
    Some(a)
}

/// FNV-1 as EA's Blaze hashes protocol versions (with the 32-bit offset basis, as C# has it).
fn protocol_hash(v: &str) -> u64 {
    v.bytes().fold(2166136261u64, |h, c| h.wrapping_mul(16777619) ^ c as u64)
}

pub fn uuid() -> String {
    let mut b = [0u8; 16];
    let _ = getrandom::fill(&mut b);
    b[6] = (b[6] & 0x0F) | 0x40;
    b[8] = (b[8] & 0x3F) | 0x80;
    let h: String = b.iter().map(|x| format!("{x:02x}")).collect();
    format!("{}-{}-{}-{}-{}", &h[0..8], &h[8..12], &h[12..16], &h[16..20], &h[20..32])
}

pub fn now_s() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0)
}

pub fn removed_reason_name(r: PlayerRemovedReason) -> String {
    let names = ["PLAYER_JOIN_TIMEOUT", "PLAYER_CONN_LOST", "BLAZESERVER_CONN_LOST", "MIGRATION_FAILED", "GAME_DESTROYED",
        "GAME_ENDED", "PLAYER_LEFT", "GROUP_LEFT", "PLAYER_KICKED", "PLAYER_KICKED_WITH_BAN", "PLAYER_JOIN_FROM_QUEUE_FAILED",
        "PLAYER_RESERVATION_TIMEOUT", "HOST_EJECTED"];
    names.get(r.0 as usize).map(|s| s.to_string()).unwrap_or_else(|| r.0.to_string())
}

pub fn state_name(s: GameState) -> String {
    match s.0 {
        0 => "NEW_STATE", 1 => "INITIALIZING", 2 => "VIRTUAL", 4 => "POST_GAME", 5 => "MIGRATING", 6 => "DESTRUCTING",
        7 => "RESETABLE", 8 => "REPLAY_SETUP", 130 => "PRE_GAME", 131 => "IN_GAME",
        n => return n.to_string(),
    }.to_string()
}

pub fn lobby(s: GameState) -> bool {
    s == GameState::INITIALIZING || s == GameState::PRE_GAME
}

pub fn notify<T: blaze_proto::Message>(p: &Player, id: u16, body: &T, wait_until_free: bool) {
    p.conn.notify(GAME_MANAGER, id, body, wait_until_free);
}

// ---- setup reasons (ServerGame.*Reason) ----

pub fn created_reason() -> GameSetupReason {
    GameSetupReason::DatalessSetupContext(Box::new(DatalessSetupContext { setup_context: DatalessContext::CREATE_GAME_SETUP_CONTEXT }))
}

pub fn joined_reason() -> GameSetupReason {
    GameSetupReason::DatalessSetupContext(Box::new(DatalessSetupContext { setup_context: DatalessContext::JOIN_GAME_SETUP_CONTEXT }))
}

pub fn reset_server_reason() -> GameSetupReason {
    GameSetupReason::ResetDedicatedServerSetupContext(Box::default())
}

pub fn matchmaking_reason(session: u32, result: MatchmakingResult) -> GameSetupReason {
    GameSetupReason::MatchmakingSetupContext(Box::new(MatchmakingSetupContext {
        fit_score: 10, matchmaking_result: result, max_possible_fit_score: 10, session_id: session, user_session_id: 0,
    }))
}

// ---- making, joining, leaving and ending games ----

/// The Xbox client reaches a dedicated server as an XLSP server: the site it found ("gos-core")
/// and the service id DirtySock passes to XNetServerToInAddr. It ignores a plain IP address.
const XLSP_SITE: &str = "gos-core";
const XLSP_SERVICE_ID: u32 = 1161889797;
/// A dedicated game's host and admin: its game server.
pub const GAME_SERVER_ID: i64 = 123;

/// ServerGame.CreateAsync: a new game in its lobby, then (relayed or dedicated) an instance from
/// the game server link, asked for outside the lock. None from the link: the game plays peer hosted,
/// its topology, host slot and host address made over (left as asked, a dedicated game's creator
/// waited for a server that never came), as C# does.
pub async fn create_linked(srv: &Arc<Server>, host: &Arc<Player>, req: CreateGameRequest, asked: Topology, made_for: Vec<i64>) -> Option<u64> {
    let matchmade = !made_for.is_empty();
    let protocol = req.game_protocol_version_string.clone().unwrap_or_default();
    let game_id = new_game_id(srv).await?;
    let (id, uuid, site, max) = {
        let mut gm = srv.gm.lock().unwrap();
        let id = create(&mut gm, host, req, asked, matchmade, game_id)?;
        gm.games.get_mut(&id)?.expected = made_for;
        let g = &gm.games[&id];
        super::events::push(srv, serde_json::json!({"kind": "game_created", "game": id, "name": host.name,
            "mode": super::presence::mode_of(g), "topology": asked.name(), "matchmade": matchmade}));
        (id, g.uuid().to_string(), g.data.ping_site_alias.clone(), i32::from(g.data.max_player_capacity))
    };
    if asked == Topology::PeerHosted {
        log_info!("ServerGame", "game {id}: peer hosted");
        return Some(id);
    }
    let instance = gameserver::reserve(srv, site.as_deref(), id, &uuid, asked, &protocol, max).await;
    let mut gm = srv.gm.lock().unwrap();
    let g = gm.games.get_mut(&id)?;
    let ip = instance.as_ref().and_then(|(h, _)| h.parse::<std::net::Ipv4Addr>().ok());
    let (Some((host_name, port)), Some(ip)) = (instance, ip) else {
        log_info!("ServerGame", "game {id}: {} asked, no game server instance: peer hosted", asked.name());
        g.topology = Topology::PeerHosted;
        let address = host.ext.lock().unwrap().address.clone();
        let d = &mut g.data;
        d.network_topology = Topology::PeerHosted.blaze();
        d.host_network_address_list = Some(address.into_iter().collect());
        d.topology_host_info = HostInfo { player_id: host.id(), slot_id: 0 };
        return Some(id);
    };
    let d = &mut g.data;
    d.host_network_address_list = Some(vec![if asked == Topology::Dedicated {
        NetworkAddress::XboxServerAddress(Box::new(BlazeXboxServerAddress { port, site_name: Some(XLSP_SITE.into()), sid: XLSP_SERVICE_ID }))
    } else {
        NetworkAddress::IpAddress(Box::new(BlazeIpAddress { ip: u32::from(ip), port }))
    }]);
    if asked == Topology::Dedicated {
        d.admin_player_list = Some(vec![GAME_SERVER_ID, host.user.blaze_id]);
        d.topology_host_info = HostInfo { player_id: GAME_SERVER_ID, slot_id: u8::MAX };
        d.topology_host_session_id = GAME_SERVER_ID as u64;
        d.game_state = GameState::PRE_GAME;
        // Players' games send faceoff checkpoints to the relay's observer port; spectators get
        // RSREL with their token.
        set_attr(d.game_attribs.get_or_insert_with(Vec::new), "RSREL", format!("{host_name}:{port}"));
    }
    log_info!("ServerGame", "game {id}: {} on {host_name}:{port}", asked.name());
    g.instance = Some((host_name, port));
    Some(id)
}

/// Game ids: the database's shared sequence (C# `Database.GetNextGameId`), else this process counts.
/// Some(0): count here. None: the database failed (C# answers ERR_SYSTEM).
pub async fn new_game_id(srv: &Server) -> Option<u64> {
    let Some(db) = &srv.db else { return Some(0) };
    match db.next_game_id().await {
        Ok(id) => Some(id),
        Err(e) => {
            crate::log::log_warn!("Database", "no game id from the sequence: {e}");
            None
        }
    }
}

/// A new game in its lobby (the ServerGame constructor): its creator is admin and platform host.
pub fn create(gm: &mut Gm, host: &Arc<Player>, req: CreateGameRequest, asked: Topology, matchmade: bool, id: u64) -> Option<u64> {
    let mut caps = req.slot_capacities.clone().unwrap_or_default();
    // Reserve physical slots for expansion. player_capacity still enforces
    // the current format, including joins by invitation.
    if !matchmade && is_three_on_three_session(&req.game_attribs) && matches!(caps.as_slice(), [8, 0] | [0, 8]) {
        for n in &mut caps { if *n == 8 { *n = 12; } }
    }
    if caps.len() < 2 {
        return None; // C# indexes the first two slot capacities: ERR_SYSTEM
    }
    let id = if id != 0 {
        id
    } else {
        gm.last_game_id += 1;
        gm.last_game_id
    };
    let ext = host.ext.lock().unwrap().clone();
    let peer = asked == Topology::PeerHosted;
    let version = req.game_protocol_version_string.clone().unwrap_or_default();
    let data = ReplicatedGameData {
        admin_player_list: Some(vec![host.id()]),
        entry_criteria_map: req.entry_criteria_map,
        game_attribs: with_rule_values(req.game_attribs),
        game_id: id,
        game_name: Some(format!("game{id}")),
        game_protocol_version_hash: protocol_hash(&version),
        game_protocol_version_string: req.game_protocol_version_string,
        game_reporting_id: id,
        game_settings: req.game_settings,
        game_state: GameState::INITIALIZING,
        game_type_name: req.game_type_name,
        // Peer hosted: clients connect to the host's own address.
        host_network_address_list: Some(match (&ext.address, peer) {
            (Some(a), true) => vec![a.clone()],
            _ => vec![],
        }),
        ignore_entry_criteria_with_invite: req.ignore_entry_criteria_with_invite,
        max_player_capacity: caps[0].wrapping_add(caps[1]),
        mesh_attribs: req.mesh_attribs,
        network_qos_data: ext.qos_data,
        network_topology: asked.blaze(),
        ping_site_alias: ext.best_ping_site_alias,
        // The host joins first and sits in slot 0; clients pick the host by this slot.
        platform_host_info: HostInfo { player_id: host.user.blaze_id, slot_id: 0 },
        presence_mode: req.presence_mode,
        queue_capacity: 3,
        server_not_resetable: req.server_not_resetable,
        shared_seed: id as u32,
        slot_capacities: Some(caps),
        team_ids: req.team_ids,
        topology_host_info: HostInfo { player_id: host.id(), slot_id: if peer { 0 } else { 1 } },
        topology_host_session_id: host.id() as u64,
        uuid: Some(uuid()),
        voip_network: VoipTopology::VOIP_DISABLED,
        xnet_nonce: Some(vec![]),
        xnet_session: Some(vec![]),
        ..Default::default()
    };
    gm.games.insert(id, Game {
        roster_save: Default::default(),
        format_clients: HashSet::new(), last_format: None,
        lobby_settings: data.game_settings,
        data,
        members: Vec::new(),
        observers: Vec::new(),
        pending_observers: HashMap::new(),
        topology: asked,
        asked_peer: peer,
        instance: None,
        matchmade,
        expected: Vec::new(),
        in_game_since: None,
        match_started_at: None,
        last_played: None,
        events: VecDeque::new(),
        watch_push_pending: false,
        topology_reported: false,
        mid: Default::default(),
        flow: Default::default(),
    });
    Some(id)
}

/// A join that took a slot on a relayed or dedicated game: the link must take the player there.
struct Placing {
    uuid: String,
    site: Option<String>,
    instance: Option<(String, u16)>,
    slot: u8,
}

/// ServerGame.AddGameParticipant: the player into the roster in the first free slot; on a relayed
/// or dedicated game the link takes the player's place there (outside the lock), and a refusal takes
/// the join back out (GAME_FULL). Then the player is told why (NotifyGameSetup) and the others that
/// it is joining. Err: the Blaze error (no game, no slot, the game server refusing).
pub async fn join(srv: &Arc<Server>, game_id: u64, p: &Arc<Player>, reason: GameSetupReason,
    display: Option<&super::ranked::Display>) -> Result<(), u32> {
    join_invited(srv, game_id, p, reason, display, 0).await
}

pub async fn join_invited(srv: &Arc<Server>, game_id: u64, p: &Arc<Player>, reason: GameSetupReason,
    display: Option<&super::ranked::Display>, tag: u64) -> Result<(), u32> {
    let placing = {
        let mut gm = srv.gm.lock().unwrap();
        match begin(srv, &mut gm, game_id, p, &reason, display, tag)? {
            None => return Ok(()),
            Some(placing) => placing,
        }
    };
    if let Some(pl) = placing {
        let ok = gameserver::join(srv, &pl.uuid, pl.site.as_deref(), pl.instance.as_ref(), pl.slot, p.conn.peer.ip()).await;
        if !ok {
            let mut gm = srv.gm.lock().unwrap();
            log_warn!("ServerGame", "game {game_id}: the game server did not take {} (slot {}): GAME_FULL", p.name, pl.slot);
            take_back(srv, &mut gm, game_id, p);
            return Err(GM_ERR_GAME_FULL);
        }
    }
    let mut gm = srv.gm.lock().unwrap();
    finish(srv, &mut gm, game_id, p, reason)
}

/// The join's first half, under the lock. Ok(None): nothing more to do (already in the game);
/// Ok(Some(None)): placed, no game server; Ok(Some(Some(_))): the link must place it.
fn begin(srv: &Arc<Server>, gm: &mut Gm, game_id: u64, p: &Arc<Player>, reason: &GameSetupReason,
    display: Option<&super::ranked::Display>, tag: u64) -> Result<Option<Option<Placing>>, u32> {
    let target = gm.games.get_mut(&game_id).ok_or(GM_ERR_INVALID_GAME_ID)?;
    if !target.has(p) && !target.roster_save.admit(p.user.external_id, tag) {
        return Err(GM_ERR_GAME_ENTRY_CRITERIA_FAILED);
    }
    // One game per player.
    if let Some(other) = gm.game_of(p).filter(|&g| g != game_id) {
        remove(srv, gm, other, p, PlayerRemovedReason::PLAYER_LEFT, false);
    }
    let game = gm.games.get_mut(&game_id).ok_or(GM_ERR_INVALID_GAME_ID)?;
    if !game.topology_reported {
        game.topology_reported = true;
        srv.telemetry.event(game_id, "topology", None, None, Some(serde_json::json!({
            "mode": game.attr("OSDK_gameMode"), "topology": game.topology.name(), "ranked": game.is_ranked(),
            "eashl": game.is_eashl(), "capacity": game.data.max_player_capacity, "matchmade": game.matchmade,
            "protocol": game.data.game_protocol_version_string,
        })));
    }
    if game.has(p) {
        // Already in it: told again, nothing changes.
        let setup = NotifyGameSetup { game_data: game.data.clone(), game_roster: Some(game.roster()), game_setup_reason: Some(reason.clone()), ..Default::default() };
        notify(p, N_GAME_SETUP, &setup, true);
        return Ok(None);
    }
    // Never a slot an observer is in.
    let used: HashSet<u8> = game.members.iter().map(|m| m.entry.slot_id).chain(game.observer_slots()).collect();
    let Some(slot) = (0..game.slots()).map(|s| s as u8).find(|s| !used.contains(s)) else {
        // RollBackFailedJoins: nothing of the join stays; a game left empty ends.
        if game.members.is_empty() {
            end(srv, gm, game_id);
        }
        return Err(GM_ERR_GAME_FULL);
    };
    let mut entry = replicated_player(p, slot, game_id, game.topology == Topology::Dedicated);
    if game.topology == Topology::Relayed {
        // A relayed game's players reach each other through its relay.
        entry.network_address = game.data.host_network_address_list.as_ref().and_then(|l| l.first().cloned());
    }
    if let Some(d) = display {
        d.apply(entry.player_attribs.get_or_insert_with(Vec::new));
    }
    let placing = (game.topology != Topology::PeerHosted)
        .then(|| Placing { uuid: game.uuid().to_string(), site: game.data.ping_site_alias.clone(), instance: game.instance.clone(), slot });
    game.members.push(Member { player: p.clone(), entry });
    super::private_roster::refresh(game);
    super::results::note_participant(game_id, p.id());
    gm.member_of.insert(p.conn.id, game_id);
    set_user_game(gm, p, game_id, true);
    Ok(Some(placing))
}

/// A join the game server refused (GameJoin's roll back): the player out again, and a game left
/// with nobody ends.
fn take_back(srv: &Arc<Server>, gm: &mut Gm, game_id: u64, p: &Arc<Player>) {
    let Some(game) = gm.games.get_mut(&game_id) else { return };
    game.members.retain(|m| !Arc::ptr_eq(&m.player, p));
    super::private_roster::left(game, p.user.external_id);
    let empty = game.members.is_empty();
    if gm.member_of.get(&p.conn.id) == Some(&game_id) {
        gm.member_of.remove(&p.conn.id);
    }
    set_user_game(gm, p, game_id, false);
    if empty {
        end(srv, gm, game_id);
    }
}

/// The join's second half: the player hears its setup, the others that it joins.
fn finish(srv: &Arc<Server>, gm: &mut Gm, game_id: u64, p: &Arc<Player>, reason: GameSetupReason) -> Result<(), u32> {
    let game = gm.games.get_mut(&game_id).filter(|g| g.has(p)).ok_or(GM_ERR_INVALID_GAME_ID)?;
    let entry = game.members.iter().find(|m| Arc::ptr_eq(&m.player, p)).map(|m| m.entry.clone()).unwrap();
    let slot = entry.slot_id;
    let roster = game.roster();
    let setup = NotifyGameSetup { game_data: game.data.clone(), game_roster: Some(roster.clone()), game_setup_reason: Some(reason), ..Default::default() };
    notify(p, N_GAME_SETUP, &setup, true);
    srv.telemetry.event(game_id, "join", Some(slot), None, Some(serde_json::json!({"state": state_name(game.data.game_state), "players": game.members.len()})));
    super::events::push(srv, serde_json::json!({"kind": "player_joined", "game": game_id, "name": p.name,
        "mode": super::presence::mode_of(game), "players": game.members.len(), "capacity": game.player_capacity()}));
    srv.telemetry.event(game_id, "roster_order", Some(slot), None, Some(serde_json::json!({"slots": roster.iter().map(|r| r.slot_id).collect::<Vec<_>>()})));
    game.note(GameEvent::PlayerJoined(entry.clone()));
    let joining = NotifyPlayerJoining { game_id, joining_player: entry };
    for w in game.watchers().filter(|w| w.id() != p.id()) {
        notify(w, N_PLAYER_JOINING, &joining, true);
    }
    srv.lobby_changed();
    Ok(())
}

pub fn replicated_player(p: &Player, slot: u8, game_id: u64, hide_address: bool) -> ReplicatedGamePlayer {
    ReplicatedGamePlayer {
        account_locale: ACCOUNT_LOCALE,
        custom_data: p.user.external_blob.clone(),
        external_id: p.user.external_id,
        game_id,
        joined_game_timestamp: now_s() as u32 as i64,
        player_attribs: Some(vec![]),
        player_id: p.user.blaze_id,
        player_name: p.user.name.clone(),
        player_session_id: p.user.blaze_id as u32 as u64,
        player_state: PlayerState::ACTIVE_CONNECTING,
        slot_id: slot,
        slot_type: SlotType::SLOT_PRIVATE,
        team_index: slot as u16,
        network_address: if hide_address { None } else { p.ext.lock().unwrap().address.clone() },
        ..Default::default()
    }
}

/// ServerGame.RemoveGameParticipant. `kicked`: another player's removePlayer took the leaver out
/// (no forfeit for it).
pub fn remove(srv: &Arc<Server>, gm: &mut Gm, game_id: u64, leaver: &Arc<Player>, reason: PlayerRemovedReason, kicked: bool) {
    let Some(game) = gm.games.get_mut(&game_id) else { return };
    let slot = game.member_by_id(leaver.id()).map(|m| m.entry.slot_id);
    srv.telemetry.event(game_id, "leave", slot, Some(removed_reason_name(reason)), None);
    let member = game.has(leaver);
    note_team_select_split(&mut gm.split, game, leaver, reason);
    let game = gm.games.get_mut(&game_id).unwrap();
    let was_in_match = game.in_game_since.is_some() && member;
    let played_for = game.played_seconds(srv);
    // Two starters with others who came in since are not a head-to-head: the match goes on.
    if let (Some(played), true, true) = (game.played_seconds(srv), game.members.len() == 2 && game.joiners().next().is_none(), member) {
        let opponent = game.members.iter().find(|m| m.player.id() != leaver.id()).map(|m| m.player.clone()).unwrap();
        log_info!("ServerGame", "game {game_id}: {} {} {} after {played:.1} s of play{}", leaver.name,
            if kicked { "removed by" } else { "left" }, opponent.name, if kicked { ", no forfeit" } else { "" });
        if !kicked {
            super::forfeit::forfeit(srv, game, &leaver.name, opponent, played);
        }
        game.in_game_since = None;
        game.match_started_at = None;
    }
    match game.mid.leave(leaver.id()) {
        super::midmatch::Leave::CancelledQueue => log_info!("ServerGame", "game {game_id}: {} left before entering; the join is cancelled", leaver.name),
        super::midmatch::Leave::LeftPlay => log_info!("ServerGame", "game {game_id}: {} left the match in progress", leaver.name),
        super::midmatch::Leave::None => {}
    }
    super::walkover::settle(srv, game, played_for, gm.forfeits.forfeited(game_id));
    game.note(GameEvent::PlayerLeft(leaver.user.blaze_id, reason));
    let removed = NotifyPlayerRemoved { game_id, player_id: leaver.user.blaze_id, player_removed_reason: reason, player_removed_title_context: 0 };
    let started = game.started_match(leaver.user.blaze_id);
    for w in game.watchers() {
        match w.observer() {
            Some(t) => t.player_left(w, started, leaver.user.blaze_id, reason),
            _ => notify(w, N_PLAYER_REMOVED, &removed, false),
        }
    }
    game.members.retain(|m| !Arc::ptr_eq(&m.player, leaver));
    super::private_roster::left(game, leaver.user.external_id);
    if member {
        super::events::push(srv, serde_json::json!({"kind": "player_left", "game": game_id, "name": leaver.name,
            "mode": super::presence::mode_of(game), "reason": removed_reason_name(reason), "players": game.members.len()}));
    }
    if gm.member_of.get(&leaver.conn.id) == Some(&game_id) {
        gm.member_of.remove(&leaver.conn.id);
    }
    set_user_game(gm, leaver, game_id, false);
    super::presence::SEATS_CHANGED.notify_one();  // or his next Join there is "you are in that game already"
    crate::components::vote_kick::left(srv, gm, game_id, leaver.id());
    crate::components::forfeit_vote::left(srv, gm, game_id, leaver.id());

    let game = gm.games.get_mut(&game_id).unwrap();
    if game.topology == Topology::Dedicated {
        // A dedicated game goes on until its last player leaves; a Versus match that lost a player
        // during play is over.
        if (game.roster_save.active() && leaver.user.blaze_id == game.data.platform_host_info.player_id)
            || game.humans().next().is_none() || (was_in_match && game.data.max_player_capacity <= 2) {
            end(srv, gm, game_id);
        } else {
            hand_over_admin(game, leaver);
        }
    } else if game.members.is_empty() || leaver.user.blaze_id == game.data.platform_host_info.player_id {
        end(srv, gm, game_id);
    }
    srv.lobby_changed();
}

/// The match's last player left it, and its starters went before: it is over (`remove`'s rule, for one
/// who came in during the match).
pub fn end_if_deserted(srv: &Arc<Server>, gm: &mut Gm, game_id: u64) {
    if gm.games.get(&game_id).is_some_and(|g| g.topology == Topology::Dedicated && g.humans().next().is_none()) {
        log_info!("ServerGame", "game {game_id}: nobody plays in it any more");
        end(srv, gm, game_id);
    }
}

/// A matchmade Versus game that splits in team select: the player left behind is marked, and its
/// quick search right after is refused (GameManager.RefuseSearchAfterSplit).
fn note_team_select_split(split: &mut HashMap<u64, Instant>, game: &Game, leaver: &Arc<Player>, reason: PlayerRemovedReason) {
    let d = &game.data;
    if !game.matchmade || d.max_player_capacity > 2 || game.attr("OSDK_gameMode") != Some("1") || !lobby(d.game_state)
        || game.members.len() != 2 || !game.has(leaver) {
        return;
    }
    let other = game.members.iter().find(|m| m.player.id() != leaver.id()).map(|m| m.player.clone()).unwrap();
    let dropped = matches!(reason, PlayerRemovedReason::PLAYER_CONN_LOST | PlayerRemovedReason::PLAYER_KICKED
        | PlayerRemovedReason::PLAYER_KICKED_WITH_BAN | PlayerRemovedReason::HOST_EJECTED);
    let left = if dropped { leaver.clone() } else { other };
    split.insert(left.conn.id, Instant::now());
    log_info!("ServerGame", "game {}: Versus split in team select ({} {}), {} is not searched for again", d.game_id, leaver.name,
        removed_reason_name(reason), left.name);
}

/// A leaving admin's rights pass to the player in the lowest slot when no other player has them.
fn hand_over_admin(game: &mut Game, leaver: &Player) {
    let ids = [leaver.user.blaze_id, leaver.id()];
    let Some(admins) = game.data.admin_player_list.as_mut() else { return };
    let before = admins.len();
    admins.retain(|a| !ids.contains(a));
    if admins.len() == before {
        return;
    }
    let is_admin = |p: &Player| admins.contains(&p.user.blaze_id) || admins.contains(&p.id());
    let next = if game.members.iter().any(|m| is_admin(&m.player)) {
        None
    } else {
        game.members.iter().min_by_key(|m| m.entry.slot_id).map(|m| m.player.clone())
    };
    if let Some(n) = &next {
        admins.push(n.user.blaze_id);
        log_info!("ServerGame", "game {}: {} left, {} is admin now", game.data.game_id, leaver.name, n.name);
    }
    let change = NotifyAdminListChange {
        game_id: game.data.game_id as u32,
        admin_player_id: next.as_ref().map_or(leaver.user.blaze_id, |n| n.user.blaze_id),
        operation: if next.is_some() { UpdateAdminListOperation::GM_ADMIN_MIGRATED } else { UpdateAdminListOperation::GM_ADMIN_REMOVED },
        updater_player_id: leaver.user.blaze_id,
    };
    for w in game.watchers() {
        notify(w, N_ADMIN_LIST_CHANGE, &change, false);
    }
}

/// ServerGame.RemoveGame: every member told the game ends and that they are out of it.
pub fn end(srv: &Arc<Server>, gm: &mut Gm, game_id: u64) {
    let Some(mut game) = gm.games.remove(&game_id) else { return };
    super::midmatch_flow::end_match(srv, &mut game);
    srv.telemetry.event(game_id, "end", None, None, None);
    let names: Vec<&str> = game.members.iter().map(|m| m.player.name.as_str()).collect();
    super::events::push(srv, serde_json::json!({"kind": "game_ended", "game": game_id, "mode": super::presence::mode_of(&game),
        "played_seconds": game.played_seconds(srv).or(game.last_played).map(|s| s.round() as i64), "players": names}));
    if game.topology != Topology::PeerHosted {
        let (srv2, uuid, site, instance) = (srv.clone(), game.uuid().to_string(), game.data.ping_site_alias.clone(), game.instance.clone());
        srv.link.spawn(async move { gameserver::destroy(&srv2, &uuid, site.as_deref(), instance.as_ref()).await });
    }
    let gone = NotifyGameRemoved { game_id, destruction_reason: GameDestructionReason::SYS_GAME_ENDING };
    for w in game.watchers() {
        notify(w, N_GAME_REMOVED, &gone, false);
    }
    for w in game.watchers() {
        notify(w, N_PLAYER_REMOVED, &NotifyPlayerRemoved {
            game_id, player_id: w.user.blaze_id, player_removed_reason: PlayerRemovedReason::GAME_DESTROYED, player_removed_title_context: 0,
        }, false);
    }
    // Those who watched it or came in during it are players in no game again: still its observers, they
    // could join no other.
    for o in &game.observers {
        let mut t = o.player.observer.lock().unwrap();
        if t.as_ref().is_some_and(|t| t.spectator && t.game_id == game_id) {
            *t = None;
        }
    }
    for m in &game.members {
        if gm.member_of.get(&m.player.conn.id) == Some(&game_id) {
            gm.member_of.remove(&m.player.conn.id);
        }
        set_user_game(gm, &m.player, game_id, false);
    }
    srv.lobby_changed();
}

/// The games a player is in, in their session data (ServerManager.SetUserGame): sent to the
/// player, the game's members and the player's lobby room. Others get it without the player's
/// address (C# sent it to them all; the review's room address broadcast).
pub fn set_user_game(gm: &Gm, p: &Arc<Player>, game_id: u64, joined: bool) {
    let data = {
        let mut ext = p.ext.lock().unwrap();
        let mut list = ext.blaze_object_id_list.take().unwrap_or_default();
        list.retain(|o| !(o.ty.component == GAME_MANAGER && o.ty.ty == 1 && o.id as u64 == game_id));
        if joined {
            list.push(ObjectId { ty: ObjectType { component: GAME_MANAGER, ty: 1 }, id: game_id as i64 });
        }
        ext.blaze_object_id_list = Some(list);
        ext.clone()
    };
    let mut update = UserSessionExtendedDataUpdate { extended_data: data, user_id: p.user.blaze_id };
    p.conn.notify(USER_SESSIONS, NOTIFY_EXTENDED_DATA_UPDATE, &update, false);
    update.extended_data.address = None;
    // Its lobby room shows who is in which game from this (and offers Join Session).
    let mut audience = crate::components::rooms::room_mates(p);
    if let Some(g) = gm.games.get(&game_id) {
        audience.extend(g.members.iter().map(|m| m.player.clone()));
    }
    let mut seen = HashSet::from([p.id()]);
    for to in audience.into_iter().filter(|x| seen.insert(x.id())) {
        to.conn.notify(USER_SESSIONS, NOTIFY_EXTENDED_DATA_UPDATE, &update, false);
    }
}

/// A session that ends (disconnect, a new sign-in): out of the queue, its game and its lists.
pub fn forget(srv: &Arc<Server>, p: &Arc<Player>, reason: PlayerRemovedReason) {
    let mut gm = srv.gm.lock().unwrap();
    gm.queue.retain(|q| !Arc::ptr_eq(&q.player, p));
    if let Some(g) = gm.game_of(p) {
        remove(srv, &mut gm, g, p, reason, false);
    }
    super::observers::leave(srv, &mut gm, p);
    gm.lists.retain(|_, l| !Arc::ptr_eq(&l.player, p));
    gm.split.remove(&p.conn.id);
}

/// The game with this UUID (what game servers name a game by).
pub fn by_uuid(gm: &Gm, uuid: &str) -> Option<u64> {
    gm.games.values().find(|g| g.uuid().eq_ignore_ascii_case(uuid)).map(Game::id)
}
