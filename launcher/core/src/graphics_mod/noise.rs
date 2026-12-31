//! The random numbers behind the ice's grain and skate marks: PCG64 (XSL-RR) with ziggurat
//! normals, the same sequence as numpy's `default_rng`, which the look was made with.

/// The ziggurat's last layer starts here; the area of each layer.
const R: f64 = 3.654_152_885_361_009;
const AREA: f64 = 0.004_928_673_233_974_655;

/// The 256 layers: which draws are inside at once, their width per step, their height.
struct Layers {
    inside: [u64; 256],
    width: [f64; 256],
    height: [f64; 256],
}

fn layers() -> Layers {
    const STEPS: f64 = (1u64 << 52) as f64;
    let curve = |x: f64| (-0.5 * x * x).exp();
    let mut x = [0.0; 256];
    x[255] = R;
    for i in (1..255).rev() {
        x[i] = (-2.0 * (AREA / x[i + 1] + curve(x[i + 1])).ln()).sqrt();
    }
    // The first one holds the tail too.
    let first = AREA / curve(R);
    let inside = |i: usize| match i {
        0 => R / first,
        1 => 0.0,
        _ => x[i - 1] / x[i],
    };
    Layers {
        inside: std::array::from_fn(|i| (inside(i) * STEPS) as u64),
        width: std::array::from_fn(|i| if i == 0 { first } else { x[i] } / STEPS),
        height: std::array::from_fn(|i| if i == 0 { 1.0 } else { curve(x[i]) }),
    }
}

pub struct Pcg64 {
    state: u128,
    inc: u128,
    layers: Layers,
}

impl Pcg64 {
    pub fn new(state: u128, inc: u128) -> Self {
        Self { state, inc, layers: layers() }
    }

    fn next(&mut self) -> u64 {
        self.state = self.state.wrapping_mul(0x2360_ED05_1FC6_5DA4_4385_DF64_9FCC_F645).wrapping_add(self.inc);
        ((self.state >> 64) as u64 ^ self.state as u64).rotate_right((self.state >> 122) as u32)
    }

    fn uniform(&mut self) -> f64 {
        (self.next() >> 11) as f64 / (1u64 << 53) as f64
    }

    pub fn between(&mut self, low: f64, high: f64) -> f64 {
        low + (high - low) * self.uniform()
    }

    pub fn normal(&mut self) -> f64 {
        loop {
            let draw = self.next();
            let layer = (draw & 0xff) as usize;
            let steps = (draw >> 9) & 0x000f_ffff_ffff_ffff;
            let x = steps as f64 * self.layers.width[layer] * if (draw >> 8) & 1 == 1 { -1.0 } else { 1.0 };
            if steps < self.layers.inside[layer] {
                return x;
            }
            if layer == 0 {
                loop {
                    let past = -(-self.uniform()).ln_1p() / R;
                    let y = -(-self.uniform()).ln_1p();
                    if y + y > past * past {
                        return if (steps >> 8) & 1 == 1 { -(R + past) } else { R + past };
                    }
                }
            }
            let height = &self.layers.height;
            let (top, bottom) = (height[layer - 1], height[layer]);
            if (top - bottom) * self.uniform() + bottom < (-0.5 * x * x).exp() {
                return x;
            }
        }
    }
}
