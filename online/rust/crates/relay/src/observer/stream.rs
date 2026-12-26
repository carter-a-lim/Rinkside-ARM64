//! ObserverStream.cs: the observers' input stream, TCP on the relay's UDP port number. The
//! observer says "RSOBS 1 <token>\n" and gets "OK\n" (or "NO <why>\n" and a close), then the
//! newest faceoff checkpoint and every frame of the match from its first round, and about once a
//! second a LIVE frame. Frames: u32 length (of what follows), u8 type, body; little-endian.
//!   TICK (1): u32 tick, u8 flags (bit 0 catch-up), u8 roster version, u8 count, then per player
//!             u8 slot, u8 kind, u16 length, the input.  LIVE (2): u32 the newest tick.
//!   LOBBY (3): u32 tick, u8 sender, u16 length, the message.  SNAP (4): a faceoff checkpoint.
//! Players' games upload checkpoints on the same port ("RSC1 1" store, "RSC1 2" agreement).
//!
//! The tick thread appends each frame once to a shared log of 64 KB blocks (the oldest spill to a
//! temp file past 256 KB) and wakes one fan-out thread at most once a tick; that thread sends each
//! observer what is new without blocking (a full socket waits for the next wake, an observer that
//! stays behind is dropped).

use super::checkpoint::{self, Compare};
use crate::log::Level;
use crate::protocol::packet::{Input, Out};
use crate::protocol::reliable::{Clock, Reliable};
use crate::ticklog::TickLog;
use crate::json::Obj;
use std::collections::{HashMap, VecDeque};
use std::fmt;
use std::fs::File;
use std::io::{ErrorKind, Read, Seek, SeekFrom, Write};
use std::net::{IpAddr, Shutdown, SocketAddr, TcpListener, TcpStream};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicUsize, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant};

const HELLO_LIMIT: usize = 512;
const HELLO_TIMEOUT_MS: u64 = 5000;
const QUEUE_LIMIT_MS: i64 = 30000;
// A joiner's catch-up (the match so far) must go within this, then the 30 s rule holds.
const BACKLOG_MS: i64 = 300000;
const HELLOS_PER_MINUTE: i32 = 20;
const BLOCK_SHIFT: u32 = 16;
const BLOCK: usize = 1 << BLOCK_SHIFT;
/// A 1v1 fills a block in about half a minute, so a match kept growing until its end (32 MB before 2026-12-26).
const MEMORY_BLOCKS: usize = (256 << 10) / BLOCK;
// At most this much of one observer's log per send, so one joiner's catch-up cannot hold the others.
const SEND_CHUNK: u64 = 256 * 1024;
const SNAP_LIMIT: i32 = 64 * 1024;
/// Both team records are 77,040 bytes, and packed at worst a little more.
const TEAMS_LIMIT: usize = 80 * 1024;
pub const TICK: u8 = 1;
pub const LIVE: u8 = 2;
pub const LOBBY: u8 = 3;
pub const SNAP: u8 = 4;
/// A token's life, as Blaze mints it (observers.rs LIFETIME_S).
const TOKEN_LIFE_S: i64 = 6 * 3600;

/// u8 relay slot, then the join it is ("<team>:<lineup entry>:<gamertag>"): before the slot's first input.
pub const OWNER: u8 = 5;
/// u8 length, the same join text, then the joiner's own player (CreatedPlayer's 556 bytes, then his six control settings): right before its OWNER.
pub const PRO: u8 = 6;
/// The two team records of a HUT or GM Connected match (online/client/spectating/team_records.cpp), as a player sent them.
pub const TEAMS: u8 = 7;
/// A player as the joiner's game sends it ('P'), at most.
const PRO_LIMIT: usize = 1024;
/// A copy that asks for a joiner's player waits this long for the joiner's game to play live, then asks again.
const PRO_WAIT: Duration = Duration::from_secs(45);
/// The copies that have not confirmed a joiner in their lineup by now no longer hold up the next join.
const SEATED_LIMIT: Duration = Duration::from_secs(10);
// Under the game's own wait (kAgreeWaitMs, 1.5 s per receive), with room for the transfer.
const AGREE_WAIT_MS: i64 = 1000;
// A faceoff ordinal starts over every period: a vote joins a faceoff only with X within this
// many records (33.3 ms) of its first.
const FACEOFF_MAX_APART: u32 = 1800;

/// What the relay tells the stream about its players (kept by the tick thread).
#[derive(Default)]
pub struct PlayerDir {
    /// (address, the player as logged) per connected player, in slot order.
    pub players: Mutex<Vec<(IpAddr, String)>>,
}

/// Whether "<team>:<lineup entry>:<gamertag>" is `name`'s (an observer's name starts with '@').
fn joiner_in(join: &str, name: &str) -> bool {
    join.splitn(3, ':').nth(2) == Some(name.trim_start_matches('@'))
}

impl PlayerDir {
    fn is_player(&self, a: IpAddr) -> bool {
        self.players.lock().unwrap().iter().any(|p| p.0 == a)
    }
    fn at(&self, a: IpAddr) -> String {
        self.players.lock().unwrap().iter().filter(|p| p.0 == a).map(|p| p.1.clone()).collect::<Vec<_>>().join("+")
    }
    fn count(&self) -> usize {
        self.players.lock().unwrap().len()
    }
    fn slots_at(&self, a: IpAddr) -> usize {
        self.players.lock().unwrap().iter().filter(|p| p.0 == a).count()
    }
}

/// What each player's copy said about one join, by address (two players may share one).
#[derive(Default)]
struct Told {
    join: String,
    from: HashMap<IpAddr, usize>,
}

impl Told {
    fn by_all(&self, dir: &PlayerDir) -> bool {
        let players = dir.players.lock().unwrap();
        players.iter().all(|p| {
            self.from.get(&p.0).copied().unwrap_or(0) >= players.iter().filter(|q| q.0 == p.0).count()
        })
    }
}

/// A joiner the copies are seating: their lineups go on once every copy's has them.
struct Seating {
    name: String,
    since: Instant,
    told: Told,
    lineup: Option<String>,
}

/// An observer's game as the relay's DirtySDK peer (Dedicated): under the observer's lock.
#[derive(Default)]
pub struct Game {
    pub connection: Option<Reliable>,
    pub endpoint: Option<SocketAddr>,
    pub ready: bool,
    pub ready_sent: bool,
    pub ready_sent_ms: i64,
    pub ignored: i32,
    pub packet_second: i64,
    pub packets_this_second: i32,
    /// Its packets over the limit so far, each allowed as an answer to one of ours.
    pub answers: i32,
    lobby_sent: usize,
}

#[derive(Default)]
struct Fan {
    cursor: u64,
    chunk_end: u64,
    behind_since: i64,
    caught_up: bool,
    live: [u8; 9],
    live_left: usize,
    live_at: i64,
}

pub struct Observer {
    pub address: IpAddr,
    pub name: String,
    /// Its token's (unix seconds).
    pub expiry: i64,
    pub game: Mutex<Game>,
    pub lobby_ready: AtomicBool,
    /// Its game plays live and may take a position (its one 'J' byte; a mid-match join).
    pub join_ready: AtomicBool,
    /// Its own player, sent before 'J'; empty when it has none (the CPU skater keeps his then).
    pro: Mutex<Vec<u8>>,
    /// Took a position in the match (Dedicated::promote): its game's connection is a player's
    /// now; its stream goes on.
    pub promoted: AtomicBool,
    socket: TcpStream,
    joined_ms: i64,
    gone_why: Mutex<Option<String>>,
    fan: Mutex<Fan>,
}

impl Observer {
    pub fn gone(&self) -> bool {
        self.gone_why.lock().unwrap().is_some()
    }
}

impl fmt::Display for Observer {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        // try_lock: the tick thread may hold it while it logs (C# locks are re-entrant).
        match self.game.try_lock().ok().and_then(|g| g.endpoint) {
            Some(e) => write!(f, "[{}][{e}]", self.name),
            None => write!(f, "[{}][{}]", self.name, self.address),
        }
    }
}

/// The frame log: sealed 64 KB blocks (None: in the spill file at the same offset), the block
/// being written, and per block the end of the last frame that ends in it.
#[derive(Default)]
struct Log {
    sealed: Vec<Option<Arc<Vec<u8>>>>,
    head: Vec<u8>,
    len: u64,
    boundary: Vec<u64>,
}

struct Agreement {
    ordinal: Option<u32>,
    // The milestone's take tick (offset 16): copies of one faceoff share it, two faceoffs never do.
    // Without it a shootout attempt or a short period's faceoff with a repeated ordinal inside
    // FACEOFF_MAX_APART got an earlier faceoff's decision and every copy went back to it (#368).
    take_tick: Option<u32>,
    x: u32,
    votes: Vec<(IpAddr, Vec<u8>, Arc<Vec<u8>>)>,
    first_ms: i64,
    decided: Option<Arc<Vec<u8>>>,
    appended: bool,
}

pub type HelloFn = Box<dyn Fn(&str, IpAddr) + Send + Sync>;
/// Mid-match join (documentation/online/mid-match-join.md): a spectator's seat request (its name,
/// "H:LW" or "" to cancel), and a player's lineup at a faceoff ("<team>:<entry>:<gamertag>,...").
pub type SeatFn = Box<dyn Fn(&str, &str) + Send + Sync>;
pub type LineupFn = Box<dyn Fn(&str) + Send + Sync>;

pub struct ObserverStream {
    key: String,
    game: u64,
    max: usize,
    /// The accept thread takes it, so the port is free as soon as that ends.
    listener: Mutex<Option<TcpListener>>,
    address: SocketAddr,
    clock: Clock,
    ticklog: Option<Arc<TickLog>>,
    pub dir: Arc<PlayerDir>,
    on_hello: Option<HelloFn>,
    pub on_seat: std::sync::OnceLock<SeatFn>,
    pub on_lineup: std::sync::OnceLock<LineupFn>,
    /// An observer's game (its name) has loaded the match and starts it.
    pub on_loaded: std::sync::OnceLock<LineupFn>,
    last_lineup: Mutex<Option<String>>,
    /// The copies that know who comes next ("RSJR 2").
    acks: Mutex<Told>,
    seating: Mutex<Option<Seating>>,
    /// Faceoff checkpoints appended so far (one per faceoff of the match): a promotion waits for
    /// the next one.
    snaps_appended: AtomicU32,
    log: Mutex<Log>,
    published: AtomicU64,
    first_in_memory: AtomicUsize,
    last_tick: AtomicU32,
    dirty: AtomicBool,
    observers: Mutex<Vec<Arc<Observer>>>,
    live: Mutex<Arc<Vec<Arc<Observer>>>>,
    gone: Mutex<VecDeque<Arc<Observer>>>,
    hellos: Mutex<HashMap<IpAddr, (i64, i32)>>,
    /// By name: tokens expiring before this are no good any more. The name itself comes back with a new
    /// token when its player joins the match again.
    revoked: Mutex<HashMap<String, i64>>,
    pre_match: Mutex<Vec<Vec<u8>>>,
    wake: (Mutex<bool>, Condvar),
    snaps: Mutex<VecDeque<(Vec<u8>, String)>>,
    latest_snap: Mutex<Option<(u32, Arc<Vec<u8>>)>>,
    /// The TEAMS frame, and whether the log has it yet (a frame there before the first round would say
    /// that the match has begun: `ticking`).
    teams: Mutex<(Option<Arc<Vec<u8>>>, bool)>,
    agreements: Mutex<Vec<Arc<Mutex<Agreement>>>>,
    compare: Mutex<Compare>,
    spill_path: PathBuf,
    closing: AtomicBool,
    closed: AtomicBool,
    /// From the first observer on.
    fan_out: Mutex<Option<thread::JoinHandle<()>>>,
    /// The file with the log's oldest blocks, and whether it failed.
    disk: Mutex<(Option<File>, bool)>,
    /// Its connections are taken by the host's thread (accept.rs).
    shared_accept: AtomicBool,
}

impl ObserverStream {
    /// None unless NHL_DEDICATED_OBSERVER_KEY is set; a taken TCP port costs the observers, never the match.
    pub fn open(bind: IpAddr, port: u16, game: u64, clock: Clock, ticklog: Option<Arc<TickLog>>, dir: Arc<PlayerDir>, on_hello: Option<HelloFn>) -> Option<Arc<ObserverStream>> {
        let key = std::env::var("NHL_DEDICATED_OBSERVER_KEY").ok().filter(|k| !k.is_empty())?;
        let max = std::env::var("NHL_DEDICATED_OBSERVER_MAX").ok().and_then(|m| m.trim().parse::<i64>().ok()).filter(|m| *m > 0).unwrap_or(64) as usize;
        let listener = match TcpListener::bind((bind, port)) {
            Ok(l) => l,
            Err(e) => {
                crate::log!(Level::Warn, "[game {game} port {port}] Observers off: {e}");
                return None;
            }
        };
        let address = listener.local_addr().ok()?;
        let mut rnd = [0u8; 16];
        let _ = getrandom::fill(&mut rnd);
        let tag: String = rnd.iter().map(|b| format!("{b:02x}")).collect();
        let spill_path = std::env::temp_dir().join(format!("rinkside-observers-{game}-{port}-{tag}.bin"));
        Some(Arc::new(ObserverStream {
            key, game, max, address, listener: Mutex::new(Some(listener)), clock, ticklog, dir, on_hello,
            on_seat: std::sync::OnceLock::new(),
            on_lineup: std::sync::OnceLock::new(),
            on_loaded: std::sync::OnceLock::new(),
            last_lineup: Mutex::new(None),
            acks: Mutex::default(),
            seating: Mutex::new(None),
            snaps_appended: AtomicU32::new(0),
            log: Mutex::default(),
            published: AtomicU64::new(0),
            first_in_memory: AtomicUsize::new(0),
            last_tick: AtomicU32::new(0),
            dirty: AtomicBool::new(false),
            observers: Mutex::default(),
            live: Mutex::new(Arc::new(vec![])),
            gone: Mutex::default(),
            hellos: Mutex::default(),
            revoked: Mutex::default(),
            pre_match: Mutex::default(),
            wake: (Mutex::new(false), Condvar::new()),
            snaps: Mutex::default(),
            latest_snap: Mutex::new(None),
            teams: Mutex::default(),
            agreements: Mutex::default(),
            compare: Mutex::default(),
            spill_path,
            closing: AtomicBool::new(false),
            closed: AtomicBool::new(false),
            fan_out: Mutex::new(None),
            disk: Mutex::default(),
            shared_accept: AtomicBool::new(false),
        }))
    }

    pub fn start(self: &Arc<Self>, hosted: bool) {
        #[cfg(target_os = "linux")]
        if hosted {
            let mut l = self.listener.lock().unwrap();
            if l.as_ref().is_some_and(|l| super::accept::add(self.address.port(), l, Arc::downgrade(self))) {
                crate::log!(Level::Info, "Observers: listening on TCP {}", self.address);
                self.shared_accept.store(true, Ordering::SeqCst);
                *l = None;
                return;
            }
        }
        let _ = hosted;
        let me = self.clone();
        crate::log::spawn("ObserverAccept", move || me.accept_loop());
    }

    fn start_fan_out(self: &Arc<Self>) {
        let me = self.clone();
        self.fan_out.lock().unwrap().get_or_insert_with(|| crate::log::spawn("ObserverFanOut", move || me.fan_out()));
    }

    /// One thread for the process moves old blocks to their files while nobody watches (disk writes never hold a tick).
    fn spill_later(self: &Arc<Self>) {
        static SPILLER: std::sync::OnceLock<std::sync::mpsc::Sender<Arc<ObserverStream>>> = std::sync::OnceLock::new();
        let to = SPILLER.get_or_init(|| {
            let (tx, rx) = std::sync::mpsc::channel::<Arc<ObserverStream>>();
            crate::log::tagged(0, "ObserverSpill", move || {
                for s in rx {
                    crate::log::tag(s.address.port());
                    s.spill(s.published.load(Ordering::SeqCst), &mut s.disk.lock().unwrap());
                }
            });
            tx
        });
        let _ = to.send(self.clone());
    }

    pub fn snaps(&self) -> u32 {
        self.snaps_appended.load(Ordering::SeqCst)
    }

    /// The observers that said a good hello and are still here.
    pub fn live(&self) -> Arc<Vec<Arc<Observer>>> {
        self.live.lock().unwrap().clone()
    }

    pub fn take_gone(&self) -> Option<Arc<Observer>> {
        self.gone.lock().unwrap().pop_front()
    }

    fn set_wake(&self) {
        *self.wake.0.lock().unwrap() = true;
        self.wake.1.notify_all();
    }

    pub fn wake(&self) {
        self.set_wake();
    }

    fn is_revoked(&self, name: &str, expiry: i64) -> bool {
        self.revoked.lock().unwrap().get(name).is_some_and(|&from| expiry < from)
    }

    pub fn revoke(&self, name: &str) {
        let seen = self.live().iter().filter(|o| o.name == name).map(|o| o.expiry).max();
        self.revoked.lock().unwrap().insert(name.to_string(), seen.map_or(chrono::Utc::now().timestamp() + TOKEN_LIFE_S, |e| e + 1));
        for o in self.live().iter() {
            if o.name == name {
                self.drop_observer(o, "Blaze took it out of the game");
            }
        }
    }

    pub fn drop_observer(&self, o: &Arc<Observer>, why: &str) {
        {
            let mut obs = self.observers.lock().unwrap();
            let mut gone = o.gone_why.lock().unwrap();
            if gone.is_some() {
                return;
            }
            *gone = Some(why.to_string());
            obs.retain(|x| !Arc::ptr_eq(x, o));
            *self.live.lock().unwrap() = Arc::new(obs.clone());
        }
        let ignored = o.game.try_lock().map(|g| g.ignored).unwrap_or(0);
        crate::log!(Level::Info, "Observer {o} left: {why} (it sent {ignored} messages, dropped)");
        if let Some(t) = &self.ticklog {
            t.write(Obj::new().str("k", "observer").str("ev", "leave").str("name", &o.name).str("why", why));
        }
        let _ = o.socket.shutdown(Shutdown::Both);
        self.gone.lock().unwrap().push_back(o.clone());
    }

    /// Tick thread, once per tick after the round's frames.
    pub fn kick(self: &Arc<Self>) {
        self.release_lineup();
        if self.ticking() {
            let mut t = self.teams.lock().unwrap();
            if let (Some(frame), false) = (t.0.clone(), t.1) {
                t.1 = true;
                self.append(&frame);
            }
        }
        let now = self.clock.ms();
        let snaps: Vec<_> = self.snaps.lock().unwrap().drain(..).collect();
        {
            let mut c = self.compare.lock().unwrap();
            for (cp, who) in snaps {
                c.add(who, &cp, now);
            }
        }
        let mut agreed = vec![];
        {
            let list = self.agreements.lock().unwrap();
            for a in list.iter() {
                let mut a = a.lock().unwrap();
                if !a.appended {
                    if let Some(c) = self.decide(&mut a) {
                        a.appended = true;
                        agreed.push(c);
                    }
                }
            }
        }
        for c in agreed {
            self.append_snap(&c);
        }
        self.compare.lock().unwrap().judge(self.dir.count(), now);
        // With nobody watching, old blocks still move to the spill file.
        let spill = (self.published.load(Ordering::SeqCst) >> BLOCK_SHIFT) as usize - self.first_in_memory.load(Ordering::SeqCst).min((self.published.load(Ordering::SeqCst) >> BLOCK_SHIFT) as usize) >= MEMORY_BLOCKS;
        let watched = !self.live().is_empty();
        if (watched || spill) && self.dirty.swap(false, Ordering::SeqCst) {
            if watched {
                self.set_wake();
            } else {
                self.spill_later();
            }
        }
    }

    fn append_snap(&self, cp: &[u8]) {
        let x = u32::from_le_bytes(cp[8..12].try_into().unwrap());
        {
            let latest = self.latest_snap.lock().unwrap();
            if self.closed.load(Ordering::SeqCst) || latest.as_ref().is_some_and(|l| x <= l.0) {
                return;
            }
        }
        let mut frame = Vec::with_capacity(5 + cp.len());
        frame.extend_from_slice(&(1 + cp.len() as u32).to_le_bytes());
        frame.push(SNAP);
        frame.extend_from_slice(cp);
        self.append(&frame);
        *self.latest_snap.lock().unwrap() = Some((x, Arc::new(frame)));
        self.snaps_appended.fetch_add(1, Ordering::SeqCst);
        crate::log!(Level::Info, "Observers: faceoff checkpoint for record {x} ({} bytes)", cp.len());
        if let Some(t) = &self.ticklog {
            t.write(Obj::new().str("k", "observer").str("ev", "snap").int("x", x).int("bytes", cp.len() as i64));
        }
    }

    /// One input round, as built for the players' CombinedInputs (tick thread).
    pub fn tick(&self, n: u32, catch_up: bool, rv: u8, entries: &[(u8, &Input)]) {
        if self.closed.load(Ordering::SeqCst) {
            return;
        }
        let size = 12 + entries.iter().map(|e| 4 + e.1.payload.len()).sum::<usize>();
        let mut f = Vec::with_capacity(size);
        f.extend_from_slice(&((size - 4) as u32).to_le_bytes());
        f.push(TICK);
        f.extend_from_slice(&n.to_le_bytes());
        f.push(catch_up as u8);
        f.push(rv);
        f.push(entries.len() as u8);
        for (slot, input) in entries {
            f.push(*slot);
            f.push(input.kind);
            f.extend_from_slice(&(input.payload.len() as u16).to_le_bytes());
            f.extend_from_slice(&input.payload);
        }
        self.append(&f);
        self.last_tick.store(n, Ordering::SeqCst);
    }

    /// A lobby message forwarded during the match, in order with the TICK frames.
    pub fn lobby(&self, n: u32, sender: u8, payload: &[u8]) {
        if self.closed.load(Ordering::SeqCst) {
            return;
        }
        let mut f = Vec::with_capacity(12 + payload.len());
        f.extend_from_slice(&(8 + payload.len() as u32).to_le_bytes());
        f.push(LOBBY);
        f.extend_from_slice(&n.to_le_bytes());
        f.push(sender);
        f.extend_from_slice(&(payload.len() as u16).to_le_bytes());
        f.extend_from_slice(payload);
        self.append(&f);
    }

    /// A lobby message forwarded before the match: the fan-out sends these over each observer's
    /// game's DirtySDK connection once that game is ready.
    pub fn pre_match_lobby(&self, fragment: Vec<u8>) {
        self.pre_match.lock().unwrap().push(fragment);
        self.dirty.store(true, Ordering::SeqCst);
    }

    /// True once the match's first round is in the log.
    pub fn ticking(&self) -> bool {
        self.published.load(Ordering::SeqCst) > 0
    }

    fn append(&self, frame: &[u8]) {
        let mut l = self.log.lock().unwrap();
        let mut done = 0;
        while done < frame.len() {
            let n = (frame.len() - done).min(BLOCK - l.head.len());
            l.head.extend_from_slice(&frame[done..done + n]);
            done += n;
            if l.head.len() == BLOCK {
                let full = std::mem::replace(&mut l.head, Vec::with_capacity(BLOCK));
                l.sealed.push(Some(Arc::new(full)));
            }
        }
        l.len += frame.len() as u64;
        let b = ((l.len - 1) >> BLOCK_SHIFT) as usize;
        if l.boundary.len() <= b {
            l.boundary.resize(b + 1, 0);
        }
        l.boundary[b] = l.len;
        self.published.store(l.len, Ordering::SeqCst);
        self.dirty.store(true, Ordering::SeqCst);
    }

    /// At the relay's end: what is not sent yet gets up to 2 s, then every stream closes.
    pub fn close(&self) {
        self.closing.store(true, Ordering::SeqCst);
        self.set_wake();
        #[cfg(target_os = "linux")]
        if self.shared_accept.load(Ordering::SeqCst) {
            super::accept::remove(self.address.port());
        }
        // The accept thread sleeps until someone connects.
        if !self.shared_accept.load(Ordering::SeqCst) {
            let mut to = self.address;
            if to.ip().is_unspecified() {
                to.set_ip(if to.is_ipv4() { std::net::Ipv4Addr::LOCALHOST.into() } else { std::net::Ipv6Addr::LOCALHOST.into() });
            }
            let _ = TcpStream::connect_timeout(&to, Duration::from_millis(200));
        }
        if let Some(h) = self.fan_out.lock().unwrap().take() {
            let deadline = Instant::now() + Duration::from_secs(3);
            while !h.is_finished() && Instant::now() < deadline {
                thread::sleep(Duration::from_millis(10));
            }
        }
        self.closed.store(true, Ordering::SeqCst);
        for o in self.live().iter() {
            self.drop_observer(o, "the relay stopped");
        }
        let _ = std::fs::remove_file(&self.spill_path);
    }

    fn accept_loop(self: Arc<Self>) {
        crate::log!(Level::Info, "Observers: listening on TCP {}", self.address);
        let Some(listener) = self.listener.lock().unwrap().take() else { return };
        while !self.closing.load(Ordering::SeqCst) {
            match listener.accept() {
                Ok(_) if self.closing.load(Ordering::SeqCst) => return,
                Ok((tcp, peer)) => {
                    let me = self.clone();
                    crate::log::spawn("Observer", move || me.serve(tcp, peer.ip().to_canonical()));
                }
                Err(_) => thread::sleep(Duration::from_millis(20)),
            }
        }
    }

    /// False when the address said too many hellos this minute.
    fn count_hello(&self, peer: IpAddr) -> bool {
        let now = self.clock.ms();
        let mut h = self.hellos.lock().unwrap();
        if h.len() > 4096 {
            h.clear();
        }
        let (mut window, mut count) = h.get(&peer).copied().unwrap_or((now, 0));
        if now - window >= 60000 {
            (window, count) = (now, 0);
        }
        h.insert(peer, (window, count + 1));
        count < HELLOS_PER_MINUTE
    }

    pub(super) fn serve(self: Arc<Self>, mut tcp: TcpStream, peer: IpAddr) {
        let _ = tcp.set_nonblocking(false);
        if !self.count_hello(peer) {
            crate::log!(Level::Debug, "Observer stream from {peer}: over {HELLOS_PER_MINUTE} hellos a minute, closed");
            return;
        }
        let _ = tcp.set_nodelay(true);
        let start = Instant::now();
        let mut buf = vec![0u8; HELLO_LIMIT];
        let mut len = 0;
        let end = loop {
            if let Some(e) = buf[..len].iter().position(|b| *b == b'\n') {
                break e;
            }
            if len == HELLO_LIMIT {
                return refuse(&mut tcp, peer, "bad-token");
            }
            let left = Duration::from_millis(HELLO_TIMEOUT_MS).checked_sub(start.elapsed());
            let Some(left) = left.filter(|l| !l.is_zero()) else {
                crate::log!(Level::Debug, "Observer stream from {peer}: no hello in {HELLO_TIMEOUT_MS} ms");
                return;
            };
            let _ = tcp.set_read_timeout(Some(left));
            match tcp.read(&mut buf[len..]) {
                Ok(0) => return,
                Ok(n) => len += n,
                Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut) => {
                    crate::log!(Level::Debug, "Observer stream from {peer}: no hello in {HELLO_TIMEOUT_MS} ms");
                    return;
                }
                Err(_) => return,
            }
        };
        // Encoding.ASCII: a byte outside ASCII reads as '?'.
        let hello: String = buf[..end].iter().map(|b| if *b < 0x80 { *b as char } else { '?' }).collect();
        let hello = hello.trim_end_matches('\r').to_string();
        if hello == "RSC1 1" || hello == "RSC1 2" {
            let early = buf[end + 1..len].to_vec();
            return self.take_snap(&mut tcp, peer, early, hello == "RSC1 2");
        }
        if hello == "RSTD 1" {
            let early = buf[end + 1..len].to_vec();
            return self.take_teams(&mut tcp, peer, early);
        }
        if hello == "RSLU 1" {
            let early = buf[end + 1..len].to_vec();
            return self.take_lineup(&mut tcp, peer, early);
        }
        if hello == "RSJR 2" {
            let early = buf[end + 1..len].to_vec();
            return self.take_ack(&mut tcp, peer, early);
        }
        let (mut name, mut expiry) = (String::new(), 0);
        let mut why = match hello.strip_prefix("RSOBS 1 ") {
            None => Some("bad-token"),
            Some(token) => match super::token::check(&self.key, token, self.game, chrono::Utc::now().timestamp()) {
                Ok(t) => {
                    (name, expiry) = t;
                    None
                }
                Err(w) => Some(w),
            },
        };
        {
            let obs = self.observers.lock().unwrap();
            if why.is_none() && self.is_revoked(&name, expiry) {
                why = Some("expired");
            }
            // ponytail: two hellos at once may both pass this by one; Blaze holds the real cap.
            if why.is_none() && (obs.iter().filter(|o| o.name != name).count() >= self.max || self.closing.load(Ordering::SeqCst)) {
                why = Some("full");
            }
        }
        if let Some(why) = why {
            return refuse(&mut tcp, peer, why);
        }
        // OK first on the stream, then the teams and the newest checkpoint, so a joiner knows where to start.
        let _ = tcp.write_all(b"OK\n");
        let teams = self.teams.lock().unwrap().0.clone();
        if let Some(teams) = teams {
            let _ = tcp.write_all(&teams);
        }
        let snap = self.latest_snap.lock().unwrap().as_ref().map(|s| s.1.clone());
        if let Some(snap) = snap {
            let _ = tcp.write_all(&snap);
        }
        let Ok(socket) = tcp.try_clone() else { return };
        let _ = socket.set_nonblocking(true); // the fan-out never waits on a full socket
        let o = Arc::new(Observer {
            address: peer,
            name: name.clone(),
            expiry,
            game: Mutex::new(Game { packet_second: -1, ..Default::default() }),
            lobby_ready: AtomicBool::new(false),
            join_ready: AtomicBool::new(false),
            pro: Mutex::default(),
            promoted: AtomicBool::new(false),
            socket,
            joined_ms: self.clock.ms(),
            gone_why: Mutex::new(None),
            fan: Mutex::new(Fan { behind_since: -1, live_at: i64::MIN / 2, ..Default::default() }),
        });
        let replaced = {
            let mut obs = self.observers.lock().unwrap();
            let r = obs.iter().find(|x| x.name == name).cloned();
            obs.push(o.clone());
            *self.live.lock().unwrap() = Arc::new(obs.clone());
            r
        };
        self.start_fan_out();
        // One stream per token: a reconnect replaces the old one.
        if let Some(r) = replaced {
            self.drop_observer(&r, "its token opened a new stream");
        }
        // A revoke between the check above and the add found nothing to end (C# has this window too).
        if self.is_revoked(&name, expiry) {
            return self.drop_observer(&o, "Blaze took it out of the game");
        }
        crate::log!(Level::Info, "Observer {o} joined ({} bytes to catch up)", self.published.load(Ordering::SeqCst));
        if let Some(t) = &self.ticklog {
            t.write(Obj::new().str("k", "observer").str("ev", "join").str("name", &name));
        }
        if let Some(h) = &self.on_hello {
            h(&name, peer);
        }
        self.set_wake();
        // After the hello its game sends 'P', u16 length and its own player, then 'J', once it plays
        // live, and 'S', a length (<= 16) and a seat ("H:LW"; empty cancels) for a seat request.
        // Anything else, or its close, ends it.
        let mut pending: VecDeque<u8> = buf[end + 1..len].iter().copied().collect();
        let _ = tcp.set_read_timeout(Some(Duration::from_millis(100)));
        let mut next = |tcp: &mut TcpStream| -> Result<u8, String> {
            if let Some(b) = pending.pop_front() {
                return Ok(b);
            }
            let mut one = [0u8; 1];
            loop {
                if o.gone() {
                    return Err(String::new());
                }
                match tcp.read(&mut one) {
                    Ok(0) => return Err("closed its stream".into()),
                    Ok(_) => return Ok(one[0]),
                    Err(e) if matches!(e.kind(), ErrorKind::WouldBlock | ErrorKind::TimedOut) => thread::sleep(Duration::from_millis(50)),
                    Err(e) => return Err(format!("stream error: {e}")),
                }
            }
        };
        loop {
            let byte = next(&mut tcp);
            let command = match byte {
                Ok(b) => b,
                Err(why) if why.is_empty() => return,
                Err(why) => return self.drop_observer(&o, &why),
            };
            if command == b'J' {
                if !o.join_ready.swap(true, Ordering::SeqCst) {
                    crate::log!(Level::Info, "Observer {o} is live and may take a position");
                }
                continue;
            }
            if command == b'P' {
                let mut read = |n: usize| -> Result<Vec<u8>, String> { (0..n).map(|_| next(&mut tcp)).collect() };
                let pro = read(2).and_then(|n| match u16::from_le_bytes([n[0], n[1]]) as usize {
                    n if n <= PRO_LIMIT => read(n),
                    _ => Err("sent bad bytes after its hello".into()),
                });
                match pro {
                    Ok(pro) => {
                        crate::log!(Level::Info, "Observer {o} brings its own player ({} bytes)", pro.len());
                        *o.pro.lock().unwrap() = pro;
                    }
                    Err(why) if why.is_empty() => return,
                    Err(why) => return self.drop_observer(&o, &why),
                }
                continue;
            }
            if command != b'S' {
                return self.drop_observer(&o, "sent bad bytes after its hello");
            }
            let size = match next(&mut tcp) {
                Ok(b) if b <= 16 => b as usize,
                Ok(_) => return self.drop_observer(&o, "sent bad bytes after its hello"),
                Err(why) if why.is_empty() => return,
                Err(why) => return self.drop_observer(&o, &why),
            };
            let mut seat = Vec::with_capacity(size);
            while seat.len() < size {
                match next(&mut tcp) {
                    Ok(b) if b < 0x80 => seat.push(b),
                    Ok(_) => return self.drop_observer(&o, "sent bad bytes after its hello"),
                    Err(why) if why.is_empty() => return,
                    Err(why) => return self.drop_observer(&o, &why),
                }
            }
            let text = String::from_utf8_lossy(&seat).into_owned();
            // Another position is another player of theirs: its game says 'P' and 'J' again.
            o.join_ready.store(false, Ordering::SeqCst);
            crate::log!(Level::Info, "Observer {o} asks for seat '{text}'");
            if let Some(f) = self.on_seat.get() {
                f(&name, &text);
            }
        }
    }

    /// The text after a player's "RSLU 1" or "RSJR 2" hello: u32 length, then it.
    fn take_text(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>) -> Option<String> {
        self.take_body(tcp, peer, early, 1024).map(|b| String::from_utf8_lossy(&b).into_owned())
    }

    /// What a player's game sends after its hello: u32 length, then that much.
    fn take_body(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>, limit: usize) -> Option<Vec<u8>> {
        if !self.dir.is_player(peer) {
            refuse(tcp, peer, "not-a-player");
            return None;
        }
        let deadline = Instant::now() + Duration::from_millis(HELLO_TIMEOUT_MS);
        let mut have = early;
        let mut read_to = |n: usize, have: &mut Vec<u8>| -> bool {
            let mut buf = [0u8; 1024];
            while have.len() < n {
                let Some(left) = deadline.checked_duration_since(Instant::now()) else { return false };
                let _ = tcp.set_read_timeout(Some(left.max(Duration::from_millis(1))));
                match tcp.read(&mut buf[..(n - have.len()).min(1024)]) {
                    Ok(0) | Err(_) => return false,
                    Ok(k) => have.extend_from_slice(&buf[..k]),
                }
            }
            true
        };
        if !read_to(4, &mut have) {
            return None;
        }
        let size = u32::from_le_bytes(have[..4].try_into().unwrap()) as usize;
        if size > limit {
            refuse(tcp, peer, "bad-size");
            return None;
        }
        if !read_to(4 + size, &mut have) {
            return None;
        }
        let _ = tcp.set_write_timeout(Some(Duration::from_secs(5)));
        Some(have[4..4 + size].to_vec())
    }

    /// A match's two team records from a player's game ("RSTD 1"): to who watches now, in the log, and to who comes
    /// later, ahead of it.
    fn take_teams(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>) {
        let Some(body) = self.take_body(tcp, peer, early, TEAMS_LIMIT) else { return };
        if !body.starts_with(b"RSTD") {
            return refuse(tcp, peer, "bad-teams");
        }
        let mut frame = Vec::with_capacity(5 + body.len());
        frame.extend_from_slice(&(1 + body.len() as u32).to_le_bytes());
        frame.push(TEAMS);
        frame.extend_from_slice(&body);
        *self.teams.lock().unwrap() = (Some(Arc::new(frame)), false);
        crate::log!(Level::Info, "Observers: the match's team records ({} bytes)", body.len());
        let _ = tcp.write_all(b"OK\n");
        let _ = tcp.shutdown(Shutdown::Write);
    }

    /// The player the joiner of `join` brings, once its game plays live ('J').
    fn pro_of(&self, join: &str) -> Option<Vec<u8>> {
        self.live().iter().find(|o| joiner_in(join, &o.name) && o.join_ready.load(Ordering::SeqCst)).map(|o| o.pro.lock().unwrap().clone())
    }

    /// A player's copy knows the join announced (RSJOIN's text) and has made room for its slot. It
    /// gets the joiner's own player ("PRO <length>\n" and it) and says 'K' once it holds that: only
    /// then is it ready, so every copy puts the same player in at the hand-over.
    fn take_ack(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>) {
        let Some(join) = self.take_text(tcp, peer, early) else { return };
        let asked = Instant::now();
        let pro = loop {
            if let Some(pro) = self.pro_of(&join) {
                break pro;
            }
            if asked.elapsed() > PRO_WAIT || self.closing.load(Ordering::SeqCst) {
                return;
            }
            thread::sleep(Duration::from_millis(20));
        };
        let mut answer = format!("PRO {}\n", pro.len()).into_bytes();
        answer.extend_from_slice(&pro);
        let _ = tcp.set_read_timeout(Some(Duration::from_secs(5)));
        let mut kept = [0u8; 1];
        if tcp.write_all(&answer).is_err() || tcp.read_exact(&mut kept).is_err() || kept[0] != b'K' {
            return;
        }
        crate::log!(Level::Info, "Ready for the join '{join}': {peer}");
        let mut acks = self.acks.lock().unwrap();
        if acks.join != join {
            *acks = Told { join, ..Default::default() };
        }
        *acks.from.entry(peer).or_default() += 1;
    }

    /// The join `name` waits for, once every player's copy is ready for it.
    pub fn all_ready_for(&self, name: &str) -> Option<String> {
        let acks = self.acks.lock().unwrap();
        (joiner_in(&acks.join, name) && acks.by_all(&self.dir)).then(|| acks.join.clone())
    }

    pub fn clear_acks(&self) {
        *self.acks.lock().unwrap() = Told::default();
    }

    /// `name` took `slot`: the observers hear whose it is, and the lineups with them in it wait
    /// here until every copy has made the hand-over. The first copy's alone let Blaze announce the
    /// next join, which a copy that had not seen this one's slot yet took instead of it.
    pub fn seat(&self, name: &str, slot: u8, join: Option<&str>) {
        if let Some(join) = join {
            if let Some(pro) = self.pro_of(join).filter(|p| !p.is_empty()) {
                let mut frame = Vec::with_capacity(6 + join.len() + pro.len());
                frame.extend_from_slice(&((2 + join.len() + pro.len()) as u32).to_le_bytes());
                frame.extend_from_slice(&[PRO, join.len() as u8]);
                frame.extend_from_slice(join.as_bytes());
                frame.extend_from_slice(&pro);
                self.append(&frame);
            }
            let mut frame = Vec::with_capacity(6 + join.len());
            frame.extend_from_slice(&(2 + join.len() as u32).to_le_bytes());
            frame.extend_from_slice(&[OWNER, slot]);
            frame.extend_from_slice(join.as_bytes());
            self.append(&frame);
        }
        self.clear_acks();
        let name = name.trim_start_matches('@').to_string();
        *self.seating.lock().unwrap() = Some(Seating { name, since: Instant::now(), told: Told::default(), lineup: None });
    }

    fn release_lineup(&self) {
        let lineup = {
            let mut seating = self.seating.lock().unwrap();
            let Some(s) = seating.as_ref() else { return };
            let all = s.lineup.is_some() && s.told.by_all(&self.dir);
            if !all && s.since.elapsed() < SEATED_LIMIT {
                return;
            }
            if !all {
                crate::log!(Level::Warn, "Not every copy has shown {} in its lineup ({} did)", s.name, s.told.from.len());
            }
            seating.take().unwrap().lineup
        };
        if let Some(l) = lineup {
            self.pass_lineup(l);
        }
    }

    /// A player's lineup at a faceoff or after a hand-over: "<team>:<lineup entry>:<gamertag>,..."
    /// for the humans (online/client/spectating/midjoin.h LineupText). Passed on (on_lineup) for the
    /// open positions of a mid-match join; a repeat of the last one is not.
    fn take_lineup(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>) {
        let Some(lineup) = self.take_text(tcp, peer, early) else { return };
        let _ = tcp.write_all(b"OK\n");
        let _ = tcp.shutdown(Shutdown::Write);
        {
            let mut seating = self.seating.lock().unwrap();
            if let Some(s) = seating.as_mut() {
                if lineup.split(',').any(|h| joiner_in(h, &s.name)) {
                    *s.told.from.entry(peer).or_default() += 1;
                    s.lineup = Some(lineup);
                    return; // kick passes it on once every copy has said so
                }
            }
        }
        self.pass_lineup(lineup);
    }

    fn pass_lineup(&self, lineup: String) {
        {
            let mut last = self.last_lineup.lock().unwrap();
            if last.as_deref() == Some(lineup.as_str()) {
                return;
            }
            *last = Some(lineup.clone());
        }
        crate::log!(Level::Info, "Lineup: {}", if lineup.is_empty() { "no humans" } else { &lineup });
        if let Some(f) = self.on_lineup.get() {
            f(&lineup);
        }
    }

    /// A player's checkpoint after its hello: u32 length, then the checkpoint (`early` came with
    /// the hello). "RSC1 2" waits for the faceoff's agreement and answers "C1 <len>\n" and it.
    fn take_snap(&self, tcp: &mut TcpStream, peer: IpAddr, early: Vec<u8>, agree: bool) {
        if !self.dir.is_player(peer) {
            return refuse(tcp, peer, "not-a-player");
        }
        let deadline = Instant::now() + Duration::from_millis(HELLO_TIMEOUT_MS);
        let mut have = early;
        let mut read_to = |n: usize, have: &mut Vec<u8>| -> bool {
            let mut buf = [0u8; 8192];
            while have.len() < n {
                let Some(left) = deadline.checked_duration_since(Instant::now()) else { return false };
                let _ = tcp.set_read_timeout(Some(left.max(Duration::from_millis(1))));
                match tcp.read(&mut buf[..(n - have.len()).min(8192)]) {
                    Ok(0) | Err(_) => return false,
                    Ok(k) => have.extend_from_slice(&buf[..k]),
                }
            }
            true
        };
        if !read_to(4, &mut have) {
            return;
        }
        let size = i32::from_le_bytes(have[..4].try_into().unwrap());
        if !(12..=SNAP_LIMIT).contains(&size) {
            return refuse(tcp, peer, "bad-size");
        }
        if !read_to(4 + size as usize, &mut have) {
            return;
        }
        let cp = Arc::new(have[4..4 + size as usize].to_vec());
        if &cp[..4] != b"RSC1" {
            return refuse(tcp, peer, "bad-checkpoint");
        }
        let who = self.dir.at(peer);
        self.snaps.lock().unwrap().push_back((cp.to_vec(), if who.is_empty() { peer.to_string() } else { who }));
        let a = self.vote(peer, cp.clone());
        let version = u32::from_le_bytes(cp[4..8].try_into().unwrap());
        let mut agreed = None;
        if agree && version == 2 {
            // Decided at the latest AGREE_WAIT_MS after the faceoff's first vote.
            loop {
                agreed = {
                    let _list = self.agreements.lock().unwrap();
                    let mut g = a.lock().unwrap();
                    self.decide(&mut g)
                };
                if agreed.is_some() || self.closing.load(Ordering::SeqCst) {
                    break;
                }
                thread::sleep(Duration::from_millis(5));
            }
        }
        let _ = tcp.set_write_timeout(Some(Duration::from_secs(5)));
        match agreed {
            // The copy loads this already (take tick, archive, scales): no ~20 KB echo. An older
            // client reads any answer but "C1" as "keep your own", the same thing (#367).
            Some(c) if same_load(&c, &cp) => {
                let _ = tcp.write_all(b"SAME\n");
            }
            Some(c) => {
                let _ = tcp.write_all(format!("C1 {}\n", c.len()).as_bytes());
                let _ = tcp.write_all(&c);
            }
            None => {
                let _ = tcp.write_all(b"OK\n");
            }
        }
        let _ = tcp.shutdown(Shutdown::Write);
    }

    fn vote(&self, from: IpAddr, cp: Arc<Vec<u8>>) -> Arc<Mutex<Agreement>> {
        let key = vote_key(&cp);
        let x = u32::from_le_bytes(cp[8..12].try_into().unwrap());
        let v2 = cp.len() >= 32 && u32::from_le_bytes(cp[4..8].try_into().unwrap()) == 2;
        let ordinal = v2.then(|| u32::from_le_bytes(cp[20..24].try_into().unwrap()));
        let take_tick = v2.then(|| u32::from_le_bytes(cp[16..20].try_into().unwrap()));
        let mut list = self.agreements.lock().unwrap();
        let found = list.iter().rev().find(|g| {
            let g = g.lock().unwrap();
            g.ordinal == ordinal && g.take_tick == take_tick
                && if ordinal.is_none() { g.x == x } else { g.x.abs_diff(x) <= FACEOFF_MAX_APART }
        }).cloned();
        let a = match found {
            Some(a) => a,
            None => {
                let a = Arc::new(Mutex::new(Agreement { ordinal, take_tick, x, votes: vec![], first_ms: self.clock.ms(), decided: None, appended: false }));
                list.push(a.clone());
                // The 32 newest faceoffs, oldest out first.
                if list.len() > 32 {
                    list.remove(0);
                }
                a
            }
        };
        {
            let mut g = a.lock().unwrap();
            let mine = g.votes.iter().filter(|v| v.0 == from).count();
            if g.decided.is_none() && mine < self.dir.slots_at(from).max(1) {
                g.votes.push((from, key, cp));
            }
        }
        a
    }

    /// The faceoff's answer, kept once there is one: the checkpoint more than half the players
    /// sent; failing that, once every player voted or AGREE_WAIT_MS after the first vote, the
    /// first one taken (a split 2-player match is still healed).
    // ponytail: with no majority the first uploader decides; only an archive the relay can check
    // itself would close that.
    fn decide(&self, a: &mut Agreement) -> Option<Arc<Vec<u8>>> {
        if let Some(d) = &a.decided {
            return Some(d.clone());
        }
        if a.votes.is_empty() {
            return None;
        }
        let players = self.dir.count().max(1);
        let mut groups: Vec<(&Vec<u8>, usize, &Arc<Vec<u8>>)> = vec![];
        for v in &a.votes {
            match groups.iter_mut().find(|g| *g.0 == v.1) {
                Some(g) => g.1 += 1,
                None => groups.push((&v.1, 1, &v.2)),
            }
        }
        // MaxBy: the first of the largest.
        let best = groups.iter().fold(None::<&(&Vec<u8>, usize, &Arc<Vec<u8>>)>, |b, g| if b.is_none_or(|b| g.1 > b.1) { Some(g) } else { b }).unwrap();
        // When the votes still to come cannot make another checkpoint a majority, the answer is the
        // first vote's whatever comes, so it is given now: always so in a 2-player match, where the
        // first copy at the restore used to wait up to AGREE_WAIT_MS for its own answer (#367).
        let remaining = players.saturating_sub(a.votes.len());
        let other_best = groups.iter().filter(|g| *g.0 != a.votes[0].1).map(|g| g.1).max().unwrap_or(0);
        let decided = if best.1 * 2 > players {
            best.2.clone()
        } else if a.votes.len() >= players
            || (other_best + remaining) * 2 <= players
            || self.clock.ms() - a.first_ms >= AGREE_WAIT_MS
        {
            a.votes[0].2.clone()
        } else {
            return None;
        };
        a.decided = Some(decided.clone());
        a.votes.clear();
        Some(decided)
    }

    // One thread for every observer of this relay: woken by the tick thread when there is
    // something new (at most once a tick), else once a second (LIVE, the lateness rule).
    fn fan_out(self: Arc<Self>) {
        let mut close_by = 0i64;
        loop {
            {
                let closing = self.closing.load(Ordering::SeqCst);
                let timeout = if closing { Duration::from_millis(50) } else if self.live().is_empty() { Duration::from_secs(3600) } else { Duration::from_secs(1) };
                let mut w = self.wake.0.lock().unwrap();
                if !*w {
                    w = self.wake.1.wait_timeout(w, timeout).unwrap().0;
                }
                *w = false;
            }
            let now = self.clock.ms();
            let closing = self.closing.load(Ordering::SeqCst);
            if closing && close_by == 0 {
                close_by = now + 2000;
            }
            let end = self.published.load(Ordering::SeqCst);
            let (mut again, mut done) = (false, true);
            for o in self.live().iter() {
                if o.gone() {
                    continue;
                }
                self.send_lobby(o);
                match self.pump(o, end, now, &mut self.disk.lock().unwrap().0) {
                    Ok(a) => again |= a,
                    Err(e) => {
                        self.drop_observer(o, &format!("send failed: {e}"));
                        continue;
                    }
                }
                {
                    let f = o.fan.lock().unwrap();
                    if f.cursor < end || f.live_left > 0 {
                        done = false;
                    }
                }
                self.late(o, end, now, closing);
            }
            self.spill(end, &mut self.disk.lock().unwrap());
            if closing && (done || now >= close_by) {
                return;
            }
            if again {
                self.set_wake();
            }
        }
    }

    /// Sends what it can from the observer's cursor (LIVE frames on frame boundaries, about once
    /// a second). True when it read the spill file and wants another turn at once.
    fn pump(&self, o: &Observer, end: u64, now: i64, spill: &mut Option<File>) -> std::io::Result<bool> {
        let mut f = o.fan.lock().unwrap();
        if f.live_left > 0 && !send_live(o, &mut f)? {
            return Ok(false);
        }
        loop {
            if f.cursor >= f.chunk_end {
                // On a frame boundary. Also during a joiner's catch-up: LIVE tells it how far to go.
                if end > 0 && now - f.live_at >= 1000 {
                    f.live_at = now;
                    f.live[..4].copy_from_slice(&5u32.to_le_bytes());
                    f.live[4] = LIVE;
                    f.live[5..].copy_from_slice(&self.last_tick.load(Ordering::SeqCst).to_le_bytes());
                    f.live_left = 9;
                    if !send_live(o, &mut f)? {
                        return Ok(false);
                    }
                }
                if f.cursor >= end {
                    return Ok(false);
                }
                let (mut stop, want) = (end, f.cursor + SEND_CHUNK);
                if want < end {
                    let l = self.log.lock().unwrap();
                    let e = l.boundary.get((want >> BLOCK_SHIFT) as usize).copied().unwrap_or(0);
                    if e > f.cursor && e < end {
                        stop = e;
                    }
                }
                f.chunk_end = stop;
            }
            let (bytes, from_file) = self.read(f.cursor, f.chunk_end, spill)?;
            let mut sent = 0;
            while sent < bytes.len() {
                match (&o.socket).write(&bytes[sent..]) {
                    Ok(0) => return Err(std::io::Error::new(ErrorKind::WriteZero, "closed")),
                    Ok(n) => sent += n,
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) => return Err(e),
                }
            }
            f.cursor += sent as u64;
            if sent < bytes.len() {
                return Ok(false); // its socket is full: the next wake goes on
            }
            if from_file {
                return Ok(true); // more from the file, after the others had a turn
            }
        }
    }

    /// The log's bytes [from, to): from memory, or one block's part read back from the spill file.
    fn read(&self, from: u64, to: u64, spill: &mut Option<File>) -> std::io::Result<(Vec<u8>, bool)> {
        let mut out = Vec::with_capacity((to - from) as usize);
        let mut at = from;
        let l = self.log.lock().unwrap();
        while at < to {
            let b = (at >> BLOCK_SHIFT) as usize;
            let off = (at as usize) & (BLOCK - 1);
            let n = ((BLOCK - off) as u64).min(to - at) as usize;
            if b < l.sealed.len() {
                match &l.sealed[b] {
                    Some(block) => out.extend_from_slice(&block[off..off + n]),
                    None => {
                        if !out.is_empty() {
                            break;
                        }
                        drop(l);
                        let f = spill.as_mut().ok_or_else(|| std::io::Error::other("spilled block without a file"))?;
                        f.seek(SeekFrom::Start(((b as u64) << BLOCK_SHIFT) + off as u64))?;
                        let mut part = vec![0u8; n];
                        f.read_exact(&mut part)?;
                        return Ok((part, true));
                    }
                }
            } else {
                out.extend_from_slice(&l.head[off..off + n]);
            }
            at += n as u64;
        }
        Ok((out, false))
    }

    // An observer that stays behind is dropped: 30 s once caught up, 5 min for a first catch-up.
    fn late(&self, o: &Arc<Observer>, end: u64, now: i64, closing: bool) {
        let why = {
            let mut f = o.fan.lock().unwrap();
            if f.cursor >= end && f.live_left == 0 {
                f.behind_since = -1;
                f.caught_up = true;
                return;
            }
            if f.behind_since < 0 {
                f.behind_since = now;
            }
            if closing {
                return;
            }
            if f.caught_up && now - f.behind_since > QUEUE_LIMIT_MS {
                format!("its stream fell {} s behind", QUEUE_LIMIT_MS / 1000)
            } else if !f.caught_up && now - o.joined_ms > BACKLOG_MS {
                "its catch-up took too long".to_string()
            } else {
                return;
            }
        };
        self.drop_observer(o, &why);
    }

    // The pre-match lobby to the observer's game once it is ready for it. Never under the list
    // lock while sending: the tick thread holds the observer's lock and then takes others.
    fn send_lobby(&self, o: &Observer) {
        let (sent, ready) = {
            let g = o.game.lock().unwrap();
            (g.lobby_sent, g.connection.is_some())
        };
        let count = self.pre_match.lock().unwrap().len();
        if !ready || !o.lobby_ready.load(Ordering::SeqCst) || sent >= count {
            return;
        }
        let copy: Vec<Vec<u8>> = self.pre_match.lock().unwrap()[sent..].to_vec();
        for fragment in &copy {
            let mut g = o.game.lock().unwrap();
            if let Some(c) = g.connection.as_mut() {
                c.send(&Out::Lobby(fragment));
            }
            g.lobby_sent += 1;
        }
        if sent == 0 {
            crate::log!(Level::Info, "Observer {o}: the pre-match lobby so far went to its game ({} fragments)", copy.len());
        }
    }

    // Past MEMORY_BLOCKS the oldest whole blocks go to the spill file (written from this thread,
    // outside the log's lock) and their memory is freed.
    fn spill(&self, end: u64, (spill, failed): &mut (Option<File>, bool)) {
        let head = (end >> BLOCK_SHIFT) as usize;
        while !*failed && head - self.first_in_memory.load(Ordering::SeqCst).min(head) >= MEMORY_BLOCKS {
            let b = self.first_in_memory.load(Ordering::SeqCst);
            let block = self.log.lock().unwrap().sealed.get(b).cloned().flatten();
            let Some(block) = block else { return };
            let r = (|| -> std::io::Result<()> {
                if spill.is_none() {
                    *spill = Some(std::fs::OpenOptions::new().read(true).write(true).create_new(true).open(&self.spill_path)?);
                    // Gone from the directory at once: the open file stays usable, and a killed relay leaves nothing.
                    #[cfg(unix)]
                    let _ = std::fs::remove_file(&self.spill_path);
                }
                let f = spill.as_mut().unwrap();
                f.seek(SeekFrom::Start((b as u64) << BLOCK_SHIFT))?;
                f.write_all(&block)
            })();
            if let Err(e) = r {
                crate::log!(Level::Warn, "Observers: spill file failed ({e}); the frame log stays in memory");
                *failed = true;
                return;
            }
            self.log.lock().unwrap().sealed[b] = None;
            self.first_in_memory.store(b + 1, Ordering::SeqCst);
        }
    }
}

fn send_live(o: &Observer, f: &mut Fan) -> std::io::Result<bool> {
    let from = 9 - f.live_left;
    match (&o.socket).write(&f.live[from..]) {
        Ok(n) => f.live_left -= n,
        Err(e) if e.kind() == ErrorKind::WouldBlock => {}
        Err(e) => return Err(e),
    }
    Ok(f.live_left == 0)
}

fn refuse(tcp: &mut TcpStream, peer: IpAddr, why: &str) {
    crate::log!(Level::Info, "Observer stream from {peer} refused: {why}");
    let _ = tcp.set_write_timeout(Some(Duration::from_secs(5)));
    let _ = tcp.write_all(format!("NO {why}\n").as_bytes());
    let _ = tcp.shutdown(Shutdown::Write);
}

/// Whether a copy that sent `own` loads exactly `agreed`: same take tick, archive and trailer
/// after the controllers (the height scales c1_capture.cpp also takes from an answer).
fn same_load(agreed: &Arc<Vec<u8>>, own: &Arc<Vec<u8>>) -> bool {
    if Arc::ptr_eq(agreed, own) {
        return true;
    }
    let loaded = |cp: &[u8]| -> Option<Vec<u8>> {
        let (parts, _, end) = checkpoint::parts_end(cp)?;
        let mut v: Vec<u8> = parts.iter().filter(|p| p.0 == "take tick" || p.0 == "archive").flat_map(|p| p.1.clone()).collect();
        v.extend_from_slice(cp.get(end..)?);
        Some(v)
    };
    matches!((loaded(agreed), loaded(own)), (Some(a), Some(b)) if a == b)
}

/// What a copy loads from the answer: the take tick and the archive; the whole checkpoint when
/// it does not parse.
fn vote_key(cp: &[u8]) -> Vec<u8> {
    match checkpoint::parts(cp) {
        None => cp.to_vec(),
        Some((parts, _)) => parts.iter().filter(|p| p.0 == "take tick" || p.0 == "archive").flat_map(|p| p.1.clone()).collect(),
    }
}
