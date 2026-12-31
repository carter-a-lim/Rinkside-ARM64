//! gmconnected.py's `Store` and `_Tx`: the leagues in SQLite (gmconnected.db, the same schema
//! and migrations), the one lock every league request waits on, and the parsed records of the
//! most recently used leagues.

use super::json::{self, fail, Fail, Interner, J, R};
use super::rules;
use indexmap::IndexMap;
use rusqlite::types::{ToSqlOutput, Value as SqlValue, ValueRef};
use rusqlite::{Connection, ToSql};
use std::collections::HashMap;
use std::sync::{Arc, Mutex, MutexGuard};
use std::time::{Duration, Instant};

/// Leagues whose records stay parsed in memory, at most (Store.CACHED_LEAGUES).
pub const CACHED_LEAGUES: usize = 6;
/// ... and for this long after a league's last request: each holds ~20 MB, and reading it again takes one request
/// a fraction of a second.
const LEAGUE_IDLE: Duration = Duration::from_secs(300);
pub const TICK_SNAPSHOT_DAYS: f64 = 7.0;

/// `LEAGUE_IDLE`, or the harness' shorter time.
pub fn league_idle() -> Duration {
    static IDLE: std::sync::LazyLock<Duration> = std::sync::LazyLock::new(|| {
        std::env::var("RINKSIDE_TEST_LEAGUE_IDLE_MS").ok().and_then(|v| v.parse().ok()).map(Duration::from_millis).unwrap_or(LEAGUE_IDLE)
    });
    *IDLE
}

/// A collection's records by stored key, in Python's dict order.
pub type Coll = IndexMap<Box<str>, Arc<J>>;

pub struct Inner {
    pub conn: Connection,
    cache: HashMap<(i64, String), Coll>,
    /// league -> its last use, the least recently used first
    recent: IndexMap<i64, Instant>,
    /// the persona whose request this is
    pub who: i64,
    pub moves: super::advance::Moves,
    /// (league, persona) -> the last players he added: the request, when, their ids
    pub added: HashMap<(i64, i64), (Vec<u8>, f64, Vec<J>)>,
}

pub struct Store {
    inner: Mutex<Inner>,
    /// the tunnel's reads, on a connection of their own (WAL: they never wait on a league request)
    pub reader: Mutex<Connection>,
}

const SCHEMA: &str = "
    PRAGMA journal_mode=WAL;
    PRAGMA journal_size_limit=67108864;
    CREATE TABLE IF NOT EXISTS gmc_leagues (id INTEGER PRIMARY KEY AUTOINCREMENT, info TEXT NOT NULL,
        settings TEXT NOT NULL, created REAL NOT NULL, advanced REAL);
    CREATE TABLE IF NOT EXISTS gmc_members (league INTEGER NOT NULL, persona INTEGER NOT NULL,
        doc TEXT NOT NULL, PRIMARY KEY (league, persona));
    CREATE TABLE IF NOT EXISTS gmc_states (league INTEGER NOT NULL, type INTEGER NOT NULL,
        tier INTEGER NOT NULL, value INTEGER NOT NULL, PRIMARY KEY (league, type, tier));
    CREATE TABLE IF NOT EXISTS gmc_docs (league INTEGER NOT NULL, coll TEXT NOT NULL, key TEXT NOT NULL,
        doc TEXT NOT NULL, PRIMARY KEY (league, coll, key));
    CREATE TABLE IF NOT EXISTS gmc_tick_docs (league INTEGER NOT NULL, coll TEXT NOT NULL, key TEXT NOT NULL,
        doc TEXT NOT NULL, PRIMARY KEY (league, coll, key));
    CREATE TABLE IF NOT EXISTS gmc_tick_states (league INTEGER NOT NULL, type INTEGER NOT NULL,
        tier INTEGER NOT NULL, value INTEGER NOT NULL, PRIMARY KEY (league, type, tier));
    CREATE TABLE IF NOT EXISTS gmc_tick_info (league INTEGER PRIMARY KEY, info TEXT NOT NULL, at REAL);
    CREATE TABLE IF NOT EXISTS gmc_fixes (league INTEGER NOT NULL, name TEXT NOT NULL,
        PRIMARY KEY (league, name));
    CREATE TABLE IF NOT EXISTS gmc_invites (league INTEGER NOT NULL, persona INTEGER NOT NULL,
        sender INTEGER NOT NULL, at REAL NOT NULL, PRIMARY KEY (league, persona));
    CREATE TABLE IF NOT EXISTS gmc_custom_rosters (persona INTEGER PRIMARY KEY, name TEXT NOT NULL,
        uploaded REAL NOT NULL, summary TEXT NOT NULL, template BLOB NOT NULL);
    CREATE TABLE IF NOT EXISTS gmc_tick_run (league INTEGER PRIMARY KEY, persona INTEGER NOT NULL, session TEXT NOT NULL,
        seen REAL NOT NULL, dead INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS gmc_tick_writes (id INTEGER PRIMARY KEY AUTOINCREMENT, league INTEGER NOT NULL,
        persona INTEGER NOT NULL, rest TEXT NOT NULL, query TEXT NOT NULL, body TEXT NOT NULL, mail INTEGER NOT NULL);
    CREATE TABLE IF NOT EXISTS gmc_counters (league INTEGER NOT NULL, name TEXT NOT NULL, value INTEGER NOT NULL,
        PRIMARY KEY (league, name));
    CREATE TABLE IF NOT EXISTS gmc_mail_hidden (league INTEGER NOT NULL, mail INTEGER NOT NULL,
        persona INTEGER NOT NULL, PRIMARY KEY (league, mail, persona));
    CREATE TABLE IF NOT EXISTS gmc_votes (league INTEGER NOT NULL, mail INTEGER NOT NULL,
        persona INTEGER NOT NULL, PRIMARY KEY (league, mail, persona));
    CREATE TABLE IF NOT EXISTS gmc_results (league INTEGER NOT NULL, game TEXT NOT NULL, home TEXT NOT NULL, home_gm INTEGER,
        away TEXT NOT NULL, away_gm INTEGER, home_score INTEGER NOT NULL, away_score INTEGER NOT NULL,
        overtime INTEGER NOT NULL, created REAL NOT NULL);
    CREATE INDEX IF NOT EXISTS gmc_results_created ON gmc_results (created);
";

fn connect(path: &std::path::Path) -> R<Connection> {
    let c = Connection::open(path)?;
    // sqlite3.connect's default timeout
    c.busy_timeout(std::time::Duration::from_secs(5))?;
    Ok(c)
}

impl Store {
    pub fn open(path: &std::path::Path) -> R<Store> {
        let conn = connect(path)?;
        conn.execute_batch(SCHEMA)?;
        let cols: Vec<String> = conn.prepare("PRAGMA table_info(gmc_tick_info)")?.query_map([], |r| r.get(1))?.collect::<Result<_, _>>()?;
        if !cols.iter().any(|c| c == "at") {
            conn.execute_batch("ALTER TABLE gmc_tick_info ADD COLUMN at REAL")?;
        }
        let cols: Vec<String> = conn.prepare("PRAGMA table_info(gmc_leagues)")?.query_map([], |r| r.get(1))?.collect::<Result<_, _>>()?;
        if !cols.iter().any(|c| c == "advanced") {
            // Nothing kept when a league made before last advanced: its unused time starts now, so none
            // goes the day this ships (delete::drop_unused).
            conn.execute_batch("ALTER TABLE gmc_leagues ADD COLUMN advanced REAL")?;
            conn.execute("UPDATE gmc_leagues SET advanced = ?", [crate::py::now()])?;
        }
        if !conn.prepare("SELECT 1 FROM sqlite_master WHERE type = 'table' AND name = 'gmc_seen'")?.exists([])? {
            // Nothing kept when a member last played before this: a commissioner's absence is counted from now.
            conn.execute_batch("CREATE TABLE gmc_seen (league INTEGER NOT NULL, persona INTEGER NOT NULL, at REAL NOT NULL,
                PRIMARY KEY (league, persona))")?;
            conn.execute("INSERT INTO gmc_seen SELECT league, persona, ? FROM gmc_members", [crate::py::now()])?;
        }
        let store = Store {
            inner: Mutex::new(Inner { conn, cache: HashMap::new(), recent: IndexMap::new(), who: 0,
                moves: Default::default(), added: HashMap::new() }),
            reader: Mutex::new(connect(path)?),
        };
        store.drop_stale_snapshots()?;
        Ok(store)
    }

    /// An advance's snapshot whose advance never ended goes after TICK_SNAPSHOT_DAYS.
    fn drop_stale_snapshots(&self) -> R<()> {
        let now = crate::py::now();
        let stale: Vec<i64> = self.tx(|db| {
            db.conn.execute("UPDATE gmc_tick_info SET at = ? WHERE at IS NULL", [now])?;
            let stale: Vec<i64> = db
                .conn
                .prepare("SELECT league FROM gmc_tick_info WHERE at < ?")?
                .query_map([now - TICK_SNAPSHOT_DAYS * 86400.0], |r| r.get(0))?
                .collect::<Result<_, _>>()?;
            for league in &stale {
                for t in ["docs", "states", "info", "run", "writes"] {
                    db.conn.execute(&format!("DELETE FROM gmc_tick_{t} WHERE league = ?"), [league])?;
                }
            }
            Ok(stale)
        })?;
        if !stale.is_empty() {
            crate::info!(
                "gmc: dropped the advance snapshots of leagues {} (older than {} days)",
                stale.iter().map(i64::to_string).collect::<Vec<_>>().join(", "),
                TICK_SNAPSHOT_DAYS
            );
        }
        Ok(())
    }

    /// Forgets the parsed records of the leagues unused for `league_idle`; they stay in the database.
    pub fn drop_idle(&self) {
        let idle = league_idle();
        let mut db = self.lock();
        let mut gone = Vec::new(); // freed after the lock
        while let Some((&league, _)) = db.recent.first().filter(|(_, used)| used.elapsed() >= idle) {
            db.recent.shift_remove(&league);
            let keys: Vec<_> = db.cache.keys().filter(|k| k.0 == league).cloned().collect();
            gone.extend(keys.iter().filter_map(|k| db.cache.remove(k)));
        }
        drop(db);
        if !gone.is_empty() {
            drop(gone);
            super::release_memory();
        }
    }

    pub fn lock(&self) -> MutexGuard<'_, Inner> {
        self.inner.lock().unwrap_or_else(|e| e.into_inner())
    }

    pub fn try_lock(&self) -> Option<MutexGuard<'_, Inner>> {
        match self.inner.try_lock() {
            Ok(g) => Some(g),
            Err(std::sync::TryLockError::Poisoned(e)) => Some(e.into_inner()),
            Err(std::sync::TryLockError::WouldBlock) => None,
        }
    }

    /// `with store.tx() as db:` (the lock taken and released here)
    pub fn tx<T>(&self, f: impl FnOnce(&mut Inner) -> R<T>) -> R<T> {
        self.lock().tx(f)
    }
}

impl Inner {
    /// `_Tx`: BEGIN; COMMIT when `f` succeeds, else ROLLBACK (and the parsed records dropped when
    /// it had written anything); a failed COMMIT drops them and rolls back too.
    pub fn tx<T>(&mut self, f: impl FnOnce(&mut Inner) -> R<T>) -> R<T> {
        if !self.conn.is_autocommit() {
            self.conn.execute_batch("ROLLBACK")?;
        }
        self.conn.execute_batch("BEGIN")?;
        let changes = self.total_changes();
        match f(self) {
            Ok(v) => match self.conn.execute_batch("COMMIT") {
                Ok(()) => Ok(v),
                Err(e) => {
                    self.cache.clear();
                    if !self.conn.is_autocommit() {
                        let _ = self.conn.execute_batch("ROLLBACK");
                    }
                    Err(e.into())
                }
            },
            Err(e) => {
                if self.total_changes() != changes {
                    self.cache.clear();
                }
                let _ = self.conn.execute_batch("ROLLBACK");
                Err(e)
            }
        }
    }

    fn total_changes(&self) -> i64 {
        self.conn.query_row("SELECT total_changes()", [], |r| r.get(0)).unwrap_or(-1)
    }

    /// `used`: keep the most recently used leagues' records parsed; forget the others'.
    fn used(&mut self, league: i64) {
        self.recent.shift_remove(&league);
        self.recent.insert(league, Instant::now());
        let mut evicted = false;
        while self.recent.len() > CACHED_LEAGUES {
            if let Some((old, _)) = self.recent.shift_remove_index(0) {
                self.cache.retain(|k, _| k.0 != old);
                evicted = true;
            }
        }
        if evicted {
            super::release_memory();
        }
    }

    /// `doc_map`: the collection's records by stored key, parsed once.
    pub fn doc_map(&mut self, league: i64, coll: &str) -> R<&mut Coll> {
        self.used(league);
        let key = (league, coll.to_string());
        if !self.cache.contains_key(&key) {
            let mut st = self.conn.prepare_cached("SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = ?")?;
            let mut rows = st.query(rusqlite::params![league, coll])?;
            let mut keys = Interner::default();
            let mut out = Coll::new();
            while let Some(row) = rows.next()? {
                let k: String = row.get(0)?;
                let doc = match row.get_ref(1)? {
                    ValueRef::Text(t) | ValueRef::Blob(t) => json::loads_with(t, &mut keys),
                    _ => return fail("TypeError: a stored record is not text"),
                };
                let mut doc = doc.map_err(|_| Fail(format!("JSONDecodeError: league {league} {coll} {k}")))?;
                if coll == "players" { super::overall_fit::refresh_skater(&mut doc); }
                out.insert(k.into_boxed_str(), Arc::new(doc));
            }
            drop(rows);
            drop(st);
            self.cache.insert(key.clone(), out);
        }
        Ok(self.cache.get_mut(&key).expect("just put"))
    }

    /// `docs`: the collection's records (shared)
    pub fn docs(&mut self, league: i64, coll: &str) -> R<Vec<Arc<J>>> {
        Ok(self.doc_map(league, coll)?.values().cloned().collect())
    }

    /// A log's stored keys ("#0", "#1", ...), the oldest record first. The table gives them as text ("#10" before "#9").
    pub fn log_keys(&mut self, league: i64, coll: &str) -> R<Vec<String>> {
        let mut keys: Vec<(i64, String)> = self.doc_map(league, coll)?.keys()
            .map(|k| (k.trim_start_matches('#').parse().unwrap_or(-1), k.to_string())).collect();
        keys.sort();
        Ok(keys.into_iter().map(|k| k.1).collect())
    }

    pub fn doc(&mut self, league: i64, coll: &str, key: &str) -> R<Option<Arc<J>>> {
        Ok(self.doc_map(league, coll)?.get(key).cloned())
    }

    /// `cached_put`: records just written into the collection's parsed copy
    pub fn cached_put(&mut self, league: i64, coll: &str, keyed: Vec<(String, Arc<J>)>) {
        if let Some(c) = self.cache.get_mut(&(league, coll.to_string())) {
            for (k, v) in keyed {
                c.insert(k.into_boxed_str(), v);
            }
        }
    }

    pub fn forget(&mut self, league: i64, coll: &str) {
        self.cache.remove(&(league, coll.to_string()));
    }

    pub fn forget_league(&mut self, league: i64) {
        self.cache.retain(|k, _| k.0 != league);
    }

    /// A deleted league out of the most recently used (`recent.pop`).
    pub fn forget_recent(&mut self, league: i64) {
        self.recent.shift_remove(&league);
        self.moves.forget(league);
        self.added.retain(|k, _| k.0 != league);
    }

    pub fn forget_all(&mut self) {
        self.cache.clear();
    }

    /// Records deleted from the table and from the parsed copy (`del stored[k]`).
    pub fn delete_keys(&mut self, league: i64, coll: &str, keys: &[String]) -> R<()> {
        {
            let mut st = self.conn.prepare_cached("DELETE FROM gmc_docs WHERE league = ? AND coll = ? AND key = ?")?;
            for k in keys {
                st.execute(rusqlite::params![league, coll, k])?;
            }
        }
        if let Some(c) = self.cache.get_mut(&(league, coll.to_string())) {
            let gone: std::collections::HashSet<&str> = keys.iter().map(String::as_str).collect();
            c.retain(|k, _| !gone.contains(&**k));
        }
        Ok(())
    }

    /// `INSERT OR REPLACE INTO gmc_docs` rows (league, coll, key, doc text)
    pub fn write_docs(&mut self, table: &str, league: i64, coll: &str, rows: &[(String, String)]) -> R<()> {
        let mut st = self.conn.prepare_cached(&format!("INSERT OR REPLACE INTO {table} VALUES (?, ?, ?, ?)"))?;
        for (k, d) in rows {
            st.execute(rusqlite::params![league, coll, k, d])?;
        }
        Ok(())
    }

    /// `put`: records added or replaced by their identity (doc_key)
    pub fn put(&mut self, league: i64, coll: &str, items: Vec<J>) -> R<()> {
        if items.is_empty() {
            return Ok(());
        }
        let n: i64 = if rules::is_log(coll) {
            1 + self.conn.query_row(
                "SELECT COALESCE(MAX(CAST(SUBSTR(key, 2) AS INTEGER)), -1) FROM gmc_docs WHERE league = ? AND coll = ? AND key LIKE '#%'",
                rusqlite::params![league, coll],
                |r| r.get::<_, i64>(0),
            )?
        } else {
            self.conn.query_row("SELECT COUNT(*) FROM gmc_docs WHERE league = ? AND coll = ?", rusqlite::params![league, coll], |r| r.get(0))?
        };
        let mut rows = Vec::with_capacity(items.len());
        let mut keyed = Vec::with_capacity(items.len());
        for (i, mut d) in items.into_iter().enumerate() {
            if coll == "players" { super::overall_fit::refresh_skater(&mut d); }
            let k = rules::doc_key(coll, &d, n + i as i64)?;
            rows.push((k.clone(), json::dumps(&d, json::STORED)));
            keyed.push((k, Arc::new(d)));
        }
        self.write_docs("gmc_docs", league, coll, &rows)?;
        self.cached_put(league, coll, keyed);
        Ok(())
    }

    /// The next id of `name` ("mail", "member") in a league, above `floor` (the highest one held). Ids only grow: a
    /// mail or a member that is gone never shares its id with a later one.
    pub fn next_id(&self, league: i64, name: &str, floor: i64) -> R<i64> {
        let id = self.note_id(league, name, floor)? + 1;
        self.note_id(league, name, id)
    }

    /// Raises a counter to `id` when it is lower; its value.
    pub fn note_id(&self, league: i64, name: &str, id: i64) -> R<i64> {
        self.exec("INSERT INTO gmc_counters VALUES (?1, ?2, ?3) ON CONFLICT (league, name) DO UPDATE SET value = MAX(value, ?3)",
            rusqlite::params![league, name, id])?;
        Ok(self.conn.prepare_cached("SELECT value FROM gmc_counters WHERE league = ? AND name = ?")?
            .query_row(rusqlite::params![league, name], |r| r.get(0))?)
    }

    /// An advance is running. (A copy without a `gmc_tick_run` row is an old server's leftover.)
    pub fn advancing(&self, league: i64) -> R<bool> {
        self.exists("SELECT 1 FROM gmc_tick_run WHERE league = ? AND dead = 0", [league])
    }

    /// The league as an advance found it is still held.
    pub fn has_copy(&self, league: i64) -> R<bool> {
        self.exists("SELECT 1 FROM gmc_tick_info WHERE league = ?", [league])
    }

    /// One row's text column parsed (`json.loads(row[0])`)
    pub fn parse(text: &str) -> R<J> {
        json::loads(text.as_bytes()).map_err(|_| Fail("JSONDecodeError".into()))
    }

    pub fn one_text(&self, sql: &str, params: impl rusqlite::Params) -> R<Option<String>> {
        let mut st = self.conn.prepare_cached(sql)?;
        let mut rows = st.query(params)?;
        Ok(match rows.next()? {
            Some(r) => Some(r.get(0)?),
            None => None,
        })
    }

    pub fn exists(&self, sql: &str, params: impl rusqlite::Params) -> R<bool> {
        let mut st = self.conn.prepare_cached(sql)?;
        Ok(st.exists(params)?)
    }

    pub fn exec(&self, sql: &str, params: impl rusqlite::Params) -> R<usize> {
        Ok(self.conn.prepare_cached(sql)?.execute(params)?)
    }
}

/// A record value bound as Python's sqlite3 binds it (a list or dict is refused).
pub struct P<'a>(pub &'a J);

impl ToSql for P<'_> {
    fn to_sql(&self) -> rusqlite::Result<ToSqlOutput<'_>> {
        Ok(ToSqlOutput::Owned(match self.0 {
            J::Null => SqlValue::Null,
            J::Bool(b) => SqlValue::Integer(*b as i64),
            J::Int(i) => SqlValue::Integer(*i),
            J::Float(f) => SqlValue::Real(*f),
            J::Str(s) => SqlValue::Text((**s).clone()),
            J::Big(_) => return Err(rusqlite::Error::ToSqlConversionFailure("Python int too large to convert to SQLite INTEGER".into())),
            J::Arr(_) | J::Obj(_) => return Err(rusqlite::Error::ToSqlConversionFailure("type not supported".into())),
        }))
    }
}

/// A column as Python's sqlite3 hands it over
pub fn col(v: ValueRef<'_>) -> J {
    match v {
        ValueRef::Null => J::Null,
        ValueRef::Integer(i) => J::Int(i),
        ValueRef::Real(f) => J::Float(f),
        ValueRef::Text(t) => J::s(String::from_utf8_lossy(t).into_owned()),
        ValueRef::Blob(b) => J::s(String::from_utf8_lossy(b).into_owned()),
    }
}
