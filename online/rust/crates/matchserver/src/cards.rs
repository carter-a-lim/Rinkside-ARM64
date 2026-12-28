//! PlayerCards (matchserver.py): the 1200x630 picture a profile link shows when shared
//! (Discord, iMessage, X): the top of the player's profile (rank badge and picture, name, rank,
//! rating and stats) in the website's dark look. Python draws it with Pillow; this draws the
//! same layout with tiny-skia (shapes, antialiased), ab_glyph (the Archivo outlines in
//! web/fonts) and `png`. Cards are kept until the player's numbers change (`version`).
//!
//! Off (404s, no og:image tags: Python without Pillow) when the fonts or the logo can't be read.

use crate::error::{api, Error, Result};
use crate::leaders::Leaders;
use crate::py;
use crate::records::{Records, UNRANKED};
use crate::warn;
use ab_glyph::{Font, FontVec, OutlineCurve};
use bytes::Bytes;
use indexmap::IndexMap;
use serde_json::{Map, Value};
use std::io::Read;
use std::path::Path;
use std::sync::{Condvar, Mutex};
use std::time::{Duration, Instant};
use tiny_skia::{FillRule, Mask, Paint, PathBuilder, Pixmap, PixmapPaint, Rect, Transform};

pub const CARD_RANKS: &[(&str, u32)] = &[
    ("Rookie", 0xA6B8CC),
    ("Prospect", 0x66D6AD),
    ("Starter", 0x66B8FF),
    ("All-Star", 0xC294F5),
    ("Hall of Fame", 0xF0BF59),
];
const W: u32 = 1200;
const H: u32 = 630;
const PAD: f32 = 64.0;
// The website's dark theme (index.html): the name tags' colours and glows are made for it.
const GROUND: u32 = 0x0E0E0D;
const GROUND2: u32 = 0x171716;
const INK: u32 = 0xF2F2EE;
const INK2: u32 = 0xB4B4AD;
const INK3: u32 = 0x828279;
const CARD_CACHE: usize = 512; // players' cards kept drawn
const CARD_AVATARS: usize = 256; // Discord pictures kept downloaded
const CARD_RETRY: f64 = 10.0 * 60.0; // a picture that failed to download is tried again after this
const DRAWING: usize = 2; // cards drawn at once
const DRAW_WAIT: Duration = Duration::from_secs(10);
const AVATAR_MAX: u64 = 4 * 1024 * 1024;
const BADGE: u32 = 176;

#[derive(Clone, Copy)]
enum Weight {
    Medium = 0,
    Bold = 1,
    ExtraBold = 2,
}

struct Assets {
    fonts: [FontVec; 3],
    logo: Pixmap,
    ranks: Vec<(String, Pixmap)>,
}

/// (version, PNG, drawn at, picture missing)
type Card = (String, Bytes, f64, bool);

pub struct PlayerCards {
    pub site: String,
    assets: Option<Assets>,
    cards: Mutex<IndexMap<String, Card>>,
    /// url -> (the picture, or None when it failed; fetched at)
    avatars: Mutex<IndexMap<String, (Option<Bytes>, f64)>>,
    drawing: (Mutex<usize>, Condvar),
}

impl PlayerCards {
    pub fn new(site: Option<&str>, web_root: &Path) -> Self {
        let assets = Assets::load(web_root).map_err(|e| warn!("share cards are off: {e}")).ok();
        PlayerCards {
            site: site.unwrap_or("").trim_end_matches('/').to_string(),
            assets,
            cards: Mutex::new(IndexMap::new()),
            avatars: Mutex::new(IndexMap::new()),
            drawing: (Mutex::new(0), Condvar::new()),
        }
    }

    pub fn enabled(&self) -> bool {
        self.assets.is_some()
    }

    /// Changes whenever the card would: the image address carries it, so a shared link never
    /// shows an old card from a cache. (sha256 of Python's sorted-keys JSON, first 12 hex.)
    pub fn version(p: &Map<String, Value>) -> String {
        fn sorted(v: &Value) -> Value {
            match v {
                Value::Object(m) => {
                    let mut keys: Vec<&String> = m.keys().collect();
                    keys.sort();
                    Value::Object(keys.into_iter().map(|k| (k.clone(), sorted(&m[k]))).collect())
                }
                Value::Array(a) => Value::Array(a.iter().map(sorted).collect()),
                v => v.clone(),
            }
        }
        let mut keep: Map<String, Value> = [
            "username", "rating", "rank", "placement", "role", "avatar", "games", "wins", "losses", "draws",
            "goals_for", "goals_against", "joined",
        ]
        .iter()
        .map(|k| (k.to_string(), p.get(*k).cloned().unwrap_or(Value::Null)))
        .collect();
        // A leaderboard leader's name is drawn in their colour, and a picked colour too: a new one is a new picture.
        let picked = p.get("name_color").and_then(Value::as_str).is_some_and(|c| c != crate::name_color::AUTO);
        if picked || p.get("leader").and_then(Value::as_array).is_some_and(|l| !l.is_empty()) {
            keep.insert("tag".into(), p.get("tag").cloned().unwrap_or(Value::Null));
        }
        let raw = crate::pyjson::dumps(&sorted(&Value::Object(keep)));
        py::sha256(&raw)[..6].iter().map(|b| format!("{b:02x}")).collect()
    }

    /// (title, description) for a profile link's preview text.
    pub fn summary(p: &Map<String, Value>) -> (String, String) {
        let n = |k: &str| p.get(k).and_then(Value::as_i64).unwrap_or(0);
        let (wins, losses, draws, games) = (n("wins"), n("losses"), n("draws"), n("games"));
        let record = format!("{wins}-{losses}{}", if draws != 0 { format!("-{draws}") } else { String::new() });
        let games_text = format!("{games} {}", if games == 1 { "game" } else { "games" });
        let rank = p.get("rank").and_then(Value::as_str).unwrap_or("");
        let standing = if rank == UNRANKED {
            let pl = &p["placement"];
            format!("In placement, {} of {} ranked games played.", pl["played"], pl["required"])
        } else {
            format!("{rank}, {} rating.", p["rating"])
        };
        let played = if games != 0 {
            format!(" {record} over {games_text}, {}% won.", py::round(100.0 * wins as f64 / games as f64))
        } else {
            String::new()
        };
        let name = p.get("username").map(py::str_of).unwrap_or_default();
        (format!("{name} on RinkSide"), format!("{standing}{played} NHL Legacy online, on your PC."))
    }

    /// The player's card (blocking: draws and may fetch the picture); 404 for no such player.
    pub fn png(&self, records: &Records, leaders: &Leaders, username: &str) -> Result<Bytes> {
        let Some(assets) = &self.assets else { return api(404, "not found") };
        let p = leaders.profile(records, username)?;
        let key = py::lower(&py::str_of(&p["username"]));
        let ver = Self::version(&p);
        let now = py::now();
        {
            let mut cards = self.cards.lock().unwrap();
            if let Some(i) = cards.get_index_of(&key) {
                let hit = &cards[i];
                if hit.0 == ver && !(hit.3 && now - hit.2 > CARD_RETRY) {
                    let raw = hit.1.clone();
                    let last = cards.len() - 1;
                    cards.move_index(i, last);
                    return Ok(raw);
                }
            }
        }
        let _slot = self.acquire().ok_or(Error::Api(503, "busy; try again in a minute".into()))?;
        let avatar_url = py::str_of(p.get("avatar").unwrap_or(&Value::Null));
        let picture = self.avatar(&avatar_url);
        let raw = Bytes::from(draw(assets, &p, picture.as_ref(), &self.site));
        let mut cards = self.cards.lock().unwrap();
        cards.shift_remove(&key);
        cards.insert(key, (ver, raw.clone(), now, !avatar_url.is_empty() && picture.is_none()));
        while cards.len() > CARD_CACHE {
            cards.shift_remove_index(0);
        }
        Ok(raw)
    }

    /// One of the DRAWING slots, waiting up to DRAW_WAIT. Anyone may ask for any player's card,
    /// and past CARD_CACHE names every ask draws: drawing never takes more than this.
    fn acquire(&self) -> Option<Slot<'_>> {
        let (lock, cv) = &self.drawing;
        let deadline = Instant::now() + DRAW_WAIT;
        let mut busy = lock.lock().unwrap();
        while *busy >= DRAWING {
            let left = deadline.checked_duration_since(Instant::now())?;
            busy = cv.wait_timeout(busy, left).unwrap().0;
        }
        *busy += 1;
        Some(Slot(self))
    }

    /// The player's Discord picture, or None (none, or it won't load).
    fn avatar(&self, url: &str) -> Option<Pixmap> {
        if !url.starts_with("https://cdn.discordapp.com/") {
            return None;
        }
        let cached = self.avatars.lock().unwrap().get(url).cloned();
        let raw = match cached {
            Some((raw, when)) if raw.is_some() || py::now() - when <= CARD_RETRY => raw,
            _ => {
                let raw = fetch(url);
                let mut avatars = self.avatars.lock().unwrap();
                avatars.insert(url.to_string(), (raw.clone(), py::now()));
                while avatars.len() > CARD_AVATARS {
                    avatars.shift_remove_index(0);
                }
                raw
            }
        };
        decode_png(&raw?)
    }
}

struct Slot<'a>(&'a PlayerCards);

impl Drop for Slot<'_> {
    fn drop(&mut self) {
        let (lock, cv) = &self.0.drawing;
        *lock.lock().unwrap() -= 1;
        cv.notify_one();
    }
}

fn fetch(url: &str) -> Option<Bytes> {
    let r = ureq::AgentBuilder::new().timeout(Duration::from_secs(4)).build().get(url).set("User-Agent", "RinkSide (share cards)").call().ok()?;
    let mut raw = Vec::new();
    r.into_reader().take(AVATAR_MAX).read_to_end(&mut raw).ok()?;
    Some(Bytes::from(raw))
}

impl Assets {
    fn load(web: &Path) -> std::result::Result<Assets, String> {
        let font = |w: &str| -> std::result::Result<FontVec, String> {
            let path = web.join("fonts").join(format!("Archivo-{w}.ttf"));
            let raw = std::fs::read(&path).map_err(|e| format!("{}: {e}", path.display()))?;
            FontVec::try_from_vec(raw).map_err(|e| format!("{}: {e}", path.display()))
        };
        let picture = |path: &Path, side: u32| -> std::result::Result<Pixmap, String> {
            let raw = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
            let img = decode_png(&raw).ok_or_else(|| format!("{}: not a PNG", path.display()))?;
            Ok(resize(&img, side, side))
        };
        let mut ranks = Vec::new();
        for (rank, _) in CARD_RANKS {
            let file = format!("{}.png", py::lower(rank).replace(' ', "-"));
            // Python opens it per card and fails the draw without it; here that rank has no badge.
            if let Ok(p) = picture(&web.join("ranks").join(file), BADGE) {
                ranks.push((rank.to_string(), p));
            }
        }
        Ok(Assets {
            fonts: [font("Medium")?, font("Bold")?, font("ExtraBold")?],
            logo: picture(&web.join("rinkside.png"), 44)?,
            ranks,
        })
    }
}

// --- pictures -----------------------------------------------------------------------------------

/// A PNG as a premultiplied pixmap (None: not a PNG, or too big to be a picture).
fn decode_png(raw: &[u8]) -> Option<Pixmap> {
    let mut d = png::Decoder::new(std::io::Cursor::new(raw));
    d.set_transformations(png::Transformations::normalize_to_color8());
    let mut reader = d.read_info().ok()?;
    let (w, h) = (reader.info().width, reader.info().height);
    if w == 0 || h == 0 || w > 4096 || h > 4096 {
        return None;
    }
    let mut buf = vec![0; reader.output_buffer_size()?];
    let frame = reader.next_frame(&mut buf).ok()?;
    let src = &buf[..frame.buffer_size()];
    let mut rgba = Vec::with_capacity((w * h * 4) as usize);
    for px in src.chunks(frame.color_type.samples()) {
        let (r, g, b, a) = match *px {
            [v] => (v, v, v, 255),
            [v, a] => (v, v, v, a),
            [r, g, b] => (r, g, b, 255),
            [r, g, b, a] => (r, g, b, a),
            _ => return None,
        };
        let m = |c: u8| ((c as u16 * a as u16 + 127) / 255) as u8;
        rgba.extend_from_slice(&[m(r), m(g), m(b), a]);
    }
    Pixmap::from_vec(rgba, tiny_skia::IntSize::from_wh(w, h)?)
}

/// Lanczos-3 resampling (Pillow's LANCZOS: the window widened when shrinking), premultiplied.
fn resize(src: &Pixmap, w: u32, h: u32) -> Pixmap {
    fn pass(data: &[f32], (sw, sh): (usize, usize), out_len: usize, horizontal: bool) -> Vec<f32> {
        let src_len = if horizontal { sw } else { sh };
        let scale = src_len as f32 / out_len as f32;
        let fs = scale.max(1.0);
        let support = 3.0 * fs;
        let (ow, oh) = if horizontal { (out_len, sh) } else { (sw, out_len) };
        let mut out = vec![0f32; ow * oh * 4];
        let lanczos = |x: f32| -> f32 {
            if x == 0.0 {
                1.0
            } else if x.abs() >= 3.0 {
                0.0
            } else {
                let px = std::f32::consts::PI * x;
                3.0 * px.sin() * (px / 3.0).sin() / (px * px)
            }
        };
        for i in 0..out_len {
            let center = (i as f32 + 0.5) * scale;
            let lo = ((center - support).floor().max(0.0)) as usize;
            let hi = ((center + support).ceil() as usize).min(src_len);
            let weights: Vec<f32> = (lo..hi).map(|j| lanczos((j as f32 + 0.5 - center) / fs)).collect();
            let total: f32 = weights.iter().sum();
            for line in 0..(if horizontal { sh } else { sw }) {
                let mut acc = [0f32; 4];
                for (k, wgt) in weights.iter().enumerate() {
                    let j = lo + k;
                    let at = if horizontal { (line * sw + j) * 4 } else { (j * sw + line) * 4 };
                    for c in 0..4 {
                        acc[c] += data[at + c] * wgt;
                    }
                }
                let to = if horizontal { (line * ow + i) * 4 } else { (i * ow + line) * 4 };
                for c in 0..4 {
                    out[to + c] = acc[c] / total;
                }
            }
        }
        out
    }
    let (sw, sh) = (src.width() as usize, src.height() as usize);
    let data: Vec<f32> = src.data().iter().map(|&b| b as f32).collect();
    let across = pass(&data, (sw, sh), w as usize, true);
    let done = pass(&across, (w as usize, sh), h as usize, false);
    let mut px: Vec<u8> = Vec::with_capacity(done.len());
    for p in done.chunks(4) {
        let a = p[3].round().clamp(0.0, 255.0);
        px.extend(p[..3].iter().map(|c| c.round().clamp(0.0, a) as u8));
        px.push(a as u8);
    }
    Pixmap::from_vec(px, tiny_skia::IntSize::from_wh(w, h).unwrap()).unwrap()
}

/// `img` cut to a smooth circle `size` across (its middle square).
fn circle(img: &Pixmap, size: u32) -> Pixmap {
    let (w, h) = (img.width(), img.height());
    let side = w.min(h);
    let mut square = Pixmap::new(side, side).unwrap();
    square.draw_pixmap(
        -(((w - side) / 2) as i32),
        -(((h - side) / 2) as i32),
        img.as_ref(),
        &PixmapPaint::default(),
        Transform::identity(),
        None,
    );
    let mut out = resize(&square, size, size);
    let mut mask = Mask::new(size, size).unwrap();
    let oval = PathBuilder::from_oval(Rect::from_xywh(0.0, 0.0, size as f32, size as f32).unwrap()).unwrap();
    mask.fill_path(&oval, FillRule::Winding, true, Transform::identity());
    for (px, m) in out.data_mut().chunks_mut(4).zip(mask.data()) {
        for c in px {
            *c = ((*c as u16 * *m as u16 + 127) / 255) as u8;
        }
    }
    out
}

/// Pillow's GaussianBlur(radius): three extended box blurs (radius is the deviation).
fn blur(img: &mut Pixmap, radius: f32) {
    let sigma2 = radius * radius / 3.0;
    let l = (((12.0 * sigma2 + 1.0).sqrt() - 1.0) / 2.0).floor();
    let a = (2.0 * l + 1.0) * (l * (l + 1.0) - 3.0 * sigma2) / (6.0 * (sigma2 - (l + 1.0) * (l + 1.0)));
    let (l, norm) = (l as isize, 2.0 * l + 1.0 + 2.0 * a);
    let (w, h) = (img.width() as usize, img.height() as usize);
    let mut data: Vec<f32> = img.data().iter().map(|&b| b as f32).collect();
    let mut line = Vec::new();
    for horizontal in [true, false] {
        let (n, lines) = if horizontal { (w, h) } else { (h, w) };
        let at = |ln: usize, i: usize| if horizontal { (ln * w + i) * 4 } else { (i * w + ln) * 4 };
        for ln in 0..lines {
            for _ in 0..3 {
                line.clear();
                line.extend((0..n).map(|i| {
                    let p = at(ln, i);
                    [data[p], data[p + 1], data[p + 2], data[p + 3]]
                }));
                let px = |i: isize| line[i.clamp(0, n as isize - 1) as usize];
                let mut sum = [0f32; 4];
                for j in -l..=l {
                    for c in 0..4 {
                        sum[c] += px(j)[c];
                    }
                }
                for i in 0..n as isize {
                    let (lo, hi) = (px(i - l - 1), px(i + l + 1));
                    let p = at(ln, i as usize);
                    for c in 0..4 {
                        data[p + c] = (sum[c] + a * (lo[c] + hi[c])) / norm;
                    }
                    let (out, inn) = (px(i - l), px(i + l + 1));
                    for c in 0..4 {
                        sum[c] += inn[c] - out[c];
                    }
                }
            }
        }
    }
    for (d, s) in img.data_mut().iter_mut().zip(&data) {
        *d = s.round().clamp(0.0, 255.0) as u8;
    }
    // premultiplied: no channel above its alpha
    for px in img.data_mut().chunks_mut(4) {
        let a = px[3];
        for c in &mut px[..3] {
            *c = (*c).min(a);
        }
    }
}

// --- drawing ------------------------------------------------------------------------------------

fn paint(c: u32) -> Paint<'static> {
    let mut p = Paint::default();
    p.set_color_rgba8((c >> 16 & 255) as u8, (c >> 8 & 255) as u8, (c & 255) as u8, 255);
    p.anti_alias = true;
    p
}

/// `amount` of colour `c` over `over`, as the site's color-mix() tints.
fn mix(c: u32, over: u32, amount: f32) -> u32 {
    let ch = |x: u32, s: u32| ((x >> s & 255) as f32 * amount + (over >> s & 255) as f32 * (1.0 - amount)).round() as u32;
    ch(c, 16) << 16 | ch(c, 8) << 8 | ch(c, 0)
}

fn rounded(pm: &mut Pixmap, x0: f32, y0: f32, x1: f32, y1: f32, r: f32, c: u32) {
    let k = r * 0.552_284_8;
    let mut b = PathBuilder::new();
    b.move_to(x0 + r, y0);
    b.line_to(x1 - r, y0);
    b.cubic_to(x1 - r + k, y0, x1, y0 + r - k, x1, y0 + r);
    b.line_to(x1, y1 - r);
    b.cubic_to(x1, y1 - r + k, x1 - r + k, y1, x1 - r, y1);
    b.line_to(x0 + r, y1);
    b.cubic_to(x0 + r - k, y1, x0, y1 - r + k, x0, y1 - r);
    b.line_to(x0, y0 + r);
    b.cubic_to(x0, y0 + r - k, x0 + r - k, y0, x0 + r, y0);
    b.close();
    if let Some(path) = b.finish() {
        pm.fill_path(&path, &paint(c), FillRule::Winding, Transform::identity(), None);
    }
}

fn disc(pm: &mut Pixmap, x: f32, y: f32, size: f32, c: u32) {
    if let Some(path) = Rect::from_xywh(x, y, size, size).and_then(PathBuilder::from_oval) {
        pm.fill_path(&path, &paint(c), FillRule::Winding, Transform::identity(), None);
    }
}

struct Text<'a> {
    font: &'a FontVec,
    size: f32,
}

impl Text<'_> {
    fn scale(&self) -> f32 {
        self.size / self.font.units_per_em().unwrap_or(1000.0)
    }

    /// A character's advance, whole pixels as FreeType's hinted advances (Pillow's basic layout).
    fn advance(&self, ch: char) -> f32 {
        (self.font.h_advance_unscaled(self.font.glyph_id(ch)) * self.scale()).round()
    }

    /// Pillow's `getlength`.
    fn length(&self, s: &str) -> f32 {
        s.chars().map(|c| self.advance(c)).sum()
    }

    /// The baseline for Pillow's vertical anchor `v` ('s' baseline, 'm' middle) at `y`.
    fn baseline(&self, y: f32, v: char) -> f32 {
        let asc = (self.font.ascent_unscaled() * self.scale()).ceil();
        let desc = (-self.font.descent_unscaled() * self.scale()).ceil();
        if v == 'm' { y + (asc - desc) / 2.0 } else { y }
    }

    /// Adds `s`'s outlines from (x, baseline).
    fn outline(&self, b: &mut PathBuilder, mut x: f32, base: f32, s: &str, step: f32) {
        let k = self.scale();
        for ch in s.chars() {
            let id = self.font.glyph_id(ch);
            if let Some(o) = self.font.outline(id) {
                let p = |pt: ab_glyph::Point| (x + pt.x * k, base - pt.y * k);
                let mut last: Option<(f32, f32)> = None;
                for c in &o.curves {
                    let start = match c {
                        OutlineCurve::Line(a, _) | OutlineCurve::Quad(a, _, _) | OutlineCurve::Cubic(a, _, _, _) => p(*a),
                    };
                    if last != Some(start) {
                        if last.is_some() {
                            b.close();
                        }
                        b.move_to(start.0, start.1);
                    }
                    let end = match c {
                        OutlineCurve::Line(_, e) => {
                            let e = p(*e);
                            b.line_to(e.0, e.1);
                            e
                        }
                        OutlineCurve::Quad(_, c1, e) => {
                            let (c1, e) = (p(*c1), p(*e));
                            b.quad_to(c1.0, c1.1, e.0, e.1);
                            e
                        }
                        OutlineCurve::Cubic(_, c1, c2, e) => {
                            let (c1, c2, e) = (p(*c1), p(*c2), p(*e));
                            b.cubic_to(c1.0, c1.1, c2.0, c2.1, e.0, e.1);
                            e
                        }
                    };
                    last = Some(end);
                }
                if last.is_some() {
                    b.close();
                }
            }
            x += self.advance(ch) + step;
        }
    }

    /// `_text`: `s` with the site's letter-spacing (`tracking` em) from its left ('l'), middle
    /// ('m') or right ('r') edge; returns its width.
    fn draw(&self, pm: &mut Pixmap, x: f32, y: f32, s: &str, c: u32, tracking: f32, anchor: &str) -> f32 {
        let step = tracking * self.size;
        let n = s.chars().count();
        let width = self.length(s) + step * n.saturating_sub(1) as f32;
        let mut a = anchor.chars();
        let (h, v) = (a.next().unwrap_or('l'), a.next().unwrap_or('s'));
        let left = match h {
            'r' => x - width,
            'm' => x - width / 2.0,
            _ => x,
        };
        let mut b = PathBuilder::new();
        self.outline(&mut b, left, self.baseline(y, v), s, step);
        if let Some(path) = b.finish() {
            pm.fill_path(&path, &paint(c), FillRule::Winding, Transform::identity(), None);
        }
        width
    }
}

fn int(p: &Map<String, Value>, k: &str) -> i64 {
    p.get(k).and_then(|v| py::int(v)).unwrap_or(0) as i64
}

fn draw(a: &Assets, p: &Map<String, Value>, avatar: Option<&Pixmap>, site: &str) -> Vec<u8> {
    let font = |w: Weight, size: f32| Text { font: &a.fonts[w as usize], size };
    let mut pm = Pixmap::new(W, H).unwrap();
    pm.fill(tiny_skia::Color::from_rgba8((GROUND >> 16) as u8, (GROUND >> 8 & 255) as u8, (GROUND & 255) as u8, 255));
    let rank = py::str_of(p.get("rank").unwrap_or(&Value::Null));
    let placed = rank != UNRANKED;
    let rank_c = CARD_RANKS.iter().find(|(r, _)| *r == rank).map_or(INK2, |(_, c)| *c);
    let right = W as f32 - PAD;
    let username = py::str_of(p.get("username").unwrap_or(&Value::Null));
    let pl = p.get("placement").and_then(Value::as_object);
    let pl_n = |k: &str| pl.and_then(|m| m.get(k)).map(py::str_of).unwrap_or_default();
    let progress = format!("{}/{}", pl_n("played"), pl_n("required"));
    let plain = PixmapPaint::default();
    let id = Transform::identity();

    // Top: the RinkSide mark and the site's address.
    pm.draw_pixmap(PAD as i32, 44, a.logo.as_ref(), &plain, id, None);
    font(Weight::ExtraBold, 30.0).draw(&mut pm, PAD + 56.0, 66.0, "RinkSide", INK, -0.03, "lm");
    let host = site.split_once("://").map_or("", |(_, rest)| rest.split(['/', '?', '#']).next().unwrap_or(""));
    if !host.is_empty() {
        font(Weight::Medium, 22.0).draw(&mut pm, right, 66.0, host, INK3, 0.0, "rm");
    }

    // The head: badge (rank picture, theirs on its corner; before placement, theirs alone).
    let (top, badge) = (150.0, BADGE as f32);
    if placed {
        if let Some((_, mark)) = a.ranks.iter().find(|(r, _)| *r == rank) {
            pm.draw_pixmap(PAD as i32, top as i32, mark.as_ref(), &plain, id, None);
        }
        if let Some(av) = avatar {
            let (corner, ring) = (68.0, 5.0);
            let (cx, cy) = (PAD + badge - corner + 10.0, top + badge - corner + 4.0);
            disc(&mut pm, cx - ring, cy - ring, corner + ring * 2.0, GROUND);
            pm.draw_pixmap(cx as i32, cy as i32, circle(av, corner as u32).as_ref(), &plain, id, None);
        }
    } else {
        let size = 156.0;
        let (ax, ay) = (PAD + ((badge - size) / 2.0).floor(), top + ((badge - size) / 2.0).floor());
        match avatar {
            Some(av) => pm.draw_pixmap(ax as i32, ay as i32, circle(av, size as u32).as_ref(), &plain, id, None),
            None => {
                disc(&mut pm, ax, ay, size, INK);
                let initial: String = username.chars().next().unwrap_or('?').to_uppercase().collect();
                font(Weight::ExtraBold, 70.0).draw(&mut pm, ax + size / 2.0, ay + size / 2.0, &initial, GROUND, 0.0, "mm");
            }
        }
    }

    // Rating (or placement progress), right.
    let big = if placed { py::str_of(p.get("rating").unwrap_or(&Value::Null)) } else { progress.clone() };
    let rating_w = font(Weight::ExtraBold, 136.0).draw(&mut pm, right, top + 112.0, &big, if placed { rank_c } else { INK }, -0.04, "rs");
    font(Weight::Bold, 22.0).draw(&mut pm, right, top + 148.0, if placed { "Rating" } else { "Placement games" }, INK3, 0.0, "rs");

    // Name: the server's name tag colour and glow, as on the profile and in the game.
    let nx = PAD + badge + 40.0;
    let room = right - rating_w - 48.0 - nx;
    let mut size = 104.0;
    while size > 44.0 && font(Weight::ExtraBold, size).length(&username) * 0.95 > room {
        size -= 4.0;
    }
    let name_font = font(Weight::ExtraBold, size);
    let mut name: Vec<char> = username.chars().collect();
    while name.len() > 1 && name_font.length(&name.iter().collect::<String>()) * 0.95 > room {
        name.truncate(name.len() - 2);
        name.push('\u{2026}');
    }
    let name: String = name.into_iter().collect();
    let tag = p.get("tag").and_then(Value::as_object);
    let tag_n = |k: &str| tag.and_then(|t| t.get(k)).and_then(Value::as_u64).map(|c| c as u32);
    let colour = tag_n("color").filter(|c| *c != 0xFFFFFF).unwrap_or(INK);
    let base = top + 98.0;
    if let Some(glow) = tag_n("glow").filter(|_| colour != INK) {
        // The glow drawn and blurred on a layer around the name only (blurring the whole card's
        // transparent rest changes nothing).
        let margin = 48.0;
        let width = name_font.length(&name) + 1.0;
        let (gx, gy) = ((nx - margin).floor(), (base - size - margin).floor());
        if let Some(mut layer) = Pixmap::new((width + 2.0 * margin) as u32, (size * 1.4 + 2.0 * margin) as u32) {
            name_font.draw(&mut layer, nx - gx, base - gy, &name, glow, -0.05, "ls");
            blur(&mut layer, 12.0);
            pm.draw_pixmap(gx as i32, gy as i32, layer.as_ref(), &plain, id, None);
        }
    }
    name_font.draw(&mut pm, nx, base, &name, colour, -0.05, "ls");

    // Under the name: role and rank chips, then how long they've played.
    let (mut x, chip_y, chip_h) = (nx, base + 30.0, 42.0);
    let mut chips = Vec::new();
    let role = py::str_of(p.get("role").unwrap_or(&Value::Null));
    if py::truthy(p.get("role").unwrap_or(&Value::Null)) {
        chips.push((role, tag_n("color").filter(|c| *c != 0).unwrap_or(0x888888)));
    }
    chips.push((if placed { rank.clone() } else { format!("Placement {progress}") }, if placed { rank_c } else { INK2 }));
    let cf = font(Weight::ExtraBold, 20.0);
    for (label, c) in &chips {
        let w = cf.length(label) + 36.0;
        rounded(&mut pm, x, chip_y, x + w, chip_y + chip_h, chip_h / 2.0, mix(*c, GROUND, 0.14));
        cf.draw(&mut pm, x + w / 2.0, chip_y + chip_h / 2.0, label, *c, 0.0, "mm");
        x += w + 14.0;
    }
    let joined = p.get("joined").and_then(Value::as_f64).unwrap_or(0.0);
    let since = chrono::DateTime::from_timestamp(joined.floor() as i64, 0).map(|d| d.format("%B %Y").to_string()).unwrap_or_default();
    font(Weight::Medium, 21.0).draw(&mut pm, x + 2.0, chip_y + chip_h / 2.0, &format!("On RinkSide since {since}"), INK2, 0.0, "lm");

    // The stats row.
    let (wins, losses, draws, games) = (int(p, "wins"), int(p, "losses"), int(p, "draws"), int(p, "games"));
    let pct = if games != 0 { py::round(100.0 * wins as f64 / games as f64) } else { 0 };
    let record = format!("{wins}-{losses}{}", if draws != 0 { format!("-{draws}") } else { String::new() });
    let stats = [
        ("Record", record),
        ("Games", games.to_string()),
        ("Win rate", format!("{pct}%")),
        ("Goals for:against", format!("{}:{}", int(p, "goals_for"), int(p, "goals_against"))),
    ];
    let (gap, box_top, box_bottom) = (16.0, 404.0, H as f32 - PAD);
    let box_w = (W as f32 - 2.0 * PAD - gap * 3.0) / 4.0;
    let mut vs = 62.0; // one size for every number, the largest that fits them all
    while vs > 34.0 && stats.iter().map(|(_, v)| font(Weight::ExtraBold, vs).length(v)).fold(0.0, f32::max) > box_w - 56.0 {
        vs -= 4.0;
    }
    for (i, (label, value)) in stats.iter().enumerate() {
        let bx = PAD + i as f32 * (box_w + gap);
        rounded(&mut pm, bx, box_top, bx + box_w, box_bottom, 24.0, GROUND2);
        font(Weight::Bold, 22.0).draw(&mut pm, bx + 28.0, box_top + 44.0, label, INK2, 0.0, "ls");
        font(Weight::ExtraBold, vs).draw(&mut pm, bx + 28.0, box_bottom - 34.0, value, INK, -0.03, "ls");
    }
    encode_rgb(&pm)
}

/// The card as an RGB PNG (it's opaque).
fn encode_rgb(pm: &Pixmap) -> Vec<u8> {
    let rgb: Vec<u8> = pm.data().chunks(4).flat_map(|p| [p[0], p[1], p[2]]).collect();
    let mut out = Vec::new();
    let mut e = png::Encoder::new(&mut out, pm.width(), pm.height());
    e.set_color(png::ColorType::Rgb);
    e.set_depth(png::BitDepth::Eight);
    e.set_compression(png::Compression::High);
    let mut w = e.write_header().expect("a PNG header");
    w.write_image_data(&rgb).expect("the PNG data");
    drop(w);
    out
}
