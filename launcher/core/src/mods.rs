//! Mods: folders of loose game files the player adds, switches on and off and
//! puts in order, laid into `<install>/game/_mods` (which the game serves in
//! place of `_compiled`) on top of the roster and picture packs.
//!
//! The library is `<install>/mods`, one folder per mod:
//!
//! ```text
//! <id>/mod.json      optional: {"name", "version", "author", "description"}
//! <id>/files/...     the loose files, same paths as _compiled (db/, fe/, rendering/, ...)
//! ```
//!
//! Without `files/`, the mod's own subfolders are its files. Files at the top
//! (mod.json, a readme, a preview) are never laid down.
//!
//! A mod's rosters (its `db/` files) are laid down only when the player picks
//! that mod's rosters (`Config::roster_mod`); its other files follow its switch.
//!
//! What mods wrote is kept in `_mods/modfiles.txt`, one line per file; a pack's
//! file a mod covered is kept in `_mods/.covered/` and put back by `remove_mods`.
//! The packs' syncs only ever see their own files: mods are taken out before
//! anything else writes `_mods` and laid down again just before the game starts.

use serde_json::Value;
use std::collections::BTreeMap;
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use crate::join_rel;
use crate::paths::game_data_dir;

/// The folders of `_compiled` that hold rosters.
const ROSTER_DIRS: [&str; 1] = ["db"];

/// Laying down and taking out never overlap (the art and roster jobs both take mods out).
static LOCK: Mutex<()> = Mutex::new(());

#[derive(Clone, Debug, Default, PartialEq, serde::Serialize)]
pub struct ModInfo {
    /// Its folder's name in the library.
    pub id: String,
    pub name: String,
    pub version: String,
    pub author: String,
    pub description: String,
    /// Files it lays down, its rosters included.
    pub files: usize,
    /// It carries rosters (`db/` files): it can be picked as the rosters.
    pub rosters: bool,
    /// What it changes, from its folders: "Rosters", "Textures", "Menus", "Audio", "Other".
    pub tags: Vec<String>,
    /// Roster saves in it (the game's saved rosters, loaded in the game rather than laid down).
    pub roster_saves: Vec<PathBuf>,
}

/// Where mods are kept.
pub fn library_dir(install: &Path) -> PathBuf {
    install.join("mods")
}

fn mods_dir(install: &Path) -> PathBuf {
    game_data_dir(install).join("_mods")
}

/// The folder whose subfolders mirror `_compiled`.
fn files_root(mod_dir: &Path) -> PathBuf {
    let files = mod_dir.join("files");
    if files.is_dir() { files } else { mod_dir.to_path_buf() }
}

/// Every file under `root`'s subfolders, as '/' separated paths from `root`.
fn walk(root: &Path) -> Vec<String> {
    let mut out = Vec::new();
    let mut stack: Vec<(PathBuf, String)> = Vec::new();
    if let Ok(entries) = std::fs::read_dir(root) {
        for e in entries.flatten() {
            if e.file_type().map(|t| t.is_dir()).unwrap_or(false) {
                let name = e.file_name().to_string_lossy().into_owned();
                if !name.starts_with('.') {
                    stack.push((e.path(), name));
                }
            }
        }
    }
    while let Some((dir, rel)) = stack.pop() {
        let Ok(entries) = std::fs::read_dir(&dir) else { continue };
        for e in entries.flatten() {
            let name = e.file_name().to_string_lossy().into_owned();
            let Ok(kind) = e.file_type() else { continue };
            if kind.is_dir() {
                stack.push((e.path(), format!("{rel}/{name}")));
            } else if kind.is_file() {
                // Roster saves (no extension, unlike the game's files) go to the saves, not `_mods`.
                if e.path().extension().is_none() && crate::roster_saves::is_roster_save(&e.path()) {
                    continue;
                }
                out.push(format!("{rel}/{name}"));
            }
        }
    }
    out.sort();
    out
}

fn is_roster_file(rel: &str) -> bool {
    let top = rel.split('/').next().unwrap_or("");
    ROSTER_DIRS.iter().any(|d| top.eq_ignore_ascii_case(d))
}

fn tag_of(rel: &str) -> &'static str {
    let top = rel.split('/').next().unwrap_or("").to_ascii_lowercase();
    match top.as_str() {
        "db" => "Rosters",
        "rendering" | "fsdata" => "Textures",
        "fe" | "loc" => "Menus",
        "audio" | "sound" | "music" => "Audio",
        _ => "Other",
    }
}

/// Reads one mod's folder; None when it has no files to lay down.
pub fn read_mod(mod_dir: &Path) -> Option<ModInfo> {
    let id = mod_dir.file_name()?.to_string_lossy().into_owned();
    let files = walk(&files_root(mod_dir));
    let roster_saves = crate::roster_saves::find_in(mod_dir);
    if files.is_empty() && roster_saves.is_empty() {
        return None;
    }
    let meta: Value = std::fs::read(mod_dir.join("mod.json"))
        .ok()
        .and_then(|b| serde_json::from_slice(&b).ok())
        .unwrap_or(Value::Null);
    let text = |k: &str| meta.get(k).and_then(Value::as_str).unwrap_or("").to_string();
    let mut tags: Vec<String> = Vec::new();
    if !roster_saves.is_empty() {
        tags.push("Roster save".into());
    }
    for rel in &files {
        let t = tag_of(rel);
        if !tags.iter().any(|x| x == t) {
            tags.push(t.to_string());
        }
    }
    let name = match text("name") {
        n if n.is_empty() => id.clone(),
        n => n,
    };
    Some(ModInfo {
        rosters: files.iter().any(|f| is_roster_file(f)),
        files: files.len(),
        id,
        name,
        version: text("version"),
        author: text("author"),
        description: text("description"),
        tags,
        roster_saves,
    })
}

/// The mods in the library, by name.
pub fn list_mods(install: &Path) -> Vec<ModInfo> {
    let mut out: Vec<ModInfo> = std::fs::read_dir(library_dir(install))
        .into_iter()
        .flatten()
        .flatten()
        .filter(|e| e.file_type().map(|t| t.is_dir()).unwrap_or(false))
        .filter_map(|e| read_mod(&e.path()))
        .collect();
    out.sort_by_key(|m| m.name.to_lowercase());
    out
}

/// A library folder name from a mod's name: letters, digits and '-'.
fn slug(name: &str) -> String {
    let mut s = String::new();
    for c in name.chars() {
        if c.is_ascii_alphanumeric() {
            s.push(c.to_ascii_lowercase());
        } else if !s.ends_with('-') {
            s.push('-');
        }
    }
    let s = s.trim_matches('-').to_string();
    if s.is_empty() { "mod".into() } else { s }
}

fn copy_tree(from: &Path, to: &Path) -> std::io::Result<()> {
    std::fs::create_dir_all(to)?;
    for e in std::fs::read_dir(from)? {
        let e = e?;
        let target = to.join(e.file_name());
        if e.file_type()?.is_dir() {
            copy_tree(&e.path(), &target)?;
        } else {
            std::fs::copy(e.path(), &target)?;
        }
    }
    Ok(())
}

/// Copies the folder `from` into the library: the new mod's id. `rosters_only`
/// (a roster the player loads) keeps only its roster files.
pub fn import_mod(from: &Path, install: &Path, rosters_only: bool) -> Result<String, String> {
    let info = read_mod(from).ok_or("that folder has no game files in subfolders (db, fe, rendering, ...) or roster saves")?;
    if rosters_only && !info.rosters && info.roster_saves.is_empty() {
        return Err("that folder has no rosters (a db folder or a roster save)".into());
    }
    let lib = library_dir(install);
    let base = slug(&info.name);
    let mut id = base.clone();
    let mut n = 2;
    while lib.join(&id).exists() {
        id = format!("{base}-{n}");
        n += 1;
    }
    let dest = lib.join(&id);
    let tmp = lib.join(format!(".{id}.importing"));
    let _ = std::fs::remove_dir_all(&tmp);
    let copied = (|| {
        if rosters_only {
            let root = files_root(from);
            for rel in walk(&root).into_iter().filter(|r| is_roster_file(r)) {
                let target = join_rel(&tmp.join("files"), &rel).ok_or("bad file name")?;
                std::fs::create_dir_all(target.parent().unwrap()).map_err(|e| e.to_string())?;
                std::fs::copy(join_rel(&root, &rel).ok_or("bad file name")?, &target).map_err(|e| e.to_string())?;
            }
            // Roster saves keep their place (and the header beside one, which names it).
            for save in &info.roster_saves {
                let rel = save.strip_prefix(from).map_err(|e| e.to_string())?;
                let mut keep = vec![(save.clone(), tmp.join(rel))];
                if let (Some(fname), Some(Ok(t))) = (save.file_name(), save.parent().and_then(|p| p.parent()).and_then(|p| p.parent()).map(|t| t.strip_prefix(from))) {
                    let sg = save.parent().and_then(|p| p.parent()).and_then(|p| p.file_name()).unwrap_or_default();
                    let h = Path::new("Headers").join(sg).join(format!("{}.header", fname.to_string_lossy()));
                    if from.join(t).join(&h).is_file() {
                        keep.push((from.join(t).join(&h), tmp.join(t).join(&h)));
                    }
                }
                for (src, dst) in keep {
                    std::fs::create_dir_all(dst.parent().unwrap()).map_err(|e| e.to_string())?;
                    std::fs::copy(&src, &dst).map_err(|e| e.to_string())?;
                }
            }
            Ok::<(), String>(())
        } else {
            copy_tree(from, &tmp).map_err(|e| e.to_string())
        }
    })();
    if let Err(e) = copied.and_then(|_| std::fs::rename(&tmp, &dest).map_err(|e| e.to_string())) {
        let _ = std::fs::remove_dir_all(&tmp);
        return Err(format!("couldn't copy the mod: {e}"));
    }
    Ok(id)
}

/// Brings one roster save into the library as a mod of its own, named `name`; its id.
pub fn import_roster_save(file: &Path, install: &Path, name: &str) -> Result<String, String> {
    if !crate::roster_saves::is_roster_save(file) {
        return Err("that isn't a roster save (the game's saved rosters start with \"RosterFile\")".into());
    }
    let lib = library_dir(install);
    let base = slug(name);
    let mut id = base.clone();
    let mut n = 2;
    while lib.join(&id).exists() {
        id = format!("{base}-{n}");
        n += 1;
    }
    let fname = file.file_name().ok_or("no file name")?;
    let dir = lib.join(&id).join("save").join(fname);
    std::fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    std::fs::copy(file, dir.join(fname)).map_err(|e| format!("couldn't copy the roster save: {e}"))?;
    rename_mod(install, &id, name)?;
    Ok(id)
}

/// Sets the name a mod shows (its mod.json "name"), keeping the rest of mod.json.
pub fn rename_mod(install: &Path, id: &str, name: &str) -> Result<(), String> {
    let dir = join_rel(&library_dir(install), id).filter(|_| !id.contains(['/', '\\'])).ok_or("no such mod")?;
    let path = dir.join("mod.json");
    let mut meta = std::fs::read(&path).ok().and_then(|b| serde_json::from_slice::<Value>(&b).ok()).filter(Value::is_object).unwrap_or_else(|| serde_json::json!({}));
    meta["name"] = Value::String(name.trim().to_string());
    std::fs::write(&path, serde_json::to_string_pretty(&meta).unwrap()).map_err(|e| format!("couldn't rename it: {e}"))
}

/// Deletes a mod from the library (take mods out of the game first).
pub fn delete_mod(install: &Path, id: &str) -> Result<(), String> {
    let dir = join_rel(&library_dir(install), id).filter(|_| !id.contains(['/', '\\'])).ok_or("no such mod")?;
    std::fs::remove_dir_all(dir).map_err(|e| format!("couldn't remove the mod: {e}"))
}

/// What to lay down: the switched-on mods, first to last (the last wins a
/// file), and the mod whose rosters are used ("" for none).
pub struct Plan<'a> {
    pub enabled: Vec<&'a str>,
    pub roster_mod: &'a str,
}

/// The file each `_mods` path gets: (path, source), later layers winning.
fn planned_files(install: &Path, plan: &Plan) -> Vec<(String, PathBuf)> {
    let lib = library_dir(install);
    // By lowercase path: the same file whatever case each mod spelled it in.
    let mut files: BTreeMap<String, (String, PathBuf)> = BTreeMap::new();
    let mut lay = |id: &str, rosters: bool, others: bool| {
        let Some(dir) = join_rel(&lib, id) else { return };
        let root = files_root(&dir);
        for rel in walk(&root) {
            let roster = is_roster_file(&rel);
            if (roster && rosters) || (!roster && others) {
                if let Some(src) = join_rel(&root, &rel) {
                    files.insert(rel.to_ascii_lowercase(), (rel, src));
                }
            }
        }
    };
    for id in &plan.enabled {
        lay(id, false, true);
    }
    // The rosters picked win every roster file.
    if !plan.roster_mod.is_empty() {
        lay(plan.roster_mod, true, false);
    }
    files.into_values().collect()
}

fn covered_dir(install: &Path) -> PathBuf {
    mods_dir(install).join(".covered")
}

fn manifest(install: &Path) -> PathBuf {
    mods_dir(install).join("modfiles.txt")
}

/// Lays the plan's files into `_mods` (taking out what mods wrote before): the
/// number of files written. A pack's file in the way is kept for `remove_mods`.
pub fn apply_mods(install: &Path, plan: &Plan) -> Result<usize, String> {
    let _guard = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    remove_locked(install);
    let files = planned_files(install, plan);
    if files.is_empty() {
        return Ok(0);
    }
    let mods = mods_dir(install);
    std::fs::create_dir_all(&mods).map_err(|e| format!("can't write {}: {e}", mods.display()))?;
    let mut list = std::fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(manifest(install))
        .map_err(|e| format!("can't write modfiles.txt: {e}"))?;
    for (rel, src) in &files {
        let rel = rel.as_str();
        let target = join_rel(&mods, rel).ok_or("bad file name")?;
        if let Some(parent) = target.parent() {
            let _ = std::fs::create_dir_all(parent);
        }
        if target.exists() {
            // A pack's file: kept, and put back when mods come out.
            let keep = join_rel(&covered_dir(install), rel).ok_or("bad file name")?;
            if let Some(parent) = keep.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            std::fs::rename(&target, &keep).map_err(|e| format!("can't write {}: {e}", target.display()))?;
        }
        // Listed before it's written, so an interrupted one is removed too.
        writeln!(list, "{rel}").map_err(|e| format!("can't write modfiles.txt: {e}"))?;
        if std::fs::hard_link(src, &target).is_err() {
            std::fs::copy(src, &target).map_err(|e| format!("can't write {}: {e}", target.display()))?;
        }
    }
    Ok(files.len())
}

/// Takes out everything mods wrote and puts back the pack files they covered.
pub fn remove_mods(install: &Path) {
    let _guard = LOCK.lock().unwrap_or_else(|e| e.into_inner());
    remove_locked(install);
}

fn remove_locked(install: &Path) {
    let mods = mods_dir(install);
    if let Ok(text) = std::fs::read_to_string(manifest(install)) {
        for rel in text.lines().filter(|l| !l.is_empty()) {
            if let Some(p) = join_rel(&mods, rel) {
                let _ = std::fs::remove_file(p);
            }
        }
    }
    let covered = covered_dir(install);
    for rel in walk(&covered) {
        if let (Some(from), Some(to)) = (join_rel(&covered, &rel), join_rel(&mods, &rel)) {
            if let Some(parent) = to.parent() {
                let _ = std::fs::create_dir_all(parent);
            }
            let _ = std::fs::rename(from, to);
        }
    }
    let _ = std::fs::remove_dir_all(covered);
    let _ = std::fs::remove_file(manifest(install));
}

/// The music a library mod brings (`audio/music` with the .sbs and .sbr), if any.
pub fn mod_music_dir(install: &Path, id: &str) -> Option<PathBuf> {
    let dir = files_root(&join_rel(&library_dir(install), id)?).join("audio").join("music");
    (dir.join("music_samples.sbs").is_file() && dir.join("music_samples.sbr").is_file()).then_some(dir)
}

/// Whether `rel` (a `_mods` path, e.g. "audio/music/music_samples.sbs") was laid down by a mod.
pub fn laid_by_mods(install: &Path, rel: &str) -> bool {
    std::fs::read_to_string(manifest(install)).map(|t| t.lines().any(|l| l.eq_ignore_ascii_case(rel))).unwrap_or(false)
}

/// Where a pack's file a mod covered is kept while mods are laid down.
pub fn covered_file(install: &Path, rel: &str) -> Option<PathBuf> {
    join_rel(&covered_dir(install), rel)
}

/// Whether mods are laid down now.
pub fn mods_applied(install: &Path) -> bool {
    manifest(install).is_file()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn write(path: &Path, data: &[u8]) {
        std::fs::create_dir_all(path.parent().unwrap()).unwrap();
        std::fs::write(path, data).unwrap();
    }

    fn temp(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("rinkside-mods-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        dir
    }

    #[test]
    fn lays_down_in_order_and_puts_pack_files_back() {
        let dir = temp("order");
        let lib = library_dir(&dir);
        write(&lib.join("a/mod.json"), br#"{"name": "Mod A"}"#);
        write(&lib.join("a/files/fe/menu.bin"), b"A");
        write(&lib.join("a/files/db/teams.db"), b"A rosters");
        write(&lib.join("b/fe/menu.bin"), b"B");
        write(&lib.join("b/rendering/logo.rx2"), b"B");
        write(&lib.join("b/readme.txt"), b"not a game file");
        // A roster pack's file already in _mods.
        write(&dir.join("game/_mods/fe/menu.bin"), b"pack");
        write(&dir.join("game/_mods/db/teams.db"), b"pack rosters");

        let mods = list_mods(&dir);
        assert_eq!(mods.iter().map(|m| m.name.as_str()).collect::<Vec<_>>(), ["b", "Mod A"]);
        assert!(mods[1].rosters && !mods[0].rosters);
        assert_eq!(mods[0].files, 2);

        // b after a: b's menu wins; a's rosters stay out (not picked).
        let n = apply_mods(&dir, &Plan { enabled: vec!["a", "b"], roster_mod: "" }).unwrap();
        assert_eq!(n, 2);
        assert_eq!(std::fs::read(dir.join("game/_mods/fe/menu.bin")).unwrap(), b"B");
        assert_eq!(std::fs::read(dir.join("game/_mods/db/teams.db")).unwrap(), b"pack rosters");
        assert!(!dir.join("game/_mods/readme.txt").exists());

        // a's rosters picked, b off.
        apply_mods(&dir, &Plan { enabled: vec!["a"], roster_mod: "a" }).unwrap();
        assert_eq!(std::fs::read(dir.join("game/_mods/fe/menu.bin")).unwrap(), b"A");
        assert_eq!(std::fs::read(dir.join("game/_mods/db/teams.db")).unwrap(), b"A rosters");
        assert!(!dir.join("game/_mods/rendering/logo.rx2").exists());

        remove_mods(&dir);
        assert_eq!(std::fs::read(dir.join("game/_mods/fe/menu.bin")).unwrap(), b"pack");
        assert_eq!(std::fs::read(dir.join("game/_mods/db/teams.db")).unwrap(), b"pack rosters");
        assert!(!mods_applied(&dir));
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn imports_a_roster_folder() {
        let dir = temp("import");
        let src = dir.join("My Rosters 2027");
        write(&src.join("db/teams.db"), b"r");
        write(&src.join("fe/menu.bin"), b"m");
        let id = import_mod(&src, &dir, true).unwrap();
        assert_eq!(id, "my-rosters-2027");
        let m = read_mod(&library_dir(&dir).join(&id)).unwrap();
        assert!(m.rosters);
        assert_eq!(m.files, 1);
        assert_eq!(import_mod(&src, &dir, false).unwrap(), "my-rosters-2027-2");
        assert!(import_mod(&dir.join("game"), &dir, false).is_err());
        delete_mod(&dir, &id).unwrap();
        assert!(delete_mod(&dir, "../x").is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }
}
