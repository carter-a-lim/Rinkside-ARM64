//! spectate.py: players watch inside their own game; the website shows who is watching each
//! game and a live 2D rink.
//!
//! - `Observers` polls the Blaze server's list of watchable games, one list per Blaze slot
//!   (Python's `Observers` and `SlotObservers`):
//!   `GET <blaze api>/spectatable` (X-Observer-Key) -> {"<gameId>": {"delay", "mode", "watchers"}}.
//! - `RemoteSpectate` carries a website Watch press to the account's running game (contract C10).
//! - `RinkFeed` keeps what the operator's rink copies post (POST /api/rink/<gameId>, a batch a
//!   second) and hands it to browsers as server-sent events, each batch held back by the game's
//!   delay.

use crate::presence::Presence;
use crate::py::{self, now};
use bytes::Bytes;
use indexmap::IndexMap;
use serde_json::{json, Map, Value};
use std::collections::{HashMap, VecDeque};
use std::future::Future;
use std::io::Read;
use std::pin::Pin;
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};
use tokio::sync::Notify;

const WATCHERS_POLL: u64 = 5; // seconds between spectatable list polls
const WATCHERS_TTL: f64 = 20.0; // a list this old is dropped (Blaze went quiet)
const MAX_LIST: u64 = 16 << 20; // the most of a spectatable answer read
pub const SPECTATE_TTL: f64 = 180.0; // a game started for it is signed in by then
const CLIENT_TTL: f64 = 15.0;
pub const SPECTATE_HOLD: u64 = 25;
const SPECTATE_MAX_HELD: usize = 400;
pub const SPECTATE_RESULTS: &[&str] = &["joined", "busy", "not_online", "failed"];
pub const RINK_MAX_BODY: usize = 64 * 1024; // a second of samples is ~4 KB
const RINK_KEEP: usize = 90; // batches kept per game: a minute and a half
const RINK_IDLE: f64 = 90.0; // a game with no batch for this long is forgotten
const RINK_MAX_GAMES: usize = 64;
const RINK_MAX_STREAMS: usize = 200; // browsers watching rinks at once
const RINK_STREAMS_EACH: usize = 8; // ... from one address (a household or venue)
const RINK_HEARTBEAT: Duration = Duration::from_secs(15); // under proxies' and CDNs' idle timeouts
const RINK_STREAM_MAX: Duration = Duration::from_secs(4 * 3600); // then the browser reconnects
const RINK_BOUND: f64 = 1000.0; // coordinates further out than this are not positions

/// GAME_ID_RE `^\d{1,20}$`
fn game_id_ok(id: &str) -> bool {
    (1..=20).contains(&id.len()) && id.bytes().all(|c| c.is_ascii_digit())
}

/// What Blaze's spectatable list says of one game.
#[derive(Clone)]
pub struct Watchable {
    pub delay: i64,
    pub mode: String,
    pub watchers: Vec<String>,
}

/// One Blaze slot's list, polled.
struct Slot {
    name: String,
    base: String,
    key: String,
    /// (game id -> its entry, when the list came)
    list: Mutex<(HashMap<String, Watchable>, f64)>,
}

impl Slot {
    fn enabled(&self) -> bool {
        !self.base.is_empty() && !self.key.is_empty()
    }

    fn call(&self, agent: &ureq::Agent) -> (u16, Value) {
        let url = format!("{}/spectatable", self.base);
        match agent.get(&url).set("X-Observer-Key", &self.key).call() {
            Ok(r) => {
                let status = r.status();
                let mut raw = Vec::new();
                let read = r.into_reader().take(MAX_LIST).read_to_end(&mut raw);
                let parsed = read.map_err(|e| e.to_string()).and_then(|_| {
                    if raw.is_empty() { Ok(Value::Null) } else { serde_json::from_slice(&raw).map_err(|e| e.to_string()) }
                });
                match parsed {
                    Ok(v) => (status, v),
                    Err(e) => {
                        crate::warn!("observers: GET {url}: {e}");
                        (0, Value::Null)
                    }
                }
            }
            Err(ureq::Error::Status(code, _)) => (code, Value::Null),
            Err(e) => {
                crate::warn!("observers: GET {url}: {e}");
                (0, Value::Null)
            }
        }
    }

    /// A failed poll keeps the last list (until WATCHERS_TTL).
    fn poll(&self, agent: &ureq::Agent) {
        let (status, out) = self.call(agent);
        let Value::Object(out) = out else { return };
        if status != 200 {
            return;
        }
        let mut games = HashMap::new();
        for (game, info) in out {
            let Value::Object(info) = info else { continue };
            if !game_id_ok(&game) {
                continue;
            }
            let delay = info.get("delay").and_then(py::as_int).filter(|d| (0..=600).contains(d)).unwrap_or(0);
            let mode = info.get("mode").filter(|m| py::truthy(m)).map(py::str_of).unwrap_or_default();
            let watchers = match info.get("watchers") {
                Some(Value::Array(names)) => {
                    names.iter().filter_map(Value::as_str).map(|n| py::cut(n, 40).to_string()).take(200).collect()
                }
                _ => Vec::new(),
            };
            games.insert(game, Watchable { delay, mode: py::cut(&mode, 24).to_string(), watchers });
        }
        *self.list.lock().unwrap() = (games, now());
    }

    fn watchable(&self, game_id: &str) -> Option<Watchable> {
        let l = self.list.lock().unwrap();
        if now() - l.1 > WATCHERS_TTL {
            return None;
        }
        l.0.get(game_id).cloned()
    }
}

/// `blaze_apis`: --blaze-api is one URL (slot ""), or "a=<url>,b=<url>" for Blaze slots.
pub fn blaze_apis(value: &str) -> IndexMap<String, String> {
    let mut out = IndexMap::new();
    for part in value.split(',') {
        let p = py::strip(part);
        match p.split_once('=') {
            Some((slot, url)) if (1..=16).contains(&slot.chars().count()) && slot.chars().all(|c| c.is_alphanumeric() || c == '_') => {
                out.insert(slot.to_string(), py::strip(url).to_string());
            }
            _ if !p.is_empty() => {
                out.insert(String::new(), p.to_string());
            }
            _ => {}
        }
    }
    out
}

const OTP_TTL: f64 = 60.0; // a player's Team Play line is asked of Blaze at most once a minute
const OTP_FRESH_TTL: f64 = 3.0;
const OTP_MAX_CACHED: usize = 4096;

/// spectate.py `OtpLines`: a player's Team Play line for the in-game lobby player card
/// (online/client/profile/otp_card.cpp): `GET <blaze api>/players/<name>/otp` (X-Observer-Key) ->
/// {"games", "wins", "losses", "otl", "points", "goals", "assists", "level", "level_xp", "level_next", "xp"}. Every slot shares the database, so the first one
/// that answers with a line does; a 404 from every slot that answered means no such player (a slot
/// still on an older build has no such route). Answers are kept OTP_TTL seconds.
pub struct OtpLines {
    urls: Vec<String>,
    key: String,
    cache: Mutex<HashMap<String, (f64, Option<Value>)>>,
}

impl OtpLines {
    pub fn new(blaze_api: Option<&str>, key: Option<&str>) -> Self {
        let urls = blaze_apis(blaze_api.unwrap_or("")).values().filter(|u| !u.is_empty())
            .map(|u| u.trim_end_matches('/').to_string()).collect();
        OtpLines { urls, key: key.unwrap_or("").to_string(), cache: Mutex::default() }
    }

    pub fn enabled(&self) -> bool {
        !self.urls.is_empty() && !self.key.is_empty()
    }

    /// After a rename: each Blaze closes the session signed in as `old_name`, so the game signs in
    /// again under the new name (Blaze takes the verified account name). A player in a game or a
    /// search keeps the session; the new name comes with their next sign-in. In the background.
    pub fn sign_out(&self, old_name: &str) {
        if !self.enabled() || !(1..=40).contains(&old_name.chars().count()) {
            return;
        }
        let (urls, key, name) = (self.urls.clone(), self.key.clone(), old_name.to_string());
        std::thread::spawn(move || {
            let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(3)).build();
            let path = format!("/players/{}/sign-out", crate::discordbot::quote(&name));
            for base in &urls {
                match agent.post(&format!("{base}{path}")).set("X-Observer-Key", &key).call() {
                    Ok(_) => crate::info!("{name}: signed out of Blaze for the rename"),
                    Err(ureq::Error::Status(409, _)) => crate::info!("{name}: in a game, the new name comes with the next sign-in"),
                    Err(ureq::Error::Status(404, _)) => {}
                    Err(e) => crate::warn!("{name}: Blaze sign-out after the rename: {e}"),
                }
            }
        });
    }

    /// The line, None for a player Blaze never saw; Err 503 when no Blaze answers. Blocking.
    /// `fresh`: an answer at most OTP_FRESH_TTL old (`?fresh=1`: the post-match level card waits for
    /// the game it just played).
    pub fn line(&self, name: &str, fresh: bool) -> Result<Option<Value>, (u16, &'static str)> {
        if !self.enabled() {
            return Err((503, "no Blaze API configured"));
        }
        if !(1..=40).contains(&name.chars().count()) {
            return Ok(None);
        }
        let key = name.to_lowercase();
        let t = now();
        if let Some((at, hit)) = self.cache.lock().unwrap().get(&key) {
            if t - at < if fresh { OTP_FRESH_TTL } else { OTP_TTL } {
                return Ok(hit.clone());
            }
        }
        let url_path = format!("/players/{}/otp", crate::discordbot::quote(name));
        let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(3)).build();
        let mut missing = false;
        for base in &self.urls {
            let url = format!("{base}{url_path}");
            let out = match agent.get(&url).set("X-Observer-Key", &self.key).call() {
                Ok(r) => {
                    let mut raw = Vec::new();
                    let read = r.into_reader().take(64 * 1024).read_to_end(&mut raw).map_err(|e| e.to_string());
                    match read.and_then(|_| serde_json::from_slice::<Value>(&raw).map_err(|e| e.to_string())) {
                        Ok(v) => v,
                        Err(e) => {
                            crate::warn!("otp line: GET {url}: {e}");
                            continue;
                        }
                    }
                }
                Err(ureq::Error::Status(404, _)) => {
                    missing = true;
                    continue;
                }
                Err(ureq::Error::Status(..)) => continue,
                Err(e) => {
                    crate::warn!("otp line: GET {url}: {e}");
                    continue;
                }
            };
            let line = match &out {
                Value::Object(o) => {
                    let mut line = Map::new();
                    for k in ["games", "wins", "losses", "otl", "points"] {
                        match o.get(k) {
                            None | Some(Value::Null) => {
                                line.insert(k.into(), json!(0));
                            }
                            Some(v) => {
                                if let Some(i) = v.as_i64() {
                                    line.insert(k.into(), json!(i));
                                }
                            }
                        }
                    }
                    if line.len() != 5 {
                        continue;
                    }
                    // Goals and assists apart (the EASHL scorer banner) and the player level (the card's
                    // LVL, the scorer card's level badge): only from a Blaze that sends them.
                    for k in ["goals", "assists", "level", "level_xp", "level_next", "xp", "last_game", "last_xp_game", "last_xp_win", "last_xp_grade", "last_xp_stats"] {
                        if let Some(i) = o.get(k).and_then(Value::as_i64) {
                            line.insert(k.into(), json!(i));
                        }
                    }
                    Some(Value::Object(line))
                }
                _ => None,
            };
            let mut c = self.cache.lock().unwrap();
            if c.len() >= OTP_MAX_CACHED {
                c.clear();
            }
            c.insert(key, (t, line.clone()));
            return Ok(line);
        }
        if missing {
            let mut c = self.cache.lock().unwrap();
            if c.len() >= OTP_MAX_CACHED {
                c.clear();
            }
            c.insert(key, (t, None));
            return Ok(None);
        }
        Err((503, "Blaze unavailable"))
    }
}

/// The games the in-game lobby lists as watchable, with their delay, mode and spectators.
/// One URL: Python's `Observers`, polled while any game is going on. Slots: `SlotObservers`,
/// each slot polled while that slot's presence lists a game, a game answered for by the first
/// slot listing it, and nothing offered on a draining slot.
pub struct Observers {
    slots: Vec<Arc<Slot>>,
    multi: bool,
    presence: Arc<Presence>,
}

impl Observers {
    pub fn new(blaze_api: Option<&str>, key: Option<&str>, presence: Arc<Presence>) -> Self {
        let key = key.unwrap_or("").to_string();
        let slot = |name: &str, url: &str| {
            Arc::new(Slot { name: name.into(), base: url.trim_end_matches('/').into(), key: key.clone(), list: Default::default() })
        };
        let apis = blaze_apis(blaze_api.unwrap_or(""));
        if apis.keys().all(|s| s.is_empty()) {
            // Python hands the flag to Observers as given.
            Observers { slots: vec![slot("", blaze_api.unwrap_or(""))], multi: false, presence }
        } else {
            Observers { slots: apis.iter().map(|(s, u)| slot(s, u)).collect(), multi: true, presence }
        }
    }

    pub fn enabled(&self) -> bool {
        self.slots.iter().any(|s| s.enabled())
    }

    /// A poll thread per enabled slot, as Python's: no HTTP call to Blaze while no game is going
    /// on (the old list expires by WATCHERS_TTL).
    pub fn start(&self) {
        for s in self.slots.iter().filter(|s| s.enabled()).cloned() {
            let presence = self.presence.clone();
            let multi = self.multi;
            let run = move || {
                let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(5)).build();
                loop {
                    if presence.any_games(multi.then_some(s.name.as_str())) {
                        s.poll(&agent);
                    }
                    std::thread::sleep(Duration::from_secs(WATCHERS_POLL));
                }
            };
            std::thread::Builder::new().name("observers".into()).spawn(run).ok();
        }
    }

    fn slot_of(&self, game_id: &str) -> Option<(&Slot, Watchable)> {
        self.slots.iter().find_map(|s| s.watchable(game_id).map(|w| (&**s, w)))
    }

    /// {"delay", "mode", "watchers"} for a game the in-game lobby lists, else None.
    pub fn watchable(&self, game_id: &str) -> Option<Watchable> {
        self.slot_of(game_id).map(|(_, w)| w)
    }

    /// The website offers Watch on it. A watcher's game joins through the Blaze slot it signed in
    /// to, which new sign-ins make the active one: a game on a draining slot is offered to nobody.
    pub fn can_watch(&self, game_id: &str) -> bool {
        self.slot_of(game_id).is_some_and(|(s, _)| !self.multi || !self.presence.slot_draining(&s.name))
    }

    pub fn watchers(&self, game_id: &str) -> Vec<String> {
        self.watchable(game_id).map(|w| w.watchers).unwrap_or_default()
    }

    /// Blaze's leave for `player` to take a position in a private or friends' game
    /// (POST <api>/join-grant): its status and body. The game's slot first, then every slot (a game
    /// in its lobby is on no spectatable list); 0 when no Blaze answered.
    pub fn grant(&self, game_id: &str, player: &str, password: &str, friend: bool) -> (u16, Value) {
        let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(5)).build();
        let body = json!({"player": player, "game": game_id, "password": password, "friend": friend}).to_string();
        let first = self.slot_of(game_id).map(|(s, _)| s.name.clone());
        let mut slots: Vec<&Arc<Slot>> = self.slots.iter().filter(|s| s.enabled()).collect();
        slots.sort_by_key(|s| Some(&s.name) != first.as_ref());
        let mut answer = (0, Value::Null);
        for s in slots {
            let url = format!("{}/join-grant", s.base);
            let r = agent.post(&url).set("X-Observer-Key", &s.key).set("Content-Type", "application/json").send_string(&body);
            answer = match r {
                Ok(r) => (r.status(), r.into_json().unwrap_or(Value::Null)),
                Err(ureq::Error::Status(code, r)) => (code, r.into_json().unwrap_or(Value::Null)),
                Err(e) => {
                    crate::warn!("join: POST {url}: {e}");
                    (0, Value::Null)
                }
            };
            // 404: not this slot's game or player; the next slot may have it.
            if answer.0 != 404 && answer.0 != 0 {
                break;
            }
        }
        answer
    }

    /// The game's spectator delay, which the rink keeps too (0 when unknown).
    pub fn delay(&self, game_id: &str) -> i64 {
        self.watchable(game_id).map(|w| w.delay).unwrap_or(0)
    }
}

// --- the rink --------------------------------------------------------------------------------

/// `_num`: a coordinate, rounded to 2 places, or None.
fn coord(v: &Value) -> Option<f64> {
    let x = match v {
        Value::Number(n) => n.as_f64()?,
        _ => return None,
    };
    (x.is_finite() && x.abs() <= RINK_BOUND).then(|| crate::telemetry::round_n(x, 2))
}

fn int_in(v: Option<&Value>, lo: i64, hi: i64) -> Option<i64> {
    v.and_then(py::as_int).filter(|i| (lo..=hi).contains(i))
}

/// `clean_batch`: a rink batch rebuilt from checked fields only (online/client/spectating/rink_feed.cpp's
/// format), or None. Integers past 64 bits read as floats here, so a `t` that large is refused.
fn clean_batch(b: &Value) -> Option<Value> {
    let b = b.as_object()?;
    let samples = b.get("samples")?.as_array().filter(|s| (1..=60).contains(&s.len()))?;
    let t = b.get("t").filter(|t| py::as_int(t).is_some_and(|t| t >= 0) || t.as_u64().is_some())?.clone();
    let hz = int_in(b.get("hz"), 1, 60)?;
    let mut out = Vec::with_capacity(samples.len());
    for s in samples {
        let s = s.as_object()?;
        let puck = s.get("puck")?.as_array().filter(|p| p.len() == 3)?;
        let puck: Option<Vec<f64>> = puck.iter().map(coord).collect();
        let mut players = Vec::new();
        // `s.get("players") or []`: Python raises TypeError (a 500) on a truthy non-list; refused here.
        let list = match s.get("players") {
            Some(Value::Array(a)) => a.as_slice(),
            Some(v) if py::truthy(v) => return None,
            _ => &[],
        };
        for p in list {
            let p = p.as_array().filter(|p| p.len() == 4)?;
            // `p[0] in (0, 1)` compares by value: True and 1.0 pass, and are echoed as sent.
            let side = matches!(&p[0], Value::Bool(_)) || p[0].as_f64().is_some_and(|f| f == 0.0 || f == 1.0);
            if !side || int_in(Some(&p[1]), 0, 99).is_none() {
                return None;
            }
            if let (Some(x), Some(y)) = (coord(&p[2]), coord(&p[3])) {
                players.push(json!([p[0], p[1], x, y]));
            }
        }
        if players.len() > 40 {
            return None;
        }
        let score = s.get("score").and_then(Value::as_array).filter(|a| a.len() == 2 && a.iter().all(|v| int_in(Some(v), 0, 99).is_some()));
        let clock = s.get("clock").and_then(coord).filter(|c| *c >= 0.0);
        let mut m = Map::new();
        m.insert("puck".into(), json!(puck));
        m.insert("players".into(), Value::Array(players));
        m.insert("score".into(), json!(score));
        m.insert("period".into(), json!(int_in(s.get("period"), 0, 20)));
        m.insert("clock".into(), json!(clock));
        out.push(Value::Object(m));
    }
    Some(json!({"t": t, "hz": hz, "samples": out}))
}

struct RinkGame {
    /// (received, seq, the whole server-sent event)
    batches: VecDeque<(f64, u64, Bytes)>,
    last: f64,
    /// its viewers' wake-up
    wake: Arc<Notify>,
}

#[derive(Default)]
struct Feed {
    games: HashMap<String, RinkGame>,
    seq: u64,
    streams: usize,
    /// viewer address -> its open streams
    by_who: HashMap<String, usize>,
}

impl Feed {
    fn live(&self, game_id: &str, now: f64) -> bool {
        self.games.get(game_id).is_some_and(|g| now - g.last <= RINK_IDLE)
    }

    /// (the due batches newer than seq `after` as one write, the newest one's seq, when the next
    /// one falls due)
    fn due(&self, game_id: &str, after: u64, delay: f64, now: f64) -> (Vec<u8>, u64, Option<f64>) {
        let (mut out, mut last, mut next_at) = (Vec::new(), after, None);
        for (at, seq, event) in self.games.get(game_id).map(|g| g.batches.iter()).into_iter().flatten() {
            if *seq <= after {
                continue;
            }
            if *at <= now - delay {
                out.extend_from_slice(event);
                last = *seq;
            } else if next_at.is_none() {
                next_at = Some(at + delay);
            }
        }
        (out, last, next_at)
    }
}

/// The live rink: batches observer copies post, kept a little while, served delayed. Each batch
/// is encoded once, as its whole server-sent event, and every viewer is written those bytes. A
/// viewer's connection task sleeps on its game's Notify between batches and heartbeats.
pub struct RinkFeed {
    key: String,
    feed: Arc<Mutex<Feed>>,
}

impl RinkFeed {
    pub fn new(key: Option<&str>) -> Self {
        RinkFeed { key: key.unwrap_or("").to_string(), feed: Default::default() }
    }

    pub fn enabled(&self) -> bool {
        !self.key.is_empty()
    }

    pub fn check_key(&self, given: &str) -> bool {
        let (a, b) = (given.as_bytes(), self.key.as_bytes());
        self.enabled() && a.len() == b.len() && a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
    }

    /// Keeps a batch; how many samples it held, else (status, message).
    pub fn ingest(&self, game_id: &str, raw: &[u8]) -> Result<usize, (u16, &'static str)> {
        if !game_id_ok(game_id) {
            return Err((404, "not found"));
        }
        // serde_json refuses NaN/Infinity, which Python would read (and then drop as unknowns).
        let batch = crate::pyjson::loads(raw).ok().and_then(|v| clean_batch(&v)).ok_or((400, "that isn't a rink batch"))?;
        let samples = batch["samples"].as_array().map_or(0, Vec::len);
        let data = crate::telemetry::compact(&batch);
        let now = now();
        let mut f = self.feed.lock().unwrap();
        f.games.retain(|_, g| {
            let keep = now - g.last <= RINK_IDLE;
            if !keep {
                g.wake.notify_waiters(); // its viewers see it gone and end
            }
            keep
        });
        if !f.games.contains_key(game_id) && f.games.len() >= RINK_MAX_GAMES {
            return Err((503, "too many rinks"));
        }
        f.seq += 1;
        let seq = f.seq;
        let mut event = Vec::with_capacity(data.len() + 32);
        event.extend_from_slice(format!("id: {seq}\ndata: ").as_bytes());
        event.extend_from_slice(&data);
        event.extend_from_slice(b"\n\n");
        let g = f.games.entry(game_id.to_string()).or_insert_with(|| RinkGame {
            batches: VecDeque::with_capacity(RINK_KEEP),
            last: now,
            wake: Default::default(),
        });
        if g.batches.len() == RINK_KEEP {
            g.batches.pop_front();
        }
        g.batches.push_back((now, seq, event.into()));
        g.last = now;
        g.wake.notify_waiters();
        Ok(samples)
    }

    pub fn live(&self, game_id: &str) -> bool {
        self.feed.lock().unwrap().live(game_id, now())
    }

    /// A stream of the game's batches for `who` (the viewer's address), or None past
    /// RINK_MAX_STREAMS in all or RINK_STREAMS_EACH from that address. It starts at the newest due
    /// batch: a viewer joins live, not a minute of backlog.
    pub fn open_stream(&self, who: &str, game_id: &str, delay: i64) -> Option<RinkStream> {
        let mut f = self.feed.lock().unwrap();
        if f.streams >= RINK_MAX_STREAMS || (!who.is_empty() && f.by_who.get(who).copied().unwrap_or(0) >= RINK_STREAMS_EACH) {
            return None;
        }
        f.streams += 1;
        if !who.is_empty() {
            *f.by_who.entry(who.to_string()).or_insert(0) += 1;
        }
        let (_, newest, _) = f.due(game_id, 0, delay as f64, now());
        let started = Instant::now();
        Some(RinkStream {
            feed: self.feed.clone(),
            who: who.to_string(),
            game: game_id.to_string(),
            delay: delay as f64,
            last: newest.saturating_sub(1),
            started,
            beat: started,
            state: 0,
        })
    }
}

/// One viewer's server-sent events (`RinkFeed.stream`): "retry", then batches as they fall due,
/// a comment after RINK_HEARTBEAT without one, and "end" once the game goes quiet.
pub struct RinkStream {
    feed: Arc<Mutex<Feed>>,
    who: String,
    game: String,
    delay: f64,
    last: u64,
    started: Instant,
    beat: Instant,
    /// 0 before "retry", 1 streaming, 2 ended
    state: u8,
}

impl Drop for RinkStream {
    fn drop(&mut self) {
        let mut f = self.feed.lock().unwrap();
        f.streams -= 1;
        if !self.who.is_empty() {
            let left = f.by_who.get(&self.who).copied().unwrap_or(1) - 1;
            if left > 0 {
                f.by_who.insert(self.who.clone(), left);
            } else {
                f.by_who.remove(&self.who);
            }
        }
    }
}

impl RinkStream {
    async fn step(&mut self) -> Option<Bytes> {
        match self.state {
            0 => {
                self.state = 1;
                return Some(Bytes::from_static(b"retry: 5000\n\n"));
            }
            2 => return None,
            _ => {}
        }
        while self.started.elapsed() < RINK_STREAM_MAX {
            let wake = self.feed.lock().unwrap().games.get(&self.game).map(|g| g.wake.clone());
            let notified = wake.as_ref().map(|w| w.notified());
            tokio::pin!(notified);
            if let Some(n) = notified.as_mut().as_pin_mut() {
                n.enable(); // before looking: a batch posted in between is not missed
            }
            let (out, last, next_at, live, now) = {
                let f = self.feed.lock().unwrap();
                let now = now();
                let (out, last, next_at) = f.due(&self.game, self.last, self.delay, now);
                (out, last, next_at, f.live(&self.game, now), now)
            };
            if !out.is_empty() {
                self.last = last;
                self.beat = Instant::now();
                return Some(out.into());
            }
            if !live && next_at.is_none() {
                self.state = 2;
                return Some(Bytes::from_static(b"event: end\ndata: {}\n\n"));
            }
            if self.beat.elapsed() >= RINK_HEARTBEAT {
                self.beat = Instant::now();
                return Some(Bytes::from_static(b": keepalive\n\n"));
            }
            // Asleep until a batch comes, one falls due, or the heartbeat is due.
            let mut left = RINK_HEARTBEAT.saturating_sub(self.beat.elapsed());
            if let Some(at) = next_at {
                left = left.min(Duration::from_secs_f64((at - now).max(0.0)));
            }
            match notified.as_pin_mut() {
                Some(n) => {
                    let _ = tokio::time::timeout(left, n).await;
                }
                None => tokio::time::sleep(left).await,
            }
        }
        None
    }
}

impl crate::http::Chunks for RinkStream {
    fn next(&mut self) -> Pin<Box<dyn Future<Output = Option<Bytes>> + Send + '_>> {
        Box::pin(self.step())
    }
}

struct Request {
    id: String,
    game_id: String,
    mode: String,
    /// A position to ask for once the game watches the match ("H:LW"; "" none): a mid-match join.
    seat: String,
    created: f64,
    taken: bool,
}

#[derive(Default)]
struct State {
    pending: HashMap<i64, Request>,
    results: HashMap<i64, (String, String)>,
    seen: HashMap<i64, f64>,
    held: HashMap<i64, usize>,
    wake: HashMap<i64, Arc<Notify>>,
    held_total: usize,
}

impl State {
    fn client_open(&self, uid: i64, now: f64) -> bool {
        // A held long-poll is an open game, however long ago it started.
        self.held.get(&uid).copied().unwrap_or(0) > 0 || now - self.seen.get(&uid).copied().unwrap_or(0.0) <= CLIENT_TTL
    }

    fn take(&mut self, uid: i64, now: f64) -> Option<Value> {
        let acked = self.results.get(&uid).is_some_and(|(rid, _)| self.pending.get(&uid).is_some_and(|p| &p.id == rid));
        let p = self.pending.get_mut(&uid)?;
        // A game polls again only after it acked what it took: a taken request with no ack went to
        // a game that is gone (a held poll of a game just closed or crashed took it, run r36
        // 2026-12-20), so the account's next game gets it.
        if (p.taken && acked) || now - p.created > SPECTATE_TTL {
            return None;
        }
        p.taken = true;
        Some(json!({"id": p.id, "gameId": p.game_id, "mode": p.mode, "seat": p.seat}))
    }
}

/// Website Watch -> the account's running game. One request per account; the game takes it
/// once (a long-poll), then acks the outcome. In memory.
#[derive(Default)]
pub struct RemoteSpectate(Arc<Mutex<State>>);

/// Undoes a held poll's counts however its future ends.
struct Held(Arc<Mutex<State>>, i64);

impl Drop for Held {
    fn drop(&mut self) {
        let mut st = self.0.lock().unwrap();
        let n = st.held.get(&self.1).copied().unwrap_or(1) - 1;
        st.held_total -= 1;
        if n == 0 {
            st.held.remove(&self.1);
            st.wake.remove(&self.1);
        } else {
            st.held.insert(self.1, n);
        }
        st.seen.insert(self.1, now());
    }
}

impl RemoteSpectate {
    /// Stores the request (replacing an earlier one) and wakes that account's held poll.
    pub fn request(&self, uid: i64, game_id: &str, mode: &str, seat: &str) -> Value {
        let now = now();
        let rid = format!("{:x}-{uid}", (now * 1000.0) as i64);
        let mut st = self.0.lock().unwrap();
        st.pending.insert(
            uid,
            Request { id: rid.clone(), game_id: game_id.into(), mode: mode.into(), seat: seat.into(), created: now, taken: false },
        );
        st.results.remove(&uid);
        if let Some(n) = st.wake.get(&uid) {
            n.notify_waiters();
        }
        let sent = st.client_open(uid, now);
        json!({"status": if sent { "sent" } else { "no_client" }, "id": rid})
    }

    /// The game's poll: marks its client open; the request once, then None. Held up to `wait`
    /// seconds until a request comes (no more than SPECTATE_MAX_HELD at once server-wide).
    pub async fn pending(&self, uid: i64, wait: u64) -> Option<Value> {
        let notify = {
            let mut st = self.0.lock().unwrap();
            let now = now();
            st.seen.insert(uid, now);
            let taken = st.take(uid, now);
            if taken.is_some() || wait == 0 || st.held_total >= SPECTATE_MAX_HELD {
                return taken;
            }
            *st.held.entry(uid).or_insert(0) += 1;
            st.held_total += 1;
            st.wake.entry(uid).or_insert_with(|| Arc::new(Notify::new())).clone()
        };
        let _held = Held(self.0.clone(), uid);
        let end = Instant::now() + Duration::from_secs(wait);
        loop {
            let notified = notify.notified();
            tokio::pin!(notified);
            notified.as_mut().enable();
            // Taken after enabling: a request made in between is not missed.
            if let Some(t) = self.0.lock().unwrap().take(uid, now()) {
                return Some(t);
            }
            let left = end.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return None;
            }
            let _ = tokio::time::timeout(left, notified).await;
        }
    }

    pub fn ack(&self, uid: i64, rid: &str, result: &str) -> bool {
        let mut st = self.0.lock().unwrap();
        if !SPECTATE_RESULTS.contains(&result) || st.pending.get(&uid).is_none_or(|p| p.id != rid) {
            return false;
        }
        st.results.insert(uid, (rid.into(), result.into()));
        true
    }

    /// {"id", "gameId", "state", "client"}
    pub fn status(&self, uid: i64) -> Value {
        let now = now();
        let st = self.0.lock().unwrap();
        let client = st.client_open(uid, now);
        let Some(p) = st.pending.get(&uid) else {
            return json!({"id": null, "gameId": null, "state": "none", "client": client});
        };
        let state = match st.results.get(&uid) {
            Some((rid, result)) if *rid == p.id => result.as_str(),
            _ if p.taken => {
                if now - p.created <= SPECTATE_TTL + 30.0 { "joining" } else { "failed" }
            }
            _ => {
                if now - p.created <= SPECTATE_TTL { "waiting" } else { "expired" }
            }
        };
        json!({"id": p.id, "gameId": p.game_id, "state": state, "client": client})
    }
}
