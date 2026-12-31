//! Records: match history, per-player stats and ratings (Elo), EASHL clubs (matchserver.py
//! `class Records`). Owns the schema of `matches`, `stats`, `eashl_clubs`, `eashl_games` and
//! the `PRAGMA user_version` 1 migration.

use crate::accounts::{resolve_locked, Accounts};
use crate::db::{json, row_map, Inner};
use crate::error::{api, internal, Result};
use crate::py::{self, now};
use rusqlite::types::ToSql;
use rusqlite::{params, OptionalExtension};
use serde_json::{json, Map, Value};
use std::sync::Arc;

pub const MODES: &[&str] = &["versus", "ranked_versus"];
pub const RANKED_MODES: &[&str] = &["ranked_versus"];
pub const START_RATING: f64 = 1000.0;
pub const ELO_K: f64 = 32.0;
pub const PLACEMENT_GAMES: i64 = 5;
pub const UNRANKED: &str = "Unranked";
pub const EARLY_DISCONNECT_GRACE: f64 = 30.0;
pub const RANK_THRESHOLDS: &[(f64, &str)] =
    &[(900.0, "Prospect"), (1100.0, "Starter"), (1300.0, "All-Star"), (1500.0, "Hall of Fame")];
pub const RANK_ORDER: &[&str] = &[UNRANKED, "Rookie", "Prospect", "Starter", "All-Star", "Hall of Fame"];

const MATCH_COLS: &[&str] = &["id", "mode", "host", "guest", "status", "host_score", "guest_score", "created"];
const MATCH_SELECT: &str = "SELECT m.id, m.mode, h.username, g.username, m.status, m.host_score, \
    m.guest_score, m.created FROM matches m JOIN users h ON h.id = m.host_id \
    JOIN users g ON g.id = m.guest_id";
const PLAYER_MATCH_COLS: &[&str] = &[
    "id", "mode", "host", "guest", "status", "host_score", "guest_score", "created", "host_rating", "guest_rating",
    "host_elo_change", "guest_elo_change", "host_elo_after", "guest_elo_after",
];
const PLAYER_MATCH_SELECT: &str = "SELECT m.id, m.mode, h.username, g.username, m.status, m.host_score, m.guest_score, \
    m.created, COALESCE(sh.rating, ?), COALESCE(sg.rating, ?), \
    m.host_elo_change, m.guest_elo_change, m.host_elo_after, m.guest_elo_after \
    FROM matches m JOIN users h ON h.id = m.host_id JOIN users g ON g.id = m.guest_id \
    LEFT JOIN stats sh ON sh.user_id = m.host_id LEFT JOIN stats sg ON sg.user_id = m.guest_id";

const SCHEMA: &str = "
                CREATE TABLE IF NOT EXISTS matches (
                    id TEXT PRIMARY KEY,
                    mode TEXT NOT NULL,
                    host_id INTEGER NOT NULL REFERENCES users(id),
                    guest_id INTEGER NOT NULL REFERENCES users(id),
                    created REAL NOT NULL,
                    status TEXT NOT NULL DEFAULT 'playing',
                    host_score INTEGER,
                    guest_score INTEGER,
                    reported_at REAL,
                    resolved_at REAL,
                    host_elo_change REAL,
                    guest_elo_change REAL,
                    host_elo_after REAL,
                    guest_elo_after REAL
                );
                CREATE INDEX IF NOT EXISTS matches_host ON matches(host_id, created);
                CREATE INDEX IF NOT EXISTS matches_guest ON matches(guest_id, created);
                CREATE INDEX IF NOT EXISTS matches_status ON matches(status, reported_at);
                CREATE INDEX IF NOT EXISTS matches_status_created ON matches(status, created);
                CREATE TABLE IF NOT EXISTS eashl_clubs (
                    id INTEGER PRIMARY KEY,
                    name TEXT NOT NULL,
                    wins INTEGER NOT NULL DEFAULT 0,
                    losses INTEGER NOT NULL DEFAULT 0,
                    otl INTEGER NOT NULL DEFAULT 0,
                    goals_for INTEGER NOT NULL DEFAULT 0,
                    goals_against INTEGER NOT NULL DEFAULT 0,
                    last_played REAL
                );
                CREATE TABLE IF NOT EXISTS eashl_games (
                    id TEXT PRIMARY KEY,
                    home_id INTEGER NOT NULL,
                    home_name TEXT NOT NULL,
                    home_score INTEGER NOT NULL,
                    away_id INTEGER NOT NULL,
                    away_name TEXT NOT NULL,
                    away_score INTEGER NOT NULL,
                    overtime INTEGER NOT NULL DEFAULT 0,
                    created REAL NOT NULL
                );
                CREATE INDEX IF NOT EXISTS eashl_games_created ON eashl_games(created);
                CREATE TABLE IF NOT EXISTS stats (
                    user_id INTEGER PRIMARY KEY REFERENCES users(id),
                    rating REAL NOT NULL,
                    games INTEGER NOT NULL DEFAULT 0,
                    wins INTEGER NOT NULL DEFAULT 0,
                    losses INTEGER NOT NULL DEFAULT 0,
                    draws INTEGER NOT NULL DEFAULT 0,
                    goals_for INTEGER NOT NULL DEFAULT 0,
                    goals_against INTEGER NOT NULL DEFAULT 0,
                    ranked_games INTEGER NOT NULL DEFAULT 0
                );
                ";

pub fn rank_for_rating(rating: f64) -> &'static str {
    if rating >= 1500.0 {
        "Hall of Fame"
    } else if rating >= 1300.0 {
        "All-Star"
    } else if rating >= 1100.0 {
        "Starter"
    } else if rating >= 900.0 {
        "Prospect"
    } else {
        "Rookie"
    }
}

/// The rank shown for a player: none until placement games are done.
pub fn rank_for(rating: f64, ranked_games: i64) -> &'static str {
    if ranked_games >= PLACEMENT_GAMES { rank_for_rating(rating) } else { UNRANKED }
}

/// NAME_TAGS: the in-game gamertag's text colour and glow (0xRRGGBB): the role's (from the
/// `roles` table, `role_style`), else the rank's.
pub fn name_tag(rank: &str, role_style: Option<(i64, Option<i64>)>) -> Result<Value> {
    if let Some((color, glow)) = role_style {
        return Ok(json!({"color": color, "glow": glow}));
    }
    let (color, glow): (i64, Option<i64>) = match rank {
        UNRANKED | "Rookie" => (0x2B2F36, None),
        "Prospect" => (0x146B4A, None),
        "Starter" => (0x0643A3, None),
        "All-Star" => (0x6330B5, Some(0x6330B5)),
        "Hall of Fame" => (0xA67C24, Some(0xA67C24)),
        other => return internal(format!("KeyError: {other}")),
    };
    Ok(json!({"color": color, "glow": glow}))
}

fn placement(ranked_games: i64) -> Value {
    json!({"played": ranked_games.min(PLACEMENT_GAMES), "required": PLACEMENT_GAMES})
}

fn ranked_marks() -> String {
    vec!["?"; RANKED_MODES.len()].join(",")
}

pub struct Records {
    pub accounts: Arc<Accounts>,
}

fn rows(g: &Inner, sql: &str, args: &[&dyn ToSql], keys: &[&str]) -> Result<Vec<Map<String, Value>>> {
    let mut st = g.conn.prepare_cached(sql)?;
    let v = st.query_map(args, |r| row_map(r, keys))?.collect::<rusqlite::Result<Vec<_>>>()?;
    Ok(v)
}

fn user_id(g: &Inner, name: &str) -> Result<Option<i64>> {
    Ok(g.conn
        .prepare_cached("SELECT id FROM users WHERE username = ? COLLATE NOCASE")?
        .query_row([name], |r| r.get(0))
        .optional()?)
}

fn exists(g: &Inner, sql: &str, id: &str) -> Result<bool> {
    Ok(g.conn.query_row(sql, [id], |_| Ok(())).optional()?.is_some())
}

fn score_of(v: &Value) -> Option<i64> {
    py::as_int(v).filter(|s| (0..=99).contains(s))
}

fn user_locked(g: &Inner, username: &str) -> Result<(i64, String)> {
    match resolve_locked(g, username)? {
        Some(u) => Ok(u),
        None => api(404, "no such player"),
    }
}

impl Records {
    pub fn open(accounts: Arc<Accounts>) -> Result<Records> {
        accounts.db.lock().tx(|g| {
            g.conn.execute_batch(SCHEMA)?;
            let cols = g.columns("matches")?;
            for c in ["host_elo_change", "guest_elo_change", "host_elo_after", "guest_elo_after"] {
                if !cols.iter().any(|x| x == c) {
                    g.conn.execute(&format!("ALTER TABLE matches ADD COLUMN {c} REAL"), [])?;
                }
            }
            if !cols.iter().any(|x| x == "forfeit_by") {
                g.conn.execute("ALTER TABLE matches ADD COLUMN forfeit_by INTEGER", [])?;
            }
            // Version 1: records count ranked games only; older databases are rebuilt.
            let version: i64 = g.conn.query_row("PRAGMA user_version", [], |r| r.get(0))?;
            if version < 1 {
                rebuild_records(g)?;
                g.conn.execute_batch("PRAGMA user_version = 1")?;
            }
            Ok(())
        })?;
        Ok(Records { accounts })
    }

    /// A result the Blaze server took from the games' end-of-match reports: counted at once.
    pub fn server_result(&self, match_id: &str, mode: &Value, host: &str, guest: &str, hs: &Value, gs: &Value) -> Result<String> {
        let Some(mode) = mode.as_str().filter(|m| MODES.contains(m)) else { return api(400, "unknown mode") };
        let (Some(hs), Some(gs)) = (score_of(hs), score_of(gs)) else { return api(400, "scores must be integers 0-99") };
        self.accounts.db.lock().tx(|g| {
            let Some(host_id) = user_id(g, host)? else { return Ok(format!("no account {host}")) };
            let Some(guest_id) = user_id(g, guest)? else { return Ok(format!("no account {guest}")) };
            if host_id == guest_id {
                return api(400, "a player can't play themselves");
            }
            if exists(g, "SELECT 1 FROM matches WHERE id = ?", match_id)? {
                return Ok("already recorded".into());
            }
            g.conn.execute(
                "INSERT INTO matches (id, mode, host_id, guest_id, created, status, host_score, \
                 guest_score, reported_at) VALUES (?, ?, ?, ?, ?, 'reported', ?, ?, ?)",
                params![match_id, mode, host_id, guest_id, now(), hs, gs, now()],
            )?;
            apply(g, match_id)?;
            Ok("confirmed".into())
        })
    }

    /// A player the Blaze server saw leave (or drop) mid-game: voided within the early-
    /// disconnect grace or with `no_forfeit`, else the quitter loses with `score` (opponent's
    /// goals, quitter's goals: the score both games showed, Presence::forfeit_score) when known,
    /// else 0-1. A result already recorded stands.
    pub fn server_forfeit(&self, match_id: &str, mode: &Value, quitter: &str, opponent: &str, elapsed: &Value, no_forfeit: bool,
                          score: Option<(i64, i64)>) -> Result<String> {
        let Some(mode) = mode.as_str().filter(|m| MODES.contains(m)) else { return api(400, "unknown mode") };
        let elapsed = match elapsed {
            Value::Number(n) => n.as_f64().filter(|e| *e >= 0.0),
            _ => None,
        };
        let Some(elapsed) = elapsed else { return api(400, "elapsed must be a non-negative number of seconds") };
        self.accounts.db.lock().tx(|g| {
            let Some(qid) = user_id(g, quitter)? else { return Ok(format!("no account {quitter}")) };
            let Some(oid) = user_id(g, opponent)? else { return Ok(format!("no account {opponent}")) };
            if qid == oid {
                return api(400, "a player can't play themselves");
            }
            if exists(g, "SELECT 1 FROM matches WHERE id = ?", match_id)? {
                return Ok("already recorded".into());
            }
            let now = now();
            if no_forfeit || elapsed < EARLY_DISCONNECT_GRACE {
                g.conn.execute(
                    "INSERT INTO matches (id, mode, host_id, guest_id, created, status, resolved_at, \
                     forfeit_by) VALUES (?, ?, ?, ?, ?, 'voided', ?, ?)",
                    params![match_id, mode, oid, qid, now, now, qid],
                )?;
                return Ok("voided".into());
            }
            g.conn.execute(
                "INSERT INTO matches (id, mode, host_id, guest_id, created, status, host_score, \
                 guest_score, reported_at, forfeit_by) VALUES (?, ?, ?, ?, ?, 'reported', ?, ?, ?, ?)",
                params![match_id, mode, oid, qid, now, score.map_or(1, |s| s.0), score.map_or(0, |s| s.1), now, qid],
            )?;
            apply(g, match_id)?;
            Ok("forfeit".into())
        })
    }

    pub fn admin_match(&self, match_id: &str) -> Result<Map<String, Value>> {
        let g = self.accounts.db.lock();
        match rows(&g, &format!("{MATCH_SELECT} WHERE m.id = ?"), &[&match_id], MATCH_COLS)?.pop() {
            Some(m) => Ok(m),
            None => api(404, "no such match"),
        }
    }

    /// An admin's change to a match: "score" (these scores, confirmed) or "void"; ratings and
    /// records are counted again.
    pub fn admin_edit(&self, match_id: &str, action: &Value, host_score: &Value, guest_score: &Value) -> Result<Map<String, Value>> {
        let action = action.as_str().filter(|a| *a == "score" || *a == "void");
        let Some(action) = action else { return api(400, "action must be score or void") };
        let scores = (score_of(host_score), score_of(guest_score));
        if action == "score" && (scores.0.is_none() || scores.1.is_none()) {
            return api(400, "scores must be whole numbers 0-99");
        }
        let now = now();
        self.accounts.db.lock().tx(|g| {
            if !exists(g, "SELECT 1 FROM matches WHERE id = ?", match_id)? {
                return api(404, "no such match");
            }
            if action == "void" {
                g.conn.execute(
                    "UPDATE matches SET status = 'voided', resolved_at = COALESCE(resolved_at, ?) WHERE id = ?",
                    params![now, match_id],
                )?;
            } else {
                g.conn.execute(
                    "UPDATE matches SET host_score = ?, guest_score = ?, status = 'confirmed', \
                     reported_at = COALESCE(reported_at, ?), resolved_at = COALESCE(resolved_at, ?) WHERE id = ?",
                    params![scores.0, scores.1, now, now, match_id],
                )?;
            }
            recount(g)
        })?;
        self.admin_match(match_id)
    }

    pub fn match_info(&self, match_id: &str) -> Result<Map<String, Value>> {
        self.admin_match(match_id)
    }

    pub fn leaderboard(&self, mode: &str, limit: i128) -> Result<Vec<Map<String, Value>>> {
        let ranked = RANKED_MODES.contains(&mode);
        let order = if ranked { "s.rating DESC" } else { "s.wins DESC, (s.goals_for - s.goals_against) DESC" };
        let filter = if ranked { format!("s.ranked_games >= {PLACEMENT_GAMES}") } else { "s.games > 0".into() };
        let sql = format!(
            "SELECT u.username, s.rating, s.games, s.wins, s.losses, s.draws, s.goals_for, \
             s.goals_against, COALESCE(u.discord_avatar, '') FROM stats s JOIN users u ON u.id = s.user_id \
             WHERE {filter} ORDER BY {order} LIMIT ?"
        );
        let keys = ["username", "rating", "games", "wins", "losses", "draws", "goals_for", "goals_against", "avatar"];
        let limit = limit.clamp(1, 200) as i64;
        let g = self.accounts.db.lock();
        let mut out = rows(&g, &sql, &[&limit], &keys)?;
        for m in &mut out {
            let rating = m["rating"].as_f64().unwrap_or(0.0);
            m.insert("rating".into(), json!(py::round(rating)));
            m.insert("rank".into(), json!(rank_for_rating(rating)));
        }
        Ok(out)
    }

    /// The ranked games of this "week" (from Monday) or "month", UTC: leaderboard's rows with the
    /// period's games, and `change`, the rating gained in them, most first. No placement games asked.
    pub fn ranked_period(&self, period: &str, limit: i128) -> Result<Vec<Map<String, Value>>> {
        let from = if period == "week" { "'now', 'start of day', 'weekday 0', '-6 days'" } else { "'now', 'start of month'" };
        let side = |id: &str, mine: &str, theirs: &str, change: &str| {
            format!("SELECT {id} AS uid, {mine} AS gf, {theirs} AS ga, {change} AS change FROM matches WHERE status = 'confirmed' \
                     AND mode IN ({}) AND resolved_at >= CAST(strftime('%s', {from}) AS INTEGER)", ranked_marks())
        };
        let sql = format!(
            "SELECT u.username, s.rating, COUNT(*), SUM(t.gf > t.ga), SUM(t.gf < t.ga), SUM(t.gf = t.ga), SUM(t.gf), SUM(t.ga), \
             COALESCE(u.discord_avatar, ''), COALESCE(SUM(t.change), 0) AS gained, s.ranked_games \
             FROM ({} UNION ALL {}) t JOIN users u ON u.id = t.uid JOIN stats s ON s.user_id = t.uid \
             GROUP BY t.uid ORDER BY gained DESC, SUM(t.gf > t.ga) DESC, COUNT(*), u.username COLLATE NOCASE LIMIT ?",
            side("host_id", "host_score", "guest_score", "host_elo_change"),
            side("guest_id", "guest_score", "host_score", "guest_elo_change")
        );
        let keys = ["username", "rating", "games", "wins", "losses", "draws", "goals_for", "goals_against", "avatar", "change", "ranked_games"];
        let limit = limit.clamp(1, 200) as i64;
        let mut args: Vec<&dyn ToSql> = Vec::new();
        for _ in 0..2 {
            args.extend(RANKED_MODES.iter().map(|m| m as &dyn ToSql));
        }
        args.push(&limit);
        let g = self.accounts.db.lock();
        let mut out = rows(&g, &sql, &args, &keys)?;
        for m in &mut out {
            let rating = m["rating"].as_f64().unwrap_or(0.0);
            let ranked = m.remove("ranked_games").and_then(|v| v.as_i64()).unwrap_or(0);
            m.insert("rating".into(), json!(py::round(rating)));
            m.insert("rank".into(), json!(rank_for(rating, ranked)));
            let change = m["change"].as_f64().unwrap_or(0.0);
            m.insert("change".into(), json!(py::round(change)));
        }
        Ok(out)
    }

    /// The first three of the ranked board of `period` ("" all-time); a period's need a rating gained.
    pub fn ranked_leaders(&self, period: &str) -> Result<Vec<String>> {
        let rows = if period.is_empty() { self.leaderboard(RANKED_MODES[0], 3)? } else { self.ranked_period(period, 3)? };
        Ok(rows.iter().take_while(|r| r.get("change").is_none_or(|c| c.as_i64().unwrap_or(0) > 0))
            .filter_map(|r| r["username"].as_str().map(String::from)).collect())
    }

    /// Every account with its rating and record, best rating first.
    pub fn players(&self) -> Result<Vec<Map<String, Value>>> {
        let g = self.accounts.db.lock();
        let mut st = g.conn.prepare_cached(
            "SELECT u.username, COALESCE(s.rating, ?), COALESCE(s.games, 0), COALESCE(s.wins, 0), \
             COALESCE(s.losses, 0), COALESCE(s.draws, 0), COALESCE(s.ranked_games, 0) \
             FROM users u LEFT JOIN stats s ON s.user_id = u.id \
             ORDER BY COALESCE(s.rating, ?) DESC, u.username COLLATE NOCASE",
        )?;
        let v = st
            .query_map([START_RATING, START_RATING], |r| {
                let rating = crate::db::num(r.get_ref(1)?);
                let ranked: i64 = r.get(6)?;
                let mut m = Map::new();
                m.insert("username".into(), json(r.get_ref(0)?));
                m.insert("rating".into(), json!(py::round(rating)));
                for (i, k) in ["games", "wins", "losses", "draws"].iter().enumerate() {
                    m.insert((*k).into(), json(r.get_ref(i + 2)?));
                }
                m.insert("rank".into(), json!(rank_for(rating, ranked)));
                m.insert("placement".into(), placement(ranked));
                Ok(m)
            })?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        Ok(v)
    }

    pub fn server_club_game(&self, game_id: &str, home: &Value, away: &Value, overtime: bool) -> Result<String> {
        let mut sides = Vec::new();
        for side in [home, away] {
            let Some(side) = side.as_object() else { return api(400, "home and away must be objects") };
            let cid = side.get("id").and_then(py::as_int).filter(|c| *c > 0);
            let name = py::cut(&side.get("name").map(py::str_of).unwrap_or_default(), 40).to_string();
            let Some(cid) = cid else { return api(400, "a club id must be a positive integer") };
            let Some(score) = side.get("score").and_then(score_of) else { return api(400, "scores must be integers 0-99") };
            sides.push((cid, if name.is_empty() { format!("Club {cid}") } else { name }, score));
        }
        let (hid, hname, hs) = sides[0].clone();
        let (aid, aname, as_) = sides[1].clone();
        if hid == aid {
            return api(400, "a club can't play itself");
        }
        if game_id.is_empty() || hs == as_ {
            return api(400, "a club game needs an id and a winner");
        }
        let now = now();
        self.accounts.db.lock().tx(|g| {
            if exists(g, "SELECT 1 FROM eashl_games WHERE id = ?", game_id)? {
                return Ok("already recorded".into());
            }
            g.conn.execute(
                "INSERT INTO eashl_games (id, home_id, home_name, home_score, away_id, away_name, \
                 away_score, overtime, created) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                params![game_id, hid, hname, hs, aid, aname, as_, overtime as i64, now],
            )?;
            for (cid, name, gf, ga) in [(hid, &hname, hs, as_), (aid, &aname, as_, hs)] {
                let column = if gf > ga { "wins" } else if overtime { "otl" } else { "losses" };
                g.conn.execute(
                    "INSERT INTO eashl_clubs (id, name) VALUES (?, ?) ON CONFLICT(id) DO UPDATE SET name = excluded.name",
                    params![cid, name],
                )?;
                g.conn.execute(
                    &format!(
                        "UPDATE eashl_clubs SET {column} = {column} + 1, goals_for = goals_for + ?, \
                         goals_against = goals_against + ?, last_played = ? WHERE id = ?"
                    ),
                    params![gf, ga, now, cid],
                )?;
            }
            Ok("recorded".into())
        })
    }

    /// Clubs by points (2 a win, 1 an overtime loss), then wins and goal difference; and the
    /// latest club games.
    pub fn eashl(&self) -> Result<Value> {
        let g = self.accounts.db.lock();
        let mut clubs = rows(
            &g,
            "SELECT name, wins, losses, otl, goals_for, goals_against FROM eashl_clubs \
             ORDER BY 2 * wins + otl DESC, wins DESC, goals_for - goals_against DESC, name LIMIT ?",
            &[&50i64],
            &["name", "wins", "losses", "otl", "goals_for", "goals_against"],
        )?;
        for c in &mut clubs {
            let n = |k: &str| c[k].as_i64().unwrap_or(0);
            let (w, l, o) = (n("wins"), n("losses"), n("otl"));
            c.insert("games".into(), json!(w + l + o));
            c.insert("points".into(), json!(2 * w + o));
        }
        let games = rows(
            &g,
            "SELECT home_name, home_score, away_name, away_score, overtime, created FROM eashl_games \
             ORDER BY created DESC LIMIT 12",
            &[],
            &["home", "home_score", "away", "away_score", "overtime", "created"],
        )?;
        Ok(json!({"clubs": clubs, "games": games}))
    }

    /// The newest `n` finished games of a mode.
    pub fn newest(&self, mode: &str, n: i64) -> Result<Vec<Map<String, Value>>> {
        rows(&self.accounts.db.lock(), &format!("{MATCH_SELECT} WHERE m.status = 'confirmed' AND m.mode = ? ORDER BY m.created DESC LIMIT ?"),
            &[&mode, &n], MATCH_COLS)
    }

    pub fn newest_club_games(&self, n: i64) -> Result<Vec<Map<String, Value>>> {
        rows(&self.accounts.db.lock(), "SELECT home_name, home_score, away_name, away_score, overtime, created FROM eashl_games \
            ORDER BY created DESC LIMIT ?", &[&n], &["home", "home_score", "away", "away_score", "overtime", "created"])
    }

    /// Accounts, counted games and the latest results (the website's front page).
    pub fn summary(&self) -> Result<Map<String, Value>> {
        let g = self.accounts.db.lock();
        let players: i64 = g.conn.query_row("SELECT COUNT(*) FROM users", [], |r| r.get(0))?;
        let games: i64 = g.conn.query_row("SELECT COUNT(*) FROM matches WHERE status = 'confirmed'", [], |r| r.get(0))?;
        let recent = rows(
            &g,
            &format!("{MATCH_SELECT} WHERE m.status = 'confirmed' ORDER BY m.created DESC LIMIT 8"),
            &[],
            MATCH_COLS,
        )?;
        let mut m = Map::new();
        m.insert("players".into(), json!(players));
        m.insert("games".into(), json!(games));
        m.insert("recent".into(), json!(recent));
        Ok(m)
    }

    /// Rating after each counted ranked game, oldest first (profile graph).
    pub fn rating_history(&self, username: &str) -> Result<Value> {
        let g = self.accounts.db.lock();
        let (uid, name) = user_locked(&g, username)?;
        let sql = format!(
            "SELECT m.id, m.resolved_at, CASE WHEN m.host_id = ? THEN m.host_elo_after \
             ELSE m.guest_elo_after END, CASE WHEN m.host_id = ? THEN m.host_elo_change \
             ELSE m.guest_elo_change END FROM matches m WHERE (m.host_id = ? OR m.guest_id = ?) \
             AND m.status = 'confirmed' AND m.mode IN ({}) ORDER BY m.resolved_at DESC LIMIT ?",
            ranked_marks()
        );
        let mut args: Vec<&dyn ToSql> = vec![&uid, &uid, &uid, &uid];
        args.extend(RANKED_MODES.iter().map(|m| m as &dyn ToSql));
        let limit = 100i64;
        args.push(&limit);
        let mut st = g.conn.prepare_cached(&sql)?;
        let found = st
            .query_map(args.as_slice(), |r| Ok((json(r.get_ref(0)?), json(r.get_ref(1)?), json(r.get_ref(2)?), json(r.get_ref(3)?))))?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        let mut points = Vec::new();
        for (id, t, after, change) in found.into_iter().rev() {
            if after.is_null() {
                continue;
            }
            let Some(change) = change.as_f64() else { return internal("round(None)") };
            points.push(json!({"match_id": id, "time": t, "rating": py::round(after.as_f64().unwrap_or(0.0)),
                               "change": py::round(change)}));
        }
        Ok(json!({"username": name, "start": START_RATING, "points": points}))
    }

    /// Counted ranked games between two players, from a's side.
    pub fn head_to_head(&self, a: &str, b: &str) -> Result<Value> {
        let g = self.accounts.db.lock();
        let (ida, name_a) = user_locked(&g, a)?;
        let (idb, name_b) = user_locked(&g, b)?;
        let sql = format!(
            "SELECT host_id, host_score, guest_score, created FROM matches WHERE status = \
             'confirmed' AND ((host_id = ? AND guest_id = ?) OR (host_id = ? AND guest_id = ?)) \
             AND mode IN ({}) ORDER BY created",
            ranked_marks()
        );
        let mut args: Vec<&dyn ToSql> = vec![&ida, &idb, &idb, &ida];
        args.extend(RANKED_MODES.iter().map(|m| m as &dyn ToSql));
        let mut st = g.conn.prepare_cached(&sql)?;
        let found = st
            .query_map(args.as_slice(), |r| {
                Ok((r.get::<_, i64>(0)?, r.get::<_, Option<i64>>(1)?, r.get::<_, Option<i64>>(2)?, json(r.get_ref(3)?)))
            })?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        let (mut wins, mut losses, mut draws) = (0, 0, 0);
        for (host, hs, gs, _) in &found {
            let (mine, theirs) = if *host == ida { (hs, gs) } else { (gs, hs) };
            let (Some(mine), Some(theirs)) = (mine, theirs) else { return internal("comparing None") };
            wins += (mine > theirs) as i64;
            losses += (mine < theirs) as i64;
            draws += (mine == theirs) as i64;
        }
        let last = found.last().map(|r| r.3.clone()).unwrap_or(Value::Null);
        Ok(json!({"player": name_a, "opponent": name_b, "games": found.len(), "wins": wins,
                  "losses": losses, "draws": draws, "last": last}))
    }

    /// The player's latest counted ranked game: rating change, rank before and after, and the
    /// next tier.
    pub fn last_ranked(&self, username: &str) -> Result<Option<Value>> {
        let g = self.accounts.db.lock();
        let (uid, name) = user_locked(&g, username)?;
        let sql = format!(
            "SELECT m.id, m.resolved_at, CASE WHEN m.host_id = ? THEN m.host_elo_after \
             ELSE m.guest_elo_after END, CASE WHEN m.host_id = ? THEN m.host_elo_change \
             ELSE m.guest_elo_change END, m.forfeit_by FROM matches m WHERE (m.host_id = ? OR \
             m.guest_id = ?) AND m.status = 'confirmed' AND m.mode IN ({}) \
             ORDER BY m.resolved_at DESC LIMIT 1",
            ranked_marks()
        );
        let mut args: Vec<&dyn ToSql> = vec![&uid, &uid, &uid, &uid];
        args.extend(RANKED_MODES.iter().map(|m| m as &dyn ToSql));
        let row = g
            .conn
            .prepare_cached(&sql)?
            .query_row(args.as_slice(), |r| {
                Ok((json(r.get_ref(0)?), json(r.get_ref(1)?), json(r.get_ref(2)?), json(r.get_ref(3)?), json(r.get_ref(4)?)))
            })
            .optional()?;
        let Some((id, t, after, change, forfeit_by)) = row else { return Ok(None) };
        let Some(after) = after.as_f64() else { return Ok(None) };
        let games: i64 = g.conn.query_row("SELECT ranked_games FROM stats WHERE user_id = ?", [uid], |r| r.get(0))?;
        drop(g);
        let Some(change) = change.as_f64() else { return internal("None arithmetic") };
        let before_rank = rank_for(after - change, games - 1);
        let after_rank = rank_for(after, games);
        let upcoming = RANK_THRESHOLDS.iter().find(|(t, _)| *t > after);
        let placed = after_rank != UNRANKED;
        let pos = |r: &str| RANK_ORDER.iter().position(|x| *x == r).unwrap_or(0);
        Ok(Some(json!({
            "username": name, "match_id": id, "time": t, "rating": py::round(after),
            "change": py::round(change), "rank_before": before_rank, "rank": after_rank,
            "promoted": pos(after_rank) > pos(before_rank),
            "forfeit": !forfeit_by.is_null(),
            "next_rank": upcoming.filter(|_| placed).map(|u| u.1),
            "to_next": upcoming.filter(|_| placed).map(|u| py::round(u.0 - after)),
        })))
    }

    /// What an account's name colours hang on (name_color.rs), but for the leaderboards.
    pub fn standing(&self, user_id: i64) -> Result<crate::name_color::Standing> {
        standing_of(&self.accounts.db.lock(), user_id)
    }

    /// `tag` is the colour picked for the name, else the role's or the rank's; `name_color` the pick
    /// ("auto" when it's locked). A leaderboard place's colour is Leaders::profile's to put in.
    pub fn player(&self, username: &str) -> Result<Map<String, Value>> {
        let g = self.accounts.db.lock();
        let found = resolve_locked(&g, username)?;
        let u: Option<(i64, Value, Value, String, Option<String>, i64, String)> = match found {
            Some((id, _)) => g
                .conn
                .prepare_cached("SELECT id, username, created, role, discord_avatar, verified, card_bg FROM users WHERE id = ?")?
                .query_row([id], |r| {
                    Ok((r.get(0)?, json(r.get_ref(1)?), json(r.get_ref(2)?), r.get(3)?, r.get(4)?, r.get(5)?, r.get(6)?))
                })
                .optional()?,
            None => None,
        };
        let Some((uid, uname, joined, role, avatar, verified, card_bg)) = u else { return api(404, "no such player") };
        let standing = standing_of(&g, uid)?;
        let s: Option<Vec<Value>> = g
            .conn
            .prepare_cached(
                "SELECT rating, games, wins, losses, draws, goals_for, goals_against, ranked_games \
                 FROM stats WHERE user_id = ?",
            )?
            .query_row([uid], |r| (0..8).map(|i| Ok(json(r.get_ref(i)?))).collect())
            .optional()?;
        let s = s.unwrap_or_else(|| {
            let mut d = vec![json!(START_RATING)];
            d.extend((0..7).map(|_| json!(0)));
            d
        });
        let sql = format!(
            "{PLAYER_MATCH_SELECT} WHERE (m.host_id = ? OR m.guest_id = ?) \
             AND m.status IN ('confirmed', 'reported', 'disputed') AND m.mode IN ({}) \
             ORDER BY m.created DESC LIMIT 20",
            ranked_marks()
        );
        let mut args: Vec<&dyn ToSql> = vec![&START_RATING, &START_RATING, &uid, &uid];
        args.extend(RANKED_MODES.iter().map(|m| m as &dyn ToSql));
        let recent = rows(&g, &sql, &args, PLAYER_MATCH_COLS)?;
        let cards = crate::accounts::scorer_cards_of(&g, uid)?;
        drop(g);
        let rating = s[0].as_f64().unwrap_or(START_RATING);
        let ranked = s[7].as_i64().unwrap_or(0);
        let rank = rank_for(rating, ranked);
        let mut m = Map::new();
        m.insert("username".into(), uname);
        m.insert("joined".into(), joined);
        m.insert("rating".into(), json!(py::round(rating)));
        m.insert("rank".into(), json!(rank));
        m.insert("placement".into(), placement(ranked));
        m.insert("role".into(), json!(role));
        let picked = standing.picked.as_str();
        let (picked, tag) = match picked {
            crate::name_color::RANK => (picked, name_tag(rank, None)?),
            _ if crate::name_color::place_of(picked).is_some() || (picked == crate::name_color::ROLE && standing.role_style.is_some()) => {
                (picked, name_tag(rank, standing.role_style)?)
            }
            _ => (crate::name_color::AUTO, name_tag(rank, standing.role_style)?),
        };
        m.insert("tag".into(), tag);
        m.insert("name_color".into(), json!(picked));
        m.insert("scorer_cards".into(), json!(cards));
        m.insert("avatar".into(), json!(avatar.unwrap_or_default()));
        m.insert("verified".into(), json!(verified != 0));
        m.insert("card_bg".into(), json!(crate::card_bg::known_or_default(&card_bg)));
        for (i, k) in ["games", "wins", "losses", "draws", "goals_for", "goals_against"].iter().enumerate() {
            m.insert((*k).into(), s[i + 1].clone());
        }
        m.insert("recent".into(), json!(recent));
        Ok(m)
    }
}

fn standing_of(g: &Inner, user_id: i64) -> Result<crate::name_color::Standing> {
    let row: Option<(String, String)> = g
        .conn
        .prepare_cached("SELECT name_color, role FROM users WHERE id = ?")?
        .query_row([user_id], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?;
    let Some((picked, role)) = row else { return api(404, "no such player") };
    let role_style = if role.is_empty() {
        None
    } else {
        g.conn
            .prepare_cached("SELECT color, glow FROM roles WHERE name = ?")?
            .query_row([&role], |r| Ok((r.get(0)?, r.get(1)?)))
            .optional()?
    };
    let now: Option<(f64, i64)> = g
        .conn
        .prepare_cached("SELECT rating, ranked_games FROM stats WHERE user_id = ?")?
        .query_row([user_id], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?;
    let rank = now.map_or(UNRANKED, |(rating, games)| rank_for(rating, games));
    Ok(crate::name_color::Standing { picked, rank, role, role_style })
}

fn rebuild_records(g: &Inner) -> Result<()> {
    let marks = ranked_marks();
    g.conn.execute(
        "UPDATE stats SET games = 0, wins = 0, losses = 0, draws = 0, goals_for = 0, goals_against = 0, ranked_games = 0",
        [],
    )?;
    for (side, mine, theirs) in [("host_id", "host_score", "guest_score"), ("guest_id", "guest_score", "host_score")] {
        let sql = format!(
            "UPDATE stats SET games = games + t.n, ranked_games = ranked_games + t.n, \
             wins = wins + t.w, losses = losses + t.l, draws = draws + t.d, \
             goals_for = goals_for + t.gf, goals_against = goals_against + t.ga \
             FROM (SELECT {side} AS uid, COUNT(*) AS n, SUM({mine} > {theirs}) AS w, \
             SUM({mine} < {theirs}) AS l, SUM({mine} = {theirs}) AS d, SUM({mine}) AS gf, \
             SUM({theirs}) AS ga FROM matches WHERE status = 'confirmed' AND mode IN ({marks}) \
             GROUP BY {side}) AS t WHERE stats.user_id = t.uid"
        );
        g.conn.execute(&sql, rusqlite::params_from_iter(RANKED_MODES.iter()))?;
    }
    Ok(())
}

fn rating(g: &Inner, user_id: i64) -> Result<f64> {
    g.conn.execute("INSERT OR IGNORE INTO stats (user_id, rating) VALUES (?, ?)", params![user_id, START_RATING])?;
    Ok(g.conn.query_row("SELECT rating FROM stats WHERE user_id=?", [user_id], |r| Ok(crate::db::num(r.get_ref(0)?)))?)
}

/// `_apply_locked`: ranked results move ratings and records; every result is then confirmed.
fn apply(g: &Inner, match_id: &str) -> Result<()> {
    let (mode, host_id, guest_id, hs, gs): (String, i64, i64, Option<i64>, Option<i64>) = g.conn.query_row(
        "SELECT mode, host_id, guest_id, host_score, guest_score FROM matches WHERE id = ?",
        [match_id],
        |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)),
    )?;
    if RANKED_MODES.contains(&mode.as_str()) {
        let (Some(hs), Some(gs)) = (hs, gs) else { return internal("comparing None") };
        count(g, match_id, host_id, guest_id, hs, gs)?;
    }
    g.conn.execute("UPDATE matches SET status='confirmed', resolved_at=? WHERE id=?", params![now(), match_id])?;
    Ok(())
}

/// Every rating and record counted again from the confirmed ranked matches, in settle order.
pub fn recount(g: &Inner) -> Result<()> {
    g.conn.execute(
        "UPDATE stats SET rating = ?, games = 0, wins = 0, losses = 0, draws = 0, \
         goals_for = 0, goals_against = 0, ranked_games = 0",
        [START_RATING],
    )?;
    g.conn.execute(
        "UPDATE matches SET host_elo_change = NULL, guest_elo_change = NULL, host_elo_after = NULL, guest_elo_after = NULL",
        [],
    )?;
    let sql = format!(
        "SELECT id, host_id, guest_id, host_score, guest_score FROM matches WHERE status = 'confirmed' \
         AND mode IN ({}) AND host_score IS NOT NULL AND guest_score IS NOT NULL \
         ORDER BY COALESCE(resolved_at, created), created",
        ranked_marks()
    );
    let found: Vec<(String, i64, i64, i64, i64)> = {
        let mut st = g.conn.prepare(&sql)?;
        let v = st
            .query_map(rusqlite::params_from_iter(RANKED_MODES.iter()), |r| {
                Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?))
            })?
            .collect::<rusqlite::Result<Vec<_>>>()?;
        v
    };
    for (id, h, gu, hs, gs) in found {
        count(g, &id, h, gu, hs, gs)?;
    }
    Ok(())
}

/// `_count_locked`: a ranked result on both players' ratings and records.
fn count(g: &Inner, match_id: &str, host_id: i64, guest_id: i64, hs: i64, gs: i64) -> Result<()> {
    let (rh, rg) = (rating(g, host_id)?, rating(g, guest_id)?);
    let score_h = if hs > gs { 1.0 } else if hs < gs { 0.0 } else { 0.5 };
    let expect_h = 1.0 / (1.0 + 10f64.powf((rg - rh) / 400.0));
    let delta = ELO_K * (score_h - expect_h);
    for (uid, mine, theirs, d, outcome) in [(host_id, hs, gs, delta, score_h), (guest_id, gs, hs, -delta, 1.0 - score_h)] {
        g.conn.execute(
            "UPDATE stats SET rating = rating + ?, games = games + 1, wins = wins + ?, \
             losses = losses + ?, draws = draws + ?, goals_for = goals_for + ?, \
             goals_against = goals_against + ?, ranked_games = ranked_games + 1 WHERE user_id = ?",
            params![d, (outcome == 1.0) as i64, (outcome == 0.0) as i64, (outcome == 0.5) as i64, mine, theirs, uid],
        )?;
    }
    g.conn.execute(
        "UPDATE matches SET host_elo_change=?, guest_elo_change=?, host_elo_after=?, guest_elo_after=? WHERE id=?",
        params![delta, -delta, rh + delta, rg - delta, match_id],
    )?;
    Ok(())
}
