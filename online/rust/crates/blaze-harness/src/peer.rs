//! `peer`: who plays peer hosted. This Blaze server with a real match server (`--match <rinkside-match>`) and its tunnel,
//! relays from the provider in Blaze's process, and scripted games on loopback: each has an account and a game ticket,
//! registers with the tunnel, answers its probes with the pings the check gives it, signs in to Blaze (which asks the match
//! server whether that address is really that account's game) and searches. Its loopback address stands for a region:
//! IpRegionsFile maps 127.10.x.x to North America, 127.20.x.x to Europe, 127.30.x.x to South America; the rest is unknown.
//!
//! What could fail: a match with one player in North America peer hosted, whichever of the two searched first, in any
//! mode; or one with a player of unknown region (loopback, not in the table, no table at all); a match of two others kept
//! on the server though far and faster direct, or peer hosted though the direct path is slower, gone, or both are
//! near; the address of the tunnel, the match server or Blaze itself taken for the player's; an address at the edge of a
//! run given its neighbour's region; a pair that can't be peer hosted waiting for a probe; a lobby (createGame, Play a
//! Friend) peer hosted by its host's region alone; a peer hosted lobby that lost a player filled by someone in North
//! America, by a search or by a join, or closed to those outside it; no match at all when no game server has room; the rule
//! not turned off by its key; no reason in the log, or a player's address in the reason.

use std::net::{Ipv4Addr, SocketAddr, UdpSocket};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicI32, AtomicU32, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use blaze_proto::tdf::Struct;
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::client::{self, Client};
use crate::conformance::Report;
use crate::gameservers::{attrs, e, free_ports, game_id, leave, until};
use crate::proto::*;

const S: Duration = Duration::from_secs(1);
const RELAYS: u16 = 32;
/// The runs start and end inside their networks, to try the addresses at their edges.
const REGIONS: &str = "# harness\n00000000 -\n7f0a0000 NA\n7f0b0000 -\n7f140005 EU\n7f14000a -\n7f141000 EU\n7f150000 -\n7f1e0000 SA\n7f1f0000 -\n";

struct Stop(Child);
impl Drop for Stop {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// The match server's `xuid_for`.
fn xuid_for(name: &str) -> u64 {
    0x0009_0000_0000_0000 | name.to_lowercase().bytes().fold(2166136261u32, |h, b| (h ^ b as u32).wrapping_mul(16777619)) as u64
}

fn packet(kind: u8, body: &[&[u8]]) -> Vec<u8> {
    let mut p = b"NHLT".to_vec();
    p.extend_from_slice(&[kind, 0, 0, 0]);
    body.iter().for_each(|b| p.extend_from_slice(b));
    p
}

/// A game online: its tunnel sockets (a thread keeps them registered and answers probes) and its Blaze connection.
struct Player {
    blaze: Client,
    probes: Arc<AtomicU32>,
    stop: Arc<AtomicBool>,
}

impl Drop for Player {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
    }
}

/// A running Blaze, for the players' threads (`Blaze` itself holds its process and stays in one).
struct At {
    core: SocketAddr,
    log: PathBuf,
}

impl At {
    fn new(b: &Blaze) -> At {
        At { core: b.core, log: b.dir.join("blaze.log") }
    }

    fn log(&self) -> String {
        std::fs::read_to_string(&self.log).unwrap_or_default()
    }
}

struct Site {
    url: String,
    tunnel: SocketAddr,
    made: AtomicU32,
}

impl Site {
    fn post(&self, path: &str, token: &str, body: Json) -> Result<Json, String> {
        let from = self.made.load(Ordering::Relaxed);
        ureq::post(&format!("{}{path}", self.url)).timeout(10 * S).set("Authorization", &format!("Bearer {token}"))
            .set("X-Forwarded-For", &format!("198.51.100.{}", 1 + from % 250)).send_json(body).map_err(e)?.into_json().map_err(e)
    }

    /// `direct`, `server`: the pings (ms) this game answers a probe with.
    fn player(&self, blaze: &At, from: &str, direct: i32, server: i32) -> Result<Player, String> {
        let from: Ipv4Addr = from.parse().map_err(e)?;
        // Letters: the match server's name filter finds words in digits (peer_14_2848 is refused).
        let name: String = format!("peer_{}_{}", self.made.fetch_add(1, Ordering::Relaxed), std::process::id() % 10000).chars()
            .map(|c| c.to_digit(10).map_or(c, |d| b"bcdghjlmpr"[d as usize] as char)).collect();
        let xuid = xuid_for(&name);
        let token = self.post("/api/register", "", json!({"username": name, "password": "harness-password"}))?["token"].as_str().unwrap_or("").to_string();
        let ticket = self.post("/api/game-ticket", &token, json!({}))?["ticket"].as_str().unwrap_or("").to_string();
        let sock = || -> Result<UdpSocket, String> {
            let s = UdpSocket::bind((from, 0)).map_err(e)?;
            s.set_read_timeout(Some(Duration::from_millis(50))).map_err(e)?;
            Ok(s)
        };
        let (main, second, tunnel) = (sock()?, sock()?, self.tunnel);
        let (probes, stop, seen) = (Arc::new(AtomicU32::new(0)), Arc::new(AtomicBool::new(false)), Arc::new(AtomicI32::new(0)));
        let (p, st, sn) = (probes.clone(), stop.clone(), seen.clone());
        std::thread::spawn(move || {
            let mut said = Instant::now() - 9 * S;
            let mut buf = [0u8; 2048];
            while !st.load(Ordering::Relaxed) {
                // Every 2 s in play; quicker until the tunnel knows both sockets.
                if said.elapsed() > if sn.load(Ordering::Relaxed) == 3 { 2 * S } else { S / 5 } {
                    said = Instant::now();
                    let _ = main.send_to(&packet(1, &[&7u32.to_le_bytes(), &xuid.to_le_bytes(), ticket.as_bytes()]), tunnel);
                    let _ = second.send_to(&packet(16, &[&7u32.to_le_bytes(), &xuid.to_le_bytes()]), tunnel);
                }
                for (bit, s) in [(1, &main), (2, &second)] {
                    let Ok((n, _)) = s.recv_from(&mut buf) else { continue };
                    match buf[4] {
                        2 | 16 => _ = sn.fetch_or(bit, Ordering::Relaxed),
                        17 if n >= 16 => {
                            p.fetch_add(1, Ordering::Relaxed);
                            let _ = main.send_to(&packet(18, &[&buf[8..16], &direct.to_le_bytes(), &server.to_le_bytes()]), tunnel);
                        }
                        _ => {}
                    }
                }
            }
        });
        if !until(10 * S, || seen.load(Ordering::Relaxed) == 3) {
            stop.store(true, Ordering::Relaxed);
            return Err(format!("{name} from {from}: the tunnel did not take its sockets"));
        }
        let (blaze, steps) = client::sign_in_from(Some(from), blaze.core, &name, xuid).map_err(e)?;
        match steps.iter().find(|(_, r)| r.error != 0) {
            Some((step, r)) => Err(format!("{name} from {from}: {step} answered {}", error_name(r.error))),
            None => Ok(Player { blaze, probes, stop }),
        }
    }
}

fn search(p: &mut Player, mode: &str, roster: &str) -> Result<(), String> {
    match p.blaze.call("GameManager.startMatchmaking", &client::search(mode, roster)).map_err(e)?.error {
        0 => Ok(()),
        err => Err(format!("startMatchmaking: {}", error_name(err))),
    }
}

/// (game, peer hosted, its host): by a player and without a relay, or by the game server on one; Err for a mix of the two.
fn hosted(p: &mut Player) -> Result<(i128, bool, i128), String> {
    let n = p.blaze.wait_note("GameManager.NotifyGameSetup", 30 * S, |_| true).ok_or("no NotifyGameSetup")?;
    let host = n.strukt("GAME").and_then(|d| d.strukt("THST")).and_then(|t| t.int("HPID")).unwrap_or(-1);
    let relay = attrs(&n).iter().any(|(k, _)| k == "RSREL");
    match (host == 123, relay) {
        (true, true) => Ok((game_id(&n), false, host)),
        (false, false) => Ok((game_id(&n), true, host)),
        _ => Err(format!("host {host}, relay {relay}")),
    }
}

struct Match {
    players: [Player; 2],
    game: i128,
    peer: bool,
    host: i128,
}

/// Two searches; the first one's address, then the second's. `pings`: direct, then each one's to the server.
fn play(site: &Site, blaze: &At, mode: &str, (a, b): (&str, &str), (direct, sa, sb): (i32, i32, i32)) -> Result<Match, String> {
    let roster = format!("peer{}", site.made.load(Ordering::Relaxed));
    let (mut a, mut b) = (site.player(blaze, a, direct, sa)?, site.player(blaze, b, direct, sb)?);
    search(&mut a, mode, &roster)?;
    search(&mut b, mode, &roster)?;
    let ((game, peer, host), other) = (hosted(&mut a)?, hosted(&mut b)?);
    if other != (game, peer, host) {
        return Err(format!("the two were told different games: {:?} and {other:?}", (game, peer, host)));
    }
    Ok(Match { players: [a, b], game, peer, host })
}

/// The line that says why this pair's match was hosted as it was.
fn reason(blaze: &At, m: &Match) -> String {
    let [a, b] = &m.players;
    blaze.log().lines().rfind(|l| l.contains("match: ") && l.contains(&a.blaze.name) && l.contains(&b.blaze.name) && l.contains("->"))
        .and_then(|l| l.split("match: ").nth(1)).unwrap_or("").to_string()
}

pub fn run(exe: &Path, match_exe: &Path, out: &Path) -> Json {
    let report = Report::default();
    let started = Instant::now();
    report.section("peer hosted", || checks(&report, exe, match_exe, out));
    crate::conformance::finish(report, started, json!({}))
}

fn checks(report: &Report, exe: &Path, match_exe: &Path, out: &Path) -> Result<(), String> {
    let http = std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
    let udp = UdpSocket::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
    let log = std::fs::File::create(out.join("match.log")).map_err(e)?;
    let _server = Stop(Command::new(match_exe).args(["--db", &out.join("match.db").to_string_lossy(), "--host", "127.0.0.1", "--http-port", &http.to_string(),
        "--tunnel-port", &udp.to_string(), "--server-key", "harness-key", "--test-tuning"])
        .stdin(Stdio::null()).stdout(Stdio::null()).stderr(log).spawn().map_err(e)?);
    let site = Site { url: format!("http://127.0.0.1:{http}"), tunnel: SocketAddr::from(([127, 0, 0, 1], udp)), made: AtomicU32::new(0) };
    if !until(15 * S, || std::net::TcpStream::connect(("127.0.0.1", http)).is_ok()) {
        return Err("the match server did not start".into());
    }
    let table = out.join("regions.txt");
    std::fs::write(&table, REGIONS).map_err(e)?;
    let table = format!("IpRegionsFile: '{}'", table.display());
    let blaze = |dir: &str, relays: bool, extra: &[&str]| -> Result<Blaze, String> {
        let ports = free_ports(RELAYS, dir.len() as u32 * 41)?;
        let mut lines = vec!["VersusOnGameServer: true".to_string(), "RequireVerifiedPlayers: true".into(), "Telemetry: false".into()];
        lines.extend(extra.iter().map(|l| l.to_string()));
        Blaze::start(exe, &out.join(dir), &Settings { redirector: false, match_server: Some(([127, 0, 0, 1], http).into()), extra: lines,
            local_provider: relays.then_some((ports, ports + RELAYS)), db: None }).map_err(e)
    };

    // The C# server never looks at a lobby host's distance, and refuses the key.
    let rust = exe.file_stem().is_some_and(|n| n != "blazeserver");
    let keys = [table.as_str(), "TestPingMs: 110"];
    let server = blaze("blaze", true, if rust { &keys } else { &keys[..1] })?;
    let main = At::new(&server);
    const FAR: (i32, i32, i32) = (48, 110, 119);
    let (na, na2, eu, eu2, sa) = ("127.10.0.7", "127.10.200.8", "127.20.16.7", "127.20.200.8", "127.30.0.7");
    // (what, mode, the players' addresses, pings, peer hosted, probes, what the reason says)
    let table_of: &[(&str, &str, (&str, &str), (i32, i32, i32), bool, u32, &str)] = &[
        ("NA + NA, far and faster direct", "1", (na, na2), (5, 75, 80), false, 0, "regions NA/NA"),
        ("NA + EU, faster direct", "1", (na, eu), (90, 30, 110), false, 0, "regions NA/EU"),
        ("EU + NA, faster direct", "1", (eu, na), (90, 110, 30), false, 0, "regions EU/NA"),
        ("EU + EU", "1", (eu, eu2), FAR, true, 1, "regions EU/EU"),
        ("EU + South America", "1", (eu, sa), (190, 110, 140), true, 1, "regions EU/SA"),
        ("unknown + EU", "1", ("127.40.0.7", eu), FAR, false, 0, "regions ?/EU"),
        ("EU + unknown", "1", (eu, "127.40.0.7"), FAR, false, 0, "regions EU/?"),
        ("EU + EU, direct slower than the server", "1", (eu, eu2), (240, 110, 119), false, 1, "regions EU/EU"),
        ("EU + EU, no direct answer", "1", (eu, eu2), (-1, 110, 119), false, 2, "regions EU/EU"),
        ("EU + EU, both near the server", "1", (eu, eu2), (10, 30, 35), false, 1, "regions EU/EU"),
        ("HUT, EU + EU", "6", (eu, eu2), FAR, true, 1, "regions EU/EU"),
        ("HUT, NA + EU", "6", (na, eu), FAR, false, 0, "regions NA/EU"),
        ("the first and the last address of a run", "1", ("127.20.0.5", "127.20.0.9"), FAR, true, 1, "regions EU/EU"),
        ("the addresses before and after a run", "1", ("127.20.0.4", "127.20.0.10"), FAR, false, 0, "regions ?/?"),
    ];
    std::thread::scope(|s| {
        for t in table_of {
            let (site, main) = (&site, &main);
            s.spawn(move || report.section(t.0, || {
                let (what, mode, at, pings, peer, probes, says) = *t;
                let m = play(site, main, mode, at, pings)?;
                let (why, asked) = (reason(main, &m), m.players[0].probes.load(Ordering::Relaxed));
                // The server may take either search first (C#).
                let turned = says["regions ".len()..].split_once('/').map_or(String::new(), |(a, b)| format!("regions {b}/{a}"));
                let end = if peer { "-> peer hosted" } else { "-> game server" };
                report.check(&format!("{what}: {}", if peer { "peer hosted" } else { "on the game server" }),
                    m.peer == peer && asked == probes && (why.contains(says) || why.contains(&turned)) && why.trim_end().ends_with(end) && !why.contains("127."),
                    format!("{}, {asked} probes, log: {why}", if m.peer { "peer hosted" } else { "game server" }));
                Ok(())
            }));
            std::thread::sleep(S / 10); // names and rosters in order
        }
    });

    report.section("lobby", || {
        let (mut host, mut guest) = (site.player(&main, eu, 48, 110)?, site.player(&main, eu2, 48, 119)?);
        let gid = host.blaze.call("GameManager.createGame", &client::create_game("1", 2)).map_err(e)?.body.int("GID").unwrap_or(-1);
        let joined = join(&mut guest, gid)?;
        let (h, g) = (hosted(&mut host)?, hosted(&mut guest)?);
        report.check("a lobby made by a far player in EU (createGame): on the game server, who joins is not known yet",
            joined == 0 && !h.1 && !g.1, format!("{h:?} {g:?}"));
        if rust {
            report.check("the lobby's reason is in the log", main.log().contains("region EU, 110 ms from the server, far 60 -> game server"), "");
        }
        Ok(())
    });

    // Not Versus: its lobbies are not filled again once an opponent left.
    report.section("a player left", || {
        let mut m = play(&site, &main, "7", (eu, eu2), FAR)?;
        // The guest: a peer hosted game ends with its host.
        let guest = usize::from(m.players[0].blaze.id as i128 == m.host);
        let left = leave(&mut m.players[guest].blaze, m.game)?;
        let roster = format!("peer{}", site.made.load(Ordering::Relaxed) - 2);
        let mut american = site.player(&main, na, 48, 30)?;
        let refused = join(&mut american, m.game)?;
        report.check("a peer hosted lobby that lost a player: NA can't join it", m.peer && left == 0 && refused == GM_ERR_GAME_ENTRY_CRITERIA_FAILED,
            error_name(refused).to_string());
        search(&mut american, "7", &roster)?;
        let none = american.blaze.wait_note("GameManager.NotifyGameSetup", 11 * S, |_| true).is_none();
        report.check("a peer hosted lobby that lost a player: a search from NA is not put into it", none, "");
        drop(american);
        let mut european = site.player(&main, "127.20.77.1", 48, 100)?;
        search(&mut european, "7", &roster)?;
        let got = hosted(&mut european)?;
        report.check("a peer hosted lobby that lost a player: a search from EU is", got == (m.game, true, m.host), format!("{got:?}, the lobby {}", m.game));
        Ok(())
    });
    drop(server);

    report.section("no game server", || {
        let server = blaze("blaze-none", false, &[&table])?;
        let b = At::new(&server);
        let m = play(&site, &b, "1", (na, na2), (5, 30, 35))?;
        report.check("NA + NA with no game server instance: still played, peer hosted", m.peer && b.log().contains("no game server instance"), reason(&b, &m));
        Ok(())
    });
    report.section("rule off", || {
        let server = blaze("blaze-off", true, &[&table, "PeerOnlyOutsideNorthAmerica: false"])?;
        let b = At::new(&server);
        let m = play(&site, &b, "1", (na, eu), (90, 30, 110))?;
        report.check("PeerOnlyOutsideNorthAmerica off, NA + EU: peer hosted as before", m.peer, reason(&b, &m));
        Ok(())
    });
    report.section("built-in table", || {
        let server = blaze("blaze-builtin", true, &[])?;
        let b = At::new(&server);
        let m = play(&site, &b, "1", (eu, eu2), FAR)?;
        report.check("the built-in table: loopback is nowhere, the game server", !m.peer && reason(&b, &m).contains("regions ?/?") && !b.log().contains("IP region table"),
            reason(&b, &m));
        Ok(())
    });
    report.section("no table", || {
        let server = blaze("blaze-no-table", true, &["IpRegionsFile: missing.txt"])?;
        let b = At::new(&server);
        let m = play(&site, &b, "1", (eu, eu2), FAR)?;
        report.check("a table that can't be read: said in the log, every match on the game server", !m.peer && b.log().contains("IP region table"), reason(&b, &m));
        Ok(())
    });
    Ok(())
}

fn join(p: &mut Player, gid: i128) -> Result<u32, String> {
    Ok(p.blaze.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
        .with("ATTR", client::str_map(&[]))).map_err(e)?.error)
}
