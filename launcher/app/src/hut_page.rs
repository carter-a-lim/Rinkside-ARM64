//! The HUT page: the website's own (`/hut`), in a frame. The server lets no other page frame it, so the frame asks this process
//! (the `hut:` scheme) and this asks the server, with the player's session: the page itself never has the token.

use std::collections::HashMap;
use std::sync::Mutex;

use rinkside_core::http;
use serde_json::json;
use tauri::http::{Request, Response};

/// Whose page it is: what app.rs knows of the player.
pub struct Visitor {
    pub server: String,
    pub token: String,
    pub username: String,
    pub theme: String,
}

/// Answers with their ETags, by server and path: the page asks every few seconds and most answers are the last one again.
static KEPT: Mutex<Option<HashMap<String, http::Page>>> = Mutex::new(None);
const KEPT_MOST: usize = 40;

pub fn answer(who: &Visitor, req: &Request<Vec<u8>>) -> Response<Vec<u8>> {
    let path = req.uri().path_and_query().map_or("/hut", |p| p.as_str());
    let post = req.method() == "POST";
    if post && !path.starts_with("/api/hut/") {
        return reply(404, "text/plain", Vec::new(), "");
    }
    let key = format!("{} {path}", who.server);
    let had = if post { None } else { KEPT.lock().unwrap().get_or_insert_default().get(&key).cloned() };
    let sent = post.then(|| (req.body().as_slice(), who.token.as_str()));
    let page = match http::page(&who.server, path, sent, had.as_ref().map_or("", |p| &p.etag)) {
        Some(p) if p.status == 304 => http::Page { date: p.date, ..had.unwrap_or_default() },
        Some(p) => p,
        None if path.starts_with("/hut") && !path.contains('.') => return reply(502, "text/html; charset=utf-8", unreachable_page(who), ""),
        None => return reply(502, "text/plain", Vec::new(), ""),
    };
    if !post && page.status == 200 && !page.etag.is_empty() {
        let mut kept = KEPT.lock().unwrap();
        let kept = kept.get_or_insert_default();
        if kept.len() >= KEPT_MOST {
            kept.clear();
        }
        kept.insert(key, page.clone());
    }
    let body = if page.content_type.starts_with("text/html") { introduce(who, &page.body) } else { page.body };
    reply(page.status, &page.content_type, body, &page.date)
}

/// What the framed page may ask: this scheme and the card site. Tauri takes this scheme for the launcher's own page and, on Windows, puts
/// its command bridge in every frame: with `connect-src` the page can't reach it. The sandbox (app.js) keeps it out of the window itself.
const POLICY: &str = "connect-src 'self' https://rinkside-hut-db.vercel.app; frame-src 'none'; object-src 'none'";

fn reply(status: u16, content_type: &str, body: Vec<u8>, date: &str) -> Response<Vec<u8>> {
    let r = Response::builder().status(status).header("Content-Type", content_type).header("Cache-Control", "no-store");
    let r = r.header("Content-Security-Policy", POLICY).header("Date", date);
    r.body(body).unwrap_or_default()
}

/// Tells the page that it is in the launcher, and who looks at it (hut.js, `RS_LAUNCHER`).
fn introduce(who: &Visitor, html: &[u8]) -> Vec<u8> {
    let user = if who.token.is_empty() { json!(null) } else { json!(who.username) };
    let about = json!({ "username": user, "theme": who.theme }).to_string().replace('<', "\\u003c");
    String::from_utf8_lossy(html).replacen("<head>", &format!("<head><script>window.RS_LAUNCHER={about}</script>"), 1).into_bytes()
}

fn unreachable_page(who: &Visitor) -> Vec<u8> {
    let (ground, ink) = if who.theme == "dark" { ("#111", "#eee") } else { ("#f6f6f2", "#111") };
    format!("<!doctype html><meta charset=utf-8><body style=\"margin:0;padding:48px;font:600 18px Archivo,Arial,sans-serif;background:{ground};color:{ink}\">\
        <p>Can't reach the server.</p><p><a style=\"color:inherit\" href=\"/hut\">Try again</a></p>").into_bytes()
}
