//! Who played a game (C# `ReportTrust` rosters) and a Versus game's result from its reports (C#
//! `ResultForwarder.Add`, `Grace`, `ReportLines`): each player's line counts from their own report
//! (Log and Enforce); the result goes out once both players' own lines are in, as
//! `/api/server/results` through the result queue. When only one own report came, the 30 s grace
//! decides: the result from the opponent's copy, or the forfeit of a player that report named as
//! quitting who has left. A report naming a quitter (their own line, or any line with Off) leaves
//! the result to the forfeit and starts it; a forfeit (forfeit.rs) reads what the reports said.

use std::collections::{HashMap, HashSet};
use std::sync::{Arc, Mutex, OnceLock};
use std::time::{Duration, Instant};

use blaze_proto::{Struct, Value};
use serde_json::{json, Value as Json};

use crate::log::log_info;
use crate::state::forfeit::{self, ForfeitGame};
use crate::state::games::state_name;
use crate::state::{Player, Server};

const KEEP: Duration = Duration::from_secs(3600);
const LOGGER: &str = "ResultForwarder";
/// How long a result waits for the other player's own report (a player who closed the game or
/// quit never sends it).
const REPORT_GRACE: Duration = Duration::from_secs(30);
/// An hour of REPORT_GRACE while the match goes on: longer than any match.
const MAX_GRACE_WAITS: usize = 120;

fn rosters() -> &'static Mutex<HashMap<u64, (Instant, HashSet<i64>)>> {
    static R: OnceLock<Mutex<HashMap<u64, (Instant, HashSet<i64>)>>> = OnceLock::new();
    R.get_or_init(Default::default)
}

/// A player joined the game: they stay its participant an hour after it was last seen.
pub fn note_participant(game: u64, player: i64) {
    let mut r = rosters().lock().unwrap();
    r.retain(|_, (seen, _)| seen.elapsed() < KEEP);
    let e = r.entry(game).or_insert_with(|| (Instant::now(), HashSet::new()));
    e.0 = Instant::now();
    e.1.insert(player);
}

/// Everyone who joined the game; None for a game this server does not know.
pub fn players(game: u64) -> Option<HashSet<i64>> {
    let mut r = rosters().lock().unwrap();
    r.retain(|_, (seen, _)| seen.elapsed() < KEEP);
    r.get(&game).map(|(_, p)| p.clone())
}

#[derive(Clone, PartialEq)]
struct Line {
    name: String,
    score: i128,
    home: bool,
}

/// One game's reports so far (C# `ResultForwarder.Pending` with its `ReportLines`).
#[derive(Default)]
struct Pending {
    /// The lines that count: each player's own (every line with Off).
    players: HashMap<u64, Line>,
    /// Copies of other players' lines (Log, Enforce): counted only by the grace.
    foreign: HashMap<u64, Line>,
    own: HashSet<u64>,
    match_id: String,
    ranked: bool,
    sent: bool,
    /// A report named a player who quit or dropped: no score from this game counts.
    interrupted: bool,
    /// Two reports disagree on a player's line: no result counts.
    disputed: bool,
    /// A forfeit was started (by a leave or a report).
    forfeiting: bool,
    grace_started: bool,
    /// The opponent's report said this player quit (their own report may never come), with the
    /// game and the reporter as it stood then.
    foreign_quitter: Option<(String, i64, ForfeitGame, f64)>,
    forfeit_opponent: Option<Arc<Player>>,
    /// Upper-cased names of players whose own game reported losing the link to the other.
    lost_link: HashSet<String>,
    /// Upper-cased names another player's report flagged QUIT or DISC, whether or not the game
    /// still existed (a host's drop ends it before the opponent's report comes).
    flagged_by_others: HashSet<String>,
    /// Upper-cased names of the players whose own report came.
    reported: HashSet<String>,
    /// Upper-cased name of the player taken out for being away: they forfeit whatever a report says.
    away: Option<String>,
    seen: Option<Instant>,
}

fn pending() -> &'static Mutex<HashMap<u64, Pending>> {
    static P: OnceLock<Mutex<HashMap<u64, Pending>>> = OnceLock::new();
    P.get_or_init(Default::default)
}

fn mode(p: &Pending) -> &'static str {
    if p.ranked { "ranked Versus" } else { "Versus" }
}

/// What a report needs of its game, read before the reports' lock (the games' lock comes first).
struct Snapshot {
    info: ForfeitGame,
    eashl: bool,
    in_game: bool,
    played: f64,
    members: Vec<Arc<Player>>,
}

fn snapshot(srv: &Server, game: u64) -> Option<Snapshot> {
    let gm = srv.gm.lock().unwrap();
    let g = gm.games.get(&game)?;
    Some(Snapshot {
        info: ForfeitGame::of(g),
        eashl: g.is_eashl(),
        in_game: state_name(g.data.game_state) == "IN_GAME",
        played: g.played_seconds(srv).or(g.last_played).unwrap_or(0.0),
        members: g.members.iter().map(|m| m.player.clone()).collect(),
    })
}

/// Game ids restart with the server; the game's UUID keeps match ids unique.
fn new_pending(game: u64, live: Option<&Snapshot>) -> Pending {
    let (match_id, ranked) = match live {
        Some(s) => (s.info.match_id.clone(), s.info.ranked),
        None => (format!("{game}-{}", chrono::Utc::now().format("%Y%m%d%H%M%S")), false),
    };
    Pending { match_id, ranked, ..Default::default() }
}

fn entry<'a>(all: &'a mut HashMap<u64, Pending>, game: u64, live: Option<&Snapshot>) -> &'a mut Pending {
    all.retain(|_, p| p.seen.is_some_and(|s| s.elapsed() < KEEP));
    let p = all.entry(game).or_insert_with(|| new_pending(game, live));
    p.seen = Some(Instant::now());
    p
}

/// A finished Blaze 3 report's player lines (PLYR), keyed by account id.
pub fn add(srv: &Arc<Server>, game: u64, game_type: &str, finished: bool, lines: Option<&[(Value, Value)]>, reporter: i64) {
    let cfg = &srv.cfg;
    if cfg.match_server_url.is_empty() || cfg.match_server_key.is_empty() || !finished || game_type == "gameType6" {
        return;
    }
    let Some(lines) = lines else { return };
    let live = snapshot(srv, game);
    if live.as_ref().is_some_and(|s| s.eashl) {
        return;
    }
    let Some(roster) = players(game).filter(|r| r.contains(&reporter)) else {
        log_info!(LOGGER, "game {game}: result report from a player not in the game ignored");
        return;
    };
    let enforce = !cfg.game_report_trust.eq_ignore_ascii_case("Off");
    // Names as the players signed in: a report's ids and gamertags are its sender's word.
    let name = |id: i64| srv.player_by_id(id).map(|p| p.name.clone())
        .or_else(|| srv.known.lock().unwrap().get(&id).and_then(|u| u.name.clone())).filter(|n| !n.is_empty());
    let mut named = Vec::new();
    for (k, v) in lines {
        let (Some(id), Value::Struct(s)) = (k.as_int().map(|i| i as i64), v) else { continue };
        if let Some(n) = roster.contains(&id).then(|| name(id)).flatten() {
            named.push((id, n, s));
        }
    }
    let int = |s: &Struct, t: &str| s.int(t).unwrap_or(0);
    let flagged: Vec<&(i64, String, &Struct)> = named.iter().filter(|(_, _, s)| int(s, "DISC") != 0 || int(s, "QUIT") != 0).collect();
    // Under Log and Enforce only the reporter's own line may say its player left.
    let leavers: Vec<&str> = flagged.iter().filter(|(id, _, _)| !enforce || *id == reporter).map(|(_, n, _)| n.as_str()).collect();
    let foreign_flags: Vec<&&(i64, String, &Struct)> = flagged.iter().filter(|(id, _, _)| *id != reporter).collect();
    // The reporter's game lost its link to the other: another line DISC, its own not QUIT.
    let lost_link = named.iter().any(|(id, _, s)| *id != reporter && int(s, "DISC") != 0)
        && !named.iter().any(|(id, _, s)| *id == reporter && int(s, "QUIT") != 0);
    let own_name = named.iter().find(|(id, _, _)| *id == reporter).map(|(_, n, _)| n.to_uppercase());

    let mut start_forfeit = None;
    let mut start_grace = false;
    let payload = {
        let mut all = pending().lock().unwrap();
        let p = entry(&mut all, game, live.as_ref());
        if p.away.is_some() {
            return;
        }
        if let (true, Some(own)) = (lost_link, &own_name) {
            p.lost_link.insert(own.clone());
        }
        if let Some(own) = own_name {
            p.reported.insert(own);
        }
        for (_, n, _) in &foreign_flags {
            p.flagged_by_others.insert(n.to_uppercase());
        }
        if enforce && !foreign_flags.is_empty() {
            log_info!(LOGGER, "game {game} ({}): a quit flag on another player's line ignored", mode(p));
        }
        if let (true, 1, None, Some(s)) = (enforce, foreign_flags.len(), &p.foreign_quitter, &live) {
            let (id, n, _) = foreign_flags[0];
            p.foreign_quitter = Some((n.clone(), *id, s.info.clone(), s.played));
            p.forfeit_opponent = s.members.iter().find(|m| m.id() == reporter).cloned();
        }
        if !leavers.is_empty() && !p.interrupted {
            p.interrupted = true;
            log_info!(LOGGER, "game {game}: a player quit or dropped; the forfeit decides the result");
        }
        if p.interrupted {
            // A player who quits from the pause menu ends the match first (both games report them
            // QUIT) and only then leaves the game, when it is no longer in play: the report starts
            // their forfeit, or nothing would count.
            let quitter = (leavers.len() == 1).then(|| leavers[0]);
            let opponent = live.as_ref().and_then(|s| s.members.iter().find(|m| quitter.is_some_and(|q| !m.name.eq_ignore_ascii_case(q))
                && named.iter().any(|(id, _, _)| *id == m.id())));
            if let (Some(s), Some(q), Some(o), false) = (&live, quitter, opponent, p.forfeiting) {
                p.forfeiting = true;
                log_info!(LOGGER, "game {game}: {q} left {} after {:.1} s of play (report)", o.name, s.played);
                start_forfeit = Some((s.info.clone(), q.to_string(), o.clone(), s.played));
            }
            None
        } else {
            for (id, n, s) in &named {
                if s.str("GTAG").is_none_or(str::is_empty) {
                    continue; // a partial copy
                }
                let line = Line { name: n.clone(), score: int(s, "SCOR"), home: int(s, "HOME") != 0 };
                let id = *id as u64;
                let own = id as i64 == reporter;
                let known = p.players.get(&id).or(p.foreign.get(&id));
                let differs = known.is_some_and(|k| (k.score, k.home) != (line.score, line.home));
                if own {
                    p.own.insert(id);
                }
                if own || !enforce { p.players.insert(id, line) } else { p.foreign.insert(id, line) };
                if differs && enforce && !p.disputed {
                    // Every copy of an honest match plays the same match: a player's own score that
                    // the other's copy contradicts is one player's word against the other's.
                    p.disputed = true;
                    log_info!(LOGGER, "game {game} ({}): reports disagree on a player's line; no result counts", mode(p));
                }
            }
            let payload = complete(srv, game, p);
            if payload.is_none() && enforce && !p.sent && !p.grace_started {
                p.grace_started = true;
                start_grace = true;
            }
            payload
        }
    };
    if let Some((info, q, o, played)) = start_forfeit {
        forfeit::start(srv, info, q, o, played);
    }
    if start_grace {
        let srv = srv.clone();
        tokio::spawn(async move { grace(srv, game).await });
    }
    send(srv, payload);
}

/// The result once both players' lines are in (the reports' lock held).
fn complete(srv: &Server, game: u64, p: &mut Pending) -> Option<(String, Json)> {
    if p.sent || p.disputed || p.players.len() < 2 {
        return None;
    }
    let home = p.players.values().find(|l| l.home)?;
    let away = p.players.values().find(|l| !l.home)?;
    let body = json!({
        "match_id": p.match_id, "mode": if p.ranked { "ranked_versus" } else { "versus" },
        "host": home.name, "guest": away.name, "host_score": home.score, "guest_score": away.score,
    });
    p.sent = true;
    // The game server failed (ServerFailures): void, and a late report posts nothing either.
    if srv.link.failed(&p.match_id) {
        log_info!(LOGGER, "game {game} ({}): reports ignored, the game server failed", mode(p));
        return None;
    }
    Some((p.match_id.clone(), body))
}

fn send(srv: &Arc<Server>, payload: Option<(String, Json)>) {
    if let Some((key, body)) = payload {
        let srv = srv.clone();
        tokio::spawn(async move { super::result_queue::post(&srv, "/api/server/results", &key, body.to_string()).await });
    }
}

/// The game is in play with a player in it whose own report has not come.
fn still_playing(srv: &Server, game: u64) -> bool {
    let Some(s) = snapshot(srv, game).filter(|s| s.in_game) else { return false };
    let all = pending().lock().unwrap();
    all.get(&game).is_some_and(|p| !p.sent && s.members.iter().any(|m| !p.own.contains(&(m.id() as u64))))
}

/// Log and Enforce: only one player's own report came. The other's never will when they quit from
/// the pause menu (the opponent's report said so: they forfeit) or closed the game after the final
/// whistle (the opponent's copy of their line counts). While that player is still in the match
/// nothing is decided: the report came early, and their own comes when the match ends or they leave.
async fn grace(srv: Arc<Server>, game: u64) {
    tokio::time::sleep(REPORT_GRACE).await;
    for _ in 0..MAX_GRACE_WAITS {
        if !still_playing(&srv, game) {
            break;
        }
        tokio::time::sleep(REPORT_GRACE).await;
    }
    let live = snapshot(&srv, game);
    let mut start_forfeit = None;
    let payload = {
        let mut all = pending().lock().unwrap();
        let Some(p) = all.get_mut(&game) else { return };
        if p.sent || p.disputed || p.interrupted || p.forfeiting {
            return;
        }
        let quitter_left = p.foreign_quitter.as_ref()
            .is_some_and(|(_, id, _, _)| !live.as_ref().is_some_and(|s| s.members.iter().any(|m| m.id() == *id)));
        if let (true, Some((q, _, info, played)), Some(o)) = (quitter_left, &p.foreign_quitter, &p.forfeit_opponent) {
            // The flagged player left the game and their own report never came.
            p.interrupted = true;
            p.forfeiting = true;
            log_info!(LOGGER, "game {game} ({}): the quitter's own report never came; forfeit from the opponent's report", mode(p));
            let played = live.as_ref().map_or(*played, |s| s.played);
            start_forfeit = Some((info.clone(), q.clone(), o.clone(), played));
            None
        } else {
            for (id, line) in std::mem::take(&mut p.foreign) {
                p.players.entry(id).or_insert(line);
            }
            let payload = complete(&srv, game, p);
            if payload.is_some() {
                log_info!(LOGGER, "game {game} ({}): a player's own report never came; result counted from the opponent's copy", mode(p));
            }
            payload
        }
    };
    if let Some((info, q, o, played)) = start_forfeit {
        forfeit::start(&srv, info, q, o, played);
    }
    send(&srv, payload);
}

/// The player is taken out of a match in play for being away (components/afk_kick.rs): leaving it is their
/// forfeit, and no report counts any more, theirs least of all (with the link cut it says that the opponent dropped).
pub fn away(game: u64, name: &str) {
    let mut all = pending().lock().unwrap();
    // The forfeit brings the match id (`forfeit_starts`), as for any player leaving before a report.
    let p = all.entry(game).or_default();
    p.away = Some(name.to_uppercase());
    p.seen = Some(Instant::now());
}

/// The player was taken out for being away (`away`).
pub fn was_away(game: u64, name: &str) -> bool {
    pending().lock().unwrap().get(&game).is_some_and(|p| p.away.as_deref() == Some(name.to_uppercase().as_str()))
}

/// A leave started a forfeit (ResultForwarder.Forfeit): false when a report already did.
pub fn forfeit_starts(info: &ForfeitGame) -> bool {
    let mut all = pending().lock().unwrap();
    let p = all.entry(info.id).or_insert_with(|| Pending { match_id: info.match_id.clone(), ranked: info.ranked, ..Default::default() });
    p.seen = Some(Instant::now());
    !std::mem::replace(&mut p.forfeiting, true)
}

/// The forfeit's wait is over: Err when both reports already decided the match; else why nobody
/// forfeits, if the reports say so. Either way no later report counts.
pub fn forfeit_decided(game: u64, quitter: &str) -> Result<Option<&'static str>, ()> {
    let mut all = pending().lock().unwrap();
    let Some(p) = all.get_mut(&game) else { return Ok(None) };
    if std::mem::replace(&mut p.sent, true) {
        return Err(());
    }
    // A report that only says the player left is no finished game: the opponent's report
    // flagging the quitter, whose own report never came, is not one either (2026-12-02: a host
    // dropped in the 3rd period, the game ended with him, and his opponent's report, which came
    // after it, voided the forfeit as "the game had finished").
    let q = quitter.to_uppercase();
    if p.away.as_ref() == Some(&q) {
        return Ok(None);
    }
    let flagged_left = p.flagged_by_others.contains(&q) && !p.reported.contains(&q);
    Ok(if !p.interrupted && !p.players.is_empty() && !flagged_left {
        Some("the game had finished")
    // The "quitter's" own game says the opponent dropped: the link went down for both games at once
    // and the other game only told the server first.
    } else if p.lost_link.contains(&quitter.to_uppercase()) {
        Some("both games lost the link")
    } else {
        None
    })
}

/// The match's game server failed during a forfeit's wait: nothing of it counts.
pub fn void(game: u64) {
    if let Some(p) = pending().lock().unwrap().get_mut(&game) {
        p.sent = true;
    }
}
