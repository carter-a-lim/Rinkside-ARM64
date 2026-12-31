//! What Enhanced graphics changes in each game file, made from the player's own copy of it
//! (graphics_mod.rs writes and puts back the files). Nothing of the game is in here: only
//! numbers, picture filters, new shader instructions and skate marks drawn from scratch.
//!
//! Every recipe works on the game's original file only (`originals.txt` has their SHA-256):
//! another version is left alone.

use std::sync::OnceLock;

use super::image::{Edge, Image};
use super::{back_line, noise, rx2, Recipe};

/// SHA-256 and path of each changed file.
const ORIGINALS: &str = include_str!("originals.txt");
/// Lighting, exposure, ice, snow, skin and gear values, and the rink glass's reflections: which
/// file (renddb.bin, renddb.vlt or env_glass.fxo), offset, new bytes, the number.
const LIGHT: &str = include_str!("light_values.txt");
/// The skate marks' tile, in pixels a side.
const CUTS_SIZE: usize = 2048;
/// Which version of the look this is. A new number whenever anything here changes: files made
/// by another version are then made again from the originals.
pub const VERSION: &str = "2";
/// The changed shaders, as pieces of the player's own ("copy", from, length) and new bytes.
const SHADERS: &str = include_str!("shaders.txt");
/// The ice programs read their settings (how far, how much) from the first.
const ICE: &[&str] =
    &["attribdb/renddb.bin", "shaders/env_ice.fxo", "shaders/env_ice_1hotspots.fxo", "shaders/env_ice_2hotspots.fxo"];
/// Shades the fans; their pictures are a little brighter to make up for it.
const FANS: &str = "shaders/crowd_skin.fxo";

/// Files changed together or not at all, in the order they go on.
pub fn together() -> Vec<Vec<String>> {
    let pictures = originals().map(|(_, rel)| rel).filter(|rel| rel.starts_with("rendering/crowd/"));
    vec![ICE.iter().map(|r| r.to_string()).collect(), pictures.chain([FANS]).map(str::to_string).collect()]
}

/// The script that lists the game's drawing steps: contact shadows during play too.
const DRAWING: &str = "scrape/default.scrape";

/// Every changed file, the same online and offline: only what is drawn changes, never the match.
pub fn recipes() -> Vec<Recipe> {
    originals().map(|(sha, rel)| recipe(sha, rel)).collect()
}

fn originals() -> impl Iterator<Item = (&'static str, &'static str)> {
    ORIGINALS.lines().filter_map(|l| l.split_once(' '))
}

fn recipe(sha: &'static str, rel: &'static str) -> Recipe {
    Recipe {
        rel: rel.to_string(),
        make: Box::new(move |b| if crate::sha256_hex(b) == sha { make(rel, b) } else { None }),
    }
}

fn make(rel: &str, b: &[u8]) -> Option<Vec<u8>> {
    match rel {
        "attribdb/renddb.bin" => light(b, "bin"),
        "attribdb/renddb.vlt" => light(b, "vlt"),
        // Weaker reflections: the fourth of its eight numbers, 3.0 to 1.0.
        "shaders/env_glass.fxo" => light(b, "glass"),
        _ if rel.starts_with("shaders/") => shader(rel, b),
        "rendering/jersey/texlib_1_999.rx2" => back_line::soften(b),
        DRAWING => contact_shadows(b),
        "rendering/icesurface/ice_lines_0_cm.rx2" => ice_lines(b),
        "rendering/icesurface/ice_normal_nm.rx2" => ice_normal(b),
        "rendering/icesurface/ice_spec_sm.rx2" => ice_shine(b),
        _ if rel.starts_with("rendering/crowd/") => crowd(rel, b),
        _ => None,
    }
}

fn light(b: &[u8], file: &str) -> Option<Vec<u8>> {
    let mut d = b.to_vec();
    for l in LIGHT.lines() {
        let mut part = l.split(' ');
        if part.next() != Some(file) {
            continue;
        }
        let at = usize::from_str_radix(part.next()?, 16).ok()?;
        let v = u32::from_str_radix(part.next()?, 16).ok()?;
        d.get_mut(at..at + 4)?.copy_from_slice(&v.to_be_bytes());
    }
    Some(d)
}

/// A shader put together from pieces of the player's own.
/// - Ice: the wear drawn at a spot is the larger of what the game recorded there and part of
///   what it recorded closer to centre ice, so the corners don't stay spotless, then a tenth
///   less overall. The wear the game keeps is as it was.
/// - Seats: calmer and darker, like the rest of the crowd.
/// - Fans: darker from the shoulders down to their seat.
fn shader(rel: &str, b: &[u8]) -> Option<Vec<u8>> {
    let (mut d, mut here) = (Vec::with_capacity(b.len()), false);
    for l in SHADERS.lines() {
        let (what, rest) = l.split_once(' ')?;
        match what {
            "file" => here = rest == rel,
            _ if !here => {}
            "copy" => {
                let (from, len) = rest.split_once(' ')?;
                let (from, len) = (usize::from_str_radix(from, 16).ok()?, usize::from_str_radix(len, 16).ok()?);
                d.extend(b.get(from..from + len)?);
            }
            _ => {
                for i in (0..rest.len()).step_by(2) {
                    d.push(u8::from_str_radix(rest.get(i..i + 2)?, 16).ok()?);
                }
            }
        }
    }
    (d.len() == b.len()).then_some(d)
}

/// Contact shadows during play too: in proc RenderSSAO, the check that skips them then (its
/// "else" and "endif" with it) is blanked.
fn contact_shadows(b: &[u8]) -> Option<Vec<u8>> {
    let mut lines: Vec<&[u8]> = b.split(|c| *c == b'\n').collect();
    let text = |l: &[u8]| String::from_utf8_lossy(l).trim().to_string();
    let ends: &[u8] = if lines.first()?.ends_with(b"\r") { b"\t\r" } else { b"\t" };
    let start = lines.iter().position(|l| text(l) == "proc RenderSSAO")?;
    let check = start + lines[start..].iter().position(|l| text(l).contains("ifnot renderoptions is_in_gameplay"))?;
    lines[check] = ends;
    let mut depth = 0;
    for l in lines[check + 1..].iter_mut() {
        let t = text(l);
        match t.split_whitespace().next() {
            Some("if" | "ifnot") => depth += 1,
            Some("endif") if depth == 0 => {
                *l = ends;
                return Some(lines.join(&b'\n'));
            }
            Some("endif") => depth -= 1,
            Some("else") if depth == 0 => *l = ends,
            _ => {}
        }
    }
    None
}

fn only(b: &[u8]) -> Option<Image<4>> {
    match rx2::rasters(b)?.as_slice() {
        [r] => r.read(b),
        _ => None,
    }
}

/// Darker, slightly greyer and cooler; the fans (not the chairs) also with clearer folds and faces.
fn crowd(rel: &str, b: &[u8]) -> Option<Vec<u8>> {
    let old = only(b)?;
    let calm = old.map(|p, _| {
        let g = (p[0] + p[1] + p[2]) / 3.0;
        let c = |i: usize, tone: f32| (g + (p[i] - g) * 0.85) * tone;
        [c(0, 0.97), c(1, 0.99), c(2, 1.04)]
    });
    let img = if rel.ends_with("/chair_cm.rx2") {
        calm.map(|p, _| p.map(|v| v * 0.5))
    } else {
        // Each point against its surroundings, with the picture as bright as before on average.
        let light = calm.map(|p, _| [(p[0] + p[1] + p[2]) / 3.0 + 1.0]);
        let around = light.blur(old.h as f64 / 1024.0 * 7.0, Edge::Mirror);
        let detail = light.map(|l, i| [(l[0] / around.px[i][0]).powf(0.6).clamp(0.55, 1.5)]);
        let sum = |f: &dyn Fn(usize) -> f32| (0..light.px.len()).map(|i| f(i) as f64).sum::<f64>();
        let even = (sum(&|i| light.px[i][0]) / sum(&|i| light.px[i][0] * detail.px[i][0])) as f32;
        calm.map(|p, i| p.map(|v| v * detail.px[i][0] * even * 0.58))
    };
    let img = img.map(|p, i| {
        let c = p.map(|v| v.clamp(0.0, 255.0));
        [c[0], c[1], c[2], old.px[i][3]]
    });
    rx2::write_one(b, &img, true)
}

/// The large picture brought back to the size of the original, so the file takes no more of
/// the little room the game has while a match loads. `strength` times its difference from the
/// original. It goes through the larger file's own compression first, as the approved ones did.
fn same_size(b: &[u8], large: &Image<4>, strength: f32) -> Option<Vec<u8>> {
    let old = only(b)?;
    let small = only(&rx2::write_one(b, large, false)?)?.shrink(old.w, old.h);
    let img = small.map(|p, i| {
        std::array::from_fn(|c| {
            let o = old.px[i][c];
            if strength == 1.0 { p[c] } else { (o + (p[c] - o) * strength).clamp(0.0, 255.0) }
        })
    });
    rx2::write_one(b, &img, false)
}

/// The painted lines and logos with clean edges, worked out twice as large.
fn ice_lines(b: &[u8]) -> Option<Vec<u8>> {
    let a = only(b)?.map(|p, _| [p[0], p[1], p[2]]);
    let white = paint_white(&a);
    let up = a.enlarge(2, Edge::Repeat);
    let (soft, wide) = (up.blur(1.6, Edge::Mirror), up.blur(2.0, Edge::Mirror));
    let (lo, hi) = up.range(2);
    let img = up.map(|u, i| {
        let edge = (0..3).map(|c| (u[c] - wide.px[i][c]).abs()).fold(0.0, f32::max);
        let k = ((edge - 3.0) / 10.0).clamp(0.0, 1.0);
        let c = |c: usize| {
            let sharp = (u[c] + 1.1 * (u[c] - soft.px[i][c])).clamp(0.0, 255.0).max(lo.px[i][c]).min(hi.px[i][c]);
            (sharp * k + u[c] * (1.0 - k)).min(white[c])
        };
        [c(0), c(1), c(2), 255.0]
    });
    same_size(b, &img, 1.0)
}

/// The ice's own white in the lines picture: the middle of the colours nearest to it, out of
/// the four paints (white, red, blue, light blue).
fn paint_white(a: &Image<3>) -> [f32; 3] {
    let mut paint = [[230.0, 234.0, 230.0], [200.0, 16.0, 46.0], [0.0, 51.0, 160.0], [80.0, 176.0, 224.0f32]];
    for _ in 0..4 {
        let mut count = vec![[[0usize; 256]; 3]; 4];
        for p in &a.px {
            let far = paint.map(|q| (0..3).map(|c| (p[c] - q[c]) * (p[c] - q[c])).sum::<f32>());
            let n = (0..4).fold(0, |m, i| if far[i] < far[m] { i } else { m });
            if far[n] < 900.0 {
                (0..3).for_each(|c| count[n][c][p[c] as usize] += 1);
            }
        }
        for (n, by) in count.iter().enumerate() {
            let total: usize = by[0].iter().sum();
            if total > 50 {
                paint[n] = std::array::from_fn(|c| {
                    let nth = |k: usize| {
                        let mut seen = 0;
                        by[c].iter().position(|v| { seen += v; seen > k }).unwrap_or(255) as f32
                    };
                    (nth((total - 1) / 2) + nth(total / 2)) / 2.0
                });
            }
        }
    }
    paint[0]
}

/// The new skate marks and the ice's fine grain, on a tile that repeats without a seam.
struct Marks {
    /// How deep the cuts are (0 and down), and how white.
    depth: Image<1>,
    white: Image<1>,
    grain: Image<1>,
    pebble: Image<1>,
}

fn marks() -> &'static Marks {
    static MARKS: OnceLock<Marks> = OnceLock::new();
    MARKS.get_or_init(|| {
        // Seed 1909, as numpy's default_rng makes it: the look was approved with these cuts.
        let mut rng = noise::Pcg64::new(
            310482511015959520493174516726573176862,
            28623866222425764814091526218160968403,
        );
        let mut cuts = Cuts { depth: Image::new(CUTS_SIZE, CUTS_SIZE), white: Image::new(CUTS_SIZE, CUTS_SIZE) };
        for _ in 0..260 {
            let (depth, length, curve) = (rng.between(0.15, 0.5), rng.between(300.0, 1500.0), rng.normal() * 0.9);
            cuts.add(&mut rng, depth, 0.0, length, curve, false);
        }
        for i in 0..60 {
            let (depth, length, curve) = (rng.between(0.4, 0.9), rng.between(500.0, 1900.0), rng.normal() * 1.3);
            cuts.add(&mut rng, depth, 1.0, length, curve, i % 3 == 0);
        }
        for _ in 0..26 {
            let (depth, length, curve) = (rng.between(0.5, 1.0), rng.between(60.0, 220.0), rng.normal() * 2.8);
            cuts.add(&mut rng, depth, 0.0, length, curve, true);
        }
        let n = CUTS_SIZE * CUTS_SIZE;
        let mut noise = |sigma: f64| {
            let px = (0..n).map(|_| [rng.normal() as f32]).collect();
            let img = Image { w: CUTS_SIZE, h: CUTS_SIZE, px }.blur(sigma, Edge::Wrap);
            let mean = img.px.iter().map(|p| p[0] as f64).sum::<f64>() / n as f64;
            let var = img.px.iter().map(|p| (p[0] as f64 - mean).powi(2)).sum::<f64>() / n as f64;
            img.map(|p, _| [p[0] / var.sqrt() as f32])
        };
        let (grain, pebble) = (noise(1.2), noise(9.0));
        Marks { depth: cuts.depth, white: cuts.white, grain, pebble }
    })
}

struct Cuts {
    depth: Image<1>,
    white: Image<1>,
}

impl Cuts {
    /// One skate's cut, or both skates' when `twin`: a curve of 60 short lines from a random
    /// place. `wide` is how far from the middle it stays at full strength, in pixels.
    fn add(&mut self, rng: &mut noise::Pcg64, depth: f64, wide: f64, length: f64, curve: f64, twin: bool) {
        const LINES: usize = 60;
        let size = CUTS_SIZE as f64;
        let (mut x, mut y) = (rng.between(0.0, size), rng.between(0.0, size));
        let mut t = rng.between(0.0, 2.0 * std::f64::consts::PI);
        let step = length / LINES as f64;
        let mut points = Vec::with_capacity(LINES);
        for _ in 0..LINES {
            points.push((x, y));
            x += t.cos() * step;
            y += t.sin() * step;
            t += curve / LINES as f64;
        }
        let mut lines = vec![points.clone()];
        if twin {
            let apart = rng.between(5.0, 9.0);
            lines.push(points.iter().map(|p| (p.0 - apart * t.sin(), p.1 + apart * t.cos())).collect());
        }
        for line in lines {
            for (at, strength) in stroke(&line, wide) {
                let v = strength * depth as f32;
                self.depth.px[at][0] -= v;
                self.white.px[at][0] = self.white.px[at][0].max(v);
            }
        }
    }
}

/// The pixels a line through `points` covers on the repeating tile, and how much of each.
fn stroke(points: &[(f64, f64)], wide: f64) -> std::collections::HashMap<usize, f32> {
    /// How much of a pixel is covered, by its distance from the line in eighths of a pixel.
    const SOFT: [f64; 14] = [0.95, 0.935, 0.89, 0.81, 0.69, 0.54, 0.39, 0.26, 0.162, 0.09, 0.046, 0.018, 0.0, 0.0];
    let reach = wide + 1.5;
    let points: Vec<_> = points.iter().map(|p| ((p.0 * 16.0).trunc() / 16.0, (p.1 * 16.0).trunc() / 16.0)).collect();
    let mut out = std::collections::HashMap::new();
    for ends in points.windows(2) {
        let ((ax, ay), (bx, by)) = (ends[0], ends[1]);
        let (dx, dy) = (bx - ax, by - ay);
        let len2 = dx * dx + dy * dy;
        for y in (ay.min(by) - reach).ceil() as i64..=(ay.max(by) + reach).floor() as i64 {
            for x in (ax.min(bx) - reach).ceil() as i64..=(ax.max(bx) + reach).floor() as i64 {
                let (px, py) = (x as f64 - ax, y as f64 - ay);
                let along = ((px * dx + py * dy) / len2).clamp(0.0, 1.0);
                let far = (px - along * dx).hypot(py - along * dy) - wide;
                if far >= 1.5 {
                    continue;
                }
                let covered = if far <= 0.0 && wide > 0.0 {
                    1.0
                } else {
                    let (i, f) = ((far * 8.0) as usize, (far * 8.0).fract());
                    SOFT[i] * (1.0 - f) + SOFT[i + 1] * f
                };
                let tile = |v: i64| v.rem_euclid(CUTS_SIZE as i64) as usize;
                let seen: &mut f32 = out.entry(tile(y) * CUTS_SIZE + tile(x)).or_default();
                *seen = seen.max(covered as f32);
            }
        }
    }
    out
}

fn tile_times4(b: &[u8]) -> Option<Image<4>> {
    only(b).filter(|a| a.w * 4 == CUTS_SIZE && a.h * 4 == CUTS_SIZE).map(|a| a.enlarge(4, Edge::Wrap))
}

/// The ice's relief with the new cuts in it, worked out four times larger.
fn ice_normal(b: &[u8]) -> Option<Vec<u8>> {
    let (a, m) = (tile_times4(b)?, marks());
    let h = m.depth.blur(0.8, Edge::Wrap).map(|p, i| [p[0] * 1.5 + m.grain.px[i][0] * 0.035 + m.pebble.px[i][0] * 0.10]);
    let n = CUTS_SIZE;
    let img = Image::make(n, n, |x, y| {
        let gx = (h.get((x + 1) % n, y)[0] - h.get((x + n - 1) % n, y)[0]) / 2.0;
        let gy = (h.get(x, (y + 1) % n)[0] - h.get(x, (y + n - 1) % n)[0]) / 2.0;
        let p = a.get(x, y);
        let c = |v: f32, g: f32| ((v / 127.5 - 1.0 - g * 0.55).clamp(-0.8, 0.8) + 1.0) * 127.5;
        [c(p[0], gx), c(p[1], gy), 255.0, 255.0]
    });
    same_size(b, &img, 1.2)
}

/// How the ice shines with the new cuts in it, worked out four times larger.
fn ice_shine(b: &[u8]) -> Option<Vec<u8>> {
    let (a, m) = (tile_times4(b)?, marks());
    let white = m.white.blur(0.6, Edge::Wrap);
    let mean = |v: &Image<1>| (v.px.iter().map(|p| p[0] as f64).sum::<f64>() / v.px.len() as f64) as f32;
    let add = white.map(|g, i| [g[0] * 95.0 + m.grain.px[i][0] * 2.5 + m.pebble.px[i][0] * 3.0]);
    let (add_mean, white_mean) = (mean(&add), mean(&white));
    let img = a.map(|p, i| {
        let c = |v: f32| (v + add.px[i][0] - add_mean).clamp(0.0, 255.0);
        [c(p[0]), c(p[1]), c(p[2]), (p[3] + (white.px[i][0] - white_mean) * 70.0).clamp(0.0, 255.0)]
    });
    same_size(b, &img, 1.1)
}
