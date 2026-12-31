//! "Enhanced graphics" (Settings > Graphics), online and offline: better ice, crowd, glass, snow, player light and gear,
//! made on this PC from the player's own game files (graphics_mod/recipes.rs has what changes in each).
//!
//! It changes the files in game\_compiled itself: the picture packs in _mods still go on top,
//! and it isn't a mod of the Mods page: online play stays on. Before a file is changed, its original is copied to
//! <install>\graphics-backup\; Off puts every original back and removes that folder.
//!
//! `files.txt` there lists each changed file with the hash of what this switch wrote. That
//! tells a file it changed from one an update has replaced since: a replaced file is a new
//! original (On changes it again, Off leaves it alone).

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};

use crate::{join_rel, launcher_log};

mod back_line;
mod image;
mod noise;
mod recipes;
mod rx2;

const BACKUP_DIR: &str = "graphics-backup";
const MARK: &str = "on.txt";
const LIST: &str = "files.txt";
/// The version of the recipes that made the files.
const VERSION: &str = "version.txt";

/// One file it changes.
struct Recipe {
    /// Its path in _compiled.
    rel: String,
    /// The changed file, from the original; None when it isn't a version the recipe knows.
    make: Box<dyn Fn(&[u8]) -> Option<Vec<u8>> + Send + Sync>,
}

/// What `apply` did.
#[derive(Default)]
struct Applied {
    /// Files changed now.
    changed: usize,
    /// Files that already were.
    kept: usize,
    /// Files left as they are: missing, or not a version it knows.
    skipped: Vec<String>,
}

fn hash(data: &[u8]) -> String {
    crate::sha256_hex(data)
}

fn compiled(install: &Path) -> PathBuf {
    install.join("game").join("_compiled")
}

fn backup_dir(install: &Path) -> PathBuf {
    install.join(BACKUP_DIR)
}

pub fn is_on(install: &Path) -> bool {
    backup_dir(install).join(MARK).is_file()
}

/// Turns it on or off: what to tell the player.
pub fn set(install: &Path, on: bool) -> Result<String, String> {
    if on {
        put_on(install)
    } else {
        restore(install).map(|n| format!("Enhanced graphics off: {n} original files put back"))
    }
}

fn put_on(install: &Path) -> Result<String, String> {
    let done = apply(install, &recipes::recipes(), &recipes::together(), recipes::VERSION)?;
    let mut msg = format!("Enhanced graphics on ({} files)", done.changed + done.kept);
    if !done.skipped.is_empty() {
        msg += &format!(". {} files aren't the version it knows and were left alone", done.skipped.len());
        launcher_log::line(format!("enhanced graphics: left alone: {}", done.skipped.join(", ")));
    }
    Ok(msg)
}

/// Whether it is on, as an older launcher made it.
pub fn outdated(install: &Path) -> bool {
    made_by_another(install, recipes::VERSION)
}

/// Makes it as this launcher does.
pub fn update(install: &Path) -> Result<String, String> {
    put_on(install).map(|msg| msg.replacen("Enhanced graphics on", "Enhanced graphics updated", 1))
}

/// Before each game: it stays on after an update put the game's own files back.
pub fn keep(install: &Path) {
    if is_on(install) {
        launcher_log::line(put_on(install).unwrap_or_else(|e| format!("enhanced graphics: {e}")));
    }
}

/// Whether it is on with files another version of the recipes made.
fn made_by_another(install: &Path, version: &str) -> bool {
    is_on(install) && std::fs::read_to_string(backup_dir(install).join(VERSION)).map_or(true, |v| v != version)
}

/// Path -> hash of the changed file.
fn read_list(install: &Path) -> BTreeMap<String, String> {
    std::fs::read_to_string(backup_dir(install).join(LIST))
        .unwrap_or_default()
        .lines()
        .filter_map(|l| l.split_once(' ').map(|(h, rel)| (rel.to_string(), h.to_string())))
        .collect()
}

fn write_list(install: &Path, list: &BTreeMap<String, String>) -> Result<(), String> {
    let text: String = list.iter().map(|(rel, h)| format!("{h} {rel}\r\n")).collect();
    write_whole(&backup_dir(install).join(LIST), text.as_bytes())
}

/// Writes beside the file and renames over it: it is never left half written.
fn write_whole(file: &Path, data: &[u8]) -> Result<(), String> {
    if let Some(p) = file.parent() {
        std::fs::create_dir_all(p).map_err(|e| format!("couldn't make {}: {e}", p.display()))?;
    }
    let mut tmp = file.as_os_str().to_owned();
    tmp.push(".part");
    std::fs::write(&tmp, data).and_then(|_| std::fs::rename(&tmp, file)).map_err(|e| {
        let _ = std::fs::remove_file(&tmp);
        format!("couldn't write {} (is the game open?): {e}", file.display())
    })
}

fn paths(install: &Path, rel: &str) -> Result<(PathBuf, PathBuf), String> {
    let file = join_rel(&compiled(install), rel).ok_or("bad file name")?;
    let saved = join_rel(&backup_dir(install).join("files"), rel).ok_or("bad file name")?;
    Ok((file, saved))
}

/// Switches it on, or makes sure it still is (after an update). The files of each
/// `together` group are changed all or none, in that order (`restore` takes later paths off first).
/// Files from another `version` of the recipes that come out differently now are made again.
fn apply(install: &Path, recipes: &[Recipe], together: &[Vec<String>], version: &str) -> Result<Applied, String> {
    write_whole(
        &backup_dir(install).join(MARK),
        b"Enhanced graphics is on. Originals of the changed files are in files\\.\r\n",
    )?;
    let mut list = read_list(install);
    if made_by_another(install, version) {
        take_off_changed(install, recipes, together, &mut list)?;
    }
    let mut done = Applied::default();
    let mut left = Vec::new();
    // Made while checking a group, so that nothing is worked out twice.
    let mut made = BTreeMap::new();
    for group in together {
        let mut all = true;
        for r in recipes.iter().filter(|r| group.contains(&r.rel)) {
            match all.then(|| ready(install, r, &list)).transpose()? {
                Some(Ready::Changed) => {}
                Some(Ready::Can(new)) => {
                    made.insert(&r.rel, new);
                }
                Some(Ready::No) | None => all = false,
            }
        }
        if !all {
            for rel in group.iter().rev() {
                take_off(install, rel, &mut list)?;
            }
            left.extend(group);
        }
    }
    let place = |r: &Recipe| together.iter().flatten().position(|t| *t == r.rel).map_or(0, |i| i + 1);
    let mut order: Vec<&Recipe> = recipes.iter().collect();
    order.sort_by_key(|r| place(r));
    for r in order {
        if left.contains(&&r.rel) {
            done.skipped.push(r.rel.clone());
            continue;
        }
        let (file, saved) = paths(install, &r.rel)?;
        let now = match std::fs::read(&file) {
            Ok(b) => b,
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
                done.skipped.push(r.rel.clone());
                continue;
            }
            Err(e) => return Err(format!("couldn't read {}: {e}", file.display())),
        };
        if saved.is_file() && list.get(&r.rel) == Some(&hash(&now)) {
            done.kept += 1;
            continue;
        }
        let Some(new) = made.remove(&r.rel).or_else(|| (r.make)(&now)) else {
            done.skipped.push(r.rel.clone());
            continue;
        };
        write_whole(&saved, &now)?;
        // Listed before it's written: an interrupted start leaves an original, which the
        // next one sees isn't the listed file.
        list.insert(r.rel.clone(), hash(&new));
        write_list(install, &list)?;
        write_whole(&file, &new)?;
        done.changed += 1;
    }
    write_whole(&backup_dir(install).join(VERSION), version.as_bytes())?;
    Ok(done)
}

/// Puts back one file's original, for `apply` to make it again.
fn take_off(install: &Path, rel: &str, list: &mut BTreeMap<String, String>) -> Result<(), String> {
    if let Some(written) = list.get(rel).cloned() {
        restore_file(install, rel, &written)?;
        list.remove(rel);
        write_list(install, list)?;
    }
    Ok(())
}

/// The originals back of every file these recipes make differently, or no longer change.
fn take_off_changed(
    install: &Path,
    recipes: &[Recipe],
    together: &[Vec<String>],
    list: &mut BTreeMap<String, String>,
) -> Result<(), String> {
    let mut old = Vec::new();
    for (rel, written) in list.iter() {
        // One of its group is enough.
        if together.iter().any(|g| g.contains(rel) && old.iter().any(|o| g.contains(o))) {
            continue;
        }
        let new = match recipes.iter().find(|r| r.rel == *rel) {
            Some(r) => std::fs::read(paths(install, rel)?.1).ok().and_then(|b| (r.make)(&b)),
            None => None,
        };
        if new.map(|b| hash(&b)).as_ref() != Some(written) {
            old.push(rel.clone());
        }
    }
    for group in together {
        if old.iter().any(|rel| group.contains(rel)) {
            old.extend(group.iter().cloned());
        }
    }
    old.sort();
    old.dedup();
    for rel in old.iter().rev() {
        take_off(install, rel, list)?;
    }
    Ok(())
}

enum Ready {
    /// The file is changed already.
    Changed,
    /// It can be: the new file.
    Can(Vec<u8>),
    /// Missing, or not a version the recipe knows.
    No,
}

fn ready(install: &Path, r: &Recipe, list: &BTreeMap<String, String>) -> Result<Ready, String> {
    let (file, saved) = paths(install, &r.rel)?;
    match std::fs::read(&file) {
        Ok(b) if saved.is_file() && list.get(&r.rel) == Some(&hash(&b)) => Ok(Ready::Changed),
        Ok(b) => Ok((r.make)(&b).map_or(Ready::No, Ready::Can)),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(Ready::No),
        Err(e) => Err(format!("couldn't read {}: {e}", file.display())),
    }
}

/// Puts the original of `rel` back, unless the file isn't the one the switch wrote (an update
/// replaced it): whether it did.
fn restore_file(install: &Path, rel: &str, written: &str) -> Result<bool, String> {
    let (file, saved) = paths(install, rel)?;
    let now = match std::fs::read(&file) {
        Ok(b) => Some(b),
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => None,
        Err(e) => return Err(format!("couldn't read {}: {e}", file.display())),
    };
    if now.is_some_and(|b| hash(&b) != written) {
        return Ok(false);
    }
    let orig = std::fs::read(&saved).map_err(|e| format!("couldn't read the original {}: {e}", saved.display()))?;
    write_whole(&file, &orig)?;
    if std::fs::read(&file).map(|b| b != orig).unwrap_or(true) {
        return Err(format!("{} didn't come back as it was; its original is still in {BACKUP_DIR}", file.display()));
    }
    Ok(true)
}

/// Switches it off: every original back, then the backups go. How many files. On an
/// error the backups all stay, and Off can be tried again.
fn restore(install: &Path) -> Result<usize, String> {
    let mut n = 0;
    for (rel, written) in read_list(install).into_iter().rev() {
        if restore_file(install, &rel, &written)? {
            n += 1;
        }
    }
    let dir = backup_dir(install);
    if dir.exists() {
        std::fs::remove_dir_all(&dir).map_err(|e| format!("the originals are back, but {} couldn't be removed: {e}", dir.display()))?;
    }
    Ok(n)
}
