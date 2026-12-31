//! Pictures as rows of f32 pixels (0..255), and the few filters Enhanced graphics uses. They
//! work as OpenCV's do on 32-bit pictures: the look was made with those.

/// What lies past a picture's edge.
#[derive(Clone, Copy, PartialEq)]
pub enum Edge {
    /// The edge pixel again.
    Repeat,
    /// Mirrored, without the edge pixel twice.
    Mirror,
    /// The other side (a tile).
    Wrap,
}

fn at(i: isize, n: usize, edge: Edge) -> usize {
    let last = n as isize - 1;
    match edge {
        _ if n == 1 => 0,
        Edge::Repeat => i.clamp(0, last) as usize,
        Edge::Wrap => i.rem_euclid(n as isize) as usize,
        Edge::Mirror => {
            let p = i.rem_euclid(2 * last);
            (if p > last { 2 * last - p } else { p }) as usize
        }
    }
}

#[derive(Clone)]
pub struct Image<const C: usize> {
    pub w: usize,
    pub h: usize,
    pub px: Vec<[f32; C]>,
}

/// Fills `out` (rows of `w`) on every processor.
fn rows<T: Send>(out: &mut [T], w: usize, f: impl Fn(usize, &mut [T]) + Sync) {
    let n = std::thread::available_parallelism().map_or(1, |n| n.get());
    let per = (out.len() / w).div_ceil(n).max(1);
    std::thread::scope(|s| {
        for (part, chunk) in out.chunks_mut(per * w).enumerate() {
            let f = &f;
            s.spawn(move || {
                for (y, row) in chunk.chunks_mut(w).enumerate() {
                    f(part * per + y, row);
                }
            });
        }
    });
}

impl<const C: usize> Image<C> {
    pub fn new(w: usize, h: usize) -> Self {
        Self { w, h, px: vec![[0.0; C]; w * h] }
    }

    /// A picture of the same size, each pixel from (x, y).
    pub fn make(w: usize, h: usize, f: impl Fn(usize, usize) -> [f32; C] + Sync) -> Self {
        let mut out = Self::new(w, h);
        rows(&mut out.px, w, |y, row| row.iter_mut().enumerate().for_each(|(x, p)| *p = f(x, y)));
        out
    }

    pub fn get(&self, x: usize, y: usize) -> &[f32; C] {
        &self.px[y * self.w + x]
    }

    /// Each pixel changed by `f(pixel, index)`.
    pub fn map<const D: usize>(&self, f: impl Fn(&[f32; C], usize) -> [f32; D] + Sync) -> Image<D> {
        Image::make(self.w, self.h, |x, y| f(self.get(x, y), y * self.w + x))
    }

    /// Weighted sums along the rows, then the columns. `taps(i)`: the first source pixel and
    /// the weights for output pixel i.
    fn separable(&self, w: usize, h: usize, edge: Edge, taps: impl Fn(usize) -> (isize, Vec<f32>)) -> Self {
        let tx: Vec<_> = (0..w).map(&taps).collect();
        let ty: Vec<_> = (0..h).map(&taps).collect();
        let across = Image::make(w, self.h, |x, y| {
            let mut p = [0.0; C];
            for (k, wt) in tx[x].1.iter().enumerate() {
                let s = self.get(at(tx[x].0 + k as isize, self.w, edge), y);
                (0..C).for_each(|c| p[c] += s[c] * wt);
            }
            p
        });
        Image::make(w, h, |x, y| {
            let mut p = [0.0; C];
            for (k, wt) in ty[y].1.iter().enumerate() {
                let s = across.get(x, at(ty[y].0 + k as isize, self.h, edge));
                (0..C).for_each(|c| p[c] += s[c] * wt);
            }
            p
        })
    }

    /// `k` times larger, cubic (INTER_CUBIC).
    pub fn enlarge(&self, k: usize, edge: Edge) -> Self {
        self.separable(self.w * k, self.h * k, edge, |i| {
            let s = (i as f32 + 0.5) / k as f32 - 0.5;
            let (first, f) = (s.floor(), s - s.floor());
            const A: f32 = -0.75;
            let w0 = ((A * (f + 1.0) - 5.0 * A) * (f + 1.0) + 8.0 * A) * (f + 1.0) - 4.0 * A;
            let w1 = ((A + 2.0) * f - (A + 3.0)) * f * f + 1.0;
            let w2 = ((A + 2.0) * (1.0 - f) - (A + 3.0)) * (1.0 - f) * (1.0 - f) + 1.0;
            (first as isize - 1, vec![w0, w1, w2, 1.0 - w0 - w1 - w2])
        })
    }

    /// Smaller by whole numbers, each pixel the mean of those it covers (INTER_AREA).
    pub fn shrink(&self, w: usize, h: usize) -> Self {
        let (kx, ky) = (self.w / w, self.h / h);
        let scale = 1.0 / (kx * ky) as f32;
        Image::make(w, h, |x, y| {
            let mut p = [0.0; C];
            for j in 0..ky {
                for i in 0..kx {
                    let s = self.get(x * kx + i, y * ky + j);
                    (0..C).for_each(|c| p[c] += s[c]);
                }
            }
            p.map(|v| v * scale)
        })
    }

    pub fn blur(&self, sigma: f64, edge: Edge) -> Self {
        let size = (sigma * 8.0 + 1.0).round_ties_even() as usize | 1;
        let r = (size / 2) as isize;
        let k: Vec<f64> = (-r..=r).map(|i| (-(i * i) as f64 / (2.0 * sigma * sigma)).exp()).collect();
        let sum: f64 = k.iter().sum();
        let k: Vec<f32> = k.iter().map(|v| (v / sum) as f32).collect();
        self.separable(self.w, self.h, edge, |i| (i as isize - r, k.clone()))
    }

    /// The lowest and the highest of each channel in the square of 2r+1 pixels around each one.
    pub fn range(&self, r: isize) -> (Self, Self) {
        let one = |pick: fn(f32, f32) -> f32| {
            let across = Image::make(self.w, self.h, |x, y| {
                let mut p = *self.get(x, y);
                for i in -r..=r {
                    let s = self.get(at(x as isize + i, self.w, Edge::Repeat), y);
                    (0..C).for_each(|c| p[c] = pick(p[c], s[c]));
                }
                p
            });
            Image::make(self.w, self.h, |x, y| {
                let mut p = *across.get(x, y);
                for i in -r..=r {
                    let s = across.get(x, at(y as isize + i, self.h, Edge::Repeat));
                    (0..C).for_each(|c| p[c] = pick(p[c], s[c]));
                }
                p
            })
        };
        (one(f32::min), one(f32::max))
    }
}
