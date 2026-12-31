//! `GET /api/results`: the newest finished games of every online mode, for the website: Ranked and Versus (`matches`), EASHL
//! club games (`eashl_games`), HUT (Blaze's reports, hut_site.rs) and GM Connected (gmconnected/results.rs). PER_MODE of
//! each, so that a quiet mode is not pushed out by a busy one; newest first. A mode whose source fails is left out.

use crate::error::Result;
use crate::handler::App;
use serde_json::{json, Value};

const PER_MODE: i64 = 25;

fn played(mode: &str, home: Value, away: Value, score: (&Value, &Value), overtime: bool, created: &Value) -> Value {
    json!({"mode": mode, "home": home, "away": away, "home_score": score.0, "away_score": score.1, "overtime": overtime, "created": created})
}

/// Blocking.
pub fn recent(app: &App) -> Result<Value> {
    let mut out = Vec::new();
    for mode in crate::records::MODES {
        for m in app.records.newest(mode, PER_MODE)? {
            out.push(played(mode, json!({"player": m["host"]}), json!({"player": m["guest"]}), (&m["host_score"], &m["guest_score"]), false, &m["created"]));
        }
    }
    for g in app.records.newest_club_games(PER_MODE)? {
        out.push(played("eashl", json!({"team": g["home"]}), json!({"team": g["away"]}), (&g["home_score"], &g["away_score"]),
            g["overtime"].as_i64() == Some(1), &g["created"]));
    }
    for g in app.hut_site.games() {
        out.push(played("hut", g["home"].clone(), g["away"].clone(), (&g["home_score"], &g["away_score"]), g["overtime"] == true, &g["created"]));
    }
    match app.gmc.as_ref().map(|g| g.results(PER_MODE)) {
        Some(Ok(games)) => {
            let side = |(team, gm): &(String, Option<i64>)| -> Result<Value> {
                let player = match gm {
                    Some(x) => app.friends.user_for_xuid(*x as u64)?.map(|u| u.1),
                    None => None,
                };
                Ok(json!({"team": team, "player": player, "cpu": gm.is_none()}))
            };
            for g in &games {
                out.push(played("gmc", side(&g.home)?, side(&g.away)?, (&json!(g.score.0), &json!(g.score.1)), g.overtime, &json!(g.created)));
            }
        }
        Some(Err(e)) => crate::error!("results: GM Connected: {}", e.0),
        None => {}
    }
    let at = |g: &Value| g["created"].as_f64().unwrap_or(0.0);
    out.sort_by(|a, b| at(b).total_cmp(&at(a)));
    Ok(json!({"results": out}))
}
