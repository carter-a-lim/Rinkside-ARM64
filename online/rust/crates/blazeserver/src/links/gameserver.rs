//! How games reach their game servers (C# `IGameServerLink`, `GameServerCommunicator`,
//! `GameServerEvents`): ZProtocol v3 to a game server provider (GameServerProviders, picked by the
//! creator's ping site), or the node link (nodelink.rs) with `ProviderLink: NodeLink`. With
//! StartLocalGameServerProvider the provider runs in this process: rinkside-node's provider, its
//! relayed games on an H2H relay thread and its dedicated games on rinkside-relay children (C# runs
//! ZamboniDedicated in its process), still reached over ZProtocol on loopback as in C#.
//!
//! What game servers report comes back to the functions at the bottom: a player leaving (the
//! ZProtocol callback on CoreServerZProtocolPort, or the node link), play starting, an observer's
//! relay hello, a server failure (its match is void: no forfeit).

use std::collections::{BTreeMap, HashMap};
use std::future::Future;
use std::net::{IpAddr, Ipv4Addr};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use blaze_proto::types::PlayerRemovedReason;
use rinkside_node::node::Node;
use rinkside_node::zprotocol::{Command, Reserve, Response, Status, MAX_LINE};
use serde_json::{json, Value as Json};
use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::{TcpListener, TcpStream};

use super::nodelink::NodeLink;
use crate::config::{LocalProvider, Provider};
use crate::log::{log_debug, log_error, log_info, log_warn};
use crate::state::games::{self, Topology};
use crate::state::midmatch_flow;
use crate::state::Server;

/// C# waits on a provider without a limit; a hung one would hold a game's creation forever.
const ZPROTOCOL_TIMEOUT: Duration = Duration::from_secs(10);
/// A failed match is remembered this long (ServerFailures.Keep).
const FAILURES_KEPT: Duration = Duration::from_secs(3600);
const PROVIDER_CONFIG: &str = "game-server-provider-config.yml";

#[derive(Default)]
pub struct Link {
    /// `ProviderLink: NodeLink`: the nodes that dialled in.
    pub nodes: OnceLock<Arc<NodeLink>>,
    /// StartLocalGameServerProvider: the provider in this process.
    pub local: OnceLock<Arc<Node>>,
    /// Matches whose game server failed, by UUID.
    failures: Mutex<HashMap<String, Instant>>,
    rt: OnceLock<tokio::runtime::Handle>,
}

impl Link {
    /// The runtime tasks go to from threads outside it (the in-process provider's events).
    pub fn set_runtime(&self, h: tokio::runtime::Handle) {
        let _ = self.rt.set(h);
    }

    pub fn spawn(&self, f: impl Future<Output = ()> + Send + 'static) {
        match self.rt.get() {
            Some(h) => drop(h.spawn(f)),
            None => drop(tokio::spawn(f)),
        }
    }

    /// The match's game server failed (ServerFailures): void, no forfeit.
    pub fn failed(&self, uuid: &str) -> bool {
        self.failures.lock().unwrap().contains_key(&uuid.to_ascii_lowercase())
    }

    /// Relays the provider in this process still runs (a draining server waits for them).
    pub fn relays_alive(&self) -> usize {
        self.local.get().map_or(0, |n| rinkside_node::node::lock(&n.state).instances.values().filter(|i| !i.destroyed).count())
    }
}

/// At start (Program.Main): the provider in this process, the callback port, the node link, then
/// the start-up reset of every instance of the target protocol. Err: the server cannot run.
pub fn start(srv: &Arc<Server>, listen_ip: IpAddr) -> Result<(), String> {
    srv.link.set_runtime(tokio::runtime::Handle::current());
    if srv.cfg.start_local_game_server_provider {
        start_local(srv)?;
    }
    tokio::spawn(listen_callbacks(srv.clone()));
    if srv.cfg.provider_link == "NodeLink" {
        let file = &srv.cfg.node_keys_file;
        let text = std::fs::read_to_string(file).map_err(|e| format!("NodeKeysFile {file}: {e}"))?;
        let link = Arc::new(NodeLink::new(super::nodelink::parse_keys(&text)?));
        let _ = srv.link.nodes.set(link.clone());
        tokio::spawn(link.listen(srv.clone(), std::net::SocketAddr::new(listen_ip, srv.cfg.node_link_port)));
    }
    let s = srv.clone();
    tokio::spawn(async move { reset(&s, vec![s.cfg.target_protocol.clone()]).await });
    Ok(())
}

// ---- ZProtocol to a provider ----

/// The ping site's provider; an unknown site (no QoS result yet): the first one.
fn provider(srv: &Server, site: Option<&str>) -> Option<Provider> {
    let ps = &srv.cfg.game_server_providers;
    site.and_then(|s| ps.iter().find(|(n, _)| n == s)).or(ps.first()).map(|(_, p)| p.clone())
}

/// "auto" follows CoreServerIp, so a LAN or loopback server stays local.
fn resolve(srv: &Server, ip: &str) -> String {
    if ip.eq_ignore_ascii_case("auto") { srv.game_server_ip.clone() } else { ip.to_string() }
}

/// The provider in this process is reached on loopback (its public address may not be reachable
/// from inside the machine's own network): at Blaze's own address, or at the one it gives its relays
/// (a game's host address). C# maps only the address it looks up itself (`Program.PublicIp`), so a
/// PublicIp set by hand that the machine cannot reach failed every join there.
fn control_ip(srv: &Server, ip: &str) -> String {
    let local = srv.cfg.start_local_game_server_provider
        && (ip == srv.game_server_ip || LOCAL_PUBLIC.get().is_some_and(|p| p == ip));
    if local { "127.0.0.1".into() } else { ip.to_string() }
}

async fn read_line<R: tokio::io::AsyncRead + Unpin>(r: R) -> std::io::Result<Vec<u8>> {
    let mut buf = Vec::new();
    BufReader::new(r.take(MAX_LINE as u64 + 1)).read_until(b'\n', &mut buf).await?;
    match buf.pop() {
        Some(b'\n') => Ok(buf),
        _ => Err(std::io::ErrorKind::UnexpectedEof.into()),
    }
}

/// One command, one response (GameServerProvider.SendAsync); None when the provider did not answer.
/// The provider in this process is asked without a connection: thousands of games starting at once overflowed its
/// listener's queue (128), and Linux tries a dropped connection again only after a second.
async fn send(srv: &Server, ip: &str, port: u16, cmd: Command) -> Option<Response> {
    if let Some(node) = srv.link.local.get().filter(|_| ip == "127.0.0.1" && LOCAL.get().is_some_and(|(_, p)| p.zprotocol_port == port)) {
        let node = node.clone();
        return tokio::task::spawn_blocking(move || node.handle(cmd, Ipv4Addr::LOCALHOST.into())).await.ok().flatten();
    }
    let r = tokio::time::timeout(ZPROTOCOL_TIMEOUT, async {
        let mut s = TcpStream::connect((ip, port)).await.map_err(|e| e.to_string())?;
        s.write_all(&cmd.encode()).await.map_err(|e| e.to_string())?;
        let line = read_line(&mut s).await.map_err(|e| e.to_string())?;
        Response::decode(&line)
    }).await;
    match r {
        Ok(Ok(resp)) => Some(resp),
        Ok(Err(e)) => {
            log_warn!("GameServerProvider", "Failed to contact server {ip}: {e}");
            None
        }
        Err(_) => {
            log_warn!("GameServerProvider", "Failed to contact server {ip}: no answer in {} s", ZPROTOCOL_TIMEOUT.as_secs());
            None
        }
    }
}

fn zamboni_topology(t: Topology) -> i64 {
    match t {
        Topology::PeerHosted => 0,
        Topology::Relayed => 1,
        Topology::Dedicated => 2,
    }
}

/// An instance for a new relayed or dedicated game: (host, port), or None (the game plays peer hosted).
pub async fn reserve(srv: &Arc<Server>, site: Option<&str>, game_id: u64, uuid: &str, topology: Topology, protocol: &str, max: i32)
    -> Option<(String, u16)> {
    if let Some(nodes) = srv.link.nodes.get() {
        let t = if topology == Topology::Dedicated { "dedicated" } else { "relayed" };
        return match nodes.reserve(site, game_id, uuid, t, protocol, max).await {
            Ok(at) => Some(at),
            Err(status) => {
                log_warn!("NodeLinkProvider", "game {game_id}: no node took it ({status})");
                None
            }
        };
    }
    let p = provider(srv, site)?;
    let cmd = Command::Reserve(Reserve {
        game_id,
        guid: uuid.to_string(),
        topology: zamboni_topology(topology),
        game_protocol_version: protocol.to_string(),
        max_players: max,
        match_maker_z_protocol_port: srv.cfg.core_server_zprotocol_port,
    });
    // As C#: any reserve response is taken, whatever its status says.
    match send(srv, &control_ip(srv, &resolve(srv, &p.ip)), p.zprotocol_port, cmd).await {
        Some(Response::Reserve { host, port, .. }) => Some((host, port)),
        _ => {
            log_debug!("GameServerCommunicator", "GameServerProvider might have blocked request");
            None
        }
    }
}

/// The game server takes the player in this slot from the player's Blaze address. False: refused,
/// or no answer.
pub async fn join(srv: &Arc<Server>, uuid: &str, site: Option<&str>, instance: Option<&(String, u16)>, slot: u8, ip: IpAddr) -> bool {
    let ip = ip.to_canonical().to_string();
    if let Some(nodes) = srv.link.nodes.get() {
        return instance.is_some() && nodes.join(uuid, slot, &ip).await == "ok";
    }
    let (Some((host, _)), Some(p)) = (instance, provider(srv, site)) else { return false };
    let cmd = Command::PlayerJoining { ip, slot, guid: uuid.to_string() };
    matches!(send(srv, &control_ip(srv, host), p.zprotocol_port, cmd).await, Some(Response::Generic(Status::Ok)))
}

pub async fn destroy(srv: &Arc<Server>, uuid: &str, site: Option<&str>, instance: Option<&(String, u16)>) {
    if let Some(nodes) = srv.link.nodes.get() {
        nodes.destroy(uuid).await;
        return;
    }
    let (Some((host, _)), Some(p)) = (instance, provider(srv, site)) else { return };
    send(srv, &control_ip(srv, host), p.zprotocol_port, Command::Destroy { guid: uuid.to_string() }).await;
}

/// At start: every instance of these protocol versions is stopped.
pub async fn reset(srv: &Arc<Server>, protocols: Vec<String>) {
    if let Some(nodes) = srv.link.nodes.get() {
        return nodes.reset(&protocols).await;
    }
    for (_, p) in &srv.cfg.game_server_providers {
        send(srv, &control_ip(srv, &resolve(srv, &p.ip)), p.zprotocol_port, Command::ResetAll { protocols: protocols.clone() }).await;
    }
}

/// Vote kick: the game's relay drops the player in this slot. True when a relay was told (the
/// provider here or a node); a remote ZProtocol provider has no message for it.
pub fn kick(srv: &Arc<Server>, uuid: &str, slot: u8) -> bool {
    if let Some(n) = srv.link.local.get() {
        n.kick(uuid, slot);
        return n.running(uuid);
    }
    let Some(nodes) = srv.link.nodes.get().cloned() else { return false };
    let uuid = uuid.to_string();
    srv.link.spawn(async move { nodes.kick(&uuid, slot).await });
    true
}

/// Mid-match join: the game's relay places this spectator at a faceoff once its game is live
/// (request), or forgets it. True when a relay was told.
pub fn promote(srv: &Arc<Server>, uuid: &str, name: &str, request: bool) -> bool {
    let t = if request { "promote" } else { "cancel_promote" };
    if let Some(n) = srv.link.local.get() {
        n.relay_cmd(uuid, json!({"cmd": t, "name": name}));
        return n.running(uuid);
    }
    let Some(nodes) = srv.link.nodes.get().cloned() else { return false };
    let (uuid, name) = (uuid.to_string(), name.to_string());
    srv.link.spawn(async move { nodes.promote(&uuid, &name, t).await });
    true
}

/// Mid-match join events from a game's relay: a player's lineup at a faceoff, a spectator's seat
/// request, and a spectator who took a slot (or whose join was given up).
pub fn mid_match_event(srv: &Arc<Server>, uuid: &str, f: &Json) {
    let mut gm = srv.gm.lock().unwrap();
    let Some(id) = games::by_uuid(&gm, uuid) else { return };
    let s = |k: &str| f[k].as_str().unwrap_or("").to_string();
    match f["t"].as_str() {
        Some("lineup") => midmatch_flow::lineup(srv, &mut gm, id, &s("text")),
        Some("seat_request") => midmatch_flow::seat_request(srv, &mut gm, id, &s("name"), &s("text")),
        Some("joined") => {
            let slot = f["slot"].as_u64().and_then(|s| u8::try_from(s).ok());
            midmatch_flow::joined(srv, &mut gm, id, &s("name"), slot);
        }
        Some("observer_loaded") => crate::state::observers::loaded(&gm.games[&id], &s("name")),
        _ => {}
    }
}

/// The game's relay closes this observer's stream (fire and forget).
pub fn revoke(srv: &Arc<Server>, uuid: &str, name: &str) {
    if let Some(n) = srv.link.local.get() {
        n.revoke(uuid, name);
    } else if let Some(nodes) = srv.link.nodes.get().cloned() {
        let (uuid, name) = (uuid.to_string(), name.to_string());
        srv.link.spawn(async move { nodes.revoke(&uuid, &name).await });
    }
}

// ---- the ZProtocol callback (CoreServerZProtocolPort): PlayerLeaving ----

fn is_provider(srv: &Server, ip: IpAddr) -> bool {
    ip.is_loopback() && srv.cfg.start_local_game_server_provider
        || srv.cfg.game_server_providers.iter().any(|(_, p)| resolve(srv, &p.ip) == ip.to_string())
}

pub async fn listen_callbacks(srv: Arc<Server>) {
    let port = srv.cfg.core_server_zprotocol_port;
    let listener = match TcpListener::bind((Ipv4Addr::UNSPECIFIED, port)).await {
        Ok(l) => l,
        Err(e) => return log_error!("GameServerCommunicator", "game server callbacks off: port {port} not open ({e})"),
    };
    loop {
        let Ok((s, peer)) = listener.accept().await else {
            tokio::time::sleep(Duration::from_millis(100)).await;
            continue;
        };
        let srv = srv.clone();
        tokio::spawn(async move {
            let ip = peer.ip().to_canonical();
            if !is_provider(&srv, ip) {
                return log_warn!("GameServerCommunicator", "Blocked packet from: {ip}");
            }
            let _ = tokio::time::timeout(ZPROTOCOL_TIMEOUT, callback(&srv, s)).await;
        });
    }
}

async fn callback(srv: &Arc<Server>, mut s: TcpStream) {
    let cmd = read_line(&mut s).await.map_err(|e| e.to_string()).and_then(|l| Command::decode(&l));
    match cmd {
        Ok(Command::PlayerLeaving { slot, guid }) => {
            let left = player_leaving(srv, &guid, slot);
            let _ = s.write_all(&Response::Generic(if left { Status::Ok } else { Status::Error }).encode()).await;
        }
        Ok(other) => log_warn!("GameServerCommunicator", "Unknown command type: {other:?}"),
        Err(e) => log_warn!("GameServerCommunicator", "callback refused: {e}"),
    }
}

// ---- the provider in this process ----

/// The server and provider config the provider in this process reports to (node_log is a plain fn).
static LOCAL: OnceLock<(Arc<Server>, LocalProvider)> = OnceLock::new();
/// The address the provider in this process gives its relays (its PublicIp, looked up when auto).
static LOCAL_PUBLIC: OnceLock<String> = OnceLock::new();

fn node_log(level: &str, line: &str) {
    match level {
        "error" => log_error!("GameServerProvider", "{line}"),
        "warn" => log_warn!("GameServerProvider", "{line}"),
        _ => log_info!("GameServerProvider", "{line}"),
    }
    if line.contains(r#""event":"port_alert""#) {
        port_alert(line);
    }
}

/// C# GameServerProvider.PortAlert: the match server's "port_alert" telemetry event, through
/// Blaze's telemetry when that is on, else one POST to the provider's own MatchServerUrl (dropped
/// if it fails).
fn port_alert(line: &str) {
    let (Some((srv, p)), Ok(v)) = (LOCAL.get(), serde_json::from_str::<Json>(line)) else { return };
    let game = v["game_id"].as_u64().unwrap_or(0);
    let detail = json!({"in_use": v["in_use"], "capacity": v["total"]});
    if srv.telemetry.enabled() {
        srv.telemetry.event_from("relay", game, "port_alert", None, None, Some(detail));
        return;
    }
    if p.match_server_url.is_empty() {
        return;
    }
    let body = format!("{}
", crate::state::telemetry::event_line("relay", game, "port_alert", Some(detail)));
    let url = format!("{}/api/server/telemetry", p.match_server_url.trim_end_matches('/'));
    let key = p.match_server_key.clone();
    std::thread::spawn(move || {
        let r = ureq::post(&url).timeout(Duration::from_secs(5)).set("Content-Type", "application/x-ndjson").set("X-Server-Key", &key).send_string(&body);
        if let Err(ureq::Error::Transport(e)) = r {
            log_warn!("GameServerProvider", "port_alert telemetry: {e}");
        }
    });
}

/// StartLocalGameServerProvider: rinkside-node's provider in this process, on its ZProtocol port
/// (every address, the MatchmakingServers allowed), with its events coming straight here.
pub fn start_local(srv: &Arc<Server>) -> Result<(), String> {
    let (p, unknown) = match std::fs::read_to_string(PROVIDER_CONFIG) {
        Ok(t) => LocalProvider::from_yaml(&t).map_err(|e| format!("{PROVIDER_CONFIG}: {e}"))?,
        Err(_) => {
            log_warn!("GameServerProvider", "{PROVIDER_CONFIG} not found: running on the defaults");
            LocalProvider::from_yaml("")?
        }
    };
    for k in unknown {
        log_warn!("GameServerProvider", "{PROVIDER_CONFIG}: unknown key {k} ignored");
    }
    let public = if p.public_ip.eq_ignore_ascii_case("auto") {
        // As C#: asked of an outside service only when PublicIp is auto.
        ureq::get("https://checkip.amazonaws.com/").timeout(Duration::from_secs(10)).call().map_err(|e| e.to_string())
            .and_then(|r| r.into_string().map_err(|e| e.to_string())).map(|s| s.trim().to_string())
            .map_err(|e| format!("PublicIp auto: public address lookup failed: {e}"))?
    } else {
        p.public_ip.clone()
    };
    let relay = if p.relay_command.is_empty() {
        let exe = std::env::current_exe().map_err(|e| e.to_string())?;
        exe.with_file_name(if cfg!(windows) { "rinkside-relay.exe" } else { "rinkside-relay" }).to_string_lossy().into_owned()
    } else {
        p.relay_command.clone()
    };
    let allow: Vec<IpAddr> = p.matchmaking_servers.iter().filter_map(|a| a.trim().parse().ok()).collect();
    // The relays check observer tokens with the key Blaze signs them with.
    let mut env = BTreeMap::new();
    if !srv.cfg.observer_key.is_empty() {
        env.insert("NHL_DEDICATED_OBSERVER_KEY", srv.cfg.observer_key.clone());
    }
    // Each player's connection and the relay's own timing, posted with Blaze's telemetry.
    if crate::state::telemetry::configured(&srv.cfg) {
        env.insert("NHL_DEDICATED_TELEMETRY_STDOUT", "1".into());
    }
    let cfg = rinkside_node::config::Config::load(&json!({
        "public_host": public, "port_range_start": p.port_range_start, "port_range_end": p.port_range_end,
        "control": {"bind": "127.0.0.1", "port": p.zprotocol_port, "allow": allow},
        "relay": {"command": relay, "env": env, "hosts": p.relay_hosts()},
        // C#'s PortPool: an alert at 80% in use, again once use has dropped below 80%.
        "alert": {"port_use_pct": 80, "clear_pct": 80},
    }).to_string())?;
    let listener = std::net::TcpListener::bind((Ipv4Addr::UNSPECIFIED, p.zprotocol_port)).map_err(|e| format!("ZProtocol port {}: {e}", p.zprotocol_port))?;
    let _ = LOCAL.set((srv.clone(), p.clone()));
    let _ = LOCAL_PUBLIC.set(public.clone());
    rinkside_node::log::set_sink(node_log);
    let node = Node::new(cfg, None);
    let (tx, rx) = std::sync::mpsc::channel::<Json>();
    *rinkside_node::node::lock(&node.link) = Some(tx);
    let _ = srv.link.local.set(node.clone());
    std::thread::spawn(move || {
        for conn in listener.incoming() {
            match conn {
                Ok(c) => {
                    let node = node.clone();
                    std::thread::spawn(move || rinkside_node::serve(&node, c));
                }
                Err(_) => std::thread::sleep(Duration::from_millis(100)),
            }
        }
    });
    let srv = srv.clone();
    std::thread::spawn(move || {
        for f in rx {
            let uuid = f["uuid"].as_str().unwrap_or("");
            match f["t"].as_str() {
                Some("play_started") => play_started(&srv, uuid),
                Some("telemetry") => srv.telemetry.line(f["line"].as_str().unwrap_or("").to_string()),
                Some("observer_hello") => observer_hello(&srv, uuid, f["name"].as_str().unwrap_or(""), f["ip"].as_str().unwrap_or("")),
                Some("lineup" | "seat_request" | "joined" | "observer_loaded") => mid_match_event(&srv, uuid, &f),
                Some("instance_ended") if f["abnormal"] == true => {
                    server_failure(&srv, uuid, &format!("its relay ended abnormally (code {})", f["code"]));
                }
                _ => {}
            }
        }
    });
    log_info!("GameServerProvider", "provider in this process: ZProtocol port {}, relay ports {}-{}, relays at {public}",
        p.zprotocol_port, p.port_range_start, p.port_range_end);
    Ok(())
}

// ---- what game servers report (GameServerEvents) ----

/// The server saw the player in this slot leave. False when the game or player is unknown.
pub fn player_leaving(srv: &Arc<Server>, uuid: &str, slot: u8) -> bool {
    let mut gm = srv.gm.lock().unwrap();
    let Some(id) = games::by_uuid(&gm, uuid) else { return false };
    // A spectator who took this slot mid-match: no member to Blaze.
    if midmatch_flow::slot_left(srv, &mut gm, id, slot) {
        return true;
    }
    let Some(p) = gm.games[&id].members.iter().find(|m| m.entry.slot_id == slot).map(|m| m.player.clone()) else { return false };
    games::remove(srv, &mut gm, id, &p, PlayerRemovedReason::PLAYER_LEFT, false);
    true
}

/// Play began in a dedicated game (puck drop): forfeits are timed from it.
pub fn play_started(srv: &Server, uuid: &str) {
    let mut gm = srv.gm.lock().unwrap();
    let Some(id) = games::by_uuid(&gm, uuid) else { return };
    gm.games.get_mut(&id).unwrap().match_started_at.get_or_insert_with(Instant::now);
    log_info!("GameServerEvents", "game {id}: play started");
}

/// An observer's relay hello: its sign-in is taken only from this address.
pub fn observer_hello(srv: &Server, uuid: &str, name: &str, ip: &str) {
    let id = games::by_uuid(&srv.gm.lock().unwrap(), uuid);
    if let (Some(id), Ok(ip)) = (id, ip.parse::<IpAddr>()) {
        srv.observers.note_hello(id, name, ip);
    }
}

/// The game's relay, or the host it ran on, failed (plan 7.6 rule 1): void, no forfeit.
pub fn server_failure(srv: &Server, uuid: &str, why: &str) {
    let id = games::by_uuid(&srv.gm.lock().unwrap(), uuid).map_or("(gone)".to_string(), |i| i.to_string());
    log_warn!("GameServerEvents", "game {id} ({uuid}): server failure, {why}: void, no forfeit, no rating change");
    crate::state::events::push(srv, serde_json::json!({"kind": "relay_failure", "game": id, "why": format!("{why}: void, no forfeit, no rating change")}));
    let mut f = srv.link.failures.lock().unwrap();
    f.retain(|_, at| at.elapsed() < FAILURES_KEPT);
    f.insert(uuid.to_ascii_lowercase(), Instant::now());
}
