//! The relay under rinkside-node, as production runs it: a fake Blaze on the node link
//! (contract C, the node's own auth.rs) reserves, joins and destroys; a fake match server takes
//! the shipped tick log. Translates the relay-facing steps of tools/tests/test_orchestrator_e2e.cs
//! (reserve starts a managed relay, destroy frees its port, a killed relay is noticed, the node
//! dying ends its relays, a tick log shipped whole). The Blaze side of the link is not ours.

#[path = "../../../node/src/auth.rs"]
#[allow(dead_code)]
mod auth;

use crate::harness::{sleep_ms, until, R, T};
use crate::http::Server;
use crate::lobby::{addr, Lobby};
use crate::client::Game;
use crate::relay::{free_port, Exe};
use auth::{Channel, FROM_BLAZE, FROM_NODE};
use serde_json::{json, Value};
use std::collections::HashMap;
use std::io::{BufRead, BufReader, Write};
use std::net::{Ipv4Addr, TcpListener, TcpStream, UdpSocket};
use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{self, Receiver};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const KEY: [u8; 32] = [0x5a; 32];

pub fn node_exe() -> PathBuf {
    let me = std::env::current_exe().unwrap();
    me.with_file_name(if cfg!(windows) { "rinkside-node.exe" } else { "rinkside-node" })
}

struct NodeProc {
    child: Child,
    events: Receiver<Value>,
}

impl Drop for NodeProc {
    fn drop(&mut self) {
        let _ = self.child.kill();
        let _ = self.child.wait();
    }
}

impl NodeProc {
    fn expect(&self, event: &str, ms: u64, pred: impl Fn(&Value) -> bool) -> Option<Value> {
        let deadline = Instant::now() + Duration::from_millis(ms);
        while let Some(left) = deadline.checked_duration_since(Instant::now()) {
            match self.events.recv_timeout(left) {
                Ok(v) if v["event"] == event && pred(&v) => return Some(v),
                Ok(_) => {}
                Err(_) => break,
            }
        }
        None
    }
}

struct Blaze {
    r: BufReader<TcpStream>,
    w: Arc<Mutex<TcpStream>>,
    tx: Arc<Mutex<Channel>>,
    rx: Channel,
}

impl Blaze {
    fn accept(listener: &TcpListener) -> Result<Blaze, String> {
        listener.set_nonblocking(false).unwrap();
        let (conn, _) = listener.accept().map_err(|e| e.to_string())?;
        conn.set_read_timeout(Some(Duration::from_secs(15))).unwrap();
        let mut r = BufReader::new(conn.try_clone().unwrap());
        let mut w = conn;
        let nonce = [9u8; 16];
        w.write_all(format!("{{\"t\":\"challenge\",\"v\":1,\"nonce\":\"{}\"}}\n", auth::hex(&nonce)).as_bytes()).map_err(|e| e.to_string())?;
        let mut line = vec![];
        r.read_until(b'\n', &mut line).map_err(|e| e.to_string())?;
        line.pop();
        let hello: Value = serde_json::from_slice(&line[65..]).map_err(|e| e.to_string())?;
        let node_nonce = auth::unhex(hello["nonce"].as_str().unwrap_or("")).ok_or("no nonce")?;
        let session = auth::session_key(&KEY, &nonce, &node_nonce);
        let mut rx = Channel::new(session, FROM_NODE);
        rx.open(&line)?;
        let b = Blaze { r, w: Arc::new(Mutex::new(w)), tx: Arc::new(Mutex::new(Channel::new(session, FROM_BLAZE))), rx };
        b.send(json!({"t": "welcome", "heartbeat_ms": 500, "keep": []}));
        // Blaze's heartbeats, so the node keeps the link.
        let (w, tx) = (b.w.clone(), b.tx.clone());
        thread::spawn(move || loop {
            sleep_ms(1000);
            let f = tx.lock().unwrap().seal(&json!({"t": "heartbeat"}).to_string());
            if w.lock().unwrap().write_all(f.as_bytes()).is_err() {
                return;
            }
        });
        Ok(b)
    }

    fn send(&self, v: Value) {
        let f = self.tx.lock().unwrap().seal(&v.to_string());
        let _ = self.w.lock().unwrap().write_all(f.as_bytes());
    }

    /// The next frame of type `t` within 15 s: the node's heartbeats keep the read timeout from
    /// ever firing, so a frame that never comes would otherwise hang the check.
    fn recv(&mut self, t: &str) -> Option<Value> {
        let deadline = Instant::now() + Duration::from_secs(15);
        loop {
            if Instant::now() > deadline {
                return None;
            }
            let mut line = vec![];
            if self.r.read_until(b'\n', &mut line).ok()? == 0 {
                return None;
            }
            line.pop();
            let v = self.rx.open(&line).ok()?;
            if v["t"] == t {
                return Some(v);
            }
        }
    }
}

fn udp_bound(port: u16) -> bool {
    UdpSocket::bind((Ipv4Addr::LOCALHOST, port)).is_err()
}

#[cfg(windows)]
fn process_alive(pid: u32) -> bool {
    let out = Command::new("tasklist").args(["/FI", &format!("PID eq {pid}"), "/NH"]).output();
    out.map(|o| String::from_utf8_lossy(&o.stdout).contains(&pid.to_string())).unwrap_or(false)
}

#[cfg(windows)]
fn kill_pid(pid: u32) {
    let _ = Command::new("taskkill").args(["/F", "/PID", &pid.to_string()]).output();
}

/// A zombie counts as gone: an orphaned relay is reparented to PID 1, which in a container
/// may never reap it.
#[cfg(unix)]
fn process_alive(pid: u32) -> bool {
    std::fs::read_to_string(format!("/proc/{pid}/stat"))
        .is_ok_and(|s| s.rsplit_once(')').is_some_and(|(_, rest)| !rest.trim_start().starts_with('Z')))
}

#[cfg(unix)]
fn kill_pid(pid: u32) {
    unsafe { libc::kill(pid as i32, libc::SIGKILL) };
}

pub fn node(t: &mut T, exe: &Exe) -> R {
    let node = node_exe();
    t.check(node.exists(), format!("rinkside-node is built beside the harness ({})", node.display()))?;
    let dir = crate::checks::ticklog::scratch(t, "node");
    let key_file = dir.join("node.key");
    std::fs::write(&key_file, auth::hex(&KEY)).unwrap();
    // The match server's tick-log store: appends at the offset, checks the MAC (ticklogs.py).
    let store: Arc<Mutex<HashMap<String, Vec<u8>>>> = Arc::default();
    let bad_macs = Arc::new(Mutex::new(0));
    let (st, bm) = (store.clone(), bad_macs.clone());
    let server = Server::start(Arc::new(move |req| {
        let Some(rest) = req.path.strip_prefix("/api/ticklog/") else { return (404, "{}".into()) };
        let (uuid, q) = rest.split_once("?offset=").unwrap_or((rest, "0"));
        let offset: u64 = q.parse().unwrap_or(0);
        if req.header("X-Node-Mac") != Some(&auth::ticklog_mac(&KEY, uuid, offset, &req.body)) || req.header("X-Node") != Some("harness-1") {
            *bm.lock().unwrap() += 1;
            return (403, "{}".into());
        }
        let mut s = st.lock().unwrap();
        let file = s.entry(uuid.to_string()).or_default();
        let size = file.len() as u64;
        if offset > size {
            return (409, format!(r#"{{"size":{size}}}"#));
        }
        let skip = (size - offset) as usize;
        if skip < req.body.len() {
            file.extend_from_slice(&req.body[skip..]);
        }
        (200, format!(r#"{{"size":{}}}"#, file.len()))
    }));
    let blaze_l = TcpListener::bind((Ipv4Addr::LOCALHOST, 0)).unwrap();
    let base = loop {
        let p = free_port();
        if p < 65000 && (p..p + 4).all(|q| !udp_bound(q)) {
            break p;
        }
    };
    let hosted = crate::relay::HOSTED.load(std::sync::atomic::Ordering::Relaxed);
    let exe_path = std::fs::canonicalize(&exe.path).unwrap_or(exe.path.clone());
    let cfg = json!({
        "public_host": "127.0.0.1",
        "port_range_start": base, "port_range_end": base + 4,
        "relay": {"hosts": hosted as usize, "command": exe_path, "work_dir": dir, "env": {"NHL_DEDICATED_BIND": "127.0.0.1"}},
        "link": {"connect": blaze_l.local_addr().unwrap().to_string(), "node_id": "harness-1", "key_file": key_file, "site": "local"},
        "ticklog": {"dir": dir.join("ticks"), "url": server.url()},
    });
    let cfg_path = dir.join("node.json");
    std::fs::write(&cfg_path, cfg.to_string()).unwrap();
    let mut child = Command::new(&node).arg("--config").arg(&cfg_path).stdout(Stdio::piped()).stderr(Stdio::null()).spawn().map_err(|e| e.to_string())?;
    let out = child.stdout.take().unwrap();
    let (tx, events) = mpsc::channel();
    let log = t.out.join("logs").join("node-events.log");
    let _ = std::fs::create_dir_all(log.parent().unwrap());
    thread::spawn(move || {
        let mut f = std::fs::File::create(log).ok();
        for line in BufReader::new(out).lines().map_while(Result::ok) {
            if let Some(f) = f.as_mut() {
                let _ = writeln!(f, "{line}");
            }
            if let Ok(v) = serde_json::from_str::<Value>(&line) {
                let _ = tx.send(v);
            }
        }
    });
    let mut np = NodeProc { child, events };
    let mut b = Blaze::accept(&blaze_l)?;
    t.check(np.expect("link_up", 10000, |_| true).is_some(), "the node links to the fake Blaze")?;

    // Reserve: a managed relay on a port of the range, reachable by players.
    let g1 = "00000000-0000-4000-8000-000000000001";
    b.send(json!({"t": "reserve", "id": 1, "game_id": 7, "uuid": g1, "topology": "dedicated", "protocol": "P", "max_players": 12}));
    let res = b.recv("result").ok_or("no result for reserve")?;
    let port = res["port"].as_u64().unwrap_or(0) as u16;
    t.check(res["status"] == "ok" && (base..base + 4).contains(&port), format!("reserve answers ok with a port of the range ({res})"))?;
    let ready = np.expect("instance_ready", 10000, |v| v["uuid"] == g1).ok_or("no instance_ready")?;
    let pid = ready["pid"].as_u64().unwrap_or(0) as u32;
    t.check(ready["port"] == port && udp_bound(port), "instance_ready names the port the relay bound")?;
    b.send(json!({"t": "join", "id": 2, "uuid": g1, "slot": 0, "ip": "127.0.0.2"}));
    t.check(b.recv("result").is_some_and(|r| r["status"] == "ok"), "join over the link reaches the relay")?;
    b.send(json!({"t": "join", "id": 3, "uuid": g1, "slot": 1, "ip": "127.0.0.3"}));
    b.recv("result");
    let server_addr = Lobby::server_of(port);
    let mut games = vec![Game::new(addr(2), server_addr, 1), Game::new(addr(3), server_addr, 2)];
    for g in &mut games {
        g.connect();
        let ok = until(3000, || { g.pump(); g.accepted });
        t.check(ok, "a reserved player's game is accepted")?;
    }
    for g in &mut games {
        g.ready();
    }
    t.check(until(3000, || games.iter_mut().all(|g| { g.pump(); g.started })), "the match starts")?;
    for n in 0..60u32 {
        for (i, g) in games.iter_mut().enumerate() {
            let (k, p) = crate::wire::synth_input(n, i as u8, 7, 0, false);
            g.input(k, &p);
            g.pump();
        }
        sleep_ms(33);
    }
    t.check(b.recv("play_started").is_some_and(|v| v["uuid"] == g1), "play_started reaches Blaze")?;
    // Shipping while it runs: the setup line is in the store before the match ends.
    t.check(until(8000, || store.lock().unwrap().get(g1).is_some_and(|f| f.starts_with(b"{\"t\":") && String::from_utf8_lossy(f).contains(r#""k":"setup""#))), "the tick log's setup line reaches the store while the match runs")?;
    b.send(json!({"t": "kick", "id": 4, "uuid": g1, "slot": 1}));
    t.check(until(3000, || { games[1].pump(); games[1].disconnected }), "a vote kick over the link reaches the relay")?;
    t.check(b.recv("player_leaving").is_some_and(|v| v["slot"] == 1), "and its player_leaving comes back")?;
    b.send(json!({"t": "destroy", "id": 5, "uuid": g1}));
    t.check(b.recv("result").is_some_and(|r| r["status"] == "ok"), "destroy answers ok")?;
    if hosted {
        t.check(until(5000, || !udp_bound(port)) && process_alive(pid), "the match ends after destroy, its host stays")?;
    } else {
        t.check(until(5000, || !process_alive(pid)), "the relay exits after destroy")?;
    }
    t.check(until(2000, || !udp_bound(port)), "its port is free")?;
    let shipped = np.expect("ticklog_shipped", 20000, |v| v["uuid"] == g1).ok_or("no ticklog_shipped")?;
    let file = store.lock().unwrap().get(g1).cloned().unwrap_or_default();
    let text = String::from_utf8_lossy(&file).to_string();
    t.check(text.lines().last().is_some_and(|l| l.contains(r#""k":"end""#)), "the end line was shipped too")?;
    t.check(shipped["bytes"] == file.len() as u64 && shipped["dropped"] == 0, format!("every byte shipped and stored ({shipped})"))?;
    t.check(*bad_macs.lock().unwrap() == 0, "every chunk's MAC verifies")?;
    t.check(text.lines().all(|l| serde_json::from_str::<Value>(l).is_ok()), "whole lines only")?;

    // A relay killed by hand: Blaze hears instance_ended abnormal.
    let g2 = "00000000-0000-4000-8000-000000000002";
    b.send(json!({"t": "reserve", "id": 6, "game_id": 8, "uuid": g2, "topology": "dedicated", "protocol": "P", "max_players": 12}));
    b.recv("result");
    let ready = np.expect("instance_ready", 10000, |v| v["uuid"] == g2).ok_or("no instance_ready")?;
    kill_pid(ready["pid"].as_u64().unwrap() as u32);
    t.check(b.recv("instance_ended").is_some_and(|v| v["uuid"] == g2 && v["abnormal"] == true), "a killed relay: instance_ended abnormal")?;
    b.send(json!({"t": "destroy", "id": 7, "uuid": g2}));
    b.recv("result");

    // The node dies: its relays see stdin EOF and exit.
    let g3 = "00000000-0000-4000-8000-000000000003";
    b.send(json!({"t": "reserve", "id": 8, "game_id": 9, "uuid": g3, "topology": "dedicated", "protocol": "P", "max_players": 12}));
    b.recv("result");
    let ready = np.expect("instance_ready", 10000, |v| v["uuid"] == g3).ok_or("no instance_ready")?;
    let orphan = ready["pid"].as_u64().unwrap() as u32;
    let _ = np.child.kill();
    let gone = until(5000, || !process_alive(orphan));
    if !gone {
        kill_pid(orphan);
    }
    t.check(gone, "when the node dies its relay exits (stdin EOF)")?;
    Ok(())
}
