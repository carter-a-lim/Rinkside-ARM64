//! A player away from the controller in an online match: their own game counts the idle time
//! (online/client/match/afk_kick.cpp) and says so over chat (MessagingComponent), type 'afkk', the line in
//! attribute 0xFF02:
//!   game -> server: "afk"
//!   server -> game: "out" to the player, "gone\t<name>" to the others
//! They lose, then the relay drops them as a vote kick does, and the others' game goes on as after any player leaving:
//! - HUT (OSDK_gameMode 6): the loss is recorded as if their game had ended it (club record, season or tournament, no
//!   coins). That takes the game's start, so whatever their game sends afterwards counts for nothing.
//! - Team Play and EASHL (3, 5): a loss at their position (`afk_losses`, which eashl_stats.rs adds up), nothing else
//!   of the match counts for them. Their team plays on.
//! - Versus in all its forms: their leaving is a forfeit (state/forfeit.rs), which no report can undo
//!   (state/results.rs `away`): with the link cut, their own game would say that the opponent dropped.
//! Not a GM Connected league's game or a club practice.

use std::sync::Arc;
use std::time::Duration;

use blaze_proto::types::*;

use crate::components::{card_house, forfeit_vote};
use crate::links::gameserver;
use crate::log::{log_info, log_warn};
use crate::state::games::{self, Game};
use crate::state::{club_games, observers, results, Player, Server};

pub const AFK_TYPE: u32 = 0x6166_6B6B; // 'afkk'
/// The relay drops the player at once; this is how long Blaze waits for its PlayerLeaving.
const RELAY_GRACE: Duration = Duration::from_secs(3);
const LOGGER: &str = "AfkKick";

enum Kind {
    Hut,
    /// The report's `post` of the position they played (None: no lineup named them), and an EASHL game.
    Team(Option<i32>, bool),
    Versus,
}

fn kind(g: &Game, player: i64) -> Option<Kind> {
    if observers::league(g) || !matches!(g.attr("ClubIDPractice"), None | Some("" | "0")) {
        return None;
    }
    Some(match g.attr("OSDK_gameMode") {
        Some("6") => Kind::Hut,
        Some("3" | "5") => Kind::Team(g.mid.seat_of(player).map(|s| s.post()), g.is_eashl()),
        _ => Kind::Versus,
    })
}

/// An 'afkk' line from a player (never one who only watches: MessagingComponent stops those).
pub fn received(srv: &Arc<Server>, sender: &Arc<Player>, text: Option<&str>) {
    if text.map(str::trim) != Some("afk") {
        return;
    }
    // Only while the match is in play with somebody else in it: once the opponent left, it is not theirs to lose.
    let found = {
        let gm = srv.gm.lock().unwrap();
        gm.playing_in(sender).and_then(|id| {
            let g = &gm.games[&id];
            if g.in_game_since.is_none() || g.humans().count() < 2 {
                return None;
            }
            Some((id, kind(g, sender.id())?))
        })
    };
    let Some((game, kind)) = found else { return };
    let (srv, sender) = (srv.clone(), sender.clone());
    tokio::spawn(async move {
        let name = &sender.name;
        let what = match kind {
            Kind::Hut => match card_house::afk_loss(&srv, &sender).await {
                Ok(true) => "a loss, no coins",
                // Its start was not seen, or it already ended: nothing to lose.
                Ok(false) => return log_info!(LOGGER, "game {game}: {name} is away, but their match is not being played"),
                // They are out all the same: the opponent should not play on against nobody.
                Err(why) => {
                    log_warn!(LOGGER, "game {game}: loss of {name} not recorded: {why}");
                    "no loss recorded"
                }
            },
            Kind::Team(Some(post), eashl) => {
                team_loss(&srv, game, sender.id(), post, eashl).await;
                "a loss"
            }
            Kind::Team(None, _) => "no loss, no lineup named them",
            Kind::Versus => {
                results::away(game, name);
                "a forfeit"
            }
        };
        log_warn!(LOGGER, "game {game}: {name} was away from the controller: {what}, out of the match");
        let relay = {
            let gm = srv.gm.lock().unwrap();
            let Some(g) = gm.games.get(&game) else { return };
            for p in g.humans() {
                let line = if p.id() == sender.id() { "out".to_string() } else { format!("gone\t{name}") };
                forfeit_vote::send_line(p, AFK_TYPE, &line);
            }
            g.relay_slot(sender.id()).is_some_and(|s| gameserver::kick(&srv, g.uuid(), s))
        };
        // The relay's PlayerLeaving removes them; if it doesn't (peer hosted, or gone), here.
        if relay {
            tokio::time::sleep(RELAY_GRACE).await;
        }
        let mut gm = srv.gm.lock().unwrap();
        if gm.games.get(&game).is_some_and(|g| g.has(&sender)) {
            log_info!(LOGGER, "game {game}: removing {name} from the Blaze game");
            games::remove(&srv, &mut gm, game, &sender, PlayerRemovedReason::PLAYER_KICKED, false);
        }
    });
}

async fn team_loss(srv: &Server, game: u64, player: i64, post: i32, eashl: bool) {
    let Some(db) = &srv.db else { return };
    // The EASHL stats count only the games noted here, which else happens with a report.
    if eashl {
        club_games::note_eashl(db, game).await;
    }
    if let Err(e) = db.exec("INSERT INTO afk_losses (game_id, user_id, post) VALUES ($1::numeric, $2::numeric, $3::smallint) ON CONFLICT DO NOTHING",
        &[&game.to_string(), &player.to_string(), &post.to_string()]).await {
        log_warn!(LOGGER, "game {game}: loss of {player} not stored: {}", crate::db::describe(&e));
    }
}
