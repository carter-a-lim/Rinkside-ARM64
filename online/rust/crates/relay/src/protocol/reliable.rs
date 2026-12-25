//! One reliable connection (a player's or an observer's game): ReliableConnection.cs and
//! RttEstimator.cs. Sent packets are kept encoded until acknowledged, so a resend is the same
//! bytes (the C# relay kept the packet and encoded it again, with the same header).

use super::packet::{self, Out, SyncBlock, RESEND_REQUEST, SEQUENCE_MAX};
use crate::log::{self, Level};
use std::collections::VecDeque;
use std::net::{SocketAddr, UdpSocket};
use std::sync::{Arc, OnceLock};
use std::time::Instant;

// Resends are go-back-N bursts with a ceiling: a request resends the sequence asked and at most
// RETRANSMIT_BURST after it; requests that burst covers wait RETRANSMIT_REQUEST_INTERVAL_MS (the
// game asks again for every packet after a gap). A packet unacknowledged for
// RETRANSMIT_TIMEOUT_MS starts a burst on its own (a lost request).
const RETRANSMIT_BURST: usize = 24;
const RETRANSMIT_REQUEST_INTERVAL_MS: i64 = 150;
const RETRANSMIT_TIMEOUT_MS: i64 = 300;
const REQUEST_RESEND_MIN_INTERVAL_MS: i64 = 50;
// A connection that asked for a resend gets the LOSSY_COPIES packets before each one again with it,
// for this long: what a short dropout took arrives with the first packet after it, not a round
// trip later.
const REDUNDANT_FOR_MS: i64 = 30000;
const LOSSY_COPIES: u32 = 4;

/// NHL_DEDICATED_DUPLICATE: unset = every round goes out twice, 1 = every packet, 0 = neither
/// (only the REDUNDANT_FOR_MS after a resend).
fn always_redundant(out: &Out) -> bool {
    static V: OnceLock<Option<bool>> = OnceLock::new();
    match V.get_or_init(|| std::env::var("NHL_DEDICATED_DUPLICATE").ok().map(|v| v == "1")) {
        Some(all) => *all,
        // Rounds, and the syncs between them (one would leave the round before it without its
        // copy). Not the lobby: its history is a thousand packets at once, each answered.
        None => matches!(out, Out::Combined { .. } | Out::Sync(_)),
    }
}

/// NHL_DEDICATED_LOSSY_COPIES: LOSSY_COPIES (1 = as other connections).
fn lossy_copies() -> u32 {
    static V: OnceLock<u32> = OnceLock::new();
    *V.get_or_init(|| std::env::var("NHL_DEDICATED_LOSSY_COPIES").ok().and_then(|v| v.parse().ok()).unwrap_or(LOSSY_COPIES).min(8))
}

fn rtt_resend() -> bool {
    static V: OnceLock<bool> = OnceLock::new();
    *V.get_or_init(|| std::env::var("NHL_DEDICATED_RTT_RESEND").as_deref() == Ok("1"))
}

/// The relay's clock: ms since the relay started (C#: a Stopwatch shared by everything).
#[derive(Clone, Copy)]
pub struct Clock(pub Instant);

impl Clock {
    pub fn ms(&self) -> i64 {
        self.0.elapsed().as_millis() as i64
    }
    pub fn ms_f(&self) -> f64 {
        self.0.elapsed().as_secs_f64() * 1000.0
    }
}

/// A smoothed round trip (RFC 6298's 1/8 gain) and the resend timer it sets.
#[derive(Default)]
struct Rtt {
    smoothed: Option<i32>,
}

impl Rtt {
    fn add(&mut self, sample: i32) {
        // C# integer division truncates toward zero, as Rust's does.
        self.smoothed = Some(match self.smoothed {
            Some(s) => s + (sample - s) / 8,
            None => sample,
        });
    }
    fn timeout(&self, fallback: i64) -> i64 {
        match self.smoothed {
            Some(s) => (s as i64 + 67).max(100),
            None => fallback,
        }
    }
}

struct Sent {
    seq: u32,
    bytes: Vec<u8>,
    at_ms: i64,
    last_transmit_ms: i64,
}

#[derive(Default, Clone, Copy)]
pub struct Stats {
    pub resend_requests: i32,
    pub packets_sent: i32,
    pub retransmits: i32,
    pub resend_requests_sent: i32,
    pub incoming_accepted: i32,
    pub incoming_old: i32,
    pub incoming_ahead: i32,
    pub redundant: i32,
}

pub struct Reliable {
    sock: Arc<UdpSocket>,
    pub dest: SocketAddr,
    clock: Clock,
    unacked: VecDeque<Sent>,
    accepted_any: bool,
    sent_since_sync: i32,
    pub last_sync_sent_ms: i64,
    pub last_echo: u32,
    pub last_echo_received_ms: i64,
    next_out: u32,
    next_in: u32,
    pub last_any_send_ms: i64,
    pub highest_acked: u32,
    pub last_receive_ms: i64,
    pub stats: Stats,
    last_request_sent_ms: i64,
    last_burst_from: u32,
    last_burst_ms: i64,
    redundant_until_ms: i64,
    rtt: Rtt,
    first_sync_sent_ms: i64,
}

impl Reliable {
    pub fn new(sock: Arc<UdpSocket>, dest: SocketAddr, clock: Clock) -> Reliable {
        Reliable {
            sock,
            dest,
            clock,
            unacked: VecDeque::new(),
            accepted_any: false,
            sent_since_sync: 0,
            last_sync_sent_ms: 0,
            last_echo: 0,
            last_echo_received_ms: 0,
            next_out: 256,
            next_in: 256,
            last_any_send_ms: 0,
            highest_acked: 0,
            last_receive_ms: 0,
            stats: Stats::default(),
            last_request_sent_ms: -REQUEST_RESEND_MIN_INTERVAL_MS,
            last_burst_from: 0,
            last_burst_ms: i64::MIN / 2,
            redundant_until_ms: 0,
            rtt: Rtt::default(),
            first_sync_sent_ms: -1,
        }
    }

    pub fn next_outgoing(&self) -> u32 {
        self.next_out
    }

    pub fn unacked_count(&self) -> usize {
        self.unacked.len()
    }

    /// How long the oldest unacknowledged packet has waited (0: none).
    pub fn oldest_unacked_age_ms(&self) -> i64 {
        self.unacked.front().map_or(0, |s| self.clock.ms() - s.at_ms)
    }

    fn ack_value(&self) -> u32 {
        if self.accepted_any { self.next_in - 1 } else { SEQUENCE_MAX }
    }

    pub fn send(&mut self, out: &Out) {
        let bytes = packet::encode(self.next_out, self.ack_value(), out);
        let now = self.clock.ms();
        // A round brings a copy of the packet before it (unless that one is acknowledged by now):
        // a single lost packet then costs a tick instead of a round trip of stalled play.
        let copies = if now < self.redundant_until_ms { lossy_copies() } else { always_redundant(out) as u32 };
        for back in (1..=copies).rev() {
            let seq = self.next_out.wrapping_sub(back);
            let Some(bytes) = self.unacked.iter().rev().take(copies as usize).find(|s| s.seq == seq).map(|s| s.bytes.clone()) else { continue };
            self.transmit(&bytes);
            self.stats.redundant += 1;
        }
        self.transmit(&bytes);
        let now = self.clock.ms();
        self.unacked.push_back(Sent { seq: self.next_out, bytes, at_ms: now, last_transmit_ms: now });
        self.next_out += 1;
        self.sent_since_sync += 1;
    }

    fn timer(&self, fixed: i64) -> i64 {
        if rtt_resend() { self.rtt.timeout(fixed) } else { fixed }
    }

    /// They are missing `missing` (and, go-back-N, dropped what came after it).
    pub fn retransmit_from(&mut self, missing: u32) {
        self.stats.resend_requests += 1;
        let now = self.clock.ms();
        // A request the last burst already covers (or an older, delayed one) waits.
        if now - self.last_burst_ms < self.timer(RETRANSMIT_REQUEST_INTERVAL_MS) && (missing as u64) < self.last_burst_from as u64 + RETRANSMIT_BURST as u64 {
            return;
        }
        // Asked for: really lost. (An overdue packet may only have a slow acknowledgement, far away.)
        self.redundant_until_ms = now + REDUNDANT_FOR_MS;
        self.burst_from(missing, now);
    }

    /// Every tick: a burst from the oldest packet once it has waited too long.
    pub fn retransmit_overdue(&mut self) {
        let Some(first) = self.unacked.front() else { return };
        let now = self.clock.ms();
        if now - first.last_transmit_ms < self.timer(RETRANSMIT_TIMEOUT_MS) {
            return;
        }
        let from = first.seq;
        self.burst_from(from, now);
    }

    fn burst_from(&mut self, from: u32, now: i64) {
        let mut sent = 0;
        for i in 0..self.unacked.len() {
            if sent >= RETRANSMIT_BURST {
                break;
            }
            if self.unacked[i].seq < from {
                continue;
            }
            let bytes = std::mem::take(&mut self.unacked[i].bytes);
            self.transmit(&bytes);
            self.unacked[i].bytes = bytes;
            self.unacked[i].last_transmit_ms = now;
            self.stats.retransmits += 1;
            sent += 1;
        }
        self.last_burst_from = from;
        self.last_burst_ms = now;
    }

    /// Their sync block reflects our last sync's timestamp plus how long they held it.
    pub fn on_sync_received(&mut self, reflected: u32, now: i64) {
        if self.first_sync_sent_ms < 0 || (reflected as i64) < self.first_sync_sent_ms || reflected as i64 > now {
            return;
        }
        self.rtt.add((now - reflected as i64) as i32);
    }

    /// Ask them to resend from `missing`, at most once per 50 ms.
    pub fn request_resend(&mut self, missing: u32) {
        let now = self.clock.ms();
        if now - self.last_request_sent_ms < REQUEST_RESEND_MIN_INTERVAL_MS {
            return;
        }
        self.last_request_sent_ms = now;
        self.stats.resend_requests_sent += 1;
        self.send_signal(RESEND_REQUEST, missing);
    }

    fn transmit(&mut self, bytes: &[u8]) {
        self.last_any_send_ms = self.clock.ms();
        self.stats.packets_sent += 1;
        self.send_raw(bytes);
    }

    // A send the OS refuses loses this datagram as the network would; resends or the stall
    // kick deal with it.
    fn send_raw(&self, bytes: &[u8]) {
        let (sock, dest) = (self.sock.clone(), self.dest);
        let send = move |bytes: &[u8]| {
            if let Err(e) = sock.send_to(bytes, dest) {
                if log::enabled(Level::Debug) {
                    crate::log!(Level::Debug, "Send to {dest} failed: {e}");
                }
            }
        };
        match crate::lagsim::get() {
            Some(lag) => {
                let bytes = bytes.to_vec();
                lag.pass(&dest, false, move || send(&bytes));
            }
            None => send(bytes),
        }
    }

    pub fn acknowledge_up_to(&mut self, ack: u32) {
        if ack >= SEQUENCE_MAX {
            return;
        }
        if ack > self.highest_acked {
            self.highest_acked = ack;
        }
        while self.unacked.front().is_some_and(|s| s.seq <= ack) {
            self.unacked.pop_front();
        }
    }

    /// True for the next expected sequence; else `missing` is the first one missing (0 for old).
    pub fn try_accept(&mut self, seq: u32, missing: &mut u32) -> bool {
        *missing = 0;
        if seq == self.next_in {
            self.next_in += 1;
            self.accepted_any = true;
            self.stats.incoming_accepted += 1;
            return true;
        }
        if seq > self.next_in {
            *missing = self.next_in;
            self.stats.incoming_ahead += 1;
        } else {
            self.stats.incoming_old += 1;
        }
        false
    }

    pub fn send_signal(&self, kind: u32, value: u32) {
        self.send_raw(&packet::signal(kind, value));
    }

    pub fn send_sync_ping(&mut self) {
        let now = self.clock.ms();
        let reflected = self.last_echo.wrapping_add((now - self.last_echo_received_ms) as u32);
        if self.first_sync_sent_ms < 0 {
            self.first_sync_sent_ms = now;
        }
        let since = self.sent_since_sync.min(255) as u8;
        self.sent_since_sync = 0;
        self.send(&Out::Sync(SyncBlock { reflected, local: now as u32, latency: 0, since }));
        self.last_sync_sent_ms = now;
    }

    pub fn reset_stats(&mut self) {
        self.stats = Stats::default();
    }
}
