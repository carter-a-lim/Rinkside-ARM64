//! Drives the launcher's updater (`updater::run_update`) and Setup's download
//! (`http::download_resuming`) against a server, for tools/e2e/update_resume_test.ps1.
//! Prints one JSON report: what each returned, the files' SHA-256 and the progress the bar
//! showed (sampled every 20 ms).
//!
//!   update_resume <server> <app dir> <zip path on server> <zip out file> [install dir]

use rinkside_core::{http, updater};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

fn main() {
    let a: Vec<String> = std::env::args().collect();
    let (server, app_dir, zip_path, zip_out) = (&a[1], std::path::PathBuf::from(&a[2]), &a[3], &a[4]);
    let install = a.get(5).map(std::path::PathBuf::from);
    std::fs::create_dir_all(&app_dir).unwrap();

    let progress = Arc::new(AtomicU32::new(0));
    let stop = Arc::new(AtomicBool::new(false));
    let sampler = {
        let (progress, stop) = (Arc::clone(&progress), Arc::clone(&stop));
        std::thread::spawn(move || {
            let mut samples = Vec::new();
            let t0 = Instant::now();
            loop {
                let done = stop.load(Ordering::Relaxed);
                let p = progress.load(Ordering::Relaxed);
                if samples.last().map(|&(_, q)| q != p).unwrap_or(true) {
                    samples.push((t0.elapsed().as_millis() as u64, p));
                }
                if done {
                    return samples;
                }
                std::thread::sleep(Duration::from_millis(20));
            }
        })
    };
    let t0 = Instant::now();
    let update = updater::run_update(server, &app_dir, install.as_deref(), app_dir.join("hashes.json"), &progress, "");
    let update_secs = t0.elapsed().as_secs_f32();
    stop.store(true, Ordering::Relaxed);
    let samples = sampler.join().unwrap();

    let t1 = Instant::now();
    let mut file = std::fs::File::create(zip_out).unwrap();
    let mut setup_progress = Vec::<u64>::new();
    let zip = http::download_resuming(
        server,
        zip_path,
        "",
        &mut file,
        &mut |done, total| {
            if total > 0 {
                let p = done.min(total) * 900 / total;
                if setup_progress.last() != Some(&p) {
                    setup_progress.push(p);
                }
            }
        },
        &|| false,
    );
    drop(file);
    let files: Vec<serde_json::Value> = walk(&app_dir)
        .into_iter()
        .map(|p| {
            serde_json::json!({
                "path": p.strip_prefix(&app_dir).unwrap().to_string_lossy().replace('\\', "/"),
                "sha256": rinkside_core::sha256_file(&p).unwrap_or_default(),
            })
        })
        .collect();
    let report = serde_json::json!({
        "update": match &update { Ok(r) => serde_json::json!({"ok": true, "version": r.version, "changed": r.changed}),
                                  Err(e) => serde_json::json!({"ok": false, "error": e}) },
        "update_secs": update_secs,
        "progress_samples": samples,
        "files": files,
        "setup": {"status": zip.status, "error": zip.error, "secs": t1.elapsed().as_secs_f32(),
                  "sha256": rinkside_core::sha256_file(std::path::Path::new(zip_out)).unwrap_or_default(),
                  "progress_steps": setup_progress.len(), "progress_last": setup_progress.last()},
    });
    println!("{}", serde_json::to_string_pretty(&report).unwrap());
}

fn walk(dir: &std::path::Path) -> Vec<std::path::PathBuf> {
    let mut out = Vec::new();
    for e in std::fs::read_dir(dir).into_iter().flatten().flatten() {
        let p = e.path();
        if p.is_dir() {
            out.extend(walk(&p));
        } else if p.file_name().map(|n| n != "hashes.json").unwrap_or(false) {
            out.push(p);
        }
    }
    out.sort();
    out
}
