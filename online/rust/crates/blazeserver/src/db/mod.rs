//! PostgreSQL (`DatabaseConnectionString`, Npgsql's format): the C# server's tables, made with the
//! same statements (`Database.cs`, `Clubs.cs`, `KnownUsers.cs`), so one database serves both
//! during the switch. Off when the string is empty or the server cannot be reached, as in C#; a
//! slot (`Slot` set) waits for it up to a minute and otherwise exits.
//!
//! Connections open as queries need them and close when they no longer do (`Db::client`, `Db::close_idle`): one
//! serves a quiet server, up to `CONNECTIONS` a busy one, and tokio-postgres pipelines the queries that share one.
//! One connection was 3x slower than C#'s pool at 200 clients (one PostgreSQL backend runs its queries one after another).
//! Every value goes as a text parameter of a statement prepared once per connection and is cast in the SQL
//! (`$1::bigint`); no SQL text comes from a client: report column names pass the allow-list in
//! `reports.rs` first. Arrays go the same way, as PostgreSQL's text form (`arr`, `$1::smallint[]`).
//!
//! A transaction needs a connection of its own (a shared one pipelines everyone's queries):
//! `checkout` lends one from a second, small pool, and `Q` runs the same text-parameter queries on a
//! shared connection or inside a transaction (Hockey Ultimate Team's packs, trades and deletes).

pub mod clubs;
pub mod fields;
pub mod known_users;
pub mod reports;
pub mod settings;

use std::collections::HashMap;
use std::sync::{Arc, Weak};
use std::time::{Duration, Instant};

use tokio_postgres::error::SqlState;
use tokio_postgres::types::{ToSql, Type};
use tokio_postgres::{Client, GenericClient, NoTls, Row, Statement};

use crate::log::{log_error, log_warn};

pub type Error = tokio_postgres::Error;

/// Shared connections to PostgreSQL, at most (Npgsql's pool allows 100 a process; PostgreSQL's default `max_connections` is 100).
/// 16: with 8, at 200 HUT clients a squad save or a deck read waited behind other clubs' queries on its
/// connection (getDeckInfo and the squad steps about a third slower).
const CONNECTIONS: usize = 16;
/// Another shared connection opens once every open one has this many queries waiting or running.
const BUSY: usize = 2;
/// A connection unused this long closes (`idle_after`). PostgreSQL keeps 16-20 MB of parsed and planned statements
/// for each one until then: 17 taken in turn held 300 MB for 40 players (2026-12-26).
const IDLE: Duration = Duration::from_secs(60);
/// Connections lent out for transactions, at most at once (one more asker waits). 24: at 200 clients
/// opening HUT packs, 16 left packs waiting for one most of their time; 32 made packs about 5 % faster
/// than 24 but left too few for the shared ones. Two blue/green slots hold at most 2 x (16 + 24) = 80
/// of PostgreSQL's 100.
const CHECKOUTS: usize = 24;

/// A connection's prepared statements, by SQL text: PostgreSQL parses and plans each statement once
/// per connection instead of on every call (half its time in the HUT bench went to planning). It keeps
/// them in memory on every connection, so a text must stay short and have few variants (blaze.md).
type Stmts = std::sync::Mutex<HashMap<String, Statement>>;
/// SQL built from server data (report columns, pack filters) has a bounded number of shapes; past this
/// many a connection's statements are dropped and prepared again as used.
const MAX_STATEMENTS: usize = 512;

struct Conn {
    client: Client,
    stmts: Stmts,
}

/// An open shared connection. `conn` is held by each query using it as well: its count is how busy it is.
struct Shared {
    conn: Arc<Conn>,
    used: Instant,
}

pub struct Db {
    cfg: tokio_postgres::Config,
    /// the oldest first: queries prefer it, so the ones a rush opened fall idle
    shared: std::sync::Mutex<Vec<Shared>>,
    /// held while a shared connection opens: one at a time
    opening: Arc<tokio::sync::Mutex<()>>,
    me: Weak<Db>,
    /// connections for transactions not lent now, and since when; the last one back goes out first
    idle: std::sync::Mutex<Vec<(Conn, Instant)>>,
    lendable: tokio::sync::Semaphore,
    /// Report inserts one at a time (C# `ReportInsertLock`): a game's reports race otherwise.
    pub report_lock: tokio::sync::Mutex<()>,
    pub reports: reports::State,
}

/// The tables as the C# server makes them, statement for statement, in its order (Program.InitDatabase).
const SCHEMA: &[&str] = &[
    // Database.cs
    "CREATE SEQUENCE IF NOT EXISTS zamboni_game_id_seq
            START 1
            INCREMENT 1;",
    "CREATE TABLE IF NOT EXISTS games (
                    game_id NUMERIC(20,0) PRIMARY KEY,
                    gtyp VARCHAR,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
                );",
    "CREATE TABLE IF NOT EXISTS reports_vs (
                    game_id NUMERIC(20,0) NOT NULL,
                    user_id NUMERIC(20,0) NOT NULL,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    PRIMARY KEY (game_id, user_id)
                );",
    "CREATE TABLE IF NOT EXISTS reports_so (
                    game_id NUMERIC(20,0) NOT NULL,
                    user_id NUMERIC(20,0) NOT NULL,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    PRIMARY KEY (game_id, user_id)
                );",
    "CREATE TABLE IF NOT EXISTS reports_otp (
                    game_id NUMERIC(20,0) NOT NULL,
                    user_id NUMERIC(20,0) NOT NULL,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    PRIMARY KEY (game_id, user_id)
                );
                CREATE INDEX IF NOT EXISTS reports_otp_user ON reports_otp (user_id);",
    "CREATE TABLE IF NOT EXISTS reports_hut (
                    game_id NUMERIC(20,0) NOT NULL,
                    user_id NUMERIC(20,0) NOT NULL,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    PRIMARY KEY (game_id, user_id)
                );
                CREATE INDEX IF NOT EXISTS reports_hut_user ON reports_hut (user_id);",
    "CREATE TABLE IF NOT EXISTS games_l (
                    game_id BIGINT PRIMARY KEY,
                    fnsh BOOLEAN,
                    gtyp INTEGER,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP
                );",
    "CREATE TABLE IF NOT EXISTS reports_l (
                game_id BIGINT NOT NULL,
                user_id BIGINT NOT NULL,
                created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (game_id, user_id)
            );",
    "CREATE TABLE IF NOT EXISTS otp_reports_l (
                    game_id BIGINT NOT NULL,
                    user_id BIGINT NOT NULL,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    PRIMARY KEY (game_id, user_id)
                );",
    "CREATE TABLE IF NOT EXISTS so_reports_l (
                game_id BIGINT NOT NULL,
                user_id BIGINT NOT NULL,
                created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (game_id, user_id)
            );",
    "CREATE TABLE IF NOT EXISTS hut_reports_l (
                game_id BIGINT NOT NULL,
                user_id BIGINT NOT NULL,
                created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (game_id, user_id)
            );",
    "CREATE TABLE IF NOT EXISTS user_settings (
                user_id BIGINT NOT NULL,
                config_key TEXT NOT NULL,
                config_value TEXT NOT NULL,
                PRIMARY KEY (user_id, config_key)
            );",
    // A player's part in an EASHL match that someone joined in progress (state/midmatch_results.rs).
    "CREATE TABLE IF NOT EXISTS eashl_outcomes (
                game_id NUMERIC(20,0) NOT NULL,
                user_id NUMERIC(20,0) NOT NULL,
                outcome SMALLINT NOT NULL,
                PRIMARY KEY (game_id, user_id)
            );",
    // The win and level XP of a match whose opponents all left (state/walkover.rs); post as in reports_otp.
    "CREATE TABLE IF NOT EXISTS eashl_walkovers (
                game_id NUMERIC(20,0) NOT NULL,
                user_id NUMERIC(20,0) NOT NULL,
                xp_game INTEGER NOT NULL,
                xp_win INTEGER NOT NULL,
                created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                post SMALLINT,
                PRIMARY KEY (user_id, game_id)
            );",
    "ALTER TABLE eashl_walkovers ADD COLUMN IF NOT EXISTS post SMALLINT;",
    // A team match a player lost by being away from the controller (components/afk_kick.rs); post as in reports_otp.
    "CREATE TABLE IF NOT EXISTS afk_losses (
                game_id NUMERIC(20,0) NOT NULL,
                user_id NUMERIC(20,0) NOT NULL,
                post SMALLINT NOT NULL,
                created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                PRIMARY KEY (user_id, game_id)
            );",
    // Clubs.cs
    "CREATE TABLE IF NOT EXISTS clubs (
                club_id BIGSERIAL PRIMARY KEY,
                name TEXT NOT NULL,
                domain_id BIGINT NOT NULL DEFAULT 1,
                settings TEXT NOT NULL,
                tags TEXT NOT NULL DEFAULT '',
                created BIGINT NOT NULL,
                wins INT NOT NULL DEFAULT 0,
                losses INT NOT NULL DEFAULT 0,
                otl INT NOT NULL DEFAULT 0,
                last_game_time BIGINT NOT NULL DEFAULT 0,
                last_result TEXT NOT NULL DEFAULT '',
                last_oppo BIGINT NOT NULL DEFAULT 0,
                last_oppo_name TEXT NOT NULL DEFAULT ''
            );
            CREATE UNIQUE INDEX IF NOT EXISTS clubs_name ON clubs (lower(name));
            CREATE TABLE IF NOT EXISTS club_members (
                user_id BIGINT PRIMARY KEY,
                name TEXT NOT NULL,
                club_id BIGINT NOT NULL,
                status INT NOT NULL,
                since BIGINT NOT NULL,
                metadata TEXT NOT NULL DEFAULT '{}'
            );
            CREATE INDEX IF NOT EXISTS club_members_club ON club_members (club_id);
            CREATE TABLE IF NOT EXISTS club_messages (
                message_id BIGSERIAL PRIMARY KEY,
                type INT NOT NULL,
                club_id BIGINT NOT NULL,
                sender_id BIGINT NOT NULL,
                sender_name TEXT NOT NULL,
                receiver_id BIGINT NOT NULL,
                receiver_name TEXT NOT NULL,
                time BIGINT NOT NULL
            );
            CREATE TABLE IF NOT EXISTS eashl_games (
                game_id NUMERIC(20,0) PRIMARY KEY,
                created BIGINT NOT NULL
            );",
    // Clubs.cs: the club's Online Season (hut/seasons.rs Record, as JSON)
    "ALTER TABLE clubs ADD COLUMN IF NOT EXISTS season TEXT NOT NULL DEFAULT '';",
    // KnownUsers.cs
    "CREATE TABLE IF NOT EXISTS known_users (
                    blaze_id BIGINT PRIMARY KEY,
                    xuid BIGINT NOT NULL,
                    name TEXT NOT NULL,
                    seen BIGINT NOT NULL
                );",
];

/// Npgsql's `Key=Value;...` to tokio-postgres' config. Keys are Npgsql's (case and spaces
/// ignored); ones that mean nothing here (Pooling, ...) are ignored.
pub fn parse(conn: &str) -> Result<tokio_postgres::Config, String> {
    let mut c = tokio_postgres::Config::new();
    c.application_name("rinkside-blaze");
    for part in conn.split(';').map(str::trim).filter(|p| !p.is_empty()) {
        let (k, v) = part.split_once('=').ok_or_else(|| format!("\"{}\" is not Key=Value", part.split('=').next().unwrap_or("")))?;
        let v = v.trim();
        match k.trim().to_ascii_lowercase().replace(' ', "").as_str() {
            "host" | "server" => {
                c.host(v);
            }
            "port" => {
                c.port(v.parse().map_err(|_| "Port is not a number".to_string())?);
            }
            "username" | "userid" | "user" | "uid" => {
                c.user(v);
            }
            "password" | "pwd" => {
                c.password(v);
            }
            "database" | "db" => {
                c.dbname(v);
            }
            "timeout" => {
                c.connect_timeout(Duration::from_secs(v.parse().map_err(|_| "Timeout is not a number".to_string())?));
            }
            _ => {}
        }
    }
    if c.get_hosts().is_empty() {
        c.host("localhost");
    }
    if c.get_connect_timeout().is_none() {
        c.connect_timeout(Duration::from_secs(15)); // Npgsql's default
    }
    Ok(c)
}

/// `IDLE`, or the harness' shorter time.
fn idle_after() -> Duration {
    std::env::var("RINKSIDE_TEST_DB_IDLE_MS").ok().and_then(|v| v.parse().ok()).map(Duration::from_millis).unwrap_or(IDLE)
}

impl Db {
    /// The database, its tables made; None when it is off (C# `Database.isEnabled` false).
    pub async fn open(conn: &str, slot: bool) -> Option<Arc<Db>> {
        if conn.trim().is_empty() {
            log_warn!("Database", "Database is not accessible. Gamedata wont be saved");
            return None;
        }
        let cfg = match parse(conn) {
            Ok(c) => c,
            Err(e) => {
                log_warn!("Database", "DatabaseConnectionString: {e}. Gamedata wont be saved");
                return None;
            }
        };
        let db = Arc::new_cyclic(|me| Db {
            cfg,
            shared: Default::default(),
            opening: Default::default(),
            me: me.clone(),
            idle: Default::default(),
            lendable: tokio::sync::Semaphore::new(CHECKOUTS),
            report_lock: Default::default(),
            reports: Default::default(),
        });
        // A slot waits: PostgreSQL restarting as the slot starts would leave it without one all its life.
        let attempts = if slot { 30 } else { 1 };
        for attempt in 1..=attempts {
            match db.client().await {
                Ok(_) => break,
                Err(e) if attempt < attempts => {
                    log_warn!("Database", "Database not accessible yet ({attempt}/{attempts}): {e}");
                    tokio::time::sleep(Duration::from_secs(2)).await;
                }
                Err(e) if slot => {
                    log_error!("Database", "Database is not accessible ({e}); the slot stops");
                    std::process::exit(1);
                }
                Err(e) => {
                    log_warn!("Database", "Database is not accessible ({e}). Gamedata wont be saved");
                    return None;
                }
            }
        }
        log_warn!("Database", "Database is accessible.");
        for ddl in SCHEMA {
            if let Err(e) = db.client().await.ok()?.client.batch_execute(ddl).await {
                log_error!("Database", "creating the tables failed: {e}");
                return None;
            }
        }
        let (weak, idle) = (Arc::downgrade(&db), idle_after());
        tokio::spawn(async move {
            loop {
                tokio::time::sleep(idle / 6).await;
                let Some(db) = weak.upgrade() else { return };
                db.close_idle(idle);
            }
        });
        Some(db)
    }

    async fn connect(&self) -> Result<Conn, Error> {
        let (client, connection) = self.cfg.connect(NoTls).await?;
        tokio::spawn(async move {
            if let Err(e) = connection.await {
                log_warn!("Database", "connection lost: {e}");
            }
        });
        // PostgreSQL's JIT compiles a statement by its estimated cost: it spent 3 s of a player board's 3.5 s on that
        // (2026-12-25), on each connection anew. No statement here runs long enough to earn it back.
        // PostgreSQL before 11 has no such setting.
        if let Err(e) = client.batch_execute("SET jit = off").await {
            log_warn!("Database", "jit stays on: {}", describe(&e));
        }
        Ok(Conn { client, stmts: Default::default() })
    }

    /// The first open shared connection that is not busy, else the least busy one; and whether another should open.
    fn pick(&self) -> Option<(Arc<Conn>, bool)> {
        let mut open = self.shared.lock().unwrap();
        open.retain(|s| !s.conn.client.is_closed());
        let load = |s: &Shared| Arc::strong_count(&s.conn) - 1;
        let i = open.iter().position(|s| load(s) == 0).or_else(|| (0..open.len()).min_by_key(|&i| load(&open[i])))?;
        let grow = load(&open[i]) >= BUSY && open.len() < CONNECTIONS;
        open[i].used = Instant::now();
        Some((open[i].conn.clone(), grow))
    }

    /// A shared connection for one query. A rush opens more in the background; only a query that finds none open
    /// waits for one.
    async fn client(&self) -> Result<Arc<Conn>, Error> {
        if let Some((conn, grow)) = self.pick() {
            if let (true, Ok(turn), Some(db)) = (grow, self.opening.clone().try_lock_owned(), self.me.upgrade()) {
                tokio::spawn(async move {
                    let _turn = turn;
                    if let Err(e) = db.open_shared().await {
                        log_warn!("Database", "another connection did not open: {}", describe(&e));
                    }
                });
            }
            return Ok(conn);
        }
        let _turn = self.opening.lock().await;
        match self.pick() {
            Some((conn, _)) => Ok(conn),
            None => self.open_shared().await,
        }
    }

    /// Opens a shared connection; the caller holds `opening`.
    async fn open_shared(&self) -> Result<Arc<Conn>, Error> {
        let conn = Arc::new(self.connect().await?);
        self.shared.lock().unwrap().push(Shared { conn: conn.clone(), used: Instant::now() });
        Ok(conn)
    }

    /// Closes the connections unused for `idle`, but one. A query still running keeps its connection until it ends.
    fn close_idle(&self, idle: Duration) {
        let mut open = self.shared.lock().unwrap();
        let mut first = true;
        open.retain(|s| std::mem::take(&mut first) || Arc::strong_count(&s.conn) > 1 || s.used.elapsed() < idle);
        drop(open);
        self.idle.lock().unwrap().retain(|(_, since)| since.elapsed() < idle);
    }

    /// A connection of its own until dropped, for a transaction (`c.transaction().await`); a
    /// transaction not committed rolls back when it is dropped, as Npgsql's does.
    pub async fn checkout(&self) -> Result<Checkout<'_>, Error> {
        let permit = self.lendable.acquire().await.expect("never closed");
        let idle = self.idle.lock().unwrap().pop().map(|(c, _)| c).filter(|c| !c.client.is_closed());
        let conn = match idle {
            Some(c) => c,
            None => self.connect().await?,
        };
        Ok(Checkout { db: self, conn: Some(conn), _permit: permit })
    }

    /// Rows of one statement; every argument a text parameter (cast it in the SQL).
    pub async fn rows(&self, sql: &str, args: &[&str]) -> Result<Vec<Row>, Error> {
        let c = self.client().await?;
        prepared(&c.client, &c.stmts, sql, args).await
    }

    pub async fn exec(&self, sql: &str, args: &[&str]) -> Result<(), Error> {
        self.rows(sql, args).await.map(drop)
    }

    /// Statements without parameters, several at once (DDL).
    pub async fn batch(&self, sql: &str) -> Result<(), Error> {
        self.client().await?.client.batch_execute(sql).await
    }

    /// The next game id from the shared sequence (C# `GetNextGameId`), for GameManager (phase 4.3).
    pub async fn next_game_id(&self) -> Result<u64, Error> {
        let r = self.rows("SELECT nextval('zamboni_game_id_seq')", &[]).await?;
        Ok(r.first().map(|r| r.get::<_, i64>(0) as u64).unwrap_or(0))
    }
}

/// An error with PostgreSQL's own message and code (tokio-postgres displays "db error" alone).
pub fn describe(e: &Error) -> String {
    match e.as_db_error() {
        Some(d) => format!("{} ({})", d.message(), d.code().code()),
        None => e.to_string(),
    }
}

/// One statement with text parameters, prepared once per connection (`Stmts`).
async fn prepared<C: GenericClient + Sync>(c: &C, stmts: &Stmts, sql: &str, args: &[&str]) -> Result<Vec<Row>, Error> {
    let params: Vec<&(dyn ToSql + Sync)> = args.iter().map(|a| a as &(dyn ToSql + Sync)).collect();
    let mut retried = false;
    loop {
        let cached = stmts.lock().unwrap().get(sql).cloned();
        let stmt = match cached {
            Some(s) => s,
            None => {
                let s = c.prepare_typed(sql, &vec![Type::TEXT; args.len()]).await?;
                let mut m = stmts.lock().unwrap();
                if m.len() >= MAX_STATEMENTS {
                    m.clear();
                }
                m.insert(sql.to_string(), s.clone());
                s
            }
        };
        match c.query(&stmt, &params).await {
            // "cached plan must not change result type": the other blue/green slot changed a
            // table's columns since (its start-up migrations). Prepared again, once.
            Err(e) if !retried && e.code() == Some(&SqlState::FEATURE_NOT_SUPPORTED) => {
                stmts.lock().unwrap().remove(sql);
                retried = true;
            }
            r => return r,
        }
    }
}

/// A connection lent by `Db::checkout`; back to the pool when dropped.
pub struct Checkout<'a> {
    db: &'a Db,
    conn: Option<Conn>,
    _permit: tokio::sync::SemaphorePermit<'a>,
}

impl Checkout<'_> {
    /// A transaction whose queries use the connection's prepared statements.
    pub async fn transaction(&mut self) -> Result<Tx<'_>, Error> {
        let Conn { client, stmts } = self.conn.as_mut().unwrap();
        Ok(Tx { tx: client.transaction().await?, stmts })
    }
}

impl std::ops::Deref for Checkout<'_> {
    type Target = Client;
    fn deref(&self) -> &Client {
        &self.conn.as_ref().unwrap().client
    }
}

impl std::ops::DerefMut for Checkout<'_> {
    fn deref_mut(&mut self) -> &mut Client {
        &mut self.conn.as_mut().unwrap().client
    }
}

impl Drop for Checkout<'_> {
    fn drop(&mut self) {
        if let Some(c) = self.conn.take().filter(|c| !c.client.is_closed()) {
            self.db.idle.lock().unwrap().push((c, Instant::now()));
        }
    }
}

/// `Checkout::transaction`: rolls back when dropped without `commit`.
pub struct Tx<'a> {
    tx: tokio_postgres::Transaction<'a>,
    stmts: &'a Stmts,
}

impl<'a> std::ops::Deref for Tx<'a> {
    type Target = tokio_postgres::Transaction<'a>;
    fn deref(&self) -> &Self::Target {
        &self.tx
    }
}

impl Tx<'_> {
    pub async fn commit(self) -> Result<(), Error> {
        self.tx.commit().await
    }
}

/// Text-parameter queries on a shared connection (`Db`) or in a transaction.
pub trait Q: Sync {
    fn rows(&self, sql: &str, args: &[&str]) -> impl std::future::Future<Output = Result<Vec<Row>, Error>> + Send;

    fn exec(&self, sql: &str, args: &[&str]) -> impl std::future::Future<Output = Result<(), Error>> + Send {
        async move { self.rows(sql, args).await.map(drop) }
    }
}

impl Q for Db {
    async fn rows(&self, sql: &str, args: &[&str]) -> Result<Vec<Row>, Error> {
        Db::rows(self, sql, args).await
    }
}

impl Q for Tx<'_> {
    async fn rows(&self, sql: &str, args: &[&str]) -> Result<Vec<Row>, Error> {
        prepared(&self.tx, self.stmts, sql, args).await
    }
}

/// An array parameter in PostgreSQL's text form (`{1,2,3}`), cast in the SQL (`$1::smallint[]`).
pub fn arr<T: std::fmt::Display>(items: impl IntoIterator<Item = T>) -> String {
    let inner: Vec<String> = items.into_iter().map(|i| i.to_string()).collect();
    format!("{{{}}}", inner.join(","))
}

/// `COPY ... FROM STDIN` (text format) of these rows, in the caller's transaction.
pub async fn copy_text(tx: &tokio_postgres::Transaction<'_>, copy: &str, rows: &[&str]) -> Result<u64, Error> {
    use futures_util::SinkExt;
    let mut data = Vec::with_capacity(rows.iter().map(|r| r.len() + 1).sum());
    for r in rows {
        data.extend_from_slice(r.as_bytes());
        data.push(b'\n');
    }
    let sink = tx.copy_in::<_, bytes::Bytes>(copy).await?;
    let mut sink = std::pin::pin!(sink);
    sink.send(bytes::Bytes::from(data)).await?;
    sink.as_mut().finish().await
}

/// Text parameters from anything printable: `db.rows(sql, args![id, name]).await`.
#[macro_export]
macro_rules! args {
    ($($e:expr),* $(,)?) => { &[$(($e).to_string().as_str()),*] };
}

/// Seconds since 1970 (C# `Util.TimeNow`).
pub fn now() -> i64 {
    std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs() as i64).unwrap_or(0)
}
