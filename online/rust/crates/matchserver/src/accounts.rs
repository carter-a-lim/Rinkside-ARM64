//! Accounts: users, sessions, passwords (scrypt), game tickets, renames, roles, the verified
//! badge, Discord links and the staging link (matchserver.py `class Accounts`). Owns the schema
//! of `users`, `sessions`, `game_tickets` and `name_history`.

use crate::db::{Db, Inner};
use crate::error::{api, internal, is_integrity, too_many, Result};
use crate::namefilter::name_problem;
use crate::py::{self, now};
use crate::ratelimit::RateLimit;
use crate::{info, warn};
use rusqlite::{params, OptionalExtension};
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet};
use std::sync::{Arc, Condvar, Mutex};

/// The built-in roles, seeded into the `roles` table with their colours: `dev` also signs in on
/// the staging server (/api/auth/dev), so it can be recoloured but not deleted. Admins add others
/// (admin `roles`), each a gamertag colour and an optional glow (0xRRGGBB).
pub const BUILTIN_ROLES: &[(&str, i64, Option<i64>)] = &[("dev", 0xA71936, Some(0xA71936)), ("donator", 0x5CFF7A, Some(0x1AFF4A))];
pub const RENAME_COOLDOWN: f64 = 7.0 * 24.0 * 3600.0;
pub const MIN_PASSWORD: usize = 8;
pub const TOKEN_TTL: f64 = 30.0 * 24.0 * 3600.0;
const AUTH_CACHE_TTL: f64 = 60.0;
const AUTH_CACHE_MAX: usize = 10000;
/// The IP log (`note_ip`): an account's address of one kind is written once per this.
const IP_LOG_EVERY: f64 = 600.0;
/// scrypt's n for the account passwords (log2 14 = 2**14): the stored hashes were made with
/// it, so it never changes.
const PASSWORD_LOG_N: u8 = 14;
pub const TICKET_TTL_GAME: f64 = 3.0 * 24.0 * 3600.0;
pub const ONLINE_TTL: f64 = 120.0;
const LOGIN_FAILS_PER_IP: usize = 20;
const LOGIN_FAILS_PER_USER: usize = 10;
const LOGIN_WINDOW: f64 = 15.0 * 60.0;
const REGISTERS_PER_IP: usize = 5;
const REGISTER_WINDOW: f64 = 3600.0;
/// A Discord picture write that keeps one an admin took down off; binds the picture twice.
const UNBLOCKED: &str = "CASE WHEN ? IS avatar_blocked THEN NULL ELSE ? END";

const SCHEMA: &str = "
                CREATE TABLE IF NOT EXISTS users (
                    id INTEGER PRIMARY KEY,
                    username TEXT NOT NULL UNIQUE COLLATE NOCASE,
                    pw_salt BLOB NOT NULL,
                    pw_hash BLOB NOT NULL,
                    created REAL NOT NULL
                );
                CREATE TABLE IF NOT EXISTS sessions (
                    token_hash BLOB PRIMARY KEY,
                    user_id INTEGER NOT NULL REFERENCES users(id),
                    expires REAL NOT NULL
                );
                CREATE TABLE IF NOT EXISTS game_tickets (
                    ticket_hash BLOB PRIMARY KEY,
                    user_id INTEGER NOT NULL REFERENCES users(id),
                    expires REAL NOT NULL
                );
                CREATE TABLE IF NOT EXISTS ip_log (
                    user_id INTEGER NOT NULL REFERENCES users(id),
                    kind TEXT NOT NULL,
                    ip TEXT NOT NULL,
                    first_seen REAL NOT NULL,
                    last_seen REAL NOT NULL,
                    times INTEGER NOT NULL DEFAULT 1,
                    PRIMARY KEY (user_id, kind, ip)
                );
                CREATE INDEX IF NOT EXISTS ip_log_ip ON ip_log(ip);
                ";

/// The XUID the game signs in with for an account (shared/profile/profile.cpp): the Live form of
/// FNV-1a over the lowercased name (at most 15 characters).
pub fn xuid_for(username: &str) -> u64 {
    let mut h: u32 = 2166136261;
    for ch in py::lower(py::cut(username, 15)).bytes() {
        h = (h ^ ch as u32).wrapping_mul(16777619);
    }
    0x0009000000000000 | h as u64
}

pub struct Accounts {
    pub db: Arc<Db>,
    pub login_by_ip: RateLimit,
    pub login_by_user: RateLimit,
    pub register_by_ip: RateLimit,
    /// user id -> (username, last signed-in request)
    seen: Mutex<HashMap<i64, (String, f64)>>,
}

/// scrypt hashes running now. Each takes 16 MB and a core, so at most one a core runs and the
/// rest wait: a burst of sign-ins costs no more memory than that and finishes no later.
static HASHING: Mutex<usize> = Mutex::new(0);
static HASH_DONE: Condvar = Condvar::new();

pub fn hash_password(password: &str, salt: &[u8]) -> Vec<u8> {
    // Hashes made under --test-tuning only verify under it: a test database never meets production.
    let log_n = if crate::cli::test_tuning() { 4 } else { PASSWORD_LOG_N };
    let params = scrypt::Params::new(log_n, 8, 1, 32).expect("scrypt params");
    let cores = std::thread::available_parallelism().map_or(4, |n| n.get());
    *HASH_DONE.wait_while(HASHING.lock().unwrap(), |n| *n >= cores).unwrap() += 1;
    let mut out = vec![0u8; 32];
    scrypt::scrypt(password.as_bytes(), salt, &params, &mut out).expect("scrypt");
    *HASHING.lock().unwrap() -= 1;
    HASH_DONE.notify_one();
    out
}

pub fn hash_token(token: &str) -> [u8; 32] {
    py::sha256(token.as_bytes())
}

fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |acc, (x, y)| acc | (x ^ y)) == 0
}

/// `x or ""` used as a str: a truthy non-string is Python's AttributeError (500).
fn str_or_empty(v: &Value) -> Result<String> {
    match v {
        Value::String(s) => Ok(s.clone()),
        v if !py::truthy(v) => Ok(String::new()),
        _ => internal("not a string"),
    }
}

/// `len(x or "")`
fn len_or_empty(v: &Value) -> Result<usize> {
    match v {
        v if !py::truthy(v) => Ok(0),
        Value::String(s) => Ok(s.chars().count()),
        Value::Array(a) => Ok(a.len()),
        Value::Object(o) => Ok(o.len()),
        _ => internal("object has no len()"),
    }
}

impl Accounts {
    pub fn open(db: Arc<Db>) -> Result<Accounts> {
        {
            let mut g = db.lock();
            g.tx(|g| {
                g.conn.execute_batch(SCHEMA)?;
                g.conn.execute_batch(
                    "CREATE TABLE IF NOT EXISTS scorer_cards (user_id INTEGER NOT NULL, card TEXT NOT NULL, \
                     granted REAL NOT NULL, PRIMARY KEY (user_id, card))",
                )?;
                // The random ones a player redeemed (card_bg.rs REDEEM_EVERY): a row a redeem, kept when a
                // card is revoked (the redeem stays used).
                g.conn.execute_batch(
                    "CREATE TABLE IF NOT EXISTS card_redeems (id INTEGER PRIMARY KEY, user_id INTEGER NOT NULL, \
                     card TEXT NOT NULL, redeemed REAL NOT NULL);\
                     CREATE INDEX IF NOT EXISTS card_redeems_user ON card_redeems(user_id)",
                )?;
                g.conn.execute_batch(
                    "CREATE TABLE IF NOT EXISTS roles (name TEXT PRIMARY KEY COLLATE NOCASE, color INTEGER NOT NULL, \
                     glow INTEGER, created REAL NOT NULL)",
                )?;
                for (name, color, glow) in BUILTIN_ROLES {
                    g.conn.execute(
                        "INSERT OR IGNORE INTO roles (name, color, glow, created) VALUES (?, ?, ?, ?)",
                        params![name, color, glow, now()],
                    )?;
                }
                let cols = g.columns("users")?;
                let has = |c: &str| cols.iter().any(|x| x == c);
                if !has("role") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN role TEXT NOT NULL DEFAULT ''", [])?;
                }
                if !has("verified") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN verified INTEGER NOT NULL DEFAULT 0", [])?;
                }
                // The player card background equipped (card_bg.rs; grants: scorer_cards).
                if !has("card_bg") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN card_bg TEXT NOT NULL DEFAULT 'classic'", [])?;
                }
                // The colour picked for their name (name_color.rs).
                if !has("name_color") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN name_color TEXT NOT NULL DEFAULT 'auto'", [])?;
                }
                if !g.columns("game_tickets")?.iter().any(|c| c == "version") {
                    g.conn.execute("ALTER TABLE game_tickets ADD COLUMN version TEXT", [])?;
                    g.conn.execute("ALTER TABLE game_tickets ADD COLUMN platform TEXT", [])?;
                }
                let cols = g.columns("users")?;
                let has = |c: &str| cols.iter().any(|x| x == c);
                if !has("discord_id") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN discord_id TEXT", [])?;
                    g.conn.execute("ALTER TABLE users ADD COLUMN discord_name TEXT", [])?;
                    g.conn.execute("ALTER TABLE users ADD COLUMN discord_avatar TEXT", [])?;
                    g.conn.execute("ALTER TABLE users ADD COLUMN pw_set INTEGER NOT NULL DEFAULT 1", [])?;
                }
                if !has("discord_checked") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN discord_checked REAL", [])?;
                }
                g.conn.execute(
                    "CREATE UNIQUE INDEX IF NOT EXISTS users_discord_id ON users(discord_id) WHERE discord_id IS NOT NULL",
                    [],
                )?;
                if !has("id_name") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN id_name TEXT COLLATE NOCASE", [])?;
                    g.conn.execute("ALTER TABLE users ADD COLUMN renamed_at REAL", [])?;
                }
                g.conn.execute(
                    "CREATE UNIQUE INDEX IF NOT EXISTS users_id_name ON users(id_name) WHERE id_name IS NOT NULL",
                    [],
                )?;
                if !has("main_id") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN main_id INTEGER", [])?;
                }
                g.conn.execute(
                    "CREATE UNIQUE INDEX IF NOT EXISTS users_main_id ON users(main_id) WHERE main_id IS NOT NULL",
                    [],
                )?;
                g.conn.execute(
                    "CREATE TABLE IF NOT EXISTS name_history (user_id INTEGER NOT NULL REFERENCES users(id), \
                     name TEXT NOT NULL COLLATE NOCASE, changed REAL NOT NULL)",
                    [],
                )?;
                g.conn.execute("CREATE INDEX IF NOT EXISTS name_history_name ON name_history(name, changed)", [])?;
                if !g.columns("name_history")?.iter().any(|c| c == "by_admin") {
                    g.conn.execute("ALTER TABLE name_history ADD COLUMN by_admin INTEGER NOT NULL DEFAULT 0", [])?;
                }
                if !has("avatar_blocked") {
                    g.conn.execute("ALTER TABLE users ADD COLUMN avatar_blocked TEXT", [])?;
                }
                let mut st = g.conn.prepare("SELECT username, id_name FROM users WHERE id_name IS NOT NULL")?;
                let rows = st
                    .query_map([], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)))?
                    .collect::<rusqlite::Result<Vec<_>>>()?;
                drop(st);
                g.id_names = rows.into_iter().map(|(n, i)| (py::lower(&n), i)).collect();
                // XUID -> account id: a name whose XUID is another account's is refused (xuid_taken).
                let mut st = g.conn.prepare("SELECT id, username, id_name FROM users ORDER BY id")?;
                let users = st
                    .query_map([], |r| Ok((r.get::<_, i64>(0)?, r.get::<_, String>(1)?, r.get::<_, Option<String>>(2)?)))?
                    .collect::<rusqlite::Result<Vec<_>>>()?;
                drop(st);
                for (uid, name, id_name) in users {
                    let xuid = xuid_for(id_name.as_deref().filter(|s| !s.is_empty()).unwrap_or(&name));
                    match g.xuids.get(&xuid) {
                        // signed up before the check: for the operator to settle
                        Some(first) => warn!("accounts {first} and {uid} share the XUID {xuid:016X}"),
                        None => {
                            g.xuids.insert(xuid, uid);
                        }
                    }
                }
                Ok(())
            })?;
        }
        Ok(Accounts {
            db,
            login_by_ip: RateLimit::new(LOGIN_FAILS_PER_IP, LOGIN_WINDOW),
            login_by_user: RateLimit::new(LOGIN_FAILS_PER_USER, LOGIN_WINDOW),
            register_by_ip: RateLimit::new(REGISTERS_PER_IP, REGISTER_WINDOW),
            seen: Mutex::new(HashMap::new()),
        })
    }

    fn username_row(g: &Inner, username: &str) -> Result<Option<String>> {
        Ok(g.conn
            .query_row("SELECT username FROM users WHERE username = ?", [username], |r| r.get(0))
            .optional()?)
    }

    /// Grant a role from the `roles` table, or clear it with "". Returns the stored username.
    pub fn set_role(&self, username: &str, role: &str) -> Result<String> {
        self.db.lock().tx(|g| {
            let role = if role.is_empty() {
                String::new()
            } else {
                let found: Option<String> =
                    g.conn.query_row("SELECT name FROM roles WHERE name = ?", [role], |r| r.get(0)).optional()?;
                match found {
                    Some(r) => r,
                    None => {
                        let all = role_names(g)?;
                        return api(400, format!("role must be one of: {}", all.join(", ")));
                    }
                }
            };
            let Some(name) = Self::username_row(g, username)? else { return api(404, "no such player") };
            g.conn.execute("UPDATE users SET role = ? WHERE username = ?", params![role, username])?;
            Ok(name)
        })
    }

    /// Every role: {name, color, glow, players, builtin}, built-in ones first, then by name.
    pub fn roles(&self) -> Result<Vec<Value>> {
        let g = self.db.lock();
        let rows: Vec<(String, i64, Option<i64>, i64)> = g
            .conn
            .prepare(
                "SELECT r.name, r.color, r.glow, (SELECT COUNT(*) FROM users u WHERE u.role = r.name) \
                 FROM roles r ORDER BY r.created, r.name",
            )?
            .query_map([], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)))?
            .collect::<rusqlite::Result<_>>()?;
        Ok(rows
            .into_iter()
            .map(|(name, color, glow, players)| {
                let builtin = BUILTIN_ROLES.iter().any(|b| py::lower(b.0) == py::lower(&name));
                json!({"name": name, "color": color, "glow": glow, "players": players, "builtin": builtin})
            })
            .collect())
    }

    /// Adds a role or changes its colours (`old`: the role being edited, which may be renamed;
    /// its players keep it). A built-in role keeps its name.
    pub fn save_role(&self, old: &str, name: &str, color: i64, glow: Option<i64>) -> Result<String> {
        let name = py::strip(name).to_string();
        let ok = (1..=20).contains(&name.chars().count())
            && name.chars().all(|c| c.is_ascii_alphanumeric() || c == ' ' || c == '_' || c == '-');
        if !ok {
            return api(400, "a role name is 1-20 letters, digits, spaces, _ or -");
        }
        if !(0..=0xFF_FFFF).contains(&color) || glow.is_some_and(|g| !(0..=0xFF_FFFF).contains(&g)) {
            return api(400, "colours are 0xRRGGBB");
        }
        let now = now();
        self.db.lock().tx(|g| {
            let other: Option<String> = g
                .conn
                .query_row("SELECT name FROM roles WHERE name = ? AND name != ?", params![name, old], |r| r.get(0))
                .optional()?;
            if other.is_some() {
                return api(409, "a role with that name exists");
            }
            if old.is_empty() {
                g.conn.execute(
                    "INSERT INTO roles (name, color, glow, created) VALUES (?, ?, ?, ?)",
                    params![name, color, glow, now],
                )?;
                return Ok(name.clone());
            }
            let found: Option<String> =
                g.conn.query_row("SELECT name FROM roles WHERE name = ?", [old], |r| r.get(0)).optional()?;
            let Some(found) = found else { return api(404, "no such role") };
            if py::lower(&found) != py::lower(&name) && BUILTIN_ROLES.iter().any(|b| py::lower(b.0) == py::lower(&found)) {
                return api(400, "a built-in role can't be renamed");
            }
            g.conn.execute(
                "UPDATE roles SET name = ?, color = ?, glow = ? WHERE name = ?",
                params![name, color, glow, found],
            )?;
            g.conn.execute("UPDATE users SET role = ? WHERE role = ?", params![name, found])?;
            Ok(name.clone())
        })
    }

    /// Deletes a role and takes it from its players. Returns how many had it.
    pub fn delete_role(&self, name: &str) -> Result<usize> {
        if BUILTIN_ROLES.iter().any(|b| py::lower(b.0) == py::lower(name)) {
            return api(400, "a built-in role can't be deleted");
        }
        self.db.lock().tx(|g| {
            let found: Option<String> =
                g.conn.query_row("SELECT name FROM roles WHERE name = ?", [name], |r| r.get(0)).optional()?;
            let Some(found) = found else { return api(404, "no such role") };
            let n = g.conn.execute("UPDATE users SET role = '' WHERE role = ?", [&found])?;
            g.conn.execute("DELETE FROM roles WHERE name = ?", [&found])?;
            Ok(n)
        })
    }

    pub fn set_verified(&self, username: &str, verified: bool) -> Result<String> {
        self.db.lock().tx(|g| {
            let Some(name) = Self::username_row(g, username)? else { return api(404, "no such player") };
            g.conn.execute("UPDATE users SET verified = ? WHERE username = ?", params![verified as i64, username])?;
            Ok(name)
        })
    }

    /// (the equipped card background, the granted ones: scorer_cards) of an account.
    pub fn card_state(&self, user_id: i64) -> Result<(String, HashSet<String>)> {
        let g = self.db.lock();
        let bg: Option<String> =
            g.conn.query_row("SELECT card_bg FROM users WHERE id = ?", [user_id], |r| r.get(0)).optional()?;
        let Some(bg) = bg else { return api(404, "no such player") };
        let grants: HashSet<String> = scorer_cards_of(&g, user_id)?.into_iter().collect();
        Ok((crate::card_bg::known_or_default(&bg), grants))
    }

    /// How many random backgrounds an account has redeemed.
    pub fn card_redeems(&self, user_id: i64) -> Result<i64> {
        redeems_of(&self.db.lock(), user_id)
    }

    /// Draws one of the random backgrounds the account doesn't hold and unlocks it, for `games` EASHL
    /// games played (card_bg.rs REDEEM_EVERY). Returns it and where the account stands now. Counted and
    /// given in one transaction: two redeems at once can't share a game.
    pub fn redeem_card(&self, user_id: i64, games: i64) -> Result<(&'static str, Value)> {
        use crate::card_bg::{not_held, redeem_state, REDEEM_EVERY};
        self.db.lock().tx(|g| {
            let mut grants: HashSet<String> = scorer_cards_of(g, user_id)?.into_iter().collect();
            let pool = not_held(&grants);
            if pool.is_empty() {
                return api(409, "you have every random banner already");
            }
            let used = redeems_of(g, user_id)?;
            if games / REDEEM_EVERY <= used {
                let more = (used + 1) * REDEEM_EVERY - games;
                return api(409, format!("play {more} more EASHL game{} for the next one", if more == 1 { "" } else { "s" }));
            }
            let card = pool[py::randbelow(pool.len() as u64) as usize];
            g.conn.execute("INSERT INTO card_redeems (user_id, card, redeemed) VALUES (?, ?, ?)", params![user_id, card, now()])?;
            g.conn.execute("INSERT OR IGNORE INTO scorer_cards (user_id, card, granted) VALUES (?, ?, ?)", params![user_id, card, now()])?;
            grants.insert(card.to_string());
            Ok((card, redeem_state(games, used + 1, &grants)))
        })
    }

    pub fn set_card_bg(&self, user_id: i64, bg: &str) -> Result<()> {
        self.db.lock().tx(|g| {
            g.conn.execute("UPDATE users SET card_bg = ? WHERE id = ?", params![bg, user_id])?;
            Ok(())
        })
    }

    pub fn set_name_color(&self, user_id: i64, id: &str) -> Result<()> {
        self.db.lock().tx(|g| {
            g.conn.execute("UPDATE users SET name_color = ? WHERE id = ?", params![id, user_id])?;
            Ok(())
        })
    }

    /// An admin's grant (or revoke) of a scorer card background: the game unlocks a granted one
    /// whatever its challenge (online/client/ui/nhl_scorer_backgrounds.h). Returns the player's name
    /// and every card they hold now.
    pub fn grant_card(&self, username: &str, card: &str, grant: bool) -> Result<(String, Vec<String>)> {
        if !SCORER_CARDS.contains(&card) {
            return api(400, "no such scorer card");
        }
        self.db.lock().tx(|g| {
            let row: Option<(i64, String)> = g
                .conn
                .query_row("SELECT id, username FROM users WHERE username = ?", [username], |r| Ok((r.get(0)?, r.get(1)?)))
                .optional()?;
            let Some((uid, name)) = row else { return api(404, "no such player") };
            if grant {
                g.conn.execute(
                    "INSERT OR IGNORE INTO scorer_cards (user_id, card, granted) VALUES (?, ?, ?)",
                    params![uid, card, now()],
                )?;
            } else {
                g.conn.execute("DELETE FROM scorer_cards WHERE user_id = ? AND card = ?", params![uid, card])?;
                // Taken back while equipped: Classic again (the player re-equips it if earned).
                g.conn.execute(
                    "UPDATE users SET card_bg = ? WHERE id = ? AND card_bg = ?",
                    params![crate::card_bg::CARD_DEFAULT, uid, card],
                )?;
            }
            Ok((name, scorer_cards_of(g, uid)?))
        })
    }

    /// An admin's reset of an unfit username: "Player" + digits, no cooldown, the old name held
    /// for good. Returns (user id, old name, new name).
    pub fn admin_reset_username(&self, username: &str) -> Result<(i64, String, String)> {
        let now = now();
        let out = self.db.lock().tx(|g| {
            let row: Option<(i64, String, Option<String>)> = g
                .conn
                .query_row("SELECT id, username, id_name FROM users WHERE username = ?", [username], |r| {
                    Ok((r.get(0)?, r.get(1)?, r.get(2)?))
                })
                .optional()?;
            let Some((uid, old, id_name)) = row else { return api(404, "no such player") };
            let mut new_name = None;
            for _ in 0..50 {
                let candidate = format!("Player{:06}", py::randbelow(1000000));
                let taken: bool = g
                    .conn
                    .query_row("SELECT 1 FROM users WHERE username = ?", [&candidate], |_| Ok(()))
                    .optional()?
                    .is_some();
                if !taken && !name_held(g, &candidate, uid)? {
                    new_name = Some(candidate);
                    break;
                }
            }
            let Some(new_name) = new_name else { return api(500, "couldn't find a free username") };
            let id_name = id_name.unwrap_or_else(|| old.clone());
            g.conn.execute(
                "UPDATE users SET username = ?, id_name = ?, renamed_at = NULL WHERE id = ?",
                params![new_name, id_name, uid],
            )?;
            g.conn.execute(
                "INSERT INTO name_history (user_id, name, changed, by_admin) VALUES (?, ?, ?, 1)",
                params![uid, old, now],
            )?;
            g.id_names.remove(&py::lower(&old));
            g.id_names.insert(py::lower(&new_name), id_name);
            forget_sessions(g, uid);
            Ok((uid, old, new_name))
        })?;
        info!("account {} was reset to {} by an admin", out.1, out.2);
        Ok(out)
    }

    pub fn admin_reset_avatar(&self, username: &str) -> Result<String> {
        self.db.lock().tx(|g| {
            let row: Option<(String, Option<String>)> = g
                .conn
                .query_row("SELECT username, discord_avatar FROM users WHERE username = ?", [username], |r| {
                    Ok((r.get(0)?, r.get(1)?))
                })
                .optional()?;
            let Some((name, avatar)) = row else { return api(404, "no such player") };
            let Some(avatar) = avatar.filter(|a| !a.is_empty()) else {
                return api(400, "that player has no profile picture");
            };
            g.conn.execute(
                "UPDATE users SET discord_avatar = NULL, avatar_blocked = ? WHERE username = ?",
                params![avatar, username],
            )?;
            Ok(name)
        })
    }

    fn by_names(&self, names: &[String], sql: &str) -> Result<Vec<(String, String)>> {
        let set: HashSet<String> = names.iter().filter(|n| !n.is_empty()).map(|n| py::lower(n)).collect();
        let mut sorted: Vec<String> = set.into_iter().collect();
        sorted.sort();
        let mut out = Vec::new();
        let g = self.db.lock();
        for chunk in sorted.chunks(500) {
            let marks = vec!["?"; chunk.len()].join(",");
            let mut st = g.conn.prepare_cached(&sql.replace("%s", &marks))?;
            let rows = st.query_map(rusqlite::params_from_iter(chunk.iter()), |r| {
                Ok((r.get::<_, String>(0)?, r.get::<_, String>(1).unwrap_or_default()))
            })?;
            for r in rows {
                out.push(r?);
            }
        }
        Ok(out)
    }

    /// The lower-cased usernames among `names` that have the verified badge.
    pub fn verified_names(&self, names: &[String]) -> Result<HashSet<String>> {
        Ok(self
            .by_names(names, "SELECT username, '' FROM users WHERE verified != 0 AND username IN (%s)")?
            .into_iter()
            .map(|(n, _)| py::lower(&n))
            .collect())
    }

    /// Those of these accounts that picked a colour for their name (lower case).
    pub fn picked_color(&self, names: &[String]) -> Result<HashSet<String>> {
        Ok(self
            .by_names(names, "SELECT username, '' FROM users WHERE name_color != 'auto' AND username IN (%s)")?
            .into_iter()
            .map(|(n, _)| py::lower(&n))
            .collect())
    }

    /// Discord pictures by lower-cased username, for the accounts that have one.
    pub fn avatars(&self, names: &[String]) -> Result<HashMap<String, String>> {
        Ok(self
            .by_names(
                names,
                "SELECT username, discord_avatar FROM users WHERE discord_avatar IS NOT NULL AND username IN (%s)",
            )?
            .into_iter()
            .map(|(n, a)| (py::lower(&n), a))
            .collect())
    }

    /// Accounts whose username the current rules would refuse (made before them).
    pub fn refused_names(&self) -> Result<Vec<String>> {
        let names: Vec<String> = {
            let g = self.db.lock();
            let mut st = g.conn.prepare("SELECT username FROM users WHERE main_id IS NULL")?;
            let v = st.query_map([], |r| r.get(0))?.collect::<rusqlite::Result<Vec<_>>>()?;
            v
        };
        Ok(names.into_iter().filter(|n| name_problem(Some(n)).is_some() && py::lower(n) != "rinkside").collect())
    }

    pub fn role(&self, user_id: i64) -> Result<String> {
        let g = self.db.lock();
        Ok(g.conn
            .query_row("SELECT role FROM users WHERE id = ?", [user_id], |r| r.get(0))
            .optional()?
            .unwrap_or_default())
    }

    pub fn register(&self, username: &Value, password: &Value, ip: &str) -> Result<String> {
        let wait = self.register_by_ip.wait(ip);
        if wait > 0 {
            return Err(too_many(wait));
        }
        if let Some(problem) = name_problem(username.as_str()) {
            return api(400, problem);
        }
        let username = username.as_str().unwrap();
        if py::lower(username) == "rinkside" {
            return api(409, "username taken");
        }
        if len_or_empty(password)? < MIN_PASSWORD {
            return api(400, format!("password must be at least {MIN_PASSWORD} characters"));
        }
        {
            // before the costly hash: a taken name is refused for nothing
            let g = self.db.lock();
            let exists = g
                .conn
                .query_row("SELECT 1 FROM users WHERE username = ?", [username], |_| Ok(()))
                .optional()?
                .is_some();
            if exists || name_held(&g, username, 0)? || xuid_taken(&g, username, 0) {
                return api(409, "username is taken");
            }
        }
        let salt = py::random_bytes(16);
        let pw_hash = hash_password(&str_or_empty(password)?, &salt);
        let created = self.db.lock().tx(|g| {
            if name_held(g, username, 0)? || xuid_taken(g, username, 0) {
                return api(409, "username is taken");
            }
            match g.conn.execute(
                "INSERT INTO users (username, pw_salt, pw_hash, created) VALUES (?, ?, ?, ?)",
                params![username, salt, pw_hash, now()],
            ) {
                Ok(_) => {
                    let uid = g.conn.last_insert_rowid();
                    g.xuids.insert(xuid_for(username), uid);
                    Ok(uid)
                }
                Err(e) if is_integrity(&e) => api(409, "username is taken"),
                Err(e) => Err(e.into()),
            }
        })?;
        self.register_by_ip.add(ip);
        self.new_session(created)
    }

    pub fn login(&self, username: &Value, password: &Value, ip: &str) -> Result<(String, String)> {
        let username = str_or_empty(username)?;
        let user_key = py::lower(&username);
        let wait = self.login_by_ip.wait(ip).max(self.login_by_user.wait(&user_key));
        if wait > 0 {
            return Err(too_many(wait));
        }
        let row: Option<(i64, String, Vec<u8>, Vec<u8>)> = {
            let g = self.db.lock();
            g.conn
                .query_row(
                    "SELECT id, username, pw_salt, pw_hash FROM users WHERE username = ?",
                    [&username],
                    |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?)),
                )
                .optional()?
        };
        // Hash even for unknown users so response time doesn't reveal which exist.
        let salt = row.as_ref().map(|r| r.2.clone()).unwrap_or_else(|| vec![0u8; 16]);
        let candidate = hash_password(&str_or_empty(password)?, &salt);
        match row {
            Some((id, name, _, stored)) if ct_eq(&candidate, &stored) => {
                self.login_by_user.clear(&user_key);
                Ok((self.new_session(id)?, name))
            }
            _ => {
                self.login_by_ip.add(ip);
                self.login_by_user.add(&user_key);
                api(401, "wrong username or password")
            }
        }
    }

    /// The XUID an account's game signs in with: built from the name it signed up with.
    pub fn xuid(&self, username: &str) -> u64 {
        let g = self.db.lock();
        match g.id_names.get(&py::lower(username)) {
            Some(id_name) => xuid_for(id_name),
            None => xuid_for(username),
        }
    }

    /// {"id_name", "next_rename"}
    pub fn name_info(&self, user_id: i64) -> Result<Map<String, Value>> {
        let row: Option<(String, Option<String>, Option<f64>)> = {
            let g = self.db.lock();
            g.conn
                .query_row("SELECT username, id_name, renamed_at FROM users WHERE id = ?", [user_id], |r| {
                    Ok((r.get(0)?, r.get(1)?, r.get(2)?))
                })
                .optional()?
        };
        let Some((name, id_name, renamed_at)) = row else { return api(401, "not logged in") };
        let next_rename = match renamed_at.filter(|t| *t != 0.0) {
            Some(t) if t + RENAME_COOLDOWN > now() => json!(t + RENAME_COOLDOWN),
            _ => json!(0),
        };
        let mut m = Map::new();
        m.insert("id_name".into(), json!(id_name.filter(|s| !s.is_empty()).unwrap_or(name)));
        m.insert("next_rename".into(), next_rename);
        Ok(m)
    }

    /// A new username: capitals only is free; any other waits RENAME_COOLDOWN after the last.
    pub fn rename(&self, user_id: i64, new_name: &str) -> Result<Map<String, Value>> {
        self.rename_as(user_id, new_name, false)
    }

    /// `rename`; `by_admin`: an admin's edit (admin players/<name>/username), with no cooldown and
    /// the player's own cooldown left as it was.
    pub fn rename_as(&self, user_id: i64, new_name: &str, by_admin: bool) -> Result<Map<String, Value>> {
        let new_name = py::strip(new_name).to_string();
        if let Some(problem) = name_problem(Some(&new_name)) {
            return api(400, problem);
        }
        if py::lower(&new_name) == "rinkside" {
            return api(409, "username is taken");
        }
        let now = now();
        let old = self.db.lock().tx(|g| {
            let row: Option<(String, Option<String>, Option<f64>)> = g
                .conn
                .query_row("SELECT username, id_name, renamed_at FROM users WHERE id = ?", [user_id], |r| {
                    Ok((r.get(0)?, r.get(1)?, r.get(2)?))
                })
                .optional()?;
            let Some((old, id_name, renamed_at)) = row else { return api(401, "not logged in") };
            if new_name == old {
                return api(400, "that is already your username");
            }
            let capitals_only = py::lower(&new_name) == py::lower(&old);
            if !capitals_only && !by_admin {
                let wait = renamed_at.unwrap_or(0.0) + RENAME_COOLDOWN - now;
                if wait > 0.0 {
                    let days = py::round(wait / 86400.0).max(1);
                    let plural = if days != 1 { "s" } else { "" };
                    return api(429, format!("you can change your username again in {days} day{plural}"));
                }
            }
            if !capitals_only {
                let taken = g
                    .conn
                    .query_row("SELECT 1 FROM users WHERE username = ? AND id != ?", params![new_name, user_id], |_| Ok(()))
                    .optional()?
                    .is_some();
                if taken || name_held(g, &new_name, user_id)? || xuid_taken(g, &new_name, user_id) {
                    return api(409, "username is taken");
                }
            }
            let id_name = id_name.filter(|s| !s.is_empty()).unwrap_or_else(|| old.clone());
            let renamed: Option<f64> = if capitals_only || by_admin { renamed_at } else { Some(now) };
            g.conn.execute(
                "UPDATE users SET username = ?, id_name = ?, renamed_at = ? WHERE id = ?",
                params![new_name, id_name, renamed, user_id],
            )?;
            if !capitals_only {
                g.conn.execute(
                    "INSERT INTO name_history (user_id, name, changed) VALUES (?, ?, ?)",
                    params![user_id, old, now],
                )?;
            }
            g.id_names.remove(&py::lower(&old));
            g.id_names.insert(py::lower(&new_name), id_name);
            forget_sessions(g, user_id);
            Ok(old)
        })?;
        info!("account {old} is now {new_name}");
        let mut out = Map::new();
        out.insert("username".into(), json!(new_name));
        out.extend(self.name_info(user_id)?);
        Ok(out)
    }

    /// (id, username) of the account named `username` now, else of the one that had it last.
    pub fn resolve(&self, username: &str) -> Result<Option<(i64, String)>> {
        resolve_locked(&self.db.lock(), username)
    }

    pub fn logout(&self, token: &str) -> Result<()> {
        let h = hash_token(token);
        self.db.lock().tx(|g| {
            g.conn.execute("DELETE FROM sessions WHERE token_hash = ?", [h.as_slice()])?;
            g.auth_cache.remove(&h);
            Ok(())
        })
    }

    /// Every sign-in and game ticket of an account ends (a ban, Moderation::ban).
    pub fn end_sessions(&self, user_id: i64) -> Result<()> {
        self.db.lock().tx(|g| {
            g.conn.execute("DELETE FROM sessions WHERE user_id = ?", [user_id])?;
            g.conn.execute("DELETE FROM game_tickets WHERE user_id = ?", [user_id])?;
            forget_sessions(g, user_id);
            Ok(())
        })
    }

    /// A new password (the current one must be right, unless `reset`); every sign-in ends
    /// but a new one, returned.
    pub fn change_password(&self, user_id: i64, password: &Value, new_password: &Value, reset: bool) -> Result<String> {
        if len_or_empty(new_password)? < MIN_PASSWORD {
            return api(400, format!("password must be at least {MIN_PASSWORD} characters"));
        }
        let key = format!("id:{user_id}");
        let wait = self.login_by_user.wait(&key);
        if wait > 0 {
            return Err(too_many(wait));
        }
        let row: Option<(Vec<u8>, Vec<u8>, i64)> = {
            let g = self.db.lock();
            g.conn
                .query_row("SELECT pw_salt, pw_hash, pw_set FROM users WHERE id = ?", [user_id], |r| {
                    Ok((r.get(0)?, r.get(1)?, r.get(2)?))
                })
                .optional()?
        };
        let Some((salt, pw_hash, pw_set)) = row else { return internal("cannot unpack non-iterable NoneType") };
        // An account made with Discord has no password yet: its first one needs no current one.
        if pw_set != 0 && !reset && !ct_eq(&hash_password(&str_or_empty(password)?, &salt), &pw_hash) {
            self.login_by_user.add(&key);
            return api(403, "the current password is wrong");
        }
        let salt = py::random_bytes(16);
        let new_hash = hash_password(&str_or_empty(new_password)?, &salt);
        self.db.lock().tx(|g| {
            g.conn.execute(
                "UPDATE users SET pw_salt = ?, pw_hash = ?, pw_set = 1 WHERE id = ?",
                params![salt, new_hash, user_id],
            )?;
            g.conn.execute("DELETE FROM sessions WHERE user_id = ?", [user_id])?;
            g.conn.execute("DELETE FROM game_tickets WHERE user_id = ?", [user_id])?;
            forget_sessions(g, user_id);
            Ok(())
        })?;
        self.new_session(user_id)
    }

    pub fn new_session(&self, user_id: i64) -> Result<String> {
        let token = py::token_urlsafe(32);
        self.db.lock().tx(|g| {
            g.conn.execute("DELETE FROM sessions WHERE expires < ?", [now()])?;
            g.conn.execute(
                "INSERT INTO sessions (token_hash, user_id, expires) VALUES (?, ?, ?)",
                params![hash_token(&token).as_slice(), user_id, now() + TOKEN_TTL],
            )?;
            Ok(())
        })?;
        Ok(token)
    }

    // --- Discord (DiscordAuth) ---

    /// {"discord": {"id", "name", "avatar"} or None, "has_password"}: for /api/me.
    pub fn discord_info(&self, user_id: i64) -> Result<Map<String, Value>> {
        let row: Option<(Option<String>, Value, Value, i64)> = {
            let g = self.db.lock();
            g.conn
                .query_row(
                    "SELECT discord_id, discord_name, discord_avatar, pw_set FROM users WHERE id = ?",
                    [user_id],
                    |r| Ok((r.get(0)?, crate::db::json(r.get_ref(1)?), crate::db::json(r.get_ref(2)?), r.get(3)?)),
                )
                .optional()?
        };
        let Some((id, name, avatar, pw_set)) = row else { return api(401, "not logged in") };
        let mut m = Map::new();
        m.insert(
            "discord".into(),
            match id.filter(|s| !s.is_empty()) {
                Some(id) => json!({"id": id, "name": name, "avatar": avatar}),
                None => Value::Null,
            },
        );
        m.insert("has_password".into(), json!(pw_set != 0));
        Ok(m)
    }

    /// An account's name (the Discord webhook's embeds).
    pub fn username_of(&self, user_id: i64) -> Result<Option<String>> {
        let g = self.db.lock();
        Ok(g.conn.query_row("SELECT username FROM users WHERE id = ?", [user_id], |r| r.get(0)).optional()?)
    }

    pub fn user_for_discord(&self, discord_id: &str) -> Result<Option<(i64, String)>> {
        let g = self.db.lock();
        Ok(g.conn
            .query_row("SELECT id, username FROM users WHERE discord_id = ?", [discord_id], |r| Ok((r.get(0)?, r.get(1)?)))
            .optional()?)
    }

    /// Ties a Discord account (id, name, avatar) to this one, or refreshes its name and picture.
    pub fn link_discord(&self, user_id: i64, id: &str, name: &str, avatar: &str) -> Result<()> {
        if let Some((owner, owner_name)) = self.user_for_discord(id)? {
            if owner != user_id {
                return api(409, format!("that Discord account is already linked to {owner_name}"));
            }
        }
        self.db.lock().tx(|g| {
            let row: Option<Option<String>> = g
                .conn
                .query_row("SELECT discord_id FROM users WHERE id = ?", [user_id], |r| r.get(0))
                .optional()?;
            let Some(current) = row else { return api(401, "not logged in") };
            if current.as_deref().is_some_and(|c| !c.is_empty() && c != id) {
                return api(409, "this account is linked to another Discord account; unlink it first");
            }
            let sql = format!(
                "UPDATE users SET discord_id = ?, discord_name = ?, discord_avatar = {UNBLOCKED}, discord_checked = ? WHERE id = ?"
            );
            match g.conn.execute(&sql, params![id, name, avatar, avatar, now(), user_id]) {
                Ok(_) => Ok(()),
                Err(e) if is_integrity(&e) => {
                    api(409, "that Discord account is already linked to another RinkSide account")
                }
                Err(e) => Err(e.into()),
            }
        })
    }

    pub fn unlink_discord(&self, user_id: i64) -> Result<()> {
        self.db.lock().tx(|g| {
            let row: Option<i64> =
                g.conn.query_row("SELECT pw_set FROM users WHERE id = ?", [user_id], |r| r.get(0)).optional()?;
            let Some(pw_set) = row else { return api(401, "not logged in") };
            if pw_set == 0 {
                // Its only way in: unlinking would lock the player out.
                return api(409, "set a password first: this account signs in only with Discord");
            }
            g.conn.execute(
                "UPDATE users SET discord_id = NULL, discord_name = NULL, discord_avatar = NULL, \
                 discord_checked = NULL, avatar_blocked = NULL WHERE id = ?",
                [user_id],
            )?;
            Ok(())
        })
    }

    /// A temporary password for an account: (the account's name, the password).
    pub fn admin_reset_password(&self, username: &str) -> Result<(String, String)> {
        let row: Option<(i64, String)> = {
            let g = self.db.lock();
            g.conn
                .query_row("SELECT id, username FROM users WHERE username = ? COLLATE NOCASE", [username], |r| {
                    Ok((r.get(0)?, r.get(1)?))
                })
                .optional()?
        };
        let Some((uid, name)) = row else { return api(404, format!("no account named {username}")) };
        let temp = (0..3).map(|_| py::token_hex(2)).collect::<Vec<_>>().join("-");
        self.change_password(uid, &json!(""), &json!(temp), true)?;
        Ok((name, temp))
    }

    /// Linked accounts whose picture was last looked up before `before`, oldest first.
    pub fn discord_due(&self, before: f64, limit: i64) -> Result<Vec<(i64, String)>> {
        let g = self.db.lock();
        let mut st = g.conn.prepare(
            "SELECT id, discord_id FROM users WHERE discord_id IS NOT NULL \
             AND COALESCE(discord_checked, 0) < ? ORDER BY COALESCE(discord_checked, 0) LIMIT ?",
        )?;
        let v = st.query_map(params![before, limit], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<rusqlite::Result<Vec<_>>>()?;
        Ok(v)
    }

    /// (Discord id, when its picture was last looked up) for a linked account.
    pub fn discord_link_of(&self, user_id: i64) -> Result<Option<(String, f64)>> {
        let g = self.db.lock();
        Ok(g.conn
            .query_row(
                "SELECT discord_id, COALESCE(discord_checked, 0) FROM users WHERE id = ? AND discord_id IS NOT NULL",
                [user_id],
                |r| Ok((r.get(0)?, crate::db::num(r.get_ref(1)?))),
            )
            .optional()?)
    }

    /// The Discord account's current name and picture (None: only note the lookup).
    pub fn refresh_discord(&self, user_id: i64, discord_id: &str, profile: Option<(&str, &str)>) -> Result<()> {
        self.db.lock().tx(|g| {
            match profile {
                None => g.conn.execute(
                    "UPDATE users SET discord_checked = ? WHERE id = ? AND discord_id = ?",
                    params![now(), user_id, discord_id],
                )?,
                Some((name, avatar)) => g.conn.execute(
                    &format!(
                        "UPDATE users SET discord_name = ?, discord_avatar = {UNBLOCKED}, discord_checked = ? \
                         WHERE id = ? AND discord_id = ?"
                    ),
                    params![name, avatar, avatar, now(), user_id, discord_id],
                )?,
            };
            Ok(())
        })
    }

    /// A new account for a Discord account (id, username, name, avatar): its username from
    /// the Discord one, made to fit, digits added when taken; no password until one is set.
    pub fn register_discord(&self, id: &str, discord_username: &str, name: &str, avatar: &str, ip: &str) -> Result<(i64, String)> {
        let wait = self.register_by_ip.wait(ip);
        if wait > 0 {
            return Err(too_many(wait));
        }
        let mut base: String =
            discord_username.replace('.', "_").chars().filter(|c| c.is_ascii_alphanumeric() || *c == '_').collect();
        while base.contains("__") {
            base = base.replace("__", "_");
        }
        let base_trimmed = base.trim_matches('_');
        let mut base = py::cut(base_trimmed, 15).trim_end_matches('_').to_string();
        if base.chars().count() < 3 || py::lower(&base) == "rinkside" {
            base = py::cut(&format!("player_{base}"), 15).trim_end_matches('_').to_string();
        }
        if name_problem(Some(&base)).is_some() || name_problem(Some(py::cut(&base, 11))).is_some() {
            base = "player".into(); // nothing of a refused Discord name is kept
        }
        let salt = py::random_bytes(16);
        let unusable = hash_password(&py::token_urlsafe(32), &salt);
        for attempt in 0..20 {
            let candidate =
                if attempt == 0 { base.clone() } else { format!("{}{:04}", py::cut(&base, 11), py::randbelow(10000)) };
            if name_problem(Some(&candidate)).is_some() {
                continue;
            }
            let made = self.db.lock().tx(|g| {
                if name_held(g, &candidate, 0)? || xuid_taken(g, &candidate, 0) {
                    return Ok(None);
                }
                match g.conn.execute(
                    "INSERT INTO users (username, pw_salt, pw_hash, created, pw_set, discord_id, \
                     discord_name, discord_avatar) VALUES (?, ?, ?, ?, 0, ?, ?, ?)",
                    params![candidate, salt, unusable, now(), id, name, avatar],
                ) {
                    Ok(_) => {
                        let uid = g.conn.last_insert_rowid();
                        g.xuids.insert(xuid_for(&candidate), uid);
                        Ok(Some(Ok(uid)))
                    }
                    Err(e) if is_integrity(&e) => Ok(Some(Err(()))),
                    Err(e) => Err(e.into()),
                }
            })?;
            match made {
                None => continue,
                Some(Ok(uid)) => {
                    self.register_by_ip.add(ip);
                    return Ok((uid, candidate));
                }
                Some(Err(())) => {
                    if let Some(found) = self.user_for_discord(id)? {
                        return Ok(found); // signed up meanwhile: that account
                    }
                }
            }
        }
        api(409, "couldn't find a free username; sign up with a username instead")
    }

    /// The staging account of a main-server dev account (--main-server-url): made on its first
    /// sign-in with no usable password, renamed when it was renamed there, and a dev.
    pub fn link_main(&self, main_id: i64, username: &str) -> Result<i64> {
        let taken = || api(409, "that name is taken on the staging server");
        let salt = py::random_bytes(16);
        let unusable = py::random_bytes(32); // no password hashes to it (no scrypt under the lock)
        self.db.lock().tx(|g| {
            let row: Option<(i64, String, Option<String>)> = g
                .conn
                .query_row("SELECT id, username, id_name FROM users WHERE main_id = ?", [main_id], |r| {
                    Ok((r.get(0)?, r.get(1)?, r.get(2)?))
                })
                .optional()?;
            let uid = row.as_ref().map(|r| r.0).unwrap_or(0);
            if row.as_ref().is_none_or(|r| r.1 != username) {
                let other = g
                    .conn
                    .query_row("SELECT 1 FROM users WHERE username = ? AND id != ?", params![username, uid], |_| Ok(()))
                    .optional()?
                    .is_some();
                if other || name_held(g, username, uid)? || xuid_taken(g, username, uid) {
                    return taken();
                }
            }
            let Some((uid, old, id_name)) = row else {
                return match g.conn.execute(
                    "INSERT INTO users (username, pw_salt, pw_hash, created, pw_set, role, main_id) \
                     VALUES (?, ?, ?, ?, 0, 'dev', ?)",
                    params![username, salt, unusable, now(), main_id],
                ) {
                    Ok(_) => {
                        let uid = g.conn.last_insert_rowid();
                        g.xuids.insert(xuid_for(username), uid);
                        Ok(uid)
                    }
                    Err(e) if is_integrity(&e) => taken(),
                    Err(e) => Err(e.into()),
                };
            };
            if old != username {
                // As rename(): the XUID stays built from the first name, so the staging saves stay.
                let id_name = id_name.filter(|s| !s.is_empty()).unwrap_or_else(|| old.clone());
                g.conn.execute("UPDATE users SET username = ?, id_name = ? WHERE id = ?", params![username, id_name, uid])?;
                g.id_names.remove(&py::lower(&old));
                g.id_names.insert(py::lower(username), id_name);
            }
            g.conn.execute("UPDATE users SET role = 'dev' WHERE id = ?", [uid])?;
            Ok(uid)
        })
    }
    /// A ticket the launcher gives the game: proof of the account for the game tunnel and
    /// the Blaze sign-in.
    pub fn new_game_ticket(&self, user_id: i64, version: &Value, platform: &Value) -> Result<String> {
        let ticket = py::token_urlsafe(24);
        let now = now();
        self.db.lock().tx(|g| {
            g.conn.execute("DELETE FROM game_tickets WHERE expires < ?", [now])?;
            g.conn.execute(
                "INSERT INTO game_tickets (ticket_hash, user_id, expires, version, platform) VALUES (?, ?, ?, ?, ?)",
                params![hash_token(&ticket).as_slice(), user_id, now + TICKET_TTL_GAME, version.as_str(), platform.as_str()],
            )?;
            Ok(())
        })?;
        Ok(ticket)
    }

    pub fn user_for_ticket(&self, ticket: &str) -> Result<Option<(i64, String)>> {
        Ok(self.ticket_info(ticket, "")?.map(|t| (t.0, t.1)))
    }

    /// (user id, username, launcher version, platform) of a live game ticket; `ip`: the game's
    /// address in the tunnel, logged against the account (`note_ip` "game").
    pub fn ticket_info(&self, ticket: &str, ip: &str) -> Result<Option<(i64, String, Value, Value)>> {
        let info = self.ticket_row(ticket)?;
        if let Some(i) = info.as_ref().filter(|_| !ip.is_empty()) {
            self.note_ip(i.0, "game", ip)?;
        }
        Ok(info)
    }

    /// Logs an address an account was seen from ("web": the launcher's or website's signed-in
    /// requests; "game": a game in the tunnel), for telling accounts apart (`ip_report`). One row
    /// per account, kind and address; written at most once per IP_LOG_EVERY each.
    pub fn note_ip(&self, user_id: i64, kind: &str, ip: &str) -> Result<()> {
        if ip.is_empty() {
            return Ok(());
        }
        let now = now();
        let key = (user_id, kind.to_string(), ip.to_string());
        let mut g = self.db.lock();
        if g.ip_noted.get(&key).is_some_and(|t| now - t < IP_LOG_EVERY) {
            return Ok(());
        }
        if g.ip_noted.len() >= AUTH_CACHE_MAX {
            g.ip_noted.clear();
        }
        g.ip_noted.insert(key, now);
        g.conn.execute(
            "INSERT INTO ip_log (user_id, kind, ip, first_seen, last_seen) VALUES (?, ?, ?, ?, ?) \
             ON CONFLICT (user_id, kind, ip) DO UPDATE SET last_seen = excluded.last_seen, times = times + 1",
            params![user_id, kind, ip, now, now],
        )?;
        Ok(())
    }

    /// An account's logged addresses and, for each, the other accounts seen on it.
    pub fn ip_report(&self, name: &str) -> Result<Value> {
        let g = self.db.lock();
        let user: Option<(i64, String, Option<String>)> = g
            .conn
            .query_row("SELECT id, username, discord_id FROM users WHERE username = ?", [name], |r| {
                Ok((r.get(0)?, r.get(1)?, r.get(2)?))
            })
            .optional()?;
        let Some((uid, username, discord_id)) = user else { return api(404, "no such player") };
        let rows: Vec<(String, String, f64, f64, i64)> = g
            .conn
            .prepare(
                "SELECT ip, kind, first_seen, last_seen, times FROM ip_log WHERE user_id = ? ORDER BY last_seen DESC",
            )?
            .query_map([uid], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))?
            .collect::<rusqlite::Result<_>>()?;
        let mut ips = Vec::new();
        for (ip, kind, first, last, times) in rows {
            let also: Vec<Value> = g
                .conn
                .prepare(
                    "SELECT DISTINCT x.username, x.discord_id FROM ip_log l JOIN users x ON x.id = l.user_id \
                     WHERE l.ip = ? AND l.user_id != ? ORDER BY x.username",
                )?
                .query_map(params![ip, uid], |r| {
                    let d: Option<String> = r.get(1)?;
                    Ok(json!({"username": r.get::<_, String>(0)?, "discord_id": d.filter(|d| !d.is_empty())}))
                })?
                .collect::<rusqlite::Result<_>>()?;
            ips.push(json!({"ip": ip, "kind": kind, "first_seen": first, "last_seen": last, "times": times, "also": also}));
        }
        Ok(json!({"username": username, "discord_id": discord_id.filter(|d| !d.is_empty()), "ips": ips}))
    }

    fn ticket_row(&self, ticket: &str) -> Result<Option<(i64, String, Value, Value)>> {
        let g = self.db.lock();
        let row: Option<(i64, String, f64, Value, Value)> = g
            .conn
            .query_row(
                "SELECT u.id, u.username, t.expires, t.version, t.platform FROM game_tickets t \
                 JOIN users u ON u.id = t.user_id WHERE t.ticket_hash = ?",
                [hash_token(ticket).as_slice()],
                |r| Ok((r.get(0)?, r.get(1)?, crate::db::num(r.get_ref(2)?), crate::db::json(r.get_ref(3)?), crate::db::json(r.get_ref(4)?))),
            )
            .optional()?;
        Ok(row.filter(|r| r.2 >= now()).map(|r| (r.0, r.1, r.3, r.4)))
    }

    pub fn authenticate(&self, token: &str) -> Result<(i64, String)> {
        self.authenticate_seen(token, true)
    }

    /// (id, username) of a session; `seen` counts it as a signed-in request (seen_recently) and
    /// caches it (without, a sign-in that was just made: an out-of-process --reset-password ends
    /// it at once, as before the sign-in gate looked it up).
    pub fn authenticate_seen(&self, token: &str, seen: bool) -> Result<(i64, String)> {
        let h = hash_token(token);
        let now = now();
        let row = {
            let mut g = self.db.lock();
            match g.auth_cache.get(&h) {
                Some(hit) if now - hit.3 <= AUTH_CACHE_TTL => Some((hit.0, hit.1.clone(), hit.2)),
                _ => {
                    let row: Option<(i64, String, f64)> = g
                        .conn
                        .prepare_cached(
                            "SELECT u.id, u.username, s.expires FROM sessions s JOIN users u ON u.id = s.user_id \
                             WHERE s.token_hash = ?",
                        )?
                        .query_row([h.as_slice()], |r| Ok((r.get(0)?, r.get(1)?, crate::db::num(r.get_ref(2)?))))
                        .optional()?;
                    if let Some(r) = row.as_ref().filter(|_| seen) {
                        if g.auth_cache.len() >= AUTH_CACHE_MAX {
                            g.auth_cache.clear();
                        }
                        g.auth_cache.insert(h, (r.0, r.1.clone(), r.2, now));
                    }
                    row
                }
            }
        };
        match row {
            Some((uid, name, expires)) if expires >= now => {
                if seen {
                    self.seen.lock().unwrap().insert(uid, (name.clone(), now));
                }
                Ok((uid, name))
            }
            _ => api(401, "not logged in"),
        }
    }

    /// Usernames that made a signed-in request in the last ONLINE_TTL seconds.
    pub fn seen_recently(&self) -> Vec<String> {
        let now = now();
        let mut seen = self.seen.lock().unwrap();
        seen.retain(|_, (_, t)| now - *t <= ONLINE_TTL);
        let mut names: Vec<String> = seen.values().map(|(n, _)| n.clone()).collect();
        drop(seen);
        py::sort_lower(&mut names);
        names
    }
}

/// `_name_held_locked`: a sign-up name of another account, a name given up within
/// RENAME_COOLDOWN, or one an admin reset (held for good).
pub fn name_held(g: &Inner, name: &str, user_id: i64) -> Result<bool> {
    Ok(g.conn
        .prepare_cached(
            "SELECT 1 FROM users WHERE id_name = ? AND id != ? UNION ALL \
             SELECT 1 FROM name_history WHERE name = ? AND (by_admin != 0 OR (user_id != ? AND changed > ?))",
        )?
        .query_row(params![name, user_id, name, user_id, now() - RENAME_COOLDOWN], |_| Ok(()))
        .optional()?
        .is_some())
}

/// `_xuid_taken_locked`: another account's XUID is the one `name` hashes to, so a game signed
/// in with the name would be that account to the tunnel, Blaze and GM Connected.
pub fn xuid_taken(g: &Inner, name: &str, user_id: i64) -> bool {
    g.xuids.get(&xuid_for(name)).is_some_and(|owner| *owner != user_id)
}

pub fn resolve_locked(g: &Inner, username: &str) -> Result<Option<(i64, String)>> {
    let row = g
        .conn
        .prepare_cached("SELECT id, username FROM users WHERE username = ?")?
        .query_row([username], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?;
    if row.is_some() {
        return Ok(row);
    }
    Ok(g.conn
        .prepare_cached(
            "SELECT u.id, u.username FROM name_history h JOIN users u ON u.id = h.user_id \
             WHERE h.name = ? ORDER BY h.changed DESC LIMIT 1",
        )?
        .query_row([username], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?)
}

/// Drops an account's cached sign-ins (its sessions ended, or its name changed).
/// The role names, oldest first.
fn role_names(g: &Inner) -> Result<Vec<String>> {
    Ok(g.conn
        .prepare("SELECT name FROM roles ORDER BY created, name")?
        .query_map([], |r| r.get(0))?
        .collect::<rusqlite::Result<_>>()?)
}

pub fn forget_sessions(g: &mut Inner, user_id: i64) {
    g.auth_cache.retain(|_, v| v.0 != user_id);
}

/// Logs accounts whose username breaks today's rules (the startup name check).
pub fn warn_refused_names(accounts: &Accounts) {
    match accounts.refused_names() {
        Ok(refused) if !refused.is_empty() => {
            let shown: Vec<&str> = refused.iter().take(50).map(|s| s.as_str()).collect();
            warn!("{} username(s) break the username rules: {}", refused.len(), shown.join(", "));
        }
        Ok(_) => {}
        Err(e) => crate::error!("name check: {e:?}"),
    }
}

/// The scorer card backgrounds an admin can grant: the ids in online/client/ui/nhl_scorer_backgrounds.cpp
/// (kBackgrounds) past the default.
pub const SCORER_CARDS: &[&str] = &[
    "frozen_pond", "retro_arcade", "neon", "zamboni", "broadcast", "tournament_champion",
    "frutiger_aero", "frutiger_metro", "y2k_chrome", "vaporwave", "northern_lights", "goal_light",
    "piracy_screen",
    "duck_pond", "shark_week", "space_cat", "penguin_slide", "angry_goose", "octo_toss", "capybara_spa",
    "dino_skate", "jellyfish_drift", "crab_rave", "koi_pond", "trash_panda", "yeti_sighting", "pizza_party",
    "donut_shop", "ramen_night", "sushi_train", "movie_night", "maple_stack", "beam_me_up", "potion_lab",
    "ghost_party", "disco_fever", "kaiju_attack", "pixel_quest", "pinball", "claw_machine", "bubble_hockey",
    "lava_lamp", "mixtape", "flying_toast", "screensaver", "cherry_blossom", "campfire", "thunderstorm",
    "great_wave", "snow_globe", "hot_air_balloons", "comic_pow", "chalk_talk",
];

fn redeems_of(g: &Inner, user_id: i64) -> Result<i64> {
    Ok(g.conn.query_row("SELECT COUNT(*) FROM card_redeems WHERE user_id = ?", [user_id], |r| r.get(0))?)
}

/// The cards granted to a player, in SCORER_CARDS order.
pub fn scorer_cards_of(g: &Inner, user_id: i64) -> Result<Vec<String>> {
    let held: Vec<String> = g
        .conn
        .prepare_cached("SELECT card FROM scorer_cards WHERE user_id = ?")?
        .query_map([user_id], |r| r.get(0))?
        .collect::<rusqlite::Result<_>>()?;
    Ok(SCORER_CARDS.iter().filter(|c| held.iter().any(|h| h == *c)).map(|c| c.to_string()).collect())
}
