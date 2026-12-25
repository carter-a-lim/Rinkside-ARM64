//! Roster packs (tools/content/roster_pack.py): updated rosters and team names as
//! patches against the player's own game files, applied into
//! `<install>/game/_mods`, which the game serves in place of `_compiled`
//! (shared/filesystem/loose_tree_device.cpp). Every original and result is checked by
//! SHA-256, so everyone who applies a pack has identical files (and the same
//! roster version online).
//!
//! Picture packs (tools/content/art_pack.py: players' photos, team logos) use the same
//! format, in chunks listed at /updates/art/index.json.

use serde_json::{json, Map, Value};
use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU64, AtomicUsize, Ordering};
use std::sync::Mutex;

use crate::http::{self, HttpResult};
use crate::{join_rel, sha256_hex};

/// How far a sync's downloads are, in bytes of packs; total 0 while there is nothing to download.
#[derive(Default)]
pub struct Progress {
    done: AtomicU64,
    total: AtomicU64,
}

impl Progress {
    pub fn start(&self, total: u64) {
        self.done.store(0, Ordering::Relaxed);
        self.total.store(total, Ordering::Relaxed);
    }

    pub fn done(&self) -> u64 {
        self.done.load(Ordering::Relaxed)
    }

    pub fn total(&self) -> u64 {
        self.total.load(Ordering::Relaxed)
    }
}

/// Picture chunks downloaded at the same time.
const ART_FETCHES: usize = 4;

/// Downloads a pack of about `size` bytes (as its listing says: the body arrives gzipped, without a length). A chunk can
/// be over 100 MB: a dropped or stalled connection picks up where it stopped. Several can add to `progress` at once.
fn download_pack(server: &str, path: &str, size: u64, progress: &Progress, cancel: &dyn Fn() -> bool) -> (HttpResult, Vec<u8>) {
    let mut pack = Vec::with_capacity(size.min(1 << 30) as usize);
    let mut counted = 0u64;
    let got = http::download_resuming(
        server,
        path,
        "",
        &mut pack,
        &mut |done, _| {
            // Wrapping: a download that starts over takes its bytes back.
            progress.done.fetch_add(done.wrapping_sub(counted), Ordering::Relaxed);
            counted = done;
        },
        cancel,
    );
    (got, pack)
}

/// Where the installed game keeps its data: `<install>/game/_compiled` and `_mods`.
pub fn game_data_dir(install: &Path) -> PathBuf {
    install.join("game")
}

fn mods_dir(install: &Path) -> PathBuf {
    game_data_dir(install).join("_mods")
}

fn read_json(path: &Path) -> Value {
    std::fs::read(path)
        .ok()
        .and_then(|b| serde_json::from_slice(&b).ok())
        .unwrap_or(Value::Null)
}

fn s<'a>(v: &'a Value, key: &str) -> &'a str {
    v.get(key).and_then(Value::as_str).unwrap_or("")
}

/// The pack the launcher last applied (name, sha256 of the pack), or an empty
/// object (none: the game's own rosters).
pub fn installed_pack_info(install: &Path) -> Value {
    match read_json(&mods_dir(install).join("rosterpack.json")) {
        v @ Value::Object(_) => v,
        _ => Value::Object(Map::new()),
    }
}

pub fn installed_pack(install: &Path) -> String {
    s(&installed_pack_info(install), "name").to_string()
}

/// The files to write and the pack's header.
pub type PackOutputs = Vec<(PathBuf, Vec<u8>)>;

fn rd_u32(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4).map(|x| u32::from_le_bytes(x.try_into().unwrap()))
}

fn rd_u64(b: &[u8], at: usize) -> Option<u64> {
    b.get(at..at + 8).map(|x| u64::from_le_bytes(x.try_into().unwrap()))
}

/// Rebuilds every file of `pack` from the game's own files (nothing is
/// written): the files to write and the pack's header, or what went wrong.
pub fn read_pack(pack: &[u8], install: &Path) -> Result<(PackOutputs, Value), String> {
    let bad = || "the roster pack is damaged".to_string();
    if pack.len() < 12 || &pack[..8] != b"NHLRPAK1" {
        return Err(bad());
    }
    let hlen = rd_u32(pack, 8).ok_or_else(bad)? as usize;
    if 12 + hlen > pack.len() {
        return Err(bad());
    }
    let header: Value = serde_json::from_slice(&pack[12..12 + hlen]).map_err(|_| bad())?;
    let files = header.get("files").and_then(Value::as_array).ok_or_else(bad)?;
    let data_dir = game_data_dir(install);
    let compiled = data_dir.join("_compiled");
    let mods = data_dir.join("_mods");
    let mut pos = 12 + hlen;
    let mut outputs = PackOutputs::new();
    // Every file is held in memory until the whole pack checks out: a pack
    // may make 1 GiB at most (real ones make far less), each file no more
    // than its header says.
    let mut budget: u64 = 1 << 30;
    for f in files {
        let rel = s(f, "path");
        // A file the game does not have (a new player's photo) is made from one
        // it has ("source", e.g. another portrait); otherwise from the game's own.
        let src = match s(f, "source") {
            "" => rel,
            other => other,
        };
        let target = join_rel(&mods, rel).ok_or_else(bad)?;
        let source = join_rel(&compiled, src).ok_or_else(bad)?;
        let old = std::fs::read(&source).map_err(|_| format!("the game is missing {src}"))?;
        if sha256_hex(&old) != s(f, "source_sha256") {
            return Err(format!("{src} is not the file this pack was made for (a different game version?)"));
        }
        let size = f.get("target_size").and_then(Value::as_u64).unwrap_or(0);
        budget = budget.checked_sub(size).ok_or_else(bad)?;
        let size = size as usize;
        let mut out = Vec::with_capacity(size);
        loop {
            let op = *pack.get(pos).ok_or_else(bad)?;
            pos += 1;
            let piece = match op {
                2 => break,
                0 => {
                    let off = rd_u64(pack, pos).ok_or_else(bad)? as usize;
                    let len = rd_u32(pack, pos + 8).ok_or_else(bad)? as usize;
                    pos += 12;
                    old.get(off..off.checked_add(len).ok_or_else(bad)?).ok_or_else(bad)?
                }
                1 => {
                    let len = rd_u32(pack, pos).ok_or_else(bad)? as usize;
                    pos += 4;
                    let piece = pack.get(pos..pos + len).ok_or_else(bad)?;
                    pos += len;
                    piece
                }
                _ => return Err(bad()),
            };
            if piece.len() > size - out.len() {
                return Err(bad());
            }
            out.extend_from_slice(piece);
        }
        if sha256_hex(&out) != s(f, "target_sha256") {
            return Err(bad());
        }
        outputs.push((target, out));
    }
    Ok((outputs, header))
}

/// Writes every file beside its place as <name>.new, so nothing is replaced
/// unless all of them could be written (a full disk): the renames to make.
fn stage_outputs(outputs: &PackOutputs) -> Result<Vec<(PathBuf, &Path)>, String> {
    let mut staged: Vec<(PathBuf, &Path)> = Vec::new();
    for (path, bytes) in outputs {
        if let Some(parent) = path.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        let mut tmp = path.as_os_str().to_owned();
        tmp.push(".new");
        let tmp = PathBuf::from(tmp);
        if let Err(e) = std::fs::write(&tmp, bytes) {
            let _ = std::fs::remove_file(&tmp);
            for (t, _) in &staged {
                let _ = std::fs::remove_file(t);
            }
            return Err(format!("can't write {}: {e}", path.display()));
        }
        staged.push((tmp, path.as_path()));
    }
    Ok(staged)
}

fn swap_in(staged: Vec<(PathBuf, &Path)>) -> Result<(), String> {
    for (tmp, path) in staged {
        std::fs::rename(&tmp, path).map_err(|e| format!("can't write {}: {e}", path.display()))?;
    }
    Ok(())
}

fn write_outputs(outputs: &PackOutputs) -> Result<(), String> {
    swap_in(stage_outputs(outputs)?)
}

fn file_list(header: &Value) -> Value {
    Value::Array(
        header["files"]
            .as_array()
            .map(|a| a.iter().map(|f| json!(s(f, "path"))).collect())
            .unwrap_or_default(),
    )
}

/// Applies `pack`; nothing is written unless every file rebuilds and checks
/// out, and the old pack stays until every new file is written.
pub fn apply_roster_pack(pack: &[u8], install: &Path) -> Result<(), String> {
    let (outputs, header) = read_pack(pack, install)?;
    let staged = stage_outputs(&outputs)?;
    remove_roster_pack(install);
    let name = match s(&header, "name") {
        "" => "rosters",
        n => n,
    };
    let _ = std::fs::create_dir_all(mods_dir(install));
    let write_info = |info: &Value| {
        std::fs::write(mods_dir(install).join("rosterpack.json"), serde_json::to_string_pretty(info).unwrap())
            .map_err(|e| format!("can't write rosterpack.json: {e}"))
    };
    // Listed before the swap, so what an interrupted one leaves is removed
    // later; without the pack's sha256 until done, so the next sync redoes it.
    let mut info = json!({"name": name, "files": file_list(&header)});
    write_info(&info)?;
    swap_in(staged)?;
    info["sha256"] = json!(sha256_hex(pack));
    write_info(&info)
}

/// Brings the install up to the server's current pack: a small check
/// (/rosters/latest.json), and a download only when the pack changed. Ok(true)
/// when it was updated, Ok(false) when it was current or the server offers none.
pub fn sync_roster_pack(server: &str, install: &Path, progress: &Progress) -> Result<bool, String> {
    progress.start(0);
    let info = http::get(server, "/rosters/latest.json");
    if info.status == 404 {
        return Ok(false);
    }
    if !info.ok() || !info.body.is_object() {
        return Err(if info.error.is_empty() { "no roster info".into() } else { info.error });
    }
    if s(&info.body, "sha256") == s(&installed_pack_info(install), "sha256") {
        return Ok(false);
    }
    let size = info.body["size"].as_u64().unwrap_or(0);
    progress.start(size);
    let (got, pack) = download_pack(server, "/rosters/latest.nhlpack", size, progress, &|| false);
    if !got.ok() {
        return Err(got.error);
    }
    apply_roster_pack(&pack, install)?;
    Ok(true)
}

/// Downloads and applies the server's pack whether or not it changed.
pub fn download_roster_pack(server: &str, install: &Path) -> HttpResult {
    let mut r = http::retrying(|| http::get(server, "/rosters/latest.nhlpack"));
    if r.status == 404 {
        r.error = "the server has no rosters to offer".into();
    }
    if !r.ok() {
        return r;
    }
    if let Err(e) = apply_roster_pack(&r.raw, install) {
        r.status = 0;
        r.error = e;
    }
    r
}

/// Back to the game's own rosters: removes what the last pack wrote.
pub fn remove_roster_pack(install: &Path) {
    let mods = mods_dir(install);
    let info = read_json(&mods.join("rosterpack.json"));
    if info.is_null() {
        return;
    }
    if let Some(files) = info["files"].as_array() {
        for rel in files.iter().filter_map(Value::as_str) {
            if let Some(p) = join_rel(&mods, rel) {
                let _ = std::fs::remove_file(p);
            }
        }
    }
    let _ = std::fs::remove_file(mods.join("rosterpack.json"));
}

/// Picture options a player can pick (tools/content/art_pack.py --option): (name, what it is).
pub const ART_OPTIONS: [(&str, &str); 1] = [("jerseys2627", "2026-27 jerseys, pants and socks")];

/// Back to the game's own pictures: removes what the picture packs wrote.
pub fn remove_art_packs(install: &Path) {
    let mods = mods_dir(install);
    let state_file = mods.join("artpacks.json");
    if let Value::Object(state) = read_json(&state_file) {
        for chunk in state.values() {
            for rel in chunk["files"].as_array().into_iter().flatten().filter_map(Value::as_str) {
                if let Some(p) = join_rel(&mods, rel) {
                    let _ = std::fs::remove_file(p);
                }
            }
        }
    }
    let _ = std::fs::remove_file(state_file);
}

/// The menu pictures (players' photos, team logos): picture packs in chunks
/// at /updates/art/, listed in index.json {"chunks": [{"name", "file",
/// "sha256"}]}. The chunks applied are kept in _mods/artpacks.json {name:
/// {"sha256", "files"}}; only new or changed ones are downloaded, and the
/// files of a chunk the server no longer lists are removed. Up to ART_FETCHES
/// chunks download at once. `options`: picture options the player picked (ART_OPTIONS),
/// each listed in option-<name>.json {"chunks", "replaces"}: its chunks take
/// the place of the chunks it names (an option the server has not is skipped).
pub fn sync_art_packs(
    server: &str,
    install: &Path,
    options: &[&str],
    progress: &Progress,
) -> Result<(), String> {
    progress.start(0);
    let index = http::get(server, "/updates/art/index.json");
    if index.status == 404 {
        return Ok(());
    }
    if !index.ok() || !index.body.is_object() {
        return Err(if index.error.is_empty() { "no picture list".into() } else { index.error });
    }
    let mods = mods_dir(install);
    let state_file = mods.join("artpacks.json");
    let mut state = match read_json(&state_file) {
        Value::Object(m) => m,
        _ => Map::new(),
    };
    let save = |state: &Map<String, Value>| {
        let _ = std::fs::create_dir_all(&mods);
        let _ = std::fs::write(&state_file, Value::Object(state.clone()).to_string());
    };
    let remove_chunk = |state: &mut Map<String, Value>, name: &str| {
        if let Some(files) = state.get(name).and_then(|c| c["files"].as_array()) {
            for rel in files.iter().filter_map(Value::as_str) {
                if let Some(p) = join_rel(&mods, rel) {
                    let _ = std::fs::remove_file(p);
                }
            }
        }
        state.remove(name);
    };
    let mut chunks = index.body["chunks"].as_array().cloned().unwrap_or_default();
    for option in options {
        let listing = http::get(server, &format!("/updates/art/option-{option}.json"));
        if listing.status == 404 {
            continue;
        }
        if !listing.ok() || !listing.body.is_object() {
            return Err(if listing.error.is_empty() { "no picture list".into() } else { listing.error });
        }
        let replaces: BTreeSet<String> = listing.body["replaces"]
            .as_array()
            .into_iter()
            .flatten()
            .filter_map(Value::as_str)
            .map(String::from)
            .collect();
        chunks.retain(|c| !replaces.contains(s(c, "name")));
        chunks.extend(listing.body["chunks"].as_array().cloned().unwrap_or_default());
    }
    let listed: BTreeSet<String> = chunks.iter().map(|c| s(c, "name").to_string()).collect();
    let wanted: Vec<&Value> = chunks
        .iter()
        .filter(|c| state.get(s(c, "name")).map(|st| s(st, "sha256") != s(c, "sha256")).unwrap_or(true))
        .collect();
    let stale: Vec<String> = state.keys().filter(|k| !listed.contains(*k)).cloned().collect();
    for name in stale {
        remove_chunk(&mut state, &name);
    }
    progress.start(wanted.iter().filter_map(|c| c["size"].as_u64()).sum());
    // Chunks are read and written one at a time, under the lock: only their downloads run side by side.
    let state = Mutex::new((state, 0));
    let (next, stop) = (AtomicUsize::new(0), AtomicBool::new(false));
    let fetch = |c: &Value| -> Result<(), String> {
        let (name, file) = (s(c, "name"), s(c, "file"));
        if file.is_empty() || file.contains('/') || file.contains("..") {
            return Ok(());
        }
        let size = c["size"].as_u64().unwrap_or(0);
        let stopped = || stop.load(Ordering::Relaxed);
        let (got, pack) = download_pack(server, &format!("/updates/art/{file}"), size, progress, &stopped);
        if !got.ok() {
            return Err(format!("downloading pictures: {}", got.error));
        }
        if sha256_hex(&pack) != s(c, "sha256") {
            return Err("a picture pack arrived damaged; try again".into());
        }
        let mut held = state.lock().map_err(|_| "the picture sync stopped".to_string())?;
        let (state, n) = &mut *held;
        let (outputs, header) = read_pack(&pack, install)?;
        if state.contains_key(name) {
            remove_chunk(state, name);
        }
        write_outputs(&outputs)?;
        state.insert(name.to_string(), json!({"sha256": s(c, "sha256"), "files": file_list(&header)}));
        *n += 1;
        if *n % 10 == 0 {
            save(state);
        }
        Ok(())
    };
    let failure = Mutex::new(None);
    std::thread::scope(|scope| {
        for _ in 0..ART_FETCHES.min(wanted.len()) {
            scope.spawn(|| {
                while !stop.load(Ordering::Relaxed) {
                    let Some(c) = wanted.get(next.fetch_add(1, Ordering::Relaxed)) else { break };
                    if let Err(e) = fetch(c) {
                        // The first error is the one to tell: the others stop because of it.
                        if !stop.swap(true, Ordering::Relaxed) {
                            *failure.lock().unwrap() = Some(e);
                        }
                    }
                }
            });
        }
    });
    save(&state.into_inner().map_err(|_| "the picture sync stopped".to_string())?.0);
    failure.into_inner().unwrap().map_or(Ok(()), Err)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::HashMap;
    use std::sync::Arc;
    use std::time::Duration;

    /// A pack with one file: 4 bytes copied from the original, then "XY".
    fn make_pack_at(original: &[u8], name: &str, path: &str) -> Vec<u8> {
        let mut out = original[..4].to_vec();
        out.extend_from_slice(b"XY");
        let mut file = json!({
            "path": path,
            "source_sha256": sha256_hex(original),
            "target_sha256": sha256_hex(&out),
            "target_size": out.len(),
        });
        if path != "db/a.bin" {
            file["source"] = json!("db/a.bin");
        }
        let header = json!({ "name": name, "files": [file] }).to_string();
        let mut pack = b"NHLRPAK1".to_vec();
        pack.extend_from_slice(&(header.len() as u32).to_le_bytes());
        pack.extend_from_slice(header.as_bytes());
        pack.push(0);
        pack.extend_from_slice(&0u64.to_le_bytes());
        pack.extend_from_slice(&4u32.to_le_bytes());
        pack.push(1);
        pack.extend_from_slice(&2u32.to_le_bytes());
        pack.extend_from_slice(b"XY");
        pack.push(2);
        pack
    }

    fn make_pack(original: &[u8], name: &str) -> Vec<u8> {
        make_pack_at(original, name, "db/a.bin")
    }

    /// One canned answer of the local picture server.
    #[derive(Clone)]
    struct Reply {
        status: u16,
        headers: Vec<(String, String)>,
        body: Vec<u8>,
        cut_after: Option<usize>,
    }

    fn reply(status: u16, body: Vec<u8>, headers: &[(&str, &str)], cut_after: Option<usize>) -> Reply {
        Reply {
            status,
            headers: headers.iter().map(|(k, v)| (k.to_string(), v.to_string())).collect(),
            body,
            cut_after,
        }
    }

    /// A local HTTP server answering by path from a script: each path's answers are served
    /// in order (the last one repeats). Keeps every request head it saw.
    struct PictureServer {
        base: String,
        stop: Arc<AtomicBool>,
        seen: Arc<Mutex<Vec<String>>>,
        thread: Option<std::thread::JoinHandle<()>>,
    }

    impl PictureServer {
        fn start(routes: Vec<(String, Vec<Reply>)>) -> Self {
            use std::io::{Read, Write};
            let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
            listener.set_nonblocking(true).unwrap();
            let base = format!("http://{}", listener.local_addr().unwrap());
            let stop = Arc::new(AtomicBool::new(false));
            let seen = Arc::new(Mutex::new(Vec::new()));
            let routes: HashMap<String, Vec<Reply>> = routes.into_iter().collect();
            let routes = Arc::new(Mutex::new(routes));
            let (stop_srv, seen_srv) = (Arc::clone(&stop), Arc::clone(&seen));
            let thread = std::thread::spawn(move || {
                while !stop_srv.load(Ordering::Relaxed) {
                    let Ok((mut socket, _)) = listener.accept() else {
                        std::thread::sleep(Duration::from_millis(5));
                        continue;
                    };
                    let _ = socket.set_nonblocking(false);
                    let mut head = Vec::new();
                    let mut buf = [0u8; 1024];
                    while !head.windows(4).any(|w| w == b"\r\n\r\n") {
                        match socket.read(&mut buf) {
                            Ok(0) | Err(_) => break,
                            Ok(n) => head.extend_from_slice(&buf[..n]),
                        }
                    }
                    let text = String::from_utf8_lossy(&head).to_string();
                    let path = text.split_whitespace().nth(1).unwrap_or("").to_string();
                    seen_srv.lock().unwrap().push(text);
                    let answer = {
                        let mut all = routes.lock().unwrap();
                        all.get_mut(&path).and_then(|q| if q.len() > 1 { Some(q.remove(0)) } else { q.first().cloned() })
                    };
                    let Some(r) = answer else {
                        let _ = socket.write_all(
                            b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
                        );
                        continue;
                    };
                    let mut out = format!("HTTP/1.1 {} X\r\nConnection: close\r\n", r.status);
                    for (k, v) in &r.headers {
                        out.push_str(&format!("{k}: {v}\r\n"));
                    }
                    out.push_str("\r\n");
                    let _ = socket.write_all(out.as_bytes());
                    let n = r.cut_after.map(|n| n.min(r.body.len())).unwrap_or(r.body.len());
                    let _ = socket.write_all(&r.body[..n]);
                    let _ = socket.flush();
                }
            });
            PictureServer { base, stop, seen, thread: Some(thread) }
        }

        fn requests(&self) -> Vec<String> {
            self.seen.lock().unwrap().clone()
        }

        fn stop(mut self) {
            self.stop.store(true, Ordering::Relaxed);
            if let Some(t) = self.thread.take() {
                let _ = t.join();
            }
        }
    }

    #[test]
    fn apply_and_remove_a_pack() {
        let dir = std::env::temp_dir().join(format!("rinkside-pack-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let compiled = dir.join("game/_compiled/db");
        std::fs::create_dir_all(&compiled).unwrap();
        std::fs::write(compiled.join("a.bin"), b"ABCDEFGH").unwrap();

        let pack = make_pack(b"ABCDEFGH", "test rosters");
        apply_roster_pack(&pack, &dir).unwrap();
        assert_eq!(std::fs::read(dir.join("game/_mods/db/a.bin")).unwrap(), b"ABCDXY");
        assert_eq!(installed_pack(&dir), "test rosters");

        remove_roster_pack(&dir);
        assert!(!dir.join("game/_mods/db/a.bin").exists());
        assert_eq!(installed_pack(&dir), "");

        let mut damaged = pack.clone();
        *damaged.last_mut().unwrap() = 7;
        assert!(apply_roster_pack(&damaged, &dir).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn a_renamed_chunk_takes_the_old_ones_place() {
        // Picture chunks split per team: "3d-jersey" -> "3d-jersey-010".
        let dir = std::env::temp_dir().join(format!("rinkside-art-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("game/_compiled/db")).unwrap();
        std::fs::create_dir_all(dir.join("game/_mods/db")).unwrap();
        std::fs::write(dir.join("game/_compiled/db/a.bin"), b"ABCDEFGH").unwrap();
        std::fs::write(dir.join("game/_mods/db/old.bin"), b"old").unwrap();
        let state = json!({"3d-jersey": {"sha256": "x", "files": ["db/old.bin"]}});
        std::fs::write(dir.join("game/_mods/artpacks.json"), state.to_string()).unwrap();
        let pack = make_pack(b"ABCDEFGH", "3d-jersey-010");
        let index = json!({"chunks": [{"name": "3d-jersey-010", "file": "3d-jersey-010-0123.nhlpack",
                                       "sha256": sha256_hex(&pack), "size": pack.len()}]});
        let (base, server) = crate::http::serve(vec![(200, index.to_string().into_bytes()), (200, pack)]);
        sync_art_packs(&base, &dir, &[], &Progress::default()).unwrap();
        server.join().unwrap();
        assert!(!dir.join("game/_mods/db/old.bin").exists());
        assert_eq!(std::fs::read(dir.join("game/_mods/db/a.bin")).unwrap(), b"ABCDXY");
        let state = read_json(&dir.join("game/_mods/artpacks.json"));
        assert_eq!(state.as_object().unwrap().keys().collect::<Vec<_>>(), ["3d-jersey-010"]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn progress_counts_the_bytes_of_every_download() {
        let dir = std::env::temp_dir().join(format!("rinkside-progress-test-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("game/_compiled/db")).unwrap();
        std::fs::write(dir.join("game/_compiled/db/a.bin"), b"ABCDEFGH").unwrap();
        let pack = make_pack(b"ABCDEFGH", "rosters");
        let size = pack.len() as u64;
        let info = json!({"name": "rosters", "sha256": sha256_hex(&pack), "size": size}).to_string().into_bytes();

        // A dropped connection: the second try counts from the start again.
        let (base, server) = crate::http::serve(vec![(200, info.clone()), (0, Vec::new()), (200, pack.clone())]);
        let progress = Progress::default();
        assert_eq!(sync_roster_pack(&base, &dir, &progress), Ok(true));
        server.join().unwrap();
        assert_eq!((progress.done(), progress.total()), (size, size));

        // Rosters already installed: nothing to show, whatever the last download left.
        let (base, server) = crate::http::serve(vec![(200, info)]);
        assert_eq!(sync_roster_pack(&base, &dir, &progress), Ok(false));
        server.join().unwrap();
        assert_eq!(progress.total(), 0);

        let chunk = |name: &str| json!({"name": name, "file": format!("{name}.nhlpack"), "sha256": sha256_hex(&pack), "size": size});
        let index = json!({"chunks": [chunk("a")]}).to_string().into_bytes();
        let (base, server) = crate::http::serve(vec![(200, index), (200, pack.clone())]);
        assert_eq!(sync_art_packs(&base, &dir, &[], &progress), Ok(()));
        server.join().unwrap();
        assert_eq!((progress.done(), progress.total()), (size, size));

        // A chunk the server has lost: an error, and the one already here stays.
        let index = json!({"chunks": [chunk("a"), chunk("b")]}).to_string().into_bytes();
        let (base, server) = crate::http::serve(vec![(200, index.clone()), (404, Vec::new())]);
        assert!(sync_art_packs(&base, &dir, &[], &progress).is_err());
        server.join().unwrap();
        assert_eq!(progress.total(), size);

        // Only the chunk still missing counts.
        let (base, server) = crate::http::serve(vec![(200, index), (200, pack.clone())]);
        assert_eq!(sync_art_packs(&base, &dir, &[], &progress), Ok(()));
        server.join().unwrap();
        assert_eq!((progress.done(), progress.total()), (size, size));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn rel_paths_stay_inside() {
        let base = Path::new("base");
        assert!(join_rel(base, "../x").is_none());
        assert!(join_rel(base, "/etc/x").is_none());
        assert!(join_rel(base, "C:/x").is_none());
        assert_eq!(join_rel(base, "a/b.txt").unwrap(), base.join("a").join("b.txt"));
    }

    #[test]
    fn a_chunk_cut_short_is_resumed_rather_than_fetched_again() {
        let dir = std::env::temp_dir().join(format!("rinkside-art-resume-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("game/_compiled/db")).unwrap();
        let original = b"ABCDEFGH".to_vec();
        std::fs::write(dir.join("game/_compiled/db/a.bin"), &original).unwrap();
        let pack = make_pack(&original, "3d-helmet");
        let index = json!({"chunks": [{"name": "3d-helmet", "file": "3d-helmet-1.nhlpack",
                                       "sha256": sha256_hex(&pack), "size": pack.len()}]});
        let cut = pack.len() / 2;
        let rest = pack[cut..].to_vec();
        let server = PictureServer::start(vec![
            (
                "/updates/art/index.json".into(),
                vec![reply(200, index.to_string().into_bytes(), &[], None)],
            ),
            (
                "/updates/art/3d-helmet-1.nhlpack".into(),
                vec![
                    reply(200, pack.clone(), &[("Content-Length", &pack.len().to_string())], Some(cut)),
                    reply(
                        206,
                        rest.clone(),
                        &[
                            ("Content-Length", &rest.len().to_string()),
                            ("Content-Range", &format!("bytes {cut}-{}/{}", pack.len() - 1, pack.len())),
                        ],
                        None,
                    ),
                ],
            ),
        ]);
        let progress = Progress::default();
        sync_art_packs(&server.base, &dir, &[], &progress).unwrap();
        assert_eq!(std::fs::read(dir.join("game/_mods/db/a.bin")).unwrap(), b"ABCDXY");
        assert_eq!((progress.done(), progress.total()), (pack.len() as u64, pack.len() as u64));
        let seen = server.requests();
        server.stop();
        let chunk: Vec<&String> = seen.iter().filter(|r| r.contains("/updates/art/3d-helmet-1.nhlpack")).collect();
        assert_eq!(chunk.len(), 2, "a cut chunk is resumed, not fetched again: {seen:?}");
        assert!(
            chunk[1].to_ascii_lowercase().contains(&format!("range: bytes={cut}-")),
            "the second request resumes at byte {cut}: {}",
            chunk[1]
        );
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn several_chunks_are_fetched_together_and_recorded() {
        let dir = std::env::temp_dir().join(format!("rinkside-art-parallel-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(dir.join("game/_compiled/db")).unwrap();
        let original = b"ABCDEFGH".to_vec();
        std::fs::write(dir.join("game/_compiled/db/a.bin"), &original).unwrap();
        let names = ["chunk-a", "chunk-b", "chunk-c"];
        let mut chunks = Vec::new();
        let mut routes = Vec::new();
        let mut total = 0u64;
        for name in names {
            let pack = make_pack_at(&original, name, &format!("db/{name}.bin"));
            total += pack.len() as u64;
            let file = format!("{name}-1.nhlpack");
            chunks.push(json!({"name": name, "file": file, "sha256": sha256_hex(&pack), "size": pack.len()}));
            routes.push((
                format!("/updates/art/{file}"),
                vec![reply(200, pack.clone(), &[("Content-Length", &pack.len().to_string())], None)],
            ));
        }
        let index = json!({"chunks": chunks});
        routes.push((
            "/updates/art/index.json".into(),
            vec![reply(200, index.to_string().into_bytes(), &[], None)],
        ));
        let server = PictureServer::start(routes);
        let progress = Progress::default();
        sync_art_packs(&server.base, &dir, &[], &progress).unwrap();
        for name in names {
            assert_eq!(std::fs::read(dir.join(format!("game/_mods/db/{name}.bin"))).unwrap(), b"ABCDXY");
        }
        assert_eq!((progress.done(), progress.total()), (total, total));
        let state = read_json(&dir.join("game/_mods/artpacks.json"));
        assert_eq!(state.as_object().unwrap().len(), 3);
        server.stop();
        let _ = std::fs::remove_dir_all(&dir);
    }
}
