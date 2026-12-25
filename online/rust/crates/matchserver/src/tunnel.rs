//! The UDP game tunnel (matchserver.py `class Tunnel`): `--role all` runs it in process,
//! `--role tunnel` (tunnelsplit.rs) on its own. Packet layouts: the comment above `TUNNEL_MAGIC`
//! in matchserver.py, and documentation/servers/matchserver.md "Tunnel".
//!
//! One thread reads the socket (a blocking `recv_from`, no async runtime between the kernel and
//! the forwarding). Each datagram takes the state lock once, writes its answer into buffers the
//! thread reuses, lets go of the lock, then sends: DATA and VOICE allocate nothing. Lookups
//! (tickets, friends, invites, messages) never run under the lock: inline after it (`--role all`,
//! as Python) or on the 4 lookup threads (`--role tunnel`).

use crate::presence::Presence;
use crate::{info, warn};
use serde_json::Value;
use std::collections::{HashMap, HashSet};
use std::net::{IpAddr, SocketAddr, UdpSocket};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Condvar, Mutex, MutexGuard, OnceLock};
use std::time::{Duration, Instant};

pub trait Tunnel: Send + Sync {
    /// Usernames of the verified games in the tunnel right now, sorted by lower-case name.
    fn online_users(&self) -> Vec<String>;
    /// Games in the tunnel right now (registered within TUNNEL_ONLINE_TTL), signed in or not.
    fn online_count(&self) -> usize;
    /// A game of this XUID is in the tunnel now.
    fn online(&self, xuid: u64) -> bool;
    /// The username of a verified game of `xuid` online from `ip` (Blaze sign-in), else None.
    fn verify(&self, xuid: u64, ip: &str) -> Option<String>;
    /// Verified games online on an older release than the newest (sorted by lower-case name).
    fn outdated_users(&self) -> Vec<String>;
    /// An account was renamed: its games in the tunnel go by the new name.
    fn renamed(&self, user_id: i64, username: &str);
    /// `peer_probe`: the two games ping each other's direct socket; {"ok", "direct_ms" (the slower
    /// side's, -1 when either got no answer), "server_ms": [a's, b's]} or {"ok": false, "why"}.
    fn peer_probe(&self, a: u64, b: u64) -> Value;
}

/// The most a tunnel datagram is read as.
pub const MAX_DATAGRAM: usize = 2048;
const MAGIC: &[u8; 4] = b"NHLT";
pub const TUNNEL_IDLE_TTL: f64 = 60.0;
pub const TUNNEL_ONLINE_TTL: f64 = 30.0; // games re-register every 10 s
const TUNNEL_PER_IP: u32 = 32;
const TUNNEL_PROBES: u64 = 64;
const TUNNEL_MAX_PENDING: usize = 256;
const TUNNEL_PENDING_EACH: usize = 4;
const VOICE_TTL: f64 = 6.0;
/// A game's direct socket says DIRECT-HELLO every 2 s; one quiet this long is not probed.
const DIRECT_TTL: f64 = 10.0;
/// A peer probe waits this long for both games' reports (they ping each other for 1.5 s).
pub const PROBE_WAIT: Duration = Duration::from_secs(3);
const LOOKUP_THREADS: usize = 4;

/// A game ticket's account.
pub struct TicketUser {
    pub id: i64,
    pub name: String,
    pub version: Value,
    pub platform: Value,
    /// `Accounts.xuid(name)`: built from the account's first name.
    pub xuid: u64,
}

pub type Looked<T> = std::result::Result<T, String>;

/// What the tunnel asks of the rest of the server: Friends, Accounts, GM Connected and the
/// release gate (`--role all`: `App`), or the api process over HTTP (`tunnelsplit::ApiLink`).
pub trait Lookups: Send + Sync {
    /// `ip`: the game's tunnel address, logged against the account (`Accounts::note_ip`).
    fn ticket_info(&self, ticket: &str, ip: &str) -> Looked<Option<TicketUser>>;
    /// The account's friends (as `Friends.listing`), each with its XUID.
    fn friends(&self, user_id: i64) -> Looked<Vec<(String, u64)>>;
    fn user_for_xuid(&self, xuid: u64) -> Looked<Option<(i64, String)>>;
    fn are_friends(&self, a: i64, b: i64) -> Looked<bool>;
    /// GM Connected league mates (false without the league service).
    fn league_mates(&self, a: u64, b: u64) -> Looked<bool>;
    /// GM Connected keeps an invite; the leagues it names ([] without the league service).
    fn note_invite(&self, sender: u64, invitee: u64, text: &str) -> Looked<Vec<String>>;
    /// The launcher is on its channel's newest release (always, with no gate).
    fn current(&self, version: &Value, platform: &Value) -> bool;
}

impl Lookups for crate::handler::App {
    fn ticket_info(&self, ticket: &str, ip: &str) -> Looked<Option<TicketUser>> {
        let info = self.accounts.ticket_info(ticket, ip).map_err(|e| format!("{e:?}"))?;
        Ok(info.map(|(id, name, version, platform)| TicketUser { id, xuid: self.accounts.xuid(&name), name, version, platform }))
    }
    fn friends(&self, user_id: i64) -> Looked<Vec<(String, u64)>> {
        let names = self.friends.listing(user_id).map_err(|e| format!("{e:?}"))?.friends;
        Ok(names.into_iter().map(|n| (self.accounts.xuid(&n), n)).map(|(xuid, n)| (n, xuid)).collect())
    }
    fn user_for_xuid(&self, xuid: u64) -> Looked<Option<(i64, String)>> {
        self.friends.user_for_xuid(xuid).map_err(|e| format!("{e:?}"))
    }
    fn are_friends(&self, a: i64, b: i64) -> Looked<bool> {
        self.friends.are_friends(a, b).map_err(|e| format!("{e:?}"))
    }
    fn league_mates(&self, a: u64, b: u64) -> Looked<bool> {
        Ok(self.gmc.as_ref().is_some_and(|g| g.league_mates(a as i128, b as i128)))
    }
    fn note_invite(&self, sender: u64, invitee: u64, text: &str) -> Looked<Vec<String>> {
        Ok(self.gmc.as_ref().map(|g| g.note_invite(sender as i128, invitee as i128, text)).unwrap_or_default())
    }
    fn current(&self, version: &Value, platform: &Value) -> bool {
        self.releases.current(version, platform)
    }
}

/// `_hears`: two players of a match hear each other: both have voice on (JOIN flag bit 1
/// clear), and, when either is limited to its side (bit 2: EASHL), they are on the same side.
fn hears(side: u8, flags: u8, other_side: u8, other_flags: u8) -> bool {
    if flags & 2 != 0 || other_flags & 2 != 0 {
        return false;
    }
    (flags & 4 == 0 && other_flags & 4 == 0) || (side == other_side && side != 255)
}

/// `invite_what`: the game mode an invite is to ("a Versus game"), from the sender's status.
fn invite_what(status: Option<&str>) -> &'static str {
    let Some(status) = status else { return "" };
    for prefix in ["Lobby: ", "Playing ", "Queue: "] {
        if let Some(rest) = status.strip_prefix(prefix) {
            return match rest.split(" (").next().unwrap_or("") {
                "Versus" => "a Versus game",
                "Ranked" => "a Ranked game",
                "Team Play" => "a Team Play lobby",
                "EASHL Drop-In" => "an EASHL Drop-In game",
                "EASHL Club" => "an EASHL Club game",
                "HUT" => "a HUT game",
                _ => "",
            };
        }
    }
    ""
}

fn name16(out: &mut Vec<u8>, name: &str) {
    let b = &name.as_bytes()[..name.len().min(15)];
    out.extend_from_slice(b);
    out.resize(out.len() + 16 - b.len(), 0);
}

fn head(out: &mut Vec<u8>, kind: u8) {
    out.clear();
    out.extend_from_slice(MAGIC);
    out.extend_from_slice(&[kind, 0, 0, 0]);
}

fn u16_at(d: &[u8], at: usize) -> u16 {
    u16::from_le_bytes([d[at], d[at + 1]])
}
fn u32_at(d: &[u8], at: usize) -> u32 {
    u32::from_le_bytes(d[at..at + 4].try_into().unwrap())
}
fn u64_at(d: &[u8], at: usize) -> u64 {
    u64::from_le_bytes(d[at..at + 8].try_into().unwrap())
}
fn vip_at(d: &[u8], at: usize) -> [u8; 4] {
    d[at..at + 4].try_into().unwrap()
}

/// A verified game's account. `xuid` is the one its ticket proved (Python asks
/// `Accounts.xuid(name)` again each time; the same number, without a database lookup per frame).
#[derive(Clone)]
struct User {
    id: i64,
    name: String,
    lower: String,
    xuid: u64,
}

struct Voice {
    game: u64,
    joined: f64,
    tokens: f64,
    at: f64,
    side: u8,
    flags: u8,
}

/// Python's dicts, one per attribute, keyed alike (their lifetimes differ: see `_sweep`).
#[derive(Default)]
struct State {
    by_addr: HashMap<[u8; 4], (SocketAddr, f64)>,
    by_endpoint: HashMap<SocketAddr, [u8; 4]>,
    xuid_of: HashMap<SocketAddr, u64>,
    endpoint_of: HashMap<u64, SocketAddr>,
    verified: HashMap<SocketAddr, User>,
    release: HashMap<SocketAddr, (Value, Value)>,
    voice: HashMap<SocketAddr, Voice>,
    voice_games: HashMap<u64, HashSet<SocketAddr>>,
    per_ip: HashMap<IpAddr, u32>,
    checking: HashSet<SocketAddr>,
    swept: f64,
    refused_at: f64,
    voice_swept: f64,
    /// Accounts an admin muted in voice or banned (Moderation): their voice goes to no one.
    voice_muted: HashSet<i64>,
    /// Virtual address -> its game's direct socket endpoint and when it last said DIRECT-HELLO.
    direct: HashMap<[u8; 4], (SocketAddr, f64)>,
}

/// A peer probe waiting for the two games' reports (direct ms, server ms) by virtual address.
struct Probe {
    vips: [[u8; 4]; 2],
    reports: HashMap<[u8; 4], (i32, i32)>,
}

impl State {
    fn online(&self, xuid: u64, now: f64) -> bool {
        let Some(ep) = self.endpoint_of.get(&xuid) else { return false };
        let Some(vip) = self.by_endpoint.get(ep) else { return false };
        self.by_addr.get(vip).is_some_and(|h| h.0 == *ep && now - h.1 <= TUNNEL_ONLINE_TTL)
    }

    /// `_forget_endpoint`: drops an endpoint's entry in by_endpoint, and its count in per_ip.
    fn forget_endpoint(&mut self, ep: SocketAddr) {
        if self.by_endpoint.remove(&ep).is_some() {
            if let Some(n) = self.per_ip.get_mut(&ep.ip()) {
                *n -= 1;
                if *n == 0 {
                    self.per_ip.remove(&ep.ip());
                }
            }
        }
    }

    /// `_address_for`: a stable address per player (from the XUID), never one another live
    /// endpoint holds; None when TUNNEL_PROBES tries find none.
    fn address_for(&self, xuid: u64, ep: SocketAddr, now: f64) -> Option<[u8; 4]> {
        (0..TUNNEL_PROBES).find_map(|i| {
            let n = ((xuid as u128 + i as u128 * 7919) % (250 * 250)) as u32;
            let vip = [10, 66, (1 + n / 250) as u8, (1 + n % 250) as u8];
            let free = self.by_addr.get(&vip).is_none_or(|h| h.0 == ep || now - h.1 > TUNNEL_IDLE_TTL);
            free.then_some(vip)
        })
    }

    /// `_sweep`: forgets the endpoints quiet past TUNNEL_IDLE_TTL.
    fn sweep(&mut self, now: f64) {
        let all: HashSet<SocketAddr> =
            self.by_endpoint.keys().chain(self.xuid_of.keys()).chain(self.verified.keys()).copied().collect();
        for ep in all {
            let vip = self.by_endpoint.get(&ep).copied();
            let held = vip.and_then(|v| self.by_addr.get(&v)).filter(|h| h.0 == ep).copied();
            if held.is_some_and(|h| now - h.1 <= TUNNEL_IDLE_TTL) {
                continue;
            }
            self.forget_endpoint(ep);
            if let (Some(vip), Some(_)) = (vip, held) {
                self.by_addr.remove(&vip);
            }
            if let Some(x) = self.xuid_of.remove(&ep) {
                if self.endpoint_of.get(&x) == Some(&ep) {
                    self.endpoint_of.remove(&x);
                }
            }
            self.verified.remove(&ep);
            self.release.remove(&ep);
        }
        self.direct.retain(|_, d| now - d.1 <= TUNNEL_IDLE_TTL);
    }

    fn refuse(&mut self, now: f64, why: &str) {
        if now - self.refused_at > 60.0 {
            // once a minute at most: a flood must not fill the log
            self.refused_at = now;
            warn!("tunnel: a new game was refused: {why}");
        }
    }

    fn voice_set(&mut self, ep: SocketAddr, v: Voice) {
        if self.voice.get(&ep).is_some_and(|old| old.game != v.game) {
            self.voice_drop(ep);
        }
        self.voice_games.entry(v.game).or_default().insert(ep);
        self.voice.insert(ep, v);
    }

    fn voice_drop(&mut self, ep: SocketAddr) -> Option<Voice> {
        let old = self.voice.remove(&ep)?;
        if let Some(game) = self.voice_games.get_mut(&old.game) {
            game.remove(&ep);
            if game.is_empty() {
                self.voice_games.remove(&old.game);
            }
        }
        Some(old)
    }
}

/// A datagram's lookup, run after the state lock is let go.
enum Lookup {
    Ticket(String, u64),
    Friends(u32),
    Invite(Vec<u8>),
    Message(Vec<u8>),
}

/// The receive thread's reused buffers: one answer, sent to each of `to`.
#[derive(Default)]
struct Out {
    buf: Vec<u8>,
    to: Vec<SocketAddr>,
}

type Job = Box<dyn FnOnce() + Send>;

pub struct UdpTunnel {
    sock: UdpSocket,
    pub port: u16,
    state: Mutex<State>,
    lookups: OnceLock<Arc<dyn Lookups>>,
    presence: Arc<Presence>,
    /// --role tunnel: the lookup threads' queue. None: lookups run on the receive thread.
    later: Option<Mutex<Sender<Job>>>,
    later_rx: Mutex<Option<Receiver<Job>>>,
    /// Lookups waiting on `later`: in all, and per endpoint.
    pending: Mutex<(usize, HashMap<SocketAddr, usize>)>,
    /// Peer probes by token, and their reports' signal.
    probes: Mutex<HashMap<[u8; 8], Probe>>,
    probe_cv: Condvar,
}

/// A lock that a panicked holder doesn't poison for good (Python goes on after an exception).
fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(|e| e.into_inner())
}

impl UdpTunnel {
    /// Binds the UDP port (at startup, as Python). `pool`: lookups on threads (--role tunnel).
    pub fn bind(host: &str, port: u16, presence: Arc<Presence>, pool: bool) -> std::io::Result<Arc<UdpTunnel>> {
        let sock = UdpSocket::bind((host, port))?;
        // Every tunneled game shares this socket: room for what arrives while the process waits
        // for the CPU (the default is 208 KB; Linux gives at most net.core.rmem_max).
        let _ = socket2::SockRef::from(&sock).set_recv_buffer_size(4 << 20);
        let port = sock.local_addr()?.port();
        let (later, later_rx) = if pool {
            let (tx, rx) = channel();
            (Some(Mutex::new(tx)), Some(rx))
        } else {
            (None, None)
        };
        Ok(Arc::new(UdpTunnel {
            sock,
            port,
            state: Mutex::default(),
            lookups: OnceLock::new(),
            presence,
            later,
            later_rx: Mutex::new(later_rx),
            pending: Mutex::default(),
            probes: Mutex::default(),
            probe_cv: Condvar::new(),
        }))
    }

    /// Starts the receive thread (and the lookup threads) once the lookups exist.
    pub fn start(self: &Arc<Self>, lookups: Arc<dyn Lookups>) {
        let _ = self.lookups.set(lookups);
        if let Some(rx) = lock(&self.later_rx).take() {
            let rx = Arc::new(Mutex::new(rx));
            for i in 0..LOOKUP_THREADS {
                let rx = rx.clone();
                let spawned = std::thread::Builder::new().name(format!("tunnel-lookup-{i}")).spawn(move || loop {
                    let job = lock(&rx).recv();
                    match job {
                        Ok(job) => job(),
                        Err(_) => return,
                    }
                });
                if let Err(e) = spawned {
                    crate::error!("tunnel: no lookup thread: {e}");
                }
            }
        }
        let me = self.clone();
        std::thread::Builder::new().name("tunnel".into()).spawn(move || me.run()).expect("tunnel thread");
    }

    fn lookups(&self) -> &dyn Lookups {
        self.lookups.get().expect("tunnel started without lookups").as_ref()
    }

    fn run(self: Arc<Self>) {
        let mut buf = [0u8; MAX_DATAGRAM];
        let mut out = Out { buf: Vec::with_capacity(MAX_DATAGRAM + 64), to: Vec::with_capacity(32) };
        loop {
            // An error is one datagram's (Windows reports an ICMP port unreachable from an
            // earlier send as a reset, and a datagram past MAX_DATAGRAM as too long): go on.
            let Ok((n, ep)) = self.sock.recv_from(&mut buf) else { continue };
            let handled = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| self.handle(&buf[..n], ep, &mut out)));
            if handled.is_err() {
                crate::error!("tunnel datagram from {ep}: panicked");
            }
        }
    }

    fn handle(self: &Arc<Self>, data: &[u8], ep: SocketAddr, out: &mut Out) {
        out.to.clear();
        if data.len() < 8 || &data[..4] != MAGIC {
            return;
        }
        let lookup = self.handle_locked(&mut lock(&self.state), data, ep, out);
        // --role all: the ticket is looked up before WELCOME goes out, as Python does.
        if let Some(l) = lookup {
            self.dispatch(l, ep);
        }
        for to in &out.to {
            let _ = self.sock.send_to(&out.buf, to);
        }
    }

    fn handle_locked(&self, st: &mut State, data: &[u8], ep: SocketAddr, out: &mut Out) -> Option<Lookup> {
        let (kind, now) = (data[4], crate::py::now());
        if now - st.swept > TUNNEL_IDLE_TTL {
            st.swept = now;
            st.sweep(now);
        }
        if kind == 1 && data.len() >= 20 {
            let xuid = u64_at(data, 12);
            // A game re-registers every few seconds as its keepalive: it keeps the address it
            // has. The same endpoint with another XUID (another account's game) registers anew.
            if let Some(vip) = st.by_endpoint.get(&ep).copied() {
                if st.by_addr.get(&vip).is_some_and(|h| h.0 == ep) && st.xuid_of.get(&ep).is_none_or(|x| *x == xuid) {
                    if let Some(h) = st.by_addr.get_mut(&vip) {
                        h.1 = now;
                    }
                    st.endpoint_of.entry(xuid).or_insert(ep); // its holder was swept
                    let lookup = self.check_ticket(st, data, xuid, ep);
                    self.welcome(data, vip, ep, out);
                    return lookup;
                }
            }
            if !st.by_endpoint.contains_key(&ep) && st.per_ip.get(&ep.ip()).copied().unwrap_or(0) >= TUNNEL_PER_IP {
                st.refuse(now, &format!("{TUNNEL_PER_IP} games already registered from its address"));
                return None;
            }
            st.forget_endpoint(ep);
            let Some(vip) = st.address_for(xuid, ep, now) else {
                st.refuse(now, "no free address");
                return None;
            };
            if let Some(prev) = st.xuid_of.get(&ep).copied() {
                if prev != xuid && st.endpoint_of.get(&prev) == Some(&ep) {
                    st.endpoint_of.remove(&prev); // the account whose game this endpoint was is gone from it
                }
            }
            if let Some(stale) = st.by_addr.get(&vip).map(|h| h.0) {
                st.forget_endpoint(stale);
            }
            st.by_addr.insert(vip, (ep, now));
            st.by_endpoint.insert(ep, vip);
            *st.per_ip.entry(ep.ip()).or_default() += 1;
            // A verified game keeps its XUID until a game whose ticket proves the account takes
            // it (verify_ticket): a HELLO alone names no one.
            let old = st.endpoint_of.get(&xuid).copied();
            if old.is_none_or(|o| o == ep || !st.verified.contains_key(&o)) {
                st.endpoint_of.insert(xuid, ep);
            }
            st.verified.remove(&ep);
            st.release.remove(&ep);
            st.xuid_of.insert(ep, xuid);
            let lookup = self.check_ticket(st, data, xuid, ep);
            self.welcome(data, vip, ep, out);
            info!("tunnel: {ep} is {}.{}.{}.{}", vip[0], vip[1], vip[2], vip[3]);
            return lookup;
        }
        if kind == 16 && data.len() >= 20 {
            self.direct_hello(st, data, ep, now, out);
            return None;
        }
        let vip = *st.by_endpoint.get(&ep)?;
        if let Some(h) = st.by_addr.get_mut(&vip) {
            h.1 = now;
        }
        // A game no ticket proved gets the answers the lookups would give it (no friends, "not
        // friends") at once: it makes no lookups, and sends no game data.
        let verified = st.verified.contains_key(&ep);
        let n = data.len();
        match kind {
            5 if n >= 12 => {
                if verified {
                    return Some(Lookup::Friends(u32_at(data, 8)));
                }
                self.reply(out, 6, &data[8..12], &[0], ep);
            }
            7 if n >= 21 => {
                if verified {
                    return Some(Lookup::Invite(data.to_vec()));
                }
                self.reply(out, 9, &data[8..12], &[2], ep);
            }
            14 if n >= 22 => {
                if verified {
                    return Some(Lookup::Message(data.to_vec()));
                }
                self.reply(out, 9, &data[8..12], &[2], ep);
            }
            18 if n >= 24 && verified => self.probe_report(data, vip),
            12 => self.voice_join(st, data, ep, now, out),
            10 => self.voice_packet(st, data, ep, now, out),
            4 if n >= 16 && verified => {
                if let Some(&(dest, seen)) = st.by_addr.get(&vip_at(data, 8)) {
                    if now - seen <= TUNNEL_IDLE_TTL {
                        head(&mut out.buf, 4);
                        out.buf.extend_from_slice(&vip);
                        out.buf.extend_from_slice(&data[14..16]); // source port
                        out.buf.extend_from_slice(&data[12..14]); // dest port
                        out.buf.extend_from_slice(&data[16..]);
                        out.to.push(dest);
                    }
                }
            }
            _ => {}
        }
        None
    }

    /// `_direct_hello`: a game's direct socket, kept for its virtual address when its verified
    /// tunnel endpoint is on the same address (nobody registers a socket for another's game).
    fn direct_hello(&self, st: &mut State, data: &[u8], ep: SocketAddr, now: f64, out: &mut Out) {
        let xuid = u64_at(data, 12);
        let Some(main) = st.endpoint_of.get(&xuid).copied() else { return };
        let Some(vip) = st.by_endpoint.get(&main).copied() else { return };
        let Some(user) = st.verified.get(&main) else { return };
        if main.ip() != ep.ip() {
            return;
        }
        let name = user.name.clone();
        if st.direct.insert(vip, (ep, now)).is_none_or(|old| old.0 != ep) {
            info!("tunnel: {name}'s direct socket is {ep}");
        }
        let IpAddr::V4(ip) = ep.ip() else { return };
        let mut body = Vec::with_capacity(6);
        body.extend_from_slice(&ip.octets());
        body.extend_from_slice(&ep.port().to_le_bytes());
        self.reply(out, 16, &data[8..12], &body, ep);
    }

    /// `_probe_report`: one game's direct and server round trips for a probe it was in.
    fn probe_report(&self, data: &[u8], vip: [u8; 4]) {
        let token: [u8; 8] = data[8..16].try_into().unwrap();
        let direct = u32_at(data, 16) as i32;
        let server = u32_at(data, 20) as i32;
        let mut probes = lock(&self.probes);
        if let Some(p) = probes.get_mut(&token).filter(|p| p.vips.contains(&vip)) {
            p.reports.insert(vip, (direct, server));
            self.probe_cv.notify_all();
        }
    }

    fn reply(&self, out: &mut Out, kind: u8, a: &[u8], b: &[u8], ep: SocketAddr) {
        head(&mut out.buf, kind);
        out.buf.extend_from_slice(a);
        out.buf.extend_from_slice(b);
        out.to.push(ep);
    }

    fn welcome(&self, data: &[u8], vip: [u8; 4], ep: SocketAddr, out: &mut Out) {
        self.reply(out, 2, &data[8..12], &vip, ep);
    }

    /// `_check_ticket`: a HELLO's game ticket, if any.
    fn check_ticket(&self, st: &mut State, data: &[u8], xuid: u64, ep: SocketAddr) -> Option<Lookup> {
        if st.verified.contains_key(&ep) || data.len() <= 20 {
            return None;
        }
        // decode("ascii", "ignore").strip("\0")
        let raw = &data[20..data.len().min(84)];
        let ticket: String = raw.iter().filter(|b| b.is_ascii()).map(|&b| b as char).collect();
        let ticket = ticket.trim_matches('\0').to_string();
        // --role tunnel: one lookup per endpoint at a time; the game's next HELLO asks again.
        if self.later.is_some() && !st.checking.insert(ep) {
            return None;
        }
        Some(Lookup::Ticket(ticket, xuid))
    }

    /// `_run`: a lookup at once (--role all), or on the lookup threads; dropped when too many
    /// wait (the game sends the datagram again).
    fn dispatch(self: &Arc<Self>, l: Lookup, ep: SocketAddr) {
        let Some(later) = &self.later else {
            self.lookup(l, ep);
            return;
        };
        {
            let mut p = lock(&self.pending);
            let mine = p.1.get(&ep).copied().unwrap_or(0);
            if p.0 >= TUNNEL_MAX_PENDING || mine >= TUNNEL_PENDING_EACH {
                drop(p);
                if matches!(l, Lookup::Ticket(..)) {
                    lock(&self.state).checking.remove(&ep);
                }
                return;
            }
            p.0 += 1;
            *p.1.entry(ep).or_default() += 1;
        }
        let me = self.clone();
        let job: Job = Box::new(move || {
            me.lookup(l, ep);
            let mut p = lock(&me.pending);
            p.0 -= 1;
            if let Some(n) = p.1.get_mut(&ep) {
                *n -= 1;
                if *n == 0 {
                    p.1.remove(&ep);
                }
            }
        });
        let _ = lock(later).send(job);
    }

    fn lookup(&self, l: Lookup, ep: SocketAddr) {
        let done = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| match l {
            Lookup::Ticket(ticket, xuid) => self.verify_ticket(&ticket, xuid, ep),
            Lookup::Friends(nonce) => self.friends_reply(nonce, ep),
            Lookup::Invite(data) => self.invite(&data, ep),
            Lookup::Message(data) => self.message(&data, ep),
        }));
        match done {
            Ok(Ok(())) => {}
            // the api process is restarting or unreachable: the game asks again
            Ok(Err(e)) => warn!("tunnel: lookup failed: {e}"),
            Err(_) => crate::error!("tunnel lookup panicked"),
        }
    }

    fn send(&self, kind: u8, body: &[u8], to: SocketAddr) {
        let mut p = Vec::with_capacity(8 + body.len());
        head(&mut p, kind);
        p.extend_from_slice(body);
        let _ = self.sock.send_to(&p, to);
    }

    /// `_verify_ticket`: the endpoint is the account's when the XUID is its own.
    fn verify_ticket(&self, ticket: &str, xuid: u64, ep: SocketAddr) -> Looked<()> {
        let info = self.lookups().ticket_info(ticket, &ep.ip().to_string());
        let mut st = lock(&self.state);
        st.checking.remove(&ep);
        let Some(u) = info? else { return Ok(()) };
        // Looked up off the receive thread: the endpoint may have registered as someone else
        // meanwhile. One that lost the XUID to a newer verified game (no xuid_of) stays unverified.
        if u.xuid != xuid || st.xuid_of.get(&ep) != Some(&xuid) {
            return Ok(());
        }
        // Only a game whose ticket proves the account takes the XUID from another endpoint.
        if let Some(old) = st.endpoint_of.get(&xuid).copied() {
            if old != ep {
                st.xuid_of.remove(&old);
                st.verified.remove(&old);
                st.release.remove(&old);
            }
        }
        st.endpoint_of.insert(xuid, ep);
        let lower = crate::py::lower(&u.name);
        st.verified.insert(ep, User { id: u.id, name: u.name.clone(), lower, xuid });
        st.release.insert(ep, (u.version, u.platform));
        drop(st);
        info!("tunnel: {ep} is {} (verified)", u.name);
        Ok(())
    }

    fn friends_reply(&self, nonce: u32, ep: SocketAddr) -> Looked<()> {
        let me = lock(&self.state).verified.get(&ep).map(|u| u.id);
        let mut body = nonce.to_le_bytes().to_vec();
        body.push(0);
        if let Some(id) = me {
            let mut list = self.lookups().friends(id)?;
            list.truncate(crate::friends::MAX_FRIENDS as usize);
            let st = lock(&self.state);
            let now = crate::py::now();
            for (name, xuid) in &list {
                body.extend_from_slice(&xuid.to_le_bytes());
                body.push(st.online(*xuid, now) as u8);
                name16(&mut body, name);
            }
            body[4] = list.len() as u8;
        }
        self.send(6, &body, ep);
        Ok(())
    }

    /// The sender (its XUID, verified account) and, when the target's game is online, its endpoint.
    fn sender(&self, ep: SocketAddr) -> (u64, Option<User>) {
        let st = lock(&self.state);
        (st.xuid_of.get(&ep).copied().unwrap_or(0), st.verified.get(&ep).cloned())
    }

    fn online_endpoint(&self, xuid: u64) -> Option<SocketAddr> {
        let st = lock(&self.state);
        if st.online(xuid, crate::py::now()) {
            st.endpoint_of.get(&xuid).copied()
        } else {
            None
        }
    }

    fn invite(&self, data: &[u8], ep: SocketAddr) -> Looked<()> {
        let (id, to_xuid, n) = (u32_at(data, 8), u64_at(data, 12), data[20] as usize);
        let info = &data[21..data.len().min(21 + n)];
        let (from_xuid, sender) = self.sender(ep);
        let lk = self.lookups();
        let target = lk.user_for_xuid(to_xuid)?;
        let mut status = 2u8;
        let mut mates = from_xuid != 0 && lk.league_mates(from_xuid, to_xuid)?;
        if let (Some(s), Some(t)) = (&sender, &target) {
            if !mates {
                mates = self.presence.room_mates(&s.name, &t.1);
            }
            if mates || lk.are_friends(s.id, t.0)? {
                status = 1;
                if let Some(dest) = self.online_endpoint(to_xuid) {
                    let what = invite_what(self.presence.get(&s.name).as_deref());
                    let what = &what.as_bytes()[..what.len().min(255)];
                    let mut body = id.to_le_bytes().to_vec();
                    body.extend_from_slice(&from_xuid.to_le_bytes());
                    name16(&mut body, &s.name);
                    body.push(info.len() as u8);
                    body.extend_from_slice(info);
                    body.push(what.len() as u8);
                    body.extend_from_slice(what);
                    self.send(8, &body, dest);
                    status = 0;
                    let to = if what.is_empty() { String::new() } else { format!(" to {}", String::from_utf8_lossy(what)) };
                    info!("tunnel: {} invited {}{to}", s.name, t.1);
                }
            }
        }
        let mut ack = id.to_le_bytes().to_vec();
        ack.push(status);
        self.send(9, &ack, ep);
        Ok(())
    }

    fn message(&self, data: &[u8], ep: SocketAddr) -> Looked<()> {
        let (id, to_xuid, n) = (u32_at(data, 8), u64_at(data, 12), u16_at(data, 20) as usize);
        let text = String::from_utf8_lossy(&data[22..data.len().min(22 + n.min(1000))]).into_owned();
        let (from_xuid, sender) = self.sender(ep);
        let lk = self.lookups();
        let target = lk.user_for_xuid(to_xuid)?;
        let mut status = 2u8;
        let mates = from_xuid != 0 && lk.league_mates(from_xuid, to_xuid)?;
        if let (Some(s), Some(t)) = (&sender, &target) {
            if mates || lk.are_friends(s.id, t.0)? {
                status = 1;
                let leagues = lk.note_invite(from_xuid, to_xuid, &text)?;
                if let Some(dest) = self.online_endpoint(to_xuid) {
                    let body_text = &text.as_bytes()[..text.len().min(1000)];
                    let league = leagues.first().map(String::as_bytes).unwrap_or_default();
                    let league = &league[..league.len().min(255)];
                    let mut body = id.to_le_bytes().to_vec();
                    body.extend_from_slice(&from_xuid.to_le_bytes());
                    name16(&mut body, &s.name);
                    body.extend_from_slice(&(body_text.len() as u16).to_le_bytes());
                    body.extend_from_slice(body_text);
                    body.push(league.len() as u8);
                    body.extend_from_slice(league);
                    self.send(15, &body, dest);
                    status = 0;
                }
                let league = leagues.first().map(|l| format!(" (GM Connected league {})", crate::py::repr_str(l))).unwrap_or_default();
                info!("tunnel: {} sent {} a message{league}{}", s.name, t.1, if status == 0 { "" } else { " (offline)" });
            }
        }
        let mut ack = id.to_le_bytes().to_vec();
        ack.push(status);
        self.send(9, &ack, ep);
        Ok(())
    }

    fn voice_join(&self, st: &mut State, data: &[u8], ep: SocketAddr, now: f64, out: &mut Out) {
        if data.len() < 17 {
            return;
        }
        let (mut game_id, flags) = (u64_at(data, 8), data[16]);
        // The player's side in the match (0 / 1; 255 or absent: not known). Flags: bit 1 voice
        // off (in the match for the roster only), bit 2 voice with its own side only (EASHL).
        let side = data.get(17).copied().unwrap_or(255);
        let user = st.verified.get(&ep).cloned();
        if now - st.voice_swept >= 1.0 {
            // a walk of every entry: not on each JOIN
            st.voice_swept = now;
            let stale: Vec<SocketAddr> = st.voice.iter().filter(|(_, v)| now - v.joined > VOICE_TTL * 10.0).map(|(e, _)| *e).collect();
            for e in stale {
                st.voice_drop(e); // games that went quiet without leaving
            }
        }
        let mut players = None;
        let status = if flags & 1 != 0 {
            let old = st.voice_drop(ep);
            if let (Some(old), Some(u)) = (old, &user) {
                info!("tunnel: voice: {} left game {}", u.name, old.game);
            }
            3
        } else if let Some(u) = &user {
            players = self.presence.game_players(game_id as i128);
            let mut found = players.as_ref().is_some_and(|p| p.contains(&u.lower));
            if !found {
                // The game picks the first game its GameManager lists, which could be a stale
                // or other one: the player's own game (Blaze presence) is the one, and the
                // roster answer names it, so the game sends and listens under that id from then on.
                if let Some(actual) = self.presence.game_of(&u.name) {
                    if let Some(p) = self.presence.game_players(actual) {
                        // Python's `(game_id := actual)` is falsy for 0
                        if let Some(g) = u64::try_from(actual).ok().filter(|&g| g != 0) {
                            game_id = g;
                            players = Some(p);
                            found = true;
                        }
                    }
                }
            }
            if !found {
                2
            } else if !self.presence.game_playing(game_id as i128) {
                // Voice is for the match only, in every mode: not the lobby before it. The game
                // asks again every 2 s.
                if st.voice_drop(ep).is_some() {
                    info!("tunnel: voice: {} left game {game_id} (not being played)", u.name);
                }
                4
            } else {
                // A re-join (every 2 s) keeps the rate limit's tokens; only a new join is logged.
                match st.voice.get(&ep) {
                    Some(old) if old.game == game_id => {
                        let (tokens, at) = (old.tokens, old.at);
                        st.voice_set(ep, Voice { game: game_id, joined: now, tokens, at, side, flags });
                    }
                    _ => {
                        st.voice_set(ep, Voice { game: game_id, joined: now, tokens: 20.0, at: now, side, flags });
                        info!("tunnel: voice: {} joined game {game_id}", u.name);
                    }
                }
                0
            }
        } else {
            1
        };
        head(&mut out.buf, 13);
        out.buf.extend_from_slice(&game_id.to_le_bytes());
        out.buf.extend_from_slice(&[status, 0]);
        if status == 0 {
            // Everyone else of the match: the in-match players list (both sides, voice on or off).
            let players = players.unwrap_or_default();
            let mut count = 0u8;
            for other in st.voice_games.get(&game_id).into_iter().flatten() {
                let v = &st.voice[other];
                let Some(ou) = st.verified.get(other) else { continue };
                if *other != ep && now - v.joined <= VOICE_TTL && players.contains(&ou.lower) && count < 255 {
                    let voice_on = v.flags & 2 == 0 && !st.voice_muted.contains(&ou.id);
                    out.buf.extend_from_slice(&ou.xuid.to_le_bytes());
                    name16(&mut out.buf, &ou.name);
                    out.buf.extend_from_slice(&[v.side, if voice_on { 1 } else { 0 }]);
                    count += 1;
                }
            }
            out.buf[17] = count;
        }
        out.to.push(ep);
    }

    fn voice_packet(&self, st: &mut State, data: &[u8], ep: SocketAddr, now: f64, out: &mut Out) {
        if data.len() < 20 {
            return;
        }
        let game_id = u64_at(data, 8);
        let payload = &data[20..];
        let State { verified, voice, voice_games, voice_muted, .. } = st;
        let Some(user) = verified.get(&ep) else { return };
        let Some(entry) = voice.get(&ep) else { return };
        if payload.is_empty()
            || payload.len() > 400
            || entry.game != game_id
            || now - entry.joined > VOICE_TTL
            || entry.flags & 2 != 0
            || voice_muted.contains(&user.id)
        {
            return;
        }
        let (side, flags) = (entry.side, entry.flags);
        let to = &mut out.to;
        let ok = self.presence.with_game_players(game_id as i128, |players| {
            if !players.contains(&user.lower) {
                return false;
            }
            for other in voice_games.get(&game_id).into_iter().flatten() {
                let v = &voice[other];
                if *other != ep
                    && now - v.joined <= VOICE_TTL
                    && verified.get(other).is_some_and(|ou| players.contains(&ou.lower))
                    && hears(side, flags, v.side, v.flags)
                {
                    to.push(*other);
                }
            }
            true
        });
        if ok != Some(true) || !self.presence.game_playing(game_id as i128) {
            out.to.clear();
            return;
        }
        let Some(entry) = voice.get_mut(&ep) else { return };
        let tokens = (entry.tokens + (now - entry.at).max(0.0) * 60.0).min(20.0);
        entry.at = now;
        if tokens < 1.0 {
            entry.tokens = tokens;
            out.to.clear();
            return;
        }
        entry.tokens = tokens - 1.0;
        head(&mut out.buf, 11);
        out.buf.extend_from_slice(&game_id.to_le_bytes());
        out.buf.extend_from_slice(&user.xuid.to_le_bytes());
        name16(&mut out.buf, &user.name);
        out.buf.extend_from_slice(&data[16..19]); // seq, flags
        out.buf.push(0);
        out.buf.extend_from_slice(payload);
    }

    /// The accounts whose voice goes to no one (Moderation; the split tunnel's presence pull).
    pub fn set_voice_muted(&self, muted: HashSet<i64>) {
        lock(&self.state).voice_muted = muted;
    }

    /// The XUIDs of the games in the tunnel right now (control `/state`).
    pub fn online_xuids(&self) -> Vec<u64> {
        let st = lock(&self.state);
        let now = crate::py::now();
        st.endpoint_of.keys().copied().filter(|x| st.online(*x, now)).collect()
    }

    fn current(&self, release: Option<(Value, Value)>) -> bool {
        let (v, p) = release.unwrap_or((Value::Null, Value::Null));
        self.lookups.get().is_none_or(|l| l.current(&v, &p))
    }
}

fn sorted_unique(names: impl Iterator<Item = String>) -> Vec<String> {
    let mut v: Vec<String> = names.collect::<HashSet<_>>().into_iter().collect();
    crate::py::sort_lower(&mut v);
    v
}

impl Tunnel for UdpTunnel {
    fn online_users(&self) -> Vec<String> {
        let st = lock(&self.state);
        let now = crate::py::now();
        sorted_unique(st.verified.values().filter(|u| st.online(u.xuid, now)).map(|u| u.name.clone()))
    }

    fn online_count(&self) -> usize {
        let st = lock(&self.state);
        let now = crate::py::now();
        st.by_addr.values().filter(|h| now - h.1 <= TUNNEL_ONLINE_TTL).count()
    }

    fn online(&self, xuid: u64) -> bool {
        lock(&self.state).online(xuid, crate::py::now())
    }

    fn verify(&self, xuid: u64, ip: &str) -> Option<String> {
        let (user, release) = {
            let st = lock(&self.state);
            let ep = *st.endpoint_of.get(&xuid)?;
            if ep.ip().to_string() != ip || !st.online(xuid, crate::py::now()) {
                return None;
            }
            (st.verified.get(&ep).map(|u| u.name.clone()), st.release.get(&ep).cloned())
        };
        let user = user?;
        if !self.current(release) {
            info!("tunnel: {user} may not sign in, a newer release is out");
            return None;
        }
        Some(user)
    }

    fn outdated_users(&self) -> Vec<String> {
        let online: Vec<(String, Option<(Value, Value)>)> = {
            let st = lock(&self.state);
            let now = crate::py::now();
            st.verified
                .iter()
                .filter(|(_, u)| st.online(u.xuid, now))
                .map(|(ep, u)| (u.name.clone(), st.release.get(ep).cloned()))
                .collect()
        };
        sorted_unique(online.into_iter().filter(|(_, r)| !self.current(r.clone())).map(|(n, _)| n))
    }

    fn renamed(&self, user_id: i64, username: &str) {
        let mut st = lock(&self.state);
        for u in st.verified.values_mut().filter(|u| u.id == user_id) {
            u.name = username.to_string();
            u.lower = crate::py::lower(username);
        }
    }

    fn peer_probe(&self, a: u64, b: u64) -> Value {
        let no = |why: &str| serde_json::json!({"ok": false, "why": why});
        let sides: Vec<(SocketAddr, [u8; 4], SocketAddr)> = {
            let st = lock(&self.state);
            let now = crate::py::now();
            let mut sides = Vec::new();
            for xuid in [a, b] {
                let main = st.endpoint_of.get(&xuid).copied();
                let vip = main.and_then(|m| st.by_endpoint.get(&m).copied());
                let direct = vip.and_then(|v| st.direct.get(&v).copied());
                match (main, vip, direct) {
                    (Some(m), Some(v), Some(d)) if st.verified.contains_key(&m) && now - d.1 <= DIRECT_TTL => {
                        sides.push((m, v, d.0))
                    }
                    _ => return no("a game has no direct socket"),
                }
            }
            sides
        };
        if sides[0].1 == sides[1].1 {
            return no("one game");
        }
        let token: [u8; 8] = crate::py::random_bytes(8).try_into().unwrap();
        lock(&self.probes).insert(token, Probe { vips: [sides[0].1, sides[1].1], reports: HashMap::new() });
        for (me, other) in [(&sides[0], &sides[1]), (&sides[1], &sides[0])] {
            let SocketAddr::V4(d) = other.2 else { continue };
            let mut body = Vec::with_capacity(20);
            body.extend_from_slice(&token);
            body.extend_from_slice(&other.1);
            body.extend_from_slice(&d.ip().octets());
            body.extend_from_slice(&d.port().to_le_bytes());
            body.extend_from_slice(&[0, 0]);
            self.send(17, &body, me.0);
        }
        let until = Instant::now() + PROBE_WAIT;
        let mut probes = lock(&self.probes);
        while probes.get(&token).is_some_and(|p| p.reports.len() < 2) {
            let left = until.saturating_duration_since(Instant::now());
            if left.is_zero() {
                break;
            }
            probes = self.probe_cv.wait_timeout(probes, left).unwrap_or_else(|e| e.into_inner()).0;
        }
        let reports = probes.remove(&token).map(|p| p.reports).unwrap_or_default();
        drop(probes);
        let (Some(ra), Some(rb)) = (reports.get(&sides[0].1), reports.get(&sides[1].1)) else { return no("no report") };
        let direct = if ra.0 < 0 || rb.0 < 0 { -1 } else { ra.0.max(rb.0) };
        serde_json::json!({"ok": true, "direct_ms": direct, "server_ms": [ra.1, rb.1]})
    }
}
