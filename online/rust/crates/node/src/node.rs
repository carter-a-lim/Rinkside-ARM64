//! Node state and Blaze command handling: the port FIFO, instances, alert hysteresis.
//! One Mutex holds it all; it is never held across a wait.

use crate::config::Config;
use crate::log::emit;
use crate::zprotocol::{self, Command, Reserve, Response, Status};
use crate::{h2h, relay, ship};
use serde_json::{json, Value};
use std::collections::{HashMap, VecDeque};
use std::io::Write;
use std::net::{IpAddr, SocketAddr, TcpStream};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicUsize, Ordering};
use std::sync::mpsc;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::thread;
use std::time::{Duration, Instant};

const JOIN_TIMEOUT: Duration = Duration::from_secs(2);
const BLAZE_TIMEOUT: Duration = Duration::from_secs(5);
const TRIES: u32 = 3;

/// A panic elsewhere must not wedge the node, so poisoned locks are still taken.
pub fn lock<T>(m: &Mutex<T>) -> MutexGuard<'_, T> {
    m.lock().unwrap_or_else(PoisonError::into_inner)
}

/// Free ports in FIFO order (a freed port goes to the back), and the port_alert hysteresis.
pub struct Ports {
    free: VecDeque<u16>,
    pub total: usize,
    alert_at: usize,
    clear_below: usize,
    alerted: bool,
}

impl Ports {
    pub fn new(start: u16, end: u16, alert_pct: u32, clear_pct: u32) -> Ports {
        let total = (end - start) as usize;
        Ports {
            free: (start..end).collect(),
            total,
            alert_at: (total * alert_pct as usize).div_ceil(100),
            clear_below: total * clear_pct as usize / 100,
            alerted: false,
        }
    }

    pub fn in_use(&self) -> usize {
        self.total - self.free.len()
    }

    pub fn take(&mut self) -> Option<u16> {
        self.take_for(None)
    }

    /// A port for this game: its port_alert names the game (Blaze posts it as telemetry).
    pub fn take_for(&mut self, game_id: Option<u64>) -> Option<u16> {
        let port = self.free.pop_front();
        self.check(game_id);
        port
    }

    pub fn give(&mut self, port: u16) {
        self.free.push_back(port);
        self.check(None);
    }

    fn check(&mut self, game_id: Option<u64>) {
        let in_use = self.in_use();
        let (level, event) = if !self.alerted && in_use >= self.alert_at {
            ("warn", "port_alert")
        } else if self.alerted && in_use < self.clear_below {
            ("info", "port_alert_cleared")
        } else {
            return;
        };
        self.alerted = !self.alerted;
        let mut fields = json!({"in_use": in_use, "total": self.total, "pct": in_use * 100 / self.total});
        if let Some(g) = game_id {
            fields["game_id"] = json!(g);
        }
        emit(level, event, fields);
    }
}

#[derive(Debug, Clone, Copy, PartialEq)]
pub enum Phase {
    Starting,
    Running,
    Exited,
}

#[derive(Debug, Clone, Copy)]
pub struct Exit {
    pub code: Option<i32>,
    pub signal: Option<i32>,
}

/// What a starting relay tells the Reserve handler waiting on it.
pub enum Start {
    Ready,
    Exited(Exit),
}

pub enum Run {
    Relay(relay::Relay),
    H2h(h2h::H2h),
}

pub struct Instance {
    pub game_id: u64,
    pub uuid: String,
    pub protocol: String,
    pub topology: i64,
    pub max_players: i32,
    blaze: SocketAddr,
    pub phase: Phase,
    /// Destroyed, reset or abandoned: unknown to Blaze. Its port frees when it exits.
    pub destroyed: bool,
    /// Crashed. Never listed to Blaze, so a reconnect fails its game even if the crash went unreported.
    abnormal: bool,
    /// Play began: resent to Blaze after each welcome, as the first report may have been lost.
    play_started: bool,
    pub run: Run,
}

impl Instance {
    pub fn tags(&self, port: u16, extra: Value) -> Value {
        let mut v = json!({"game_id": self.game_id, "uuid": self.uuid, "port": port});
        if let (Value::Object(a), Value::Object(b)) = (&mut v, extra) {
            a.extend(b);
        }
        v
    }

    fn stopper(&self) -> Box<dyn FnOnce() + Send> {
        match &self.run {
            Run::Relay(r) => {
                let ctl = r.ctl.clone();
                Box::new(move || relay::stop(ctl))
            }
            Run::H2h(h) => {
                let stop = h.stop.clone();
                Box::new(move || stop.store(true, Ordering::Relaxed))
            }
        }
    }
}

pub struct State {
    pub ports: Ports,
    /// Keyed by port: a port belongs to exactly one instance until that instance is removed.
    pub instances: HashMap<u16, Instance>,
}

impl State {
    fn live(&mut self, uuid: &str) -> Option<(u16, &mut Instance)> {
        self.instances.iter_mut().find(|(_, i)| !i.destroyed && i.uuid == uuid).map(|(p, i)| (*p, i))
    }

    fn remove(&mut self, port: u16) {
        if self.instances.remove(&port).is_some() {
            self.ports.give(port);
        }
    }
}

pub struct Node {
    pub cfg: Config,
    pub state: Mutex<State>,
    next_join: AtomicU32,
    /// Frames to Blaze while the link (contract C) is up.
    pub link: Mutex<Option<mpsc::Sender<Value>>>,
    /// player_leaving frames raised while the link was down, sent after the next welcome.
    unsent: Mutex<Vec<Value>>,
    /// The node key (link configured): the link's handshake and tick-log posts.
    pub key: Option<Vec<u8>>,
    /// Tick logs still being shipped.
    pub shippers: AtomicUsize,
    /// No new instances; the node exits once idle (drain deploys, plan 7.6 rule 3).
    draining: AtomicBool,
    /// Relay processes with many matches (`relay.hosts`).
    pub hosts: Mutex<Vec<Arc<relay::Host>>>,
}

impl Node {
    pub fn new(cfg: Config, key: Option<Vec<u8>>) -> Arc<Node> {
        let ports =
            Ports::new(cfg.port_range_start, cfg.port_range_end, cfg.alert.port_use_pct, cfg.alert.clear_pct);
        Arc::new(Node {
            cfg,
            state: Mutex::new(State { ports, instances: HashMap::new() }),
            next_join: AtomicU32::new(1),
            link: Mutex::new(None),
            unsent: Mutex::new(Vec::new()),
            key,
            shippers: AtomicUsize::new(0),
            draining: AtomicBool::new(false),
            hosts: Mutex::default(),
        })
    }

    /// Starts a drain: reserves get no_capacity, running instances go on. `by`: what asked.
    pub fn drain(&self, by: &str) {
        if !self.draining.swap(true, Ordering::SeqCst) {
            let instances = lock(&self.state).instances.len();
            emit("info", "drain_started", json!({"by": by, "instances": instances}));
            // Blaze stops placing here at once rather than at the next beat.
            self.tell(self.heartbeat());
        }
    }

    /// Draining, with no instance left (each removed by Destroy) and every tick log shipped.
    pub fn drained(&self) -> bool {
        let st = lock(&self.state);
        // A reserve holds its port from before the instance exists, so in_use covers that gap.
        self.draining.load(Ordering::SeqCst)
            && st.instances.is_empty()
            && st.ports.in_use() == 0
            && self.shippers.load(Ordering::SeqCst) == 0
    }

    /// The relay for this game has not exited yet.
    pub fn running(&self, uuid: &str) -> bool {
        lock(&self.state).instances.values().any(|i| i.uuid == uuid && i.phase != Phase::Exited)
    }

    /// Sends a frame to Blaze over the link; false when it is down (the frame is dropped).
    pub fn tell(&self, frame: Value) -> bool {
        lock(&self.link).as_ref().is_some_and(|tx| tx.send(frame).is_ok())
    }

    /// After a welcome: events Blaze may have missed while the link was down, for the games it kept.
    /// play_started is resent whether or not it got through: Blaze keeps the first one it hears.
    pub fn resend(&self, keep: &[String]) {
        let started: Vec<String> = lock(&self.state)
            .instances
            .values()
            .filter(|i| i.play_started && !i.destroyed && keep.contains(&i.uuid))
            .map(|i| i.uuid.clone())
            .collect();
        for uuid in started {
            self.tell(json!({"t": "play_started", "uuid": uuid}));
        }
        let mut unsent = lock(&self.unsent);
        for frame in unsent.drain(..) {
            if frame["uuid"].as_str().is_some_and(|u| keep.iter().any(|k| k == u)) {
                self.tell(frame);
            }
        }
    }

    pub fn live_uuids(&self) -> Vec<String> {
        lock(&self.state).instances.values().filter(|i| !i.destroyed && !i.abnormal).map(|i| i.uuid.clone()).collect()
    }

    pub fn heartbeat(&self) -> Value {
        let st = lock(&self.state);
        let instances: Vec<&str> = st.instances.values().filter(|i| !i.destroyed && !i.abnormal).map(|i| i.uuid.as_str()).collect();
        json!({"t": "heartbeat", "in_use": st.ports.in_use(), "total": st.ports.total, "draining": self.draining.load(Ordering::SeqCst), "instances": instances})
    }

    /// None means no response: the connection just closes (parity with the C# provider).
    pub fn handle(self: &Arc<Self>, cmd: Command, peer: IpAddr) -> Option<Response> {
        Some(match cmd {
            Command::Reserve(r) => self.reserve(r, peer),
            Command::Destroy { guid } => Response::Generic(self.destroy(&guid)),
            Command::ResetAll { protocols } => {
                self.reset(&protocols);
                Response::Generic(Status::Ok)
            }
            Command::PlayerJoining { ip, slot, guid } => Response::Generic(self.join(&guid, slot, &ip)),
            Command::PlayerLeaving { .. } => return None,
        })
    }

    pub fn status(&self) {
        let st = lock(&self.state);
        let instances = st.instances.values().filter(|i| !i.destroyed).count();
        emit(
            "info",
            "status",
            json!({"instances": instances, "ports_in_use": st.ports.in_use(), "ports_total": st.ports.total}),
        );
    }

    fn reserve(self: &Arc<Self>, r: Reserve, peer: IpAddr) -> Response {
        let error = Response::Generic(Status::Error);
        if !(0..=2).contains(&r.topology) || !(1..=12).contains(&r.max_players) {
            emit("warn", "control_rejected", json!({"peer": peer.to_string(), "reason": "bad reserve request"}));
            return error;
        }
        for attempt in 1..=TRIES {
            let port = {
                let mut st = lock(&self.state);
                if st.live(&r.guid).is_some() {
                    return error;
                }
                // The port taken below keeps drained() false until the instance is removed or fails.
                if self.draining.load(Ordering::SeqCst) {
                    emit("info", "no_capacity", json!({"game_id": r.game_id, "uuid": r.guid, "total": st.ports.total, "draining": true}));
                    return Response::Generic(Status::NoCapacity);
                }
                let Some(port) = st.ports.take_for(Some(r.game_id)) else {
                    emit("warn", "no_capacity", json!({"game_id": r.game_id, "uuid": r.guid, "total": st.ports.total}));
                    return Response::Generic(Status::NoCapacity);
                };
                port
            };
            let inst = Instance {
                game_id: r.game_id,
                uuid: r.guid.clone(),
                protocol: r.game_protocol_version.clone(),
                topology: r.topology,
                max_players: r.max_players,
                blaze: SocketAddr::new(peer, r.match_maker_z_protocol_port),
                phase: Phase::Starting,
                destroyed: false,
                abnormal: false,
                play_started: false,
                run: placeholder(),
            };
            let started = if r.topology == 2 {
                self.start_relay(port, attempt, inst)
            } else {
                self.start_h2h(port, attempt, inst)
            };
            match started {
                Ok(()) => return Response::Reserve { host: self.cfg.public_host.clone(), port, status: Status::Ok },
                Err(true) => continue,
                Err(false) => return error,
            }
        }
        error
    }

    /// Err(true) means the port could not be bound: try the next one.
    fn start_relay(self: &Arc<Self>, port: u16, attempt: u32, mut inst: Instance) -> Result<(), bool> {
        let t0 = Instant::now();
        let (tx, rx) = mpsc::channel();
        let tick_dir = self.cfg.ticklog.as_ref().map(|t| t.dir.join(&inst.uuid));
        // Counted before the instance exists, so no moment shows neither it nor its shipper.
        let shipping = tick_dir.is_some();
        if shipping {
            self.shippers.fetch_add(1, Ordering::SeqCst);
        }
        let (ctl, pipes, pid) = match relay::start(self, port, inst.max_players, inst.game_id, tick_dir.as_deref()) {
            Ok(x) => x,
            Err(e) => {
                lock(&self.state).ports.give(port);
                self.unship(shipping);
                emit("error", "relay_start_failed", inst.tags(port, json!({"code": null, "attempt": attempt, "error": e.to_string()})));
                return Err(false);
            }
        };
        inst.run = Run::Relay(relay::Relay { ctl: ctl.clone(), joins: HashMap::new(), ready: Some(tx) });
        let uuid = inst.uuid.clone();
        let started = inst.tags(
            port,
            json!({"topology": inst.topology, "protocol": inst.protocol, "max_players": inst.max_players, "pid": pid}),
        );
        emit("info", "instance_started", started.clone());
        lock(&self.state).instances.insert(port, inst);
        relay::watch(self.clone(), port, started.clone(), pipes, ctl.clone());

        let ready_timeout = Duration::from_millis(self.cfg.relay.ready_timeout_ms);
        let got = rx.recv_timeout(ready_timeout).ok().or_else(|| {
            // Decide under the lock: the watcher only reports while `ready` is still set.
            let mut st = lock(&self.state);
            rx.try_recv().ok().or_else(|| {
                let i = st.instances.get_mut(&port).filter(|i| i.uuid == uuid && i.phase == Phase::Starting);
                if let Some(Instance { destroyed, run: Run::Relay(r), .. }) = i {
                    *destroyed = true;
                    r.ready = None;
                }
                None
            })
        });
        let mut ev = started;
        match got {
            Some(Start::Ready) => {
                ev["ready_ms"] = json!(t0.elapsed().as_millis());
                emit("info", "instance_ready", ev);
                if let Some(dir) = tick_dir {
                    ship::start(self.clone(), uuid, dir);
                }
                Ok(())
            }
            Some(Start::Exited(exit)) => {
                lock(&self.state).remove(port);
                self.unship(shipping);
                let retry = exit.code == Some(3);
                if let (Some(dir), false) = (&tick_dir, retry && attempt < TRIES) {
                    let _ = std::fs::remove_dir_all(dir);
                }
                ev["code"] = json!(exit.code);
                ev["signal"] = json!(exit.signal);
                ev["attempt"] = json!(attempt);
                emit("error", "relay_start_failed", ev);
                Err(retry)
            }
            None => {
                relay::kill(&ctl);
                self.unship(shipping);
                if let Some(dir) = &tick_dir {
                    let _ = std::fs::remove_dir_all(dir);
                }
                ev["code"] = Value::Null;
                ev["attempt"] = json!(attempt);
                ev["error"] = json!(format!("no ready within {} ms", ready_timeout.as_millis()));
                emit("error", "relay_start_failed", ev);
                Err(false)
            }
        }
    }

    /// Gives back the shipper count taken in start_relay when no shipper will run.
    fn unship(&self, shipping: bool) {
        if shipping {
            self.shippers.fetch_sub(1, Ordering::SeqCst);
        }
    }

    fn start_h2h(self: &Arc<Self>, port: u16, attempt: u32, mut inst: Instance) -> Result<(), bool> {
        let bind = self.cfg.relay.env.get("NHL_DEDICATED_BIND").and_then(|b| b.parse().ok());
        match h2h::start(self.clone(), bind.unwrap_or(IpAddr::from([0, 0, 0, 0])), port) {
            Ok(h) => {
                inst.run = Run::H2h(h);
                inst.phase = Phase::Running;
                let tags = inst.tags(port, json!({"topology": inst.topology, "protocol": inst.protocol, "max_players": inst.max_players, "pid": null}));
                emit("info", "instance_started", tags.clone());
                let mut ready = tags;
                ready["ready_ms"] = json!(0);
                emit("info", "instance_ready", ready);
                lock(&self.state).instances.insert(port, inst);
                Ok(())
            }
            Err(e) => {
                lock(&self.state).ports.give(port);
                emit("error", "relay_start_failed", inst.tags(port, json!({"code": null, "attempt": attempt, "error": e.to_string()})));
                Err(true)
            }
        }
    }

    fn destroy(&self, guid: &str) -> Status {
        let mut st = lock(&self.state);
        let Some((port, i)) = st.live(guid) else {
            return Status::Error;
        };
        i.destroyed = true;
        if i.phase == Phase::Exited {
            st.remove(port);
            return Status::Ok;
        }
        let stop = i.stopper();
        drop(st);
        stop();
        Status::Ok
    }

    fn reset(&self, protocols: &[String]) {
        let stopped = self.stop_where(|i| protocols.contains(&i.protocol));
        emit("info", "reset", json!({"protocols": protocols, "stopped": stopped}));
    }

    /// The link's welcome: every instance Blaze no longer knows is stopped.
    pub fn keep_only(&self, keep: &[String]) {
        let stopped = self.stop_where(|i| !keep.contains(&i.uuid));
        emit("info", "link_keep", json!({"kept": keep.len(), "stopped": stopped}));
    }

    fn stop_where(&self, pick: impl Fn(&Instance) -> bool) -> usize {
        let mut st = lock(&self.state);
        let (mut stops, mut exited) = (Vec::new(), Vec::new());
        for (port, i) in st.instances.iter_mut() {
            if !i.destroyed && pick(i) {
                i.destroyed = true;
                if i.phase == Phase::Exited {
                    exited.push(*port);
                } else {
                    stops.push(i.stopper());
                }
            }
        }
        let stopped = stops.len() + exited.len();
        for port in exited {
            st.remove(port);
        }
        drop(st);
        for stop in stops {
            stop();
        }
        stopped
    }

    fn join(&self, guid: &str, slot: u8, ip: &str) -> Status {
        let mut st = lock(&self.state);
        let Some((port, i)) = st.live(guid).filter(|(_, i)| i.phase == Phase::Running) else {
            emit("info", "player_join", json!({"uuid": guid, "slot": slot, "ok": false}));
            return Status::Error;
        };
        let tags = i.tags(port, json!({"slot": slot}));
        let pending = match &mut i.run {
            Run::H2h(h) => Err(h.announce(slot, ip)),
            Run::Relay(r) => {
                let id = self.next_join.fetch_add(1, Ordering::Relaxed);
                let (tx, rx) = mpsc::channel();
                r.joins.insert(id, tx);
                Ok((id, rx, r.ctl.clone()))
            }
        };
        drop(st);
        let ok = match pending {
            Err(ok) => ok,
            Ok((id, rx, ctl)) => {
                let sent = relay::send(&ctl, &json!({"cmd": "join", "id": id, "slot": slot, "ip": ip}));
                let ok = sent && rx.recv_timeout(JOIN_TIMEOUT).unwrap_or(false);
                // Join ids are never reused, so this cannot hit another instance's entry.
                if let Some(Instance { run: Run::Relay(r), .. }) = lock(&self.state).instances.get_mut(&port) {
                    r.joins.remove(&id);
                }
                ok
            }
        };
        let mut ev = tags;
        ev["ok"] = json!(ok);
        emit("info", "player_join", ev);
        if ok {
            Status::Ok
        } else {
            Status::Error
        }
    }

    // Events from instance watcher threads, by port.

    pub fn on_ready(&self, port: u16) {
        let mut st = lock(&self.state);
        if let Some(i) = st.instances.get_mut(&port).filter(|i| i.phase == Phase::Starting && !i.destroyed) {
            if let Run::Relay(r) = &mut i.run {
                if let Some(tx) = r.ready.take() {
                    i.phase = Phase::Running;
                    let _ = tx.send(Start::Ready);
                }
            }
        }
    }

    pub fn on_join_result(&self, port: u16, id: u32, ok: bool) {
        if let Some(Instance { run: Run::Relay(r), .. }) = lock(&self.state).instances.get_mut(&port) {
            if let Some(tx) = r.joins.remove(&id) {
                let _ = tx.send(ok);
            }
        }
    }

    pub fn on_play_started(&self, port: u16) {
        let Some(uuid) = lock(&self.state).instances.get_mut(&port).map(|i| {
            emit("info", "play_started", i.tags(port, json!({})));
            i.play_started = true;
            i.uuid.clone()
        }) else {
            return;
        };
        self.tell(json!({"t": "play_started", "uuid": uuid}));
    }

    /// A relay's good observer hello goes to Blaze, which takes that observer's sign-in only from `ip`.
    /// Only the link carries it: a ZProtocol provider has no message for it, so '@' sign-ins stay refused there.
    pub fn on_observer_hello(&self, port: u16, name: &str, ip: &str) {
        let Some((uuid, tags)) = lock(&self.state).instances.get(&port).map(|i| (i.uuid.clone(), i.tags(port, json!({"name": name})))) else {
            return;
        };
        let mut ev = tags;
        ev["delivered"] = json!(self.tell(json!({"t": "observer_hello", "uuid": uuid, "name": name, "ip": ip})));
        emit("info", "observer_hello", ev);
    }

    /// A relay event Blaze takes as it is (mid-match join: `lineup`, `joined`), tagged with the game.
    pub fn forward(&self, port: u16, t: &str, mut frame: Value) {
        let Some((uuid, tags)) = lock(&self.state).instances.get(&port).map(|i| (i.uuid.clone(), i.tags(port, json!({})))) else {
            return;
        };
        frame["t"] = json!(t);
        frame["uuid"] = json!(uuid);
        if let Some(o) = frame.as_object_mut() {
            o.remove("ev");
        }
        let mut ev = tags;
        ev["delivered"] = json!(self.tell(frame));
        emit("info", t, ev);
    }

    /// A relay's telemetry line, for Blaze to post with its own. Not logged: several every 10 s a game.
    pub fn telemetry(&self, port: u16, line: &Value) {
        let uuid = lock(&self.state).instances.get(&port).map(|i| i.uuid.clone());
        if let Some(uuid) = uuid {
            self.tell(json!({"t": "telemetry", "uuid": uuid, "line": line}));
        }
    }

    /// A command for a game's relay, on its stdin. No reply.
    pub fn relay_cmd(&self, uuid: &str, cmd: Value) {
        let ctl = match lock(&self.state).live(uuid) {
            Some((_, Instance { run: Run::Relay(r), .. })) => r.ctl.clone(),
            _ => return,
        };
        relay::send(&ctl, &cmd);
    }

    /// Blaze took an observer out of the game: the game's relay closes its stream. No reply.
    pub fn revoke(&self, uuid: &str, name: &str) {
        let ctl = match lock(&self.state).live(uuid) {
            Some((_, Instance { run: Run::Relay(r), .. })) => r.ctl.clone(),
            _ => return,
        };
        relay::send(&ctl, &json!({"cmd": "revoke", "name": name}));
    }

    /// Vote kick: the game's relay drops the player in this slot (as its lag kick). No reply.
    pub fn kick(&self, uuid: &str, slot: u8) {
        let ctl = match lock(&self.state).live(uuid) {
            Some((_, Instance { run: Run::Relay(r), .. })) => r.ctl.clone(),
            _ => return,
        };
        relay::send(&ctl, &json!({"cmd": "kick", "slot": slot}));
    }

    /// Forwards a leave to Blaze as ZProtocol 5. 5 s timeout, no retry (parity).
    pub fn on_player_leaving(&self, port: u16, slot: u8) {
        let Some((blaze, guid, tags)) = lock(&self.state)
            .instances
            .get(&port)
            .map(|i| (i.blaze, i.uuid.clone(), i.tags(port, json!({"slot": slot}))))
        else {
            return;
        };
        if self.cfg.link.is_some() {
            let frame = json!({"t": "player_leaving", "uuid": guid, "slot": slot});
            // Held across tell, so resend cannot miss a frame queued while the link comes up.
            let mut unsent = lock(&self.unsent);
            let delivered = self.tell(frame.clone());
            if !delivered {
                unsent.push(frame);
            }
            drop(unsent);
            let mut ev = tags;
            ev["delivered"] = json!(delivered);
            return emit("info", "player_leaving", ev);
        }
        thread::spawn(move || {
            let mut ev = tags;
            ev["delivered"] = json!(send_leaving(blaze, slot, guid).unwrap_or(false));
            emit("info", "player_leaving", ev);
        });
    }

    pub fn on_exit(&self, port: u16, exit: Exit) {
        let mut st = lock(&self.state);
        let Some(i) = st.instances.get_mut(&port) else {
            return;
        };
        if let Run::Relay(r) = &mut i.run {
            r.joins.clear();
            if i.phase == Phase::Starting {
                if let Some(tx) = r.ready.take() {
                    let _ = tx.send(Start::Exited(exit));
                    return;
                }
            }
        }
        i.phase = Phase::Exited;
        let mut ev = i.tags(port, json!({"code": exit.code, "signal": exit.signal}));
        let abnormal = !matches!(exit.code, Some(0 | 4));
        i.abnormal = abnormal;
        if !i.destroyed {
            // Blaze voids the game on an abnormal end (plan 7.6 rule 1).
            self.tell(json!({"t": "instance_ended", "uuid": i.uuid, "abnormal": abnormal, "code": exit.code}));
        }
        if i.destroyed {
            ev["requested"] = json!(true);
            emit("info", "instance_stopped", ev);
            st.remove(port);
        } else if !abnormal {
            // Self-stop: the match ended. The port is held until Destroy (parity).
            ev["requested"] = json!(false);
            emit("info", "instance_stopped", ev);
        } else {
            // Never a synthetic PlayerLeaving: that would charge a forfeit. The link reports it.
            ev["abnormal"] = json!(true);
            emit("error", "instance_exit", ev);
        }
    }
}

fn placeholder() -> Run {
    Run::H2h(h2h::H2h::default())
}

fn send_leaving(blaze: SocketAddr, slot: u8, guid: String) -> std::io::Result<bool> {
    let mut conn = TcpStream::connect_timeout(&blaze, BLAZE_TIMEOUT)?;
    conn.set_read_timeout(Some(BLAZE_TIMEOUT))?;
    conn.set_write_timeout(Some(BLAZE_TIMEOUT))?;
    conn.write_all(&Command::PlayerLeaving { slot, guid }.encode())?;
    let frame = zprotocol::read_frame(&conn)?;
    Ok(Response::decode(&frame) == Ok(Response::Generic(Status::Ok)))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn node_with(ports: u16) -> Arc<Node> {
        let cfg = Config::load(&format!(
            r#"{{"public_host":"127.0.0.1","port_range_start":40000,"port_range_end":{},"relay":{{"command":"none"}}}}"#,
            40000 + ports
        ))
        .unwrap();
        Node::new(cfg, None)
    }

    fn add(node: &Node, uuid: &str) -> u16 {
        let mut st = lock(&node.state);
        let port = st.ports.take().unwrap();
        let inst = Instance {
            game_id: 1,
            uuid: uuid.into(),
            protocol: "P".into(),
            topology: 1,
            max_players: 2,
            blaze: "127.0.0.1:1".parse().unwrap(),
            phase: Phase::Running,
            destroyed: false,
            abnormal: false,
            play_started: false,
            run: placeholder(),
        };
        st.instances.insert(port, inst);
        port
    }

    fn free(node: &Node) -> usize {
        let st = lock(&node.state);
        st.ports.total - st.ports.in_use()
    }

    const CLEAN: Exit = Exit { code: Some(0), signal: None };

    fn reserve(node: &Arc<Node>, uuid: &str) -> Response {
        let r = Reserve {
            game_id: 1,
            guid: uuid.into(),
            topology: 2,
            game_protocol_version: "P".into(),
            max_players: 2,
            match_maker_z_protocol_port: 0,
        };
        node.reserve(r, IpAddr::from([127, 0, 0, 1]))
    }

    #[test]
    fn a_failed_relay_start_leaves_no_shipper_counted() {
        let cfg = Config::load(
            r#"{"public_host":"127.0.0.1","port_range_start":40000,"port_range_end":40003,"relay":{"command":"none"},
            "link":{"connect":"127.0.0.1:3940","node_id":"n","key_file":"k"},
            "ticklog":{"dir":"t","url":"http://127.0.0.1:8470"}}"#,
        )
        .unwrap();
        let node = Node::new(cfg, None);
        assert_eq!(reserve(&node, "b"), Response::Generic(Status::Error));
        assert_eq!(node.shippers.load(Ordering::SeqCst), 0);
        node.drain("test");
        assert!(node.drained());
    }

    #[test]
    fn drain_waits_for_a_reserve_in_flight() {
        let node = node_with(3);
        let port = lock(&node.state).ports.take().unwrap(); // reserve took a port; no instance yet
        node.drain("test");
        assert!(!node.drained());
        lock(&node.state).ports.give(port); // the start failed
        assert!(node.drained());
    }

    #[test]
    fn drain_refuses_new_instances_and_waits_for_running_ones() {
        let node = node_with(3);
        let port = add(&node, "a");
        assert!(!node.drained(), "not draining");
        assert_eq!(node.heartbeat()["draining"], false);
        node.drain("test");
        assert_eq!(node.heartbeat()["draining"], true);
        // relay.command "none" would fail to start: no_capacity means it was never tried.
        assert_eq!(reserve(&node, "b"), Response::Generic(Status::NoCapacity));
        assert_eq!(free(&node), 2, "no port taken");
        assert!(!node.drained(), "a running instance");
        node.on_exit(port, CLEAN);
        assert!(!node.drained(), "ended, but Blaze has not destroyed it");
        assert_eq!(node.destroy("a"), Status::Ok);
        node.shippers.fetch_add(1, Ordering::SeqCst);
        assert!(!node.drained(), "its tick log is still shipping");
        node.shippers.fetch_sub(1, Ordering::SeqCst);
        assert!(node.drained());
        node.drain("again");
        assert!(node.drained(), "a second trigger changes nothing");
    }
}
