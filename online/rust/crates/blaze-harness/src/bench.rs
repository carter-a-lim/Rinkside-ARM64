//! `bench`: N synthetic games (all at once) take the redirector and the game's sign-in, then idle
//! with keepalive pings while the server pushes presence to the fake match server. Per run: start-up
//! time, idle memory, sign-in rate, request latency, and the server's CPU and memory sampled every
//! 100 ms, with the CPU other processes used meanwhile (the machine may be busy: say so).
//! Each client count runs `runs` times on a fresh server; the summary takes the median.

use std::collections::BTreeMap;
use std::fs;
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Barrier, Mutex};
use std::time::{Duration, Instant};

use blaze_proto::Struct;
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::client;
use crate::fakematch::FakeMatch;
use crate::metrics::{self, round1, Sampler};
use crate::pg::Pg;

pub struct Options {
    pub clients: Vec<usize>,
    pub runs: usize,
    pub idle: Duration,
    pub ping: Duration,
    pub settle: Duration,
    /// A PostgreSQL container (pg.rs), emptied before each run and seeded with clubs; after
    /// sign-in each client saves and loads a user setting and lists clubs.
    pub db: bool,
    /// After sign-in, the games workload (`games_phase`) before idling.
    pub games: bool,
    /// After sign-in, the Hockey Ultimate Team workload (`hut_phase`; needs `db`).
    pub hut: bool,
    /// Store packs each client opens in it.
    pub hut_packs: usize,
    /// Every game on a relay: the provider in Blaze's process hands out H2H relays (ZamboniTopology Relayed).
    pub relayed: bool,
    /// Relayed games on rinkside-relay (as production runs 1v1), not on Blaze's own H2H relay.
    pub dedicated: bool,
}

/// Clubs in the database for the club list (findClubs) to return.
const SEED_CLUBS: usize = 50;

#[derive(Default)]
struct Tally {
    signin_ms: Vec<f64>,
    ping_ms: Vec<f64>,
    settings_save_ms: Vec<f64>,
    settings_load_ms: Vec<f64>,
    club_list_ms: Vec<f64>,
    signed_in: usize,
    errors: Vec<String>,
    last_signin: Option<Instant>,
    /// Games workload latencies by step.
    games_ms: BTreeMap<&'static str, Vec<f64>>,
    games_done: usize,
    /// HUT workload latencies by command.
    hut_ms: BTreeMap<&'static str, Vec<f64>>,
    hut_done: usize,
    /// Clients that finished every workload they were given.
    work_done: usize,
}

const GAME_WAIT: Duration = Duration::from_secs(30);

fn ms(d: Duration) -> f64 {
    d.as_secs_f64() * 1000.0
}

/// The games workload for client `i`: pairs (2k hosts, 2k+1 joins) make a lobby with createGame and
/// joinGame, the host starts it, both leave, then everyone searches for a Versus match at once and
/// waits for its game (the matchmaking tick is every 5 s, the guest joins a second after the host).
fn games_phase(c: &mut client::Client, i: usize, n: usize, gids: &[Mutex<Option<i128>>], tally: &Mutex<Tally>) -> Result<(), String> {
    use crate::proto::{GAME_STATE_IN_GAME, PROTOCOL, REMOVED_PLAYER_LEFT};
    let rec = |step: &'static str, d: Duration| tally.lock().unwrap().games_ms.entry(step).or_default().push(ms(d));
    let gid_of = |n: &Struct| n.strukt("GAME").and_then(|g| g.int("GID")).unwrap_or(-1);
    let pair = i / 2;
    let mut gid = None;
    if i % 2 == 0 && i + 1 < n {
        let r = c.call("GameManager.createGame", &client::create_game("3", 2)).map_err(|e| e.to_string())?;
        rec("create_game", r.latency);
        let g = r.body.int("GID").filter(|_| r.error == 0).ok_or(format!("createGame {}", r.error))?;
        *gids[pair].lock().unwrap() = Some(g);
        gid = Some(g);
        c.wait_note("GameManager.NotifyPlayerJoining", GAME_WAIT, |x| x.int("GID") == Some(g)).ok_or("no joiner")?;
        let r = c.call("GameManager.advanceGameState", &Struct::new().with("GID", g).with("GSTA", GAME_STATE_IN_GAME)).map_err(|e| e.to_string())?;
        rec("advance_game_state", r.latency);
    } else if i % 2 == 1 {
        let deadline = Instant::now() + GAME_WAIT;
        let g = loop {
            if let Some(g) = *gids[pair].lock().unwrap() {
                break g;
            }
            if Instant::now() > deadline {
                return Err("no game to join".into());
            }
            std::thread::sleep(Duration::from_millis(2));
        };
        gid = Some(g);
        let start = Instant::now();
        let r = c.call("GameManager.joinGame", &Struct::new().with("GID", g).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(|e| e.to_string())?;
        rec("join_game", r.latency);
        if r.error != 0 {
            return Err(format!("joinGame {}", r.error));
        }
        c.wait_note("GameManager.NotifyGameSetup", GAME_WAIT, |x| gid_of(x) == g).ok_or("no setup")?;
        rec("join_to_setup", start.elapsed());
        c.wait_note("GameManager.NotifyGameStateChange", GAME_WAIT, |x| x.int("GSTA") == Some(GAME_STATE_IN_GAME)).ok_or("no state change")?;
    }
    if let Some(g) = gid {
        // The host's leave ends the game, so the guest's may find it gone: any answer will do.
        let r = c.call("GameManager.removePlayer", &Struct::new().with("GID", g).with("PID", c.id).with("REAS", REMOVED_PLAYER_LEFT))
            .map_err(|e| e.to_string())?;
        rec("remove_player", r.latency);
    }
    let start = Instant::now();
    let r = c.call("GameManager.startMatchmaking", &client::versus_search("bench")).map_err(|e| e.to_string())?;
    rec("start_matchmaking", r.latency);
    if r.error != 0 {
        return Err(format!("startMatchmaking {}", r.error));
    }
    c.wait_note("GameManager.NotifyGameSetup", GAME_WAIT, |x| Some(gid_of(x)) != gid).ok_or("no matchmade game")?;
    rec("search_to_game", start.elapsed());
    tally.lock().unwrap().games_done += 1;
    Ok(())
}

/// The HUT workload for client `i`: a CardHouse login, a club named (gamerSetInfo), its deck, the
/// starter pack, `packs` store packs, a squad saved and loaded, and an auction search. Each command's
/// latency is kept by name; any error answer ends the client's workload.
fn hut_phase(c: &mut client::Client, i: usize, packs: usize, tally: &Mutex<Tally>) -> Result<(), String> {
    use crate::hutchecks::{ids_value, PEEWEE};
    let mut call = |step: &'static str, cmd: &str, body: Struct| -> Result<client::Reply, String> {
        let r = c.call(&format!("CardHouseComponent.{cmd}"), &body).map_err(|e| format!("{cmd}: {e}"))?;
        tally.lock().unwrap().hut_ms.entry(step).or_default().push(ms(r.latency));
        if r.error != 0 {
            return Err(format!("{cmd} answered {}", crate::hutchecks::err(r.error)));
        }
        Ok(r)
    };
    call("login", "login", Struct::new().with("PERS", format!("user_{}", i + 1)))?;
    call("gamer_set_info", "gamerSetInfo", Struct::new().with("INFO", Struct::new().with("NAME", format!("Bench HUT {}", i + 1)).with("TMAB", "BHT")))?;
    let deck = Struct::new().with("PERS", format!("user_{}", i + 1)).with("VER", Struct::new());
    call("get_deck_info", "getDeckInfo", deck)?;
    let starter = call("starter_pack", "createPack", Struct::new().with("PTYP", 1u32))?;
    for _ in 0..packs {
        call("store_pack", "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    }
    let cards: Vec<i64> = crate::hutchecks::cids(&starter.body, "CDAT");
    let team = &cards[..cards.len().min(6)];
    let saved = call("squad_save", "squadSave", Struct::new().with("SQID", 0).with("NAME", "Bench").with("FORM", 1u32).with("CHEM", 5u32)
        .with("LINE", ids_value(&[1, 2, 3])).with("MNGR", 0).with("PLRS", ids_value(team)).with("RTNG", 3u32).with("RDEF", 50u8)
        .with("RGK", 60u8).with("ROFF", 70u8).with("COPY", 0u8))?;
    call("squad_load", "squadLoad", Struct::new().with("SQID", saved.body.int("SQID").unwrap_or(0)))?;
    call("is_search", "ISSearch", Struct::new().with("CTYP", -1).with("CAT", 0).with("LEAG", -1).with("POS", -1).with("TEAM", -1)
        .with("NAT", -1).with("PLRT", -1).with("IRET", 1u8).with("NUMR", 100).with("NOAC", 0).with("MYTR", 0).with("STRT", 0))?;
    tally.lock().unwrap().hut_done += 1;
    Ok(())
}

fn pct(sorted: &[f64], p: f64) -> f64 {
    if sorted.is_empty() {
        return f64::NAN;
    }
    let i = ((p / 100.0) * (sorted.len() - 1) as f64).round() as usize;
    sorted[i.min(sorted.len() - 1)]
}

fn percentiles(v: &mut [f64]) -> Json {
    v.sort_by(|a, b| a.total_cmp(b));
    json!({"p50": round2(pct(v, 50.0)), "p95": round2(pct(v, 95.0)), "p99": round2(pct(v, 99.0)), "max": round2(v.last().copied().unwrap_or(f64::NAN)), "n": v.len()})
}

fn round2(v: f64) -> f64 {
    (v * 100.0).round() / 100.0
}

/// One run: a fresh server, `n` clients.
fn one(exe: &Path, dir: &Path, fake: &FakeMatch, pg: Option<&Pg>, n: usize, o: &Options) -> Result<Json, String> {
    let presence_before = fake.calls("/api/server/presence").len();
    if let Some(pg) = pg {
        pg.reset()?;
        if o.hut {
            crate::dbchecks::seed_hut(pg)?; // HUT stays off on a database that never had its tables
        }
    }
    let local = if o.relayed {
        let start = crate::gameservers::free_ports(n as u16 + 16, 0)?;
        Some((start, start + n as u16 + 16))
    } else {
        None
    };
    let mut extra = if o.relayed { vec![format!("ZamboniTopology: {}", if o.dedicated { "Dedicated" } else { "Relayed" })] } else { vec![] };
    if o.hut {
        // The HUT workload buys store packs: a new club needs coins (the default is 0).
        extra.push(format!("HutStartingCredits: {}", crate::hutchecks::STARTING_CREDITS));
    }
    let blaze = Blaze::start(exe, dir, &Settings { redirector: true, match_server: Some(fake.addr), db: pg.map(Pg::conn_string), extra, local_provider: local })
        .map_err(|e| e.to_string())?;
    if let Some(pg) = pg {
        // The server made its tables; clubs as C# stores them (settings JSON, '{}' = defaults).
        pg.sql(&format!("INSERT INTO clubs (name, settings, created) SELECT 'Bench club ' || i, '{{}}', 1700000000 FROM generate_series(1, {SEED_CLUBS}) i"))?;
    }
    let with_db = pg.is_some();
    #[cfg(windows)]
    let process = std::os::windows::io::AsRawHandle::as_raw_handle(&blaze.child) as usize;
    #[cfg(not(windows))]
    let process = blaze.child.id() as usize;
    let sampler = Sampler::start(process, Duration::from_millis(100));
    let t0 = Instant::now();
    std::thread::sleep(o.settle);
    let idle_end = t0.elapsed();

    let tally = Arc::new(Mutex::new(Tally::default()));
    let stop = Arc::new(AtomicBool::new(false));
    let barrier = Arc::new(Barrier::new(n + 1));
    let red = blaze.redirector.unwrap();
    let go = Arc::new(AtomicBool::new(false));
    let gids: Arc<Vec<Mutex<Option<i128>>>> = Arc::new((0..n.div_ceil(2)).map(|_| Mutex::new(None)).collect());
    let mut threads = Vec::new();
    for i in 0..n {
        let (tally, stop, barrier, go, gids) = (tally.clone(), stop.clone(), barrier.clone(), go.clone(), gids.clone());
        let (ping, games, hut, hut_packs) = (o.ping, o.games, o.hut, o.hut_packs);
        threads.push(std::thread::Builder::new().stack_size(256 << 10).spawn(move || {
            barrier.wait();
            let name = format!("user_{}", i + 1);
            let core = match client::redirect(red) {
                Ok((r, Some(core))) => {
                    tally.lock().unwrap().signin_ms.push(r.latency.as_secs_f64() * 1000.0);
                    core
                }
                Ok((r, None)) => return tally.lock().unwrap().errors.push(format!("{name}: redirect {}", r.error)),
                Err(e) => return tally.lock().unwrap().errors.push(format!("{name}: redirect: {e}")),
            };
            let mut c = match client::sign_in(core, &name, 0x0009_0000_0000_0000 + i as u64) {
                Ok((c, steps)) => {
                    let mut t = tally.lock().unwrap();
                    t.signin_ms.extend(steps.iter().map(|(_, r)| r.latency.as_secs_f64() * 1000.0));
                    if let Some((step, r)) = steps.iter().find(|(_, r)| r.error != 0) {
                        return t.errors.push(format!("{name}: {step} {}", r.error));
                    }
                    t.signed_in += 1;
                    let done = Instant::now();
                    t.last_signin = Some(t.last_signin.map_or(done, |l| l.max(done)));
                    drop(t);
                    c
                }
                Err(e) => return tally.lock().unwrap().errors.push(format!("{name}: sign-in: {e}")),
            };
            if with_db {
                let steps = [
                    ("UtilComponent.userSettingsSave", Struct::new().with("KEY", "bench_key").with("DATA", format!("value {i}"))),
                    ("UtilComponent.userSettingsLoad", Struct::new().with("KEY", "bench_key")),
                    ("ClubsComponent.findClubs", Struct::new().with("MXRC", 50u32)),
                ];
                for (k, (cmd, body)) in steps.into_iter().enumerate() {
                    match c.call(cmd, &body) {
                        Ok(r) if r.error == 0 => {
                            let ms = r.latency.as_secs_f64() * 1000.0;
                            let mut g = tally.lock().unwrap();
                            let t = &mut *g;
                            [&mut t.settings_save_ms, &mut t.settings_load_ms, &mut t.club_list_ms][k].push(ms);
                        }
                        Ok(r) => return tally.lock().unwrap().errors.push(format!("{name}: {cmd} {}", r.error)),
                        Err(e) => return tally.lock().unwrap().errors.push(format!("{name}: {cmd}: {e}")),
                    }
                }
            }
            if games || hut {
                while !go.load(Ordering::Relaxed) && !stop.load(Ordering::Relaxed) {
                    std::thread::sleep(Duration::from_millis(5));
                }
                let mut ok = true;
                if games {
                    if let Err(e) = games_phase(&mut c, i, n, &gids, &tally) {
                        tally.lock().unwrap().errors.push(format!("{name}: games: {e}"));
                        ok = false;
                    }
                }
                if ok && hut {
                    if let Err(e) = hut_phase(&mut c, i, hut_packs, &tally) {
                        tally.lock().unwrap().errors.push(format!("{name}: hut: {e}"));
                        ok = false;
                    }
                }
                if ok {
                    tally.lock().unwrap().work_done += 1;
                }
            }
            // Idle: a keepalive ping every `ping`, offset per client so they do not all fire at once.
            std::thread::sleep(ping.mul_f64((i % 97) as f64 / 97.0));
            while !stop.load(Ordering::Relaxed) {
                match c.call("UtilComponent.ping", &Struct::new()) {
                    Ok(r) => tally.lock().unwrap().ping_ms.push(r.latency.as_secs_f64() * 1000.0),
                    Err(e) => return tally.lock().unwrap().errors.push(format!("{name}: ping: {e}")),
                }
                let until = Instant::now() + ping;
                while !stop.load(Ordering::Relaxed) && Instant::now() < until {
                    std::thread::sleep(Duration::from_millis(50));
                }
            }
        }).map_err(|e| e.to_string())?);
    }
    barrier.wait();
    let burst_start = Instant::now();
    let signin_start = t0.elapsed();
    // Sign-ins finish (or fail) within 120 s; then the idle phase.
    let deadline = burst_start + Duration::from_secs(120);
    loop {
        let t = tally.lock().unwrap();
        if t.signed_in + t.errors.len() >= n || Instant::now() > deadline {
            break;
        }
        drop(t);
        std::thread::sleep(Duration::from_millis(20));
    }
    let signin_end = t0.elapsed();
    let (signin_errors, games_start) = (tally.lock().unwrap().errors.len(), t0.elapsed());
    let profile = pg.filter(|_| crate::pg::profiling());
    if let Some(pg) = profile {
        pg.sql("CREATE EXTENSION IF NOT EXISTS pg_stat_statements; SELECT pg_stat_statements_reset()")?;
    }
    if o.games || o.hut {
        go.store(true, Ordering::Relaxed);
        let deadline = Instant::now() + Duration::from_secs(120);
        loop {
            let t = tally.lock().unwrap();
            if t.work_done + t.errors.len() - signin_errors >= t.signed_in || Instant::now() > deadline {
                break;
            }
            drop(t);
            std::thread::sleep(Duration::from_millis(20));
        }
    }
    let games_end = t0.elapsed();
    if let Some(pg) = profile {
        // The games / HUT phase's statements, costliest first (exec and plan ms, calls, rows).
        let top = pg.sql("SELECT round((total_exec_time + total_plan_time)::numeric, 1) || '|' || round(total_exec_time::numeric, 1) || '|' \
            || round(total_plan_time::numeric, 1) || '|' || calls || '|' || rows || '|' || regexp_replace(query, '\\s+', ' ', 'g') \
            FROM pg_stat_statements ORDER BY total_exec_time + total_plan_time DESC LIMIT 60")?;
        let _ = fs::write(dir.join("pg-statements.txt"), format!("total_ms|exec_ms|plan_ms|calls|rows|query\n{top}\n"));
    }
    std::thread::sleep(o.idle);
    let run_end = t0.elapsed();
    stop.store(true, Ordering::Relaxed);
    for t in threads {
        let _ = t.join();
    }
    let samples = sampler.stop();
    let presence_posts = fake.calls("/api/server/presence").len() - presence_before;
    let startup = blaze.startup;
    drop(blaze);

    let mut t = tally.lock().unwrap();
    let burst = t.last_signin.map(|l| (l - burst_start).as_secs_f64()).unwrap_or(f64::NAN);
    let lines: Vec<String> = samples.iter().map(|s| format!(
        "{{\"t_ms\":{},\"cpu_ms\":{},\"ws\":{},\"private\":{},\"server_pct\":{:.1},\"others_pct\":{:.1}}}",
        s.at.as_millis(), s.cpu.as_millis(), s.working_set, s.private, s.server_pct, s.others_pct)).collect();
    let _ = fs::write(dir.join("samples.jsonl"), lines.join("\n") + "\n");
    let mb = |b: u64| round1(b as f64 / 1048576.0);
    let idle_sample = samples.iter().rev().find(|s| s.at < idle_end).copied().unwrap_or_default();
    let hut = o.hut.then(|| {
        let steps: serde_json::Map<String, Json> = t.hut_ms.iter_mut().map(|(k, v)| (k.to_string(), percentiles(v))).collect();
        json!({"done": t.hut_done, "seconds": round2((games_end - games_start).as_secs_f64()), "steps_ms": steps,
            "phase": metrics::window(&samples, games_start, games_end.max(games_start + Duration::from_millis(200)))})
    });
    let games = o.games.then(|| {
        let steps: serde_json::Map<String, Json> = t.games_ms.iter_mut().map(|(k, v)| (k.to_string(), percentiles(v))).collect();
        json!({"done": t.games_done, "seconds": round2((games_end - games_start).as_secs_f64()), "steps_ms": steps,
            "phase": metrics::window(&samples, games_start, games_end.max(games_start + Duration::from_millis(200)))})
    });
    Ok(json!({
        "games": games,
        "hut": hut,
        "clients": n,
        "startup_s": round2(startup.as_secs_f64()),
        "idle_working_set_mb": mb(idle_sample.working_set),
        "idle_private_mb": mb(idle_sample.private),
        "signed_in": t.signed_in,
        "errors": t.errors.len(),
        "error_examples": t.errors.iter().take(5).cloned().collect::<Vec<_>>(),
        "signin_burst_s": round2(burst),
        "signin_rate_per_s": round1(t.signed_in as f64 / burst),
        "signin_request_ms": percentiles(&mut t.signin_ms),
        "ping_ms": percentiles(&mut t.ping_ms),
        "settings_save_ms": percentiles(&mut t.settings_save_ms),
        "settings_load_ms": percentiles(&mut t.settings_load_ms),
        "club_list_ms": percentiles(&mut t.club_list_ms),
        "phase_idle_before": metrics::window(&samples, Duration::ZERO, idle_end),
        "phase_signin": metrics::window(&samples, signin_start, signin_end.max(signin_start + Duration::from_millis(200))),
        "phase_idle_with_clients": metrics::window(&samples, games_end, run_end),
        "whole_run": metrics::window(&samples, Duration::ZERO, run_end + Duration::from_secs(1)),
        "presence_posts": presence_posts,
    }))
}

/// Flattens nested numbers ("phase_signin.private_mb_peak": 12.3) for medians.
fn flatten(prefix: &str, v: &Json, out: &mut BTreeMap<String, f64>) {
    match v {
        Json::Number(n) => {
            out.insert(prefix.to_string(), n.as_f64().unwrap_or(f64::NAN));
        }
        Json::Object(m) => {
            for (k, x) in m {
                flatten(&if prefix.is_empty() { k.clone() } else { format!("{prefix}.{k}") }, x, out);
            }
        }
        _ => {}
    }
}

pub fn run(exe: &Path, out: &Path, o: &Options) -> Json {
    let fake = FakeMatch::start().expect("fake match server");
    let pg = if o.db {
        match Pg::start("bench") {
            Ok(p) => Some(p),
            Err(e) => {
                println!("bench: PostgreSQL did not start: {e}");
                return json!({"failed": e});
            }
        }
    } else {
        None
    };
    let mut results = serde_json::Map::new();
    let mut raw = Vec::new();
    for &n in &o.clients {
        let mut runs: Vec<BTreeMap<String, f64>> = Vec::new();
        for r in 0..o.runs {
            let dir = out.join(format!("run-{n}-{}", r + 1));
            println!("bench: {n} clients, run {}/{} ...", r + 1, o.runs);
            match one(exe, &dir, &fake, pg.as_ref(), n, o) {
                Ok(j) => {
                    println!("  startup {} s, sign-in {}/s ({} ok, {} errors), sign-in p99 {} ms, ping p99 {} ms, peak private {} MB, others' CPU {} %",
                        j["startup_s"], j["signin_rate_per_s"], j["signed_in"], j["errors"], j["signin_request_ms"]["p99"],
                        j["ping_ms"]["p99"], j["whole_run"]["private_mb_peak"], j["whole_run"]["others_cpu_pct_avg"]);
                    if o.games {
                        println!("  games: {} clients done in {} s, join p99 {} ms, search to game p50 {} ms", j["games"]["done"], j["games"]["seconds"],
                            j["games"]["steps_ms"]["join_game"]["p99"], j["games"]["steps_ms"]["search_to_game"]["p50"]);
                    }
                    if o.hut {
                        let step = |k: &str| &j["hut"]["steps_ms"][k]["p50"];
                        println!("  hut: {} clients done in {} s, p50 ms: login {} gamerSetInfo {} deckInfo {} starter pack {} store pack {} squadSave {} squadLoad {} ISSearch {}",
                            j["hut"]["done"], j["hut"]["seconds"], step("login"), step("gamer_set_info"), step("get_deck_info"), step("starter_pack"),
                            step("store_pack"), step("squad_save"), step("squad_load"), step("is_search"));
                    }
                    let _ = fs::write(dir.join("result.json"), serde_json::to_string_pretty(&j).unwrap());
                    let mut flat = BTreeMap::new();
                    flatten("", &j, &mut flat);
                    runs.push(flat);
                    raw.push(j);
                }
                Err(e) => {
                    println!("  run failed: {e}");
                    raw.push(json!({"clients": n, "failed": e}));
                }
            }
        }
        let mut median = serde_json::Map::new();
        if let Some(first) = runs.first() {
            for k in first.keys() {
                let mut v: Vec<f64> = runs.iter().filter_map(|r| r.get(k).copied()).filter(|x| x.is_finite()).collect();
                v.sort_by(|a, b| a.total_cmp(b));
                if !v.is_empty() {
                    median.insert(k.clone(), json!(v[v.len() / 2]));
                }
            }
        }
        median.insert("runs_ok".into(), json!(runs.len()));
        results.insert(n.to_string(), Json::Object(median));
    }
    json!({
        "params": {"clients": o.clients, "runs": o.runs, "idle_s": o.idle.as_secs(), "ping_ms": o.ping.as_millis() as u64,
            "settle_s": o.settle.as_secs(), "sample_ms": 100, "games": o.games, "relayed": o.relayed, "hut": o.hut, "hut_packs": o.hut_packs,
            "signin": "redirector getServerInstance, then preAuth, xboxLogin, postAuth, fetchClientConfig, userSettingsLoadAll, localizeStrings, updateNetworkInfo, ping",
            "server_config": if o.db {
                format!("database on ({}, emptied per run, {SEED_CLUBS} clubs seeded; after sign-in each client userSettingsSave, userSettingsLoad, findClubs), peer hosted, fake match server on loopback, no game server provider", crate::pg::IMAGE)
            } else {
                "database off (empty connection string), peer hosted, fake match server on loopback (presence every 5 s), no game server provider".to_string()
            }},
        "median": results,
        "runs": raw,
    })
}
