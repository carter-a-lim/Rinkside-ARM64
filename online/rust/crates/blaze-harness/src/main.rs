//! rinkside-blaze-harness: drives a Blaze server from outside, as games and the match server see
//! it, so the C# server and its Rust port can be held to the same checks and numbers.
//!
//!   conformance [--blaze <exe>] [--out <dir>] [--db]
//!   gameservers [--blaze <exe>] [--out <dir>]   only conformance's game server checks (gameservers.rs)
//!   midmatch    [--blaze <exe>] [--out <dir>]   joining, leaving and rejoining a match in progress, 12 players (midmatch.rs)
//!   hutpacks    [--blaze <exe>] [--out <dir>]   only the HUT pack checks: buying, and the odds over 1,500 packs (hutchecks.rs)
//!   hutcards    [--blaze <exe>] [--out <dir>]   only the HUT coach and Change Team cards (hutchecks.rs)
//!   hutmarket   [--blaze <exe>] [--out <dir>]   only the HUT auction house and the opponents of Single Player, under a minute (hutchecks.rs)
//!   hutreset    [--blaze <exe>] [--out <dir>]   only the reset of every HUT club at a server start, under a minute (hutchecks.rs)
//!   hutawards   [--blaze <exe>] [--out <dir>]   only the coins of finished HUT games, offline and online (hutchecks.rs)
//!   bench       [--blaze <exe>] [--out <dir>] [--clients 50,200,500] [--runs 3] [--idle-secs 30] [--ping-ms 2000] [--games] [--hut] [--db]
//!               --dedicated: the same on rinkside-relay, as production runs its games
//!               --relayed: --games with every game on a relay (the provider in Blaze's process, ZamboniTopology Relayed)
//!               --games: after sign-in, pairs create and join lobbies, start and leave them, then all search
//!               for a Versus match at once (bench.rs games_phase)
//!               --hut [--hut-packs 3]: with --db, each client names a HUT club, opens the starter pack and N store
//!               packs, saves and loads a squad and searches the auctions (bench.rs hut_phase)
//!   baseline    as bench, then writes baselines/<impl>-<date>-provisional.json (--impl csharp, --final drops "-provisional")
//!   dbcompat    --blaze <A> --blaze2 <B> [--out <dir>]: a database made by A opened by B and the reverse
//!   results     [--blaze <exe>] [--out <dir>]   only conformance's result path checks (resultchecks.rs)
//!   eashlstats  [--blaze <exe>] [--blaze2 <exe>] [--data <dump.sql>] [--out <dir>]: the EASHL stats query: PostgreSQL's memory after every
//!               group, position, board and card, and with --blaze2 the same answers from both (statsquery.rs)
//!   dbpool      [--blaze <exe>] [--out <dir>]: PostgreSQL connections open in a rush and close after it, under a minute (dbpool.rs)
//!   hutsite     --match <rinkside-match> [--blaze <exe>] [--out <dir>] [--hold <s>]: the website's HUT page, its bids, packs and
//!               listings against the game's, with a real match server (hutsite.rs)
//!   hutlineup   the same, for the lineup changed on the website and in the game (hutsite_lineup.rs)
//!   leaders     --match <rinkside-match> [--blaze <exe>] [--out <dir>] [--hold <s>]: the leaderboards by week, month and all
//!               time and the leaders' names, with a real match server (leaders.rs)
//!   peer        --match <rinkside-match> [--blaze <exe>] [--out <dir>]: which matches are peer hosted, by the players' regions
//!               and pings, with a real match server and its tunnel, about a minute (peer.rs)
//!   hold        --redirector <ip:port> --name <tag> --xuid <n> --until <file>: two players in a match on a server already
//!               running, until the file exists (hold.rs; tools/deploy/test/switch.sh)
//!   queuecompat --blaze <A> --blaze2 <B> [--out <dir>]: a result queue folder left by A drained by B and the reverse
//!
//! Output goes to out/blaze-harness/<command>-<time>/ under the repo root. Localhost only; the
//! server runs with the database off, or with `--db` on a throwaway PostgreSQL container (pg.rs).
//! See documentation/workflows/testing-and-rigs.md.

// Everything runs on Windows and Linux: blaze.rs has each OS's process control, metrics.rs its measurements.
mod bench;
mod blaze;
mod client;
mod conformance;
mod dbchecks;
mod dbpool;
mod eashl;
mod fakematch;
mod gameservers;
mod hold;
mod hutchecks;
mod hutsite;
mod hutsite_lineup;
mod leaders;
mod lobby;
mod metrics;
mod midmatch;
mod peer;
mod pg;
mod proto;
mod resultchecks;
mod statsquery;

use std::path::{Path, PathBuf};
use std::time::{SystemTime, UNIX_EPOCH};
use std::time::Duration;

use serde_json::json;

fn arg(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned()
}

/// UTC (date, date-time) without a date crate: days since 1970 to a civil date (H. Hinnant).
fn now() -> (String, String) {
    let secs = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i64;
    let (days, rem) = (secs.div_euclid(86400), secs.rem_euclid(86400));
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + (m <= 2) as i64;
    let date = format!("{y:04}-{m:02}-{d:02}");
    (date.clone(), format!("{date}T{:02}{:02}{:02}Z", rem / 3600, rem % 3600 / 60, rem % 60))
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let cmd = args.get(1).cloned().unwrap_or_default();
    if cmd == "hold" {
        let (Some(at), Some(until)) = (arg(&args, "--redirector").and_then(|s| s.parse().ok()), arg(&args, "--until")) else {
            eprintln!("hold needs --redirector <ip:port> and --until <file>");
            std::process::exit(2);
        };
        let xuid = arg(&args, "--xuid").and_then(|s| s.parse().ok()).unwrap_or(7001);
        if let Err(e) = hold::run(at, &arg(&args, "--name").unwrap_or("hold".into()), xuid, Path::new(&until)) {
            println!("hold: FAILED: {e}");
            std::process::exit(1);
        }
        return;
    }
    let manifest = PathBuf::from(env!("CARGO_MANIFEST_DIR"));
    let repo = manifest.join("../../../..").canonicalize().expect("repo root");
    let exe = match blaze::find_exe(arg(&args, "--blaze").as_deref(), &repo) {
        Ok(e) => e,
        Err(e) => {
            eprintln!("{e}");
            std::process::exit(2);
        }
    };
    let (date, stamp) = now();
    let out = arg(&args, "--out").map(PathBuf::from).unwrap_or_else(|| repo.join("out/blaze-harness").join(format!("{cmd}-{stamp}")));
    std::fs::create_dir_all(&out).expect("output folder");
    // Absolute: the servers run from folders under it and are given paths in it (a relative --out
    // broke the node link, drain, redirect and queue checks). Not canonicalize: no \\?\ in configs.
    let out = std::path::absolute(&out).expect("output folder");
    let write = |name: &str, v: &serde_json::Value| {
        let p = out.join(name);
        std::fs::write(&p, serde_json::to_string_pretty(v).unwrap() + "\n").expect("write result");
        println!("wrote {}", p.display());
    };
    let exe_dir = exe.parent().unwrap_or(Path::new("."));
    println!("Blaze under test: {}", exe.file_name().unwrap().to_string_lossy());
    match cmd.as_str() {
        "conformance" | "gameservers" | "results" | "midmatch" | "hutpacks" | "hutawards" | "hutcards" | "hutmarket" | "hutreset" => {
            let r = match cmd.as_str() {
                "conformance" => conformance::run(&exe, &out, args.iter().any(|a| a == "--db")),
                "results" => resultchecks::only(&exe, &out),
                "midmatch" => midmatch::only(&exe, &out),
                "hutpacks" => hutchecks::packs_only(&exe, &out),
                "hutawards" => hutchecks::awards_only(&exe, &out),
                "hutcards" => hutchecks::cards_only(&exe, &out),
                "hutmarket" => hutchecks::market_only(&exe, &out),
                "hutreset" => hutchecks::reset_only(&exe, &out),
                _ => gameservers::only(&exe, &out),
            };
            println!("conformance: {} passed, {} failed ({} s)", r["passed"], r["failed"], r["seconds"]);
            write("conformance.json", &r);
            std::process::exit(if r["failed"] == 0 { 0 } else { 1 });
        }
        "leaders" | "peer" | "hutsite" | "hutlineup" => {
            let Some(server) = arg(&args, "--match").and_then(|p| std::path::absolute(p).ok()).filter(|p| p.is_file()) else {
                eprintln!("{cmd} needs --match <rinkside-match>");
                std::process::exit(2);
            };
            let hold = arg(&args, "--hold").and_then(|s| s.parse().ok()).unwrap_or(0);
            let r = match cmd.as_str() {
                "peer" => peer::run(&exe, &server, &out),
                "hutsite" | "hutlineup" => hutsite::run(&exe, &server, &out, hold, cmd == "hutlineup"),
                _ => leaders::run(&exe, &server, &out, hold),
            };
            println!("{cmd}: {} passed, {} failed ({} s)", r["passed"], r["failed"], r["seconds"]);
            write(&format!("{cmd}.json"), &r);
            std::process::exit(if r["failed"] == 0 { 0 } else { 1 });
        }
        "dbpool" => {
            let r = dbpool::run(&exe, &out);
            println!("dbpool: {} passed, {} failed ({} s)", r["passed"], r["failed"], r["seconds"]);
            write("dbpool.json", &r);
            std::process::exit(if r["failed"] == 0 { 0 } else { 1 });
        }
        "eashlstats" => {
            let other = arg(&args, "--blaze2").map(|p| blaze::find_exe(Some(&p), &repo).unwrap_or_else(|e| {
                eprintln!("{e}");
                std::process::exit(2);
            }));
            let r = statsquery::run(&exe, other.as_deref(), arg(&args, "--data").as_deref().map(Path::new), &out);
            println!("eashlstats: {} passed, {} failed ({} s)", r["passed"], r["failed"], r["seconds"]);
            write("eashlstats.json", &r);
            std::process::exit(if r["failed"] == 0 { 0 } else { 1 });
        }
        "dbcompat" | "queuecompat" => {
            let other = match blaze::find_exe(arg(&args, "--blaze2").as_deref(), &repo) {
                Ok(e) if arg(&args, "--blaze2").is_some() => e,
                _ => {
                    eprintln!("{cmd} needs --blaze <exe> and --blaze2 <exe>");
                    std::process::exit(2);
                }
            };
            let r = if cmd == "dbcompat" { dbchecks::compat(&exe, &other, &out) } else { resultchecks::compat(&exe, &other, &out) };
            println!("{cmd}: {} passed, {} failed ({} s)", r["passed"], r["failed"], r["seconds"]);
            write(&format!("{cmd}.json"), &r);
            std::process::exit(if r["failed"] == 0 { 0 } else { 1 });
        }
        "bench" | "baseline" => {
            let num = |n: &str, d: u64| arg(&args, n).and_then(|v| v.parse().ok()).unwrap_or(d);
            let o = bench::Options {
                clients: arg(&args, "--clients").unwrap_or("50,200,500".into()).split(',').filter_map(|s| s.trim().parse().ok()).collect(),
                runs: num("--runs", 3) as usize,
                idle: Duration::from_secs(num("--idle-secs", 30)),
                ping: Duration::from_millis(num("--ping-ms", 2000)),
                settle: Duration::from_secs(3),
                db: args.iter().any(|a| a == "--db"),
                games: args.iter().any(|a| ["--games", "--relayed", "--dedicated"].contains(&a.as_str())),
                relayed: args.iter().any(|a| a == "--relayed" || a == "--dedicated"),
                dedicated: args.iter().any(|a| a == "--dedicated"),
                hut: args.iter().any(|a| a == "--hut"),
                hut_packs: num("--hut-packs", 3) as usize,
            };
            if o.hut && !o.db {
                eprintln!("--hut needs --db");
                std::process::exit(2);
            }
            let machine = metrics::machine(&repo, exe_dir);
            let r = bench::run(&exe, &out, &o);
            let imp = arg(&args, "--impl").unwrap_or("csharp".into());
            let provisional = !args.iter().any(|a| a == "--final");
            let doc = json!({
                "impl": imp,
                "date": date,
                "provisional": provisional,
                "provisional_why": if provisional { "measured while other builds and tests ran on the machine: see others_cpu_pct_* (CPU other processes used during each phase); rerun on a quiet machine with --final" } else { "" },
                "command": format!("cargo run --release -p rinkside-blaze-harness -- baseline --impl {imp}"),
                "machine": machine,
                "params": r["params"],
                // "impl" and "results" as match-harness reports: `rinkside-match-harness compare A B` diffs two baselines.
                "results": r["median"],
                "runs": r["runs"],
            });
            write("bench.json", &doc);
            if cmd == "baseline" {
                let name = format!("{imp}-{date}{}.json", if provisional { "-provisional" } else { "" });
                let p = manifest.join("baselines").join(name);
                std::fs::create_dir_all(p.parent().unwrap()).expect("baselines folder");
                std::fs::write(&p, serde_json::to_string_pretty(&doc).unwrap() + "\n").expect("write baseline");
                println!("wrote {}", p.display());
            }
        }
        _ => {
            eprintln!("usage: rinkside-blaze-harness conformance|results|hutpacks|hutawards|hutcards|hutmarket|hutreset|bench|baseline|dbcompat|queuecompat|eashlstats|dbpool|leaders|peer|hutsite|hutlineup [--blaze <exe>] [--blaze2 <exe>] [--db] [--games] [--hut] [--hut-packs 3] [--out <dir>] [--clients 50,200,500] [--runs 3] [--idle-secs 30] [--ping-ms 2000] [--impl csharp] [--final]");
            std::process::exit(2);
        }
    }
}
