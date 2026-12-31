//! The games people played in their leagues, for the website's results (results.rs). `gamestats` holds the played games and
//! the ones an advance simulated alike, by an id that starts at 0 again each season: these are noted as they come in.
//! What could go wrong: an advance's simulated game counted, both copies' box scores or an undone advance's repeat counted
//! twice, a game id the next season uses again left out, a league deleted with its games still shown, a GM who shares a team.

use super::json::{eq_s, J, R};
use super::routes;
use super::store::Inner;
use super::GmConnected;
use rusqlite::params;

pub struct Played {
    /// Team name, and the XUID of its GM (none: the CPU's team).
    pub home: (String, Option<i64>),
    pub away: (String, Option<i64>),
    pub score: (i64, i64),
    pub overtime: bool,
    pub created: f64,
}

/// "ANAHEIM DUCKS" and a stray byte, as the game stores it.
fn team_name(team: Option<&J>) -> String {
    let J::Str(raw) = team.map(|t| t.g("fullname")).unwrap_or(&J::Null) else { return String::new() };
    let word = |w: &str| w.chars().enumerate().map(|(i, c)| if i == 0 { c } else { c.to_ascii_lowercase() }).collect::<String>();
    let clean: String = raw.chars().filter(|c| c.is_ascii_alphanumeric() || " .-'".contains(*c)).collect();
    clean.split_whitespace().map(word).collect::<Vec<_>>().join(" ")
}

/// A box score's result, sent by `db.who`'s game.
pub(super) fn note(db: &mut Inner, league: i64, game: &str, result: &J) -> R<()> {
    let (Some(home), Some(away)) = (result.g("scorehome").as_id(), result.g("scoreaway").as_id()) else { return Ok(()) };
    if home == away || super::advance::advancing(db, league)? {
        return Ok(());
    }
    let Some(day) = db.doc_map(league, "schedule")?.get(game).cloned() else { return Ok(()) };
    let (members, who) = (routes::members(db, league)?, db.who);
    let teams = db.doc_map(league, "teams")?;
    let mut sides = Vec::new();
    for side in ["homeTeamId", "awayTeamId"] {
        let Some(team) = day.g(side).as_id() else { return Ok(()) };
        // Of the GMs who share it, the one who sent this.
        let gms: Vec<i64> = members.iter().filter(|m| m.g("teamid").as_id() == Some(team) && !eq_s(m.g("role"), "pending"))
            .filter_map(|m| m.g("personaid").as_id()).collect();
        let gm = gms.iter().find(|g| **g == who).or(gms.first()).copied();
        sides.push((team_name(teams.get(team.to_string().as_str()).map(|t| &**t)), gm));
    }
    let overtime = result.g("otgame").truthy() || result.g("shootout").truthy();
    let now = crate::py::now();
    db.conn.execute("INSERT INTO gmc_results (league, game, home, home_gm, away, away_gm, home_score, away_score, overtime, created)
        SELECT ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10 WHERE NOT EXISTS (SELECT 1 FROM gmc_results WHERE league = ?1 AND game = ?2
            AND home = ?3 AND away = ?5 AND created > ?10 - 86400)",
        params![league, game, sides[0].0, sides[0].1, sides[1].0, sides[1].1, home, away, overtime, now])?;
    Ok(())
}

impl GmConnected {
    /// The newest `n`. Never waits for a league request.
    pub fn results(&self, n: i64) -> R<Vec<Played>> {
        let reader = self.store.reader.lock().unwrap_or_else(|e| e.into_inner());
        let mut st = reader.prepare_cached("SELECT home, home_gm, away, away_gm, home_score, away_score, overtime, created
            FROM gmc_results ORDER BY created DESC LIMIT ?")?;
        let out = st.query_map([n], |r| Ok(Played { home: (r.get(0)?, r.get(1)?), away: (r.get(2)?, r.get(3)?), score: (r.get(4)?, r.get(5)?),
            overtime: r.get(6)?, created: r.get(7)? }))?.collect::<Result<_, _>>()?;
        Ok(out)
    }
}
