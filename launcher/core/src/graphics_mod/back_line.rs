//! The dark line painted down the middle of the jerseys' backs, from the name to the hem: a good
//! part of it taken away. It is in the shading pictures all current jerseys share.

use super::image::{Edge, Image};
use super::rx2;

/// How much of the line goes.
const AWAY: f64 = 0.6;
const SIZE: usize = 256;
/// The line in the pictures: row, left and right edge (clean cloth on both sides). The hem is
/// at the top, the name at row 96.
const ROWS: [[f64; 3]; 9] = [
    [0.0, 117.0, 128.0],
    [12.0, 117.0, 128.0],
    [24.0, 118.0, 128.0],
    [34.0, 119.0, 129.0],
    [44.0, 124.0, 135.0],
    [60.0, 125.0, 135.0],
    [72.0, 124.0, 134.0],
    [84.0, 122.0, 132.0],
    [96.0, 119.0, 129.0],
];
/// A block changed less than this stays as it is.
const SEEN: f32 = 0.004;

pub fn soften(b: &[u8]) -> Option<Vec<u8>> {
    let all = rx2::rasters(b)?;
    if all.is_empty() || !all.iter().all(|r| (r.w, r.h, r.format) == (SIZE, SIZE, rx2::DXT1)) {
        return None;
    }
    // Worked out on the first, which has no tucked-in hem.
    let lighter = lighter(&all[0].colours(b, 0)?);
    let mut d = b.to_vec();
    for r in &all {
        // Down to 4 pixels: the line is long gone in the last two.
        for level in 0..r.mips.min(7) {
            let by = lighter.shrink(SIZE >> level, SIZE >> level);
            let img = r.colours(b, level)?.map(|p, i| p.map(|v| (v as f64 * by.px[i][0] as f64).clamp(0.0, 255.0) as f32));
            r.put_blocks(&mut d, level, &img, |bx, y| {
                (0..16).any(|t| (by.get(bx * 4 + t % 4, y * 4 + t / 4)[0] - 1.0).abs() > SEEN)
            })?;
        }
    }
    Some(d)
}

/// What to multiply each point by.
fn lighter(shading: &Image<3>) -> Image<1> {
    let mut by = Image::make(SIZE, SIZE, |_, _| [1.0]);
    let green = |x: usize, y: usize| shading.get(x, y)[1] as f64;
    for y in 0..=96 {
        let next = ROWS.iter().position(|r| r[0] >= y as f64).unwrap_or(0).max(1);
        let (up, down) = (ROWS[next - 1], ROWS[next]);
        let part = (y as f64 - up[0]) / (down[0] - up[0]);
        let edge = |i: usize| (up[i] + (down[i] - up[i]) * part).round_ties_even() as usize;
        let (left, right) = (edge(1), edge(2));
        let cloth = |x: usize| (green(x - 1, y) + green(x, y) + green(x + 1, y)) / 3.0;
        let (a, z) = (cloth(left), cloth(right));
        for x in left..=right {
            let clean = a + (z - a) * (x - left) as f64 / (right - left) as f64;
            by.px[y * SIZE + x][0] = (1.0 + AWAY * (clean / green(x, y).max(1.0) - 1.0).max(0.0)) as f32;
        }
    }
    let soft = by.blur(0.6, Edge::Mirror);
    by.map(|p, i| [if p[0] > 1.0 { p[0].max(soft.px[i][0]) } else { soft.px[i][0] }])
}
