//! An observer's game as a hidden DirtySDK peer (Dedicated.ObserverPacket, ObserverReceive,
//! KeepObservers): it is accepted, hears the roster, the players' readiness and the pre-match
//! lobby; what it sends is acknowledged and dropped. Never a player: no slot, vote or kick.

use super::{Dedicated, KEEPALIVE_MS, SYNC_INTERVAL_MS};
use crate::json::Obj;
use crate::log::Level;
use crate::observer::stream::{Game, Observer};
use crate::protocol::packet::{Out, Packet, Sub, CONNECTION_ACCEPT, CONNECTION_REQUEST, DISCONNECT, RESEND_REQUEST};
use crate::protocol::reliable::Reliable;
use std::net::SocketAddr;
use std::sync::atomic::Ordering;
use std::sync::Arc;

const OBSERVER_SILENCE_MS: i64 = 30000;
/// Its own packets. The answers to ours come on top: it gets a full lobby, over 1000 packets, at once.
const OBSERVER_PACKETS_PER_SECOND: i32 = 300;
/// What one packet of ours may cost it: an ack and, after a loss, a resend request.
const ANSWERS_PER_PACKET: i32 = 2;

impl Dedicated {
    /// A packet from an observer's game, or a connection request from an observer's address:
    /// false when it is neither.
    pub(super) fn observer_packet(&mut self, sender: SocketAddr, packet: &Packet, received: f64) -> bool {
        let Some(stream) = self.stream.clone() else { return false };
        let now = self.clock.ms();
        let live = stream.live();
        let mut observer = live.iter().find(|o| o.game.lock().unwrap().endpoint == Some(sender)).cloned();
        if observer.is_none() {
            let address = sender.ip().to_canonical();
            // On loopback the exact address decides and an address that carried an observer never
            // becomes a player; elsewhere a reservation there takes the next new endpoint
            // (HYPOTHESIS: no identifier in the request tells them apart).
            let player_first = !address.is_loopback() && self.h.joins.has(address);
            let mut observer_address = false;
            for o in live.iter() {
                if o.address != address {
                    continue;
                }
                observer_address = true;
                if o.game.lock().unwrap().connection.is_none() {
                    observer = Some(o.clone());
                    break;
                }
            }
            let Some(o) = observer.filter(|_| !player_first) else {
                return !player_first && (observer_address || self.observer_addresses.contains(&address));
            };
            if !(packet.header.is_signal() && packet.header.seq == CONNECTION_REQUEST) {
                return true;
            }
            self.observer_addresses.insert(address);
            let (version, mask) = (self.roster.version, self.roster.mask);
            {
                let mut g = o.game.lock().unwrap();
                g.endpoint = Some(sender);
                // Accept and the roster first; the fan-out replays the lobby once its game is ready.
                let mut c = Reliable::new(self.sock.clone(), sender, self.clock);
                c.last_receive_ms = now;
                c.send_signal(CONNECTION_ACCEPT, packet.header.ack);
                c.send(&Out::Roster { version, mask });
                g.connection = Some(c);
            }
            crate::log!(Level::Info, "Observer {o} connected (roster v{version})");
            self.log_line(Obj::new().str("k", "observer").str("ev", "connect").str("name", &o.name));
            return true;
        }
        let o = observer.unwrap();
        self.observer_receive(&o, packet, received, now);
        true
    }

    fn observer_receive(&mut self, o: &Arc<Observer>, packet: &Packet, received: f64, now: i64) {
        let stream = self.stream.clone().unwrap();
        let mut drop_why: Option<String> = None;
        let mut ready = false;
        let mut lobby_ready = false;
        {
            let mut g = o.game.lock().unwrap();
            let g = &mut *g;
            let Some(c) = g.connection.as_mut() else { return };
            c.last_receive_ms = now;
            // Security fix 11 (rate-limited).
            if now / 1000 != g.packet_second {
                (g.packet_second, g.packets_this_second) = (now / 1000, 0);
            }
            g.packets_this_second += 1;
            let over = g.packets_this_second > OBSERVER_PACKETS_PER_SECOND;
            g.answers += i32::from(over);
            if over && g.answers > c.stats.packets_sent.saturating_mul(ANSWERS_PER_PACKET) {
                drop_why = Some(format!("its game sent over {OBSERVER_PACKETS_PER_SECOND} packets in a second"));
            } else if packet.header.is_signal() {
                match packet.header.seq {
                    CONNECTION_REQUEST => c.send_signal(CONNECTION_ACCEPT, packet.header.ack),
                    DISCONNECT => drop_why = Some("its game disconnected".into()),
                    RESEND_REQUEST => c.retransmit_from(packet.header.ack),
                    _ => {}
                }
            } else if packet.header.is_reliable() {
                c.acknowledge_up_to(packet.header.ack);
                let mut missing = 0;
                for (j, sp) in packet.subs.iter().enumerate().rev() {
                    let c = g.connection.as_mut().unwrap();
                    if !c.try_accept(packet.header.seq.wrapping_sub(j as u32), &mut missing) {
                        continue;
                    }
                    if let Some(s) = sp.sync {
                        c.last_echo = s.local;
                        c.last_echo_received_ms = now;
                        if j == 0 {
                            c.on_sync_received(s.reflected, received as i64);
                        }
                    }
                    match &sp.sub {
                        Sub::Ready(true) => {
                            g.ready = true;
                            ready = true;
                        }
                        Sub::Lobby(_) | Sub::Input(_) => {
                            g.ignored += 1;
                            // Its game's first lobby message says its lobby streams are up.
                            if matches!(sp.sub, Sub::Lobby(_)) && !o.lobby_ready.load(Ordering::SeqCst) {
                                o.lobby_ready.store(true, Ordering::SeqCst);
                                lobby_ready = true;
                            }
                        }
                        _ => {}
                    }
                }
                let c = g.connection.as_mut().unwrap();
                if missing > 0 {
                    c.request_resend(missing);
                }
                if now - c.last_sync_sent_ms > SYNC_INTERVAL_MS {
                    c.send_sync_ping();
                }
            }
        }
        if let Some(why) = drop_why {
            stream.drop_observer(o, &why);
            return;
        }
        if lobby_ready {
            crate::log!(Level::Info, "Observer {o}'s game is ready for the lobby");
            stream.wake();
        }
        if ready {
            self.send_observer_ready(o);
        }
    }

    /// An observer's game starts its match once the players' has and it is ready itself.
    pub(super) fn send_observer_ready(&self, o: &Arc<Observer>) {
        {
            let mut g = o.game.lock().unwrap();
            let g: &mut Game = &mut g;
            if self.match_started_ms < 0 || !g.ready || g.ready_sent || g.connection.is_none() {
                return;
            }
            g.ready_sent = true;
            g.ready_sent_ms = self.clock.ms();
            g.connection.as_mut().unwrap().send(&Out::Ready);
        }
        crate::log!(Level::Info, "Observer {o} starts the match");
        if let Some(f) = self.stream.as_ref().and_then(|s| s.on_loaded.get()) {
            f(&o.name);
        }
    }

    /// Every tick: keepalives and resends for observers' games, a drop for one silent too long,
    /// and a Disconnect to the games of observers whose streams ended.
    pub(super) fn keep_observers(&mut self) {
        let Some(stream) = self.stream.clone() else { return };
        let now = self.clock.ms();
        for o in stream.live().iter() {
            let silent = {
                let mut g = o.game.lock().unwrap();
                let Some(c) = g.connection.as_mut() else { continue };
                c.retransmit_overdue();
                if now - c.last_any_send_ms > KEEPALIVE_MS {
                    c.send_sync_ping();
                }
                now - c.last_receive_ms
            };
            if silent >= OBSERVER_SILENCE_MS {
                stream.drop_observer(o, &format!("its game was silent for {silent} ms"));
            }
        }
        while let Some(gone) = stream.take_gone() {
            if let Some(c) = &gone.game.lock().unwrap().connection {
                c.send_signal(DISCONNECT, 0);
            }
        }
    }
}
