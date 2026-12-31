//! The response caches of make_handler (`lobbies_raw`, `players_raw`, `online_raw`) and what
//! they cache: `lobby_listing`, `online_listing`, `/api/players`; and `status_of`, a player's
//! display status.

use crate::error::Result;
use crate::handler::App;
use crate::py;
use crate::pyjson;
use bytes::Bytes;
use serde_json::{json, Map, Value};
use std::collections::HashSet;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant};

const LOBBIES_CACHE_TTL: Duration = Duration::from_secs(1);
const PLAYERS_CACHE_TTL: Duration = Duration::from_secs(5);
const PLAYERS_REBUILD_MIN: Duration = Duration::from_secs(1);
const ONLINE_CACHE_TTL: Duration = Duration::from_secs(2);

/// A cache floor, or none under --test-tuning (tests read right after their own writes).
pub fn floor(d: Duration) -> Duration {
    if crate::cli::test_tuning() { Duration::ZERO } else { d }
}
/// Posts that change what /api/lobbies shows: its cached answer is rebuilt after one of them.
pub const LOBBIES_INPUTS: &[&str] = &["/api/server/presence", "/api/live", "/api/server/telemetry"];

/// One account of /api/players: its JSON object without the closing brace, so each request
/// only appends the live status.
struct PlayerRow {
    lower: String,
    name: String,
    open: Vec<u8>,
}

#[derive(Default)]
pub struct Caches {
    /// posts to LOBBIES_INPUTS
    pub writes: AtomicU64,
    /// every other non-GET request (may change an account or a record)
    pub players_writes: AtomicU64,
    lobbies: Mutex<Option<(Instant, u64, Bytes)>>,
    players: Mutex<Option<(Instant, u64, Arc<Vec<PlayerRow>>)>>,
    online: Mutex<Option<(Instant, Bytes)>>,
}

impl Caches {
    pub fn note(&self, method: &str, path: &str) {
        if method == "POST" && LOBBIES_INPUTS.contains(&path) {
            self.writes.fetch_add(1, Ordering::Relaxed);
        } else if method != "GET" {
            self.players_writes.fetch_add(1, Ordering::Relaxed);
        }
    }
}

/// /api/lobbies, built at most once per LOBBIES_CACHE_TTL and sent as the same bytes to every
/// visitor; a post to one of LOBBIES_INPUTS starts a new build.
pub fn lobbies_raw(app: &App) -> Result<Bytes> {
    let mut c = app.caches.lobbies.lock().unwrap();
    let writes = app.caches.writes.load(Ordering::Relaxed);
    if let Some((at, seen, raw)) = c.as_ref() {
        if *seen == writes && at.elapsed() < LOBBIES_CACHE_TTL {
            return Ok(raw.clone());
        }
    }
    let raw = Bytes::from(pyjson::dumps(&lobby_listing(app)?));
    *c = Some((Instant::now(), writes, raw.clone()));
    Ok(raw)
}

/// /api/online, as /api/lobbies.
pub fn online_raw(app: &App) -> Result<Bytes> {
    let mut c = app.caches.online.lock().unwrap();
    if let Some((at, raw)) = c.as_ref() {
        if at.elapsed() < floor(ONLINE_CACHE_TTL) {
            return Ok(raw.clone());
        }
    }
    let raw = Bytes::from(pyjson::dumps(&online_listing(app)?));
    *c = Some((Instant::now(), raw.clone()));
    Ok(raw)
}

fn players_rows(app: &App) -> Result<Arc<Vec<PlayerRow>>> {
    let mut c = app.caches.players.lock().unwrap();
    let writes = app.caches.players_writes.load(Ordering::Relaxed);
    if let Some((at, seen, rows)) = c.as_ref() {
        let age = at.elapsed();
        if !(age >= PLAYERS_CACHE_TTL || (*seen != writes && age >= floor(PLAYERS_REBUILD_MIN))) {
            return Ok(rows.clone());
        }
    }
    let rows: Vec<PlayerRow> = app
        .records
        .players()?
        .into_iter()
        .map(|p| {
            let name = p["username"].as_str().unwrap_or("").to_string();
            let mut open = pyjson::dumps(&Value::Object(p));
            open.pop(); // the closing brace
            PlayerRow { lower: py::lower(&name), name, open }
        })
        .collect();
    let rows = Arc::new(rows);
    *c = Some((Instant::now(), writes, rows.clone()));
    Ok(rows)
}

/// GET /api/players: every account with its live status.
pub fn players_json(app: &App) -> Result<Vec<u8>> {
    let seen: HashSet<String> = app.accounts.seen_recently().iter().map(|n| py::lower(n)).collect();
    let playing: HashSet<String> = app.tunnel.online_users().iter().map(|n| py::lower(n)).collect();
    let rows = players_rows(app)?;
    let mut out = Vec::with_capacity(64 + rows.iter().map(|r| r.open.len() + 32).sum::<usize>());
    out.extend_from_slice(b"{\"players\": [");
    for (i, r) in rows.iter().enumerate() {
        if i > 0 {
            out.extend_from_slice(b", ");
        }
        out.extend_from_slice(&r.open);
        out.extend_from_slice(b", \"status\": ");
        let status = status_of(app, &r.name, playing.contains(&r.lower), seen.contains(&r.lower));
        pyjson::write(&mut out, &json!(status));
        out.push(b'}');
    }
    out.extend_from_slice(b"]}");
    Ok(out)
}

/// A player's status: the Blaze server's when signed in there, else "In menus" for a game
/// open through the tunnel, "In launcher" for RinkSide alone, None when offline.
pub fn status_of(app: &App, name: &str, game_open: bool, seen: bool) -> Option<String> {
    let status = app.presence.get(name).or_else(|| {
        if game_open {
            Some("In menus".into())
        } else if seen {
            Some("In launcher".into())
        } else {
            None
        }
    });
    // GM Connected runs in the game's menus and its games are Blaze games of no mode of ours.
    let gm_able = matches!(status.as_deref(), None | Some("In launcher" | "In menus" | "Playing Online" | "Lobby: Online"));
    if gm_able {
        if let Some(gmc) = &app.gmc {
            if gmc.in_league(app.accounts.xuid(name)) {
                return Some("Playing GM Connected".into());
            }
        }
    }
    status
}

/// `seen`: the lower-cased seen_recently(), built once per request.
pub fn status_now(app: &App, name: &str, seen: &HashSet<String>) -> Option<String> {
    let game_open = app.tunnel.online(app.accounts.xuid(name));
    status_of(app, name, game_open, seen.contains(&py::lower(name)))
}

/// (in a game through the tunnel, online): online is signed in recently or in a game.
pub fn online_names(app: &App) -> (HashSet<String>, HashSet<String>) {
    let playing: HashSet<String> = app.tunnel.online_users().into_iter().collect();
    let mut names: HashSet<String> = app.accounts.seen_recently().into_iter().collect();
    names.extend(playing.iter().cloned());
    (playing, names)
}

fn online_listing(app: &App) -> Result<Value> {
    let (playing, names) = online_names(app);
    let mut names: Vec<String> = names.into_iter().collect();
    names.sort(); // a set has no order; ties of the case-blind sort below stay deterministic
    py::sort_lower(&mut names);
    let pics = app.accounts.avatars(&names)?;
    let verified = app.accounts.verified_names(&names)?;
    let players: Vec<Value> = names
        .iter()
        .map(|n| {
            let lower = py::lower(n);
            json!({"username": n, "in_game": playing.contains(n), "avatar": pics.get(&lower).cloned().unwrap_or_default(),
                   "verified": verified.contains(&lower), "status": status_of(app, n, playing.contains(n), true)})
        })
        .collect();
    // The leaderboards' leaders, online or not, with the colour their names have on the game's menus.
    let leaders: Map<String, Value> = app.leaders.menu_tags(&app.records)?;
    let mut out = json!({"players": players, "in_game": app.tunnel.online_count()});
    if !leaders.is_empty() {
        out["leaders"] = Value::Object(leaders);
    }
    Ok(out)
}

/// The lobby rooms and who is in each, the games going on, and the queues.
fn lobby_listing(app: &App) -> Result<Value> {
    let rooms = app.presence.rooms();
    let mut games = app.presence.games();
    let mut everyone: Vec<String> = rooms.iter().flat_map(|r| r.members.iter().cloned()).collect();
    everyone.extend(games.iter().flat_map(|g| g.players.iter().cloned()));
    let pics = app.accounts.avatars(&everyone)?;
    let person = |n: &str| json!({"username": n, "avatar": pics.get(&py::lower(n)).cloned().unwrap_or_default()});
    let mut room_list = Vec::with_capacity(rooms.len());
    let mut members_total = 0;
    for r in &rooms {
        let mut members = r.members.clone();
        py::sort_lower(&mut members);
        members_total += members.len();
        let members: Vec<Value> = members
            .iter()
            .map(|m| {
                let mut p = person(m);
                p["status"] = json!(app.presence.get(m).unwrap_or_else(|| "In menus".into()));
                p
            })
            .collect();
        room_list.push(Value::Object(r.to_json(Value::Array(members))));
    }
    // Being played first, longest first; then the ones being set up.
    games.sort_by_key(|g| g.sort_key());
    let mut game_list = Vec::with_capacity(games.len());
    for g in &games {
        let score = if g.playing { app.presence.score_of(&g.players) } else { None };
        // Key order as Python's dict: the game's keys, then score, sides, quality, events,
        // watchable, watchers, rink.
        let mut m: Map<String, Value> = g.to_json(&person);
        if g.join["watch"] == true && app.presence.game_draining(&g.id) {
            m["join"]["watch"] = json!(false);
        }
        // Who's on which side, from the players' own scoreboards (newer games send it).
        let mut sides = app.presence.sides_of(&g.players, score.as_ref());
        // A game that sends no scoreboard leaves its player out: the lineup Blaze has places them.
        if score.is_some() && !g.seats.is_empty() {
            let (away, home) = sides.get_or_insert_with(Default::default);
            for p in &g.players {
                match g.seats.get(&py::lower(p)) {
                    Some((side, _)) if !away.contains(p) && !home.contains(p) => {
                        if side == "away" { away.push(p.clone()) } else { home.push(p.clone()) }
                    }
                    _ => {}
                }
            }
        }
        m.insert("score".into(), json!(score));
        if let Some((away, home)) = sides {
            let people = |names: &[String]| {
                let placed = |n: &String| {
                    let mut p = person(n);
                    let seat = || g.seats.get(&py::lower(n)).and_then(|s| s.1.clone());
                    if let Some(position) = app.presence.position_of(n).or_else(seat) {
                        p["position"] = json!(position);
                    }
                    p
                };
                names.iter().map(placed).collect::<Vec<Value>>()
            };
            m.insert("sides".into(), json!({"away": people(&away), "home": people(&home)}));
        }
        if let (Some(telemetry), Some(_)) = (&app.telemetry, &score) {
            // Telemetry is keyed by Blaze game id, the presence report's "id".
            let quality = if py::isdigit(&g.id) { g.id.parse().ok().and_then(|id| telemetry.quality(id)) } else { None };
            if let Some(q) = quality {
                m.insert("quality".into(), q);
            }
            let events = telemetry.events(&g.players, crate::presence::LIVE_SCORE_TTL);
            if !events.is_empty() {
                m.insert("events".into(), json!(events));
            }
        }
        if app.observers.enabled() {
            m.insert("watchable".into(), json!(app.observers.can_watch(&g.id)));
            m.insert("watchers".into(), json!(app.observers.watchers(&g.id)));
        }
        if app.rink.enabled() {
            m.insert("rink".into(), json!(app.rink.live(&g.id)));
        }
        game_list.push(Value::Object(m));
    }
    let queues: Vec<Value> = {
        let mut q: Vec<(String, i64)> = app.presence.queues().into_iter().collect();
        q.sort_by_key(|(_, n)| -n);
        q.into_iter().map(|(mode, n)| json!({"mode": mode, "players": n})).collect()
    };
    Ok(json!({"rooms": room_list, "games": game_list, "queues": queues, "players": members_total}))
}
