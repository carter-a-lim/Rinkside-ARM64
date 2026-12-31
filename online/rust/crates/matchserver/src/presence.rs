//! Presence: what each player is doing as the Blaze server last said, the lobby rooms, the
//! games, and the scoreboards players' games push (matchserver.py `class Presence`). In memory
//! only; each Blaze slot reports apart and readers see the slots merged.

use crate::error::{api, internal, Result};
use crate::py::{self, now};
use indexmap::IndexMap;
use serde_json::{json, Map, Value};
use std::collections::{BTreeSet, HashMap, HashSet};
use std::sync::Mutex;

pub const PRESENCE_TTL: f64 = 30.0;
pub const LIVE_SCORE_TTL: f64 = 60.0;
/// A forfeit's score comes from scoreboards up to this old: the quitter's game stops sending
/// when they leave, and the Blaze server waits 30 s before it decides the forfeit.
pub const FORFEIT_SCORE_TTL: f64 = 120.0;
/// Offline activity refreshes every 20 s; expires after exit/crash.
pub const ACTIVITY_TTL: f64 = 45.0;
const ACTIVITY_MODES: &[&str] = &[
    "", "Play Now", "Be a Pro", "Be a GM", "Playoffs", "Shootout", "Winter Classic", "Practice", "Classic Mode",
    "Hockey Ultimate Team",
];
const POSITIONS: &[&str] = &["C", "RW", "LW", "RD", "LD", "G"];
const ROOM_KINDS: &[&str] = &["versus", "team_play", "player"];

#[derive(Clone)]
pub struct Room {
    pub name: String,
    pub kind: String,
    pub locked: bool,
    pub capacity: Value,
    pub host: String,
    pub members: Vec<String>,
}

#[derive(Clone)]
pub struct Club {
    pub name: String,
    pub players: Vec<String>,
}

#[derive(Clone)]
pub struct Game {
    pub id: String,
    pub mode: String,
    pub playing: bool,
    pub minutes: Value,
    pub capacity: Value,
    pub players: Vec<String>,
    pub clubs: Option<Vec<Club>>,
    /// Lower-case username -> ("home" / "away", position) from the game's lineup at Blaze (seats()).
    pub seats: HashMap<String, (String, Option<String>)>,
    /// Whether it can be joined now (a mid-match join or its lobby), as Blaze says (join()).
    pub join: Value,
}

const SEAT_NAMES: [&str; 12] = ["H:G", "H:LD", "H:RD", "H:LW", "H:C", "H:RW", "A:G", "A:LD", "A:RD", "A:LW", "A:C", "A:RW"];

/// Blaze's join info for a game, kept to its known shape: {ok, why, access, in_progress, watch, open,
/// waiting, spectators}; Null when it sent none.
fn join(v: Option<&Value>) -> Value {
    let Some(j) = v.and_then(Value::as_object) else { return Value::Null };
    let access = j.get("access").and_then(Value::as_str).filter(|a| ["public", "password", "friends"].contains(a)).unwrap_or("friends");
    let open: Vec<&str> = j.get("open").and_then(Value::as_array).into_iter().flatten()
        .filter_map(Value::as_str).filter(|s| SEAT_NAMES.contains(s)).take(12).collect();
    json!({
        "ok": j.get("ok") == Some(&Value::Bool(true)),
        "why": str_or(j.get("why"), "", 80),
        "access": access,
        "in_progress": j.get("in_progress") == Some(&Value::Bool(true)),
        "watch": j.get("watch") == Some(&Value::Bool(true)),
        "open": open,
        "waiting": j.get("waiting").and_then(py::as_int).filter(|w| (0..=12).contains(w)).unwrap_or(0),
        "spectators": names(j.get("spectators"), 64),
    })
}

/// Blaze's lineup of a game, {name: {side, position}}, kept to its known shape.
fn seats(v: Option<&Value>) -> HashMap<String, (String, Option<String>)> {
    v.and_then(Value::as_object).into_iter().flatten().take(24).filter_map(|(name, s)| {
        let side = s.get("side")?.as_str().filter(|s| ["home", "away"].contains(s))?;
        let position = s.get("position").and_then(Value::as_str).filter(|p| POSITIONS.contains(p));
        Some((py::lower(name), (side.to_string(), position.map(str::to_string))))
    }).collect()
}

impl Room {
    pub fn to_json(&self, members: Value) -> Map<String, Value> {
        let mut m = Map::new();
        m.insert("name".into(), json!(self.name));
        m.insert("kind".into(), json!(self.kind));
        m.insert("locked".into(), json!(self.locked));
        m.insert("capacity".into(), self.capacity.clone());
        m.insert("host".into(), json!(self.host));
        m.insert("members".into(), members);
        m
    }
}

impl Game {
    /// The game as Python's dict, with `players` / each club's players as given.
    pub fn to_json(&self, person: &dyn Fn(&str) -> Value) -> Map<String, Value> {
        let mut m = Map::new();
        m.insert("id".into(), json!(self.id));
        m.insert("join".into(), self.join.clone());
        m.insert("mode".into(), json!(self.mode));
        m.insert("playing".into(), json!(self.playing));
        m.insert("minutes".into(), self.minutes.clone());
        m.insert("capacity".into(), self.capacity.clone());
        m.insert("players".into(), Value::Array(self.players.iter().map(|p| person(p)).collect()));
        m.insert(
            "clubs".into(),
            match &self.clubs {
                Some(clubs) => Value::Array(
                    clubs
                        .iter()
                        .map(|c| json!({"name": c.name, "players": c.players.iter().map(|p| person(p)).collect::<Vec<_>>()}))
                        .collect(),
                ),
                None => Value::Null,
            },
        );
        m
    }

    /// `(not playing, -minutes)`, the listings' order.
    pub fn sort_key(&self) -> (bool, i64) {
        (!self.playing, -py::as_int_or_bool(&self.minutes).unwrap_or(0))
    }
}

struct Slot {
    statuses: IndexMap<String, String>,
    at: f64,
    draining: bool,
    since: f64,
    rooms: Vec<Room>,
    games: Vec<Game>,
    game_players: IndexMap<i128, BTreeSet<String>>,
    playing: HashSet<i128>,
}

type LiveScore = (Map<String, Value>, f64, Option<String>, Option<String>);

#[derive(Default)]
struct State {
    slots: IndexMap<String, Slot>,
    /// The scoreboards players' games send (POST /api/live): lower-case username -> (board,
    /// when, the player's own side "home" / "away" and position if their game sent them).
    scores: HashMap<String, LiveScore>,
    activities: HashMap<String, (String, f64)>,
}

#[derive(Default)]
pub struct Presence(Mutex<State>);

/// `re.match(r"^...$")`: `$` also matches before one trailing newline.
fn full(s: &str, ok: impl Fn(&str) -> bool) -> bool {
    ok(s) || s.strip_suffix('\n').is_some_and(ok)
}

fn team_ok(s: &str) -> bool {
    full(s, |t| (1..=5).contains(&t.len()) && t.bytes().all(|c| c.is_ascii_alphanumeric() || c == b'(' || c == b')'))
}

fn period_ok(s: &str) -> bool {
    full(s, |t| (1..=6).contains(&t.len()) && t.bytes().all(|c| c.is_ascii_alphanumeric()))
}

fn clock_ok(s: &str) -> bool {
    let digits = |t: &str, lo: usize, hi: usize| (lo..=hi).contains(&t.len()) && t.bytes().all(|c| c.is_ascii_digit());
    full(s, |t| {
        t.is_empty()
            || t.split_once(':').is_some_and(|(a, b)| digits(a, 1, 2) && digits(b, 2, 2))
            || t.split_once('.').is_some_and(|(a, b)| digits(a, 1, 2) && digits(b, 1, 1))
    })
}

/// `for m in value or []`: a list's items, a dict's keys, a string's characters.
fn iterate(v: &Value) -> Result<Vec<Value>> {
    match v {
        v if !py::truthy(v) => Ok(Vec::new()),
        Value::Array(a) => Ok(a.clone()),
        Value::Object(o) => Ok(o.keys().map(|k| json!(k)).collect()),
        Value::String(s) => Ok(s.chars().map(|c| json!(c.to_string())).collect()),
        _ => internal("object is not iterable"),
    }
}

/// `_names`: a list's non-empty strings, each cut to 40, at most `limit`.
fn names(v: Option<&Value>, limit: usize) -> Vec<String> {
    match v {
        Some(Value::Array(a)) => a
            .iter()
            .filter_map(|n| n.as_str().filter(|s| !s.is_empty()))
            .map(|s| py::cut(s, 40).to_string())
            .take(limit)
            .collect(),
        _ => Vec::new(),
    }
}

/// `str(v or default)[:n]`
fn str_or(v: Option<&Value>, default: &str, n: usize) -> String {
    match v {
        Some(v) if py::truthy(v) => py::cut(&py::str_of(v), n).to_string(),
        _ => default.to_string(),
    }
}

impl State {
    fn fresh(&self) -> Vec<&Slot> {
        let now = now();
        let mut v: Vec<&Slot> = self.slots.values().filter(|s| now - s.at <= PRESENCE_TTL).collect();
        v.sort_by(|a, b| a.at.total_cmp(&b.at));
        v
    }

    fn statuses(&self) -> IndexMap<&str, &str> {
        let mut out = IndexMap::new();
        for s in self.fresh() {
            for (k, v) in &s.statuses {
                out.insert(k.as_str(), v.as_str());
            }
        }
        out
    }
}

impl Presence {
    /// A player's game's scoreboard (online/client/match/live_score.cpp): shown on the game they're in.
    pub fn live(&self, username: &str, b: &Map<String, Value>) -> Result<Map<String, Value>> {
        let bad = || api(400, "a scoreboard needs away, home, away_score, home_score and period");
        let get = |k: &str| b.get(k);
        let (Some(away), Some(home)) = (get("away"), get("home")) else { return bad() };
        let (away, home) = (py::str_of(away), py::str_of(home));
        let Some(away_score) = get("away_score").map(py::int) else { return bad() };
        let Some(away_score) = away_score else { return bad() };
        let Some(home_score) = get("home_score").map(py::int) else { return bad() };
        let Some(home_score) = home_score else { return bad() };
        let Some(period) = get("period").map(py::str_of) else { return bad() };
        let clock = str_or(get("clock"), "", usize::MAX);
        if !(team_ok(&away)
            && team_ok(&home)
            && period_ok(&period)
            && clock_ok(&clock)
            && (0..=99).contains(&away_score)
            && (0..=99).contains(&home_score))
        {
            return api(400, "that isn't a scoreboard");
        }
        let mut board = Map::new();
        board.insert("away".into(), json!(away));
        board.insert("home".into(), json!(home));
        board.insert("away_score".into(), json!(away_score as i64));
        board.insert("home_score".into(), json!(home_score as i64));
        board.insert("period".into(), json!(period));
        board.insert("clock".into(), json!(clock));
        let side = match b.get("side") {
            None | Some(Value::Null) => None,
            Some(Value::String(s)) if s == "home" || s == "away" => Some(s.clone()),
            Some(_) => return api(400, "side is home or away"),
        };
        let position = match b.get("position") {
            None | Some(Value::Null) => None,
            Some(Value::String(s)) if POSITIONS.contains(&s.as_str()) => Some(s.clone()),
            Some(_) => return api(400, "position is C, RW, LW, RD, LD or G"),
        };
        let now = now();
        let mut st = self.0.lock().unwrap();
        st.scores.retain(|_, v| now - v.1 <= FORFEIT_SCORE_TTL);
        st.scores.insert(py::lower(username), (board.clone(), now, side, position));
        Ok(board)
    }

    /// An authenticated game reports a known offline mode, never arbitrary status text.
    pub fn activity(&self, username: &str, b: &Map<String, Value>) -> Result<()> {
        let mode = b.get("mode").and_then(Value::as_str).filter(|m| ACTIVITY_MODES.contains(m));
        let (Some(mode), Some(in_match)) = (mode, b.get("in_match").and_then(Value::as_bool)) else {
            return api(400, "activity needs a known offline mode and boolean in_match");
        };
        let status = match (in_match, mode.is_empty()) {
            (true, true) => "Playing Offline Match".to_string(),
            (true, false) => format!("Playing {mode}"),
            (false, true) => "In menus".to_string(),
            (false, false) => format!("Menus: {mode}"),
        };
        let now = now();
        let mut st = self.0.lock().unwrap();
        st.activities.retain(|_, v| now - v.1 <= ACTIVITY_TTL);
        st.activities.insert(py::lower(username), (status, now));
        Ok(())
    }

    /// The newest scoreboard any of these players' games sent lately.
    pub fn score_of(&self, players: &[String]) -> Option<Map<String, Value>> {
        let now = now();
        let st = self.0.lock().unwrap();
        let mut best: Option<&LiveScore> = None;
        for p in players {
            if let Some(s) = st.scores.get(&py::lower(p)) {
                if now - s.1 <= LIVE_SCORE_TTL && best.is_none_or(|b| s.1 > b.1) {
                    best = Some(s);
                }
            }
        }
        best.map(|b| b.0.clone())
    }

    /// Each game being played's period and clock ("2nd 12:34") from its players' scoreboards,
    /// for the Blaze server's lobby rows (its presence answer's `boards`, by game id).
    pub fn boards(&self) -> Map<String, Value> {
        let mut out = Map::new();
        for g in self.games().iter().filter(|g| g.playing) {
            let Some(b) = self.score_of(&g.players) else { continue };
            let part = |k: &str| b.get(k).and_then(Value::as_str).unwrap_or("").to_string();
            let text = format!("{} {}", part("period"), part("clock")).trim().to_string();
            if !text.is_empty() {
                out.insert(g.id.clone(), json!(text));
            }
        }
        out
    }

    /// These players by the side their own game says they're on: (away, home), the game's
    /// spelling of the names, from scoreboards of the same two teams as the game's score; None
    /// while nobody's side is known.
    pub fn sides_of(&self, players: &[String], score: Option<&Map<String, Value>>) -> Option<(Vec<String>, Vec<String>)> {
        let score = score?;
        let now = now();
        let st = self.0.lock().unwrap();
        let (mut away, mut home) = (Vec::new(), Vec::new());
        for p in players {
            let Some((board, at, Some(side), _)) = st.scores.get(&py::lower(p)) else { continue };
            if now - at <= LIVE_SCORE_TTL && board.get("away") == score.get("away") && board.get("home") == score.get("home") {
                if side == "away" { away.push(p.clone()) } else { home.push(p.clone()) }
            }
        }
        if away.is_empty() && home.is_empty() { None } else { Some((away, home)) }
    }

    /// The position this player's game last said they play.
    pub fn position_of(&self, player: &str) -> Option<String> {
        self.0.lock().unwrap().scores.get(&py::lower(player)).and_then(|s| s.3.clone())
    }

    /// The score a forfeit is saved with, (stayer's goals, quitter's goals), when both players'
    /// games sent a scoreboard lately, of the same two teams, each naming its own side and the
    /// two sides differing, and the player who stayed was ahead on it. Where the two games
    /// differ, each team's lower count. None otherwise: the forfeit is saved 1-0.
    pub fn forfeit_score(&self, stayer: &str, quitter: &str) -> Option<(i64, i64)> {
        let now = now();
        let st = self.0.lock().unwrap();
        let fresh = |name: &str| match st.scores.get(&py::lower(name)) {
            Some((board, at, Some(side), _)) if now - at <= FORFEIT_SCORE_TTL => Some((board, side)),
            _ => None,
        };
        let ((sb, s_side), (qb, q_side)) = (fresh(stayer)?, fresh(quitter)?);
        if s_side == q_side || sb.get("away") != qb.get("away") || sb.get("home") != qb.get("home") {
            return None;
        }
        let goals = |side: &str| {
            let key = format!("{side}_score");
            let n = |b: &Map<String, Value>| b.get(&key).and_then(Value::as_i64).unwrap_or(0);
            n(sb).min(n(qb))
        };
        let (mine, theirs) = (goals(s_side), goals(q_side));
        (mine > theirs).then_some((mine, theirs))
    }

    /// A Blaze slot's report; `rooms` / `games` Null keep that slot's last ones.
    pub fn update(&self, players: &Value, rooms: &Value, games: &Value, slot: &str, draining: bool) -> Result<usize> {
        let Some(players) = players.as_object() else {
            return api(400, "players must be an object of username -> status");
        };
        let mut statuses = IndexMap::new();
        for (n, v) in players {
            if let (false, Some(v)) = (n.is_empty(), v.as_str()) {
                statuses.insert(py::lower(n), py::cut(v, 40).to_string());
            }
        }
        let mut kept = Vec::new();
        for r in rooms.as_array().into_iter().flatten() {
            let Some(r) = r.as_object() else { continue };
            let Some(name) = r.get("name").and_then(Value::as_str) else { continue };
            let members: Vec<String> = iterate(r.get("members").unwrap_or(&Value::Null))?
                .iter()
                .filter_map(|m| m.as_str().filter(|s| !s.is_empty()))
                .map(|s| py::cut(s, 40).to_string())
                .take(200)
                .collect();
            let kind = r.get("kind").and_then(Value::as_str).filter(|k| ROOM_KINDS.contains(k)).unwrap_or("player");
            let capacity = r.get("capacity").filter(|c| py::as_int_or_bool(c).is_some()).cloned().unwrap_or(json!(0));
            kept.push(Room {
                name: py::cut(name, 40).to_string(),
                kind: kind.to_string(),
                locked: r.get("locked") == Some(&Value::Bool(true)),
                capacity,
                host: str_or(r.get("host"), "", 40),
                members,
            });
        }
        let mut live = Vec::new();
        let mut game_players = IndexMap::new();
        let mut playing = HashSet::new();
        for g in games.as_array().into_iter().flatten() {
            let Some(g) = g.as_object() else { continue };
            let found = names(g.get("players"), 24);
            if found.is_empty() {
                continue;
            }
            let is_playing = g.get("playing") == Some(&Value::Bool(true));
            if let Some(id) = py::int(g.get("id").unwrap_or(&Value::Null)) {
                game_players.insert(id, found.iter().map(|n| py::lower(n)).collect::<BTreeSet<_>>());
                if is_playing {
                    playing.insert(id);
                }
            }
            let clubs = match g.get("clubs") {
                Some(Value::Array(cs)) => Some(
                    cs.iter()
                        .take(2)
                        .filter_map(Value::as_object)
                        .map(|c| Club { name: str_or(c.get("name"), "", 40), players: names(c.get("players"), 24) })
                        .collect(),
                ),
                _ => None,
            };
            let minutes = g.get("minutes").filter(|m| py::as_int_or_bool(m).is_some_and(|v| v >= 0)).cloned();
            let capacity = g.get("capacity").filter(|c| py::as_int_or_bool(c).is_some_and(|v| v > 0 && v <= 64)).cloned();
            live.push(Game {
                id: str_or(g.get("id"), "", 24),
                mode: str_or(g.get("mode"), "Online", 24),
                playing: is_playing,
                minutes: minutes.unwrap_or(json!(0)),
                capacity: capacity.unwrap_or(json!(0)),
                players: found,
                clubs,
                seats: seats(g.get("seats")),
                join: join(g.get("join")),
            });
        }
        let count = statuses.len();
        let mut st = self.0.lock().unwrap();
        let now = now();
        let (since, old_rooms, old_games, old_gp, old_playing) = match st.slots.get_mut(slot) {
            Some(o) => (
                if now - o.at <= PRESENCE_TTL { o.since } else { now },
                std::mem::take(&mut o.rooms),
                std::mem::take(&mut o.games),
                std::mem::take(&mut o.game_players),
                std::mem::take(&mut o.playing),
            ),
            None => (now, Vec::new(), Vec::new(), IndexMap::new(), HashSet::new()),
        };
        let has_games = !games.is_null();
        live.truncate(100);
        kept.truncate(100);
        let new = Slot {
            statuses,
            at: now,
            draining,
            since,
            rooms: if rooms.is_null() { old_rooms } else { kept },
            games: if has_games { live } else { old_games },
            game_players: if has_games { game_players } else { old_gp },
            playing: if has_games { playing } else { old_playing },
        };
        // An existing slot keeps its place, as a Python dict assignment does.
        st.slots.insert(slot.to_string(), new);
        Ok(count)
    }

    /// {"up", "reporting_s", "players"}
    pub fn blaze(&self) -> Value {
        let st = self.0.lock().unwrap();
        let fresh = st.fresh();
        let reporting = if fresh.is_empty() {
            0
        } else {
            (now() - fresh.iter().map(|s| s.since).fold(f64::INFINITY, f64::min)) as i64
        };
        json!({"up": !fresh.is_empty(), "reporting_s": reporting, "players": st.statuses().len()})
    }

    /// The slots' reports as JSON, ages instead of times (a tunnel process pulls them).
    pub fn snapshot(&self) -> Value {
        let now = now();
        let st = self.0.lock().unwrap();
        let mut out = Map::new();
        for (k, s) in &st.slots {
            let person = |p: &str| json!(p);
            let mut gp = Map::new();
            for (g, p) in &s.game_players {
                gp.insert(g.to_string(), json!(p.iter().collect::<Vec<_>>()));
            }
            let mut playing: Vec<i128> = s.playing.iter().copied().collect();
            playing.sort();
            let games: Vec<Value> = s.games.iter().map(|g| Value::Object(g.to_json(&person))).collect();
            let rooms: Vec<Value> = s.rooms.iter().map(|r| Value::Object(r.to_json(json!(r.members)))).collect();
            let statuses: Map<String, Value> = s.statuses.iter().map(|(k, v)| (k.clone(), json!(v))).collect();
            out.insert(
                k.clone(),
                json!({"statuses": statuses, "at": null, "draining": s.draining, "since": null, "rooms": rooms,
                       "games": games, "game_players": gp, "playing": playing, "age": now - s.at}),
            );
        }
        Value::Object(out)
    }

    /// Whether the Blaze server (one slot, or any) lists any game now.
    pub fn any_games(&self, slot: Option<&str>) -> bool {
        let st = self.0.lock().unwrap();
        let now = now();
        st.slots.iter().any(|(k, s)| !s.games.is_empty() && slot.is_none_or(|x| x == k) && now - s.at <= PRESENCE_TTL)
    }

    /// The games going on (an empty club list reads as none); none once Blaze goes quiet.
    pub fn games(&self) -> Vec<Game> {
        let st = self.0.lock().unwrap();
        st.fresh()
            .into_iter()
            .flat_map(|s| s.games.iter().cloned())
            .map(|mut g| {
                if g.clubs.as_ref().is_some_and(|c| c.is_empty()) {
                    g.clubs = None;
                }
                g
            })
            .collect()
    }

    pub fn game_players(&self, game_id: i128) -> Option<BTreeSet<String>> {
        let st = self.0.lock().unwrap();
        st.fresh().into_iter().rev().find_map(|s| s.game_players.get(&game_id).cloned())
    }

    pub fn game_playing(&self, game_id: i128) -> bool {
        let st = self.0.lock().unwrap();
        let now = now();
        st.slots.values().any(|s| now - s.at <= PRESENCE_TTL && s.playing.contains(&game_id))
    }

    /// `f` of `game_players(game_id)` without copying it (the tunnel asks per voice frame).
    pub fn with_game_players<R>(&self, game_id: i128, f: impl FnOnce(&BTreeSet<String>) -> R) -> Option<R> {
        let st = self.0.lock().unwrap();
        let now = now();
        // The newest fresh slot listing the game (max_by keeps the last of equals, as Python's
        // reversed stable sort does).
        let slot = st
            .slots
            .values()
            .filter(|s| now - s.at <= PRESENCE_TTL && s.game_players.contains_key(&game_id))
            .max_by(|a, b| a.at.total_cmp(&b.at))?;
        Some(f(&slot.game_players[&game_id]))
    }

    /// `load`: the api process's `snapshot()` in place of this process's own reports (--role
    /// tunnel). Only what the tunnel reads is kept: statuses, rooms, game players, playing.
    pub fn load(&self, snapshot: &Value) {
        let now = now();
        let mut slots = IndexMap::new();
        for (k, s) in snapshot.as_object().into_iter().flatten() {
            let at = now - s.get("age").and_then(Value::as_f64).unwrap_or(f64::INFINITY);
            let strs = |v: Option<&Value>| -> Vec<String> {
                v.and_then(Value::as_array).into_iter().flatten().filter_map(Value::as_str).map(str::to_string).collect()
            };
            let statuses = s
                .get("statuses")
                .and_then(Value::as_object)
                .into_iter()
                .flatten()
                .filter_map(|(n, v)| Some((n.clone(), v.as_str()?.to_string())))
                .collect();
            let rooms = s
                .get("rooms")
                .and_then(Value::as_array)
                .into_iter()
                .flatten()
                .map(|r| Room {
                    name: String::new(),
                    kind: String::new(),
                    locked: false,
                    capacity: json!(0),
                    host: String::new(),
                    members: strs(r.get("members")),
                })
                .collect();
            let game_players = s
                .get("game_players")
                .and_then(Value::as_object)
                .into_iter()
                .flatten()
                .filter_map(|(g, p)| Some((py::int_str(g)?, strs(Some(p)).into_iter().collect())))
                .collect();
            let playing = s.get("playing").and_then(Value::as_array).into_iter().flatten().filter_map(py::int).collect();
            let draining = s.get("draining") == Some(&Value::Bool(true));
            slots.insert(
                k.clone(),
                Slot { statuses, at, draining, since: at, rooms, games: Vec::new(), game_players, playing },
            );
        }
        self.0.lock().unwrap().slots = slots;
    }

    pub fn game_of(&self, username: &str) -> Option<i128> {
        let name = py::lower(username);
        let st = self.0.lock().unwrap();
        st.fresh()
            .into_iter()
            .rev()
            .find_map(|s| s.game_players.iter().find(|(_, p)| p.contains(&name)).map(|(g, _)| *g))
    }

    /// How many players are searching in each mode ("Queue: <mode>" statuses).
    pub fn queues(&self) -> IndexMap<String, i64> {
        let st = self.0.lock().unwrap();
        let mut counts = IndexMap::new();
        for status in st.statuses().values() {
            if let Some(mode) = status.strip_prefix("Queue: ") {
                *counts.entry(mode.to_string()).or_insert(0) += 1;
            }
        }
        counts
    }

    pub fn room_mates(&self, a: &str, b: &str) -> bool {
        let (a, b) = (py::lower(a), py::lower(b));
        let st = self.0.lock().unwrap();
        st.fresh().iter().flat_map(|s| s.rooms.iter()).any(|r| {
            let names: HashSet<String> = r.members.iter().map(|m| py::lower(m)).collect();
            names.contains(&a) && names.contains(&b)
        })
    }

    pub fn rooms(&self) -> Vec<Room> {
        let st = self.0.lock().unwrap();
        st.fresh().into_iter().flat_map(|s| s.rooms.iter().cloned()).collect()
    }

    pub fn get(&self, username: &str) -> Option<String> {
        let st = self.0.lock().unwrap();
        let name = py::lower(username);
        let status = st.statuses().get(name.as_str()).map(|s| s.to_string());
        match st.activities.get(&name) {
            Some(a) if matches!(status.as_deref(), None | Some("In menus")) && now() - a.1 <= ACTIVITY_TTL => Some(a.0.clone()),
            _ => status,
        }
    }

    /// The game is on a slot that is draining: the account's game reaches only the other one.
    pub fn game_draining(&self, game_id: &str) -> bool {
        let st = self.0.lock().unwrap();
        st.fresh().into_iter().rev().find(|s| s.games.iter().any(|g| g.id == game_id)).is_some_and(|s| s.draining)
    }

    pub fn slot_draining(&self, slot: &str) -> bool {
        let st = self.0.lock().unwrap();
        st.slots.get(slot).is_some_and(|s| s.draining && now() - s.at <= PRESENCE_TTL)
    }

    /// The player is on a slot that is draining (the slot reporting them last says so).
    pub fn draining(&self, username: &str) -> bool {
        let name = py::lower(username);
        let st = self.0.lock().unwrap();
        st.fresh().into_iter().rev().find(|s| s.statuses.contains_key(&name)).is_some_and(|s| s.draining)
    }
}
