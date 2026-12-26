//! The game's music: `game/audio/music/music_samples.sbs` holds every song
//! (EA SndPlayer streams, each starting `48 00 00 0C`, one after another), and
//! the end of `music_samples.sbr` is the table of where each starts: a count
//! (big-endian u32 at 0x1C), then that many big-endian u32 offsets into the
//! .sbs, last in the file, in .sbs order.
//!
//! The game's own music is `_compiled/audio/music`; RinkSide's packs
//! bring their own (`_mods/audio/music`, the "music" chunk). The songs the
//! player puts in go into the "My music" mod (`<install>/mods/my-music`), a
//! copy of those two files with the new streams in place and the moved
//! offsets, laid down over the packs like any mod. Removing it, or a song
//! from it, brings back RinkSide's.
//!
//! Edited WAVs become streamed PCM SPS here, or compressed SPS with optional
//! Sound eXchange on Windows. Other codecs use vgmstream-cli for previews.

use serde::Serialize;
use serde_json::{Map, Value};
use std::collections::BTreeMap;
use std::io::{Read, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Arc;

const SBS: &str = "music_samples.sbs";
const SBR: &str = "music_samples.sbr";
const NAMES: &str = "music_names.json";
/// The menu songs' names in the game (Artist / Title of each "MenuTunes" entry).
const BOX: &str = "music_musicboxdata.bin";
/// The mod the player's songs go into.
pub const MOD_ID: &str = "my-music";

/// The slots: which sound each is, its category and what it was on the disc
/// (music_catalog.json, from the community's sound tables).
const CATALOG: &str = include_str!("music_catalog.json");

#[derive(Clone, Debug, Default, PartialEq, Serialize)]
pub struct Slot {
    pub index: usize,
    pub sound_id: String,
    /// "Menu Music", "Intro Music", "Team Goal Music", "Shared Goal Music",
    /// "Away Goal Music", "General Arena Music", "Organ", "Anthems", "NHL 94 Mode Music", "Other".
    pub category: String,
    /// When it plays, or what it was on the disc.
    pub description: String,
    /// The song in it now: "Title - Artist" (or what's known of it).
    pub song: String,
    /// RinkSide's song in it, the same way.
    pub base_song: String,
    /// When it plays, or what to know before replacing it ("" when nothing).
    pub note: String,
    pub size: u64,
    /// The player put a song of their own in.
    pub changed: bool,
}

/// Where the music is before the player's songs: the last switched-on mod's that has music
/// (see `set_music_under`), else RinkSide's own (kept by the launcher, see
/// `keep_rinkside_music`), else the game's own.
pub fn base_dir(install: &Path) -> PathBuf {
    if let Some(dir) = under_mod(install).and_then(|id| crate::mods::mod_music_dir(install, &id)) {
        return dir;
    }
    keep_rinkside_music(install);
    let kept = rinkside_dir(install);
    if kept.join(SBS).is_file() && kept.join(SBR).is_file() {
        kept
    } else {
        crate::paths::game_data_dir(install).join("_compiled").join("audio").join("music")
    }
}

/// My music's record of what it's built on: the mod's id ("" for RinkSide's) and that
/// music's .sbs size, a line each.
fn under_path(install: &Path) -> PathBuf {
    crate::mods::library_dir(install).join(MOD_ID).join("under.txt")
}

fn under_mod(install: &Path) -> Option<String> {
    let text = std::fs::read_to_string(under_path(install)).ok()?;
    let id = text.lines().next()?.trim().to_string();
    (!id.is_empty()).then_some(id)
}

/// The player's own songs, one .sps a slot (`<slot>.sps`), beside the mod's files.
fn songs_dir(install: &Path) -> PathBuf {
    crate::mods::library_dir(install).join(MOD_ID).join("songs")
}

/// Before mods are laid down, with the switched-on mods in order (My music not among them):
/// My music is built on the music of the last of them that has some, else RinkSide's, so it
/// changes only the player's songs and leaves every other song as that mod has it. Rebuilt
/// only when what's under it changed.
pub fn set_music_under(install: &Path, enabled: &[String]) -> Result<(), String> {
    let names = read_names(install);
    let work = work_dir(install);
    if names.is_empty() || !work.join(SBS).is_file() {
        return Ok(());
    }
    // My music from an older launcher: its songs only in its .sbs, kept as .sps first.
    let songs = songs_dir(install);
    for k in names.keys() {
        let Ok(i) = k.parse::<usize>() else { continue };
        let sps = songs.join(format!("{i}.sps"));
        if !sps.is_file() {
            extract_slot(install, i, false, &sps)?;
        }
    }
    let id = enabled.iter().rev().find(|id| id.as_str() != MOD_ID && crate::mods::mod_music_dir(install, id).is_some()).cloned().unwrap_or_default();
    let old = std::fs::read_to_string(under_path(install)).unwrap_or_default();
    let _ = std::fs::write(under_path(install), format!("{id}\n"));
    let size = std::fs::metadata(base_dir(install).join(SBS)).map(|m| m.len()).unwrap_or(0);
    let record = format!("{id}\n{size}\n");
    if old == record && work.join(BOX).is_file() {
        return Ok(());
    }
    // Built again on what's under it now, with the player's songs in their slots.
    let mut changes = BTreeMap::new();
    for (k, n) in &names {
        let Ok(i) = k.parse::<usize>() else { continue };
        let data = std::fs::read(songs.join(format!("{i}.sps"))).map_err(|e| format!("can't read your song {i}: {e}"))?;
        let t = |f: &str| n.get(f).and_then(Value::as_str).unwrap_or("").to_string();
        changes.insert(i, Some(NewSong { data: data.into(), title: t("title"), artist: t("artist") }));
    }
    for f in [SBS, SBR, BOX] {
        writable(&work.join(f));
        let _ = std::fs::remove_file(work.join(f));
    }
    let result = replace_slots(install, &changes);
    let _ = std::fs::write(under_path(install), if result.is_ok() { record } else { format!("{id}\n") });
    result
}

/// The launcher's copy of the music RinkSide ships (its packs' `_mods/audio/music`), so
/// a song can go back to RinkSide's even while the packs are out (2014-15 rosters) or
/// the "My music" mod is laid over them.
fn rinkside_dir(install: &Path) -> PathBuf {
    install.join("rinkside-music")
}

/// Keeps a copy of RinkSide's music whenever `_mods/audio/music` has it: the files there
/// that no mod laid down (or the ones a mod covered). Hard links when it can.
pub fn keep_rinkside_music(install: &Path) {
    let mods = crate::paths::game_data_dir(install).join("_mods");
    let rel = |f: &str| format!("audio/music/{f}");
    let source = |f: &str| -> Option<PathBuf> {
        if crate::mods::laid_by_mods(install, &rel(f)) {
            crate::mods::covered_file(install, &rel(f)).filter(|p| p.is_file())
        } else {
            Some(mods.join("audio").join("music").join(f)).filter(|p| p.is_file())
        }
    };
    let (Some(sbs), Some(sbr)) = (source(SBS), source(SBR)) else { return };
    let kept = rinkside_dir(install);
    let same = |a: &Path, b: &Path| match (std::fs::metadata(a), std::fs::metadata(b)) {
        (Ok(x), Ok(y)) => x.len() == y.len() && x.modified().ok() == y.modified().ok(),
        _ => false,
    };
    let mut files = vec![(SBS, sbs), (SBR, sbr)];
    if let Some(b) = source(BOX) {
        files.push((BOX, b));
    }
    if files.iter().all(|(f, src)| same(src, &kept.join(f))) {
        return;
    }
    if std::fs::create_dir_all(&kept).is_err() {
        return;
    }
    for (f, src) in files {
        let to = kept.join(f);
        let _ = std::fs::remove_file(&to);
        if std::fs::hard_link(&src, &to).is_err() && std::fs::copy(&src, &to).is_err() {
            crate::launcher_log::line(format!("music: couldn't keep a copy of RinkSide's {f}"));
        }
    }
}

/// The "My music" mod's copy.
pub fn work_dir(install: &Path) -> PathBuf {
    crate::mods::library_dir(install).join(MOD_ID).join("files").join("audio").join("music")
}

/// The music as the game will have it: the player's copy, else the base.
fn current_dir(install: &Path) -> PathBuf {
    let work = work_dir(install);
    if work.join(SBS).is_file() && work.join(SBR).is_file() { work } else { base_dir(install) }
}

/// The .sbs offsets in `sbr`: (where the table starts, the offsets).
fn read_table(sbr: &[u8]) -> Result<(usize, Vec<u64>), String> {
    let bad = || "music_samples.sbr isn't the format this knows".to_string();
    if sbr.len() < 0x20 || &sbr[..4] != b"SBKR" {
        return Err(bad());
    }
    let count = u32::from_be_bytes(sbr[0x1C..0x20].try_into().unwrap()) as usize;
    let start = sbr.len().checked_sub(count * 4).filter(|&s| s >= 0x20).ok_or_else(bad)?;
    let offsets: Vec<u64> = sbr[start..]
        .chunks_exact(4)
        .map(|c| u32::from_be_bytes(c.try_into().unwrap()) as u64)
        .collect();
    if offsets.windows(2).any(|w| w[0] > w[1]) {
        return Err(bad());
    }
    Ok((start, offsets))
}

/// Each slot's (offset, size) in an .sbs of `sbs_len` bytes.
fn spans(offsets: &[u64], sbs_len: u64) -> Vec<(u64, u64)> {
    offsets
        .iter()
        .enumerate()
        .map(|(i, &o)| (o, offsets.get(i + 1).copied().unwrap_or(sbs_len).saturating_sub(o)))
        .collect()
}

fn read_spans(dir: &Path) -> Result<Vec<(u64, u64)>, String> {
    let sbr = std::fs::read(dir.join(SBR)).map_err(|_| format!("the game has no {SBR} in {}", dir.display()))?;
    let len = std::fs::metadata(dir.join(SBS)).map_err(|_| format!("the game has no {SBS}"))?.len();
    let (_, offsets) = read_table(&sbr)?;
    Ok(spans(&offsets, len))
}

/// The names of the player's songs, beside the mod's files (not laid into the game).
fn names_path(install: &Path) -> PathBuf {
    crate::mods::library_dir(install).join(MOD_ID).join(NAMES)
}

fn read_names(install: &Path) -> Map<String, Value> {
    match std::fs::read(names_path(install)).ok().and_then(|b| serde_json::from_slice(&b).ok()) {
        Some(Value::Object(m)) => m,
        _ => Map::new(),
    }
}

/// Before mods are laid down: My music gets its names file if it has songs but none yet
/// (made by an older launcher, or with no names given).
pub fn ensure_music_box(install: &Path) {
    let work = work_dir(install);
    if work.join(SBS).is_file() && !work.join(BOX).is_file() {
        if let Err(e) = update_music_box(install, &read_names(install)) {
            crate::launcher_log::line(format!("music: couldn't write My music's names file: {e}"));
        }
    }
}

/// Every slot, with the song in it now.
pub fn list_slots(install: &Path) -> Result<Vec<Slot>, String> {
    let dir = current_dir(install);
    let now = read_spans(&dir)?;
    let catalog: Vec<Value> = serde_json::from_str(CATALOG).unwrap_or_default();
    let names = read_names(install);
    let base = read_spans(&base_dir(install)).ok();
    Ok(now
        .iter()
        .enumerate()
        .map(|(i, &(_, size))| {
            let c = catalog.get(i).cloned().unwrap_or(Value::Null);
            let text = |k: &str| c.get(k).and_then(Value::as_str).unwrap_or("").to_string();
            let stock = c.get("stock").and_then(Value::as_u64).unwrap_or(0);
            let _ = (&base, stock);
            let changed = names.contains_key(&i.to_string());
            let label = |title: &str, artist: &str| match (title.trim(), artist.trim()) {
                ("", "") => String::new(),
                (t, "") => t.to_string(),
                ("", a) => a.to_string(),
                (t, a) => format!("{t} - {a}"),
            };
            // RinkSide's song, from the sound table.
            let rinkside = match label(&text("title"), &text("artist")) {
                l if l.is_empty() => text("desc"),
                l => l,
            };
            // A song the player put in, a known song by its size, or the disc's.
            let song = match names.get(&i.to_string()) {
                Some(n) => {
                    let t = |k: &str| n.get(k).and_then(Value::as_str).unwrap_or("").to_string();
                    match label(&t("title"), &t("artist")) {
                        l if l.is_empty() => "A song of your own".to_string(),
                        l => l,
                    }
                }
                None => rinkside.clone(),
            };
            Slot {
                index: i,
                sound_id: text("id"),
                category: match text("cat") {
                    s if s.is_empty() => "Other".into(),
                    s => s,
                },
                description: text("desc"),
                base_song: rinkside,
                note: text("note"),
                song,
                size,
                changed,
            }
        })
        .collect())
}

fn read_at(path: &Path, offset: u64, size: u64) -> Result<Vec<u8>, String> {
    let mut f = std::fs::File::open(path).map_err(|e| format!("can't read {}: {e}", path.display()))?;
    f.seek(SeekFrom::Start(offset)).map_err(|e| e.to_string())?;
    let mut buf = vec![0u8; size as usize];
    f.read_exact(&mut buf).map_err(|e| format!("can't read {}: {e}", path.display()))?;
    Ok(buf)
}

/// Writes slot `index` as a stand-alone stream (.sps) to `out`; `base`: the
/// song RinkSide has in it rather than the player's.
pub fn extract_slot(install: &Path, index: usize, base: bool, out: &Path) -> Result<(), String> {
    let dir = if base { base_dir(install) } else { current_dir(install) };
    let (sbr, sbs) = (dir.join(SBR), dir.join(SBS));
    let len = std::fs::metadata(&sbs).map_err(|e| e.to_string())?.len();
    let table = std::fs::read(&sbr).map_err(|e| e.to_string())?;
    let (offset, size) = *spans(&read_table(&table)?.1, len).get(index).ok_or("no such song slot")?;
    let data = read_at(&sbs, offset, size)?;
    if let Some(p) = out.parent() {
        let _ = std::fs::create_dir_all(p);
    }
    std::fs::write(out, data).map_err(|e| e.to_string())
}

/// A song the player puts in: the stream (.sps), and its title and artist to show ("" for none).
#[derive(Clone)]
pub struct NewSong {
    /// A single menu replacement is used by several slots. Share the PCM buffer.
    pub data: Arc<[u8]>,
    pub title: String,
    pub artist: String,
}

/// What a slot gets: a new song, or None for RinkSide's.
pub type Replacement = Option<NewSong>;

/// Writes the "My music" copy with the slots in `changes` replaced (from the
/// current music); nothing is replaced unless both new files are written.
pub fn replace_slots(install: &Path, changes: &BTreeMap<usize, Replacement>) -> Result<(), String> {
    let (from, base, dir) = (current_dir(install), base_dir(install), work_dir(install));
    std::fs::create_dir_all(&dir).map_err(|e| format!("can't write {}: {e}", dir.display()))?;
    let meta = dir.parent().and_then(Path::parent).and_then(Path::parent).map(|m| m.join("mod.json"));
    if let Some(meta) = meta.filter(|m| !m.is_file()) {
        let _ = std::fs::write(meta, r#"{"name": "My music", "description": "Songs put in on the Music page"}"#);
    }
    let (src_sbs, src_sbr) = (from.join(SBS), from.join(SBR));
    let (sbs_path, sbr_path) = (dir.join(SBS), dir.join(SBR));
    let sbr = std::fs::read(&src_sbr).map_err(|e| e.to_string())?;
    let (table_at, offsets) = read_table(&sbr)?;
    let len = std::fs::metadata(&src_sbs).map_err(|e| e.to_string())?.len();
    let now = spans(&offsets, len);
    let base_sbs = base.join(SBS);
    let disc_len = std::fs::metadata(&base_sbs).map_err(|e| e.to_string())?.len();
    let disc = spans(&read_table(&std::fs::read(base.join(SBR)).map_err(|e| e.to_string())?)?.1, disc_len);
    for (&i, r) in changes {
        if i >= now.len() {
            return Err("no such song slot".into());
        }
        if let Some(NewSong { data, .. }) = r {
            if data.len() < 16 || data[0] != 0x48 {
                return Err("that isn't a converted song (.sps)".into());
            }
        }
    }

    let new_sbs = dir.join(format!("{SBS}.new"));
    let result = (|| -> Result<Vec<u64>, String> {
        let mut src = std::fs::File::open(&src_sbs).map_err(|e| e.to_string())?;
        let mut out = std::io::BufWriter::new(std::fs::File::create(&new_sbs).map_err(|e| e.to_string())?);
        let w = |out: &mut std::io::BufWriter<std::fs::File>, b: &[u8]| out.write_all(b).map_err(|e| format!("can't write the music: {e}"));
        // The header before the first song.
        let first = now.first().map(|s| s.0).unwrap_or(0);
        let mut head = vec![0u8; first as usize];
        src.read_exact(&mut head).map_err(|e| e.to_string())?;
        w(&mut out, &head)?;
        let mut pos = first;
        let mut new_offsets = Vec::with_capacity(now.len());
        for (i, &(offset, size)) in now.iter().enumerate() {
            new_offsets.push(pos);
            let original;
            let data: &[u8] = match changes.get(&i) {
                Some(Some(song)) => &song.data,
                Some(None) => {
                    let (o, n) = *disc.get(i).ok_or("RinkSide's music has fewer songs")?;
                    original = read_at(&base_sbs, o, n)?;
                    &original
                }
                None => {
                    original = read_at(&src_sbs, offset, size)?;
                    &original
                }
            };
            w(&mut out, data)?;
            pos += data.len() as u64;
            // Songs start on 16-byte boundaries, as on the disc.
            let pad = (16 - pos % 16) % 16;
            if pad > 0 && i + 1 < now.len() {
                w(&mut out, &vec![0u8; pad as usize])?;
                pos += pad;
            }
        }
        out.flush().map_err(|e| e.to_string())?;
        if pos > u32::MAX as u64 {
            return Err("the music would be bigger than the game can address (4 GB)".into());
        }
        Ok(new_offsets)
    })();
    let new_offsets = match result {
        Ok(o) => o,
        Err(e) => {
            let _ = std::fs::remove_file(&new_sbs);
            return Err(e);
        }
    };
    let mut table = sbr[..table_at].to_vec();
    for o in new_offsets {
        table.extend_from_slice(&(o as u32).to_be_bytes());
    }
    let new_sbr = dir.join(format!("{SBR}.new"));
    std::fs::write(&new_sbr, &table).map_err(|e| e.to_string())?;
    writable(&sbs_path);
    writable(&sbr_path);
    std::fs::rename(&new_sbs, &sbs_path).map_err(|e| format!("can't write {}: {e}", sbs_path.display()))?;
    std::fs::rename(&new_sbr, &sbr_path).map_err(|e| format!("can't write {}: {e}", sbr_path.display()))?;

    // The names of what the player put in, with its size (a later change by other means shows as unknown).
    let mut names = read_names(install);
    for (i, r) in changes {
        match r {
            Some(song) => {
                names.insert(i.to_string(), serde_json::json!({"title": song.title, "artist": song.artist, "size": song.data.len()}));
                let _ = std::fs::create_dir_all(songs_dir(install));
                let _ = std::fs::write(songs_dir(install).join(format!("{i}.sps")), &song.data);
            }
            None => {
                names.remove(&i.to_string());
                let _ = std::fs::remove_file(songs_dir(install).join(format!("{i}.sps")));
            }
        }
    }
    let _ = std::fs::write(names_path(install), Value::Object(names.clone()).to_string());
    update_music_box(install, &names)?;
    // The first import already used the base bank. Avoid reading every PCM slot
    // back into memory and rebuilding it a second time on the next Play.
    if from == base {
        let id = under_mod(install).unwrap_or_default();
        let _ = std::fs::write(under_path(install), format!("{id}\n{disc_len}\n"));
    }
    Ok(())
}

/// Writes the menu songs' names the player gave into the "My music" copy of
/// music_musicboxdata.bin (from RinkSide's, else the game's), or takes it out when
/// every menu song has its own name again.
fn update_music_box(install: &Path, names: &Map<String, Value>) -> Result<(), String> {
    let catalog: Vec<Value> = serde_json::from_str(CATALOG).unwrap_or_default();
    // Box entry -> (artist, title), from the first named slot of that menu song.
    let mut wanted: BTreeMap<usize, (String, String)> = BTreeMap::new();
    for (k, n) in names {
        let Some(b) = k.parse::<usize>().ok().and_then(|i| catalog.get(i)).and_then(|c| c.get("box")).and_then(Value::as_u64) else {
            continue;
        };
        let t = |f: &str| n.get(f).and_then(Value::as_str).unwrap_or("").trim().to_string();
        if !(t("title").is_empty() && t("artist").is_empty()) {
            wanted.entry(b as usize).or_insert((t("artist"), t("title")));
        }
    }
    let out = work_dir(install).join(BOX);
    // With songs of the player's in, My music always carries its own names file (RinkSide's
    // names where the player gave none): else another mod's could win, with its titles.
    if wanted.is_empty() && !work_dir(install).join(SBS).is_file() {
        let _ = std::fs::remove_file(&out);
        return Ok(());
    }
    let base = [base_dir(install), crate::paths::game_data_dir(install).join("_compiled").join("audio").join("music")]
        .into_iter()
        .map(|d| d.join(BOX))
        .find(|p| p.is_file());
    // No names file to change (not a full game folder): the songs still go in.
    let Some(base) = base else { return Ok(()) };
    let data = std::fs::read(&base).map_err(|e| format!("can't read {}: {e}", base.display()))?;
    let entries = box_entries(&data);
    let list: Vec<(String, String)> = entries
        .iter()
        .enumerate()
        .map(|(i, e)| match wanted.get(&i) {
            Some((a, t)) => (if a.is_empty() { e.artist.clone() } else { a.clone() }, if t.is_empty() { e.title.clone() } else { t.clone() }),
            None => (e.artist.clone(), e.title.clone()),
        })
        .collect();
    let new = write_box_names(&data, &list)?;
    std::fs::create_dir_all(work_dir(install)).map_err(|e| e.to_string())?;
    writable(&out);
    std::fs::write(&out, new).map_err(|e| format!("can't write {}: {e}", out.display()))
}

/// One menu song's names in music_musicboxdata.bin: each value, where it starts and
/// how many bytes it has (with the zeros after it, up to the next field).
#[derive(Clone, Debug, PartialEq)]
struct BoxEntry {
    artist: String,
    artist_at: usize,
    artist_len: usize,
    title: String,
    title_at: Option<usize>,
    title_len: usize,
}

/// The value after a field name: its start (zeros skipped), its end (its zero), its room.
fn box_value(d: &[u8], after: usize) -> (usize, usize, usize) {
    let mut start = after;
    while start < d.len() && d[start] == 0 {
        start += 1;
    }
    let end = d[start.min(d.len())..].iter().position(|&b| b == 0).map(|p| start + p).unwrap_or(d.len());
    let mut room_end = (end + 1).min(d.len());
    while room_end < d.len() && d[room_end] == 0 {
        room_end += 1;
    }
    (start, end, room_end - start)
}

/// The entries in file order (as Heck's Music Replacer reads them: each "Artist", then its "Title").
fn box_entries(d: &[u8]) -> Vec<BoxEntry> {
    let find = |hay: &[u8], needle: &[u8], from: usize| hay.get(from..).and_then(|h| h.windows(needle.len()).position(|w| w == needle)).map(|p| p + from);
    let mut out = Vec::new();
    let mut pos = 0;
    while let Some(i) = find(d, b"Artist\0", pos) {
        let (a, a_end, a_len) = box_value(d, i + 7);
        let mut e = BoxEntry {
            artist: String::from_utf8_lossy(&d[a..a_end]).into_owned(),
            artist_at: a,
            artist_len: a_len,
            title: String::new(),
            title_at: None,
            title_len: 0,
        };
        if let Some(t) = find(&d[..(a_end + 512).min(d.len())], b"Title\0", a_end) {
            let (s, end, len) = box_value(d, t + 6);
            e.title = String::from_utf8_lossy(&d[s..end]).into_owned();
            e.title_at = Some(s);
            e.title_len = len;
        }
        out.push(e);
        pos = i + 1;
    }
    out
}

/// Writes every entry's (artist, title): in place when it fits, else made room for (a
/// multiple of 4 bytes, so the tables after stay aligned) with every pointer past it moved.
fn write_box_names(data: &[u8], names: &[(String, String)]) -> Result<Vec<u8>, String> {
    let entries = box_entries(data);
    if entries.len() != names.len() {
        return Err("music_musicboxdata.bin isn't laid out as expected".into());
    }
    let find = |needle: &[u8]| data.windows(needle.len()).position(|w| w == needle);
    let data_start = find(b"Artist\0").ok_or("music_musicboxdata.bin has no song names")?;
    let old_size = data.len();
    let mut d = data.to_vec();
    let rd = |d: &[u8], i: usize| u32::from_be_bytes(d[i..i + 4].try_into().unwrap()) as usize;
    let is_ptr = |v: usize| (data_start..old_size).contains(&v);

    // Some entries point one byte early (at the name's zero), so the game shows no artist: fix those.
    let ptrs: std::collections::BTreeSet<usize> = (0..old_size.saturating_sub(3)).step_by(4).map(|i| rd(&d, i)).filter(|&v| is_ptr(v)).collect();
    for e in &entries {
        let a = e.artist_at;
        if a > 0 && !ptrs.contains(&a) && ptrs.contains(&(a - 1)) && a - 1 >= data_start {
            if let Some(i) = (0..old_size.saturating_sub(3)).step_by(4).find(|&i| rd(&d, i) == a - 1) {
                d[i..i + 4].copy_from_slice(&(a as u32).to_be_bytes());
            }
        }
    }

    let bytes = |text: &str, room: usize| {
        let mut raw = text.as_bytes().to_vec();
        raw.push(0);
        if raw.len() > room {
            let grow = (raw.len() - room).div_ceil(4) * 4;
            raw.resize(room + grow, 0);
        }
        raw
    };
    let mut ops: Vec<(usize, usize, Vec<u8>)> = Vec::new();
    for (e, (artist, title)) in entries.iter().zip(names) {
        if *artist != e.artist {
            ops.push((e.artist_at, e.artist_len, bytes(artist, e.artist_len)));
        }
        if let (Some(at), true) = (e.title_at, *title != e.title) {
            ops.push((at, e.title_len, bytes(title, e.title_len)));
        }
    }
    // How far a pointer to each old position moves.
    let mut shift = vec![0usize; old_size + 1];
    for (at, room, new) in &ops {
        if new.len() > *room && at + room <= old_size {
            shift[at + room] += new.len() - room;
        }
    }
    for x in 1..=old_size {
        shift[x] += shift[x - 1];
    }
    ops.sort_by(|a, b| b.0.cmp(&a.0));
    for (at, room, new) in &ops {
        let mut piece = new.clone();
        if piece.len() < *room {
            piece.resize(*room, 0);
        }
        d.splice(*at..*at + *room, piece);
    }
    for i in (0..d.len().saturating_sub(3)).step_by(4) {
        let v = rd(&d, i);
        if is_ptr(v) && shift[v] != 0 {
            d[i..i + 4].copy_from_slice(&((v + shift[v]) as u32).to_be_bytes());
        }
    }
    Ok(d)
}

/// Files copied off a disc can be read-only, which stops them being replaced on Windows.
fn writable(path: &Path) {
    if let Ok(meta) = std::fs::metadata(path) {
        let mut perms = meta.permissions();
        if perms.readonly() {
            #[allow(clippy::permissions_set_readonly_false)]
            perms.set_readonly(false);
            let _ = std::fs::set_permissions(path, perms);
        }
    }
}

/// Every song back to RinkSide's: the "My music" mod goes (take mods out first).
pub fn restore_all(install: &Path) -> Result<(), String> {
    let dir = crate::mods::library_dir(install).join(MOD_ID);
    if dir.is_dir() {
        std::fs::remove_dir_all(&dir).map_err(|e| format!("can't remove {}: {e}", dir.display()))?;
    }
    Ok(())
}

// ------------------------------------------------------------ .wav editing --

/// A PCM .wav: its format and where its samples are.
struct Wav {
    channels: u16,
    rate: u32,
    bits: u16,
    float: bool,
    data_at: u64,
    data_len: u64,
}

fn read_wav_header(path: &Path) -> Result<Wav, String> {
    let bad = || "choose a PCM WAV (8, 16, 24 or 32 bit) or a 32-bit float WAV".to_string();
    let mut f = std::fs::File::open(path).map_err(|e| e.to_string())?;
    let mut head = [0u8; 12];
    f.read_exact(&mut head).map_err(|_| bad())?;
    if &head[..4] != b"RIFF" || &head[8..12] != b"WAVE" {
        return Err(bad());
    }
    let (mut fmt, mut pos) = (None, 12u64);
    loop {
        let mut ch = [0u8; 8];
        if f.read_exact(&mut ch).is_err() {
            return Err(bad());
        }
        let len = u32::from_le_bytes(ch[4..8].try_into().unwrap()) as u64;
        pos += 8;
        match &ch[..4] {
            b"fmt " => {
                if len < 16 {
                    return Err(bad());
                }
                let mut b = [0u8; 26];
                f.read_exact(&mut b[..len.min(26) as usize]).map_err(|_| bad())?;
                let tag = u16::from_le_bytes([b[0], b[1]]);
                let tag = if tag == 0xFFFE && len >= 26 { u16::from_le_bytes([b[24], b[25]]) } else { tag };
                fmt = Some((tag, u16::from_le_bytes([b[2], b[3]]), u32::from_le_bytes(b[4..8].try_into().unwrap()), u16::from_le_bytes([b[14], b[15]])));
            }
            b"data" => {
                let (tag, channels, rate, bits) = fmt.ok_or_else(bad)?;
                let float = tag == 3;
                if !(tag == 1 && matches!(bits, 8 | 16 | 24 | 32) || float && bits == 32)
                    || !(1..=64).contains(&channels)
                    || !(1..=200_000).contains(&rate)
                {
                    return Err(bad());
                }
                let file_len = std::fs::metadata(path).map(|m| m.len()).unwrap_or(0);
                return Ok(Wav { channels, rate, bits, float, data_at: pos, data_len: len.min(file_len.saturating_sub(pos)) });
            }
            _ => {}
        }
        pos += len + (len & 1);
        f.seek(SeekFrom::Start(pos)).map_err(|_| bad())?;
    }
}

/// Reads the samples of `wav` as -1..1, frame by frame, `each(frame_index, samples)`.
fn for_each_frame(path: &Path, wav: &Wav, mut each: impl FnMut(u64, &[f32]) -> bool) -> Result<(), String> {
    let mut f = std::io::BufReader::new(std::fs::File::open(path).map_err(|e| e.to_string())?);
    f.seek(SeekFrom::Start(wav.data_at)).map_err(|e| e.to_string())?;
    let width = (wav.bits / 8) as usize;
    let frame_bytes = width * wav.channels as usize;
    let frames = wav.data_len / frame_bytes as u64;
    let mut raw = vec![0u8; frame_bytes * 4096];
    let mut samples = vec![0f32; wav.channels as usize];
    let mut i = 0u64;
    while i < frames {
        let n = ((frames - i) as usize).min(4096);
        f.read_exact(&mut raw[..n * frame_bytes]).map_err(|e| e.to_string())?;
        for fr in raw[..n * frame_bytes].chunks_exact(frame_bytes) {
            for (c, b) in fr.chunks_exact(width).enumerate() {
                samples[c] = match (wav.float, width) {
                    (true, _) => f32::from_le_bytes(b.try_into().unwrap()),
                    (false, 1) => (b[0] as f32 - 128.0) / 128.0,
                    (false, 2) => i16::from_le_bytes([b[0], b[1]]) as f32 / 32768.0,
                    (false, 3) => (i32::from_le_bytes([0, b[0], b[1], b[2]]) >> 8) as f32 / 8_388_608.0,
                    _ => i32::from_le_bytes(b.try_into().unwrap()) as f32 / 2_147_483_648.0,
                };
            }
            if !each(i, &samples) {
                return Ok(());
            }
            i += 1;
        }
    }
    Ok(())
}

/// How long a .wav is and how loud: (seconds, loudness as RMS dBFS, peak dBFS).
#[derive(Clone, Copy, Debug, Default, PartialEq, Serialize)]
pub struct Loudness {
    pub seconds: f64,
    pub rms_db: f64,
    pub peak_db: f64,
}

fn db(x: f64) -> f64 {
    if x <= 1e-9 { -120.0 } else { 20.0 * x.log10() }
}

pub fn measure_wav(path: &Path) -> Result<Loudness, String> {
    let wav = read_wav_header(path)?;
    let (mut sum, mut n, mut peak, mut frames) = (0f64, 0u64, 0f32, 0u64);
    for_each_frame(path, &wav, |_, s| {
        for &v in s {
            sum += (v as f64) * (v as f64);
            peak = peak.max(v.abs());
        }
        n += s.len() as u64;
        frames += 1;
        true
    })?;
    Ok(Loudness {
        seconds: frames as f64 / wav.rate as f64,
        rms_db: db(if n == 0 { 0.0 } else { (sum / n as f64).sqrt() }),
        peak_db: db(peak as f64),
    })
}

/// Writes `input` from `start` to `end` seconds (`end` 0: to its end), `gain_db` louder,
/// as 16-bit PCM, with short fades where it was cut so it doesn't click.
pub fn edit_wav(input: &Path, out: &Path, start: f64, end: f64, gain_db: f64) -> Result<(), String> {
    let wav = read_wav_header(input)?;
    let rate = wav.rate as f64;
    let total = wav.data_len / ((wav.bits / 8) as u64 * wav.channels as u64);
    let first = ((start.max(0.0) * rate) as u64).min(total);
    let last = if end > 0.0 { ((end * rate) as u64).clamp(first, total) } else { total };
    let gain = 10f64.powf(gain_db / 20.0) as f32;
    let fade = (rate * 0.02) as u64; // 20 ms
    let frames = last - first;
    if frames == 0 {
        return Err("there is no audio in that selection".into());
    }
    // Always 16-bit stereo, as sx.exe takes it: mono doubled, more channels down to the first two.
    let bytes = frames * 4;
    if bytes > u32::MAX as u64 - 64 {
        return Err("that song is too long".into());
    }
    let mut w = std::io::BufWriter::new(std::fs::File::create(out).map_err(|e| e.to_string())?);
    let head = stereo_header(wav.rate, bytes as u32);
    w.write_all(&head).map_err(|e| e.to_string())?;
    let mut err = None;
    for_each_frame(input, &wav, |i, s| {
        if i < first {
            return true;
        }
        if i >= last {
            return false;
        }
        let k = i - first;
        let edge = if first > 0 && k < fade {
            k as f32 / fade as f32
        } else if last < total && last - i <= fade {
            (last - i) as f32 / fade as f32
        } else {
            1.0
        };
        let pair = [s[0], if s.len() > 1 { s[1] } else { s[0] }];
        for v in pair {
            let x = (v * gain * edge).clamp(-1.0, 1.0);
            if let Err(e) = w.write_all(&((x * 32767.0) as i16).to_le_bytes()) {
                err = Some(e.to_string());
                return false;
            }
        }
        true
    })?;
    if let Some(e) = err {
        return Err(e);
    }
    w.flush().map_err(|e| e.to_string())
}

fn stereo_header(rate: u32, bytes: u32) -> Vec<u8> {
    let mut head = Vec::with_capacity(44);
    head.extend_from_slice(b"RIFF");
    head.extend_from_slice(&(36 + bytes).to_le_bytes());
    head.extend_from_slice(b"WAVEfmt ");
    head.extend_from_slice(&16u32.to_le_bytes());
    head.extend_from_slice(&1u16.to_le_bytes());
    head.extend_from_slice(&2u16.to_le_bytes());
    head.extend_from_slice(&rate.to_le_bytes());
    head.extend_from_slice(&(rate * 4).to_le_bytes());
    head.extend_from_slice(&4u16.to_le_bytes());
    head.extend_from_slice(&16u16.to_le_bytes());
    head.extend_from_slice(b"data");
    head.extend_from_slice(&bytes.to_le_bytes());
    head
}

// EA SndPlayer v1, codec 2 (PCM16BE), stereo (channel count minus one), streamed.
// As in tools/content/womens_commentary.py, each D block counts frames, not samples.
const PCM_STEREO: u32 = 0x1204_0000;
const STREAM: u32 = 0x4000_0000;
const BLOCK_FRAMES: u32 = 2048;

fn swap_pcm(bytes: &mut [u8]) {
    for sample in bytes.chunks_exact_mut(2) {
        sample.swap(0, 1);
    }
}

/// Wrap the 16-bit stereo output of edit_wav without another gain or quantization pass.
pub fn encode_pcm_sps(path: &Path) -> Result<Vec<u8>, String> {
    let wav = read_wav_header(path)?;
    let frames = wav.data_len / 4;
    if wav.channels != 2 || wav.bits != 16 || wav.data_len % 4 != 0 || !(1..=0x1fff_ffff).contains(&frames) {
        return Err("expected a nonempty 16-bit stereo WAV within the game's stream size limit".into());
    }
    let mut input = std::fs::File::open(path).map_err(|e| e.to_string())?;
    input.seek(SeekFrom::Start(wav.data_at)).map_err(|e| e.to_string())?;
    let mut left = frames as u32;
    let mut data = Vec::new();
    let size = 16 + wav.data_len + 8 * frames.div_ceil(BLOCK_FRAMES as u64);
    data.try_reserve_exact(size as usize).map_err(|_| "not enough memory for this song")?;
    data.extend(0x4800_000cu32.to_be_bytes());
    data.extend((PCM_STEREO | wav.rate).to_be_bytes());
    data.extend((STREAM | left).to_be_bytes());
    while left > 0 {
        let n = left.min(BLOCK_FRAMES);
        data.extend((0x4400_0008 + n * 4).to_be_bytes());
        data.extend(n.to_be_bytes());
        let start = data.len();
        data.resize(start + n as usize * 4, 0);
        input.read_exact(&mut data[start..]).map_err(|e| e.to_string())?;
        swap_pcm(&mut data[start..]);
        left -= n;
    }
    data.extend(0x4500_0004u32.to_be_bytes());
    Ok(data)
}

/// Play our own streams without downloading a decoder. Leave other SPS variants to vgmstream.
fn decode_pcm_sps(input: &Path, out: &Path) -> Result<bool, String> {
    let mut f = std::io::BufReader::new(std::fs::File::open(input).map_err(|e| e.to_string())?);
    let word = |f: &mut std::io::BufReader<std::fs::File>| {
        let mut b = [0; 4];
        f.read_exact(&mut b).map_err(|_| "incomplete SPS stream")?;
        Ok::<_, String>(u32::from_be_bytes(b))
    };
    let (header, format, stream) = (word(&mut f)?, word(&mut f)?, word(&mut f)?);
    if header != 0x4800_000c || format >> 18 != PCM_STEREO >> 18 || stream >> 29 != STREAM >> 29 {
        return Ok(false);
    }
    let rate = format & 0x3ffff;
    let mut left = stream & 0x1fff_ffff;
    if left == 0 || !(1..=200_000).contains(&rate) {
        return Err("invalid PCM stream header".into());
    }
    let mut w = std::io::BufWriter::new(std::fs::File::create(out).map_err(|e| e.to_string())?);
    w.write_all(&stereo_header(rate, left * 4)).map_err(|e| e.to_string())?;
    let mut buf = [0u8; BLOCK_FRAMES as usize * 4];
    while left > 0 {
        let (block, n) = (word(&mut f)?, word(&mut f)?);
        if n == 0 || n > left || n > BLOCK_FRAMES || block != 0x4400_0008 + n * 4 {
            return Ok(false);
        }
        let pcm = &mut buf[..n as usize * 4];
        f.read_exact(pcm).map_err(|e| e.to_string())?;
        swap_pcm(pcm);
        w.write_all(pcm).map_err(|e| e.to_string())?;
        left -= n;
    }
    if word(&mut f)? != 0x4500_0004 {
        return Err("missing end of PCM stream".into());
    }
    w.flush().map_err(|e| e.to_string())?;
    Ok(true)
}

/// Converts a .wav to a game stream (.sps bytes) with EA's Sound eXchange, the way the
/// toolkit's run me.bat and Heck's Music Replacer do: sx.exe and its DLLs copied into a
/// folder of their own, run there on "input.wav" with "-=output.sps" (names, not paths),
/// with the settings that play in the game without the EA Trax player locking up.
/// `work` is a scratch folder (made and removed here).
pub fn encode_wav(sx: &Path, wav: &Path, work: &Path) -> Result<Vec<u8>, String> {
    let _ = std::fs::remove_dir_all(work);
    std::fs::create_dir_all(work).map_err(|e| format!("can't make {}: {e}", work.display()))?;
    let r = (|| {
        let tools = sx.parent().ok_or("no sx.exe folder")?;
        for e in std::fs::read_dir(tools).map_err(|e| e.to_string())?.flatten() {
            let name = e.file_name().to_string_lossy().to_ascii_lowercase();
            if name.ends_with(".exe") || name.ends_with(".dll") {
                std::fs::copy(e.path(), work.join(e.file_name())).map_err(|e| format!("can't copy sx.exe's files: {e}"))?;
            }
        }
        let exe = work.join(sx.file_name().ok_or("no sx.exe")?);
        // A 16-bit stereo copy, as Heck's replacer gives it.
        edit_wav(wav, &work.join("input.wav"), 0.0, 0.0, 0.0)?;
        let log = |m: String| crate::launcher_log::line(format!("music: {m}"));
        let listing = || {
            std::fs::read_dir(work)
                .into_iter()
                .flatten()
                .flatten()
                .map(|e| format!("{} ({} bytes)", e.file_name().to_string_lossy(), e.metadata().map(|m| m.len()).unwrap_or(0)))
                .collect::<Vec<_>>()
                .join(", ")
        };
        log(format!("converting {} in {}", wav.display(), work.display()));
        match read_wav_header(&work.join("input.wav")) {
            Ok(h) => log(format!(
                "input.wav: {} ch, {} Hz, {}-bit{}, {} data bytes",
                h.channels,
                h.rate,
                h.bits,
                if h.float { " float" } else { "" },
                h.data_len
            )),
            Err(e) => log(format!("input.wav unreadable: {e}")),
        }
        log(format!("files before: {}", listing()));
        let report = |how: &str, o: &std::process::Output| {
            let out = String::from_utf8_lossy(&o.stdout).replace('\r', "\n");
            let err = String::from_utf8_lossy(&o.stderr).replace('\r', "\n");
            let tidy = |t: &str| t.lines().map(str::trim_end).filter(|l| !l.trim().is_empty()).collect::<Vec<_>>().join(" | ");
            let cut = |t: String| {
                let mut at = t.len().saturating_sub(4000);
                while !t.is_char_boundary(at) {
                    at += 1;
                }
                if at > 0 { format!("...{}", &t[at..]) } else { t }
            };
            log(format!("{how}: exit code {:#x}", o.status.code().unwrap_or(0) as u32));
            log(format!("{how} stdout: {}", cut(tidy(&out))));
            log(format!("{how} stderr: {}", cut(tidy(&err))));
            log(format!("files after: {}", listing()));
        };
        const ARGS: [&str; 7] = ["-sndplayer", "-fileformatversion1", "-ealayer3_int", "-playlocstream", "-vbr100", "input.wav", "-=output.sps"];
        // output.sps, or whatever .sps it wrote.
        let made = || {
            std::iter::once(work.join("output.sps"))
                .chain(std::fs::read_dir(work).into_iter().flatten().flatten().map(|e| e.path()).filter(|p| {
                    p.extension().map(|x| x.eq_ignore_ascii_case("sps")).unwrap_or(false)
                }))
                .find_map(|p| std::fs::read(p).ok().filter(|b| b.len() > 16))
        };
        // In the background, without progress bars (they need a console window).
        let mut cmd = Command::new(&exe);
        cmd.arg("-noprogress").args(ARGS).current_dir(work);
        crate::launch::hide_console(&mut cmd);
        let o = cmd.output().map_err(|e| format!("can't run {}: {e}", sx.display()))?;
        report("sx (background)", &o);
        if let Some(b) = made() {
            return Ok(b);
        }
        let text = format!("{}\n{}", String::from_utf8_lossy(&o.stdout), String::from_utf8_lossy(&o.stderr));
        let last = text.split(['\r', '\n']).map(str::trim).filter(|l| !l.is_empty()).last().unwrap_or("no output").to_string();
        let first = format!("{last} (exit code {:#x})", o.status.code().unwrap_or(0) as u32);

        // As run me.bat runs it: in a console window of its own (minimised).
        #[cfg(windows)]
        {
            use std::os::windows::process::CommandExt;
            for f in std::fs::read_dir(work).into_iter().flatten().flatten() {
                if f.path().extension().map(|x| x.eq_ignore_ascii_case("sps")).unwrap_or(false) {
                    let _ = std::fs::remove_file(f.path());
                }
            }
            let line = format!("/C \"start \"sx\" /MIN /WAIT \"{}\" {}\"", exe.display(), ARGS[..5].join(" ") + " input.wav -=output.sps");
            let mut cmd = Command::new("cmd");
            cmd.raw_arg(line).current_dir(work);
            crate::launch::hide_console(&mut cmd);
            let st = cmd.status().map_err(|e| format!("can't run cmd: {e}"))?;
            log(format!("sx (own window): exit code {:#x}", st.code().unwrap_or(0) as u32));
            log(format!("files after: {}", listing()));
            if let Some(b) = made() {
                return Ok(b);
            }
            return Err(format!("sx.exe didn't convert it: {first}; in its own window: exit code {:#x}", st.code().unwrap_or(0) as u32));
        }
        #[allow(unreachable_code)]
        Err(format!("sx.exe didn't convert it: {first}"))
    })();
    // Kept when it failed, to try by hand (run sx.exe there on input.wav).
    match r {
        Ok(_) => {
            let _ = std::fs::remove_dir_all(work);
            r
        }
        Err(e) => Err(format!("{e} [files kept in {}]", work.display())),
    }
}

/// Find or download vgmstream only when the native PCM reader cannot handle the song.
pub fn decode(vgmstream: impl FnOnce() -> Result<PathBuf, String>, input: &Path, out_wav: &Path) -> Result<(), String> {
    if let Some(p) = out_wav.parent() {
        let _ = std::fs::create_dir_all(p);
    }
    if decode_pcm_sps(input, out_wav)? {
        return Ok(());
    }
    let mut cmd = Command::new(vgmstream()?);
    cmd.arg("-i").arg("-o").arg(out_wav).arg(input);
    crate::launch::hide_console(&mut cmd);
    let r = cmd.output().map_err(|e| format!("can't run vgmstream: {e}"))?;
    if r.status.success() && out_wav.is_file() {
        Ok(())
    } else {
        Err(format!("couldn't decode it: {}", String::from_utf8_lossy(&r.stderr).lines().last().unwrap_or("")))
    }
}

/// vgmstream-cli in `tools` (fetched there on Windows), or on the PATH.
pub fn find_vgmstream(tools: &Path) -> Option<PathBuf> {
    let name = if cfg!(windows) { "vgmstream-cli.exe" } else { "vgmstream-cli" };
    let here = tools.join("vgmstream").join(name);
    if here.is_file() {
        return Some(here);
    }
    std::env::var_os("PATH").and_then(|paths| std::env::split_paths(&paths).map(|d| d.join(name)).find(|p| p.is_file()))
}

/// Windows: downloads vgmstream's release into `tools/vgmstream`.
#[cfg(feature = "network")]
pub fn fetch_vgmstream(tools: &Path) -> Result<PathBuf, String> {
    if !cfg!(windows) {
        return Err("install vgmstream-cli (your package manager, or vgmstream.org) to listen to songs".into());
    }
    let dir = tools.join("vgmstream");
    let _ = std::fs::create_dir_all(&dir);
    let zip = tools.join("vgmstream-win64.zip");
    let url = "https://github.com/vgmstream/vgmstream/releases/latest/download/vgmstream-win64.zip";
    let mut body = Vec::new();
    ureq::get(url)
        .call()
        .map_err(|e| format!("couldn't download vgmstream: {e}"))?
        .into_reader()
        .read_to_end(&mut body)
        .map_err(|e| format!("couldn't download vgmstream: {e}"))?;
    std::fs::write(&zip, body).map_err(|e| e.to_string())?;
    let mut cmd = Command::new("powershell");
    cmd.args(["-NoProfile", "-Command", "Expand-Archive", "-Force", "-LiteralPath"]).arg(&zip).arg("-DestinationPath").arg(&dir);
    crate::launch::hide_console(&mut cmd);
    let _ = cmd.output();
    let _ = std::fs::remove_file(&zip);
    find_vgmstream(tools).ok_or_else(|| "vgmstream didn't unpack".to_string())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn song(tag: u8, len: usize) -> Vec<u8> {
        let mut s = vec![0x48, 0, 0, 0x0C];
        s.resize(len, tag);
        s
    }

    /// A small bank: header, three songs (16-aligned), the table.
    fn bank(dir: &Path) {
        let mut sbs = b"SBKS".to_vec();
        sbs.resize(16, 0);
        let mut offsets = Vec::new();
        for (tag, len) in [(1u8, 32), (2, 48), (3, 20)] {
            offsets.push(sbs.len() as u32);
            sbs.extend(song(tag, len));
        }
        let mut sbr = b"SBKR".to_vec();
        sbr.resize(0x1C, 0);
        sbr.extend(3u32.to_be_bytes());
        sbr.resize(0x40, 0);
        for o in offsets {
            sbr.extend(o.to_be_bytes());
        }
        let game = dir.join("game/_compiled/audio/music");
        std::fs::create_dir_all(&game).unwrap();
        std::fs::write(game.join(SBS), sbs).unwrap();
        std::fs::write(game.join(SBR), sbr).unwrap();
    }

    #[test]
    fn restores_to_rinkside_music_even_under_my_music() {
        let dir = std::env::temp_dir().join(format!("rinkside-music-rs-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        bank(&dir);
        // RinkSide's packs bring their own music into _mods: the same bank, song 2 longer.
        let packs = dir.join("game/_mods/audio/music");
        std::fs::create_dir_all(&packs).unwrap();
        let game = dir.join("game/_compiled/audio/music");
        let mut sbs = std::fs::read(game.join(SBS)).unwrap();
        sbs.extend(song(4, 16));
        let mut sbr = std::fs::read(game.join(SBR)).unwrap();
        sbr[0x1F] = 4;
        sbr.extend((sbs.len() as u32 - 16).to_be_bytes());
        std::fs::write(packs.join(SBS), &sbs).unwrap();
        std::fs::write(packs.join(SBR), &sbr).unwrap();
        assert_eq!(list_slots(&dir).unwrap().len(), 4);
        let mut changes = BTreeMap::new();
        changes.insert(1, Some(NewSong { data: song(9, 70).into(), title: "New song".into(), artist: String::new() }));
        replace_slots(&dir, &changes).unwrap();
        // My music laid over RinkSide's (as apply_mods does), then the packs go (2014-15 rosters).
        let plan = crate::mods::Plan { enabled: vec![MOD_ID], roster_mod: "" };
        crate::mods::apply_mods(&dir, &plan).unwrap();
        assert!(base_dir(&dir).ends_with("rinkside-music"));
        crate::mods::remove_mods(&dir);
        std::fs::remove_file(packs.join(SBS)).unwrap();
        std::fs::remove_file(packs.join(SBR)).unwrap();
        let mut back = BTreeMap::new();
        back.insert(1, None);
        replace_slots(&dir, &back).unwrap();
        let out = dir.join("x.sps");
        extract_slot(&dir, 1, false, &out).unwrap();
        assert_eq!(std::fs::read(&out).unwrap(), song(2, 48));
        assert_eq!(list_slots(&dir).unwrap().len(), 4); // RinkSide's bank, not the game's
        // With no names given, My music still carries a names file (when the game has one).
        let _ = std::fs::remove_file(work_dir(&dir).join(BOX));
        if let Ok(stock) = std::fs::read("/tmp/box_stock.bin") {
            std::fs::write(dir.join("game/_compiled/audio/music").join(BOX), &stock).unwrap();
            ensure_music_box(&dir);
            assert_eq!(std::fs::read(work_dir(&dir).join(BOX)).unwrap(), stock);
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn my_music_goes_on_top_of_a_mods_music() {
        let dir = std::env::temp_dir().join(format!("rinkside-music-under-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        bank(&dir);
        let mut changes = BTreeMap::new();
        changes.insert(1, Some(NewSong { data: song(9, 70).into(), title: "Mine".into(), artist: String::new() }));
        replace_slots(&dir, &changes).unwrap();
        // Mod A: the same bank with its own song 0 (and its names file).
        let a = crate::mods::library_dir(&dir).join("mod-a/files/audio/music");
        std::fs::create_dir_all(&a).unwrap();
        let game = dir.join("game/_compiled/audio/music");
        let mut sbs = std::fs::read(game.join(SBS)).unwrap();
        sbs[16..16 + 32].copy_from_slice(&song(7, 32));
        std::fs::write(a.join(SBS), &sbs).unwrap();
        std::fs::copy(game.join(SBR), a.join(SBR)).unwrap();
        set_music_under(&dir, &["mod-a".into(), MOD_ID.into()]).unwrap();
        let out = dir.join("x.sps");
        extract_slot(&dir, 0, false, &out).unwrap();
        assert_eq!(std::fs::read(&out).unwrap(), song(7, 32)); // mod A's, untouched
        extract_slot(&dir, 1, false, &out).unwrap();
        assert_eq!(&std::fs::read(&out).unwrap()[..70], &song(9, 70)[..]); // the player's
        // Mod A switched off: back on RinkSide's (here the game's) music, the player's song kept.
        set_music_under(&dir, &[MOD_ID.into()]).unwrap();
        extract_slot(&dir, 0, false, &out).unwrap();
        assert_eq!(std::fs::read(&out).unwrap(), song(1, 32));
        extract_slot(&dir, 1, false, &out).unwrap();
        assert_eq!(&std::fs::read(&out).unwrap()[..70], &song(9, 70)[..]);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn replaces_and_restores_songs() {
        let dir = std::env::temp_dir().join(format!("rinkside-music-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        bank(&dir);
        let before = list_slots(&dir).unwrap();
        assert_eq!(before.iter().map(|s| s.size).collect::<Vec<_>>(), [32, 48, 20]);

        let mut changes = BTreeMap::new();
        changes.insert(1, Some(NewSong { data: song(9, 70).into(), title: "New song".into(), artist: String::new() }));
        replace_slots(&dir, &changes).unwrap();
        let after = list_slots(&dir).unwrap();
        assert_eq!(after.iter().map(|s| s.size).collect::<Vec<_>>(), [32, 80, 20]);
        assert_eq!(after[1].song, "New song");
        assert!(after[1].changed && !after[0].changed && !after[2].changed);
        let out = dir.join("x.sps");
        extract_slot(&dir, 1, false, &out).unwrap();
        assert_eq!(&std::fs::read(&out).unwrap()[..70], &song(9, 70)[..]);
        extract_slot(&dir, 2, false, &out).unwrap();
        assert_eq!(std::fs::read(&out).unwrap(), song(3, 20));
        extract_slot(&dir, 1, true, &out).unwrap();
        assert_eq!(std::fs::read(&out).unwrap(), song(2, 48));

        // One back to the disc's.
        let mut back = BTreeMap::new();
        back.insert(1, None);
        replace_slots(&dir, &back).unwrap();
        let again = list_slots(&dir).unwrap();
        assert_eq!(again.iter().map(|s| s.size).collect::<Vec<_>>(), [32, 48, 20]);
        assert!(!again[1].changed);

        replace_slots(&dir, &changes).unwrap();
        assert!(work_dir(&dir).join(SBS).is_file());
        assert_eq!(crate::mods::read_mod(&crate::mods::library_dir(&dir).join(MOD_ID)).unwrap().name, "My music");
        restore_all(&dir).unwrap();
        assert!(!work_dir(&dir).exists());
        assert_eq!(list_slots(&dir).unwrap().iter().map(|s| s.size).collect::<Vec<_>>(), [32, 48, 20]);
        assert!(replace_slots(&dir, &[(0, Some(NewSong { data: b"nope".as_slice().into(), title: String::new(), artist: String::new() }))].into_iter().collect()).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn wav_to_launcher_overlay_without_external_tools() {
        let dir = std::env::temp_dir().join(format!("rinkside-wav-bank-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        bank(&dir);
        // Distinct channel values across a block boundary and a short final block.
        let mut wav = b"RIFF".to_vec();
        let frames = 4097u32;
        wav.extend((36 + frames * 4).to_le_bytes());
        wav.extend(b"WAVEfmt ");
        wav.extend(16u32.to_le_bytes());
        wav.extend([1, 0, 2, 0]);
        wav.extend(44100u32.to_le_bytes());
        wav.extend(176400u32.to_le_bytes());
        wav.extend([4, 0, 16, 0]);
        wav.extend(b"data");
        wav.extend((frames * 4).to_le_bytes());
        wav.resize(44 + frames as usize * 4, 0);
        wav[44..48].copy_from_slice(&[0x34, 0x12, 0xcd, 0xab]);
        *wav.last_mut().unwrap() = 7;
        let src = dir.join("input.WAV");
        std::fs::write(&src, &wav).unwrap();
        let data = encode_pcm_sps(&src).unwrap();
        assert_eq!(&data[..12], &[0x48, 0, 0, 12, 0x12, 4, 0xac, 0x44, 0x40, 0, 0x10, 1]);
        assert_eq!(&data[20..24], &[0x12, 0x34, 0xab, 0xcd]);
        assert_eq!(&data[data.len() - 8..], &[0, 0, 7, 0, 0x45, 0, 0, 4]);
        let replacement = NewSong { data: data.into(), title: "Test".into(), artist: String::new() };
        replace_slots(&dir, &[(0, Some(replacement.clone())), (1, Some(replacement))].into()).unwrap();
        crate::mods::apply_mods(&dir, &crate::mods::Plan { enabled: vec![MOD_ID], roster_mod: "" }).unwrap();
        let overlay = dir.join("game/_mods/audio/music");
        let spans = read_spans(&overlay).unwrap();
        let sps = dir.join("saved.sps");
        for &(at, size) in &spans[..2] {
            std::fs::write(&sps, read_at(&overlay.join(SBS), at, size).unwrap()).unwrap();
            let preview = dir.join("preview.wav");
            assert!(decode_pcm_sps(&sps, &preview).unwrap());
            assert_eq!(std::fs::read(preview).unwrap(), wav);
        }
        assert_eq!(read_at(&overlay.join(SBS), spans[2].0, spans[2].1).unwrap(), song(3, 20));
        crate::mods::remove_mods(&dir);
        restore_all(&dir).unwrap();
        assert!(!overlay.join(SBS).exists());
        assert!(edit_wav(&src, &dir.join("empty.wav"), 1.0, 0.0, 0.0).is_err());
        wav[24..28].fill(0);
        std::fs::write(&src, &wav).unwrap();
        assert!(measure_wav(&src).is_err());
        std::fs::write(&src, b"RIFF\0\0\0\0WAVEfmt \x01\0\0\0x").unwrap();
        assert!(measure_wav(&src).is_err());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn trims_and_turns_up_a_wav() {
        let dir = std::env::temp_dir().join(format!("rinkside-wav-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        // 2 s of stereo float at 1000 Hz, steady 0.25.
        let n = 2000u32;
        let mut w = b"RIFF".to_vec();
        w.extend((36 + n * 8).to_le_bytes());
        w.extend(b"WAVEfmt ");
        w.extend(16u32.to_le_bytes());
        w.extend(3u16.to_le_bytes());
        w.extend(2u16.to_le_bytes());
        w.extend(1000u32.to_le_bytes());
        w.extend(8000u32.to_le_bytes());
        w.extend(8u16.to_le_bytes());
        w.extend(32u16.to_le_bytes());
        w.extend(b"data");
        w.extend((n * 8).to_le_bytes());
        for _ in 0..n * 2 {
            w.extend(0.25f32.to_le_bytes());
        }
        let src = dir.join("a.wav");
        std::fs::write(&src, w).unwrap();
        let l = measure_wav(&src).unwrap();
        assert!((l.seconds - 2.0).abs() < 1e-9 && (l.rms_db + 12.04).abs() < 0.01);
        let out = dir.join("b.wav");
        edit_wav(&src, &out, 0.5, 1.5, 6.0206).unwrap();
        let m = measure_wav(&out).unwrap();
        assert!((m.seconds - 1.0).abs() < 1e-9);
        assert!((m.peak_db + 6.02).abs() < 0.01, "{m:?}");
        let _ = std::fs::remove_dir_all(&dir);
    }


    #[test]
    fn music_box_names_match_hecks_replacer() {
        let (Ok(stock), Ok(heck)) = (std::fs::read("/tmp/box_stock.bin"), std::fs::read("/tmp/box_heck.bin")) else { return };
        let want: Vec<(String, String)> = box_entries(&heck).into_iter().map(|e| (e.artist, e.title)).collect();
        let same: Vec<(String, String)> = box_entries(&stock).into_iter().map(|e| (e.artist, e.title)).collect();
        assert_eq!(write_box_names(&stock, &same).unwrap(), stock); // no names given: RinkSide's as it is
        let made = write_box_names(&stock, &want).unwrap();
        let got: Vec<(String, String)> = box_entries(&made).into_iter().map(|e| (e.artist, e.title)).collect();
        assert_eq!(got, want);
        eprintln!("made {} heck {} same {}", made.len(), heck.len(), made == heck);
        // A longer name than there's room for.
        let mut long = want.clone();
        long[3].1 = "A very long song title that will not fit in the old room at all".into();
        let grown = write_box_names(&stock, &long).unwrap();
        assert_eq!(grown.len() % 4, stock.len() % 4);
        let back: Vec<(String, String)> = box_entries(&grown).into_iter().map(|e| (e.artist, e.title)).collect();
        assert_eq!(back, long);
    }

}
