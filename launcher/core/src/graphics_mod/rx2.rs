//! The Xbox 360 game's texture files (`.rx2`): reading a picture out of one and writing one
//! back, larger if need be. Layout notes: RinkSide's tools/content/rx2.py.

use super::image::Image;

pub const DXT1: u32 = 18;
const DXT3: u32 = 19;
pub const DXT5: u32 = 20;
/// Two channels (normal maps), each stored like DXT5's alpha.
pub const DXN: u32 = 49;

pub fn be(b: &[u8], o: usize) -> Option<u32> {
    b.get(o..o + 4).map(|s| u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

fn put(b: &mut [u8], o: usize, v: u32) {
    b[o..o + 4].copy_from_slice(&v.to_be_bytes());
}

fn align(v: usize, a: usize) -> usize {
    v.div_ceil(a) * a
}

/// One texture of a file.
#[derive(Clone, Debug, PartialEq)]
pub struct Raster {
    /// Where its data starts in the file, and how long that is.
    pub at: usize,
    pub size: usize,
    pub w: usize,
    pub h: usize,
    pub mips: usize,
    pub format: u32,
    /// Its fetch constant in the header, and its data block record's offset field.
    fetch: usize,
    record: usize,
    pitch: usize,
    packed: bool,
    mip_at: usize,
}

fn block_bytes(format: u32) -> usize {
    if format == DXT1 { 8 } else { 16 }
}

/// Where the header ends and the data starts.
fn header_len(b: &[u8]) -> Option<usize> {
    if b.get(1..7) != Some(b"RW4xb2") {
        return None;
    }
    be(b, 0x44).map(|v| v as usize).filter(|h| *h <= b.len())
}

/// Every texture, in the order of their headers.
pub fn rasters(b: &[u8]) -> Option<Vec<Raster>> {
    let hs = header_len(b)?;
    let mut records = std::collections::HashMap::new();
    for p in (0x40..hs.checked_sub(8)?).step_by(4) {
        if be(b, p) == Some(0x10031) {
            records.entry(be(b, p + 4)? as usize).or_insert(p - 20);
        }
    }
    let mut out = Vec::new();
    for o in (0..hs.checked_sub(52)?).step_by(4) {
        if b[o + 20..o + 28] != *b"\xff\xff\0\0\xff\xff\0\0" || be(b, o + 28)? & 3 != 2 {
            continue;
        }
        let Some(&record) = records.get(&o) else { continue };
        let fetch = o + 28;
        let f: Vec<usize> = (0..6).map(|i| be(b, fetch + 4 * i).map(|v| v as usize)).collect::<Option<_>>()?;
        let r = Raster {
            at: hs + be(b, record)? as usize,
            size: be(b, record + 8)? as usize,
            w: (f[2] & 0x1fff) + 1,
            h: ((f[2] >> 13) & 0x1fff) + 1,
            mips: ((f[4] >> 6) & 15) + 1,
            format: (f[1] & 0x3f) as u32,
            fetch,
            record,
            pitch: ((f[0] >> 22) & 0x1ff) * 32,
            packed: (f[5] >> 11) & 1 == 1,
            mip_at: f[5] & !0xfff,
        };
        out.push(r);
    }
    Some(out)
}

/// The block's place in a tiled surface `width` blocks wide (XGAddress2DTiledOffset).
fn tiled(x: usize, y: usize, width: usize, bpb: usize) -> usize {
    let log = (bpb >> 2) + ((bpb >> 1) >> (bpb >> 2));
    let macro_ = ((x >> 5) + (y >> 5) * (align(width, 32) >> 5)) << (log + 7);
    let micro = ((x & 7) + ((y & 6) << 2)) << log;
    let o = macro_ + ((micro & !15) << 1) + (micro & 15) + ((y & 8) << (3 + log)) + ((y & 1) << 4);
    (((o & !511) << 3) + ((o & 448) << 2) + (o & 63) + ((y & 16) << 7) + (((((y & 8) >> 2) + (x >> 3)) & 3) << 6)) >> log
}

fn log2_ceil(v: usize) -> usize {
    v.next_power_of_two().trailing_zeros() as usize
}

/// (offset in the mip chain, pitch in blocks, x, y in blocks) of each level from 1, and the
/// length of the whole chain. Levels of 16 texels and less share one tile when `packed`.
fn mip_places(w: usize, h: usize, mips: usize, packed: bool, bpb: usize) -> (Vec<(usize, usize, usize, usize)>, usize) {
    let (lw, lh) = (log2_ceil(w), log2_ceil(h));
    let last = if packed { lw.min(lh).saturating_sub(4) } else { usize::MAX };
    let (mut out, mut offset, mut tail) = (Vec::new(), 0, 0);
    for level in 1..mips {
        let blocks = |v: usize, l: usize| align((v.next_power_of_two() >> l).max(1).div_ceil(4), 32);
        let mut place = (offset, blocks(w, level), 0, 0);
        if level <= last {
            tail = offset;
            offset += align(blocks(w, level) * blocks(h, level) * bpb, 4096);
        }
        if level >= last {
            let p = level - last;
            let (x, y) = match (p < 3, lw > lh) {
                (true, true) => (0, 16 >> p),
                (true, false) => (16 >> p, 0),
                (false, true) => ((1 << (lw - last)) >> (p - 2), 0),
                (false, false) => (0, (1 << (lh - last)) >> (p - 2)),
            };
            place = (tail, blocks(w, last), x / 4, y / 4);
        }
        out.push(place);
    }
    (out, offset)
}

fn blocks_of(v: usize, level: usize) -> usize {
    (v >> level).max(1).div_ceil(4)
}

impl Raster {
    /// Whether this reader can take the picture's data at its word.
    fn fits(&self, b: &[u8]) -> bool {
        matches!(self.format, DXT1 | DXT3 | DXT5 | DXN)
            && self.w.is_power_of_two()
            && self.h.is_power_of_two()
            && self.w.min(self.h) >= 32
            && self.at + self.size <= b.len()
            && be(b, self.fetch).is_some_and(|f| f >> 31 == 1)
            && be(b, self.fetch + 4).is_some_and(|f| (f >> 6) & 3 == 1)
    }

    /// Where each block of one level is in the file, row by row.
    fn places(&self, level: usize) -> Option<Vec<usize>> {
        let bpb = block_bytes(self.format);
        let (off, pitch, x0, y0) = if level == 0 {
            (0, align(self.pitch.max(self.w).div_ceil(4), 32), 0, 0)
        } else {
            let p = *mip_places(self.w, self.h, self.mips, self.packed, bpb).0.get(level - 1)?;
            (self.mip_at + p.0, p.1, p.2, p.3)
        };
        let wide = blocks_of(self.w, level);
        let place = |i: usize| self.at + off + tiled(i % wide + x0, i / wide + y0, pitch, bpb) * bpb;
        Some((0..wide * blocks_of(self.h, level)).map(place).collect())
    }

    /// The blocks of one level, row by row, in a PC's byte order.
    fn level(&self, b: &[u8], level: usize) -> Option<Vec<u8>> {
        let mut out = Vec::new();
        for o in self.places(level)? {
            out.extend(b.get(o..o + block_bytes(self.format))?.chunks(2).flat_map(|p| [p[1], p[0]]));
        }
        Some(out)
    }

    /// DXT1 only: one level's colours, not rounded, as red, green, blue.
    pub fn colours(&self, b: &[u8], level: usize) -> Option<Image<3>> {
        if !self.fits(b) || self.format != DXT1 {
            return None;
        }
        let mut out = Image::new(blocks_of(self.w, level) * 4, blocks_of(self.h, level) * 4);
        for (i, blk) in self.level(b, level)?.chunks(8).enumerate() {
            let (bx, by) = (i % (out.w / 4), i / (out.w / 4));
            for (t, p) in decode_bc1_exact(blk).into_iter().enumerate() {
                out.px[(by * 4 + t / 4) * out.w + bx * 4 + t % 4] = p;
            }
        }
        Some(out)
    }

    /// DXT1 only: stores `img` as one level, but just the blocks `which` picks.
    pub fn put_blocks(&self, b: &mut [u8], level: usize, img: &Image<3>, which: impl Fn(usize, usize) -> bool) -> Option<()> {
        for (i, o) in self.places(level)?.into_iter().enumerate() {
            let (bx, by) = (i % (img.w / 4), i / (img.w / 4));
            if which(bx, by) {
                let new = encode_bc1(&std::array::from_fn(|t| *img.get(bx * 4 + t % 4, by * 4 + t / 4)), true);
                for (n, pair) in new.chunks(2).enumerate() {
                    b.get_mut(o + 2 * n..o + 2 * n + 2)?.copy_from_slice(&[pair[1], pair[0]]);
                }
            }
        }
        Some(())
    }

    /// The full-size picture, as red, green, blue, alpha.
    pub fn read(&self, b: &[u8]) -> Option<Image<4>> {
        if !self.fits(b) {
            return None;
        }
        let data = self.level(b, 0)?;
        let mut out = Image::new(self.w, self.h);
        for (i, blk) in data.chunks(block_bytes(self.format)).enumerate() {
            let (bx, by) = (i % (self.w / 4), i / (self.w / 4));
            for (t, p) in decode(blk, self.format).into_iter().enumerate() {
                out.px[(by * 4 + t / 4) * self.w + bx * 4 + t % 4] = p;
            }
        }
        Some(out)
    }
}

fn decode_bc4(b: &[u8]) -> [f32; 16] {
    let (a, z) = (b[0] as u32, b[1] as u32);
    let bits = u64::from_le_bytes([b[2], b[3], b[4], b[5], b[6], b[7], 0, 0]);
    std::array::from_fn(|i| {
        let k = ((bits >> (3 * i)) & 7) as u32;
        (match k {
            0 => a,
            1 => z,
            _ if a > z => ((8 - k) * a + (k - 1) * z) / 7,
            6 => 0,
            7 => 255,
            _ => ((6 - k) * a + (k - 1) * z) / 5,
        }) as f32
    })
}

fn decode(b: &[u8], format: u32) -> [[f32; 4]; 16] {
    if format == DXN {
        let (x, y) = (decode_bc4(b), decode_bc4(&b[8..]));
        return std::array::from_fn(|i| [x[i], y[i], 255.0, 255.0]);
    }
    let alpha: [f32; 16] = match format {
        DXT5 => decode_bc4(b),
        DXT3 => std::array::from_fn(|i| ((b[i / 2] >> (4 * (i % 2))) & 15) as f32 * 17.0),
        _ => [255.0; 16],
    };
    let c = &b[b.len() - 8..];
    let (a, z) = (u16::from_le_bytes([c[0], c[1]]) as u32, u16::from_le_bytes([c[2], c[3]]) as u32);
    let full = |v: u32| [(v >> 11) << 3 | v >> 13, ((v >> 5) & 63) << 2 | (v >> 9) & 3, (v & 31) << 3 | (v >> 2) & 7];
    let (ca, cz) = (full(a), full(z));
    let four = a > z || format != DXT1;
    let bits = u32::from_le_bytes([c[4], c[5], c[6], c[7]]);
    std::array::from_fn(|i| {
        let k = (bits >> (2 * i)) & 3;
        if k == 3 && !four {
            return [0.0; 4];
        }
        let v = |n: usize| {
            (match (k, four) {
                (0, _) => ca[n],
                (1, _) => cz[n],
                (2, true) => (2 * ca[n] + cz[n]) / 3,
                (3, _) => (ca[n] + 2 * cz[n]) / 3,
                _ => (ca[n] + cz[n]) / 2,
            }) as f32
        };
        [v(0), v(1), v(2), alpha[i]]
    })
}

fn decode_bc1_exact(b: &[u8]) -> [[f32; 3]; 16] {
    let (a, z) = (u16::from_le_bytes([b[0], b[1]]), u16::from_le_bytes([b[2], b[3]]));
    let full = |v: u16| [(v >> 11) as f64 * 255.0 / 31.0, ((v >> 5) & 63) as f64 * 255.0 / 63.0, (v & 31) as f64 * 255.0 / 31.0];
    let (ca, cz) = (full(a), full(z));
    let bits = u32::from_le_bytes([b[4], b[5], b[6], b[7]]);
    std::array::from_fn(|i| {
        std::array::from_fn(|n| {
            (match ((bits >> (2 * i)) & 3, a > z) {
                (0, _) => ca[n],
                (1, _) => cz[n],
                (2, true) => (2.0 * ca[n] + cz[n]) / 3.0,
                (3, true) => (ca[n] + 2.0 * cz[n]) / 3.0,
                (2, false) => (ca[n] + cz[n]) / 2.0,
                _ => 0.0,
            }) as f32
        })
    })
}

fn encode_bc4(v: [f32; 16]) -> [u8; 8] {
    let v = v.map(|x| x.round_ties_even().clamp(0.0, 255.0) as i32);
    let (hi, lo) = (*v.iter().max().unwrap(), *v.iter().min().unwrap());
    let mut bits = 0u64;
    if hi != lo {
        let ramp: [i32; 8] = std::array::from_fn(|k| match k as i32 {
            0 => hi,
            1 => lo,
            k => ((8 - k) * hi + (k - 1) * lo) / 7,
        });
        for (i, x) in v.iter().enumerate() {
            bits |= ((0..8).min_by_key(|k| (ramp[*k] - x).abs()).unwrap() as u64) << (3 * i);
        }
    }
    let b = bits.to_le_bytes();
    [hi as u8, lo as u8, b[0], b[1], b[2], b[3], b[4], b[5]]
}

const LEVELS: [f32; 3] = [31.0, 63.0, 31.0];

struct Fit {
    a: u16,
    b: u16,
    pick: [u8; 16],
    error: f32,
}

/// The colour as the block stores it, and as the graphics card shows it.
fn q565(c: [f32; 3]) -> (u16, [f32; 3]) {
    let r: [u16; 3] = std::array::from_fn(|i| (c[i].clamp(0.0, 255.0) * LEVELS[i] / 255.0).round_ties_even().clamp(0.0, LEVELS[i]) as u16);
    let full = [r[0] << 3 | r[0] >> 2, r[1] << 2 | r[1] >> 4, r[2] << 3 | r[2] >> 2];
    (r[0] << 11 | r[1] << 5 | r[2], full.map(f32::from))
}

fn fit(p: &[[f32; 3]; 16], e0: [f32; 3], e1: [f32; 3]) -> Fit {
    let ((mut a, mut ca), (mut b, mut cb)) = (q565(e0), q565(e1));
    if a < b {
        std::mem::swap(&mut a, &mut b);
        std::mem::swap(&mut ca, &mut cb);
    }
    let pal: [[f32; 3]; 4] = [
        ca,
        cb,
        std::array::from_fn(|i| (2.0 * ca[i] + cb[i]) / 3.0),
        std::array::from_fn(|i| (ca[i] + 2.0 * cb[i]) / 3.0),
    ];
    let (mut pick, mut error) = ([0u8; 16], 0.0);
    for (n, t) in p.iter().enumerate() {
        let mut best = f32::MAX;
        for (k, c) in pal.iter().enumerate() {
            let e: f32 = (0..3).map(|i| (t[i] - c[i]) * (t[i] - c[i])).sum();
            if e < best {
                best = e;
                pick[n] = k as u8;
            }
        }
        error += best;
    }
    if a == b {
        pick = [0; 16];
    }
    Fit { a, b, pick, error }
}

/// `greys`: also tries mixing two neighbouring colours, so flat light greys keep no tint.
fn encode_bc1(p: &[[f32; 3]; 16], greys: bool) -> [u8; 8] {
    let mean: [f32; 3] = std::array::from_fn(|i| p.iter().map(|t| t[i]).sum::<f32>() / 16.0);
    let mut cov = [[0f32; 3]; 3];
    for t in p {
        let d: [f32; 3] = std::array::from_fn(|i| t[i] - mean[i]);
        (0..3).for_each(|j| (0..3).for_each(|k| cov[j][k] += d[j] * d[k]));
    }
    let mut ax = [1f32; 3];
    for _ in 0..8 {
        let n: [f32; 3] = std::array::from_fn(|j| (0..3).map(|k| cov[j][k] * ax[k]).sum());
        let len = n.iter().map(|v| v * v).sum::<f32>().sqrt() + 1e-9;
        ax = n.map(|v| v / len);
    }
    let along = p.map(|t| (0..3).map(|i| (t[i] - mean[i]) * ax[i]).sum::<f32>());
    let (hi, lo) = (along.iter().copied().fold(f32::MIN, f32::max), along.iter().copied().fold(f32::MAX, f32::min));
    let mut best = fit(p, std::array::from_fn(|i| mean[i] + ax[i] * hi), std::array::from_fn(|i| mean[i] + ax[i] * lo));
    if greys {
        let g: [f32; 3] = std::array::from_fn(|i| mean[i] * LEVELS[i] / 255.0);
        let k = g.map(|v| ((v - v.floor()) * 3.0).round_ties_even() as usize);
        let end = |up: [f32; 4]| std::array::from_fn(|i| (g[i].floor() + up[k[i]]).clamp(0.0, LEVELS[i]) * 255.0 / LEVELS[i]);
        let c = fit(p, end([0.0, 0.0, 1.0, 1.0]), end([0.0, 1.0, 0.0, 1.0]));
        if c.error < best.error {
            best = c;
        }
    }
    // Least-squares refit of the two end colours.
    for _ in 0..3 {
        let w = best.pick.map(|k| [1.0, 0.0, 2.0 / 3.0, 1.0 / 3.0][k as usize] as f32);
        let aa: f32 = w.iter().map(|w| w * w).sum();
        let bb: f32 = w.iter().map(|w| (1.0 - w) * (1.0 - w)).sum();
        let ab: f32 = w.iter().map(|w| w * (1.0 - w)).sum();
        let det = aa * bb - ab * ab;
        let (mut e0, mut e1) = (mean, mean);
        if det.abs() > 1e-4 {
            for i in 0..3 {
                let x: f32 = (0..16).map(|n| w[n] * p[n][i]).sum();
                let y: f32 = (0..16).map(|n| (1.0 - w[n]) * p[n][i]).sum();
                e0[i] = (x * bb - y * ab) / det;
                e1[i] = (y * aa - x * ab) / det;
            }
        }
        let c = fit(p, e0, e1);
        if c.error < best.error {
            best = c;
        }
    }
    let bits = best.pick.iter().enumerate().fold(0u32, |b, (i, k)| b | (*k as u32) << (2 * i)).to_le_bytes();
    let (a, b) = (best.a.to_le_bytes(), best.b.to_le_bytes());
    [a[0], a[1], b[0], b[1], bits[0], bits[1], bits[2], bits[3]]
}

fn encode(img: &Image<4>, format: u32, greys: bool) -> Vec<u8> {
    let (bw, bh, bpb) = (img.w.div_ceil(4), img.h.div_ceil(4), block_bytes(format));
    let mut out = vec![0u8; bw * bh * bpb];
    let threads = std::thread::available_parallelism().map_or(1, |n| n.get());
    let per = bh.div_ceil(threads);
    std::thread::scope(|s| {
        for (part, chunk) in out.chunks_mut(per * bw * bpb).enumerate() {
            s.spawn(move || {
                for (i, to) in chunk.chunks_mut(bpb).enumerate() {
                    let (bx, by) = (i % bw, part * per + i / bw);
                    let t: [[f32; 4]; 16] =
                        std::array::from_fn(|t| *img.get((bx * 4 + t % 4).min(img.w - 1), (by * 4 + t / 4).min(img.h - 1)));
                    if format == DXN {
                        to[..8].copy_from_slice(&encode_bc4(t.map(|p| p[0])));
                        to[8..].copy_from_slice(&encode_bc4(t.map(|p| p[1])));
                        continue;
                    }
                    if format == DXT5 {
                        to[..8].copy_from_slice(&encode_bc4(t.map(|p| p[3])));
                    }
                    to[bpb - 8..].copy_from_slice(&encode_bc1(&t.map(|p| [p[0], p[1], p[2]]), greys));
                }
            });
        }
    });
    out
}

/// A picture's data as the file holds it (tiled, with every smaller size), and where the smaller sizes start.
fn data(img: &Image<4>, format: u32, greys: bool) -> (Vec<u8>, usize, usize) {
    let bpb = block_bytes(format);
    let mips = log2_ceil(img.w.max(img.h)) + 1;
    let base = align((img.w / 4) * align(img.h / 4, 32) * bpb, 4096);
    let (places, chain) = mip_places(img.w, img.h, mips, true, bpb);
    let mut out = vec![0u8; base + chain];
    let mut cur = img.clone();
    for level in 0..mips {
        if level > 0 {
            cur = cur.shrink((img.w >> level).max(1), (img.h >> level).max(1));
        }
        let (off, pitch, x0, y0) = if level == 0 { (0, img.w / 4, 0, 0) } else { places[level - 1] };
        let off = if level == 0 { off } else { base + off };
        let blocks = encode(&cur, format, greys);
        let bw = cur.w.div_ceil(4);
        for (i, blk) in blocks.chunks(bpb).enumerate() {
            let at = off + tiled(i % bw + x0, i / bw + y0, pitch, bpb) * bpb;
            for (n, pair) in blk.chunks(2).enumerate() {
                out[at + 2 * n] = pair[1];
                out[at + 2 * n + 1] = pair[0];
            }
        }
    }
    (out, base, mips)
}

/// Points a texture's header at new data: its size, format and smaller sizes.
fn describe(d: &mut [u8], r: &Raster, img: &Image<4>, format: u32, base: usize, mips: usize) {
    let f: Vec<u32> = (0..6).map(|i| be(d, r.fetch + 4 * i).unwrap()).collect();
    put(d, r.fetch, (f[0] & !(0x1ff << 22)) | ((img.w / 32) as u32) << 22);
    put(d, r.fetch + 4, (f[1] & !0x3f) | format);
    put(d, r.fetch + 8, ((img.h - 1) << 13 | (img.w - 1)) as u32);
    put(d, r.fetch + 16, (f[4] & !(15 << 6)) | ((mips - 1) as u32) << 6);
    put(d, r.fetch + 20, (f[5] & 0xfff) | 0x800 | base as u32);
}

/// DXT3 is written as DXT5, the same size.
fn written_as(format: u32) -> u32 {
    if format == DXT3 { DXT5 } else { format }
}

/// The one-texture file `b` with `img` in it, at `img`'s own size.
pub fn write_one(b: &[u8], img: &Image<4>, greys: bool) -> Option<Vec<u8>> {
    let all = rasters(b)?;
    let [r] = all.as_slice() else { return None };
    if be(b, 0x54)? as usize != r.size {
        return None;
    }
    let format = written_as(r.format);
    let (new, base, mips) = data(img, format, greys);
    let mut d = b[..header_len(b)?].to_vec();
    describe(&mut d, r, img, format, base, mips);
    put(&mut d, 0x54, new.len() as u32);
    put(&mut d, r.record + 8, new.len() as u32);
    d.extend(new);
    Some(d)
}
