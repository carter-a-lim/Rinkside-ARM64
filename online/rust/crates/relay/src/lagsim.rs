//! LagSim and LagProfile (LagSim.cs, LagProfile.cs): test-only network trouble per player, set
//! with NHL_DEDICATED_LAG="<profile>[;<profile>...]". Syntax: see LagSim.cs. Unset: every call
//! is a no-op (`get()` is None).

use crate::log::Level;
use std::net::SocketAddr;
use std::sync::mpsc::{channel, Sender};
use std::sync::{Mutex, OnceLock};
use std::thread;
use std::time::{Duration, Instant};

type Deliver = Box<dyn FnOnce() + Send>;

pub fn get() -> Option<&'static LagSim> {
    static INSTANCE: OnceLock<Option<LagSim>> = OnceLock::new();
    INSTANCE.get_or_init(|| parse(std::env::var("NHL_DEDICATED_LAG").ok().as_deref())).as_ref()
}

fn parse(spec: Option<&str>) -> Option<LagSim> {
    let spec = spec.filter(|s| !s.trim().is_empty())?;
    match parse_all(spec) {
        Ok(ps) => {
            crate::log!(Level::Warn, "LAGSIM on: {spec}");
            Some(LagSim { links: ps.into_iter().map(Link::new).collect() })
        }
        Err(e) => {
            crate::log!(Level::Warn, "LAGSIM spec '{spec}' not understood: {e}");
            None
        }
    }
}

/// .NET's seeded System.Random (Knuth's subtractive generator), so a seed drops the same
/// packets as the C# relay does.
struct DotNetRandom {
    seed_array: [i32; 56],
    inext: usize,
    inextp: usize,
}

const MBIG: i32 = i32::MAX;

impl DotNetRandom {
    fn new(seed: i32) -> DotNetRandom {
        let mut a = [0i32; 56];
        let subtraction = if seed == i32::MIN { i32::MAX } else { seed.abs() };
        let mut mj = 161803398 - subtraction;
        a[55] = mj;
        let mut mk = 1i32;
        let mut ii = 0usize;
        for _ in 1..55 {
            ii += 21;
            if ii >= 55 {
                ii -= 55;
            }
            a[ii] = mk;
            mk = mj.wrapping_sub(mk);
            if mk < 0 {
                mk = mk.wrapping_add(MBIG);
            }
            mj = a[ii];
        }
        for _ in 1..5 {
            for i in 1..56 {
                let mut n = i + 30;
                if n >= 55 {
                    n -= 55;
                }
                a[i] = a[i].wrapping_sub(a[1 + n]);
                if a[i] < 0 {
                    a[i] = a[i].wrapping_add(MBIG);
                }
            }
        }
        DotNetRandom { seed_array: a, inext: 0, inextp: 21 }
    }

    fn unseeded() -> DotNetRandom {
        let mut b = [0u8; 4];
        let _ = getrandom::fill(&mut b);
        DotNetRandom::new(i32::from_le_bytes(b))
    }

    fn sample(&mut self) -> f64 {
        self.inext += 1;
        if self.inext >= 56 {
            self.inext = 1;
        }
        self.inextp += 1;
        if self.inextp >= 56 {
            self.inextp = 1;
        }
        let mut r = self.seed_array[self.inext].wrapping_sub(self.seed_array[self.inextp]);
        if r == MBIG {
            r -= 1;
        }
        if r < 0 {
            r = r.wrapping_add(MBIG);
        }
        self.seed_array[self.inext] = r;
        r as f64 * (1.0 / MBIG as f64)
    }

    fn next_below(&mut self, max: i32) -> i32 {
        (self.sample() * max as f64) as i32
    }
}

struct Profile {
    ip: std::net::IpAddr,
    port: u16,
    delay_ms: i32,
    jitter_ms: i32,
    loss: f64,
    start_s: f64,
    length_s: f64,
    every_s: f64,
    burst_chance: f64,
    burst_length: f64,
    /// A dead link for a time, as Wi-Fi drops (burst counts packets): mean seconds between cuts,
    /// mean ms of one.
    cut_every_s: f64,
    cut_ms: f64,
    hitch_every_s: f64,
    hitch_ms: i32,
    /// None: both directions. Some(true): only packets to the relay; Some(false): only from it.
    incoming: Option<bool>,
    seed: Option<i32>,
}

const POSITIONAL: [&str; 6] = ["delay", "jitter", "loss", "start", "length", "every"];

fn parse_all(spec: &str) -> Result<Vec<Profile>, String> {
    spec.split(';').map(str::trim).filter(|s| !s.is_empty()).map(parse_one).collect()
}

fn parse_one(spec: &str) -> Result<Profile, String> {
    let parts: Vec<&str> = spec.split(',').map(str::trim).collect();
    let host: Vec<&str> = parts[0].split(':').collect();
    let ip = host[0].parse().map_err(|_| format!("'{}' is not an IP address", host[0]))?;
    let mut p = Profile {
        ip,
        port: 0,
        delay_ms: 0,
        jitter_ms: 0,
        loss: 0.0,
        start_s: 0.0,
        length_s: 0.0,
        every_s: 0.0,
        burst_chance: 0.0,
        burst_length: 0.0,
        cut_every_s: 0.0,
        cut_ms: 0.0,
        hitch_every_s: 0.0,
        hitch_ms: 0,
        incoming: None,
        seed: None,
    };
    if host.len() > 1 {
        p.port = host[1].trim().parse().map_err(|_| format!("bad port '{}'", host[1]))?;
    }
    let mut pos = 0;
    for part in &parts[1..] {
        let (key, value) = match part.split_once('=') {
            Some((k, v)) => (k.to_ascii_lowercase(), v),
            None => {
                let k = POSITIONAL.get(pos).ok_or_else(|| format!("too many values at '{part}'"))?;
                pos += 1;
                (k.to_string(), *part)
            }
        };
        p.set(&key, value)?;
    }
    Ok(p)
}

fn d(s: &str) -> Result<f64, String> {
    s.trim().parse::<f64>().map_err(|_| format!("'{s}' is not a number"))
}
fn i(s: &str) -> Result<i32, String> {
    s.trim().parse::<i32>().map_err(|_| format!("'{s}' is not an integer"))
}
fn pair(s: &str) -> Result<(&str, &str), String> {
    match s.split(':').collect::<Vec<_>>()[..] {
        [a, b] => Ok((a, b)),
        _ => Err(format!("'{s}' is not <a>:<b>")),
    }
}
fn chance(c: f64) -> Result<f64, String> {
    if (0.0..=1.0).contains(&c) { Ok(c) } else { Err(format!("chance {c} is outside 0..1")) }
}

impl Profile {
    fn set(&mut self, key: &str, value: &str) -> Result<(), String> {
        match key {
            "delay" => self.delay_ms = i(value)?,
            "jitter" => self.jitter_ms = i(value)?,
            "loss" => self.loss = chance(d(value)?)?,
            "start" => self.start_s = d(value)?,
            "length" => self.length_s = d(value)?,
            "every" => self.every_s = d(value)?,
            "seed" => self.seed = Some(i(value)?),
            "burst" => {
                let (c, l) = pair(value)?;
                self.burst_chance = chance(d(c)?)?;
                self.burst_length = d(l)?.max(1.0);
            }
            "cut" => {
                let (e, ms) = pair(value)?;
                self.cut_every_s = d(e)?;
                self.cut_ms = d(ms)?;
            }
            "hitch" => {
                let (e, ms) = pair(value)?;
                self.hitch_every_s = d(e)?;
                self.hitch_ms = i(ms)?;
            }
            "dir" => {
                self.incoming = match value {
                    "both" => None,
                    "up" => Some(true),
                    "down" => Some(false),
                    _ => return Err(format!("dir must be up, down or both, not '{value}'")),
                }
            }
            _ => return Err(format!("unknown key '{key}'")),
        }
        Ok(())
    }

    fn matches(&self, ep: &SocketAddr, incoming: bool) -> bool {
        ep.ip() == self.ip && (self.port == 0 || ep.port() == self.port) && self.incoming.is_none_or(|d| d == incoming)
    }

    /// t: seconds since this profile first saw a packet. False: the trouble is off right now.
    fn active(&self, mut t: f64) -> bool {
        t -= self.start_s;
        if t < 0.0 {
            return false;
        }
        if self.every_s > 0.0 {
            t %= self.every_s;
        }
        self.length_s <= 0.0 || t < self.length_s
    }
}

/// Per direction: [0] incoming (uplink), [1] outgoing.
struct State {
    first_seen: Option<Instant>,
    last_due: [Option<Instant>; 2],
    random: [DotNetRandom; 2],
    burst: [bool; 2],
    /// The current or next cut, from and to (seconds as `t`).
    cut: [(f64, f64); 2],
    queue: [Option<Sender<(Instant, Deliver)>>; 2],
}

struct Link {
    profile: Profile,
    state: Mutex<State>,
}

impl Link {
    fn new(profile: Profile) -> Link {
        let random = match profile.seed {
            Some(s) => [DotNetRandom::new(s), DotNetRandom::new(s.wrapping_add(1))],
            None => [DotNetRandom::unseeded(), DotNetRandom::unseeded()],
        };
        let state = State { first_seen: None, last_due: [None; 2], random, burst: [false; 2], cut: [(0.0, 0.0); 2], queue: [None, None] };
        Link { profile, state: Mutex::new(state) }
    }

    /// One packet while active: None = dropped, else how long to hold it (ms).
    fn next(&self, s: &mut State, dir: usize, t: f64) -> Option<f64> {
        let p = &self.profile;
        if p.cut_every_s > 0.0 {
            while t >= s.cut[dir].1 {
                let mut wait = |mean: f64| -(1.0 - s.random[dir].sample()).max(1e-9).ln() * mean;
                let (gap, length) = (wait(p.cut_every_s), wait(p.cut_ms / 1000.0));
                let from = s.cut[dir].1 + gap;
                s.cut[dir] = (from, from + length);
            }
            if t >= s.cut[dir].0 {
                return None;
            }
        }
        if s.burst[dir] {
            if s.random[dir].sample() < 1.0 / p.burst_length {
                s.burst[dir] = false;
            }
            return None;
        }
        if p.burst_chance > 0.0 && s.random[dir].sample() < p.burst_chance {
            s.burst[dir] = p.burst_length > 1.0 && s.random[dir].sample() >= 1.0 / p.burst_length;
            return None;
        }
        if p.loss > 0.0 && s.random[dir].sample() < p.loss {
            return None;
        }
        let mut hold = p.delay_ms as f64 + if p.jitter_ms > 0 { s.random[dir].next_below(p.jitter_ms + 1) as f64 } else { 0.0 };
        if p.hitch_every_s > 0.0 {
            let into = (t - p.start_s) % p.hitch_every_s * 1000.0;
            if into < p.hitch_ms as f64 {
                hold += p.hitch_ms as f64 - into;
            }
        }
        Some(hold)
    }

    // Jitter is queue-like: a packet never overtakes the one before it in the same direction.
    fn pass(&self, incoming: bool, deliver: Deliver) {
        let dir = if incoming { 0 } else { 1 };
        let now = Instant::now();
        {
            let mut s = self.state.lock().unwrap();
            let first = *s.first_seen.get_or_insert(now);
            let t = (now - first).as_secs_f64();
            if self.profile.active(t) {
                let Some(hold_ms) = self.next(&mut s, dir, t) else { return };
                let mut due = now + Duration::from_secs_f64(hold_ms / 1000.0);
                if let Some(last) = s.last_due[dir] {
                    due = due.max(last);
                }
                s.last_due[dir] = Some(due);
                let tx = s.queue[dir].get_or_insert_with(spawn_worker);
                let _ = tx.send((due, deliver));
                return;
            }
        }
        deliver(); // outside the lock: a socket send must not serialise the relay's threads
    }
}

fn spawn_worker() -> Sender<(Instant, Deliver)> {
    let (tx, rx) = channel::<(Instant, Deliver)>();
    let _ = thread::Builder::new().name("LagSim".into()).spawn(move || {
        for (due, deliver) in rx {
            // Only sleep for what's worth it (Windows sleeps in ~15 ms steps).
            let wait = due.saturating_duration_since(Instant::now());
            if wait > Duration::from_millis(3) {
                thread::sleep(wait);
            }
            deliver();
        }
    });
    tx
}

pub struct LagSim {
    links: Vec<Link>,
}

impl LagSim {
    /// Runs `deliver` now, later, or never.
    pub fn pass(&self, endpoint: &SocketAddr, incoming: bool, deliver: impl FnOnce() + Send + 'static) {
        match self.links.iter().find(|l| l.profile.matches(endpoint, incoming)) {
            None => deliver(),
            Some(l) => l.pass(incoming, Box::new(deliver)),
        }
    }
}
