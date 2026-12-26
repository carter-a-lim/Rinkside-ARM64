//! A game's DirtySDK connection, reduced to what the checks and the load generator need. Like
//! the game (and ZamboniSynth): takes the relay's packets strictly in order, asks for a resend
//! on each packet after a gap, resends up to 24 of its own from a requested sequence.

use crate::wire::{self, Combined, Entry, Header};
use std::net::{IpAddr, SocketAddr, UdpSocket};
use std::time::Instant;

pub struct Got {
    pub at: Instant,
    pub seq: u32,
    pub ack: u32,
    pub entry: Entry,
    /// Players in the roster when it came (for CombinedInputs: others = this - 1).
    pub players: u32,
}

pub struct Game {
    pub sock: UdpSocket,
    server: SocketAddr,
    pub id: u32,
    pub next_seq: u32,
    pub expected: u32,
    accepted_any: bool,
    unacked: Vec<(u32, Vec<u8>)>,
    /// false: take every reliable packet and never ask for resends (raw checks).
    pub strict: bool,
    /// false: our packets say "nothing accepted" (ack SEQ_MAX), so the relay keeps resending.
    pub acks: bool,
    pub accepted: bool,
    pub accepted_value: Option<u32>,
    pub disconnected: bool,
    pub mask: u32,
    pub rv: u8,
    pub rosters: Vec<(u8, u32)>,
    pub started: bool,
    pub got: Vec<Got>,
    pub signals: Vec<(Instant, Header)>,
    pub raw: Vec<(Instant, Vec<u8>)>,
    pub keep_raw: bool,
    pub duplicates: u32,
    pub resends_asked: u32,
}

impl Game {
    pub fn new(from: IpAddr, server: SocketAddr, id: u32) -> Game {
        let sock = UdpSocket::bind((from, 0)).expect("bind a client socket");
        sock.set_nonblocking(true).unwrap();
        Game {
            sock,
            server,
            id,
            next_seq: 256,
            expected: 256,
            accepted_any: false,
            unacked: vec![],
            strict: true,
            acks: true,
            accepted: false,
            accepted_value: None,
            disconnected: false,
            mask: 0,
            rv: 0,
            rosters: vec![],
            started: false,
            got: vec![],
            signals: vec![],
            raw: vec![],
            keep_raw: false,
            duplicates: 0,
            resends_asked: 0,
        }
    }

    pub fn raw_send(&self, bytes: &[u8]) {
        let _ = self.sock.send_to(bytes, self.server);
    }

    pub fn connect(&self) {
        self.raw_send(&wire::signal(wire::CONNECT, self.id));
    }

    pub fn leave(&self) {
        self.raw_send(&wire::signal(wire::DISCONNECT, self.id));
    }

    pub fn ack(&self) -> u32 {
        if self.accepted_any && self.acks {
            self.expected - 1
        } else {
            wire::SEQ_MAX
        }
    }

    pub fn send(&mut self, e: Entry) -> u32 {
        self.bundle(&[e])
    }

    /// Several entries in one packet: entries[0] is the newest.
    pub fn bundle(&mut self, entries: &[Entry]) -> u32 {
        let seq = self.next_seq + entries.len() as u32 - 1;
        let bytes = wire::reliable(seq, self.ack(), entries);
        self.next_seq = seq + 1;
        self.unacked.push((seq, bytes.clone()));
        self.raw_send(&bytes);
        seq
    }

    pub fn ready(&mut self) {
        self.send(Entry::ready());
    }

    pub fn input(&mut self, kind: u8, payload: &[u8]) {
        self.send(Entry::input(kind, payload));
    }

    pub fn lobby(&mut self, payload: &[u8]) {
        self.send(Entry::new(wire::K_LOBBY, payload.to_vec()));
    }

    /// Keeps the relay from stalling us out and acknowledges what it sent.
    pub fn keepalive(&mut self, now_ms: u32) {
        self.send(Entry::sync(now_ms, 0));
    }

    pub fn pump(&mut self) {
        // One a thread: clearing a new one each time was most of what a player cost in the bench.
        thread_local!(static BUF: std::cell::RefCell<Vec<u8>> = std::cell::RefCell::new(vec![0; 70000]));
        BUF.with_borrow_mut(|buf| loop {
            match self.sock.recv_from(buf) {
                Ok((n, _)) => self.handle(&buf[..n]),
                Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => return,
                // Windows reports an earlier send's ICMP unreachable as a reset here.
                Err(_) => continue,
            }
        })
    }

    fn handle(&mut self, d: &[u8]) {
        let now = Instant::now();
        if self.keep_raw {
            self.raw.push((now, d.to_vec()));
        }
        let Some(h) = Header::parse(d) else { return };
        if h.is_signal() {
            self.signals.push((now, h));
            match h.seq {
                wire::ACCEPT => {
                    self.accepted = true;
                    self.accepted_value = Some(h.ack);
                }
                wire::DISCONNECT => self.disconnected = true,
                wire::RESEND => {
                    let mut sent = 0;
                    for (seq, bytes) in &self.unacked {
                        if *seq < h.ack {
                            continue;
                        }
                        let _ = self.sock.send_to(bytes, self.server);
                        sent += 1;
                        if sent == 24 {
                            break;
                        }
                    }
                }
                _ => {}
            }
            return;
        }
        let Some((h, entry)) = wire::single(d) else { return };
        if h.ack < wire::SEQ_MAX {
            self.unacked.retain(|(s, _)| *s > h.ack);
        }
        if self.strict {
            if h.seq < self.expected {
                self.duplicates += 1;
                return;
            }
            if h.seq > self.expected {
                self.resends_asked += 1;
                self.raw_send(&wire::signal(wire::RESEND, self.expected));
                return;
            }
        }
        self.expected = h.seq.max(self.expected) + 1;
        self.accepted_any = true;
        match entry.kind {
            wire::K_ROSTER if entry.body.len() >= 5 => {
                self.rv = entry.body[0];
                self.mask = u32::from_be_bytes(entry.body[1..5].try_into().unwrap());
                self.rosters.push((self.rv, self.mask));
            }
            wire::K_READY if entry.body.first() == Some(&1) => self.started = true,
            _ => {}
        }
        self.got.push(Got { at: now, seq: h.seq, ack: h.ack, entry, players: self.mask.count_ones() });
    }

    pub fn of_kind(&self, kind: u8) -> impl Iterator<Item = &Got> {
        self.got.iter().filter(move |g| g.entry.kind == kind)
    }

    /// Every CombinedInputs received, decoded for the roster at the time.
    pub fn rounds(&self) -> Vec<Combined> {
        self.of_kind(wire::K_COMBINED)
            .filter_map(|g| wire::combined(&g.entry.body, g.players.saturating_sub(1) as usize))
            .collect()
    }

    pub fn lobbies(&self) -> Vec<Vec<u8>> {
        self.of_kind(wire::K_LOBBY).map(|g| g.entry.body.clone()).collect()
    }
}
