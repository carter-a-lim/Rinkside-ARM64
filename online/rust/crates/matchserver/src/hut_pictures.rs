//! What the game's F1 menu draws HUT cards and packs with: `GET /hut-picture/players/<n>.png` and `/teams/<n>.png` (the card site's
//! pictures), `/packs/wrapper-<n>.png` (web/packs) and `/cards.json` (the card site's list). The pictures are WebP there, which the game
//! can't decode under Proton.

use std::collections::HashMap;
use std::io::{Cursor, Read};
use std::path::Path;
use std::sync::Mutex;
use std::time::{Duration, Instant};

use bytes::Bytes;

const SITE: &str = "https://rinkside-hut-db.vercel.app";
const MOST_BYTES: u64 = 4 << 20;
const MOST_SIDE: u32 = 512;
const KEPT: usize = 1000;
/// A picture that isn't there, or didn't come, is asked for again after this.
const RETRY: Duration = Duration::from_secs(600);
/// The list is read again after this: it grows with the cards.
const LIST_FOR: Duration = Duration::from_secs(6 * 3600);

#[derive(Default)]
pub struct HutPictures {
    kept: Mutex<HashMap<String, (Option<Bytes>, Instant)>>,
}

impl HutPictures {
    /// The file and its type. `name` is what follows `/hut-picture/`. Blocking.
    pub fn get(&self, name: &str, web_root: &Path) -> Option<(Bytes, &'static str)> {
        let list = name == "cards.json";
        let number = |n: &str| !n.is_empty() && n.len() <= 8 && n.bytes().all(|b| b.is_ascii_digit());
        let key = if list { name } else { name.strip_suffix(".png")? };
        let (kind, n) = key.split_once('/').unwrap_or((key, ""));
        if !list && !(matches!(kind, "players" | "teams") && number(n) || kind == "packs" && n.strip_prefix("wrapper-").is_some_and(number)) {
            return None;
        }
        let mime = if list { "application/json" } else { "image/png" };
        let old = self.kept.lock().unwrap().get(key).cloned();
        if let Some((Some(file), at)) = &old {
            if !list || at.elapsed() < LIST_FOR {
                return Some((file.clone(), mime));
            }
        }
        if let Some((None, at)) = &old {
            if at.elapsed() < RETRY {
                return None;
            }
        }
        let file = match kind {
            "cards.json" => fetch(&format!("{SITE}/data/cards.json")).filter(|j| serde_json::from_slice::<serde_json::Value>(j).is_ok()),
            "packs" => std::fs::read(web_root.join(format!("{key}.webp"))).ok().and_then(|webp| to_png(&webp)),
            _ => fetch(&format!("{SITE}/img/{key}.webp")).and_then(|webp| to_png(&webp)),
        };
        // A list that can't be read again now: the last one.
        let file = file.map(Bytes::from).or_else(|| old.and_then(|(f, _)| f));
        let mut kept = self.kept.lock().unwrap();
        if kept.len() >= KEPT {
            if let Some(oldest) = kept.iter().min_by_key(|(_, (_, at))| *at).map(|(k, _)| k.clone()) {
                kept.remove(&oldest);
            }
        }
        kept.insert(key.to_string(), (file.clone(), Instant::now()));
        Some((file?, mime))
    }
}

fn fetch(url: &str) -> Option<Vec<u8>> {
    let r = ureq::AgentBuilder::new().timeout(Duration::from_secs(5)).build().get(url).set("User-Agent", "RinkSide (HUT pictures)").call().ok()?;
    let mut raw = Vec::new();
    r.into_reader().take(MOST_BYTES).read_to_end(&mut raw).ok()?;
    Some(raw)
}

fn to_png(webp: &[u8]) -> Option<Vec<u8>> {
    let mut from = image_webp::WebPDecoder::new(Cursor::new(webp)).ok()?;
    let (w, h) = from.dimensions();
    if w > MOST_SIDE || h > MOST_SIDE {
        return None;
    }
    let mut pixels = vec![0; from.output_buffer_size()?];
    from.read_image(&mut pixels).ok()?;
    let mut out = Vec::new();
    let mut to = png::Encoder::new(&mut out, w, h);
    to.set_color(if from.has_alpha() { png::ColorType::Rgba } else { png::ColorType::Rgb });
    to.write_header().ok()?.write_image_data(&pixels).ok()?;
    Some(out)
}
