//! The website's HUT page (`/hut`, web/hut.html): `GET /api/hut/clubs`, `/api/hut/auctions`, `/api/hut/packs` and
//! `/api/hut/club/<player>` and `/api/hut/games/<player>`, passed on from the Blaze server (`GET <blaze api>/hut/...`, X-Observer-Key; blazeserver hut/site.rs). Blaze is asked for one answer at
//! most every few seconds however many people have the page open, and only while somebody has; the page polls, and an
//! answer it already has is a 304.
//!
//! `POST /api/hut/<OWN>` are the signed-in player's own (Bearer token): Blaze does them (hut/web.rs) for the id that
//! account's game signs in with, never for a name or id the page sends. None is cached, and none is sent
//! twice from here: Blaze may have done one whose answer was lost, so the page is told that and asks again itself.

use crate::error::Error;
use crate::files::etag_given;
use crate::http::Resp;
use crate::py;
use crate::presence::Presence;
use crate::spectate::blaze_apis;
use crate::ratelimit::RateLimit;
use bytes::Bytes;
use serde_json::{json, Map, Value};
use std::collections::HashMap;
use std::io::Read;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

/// What a signed-in player asks: their coins, a bid or buy-out, a pack, New Items to the collection, what a card sells for, a listing, a quick sale, their team's name,
/// their lineup and a change to it.
pub const OWN: [&str; 10] = ["me", "bid", "open", "keep", "quote", "sell", "quick", "rename", "lineup", "dress"];
/// Those that change nothing.
pub const READS: [&str; 3] = ["me", "quote", "lineup"];
/// Every club's cards are counted for it.
const CLUBS_TTL: Duration = Duration::from_secs(15);
const TTL: Duration = Duration::from_secs(4);
/// After an answer that failed.
const RETRY: Duration = Duration::from_secs(5);
/// Names come from the address: the old answers go when there are this many.
const MAX_KEPT: usize = 400;
const MAX_BODY: u64 = 8 * 1024 * 1024;

/// (body, ETag); None: Blaze has no such club.
type Answer = Option<(Bytes, String)>;

#[derive(Default)]
struct Kept {
    /// The last answer Blaze gave, and when it is asked again.
    answer: Mutex<(Option<Answer>, Option<Instant>)>,
    asking: Mutex<()>,
}

pub struct HutSite {
    /// (slot, address)
    urls: Vec<(String, String)>,
    presence: Arc<Presence>,
    key: String,
    kept: Mutex<HashMap<String, Arc<Kept>>>,
    /// Raised by each change made here: an answer asked for before it is not kept as fresh.
    changes: AtomicU64,
    pub actions: RateLimit,
}

impl HutSite {
    pub fn new(blaze_api: Option<&str>, key: Option<&str>, presence: Arc<Presence>) -> Self {
        let urls = blaze_apis(blaze_api.unwrap_or("")).iter().filter(|(_, u)| !u.is_empty())
            .map(|(slot, u)| (slot.clone(), u.trim_end_matches('/').to_string())).collect();
        HutSite { urls, presence, key: key.unwrap_or("").to_string(), kept: Mutex::default(), changes: AtomicU64::new(0),
            actions: RateLimit::new(20, 10.0) }
    }

    /// The slots' addresses, one that only finishes its last matches after the others: it is the build before.
    fn slots(&self) -> Vec<&str> {
        let mut all: Vec<_> = self.urls.iter().collect();
        all.sort_by_key(|(slot, _)| self.presence.slot_draining(slot));
        all.into_iter().map(|(_, url)| url.as_str()).collect()
    }

    /// `what` (OWN) for the player whose game signs in as `user`. Blocking.
    pub fn own(&self, what: &str, user: u64, asked: &Map<String, Value>) -> Result<Value, Error> {
        let mut body = Map::new();
        // Blaze has the other rules of a name; the words are the usernames' (namefilter.rs).
        let words = |k: &str| asked.get(k).and_then(Value::as_str).unwrap_or("").replace(|c: char| !c.is_ascii_alphanumeric(), "_");
        if what == "rename" && ["name", "abbr"].iter().any(|k| crate::namefilter::bad_word(&words(k)).is_some()) {
            return Err(Error::Api(409, "That name isn't allowed. Pick another.".into()));
        }
        for k in ["trade", "credits", "buy", "pack", "cost", "order", "card", "start", "price", "hours", "name", "abbr", "op", "v", "a", "b", "slot"] {
            if let Some(v) = asked.get(k) {
                body.insert(k.into(), v.clone());
            }
        }
        body.insert("user".into(), json!(user));
        let body = Value::Object(body).to_string();
        let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(12)).build();
        for base in self.slots().into_iter().filter(|_| !self.key.is_empty()) {
            let url = format!("{base}/hut/{what}");
            let answer = match agent.post(&url).set("X-Observer-Key", &self.key).set("Content-Type", "application/json").send_string(&body) {
                Ok(r) => r.into_json().map_err(|e| e.to_string()),
                Err(ureq::Error::Status(400, _)) => return Err(Error::Api(400, "that doesn't look right".into())),
                Err(ureq::Error::Status(409, r)) => {
                    let why = r.into_json::<Value>().ok().and_then(|j| j["error"].as_str().map(String::from));
                    return Err(Error::Api(409, why.unwrap_or_else(|| "the auction house refused it".into())));
                }
                // The other slot's: this one is on an older build, or not up (it never had the request).
                Err(ureq::Error::Status(404, _)) => continue,
                Err(ureq::Error::Transport(t)) if matches!(t.kind(), ureq::ErrorKind::ConnectionFailed | ureq::ErrorKind::Dns) => continue,
                Err(e) => Err(e.to_string()),
            };
            if !READS.contains(&what) {
                self.changes.fetch_add(1, Ordering::SeqCst);
                for k in self.kept.lock().unwrap().values() {
                    k.answer.lock().unwrap().1 = None;
                }
            }
            return answer.map_err(|e| {
                crate::warn!("HUT page: POST {url}: {e}");
                Error::Api(504, "The game's server didn't answer in time.".into())
            });
        }
        Err(Error::Api(503, "Hockey Ultimate Team isn't available".into()))
    }

    /// The newest finished online games (results.rs); none when Blaze has no answer. Blocking.
    pub fn games(&self) -> Vec<Value> {
        let Some(Some((body, _))) = self.answer("games") else { return Vec::new() };
        serde_json::from_slice::<Value>(&body).ok().and_then(|v| v["games"].as_array().cloned()).unwrap_or_default()
    }

    /// The answer to `/api/hut/<what>`. Blocking.
    pub fn page(&self, what: &str, if_none_match: &str) -> Result<Resp, Error> {
        let what = match what.split_once('/') {
            Some((of @ ("club" | "games"), name)) => {
                let name = py::unquote(name);
                if !(1..=40).contains(&name.chars().count()) || name.contains('/') {
                    return Err(Error::Api(404, "no HUT team with that name".into()));
                }
                format!("{of}/{}", crate::discordbot::quote(&name.to_lowercase()))
            }
            None if matches!(what, "clubs" | "auctions" | "packs") => what.to_string(),
            _ => return Err(Error::Api(404, "not found".into())),
        };
        match self.answer(&what) {
            None => Err(Error::Api(503, "Hockey Ultimate Team isn't available".into())),
            Some(None) => Err(Error::Api(404, "no HUT team with that name".into())),
            Some(Some((body, etag))) => {
                let resp = if etag_given(if_none_match, &etag) { Resp::empty(304) } else { Resp::json_raw(200, body) };
                Ok(resp.header("ETag", etag).header("Cache-Control", "no-cache"))
            }
        }
    }

    /// One request asks Blaze; the others take the answer before it, or wait for the first one.
    fn answer(&self, what: &str) -> Option<Answer> {
        if self.urls.is_empty() || self.key.is_empty() {
            return None;
        }
        let kept = {
            let mut all = self.kept.lock().unwrap();
            if all.len() >= MAX_KEPT && !all.contains_key(what) {
                let now = Instant::now();
                all.retain(|_, k| k.answer.lock().unwrap().1.is_some_and(|next| next > now));
            }
            all.entry(what.to_string()).or_default().clone()
        };
        let current = || {
            let a = kept.answer.lock().unwrap();
            (a.0.clone(), a.1.is_some_and(|next| next > Instant::now()))
        };
        let (old, fresh) = current();
        if fresh {
            return old;
        }
        let _asking = match (kept.asking.try_lock(), &old) {
            (Ok(g), _) => g,
            (Err(_), Some(_)) => return old,
            (Err(_), None) => kept.asking.lock().unwrap(),
        };
        // Answered while this one waited?
        if let (old, true) = current() {
            return old;
        }
        let before = self.changes.load(Ordering::SeqCst);
        let got = self.fetch(what);
        let ttl = if got.is_none() { RETRY } else { crate::listings::floor(if matches!(what, "clubs" | "games") { CLUBS_TTL } else { TTL }) };
        let mut a = kept.answer.lock().unwrap();
        a.1 = (self.changes.load(Ordering::SeqCst) == before).then(|| Instant::now() + ttl);
        if got.is_some() {
            a.0 = got;
        }
        a.0.clone()
    }

    /// The first Blaze slot that has it: they share the database, and one on an older build may have no such route.
    fn fetch(&self, what: &str) -> Option<Answer> {
        let agent = ureq::AgentBuilder::new().timeout(Duration::from_secs(8)).build();
        let mut missing = false;
        for base in self.slots() {
            let url = format!("{base}/hut/{what}");
            let got = agent.get(&url).set("X-Observer-Key", &self.key).call();
            let read = match got {
                Ok(r) => {
                    let mut raw = Vec::new();
                    r.into_reader().take(MAX_BODY).read_to_end(&mut raw).map(|_| raw).map_err(|e| e.to_string())
                }
                Err(ureq::Error::Status(404, _)) if what.contains('/') => {
                    missing = true;
                    continue;
                }
                Err(e) => Err(e.to_string()),
            };
            match read {
                Ok(raw) => {
                    let etag: String = py::sha256(&raw).iter().take(8).map(|b| format!("{b:02x}")).collect();
                    return Some(Some((raw.into(), format!("\"{etag}\""))));
                }
                Err(e) => crate::warn!("HUT page: GET {url}: {e}"),
            }
        }
        missing.then_some(None)
    }
}
