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
use std::sync::atomic::{AtomicI32, Ordering};

use crate::http::{self, HttpResult};
use crate::{join_rel, sha256_hex};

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
pub fn sync_roster_pack(server: &str, install: &Path) -> Result<bool, String> {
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
    let pack = http::retrying(|| http::get(server, "/rosters/latest.nhlpack"));
    if !pack.ok() {
        return Err(pack.error);
    }
    apply_roster_pack(&pack.raw, install)?;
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
/// files of a chunk the server no longer lists are removed. `done` / `total`
/// count chunks. `options`: picture options the player picked (ART_OPTIONS),
/// each listed in option-<name>.json {"chunks", "replaces"}: its chunks take
/// the place of the chunks it names (an option the server has not is skipped).
pub fn sync_art_packs(
    server: &str,
    install: &Path,
    options: &[&str],
    done: &AtomicI32,
    total: &AtomicI32,
) -> Result<(), String> {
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
    total.store(wanted.len() as i32, Ordering::Relaxed);
    let mut n = 0;
    for c in wanted {
        let (name, file) = (s(c, "name"), s(c, "file"));
        if file.is_empty() || file.contains('/') || file.contains("..") {
            continue;
        }
        // Sized from the index up front (the body arrives gzipped, without a length).
        let size = c["size"].as_u64().unwrap_or(0).min(1 << 30) as usize;
        let mut pack = Vec::with_capacity(size);
        // A chunk can be hundreds of MB: a dropped or stalled connection picks up where it
        // stopped instead of downloading it again from the start.
        let got = http::download_resuming(
            server,
            &format!("/updates/art/{file}"),
            "",
            &mut pack,
            &mut |_, _| {},
            &|| false,
        );
        if !got.ok() {
            save(&state);
            return Err(format!("downloading pictures: {}", got.error));
        }
        if sha256_hex(&pack) != s(c, "sha256") {
            save(&state);
            return Err("a picture pack arrived damaged; try again".into());
        }
        let (outputs, header) = match read_pack(&pack, install) {
            Ok(r) => r,
            Err(e) => {
                save(&state);
                return Err(e);
            }
        };
        if state.contains_key(name) {
            remove_chunk(&mut state, name);
        }
        if let Err(e) = write_outputs(&outputs) {
            save(&state);
            return Err(e);
        }
        state.insert(name.to_string(), json!({"sha256": s(c, "sha256"), "files": file_list(&header)}));
        n += 1;
        done.store(n, Ordering::Relaxed);
        if n % 10 == 0 {
            save(&state);
        }
    }
    save(&state);
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A pack with one file: 4 bytes copied from the original, then "XY".
    fn make_pack(original: &[u8], name: &str) -> Vec<u8> {
        let mut out = original[..4].to_vec();
        out.extend_from_slice(b"XY");
        let header = json!({
            "name": name,
            "files": [{
                "path": "db/a.bin",
                "source_sha256": sha256_hex(original),
                "target_sha256": sha256_hex(&out),
                "target_size": out.len(),
            }]
        })
        .to_string();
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
        sync_art_packs(&base, &dir, &[], &AtomicI32::new(0), &AtomicI32::new(0)).unwrap();
        server.join().unwrap();
        assert!(!dir.join("game/_mods/db/old.bin").exists());
        assert_eq!(std::fs::read(dir.join("game/_mods/db/a.bin")).unwrap(), b"ABCDXY");
        let state = read_json(&dir.join("game/_mods/artpacks.json"));
        assert_eq!(state.as_object().unwrap().keys().collect::<Vec<_>>(), ["3d-jersey-010"]);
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
}
