//! Dedicated.ProcessIncomingPackets: what arrived since the last tick, in arrival order.

use super::{Dedicated, MAX_INPUT_BYTES, MAX_PENDING_INPUTS, SYNC_INTERVAL_MS};
use crate::json::Obj;
use crate::log::Level;
use crate::protocol::packet::{Packet, Sub, CONNECTION_ACCEPT, CONNECTION_REQUEST, DISCONNECT, RESEND_REQUEST};
use crate::sync_vote;
use std::net::SocketAddr;

impl Dedicated {
    pub(super) fn process_incoming(&mut self) {
        #[cfg(target_os = "linux")]
        if let Some(d) = self.drain.as_mut() {
            let now = self.clock.ms_f();
            let mut batch = self.incoming.lock().unwrap();
            d.read(&self.sock, super::MAX_DATAGRAMS_PER_TICK, |from, bytes, age_ms| match crate::protocol::packet::decode(bytes) {
                Ok(p) => batch.push((from, p, now - age_ms)),
                Err(e) => {
                    self.undecodable.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
                    crate::log!(Level::Debug, "Undecodable datagram from {from} ({} bytes): {e}", bytes.len());
                }
            });
        }
        let batch = std::mem::take(&mut *self.incoming.lock().unwrap());
        for (sender, packet, received) in batch {
            self.process_one(sender, packet, received);
        }
    }

    fn process_one(&mut self, sender: SocketAddr, packet: Packet, received: f64) {
        let pi = self.player_at(sender);
        if pi.is_none() && self.stream.is_some() && self.observer_packet(sender, &packet, received) {
            return;
        }
        let now = self.clock.ms();
        match pi {
            Some(i) => {
                let slot = {
                    let p = self.players[i].as_mut().unwrap();
                    p.conn.last_receive_ms = now;
                    p.slot
                };
                if let Some(t) = self.telemetry.as_mut() {
                    t.player(slot).arrival(received);
                }
            }
            None => self.note_stranger(sender, &packet),
        }
        let h = packet.header;
        if h.is_signal() {
            match h.seq {
                CONNECTION_REQUEST => {
                    if self.standalone && self.connected() >= self.max {
                        return;
                    }
                    if let Some(i) = pi {
                        self.players[i].as_ref().unwrap().conn.send_signal(CONNECTION_ACCEPT, h.ack);
                        return;
                    }
                    if self.standalone {
                        let slot = self.players.iter().position(|p| p.is_none()).unwrap() as u8;
                        self.create_player(h.ack, sender, slot);
                    } else if let Some(slot) = self.h.joins.take(sender.ip()) {
                        // C# indexed its array with it and the exception dropped the packet.
                        if slot as usize >= self.max {
                            crate::log!(Level::Warn, "Error while processing packet: slot {slot} of {} players", self.max);
                            return;
                        }
                        self.create_player(h.ack, sender, slot);
                    } else {
                        crate::log!(Level::Debug, "Player [{sender}] tried to join, but he is not in JoiningPlayers");
                    }
                }
                DISCONNECT => {
                    if let Some(i) = pi {
                        let name = self.players[i].as_ref().unwrap().to_string();
                        self.remove_player(i, Some("disconnected"));
                        crate::log!(Level::Info, "Player {name} has left the server");
                    }
                }
                RESEND_REQUEST => {
                    if let Some(i) = pi {
                        self.players[i].as_mut().unwrap().conn.retransmit_from(h.ack);
                    }
                }
                _ => {}
            }
            return;
        }
        let Some(i) = pi.filter(|_| h.is_reliable()) else { return };
        self.players[i].as_mut().unwrap().conn.acknowledge_up_to(h.ack);
        let mut missing = 0;
        let n = packet.subs.len();
        for (j, sp) in packet.subs.into_iter().enumerate().rev() {
            let seq = h.seq.wrapping_sub(j as u32);
            let p = self.players[i].as_mut().unwrap();
            let fresh = p.conn.try_accept(seq, &mut missing);
            if !fresh {
                continue;
            }
            let slot = p.slot;
            if let Some(s) = sp.sync {
                p.conn.last_echo = s.local;
                p.conn.last_echo_received_ms = now;
                // Older bundled entries carry stale timestamps: only the newest gives an RTT sample.
                if j == 0 {
                    p.conn.on_sync_received(s.reflected, received as i64);
                    if s.reflected != 0 {
                        if let Some(t) = self.telemetry.as_mut() {
                            t.player(slot).rtt((received as i64 as u32).wrapping_sub(s.reflected) as f64);
                        }
                    }
                }
            }
            match sp.sub {
                Sub::Sync => {}
                Sub::Lobby(payload) => {
                    let n_msg = self.lobby_messages;
                    self.lobby_messages += 1;
                    self.log_line(Obj::new().str("k", "lobby").int("slot", slot).int("seq", seq).int("n", n_msg).b64("p", &payload));
                    let len = payload.len();
                    let head: String = payload.iter().take(16).map(|b| format!("{b:02X}")).collect();
                    let ready = self.grouper.add(slot, payload, now);
                    // Experiment D3: fragment order and framing. The header layout is unknown, so its first bytes.
                    if crate::log::enabled(Level::Debug) {
                        let state = if ready.is_empty() { format!("held ({})", self.grouper.held_count()) } else { "forwarded".into() };
                        crate::log!(Level::Debug, "LOBBYFRAG slot {slot} seq {seq} entry {j}/{n} len {len} head {head} {state}");
                    }
                    self.forward_lobby(ready);
                }
                Sub::Ready(ready) => {
                    if ready {
                        let p = self.players[i].as_mut().unwrap();
                        let first = !p.ready;
                        p.ready = true;
                        let since = now - p.joined_ms;
                        if first {
                            self.event("ready", Some(slot), None, Some(Obj::new().int("ms_since_join", since).done()));
                        }
                        self.log_line(Obj::new().str("k", "ready").int("slot", slot));
                        if self.first_ready_ms < 0 {
                            self.first_ready_ms = now;
                        }
                        self.start_if_all_ready();
                    }
                }
                Sub::Input(input) => {
                    // An input every other game would get mis-framed or oversized, or a queue no
                    // stall explains: only a modified or broken client sends these, and it is kicked
                    // before the input is queued (a kick is a roster change every copy gets the same way).
                    let p = self.players[i].as_ref().unwrap();
                    let k = input.kind;
                    if k > 15 || !(1..=4).contains(&(k & !8)) || input.payload.len() > MAX_INPUT_BYTES || p.pending_count() >= MAX_PENDING_INPUTS {
                        let why = format!("bad input: kind {k}, {} bytes, {} queued", input.payload.len(), p.pending_count());
                        self.kick(i, &why);
                        return;
                    }
                    // Test rigs (LagSim on): every input (Guaranteed ones end with the sender's sync-check record).
                    if crate::lagsim::get().is_some() && crate::log::enabled(Level::Debug) {
                        let name = match k {
                            1 => "Empty".to_string(),
                            2 => "Guaranteed".to_string(),
                            3 => "Supersedable".to_string(),
                            4 => "Disconnected".to_string(),
                            _ => k.to_string(),
                        };
                        let hex: String = input.payload.iter().map(|b| format!("{b:02X}")).collect();
                        crate::log!(Level::Debug, "INPUTDUMP slot {slot} t {} q {} {name} {hex}", self.ticks_run, p.pending_count());
                    }
                    if self.match_started_ms >= 0 {
                        self.sync_vote.add(slot, &input, now);
                        if !self.play_started && sync_vote::has_record(&input) {
                            self.play_started = true;
                            let since = now - self.match_started_ms;
                            crate::log!(Level::Info, "Play started ({since} ms after the games loaded)");
                            if let Some(e) = &self.events {
                                (e.play_started)();
                            }
                            self.event("start", None, Some("play"), Some(Obj::new().int("ms_since_loaded", since).done()));
                            self.log_line(Obj::new().str("k", "play"));
                        }
                    }
                    let p = self.players[i].as_mut().unwrap();
                    p.enqueue(input);
                    let pending = p.pending_count();
                    // Against this tick's deadline: negative = arrived before it.
                    let offset = received - self.next_deadline_ms;
                    if let Some(t) = self.telemetry.as_mut() {
                        t.player(slot).input(offset, pending);
                    }
                }
            }
            if self.players[i].is_none() {
                return;
            }
        }
        let Some(p) = self.players[i].as_mut() else { return };
        if missing > 0 {
            p.conn.request_resend(missing);
        }
        if now - p.conn.last_sync_sent_ms > SYNC_INTERVAL_MS {
            p.conn.send_sync_ping();
        }
    }

    /// A packet from an endpoint not in the game whose address a player plays from: most likely
    /// that player's NAT moved it to a new port. Logged once per endpoint, for the first 64.
    fn note_stranger(&mut self, sender: SocketAddr, packet: &Packet) {
        if self.strangers.len() >= 64 || !self.strangers.insert(sender) {
            return;
        }
        let same: Vec<(u8, String)> = self.players.iter().flatten().filter(|p| p.endpoint.ip() == sender.ip()).map(|p| (p.slot, p.to_string())).collect();
        if same.is_empty() {
            return;
        }
        let connecting = packet.header.is_signal() && packet.header.seq == CONNECTION_REQUEST;
        crate::log!(Level::Info, "ENDPOINT {sender} ({}) shares an address with {}", if connecting { "connection request" } else { "traffic" }, same.iter().map(|s| s.1.clone()).collect::<Vec<_>>().join(", "));
        if !connecting && same.len() == 1 {
            if let Some(t) = self.telemetry.as_mut() {
                t.player(same[0].0).endpoint_change();
            }
        }
    }
}
