//! gmconnected.py's advance (docs 1.8). The commissioner's game plays the period and writes its results here, so
//! an advance is only whole once that game says `tickprocessing/end`. `start` keeps a copy of the league; when the
//! game goes away before the end, the copy comes back (`undo`), and what the other GMs saved since is done again.

use super::json::{self, eq_i, eq_s, Obj, Out, J, R};
use super::routes::{self, A, Q};
use super::store::Inner;
use super::{mailbox, rules, GmConnected};
use crate::{info, jobj, warn};
use std::collections::HashSet;

/// The game writes all through an advance. One silent this long has crashed, or its PC sleeps.
const SILENT_SECONDS: f64 = 30.0 * 60.0;
/// The running advance is marked as heard from this often at most.
const SEEN_EVERY: f64 = 30.0;
/// A league's news, transactions and tweets: this many are kept (the game's own lists hold fewer).
const LOG_RECORDS: usize = 1000;

/// The running advance: who started it, from which game (`session`: its ticket, hashed), when last heard from.
/// `dead`: undone while that game was silent; it writes no more of it.
struct Run {
    persona: i64,
    session: String,
    seen: f64,
    dead: bool,
}

fn run(db: &Inner, league: i64) -> R<Option<Run>> {
    let found = {
        let mut st = db.conn.prepare_cached("SELECT persona, session, seen, dead, (SELECT at FROM gmc_tick_info i WHERE i.league = r.league)
            FROM gmc_tick_run r WHERE league = ?")?;
        let mut rows = st.query([league])?;
        match rows.next()? {
            Some(r) => (Run { persona: r.get(0)?, session: r.get(1)?, seen: r.get(2)?, dead: r.get(3)? }, r.get::<_, Option<f64>>(4)?),
            None => return Ok(None),
        }
    };
    // An older server in between ends an advance, or starts the next, without this row: it is about neither.
    let (r, copied) = found;
    if if r.dead { copied.is_some() } else { copied.is_none_or(|at| at > r.seen) } {
        warn!("gmc: league {league}: an advance by {} an older server went on from is forgotten", r.persona);
        for t in ["run", "writes"] {
            db.exec(&format!("DELETE FROM gmc_tick_{t} WHERE league = ?"), [league])?;
        }
        return Ok(None);
    }
    Ok(Some(r))
}

/// Whether the request comes from the game whose advance runs.
pub(super) fn advancing(db: &Inner, league: i64) -> R<bool> {
    Ok(run(db, league)?.is_some_and(|x| !x.dead && x.persona == db.who))
}

fn clear(db: &Inner, league: i64) -> R<()> {
    for t in ["docs", "states", "info", "run", "writes"] {
        db.exec(&format!("DELETE FROM gmc_tick_{t} WHERE league = ?"), [league])?;
    }
    Ok(())
}

fn conflict(message: &str) -> A {
    Ok((409, Out::J(jobj! {"error" => message})))
}

impl GmConnected {
    /// A league request, with the advance's part around it.
    pub(super) fn league_request(&self, db: &mut Inner, league: i64, rest: &str, q: &Q, b: &mut J, me: i64, session: &str) -> A {
        db.who = me;
        let now = crate::py::now();
        if !db.exists("SELECT 1 FROM gmc_counters WHERE league = ? AND name = 'member'", [league])? && routes::exists(db, league)? {
            // a league from before the counters: its highest ids, before either is deleted
            let ids = routes::members(db, league)?.iter().filter_map(|m| m.g("id").as_id()).max().unwrap_or(0);
            db.note_id(league, "member", ids)?;
            let top = routes::mail_top(db, league)?;
            db.note_id(league, "mail", top)?;
        }
        let mut other = None;
        if let Some(r) = run(db, league)? {
            let same = r.persona == me && (session.is_empty() || r.session.is_empty() || session == r.session);
            if r.dead {
                if same && rules::writes(rest, b) && !matches!(rest, "tickprocessing/start" | "tickprocessing/restore") {
                    warn!("gmc: league {league} {rest} from {me} refused: its advance was undone");
                    return conflict("the advance was undone");
                }
                if r.persona == me && !same {
                    db.exec("DELETE FROM gmc_tick_run WHERE league = ?", [league])?;
                }
            } else if r.persona == me && !same {
                self.undo(db, league, "its game was closed")?;
            } else if same {
                if now - r.seen > SEEN_EVERY {
                    db.exec("UPDATE gmc_tick_run SET seen = ? WHERE league = ?", rusqlite::params![now, league])?;
                }
            } else if now - r.seen > SILENT_SECONDS {
                self.undo(db, league, "its game went silent")?;
                db.exec("INSERT OR REPLACE INTO gmc_tick_run VALUES (?, ?, ?, ?, 1)",
                    rusqlite::params![league, r.persona, r.session, r.seen])?;
            } else if rules::writes(rest, b) && !rest.starts_with("member/") && !rest.starts_with("voting/")
                && !rest.starts_with("tickprocessing/")
            {
                let query = J::obj(q.iter().map(|(k, v)| (k.as_str().into(), J::s(v.as_str()))).collect::<Obj>());
                let top = routes::mail_top(db, league)?;
                let mail = db.note_id(league, "mail", top)?;
                other = Some((json::dumps(&query, json::STORED), json::dumps(b, json::STORED), mail));
            }
        }
        if let Some(step) = rest.strip_prefix("tickprocessing/") {
            if routes::is_commish(db, league, me)? {
                return self.tick_route(db, league, step, me, session);
            }
        }
        let answer = self.league_route(db, league, rest, q, b, me)?;
        if let Some((query, body, mail)) = other.filter(|_| answer.0 < 300) {
            db.exec("INSERT INTO gmc_tick_writes (league, persona, rest, query, body, mail) VALUES (?, ?, ?, ?, ?, ?)",
                rusqlite::params![league, me, rest, query, body, mail])?;
        }
        Ok(answer)
    }

    /// The game lists the leagues only from its menus: an advance it had running is over, without its end.
    pub(super) fn back_in_menus(&self, me: i64) -> R<()> {
        let left: Vec<i64> = {
            let db = self.store.lock();
            let mut st = db.conn.prepare_cached("SELECT league FROM gmc_tick_run WHERE persona = ?")?;
            let rows = st.query_map([me], |r| r.get(0))?.collect::<Result<_, _>>()?;
            rows
        };
        for league in left {
            self.store.tx(|db| match run(db, league)? {
                Some(r) if r.persona != me => Ok(()),
                Some(r) if r.dead => db.exec("DELETE FROM gmc_tick_run WHERE league = ?", [league]).map(|_| ()),
                Some(_) => self.undo(db, league, "its game left it"),
                None => Ok(()),
            })?;
        }
        Ok(())
    }

    fn tick_route(&self, db: &mut Inner, league: i64, step: &str, me: i64, session: &str) -> A {
        // Refused below, another commissioner's game says its advance failed: not the one that runs.
        if step != "start" && run(db, league)?.is_some_and(|r| !r.dead && r.persona != me) {
            info!("gmc: league {league} {step} from {me} ignored: not his advance");
            return if step == "restore" { Ok((200, Out::empty())) } else { conflict("not your advance") };
        }
        match step {
            "start" => {
                match run(db, league)? {
                    // one silent for SILENT_SECONDS was undone before this
                    Some(r) if !r.dead && r.persona != me => {
                        info!("gmc: league {league} advance from {me} refused: {} is advancing it", r.persona);
                        return conflict("an advance is running");
                    }
                    Some(r) if !r.dead => self.undo(db, league, "a new one starts")?,
                    // A copy an older server made does not say what came after it: days of play may have.
                    None if db.has_copy(league)? => warn!("gmc: league {league}: the copy of an old unfinished advance dropped"),
                    _ => {}
                }
                clear(db, league)?;
                let Some(info) = db.one_text("SELECT info FROM gmc_leagues WHERE id = ?", [league])? else {
                    return Ok((404, Out::J(jobj! {"error" => "no such league"})));
                };
                for t in ["docs", "states"] {
                    db.exec(&format!("INSERT INTO gmc_tick_{t} SELECT * FROM gmc_{t} WHERE league = ?"), [league])?;
                }
                let now = crate::py::now();
                db.exec("INSERT INTO gmc_tick_info VALUES (?, ?, ?)", rusqlite::params![league, info, now])?;
                db.exec("INSERT INTO gmc_tick_run VALUES (?, ?, ?, ?, 0)", rusqlite::params![league, me, session, now])?;
                db.exec("UPDATE gmc_leagues SET advanced = ? WHERE id = ?", rusqlite::params![now, league])?; // drop_unused
                info!("gmc: league {league} advance by {me} from day {}", day(db, league)?);
            }
            "end" => {
                if let Ok(day) = day(db, league)?.parse() {
                    super::injuries::heal(db, league, day)?;
                }
                routes::finish_draft(db, league)?;
                clear(db, league)?;
                for coll in ["newsItems", "leaguetransaction", "tweets"] {
                    let keys = db.log_keys(league, coll)?;
                    let old = keys.len().saturating_sub(LOG_RECORDS);
                    db.delete_keys(league, coll, &keys[..old])?;
                }
                info!("gmc: league {league} advance by {me} done (day {})", day(db, league)?);
            }
            "restore" => {
                if db.has_copy(league)? {
                    self.undo(db, league, "its game says it failed")?;
                } else {
                    info!("gmc: league {league} restore from {me}: no advance to undo");
                }
                clear(db, league)?;
            }
            _ => {}
        }
        Ok((200, Out::empty()))
    }

    /// The league as it was when the advance started, then the other GMs' saves since, in their order.
    fn undo(&self, db: &mut Inner, league: i64, why: &str) -> R<()> {
        let Some(info) = db.one_text("SELECT info FROM gmc_tick_info WHERE league = ?", [league])? else {
            return clear(db, league);
        };
        for t in ["docs", "states"] {
            db.exec(&format!("DELETE FROM gmc_{t} WHERE league = ?"), [league])?;
            db.exec(&format!("INSERT INTO gmc_{t} SELECT * FROM gmc_tick_{t} WHERE league = ?"), [league])?;
        }
        db.exec("UPDATE gmc_leagues SET info = ? WHERE id = ?", rusqlite::params![info, league])?;
        let writes: Vec<(i64, String, String, String, i64)> = db.conn
            .prepare("SELECT persona, rest, query, body, mail FROM gmc_tick_writes WHERE league = ? ORDER BY id")?
            .query_map([league], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))?
            .collect::<Result<_, _>>()?;
        clear(db, league)?;
        db.forget_league(league);
        db.added.retain(|k, _| k.0 != league);
        routes::recount(db, league, &mut Inner::parse(&info)?)?;
        let (me, mut lost) = (db.who, 0);
        for (persona, rest, query, body, mail) in &writes {
            let query: Q = Inner::parse(query)?.as_obj()
                .map(|o| o.iter().map(|(k, v)| (k.to_string(), json::str_of(v))).collect()).unwrap_or_default();
            // A mail he sent gets the id it had: his next save may name it.
            let last = db.note_id(league, "mail", 0)?;
            db.exec("UPDATE gmc_counters SET value = ? WHERE league = ? AND name = 'mail'", [*mail, league])?;
            db.conn.execute_batch("SAVEPOINT again")?;
            db.who = *persona;
            let done = self.league_route(db, league, rest, &query, &mut Inner::parse(body)?, *persona);
            if !matches!(&done, Ok(a) if a.0 < 300) {
                db.conn.execute_batch("ROLLBACK TO again")?;
                db.forget_league(league);
                lost += 1;
                let why = done.map_or_else(|e| e.0, |a| a.0.to_string());
                warn!("gmc: league {league}: {rest} from {persona} not done again after the advance was undone: {why}");
            }
            db.conn.execute_batch("RELEASE again")?;
            db.note_id(league, "mail", last)?;
        }
        db.who = me;
        self.member_mail_again(db, league)?;
        warn!("gmc: league {league} advance undone, {why}: restored to day {}, {} of {} saves by other members done again",
            day(db, league)?, writes.len() - lost, writes.len());
        Ok(())
    }

    /// Members are not in the copy: the mail of those who came or went since the start, put right.
    fn member_mail_again(&self, db: &mut Inner, league: i64) -> R<()> {
        let members = routes::members(db, league)?;
        let id_of = |m: &J, k: &str| m.g(k).as_id();
        let waiting: Vec<(i64, i64)> = members.iter().filter(|m| eq_s(m.g("role"), "pending"))
            .filter_map(|m| Some((id_of(m, "personaid")?, id_of(m, "teamid")?))).collect();
        let ids: HashSet<i64> = members.iter().flat_map(|m| [id_of(m, "id"), id_of(m, "personaid")]).flatten().collect();
        let (mut asked, mut gone) = (HashSet::new(), Vec::new());
        for (k, d) in db.doc_map(league, "mailBoxItem")?.iter() {
            let from = d.g("senderId").as_id().unwrap_or(-1);
            let left = |k: &str| d.g(k).as_id().is_some_and(|m| m > 0 && !ids.contains(&m));
            if eq_s(d.g("mailBoxItemType"), routes::JOIN_MAIL) {
                if waiting.iter().any(|w| w.0 == from) {
                    asked.insert(from);
                } else {
                    gone.push(k.to_string());
                }
            } else if (mailbox::is_offer(d) || eq_s(d.g("mailBoxItemType"), mailbox::WAIVER_CLAIM)) && (left("senderId") || left("recipientId"))
                || eq_s(d.g("mailBoxItemType"), mailbox::RFA_OFFER) && (left("senderId") || left("recipientId") && !mailbox::for_advance(d))
            {
                gone.push(k.to_string());
            }
        }
        db.delete_keys(league, "mailBoxItem", &gone)?;
        for (who, team) in waiting.into_iter().filter(|w| !asked.contains(&w.0)) {
            routes::join_mail(db, league, who, team)?;
        }
        Ok(())
    }
}

/// The league's day as text, for the log.
fn day(db: &Inner, league: i64) -> R<String> {
    let info = db.one_text("SELECT info FROM gmc_leagues WHERE id = ?", [league])?;
    let info = info.map_or(Ok(J::empty()), |i| Inner::parse(&i))?;
    Ok(json::repr(&routes::today(db, league, &info)?))
}

// --- rosters saved from an old copy ----------------------------------------------------------------------

/// Who moved onto or off a team's list, and when each member last read it (in memory: a restart forgets both, and
/// a roster is then taken as posted).
#[derive(Default)]
pub struct Moves {
    clock: u64,
    read: std::collections::HashMap<(i64, i64, i64), u64>,
    /// (league, team) -> player -> (on the team, by whom, when)
    moved: std::collections::HashMap<(i64, i64), std::collections::HashMap<i64, (bool, i64, u64)>>,
    /// (league, player) -> (team, by whom): left off the list he posted for that team, as sent down since he read it.
    /// If his next save is the player himself on that team, it was a call-up.
    left_off: std::collections::HashMap<(i64, i64), (i64, i64)>,
}

impl Moves {
    pub fn read(&mut self, league: i64, team: i64, who: i64) {
        self.clock += 1;
        self.read.insert((league, team, who), self.clock);
    }

    pub fn note(&mut self, league: i64, team: i64, player: i64, on: bool, by: i64) {
        if team >= 0 {
            self.clock += 1;
            self.moved.entry((league, team)).or_default().insert(player, (on, by, self.clock));
        }
    }

    /// The moves others made on `team` since `who` last read its roster: (player, on the team).
    fn unseen(&self, league: i64, team: i64, who: i64) -> Vec<(i64, bool)> {
        let Some(&read) = self.read.get(&(league, team, who)) else { return Vec::new() };
        let mut out: Vec<(i64, bool)> = self.moved.get(&(league, team)).into_iter().flatten()
            .filter(|(_, m)| m.1 != who && m.2 > read).map(|(p, m)| (*p, m.0)).collect();
        out.sort_unstable();
        out
    }

    pub fn forget(&mut self, league: i64) {
        self.read.retain(|k, _| k.0 != league);
        self.moved.retain(|k, _| k.0 != league);
        self.left_off.retain(|k, _| k.0 != league);
    }
}

pub(super) fn listed(roster: &J) -> Vec<i64> {
    roster.g("playerID").as_arr().into_iter().flatten().filter_map(J::as_id).filter(|p| *p >= 0).collect()
}

/// A player off a roster: his place in each of its per-player lists goes, the ones behind him move up.
fn take_off(r: &mut J, player: i64) {
    let Some(ids) = r.g("playerID").as_arr() else { return };
    let (n, Some(at)) = (ids.len(), ids.iter().position(|p| eq_i(p, player))) else { return };
    let J::Obj(o) = r else { return };
    for (k, v) in o.iter_mut() {
        if let J::Arr(a) = v {
            if a.len() == n {
                let pad = if &**k == "playerID" { J::Int(-1) } else { a[n - 1].clone() };
                a.remove(at);
                a.push(pad);
            }
        }
    }
    count(r);
}

/// A player onto a roster's first free place; false when it is full.
pub(super) fn put_on(r: &mut J, player: i64, jersey: &J) -> bool {
    let Some(ids) = r.g("playerID").as_arr() else { return false };
    if ids.iter().any(|p| eq_i(p, player)) {
        return true;
    }
    let (n, Some(at)) = (ids.len(), ids.iter().position(|p| p.as_id().is_some_and(|p| p < 0))) else { return false };
    let J::Obj(o) = r else { return false };
    for (k, v) in o.iter_mut() {
        if let J::Arr(a) = v {
            if a.len() == n {
                a[at] = match &**k {
                    "playerID" => J::Int(player),
                    "jerseys" => jersey.clone(),
                    "rosterStatus" => J::Int(1),
                    _ => J::Int(0),
                };
            }
        }
    }
    count(r);
    true
}

/// The lists of players whose own records just moved them (player, from, to). The game posts a club's list first and
/// the player after it: one who leaves an AHL team, where `team/roster/update` may have put him, leaves its list, and one
/// called up from a list older than his send-down comes onto the club's.
pub(super) fn follow(db: &mut Inner, league: i64, moved: &[(i64, i64, i64, J)]) -> R<()> {
    if moved.is_empty() {
        return Ok(());
    }
    let (who, teams) = (db.who, db.docs(league, "teams")?);
    let farm = |team: i64| teams.iter().any(|t| team >= 0 && eq_i(t.g("ahlAffiliate"), team));
    let mut rosters: std::collections::HashMap<i64, J> = Default::default();
    for (player, from, to, jersey) in moved {
        let back = db.moves.left_off.remove(&(league, *player)) == Some((*to, who));
        for (team, on) in [(*from, false), (*to, true)] {
            if !(if on { back } else { farm(team) }) {
                continue;
            }
            let Some(t) = teams.iter().find(|t| eq_i(t.g("teamId"), team) && t.g("roster").has("playerID")) else { continue };
            if listed(t.g("roster")).contains(player) == on {
                continue;
            }
            let r = rosters.entry(team).or_insert_with(|| t.g("roster").clone());
            if on {
                put_on(r, *player, jersey);
            } else {
                take_off(r, *player);
            }
        }
    }
    let changed = teams.iter().filter_map(|t| Some(t.with("roster", rosters.remove(&t.g("teamId").as_id()?)?))).collect();
    db.put(league, "teams", changed)
}

fn count(r: &mut J) {
    if r.has("numPlayers") {
        let n = listed(r).len();
        r.set("numPlayers", J::from(n));
    }
}

/// A roster `r` posted for `team`, with the moves its poster had not seen. Outside an advance no save moves a player
/// between organisations, so one who is not on the stored list `was` but on another organisation's is left there.
pub(super) fn merge_unseen(db: &mut Inner, league: i64, team: i64, was: &[i64], r: &mut J) -> R<()> {
    let me = db.who;
    if r.g("playerID").as_arr().is_none() || advancing(db, league)? {
        return Ok(());
    }
    let posted = listed(r);
    let teams = db.docs(league, "teams")?;
    let org = teams.iter().find(|t| eq_i(t.g("ahlAffiliate"), team)).and_then(|t| t.g("teamId").as_id()).unwrap_or(team);
    for (player, on) in db.moves.unseen(league, team, me) {
        if on == posted.contains(&player) {
            continue;
        }
        let Some(p) = db.doc(league, "players", &player.to_string())? else { continue };
        let b = rules::bio(&p)?;
        if !on {
            // the move off may be one an undone advance made: he is on the team again
            if was.contains(&player) && eq_i(b.g("teamID"), team) {
                continue;
            }
            take_off(r, player);
            if eq_i(b.g("proTeamID"), org) {
                db.moves.left_off.insert((league, player), (team, me));
            }
        } else if eq_i(b.g("teamID"), team) && !put_on(r, player, b.gd("jersey", &J::Int(0))) {
            continue;
        }
        info!("gmc: league {league} team {team}: roster from {me} is older than player {player}'s move, kept");
    }
    for player in listed(r).into_iter().filter(|p| !was.contains(p)) {
        let Some(p) = db.doc(league, "players", &player.to_string())? else { continue };
        let Some(owner) = rules::bio(&p)?.g("proTeamID").as_id().filter(|o| *o >= 0 && *o != org) else { continue };
        let Some(t) = teams.iter().find(|t| eq_i(t.g("teamId"), owner)) else { continue };
        let farm = teams.iter().find(|x| json::eq(x.g("teamId"), t.g("ahlAffiliate")));
        if [Some(t), farm].into_iter().flatten().any(|x| listed(x.g("roster")).contains(&player)) {
            take_off(r, player);
            info!("gmc: league {league} team {team}: roster from {me} lists player {player} of team {owner}, left out");
        }
    }
    Ok(())
}
