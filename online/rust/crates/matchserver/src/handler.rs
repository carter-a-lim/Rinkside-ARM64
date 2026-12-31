//! The HTTP API: matchserver.py's `make_handler` -> `Handler._dispatch`, one if-chain in the
//! same order (first match wins; a few branches fall through when their feature is off or
//! their file is missing), and its helpers `_user`, `_uploader`, `_server_key`, `_server_post`,
//! `_body`, `_ip`.

use crate::accounts::Accounts;
use crate::admin::AdminDashboard;
use crate::cards::PlayerCards;
use crate::chat::GlobalChat;
use crate::discord_auth::{DiscordAuth, DISCORD_COOKIE, DISCORD_FLOW_TTL};
use crate::discord_pictures::DiscordPictures;
use crate::discordbot::DiscordBot;
use crate::error::{api, internal, too_many, Error, Result};
use crate::events;
use crate::files::{self, FileCache, MAX_REPORT};
use crate::friends::Friends;
use crate::gmconnected::GmConnected;
use crate::http::{BodyReader, Resp, MAX_DRAIN};
use crate::listings::{self, Caches};
use crate::moderation::{parse_hwid, Moderation, Parts, HWID_HEADER};
use crate::presence::Presence;
use crate::py;
use crate::records::{Records, MODES, PLACEMENT_GAMES, RANKED_MODES};
use crate::release::ReleaseGate;
use crate::restart::RestartWarning;
use crate::spectate::{Observers, OtpLines, RemoteSpectate, RinkFeed, RINK_MAX_BODY, SPECTATE_HOLD, SPECTATE_RESULTS};
use crate::telemetry::Telemetry;
use crate::ticklogs::TickLogs;
use crate::tunnel::Tunnel;
use crate::{info, ratelimit::RateLimit, warn};
use bytes::Bytes;
use serde_json::{json, Map, Value};
use std::collections::{HashMap, VecDeque};
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

const UPLOADS_PER_HOUR: &[(&str, usize)] = &[("reports", 10), ("desync", 20), ("netstats", 120), ("gmcroster", 10)];
const TELEMETRY_POSTS_PER_MIN: usize = 600;
const SPECTATES_PER_ACCOUNT: usize = 10;
const SPECTATE_WINDOW: f64 = 300.0;
const MAX_SERVER_POSTS: usize = 10000;
const MAX_NETSTATS: usize = 64 * 1024;
/// A batch of Blaze's webhook events (POST /api/server/events).
const MAX_EVENTS_BODY: usize = 256 * 1024;
/// A Blaze presence report: it grows with everybody online (60 players and 12 matches are ~4 KB).
const MAX_PRESENCE: usize = 1024 * 1024;

/// Everything the routes use (Python's make_handler arguments and closures).
pub struct App {
    pub accounts: Arc<Accounts>,
    pub records: Records,
    pub friends: Friends,
    pub presence: Arc<Presence>,
    pub chat: GlobalChat,
    pub releases: ReleaseGate,
    pub restart: RestartWarning,
    pub tunnel: Arc<dyn Tunnel>,
    pub discord: DiscordAuth,
    pub pictures: DiscordPictures,
    pub bot: DiscordBot,
    pub cards: PlayerCards,
    pub gmc: Option<GmConnected>,
    pub telemetry: Option<Telemetry>,
    pub ticklogs: Option<TickLogs>,
    pub observers: Observers,
    /// The lobby player card's Team Play line (GET /api/players/<name>/otp).
    pub otp_lines: OtpLines,
    /// The first three of every leaderboard, and the EASHL player boards (leaders.rs).
    pub leaders: crate::leaders::Leaders,
    /// The website's HUT page (hut_site.rs).
    pub hut_site: crate::hut_site::HutSite,
    pub hut_pictures: crate::hut_pictures::HutPictures,
    pub rink: RinkFeed,
    pub remote: RemoteSpectate,
    pub admin: AdminDashboard,
    pub moderation: Moderation,
    /// --require-hwid: no sign-in or game ticket without the launcher's hardware ID
    pub require_hwid: bool,
    pub server_key: Option<String>,
    pub rosters: Option<PathBuf>,
    pub reports_dir: PathBuf,
    /// canonical
    pub web_root: PathBuf,
    pub upload_guard: bool,
    pub staging_url: Option<String>,
    pub main_server_url: Option<String>,
    pub started: f64,
    pub caches: Caches,
    pub files: FileCache,
    pub rosters_info: Mutex<Option<(u128, u64, Bytes)>>,
    pub uploads: HashMap<&'static str, RateLimit>,
    pub telemetry_posts: RateLimit,
    pub spectate_presses: RateLimit,
    /// (path, Idempotency-Key) -> the first answer, oldest first
    pub server_posts: Mutex<(HashMap<(String, String), String>, VecDeque<(String, String)>)>,
}

impl App {
    pub fn rate_limits() -> (HashMap<&'static str, RateLimit>, RateLimit, RateLimit) {
        (
            UPLOADS_PER_HOUR.iter().map(|(k, n)| (*k, RateLimit::new(*n, 3600.0))).collect(),
            RateLimit::new(TELEMETRY_POSTS_PER_MIN, 60.0),
            RateLimit::new(SPECTATES_PER_ACCOUNT, SPECTATE_WINDOW),
        )
    }
}

fn ok(v: Value) -> Result<Resp> {
    Ok(Resp::json(200, &v))
}

fn obj(m: Map<String, Value>) -> Value {
    Value::Object(m)
}

/// `b.get(key)` (None reads as null)
fn get<'a>(b: &'a Map<String, Value>, key: &str) -> &'a Value {
    static NULL: Value = Value::Null;
    b.get(key).unwrap_or(&NULL)
}

/// `str(b.get(key, default))`
fn get_str(b: &Map<String, Value>, key: &str, default: &str) -> String {
    b.get(key).map(py::str_of).unwrap_or_else(|| default.to_string())
}

fn is_loopback(ip: &str) -> bool {
    ip == "127.0.0.1" || ip == "::1"
}

/// `_ip`: the client's address; behind the local reverse proxy, the one it forwards.
fn ip(req: &crate::http::Request) -> String {
    let peer = req.peer.ip().to_string();
    let forwarded = req.header_or_empty("X-Forwarded-For");
    if is_loopback(&peer) && !forwarded.is_empty() {
        return py::strip(forwarded.rsplit(',').next().unwrap_or("")).to_string();
    }
    peer
}

/// `_conn`: the client's connection (ip:port), or behind the local reverse proxy the one it passes
/// in X-RinkSide-Conn when its address is the forwarded one.
fn conn(req: &crate::http::Request, ip: &str) -> Option<String> {
    let peer = req.peer.ip().to_string();
    if !is_loopback(&peer) {
        return Some(format!("{peer}:{}", req.peer.port()));
    }
    let c = req.header_or_empty("X-RinkSide-Conn");
    let host = c.rsplit_once(':').map_or(c, |(h, _)| h).trim_matches(['[', ']']);
    (!c.is_empty() && host == ip).then(|| c.to_string())
}

/// `_token`: the bearer token, "" without one.
fn token(req: &crate::http::Request) -> &str {
    req.header_or_empty("Authorization").strip_prefix("Bearer ").unwrap_or("")
}

fn user(app: &App, req: &crate::http::Request) -> Result<(i64, String)> {
    match req.header_or_empty("Authorization").strip_prefix("Bearer ") {
        Some(t) => {
            let user = app.accounts.authenticate(t)?;
            app.accounts.note_ip(user.0, "web", &ip(req))?;
            Ok(user)
        }
        None => api(401, "not logged in"),
    }
}

/// `_hwid`: the launcher's hardware ID (Moderation), empty when it sent none.
fn hwid(req: &crate::http::Request) -> Parts {
    parse_hwid(req.header_or_empty(HWID_HEADER))
}

/// `_admit`: a sign-in that just made `token`: ended again (403) when the account or its machine
/// is banned. Returns the account id.
fn admit(app: &App, req: &crate::http::Request, token: &str, seen: bool) -> Result<i64> {
    let (uid, _) = app.accounts.authenticate_seen(token, seen)?;
    if let Err(e) = app.moderation.admit(uid, &hwid(req), app.require_hwid) {
        app.accounts.logout(token)?;
        return Err(e);
    }
    Ok(uid)
}

fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

/// `_server_key`: X-Server-Key equals --server-key (403 also when no key is set).
fn server_key(app: &App, req: &crate::http::Request) -> Result<()> {
    match &app.server_key {
        Some(key) if !key.is_empty() && ct_eq(req.header_or_empty("X-Server-Key").as_bytes(), key.as_bytes()) => Ok(()),
        _ => api(403, "bad server key"),
    }
}

/// `_body`: a JSON object of at most 4096 bytes ({} when empty).
async fn body_json(body: &mut BodyReader<'_>) -> Result<Map<String, Value>> {
    body_json_within(body, 4096).await
}

async fn body_json_within(body: &mut BodyReader<'_>, limit: usize) -> Result<Map<String, Value>> {
    let raw = body.raw_body(limit).await?;
    let raw: &[u8] = if raw.is_empty() { b"{}" } else { &raw };
    match crate::pyjson::loads(raw) {
        Ok(Value::Object(m)) => Ok(m),
        Ok(_) => api(400, "expected a JSON object"),
        Err(crate::pyjson::LoadError::Json) => api(400, "invalid JSON"),
        Err(crate::pyjson::LoadError::Unicode) => internal("UnicodeDecodeError"),
    }
}

/// `_uploader`: the account behind an upload: the launcher's sign-in, or (--upload-guard) the
/// game ticket it gave the game; at most UPLOADS_PER_HOUR[kind] an hour each.
fn uploader(app: &App, req: &crate::http::Request, kind: &str) -> Result<(i64, String)> {
    if !app.upload_guard && kind != "netstats" {
        return user(app, req);
    }
    let ticket = req.header_or_empty("X-RinkSide-Ticket");
    let found = if !ticket.is_empty() && app.upload_guard && token(req).is_empty() {
        app.accounts.user_for_ticket(ticket)?
    } else {
        None
    };
    let (uid, name) = match found {
        Some(u) => u,
        None => user(app, req)?,
    };
    let limit = &app.uploads[kind];
    let wait = limit.wait(&uid.to_string());
    if wait > 0 {
        return Err(too_many(wait));
    }
    limit.add(&uid.to_string());
    Ok((uid, name))
}

/// Lets the account into a private game (Blaze then admits it): a friends' game needs a friend in it, a
/// password game its lobby's password. A public game takes anyone. The refusal, or None once let in.
fn let_in(app: &App, uid: i64, name: &str, game: &crate::presence::Game, password: &str) -> Result<Option<Resp>> {
    let access = game.join["access"].as_str().unwrap_or("friends");
    if access == "public" {
        return Ok(None);
    }
    let friend = access == "friends" && {
        let mine: std::collections::HashSet<String> = app.friends.listing(uid)?.friends.iter().map(|f| py::lower(f)).collect();
        game.players.iter().any(|p| mine.contains(&py::lower(p)))
    };
    if access == "friends" && !friend {
        return api(403, "only friends of its players can join this game").map(Some);
    }
    if access == "password" && password.is_empty() {
        return api(403, "this game needs its lobby's password").map(Some);
    }
    let (status, out) = crate::tunnelsplit::blocking(|| app.observers.grant(&game.id, name, password, friend));
    if status != 200 {
        let why = out["error"].as_str().map(str::to_string).unwrap_or_else(|| "the game server did not answer".into());
        info!("join: {name} refused for game {}: {why}", game.id);
        return api(if status == 0 { 503 } else { status }, why).map(Some);
    }
    Ok(None)
}

/// POST /api/spectate {"gameId", "password"?}: the website's Watch, and Spectate in the launcher's and the
/// F1 menu's lists. Any match in progress on a game server, of any mode, full or not; a private one lets in
/// whoever it would let join.
async fn watch(app: &App, uid: i64, name: &str, b: &Map<String, Value>) -> Result<Resp> {
    let game_id = get_str(b, "gameId", "");
    let listed = app.presence.games().into_iter().find(|g| g.id == game_id && g.join["watch"] == true)
        .filter(|g| !app.presence.game_draining(&g.id));
    let public = py::isdigit(&game_id) && app.observers.can_watch(&game_id);
    if !public && listed.is_none() {
        return api(404, "that game can't be watched right now");
    }
    if listed.as_ref().is_some_and(|g| g.players.iter().any(|p| py::lower(p) == py::lower(name))) {
        return api(409, "you are in that game already");
    }
    let wait = app.spectate_presses.wait(&uid.to_string());
    if wait > 0 {
        return Err(too_many(wait));
    }
    app.spectate_presses.add(&uid.to_string());
    if let Some(game) = listed.filter(|_| !public) {
        if let Some(refused) = let_in(app, uid, name, &game, &get_str(b, "password", ""))? {
            return Ok(refused);
        }
    }
    let mode = app.observers.watchable(&game_id).map(|w| w.mode).unwrap_or_else(|| "teamplay".into());
    let out = app.remote.request(uid, &game_id, &mode, "");
    info!("spectate: {name} asked to watch game {game_id} ({})", out["status"].as_str().unwrap_or(""));
    ok(out)
}

/// POST /api/join {"gameId", "seat"?, "password"?}: the launcher's or the in-game list's Join
/// (documentation/online/mid-match-join.md). The game must say it can be joined now; a private
/// game's password and a friends' game's friendship are checked with Blaze, which then admits this
/// account. The account's running game takes the request as it takes the website's Watch
/// (/api/spectate/pending): it joins the lobby, or watches the match and asks for `seat`.
async fn join(app: &App, uid: i64, name: &str, b: &Map<String, Value>) -> Result<Resp> {
    let game_id = get_str(b, "gameId", "");
    let seat = get_str(b, "seat", "");
    let password = get_str(b, "password", "");
    let Some(game) = app.presence.games().into_iter().find(|g| g.id == game_id && !game_id.is_empty()) else {
        return api(404, "that game is over");
    };
    let j = &game.join;
    if j.is_null() {
        return api(409, "that game can't be joined");
    }
    if j["ok"] != true {
        return api(409, j["why"].as_str().filter(|w| !w.is_empty()).unwrap_or("that game can't be joined right now"));
    }
    let in_progress = j["in_progress"] == true;
    if in_progress && !seat.is_empty() && !j["open"].as_array().is_some_and(|o| o.iter().any(|x| x.as_str() == Some(seat.as_str()))) {
        return api(409, "that position was just taken");
    }
    if game.players.iter().any(|p| py::lower(p) == py::lower(name)) {
        return api(409, "you are in that game already");
    }
    let wait = app.spectate_presses.wait(&uid.to_string());
    if wait > 0 {
        return Err(too_many(wait));
    }
    app.spectate_presses.add(&uid.to_string());
    let access = j["access"].as_str().unwrap_or("friends").to_string();
    if let Some(refused) = let_in(app, uid, name, &game, &password)? {
        return Ok(refused);
    }
    let mode = app.observers.watchable(&game_id).map(|w| w.mode).unwrap_or_else(|| "teamplay".into());
    // In progress: the position to ask for, or "*" (the game opens its position chooser); a
    // lobby: "lobby" (a Watch sends "").
    let wanted = if !in_progress { "lobby" } else if seat.is_empty() { "*" } else { seat.as_str() };
    let out = app.remote.request(uid, &game_id, &mode, wanted);
    info!("join: {name} asked to join game {game_id}{} ({access}, {})", if seat.is_empty() { String::new() } else { format!(" at {seat}") },
        out["status"].as_str().unwrap_or(""));
    ok(out)
}

/// `_gmc_roster`: the account's GM Connected custom roster (GET, POST a roster save, DELETE).
async fn gmc_roster(app: &App, req: &crate::http::Request, body: &mut BodyReader<'_>, file_name: &str) -> Result<Resp> {
    use crate::gmconnected::roster::{Refused, MAX_ROSTER_FILE};
    let post = req.method == "POST";
    // read before any answer: a reply before the body resets the connection
    let raw = if post { body.raw_body(MAX_ROSTER_FILE).await? } else { Vec::new() };
    let Some(gmc) = &app.gmc else { return api(404, "GM Connected is off on this server") };
    let (_, name) = if post { uploader(app, req, "gmcroster")? } else { user(app, req)? };
    // as the league service knows the player: by the name he signed up with (a renamed one too)
    let Ok(persona) = i64::try_from(app.accounts.xuid(&name)) else { return internal("OverflowError: xuid") };
    let failed = |e: crate::gmconnected::json::Fail| Error::Internal(e.0);
    match req.method.as_str() {
        "GET" => ok(json!({"roster": tokio::task::block_in_place(|| gmc.custom_info(persona)).map_err(failed)?})),
        "DELETE" => {
            tokio::task::block_in_place(|| gmc.custom_remove(persona)).map_err(failed)?;
            info!("gmc: {name} removed their custom roster");
            ok(json!({}))
        }
        _ => match tokio::task::block_in_place(|| gmc.custom_upload(persona, file_name, &raw)) {
            Ok(info) => {
                info!("gmc: {name} uploaded custom roster {} ({})", py::repr_str(info["name"].as_str().unwrap_or("")),
                      String::from_utf8_lossy(&crate::pyjson::dumps(&info)));
                ok(json!({"roster": info}))
            }
            Err(Refused::Roster(why)) => api(400, why),
            Err(Refused::Fail(e)) => Err(failed(e)),
        },
    }
}

/// `_gmc_leagues`: the account's GM Connected leagues (as commissioner), or deleting one (`delete`: its id).
fn gmc_leagues(app: &App, req: &crate::http::Request, delete: Option<&str>) -> Result<Resp> {
    use crate::gmconnected::delete::UNUSED_DAYS;
    let Some(gmc) = &app.gmc else { return api(404, "GM Connected is off on this server") };
    let (_, name) = user(app, req)?;
    // as the league service knows the player: by the name he signed up with
    let Ok(persona) = i64::try_from(app.accounts.xuid(&name)) else { return internal("OverflowError: xuid") };
    let failed = |e: crate::gmconnected::json::Fail| Error::Internal(e.0);
    let Some(delete) = delete else {
        let leagues = tokio::task::block_in_place(|| gmc.commissioner_leagues(persona)).map_err(failed)?;
        return ok(json!({"leagues": leagues, "unused_days": UNUSED_DAYS}));
    };
    if delete.is_empty() || !delete.bytes().all(|b| b.is_ascii_digit()) {
        return api(404, "no such league");
    }
    // int() of any digits; SQLite takes 64 bits
    let Ok(league) = delete.parse::<i64>() else { return internal("OverflowError: Python int too large to convert to SQLite INTEGER") };
    match tokio::task::block_in_place(|| gmc.delete_league(league, persona)).map_err(failed)? {
        Some(why) => api(if why == "no such league" { 404 } else { 403 }, why),
        None => {
            info!("gmc: {name} deleted league {delete}");
            ok(json!({}))
        }
    }
}

/// `_server_post`: a result post from the Blaze server answered once per Idempotency-Key.
fn server_post(app: &App, req: &crate::http::Request, run: impl FnOnce() -> Result<String>) -> Result<Resp> {
    let key = req.header_or_empty("Idempotency-Key");
    if key.is_empty() {
        return ok(json!({"status": run()?}));
    }
    let id = (req.path.clone(), key.to_string());
    let mut posts = app.server_posts.lock().unwrap();
    let status = match posts.0.get(&id) {
        Some(s) => s.clone(),
        None => {
            let s = run()?; // an error stores nothing: a retry runs again
            posts.0.insert(id.clone(), s.clone());
            posts.1.push_back(id);
            if posts.0.len() > MAX_SERVER_POSTS {
                if let Some(oldest) = posts.1.pop_front() {
                    posts.0.remove(&oldest);
                }
            }
            s
        }
    };
    ok(json!({"status": status}))
}

/// `/api/status`: counts only, for the Discord bot's /status.
pub fn status_json(app: &App) -> Value {
    let matches = app.presence.games().iter().filter(|g| g.playing).count();
    json!({
        "uptime_s": (py::now() - app.started) as i64, "blaze": app.presence.blaze(), "matches": matches,
        "tunnel_games": app.tunnel.online_count(),
        "latency": app.telemetry.as_ref().and_then(|t| t.recent_quality()),
        "release": app.releases.latest("windows").1, "restart_at": app.restart.at(),
    })
}

fn discord_page(app: &App, status: u16, page: Vec<u8>, cookie: Option<&str>) -> Resp {
    let mut r = Resp::new(status, "text/html; charset=utf-8", page)
        .header("Cache-Control", "no-store")
        .header("Referrer-Policy", "no-referrer")
        .header("X-Frame-Options", "DENY")
        .header("Content-Security-Policy", "frame-ancestors 'none'");
    if let Some(cookie) = cookie {
        let secure = if app.discord.secure() { "; Secure" } else { "" };
        let age = if cookie.is_empty() { 0 } else { DISCORD_FLOW_TTL };
        r = r.header(
            "Set-Cookie",
            format!("{DISCORD_COOKIE}={cookie}; Path=/auth/discord; Max-Age={age}; HttpOnly; SameSite=Strict{secure}"),
        );
    }
    r
}

/// `main_server_dev`: (user id, username) on the main server of the dev signed in with `token`.
fn main_server_dev(main_url: &str, token: &str) -> Result<(i64, String)> {
    if token.is_empty() {
        return api(401, "not signed in on the main server");
    }
    let base = main_url.trim_end_matches('/');
    let agent = ureq::AgentBuilder::new().timeout(std::time::Duration::from_secs(5)).build();
    // Err(Some(code)): an HTTP error status; Err(None): anything else (unreachable, timed out).
    let get = |path: &str, want: u16| -> std::result::Result<Vec<u8>, Option<u16>> {
        let r = match agent.get(&format!("{base}{path}")).set("Authorization", &format!("Bearer {token}")).call() {
            Ok(r) => r,
            Err(ureq::Error::Status(code, _)) => return Err(Some(code)),
            Err(e) => {
                warn!("main server sign-in check failed: {e}");
                return Err(None);
            }
        };
        if r.status() != want {
            warn!("main server sign-in check failed: {path} answered {}", r.status());
            return Err(None);
        }
        let mut out = Vec::new();
        std::io::Read::read_to_end(&mut r.into_reader(), &mut out).map_err(|_| None)?;
        Ok(out)
    };
    let me = match get("/api/auth/dev", 204).and_then(|_| get("/api/me", 200)) {
        Ok(raw) => raw,
        Err(Some(401)) => return api(401, "not signed in on the main server; sign in there again"),
        Err(Some(403)) => return api(403, "developers only"),
        Err(Some(code)) => return api(502, format!("the main server answered {code}")),
        Err(None) => return api(502, "can't check the sign-in with the main server"),
    };
    let parsed = crate::pyjson::loads(&me).ok();
    let fields = parsed.as_ref().and_then(Value::as_object).and_then(|m| Some((m.get("user_id")?, m.get("username")?)));
    let Some((uid, name)) = fields else {
        warn!("main server sign-in check failed: not its answer");
        return api(502, "can't check the sign-in with the main server");
    };
    let name_ok = name.as_str().is_some_and(|n| (1..=32).contains(&n.len()) && n.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'_'));
    match (py::as_int(uid), name.as_str()) {
        (Some(uid), Some(name)) if name_ok => Ok((uid, name.to_string())),
        _ => api(502, "the main server's answer made no sense"),
    }
}

/// `tunnel_lookup`: a tunnel process's lookup (--role tunnel, tunnelsplit.ApiLink). None is
/// Python's KeyError/TypeError/ValueError ("bad lookup").
fn tunnel_lookup(app: &App, b: &Map<String, Value>) -> Result<Option<Value>> {
    let int = |k: &str| b.get(k).and_then(py::int);
    let id = |v: i128| -> Result<i64> { i64::try_from(v).or_else(|_| internal("Python int too large to convert to SQLite INTEGER")) };
    Ok(Some(match b.get("op").and_then(Value::as_str) {
        Some("ticket") => {
            let Some(ticket) = b.get("ticket") else { return Ok(None) };
            let ip = b.get("ip").map(py::str_of).unwrap_or_default();
            let info = app.accounts.ticket_info(&py::str_of(ticket), &ip)?;
            json!({"user": info.map(|(uid, name, version, platform)| {
                let xuid = app.accounts.xuid(&name);
                json!({"id": uid, "username": name, "version": version, "platform": platform, "xuid": xuid})
            })})
        }
        Some("friends") => {
            let Some(uid) = int("user_id") else { return Ok(None) };
            let names = app.friends.listing(id(uid)?)?.friends;
            json!({"friends": names.iter().map(|n| json!({"username": n, "xuid": app.accounts.xuid(n)})).collect::<Vec<_>>()})
        }
        Some("user_for_xuid") => {
            let Some(x) = int("xuid") else { return Ok(None) };
            let user = match u64::try_from(x) {
                Ok(x) => app.friends.user_for_xuid(x)?,
                Err(_) => None,
            };
            json!({"user": user.map(|(uid, name)| json!({"id": uid, "username": name}))})
        }
        Some("are_friends") => {
            let (Some(a), Some(c)) = (int("a"), int("b")) else { return Ok(None) };
            json!({"friends": app.friends.are_friends(id(a)?, id(c)?)?})
        }
        Some("league_mates") => match &app.gmc {
            None => json!({"mates": false}),
            Some(gmc) => {
                let (Some(a), Some(c)) = (int("a"), int("b")) else { return Ok(None) };
                json!({"mates": gmc.league_mates(a, c)})
            }
        },
        Some("note_invite") => match &app.gmc {
            None => json!({"leagues": []}),
            Some(gmc) => {
                let (Some(s), Some(i), Some(t)) = (int("sender"), int("invitee"), b.get("text")) else { return Ok(None) };
                json!({"leagues": gmc.note_invite(s, i, &py::str_of(t))})
            }
        },
        Some("presence") => json!({
            "presence": app.presence.snapshot(),
            "voice_muted": app.moderation.voice_muted_ids(),
            "releases": {"windows": app.releases.latest("windows").1, "linux": app.releases.latest("linux").1},
        }),
        _ => return Ok(None),
    }))
}

/// `_dispatch`: the answer to one request.
pub async fn dispatch(app: &App, req: &crate::http::Request, body: &mut BodyReader<'_>) -> Resp {
    app.caches.note(&req.method, &req.path);
    match route(app, req, body).await {
        Ok(r) => r,
        Err(Error::Abort) => Resp::error(Error::Abort),
        // A body that can't be read (bad Content-Length or chunk) gives its 400 as the answer.
        Err(e) => match body.drain().await {
            Ok(None) => Resp::error(e),
            Ok(Some(refused)) | Err(refused) => Resp::error(refused),
        },
    }
}

/// `str(x or "")`
fn str_or_empty(v: &Value) -> String {
    if py::truthy(v) { py::str_of(v) } else { String::new() }
}

async fn route(app: &App, req: &crate::http::Request, body: &mut BodyReader<'_>) -> Result<Resp> {
    let m = req.method.as_str();
    let path = req.path.as_str();
    let (get_, post) = (m == "GET", m == "POST");
    let query = || py::parse_qsl(&py::query_of(&req.target));

    if let Some(gmc) = app.gmc.as_ref().filter(|_| path.starts_with("/nhl16_hm/")) {
        let ip = ip(req);
        return gmc.serve(req, body, &ip, conn(req, &ip).as_deref()).await;
    }
    if post && path == "/api/register" {
        let b = body_json(body).await?;
        app.moderation.check_machine(&hwid(req), app.require_hwid)?; // no new account on a banned machine
        let ip = ip(req);
        let token = tokio::task::block_in_place(|| app.accounts.register(get(&b, "username"), get(&b, "password"), &ip))?;
        let uid = admit(app, req, &token, false)?;
        events::account_created(&app.accounts, uid, &get_str(&b, "username", ""), "password", &ip);
        return ok(json!({"token": token, "username": b.get("username")}));
    }
    if post && path == "/api/login" {
        let b = body_json(body).await?;
        let ip = ip(req);
        let (token, name) = tokio::task::block_in_place(|| app.accounts.login(get(&b, "username"), get(&b, "password"), &ip))?;
        let uid = admit(app, req, &token, true)?;
        let id_name = app.accounts.name_info(uid)?.remove("id_name");
        return ok(json!({"token": token, "username": name, "id_name": id_name}));
    }
    if get_ && path == "/api/release" {
        let q = query();
        let platform = if q.get("platform").map(String::as_str) == Some("linux") { "linux" } else { "windows" };
        let version = json!(q.get("version").cloned().unwrap_or_default());
        let required = app.releases.required(&version, &json!(platform));
        // The player, when the game signs the request (online/client/profile/account.cpp FetchUpdateNotice).
        let name = if token(req).is_empty() {
            None
        } else {
            match app.accounts.authenticate(token(req)) {
                Ok((_, n)) => Some(n),
                Err(Error::Api(..)) => None,
                Err(e) => return Err(e),
            }
        };
        let update = name.as_ref().is_some_and(|n| {
            let lower = py::lower(n);
            app.presence.draining(n) || app.tunnel.outdated_users().iter().any(|o| py::lower(o) == lower)
        });
        let (title, notice) = app.restart.notice(required.as_deref(), update);
        return ok(json!({"latest": app.releases.latest(platform).1, "notice": notice, "title": title,
                         "restart_at": app.restart.at()}));
    }
    if post && path == "/api/game-ticket" {
        let b = body_json(body).await?;
        let (uid, name) = user(app, req)?;
        app.moderation.admit(uid, &hwid(req), app.require_hwid)?;
        if let Err(e) = app.releases.check(get(&b, "version"), get(&b, "platform")) {
            info!(
                "{name}: no game ticket for RinkSide {} ({}), a newer release is out",
                get_str(&b, "version", "(no version)"),
                get_str(&b, "platform", "?")
            );
            return Err(e);
        }
        let ticket = app.accounts.new_game_ticket(uid, get(&b, "version"), get(&b, "platform"))?;
        events::online_sign_in(&app.accounts, uid, &name, get(&b, "version"), get(&b, "platform"));
        return ok(json!({"ticket": ticket}));
    }
    if get_ && path == "/api/server/verify" {
        server_key(app, req)?;
        let q = query();
        let Some(xuid) = py::int_str(q.get("xuid").map(String::as_str).unwrap_or("0")) else {
            return api(400, "xuid must be a number");
        };
        let ip = q.get("ip").cloned().unwrap_or_default();
        let mut name = u64::try_from(xuid).ok().and_then(|x| app.tunnel.verify(x, &ip));
        if let Some(n) = name.as_ref().filter(|n| app.moderation.banned_names().contains(&py::lower(n))) {
            info!("{n}: Blaze sign-in refused, the account is banned");
            name = None;
        }
        return ok(json!({"verified": name.is_some(), "username": name}));
    }
    if post && path == "/api/server/peer-probe" {
        let b = body_json(body).await?; // read first: a reply before the body resets the connection
        server_key(app, req)?;
        let (Some(a), Some(c)) = (b.get("a").and_then(py::int), b.get("b").and_then(py::int)) else {
            return api(400, "a and b must be XUIDs");
        };
        let (Ok(a), Ok(c)) = (u64::try_from(a), u64::try_from(c)) else { return api(400, "a and b must be XUIDs") };
        let tunnel = app.tunnel.clone();
        return ok(crate::tunnelsplit::blocking(move || tunnel.peer_probe(a, c)));
    }
    if get_ && path == "/api/server/name" {
        server_key(app, req)?;
        let Some(xuid) = py::int_str(query().get("xuid").map(String::as_str).unwrap_or("0")) else {
            return api(400, "xuid must be a number");
        };
        let user = match u64::try_from(xuid) {
            Ok(x) => app.friends.user_for_xuid(x)?,
            Err(_) => None,
        };
        return ok(json!({"username": user.map(|u| u.1)}));
    }
    if post && path == "/api/logout" {
        body_json(body).await?;
        app.accounts.logout(token(req))?;
        return ok(json!({"status": "signed out"}));
    }
    if post && path == "/api/password" {
        let b = body_json(body).await?;
        let (uid, _) = user(app, req)?;
        let reset = py::truthy(get(&b, "reset"));
        let reset_key = get_str(&b, "reset", "");
        if reset && !app.discord.take_reset(&reset_key, uid, false) {
            return api(403, "this password reset expired; sign in with Discord again");
        }
        let token = tokio::task::block_in_place(|| {
            app.accounts.change_password(uid, get(&b, "password"), get(&b, "new_password"), reset)
        })?;
        if reset {
            // spent only once the new password is in (a too-short one can be retried)
            app.discord.take_reset(&reset_key, uid, true);
        }
        return ok(json!({"token": token}));
    }
    if get_ && path == "/api/me" {
        let (uid, name) = user(app, req)?;
        app.pictures.poke(uid); // RinkSide opened: keep the Discord picture current
        let mut out = Map::new();
        out.insert("user_id".into(), json!(uid));
        out.insert("username".into(), json!(name));
        out.extend(app.accounts.discord_info(uid)?);
        out.extend(app.accounts.name_info(uid)?);
        out.insert("admin".into(), json!(app.admin.is_admin(uid)?));
        return ok(obj(out));
    }
    if get_ && (path == "/api/auth/dev" || path == "/api/staging") {
        let (uid, _) = user(app, req)?;
        if app.accounts.role(uid)? != "dev" {
            return api(403, "developers only");
        }
        if path == "/api/auth/dev" {
            return Ok(Resp::empty(204));
        }
        return match &app.staging_url {
            None => api(404, "no staging server"),
            Some(url) => ok(json!({"url": url})),
        };
    }
    if post && path == "/api/auth/main" {
        if let Some(main_url) = &app.main_server_url {
            let b = body_json(body).await?;
            let token = str_or_empty(get(&b, "token"));
            let (main_id, name) = tokio::task::block_in_place(|| main_server_dev(main_url, &token))?;
            let uid = tokio::task::block_in_place(|| app.accounts.link_main(main_id, &name))?;
            let token = app.accounts.new_session(uid)?;
            admit(app, req, &token, false)?;
            info!("{name} signed in to staging with their main-server session");
            return ok(json!({"token": token, "username": name}));
        }
    }
    if post && path == "/api/account/username" {
        let (uid, old_name) = user(app, req)?;
        let b = body_json(body).await?;
        let out = app.accounts.rename(uid, &get_str(&b, "username", ""))?;
        let new_name = out["username"].as_str().unwrap_or("").to_string();
        app.tunnel.renamed(uid, &new_name);
        app.friends.forget_names();
        app.otp_lines.sign_out(&old_name);
        return ok(obj(out));
    }
    if post && path == "/api/discord/interactions" {
        let sig = req.header_or_empty("X-Signature-Ed25519").to_string();
        let ts = req.header_or_empty("X-Signature-Timestamp").to_string();
        let raw = body.raw_body(65536).await?;
        let (status, answer) = app.bot.handle(&crate::discordbot_local::LocalBotData(app), &sig, &ts, &raw);
        return Ok(Resp::json(status, &answer));
    }
    if get_ && path == "/api/discord/app" {
        return Ok(if app.discord.client_id().is_empty() {
            Resp::json(404, &json!({"error": "no Discord application"}))
        } else {
            Resp::json(200, &json!({"client_id": app.discord.client_id()}))
        });
    }
    if post && path == "/api/discord/start" {
        let b = body_json(body).await?;
        let uid = if get(&b, "mode") == "link" { Some(user(app, req)?.0) } else { None };
        let mode = b.get("mode").cloned().unwrap_or(json!("login"));
        return ok(app.discord.start(&mode, uid, &ip(req))?);
    }
    if post && path == "/api/discord/poll" {
        let b = body_json(body).await?;
        let out = app.discord.poll(&get_str(&b, "poll", ""))?;
        if let Some(token) = out.get("token").filter(|t| py::truthy(t)) {
            admit(app, req, &py::str_of(token), false)?;
        }
        return ok(out);
    }
    if post && path == "/api/discord/unlink" {
        body_json(body).await?;
        let (uid, name) = user(app, req)?;
        let was = events::linked_discord(&app.accounts, uid);
        app.accounts.unlink_discord(uid)?;
        if was.is_some() {
            events::discord_link(&app.accounts, uid, &name, false, was);
        }
        let mut out = Map::new();
        out.insert("status".into(), json!("unlinked"));
        out.extend(app.accounts.discord_info(uid)?);
        return ok(obj(out));
    }
    if get_ && path == "/auth/discord" {
        let (status, page, cookie) = tokio::task::block_in_place(|| app.discord.callback(&query()));
        return Ok(discord_page(app, status, page, cookie.as_deref()));
    }
    if post && path == "/auth/discord" {
        let raw = body.raw_body(2048).await?;
        let form = py::parse_qsl(&String::from_utf8_lossy(&raw));
        let cookie = discord_cookie(req.header_or_empty("Cookie"));
        let (status, page) = tokio::task::block_in_place(|| {
            app.discord.confirm(
                form.get("state").map(String::as_str).unwrap_or(""),
                form.get("answer").map(String::as_str).unwrap_or(""),
                &cookie,
            )
        });
        return Ok(discord_page(app, status, page, if status != 403 { Some("") } else { None }));
    }
    if get_ && path == "/api/modes" {
        return ok(json!({"modes": MODES}));
    }
    if path.starts_with("/api/matches/") && get_ {
        return ok(obj(app.records.match_info(path.split('/').nth(3).unwrap_or(""))?));
    }
    if get_ && path == "/api/leaderboard" {
        let q = query();
        let mode = q.get("mode").map(String::as_str).unwrap_or(RANKED_MODES[0]);
        if !MODES.contains(&mode) {
            return api(400, "unknown mode");
        }
        let Some(limit) = py::int_str(q.get("limit").map(String::as_str).unwrap_or("50")) else {
            return api(400, "limit must be a number");
        };
        let Some(period) = crate::leaders::period(q.get("period").map(String::as_str)) else {
            return api(400, "period must be all, month or week");
        };
        if period.is_empty() {
            return ok(json!({"mode": mode, "players": app.records.leaderboard(mode, limit)?, "placement_games": PLACEMENT_GAMES}));
        }
        if !RANKED_MODES.contains(&mode) {
            return api(400, "only ranked games have weekly and monthly boards");
        }
        return ok(json!({"mode": mode, "period": period, "players": app.records.ranked_period(period, limit)?}));
    }
    if get_ && path == "/api/leaders" {
        return ok(json!({"leaders": app.leaders.listing(&app.records)?}));
    }
    if get_ && path == "/api/eashl/players" {
        let q = query();
        let Some(period) = crate::leaders::period(q.get("period").map(String::as_str)) else {
            return api(400, "period must be all, month or week");
        };
        let board = q.get("board").map(String::as_str).unwrap_or("");
        return match tokio::task::block_in_place(|| app.leaders.eashl(period, board)) {
            Some(b) => ok(b),
            None => api(503, "the EASHL player boards aren't available"),
        };
    }
    if let Some(what) = path.strip_prefix("/api/hut/").filter(|_| get_) {
        return tokio::task::block_in_place(|| app.hut_site.page(what, req.header_or_empty("If-None-Match")));
    }
    if let Some(what) = path.strip_prefix("/api/hut/").filter(|w| post && crate::hut_site::OWN.contains(w)) {
        let b = body_json(body).await?;
        let (uid, name) = user(app, req)?;
        if !crate::hut_site::READS.contains(&what) {
            let key = uid.to_string();
            if app.hut_site.actions.wait(&key) > 0 {
                return api(429, "Slow down a little, then try again.");
            }
            app.hut_site.actions.add(&key);
        }
        let xuid = app.accounts.xuid(&name);
        return Ok(Resp::json(200, &tokio::task::block_in_place(|| app.hut_site.own(what, xuid, &b))?));
    }
    if get_ && path == "/api/eashl" {
        return ok(app.records.eashl()?);
    }
    if post && path == "/api/server/club-game" {
        let b = body_json(body).await?;
        server_key(app, req)?;
        return server_post(app, req, || {
            app.records.server_club_game(
                &get_str(&b, "game_id", ""),
                get(&b, "home"),
                get(&b, "away"),
                b.get("overtime").is_some_and(py::truthy),
            )
        });
    }
    if get_ && path == "/api/players" {
        return Ok(Resp::json_raw(200, listings::players_json(app)?));
    }
    if get_ && path == "/api/summary" {
        let mut out = app.records.summary()?;
        out.insert("online".into(), json!(app.tunnel.online_count()));
        out.insert("players_online".into(), json!(listings::online_names(app).1.len()));
        return ok(obj(out));
    }
    if get_ && path == "/api/results" {
        return ok(tokio::task::block_in_place(|| crate::results::recent(app))?);
    }
    if get_ && path == "/api/status" {
        return ok(status_json(app));
    }
    if post && path == "/api/activity" {
        let (_, name) = user(app, req)?;
        let b = body_json(body).await?;
        app.presence.activity(&name, &b)?;
        return ok(json!({}));
    }
    if post && path == "/api/live" {
        let (_, name) = user(app, req)?;
        let b = body_json(body).await?;
        let board = app.presence.live(&name, &b)?;
        if let Some(t) = &app.telemetry {
            t.board(&name, &board);
        }
        return ok(json!({}));
    }
    if get_ && path == "/api/lobbies" {
        return Ok(Resp::json_raw(200, listings::lobbies_raw(app)?));
    }
    if post && path == "/api/spectate" {
        let b = body_json(body).await?;
        let (uid, name) = user(app, req)?;
        return watch(app, uid, &name, &b).await;
    }
    if post && path == "/api/join" {
        let b = body_json(body).await?;
        let (uid, name) = user(app, req)?;
        return join(app, uid, &name, &b).await;
    }
    if get_ && path == "/api/spectate/pending" {
        let (uid, _) = user(app, req)?;
        // ?wait=N: held up to N (<= SPECTATE_HOLD) seconds until a Watch comes.
        let wait = query().get("wait").cloned().unwrap_or_else(|| "0".into());
        let wait = if py::isdigit(&wait) { wait.parse::<u64>().unwrap_or(u64::MAX).min(SPECTATE_HOLD) } else { 0 };
        return Ok(match app.remote.pending(uid, wait).await {
            None => Resp::empty(204),
            Some(p) => Resp::json(200, &p),
        });
    }
    if post && path == "/api/spectate/ack" {
        let b = body_json(body).await?;
        let (uid, _) = user(app, req)?;
        let Some(result) = get(&b, "result").as_str().filter(|r| SPECTATE_RESULTS.contains(r)) else {
            return api(400, "result must be joined, busy, not_online or failed");
        };
        if !app.remote.ack(uid, &get_str(&b, "id", ""), result) {
            return api(404, "no such request");
        }
        return ok(json!({}));
    }
    if get_ && path == "/api/spectate/status" {
        let (uid, _) = user(app, req)?;
        return ok(app.remote.status(uid));
    }
    // /api/rink/<gameId> (POST) and /api/rink/<gameId>/stream (GET) match only with the rink on.
    let rink_id = path.strip_prefix("/api/rink/").filter(|_| app.rink.enabled());
    if let Some(id) = rink_id.filter(|id| post && !id.is_empty() && !id.contains('/')) {
        let raw = body.raw_body(RINK_MAX_BODY).await?; // read first: a reply before the body resets the connection
        if !app.rink.check_key(req.header_or_empty("X-Rink-Key")) {
            return api(403, "bad rink key");
        }
        return match app.rink.ingest(id, &raw) {
            Ok(n) => ok(json!({"samples": n})),
            Err((status, message)) => api(status, message),
        };
    }
    if let Some(id) = rink_id.and_then(|r| r.strip_suffix("/stream")).filter(|id| get_ && !id.is_empty() && !id.contains('/')) {
        if !app.rink.live(id) {
            return api(404, "no rink for that game");
        }
        // A cap per viewer address as well as in all.
        let Some(stream) = app.rink.open_stream(&ip(req), id, app.observers.delay(id)) else {
            return api(503, "too many people are watching rinks; try again in a minute");
        };
        return Ok(Resp {
            status: 200,
            headers: vec![("Content-Type", "text/event-stream".into()), ("Cache-Control", "no-cache".into()),
                          ("X-Accel-Buffering", "no".into())],
            body: crate::http::Body::Stream(Box::new(stream)),
        });
    }
    if get_ && path == "/api/online" {
        if !token(req).is_empty() {
            // RinkSide's poll keeps its player online
            match user(app, req) {
                Ok(_) | Err(Error::Api(..)) => {}
                Err(e) => return Err(e),
            }
        }
        return Ok(Resp::json_raw(200, listings::online_raw(app)?));
    }
    if get_ && path.starts_with("/api/players/") {
        let parts: Vec<String> = path["/api/players/".len()..].split('/').map(py::unquote).collect();
        return match parts.as_slice() {
            [name] => ok(obj(app.leaders.profile(&app.records, name)?)),
            [name, h] if h == "history" => ok(app.records.rating_history(name)?),
            [name, l] if l == "last-ranked" => match app.records.last_ranked(name)? {
                None => api(404, "no ranked games yet"),
                Some(last) => ok(last),
            },
            [a, vs, b] if vs == "vs" => ok(app.records.head_to_head(a, b)?),
            // The in-game lobby player card: the Team Play line (OtpLines).
            [name, o] if o == "otp" => match tokio::task::block_in_place(|| app.otp_lines.line(name, query().get("fresh").map(String::as_str) == Some("1"))) {
                Err((status, message)) => api(status, message),
                Ok(None) => api(404, "unknown player"),
                Ok(Some(line)) => ok(line),
            },
            _ => api(404, "not found"),
        };
    }
    if path == "/api/name-colors" && (get_ || post) {
        use crate::name_color::{listing, unlocked};
        let (uid, name) = user(app, req)?;
        let st = app.records.standing(uid)?;
        let places = app.leaders.places(&app.records, &name)?;
        if post {
            let b = body_json(body).await?;
            let id = b.get("id").and_then(Value::as_str).unwrap_or("");
            match unlocked(id, &st, &places) {
                None => return api(400, "no such name color"),
                Some(false) => return api(403, "that name color is locked"),
                Some(true) => app.accounts.set_name_color(uid, id)?,
            }
            return ok(json!({"equipped": id}));
        }
        // What "auto" is now: the place's, else the role's, else the rank's.
        let auto = match places.first() {
            Some(p) => p.tag(),
            None => crate::records::name_tag(st.rank, st.role_style)?,
        };
        return ok(listing(&st, &places, &auto)?);
    }
    if path == "/api/card-backgrounds/secret" && post {
        let (_, name) = user(app, req)?;
        let b = body_json(body).await?;
        let Some(bg) = b.get("code").and_then(Value::as_str).and_then(crate::card_bg::secret) else {
            return api(404, "nothing here");
        };
        app.accounts.grant_card(&name, bg, true)?;
        info!("card secret: {name} unlocked {bg}");
        return ok(json!({"unlocked": bg}));
    }
    if path == "/api/card-backgrounds/redeem" && post {
        let (uid, name) = user(app, req)?;
        // Fresh: the game that earned it may have just ended.
        let Ok(line) = tokio::task::block_in_place(|| app.otp_lines.line(&name, true)) else {
            return api(503, "your EASHL games can't be read right now");
        };
        let (card, state) = app.accounts.redeem_card(uid, crate::card_bg::stat_of(line.as_ref(), "games"))?;
        info!("card redeem: {name} got {card}");
        return ok(json!({"unlocked": card, "redeem": state}));
    }
    if path == "/api/card-backgrounds" && (get_ || post) {
        use crate::card_bg::{find, redeem_state, stat_of, unlocked, CARD_BACKGROUNDS};
        let (uid, name) = user(app, req)?;
        let (equipped, grants) = app.accounts.card_state(uid)?;
        let line = tokio::task::block_in_place(|| app.otp_lines.line(&name, query().get("fresh").map(String::as_str) == Some("1"))).ok().flatten();
        if post {
            let b = body_json(body).await?;
            let Some(bg) = b.get("id").and_then(Value::as_str).filter(|id| find(id).is_some()) else {
                return api(400, "no such card background");
            };
            let stat = find(bg).map(|(s, _)| s).unwrap_or("");
            if !unlocked(bg, line.as_ref(), &grants) {
                if line.is_none() && !matches!(stat, "" | "granted" | "secret" | "random") {
                    return api(503, "your EASHL line can't be read right now");
                }
                return api(403, "that card background is locked");
            }
            app.accounts.set_card_bg(uid, bg)?;
            return ok(json!({"equipped": bg}));
        }
        let list: Vec<Value> = CARD_BACKGROUNDS
            .iter()
            .filter(|(id, stat, _)| *stat != "secret" || grants.contains(*id))
            .map(|(id, stat, need)| {
                let progress = match *stat {
                    "" => 0,
                    "granted" | "random" => grants.contains(*id) as i64,
                    s => stat_of(line.as_ref(), s),
                };
                json!({"id": id, "stat": stat, "need": need, "progress": progress, "granted": grants.contains(*id),
                       "unlocked": unlocked(id, line.as_ref(), &grants)})
            })
            .collect();
        let redeem = redeem_state(stat_of(line.as_ref(), "games"), app.accounts.card_redeems(uid)?, &grants);
        return ok(json!({"equipped": equipped, "line": line.is_some(), "backgrounds": list, "redeem": redeem}));
    }
    if path == "/api/friends" && (get_ || post) {
        let (uid, _) = user(app, req)?;
        if post {
            let b = body_json(body).await?;
            return ok(json!({"status": app.friends.request(uid, &get_str(&b, "username", ""))?}));
        }
        let listing = app.friends.listing(uid)?;
        let mut everyone = listing.friends.clone();
        everyone.extend(listing.incoming.iter().cloned());
        everyone.extend(listing.outgoing.iter().cloned());
        let pics = app.accounts.avatars(&everyone)?;
        let seen: std::collections::HashSet<String> = app.accounts.seen_recently().iter().map(|n| py::lower(n)).collect();
        let friends: Vec<Value> = listing
            .friends
            .iter()
            .map(|n| {
                json!({"username": n, "online": app.tunnel.online(app.accounts.xuid(n)),
                       "status": listings::status_now(app, n, &seen), "avatar": pics.get(&py::lower(n)).cloned().unwrap_or_default()})
            })
            .collect();
        let mut avatars = Map::new();
        for n in listing.incoming.iter().chain(&listing.outgoing) {
            if let Some(p) = pics.get(&py::lower(n)) {
                avatars.insert(n.clone(), json!(p));
            }
        }
        return ok(json!({"friends": friends, "incoming": listing.incoming, "outgoing": listing.outgoing, "avatars": avatars}));
    }
    if path.starts_with("/api/friends/") && m == "DELETE" {
        let (uid, _) = user(app, req)?;
        app.friends.remove(uid, &py::unquote(&path["/api/friends/".len()..]))?;
        return ok(json!({"status": "removed"}));
    }
    if path == "/api/chat" && get_ {
        let (_, name) = user(app, req)?;
        let q = query();
        let Some(last) = py::int_str(q.get("after").map(String::as_str).unwrap_or("0")) else {
            return api(400, "after must be a number");
        };
        // ?game=<Blaze game id>: that game's post-game room, its players only.
        return match q.get("game").filter(|g| !g.is_empty()) {
            Some(game) => ok(app.chat.game_after(game, &name, last)?),
            None => ok(app.chat.after(last)),
        };
    }
    if path == "/api/chat" && post {
        let b = body_json(body).await?;
        let (uid, name) = user(app, req)?;
        if let Some(refusal) = app.moderation.chat_refusal(uid)? {
            if let Error::Api(_, why) = &refusal {
                events::global_chat(&app.accounts, uid, &name, get(&b, "text"), Some(why));
            }
            return Err(refusal);
        }
        let game = get(&b, "game");
        if py::truthy(game) {
            // A post-game room's line: not the global room's, not to the webhook.
            let text = app.chat.accept(&name, get(&b, "text"))?;
            return ok(json!({"id": app.chat.game_post(&py::str_of(game), &name, &text)?}));
        }
        let id = app.chat.post(&name, get(&b, "text"))?;
        events::global_chat(&app.accounts, uid, &name, get(&b, "text"), None);
        return ok(json!({"id": id}));
    }
    if path == "/api/gmc/roster" && matches!(m, "GET" | "POST" | "DELETE") {
        return gmc_roster(app, req, body, query().get("name").map_or("", String::as_str)).await;
    }
    if path == "/api/gmc/leagues" && get_ {
        return gmc_leagues(app, req, None);
    }
    if m == "DELETE" && path.starts_with("/api/gmc/leagues/") {
        return gmc_leagues(app, req, Some(&path["/api/gmc/leagues/".len()..]));
    }
    if post && (path == "/api/reports" || path == "/api/desync") {
        let report = path == "/api/reports";
        let n = body.length()?;
        if n > MAX_REPORT {
            return Err(body.too_large(if report { "log too large" } else { "trace too large" }, n).await);
        }
        let data = body.read(n).await?; // before any refusal: a reply first resets the connection
        let (_, username) = uploader(app, req, if report { "reports" } else { "desync" })?;
        if report {
            let name = files::save_upload(&app.reports_dir, &username, "log", &data)?;
            info!("report {name} ({} bytes)", data.len());
            events::upload(&app.accounts, &username, "Problem report", &name, data.len());
            return ok(json!({"report": name}));
        }
        if !data.starts_with(b"NHLDSY") {
            return api(400, "not a sync trace");
        }
        let name = files::save_upload(&app.reports_dir.join("desync"), &username, "bin", &data)?;
        info!("desync trace {name} ({} bytes)", data.len());
        events::upload(&app.accounts, &username, "Desync trace", &name, data.len());
        return ok(json!({"trace": name}));
    }
    if post && path == "/api/netstats" {
        if let Some(t) = &app.telemetry {
            let raw = body.raw_body(MAX_NETSTATS).await?;
            let b = if raw.is_empty() { Ok(json!({})) } else { crate::pyjson::loads(&raw) };
            let Ok(b) = b else { return api(400, "invalid JSON") };
            let (uid, _) = uploader(app, req, "netstats")?;
            match b.as_object() {
                Some(b) if t.netstats(uid, b) => return ok(json!({})),
                _ => return api(400, "expected an object of numbers"),
            }
        }
    }
    if post && path == "/api/server/telemetry" {
        if let Some(t) = &app.telemetry {
            let raw = body.raw_body(t.max_body()).await?; // read first: a reply before the body resets the connection
            server_key(app, req)?;
            let ip = ip(req);
            let wait = app.telemetry_posts.wait(&ip);
            if wait > 0 {
                return Err(too_many(wait));
            }
            app.telemetry_posts.add(&ip);
            let (accepted, rejected) = t.ingest(&raw);
            return ok(json!({"accepted": accepted, "rejected": rejected}));
        }
    }
    if post && path.starts_with("/api/ticklog/") && !path["/api/ticklog/".len()..].contains('/') && path.len() > "/api/ticklog/".len() {
        if let Some(t) = &app.ticklogs {
            let raw = body.raw_body(t.max_chunk()).await?;
            let offset = query().get("offset").cloned().unwrap_or_default();
            let offset = if py::isdigit(&offset) { offset.parse().unwrap_or(-1) } else { -1 };
            let (status, answer) = t.append(
                req.header_or_empty("X-Node"),
                req.header_or_empty("X-Node-Mac"),
                &path["/api/ticklog/".len()..],
                offset,
                &raw,
            );
            return Ok(Resp::json(status, &answer));
        }
    }
    if get_ && path == "/api/server/telemetry" {
        if let Some(t) = &app.telemetry {
            server_key(app, req)?;
            return ok(t.admin());
        }
    }
    if post && path == "/api/server/results" {
        let b = body_json(body).await?; // read first: a reply before the body resets the connection
        server_key(app, req)?;
        return server_post(app, req, || {
            let (id, mode, host, guest) = (get_str(&b, "match_id", ""), b.get("mode").unwrap_or(&json!("")).clone(), get_str(&b, "host", ""), get_str(&b, "guest", ""));
            let status = app.records.server_result(&id, &mode, &host, &guest, get(&b, "host_score"), get(&b, "guest_score"))?;
            if status == "confirmed" {
                // Not a retry's "already recorded" or a "no account" (Blaze's result queue resends).
                events::result(&app.accounts, &app.presence, &id, &mode, &host, &guest, get(&b, "host_score"), get(&b, "guest_score"));
            }
            Ok(status)
        });
    }
    if post && path == "/api/server/tunnel" {
        let b = body_json(body).await?;
        server_key(app, req)?;
        return match tunnel_lookup(app, &b)? {
            Some(v) => ok(v),
            None => api(400, "bad lookup"),
        };
    }
    if post && path == "/api/server/presence" {
        let b = body_json_within(body, MAX_PRESENCE).await?;
        server_key(app, req)?;
        let header = req.header_or_empty("X-Blaze-Slot");
        let slot = if !header.is_empty() { header.to_string() } else { str_or_empty(get(&b, "slot")) };
        let slot = py::cut(&slot, 16);
        let count = app.presence.update(get(&b, "players"), get(&b, "rooms"), get(&b, "games"), slot, get(&b, "draining") == &json!(true))?;
        app.chat.note_games(get(&b, "games"));
        for notice in [app.releases.announcement(), app.restart.announcement()].into_iter().flatten() {
            app.chat.announce(&notice);
        }
        let outdated: Vec<String> = app.tunnel.outdated_users().iter().map(|n| py::lower(n)).collect();
        // Bans and chat mutes for Blaze: no game chat from these; the banned are signed out once
        // out of a game (online/blazeserver/Presence.cs).
        return ok(json!({"players": count, "outdated": outdated, "chat_muted": app.moderation.chat_muted_names(),
                         "banned": app.moderation.banned_names(), "boards": app.presence.boards()}));
    }
    if post && path == "/api/server/forfeit" {
        let b = body_json(body).await?;
        server_key(app, req)?;
        let (quitter, opponent) = (get_str(&b, "quitter", ""), get_str(&b, "opponent", ""));
        return server_post(app, req, || {
            let status = app.records.server_forfeit(
                &get_str(&b, "match_id", ""),
                b.get("mode").unwrap_or(&json!("")),
                &quitter,
                &opponent,
                get(&b, "elapsed"),
                get(&b, "no_forfeit") == &json!(true),
                app.presence.forfeit_score(&opponent, &quitter),
            )?;
            if status == "forfeit" || status == "voided" {
                events::forfeit(
                    &app.accounts,
                    &app.presence,
                    &get_str(&b, "match_id", ""),
                    b.get("mode").unwrap_or(&json!("")),
                    &quitter,
                    &opponent,
                    get(&b, "elapsed"),
                    status == "voided",
                );
            }
            Ok(status)
        });
    }
    if post && path == "/api/server/events" {
        // Blaze's events for the Discord webhook (documentation/servers/discord-webhook.md).
        let raw = body.raw_body(MAX_EVENTS_BODY).await?; // read first: a reply before the body resets the connection
        server_key(app, req)?;
        let Ok(b) = crate::pyjson::loads(&raw) else { return api(400, "invalid JSON") };
        let Some(list) = b.get("events").and_then(Value::as_array) else { return api(400, "expected {\"events\": [...]}") };
        let list = list.clone();
        let (accounts, presence) = (app.accounts.clone(), app.presence.clone());
        // The Discord lookups read the database: off the async threads.
        let accepted = tokio::task::block_in_place(|| list.iter().filter(|e| events::blaze_event(&accounts, &presence, e)).count());
        return ok(json!({"accepted": accepted}));
    }
    if get_ {
        if let Some(name) = path.strip_prefix("/player/").filter(|n| !n.is_empty() && !n.contains('/')) {
            return files::player_page(app, &py::unquote(name), req.header("Host"));
        }
        if let Some(name) = path.strip_prefix("/og/player/").and_then(|n| n.strip_suffix(".png")).filter(|n| !n.is_empty() && !n.contains('/')) {
            let raw = tokio::task::block_in_place(|| app.cards.png(&app.records, &app.leaders, &py::unquote(name)))?;
            return Ok(Resp::new(200, "image/png", raw).header("Cache-Control", "public, max-age=600"));
        }
        if let Some(name) = path.strip_prefix("/hut-picture/") {
            return match tokio::task::block_in_place(|| app.hut_pictures.get(name, &app.web_root)) {
                Some((file, mime)) => Ok(Resp::new(200, mime, file).header("Cache-Control", "public, max-age=86400")),
                None => api(404, "no such picture"),
            };
        }
        if path == "/rosters/latest.json" {
            if let Some(r) = files::rosters_info(app)? {
                return Ok(r);
            }
        }
        if path == "/rosters/latest.nhlpack" {
            if let Some(r) = files::rosters(app) {
                return Ok(r);
            }
        }
    }
    if let Some(rest) = path.strip_prefix("/api/admin/") {
        let (uid, name) = user(app, req)?;
        if !app.admin.is_admin(uid)? {
            return api(403, "admins only");
        }
        let b = if post { body_json(body).await? } else { Map::new() };
        let (status, answer) = app.admin.route(app, m, rest, &query(), &b, &name)?;
        return Ok(Resp::json(status, &answer));
    }
    if get_ {
        let inm = req.header_or_empty("If-None-Match");
        if path == "/admin" {
            if let Some(r) = files::static_file(app, "/admin.html", inm) {
                return Ok(r);
            }
        }
        // The HUT page: its script reads the rest of the address (/hut/auctions, /hut/team/<player>).
        if path == "/hut" || path.starts_with("/hut/") {
            if let Some(r) = files::static_file(app, "/hut.html", inm) {
                return Ok(r);
            }
        }
        if path == "/terms" || path == "/privacy" {
            if let Some(r) = files::static_file(app, &format!("{path}.html"), inm) {
                return Ok(r);
            }
        }
        if !path.starts_with("/api/") {
            if let Some(r) = files::static_file(app, path, inm) {
                return Ok(r);
            }
        }
    }
    api(404, "not found")
}

/// `http.cookies.SimpleCookie(header)["rs_discord"].value`, "" without one.
fn discord_cookie(header: &str) -> String {
    header
        .split(';')
        .filter_map(|p| p.split_once('='))
        .find(|(k, _)| k.trim() == DISCORD_COOKIE)
        .map(|(_, v)| v.trim().trim_matches('"').to_string())
        .unwrap_or_default()
}

impl BodyReader<'_> {
    /// `_drain`: reads a body no route read, so the answer isn't lost to a reset connection.
    /// Some(400) when the body can't be framed; Err when the connection broke.
    pub async fn drain(&mut self) -> Result<Option<Error>> {
        if !self.unread {
            return Ok(None);
        }
        match self.raw_body(MAX_DRAIN).await {
            Err(Error::Api(400, m)) => Ok(Some(Error::Api(400, m))),
            Ok(_) | Err(Error::Api(..)) => Ok(None),
            Err(_) => Err(Error::Abort),
        }
    }
}
