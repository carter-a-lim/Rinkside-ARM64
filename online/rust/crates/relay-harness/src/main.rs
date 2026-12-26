//! rinkside-relay-harness: black-box checks and benchmarks for the Zamboni game relay, run
//! against the C# ZamboniDedicated or rinkside-relay as a child process (network, CLI and the
//! managed stdin/stdout interface only). See documentation/workflows/testing-and-rigs.md.
//!
//!   rinkside-relay-harness conformance --exe <relay> [--only a,b] [--slow] [--out <dir>]
//!   rinkside-relay-harness bench --exe <relay> [--runs 3] [--seconds 20] [--matches 4] [--baseline <json>]
//!   rinkside-relay-harness machine
//!   rinkside-relay-harness play --server <ip:port> --seconds n   two players on a relay already running (play.rs)
//! Both take --hosted: the matches in `rinkside-relay --host` processes (bench: --hosts n of them, default 1), not one each.
//! Bench: --players 2,3,6 and --pump-ms 1 (how often a player looks for packets: higher costs this program less).
//! Both take --env K=V (repeatable), set for every relay started, e.g. NHL_DEDICATED_TICKCLOCK=1.

mod bench;
mod checks;
mod client;
mod harness;
mod http;
mod lobby;
mod machine;
mod observe;
mod play;
mod procstat;
mod relay;
mod wire;

use relay::Exe;
use serde_json::json;
use std::path::{Path, PathBuf};
use std::time::Instant;

fn arg(args: &[String], name: &str) -> Option<String> {
    args.iter().position(|a| a == name).and_then(|i| args.get(i + 1)).cloned()
}

/// The repo root (walking up to the folder with AGENTS.md), so output lands in <repo>/out.
fn repo_root() -> PathBuf {
    let mut d = std::env::current_dir().unwrap();
    loop {
        if d.join("AGENTS.md").exists() && d.join("tools").is_dir() {
            return d;
        }
        if !d.pop() {
            return std::env::current_dir().unwrap();
        }
    }
}

pub fn label_of(exe: &Path) -> String {
    let stem = exe.file_stem().and_then(|s| s.to_str()).unwrap_or("relay");
    if stem.eq_ignore_ascii_case("ZamboniDedicated") { "csharp".into() } else if stem.contains("rinkside-relay") { "rust".into() } else { stem.into() }
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let usage = "usage: rinkside-relay-harness conformance|bench|machine --exe <relay exe> [options]";
    let Some(cmd) = args.first().cloned() else {
        eprintln!("{usage}");
        std::process::exit(2);
    };
    if cmd == "machine" {
        println!("{}", serde_json::to_string_pretty(&machine::info(None)).unwrap());
        return;
    }
    if cmd == "play" {
        let Some(server) = arg(&args, "--server").and_then(|s| s.parse().ok()) else {
            eprintln!("play needs --server <ip:port>");
            std::process::exit(2);
        };
        std::process::exit(play::run(server, arg(&args, "--seconds").and_then(|s| s.parse().ok()).unwrap_or(10)));
    }
    let Some(exe) = arg(&args, "--exe").map(PathBuf::from) else {
        eprintln!("{usage}");
        std::process::exit(2);
    };
    let extra: Vec<(String, String)> = args.windows(2).filter(|w| w[0] == "--env").filter_map(|w| w[1].split_once('=')).map(|(k, v)| (k.to_string(), v.to_string())).collect();
    let _ = relay::EXTRA_ENV.set(extra);
    let exe = Exe { path: std::fs::canonicalize(&exe).unwrap_or_else(|_| panic!("no relay at {}", exe.display())) };
    relay::HOSTED.store(args.iter().any(|a| a == "--hosted"), std::sync::atomic::Ordering::Relaxed);
    let label = arg(&args, "--label").unwrap_or_else(|| label_of(&exe.path));
    let out_root = arg(&args, "--out").map(PathBuf::from).unwrap_or_else(|| repo_root().join("out").join("relay-harness"));
    let stamp = machine::utc_stamp();
    let code = match cmd.as_str() {
        "conformance" => conformance(&args, &exe, &out_root.join(format!("{label}-conformance-{stamp}"))),
        "bench" => bench::run(&args, &exe, &label, &out_root.join(format!("{label}-bench-{stamp}"))),
        _ => {
            eprintln!("{usage}");
            2
        }
    };
    std::process::exit(code);
}

fn conformance(args: &[String], exe: &Exe, out: &Path) -> i32 {
    std::fs::create_dir_all(out).unwrap();
    let only: Option<Vec<String>> = arg(args, "--only").map(|s| s.split(',').map(|x| x.to_string()).collect());
    let slow = args.iter().any(|a| a == "--slow") || only.is_some();
    let mut results = vec![];
    let mut failed = 0;
    let all = Instant::now();
    for c in checks::ALL {
        if only.as_ref().is_some_and(|o| !o.iter().any(|n| n == c.name)) || (c.slow && !slow) {
            continue;
        }
        println!("== {}", c.name);
        let mut t = harness::T::new(c.name, out.to_path_buf());
        let start = Instant::now();
        let r = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| (c.run)(&mut t, exe)));
        let error = match r {
            Ok(Ok(())) => None,
            Ok(Err(e)) => Some(e),
            Err(p) => Some(format!("panic: {}", p.downcast_ref::<String>().cloned().or_else(|| p.downcast_ref::<&str>().map(|s| s.to_string())).unwrap_or_default())),
        };
        t.save_logs();
        let secs = start.elapsed().as_secs_f64();
        println!("{} {} ({:.1} s, {} checks passed)", if error.is_none() { "PASS" } else { "FAIL" }, c.name, secs, t.passed.len());
        if let Some(e) = &error {
            println!("     {e}");
            failed += 1;
        }
        results.push(json!({"check": c.name, "pass": error.is_none(), "error": error, "seconds": (secs * 10.0).round() / 10.0, "passed": t.passed}));
    }
    let report = json!({
        "relay": exe.path.file_name().and_then(|n| n.to_str()),
        "machine": machine::info(Some(&exe.path)),
        "seconds": all.elapsed().as_secs(),
        "failed": failed,
        "checks": results,
    });
    std::fs::write(out.join("conformance.json"), serde_json::to_string_pretty(&report).unwrap()).unwrap();
    let _ = std::fs::remove_dir_all(out.join("scratch"));
    println!("{} of {} checks passed; report {}", results.len() - failed, results.len(), out.join("conformance.json").display());
    if failed == 0 { 0 } else { 1 }
}
