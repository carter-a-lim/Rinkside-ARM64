//! Automatic updates. The server lists the current release in a manifest
//! (tools/deploy/publish_update.ps1): `/updates/manifest.json` for Windows x64,
//! `/updates/arm64/manifest.json` for Windows ARM64, `/updates/linux/manifest.json`
//! for Linux and `/updates/macos/manifest.json` for macOS. The launcher downloads
//! the files whose SHA-256 differs from its own (gzip over HTTPS), checks them,
//! and swaps them in: its own files beside it (the launcher itself included:
//! renamed to .old while it runs, then restarted), and the game files of the
//! payload into the install folder ("install" in the manifest).

use serde_json::{json, Map, Value};
use sha2::{Digest, Sha256};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};

use crate::http;
use crate::join_rel;
use crate::paths;

/// Whether this build may install the server's releases. Every platform has its
/// own channel (`channel()`): Windows x64 `/updates`, Windows ARM64
/// `/updates/arm64`, Linux `/updates/linux` and macOS `/updates/macos`. The ARM64
/// channel carries the ARM64 game program and runtime, so an ARM64 launcher never
/// pulls the x64 payload of the Windows channel.
pub const SERVER_UPDATES: bool = true;

/// Shown by a build with no server update channel.
pub const NO_SERVER_UPDATES: &str = "This is the ARM64 build: download a newer RinkSide ARM64 release zip to update.";

/// The server folder this system's releases are published in.
pub fn channel() -> &'static str {
    if cfg!(target_os = "macos") {
        "/updates/macos"
    } else if cfg!(all(windows, target_arch = "aarch64")) {
        "/updates/arm64"
    } else if cfg!(windows) {
        "/updates"
    } else {
        "/updates/linux"
    }
}

#[derive(Clone, Debug, Default)]
pub struct UpdateResult {
    /// The release now installed.
    pub version: String,
    /// Files replaced.
    pub changed: usize,
    /// The launcher itself was replaced: start the new one and quit.
    pub restart: bool,
}

/// The launcher's name before it became RinkSide.exe. Updates still carry it so
/// those launchers update themselves; it then hands over to RinkSide.exe.
pub const LEGACY_LAUNCHER: &str = "NHL Legacy Online.exe";

/// SHA-256 of files, cached by size and modification time (hashing the 100+ MB
/// game program on every start would be slow).
struct HashCache {
    file: PathBuf,
    cache: Map<String, Value>,
}

impl HashCache {
    fn open(file: PathBuf) -> Self {
        let cache = std::fs::read(&file)
            .ok()
            .and_then(|b| serde_json::from_slice::<Value>(&b).ok())
            .and_then(|v| v.as_object().cloned())
            .unwrap_or_default();
        Self { file, cache }
    }

    fn sha(&mut self, p: &Path) -> String {
        let Ok(meta) = std::fs::metadata(p) else { return String::new() };
        let key = p.to_string_lossy().into_owned();
        if let Some(hit) = self.cache.get(&key) {
            if hit["size"].as_u64() == Some(meta.len()) && hit["time"].as_str() == Some(stamp(&meta).as_str()) {
                return hit["sha"].as_str().unwrap_or("").to_string();
            }
        }
        let Ok(sha) = crate::sha256_file(p) else { return String::new() };
        self.seed(p, &sha);
        sha
    }

    /// Records the SHA-256 of a file just written (checked as it arrived), so
    /// the next start doesn't hash it again.
    fn seed(&mut self, p: &Path, sha: &str) {
        if let Ok(meta) = std::fs::metadata(p) {
            let entry = json!({"size": meta.len(), "time": stamp(&meta), "sha": sha});
            self.cache.insert(p.to_string_lossy().into_owned(), entry);
        }
    }
}

fn stamp(meta: &std::fs::Metadata) -> String {
    meta.modified()
        .ok()
        .and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok())
        .map(|d| d.as_nanos().to_string())
        .unwrap_or_default()
}

impl Drop for HashCache {
    fn drop(&mut self) {
        let _ = std::fs::write(&self.file, Value::Object(std::mem::take(&mut self.cache)).to_string());
    }
}

fn with_suffix(p: &Path, suffix: &str) -> PathBuf {
    let mut s = p.as_os_str().to_owned();
    s.push(suffix);
    PathBuf::from(s)
}

/// Moves `from` over `to`. Windows can't overwrite a running program but can
/// rename it, so the caller renames the launcher away first.
fn replace(from: &Path, to: &Path) -> std::io::Result<()> {
    match std::fs::rename(from, to) {
        Ok(()) => Ok(()),
        Err(_) => {
            std::fs::copy(from, to)?;
            // `to` is in place: a .new left behind is removed by the next update.
            let _ = std::fs::remove_file(from);
            Ok(())
        }
    }
}

/// Downloads `path` into `file`, hashing it on the way (the game program is
/// 100+ MB): its SHA-256, or what went wrong. A dropped or stalled connection
/// resumes where it stopped (http::download_resuming). `progress(bytes)` as it arrives.
fn download(server: &str, path: &str, token: &str, file: &Path, progress: &mut dyn FnMut(u64)) -> Result<String, String> {
    let file = std::fs::File::create(file).map_err(|_| "can't write it".to_string())?;
    let mut out = Hashing { file, hasher: Sha256::new() };
    let d = http::download_resuming(server, path, token, &mut out, &mut |done, _| progress(done), &|| false);
    if d.ok() {
        Ok(crate::hex(&out.hasher.finalize()))
    } else {
        Err(d.error)
    }
}

struct Hashing {
    file: std::fs::File,
    hasher: Sha256,
}

impl Write for Hashing {
    fn write(&mut self, buf: &[u8]) -> std::io::Result<usize> {
        let n = self.file.write(buf)?;
        self.hasher.update(&buf[..n]);
        Ok(n)
    }

    fn flush(&mut self) -> std::io::Result<()> {
        self.file.flush()
    }
}

impl http::Sink for Hashing {
    /// The server couldn't continue: the file and its hash start over.
    fn restart(&mut self) -> std::io::Result<()> {
        self.hasher = Sha256::new();
        http::Sink::restart(&mut self.file)
    }
}

/// Programs and scripts a Linux release carries need the executable bit; the
/// download doesn't keep it.
#[cfg(unix)]
fn mark_executable(p: &Path) {
    use std::os::unix::fs::PermissionsExt;
    let program = p.extension().is_none()
        || p.extension().map(|e| e == "sh" || e == "AppImage").unwrap_or(false);
    if program {
        let _ = std::fs::set_permissions(p, std::fs::Permissions::from_mode(0o755));
    }
}

#[cfg(not(unix))]
fn mark_executable(_p: &Path) {}

/// Release compatibility check for a locally signed Mac bundle.
#[cfg(target_os = "macos")]
pub fn check_mac_release(server: &str, app_dir: &Path) -> Result<UpdateResult, String> {
    let version = release_version(app_dir);
    let reply = http::get(server, &format!("/api/release?version={version}&platform=macos"));
    if !reply.ok() { return Err("Cannot check the RinkSide release".into()); }
    let latest = reply.str("latest");
    if latest.is_empty() { return Err("Missing RinkSide release information".into()); }
    Ok(UpdateResult { version: latest, ..Default::default() })
}

/// Brings the launcher folder (`app_dir`) and the game install (`install`, may
/// be None) up to the server's release. `progress` is updated in thousandths.
pub fn run_update(
    server: &str,
    app_dir: &Path,
    install: Option<&Path>,
    cache_file: PathBuf,
    progress: &AtomicU32,
    token: &str,
) -> Result<UpdateResult, String> {
    if !SERVER_UPDATES {
        return Err(NO_SERVER_UPDATES.into());
    }
    run_update_channel(server, app_dir, install, cache_file, progress, token)
}

/// The server channel's update (`run_update` behind the port guard).
fn run_update_channel(
    server: &str,
    app_dir: &Path,
    install: Option<&Path>,
    cache_file: PathBuf,
    progress: &AtomicU32,
    token: &str,
) -> Result<UpdateResult, String> {
    // The account's token ("" signed out): the staging server serves devs only.
    let get = |path: &str| http::request("GET", server, path, http::Body::None, token);
    let mut r = UpdateResult::default();
    let m = get(&format!("{}/manifest.json", channel()));
    if m.status == 404 {
        return Ok(r); // the server publishes no updates for this system
    }
    if !m.ok() || !m.body.is_object() {
        return Err(if m.error.is_empty() { "no update information".into() } else { m.error });
    }
    r.version = m.body["version"].as_str().unwrap_or("").to_string();
    let files = m.body["files"].as_array().cloned().unwrap_or_default();
    let mut hashes = HashCache::open(cache_file);
    let self_path = paths::self_path();
    let self_canonical = std::fs::canonicalize(&self_path).unwrap_or(self_path.clone());
    let self_is_legacy = self_path.file_name().map(|n| n == LEGACY_LAUNCHER).unwrap_or(false);

    // The Visual C++ runtime the payload carries is only for PCs without a recent one.
    let skip_vc = system_vc_runtime();

    // 1. Download what differs, next to its target as <name>.new, checked.
    let mut staged: Vec<(PathBuf, PathBuf, &str)> = Vec::new();
    // The bar moves by bytes (the manifest's sizes), so it keeps moving through the game
    // program (140 MB, 10th of 15 files) instead of sitting at 60% until it's in.
    let size = |f: &Value| f["size"].as_u64().unwrap_or(0).max(1);
    let all: u64 = files.iter().map(size).sum::<u64>().max(1);
    let mut before = 0u64;
    for f in &files {
        let start = before;
        before += size(f);
        progress.fetch_max((start * 1000 / all) as u32, Ordering::Relaxed);
        let rel = f["path"].as_str().unwrap_or("");
        let sha = f["sha256"].as_str().unwrap_or("");
        if rel == LEGACY_LAUNCHER && !self_is_legacy {
            continue;
        }
        if skip_vc && is_vc_runtime(rel) {
            continue;
        }
        let Some(target) = join_rel(app_dir, rel) else { continue };
        if hashes.sha(&target) == sha {
            let _ = std::fs::remove_file(with_suffix(&target, ".new"));
            continue;
        }
        let staged_file = with_suffix(&target, ".new");
        // A download an earlier start finished but couldn't swap in (the game
        // was running) is used again; a partial or outdated one is replaced.
        if crate::sha256_file(&staged_file).ok().as_deref() != Some(sha) {
            if let Some(parent) = staged_file.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            let path = format!("{}/{}", channel(), http::url_path(&format!("{}/{rel}", r.version)));
            let this = size(f);
            let got = download(server, &path, token, &staged_file, &mut |done| {
                // fetch_max: a restart (a server that ignored the range) doesn't move the bar back.
                progress.fetch_max(((start + done.min(this)) * 1000 / all) as u32, Ordering::Relaxed);
            });
            if got.as_deref() != Ok(sha) {
                let _ = std::fs::remove_file(&staged_file);
                return Err(match got {
                    Ok(_) => format!("{rel} arrived damaged; try again"),
                    Err(e) => format!("downloading {rel}: {e}"),
                });
            }
        }
        mark_executable(&staged_file);
        staged.push((staged_file, target, sha));
    }

    // 2. The game program and its runtime: payload -> install folder, before
    // anything beside the launcher is swapped. When the game holds them this
    // fails with nothing swapped, so payload/manifest.toml (the version the
    // launcher reports online) still names the release the install has.
    if let (Some(install), Some(map)) = (install, m.body["install"].as_object()) {
        for (from_rel, to_rel) in map {
            let to_rel = to_rel.as_str().unwrap_or("");
            if skip_vc && is_vc_runtime(from_rel) {
                continue;
            }
            let (Some(from), Some(to)) = (join_rel(app_dir, from_rel), join_rel(install, to_rel)) else { continue };
            // The payload file just downloaded, else the one in place.
            let (from, sha) = match staged.iter().find(|(_, target, _)| *target == from) {
                Some((new, _, sha)) => (new.clone(), sha.to_string()),
                None if from.is_file() => {
                    let sha = hashes.sha(&from);
                    (from, sha)
                }
                None => continue,
            };
            if sha == hashes.sha(&to) {
                continue;
            }
            let tmp = with_suffix(&to, ".new");
            let copied = std::fs::copy(&from, &tmp).is_ok() && replace(&tmp, &to).is_ok();
            if !copied {
                let _ = std::fs::remove_file(&tmp);
                return Err(format!("can't update the game's {to_rel} (close the game and try again)"));
            }
            hashes.seed(&to, &sha);
            r.changed += 1;
        }
    }

    // 3. Swap them in. A running program (this launcher) is renamed, not
    // overwritten. payload/manifest.toml names the release: it goes last.
    staged.sort_by_key(|(_, to, _)| to.ends_with("payload/manifest.toml"));
    for (from, to, sha) in &staged {
        let is_self = std::fs::canonicalize(to).unwrap_or(to.clone()) == self_canonical;
        if is_self {
            let _ = std::fs::rename(to, with_suffix(to, ".old"));
        }
        if replace(from, to).is_err() {
            if is_self {
                // Not left without a launcher.
                let _ = std::fs::rename(with_suffix(to, ".old"), to);
            }
            return Err(format!(
                "can't replace {} (close the game and try again)",
                to.file_name().unwrap_or_default().to_string_lossy()
            ));
        }
        r.restart |= is_self;
        hashes.seed(to, sha);
        r.changed += 1;
    }
    progress.store(1000, Ordering::Relaxed);
    Ok(r)
}

/// The Visual C++ runtime DLLs the game and rexruntime.dll import. A release publishes them
/// apart from its files (the manifest's "vc_runtime", tools/deploy/publish_update.ps1), so
/// no update (old launchers included) downloads them and the setup zip leaves them out; only
/// `ensure_vc_runtime` downloads them, into the game folder before Play, on a PC without a
/// recent runtime.
pub const VC_RUNTIME: &[&str] = &["msvcp140.dll", "msvcp140_atomic_wait.dll", "vcruntime140.dll", "vcruntime140_1.dll"];

/// The oldest runtime the game runs on: the MSVC toolset it is built with (14.44, VS 2022
/// 17.14). A program built with a newer toolset than the runtime it finds isn't supported.
/// Raise it when the game's build moves to a newer toolset.
const VC_RUNTIME_MIN: [u32; 2] = [14, 44];

/// Whether Windows already has the runtime the game needs: all four DLLs in System32 at
/// `VC_RUNTIME_MIN` or newer. Always true off Windows (Wine and Proton bring their own).
/// RINKSIDE_SYSTEM32 names another folder to look in (tests: a PC without the runtime).
pub fn system_vc_runtime() -> bool {
    if !cfg!(windows) {
        return true;
    }
    let system32 = match (std::env::var_os("RINKSIDE_SYSTEM32"), std::env::var_os("SystemRoot")) {
        (Some(dir), _) if !dir.is_empty() => PathBuf::from(dir),
        (_, Some(root)) => PathBuf::from(root).join("System32"),
        _ => return false,
    };
    VC_RUNTIME.iter().all(|dll| {
        crate::launcher_log::file_version_parts(&system32.join(dll))
            .map(|v| [v[0], v[1]] >= VC_RUNTIME_MIN)
            .unwrap_or(false)
    })
}

fn is_vc_runtime(rel: &str) -> bool {
    let name = rel.rsplit(['/', '\\']).next().unwrap_or("");
    VC_RUNTIME.iter().any(|d| d.eq_ignore_ascii_case(name))
}

/// Before Play: when Windows has no recent Visual C++ runtime and the game folder has no
/// copy of its own, downloads the release's into the game folder. The number of DLLs
/// downloaded (0 when none were needed, or the release carries none).
pub fn ensure_vc_runtime(server: &str, install: &Path, token: &str) -> Result<usize, String> {
    if cfg!(target_os = "macos") || !SERVER_UPDATES { return Ok(0); }
    if system_vc_runtime() || VC_RUNTIME.iter().all(|d| install.join(d).is_file()) {
        return Ok(0);
    }
    let m = http::request("GET", server, &format!("{}/manifest.json", channel()), http::Body::None, token);
    if !m.ok() || !m.body.is_object() {
        return Err(if m.error.is_empty() { "no update information".into() } else { m.error });
    }
    let version = m.body["version"].as_str().unwrap_or("").to_string();
    let mut got = 0;
    for f in m.body["vc_runtime"].as_array().cloned().unwrap_or_default() {
        let rel = f["path"].as_str().unwrap_or("");
        let sha = f["sha256"].as_str().unwrap_or("");
        if !rel.starts_with("payload/") || !is_vc_runtime(rel) {
            continue;
        }
        let to = install.join(rel.rsplit('/').next().unwrap_or(""));
        if crate::sha256_file(&to).ok().as_deref() == Some(sha) {
            continue;
        }
        let tmp = with_suffix(&to, ".new");
        let path = format!("{}/{}", channel(), http::url_path(&format!("{version}/{rel}")));
        let d = download(server, &path, token, &tmp, &mut |_| {});
        if d.as_deref() != Ok(sha) || replace(&tmp, &to).is_err() {
            let _ = std::fs::remove_file(&tmp);
            return Err(match d {
                Err(e) => format!("downloading {rel}: {e}"),
                Ok(_) => format!("{rel} arrived damaged; try again"),
            });
        }
        got += 1;
    }
    Ok(got)
}

/// Removes what a previous self-update left behind (the old launcher, and the
/// launcher under its old name).
pub fn clean_old_files(dir: &Path) {
    if let Ok(entries) = std::fs::read_dir(dir) {
        for e in entries.flatten() {
            if e.path().extension().map(|x| x == "old").unwrap_or(false) {
                let _ = std::fs::remove_file(e.path());
            }
        }
    }
    let self_is_legacy = paths::self_path().file_name().map(|n| n == LEGACY_LAUNCHER).unwrap_or(false);
    if !self_is_legacy {
        let _ = std::fs::remove_file(dir.join(LEGACY_LAUNCHER));
    }
}

/// The release a launcher folder holds, from payload/manifest.toml ("dev" for
/// a development tree).
pub fn release_version(app_dir: &Path) -> String {
    let Ok(toml) = std::fs::read_to_string(paths::payload_dir(app_dir).join("manifest.toml")) else {
        return "dev".into();
    };
    toml.lines()
        .map(str::trim)
        .find(|l| l.starts_with("version"))
        .and_then(|l| l.split('"').nth(1))
        .unwrap_or("?")
        .to_string()
}

/// Only a packaged release updates itself, not a development tree.
pub fn packaged_release(app_dir: &Path) -> bool {
    paths::payload_dir(app_dir).join("manifest.toml").is_file()
}

#[cfg(test)]
mod tests {
    use crate::http::serve;
    use crate::sha256_hex;
    use std::path::{Path, PathBuf};
    use std::sync::atomic::AtomicU32;

    fn manifest() -> Vec<u8> {
        serde_json::json!({"version": "1.0", "files": [{"path": "a.txt", "sha256": sha256_hex(b"hi")}]})
            .to_string()
            .into_bytes()
    }

    fn test_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("rinkside-update-test-{}-{name}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    /// Runs an update of a.txt ("hi") against `answers`: the result and the requests' heads.
    fn update(dir: &Path, answers: Vec<(u16, Vec<u8>)>, token: &str) -> (Result<super::UpdateResult, String>, Vec<String>) {
        let (base, server) = serve(answers);
        let r = super::run_update_channel(&base, dir, None, dir.join("hashes.json"), &AtomicU32::new(0), token);
        (r, server.join().unwrap())
    }

    fn updated(token: &str) -> Vec<String> {
        let dir = test_dir(&format!("token{}", token.len()));
        let (r, heads) = update(&dir, vec![(200, manifest()), (200, b"hi".to_vec())], token);
        assert_eq!(r.unwrap().changed, 1);
        assert_eq!(std::fs::read(dir.join("a.txt")).unwrap(), b"hi");
        let _ = std::fs::remove_dir_all(&dir);
        heads
    }

    #[test]
    fn sends_the_token_with_the_manifest_and_files() {
        // The staging server serves updates to signed-in devs only.
        let heads = updated("tok123");
        assert_eq!(heads.len(), 2);
        assert!(heads.iter().all(|h| h.contains("authorization: bearer tok123\r\n")), "{heads:?}");
    }

    #[test]
    fn works_signed_out() {
        // Production serves updates to anyone.
        assert!(updated("").iter().all(|h| !h.contains("authorization")));
    }

    #[test]
    fn retries_a_dropped_download() {
        let dir = test_dir("retry");
        let (r, heads) = update(&dir, vec![(200, manifest()), (0, vec![]), (200, b"hi".to_vec())], "");
        assert_eq!(r.unwrap().changed, 1);
        assert_eq!(heads.len(), 3);
        assert_eq!(std::fs::read(dir.join("a.txt")).unwrap(), b"hi");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_missing_file_fails_without_retrying_and_leaves_no_new_file() {
        let dir = test_dir("missing");
        let (r, heads) = update(&dir, vec![(200, manifest()), (404, vec![])], "");
        assert!(r.unwrap_err().contains("a.txt"));
        assert_eq!(heads.len(), 2);
        assert!(!dir.join("a.txt.new").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn reuses_a_finished_new_file() {
        let dir = test_dir("reuse");
        std::fs::write(dir.join("a.txt.new"), b"hi").unwrap();
        let (r, heads) = update(&dir, vec![(200, manifest())], "");
        assert_eq!(r.unwrap().changed, 1);
        assert_eq!(heads.len(), 1, "downloaded again: {heads:?}");
        assert_eq!(std::fs::read(dir.join("a.txt")).unwrap(), b"hi");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn replaces_a_stale_new_file() {
        let dir = test_dir("stale");
        std::fs::write(dir.join("a.txt.new"), b"half").unwrap();
        let (r, _) = update(&dir, vec![(200, manifest()), (200, b"hi".to_vec())], "");
        assert_eq!(r.unwrap().changed, 1);
        assert_eq!(std::fs::read(dir.join("a.txt")).unwrap(), b"hi");
        assert!(!dir.join("a.txt.new").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn removes_a_new_file_left_for_a_current_file() {
        let dir = test_dir("current");
        std::fs::write(dir.join("a.txt"), b"hi").unwrap();
        std::fs::write(dir.join("a.txt.new"), b"half").unwrap();
        let (r, _) = update(&dir, vec![(200, manifest())], "");
        assert_eq!(r.unwrap().changed, 0);
        assert!(!dir.join("a.txt.new").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn server_updates_are_on_for_every_platform() {
        assert!(super::SERVER_UPDATES);
        let expected = if cfg!(target_os = "macos") {
            "/updates/macos"
        } else if cfg!(all(windows, target_arch = "aarch64")) {
            "/updates/arm64"
        } else if cfg!(windows) {
            "/updates"
        } else {
            "/updates/linux"
        };
        assert_eq!(super::channel(), expected);
    }

    #[test]
    fn arm64_builds_update_from_the_arm64_channel() {
        // The ARM64 launcher pulls the ARM64 release (its own game program and
        // runtime), never the x64 payload of the Windows channel.
        #[cfg(all(windows, target_arch = "aarch64"))]
        assert_eq!(super::channel(), "/updates/arm64");
        let dir = test_dir("arm64");
        let (base, server) = serve(vec![(200, manifest()), (200, b"hi".to_vec())]);
        let r = super::run_update(&base, &dir, None, dir.join("hashes.json"), &AtomicU32::new(0), "").unwrap();
        assert_eq!(r.changed, 1);
        assert_eq!(std::fs::read(dir.join("a.txt")).unwrap(), b"hi");
        let heads = server.join().unwrap();
        let channel = super::channel();
        assert!(heads[0].starts_with(&format!("get {channel}/manifest.json ")), "{heads:?}");
        assert!(heads[1].starts_with(&format!("get {channel}/1.0/a.txt ")), "{heads:?}");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn remembers_the_hash_of_what_it_swapped_in() {
        let dir = test_dir("seed");
        let (r, _) = update(&dir, vec![(200, manifest()), (200, b"hi".to_vec())], "");
        r.unwrap();
        let cache: serde_json::Value = serde_json::from_slice(&std::fs::read(dir.join("hashes.json")).unwrap()).unwrap();
        let key = dir.join("a.txt").to_string_lossy().into_owned();
        assert_eq!(cache[&key]["sha"], sha256_hex(b"hi"));
        let _ = std::fs::remove_dir_all(&dir);
    }
}
