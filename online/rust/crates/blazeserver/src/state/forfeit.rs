//! A Versus player who leaves a match in play, or whom a report names as quitting (C#
//! `ResultForwarder.Forfeit`, `StartForfeit`, `DecideForfeit`): decided after 30 s, then posted to
//! the match server's `/api/server/forfeit` through the result queue (result_queue.rs). What the
//! game's reports said (results.rs) decides whether anybody forfeits: both reports in, the result
//! counts and no forfeit goes out; a report of a finished game or of a link lost for both games
//! posts it as no forfeit.

use std::sync::Arc;
use std::time::Duration;

use serde_json::json;

use crate::log::log_info;
use crate::state::games::Game;
use crate::state::{results, Player, Server};

/// A crash or an outage often takes both games down within a second or two, and a player leaving
/// right after the horn is still followed by the other game's report.
const FORFEIT_WAIT: Duration = Duration::from_secs(30);
const LOGGER: &str = "ResultForwarder";

/// What a forfeit needs of its game, kept after the game is gone.
#[derive(Clone)]
pub struct ForfeitGame {
    pub id: u64,
    pub match_id: String,
    pub ranked: bool,
    /// Hockey Ultimate Team or EASHL: no head-to-head result.
    pub skip: bool,
}

impl ForfeitGame {
    pub fn of(g: &Game) -> ForfeitGame {
        ForfeitGame { id: g.id(), match_id: g.uuid().to_string(), ranked: g.is_ranked(), skip: g.is_ultimate_team() || g.is_eashl() }
    }
}

/// A player left (or dropped from) a game in play (ServerGame.RemoveParticipant).
pub fn forfeit(srv: &Arc<Server>, game: &Game, quitter: &str, opponent: Arc<Player>, played: f64) {
    let info = ForfeitGame::of(game);
    // A report already started it.
    if info.skip || !results::forfeit_starts(&info) {
        return;
    }
    start(srv, info, quitter.to_string(), opponent, played);
}

/// StartForfeit: decided after FORFEIT_WAIT.
pub fn start(srv: &Arc<Server>, info: ForfeitGame, quitter: String, opponent: Arc<Player>, played: f64) {
    let cfg = &srv.cfg;
    if info.skip || cfg.match_server_url.is_empty() || cfg.match_server_key.is_empty() || quitter.is_empty() || opponent.name.is_empty() {
        return;
    }
    let elapsed = (played.max(0.0) * 10.0).round() / 10.0;
    let srv = srv.clone();
    tokio::spawn(async move {
        let ForfeitGame { id: game_id, match_id, ranked, .. } = info;
        let opp = opponent.name.clone();
        tokio::time::sleep(FORFEIT_WAIT).await;
        // Its game server failed (ServerFailures): the match is void, no forfeit, no result.
        if srv.link.failed(&match_id) {
            results::void(game_id);
            log_info!(LOGGER, "{quitter} left {opp}'s game {game_id}: no forfeit, the game server failed");
            return;
        }
        // Both reports came in: that result counts.
        let Ok(mut no_forfeit) = results::forfeit_decided(game_id, &quitter) else { return };
        // Both games went down: nobody forfeits, but for a player taken out for being away (the opponent may close the game then).
        let still = srv.player_by_id(opponent.id()).is_some_and(|p| Arc::ptr_eq(&p, &opponent)) && opponent.conn.is_open();
        if no_forfeit.is_none() && !still && !results::was_away(game_id, &quitter) {
            no_forfeit = Some("both players dropped");
        }
        if let Some(why) = no_forfeit {
            log_info!(LOGGER, "{quitter} left {opp}'s game {game_id}: no forfeit, {why}");
        }
        let body = json!({
            "match_id": match_id, "mode": if ranked { "ranked_versus" } else { "versus" },
            "quitter": quitter, "opponent": opp, "elapsed": elapsed, "no_forfeit": no_forfeit.is_some(),
        });
        super::result_queue::post(&srv, "/api/server/forfeit", &match_id, body.to_string()).await;
    });
}
