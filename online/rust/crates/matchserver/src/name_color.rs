//! The colour a player picked for their name (users.name_color), of the ones they unlocked: their
//! current rank's ("rank", which follows it), a leaderboard place's while they hold it, their role's. "auto" is the
//! colour nobody picked: the leaderboard place's, else the role's, else the rank's. A pick that is
//! locked now (a place lost, a role taken) shows as "auto" and comes back when it's unlocked again.

use crate::leaders::{Place, COLORS};
use crate::records::{name_tag, RANK_THRESHOLDS, UNRANKED};
use serde_json::{json, Value};

pub const AUTO: &str = "auto";
pub const ROLE: &str = "role";
pub const RANK: &str = "rank";
/// By place, first to third (leaders::COLORS).
const PLACES: [(&str, &str, &str); 3] = [("gold", "Gold", "1st"), ("silver", "Silver", "2nd"), ("bronze", "Bronze", "3rd")];
/// The ranks a player isn't are listed under these ids, always locked.
const RANKS: [(&str, &str); 5] = [
    ("rookie", "Rookie"), ("prospect", "Prospect"), ("starter", "Starter"), ("all_star", "All-Star"), ("hall_of_fame", "Hall of Fame"),
];

/// A role's colour and glow.
pub type Style = (i64, Option<i64>);

/// What decides an account's colours, but for the leaderboards.
pub struct Standing {
    pub picked: String,
    /// The rank now (UNRANKED before the placement games are done).
    pub rank: &'static str,
    pub role: String,
    pub role_style: Option<Style>,
}

/// The place (1 to 3) a leaderboard colour is for.
pub fn place_of(id: &str) -> Option<usize> {
    PLACES.iter().position(|p| p.0 == id).map(|i| i + 1)
}

/// Whether `id` can be picked now; None: no such colour.
pub fn unlocked(id: &str, st: &Standing, places: &[Place]) -> Option<bool> {
    if id == AUTO || id == RANK {
        return Some(true);
    }
    if id == ROLE {
        return Some(st.role_style.is_some());
    }
    if let Some(n) = place_of(id) {
        return Some(places.iter().any(|p| p.place == n));
    }
    RANKS.iter().any(|r| r.0 == id).then_some(false)
}

/// Every colour with whether it's unlocked and how to unlock it. `auto_tag`: what "auto" is now.
pub fn listing(st: &Standing, places: &[Place], auto_tag: &Value) -> crate::error::Result<Value> {
    let row = |id: &str, name: &str, tag: &Value, how: String| {
        json!({"id": id, "name": name, "color": tag["color"], "glow": tag["glow"], "how": how,
               "unlocked": unlocked(id, st, places) == Some(true)})
    };
    let mut out = vec![row(AUTO, "Automatic", auto_tag, "Your best: leaderboard place, role, then rank".into())];
    if let Some(style) = st.role_style {
        let mut name = st.role.clone();
        if let Some(first) = name.get_mut(..1) {
            first.make_ascii_uppercase();
        }
        out.push(row(ROLE, &name, &name_tag(UNRANKED, Some(style))?, "Your role".into()));
    }
    for ((id, name, nth), (color, glow)) in PLACES.iter().zip(COLORS) {
        out.push(row(id, name, &json!({"color": color, "glow": glow}), format!("While you're {nth} on a leaderboard")));
    }
    let mine = if st.rank == UNRANKED { "Rookie" } else { st.rank }; // unranked: Rookie's, as name_tag has it
    for (id, name) in RANKS.iter().rev() {
        let (id, how) = match RANK_THRESHOLDS.iter().find(|(_, r)| r == name) {
            _ if *name == mine => (RANK, "Your rank's, and changes with it".to_string()),
            Some((need, _)) => (*id, format!("While you're {name} in ranked (from {need:.0} rating)")),
            None => (*id, format!("While you're {name} in ranked")),
        };
        out.push(row(id, name, &name_tag(name, None)?, how));
    }
    let picked = if unlocked(&st.picked, st, places) == Some(true) { st.picked.as_str() } else { AUTO };
    Ok(json!({"equipped": picked, "colors": out}))
}
