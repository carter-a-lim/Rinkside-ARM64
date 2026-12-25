//! Two repairs of a league's player records: on a template as it loads (`template`), and once on each league
//! (`league`, from `league_route`).
//!
//! - Player id 0: the game takes a line slot that holds 0 as an empty one, even on player 0's own team, so
//!   player 0 (Leo Carlsson in the official template, wherever a custom roster put him) could never be dressed:
//!   Best Lines left him out and every line he was put in came back without him. He gets the next free id.
//! - An unsigned player on a league team: a custom roster can put a player the official league holds as an
//!   unsigned prospect (`contStatus` 1, no contract years) on an NHL or AHL team; the game leaves such a player
//!   off the team (and a team holding one fails the roster check), so he went missing from the league the
//!   commissioner made. He is signed for 3 seasons, as a drafted prospect is.
//! - A signed player paid under the league minimum (`contStatus` 0; 19 in the official template, 6 of them AHL-only
//!   players with no years and salary 0): on an NHL roster, or once the league calls him up, the game refuses
//!   every game of that team ("Your team has problems with its roster", problem 4 of `sub_82B5F0E0`) while
//!   Roster Moves shows nothing wrong. He is paid the minimum; one with no years gets a one-year two-way deal.
//! - An NHL team over the salary cap (New Jersey and Anaheim in the official template, by the game's count): the game
//!   refuses its games outside the regular season (problem 1 of `sub_82B5F0E0`), again while Roster Moves shows
//!   nothing wrong. Its counted salaries are lowered 1% at a time, not under the league minimum, until it has room
//!   for a call-up at the minimum. A league gets this as its own repair (`cap`), after `players`.
//! - A player on an NHL team that the team's roster list leaves out (the game's first advance posts lists without
//!   some of a custom roster's players and never moves them): Trade Players listed him under another player's record,
//!   so skaters showed in the Goalies tab. He goes to the team's AHL affiliate (`unlisted`, which `roster_update`
//!   also runs on every roster the game posts); his rights stay the NHL team's.
//! - A veteran flagged as a rookie (`rookie` 1; 60 NHL players 26 and over in the official template): Stats
//!   Central's Rookie Skaters lists whoever has the flag. A player 26 by September 15 of the first season is no
//!   rookie (the Calder Trophy's age rule), and loses the flag (`rookies`).

use super::json::{eq_i, eq_s, J, R};
use super::routes;
use std::collections::{HashMap, HashSet};
use super::rules::{bio, record_year, GAME_YEAR_BASE, MIN_CONTRACT_UNITS, SEASON_YEAR};
use super::store::Inner;
use crate::info;

const LEAGUE_TEAMS: i64 = 64;
/// the contract years a signed prospect gets (an entry-level contract)
const SIGNED_YEARS: i64 = 3;
/// collections whose records are one player's, by `playerId`
const BY_PLAYER: &[&str] = &["rookies", "freeagent", "rfa", "contractoffers", "playerstats"];
/// The game's payroll (`sub_82B5F038`), in dollars: its NHL players' salaries, the part over `BURIED` of each
/// one-way contract on its AHL affiliate, and `PAYROLL_EXTRA`; held to `CAP` (+$4,000) by `sub_82B5F0E0`.
const CAP: i64 = 71_400_000;
const BURIED: i64 = 950_000;
const PAYROLL_EXTRA: i64 = 250_000;
const MONEY_UNIT: i64 = 5000;
/// the age, on September 15 of the first season, from which a player is no rookie
const ROOKIE_AGE: i64 = 26;

/// Clears `b`'s (a bio's) rookie flag when he is `ROOKIE_AGE` by September 15 of the first season. Whether it changed.
fn unrookie(b: &mut J) -> bool {
    let Some(year) = record_year(b.g("birthYear")).int_like() else { return false };
    if !eq_i(b.g("rookie"), 1) {
        return false;
    }
    let birthday = (b.g("birthMonth").int_like().unwrap_or(1), b.g("birthDay").int_like().unwrap_or(1));
    let age = SEASON_YEAR - GAME_YEAR_BASE - year - i64::from(birthday > (9, 15));
    if age < ROOKIE_AGE {
        return false;
    }
    b.set("rookie", J::Int(0));
    true
}

/// Fixes `b`'s (a bio's) contract when it is on a league team: a prospect without one (`contStatus` 1, no years)
/// is signed for `SIGNED_YEARS` at the league minimum at least; a signed player (`contStatus` 0) paid under the league minimum gets the minimum,
/// and one year, two-way, when he has no years. Whether it changed. Other statuses are the game's own (2-4:
/// restricted free agents; 1 with years).
fn sign(b: &mut J) -> bool {
    let team = b.g("teamID").as_id().unwrap_or(-1);
    if !(0..LEAGUE_TEAMS).contains(&team) {
        return false;
    }
    let years = b.g("contCurrLen").as_id().unwrap_or(0);
    if eq_i(b.g("contStatus"), 1) && years < 1 {
        b.set("contStatus", J::Int(0));
        b.set("contCurrLen", J::Int(SIGNED_YEARS));
        b.set("contMultiYear", J::Int(1));
        if b.g("contCurrVal").as_id().unwrap_or(0) < MIN_CONTRACT_UNITS {
            b.set("contCurrVal", J::Int(MIN_CONTRACT_UNITS));
        }
        return true;
    }
    if !eq_i(b.g("contStatus"), 0) || b.g("contCurrVal").as_id().unwrap_or(0) >= MIN_CONTRACT_UNITS {
        return false;
    }
    b.set("contCurrVal", J::Int(MIN_CONTRACT_UNITS));
    if years < 1 {
        b.set("contCurrLen", J::Int(1));
        b.set("contCurr2Way", J::Int(1));
    }
    true
}

/// What the game counts of `b` (a bio) paid `val` units on the payroll of NHL team `team`, `aff` its AHL affiliate.
fn cap_hit(b: &J, val: i64, team: i64, aff: i64) -> i64 {
    let t = b.g("teamID").as_id().unwrap_or(-1);
    if !eq_i(b.g("contStatus"), 0) {
        0
    } else if t == team {
        val * MONEY_UNIT
    } else if t == aff && aff >= 0 && b.g("contCurr2Way").as_id().unwrap_or(0) == 0 {
        (val * MONEY_UNIT - BURIED).max(0)
    } else {
        0
    }
}

/// The new salaries (index into `bios`, units) that bring each NHL team of `teams` (team records) over the cap
/// under it, with room for a call-up at the minimum.
fn under_cap(bios: &[&J], teams: &[&J]) -> Vec<(usize, i64)> {
    let mut vals: Vec<i64> = bios.iter().map(|b| b.g("contCurrVal").as_id().unwrap_or(0)).collect();
    for t in teams.iter().filter(|t| eq_i(t.g("league"), 0)) {
        let (team, aff) = (t.g("teamId").as_id().unwrap_or(-1), t.g("ahlAffiliate").as_id().unwrap_or(-1));
        let payroll = |vals: &[i64]| -> i64 {
            PAYROLL_EXTRA + bios.iter().zip(vals).map(|(b, &v)| cap_hit(b, v, team, aff)).sum::<i64>()
        };
        if payroll(&vals) <= CAP {
            continue;
        }
        while payroll(&vals) > CAP - MIN_CONTRACT_UNITS * MONEY_UNIT {
            let mut lowered = false;
            for (b, v) in bios.iter().zip(vals.iter_mut()) {
                let new = (*v * 99 / 100).max(MIN_CONTRACT_UNITS);
                if new != *v && cap_hit(b, *v, team, aff) > 0 {
                    *v = new;
                    lowered = true;
                }
            }
            if !lowered {
                break;
            }
        }
    }
    let old = bios.iter().map(|b| b.g("contCurrVal").as_id().unwrap_or(0));
    vals.iter().zip(old).enumerate().filter(|(_, (v, o))| *v != o).map(|(i, (&v, _))| (i, v)).collect()
}

/// A team roster with player `old` as `new`: in its player list, and (when he is on it) in its line slots.
fn renumber_roster(roster: &mut J, old: i64, new: i64) -> bool {
    let Some(J::Arr(ids)) = roster.get_mut("playerID") else { return false };
    let mut on = false;
    for id in ids.iter_mut() {
        if eq_i(id, old) {
            *id = J::Int(new);
            on = true;
        }
    }
    if !on {
        return false;
    }
    if let J::Obj(o) = roster {
        for (k, v) in o.iter_mut() {
            // every other field is a slot; on another team a slot holding 0 is an empty one, not him
            if !matches!(&**k, "teamId" | "numPlayers") && !matches!(v, J::Arr(_)) && eq_i(v, old) {
                *v = J::Int(new);
            }
        }
    }
    true
}

fn records_mut<'a>(tpl: &'a mut J, k: &str) -> impl Iterator<Item = &'a mut J> {
    match tpl.get_mut(k) {
        Some(J::Arr(a)) => Some(a.iter_mut()),
        _ => None,
    }
    .into_iter()
    .flatten()
}

/// A 30-team template conversion shifted Seattle and Vegas like AHL keys. On
/// stale order posts, prefer the current NHL owner so a later trade survives.
pub(super) fn pick_owner(pick: &J, stored: Option<&J>) -> Option<i64> {
    let owner = pick.g("owner").as_id()?;
    if owner < 32 || pick.g("playerIndex").as_id().unwrap_or(-1) >= 0 {
        return None;
    }
    if let Some(id @ 0..=31) = stored.and_then(|p| p.g("owner").as_id()) {
        return Some(id);
    }
    match owner {
        32 | 33 => Some(owner - 2),
        _ => pick.g("origTeamId").as_id().filter(|id| (0..32).contains(id)),
    }
}

/// The template repairs, in place: player 0's new id (None when it has no player 0).
pub fn template(tpl: &mut J) -> R<Option<i64>> {
    if eq_i(tpl.g("nhlTeams"), 32) {
        for pick in records_mut(tpl, "draftpicks") {
            if let Some(owner) = pick_owner(pick, None) {
                pick.set("owner", J::Int(owner));
            }
        }
    }
    let mut top = 0;
    let mut zero = false;
    for p in records_mut(tpl, "players") {
        let id = bio(p)?.g("playerId").as_id().unwrap_or(-1);
        top = top.max(id);
        zero |= id == 0;
        if let Some(b) = p.get_mut("bio") {
            sign(b);
            unrookie(b);
        }
    }
    let teams: Vec<J> = records_mut(tpl, "teams").map(|t| t.clone()).collect();
    let bios: Vec<J> = records_mut(tpl, "players").map(|p| p.g("bio").clone()).collect();
    let lowered = under_cap(&bios.iter().collect::<Vec<_>>(), &teams.iter().collect::<Vec<_>>());
    let mut players: Vec<&mut J> = records_mut(tpl, "players").collect();
    for (i, v) in lowered {
        if let Some(b) = players[i].get_mut("bio") {
            b.set("contCurrVal", J::Int(v));
        }
    }
    if !zero {
        return Ok(None);
    }
    let new = top + 1;
    for p in records_mut(tpl, "players") {
        if let Some(b) = p.get_mut("bio").filter(|b| eq_i(b.g("playerId"), 0)) {
            b.set("playerId", J::Int(new));
        }
    }
    for t in records_mut(tpl, "teams") {
        if let Some(r) = t.get_mut("roster") {
            renumber_roster(r, 0, new);
        }
    }
    for coll in BY_PLAYER {
        for d in records_mut(tpl, coll) {
            if eq_i(d.g("playerId"), 0) {
                d.set("playerId", J::Int(new));
            }
        }
    }
    Ok(Some(new))
}

/// The repairs on league `league`, each once; skipped while an advance is unfinished (its snapshot would bring
/// the old records back), and done at a later request.
pub fn league(db: &mut Inner, league: i64, expanded: bool) -> R<()> {
    if db.exists("SELECT 1 FROM gmc_tick_info WHERE league = ?", [league])? {
        return Ok(());
    }
    if expanded && !done(db, league, "pickowners")? {
        let fixed = db.docs(league, "draftPick")?.iter()
            .filter_map(|p| pick_owner(p, None).map(|owner| p.with("owner", J::Int(owner))))
            .collect();
        db.put(league, "draftPick", fixed)?;
        db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'pickowners')", [league])?;
    }
    players(db, league)?;
    // before `cap`: a player sent down counts on the payroll as an AHL player
    if !done(db, league, "unlisted")? {
        let teams: Vec<J> = db.docs(league, "teams")?.iter().map(|t| (**t).clone()).collect();
        let n = send_down_unlisted(db, league, &teams)?.len();
        if n > 0 {
            info!("gmc: league {league}: {n} players off their NHL roster sent to the AHL");
        }
        db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, 'unlisted')", [league])?;
    }
    cap(db, league)?;
    rookies(db, league)?;
    unsigned(db, league)?;
    join_mails(db, league)
}

/// A custom roster's players without a team were stored with contract status 0, which no free agent list shows and
/// the game gives no team can sign: unsigned (-1), and in the pool, once.
fn unsigned(db: &mut Inner, league: i64) -> R<()> {
    const NAME: &str = "unsigned";
    if done(db, league, NAME)? {
        return Ok(());
    }
    let mut out = Vec::new();
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        let is = |k: &str, v: i64| eq_i(b.g(k), v);
        if is("teamID", -1) && is("proTeamID", -1) && is("contStatus", 0) && is("contCurrVal", 0) && is("contCurrLen", 0)
            && !b.g("isDraftable").truthy()
        {
            out.push(p.with("bio", b.with("contStatus", J::Int(super::rules::UNSIGNED))));
        }
    }
    if !out.is_empty() {
        info!("gmc: league {league}: {} players without a team or contract made free agents", out.len());
        routes::add_free_agents(db, league, out.iter().collect())?;
        db.put(league, "players", out)?;
    }
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}

/// Moves each player whose `teamID` is one of `teams`' NHL teams but who is not on that team's roster list to
/// its AHL affiliate. A team with an empty list, or without an affiliate, is left alone. Who moved: (player, AHL
/// team, jersey).
pub fn send_down_unlisted(db: &mut Inner, league: i64, teams: &[J]) -> R<Vec<(i64, i64, J)>> {
    let mut listed: HashMap<i64, (HashSet<i64>, i64)> = HashMap::new();
    for t in teams.iter().filter(|t| eq_i(t.g("league"), 0)) {
        let aff = t.g("ahlAffiliate").as_id().unwrap_or(-1);
        let ids: HashSet<i64> = t.g("roster").g("playerID").as_arr().into_iter().flatten().filter_map(J::as_id)
            .filter(|&i| i >= 0).collect();
        if let Some(team) = t.g("teamId").as_id().filter(|_| (0..LEAGUE_TEAMS).contains(&aff) && !ids.is_empty()) {
            listed.insert(team, (ids, aff));
        }
    }
    let (mut moved, mut who) = (Vec::new(), Vec::new());
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        let Some((ids, aff)) = b.g("teamID").as_id().and_then(|t| listed.get(&t)) else { continue };
        if !b.g("playerId").as_id().is_some_and(|id| ids.contains(&id)) {
            who.push((b.g("playerId").as_id().unwrap_or(-1), *aff, b.gd("jersey", &J::Int(0)).clone()));
            moved.push(p.with("bio", b.with("teamID", J::Int(*aff))));
        }
    }
    db.put(league, "players", moved)?;
    Ok(who)
}

fn done(db: &mut Inner, league: i64, name: &str) -> R<bool> {
    db.exists("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = ?", rusqlite::params![league, name])
}

fn cap(db: &mut Inner, league: i64) -> R<()> {
    const NAME: &str = "cap";
    if done(db, league, NAME)? {
        return Ok(());
    }
    let players = db.docs(league, "players")?;
    let teams = db.docs(league, "teams")?;
    let bios = players.iter().map(|p| bio(p)).collect::<R<Vec<&J>>>()?;
    let lowered = under_cap(&bios, &teams.iter().map(|t| &**t).collect::<Vec<_>>());
    if !lowered.is_empty() {
        let docs = lowered.iter().map(|&(i, v)| players[i].with("bio", bios[i].with("contCurrVal", J::Int(v)))).collect();
        db.put(league, "players", docs)?;
        info!("gmc: league {league}: {} salaries lowered under the cap", lowered.len());
    }
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}

/// A join request from before 0.32.9 is a pending member without a mail, which the commissioner never saw.
fn join_mails(db: &mut Inner, league: i64) -> R<()> {
    const NAME: &str = "join_mails";
    if done(db, league, NAME)? {
        return Ok(());
    }
    let mailed: HashSet<i64> = db.docs(league, "mailBoxItem")?.iter()
        .filter(|d| eq_s(d.g("mailBoxItemType"), routes::JOIN_MAIL)).filter_map(|d| d.g("senderId").as_id()).collect();
    for m in routes::members(db, league)? {
        let (Some(who), Some(team)) = (m.g("personaid").as_id(), m.g("teamid").as_id()) else { continue };
        if eq_s(m.g("role"), "pending") && !mailed.contains(&who) {
            routes::join_mail(db, league, who, team)?;
            info!("gmc: league {league}: {who}'s join request mailed to the commissioner");
        }
    }
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}

/// A league that has not advanced since injuries heal by date (`injuries::heal`, server of 2026-12-12) still has
/// players out past their end date. `today` is the league's day.
pub(super) fn injuries(db: &mut Inner, league: i64, today: i64) -> R<()> {
    const NAME: &str = "injuries";
    if done(db, league, NAME)? {
        return Ok(());
    }
    super::injuries::heal(db, league, today)?;
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}

fn rookies(db: &mut Inner, league: i64) -> R<()> {
    const NAME: &str = "rookies";
    if done(db, league, NAME)? {
        return Ok(());
    }
    let mut cleared = Vec::new();
    for p in db.docs(league, "players")? {
        let mut b = bio(&p)?.clone();
        if unrookie(&mut b) {
            cleared.push(p.with("bio", b));
        }
    }
    if !cleared.is_empty() {
        info!("gmc: league {league}: {} veterans are no longer rookies", cleared.len());
    }
    db.put(league, "players", cleared)?;
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}

fn players(db: &mut Inner, league: i64) -> R<()> {
    const NAME: &str = "players";
    if done(db, league, NAME)? {
        return Ok(());
    }
    let players = db.docs(league, "players")?;
    let mut top = 0;
    let mut zero = None;
    let mut signed = Vec::new();
    for p in &players {
        let b = bio(p)?;
        let id = b.g("playerId").as_id().unwrap_or(-1);
        top = top.max(id);
        if id == 0 {
            zero = Some(p.clone());
        }
        let mut nb = b.clone();
        if sign(&mut nb) && id != 0 {
            signed.push(p.with("bio", nb));
        }
    }
    let n_signed = signed.len();
    db.put(league, "players", signed)?;
    if let Some(p) = zero {
        let new = top + 1;
        let mut nb = bio(&p)?.clone();
        sign(&mut nb);
        nb.set("playerId", J::Int(new));
        db.delete_keys(league, "players", &["0".to_string()])?;
        db.put(league, "players", vec![p.with("bio", nb)])?;
        let mut teams = Vec::new();
        for t in db.docs(league, "teams")? {
            let mut t = (*t).clone();
            if t.get_mut("roster").is_some_and(|r| renumber_roster(r, 0, new)) {
                teams.push(t);
            }
        }
        db.put(league, "teams", teams)?;
        for coll in BY_PLAYER {
            let moved: Vec<(String, J)> = db
                .doc_map(league, coll)?
                .iter()
                .filter(|(_, d)| eq_i(d.g("playerId"), 0))
                .map(|(k, d)| (k.to_string(), d.with("playerId", J::Int(new))))
                .collect();
            if moved.is_empty() {
                continue;
            }
            let keys: Vec<String> = moved.iter().map(|(k, _)| k.clone()).collect();
            db.delete_keys(league, coll, &keys)?;
            db.put(league, coll, moved.into_iter().map(|(_, d)| d).collect())?;
        }
        info!("gmc: league {league}: player 0 is now player {new}");
    }
    if n_signed > 0 {
        info!("gmc: league {league}: {n_signed} contracts on league teams fixed");
    }
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, NAME])?;
    Ok(())
}
