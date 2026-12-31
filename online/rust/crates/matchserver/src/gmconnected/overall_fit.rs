//! Exact skater overalls for league records. Only goalies use the official template fit.
use rinkside_datatools::gmc_template::{skater_overall, SKATER_RATINGS};
use super::json::J;
use super::rules::bio;
use std::collections::HashMap;

/// Use the first set from served_player, or the base set when the deltas are empty.
/// Missing or invalid data leaves the saved fallback alone.
pub fn refresh_skater(p: &mut J) {
    let J::Int(pos) = *p.g("bio").g("position") else { return };
    let Some(a @ J::Obj(_)) = p.get_mut("attributesSkater") else { return };
    let delta = a.as_obj().unwrap().iter().any(|(k, v)| k.starts_with("delta_p_") && v.truthy());
    let prefix = if delta { "delta_p_" } else { "p_" };
    let mut ratings = [0; 25];
    for (slot, name) in ratings.iter_mut().zip(SKATER_RATINGS.split(' ')) {
        let J::Int(v) = *a.g(&format!("{prefix}{name}")) else { return };
        *slot = v;
    }
    if let Some(value) = skater_overall(pos, &ratings) {
        a.set("p_overall", J::Int(value));
    }
}

const GOALIE: [&str; 19] = ["aggression", "agility", "positioning", "breakaway", "durability", "endurance", "5hole", "gsh", "gsl",
    "passing", "poise", "pokecheck", "puckplayfrequency", "reboundcontrol", "shotrecover", "speed", "ssh", "ssl", "vision"];
/// A stored overall this far from the fit is stale: the fit is off by about 1 on the official template, and
/// the official players' own overalls stay as they are.
pub const STALE_BY: i64 = 5;
/// stored 0-63 (shown + 36)
const MAX_OVERALL: i64 = 63;

/// (position, player style); None style: the position's fit, None position: everyone's
type Group = (Option<i64>, Option<i64>);

struct Rated {
    pos: i64,
    style: i64,
    x: Vec<f64>,
    overall: i64,
}

fn rated(p: &J) -> Option<Rated> {
    let a = p.get("attributesGoalie")?;
    let mut x = Vec::with_capacity(GOALIE.len() + 1);
    for name in GOALIE {
        x.push(a.g(&format!("g_{name}")).as_id()? as f64);
    }
    x.push(1.0);
    Some(Rated { pos: bio(p).ok()?.g("position").as_id()?, style: a.g("g_style").as_id().unwrap_or(-1), x,
        overall: a.g("g_overall").as_id()? })
}

/// A little ridge on the ratings' weights: ratings that move together (a rank-deficient group) still fit.
const RIDGE: f64 = 1e-3;

/// Least squares `X w = y` (normal equations with `RIDGE`, Gaussian elimination with partial pivoting).
fn solve(rows: &[(Vec<f64>, f64)]) -> Option<Vec<f64>> {
    let n = rows.first()?.0.len();
    let mut m = vec![vec![0.0; n + 1]; n];
    for (x, y) in rows {
        for i in 0..n {
            for j in 0..n {
                m[i][j] += x[i] * x[j];
            }
            m[i][n] += x[i] * y;
        }
    }
    for (i, row) in m.iter_mut().enumerate().take(n - 1) {
        row[i] += RIDGE * rows.len() as f64;
    }
    for c in 0..n {
        let p = (c..n).max_by(|a, b| m[*a][c].abs().total_cmp(&m[*b][c].abs()))?;
        if m[p][c].abs() < 1e-9 {
            return None;
        }
        m.swap(c, p);
        for r in 0..n {
            if r != c {
                let f = m[r][c] / m[c][c];
                for k in c..=n {
                    m[r][k] -= f * m[c][k];
                }
            }
        }
    }
    Some((0..n).map(|i| m[i][n] / m[i][i]).collect())
}

pub struct Fits(HashMap<Group, Vec<f64>>);

impl Fits {
    /// The fits of `players`' overalls (those above 0) on their ratings; a group needs 3 players a rating.
    pub fn from_players(players: &[J]) -> Fits {
        let mut groups: HashMap<Group, Vec<(Vec<f64>, f64)>> = HashMap::new();
        for r in players.iter().filter_map(rated).filter(|r| r.overall > 0) {
            for g in [(Some(r.pos), Some(r.style)), (Some(r.pos), None), (None, None)] {
                groups.entry(g).or_default().push((r.x.clone(), r.overall as f64));
            }
        }
        Fits(groups.into_iter().filter(|(_, rows)| rows.len() >= 3 * rows[0].0.len()).filter_map(|(g, rows)| Some((g, solve(&rows)?))).collect())
    }

    /// The overall `p`'s ratings make, None without ratings or a fit.
    pub fn overall(&self, p: &J) -> Option<i64> {
        let r = rated(p)?;
        let w = [(Some(r.pos), Some(r.style)), (Some(r.pos), None), (None, None)]
            .iter().find_map(|g| self.0.get(g))?;
        let v: f64 = w.iter().zip(&r.x).map(|(a, b)| a * b).sum();
        Some(crate::py::round(v).clamp(0, MAX_OVERALL))
    }

    /// Gives `p` the overall his ratings make when his stored one is more than `STALE_BY` away; whether it did.
    /// A player with `official`'s ratings (the league's record of him) keeps the official overall's.
    pub fn fix_stale(&self, p: &mut J, official: Option<&J>) -> bool {
        let (Some(r), Some(v)) = (rated(p), self.overall(p)) else { return false };
        if (v - r.overall).abs() <= STALE_BY || official.and_then(rated).is_some_and(|o| o.x == r.x) {
            return false;
        }
        p.get_mut("attributesGoalie").unwrap().set("g_overall", J::Int(v));
        true
    }
}
