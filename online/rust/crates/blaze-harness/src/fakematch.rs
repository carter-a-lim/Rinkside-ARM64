//! A stand-in match server on loopback (as tools/tests/test_slot_matchserver.py): records every call
//! Blaze makes (path, the headers Blaze sets, JSON body) and answers presence with an
//! `outdated` list and sign-in checks from a table.

use std::collections::HashMap;
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{SocketAddr, TcpListener, TcpStream};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

use serde_json::{json, Value as Json};

#[derive(Clone, Debug)]
pub struct Call {
    pub path: String,
    pub headers: HashMap<String, String>,
    pub body: Json,
}

#[derive(Default)]
pub struct State {
    pub calls: Vec<Call>,
    pub outdated: Vec<String>,
    /// The presence answer's admin chat mutes and bans (the match server's Moderation).
    pub chat_muted: Vec<String>,
    pub banned: Vec<String>,
    /// xuid -> verified account name (`/api/server/verify`).
    pub verified: HashMap<String, String>,
    /// The accounts `/api/players` lists (the Elo board).
    pub players: Vec<Json>,
    /// A real match server (http://ip:port) that answers the players' lists and boards instead.
    pub forward: Option<String>,
}

pub struct FakeMatch {
    pub addr: SocketAddr,
    pub state: Arc<Mutex<State>>,
}

impl FakeMatch {
    pub fn start() -> std::io::Result<FakeMatch> {
        let listener = TcpListener::bind("127.0.0.1:0")?;
        let addr = listener.local_addr()?;
        let state = Arc::new(Mutex::new(State::default()));
        let st = state.clone();
        // Detached: the listener lives as long as the harness process.
        std::thread::spawn(move || {
            for conn in listener.incoming().flatten() {
                let st = st.clone();
                std::thread::spawn(move || {
                    let _ = serve(conn, &st);
                });
            }
        });
        Ok(FakeMatch { addr, state })
    }

    pub fn calls(&self, path_prefix: &str) -> Vec<Call> {
        self.state.lock().unwrap().calls.iter().filter(|c| c.path.starts_with(path_prefix)).cloned().collect()
    }

    /// Waits for a call to `path_prefix` that `pred` accepts.
    pub fn wait(&self, path_prefix: &str, timeout: Duration, pred: impl Fn(&Call) -> bool) -> Option<Call> {
        let deadline = Instant::now() + timeout;
        loop {
            if let Some(c) = self.calls(path_prefix).into_iter().find(|c| pred(c)) {
                return Some(c);
            }
            if Instant::now() >= deadline {
                return None;
            }
            std::thread::sleep(Duration::from_millis(100));
        }
    }
}

fn serve(conn: TcpStream, state: &Mutex<State>) -> std::io::Result<()> {
    conn.set_read_timeout(Some(Duration::from_secs(10)))?;
    let mut r = BufReader::new(conn.try_clone()?);
    let mut w = conn;
    loop {
        let mut line = String::new();
        if r.read_line(&mut line)? == 0 {
            return Ok(());
        }
        let mut parts = line.split_whitespace();
        let path = parts.nth(1).unwrap_or("").to_string();
        let mut headers = HashMap::new();
        loop {
            let mut h = String::new();
            if r.read_line(&mut h)? == 0 || h.trim().is_empty() {
                break;
            }
            if let Some((k, v)) = h.split_once(':') {
                headers.insert(k.trim().to_ascii_lowercase(), v.trim().to_string());
            }
        }
        let mut body = Vec::new();
        if headers.get("transfer-encoding").is_some_and(|v| v.eq_ignore_ascii_case("chunked")) {
            loop {
                let mut size = String::new();
                r.read_line(&mut size)?;
                let n = usize::from_str_radix(size.trim(), 16).unwrap_or(0).min(16 << 20);
                let mut chunk = vec![0; n + 2];
                r.read_exact(&mut chunk)?;
                if n == 0 {
                    break;
                }
                body.extend_from_slice(&chunk[..n]);
            }
        } else {
            let len: usize = headers.get("content-length").and_then(|v| v.parse().ok()).unwrap_or(0).min(16 << 20);
            body.resize(len, 0);
            r.read_exact(&mut body)?;
        }
        // Telemetry is NDJSON: a body that is not one JSON value is kept as text.
        let body: Json = serde_json::from_slice(&body).unwrap_or_else(|_| Json::String(String::from_utf8_lossy(&body).into_owned()));
        let (status, reply) = {
            let mut st = state.lock().unwrap();
            let reply = if path.starts_with("/api/server/presence") {
                (200, json!({"players": 0, "outdated": st.outdated, "chat_muted": st.chat_muted, "banned": st.banned}))
            } else if path.starts_with("/api/server/verify") {
                let xuid = path.split("xuid=").nth(1).and_then(|s| s.split('&').next()).unwrap_or("").to_string();
                match st.verified.get(&xuid) {
                    Some(name) => (200, json!({"verified": true, "username": name})),
                    None => (200, json!({"verified": false})),
                }
            } else if path.starts_with("/api/server/name") {
                (404, json!({}))
            } else if let Some(site) = st.forward.as_ref().filter(|_| path.starts_with("/api/players") || path.starts_with("/api/leaderboard")) {
                match ureq::get(&format!("{site}{path}")).timeout(Duration::from_secs(10)).call().map(|r| (r.status(), r.into_json())) {
                    Ok((s, Ok(j))) => (s, j),
                    other => (502, json!({"error": format!("{other:?}")})),
                }
            } else if path == "/api/players" || path.starts_with("/api/players?") {
                (200, json!({"players": st.players}))
            } else if path.starts_with("/api/players") {
                (200, json!([]))
            } else {
                (200, json!({"ok": true}))
            };
            st.calls.push(Call { path, headers, body });
            reply
        };
        let data = reply.to_string();
        write!(w, "HTTP/1.1 {status} X\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n{data}", data.len())?;
        w.flush()?;
    }
}
