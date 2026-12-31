//! Game servers: relayed and dedicated games on real relays, started by the game server provider in
//! Blaze's own process (StartLocalGameServerProvider; C#: ZamboniDedicated in process, Rust:
//! rinkside-relay children) and by a rinkside-node over the node link. On each: the relay's address
//! in the game, UDP forwarded between two players, a third refused by the H2H relay, the dedicated
//! game's data, vote kick, observers (mint, relay hello, '@' sign-in, the replay of a mid-match
//! join, RSWCH, leaving), in-game spectating (RSLIVE in game lists, /spectatable) and the relay
//! stopping with its game. The node link also: a node with a wrong key refused, a lost node failing
//! its games. Both servers run side by side.

use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpListener, TcpStream, UdpSocket};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use blaze_proto::tdf::{Map, ObjectType, Struct, Value, T_INT, T_STRING};
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Job, Settings};
use crate::client::{self, map_strings, Client};
use crate::conformance::Report;
use crate::fakematch::FakeMatch;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);
const LOOPBACK: i128 = 0x7F00_0001;
const VOTE_KICK: u32 = 0x766B636B;
const PORTS: u16 = 8;

pub fn e<E: std::fmt::Display>(x: E) -> String {
    x.to_string()
}

pub fn sign(core: SocketAddr, name: &str, xuid: u64) -> Result<Client, String> {
    let (c, steps) = client::sign_in(core, name, xuid).map_err(e)?;
    match steps.iter().find(|(_, r)| r.error != 0) {
        Some((step, r)) => Err(format!("{name}: {step} answered {}", error_name(r.error))),
        None => Ok(c),
    }
}

/// `count` ports from `start` free for both UDP and TCP on every address (a relay binds both).
pub fn free_ports(count: u16, salt: u32) -> Result<u16, String> {
    for x in 0..400u32 {
        // Thousands do not fit there between the ports Linux gives connections: below those.
        let (from, span) = if count > 1000 { (18000, 4000) } else { (41000, 9000) };
        let start = from + ((std::process::id() + salt + x * 37) % span) as u16;
        let free = (start..start + count).all(|p| UdpSocket::bind((Ipv4Addr::UNSPECIFIED, p)).is_ok()
            && TcpListener::bind((Ipv4Addr::UNSPECIFIED, p)).is_ok());
        if free {
            return Ok(start);
        }
    }
    Err("no free relay port range".into())
}

/// A relay has the port (its UDP socket is bound).
/// Relays hold 127.0.0.1 (NHL_DEDICATED_BIND) or 0.0.0.0, and Windows lets a wildcard bind beside a loopback one: try both.
fn udp_bound(port: u16) -> bool {
    [Ipv4Addr::UNSPECIFIED, Ipv4Addr::LOCALHOST].into_iter().any(|ip| UdpSocket::bind((ip, port)).is_err())
}

pub fn until(timeout: Duration, f: impl Fn() -> bool) -> bool {
    let deadline = Instant::now() + timeout;
    loop {
        if f() {
            return true;
        }
        if Instant::now() >= deadline {
            return false;
        }
        std::thread::sleep(Duration::from_millis(100));
    }
}

/// An open Online Team Play lobby (browsing, matchmaking, invites, join by player): a private one
/// takes no observers.
fn open_game() -> Struct {
    client::create_game("3", 12).with("GSET", 15u32)
}

pub fn game_id(n: &Struct) -> i128 {
    n.strukt("GAME").and_then(|g| g.int("GID")).unwrap_or(-1)
}

/// The game's first host address: (union member, port).
fn host_address(setup: &Struct) -> Option<(u8, i128, Option<i128>)> {
    let first = setup.strukt("GAME")?.list("HNET")?.first()?;
    let Value::Union(u) = first else { return None };
    let s = u.value.as_ref()?;
    Some((u.member, s.int("PORT")?, s.int("IP")))
}

pub fn roster(setup: &Struct) -> Vec<Struct> {
    setup.list("PROS").unwrap_or(&[]).iter().filter_map(|v| v.as_struct().cloned()).collect()
}

pub fn attrs(setup: &Struct) -> Vec<(String, String)> {
    setup.strukt("GAME").map(|g| map_strings(g, "ATTR")).unwrap_or_default()
}

pub fn has(a: &[(String, String)], k: &str, v: &str) -> bool {
    a.iter().any(|(x, y)| x == k && y == v)
}

fn join(c: &mut Client, gid: i128) -> Result<u32, String> {
    let r = c.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
        .with("ATTR", client::str_map(&[]))).map_err(e)?;
    Ok(r.error)
}

pub fn leave(c: &mut Client, gid: i128) -> Result<u32, String> {
    let id = c.id;
    let r = c.call("GameManager.removePlayer", &Struct::new().with("GID", gid).with("PID", id).with("REAS", REMOVED_PLAYER_LEFT)).map_err(e)?;
    Ok(r.error)
}

fn vote_line(c: &mut Client, text: &str) -> Result<u32, String> {
    let m = Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
        .with("FLAG", 0u32).with("TYPE", VOTE_KICK).with("TIDS", client::ints(&[]))
        .with("TTYP", Value::ObjectType(ObjectType { component: 4, ty: 1 }));
    Ok(c.call("MessagingComponent.sendMessage", &m).map_err(e)?.error)
}

/// The next vote kick line from the server that starts with `prefix`.
fn heard_vote(c: &mut Client, prefix: &str, timeout: Duration) -> Option<String> {
    let n = c.wait_note("MessagingComponent.NotifyMessage", timeout, |n| {
        n.strukt("PYLD").is_some_and(|p| p.int("TYPE") == Some(VOTE_KICK as i128)
            && map_strings(p, "ATTR").iter().any(|(_, v)| v.starts_with(prefix)))
    })?;
    map_strings(n.strukt("PYLD")?, "ATTR").into_iter().map(|(_, v)| v).find(|v| v.starts_with(prefix))
}

fn api_json(api: &str, path: &str, key: &str, body: Option<Json>) -> (u16, Json) {
    let url = format!("{api}/{path}");
    let req = ureq::request(if body.is_some() { "POST" } else { "GET" }, &url).timeout(5 * S).set("X-Observer-Key", key);
    let r = match body {
        Some(b) => req.send_json(b),
        None => req.call(),
    };
    match r {
        Ok(r) => (r.status(), r.into_json().unwrap_or(Json::Null)),
        Err(ureq::Error::Status(c, _)) => (c, Json::Null),
        Err(_) => (0, Json::Null),
    }
}

/// The relay hello an observer's copy says on the relay's TCP port; Ok(the relay's answer line).
fn relay_hello(port: u16, token: &str) -> Result<(TcpStream, String), String> {
    let mut s = TcpStream::connect_timeout(&SocketAddr::from(([127, 0, 0, 1], port)), 5 * S).map_err(e)?;
    s.set_read_timeout(Some(5 * S)).map_err(e)?;
    s.write_all(format!("RSOBS 1 {token}\n").as_bytes()).map_err(e)?;
    let mut line = String::new();
    BufReader::new(s.try_clone().map_err(e)?).read_line(&mut line).map_err(e)?;
    Ok((s, line.trim_end().to_string()))
}

/// A process the harness started, killed with it (job object) and on drop.
struct Proc {
    child: Child,
    log: PathBuf,
    _job: Job,
}

impl Proc {
    fn start(exe: &Path, args: &[&str], log: PathBuf) -> Result<Proc, String> {
        let (child, job) = Job::spawn(Command::new(exe).args(args).stdin(Stdio::null()).stdout(fs::File::create(&log).map_err(e)?)
            .stderr(Stdio::null())).map_err(|x| format!("{}: {x}", exe.display()))?;
        Ok(Proc { child, log, _job: job })
    }

    fn log(&self) -> String {
        fs::read_to_string(&self.log).unwrap_or_default()
    }
}

impl Drop for Proc {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

/// `name` with the OS's executable suffix, in the harness's own folder.
fn beside_harness(name: &str) -> PathBuf {
    let name = format!("{name}{}", std::env::consts::EXE_SUFFIX);
    std::env::current_exe().ok().and_then(|p| p.parent().map(|d| d.join(&name))).unwrap_or_else(|| PathBuf::from(name))
}

const NODE_KEY: &str = "1111111111111111111111111111111111111111111111111111111111111111";
const WRONG_KEY: &str = "2222222222222222222222222222222222222222222222222222222222222222";

fn start_node(dir: &Path, name: &str, key: &str, link: SocketAddr, ports: u16, observer_key: &str) -> Result<Proc, String> {
    let key_file = dir.join(format!("{name}.key"));
    fs::write(&key_file, key).map_err(e)?;
    let relay = beside_harness("rinkside-relay");
    let cfg = json!({
        "public_host": "127.0.0.1", "port_range_start": ports, "port_range_end": ports + PORTS,
        "relay": {"command": relay, "env": {"NHL_DEDICATED_OBSERVER_KEY": observer_key, "NHL_DEDICATED_BIND": "127.0.0.1"}},
        "link": {"connect": link.to_string(), "node_id": "node_1", "key_file": key_file, "site": "this"},
    });
    let cfg_file = dir.join(format!("{name}.json"));
    fs::write(&cfg_file, cfg.to_string()).map_err(e)?;
    Proc::start(&beside_harness("rinkside-node"), &["--config", &cfg_file.to_string_lossy()], dir.join(format!("{name}.log")))
}

/// `gameservers`: these checks alone (a faster loop while working on them).
pub fn only(exe: &Path, out: &Path) -> Json {
    let report = Report::default();
    let started = Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    run(&report, exe, out, &fake, "harness-observer-key");
    crate::conformance::finish(report, started, json!({}))
}

pub fn run(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) {
    std::thread::scope(|s| {
        s.spawn(|| report.section("provider", || local_provider(report, exe, out, fake, key)));
        s.spawn(|| report.section("provider address", || unreachable_public(report, exe, out, fake, key)));
        s.spawn(|| report.section("relay telemetry", || relay_telemetry(report, exe, out, fake, key)));
        s.spawn(|| report.section("node link", || node_link(report, exe, out, fake, key)));
        s.spawn(|| report.section("versus lobby", || versus_lobby(report, exe, out, fake, key)));
        s.spawn(|| crate::lobby::port_alerts(report, exe, out, fake));
    });
}

fn settings(fake: &FakeMatch, key: &str, local: Option<(u16, u16)>, more: Vec<String>) -> Settings {
    let mut extra = vec![format!("ObserverKey: {key}"), "ZamboniTopology: Relayed".into(), "Telemetry: false".into()];
    extra.extend(more);
    Settings { redirector: false, match_server: Some(fake.addr), extra, local_provider: local, db: None }
}

fn local_provider(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) -> Result<(), String> {
    let ports = free_ports(PORTS, 0)?;
    let blaze = Blaze::start(exe, &out.join("blaze-c"), &settings(fake, key, Some((ports, ports + PORTS)), vec![])).map_err(e)?;
    scenario(report, "provider", &blaze, key, (ports, ports + PORTS), None, 3000)
}

/// The provider in Blaze's process gives its relays a public address this machine may not reach
/// (no NAT hairpin: a rig's PublicIp auto, 192.0.2.1 here): Blaze still tells it of a joining
/// player over loopback. Before, the Rust port sent that to the public address and the join failed
/// after 10 s (GAME_FULL); C# maps only the address it looks up itself.
fn unreachable_public(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) -> Result<(), String> {
    let ports = free_ports(PORTS, 7)?;
    let more = vec!["Provider.PublicIp: 192.0.2.1".to_string()];
    let blaze = Blaze::start(exe, &out.join("blaze-p"), &settings(fake, key, Some((ports, ports + PORTS)), more)).map_err(e)?;
    let mut h = sign(blaze.core, "pa_host", 5001)?;
    let r = h.call("GameManager.createGame", &client::create_game("1", 4)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let setup = h.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("no NotifyGameSetup")?;
    let relay = host_address(&setup);
    let mut j = sign(blaze.core, "pa_join", 5002)?;
    let started = Instant::now();
    let err = join(&mut j, gid)?;
    report.check("provider address: relays at an address this machine cannot reach: a join still reaches the provider",
        r.error == 0 && relay.is_some_and(|(_, _, ip)| ip == Some(0xC000_0201)) && err == 0,
        format!("{} relay {relay:?}, join {} in {} ms", error_name(r.error), error_name(err), started.elapsed().as_millis()));
    Ok(())
}

/// What the relays measure (each player's connection, the relay's own timing) reaches the match
/// server through Blaze, one post for both, and in the relay's own words (its first five fields in order).
fn relay_telemetry(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) -> Result<(), String> {
    let ports = free_ports(PORTS, 61)?;
    let extra = vec![format!("ObserverKey: {key}"), "ZamboniTopology: Relayed".into(), "Telemetry: true".into()];
    let s = Settings { redirector: false, match_server: Some(fake.addr), extra, local_provider: Some((ports, ports + PORTS)), db: None };
    let blaze = Blaze::start(exe, &out.join("blaze-t"), &s).map_err(e)?;
    let mut h = sign(blaze.core, "rt_host", 5101)?;
    let r = h.call("GameManager.resetDedicatedServer", &open_game()).map_err(e)?;
    let setup = h.wait_note("GameManager.NotifyGameSetup", 10 * S, |_| true).ok_or("no NotifyGameSetup")?;
    let gid = game_id(&setup);
    std::thread::sleep(S);
    h.call("GameManager.removePlayer", &Struct::new().with("GID", gid).with("PID", h.id).with("REAS", crate::proto::REMOVED_PLAYER_LEFT)).map_err(e)?;
    let mine = format!(r#"{{"v":1,"src":"relay","game":{gid},"ts":"#);
    let post = fake.wait("/api/server/telemetry", 25 * S, |c| {
        c.body.as_str().map_or_else(|| c.body.to_string(), String::from).lines().any(|l| l.starts_with(&mine) && l.contains(r#""event":"end""#))
    });
    report.check("a relay's telemetry reaches the match server through Blaze", r.error == 0 && post.is_some(), error_name(r.error));
    report.check("the relay's telemetry is not in Blaze's log", !blaze.log().contains(r#""t":"telemetry""#) && !blaze.log().contains(r#"\"ev\":\"telemetry"#), "");
    Ok(())
}

/// A head-to-head lobby (createGame, a friend invite) plays on the game server when its host is near
/// it, peer hosted when the host is far and PeerOnlyOutsideNorthAmerica is off (on: peer.rs); a team
/// lobby always on the server.
fn versus_lobby(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) -> Result<(), String> {
    for (i, (ping, slots, peer)) in [(30, 2, false), (75, 2, true), (110, 2, true), (110, 12, false)].into_iter().enumerate() {
        let ports = free_ports(PORTS, 13 + 9 * i as u32)?;
        let more = vec!["VersusOnGameServer: true".into(), format!("TestPingMs: {ping}"), "PeerOnlyOutsideNorthAmerica: false".into()];
        let blaze = Blaze::start(exe, &out.join(format!("blaze-v{i}")), &settings(fake, key, Some((ports, ports + PORTS)), more)).map_err(e)?;
        let mut h = sign(blaze.core, &format!("vl_host{i}"), 6001 + 2 * i as u64)?;
        let r = h.call("GameManager.createGame", &client::create_game(if slots == 2 { "1" } else { "3" }, slots)).map_err(e)?;
        let gid = r.body.int("GID").unwrap_or(-1);
        let mut g = sign(blaze.core, &format!("vl_guest{i}"), 6002 + 2 * i as u64)?;
        let joined = join(&mut g, gid)?;
        let setup = g.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("no NotifyGameSetup")?;
        let host = setup.strukt("GAME").and_then(|d| d.strukt("THST")).and_then(|t| t.int("HPID"));
        let addresses = roster(&setup).iter().filter(|p| p.get("PNET").is_some()).count();
        let relay = attrs(&setup).iter().any(|(k, _)| k == "RSREL");
        // Peer hosted, the two games are told to open their direct path; else traffic stays in the tunnel.
        let pair = serde_json::json!({"a": 6001 + 2 * i, "b": 6002 + 2 * i});
        let probed = fake.wait("/api/server/peer-probe", std::time::Duration::from_secs(2), |c| c.body == pair).is_some();
        report.check(&format!("lobby for {slots}, host {ping} ms away: direct path {}", if peer { "opened" } else { "not asked for" }),
            probed == peer, format!("probed {probed}"));
        let want = if peer { (Some(h.id as i128), 2, false) } else { (Some(123), 0, true) };
        report.check(&format!("lobby for {slots}, host {ping} ms away: {}", if peer { "peer hosted" } else { "on the game server" }),
            r.error == 0 && joined == 0 && (host, addresses, relay) == want,
            format!("{} host {host:?}, {addresses} addresses, relay {relay}", error_name(joined)));
        if peer {
            // Being played: a third takes no part, also in the place of a player who left.
            let mut third = sign(blaze.core, &format!("vl_third{i}"), 6101 + i as u64)?;
            h.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", crate::proto::GAME_STATE_IN_GAME)).map_err(e)?;
            let full = join(&mut third, gid)?;
            g.call("GameManager.removePlayer", &Struct::new().with("GID", gid).with("PID", g.id).with("REAS", crate::proto::REMOVED_PLAYER_LEFT)).map_err(e)?;
            let left = join(&mut third, gid)?;
            report.check("a player-hosted Versus match being played takes no third", full != 0 && left != 0,
                format!("{}, once one left {}", error_name(full), error_name(left)));
        }
    }
    Ok(())
}

fn node_link(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch, key: &str) -> Result<(), String> {
    let dir = out.join("blaze-d");
    fs::create_dir_all(&dir).map_err(e)?;
    let keys = dir.join("node-keys.txt");
    fs::write(&keys, format!("# harness node\nnode_1 {NODE_KEY}\n")).map_err(e)?;
    let more = vec!["ProviderLink: NodeLink".into(), format!("NodeKeysFile: '{}'", keys.display())];
    let blaze = Blaze::start(exe, &dir, &settings(fake, key, None, more)).map_err(e)?;

    // A node with a key Blaze does not hold is refused, and never takes a game.
    let ports = free_ports(PORTS * 2, 4500)?;
    let wrong = start_node(&dir, "node-wrong", WRONG_KEY, blaze.node_link, ports + PORTS, key)?;
    let refused = until(10 * S, || wrong.log().contains("link_down") && blaze.log().contains("failed authentication"));
    report.check("node link: a node with a wrong key is refused", refused, "");
    drop(wrong);

    let node = start_node(&dir, "node", NODE_KEY, blaze.node_link, ports, key)?;
    let up = until(10 * S, || node.log().contains("\"link_up\""));
    report.check("node link: the node proves its key and is welcomed", up, "");
    if !up {
        return Err("the node never linked".into());
    }
    scenario(report, "node link", &blaze, key, (ports, ports + PORTS), Some(&node), 4000)?;

    // The node goes away with a game on it: after 5 s without a frame it is lost, and so is the game.
    let mut h = sign(blaze.core, "node_lost", 4090)?;
    let r = h.call("GameManager.resetDedicatedServer", &open_game()).map_err(e)?;
    let setup = h.wait_note("GameManager.NotifyGameSetup", 10 * S, |_| true);
    let on_relay = setup.as_ref().and_then(host_address).is_some_and(|(m, _, _)| m == 1);
    drop(node);
    let failed = until(15 * S, || blaze.log().contains("server failure"));
    report.check("node link: a node lost with a game on it: the game is a server failure", r.error == 0 && on_relay && failed,
        format!("{} on relay {on_relay}, failed {failed}", error_name(r.error)));
    Ok(())
}

/// One server's game server checks; `node`: the rinkside-node the games run on (else the provider
/// in Blaze's process). `base`: the first XUID of its players.
fn scenario(report: &Report, label: &str, blaze: &Blaze, key: &str, (lo, hi): (u16, u16), node: Option<&Proc>, base: u64)
    -> Result<(), String> {
    let core = blaze.core;
    let api = blaze.api.as_str();
    let t = if node.is_some() { "nl" } else { "lp" };
    let in_range = |p: i128| p >= lo as i128 && p < hi as i128;

    // ---- a relayed game (ZamboniTopology: Relayed): the H2H relay ----
    let mut rh = sign(core, &format!("{t}_rh"), base + 1)?;
    let r = rh.call("GameManager.createGame", &client::create_game("1", 4)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let setup = rh.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("relayed: no NotifyGameSetup")?;
    let relay = host_address(&setup);
    let port = relay.map_or(0, |(_, p, _)| p as u16);
    report.check(&format!("{label}: a relayed game gets a relay: its address is the game's host address"),
        r.error == 0 && relay.is_some_and(|(m, p, ip)| m == 3 && in_range(p) && ip == Some(LOOPBACK)) && udp_bound(port),
        format!("{} {relay:?}", error_name(r.error)));
    let mut rj = sign(core, &format!("{t}_rj"), base + 2)?;
    let err = join(&mut rj, gid)?;
    let js = rj.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid);
    let host_entry = js.as_ref().map(roster).unwrap_or_default().into_iter().find(|p| p.int("PID") == Some(rh.id as i128));
    let host_net = host_entry.as_ref().and_then(|p| match p.get("PNET") { Some(Value::Union(u)) => u.value.as_ref().map(|v| (u.member, v.int("PORT"))), _ => None });
    report.check(&format!("{label}: joining a relayed game: the provider takes the player, the roster names the relay"),
        err == 0 && host_net == Some((3, Some(port as i128))), format!("{} {host_net:?}", error_name(err)));
    let (a, b) = (UdpSocket::bind("127.0.0.1:0").map_err(e)?, UdpSocket::bind("127.0.0.1:0").map_err(e)?);
    for x in [&a, &b] {
        x.set_read_timeout(Some(2 * S)).map_err(e)?;
    }
    let to = SocketAddr::from(([127, 0, 0, 1], port));
    let mut buf = [0u8; 16];
    a.send_to(b"a1", to).map_err(e)?;
    std::thread::sleep(Duration::from_millis(200));
    b.send_to(b"b1", to).map_err(e)?;
    let got_a = a.recv(&mut buf).map(|n| buf[..n].to_vec()).unwrap_or_default();
    a.send_to(b"a2", to).map_err(e)?;
    let got_b = b.recv(&mut buf).map(|n| buf[..n].to_vec()).unwrap_or_default();
    report.check(&format!("{label}: the relay forwards UDP between the two announced players"), got_a == b"b1" && got_b == b"a2",
        format!("{:?} {:?}", String::from_utf8_lossy(&got_a), String::from_utf8_lossy(&got_b)));
    let mut rk = sign(core, &format!("{t}_rk"), base + 3)?;
    let err = join(&mut rk, gid)?;
    let rkid = rk.id as i128;
    let told = rh.wait_note("GameManager.NotifyPlayerJoining", S, |n| n.strukt("PDAT").and_then(|p| p.int("PID")) == Some(rkid)).is_some();
    report.check(&format!("{label}: a third player on a relayed game: the relay refuses, GAME_FULL, the join rolled back"),
        err == GM_ERR_GAME_FULL && !told, format!("{} told {told}", error_name(err)));
    vote_line(&mut rh, &format!("start\t{}", rj.name))?;
    let refusal = heard_vote(&mut rh, "refused\t", 5 * S);
    report.check(&format!("{label}: vote kick outside Online Team Play: refused to the starter"),
        refusal.as_deref() == Some("refused\tVote kick is only in Online Team Play."), format!("{refusal:?}"));
    leave(&mut rh, gid)?;
    let ended = rj.wait_note("GameManager.NotifyGameRemoved", 5 * S, |n| n.int("GID") == Some(gid)).is_some();
    report.check(&format!("{label}: the relayed game ends with its host: its relay stops"), ended && until(5 * S, || !udp_bound(port)), "");
    drop((rj, rk));

    // ---- a dedicated game (resetDedicatedServer, Online Team Play) ----
    let mut dh = sign(core, &format!("{t}_dh"), base + 11)?;
    let r = dh.call("GameManager.resetDedicatedServer", &open_game()).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let setup = dh.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("dedicated: no NotifyGameSetup")?;
    let relay = host_address(&setup);
    let port = relay.map_or(0, |(_, p, _)| p as u16);
    let g = setup.strukt("GAME").cloned().unwrap_or_default();
    let admins: Vec<i128> = g.list("ADMN").unwrap_or(&[]).iter().filter_map(|v| v.as_int()).collect();
    let a_ = attrs(&setup);
    report.check(&format!("{label}: a dedicated game: on its relay (XLSP address, RSREL), in PRE_GAME, the server (123) as host and admin"),
        r.error == 0 && relay.is_some_and(|(m, p, _)| m == 1 && in_range(p)) && has(&a_, "RSREL", &format!("127.0.0.1:{port}"))
            && g.int("GSTA") == Some(130) && admins.contains(&123) && admins.contains(&(dh.id as i128))
            && g.strukt("THST").and_then(|h| h.int("HPID")) == Some(123),
        format!("{} {relay:?} {admins:?} state {:?}", error_name(r.error), g.int("GSTA")));
    report.check(&format!("{label}: the dedicated game's relay is up (its observer port answers)"),
        TcpStream::connect_timeout(&SocketAddr::from(([127, 0, 0, 1], port)), 2 * S).is_ok(), "");
    let mut d1 = sign(core, &format!("{t}_d1"), base + 12)?;
    let mut d2 = sign(core, &format!("{t}_d2"), base + 13)?;
    let (e1, e2) = (join(&mut d1, gid)?, join(&mut d2, gid)?);
    let s2 = d2.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid);
    let entries = s2.as_ref().map(roster).unwrap_or_default();
    report.check(&format!("{label}: players join the dedicated game; their entries carry no address"),
        e1 == 0 && e2 == 0 && entries.len() == 3 && entries.iter().all(|p| p.get("PNET").is_none()),
        format!("{} {} {} entries", error_name(e1), error_name(e2), entries.len()));

    // ---- vote kick: the host starts it against d2, d1 agrees ----
    // A vote stays inside one team, by the side each copy reports.
    for c in [&mut dh, &mut d1, &mut d2] {
        vote_line(c, "side\t0")?;
    }
    vote_line(&mut dh, &format!("start\t{}", d2.name))?;
    let vote = format!("vote\t{}\t{}\t1\t2\t", d2.name, dh.name);
    let (hv, tv) = (heard_vote(&mut dh, &vote, 5 * S), heard_vote(&mut d2, &vote, 5 * S));
    report.check(&format!("{label}: vote kick: every player hears the vote, the target as the target"),
        hv.as_deref().is_some_and(|v| v.ends_with("\t1")) && tv.as_deref().is_some_and(|v| v.ends_with("\t3")), format!("{hv:?} {tv:?}"));
    vote_line(&mut d1, "yes")?;
    let passed = heard_vote(&mut dh, &format!("passed\t{}", d2.name), 5 * S).is_some();
    let d2id = d2.id as i128;
    let out_ = d2.wait_note("GameManager.NotifyPlayerRemoved", 10 * S, |n| n.int("PID") == Some(d2id)).is_some();
    let relay_told = node.is_none_or(|n| until(5 * S, || n.log().contains("\"vote_kick\"")));
    report.check(&format!("{label}: vote kick passes: the target is out of the game{}", if node.is_some() { ", its relay told over the link" } else { "" }),
        passed && out_ && relay_told, format!("passed {passed} removed {out_} relay {relay_told}"));
    drop(d2);

    // ---- observers: mint, relay hello, '@' sign-in, joined mid-match ----
    let r = dh.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", crate::proto::GAME_STATE_IN_GAME)).map_err(e)?;
    if r.error != 0 {
        return Err(format!("advanceGameState: {}", error_name(r.error)));
    }
    let (code, ticket) = api_json(api, "observers", key, Some(json!({"player": dh.name})));
    let name = ticket["name"].as_str().unwrap_or("").to_string();
    let token = ticket["token"].as_str().unwrap_or("").to_string();
    report.check(&format!("{label}: POST /observers for a player on a relay: a name, its token and the relay"),
        code == 200 && name.starts_with("@Observer") && !token.is_empty() && ticket["relay"] == format!("127.0.0.1:{port}")
            && ticket["gameId"].as_i64() == Some(gid as i64) && ticket["mode"] == "teamplay" && ticket["delay"] == 0,
        format!("{code} {ticket}"));
    let no_hello = {
        let (code, t2) = api_json(api, "observers", key, Some(json!({"player": dh.name})));
        let n2 = t2["name"].as_str().unwrap_or("").to_string();
        std::thread::spawn(move || (code, client::sign_in(core, &n2, base + 30).map(|(_, s)| s.last().map(|(_, r)| r.error))))
    };
    let hello = relay_hello(port, &token);
    report.check(&format!("{label}: the observer's relay hello is taken"), hello.as_ref().is_ok_and(|(_, l)| l == "OK"),
        format!("{:?}", hello.as_ref().map(|(_, l)| l)));
    let started = Instant::now();
    let mut obs = sign(core, &name, base + 20)?;
    report.check(&format!("{label}: the observer signs in under its name after its hello"), obs.name == name && started.elapsed() < 9 * S,
        format!("{:.1} s", started.elapsed().as_secs_f64()));
    let r = obs.call("GameManager.joinGame", &Struct::new().with("GID", 0).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(e)?;
    let os = obs.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid);
    let last = os.as_ref().map(roster).unwrap_or_default().last().cloned().unwrap_or_default();
    let oa = os.as_ref().map(attrs).unwrap_or_default();
    report.check(&format!("{label}: the observer joins its ticket's game, set up as the lobby was with itself last"),
        r.error == 0 && r.body.int("GID") == Some(gid) && os.as_ref().and_then(|s| s.strukt("GAME")).and_then(|g| g.int("GSTA")) == Some(130)
            && has(&oa, "RSGO", "1") && last.str("NAME") == Some(name.as_str()) && last.int("SID") == Some(11),
        format!("{} last {:?} {:?}", error_name(r.error), last.str("NAME"), last.int("SID")));
    let wch = dh.wait_note("GameManager.NotifyGameAttribChange", 5 * S, |n| map_strings(n, "ATTR").iter().any(|(k, v)| k == "RSWCH" && v == "1"));
    report.check(&format!("{label}: the players hear how many watch (RSWCH)"), wch.is_some(), "");
    let (_, list) = api_json(api, "observers", key, None);
    report.check(&format!("{label}: GET /observers names the observer"), list[gid.to_string()] == json!([name]), list.to_string());
    let oid = obs.id as i128;
    obs.call("GameManager.updateMeshConnection", &Struct::new().with("GID", gid).with("TARG", client::structs(vec![
        Struct::new().with("PID", 123).with("STAT", 2u8)]))).map_err(e)?;
    let done = obs.wait_note("GameManager.NotifyPlayerJoinCompleted", 5 * S, |n| n.int("PID") == Some(oid)).is_some();
    let replay = obs.wait_note("GameManager.NotifyGameStateChange", 5 * S, |n| n.int("GSTA") == Some(GAME_STATE_IN_GAME)).is_some();
    let leaked = d1.wait_note("GameManager.NotifyPlayerJoinCompleted", S, |n| n.int("PID") == Some(oid)).is_some();
    report.check(&format!("{label}: the observer's connection completes its join, then the match so far replays (IN_GAME)"),
        done && replay && !leaked, format!("done {done} replay {replay} players told {leaked}"));
    let err = leave(&mut obs, gid)?;
    let own = obs.wait_note("GameManager.NotifyPlayerRemoved", 5 * S, |n| n.int("PID") == Some(oid)).is_some();
    let told = d1.wait_note("GameManager.NotifyPlayerRemoved", S, |n| n.int("PID") == Some(oid)).is_some();
    let (_, list) = api_json(api, "observers", key, None);
    report.check(&format!("{label}: the observer leaves: only it hears so, it is off the list"),
        err == 0 && own && !told && list.get(gid.to_string()).is_none(), format!("{} own {own} players {told} {list}", error_name(err)));
    drop(hello);
    let (_, steps) = client::sign_in(core, &name, base + 21).map_err(e)?;
    let again = steps.last().map(|(_, r)| r.error);
    report.check(&format!("{label}: a used ticket's name signs in no more"), again == Some(AUTH_ERR_INVALID_PERSONA), format!("{again:?}"));
    let waited = no_hello.join().map_err(|_| "sign-in thread")?;
    report.check(&format!("{label}: a minted name without its relay hello: refused after the wait"),
        waited.0 == 200 && matches!(waited.1, Ok(Some(AUTH_ERR_INVALID_PERSONA))), format!("{waited:?}"));

    // ---- in-game spectating (C8) ----
    let mut sp = sign(core, &format!("{t}_sp"), base + 40)?;
    let crit = Struct::new().with("RLST", client::structs(vec![
        Struct::new().with("NAME", "OSDK_gameMode").with("THLD", "OSDK_matchExact").with("VALU", client::strings(&["3"])),
    ]));
    let r = sp.call("GameManager.getGameListSubscription", &Struct::new().with("GLID", crit).with("GVER", PROTOCOL).with("LCAP", 10u32)).map_err(e)?;
    let lid = r.body.int("GLID").unwrap_or(-1);
    let listed = sp.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| n.int("GLID") == Some(lid)).and_then(|n| {
        n.list("UPDT")?.iter().filter_map(|v| v.as_struct()).find(|m| m.strukt("GAM").and_then(|g| g.int("GID")) == Some(gid))
            .and_then(|m| m.strukt("GAM").map(|g| map_strings(g, "ATTR")))
    });
    report.check(&format!("{label}: a match that takes spectators is in game lists, marked RSLIVE"),
        listed.as_ref().is_some_and(|a| has(a, "RSLIVE", "1") && has(a, "RSMODE", "teamplay") && has(a, "RSWCH", "0")), format!("{listed:?}"));
    let (code, sp_list) = api_json(api, "spectatable", key, None);
    report.check(&format!("{label}: GET /spectatable lists the match"), code == 200 && sp_list[gid.to_string()]["mode"] == "teamplay"
        && sp_list[gid.to_string()]["delay"] == 0, sp_list.to_string());
    let err = join(&mut sp, gid)?;
    let ss = sp.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid);
    let sa = ss.as_ref().map(attrs).unwrap_or_default();
    let last = ss.as_ref().map(roster).unwrap_or_default().last().cloned().unwrap_or_default();
    let sp_name = format!("@{}", sp.name);
    report.check(&format!("{label}: joining the match spectates it: '@' + gamertag, the relay stream in its setup"),
        err == 0 && last.str("NAME") == Some(sp_name.as_str()) && sa.iter().any(|(k, v)| k == "RSOBS" && !v.is_empty())
            && has(&sa, "RSREL", &format!("127.0.0.1:{port}")) && has(&sa, "RSDLY", "0") && has(&sa, "RSMODE", "teamplay"),
        format!("{} {:?}", error_name(err), last.str("NAME")));
    let (_, sp_list) = api_json(api, "spectatable", key, None);
    report.check(&format!("{label}: GET /spectatable names who watches"), sp_list[gid.to_string()]["watchers"] == json!([sp.name]), sp_list.to_string());

    // ---- the game ends: its relay stops ----
    leave(&mut sp, gid)?;
    leave(&mut d1, gid)?;
    leave(&mut dh, gid)?;
    let stopped = until(8 * S, || !udp_bound(port));
    let node_stopped = node.is_none_or(|n| until(5 * S, || n.log().contains("\"instance_stopped\"")));
    report.check(&format!("{label}: the dedicated game's last player leaves: its relay stops"), stopped && node_stopped,
        format!("port free {stopped}, node {node_stopped}"));
    Ok(())
}
