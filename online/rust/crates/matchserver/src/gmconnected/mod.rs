//! gmconnected.py: GM Connected's league service, mounted at `/nhl16_hm/...` (and on
//! `--league-port`). The game sends zlib-deflated JSON; the league's logic runs in the
//! commissioner's game, which writes its results here.
//!
//! Who asks: the game ticket in `X-RinkSide-Ticket` (`Accounts::user_for_ticket`), as the XUID of
//! the account's sign-up name (`Accounts::xuid`, its `id_name`); a ticketless request is the
//! player whose ticket last came on its connection (`identify_request`).
//!
//! Locking: one store lock (Python's RLock) around every league request's transaction. A body is
//! inflated and parsed before it is taken, and an answer is written to JSON after it is let go
//! (the answer shares the parsed records, `json::Out`). The tunnel's `league_mates` and
//! `note_invite` read on a connection of their own and never wait for the lock.
//!
//! A new league is a copy of the template, or of its creator's custom roster's (`custom`: the
//! official template with a roster save's players, `roster`).

mod advance;
mod custom;
mod injuries;
mod leaders;
mod lines;
mod mailbox;
mod overall_fit;
pub mod delete;
pub mod json;
pub mod roster;
mod repair;
mod results;
mod template32;
mod routes;
pub mod rules;
mod store;
mod voting;

use crate::accounts::Accounts;
use crate::error::{api, Error};
use crate::http::{BodyReader, Request, Resp};
use crate::{info, warn};
use json::{fail, Fail, Out, J, R};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};
use store::Store;

/// A request inflated, at most (MAX_BODY).
pub const MAX_BODY: usize = 32 << 20;
/// A request body as sent, at most (matchserver.py MAX_LEAGUE_BODY).
pub const MAX_LEAGUE_BODY: usize = 16 << 20;
/// A body (inflated) past this waits for any other big one.
const BIG_BODY: usize = 1 << 20;
const BIG_BODY_WAIT: Duration = Duration::from_secs(10);
const SLOW_REQUEST_SECONDS: f64 = 3.0;
/// A league request this big (as sent) frees enough to hand back (release_memory).
const TRIM_AFTER_BYTES: usize = 256 << 10;
const TEMPLATE_IDLE: Duration = Duration::from_secs(600);
/// a league request this recent: the player is in GM Connected (in_league)
const ACTIVE_SECONDS: f64 = 600.0;
const CONN_IDENTITY_SECONDS: f64 = 15.0 * 60.0;
const MAX_CONNS: usize = 4096;

/// Hands memory that big requests and dropped caches freed back to the OS (glibc keeps it).
pub fn release_memory() {
    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    {
        extern "C" {
            fn malloc_trim(pad: usize) -> i32;
        }
        // SAFETY: malloc_trim only walks glibc's own heap.
        unsafe {
            malloc_trim(0);
        }
    }
}

/// The parsed template, dropped after TEMPLATE_IDLE unused (Python's `template()`).
struct Template {
    path: PathBuf,
    parsed: Mutex<(Option<Arc<J>>, Instant)>,
    /// kept when the template is dropped: every request checks it
    nhl_teams: Mutex<Option<J>>,
}

impl Template {
    fn get(&self) -> R<Arc<J>> {
        let mut slot = self.parsed.lock().unwrap_or_else(|e| e.into_inner());
        slot.1 = Instant::now();
        if let Some(t) = &slot.0 {
            return Ok(t.clone());
        }
        let raw = std::fs::read(&self.path).map_err(|e| Fail(format!("template {}: {e}", self.path.display())))?;
        let raw = if self.path.to_string_lossy().ends_with(".gz") {
            let mut out = Vec::new();
            std::io::Read::read_to_end(&mut flate2::read::MultiGzDecoder::new(&raw[..]), &mut out)
                .map_err(|e| Fail(format!("template: {e}")))?;
            out
        } else {
            raw
        };
        // open(..., encoding="utf-8") keeps a BOM, which json.load refuses
        if raw.starts_with(b"\xef\xbb\xbf") {
            return fail("template: Unexpected UTF-8 BOM");
        }
        let mut tpl = json::loads(&raw).map_err(|_| Fail("template: not JSON".into()))?;
        drop(raw);
        prepare(&mut tpl)?;
        *self.nhl_teams.lock().unwrap_or_else(|e| e.into_inner()) = Some(tpl.gd("nhlTeams", &J::Int(30)).clone());
        let tpl = Arc::new(tpl);
        slot.0 = Some(tpl.clone());
        Ok(tpl)
    }

    fn drop_if_idle(&self) {
        let mut slot = self.parsed.lock().unwrap_or_else(|e| e.into_inner());
        if slot.0.is_some() && slot.1.elapsed() >= TEMPLATE_IDLE {
            slot.0 = None;
            drop(slot);
            release_memory();
        }
    }

    fn nhl_teams(&self) -> R<J> {
        if let Some(t) = self.nhl_teams.lock().unwrap_or_else(|e| e.into_inner()).clone() {
            return Ok(t);
        }
        self.get()?;
        Ok(self.nhl_teams.lock().unwrap_or_else(|e| e.into_inner()).clone().unwrap_or(J::Int(30)))
    }
}

/// `prepare_template`: a template as loaded, its years as the game reads them.
fn prepare(tpl: &mut J) -> R<()> {
    let J::Obj(o) = tpl else { return fail("template: not a dict") };
    for (k, v) in o.iter_mut() {
        let fix: fn(&mut J) -> bool = match &**k {
            "players" => rules::player_years,
            "draftpicks" => rules::pick_years,
            _ => continue,
        };
        if let J::Arr(a) = v {
            for x in a.iter_mut() {
                if &**k == "players" && x.as_obj().is_none() {
                    return fail("template: a player is not a dict");
                }
                fix(x);
                if &**k == "players" { overall_fit::refresh_skater(x); }
            }
        }
    }
    if let Some(id) = repair::template(tpl)? {
        info!("gmc: template player 0 is player {id}");
    }
    Ok(())
}

/// One big request body parsed and served at a time.
#[derive(Default)]
struct BigBody {
    busy: Mutex<bool>,
    free: Condvar,
}

struct BigGuard<'a>(&'a BigBody);

impl Drop for BigGuard<'_> {
    fn drop(&mut self) {
        *self.0.busy.lock().unwrap_or_else(|e| e.into_inner()) = false;
        self.0.free.notify_one();
    }
}

impl BigBody {
    fn acquire(&self, wait: Duration) -> Option<BigGuard<'_>> {
        let busy = self.busy.lock().unwrap_or_else(|e| e.into_inner());
        let (mut busy, _) = self.free.wait_timeout_while(busy, wait, |b| *b).unwrap_or_else(|e| e.into_inner());
        if *busy {
            return None;
        }
        *busy = true;
        Some(BigGuard(self))
    }
}

pub struct GmConnected {
    store: Arc<Store>,
    template: Arc<Template>,
    /// the parsed custom template last asked for (custom.rs)
    custom: Arc<custom::Cache>,
    accounts: Arc<Accounts>,
    /// connection (ip:port) -> (persona, when its ticket last came)
    by_conn: Mutex<HashMap<String, (i64, f64)>>,
    big_body: BigBody,
    /// persona -> when it last asked the league service
    active: Mutex<HashMap<i64, f64>>,
}

impl GmConnected {
    /// The league service on `db` (gmconnected.db) with the template at `template`. The
    /// template is read now (restart_for_template needs its team count), as Python does.
    pub fn open(db: &Path, template: &str, accounts: Arc<Accounts>) -> Result<GmConnected, String> {
        let store = Arc::new(Store::open(db).map_err(|e| e.0)?);
        let template = Arc::new(Template {
            path: PathBuf::from(template),
            parsed: Mutex::new((None, Instant::now())),
            nhl_teams: Mutex::new(None),
        });
        let custom = Arc::new(custom::Cache::default());
        {
            let (t, c, s) = (template.clone(), custom.clone(), store.clone());
            std::thread::Builder::new()
                .name("gmc-idle".into())
                .spawn(move || loop {
                    std::thread::sleep(store::league_idle().min(Duration::from_secs(30)));
                    t.drop_if_idle();
                    c.drop_if_idle();
                    s.drop_idle();
                })
                .map_err(|e| e.to_string())?;
        }
        let g = GmConnected {
            store,
            template,
            custom,
            accounts,
            by_conn: Mutex::new(HashMap::new()),
            big_body: BigBody::default(),
            active: Mutex::new(HashMap::new()),
        };
        g.start_unused_checks().map_err(|e| e.0)?;
        Ok(g)
    }

    fn template(&self) -> R<Arc<J>> {
        self.template.get()
    }

    fn nhl_teams(&self) -> R<J> {
        self.template.nhl_teams()
    }

    /// `in_league`: a league request within ACTIVE_SECONDS
    pub fn in_league(&self, xuid: u64) -> bool {
        let Ok(x) = i64::try_from(xuid) else { return false };
        let active = self.active.lock().unwrap_or_else(|e| e.into_inner());
        active.get(&x).is_some_and(|when| crate::py::now() - when < ACTIVE_SECONDS)
    }

    /// `league_mates`: two players (XUIDs) are members of one league
    pub fn league_mates(&self, a: i128, b: i128) -> bool {
        let (Ok(a), Ok(b)) = (i64::try_from(a), i64::try_from(b)) else { return false };
        let reader = self.store.reader.lock().unwrap_or_else(|e| e.into_inner());
        let found = reader
            .prepare_cached(
                "SELECT 1 FROM gmc_members x JOIN gmc_members y ON x.league = y.league WHERE x.persona = ? AND y.persona = ? LIMIT 1",
            )
            .and_then(|mut st| st.exists([a, b]));
        found.unwrap_or_else(|e| {
            crate::error!("gmc: league_mates: {e}");
            false
        })
    }

    /// `note_invite`: a member's invite to a friend, recorded for the leagues its text names (the
    /// sender's only league when it names none); their names. Never waits for a league request.
    pub fn note_invite(&self, sender: i128, invitee: i128, text: &str) -> Vec<String> {
        let (Ok(sender), Ok(invitee)) = (i64::try_from(sender), i64::try_from(invitee)) else { return Vec::new() };
        let text = json::casefold(text);
        let rows: Vec<(i64, String, String)> = {
            let reader = self.store.reader.lock().unwrap_or_else(|e| e.into_inner());
            let got = reader
                .prepare_cached("SELECT l.id, l.info, m.doc FROM gmc_leagues l JOIN gmc_members m ON m.league = l.id WHERE m.persona = ?")
                .and_then(|mut st| st.query_map([sender], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?)))?.collect());
            match got {
                Ok(r) => r,
                Err(e) => {
                    crate::error!("gmc: note_invite: {e}");
                    return Vec::new();
                }
            }
        };
        let mut mine: Vec<(i64, String)> = Vec::new();
        for (league, info, doc) in rows {
            let (Ok(info), Ok(doc)) = (store::Inner::parse(&info), store::Inner::parse(&doc)) else { return Vec::new() };
            if json::eq_s(doc.g("role"), "pending") {
                continue;
            }
            let name = match info.g("name") {
                J::Str(s) => (**s).clone(),
                v if !v.truthy() => String::new(),
                _ => return Vec::new(), // name.casefold() of a non-str: Python's AttributeError
            };
            mine.push((league, name));
        }
        let mut named: Vec<(i64, String)> =
            mine.iter().filter(|(_, n)| !n.is_empty() && text.contains(&json::casefold(n))).cloned().collect();
        if !named.is_empty() {
            let longest = named.iter().map(|(_, n)| n.chars().count()).max().unwrap_or(0);
            named.retain(|(_, n)| n.chars().count() == longest);
        } else if mine.len() == 1 {
            named = mine;
        }
        if named.is_empty() {
            return Vec::new();
        }
        let names = named.iter().map(|(_, n)| n.clone()).collect();
        if let Some(mut db) = self.store.try_lock() {
            if let Err(e) = db.tx(|db| record_invite(db, sender, invitee, &named)) {
                crate::error!("gmc: invite: {}", e.0);
            }
        } else {
            let store = self.store.clone();
            let spawned = std::thread::Builder::new().name("gmc-invite".into()).spawn(move || {
                if let Err(e) = store.tx(|db| record_invite(db, sender, invitee, &named)) {
                    crate::error!("gmc: invite: {}", e.0);
                }
            });
            if let Err(e) = spawned {
                crate::error!("gmc: invite thread: {e}");
            }
        }
        names
    }

    /// `restart_for_template`: leagues of a 30-team template start again on a 32-team one.
    pub fn restart_for_template(&self) -> Result<Vec<i64>, String> {
        self.restart(&self.nhl_teams().map_err(|e| e.0)?).map_err(|e| e.0)
    }

    /// `identify_request`: the ticket's player, else the player whose ticket last came on `conn`.
    fn identify_request(&self, ticket: &str, conn: Option<&str>) -> crate::error::Result<Option<i64>> {
        let (me, name) = match self.accounts.user_for_ticket(ticket)? {
            Some((_, name)) => (i64::try_from(self.accounts.xuid(&name)).ok(), name),
            None => (None, String::new()),
        };
        let now = crate::py::now();
        let mut by_conn = self.by_conn.lock().unwrap_or_else(|e| e.into_inner());
        if let Some(me) = me {
            if let Some(c) = conn.filter(|c| !c.is_empty()) {
                if by_conn.len() > MAX_CONNS {
                    by_conn.retain(|_, v| now - v.1 < CONN_IDENTITY_SECONDS);
                }
                if by_conn.insert(c.to_string(), (me, now)).is_none_or(|was| was.0 != me) {
                    info!("gmc: {name} is {me}"); // the lines below name players by XUID only
                }
            }
            return Ok(Some(me));
        }
        Ok(conn
            .filter(|c| !c.is_empty())
            .and_then(|c| by_conn.get(c))
            .filter(|seen| now - seen.1 < CONN_IDENTITY_SECONDS)
            .map(|seen| seen.0))
    }

    /// `Handler._league`: the caller first (no one unknown gets up to MAX_LEAGUE_BODY read), then
    /// the body, the answer as compact JSON.
    pub async fn serve(&self, req: &Request, body: &mut BodyReader<'_>, ip: &str, conn: Option<&str>) -> crate::error::Result<Resp> {
        let first = req.target.split('?').next().unwrap_or("");
        let me = tokio::task::block_in_place(|| self.identify_request(req.header_or_empty("X-RinkSide-Ticket"), conn))?;
        let Some(me) = me else {
            info!("gmc: {} {first} from {ip} refused: no ticket", req.method);
            return api(401, "not signed in");
        };
        let raw = body.raw_body(MAX_LEAGUE_BODY).await?;
        let big = raw.len() >= TRIM_AFTER_BYTES;
        let (status, out) = tokio::task::block_in_place(|| self.handle(req, raw, me))?;
        if big {
            release_memory();
        }
        Ok(Resp::json_raw(status, out))
    }

    /// `handle`: (status, the answer's JSON)
    fn handle(&self, req: &Request, raw: Vec<u8>, me: i64) -> crate::error::Result<(u16, Vec<u8>)> {
        let first = req.target.split('?').next().unwrap_or("");
        let teams = self.nhl_teams().map_err(|e| Error::Internal(e.0))?;
        if json::lt(&J::Int(30), &teams).unwrap_or(false) && req.header_or_empty("X-RinkSide-Gmc") != json::str_of(&teams) {
            info!("gmc: {} {first} from {me} refused: the game has no {} -team GM Connected", req.method, json::str_of(&teams));
            return Ok(answer(426, &Out::J(crate::jobj! {"error" => "update the game"})));
        }
        self.active.lock().unwrap_or_else(|e| e.into_inner()).insert(me, crate::py::now());
        let deflated = !raw.is_empty() && req.header_or_empty("Content-Encoding").eq_ignore_ascii_case("deflate");
        let (mut body, big) = if deflated {
            match rules::inflate(&raw, BIG_BODY).map_err(|e| Error::Internal(format!("zlib.error: {e}")))? {
                Some(small) => (small, false),
                None => (raw, true),
            }
        } else {
            let big = raw.len() > BIG_BODY;
            (raw, big)
        };
        let _guard = if big {
            match self.big_body.acquire(BIG_BODY_WAIT) {
                Some(g) => Some(g),
                None => {
                    warn!("gmc: {} {first} from {me} refused: another big request is in progress", req.method);
                    return Ok(answer(503, &Out::J(crate::jobj! {"error" => "busy"})));
                }
            }
        } else {
            None
        };
        if big && deflated {
            match rules::inflate(&body, MAX_BODY).map_err(|e| Error::Internal(format!("zlib.error: {e}")))? {
                Some(b) => body = b,
                None => {
                    warn!("gmc: {} {} from {me} refused: over {MAX_BODY} bytes inflated", req.method, req.target);
                    return Ok(answer(413, &Out::J(crate::jobj! {"error" => "too large"})));
                }
            }
        }
        let b = if body.is_empty() {
            J::empty()
        } else {
            match json::loads(&body) {
                Ok(v) => v,
                Err(json::LoadErr::Value) => J::empty(),
                Err(json::LoadErr::Deep) => return Err(Error::Internal("RecursionError: the body nests too deep".into())),
            }
        };
        drop(body);
        let started = Instant::now();
        // one ticket a game: the launcher gets it as it starts the game
        let ticket = req.header_or_empty("X-RinkSide-Ticket");
        let session: String = if ticket.is_empty() { String::new() } else {
            crate::py::sha256(ticket.as_bytes())[..8].iter().map(|b| format!("{b:02x}")).collect()
        };
        let (status, out) = match self.route_path(&req.method, &req.target, b, me, &session) {
            Ok(a) => a,
            Err(e) => {
                crate::error!("gmc {} {} from {me}: {}", req.method, req.target, e.0);
                (500, Out::J(crate::jobj! {"error" => "server"}))
            }
        };
        let took = started.elapsed().as_secs_f64();
        if took >= SLOW_REQUEST_SECONDS {
            warn!("gmc: slow request ({took:.1} s) {} {} from {me}", req.method, req.target);
        }
        // written after the store's lock is let go
        Ok(answer(status, &out))
    }

    /// `handle_body`'s path handling: the league path and its query.
    fn route_path(&self, method: &str, target: &str, b: J, me: i64, session: &str) -> R<(u16, Out)> {
        let no_frag = target.split('#').next().unwrap_or("");
        let (path, query) = no_frag.split_once('?').unwrap_or((no_frag, ""));
        let q = crate::py::parse_qsl(query);
        let mut collapsed = String::with_capacity(path.len());
        for c in path.chars() {
            if !(c == '/' && collapsed.ends_with('/')) {
                collapsed.push(c);
            }
        }
        let p = strip_prefix(&collapsed);
        crate::debug!("gmc: {method} {p} {q:?}");
        self.route(p, q, b, me, session)
    }
}

/// `PREFIX.sub("", p)`: `^/nhl16_hm/+\d+/+` (slashes already single)
fn strip_prefix(p: &str) -> &str {
    let Some(rest) = p.strip_prefix("/nhl16_hm/") else { return p };
    let digits = rest.bytes().take_while(u8::is_ascii_digit).count();
    if digits == 0 {
        return p;
    }
    match rest[digits..].strip_prefix('/') {
        Some(r) => r,
        None => p,
    }
}

fn answer(status: u16, out: &Out) -> (u16, Vec<u8>) {
    let mut buf = Vec::with_capacity(256);
    out.write(&mut buf, json::ANSWER);
    (status, buf)
}

/// `record_invite`
fn record_invite(db: &mut store::Inner, sender: i64, invitee: i64, named: &[(i64, String)]) -> R<()> {
    for (league, _) in named {
        db.exec("INSERT OR REPLACE INTO gmc_invites VALUES (?, ?, ?, ?)", rusqlite::params![league, invitee, sender, crate::py::now()])?;
        let row = db.one_text("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, invitee])?;
        if let Some(row) = row {
            let m = store::Inner::parse(&row)?;
            if json::eq_s(m.g("role"), "pending") {
                routes::save_member(db, *league, &m.with("role", J::s("gm")))?;
                let info = db.one_text("SELECT info FROM gmc_leagues WHERE id = ?", [league])?.ok_or_else(|| Fail("no league".into()))?;
                routes::recount(db, *league, &mut store::Inner::parse(&info)?)?;
            }
        }
    }
    info!("gmc: {sender} invited {invitee} to league {}", named.iter().map(|(l, _)| l.to_string()).collect::<Vec<_>>().join(", "));
    Ok(())
}
