//! A Team Play match that ends because one team has nobody left in it (every copy ends it then). The games send no
//! result for it, so no report counts it; the players still there get a win, and level XP for the part they played
//! (eashl_stats.rs adds both up). Their stats, and the leavers' record, stay as they are. A practice gives nothing.

use std::sync::Arc;

use super::games::Game;
use super::Server;
use crate::log::{log_info, log_warn};

/// What a whole match gives (eashl_stats.rs): for playing it, for the win.
const GAME_XP: f64 = 100.0;
const WIN_XP: f64 = 50.0;
/// A match of three periods takes about half as long again as its clock.
const REAL_TIME: f64 = 1.5;
/// Never as much as a match played to its end.
const MOST: f64 = 0.9;

/// (played, win) after `played` seconds of a match with periods of `minutes`.
fn xp(played: f64, minutes: f64) -> (i64, i64) {
    let part = (played / (3.0 * minutes * 60.0 * REAL_TIME)).clamp(0.0, MOST);
    ((GAME_XP * part).round() as i64, (WIN_XP * part).round() as i64)
}

/// After a player left: the winners' XP, if it was the last one of their opponents.
pub fn settle(srv: &Arc<Server>, g: &mut Game, played: Option<f64>, forfeited: bool) {
    let Some(winners) = g.mid.take_walkover() else { return };
    let id = g.id();
    if forfeited || g.is_practice() || srv.link.failed(g.uuid()) {
        return;
    }
    let minutes = g.attr("PeriodLength").and_then(|m| m.parse::<f64>().ok()).filter(|m| *m > 0.0).unwrap_or(5.0);
    let (game_xp, win_xp) = xp(played.unwrap_or(0.0), minutes);
    log_info!("Walkover", "game {id}: all opponents left after {:.0} s of play: +{} XP for {} players", played.unwrap_or(0.0), game_xp + win_xp, winners.len());
    let Some(db) = srv.db.clone().filter(|_| game_xp > 0) else { return };
    let eashl = g.is_eashl();
    srv.link.spawn(async move {
        // The EASHL stats count only the games noted here, which else happens with a report (club_games.rs).
        if eashl {
            super::club_games::note_eashl(&db, id).await;
        }
        for (player, seat) in winners {
            let r = db.exec("INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, post) VALUES ($1::numeric, $2::numeric, $3::integer, $4::integer, $5::smallint) ON CONFLICT DO NOTHING",
                &[&id.to_string(), &player.to_string(), &game_xp.to_string(), &win_xp.to_string(), &seat.post().to_string()]).await;
            if let Err(e) = r {
                log_warn!("Walkover", "game {id}: win of {player} not stored: {}", crate::db::describe(&e));
            }
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn xp_follows_the_time_played_and_stays_below_a_whole_match() {
        assert_eq!(xp(0.0, 5.0), (0, 0));
        assert_eq!(xp(675.0, 5.0), (50, 25));
        assert_eq!(xp(9000.0, 5.0), (90, 45));
    }
}
