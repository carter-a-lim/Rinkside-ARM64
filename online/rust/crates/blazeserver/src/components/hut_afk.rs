//! A player away from the controller in an online HUT game (OSDK_gameMode 6): their own game counts the
//! idle time (online/client/hut/hut_afk.cpp) and says so over chat (MessagingComponent), type 'hafk',
//! the line in attribute 0xFF02:
//!   game -> server: "afk"
//!   server -> game: "out" to the player, "opponent\t<name>" to the other
//! The loss is recorded first, as if their game had ended it (club record, season or tournament, no
//! coins); that takes the game's start, so whatever their game sends afterwards counts for nothing. Then
//! the relay drops them as a vote kick does, and the opponent's game goes on as after any player leaving.

use std::sync::Arc;
use std::time::Duration;

use blaze_proto::types::*;

use crate::components::{card_house, forfeit_vote};
use crate::links::gameserver;
use crate::log::{log_info, log_warn};
use crate::state::games;
use crate::state::{Player, Server};

pub const AFK_TYPE: u32 = 0x6861_666B; // 'hafk'
/// The relay drops the player at once; this is how long Blaze waits for its PlayerLeaving.
const RELAY_GRACE: Duration = Duration::from_secs(3);
const LOGGER: &str = "HutAfk";

/// A 'hafk' line from a player (never one who only watches: MessagingComponent stops those).
pub fn received(srv: &Arc<Server>, sender: &Arc<Player>, text: Option<&str>) {
    if text.map(str::trim) != Some("afk") {
        return;
    }
    // The game they are in, only while it is a HUT game in play with the opponent still there: once
    // the opponent left, the match is not theirs to lose.
    let playing = |srv: &Server| {
        let gm = srv.gm.lock().unwrap();
        gm.playing_in(sender).filter(|id| {
            let g = &gm.games[id];
            g.is_ultimate_team() && g.in_game_since.is_some() && g.humans().count() >= 2
        })
    };
    let Some(game) = playing(srv) else { return };
    let (srv, sender) = (srv.clone(), sender.clone());
    tokio::spawn(async move {
        match card_house::afk_loss(&srv, &sender).await {
            Ok(true) => {}
            // Its start was not seen, or it already ended: nothing to lose.
            Ok(false) => return log_info!(LOGGER, "game {game}: {} is away, but their match is not being played", sender.name),
            // They are out all the same: the opponent should not play on against nobody.
            Err(why) => log_warn!(LOGGER, "game {game}: loss of {} not recorded: {why}", sender.name),
        }
        log_warn!(LOGGER, "game {game}: {} was away from the controller: a loss, no coins, out of the match", sender.name);
        let relay = {
            let gm = srv.gm.lock().unwrap();
            let Some(g) = gm.games.get(&game) else { return };
            for p in g.humans() {
                let line = if p.id() == sender.id() { "out".to_string() } else { format!("opponent\t{}", sender.name) };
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
            log_info!(LOGGER, "game {game}: removing {} from the Blaze game", sender.name);
            games::remove(&srv, &mut gm, game, &sender, PlayerRemovedReason::PLAYER_KICKED, false);
        }
    });
}
