//! What the handler serves from disk or writes to it: the website (`_static`, ETag/304), the
//! player page with its link-preview tags (`_player_page`), the roster pack (`_rosters`,
//! `_rosters_info`) and the uploaded game logs and sync traces (`_report`, `_desync_trace`).
//! Files are kept in memory and read again when their mtime or size changes; the roster pack
//! (over 40 MB) is not: it goes out from disk.

use crate::cards::{PlayerCards, CARD_RANKS};
use crate::error::{Error, Result};
use crate::handler::App;
use crate::http::{Body, Resp};
use crate::py;
use bytes::Bytes;
use serde_json::{json, Value};
use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::UNIX_EPOCH;

pub const MAX_REPORT: u64 = 4 * 1024 * 1024;
const MAX_REPORTS: usize = 200;
const MAX_DESYNC_TRACES: usize = 1000;

/// (mtime in ns, size) of a file.
fn stamp(path: &Path) -> Option<(u128, u64)> {
    let meta = std::fs::metadata(path).ok()?;
    Some((meta.modified().ok()?.duration_since(UNIX_EPOCH).ok()?.as_nanos(), meta.len()))
}

#[derive(Default)]
pub struct FileCache(Mutex<HashMap<PathBuf, (u128, u64, Bytes)>>);

impl FileCache {
    /// (mtime in ns, size, bytes) of a file.
    fn get(&self, path: &Path) -> Option<(u128, u64, Bytes)> {
        let (mtime, size) = stamp(path)?;
        if let Some(hit) = self.0.lock().unwrap().get(path) {
            if hit.0 == mtime && hit.1 == size {
                return Some(hit.clone());
            }
        }
        let raw = Bytes::from(std::fs::read(path).ok()?);
        let entry = (mtime, size, raw);
        self.0.lock().unwrap().insert(path.to_path_buf(), entry.clone());
        Some(entry)
    }
}

/// The web/ folder: RINKSIDE_WEB_ROOT, else web/ beside the executable, else the repo's
/// online/matchserver/web seen from online/rust/target/<profile>/.
pub fn web_root() -> PathBuf {
    if let Some(p) = std::env::var_os("RINKSIDE_WEB_ROOT") {
        return PathBuf::from(p);
    }
    let exe_dir = std::env::current_exe().ok().and_then(|e| e.parent().map(Path::to_path_buf)).unwrap_or_default();
    let beside = exe_dir.join("web");
    if beside.is_dir() {
        return beside;
    }
    let repo = exe_dir.join("../../../matchserver/web");
    if repo.is_dir() {
        return repo.canonicalize().unwrap_or(repo);
    }
    beside
}

fn content_type(ext: &str) -> &'static str {
    match ext {
        ".html" => "text/html; charset=utf-8",
        ".css" => "text/css; charset=utf-8",
        ".js" => "text/javascript; charset=utf-8",
        ".svg" => "image/svg+xml",
        ".png" => "image/png",
        ".ico" => "image/x-icon",
        _ => "application/octet-stream",
    }
}

/// pathlib's `suffix`: from the last dot of the file name (not a leading one).
fn suffix(path: &Path) -> String {
    let name = path.file_name().map(|n| n.to_string_lossy().into_owned()).unwrap_or_default();
    match name.rfind('.') {
        Some(i) if i > 0 && i + 1 < name.len() => name[i..].to_string(),
        _ => String::new(),
    }
}

/// Whether an If-None-Match names `etag`. Caddy's encode answers with "<etag>-gzip" (or -zstd), which comes back as is.
pub fn etag_given(if_none_match: &str, etag: &str) -> bool {
    if_none_match.split(',').any(|t| {
        let t = py::strip(t);
        let t = t.strip_prefix("W/").unwrap_or(t);
        let t = t.strip_suffix("-gzip\"").or_else(|| t.strip_suffix("-zstd\"")).map(|s| format!("{s}\"")).unwrap_or(t.to_string());
        t == etag
    })
}

/// `_static`: a file under web/ ("index.html" for "/"), None when there is none.
pub fn static_file(app: &App, path: &str, if_none_match: &str) -> Option<Resp> {
    let rel = if path.is_empty() || path == "/" { "index.html" } else { path.trim_start_matches('/') };
    let root = app.web_root.canonicalize().ok()?;
    let target = root.join(rel).canonicalize().ok()?;
    if target == root || !target.starts_with(&root) || !target.is_file() {
        return None;
    }
    let (mtime, size, raw) = app.files.get(&target)?;
    let etag = format!("\"{mtime:x}-{size:x}\"");
    let ext = suffix(&target);
    // A page is checked on every visit; the files it loads have no version in their names.
    let cache = if ext == ".html" { "no-cache" } else { "public, max-age=3600" };
    if etag_given(if_none_match, &etag) {
        return Some(Resp::empty(304).header("ETag", etag).header("Cache-Control", cache));
    }
    Some(Resp::new(200, content_type(&ext), raw).header("ETag", etag).header("Cache-Control", cache))
}

/// `urllib.parse.quote(s, safe="")`
fn quote(s: &str) -> String {
    s.bytes()
        .map(|b| match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'_' | b'.' | b'-' | b'~' => (b as char).to_string(),
            _ => format!("%{b:02X}"),
        })
        .collect()
}

/// `re.sub(r'(<meta (?:property|name)="KEY" content=")[^"]*(")', ..., count=1)`
fn set_meta(page: &mut String, key: &str, value: &str) {
    let a = format!("<meta property=\"{key}\" content=\"");
    let b = format!("<meta name=\"{key}\" content=\"");
    let mut from = 0;
    loop {
        let hit = [page[from..].find(&a).map(|i| (i, a.len())), page[from..].find(&b).map(|i| (i, b.len()))]
            .into_iter()
            .flatten()
            .min();
        let Some((i, len)) = hit else { return };
        let start = from + i + len;
        match page[start..].find('"') {
            Some(end) => {
                page.replace_range(start..start + end, &py::html_escape(value));
                return;
            }
            None => from = from + i + 1,
        }
    }
}

/// `_player_page`: the website at /player/<name>, its link preview that player's.
pub fn player_page(app: &App, name: &str, host: Option<&str>) -> Result<Resp> {
    let index = app.web_root.join("index.html");
    let Some((_, _, raw)) = app.files.get(&index) else {
        return Err(Error::Internal("index.html is missing".into()));
    };
    let page = match String::from_utf8(raw.to_vec()) {
        Ok(p) => p,
        Err(_) => return Err(Error::Internal("index.html is not UTF-8".into())),
    };
    // read_text's universal newlines: the page goes out with \n line ends.
    let mut page = page.replace("\r\n", "\n").replace('\r', "\n");
    let (status, p) = match app.records.player(name) {
        Ok(p) => (200, Some(p)),
        Err(Error::Api(..)) => (404, None),
        Err(e) => return Err(e),
    };
    if let Some(p) = p {
        let (title, text) = PlayerCards::summary(&p);
        let site = if app.cards.site.is_empty() { format!("http://{}", host.unwrap_or("localhost")) } else { app.cards.site.clone() };
        let username = p.get("username").map(py::str_of).unwrap_or_default();
        let quoted = quote(&username);
        let url = format!("{site}/player/{quoted}");
        let mut tags = vec![
            ("og:title", title.clone()),
            ("twitter:title", title.clone()),
            ("og:description", text.clone()),
            ("twitter:description", text.clone()),
            ("description", text.clone()),
            ("og:url", url),
        ];
        if app.cards.enabled() {
            let picture = format!("{site}/og/player/{quoted}.png?v={}", PlayerCards::version(&p));
            tags.push(("og:image", picture.clone()));
            tags.push(("twitter:image", picture));
            tags.push(("og:image:alt", format!("{username}'s RinkSide profile: {text}")));
        }
        for (key, value) in &tags {
            set_meta(&mut page, key, value);
        }
        page = page.replacen("<title>RinkSide</title>", &format!("<title>{}</title>", py::html_escape(&title)), 1);
        let rank = p.get("rank").and_then(Value::as_str).unwrap_or("");
        if let Some((_, colour)) = CARD_RANKS.iter().find(|(r, _)| *r == rank) {
            // Discord's embed stripe
            page = page.replacen("</title>", &format!("</title>\n<meta name=\"theme-color\" content=\"#{colour:06x}\">"), 1);
        }
    }
    Ok(Resp::new(status, "text/html; charset=utf-8", page.into_bytes()).header("Cache-Control", "no-cache"))
}

/// `_rosters_info`: the pack's identity, so launchers update only when it changed.
pub fn rosters_info(app: &App) -> Result<Option<Resp>> {
    let Some(path) = &app.rosters else { return Ok(None) };
    let Some((mtime, size)) = stamp(path) else { return Ok(None) };
    let mut cached = app.rosters_info.lock().unwrap();
    if let Some((m, s, body)) = cached.as_ref() {
        if *m == mtime && *s == size {
            return Ok(Some(Resp::json_raw(200, body.clone())));
        }
    }
    let Ok(raw) = std::fs::read(path) else { return Ok(None) };
    let mut name = json!("rosters");
    if raw.len() >= 12 && &raw[..8] == b"NHLRPAK1" {
        let header_len = u32::from_le_bytes([raw[8], raw[9], raw[10], raw[11]]) as usize;
        let header = &raw[12..raw.len().min(12 + header_len)];
        match crate::pyjson::loads(header) {
            Ok(Value::Object(h)) => {
                if let Some(n) = h.get("name") {
                    name = n.clone();
                }
            }
            Ok(_) => return Err(Error::Internal("the roster pack's header is not an object".into())),
            Err(_) => {}
        }
    }
    let hex: String = py::sha256(&raw).iter().map(|b| format!("{b:02x}")).collect();
    let body = Bytes::from(crate::pyjson::dumps(&json!({"name": name, "sha256": hex, "size": raw.len()})));
    *cached = Some((mtime, size, body.clone()));
    Ok(Some(Resp::json_raw(200, body)))
}

pub fn rosters(app: &App) -> Option<Resp> {
    let file = std::fs::File::open(app.rosters.as_ref()?).ok()?;
    let size = file.metadata().ok().filter(|m| m.is_file())?.len();
    Some(Resp {
        status: 200,
        headers: vec![("Content-Type", "application/octet-stream".into()), ("Content-Length", size.to_string())],
        body: Body::File(file, size),
    })
}

/// Keeps the newest `keep` files of `ext` in `folder` (by name, as Python's sorted glob).
fn prune(folder: &Path, ext: &str, keep: usize) {
    let Ok(entries) = std::fs::read_dir(folder) else { return };
    let mut names: Vec<PathBuf> =
        entries.flatten().map(|e| e.path()).filter(|p| p.extension().is_some_and(|x| x == ext)).collect();
    names.sort();
    if names.len() > keep {
        for old in &names[..names.len() - keep] {
            let _ = std::fs::remove_file(old);
        }
    }
}

/// Saves an upload as `<folder>/<local time>-<username>.<ext>`; returns its name.
pub fn save_upload(folder: &Path, username: &str, ext: &str, data: &[u8]) -> Result<String> {
    std::fs::create_dir_all(folder)?;
    let name = format!("{}-{username}.{ext}", chrono::Local::now().format("%Y%m%d-%H%M%S"));
    std::fs::write(folder.join(&name), data)?;
    prune(folder, ext, if ext == "log" { MAX_REPORTS } else { MAX_DESYNC_TRACES });
    Ok(name)
}
