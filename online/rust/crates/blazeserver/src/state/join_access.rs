//! Who may take a position in a match in progress (documentation/online/mid-match-join.md, "Who may
//! join"):
//! - a public game (open to browsing or matchmaking, not made in a locked room): anyone;
//! - a game made in a room with a password: the room's members (they gave it to get in), or
//!   whoever gives the password (the launcher's and the in-game list's Join, `grant`);
//! - any other game (friends or invite only): friends of a player in it (the match server knows
//!   friends and grants them), and players who reached it from a friend's invite or session.
//! - a GM Connected league's: anyone, to watch. The game always makes it invite only, and only the league's members
//!   can play in it (observers::takes_players).
//! A grant is for one game and lasts GRANT_TTL.

use std::collections::HashMap;
use std::sync::Arc;
use std::time::{Duration, Instant};

use blaze_proto::types::*;

use super::games::Game;
use super::{Player, Server};
use crate::components::rooms;

const GRANT_TTL: Duration = Duration::from_secs(15 * 60);

/// (gamertag lowercased, game) -> when granted. By name, not persona: the launcher's Join asks for
/// the grant before it starts the game, so the player may not be signed in yet.
#[derive(Default)]
pub struct Grants(std::sync::Mutex<HashMap<(String, u64), Instant>>);

impl Grants {
    pub fn add(&self, player: &str, game: u64) {
        let mut g = self.0.lock().unwrap();
        g.retain(|_, at| at.elapsed() < GRANT_TTL);
        g.insert((player.to_lowercase(), game), Instant::now());
    }
    fn has(&self, player: &str, game: u64) -> bool {
        self.0.lock().unwrap().get(&(player.to_lowercase(), game)).is_some_and(|at| at.elapsed() < GRANT_TTL)
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Access { Public, Password, Friends }

impl Access {
    pub fn name(self) -> &'static str {
        match self { Access::Public => "public", Access::Password => "password", Access::Friends => "friends" }
    }
}

fn room_of(g: &Game) -> Option<u64> {
    g.attr("OSDK_roomId").and_then(|r| r.parse::<u64>().ok()).filter(|r| *r != 0)
}

/// The game's room's password. Rigs only: RINKSIDE_TEST_PASSWORD gives every game that one, as
/// a room made with a password would (the rig cannot type into a second copy's prompt).
fn password(g: &Game) -> Option<String> {
    if let Some(pw) = std::env::var("RINKSIDE_TEST_PASSWORD").ok().filter(|p| !p.is_empty()) {
        return Some(pw);
    }
    room_of(g).and_then(rooms::password_of)
}

/// The kind of game it is, for joining.
pub fn access(g: &Game) -> Access {
    if password(g).is_some_and(|p| !p.is_empty()) {
        return Access::Password;
    }
    let open = GameSettings::OpenToBrowsing.0 | GameSettings::OpenToMatchmaking.0;
    if g.matchmade || super::observers::league(g) || g.lobby_settings.0 & open != 0 { Access::Public } else { Access::Friends }
}

pub fn may_join(srv: &Server, g: &Game, p: &Player) -> bool {
    match access(g) {
        Access::Public => true,
        _ if srv.join_grants.has(&p.name, g.id()) => true,
        Access::Password => room_of(g).is_some_and(|r| rooms::players_of(r).iter().any(|m| m.id() == p.id())),
        Access::Friends => false,
    }
}

/// Why a grant is refused (the API's status and message).
pub fn grant(srv: &Arc<Server>, player: &str, game: u64, password: &str, friend: bool) -> Result<Access, (u16, &'static str)> {
    if player.is_empty() || player.len() > 40 {
        return Err((400, "no player"));
    }
    let gm = srv.gm.lock().unwrap();
    let g = gm.games.get(&game).ok_or((404, "no such game"))?;
    let a = access(g);
    let ok = match a {
        Access::Public => true,
        Access::Password => self::password(g).is_some_and(|pw| pw == password),
        Access::Friends => friend,
    };
    if !ok {
        return Err(match a {
            Access::Password => (403, "wrong password"),
            _ => (403, "only friends of its players can join this game"),
        });
    }
    srv.join_grants.add(player, game);
    Ok(a)
}
