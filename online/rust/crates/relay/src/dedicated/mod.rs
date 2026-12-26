//! Dedicated.cs: the per-match relay. Construction binds the UDP port (a taken one is an
//! error before anything starts). `start` runs a receive thread (decode, queue; on Linux the tick reads the
//! socket itself, drain.rs) and the tick thread, which owns every player and does the work of each tick in a fixed order.

#[cfg(target_os = "linux")]
mod drain;
mod incoming;
mod kicks;
mod observers;
mod promotion;
mod rounds;

use crate::log::Level;
use crate::observer::lobby_assembler::Assembler;
use crate::observer::stream::{HelloFn, ObserverStream, PlayerDir};
use crate::player::{Player, Roster};
use crate::protocol::lobby_group::Grouper;
use crate::protocol::packet::{self, Out, DISCONNECT};
use crate::protocol::reliable::{Clock, Reliable};
use crate::sync_vote::SyncVote;
use crate::telemetry::{sink, stats::RelayTelemetry};
use crate::tick_clock::{self, DefaultLoop, Precise};
use crate::ticklog::TickLog;
use crate::json::Obj;
use std::collections::{HashMap, HashSet, VecDeque};
use std::net::{IpAddr, Ipv4Addr, SocketAddr, UdpSocket};
use std::sync::atomic::{AtomicBool, AtomicI64, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex, OnceLock};
use std::thread;
use std::time::{Duration, Instant};

const SEND_EMPTY_TICKS: i32 = 4;
const SHUTDOWN_AFTER_EMPTY_TICKS: i32 = 324000;
const KEEPALIVE_MS: i64 = 500;
const RECEIVE_BUFFER: usize = 1 << 20;
const SYNC_INTERVAL_MS: i64 = 200;
const STATS_INTERVAL_MS: i64 = 5000;
const STATS_INFO_INTERVAL_MS: i64 = 30000;
// Catch-up rounds: each player may cause at most CATCH_UP_BURST_MS of them at a stretch, earned
// back at one round per CATCH_UP_REFILL_TICKS ticks.
const CATCH_UP_BACKLOG: usize = 4;
const CATCH_UP_BURST_MS: f64 = 20000.0;
const CATCH_UP_REFILL_TICKS: f64 = 6.0;
// The game copies each CombinedInputs entry into a 252-byte buffer; framing has 4-bit kinds.
const MAX_INPUT_BYTES: usize = 252;
const MAX_PENDING_INPUTS: usize = 1024;
/// Datagrams one tick takes from the socket, at most: a flood waits (and overflows) in the kernel, not here.
#[cfg(target_os = "linux")]
const MAX_DATAGRAMS_PER_TICK: usize = 4096;
pub const LOAD_LIMIT_MS: i64 = 60000;

fn env(name: &str) -> Option<String> {
    std::env::var(name).ok()
}

pub fn lag_kick() -> bool {
    static V: OnceLock<bool> = OnceLock::new();
    *V.get_or_init(|| env("NHL_DEDICATED_LAGKICK").as_deref() != Some("0"))
}
pub fn only_sync_vote() -> bool {
    static V: OnceLock<bool> = OnceLock::new();
    *V.get_or_init(|| env("NHL_DEDICATED_LAGKICK").as_deref() == Some("vote"))
}
fn catch_up_enabled() -> bool {
    static V: OnceLock<bool> = OnceLock::new();
    *V.get_or_init(|| env("NHL_DEDICATED_CATCHUP").as_deref() != Some("0"))
}
fn precise_clock() -> bool {
    env("NHL_DEDICATED_TICKCLOCK").as_deref() == Some("1")
}

/// What a host sets for one match (a process of its own reads its environment).
#[derive(Default)]
pub struct Options {
    pub ticklog: Option<std::path::PathBuf>,
}

/// What the tick thread tells its owner (Managed or the standalone CLI).
pub struct Events {
    pub leaving: Box<dyn Fn(u8) + Send>,
    pub play_started: Box<dyn Fn() + Send>,
    pub stopped: Box<dyn FnOnce() + Send>,
    /// A mid-match join happened (the spectator's name, its slot) or was given up (None).
    pub joined: Box<dyn Fn(&str, Option<u8>) + Send>,
}

/// Slots the matchmaker reserved, by the player's address (each address holds a queue: players
/// behind one router share it). Every loopback address is the key "loopback".
#[derive(Default)]
pub struct Joins(Mutex<HashMap<String, VecDeque<u8>>>);

pub fn join_key(ip: IpAddr) -> String {
    let ip = ip.to_canonical();
    if ip.is_loopback() { "loopback".into() } else { ip.to_string() }
}

impl Joins {
    fn has(&self, ip: IpAddr) -> bool {
        self.0.lock().unwrap().get(&join_key(ip)).is_some_and(|q| !q.is_empty())
    }
    fn take(&self, ip: IpAddr) -> Option<u8> {
        let key = join_key(ip);
        let mut m = self.0.lock().unwrap();
        let q = m.get_mut(&key)?;
        let slot = q.pop_front();
        if q.is_empty() {
            m.remove(&key);
        }
        slot
    }
}

/// The parts another thread may use while the relay runs.
#[derive(Clone)]
pub struct Handle {
    stop: Arc<AtomicBool>,
    joins: Arc<Joins>,
    kicks: Arc<Mutex<VecDeque<u8>>>,
    count: Arc<AtomicUsize>,
    max: usize,
    stream: Option<Arc<ObserverStream>>,
    promotions: Arc<Mutex<promotion::Promotions>>,
}

impl Handle {
    pub fn stop(&self) {
        self.stop.store(true, Ordering::SeqCst);
    }

    pub fn add_joining_player(&self, slot: u8, ip: &str) -> bool {
        if self.count.load(Ordering::SeqCst) >= self.max {
            return false;
        }
        let key = ip.parse::<IpAddr>().map(join_key).unwrap_or_else(|_| ip.to_string());
        let mut m = self.joins.0.lock().unwrap();
        let q = m.entry(key).or_default();
        if !q.contains(&slot) {
            q.push_back(slot);
        }
        true
    }

    pub fn kick_by_vote(&self, slot: u8) {
        self.kicks.lock().unwrap().push_back(slot);
    }

    pub fn revoke_observer(&self, name: &str) {
        if let Some(s) = &self.stream {
            s.revoke(name);
        }
    }
}

pub type Incoming = Arc<Mutex<Vec<(SocketAddr, packet::Packet, f64)>>>;

pub struct Dedicated {
    port: u16,
    sock: Arc<UdpSocket>,
    players: Vec<Option<Player>>,
    /// Slots a player left during this match: never handed to a joiner (promotion.rs free_slot).
    /// Every copy keeps a left slot's game index for the rest of the match, so a joiner in it
    /// would be taken for the one who left (run r24 2026-12-20).
    /// When each slot's player left the match in progress (ms).
    left_in_match: Vec<Option<i64>>,
    roster: Roster,
    standalone: bool,
    max: usize,
    clock: Clock,
    period_ms: f64,
    ticks_run: i64,
    catch_up_ticks: i64,
    consecutive_empty: i32,
    match_started_ms: i64,
    first_ready_ms: i64,
    sync_vote: SyncVote,
    telemetry: Option<RelayTelemetry>,
    ticklog: Option<Arc<TickLog>>,
    lobby_messages: i64,
    strangers: HashSet<SocketAddr>,
    grouper: Grouper,
    stream: Option<Arc<ObserverStream>>,
    assembler: Assembler,
    observer_addresses: HashSet<IpAddr>,
    incoming: Incoming,
    undecodable: Arc<AtomicI64>,
    /// The tick reads the socket itself (Linux, drain.rs).
    reads_itself: bool,
    play_started: bool,
    head_to_head_over: bool,
    last_stats_ms: i64,
    last_info_stats_ms: i64,
    tick_errors: i64,
    last_tick_error_log_ms: i64,
    next_deadline_ms: f64,
    catch_up_burst: f64,
    dir: Arc<PlayerDir>,
    h: Handle,
    events: Option<Events>,
    test_promoted: bool,
}

impl Dedicated {
    pub fn new(tps: u32, max: usize, port: u16, standalone: bool, game: u64, on_hello: Option<HelloFn>, options: Options) -> std::io::Result<(Dedicated, Handle)> {
        // NHL_DEDICATED_BIND=<ipv4>: answer from that address only (a second local test stack).
        let bind: IpAddr = match env("NHL_DEDICATED_BIND").filter(|b| !b.is_empty()) {
            Some(b) => b.parse().map_err(|_| std::io::Error::other(format!("NHL_DEDICATED_BIND {b} is no address")))?,
            None => IpAddr::V4(Ipv4Addr::UNSPECIFIED),
        };
        let sock = Arc::new(UdpSocket::bind((bind, port))?);
        // Room for what arrives while this process waits for the CPU (the system's default is
        // 208 KB; Linux gives at most net.core.rmem_max). Without it the relay still works.
        let _ = socket2::SockRef::from(&*sock).set_recv_buffer_size(RECEIVE_BUFFER);
        let clock = Clock(Instant::now());
        let period_ms = 1000.0 / tps as f64;
        let ticklog = TickLog::open(options.ticklog, game, port, max, tps, clock).map(Arc::new);
        let dir = Arc::new(PlayerDir::default());
        let stream = ObserverStream::open(bind, port, game, clock, ticklog.clone(), dir.clone(), on_hello);
        let h = Handle {
            stop: Arc::new(AtomicBool::new(false)),
            joins: Arc::new(Joins::default()),
            kicks: Arc::new(Mutex::new(VecDeque::new())),
            count: Arc::new(AtomicUsize::new(0)),
            max,
            stream: stream.clone(),
            promotions: Arc::default(),
        };
        let d = Dedicated {
            port,
            sock,
            players: (0..max).map(|_| None).collect(),
            left_in_match: vec![None; max],
            roster: Roster::default(),
            standalone,
            max,
            clock,
            period_ms,
            ticks_run: 0,
            catch_up_ticks: 0,
            consecutive_empty: 0,
            match_started_ms: -1,
            first_ready_ms: -1,
            sync_vote: SyncVote::new(),
            telemetry: (game != 0 && sink::enabled()).then(|| RelayTelemetry::new(game, period_ms)),
            ticklog,
            lobby_messages: 0,
            strangers: HashSet::new(),
            grouper: Grouper::new(),
            stream,
            assembler: Assembler::new(),
            observer_addresses: HashSet::new(),
            incoming: Arc::default(),
            undecodable: Arc::new(AtomicI64::new(0)),
            reads_itself: false,
            play_started: false,
            head_to_head_over: false,
            last_stats_ms: 0,
            last_info_stats_ms: -STATS_INFO_INTERVAL_MS,
            tick_errors: 0,
            last_tick_error_log_ms: -5000,
            next_deadline_ms: 0.0,
            catch_up_burst: CATCH_UP_BURST_MS / period_ms,
            dir,
            h: h.clone(),
            events: None,
            test_promoted: false,
        };
        Ok((d, h))
    }

    /// Starts the receive and tick threads; the tick thread raises `events.stopped` at the end.
    pub fn start(mut self, events: Events) -> thread::JoinHandle<()> {
        let net = self.begin(events, false);
        thread::Builder::new().name("MainThread".into()).spawn(move || {
            self.main_loop();
            self.cleanup(net);
        }).unwrap()
    }

    /// Starts all but the tick thread. The receive thread, where the tick does not read the socket itself.
    fn begin(&mut self, events: Events, hosted: bool) -> Option<thread::JoinHandle<()>> {
        self.events = Some(events);
        // The simulated network needs each packet as it comes.
        #[cfg(target_os = "linux")]
        {
            self.reads_itself = crate::lagsim::get().is_none() && self.sock.local_addr().is_ok_and(|a| a.is_ipv4()) && drain::stamp(&self.sock);
        }
        let net = (!self.reads_itself).then(|| {
            let (sock, incoming, undecodable, stop, clock) = (self.sock.clone(), self.incoming.clone(), self.undecodable.clone(), self.h.stop.clone(), self.clock);
            crate::log::spawn("NetworkThread", move || receive_loop(sock, incoming, undecodable, stop, clock))
        });
        if let Some(s) = &self.stream {
            s.start(hosted);
        }
        net
    }

    /// In a host (host.rs), which calls `hosted_tick` every period and `end_hosted` once that is false.
    pub fn start_hosted(&mut self, events: Events) {
        let _ = self.begin(events, true);
    }

    pub fn port(&self) -> u16 {
        self.port
    }

    /// The tick that was due at `due`; false once the match is over.
    pub fn hosted_tick(&mut self, due: Instant) -> bool {
        if self.stopping() {
            return false;
        }
        self.next_deadline_ms = due.saturating_duration_since(self.clock.0).as_secs_f64() * 1000.0;
        self.guarded_tick();
        self.ticks_run += 1;
        !self.stopping()
    }

    /// Ends the match and waits (at most 6 s) for the last thread that holds its port.
    pub fn end_hosted(mut self) {
        self.cleanup(None);
        let sock = Arc::downgrade(&self.sock);
        drop(self);
        let deadline = Instant::now() + Duration::from_secs(6);
        while sock.strong_count() > 0 && Instant::now() < deadline {
            thread::sleep(Duration::from_millis(5));
        }
    }

    fn stopping(&self) -> bool {
        self.h.stop.load(Ordering::SeqCst)
    }

    fn stop(&self) {
        self.h.stop();
    }

    fn main_loop(&mut self) {
        if precise_clock() {
            tick_clock::raise_priority();
            let mut clock = Precise::new(self.period_ms);
            let (mut reanchors, mut worst, mut last_log) = (0, 0.0f64, 0i64);
            crate::log!(Level::Info, "Server started! (precise tick clock)");
            while !self.stopping() {
                let late = clock.wait_next();
                self.next_deadline_ms = self.clock.ms_f();
                if late > 0.0 {
                    // Counted, not logged per event: logging here would delay the next tick too.
                    reanchors += 1;
                    worst = worst.max(late);
                }
                if reanchors > 0 && self.clock.ms() - last_log >= 5000 {
                    crate::log!(Level::Info, "ServerTick: {}: tick schedule re-anchored {reanchors} times in the last {} s, worst {worst:.1} ms late", self.ticks_run, (self.clock.ms() - last_log) / 1000);
                    (reanchors, worst, last_log) = (0, 0.0, self.clock.ms());
                }
                self.guarded_tick();
                self.ticks_run += 1;
            }
            return;
        }
        let mut lp = DefaultLoop::new(self.clock.0, self.period_ms);
        crate::log!(Level::Info, "Server started!");
        let stop = self.h.stop.clone();
        while lp.wait(&|| stop.load(Ordering::SeqCst)) {
            self.next_deadline_ms = lp.deadline_ms();
            self.guarded_tick();
            lp.ran();
            self.ticks_run += 1;
        }
    }

    // A failed tick is logged (at most every 5 s) and the next one runs, as the C# relay does.
    fn guarded_tick(&mut self) {
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.tick()));
        if let Err(e) = r {
            self.tick_errors += 1;
            let now = self.clock.ms();
            if now - self.last_tick_error_log_ms >= 5000 {
                let what = e.downcast_ref::<String>().cloned().or_else(|| e.downcast_ref::<&str>().map(|s| s.to_string())).unwrap_or_default();
                crate::log!(Level::Error, "ServerTick: {} failed ({} failed ticks since the last report): {what}", self.ticks_run, self.tick_errors);
                self.last_tick_error_log_ms = now;
                self.tick_errors = 0;
            }
        }
    }

    fn tick(&mut self) {
        let now = self.clock.ms_f();
        if let Some(t) = self.telemetry.as_mut() {
            t.tick(now);
        }
        self.process_incoming();
        self.take_vote_kicks();
        self.build_and_send_rounds();
        if catch_up_enabled() {
            self.build_and_send_catch_up();
        }
        self.keepalive_connections();
        if self.match_started_ms < 0 {
            self.check_loading();
        }
        self.keep_observers();
        self.check_lagging_players();
        self.check_sync_vote();
        let ready = self.grouper.expire(self.clock.ms());
        self.forward_lobby(ready);
        self.log_connection_stats();
        if let Some(s) = &self.stream {
            s.kick();
        }
        self.check_promotion();
    }

    fn log_connection_stats(&mut self) {
        let now = self.clock.ms();
        if now - self.last_stats_ms < STATS_INTERVAL_MS {
            return;
        }
        self.last_stats_ms = now;
        let mut level = Level::Debug;
        if now - self.last_info_stats_ms >= STATS_INFO_INTERVAL_MS {
            self.last_info_stats_ms = now;
            level = Level::Info;
        }
        let undecodable = self.undecodable.swap(0, Ordering::SeqCst);
        if undecodable > 0 {
            crate::log!(Level::Info, "NETSTATS {undecodable} undecodable datagrams in the last {} s", STATS_INTERVAL_MS / 1000);
        }
        for i in 0..self.players.len() {
            let Some(p) = &self.players[i] else { continue };
            let c = &p.conn;
            let s = c.stats;
            crate::log!(level, "NETSTATS {p}: queued inputs {}, starved ticks {}, unacked {} (oldest {} ms), silent {} ms, sent {}, resend requests {}, inputs received {}, retransmits {}, duplicates {}, requests sent {}, in ok/old/ahead {}/{}/{}, catch-up ticks {}",
                p.pending_count(), p.starved_ticks, c.unacked_count(), c.oldest_unacked_age_ms(), now - c.last_receive_ms, s.packets_sent, s.resend_requests,
                p.inputs_received, s.retransmits, s.redundant, s.resend_requests_sent, s.incoming_accepted, s.incoming_old, s.incoming_ahead, self.catch_up_ticks);
            self.take_counters(i);
        }
    }

    /// The counters since the last stats line go to telemetry and start again.
    fn take_counters(&mut self, i: usize) {
        let Some(p) = self.players[i].as_mut() else { return };
        if let Some(t) = self.telemetry.as_mut() {
            t.player(p.slot).counters(p.starved_ticks, p.folds, p.conn.stats.resend_requests, p.conn.stats.retransmits);
        }
        p.starved_ticks = 0;
        p.folds = 0;
        p.inputs_received = 0;
        p.conn.reset_stats();
    }

    fn cleanup(&mut self, net: Option<thread::JoinHandle<()>>) {
        for i in 0..self.players.len() {
            if let Some(p) = &self.players[i] {
                p.conn.send_signal(DISCONNECT, 0);
                self.take_counters(i);
            }
        }
        if let Some(s) = &self.stream {
            for o in s.live().iter() {
                if let Some(c) = &o.game.lock().unwrap().connection {
                    c.send_signal(DISCONNECT, 0);
                }
            }
        }
        if let Some(t) = self.telemetry.as_mut() {
            t.end(self.clock.ms_f());
        }
        sink::wake_sender();
        if let Some(t) = &self.ticklog {
            t.close();
            if let Some(e) = t.error() {
                crate::log!(Level::Warn, "Tick log {} failed: {e}", t.path.display());
            }
        }
        // Stopped before the observers' last flush (up to 2 s): a managed relay exits on it.
        if let Some(ev) = self.events.take() {
            (ev.stopped)();
        }
        if let Some(s) = &self.stream {
            s.close();
        }
        let deadline = Instant::now() + Duration::from_secs(1);
        while net.as_ref().is_some_and(|n| !n.is_finished()) && Instant::now() < deadline {
            thread::sleep(Duration::from_millis(5));
        }
        crate::log!(Level::Info, "Server stopped");
    }

    fn connected(&self) -> usize {
        self.players.iter().filter(|p| p.is_some()).count()
    }

    fn player_at(&self, sender: SocketAddr) -> Option<usize> {
        self.players.iter().position(|p| p.as_ref().is_some_and(|p| p.endpoint == sender))
    }

    fn sync_dir(&self) {
        *self.dir.players.lock().unwrap() = self.players.iter().flatten().map(|p| (p.endpoint.ip(), p.to_string())).collect();
        self.h.count.store(self.connected(), Ordering::SeqCst);
    }

    fn log_line(&self, line: Obj) {
        if let Some(t) = &self.ticklog {
            t.write(line);
        }
    }

    fn event(&self, evt: &str, slot: Option<u8>, reason: Option<&str>, detail: Option<String>) {
        if let Some(t) = &self.telemetry {
            t.event(evt, slot, reason, detail);
        }
    }

    fn create_player(&mut self, id: u32, ep: SocketAddr, slot: u8) {
        crate::log!(Level::Info, "{id},  {ep}, {slot}");
        let now = self.clock.ms();
        let mut p = Player::new(id, ep, Reliable::new(self.sock.clone(), ep, self.clock), slot, now, self.catch_up_burst);
        // Its connection request counts as heard from: one that never sends again is stall-kicked.
        p.conn.last_receive_ms = now;
        // One joining a match in progress: its own start is now.
        if self.match_started_ms >= 0 {
            p.match_start_seq = p.conn.next_outgoing();
        }
        let shared = self.players.iter().flatten().filter(|o| o.endpoint.ip() == ep.ip()).count();
        self.players[slot as usize] = Some(p);
        self.sync_dir();
        self.event("join", Some(slot), None, Some(Obj::new().int("shared_address", shared as i64).done()));
        self.log_line(Obj::new().str("k", "join").int("slot", slot).int("shared_address", shared as i64));
        let p = self.players[slot as usize].as_ref().unwrap();
        p.conn.send_signal(packet::CONNECTION_ACCEPT, id);
        self.broadcast_roster();
        crate::log!(Level::Info, "Player {} joined the server", self.players[slot as usize].as_ref().unwrap());
    }

    fn remove_player(&mut self, i: usize, why: Option<&str>) {
        self.take_counters(i);
        let slot = self.players[i].as_ref().unwrap().slot;
        let now = self.clock.ms_f();
        if let Some(t) = self.telemetry.as_mut() {
            t.left(slot, now, why);
        }
        self.log_line(Obj::new().str("k", "leave").int("slot", slot).opt_str("why", why));
        self.sync_vote.forget(slot);
        let p = self.players[i].take().unwrap();
        if self.match_started_ms >= 0 {
            self.left_in_match[i] = Some(self.clock.ms());
        }
        self.sync_dir();
        // A head-to-head match that lost a player is over (the game left alone in it crashes):
        // no more ticks; Blaze ends the game for the other.
        if self.max == 2 && self.match_started_ms >= 0 && !self.head_to_head_over {
            self.head_to_head_over = true;
            crate::log!(Level::Info, "Player {p} left the head-to-head match: it is over");
        }
        if !self.head_to_head_over {
            self.broadcast_roster();
        }
        if self.connected() == 0 {
            self.stop();
        }
        if !self.standalone {
            if let Some(e) = &self.events {
                (e.leaving)(i as u8);
            }
        }
    }

    fn kick(&mut self, i: usize, why: &str) {
        let p = self.players[i].as_ref().unwrap();
        crate::log!(Level::Warn, "LAGKICK {p}: {why}. Dropping them so the others play on.");
        self.event("kick", Some(p.slot), Some(why), None);
        p.conn.send_signal(DISCONNECT, 0);
        self.remove_player(i, Some(why));
    }

    fn take_vote_kicks(&mut self) {
        loop {
            let Some(slot) = self.h.kicks.lock().unwrap().pop_front() else { return };
            let i = slot as usize;
            if i >= self.players.len() || self.players[i].is_none() {
                crate::log!(Level::Info, "VOTEKICK slot {slot}: no player there");
                continue;
            }
            let p = self.players[i].as_ref().unwrap();
            crate::log!(Level::Warn, "VOTEKICK {p}: the other players voted them out");
            self.event("kick", Some(p.slot), Some("vote"), None);
            p.conn.send_signal(DISCONNECT, 0);
            self.remove_player(i, Some("vote kick"));
        }
    }

    fn broadcast_roster(&mut self) {
        self.roster.update(&self.players);
        let (version, mask) = (self.roster.version, self.roster.mask);
        self.log_line(Obj::new().str("k", "roster").int("v", version).int("mask", mask));
        for p in self.players.iter_mut().flatten() {
            p.conn.send(&Out::Roster { version, mask });
        }
        if let Some(s) = &self.stream {
            for o in s.live().iter() {
                if let Some(c) = o.game.lock().unwrap().connection.as_mut() {
                    c.send(&Out::Roster { version, mask });
                }
            }
        }
    }

    fn all_ready(&self) -> bool {
        let mut any = false;
        for p in self.players.iter().flatten() {
            if !p.ready {
                return false;
            }
            any = true;
        }
        any
    }

    fn start_if_all_ready(&mut self) {
        if self.match_started_ms >= 0 || !self.all_ready() {
            return;
        }
        // A head-to-head game left alone in a match crashes; Blaze ends that game.
        if self.max == 2 && self.connected() < 2 {
            return;
        }
        crate::log!(Level::Info, "All players are done loading, the game will start now");
        self.match_started_ms = self.clock.ms();
        self.left_in_match.fill(None);
        self.event("start", None, Some("loaded"), None);
        self.log_line(Obj::new().str("k", "start"));
        for p in self.players.iter_mut().flatten() {
            p.match_start_seq = p.conn.next_outgoing();
        }
        for p in self.players.iter_mut().flatten() {
            p.conn.send(&Out::Ready);
        }
        if let Some(s) = self.stream.clone() {
            for o in s.live().iter() {
                self.send_observer_ready(o);
            }
        }
    }

    /// Lobby fragments to every other player, and to the observers: in their stream once the
    /// match's rounds began, else over their games' connections (the fan-out sends those).
    fn forward_lobby(&mut self, fragments: Vec<(u8, Vec<u8>)>) {
        for (from, f) in &fragments {
            for p in self.players.iter_mut().flatten() {
                if p.slot != *from {
                    p.conn.send(&Out::Lobby(f));
                }
            }
        }
        let Some(s) = self.stream.clone() else { return };
        if s.ticking() {
            for (from, f) in &fragments {
                for message in self.assembler.add(*from, f) {
                    s.lobby(self.ticks_run as u32, *from, &message);
                }
            }
            return;
        }
        for (_, f) in fragments {
            s.pre_match_lobby(f);
        }
    }
}

fn receive_loop(sock: Arc<UdpSocket>, incoming: Incoming, undecodable: Arc<AtomicI64>, stop: Arc<AtomicBool>, clock: Clock) {
    let _ = sock.set_read_timeout(Some(Duration::from_millis(100)));
    let mut buf = vec![0u8; 65536];
    while !stop.load(Ordering::SeqCst) {
        let (n, from) = match sock.recv_from(&mut buf) {
            Ok(r) => r,
            // A player whose game closed: Windows reports the ICMP "port unreachable" our next
            // packet to it got as a reset on this socket. It must never end this thread.
            Err(_) => continue,
        };
        match packet::decode(&buf[..n]) {
            Ok(p) => {
                let queue = incoming.clone();
                let clock = clock.clone();
                let enqueue = move || queue.lock().unwrap().push((from, p, clock.ms_f()));
                match crate::lagsim::get() {
                    Some(lag) => lag.pass(&from, true, enqueue),
                    None => enqueue(),
                }
            }
            Err(e) => {
                // Anyone can send the port garbage: counted (NETSTATS), never dumped.
                undecodable.fetch_add(1, Ordering::Relaxed);
                crate::log!(Level::Debug, "Undecodable datagram from {from} ({n} bytes): {e}");
            }
        }
        if crate::log::enabled(Level::Trace) {
            crate::log!(Level::Trace, "Received from: {} ({n} bytes)", from.ip());
        }
    }
}
