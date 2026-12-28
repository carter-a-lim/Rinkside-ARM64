//! The leaderboards' leaders: the first three players of every board, all-time, this month and this
//! week, whose names have a colour and glow of their own wherever names are styled. The EASHL player
//! boards come from the Blaze server (`GET <blaze api>/boards`, X-Observer-Key); Ranked Versus is
//! counted here (`Records`). Nothing is asked of Blaze until something needs the boards, and then at most every
//! BOARDS_TTL: a stale answer is served while the next one is fetched in the background.

use crate::error::Result;
use crate::name_color;
use crate::py::{self, now};
use crate::records::Records;
use crate::spectate::blaze_apis;
use serde_json::{json, Map, Value};
use std::collections::HashMap;
use std::io::Read;
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

/// "" is all-time. The order a player's best place is picked in, when places are equal.
pub const PERIODS: &[&str] = &["", "month", "week"];
/// Counting the boards reads every EASHL report: not more often than this.
const BOARDS_TTL: f64 = 300.0;
/// After an answer that failed.
const BOARDS_RETRY: f64 = 20.0;
const TOP_TTL: Duration = Duration::from_secs(10);
const MAX_BODY: u64 = 4 * 1024 * 1024;

/// The colours by place, gold, silver and bronze: `color` is the text on the ice (deep enough to read
/// on white), `glow` the halo there and the text on the menus' dark ground.
pub const COLORS: [(i64, i64); 3] = [(0xB87400, 0xFFC52E), (0x3F6C8F, 0xA9DCFF), (0xA6441A, 0xFF9455)];

/// `period` from a request: "all" and "" are the same; None: unknown.
pub fn period(q: Option<&str>) -> Option<&'static str> {
    match q.unwrap_or("") {
        "" | "all" => Some(""),
        p => PERIODS.iter().find(|x| **x == p).copied(),
    }
}

/// A place among a board's first three.
#[derive(Clone)]
pub struct Place {
    pub place: usize,
    pub period: &'static str,
    pub board: String,
}

impl Place {
    fn json(&self) -> Value {
        json!({"place": self.place, "period": if self.period.is_empty() { "all" } else { self.period }, "board": self.board})
    }

    /// The name tag (color, glow) of this place.
    pub fn tag(&self) -> Value {
        let (color, glow) = COLORS[self.place - 1];
        json!({"color": color, "glow": glow})
    }
}

/// A leader: their name as the board spells it and their places, best first.
pub struct Leader {
    pub name: String,
    pub places: Vec<Place>,
}

type Top = Arc<HashMap<String, Leader>>;

#[derive(Default)]
struct Boards {
    value: Option<Arc<Value>>,
    /// Not before this time again.
    next: f64,
    fetching: bool,
}

pub struct Leaders {
    urls: Vec<String>,
    key: String,
    boards: Arc<(Mutex<Boards>, Condvar)>,
    top: Mutex<Option<(Instant, Top)>>,
}

impl Leaders {
    pub fn new(blaze_api: Option<&str>, key: Option<&str>) -> Self {
        let urls = blaze_apis(blaze_api.unwrap_or("")).values().filter(|u| !u.is_empty())
            .map(|u| u.trim_end_matches('/').to_string()).collect();
        Leaders { urls, key: key.unwrap_or("").to_string(), boards: Default::default(), top: Mutex::default() }
    }

    /// The boards as Blaze last sent them; None before its first answer. `wait`: up to that long for
    /// the first one (blocking).
    fn boards(&self, wait: Duration) -> Option<Arc<Value>> {
        if self.urls.is_empty() || self.key.is_empty() {
            return None;
        }
        let (lock, done) = &*self.boards;
        let mut b = lock.lock().unwrap();
        if !b.fetching && now() >= b.next {
            b.fetching = true;
            let (urls, key, shared) = (self.urls.clone(), self.key.clone(), self.boards.clone());
            std::thread::spawn(move || {
                let got = fetch(&urls, &key);
                let (lock, done) = &*shared;
                let mut b = lock.lock().unwrap();
                b.next = now() + if got.is_some() { BOARDS_TTL } else { BOARDS_RETRY };
                if let Some(v) = got {
                    b.value = Some(Arc::new(v));
                }
                b.fetching = false;
                done.notify_all();
            });
        }
        if b.value.is_none() && b.fetching && !wait.is_zero() {
            b = done.wait_timeout_while(b, wait, |b| b.fetching).unwrap().0;
        }
        b.value.clone()
    }

    /// `GET /api/eashl/players`: one board of `period` ("" the first), and every board's name. Blocking.
    pub fn eashl(&self, period: &str, board: &str) -> Option<Value> {
        let all = self.boards(Duration::from_secs(10))?;
        let of: Vec<&Value> = all["boards"].as_array()?.iter().filter(|b| b["period"] == period).collect();
        let one = of.iter().find(|b| b["board"] == board).or_else(|| of.first().filter(|_| board.is_empty()))?;
        let names: Vec<Value> = of.iter().map(|b| json!({"board": b["board"], "name": b["name"], "goalies": b["goalies"]})).collect();
        Some(json!({"period": if period.is_empty() { "all" } else { period }, "board": one["board"], "name": one["name"], "goalies": one["goalies"],
                    "min_games": one["min_games"], "leaders": one["leaders"], "players": one["rows"], "boards": names}))
    }

    /// Every leader by lower-cased name. Never waits for Blaze.
    pub fn top(&self, records: &Records) -> Result<Top> {
        let mut c = self.top.lock().unwrap();
        if let Some((at, t)) = c.as_ref() {
            if at.elapsed() < crate::listings::floor(TOP_TTL) {
                return Ok(t.clone());
            }
        }
        let mut out: HashMap<String, Leader> = HashMap::new();
        let mut add = |name: &str, place: usize, period: &'static str, board: String| {
            out.entry(py::lower(name)).or_insert_with(|| Leader { name: name.into(), places: vec![] }).places.push(Place { place, period, board });
        };
        let eashl = self.boards(Duration::ZERO);
        for &period in PERIODS {
            for (i, p) in records.ranked_leaders(period)?.iter().enumerate() {
                add(p, i + 1, period, "Ranked Versus".into());
            }
            let boards = eashl.as_ref().and_then(|v| v["boards"].as_array()).into_iter().flatten().filter(|b| b["period"] == period);
            for b in boards {
                let what = b["name"].as_str().unwrap_or("");
                // Wins is a skaters' board and a goalies' one.
                let board = if b["goalies"] == true { format!("EASHL Goalie {what}") } else { format!("EASHL {what}") };
                let leaders = b["leaders"].as_u64().unwrap_or(0).min(3) as usize;
                for (i, r) in b["rows"].as_array().into_iter().flatten().take(leaders).enumerate() {
                    if let Some(name) = r["name"].as_str().filter(|n| !n.is_empty()) {
                        add(name, i + 1, period, board.clone());
                    }
                }
            }
        }
        for l in out.values_mut() {
            l.places.sort_by_key(|p| p.place); // stable: all-time first among equal places
        }
        let t = Arc::new(out);
        *c = Some((Instant::now(), t.clone()));
        Ok(t)
    }

    /// `GET /api/leaders`: {name: {place, period, board}} of every leader's best place.
    pub fn listing(&self, records: &Records) -> Result<Map<String, Value>> {
        let top = self.top(records)?;
        let mut all: Vec<&Leader> = top.values().collect();
        all.sort_by(|a, b| a.places[0].place.cmp(&b.places[0].place).then_with(|| a.name.cmp(&b.name)));
        Ok(all.into_iter().map(|l| (l.name.clone(), l.places[0].json())).collect())
    }

    /// The places an account leads, best first.
    pub fn places(&self, records: &Records, username: &str) -> Result<Vec<Place>> {
        Ok(self.top(records)?.get(&py::lower(username)).map(|l| l.places.clone()).unwrap_or_default())
    }

    /// The leaders' colours for the menus: name -> tag, without those who picked another kind of colour.
    pub fn menu_tags(&self, records: &Records) -> Result<Map<String, Value>> {
        let top = self.top(records)?;
        let names: Vec<String> = top.values().map(|l| l.name.clone()).collect();
        let picked = records.accounts.picked_color(&names)?;
        let mut out = Map::new();
        for l in top.values() {
            if !picked.contains(&py::lower(&l.name)) {
                out.insert(l.name.clone(), l.places[0].tag());
                continue;
            }
            let p = self.profile(records, &l.name)?;
            let id = p["name_color"].as_str().unwrap_or("");
            if id == name_color::AUTO || name_color::place_of(id).is_some() {
                out.insert(l.name.clone(), p["tag"].clone());
            }
        }
        Ok(out)
    }

    /// A profile (Records::player) with a leader's name tag in place of the rank's or role's (unless
    /// they picked one of those), and
    /// "leader": their places, best first ([] for everyone else).
    pub fn profile(&self, records: &Records, username: &str) -> Result<Map<String, Value>> {
        let mut p = records.player(username)?;
        let top = self.top(records)?;
        let leader = top.get(&py::lower(p["username"].as_str().unwrap_or("")));
        let picked = p["name_color"].as_str().unwrap_or("").to_string();
        let held = name_color::place_of(&picked).and_then(|n| leader?.places.iter().find(|x| x.place == n));
        if let Some(place) = held {
            p.insert("tag".into(), place.tag());
        } else if picked == name_color::AUTO || name_color::place_of(&picked).is_some() {
            p.insert("name_color".into(), json!(name_color::AUTO));
            if let Some(l) = leader {
                p.insert("tag".into(), l.places[0].tag());
            }
        }
        p.insert("leader".into(), leader.map_or_else(|| json!([]), |l| l.places.iter().map(Place::json).collect()));
        Ok(p)
    }
}

/// The first slot that answers: every slot shares the database (a slot on an older build has no
/// such route).
fn fetch(urls: &[String], key: &str) -> Option<Value> {
    let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(30)).build();
    for base in urls {
        let url = format!("{base}/boards");
        let got = agent.get(&url).set("X-Observer-Key", key).call().map_err(|e| e.to_string()).and_then(|r| {
            let mut raw = Vec::new();
            r.into_reader().take(MAX_BODY).read_to_end(&mut raw).map_err(|e| e.to_string())?;
            serde_json::from_slice::<Value>(&raw).map_err(|e| e.to_string())
        });
        match got {
            Ok(v) if v["boards"].is_array() => return Some(v),
            Ok(_) => crate::warn!("leaderboards: GET {url}: no boards in the answer"),
            Err(e) => crate::warn!("leaderboards: GET {url}: {e}"),
        }
    }
    None
}
