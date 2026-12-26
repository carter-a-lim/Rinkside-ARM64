//! Forfeit votes in team games on a relay: Online Team Play and EASHL lobbies, Drop-In, 3 on 3 and club
//! games (OSDK_gameMode 3 or 5 on a dedicated relay). The game's players talk to it over chat
//! (MessagingComponent): type 'frft', the line in attribute 0xFF02 (online/client/match/forfeit.cpp on the game side).
//!   game -> server: "side\t<0|1>" (its own side, at each match setup),
//!                   "start\t<own score>\t<other side's score>\t<period>", "yes", "no"
//!   server -> game: "vote\t<starter>\t<yes>\t<needed>\t<seconds left>\t<your vote: 0 none, 1 yes, 2 no>"
//!                   "passed\t<losing side>\t<starter>", "failed\t<why>", "refused\t<why>"
//! A team may forfeit from the 2nd period on (the 1st played out) when it trails by 3 or more: the
//! starter's game sends its scoreboard, and every voter sees the same one on their own screen. Every
//! human on the starter's side votes (the starter says yes); one no, a voter leaving the game short
//! of a yes, or 30 s ends it. Only that team sees the vote. When it passes, the forfeit is written to
//! `forfeits` / `forfeit_players` (the EASHL and Team Play stats read them, eashl_stats.rs), every
//! player is told, and the relay drops the losing side's players, then, a few seconds later, every
//! player still in the game, so the match ends on every copy.

use std::collections::{HashMap, HashSet};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

use blaze_proto::tdf::{ObjectId, ObjectType};
use blaze_proto::types::*;

use crate::links::gameserver;
use crate::log::{log_info, log_warn};
use crate::state::games::{self, now_s, Gm, Topology};
use crate::state::{Player, Server, USER_SESSIONS};

pub const FORFEIT_TYPE: u32 = 0x6672_6674; // 'frft'
const TEXT: u32 = 0xFF02;
const VOTE_TIME: Duration = Duration::from_secs(30);
/// After a vote fails, its team waits this long before another.
const TEAM_COOLDOWN: Duration = Duration::from_secs(60);
const MIN_DEFICIT: i32 = 3;
const MIN_PERIOD: i32 = 2;
/// The winners' copies show the result this long before the relay ends the match for them too.
const WINNERS_GRACE: Duration = Duration::from_secs(8);
const LOGGER: &str = "Forfeit";

struct Vote {
    serial: u64,
    side: i32,
    starter_name: String,
    voters: HashSet<i64>,
    ballots: HashMap<i64, bool>,
    ends: Instant,
}

/// Under the games lock (Gm).
#[derive(Default)]
pub struct Forfeits {
    by_game: HashMap<u64, Vote>,
    /// (game, side) -> when that team may start another vote.
    cooldown: HashMap<(u64, i32), Instant>,
    /// Games that already forfeited (no second vote while the relay ends them).
    done: HashSet<u64>,
    /// Each player's side (0 or 1) in the game they reported it in.
    sides: HashMap<i64, (u64, i32)>,
    serial: u64,
}

impl Forfeits {
    /// The game's result is a passed vote's.
    pub fn forfeited(&self, game: u64) -> bool {
        self.done.contains(&game)
    }
}

static NEXT_ID: AtomicU32 = AtomicU32::new(0x5000_0000);

fn send(to: &Player, text: &str) {
    send_line(to, FORFEIT_TYPE, text);
}

/// A text line of this type from the server to one player's game.
pub fn send_line(to: &Player, line_type: u32, text: &str) {
    let message = ChatServerMessage {
        message_id: NEXT_ID.fetch_add(1, Ordering::Relaxed) + 1,
        payload: ChatClientMessage {
            r#type: line_type,
            attr_map: Some(vec![(TEXT, text.to_string())]),
            target_ids: Some(vec![]),
            ..Default::default()
        },
        source: ObjectId { ty: ObjectType { component: USER_SESSIONS, ty: 1 }, id: 0 },
        source_name: Some("RinkSide".into()),
        timestamp: now_s() as u32,
        ..Default::default()
    };
    to.conn.notify(15, 1, &message, false);
}

fn players(gm: &Gm, game: u64) -> Vec<Arc<Player>> {
    gm.games.get(&game).map(|g| g.humans().cloned().collect()).unwrap_or_default()
}

/// -1: unknown (not reported in this game yet: the match has not been set up).
fn side_of(f: &Forfeits, game: u64, account: i64) -> i32 {
    f.sides.get(&account).filter(|(g, _)| *g == game).map_or(-1, |(_, s)| *s)
}

fn team(f: &Forfeits, g: &games::Game, game: u64, side: i32) -> HashSet<i64> {
    g.humans().map(|p| p.id()).filter(|&id| side >= 0 && side_of(f, game, id) == side).collect()
}

/// A team game on a relay: Online Team Play / EASHL lobbies and Drop-In (3) or an EASHL club game (5).
fn team_game(g: &games::Game) -> bool {
    g.topology == Topology::Dedicated && matches!(g.attr("OSDK_gameMode"), Some("3") | Some("5"))
}

/// A 'frft' line from a player (never one who only watches: MessagingComponent stops those).
pub fn received(srv: &Arc<Server>, sender: &Arc<Player>, text: Option<&str>) {
    let Some(text) = text.filter(|t| !t.trim().is_empty()) else { return };
    let mut gm = srv.gm.lock().unwrap();
    let Some(game) = gm.playing_in(sender) else { return };
    let parts: Vec<&str> = text.split('\t').map(str::trim).collect();
    match parts[0] {
        "side" if parts.len() >= 2 => {
            if let Ok(side @ (0 | 1)) = parts[1].parse::<i32>() {
                gm.forfeits.sides.insert(sender.id(), (game, side));
                log_info!(LOGGER, "game {game}: {} is on side {side}", sender.name);
            }
        }
        "start" if parts.len() >= 4 => {
            let n = |i: usize| parts[i].parse::<i32>().unwrap_or(-1);
            start(srv, &mut gm, game, sender, n(1), n(2), n(3));
        }
        "yes" | "no" => ballot(srv, &mut gm, game, sender, parts[0] == "yes"),
        _ => {}
    }
}

fn start(srv: &Arc<Server>, gm: &mut Gm, game: u64, starter: &Arc<Player>, own: i32, other: i32, period: i32) {
    let g = &gm.games[&game];
    let f = &gm.forfeits;
    let side = side_of(f, game, starter.id());
    let now = Instant::now();
    let refusal = if !team_game(g) {
        Some("Forfeit is only in team games (Team Play, EASHL).".to_string())
    } else if g.in_game_since.is_none() || side < 0 {
        Some("Forfeit opens once the match has started.".into())
    } else if f.done.contains(&game) {
        Some("This match is already over.".into())
    } else if f.by_game.contains_key(&game) {
        Some("A forfeit vote is already going on.".into())
    } else if own < 0 || other < 0 || period < MIN_PERIOD {
        Some("You can forfeit from the 2nd period on.".into())
    } else if other - own < MIN_DEFICIT {
        Some(format!("You can forfeit only when your team trails by {MIN_DEFICIT} or more goals."))
    } else {
        f.cooldown.get(&(game, side)).filter(|u| now < **u)
            .map(|u| format!("Your team can start another forfeit vote in {} s.", (*u - now).as_secs_f64().ceil() as u64))
    };
    if let Some(why) = refusal {
        log_info!(LOGGER, "game {game}: forfeit from {} refused ({own}-{other}, period {period}): {why}", starter.name);
        return send(starter, &format!("refused\t{why}"));
    }
    let voters = team(f, g, game, side);
    let f = &mut gm.forfeits;
    f.serial += 1;
    let serial = f.serial;
    let mut vote = Vote { serial, side, starter_name: starter.name.clone(), voters, ballots: HashMap::new(), ends: now + VOTE_TIME };
    vote.ballots.insert(starter.id(), true);
    log_info!(LOGGER, "game {game}: {} started a forfeit vote for side {side} ({own}-{other}, period {period}, {} voters)",
              starter.name, vote.voters.len());
    f.by_game.insert(game, vote);
    let srv2 = srv.clone();
    srv.link.spawn(async move {
        tokio::time::sleep(VOTE_TIME).await;
        let mut gm = srv2.gm.lock().unwrap();
        if gm.forfeits.by_game.get(&game).is_some_and(|v| v.serial == serial) {
            end(&mut gm, game, "time ran out");
        }
    });
    decide(srv, gm, game);
}

fn ballot(srv: &Arc<Server>, gm: &mut Gm, game: u64, voter: &Player, yes: bool) {
    let Some(v) = gm.forfeits.by_game.get_mut(&game) else { return };
    let id = voter.id();
    if !v.voters.contains(&id) || v.ballots.contains_key(&id) {
        return;
    }
    v.ballots.insert(id, yes);
    log_info!(LOGGER, "game {game}: {} voted {} on forfeiting", voter.name, if yes { "yes" } else { "no" });
    decide(srv, gm, game);
}

/// A player left the game: a voter who has not said yes ends the vote (their team can't all agree).
pub fn left(srv: &Arc<Server>, gm: &mut Gm, game: u64, account: i64) {
    let Some(v) = gm.forfeits.by_game.get_mut(&game) else { return };
    if v.voters.remove(&account) {
        decide(srv, gm, game);
    }
}

fn audience(gm: &Gm, game: u64, side: i32) -> Vec<Arc<Player>> {
    players(gm, game).into_iter().filter(|p| side_of(&gm.forfeits, game, p.id()) == side).collect()
}

fn end(gm: &mut Gm, game: u64, why: &str) {
    let Some(v) = gm.forfeits.by_game.remove(&game) else { return };
    log_info!(LOGGER, "game {game}: forfeit vote failed: {why}");
    gm.forfeits.cooldown.insert((game, v.side), Instant::now() + TEAM_COOLDOWN);
    for p in audience(gm, game, v.side) {
        send(&p, &format!("failed\t{why}"));
    }
}

fn decide(srv: &Arc<Server>, gm: &mut Gm, game: u64) {
    let Some(g) = gm.games.get(&game) else { return };
    let members: HashSet<i64> = g.humans().map(|p| p.id()).collect();
    let Some(v) = gm.forfeits.by_game.get_mut(&game) else { return };
    v.voters.retain(|id| members.contains(id));
    let yes = v.ballots.iter().filter(|(id, b)| **b && v.voters.contains(id)).count();
    let any_no = v.ballots.iter().any(|(id, b)| !*b && v.voters.contains(id));
    let needed = v.voters.len();
    if any_no {
        return end(gm, game, "someone voted no");
    }
    if needed == 0 {
        return end(gm, game, "nobody is left to vote");
    }
    if yes >= needed {
        let v = gm.forfeits.by_game.remove(&game).unwrap();
        return pass(srv, gm, game, v);
    }
    let seconds = v.ends.saturating_duration_since(Instant::now()).as_secs_f64().ceil() as u64;
    let (side, starter) = (v.side, v.starter_name.clone());
    let ballots = v.ballots.clone();
    for p in audience(gm, game, side) {
        let mine = ballots.get(&p.id()).map_or(0, |b| if *b { 1 } else { 2 });
        send(&p, &format!("vote\t{starter}\t{yes}\t{needed}\t{seconds}\t{mine}"));
    }
}

fn pass(srv: &Arc<Server>, gm: &mut Gm, game: u64, v: Vote) {
    gm.forfeits.done.insert(game);
    let g = &gm.games[&game];
    let losers = team(&gm.forfeits, g, game, v.side);
    let winners = team(&gm.forfeits, g, game, 1 - v.side);
    log_warn!(LOGGER, "game {game}: side {} forfeited ({} losers, {} winners)", v.side, losers.len(), winners.len());
    for p in players(gm, game) {
        send(&p, &format!("passed\t{}\t{}", v.side, v.starter_name));
    }
    record(srv, game, &losers, &winners);
    // The losing side leaves now; the winners after they have seen the result.
    let uuid = g.uuid().to_string();
    for slot in losers.iter().filter_map(|&p| g.relay_slot(p)) {
        gameserver::kick(srv, &uuid, slot);
    }
    let srv2 = srv.clone();
    srv.link.spawn(async move {
        tokio::time::sleep(WINNERS_GRACE).await;
        let slots: Vec<u8> = {
            let gm = srv2.gm.lock().unwrap();
            gm.games.get(&game).map(|g| g.humans().filter_map(|p| g.relay_slot(p.id())).collect()).unwrap_or_default()
        };
        if !slots.is_empty() {
            log_info!(LOGGER, "game {game}: ending the match for the {} players still in it", slots.len());
        }
        for slot in slots {
            gameserver::kick(&srv2, &uuid, slot);
        }
    });
}

/// forfeits: one row a game; forfeit_players: each human's result. Made here, not in db::SCHEMA, so
/// an empty database gets the same schema from this server and the C# one (blaze-harness dbcompat).
fn record(srv: &Arc<Server>, game: u64, losers: &HashSet<i64>, winners: &HashSet<i64>) {
    let Some(db) = srv.db.clone() else { return };
    let rows: Vec<(i64, bool)> = losers.iter().map(|&p| (p, false)).chain(winners.iter().map(|&p| (p, true))).collect();
    srv.link.spawn(async move {
        let game_s = game.to_string();
        let result = async {
            db.batch("CREATE TABLE IF NOT EXISTS forfeits (game_id NUMERIC(20,0) PRIMARY KEY, created BIGINT NOT NULL); \
                      CREATE TABLE IF NOT EXISTS forfeit_players (game_id NUMERIC(20,0) NOT NULL, user_id NUMERIC(20,0) NOT NULL, \
                      won BOOLEAN NOT NULL, PRIMARY KEY (game_id, user_id))").await?;
            db.exec("INSERT INTO forfeits (game_id, created) VALUES ($1::numeric, $2::bigint) ON CONFLICT DO NOTHING",
                    &[&game_s, &crate::db::now().to_string()]).await?;
            for (player, won) in &rows {
                db.exec("INSERT INTO forfeit_players (game_id, user_id, won) VALUES ($1::numeric, $2::numeric, $3::boolean) \
                         ON CONFLICT (game_id, user_id) DO UPDATE SET won = EXCLUDED.won",
                        &[&game_s, &player.to_string(), if *won { "true" } else { "false" }]).await?;
            }
            Ok::<(), crate::db::Error>(())
        }.await;
        match result {
            Ok(()) => log_info!(LOGGER, "game {game}: forfeit recorded ({} players)", rows.len()),
            Err(e) => log_warn!(LOGGER, "game {game}: forfeit not recorded: {}", crate::db::describe(&e)),
        }
    });
}
