//! The benchmark: N concurrent synthetic matches of 2, 3 and 6 players (ZamboniSynth's input
//! pattern), one managed relay process per match as rinkside-node runs them. Sampled every
//! 100 ms: each relay's CPU time, working set and private bytes, the machine's busy time (to
//! show how loaded it was by others), the harness's own CPU. Per run: packets/s, input-to-round
//! latency, tick interval jitter, startup time. Median of the runs.

use crate::client::Game;
use crate::lobby::addr;
use crate::machine;
use crate::procstat::{system_busy_ms, Proc, Sample};
use crate::relay::{free_port, Exe, Relay};
use crate::wire;
use serde_json::{json, Value};
use std::io::Write;
use std::net::{Ipv4Addr, SocketAddr};
use std::collections::VecDeque;
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

fn arg<T: std::str::FromStr>(args: &[String], name: &str, default: T) -> T {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).and_then(|v| v.parse().ok()).unwrap_or(default)
}

fn pct(v: &mut [f64], p: f64) -> f64 {
    if v.is_empty() {
        return 0.0;
    }
    v.sort_by(|a, b| a.partial_cmp(b).unwrap());
    let rank = ((p / 100.0) * v.len() as f64).ceil() as usize;
    v[rank.clamp(1, v.len()) - 1]
}

fn median(mut v: Vec<f64>) -> f64 {
    pct(&mut v, 50.0)
}

fn r2(x: f64) -> f64 {
    (x * 100.0).round() / 100.0
}

#[derive(Default)]
struct MatchStats {
    latency_ms: Vec<f64>,
    intervals_ms: Vec<f64>,
    packets: u64,
    inputs: u64,
    missed: u64,
    started: bool,
}

const PERIOD: Duration = Duration::from_micros(33_333);
// The players' clocks run a tick per 600 slower than the relay's, as a real game's drifts: each
// player's phase sweeps the whole tick every 20 s, so few players still sample all of it. The
// relay sends an Empty for the player on the tick that slips (not counted in the latency).
const DRIFTING: Duration = Duration::from_micros(33_389);
// A round stamped this long after an input was sent came from a tick the input could have made:
// arrivals are stamped when pumped (about every millisecond) and localhost adds well under one.
const MISS_MARGIN_US: i32 = 2000;
const RECENT_ROUNDS: usize = 16;

/// One match's players for `seconds` once all matches started (`go`). Clients from 127.0.0.k.
/// Each player sends on its own drifting 30 Hz clock, offset from the others' by a share of the
/// tick (a real game's clock has no relation to the relay's). With one exact clock for all
/// (`same_phase`, the old bench), input-to-round is mostly how far after the relay's tick that
/// clock happens to run, which is set by how long the relay took to start.
fn play(port: u16, players: usize, matchn: u32, epoch: Instant, same_phase: bool, pump: Duration, go: Arc<AtomicBool>, stop: Arc<AtomicBool>, stats: Arc<Mutex<MatchStats>>) {
    let server = SocketAddr::from((Ipv4Addr::LOCALHOST, port));
    let mut games: Vec<Game> = (0..players).map(|i| Game::new(addr(2 + i as u8), server, i as u32 + 1)).collect();
    let mut sent = vec![0u32; players];
    let mut last_round: Vec<Option<Instant>> = vec![None; players];
    // The last rounds' arrivals per player (us since epoch), newest last.
    let mut recent: Vec<VecDeque<u32>> = vec![VecDeque::new(); players];
    let start = Instant::now();
    // Golden-ratio steps: any number of players and matches covers the tick about evenly.
    let mut due: Vec<Instant> = (0..players)
        .map(|i| start + if same_phase { Duration::ZERO } else { PERIOD.mul_f64(((matchn as usize * players + i) as f64 * 0.618_034).fract()) })
        .collect();
    let period = if same_phase { PERIOD } else { DRIFTING };
    let mut ticks = vec![0u64; players];
    let mut packets = 0u64;
    let (mut inputs, mut missed) = (0u64, 0u64);
    let mut readied = vec![false; players];
    let (mut lat, mut ivl) = (vec![], vec![]);
    while !stop.load(Ordering::Relaxed) {
        for g in games.iter_mut() {
            g.pump();
        }
        let measuring = go.load(Ordering::Relaxed);
        let now = Instant::now();
        for (i, g) in games.iter_mut().enumerate() {
            if now < due[i] {
                continue;
            }
            due[i] += period;
            if now > due[i] + Duration::from_millis(33) {
                due[i] = now;
            }
            let tick = ticks[i];
            ticks[i] += 1;
            if !g.accepted {
                if tick % 6 == 0 {
                    g.connect();
                }
                continue;
            }
            if !readied[i] && g.mask.count_ones() as usize == players {
                readied[i] = true;
                g.ready();
            }
            if g.started {
                let stamp = epoch.elapsed().as_micros() as u32;
                let (k, p) = wire::synth_input(sent[i], i as u8, matchn, stamp, false);
                sent[i] += 1;
                g.input(k, &p);
                packets += 1;
            } else if tick % 6 == 0 {
                g.keepalive(tick as u32);
            }
        }
        let ready = games.iter().all(|g| g.started);
        // What came in since the last step: rounds, their spacing and the inputs' age.
        for (i, g) in games.iter_mut().enumerate() {
            packets += g.got.len() as u64;
            for got in &g.got {
                if got.entry.kind != wire::K_COMBINED {
                    continue;
                }
                let now_us = (got.at - epoch).as_micros() as u32;
                if measuring {
                    if let Some(prev) = last_round[i] {
                        ivl.push((got.at - prev).as_secs_f64() * 1000.0);
                    }
                    if let Some(c) = wire::combined(&got.entry.body, got.players.saturating_sub(1) as usize) {
                        for (_, p) in c.entries.iter().filter(|e| e.1.len() >= 9) {
                            let stamp = u32::from_be_bytes(p[5..9].try_into().unwrap());
                            lat.push(now_us.wrapping_sub(stamp) as f64 / 1000.0);
                            // Missed a tick: a round this player got earlier came from a tick
                            // after the input was sent. Independent of the clocks' phase.
                            inputs += 1;
                            if recent[i].iter().any(|r| r.wrapping_sub(stamp) as i32 > MISS_MARGIN_US) {
                                missed += 1;
                            }
                        }
                    }
                }
                if recent[i].len() == RECENT_ROUNDS {
                    recent[i].pop_front();
                }
                recent[i].push_back(now_us);
                last_round[i] = Some(got.at);
            }
            // Keep memory flat over long runs.
            g.got.clear();
            g.signals.clear();
        }
        if ready && !stats.lock().unwrap().started {
            stats.lock().unwrap().started = true;
        }
        if !measuring {
            packets = 0;
            (inputs, missed) = (0, 0);
            lat.clear();
            ivl.clear();
        }
        // Pump about every millisecond until the next send: arrivals are stamped when pumped.
        if let Some(d) = due.iter().min().unwrap().checked_duration_since(Instant::now()) {
            thread::sleep(d.min(pump));
        }
    }
    for g in &games {
        g.leave();
    }
    let mut s = stats.lock().unwrap();
    s.latency_ms = lat;
    s.intervals_ms = ivl;
    s.packets = packets;
    s.inputs = inputs;
    s.missed = missed;
}

fn one_run(exe: &Exe, players: usize, matches: usize, seconds: u64, same_phase: bool, hosts: usize, pump: Duration, out: &Path, tag: &str) -> Value {
    let epoch = Instant::now();
    // Startup: spawn to the ready line.
    let mut startup = vec![];
    let mut relays = vec![];
    // Hosts: match m is in relays[m % hosts].
    let mut ports = vec![];
    if hosts > 0 {
        relays = (0..hosts).map(|_| Relay::spawn(exe, &["--host".to_string()], &[], 0)).collect::<Vec<Relay>>();
        for m in 0..matches {
            let (r, port, t) = (&mut relays[m % hosts], free_port(), Instant::now());
            r.cmd(&format!(r#"{{"m":{port},"cmd":"open","max_players":12,"game_id":{}}}"#, 100 + m));
            assert!(r.out.next(Duration::from_secs(15)).is_some_and(|l| l.contains("\"ready\"")), "match {m} not ready");
            startup.push(t.elapsed().as_secs_f64() * 1000.0);
            for i in 0..players {
                r.cmd(&format!(r#"{{"m":{port},"cmd":"join","id":{i},"slot":{i},"ip":"127.0.0.{}"}}"#, 2 + i));
                r.out.next(Duration::from_secs(5));
            }
            ports.push(port);
        }
    }
    for m in 0..if hosts > 0 { 0 } else { matches } {
        let port = free_port();
        let mut r = Relay::managed(exe, port, 12, 100 + m as u64, &[], &[]);
        let ok = r.out.next(Duration::from_secs(15)).is_some_and(|l| l.contains("\"ready\""));
        startup.push(r.started.elapsed().as_secs_f64() * 1000.0);
        assert!(ok, "relay {m} not ready");
        for i in 0..players {
            r.cmd(&format!(r#"{{"cmd":"join","id":{i},"slot":{i},"ip":"127.0.0.{}"}}"#, 2 + i));
        }
        ports.push(port);
        relays.push(r);
    }
    for r in relays.iter().filter(|_| hosts == 0) {
        for _ in 0..players {
            r.out.next(Duration::from_secs(5));
        }
    }
    let procs: Vec<Proc> = relays.iter().filter_map(|r| Proc::open(r.pid())).collect();
    let go = Arc::new(AtomicBool::new(false));
    let stop = Arc::new(AtomicBool::new(false));
    let stats: Vec<Arc<Mutex<MatchStats>>> = (0..matches).map(|_| Arc::default()).collect();
    let threads: Vec<_> = ports.iter().enumerate().map(|(m, port)| {
        let (port, go, stop, s) = (*port, go.clone(), stop.clone(), stats[m].clone());
        thread::Builder::new().stack_size(512 << 10).spawn(move || play(port, players, m as u32, epoch, same_phase, pump, go, stop, s)).unwrap()
    }).collect();
    let wait = Instant::now();
    while !stats.iter().all(|s| s.lock().unwrap().started) && wait.elapsed() < Duration::from_secs(30) {
        thread::sleep(Duration::from_millis(20));
    }
    let all_started = stats.iter().all(|s| s.lock().unwrap().started);
    // Settle a second (joins, first rounds), then measure.
    thread::sleep(Duration::from_secs(1));
    go.store(true, Ordering::SeqCst);
    let me = Proc::current();
    let ncpu = thread::available_parallelism().map(|n| n.get()).unwrap_or(1) as f64;
    let t0 = Instant::now();
    let first: Vec<Sample> = procs.iter().map(|p| p.sample().unwrap_or_default()).collect();
    let (sys0, me0) = (system_busy_ms(), me.sample().unwrap_or_default().cpu_ms);
    let mut csv = String::from("t_ms,relay_cpu_ms,relay_ws_bytes,relay_private_bytes,system_busy_ms,harness_cpu_ms\n");
    let (mut ws_sum, mut priv_sum, mut n) = (0f64, 0f64, 0f64);
    let (mut ws_peak, mut priv_peak) = (0u64, 0u64);
    let mut last = first.clone();
    while t0.elapsed() < Duration::from_secs(seconds) {
        thread::sleep(Duration::from_millis(100));
        let s: Vec<Sample> = procs.iter().zip(&last).map(|(p, l)| p.sample().unwrap_or(*l)).collect();
        let (cpu, ws, pv) = (s.iter().map(|x| x.cpu_ms).sum::<f64>(), s.iter().map(|x| x.working_set).sum::<u64>(), s.iter().map(|x| x.private).sum::<u64>());
        csv.push_str(&format!("{},{cpu:.1},{ws},{pv},{:.1},{:.1}\n", t0.elapsed().as_millis(), system_busy_ms(), me.sample().unwrap_or_default().cpu_ms));
        ws_sum += ws as f64;
        priv_sum += pv as f64;
        n += 1.0;
        ws_peak = ws_peak.max(ws);
        priv_peak = priv_peak.max(pv);
        last = s;
    }
    let wall = t0.elapsed().as_secs_f64() * 1000.0;
    let relay_cpu = last.iter().zip(&first).map(|(a, b)| a.cpu_ms - b.cpu_ms).sum::<f64>();
    let sys = system_busy_ms() - sys0;
    let mine = me.sample().unwrap_or_default().cpu_ms - me0;
    stop.store(true, Ordering::SeqCst);
    for th in threads {
        let _ = th.join();
    }
    for mut r in relays {
        if hosts > 0 {
            r.close_stdin();
            r.wait_exit(Duration::from_secs(5));
        } else {
            r.stop();
        }
    }
    let _ = std::fs::write(out.join(format!("{tag}-samples.csv")), csv);
    let mut lat: Vec<f64> = vec![];
    let mut ivl: Vec<f64> = vec![];
    let (mut packets, mut inputs, mut missed) = (0u64, 0u64, 0u64);
    for s in &stats {
        let s = s.lock().unwrap();
        lat.extend(&s.latency_ms);
        ivl.extend(&s.intervals_ms);
        packets += s.packets;
        inputs += s.inputs;
        missed += s.missed;
    }
    let mean = ivl.iter().sum::<f64>() / ivl.len().max(1) as f64;
    let sd = (ivl.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / ivl.len().max(1) as f64).sqrt();
    let mb = |b: f64| r2(b / 1048576.0);
    json!({
        "all_started": all_started,
        "seconds": r2(wall / 1000.0),
        "relay_cpu_pct_of_one_core": r2(relay_cpu / wall * 100.0),
        "relay_cpu_pct_of_one_core_per_match": r2(relay_cpu / wall * 100.0 / matches as f64),
        "relay_working_set_mb_avg": mb(ws_sum / n.max(1.0)),
        "relay_working_set_mb_peak": mb(ws_peak as f64),
        "relay_private_mb_avg": mb(priv_sum / n.max(1.0)),
        "relay_private_mb_peak": mb(priv_peak as f64),
        "relay_working_set_mb_per_match": mb(ws_sum / n.max(1.0) / matches as f64),
        "relay_private_mb_per_match": mb(priv_sum / n.max(1.0) / matches as f64),
        "packets_per_s": r2(packets as f64 / (wall / 1000.0)),
        "input_to_round_ms_p50": r2(pct(&mut lat.clone(), 50.0)),
        "input_to_round_ms_p99": r2(pct(&mut lat.clone(), 99.0)),
        "inputs_missed_tick_pct": r2(missed as f64 * 100.0 / inputs.max(1) as f64),
        "tick_interval_ms_p50": r2(pct(&mut ivl.clone(), 50.0)),
        "tick_interval_ms_p99": r2(pct(&mut ivl.clone(), 99.0)),
        "tick_interval_ms_max": r2(ivl.iter().cloned().fold(0.0, f64::max)),
        "tick_jitter_ms_sd": r2(sd),
        "startup_ms_median": r2(median(startup)),
        "others_cpu_pct_of_machine": r2(((sys - relay_cpu - mine) / (wall * ncpu) * 100.0).max(0.0)),
        "harness_cpu_pct_of_one_core": r2(mine / wall * 100.0),
    })
}

pub fn run(args: &[String], exe: &Exe, label: &str, out: &Path) -> i32 {
    std::fs::create_dir_all(out).unwrap();
    let runs: usize = arg(args, "--runs", 3);
    let seconds: u64 = arg(args, "--seconds", 20);
    let matches: usize = arg(args, "--matches", 4);
    let same_phase = args.iter().any(|a| a == "--same-phase");
    let hosts = if crate::relay::HOSTED.load(Ordering::Relaxed) { arg(args, "--hosts", 1) } else { 0 };
    let pump = Duration::from_millis(arg(args, "--pump-ms", 1));
    let sizes: Vec<usize> = arg(args, "--players", "2,3,6".to_string()).split(',').filter_map(|n| n.parse().ok()).collect();
    let mut workloads = serde_json::Map::new();
    for &players in &sizes {
        let mut per_run = vec![];
        for run in 0..runs {
            let tag = format!("{players}p-run{}", run + 1);
            println!("== {label}: {matches} matches of {players} players, run {} of {runs} ({seconds} s)", run + 1);
            let r = one_run(exe, players, matches, seconds, same_phase, hosts, pump, out, &tag);
            println!("   {r}");
            let _ = std::fs::write(out.join(format!("{tag}.json")), serde_json::to_string_pretty(&r).unwrap());
            per_run.push(r);
        }
        let keys: Vec<String> = per_run[0].as_object().unwrap().keys().filter(|k| per_run[0][*k].is_number()).cloned().collect();
        let mut med = serde_json::Map::new();
        for k in keys {
            med.insert(k.clone(), json!(r2(median(per_run.iter().map(|r| r[&k].as_f64().unwrap_or(0.0)).collect()))));
        }
        med.insert("all_started".into(), json!(per_run.iter().all(|r| r["all_started"] == true)));
        workloads.insert(format!("{players}p"), json!({"median": med, "runs": per_run}));
    }
    let summary = json!({
        "relay": label,
        "provisional": true,
        "note": "Measured while other builds and tests ran on this machine; others_cpu_pct_of_machine shows how busy it was. Rerun on a quiet machine with the same command.",
        "command": format!("rinkside-relay-harness bench --exe <relay> --runs {runs} --seconds {seconds} --matches {matches}{}", if same_phase { " --same-phase" } else { "" }),
        "matches_per_workload": matches,
        "seconds_per_run": seconds,
        "runs": runs,
        "sample_ms": 100,
        "machine": machine::info(Some(&exe.path)),
        "workloads": workloads,
    });
    let text = serde_json::to_string_pretty(&summary).unwrap();
    std::fs::write(out.join("summary.json"), &text).unwrap();
    if let Some(path) = args.iter().position(|a| a == "--baseline").and_then(|i| args.get(i + 1)) {
        let mut f = std::fs::File::create(path).unwrap();
        let _ = f.write_all(text.as_bytes());
        let _ = f.write_all(b"\n");
        println!("baseline written to {path}");
    }
    println!("summary {}", out.join("summary.json").display());
    0
}
