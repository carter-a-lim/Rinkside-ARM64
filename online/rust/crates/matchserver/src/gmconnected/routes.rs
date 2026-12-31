//! gmconnected.py's endpoints (`GmConnected.route` and everything under it), in Python's order.

use super::json::{
    self, add, addi, eq, eq_i, eq_s, fail, hk, lt, max2, max_of, merged, sort_by_key, str_of, Fail, Key, Obj, Out, HK, J, R,
};
use super::rules::{self, bio, collection, doc_key, served_player, served_roster};
use super::store::{col, Inner, P};
use super::GmConnected;
use crate::{info, jobj, warn};
use regex::Regex;
use std::collections::{HashMap, HashSet};
use std::sync::{Arc, LazyLock};

pub(super) type Q = HashMap<String, String>;
pub(super) type A = R<(u16, Out)>;

macro_rules! re {
    ($p:literal) => {{
        static RE: LazyLock<Regex> = LazyLock::new(|| Regex::new($p).expect("pattern"));
        &*RE
    }};
}

const LEAGUE_LENGTHS: [i64; 5] = [1, 2, 3, 4, 0];
const MAX_LEAGUES_EACH: usize = 10;
const MAX_LEAGUE_NAME: usize = 64;
const SEASON_FIRST_MONTH: i64 = 7;
const TEAM_STATS_KEY: i64 = 150;
const TEAM_STATS_SEASON: i64 = 6;
const TOP_FREE_AGENTS: usize = 20;
/// What a game before the 2026-12 client fix reads of `player/<id>/info`.
const PLAYER_BUFFER: usize = 5120;
const NO_PLAYER: i64 = 65535;
const ENTRY_LEVEL_SEASONS: i64 = 3;
const DRAFT_GOALIES: i64 = 1;
const ORG_GOALIES: i64 = 5;
// The waiver the game posts at the end of a tick (waiver/add) is of the type the game's own processtick lists.
use super::mailbox::{self, MailDelete, TradeDelete, NO_MEMBER, RFA_OFFER, TRADE_ACCEPTED, TRADE_COMMISH_REJECT, TRADE_DONE, TRADE_REQUEST, WAIVER_CLAIM, WAIVER_REQUEST};
const OVERALLS: [&str; 2] = ["p_overall", "g_overall"];
const GAME_RESULT: &[(&str, &str)] = &[("gameid", "gameId"), ("engoalsaway", "engaway"), ("engoalshome", "enghome"),
    ("penaltycountaway", "penaway"), ("penaltycounthome", "penhome"), ("penaltyminuteaway", "penminaway"),
    ("penaltyminutehome", "penminhome"), ("ppchancesaway", "ppcaway"), ("ppchanceshome", "pphome"), ("ppgoalsaway", "ppgaway"),
    ("ppgoalshome", "ppghome"), ("shgoalsaway", "shgaway"), ("shgoalshome", "shghome")];

pub(super) fn ok(out: impl Into<Out>) -> A {
    Ok((200, out.into()))
}
pub(super) fn empty() -> A {
    ok(Out::empty())
}
pub(super) fn err(status: u16, message: &str) -> A {
    Ok((status, Out::J(jobj! {"error" => message})))
}

/// `int(s)` of a path's digits
fn pint(s: &str) -> R<i64> {
    s.parse().map_err(|_| Fail(format!("int({s})")))
}

/// `int(q.get(k, default))`
fn qint(q: &Q, k: &str, default: i64) -> R<i64> {
    match q.get(k) {
        None => Ok(default),
        Some(v) => qint_str(v),
    }
}
fn qint_str(v: &str) -> R<i64> {
    match crate::py::int_str(v) {
        Some(i) => Ok(i.clamp(i64::MIN as i128, i64::MAX as i128) as i64),
        None => fail(format!("ValueError: int({v:?})")),
    }
}

/// `fullmatch(r"-?\d+", s)`
fn is_int(s: &str) -> bool {
    rules::all_digits(s.strip_prefix('-').unwrap_or(s))
}

/// What `for x in (v or [])` goes over: a list's items, a dict's keys, a string's characters.
fn iter_or_empty(v: &J) -> R<Vec<J>> {
    if !v.truthy() {
        return Ok(Vec::new());
    }
    Ok(match v {
        J::Arr(a) => (**a).clone(),
        J::Obj(o) => o.iter().map(|(k, _)| J::s(&**k)).collect(),
        J::Str(s) => s.chars().map(|c| J::s(c.to_string())).collect(),
        _ => return fail("TypeError: not iterable"),
    })
}

/// `v` moved out of a dict when it is a list
fn take_list(b: &mut J, k: &str) -> Option<Vec<J>> {
    if let J::Obj(o) = b {
        if let Some(v) = o.get_mut(k) {
            if let J::Arr(_) = v {
                if let J::Arr(a) = std::mem::replace(v, J::Null) {
                    return Some(*a);
                }
            }
        }
    }
    None
}

fn obj_of(v: &J) -> R<&Obj> {
    v.as_obj().ok_or_else(|| Fail("TypeError: not a dict".into()))
}

/// `dict(a, k=v)` of a record that must be a dict
fn with(a: &J, k: &str, v: J) -> R<J> {
    obj_of(a)?;
    Ok(a.with(k, v))
}

/// `{k: v for k, v in d.items() if k != skip}`
fn without(d: &J, skip: &str) -> J {
    rules::without(d, skip)
}

fn shared(v: Vec<J>) -> Vec<Arc<J>> {
    v.into_iter().map(Arc::new).collect()
}

/// A record as served: shared when unchanged
fn served(p: &Arc<J>) -> R<Out> {
    Ok(match served_player(p)? {
        Some(v) => Out::J(v),
        None => Out::Rec(p.clone()),
    })
}

/// `org_page`: one page of an organisation's players, by player id
fn org_page<T: AsRef<J>>(players: &[T], org: i64, q: &Q, out: impl Fn(&T) -> R<Out>) -> R<Out> {
    let mut mine: Vec<&T> = Vec::new();
    for x in players {
        if eq_i(bio(x.as_ref())?.gd("proTeamID", &J::Int(-1)), org) {
            mine.push(x);
        }
    }
    let mine = sort_by_key(mine, |x| Ok(vec![bio(x.as_ref())?.at("playerId")?.clone()]), false)?;
    let first = qint(q, "firstResult", 0)?;
    let count = qint(q, "maxResults", 100)?;
    let (a, b) = json::slice(mine.len(), first, Some(first.saturating_add(count)));
    Ok(Out::Arr(mine[a..b].iter().map(|x| out(x)).collect::<R<_>>()?))
}

impl GmConnected {
    pub(super) fn route(&self, p: &str, q: Q, mut b: J, me: i64, session: &str) -> A {
        if p == "protected/global/yeartunable" {
            return ok(jobj! {"values" => J::arr(LEAGUE_LENGTHS.iter().map(|v| J::Int(*v)).collect()), "defaultvalue" => 0});
        }
        if p == "protected/global/TemplateTeamMetaInfo" {
            return ok(Out::one("templateteammetadata", self.team_meta(me)?));
        }
        if p == "global/competition/list" {
            self.back_in_menus(me)?;
            let member_only = q.get("memberOnly").map(String::as_str) == Some("true");
            return ok(Out::one("competition", J::arr(self.leagues(me, member_only)?)));
        }
        if p == "protected/global/competition/add" {
            return match self.create(&b, me)? {
                Some(league) => ok(jobj! {"competitionId" => league}),
                None => err(403, "no more leagues"),
            };
        }
        let Some(m) = re!(r"^protected/competition/(\d+)/(.*)$").captures(p) else { return empty() };
        let league = pint(&m[1])?;
        let rest = m[2].to_string();
        if league == 0 {
            return self.template_route(&rest, &q, &b, me);
        }
        self.store.tx(|db| self.league_request(db, league, &rest, &q, &mut b, me, session))
    }

    fn template_route(&self, rest: &str, q: &Q, b: &J, me: i64) -> A {
        let tpl = self.template_for(me)?;
        if rest == "team/info" {
            let ids = rules::hks(iter_or_empty(b.dget("listTeamId")?)?.iter())?;
            let mut out = Vec::new();
            for t in tpl.at("teams")?.as_arr().into_iter().flat_map(|a| a.iter()) {
                if ids.is_empty() || ids.contains(&hk(t.at("teamId")?)?) {
                    out.push(without(t, "roster"));
                }
            }
            return ok(Out::one("teams", J::arr(out)));
        }
        if let Some(m) = re!(r"^team/(-?\d+)/players$").captures(rest) {
            let players: Vec<&J> = tpl.at("players")?.as_arr().map(|a| a.iter().collect()).unwrap_or_default();
            let page = org_page(&players, pint(&m[1])?, q, |p| Ok(Out::J(served_player(p)?.unwrap_or_else(|| (*p).clone()))))?;
            return ok(Out::Obj(vec![("players", page)]));
        }
        empty()
    }

    fn leagues(&self, me: i64, member_only: bool) -> R<Vec<J>> {
        self.store.tx(|db| {
            let sql = if member_only {
                "SELECT l.info FROM gmc_leagues l JOIN gmc_members m ON m.league = l.id WHERE m.persona = ? AND json_extract(m.doc, '$.role') IS NOT 'pending'"
            } else {
                "SELECT l.info FROM gmc_leagues l LEFT JOIN gmc_invites i ON i.league = l.id AND i.persona = ? ORDER BY i.at IS NULL, i.at DESC, l.id"
            };
            let rows: Vec<String> = db.conn.prepare_cached(sql)?.query_map([me], |r| r.get(0))?.collect::<Result<_, _>>()?;
            rows.iter().map(|r| Inner::parse(r)).collect()
        })
    }

    fn default_states(&self) -> R<Vec<((i64, i64), i64)>> {
        let mut states: Vec<((i64, i64), i64)> = rules::DEFAULT_STATES.to_vec();
        if eq_i(&self.nhl_teams()?, 32) {
            for (k, v) in rules::STATES_32 {
                match states.iter_mut().find(|(x, _)| x == k) {
                    Some(e) => e.1 = *v,
                    None => states.push((*k, *v)),
                }
            }
        }
        Ok(states)
    }

    /// `create`: a new league, its creator its commissioner; None when refused
    fn create(&self, b: &J, me: i64) -> R<Option<i64>> {
        let name = match b {
            J::Obj(_) => b.gd("name", &J::s("")).clone(),
            _ => J::Null,
        };
        let Some(name_s) = name.as_str().filter(|n| n.chars().count() <= MAX_LEAGUE_NAME) else {
            info!("gmc: league from {me} refused: its name is not a text of {MAX_LEAGUE_NAME} at most");
            return Ok(None);
        };
        let name_s = name_s.to_string();
        let custom = self.custom_template(me)?;
        let tpl = match &custom {
            Some(t) => t.clone(),
            None => self.template()?,
        };
        let states = self.default_states()?;
        let league = self.store.tx(|db| {
            let docs: Vec<String> = db.conn.prepare_cached("SELECT doc FROM gmc_members WHERE persona = ?")?.query_map([me], |r| r.get(0))?.collect::<Result<_, _>>()?;
            let mut mine = 0;
            for d in &docs {
                if eq_s(Inner::parse(d)?.g("role"), "commish") {
                    mine += 1;
                }
            }
            if mine >= MAX_LEAGUES_EACH {
                info!("gmc: league from {me} refused: already the commissioner of {mine}");
                return Ok(None);
            }
            let made = crate::py::now();
            db.exec("INSERT INTO gmc_leagues (info, settings, created, advanced) VALUES ('{}', '{}', ?, ?)", [made, made])?;
            let league = db.conn.last_insert_rowid();
            let base = b.g("settings");
            let settings = if base.truthy() { with(base, "competitionId", J::Int(league))? } else { jobj! {"competitionId" => league} };
            let info = jobj! {"name" => name_s.clone(), "creationDate" => chrono::Local::now().format("%Y-%m-%d").to_string(),
                "competitionId" => league, "mbrs" => 1, "teams" => tpl.gd("nhlTeams", &J::Int(30)).clone(), "season" => 0};
            db.exec("UPDATE gmc_leagues SET info = ?, settings = ? WHERE id = ?",
                rusqlite::params![json::dumps(&info, json::DEFAULT), json::dumps(&settings, json::DEFAULT), league])?;
            let member = jobj! {"competitionid" => league, "id" => 1, "teamid" => b.gd("teamid", &J::Int(0)).clone(), "personaid" => me,
                "countcpugamestarted" => 0, "countcpugameended" => 0, "counthumangamestarted" => 0, "counthumangameended" => 0,
                "role" => "commish"};
            db.exec("INSERT INTO gmc_members VALUES (?, ?, ?)", rusqlite::params![league, me, json::dumps(&member, json::DEFAULT)])?;
            fill_league(db, league, &tpl, &states)?;
            if custom.is_some() {
                // its rights are the roster's: the official template's repair is not for it
                mark(db, league, "ahlrights")?;
            }
            Ok(Some(league))
        })?;
        if let Some(l) = league {
            let from = match (&custom, self.custom_info(me)?) {
                (Some(_), Some(i)) => format!(" (custom roster {})", crate::py::repr_str(i["name"].as_str().unwrap_or(""))),
                _ => String::new(),
            };
            info!("gmc: league {l} {} created by {me}{from}", json::repr(&name));
        }
        Ok(league)
    }

    pub(super) fn restart(&self, teams: &J) -> R<Vec<i64>> {
        if !eq_i(teams, 32) {
            return Ok(Vec::new());
        }
        let tpl = self.template()?;
        let states = self.default_states()?;
        let done = self.store.tx(|db| {
            let leagues: Vec<(i64, String)> =
                db.conn.prepare("SELECT id, info FROM gmc_leagues")?.query_map([], |r| Ok((r.get(0)?, r.get(1)?)))?.collect::<Result<_, _>>()?;
            let mut done = Vec::new();
            for (league, info) in leagues {
                let info = Inner::parse(&info)?;
                if eq(info.gd("teams", &J::Int(30)), teams) {
                    continue;
                }
                let news: Vec<(String, String)> = db
                    .conn
                    .prepare("SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'newsItems'")?
                    .query_map([league], |r| Ok((r.get(0)?, r.get(1)?)))?
                    .collect::<Result<_, _>>()?;
                for table in ["gmc_states", "gmc_docs", "gmc_tick_docs", "gmc_tick_states", "gmc_tick_info", "gmc_fixes"] {
                    db.exec(&format!("DELETE FROM {table} WHERE league = ?"), [league])?;
                }
                fill_league(db, league, &tpl, &states)?;
                db.write_docs("gmc_docs", league, "newsItems", &news)?;
                let mut info = match info {
                    J::Obj(o) => J::obj(o.into_iter().filter(|(k, _)| !k.starts_with("tick")).collect::<Obj>()),
                    _ => return fail("AttributeError: info is not a dict"),
                };
                for (k, v) in [("tickStartYear", 2015), ("tickStartMonth", 8), ("tickStartDay", 25), ("tickEndYear", 2015),
                    ("tickEndMonth", 8), ("tickEndDay", 26)] {
                    info.set(k, J::Int(v));
                }
                info.set("teams", teams.clone());
                info.set("season", J::Int(0));
                let first = rules::game_day(&J::Int(2015), &J::Int(8), &J::Int(25))?;
                db.exec("INSERT OR REPLACE INTO gmc_states VALUES (?, 0, 0, ?)", [league, first])?;
                db.exec("UPDATE gmc_leagues SET info = ? WHERE id = ?", rusqlite::params![json::dumps(&info, json::DEFAULT), league])?;
                db.forget_league(league);
                done.push(league);
            }
            Ok(done)
        })?;
        if !done.is_empty() {
            warn!("gmc: {} leagues restarted with {} NHL teams: {done:?}", done.len(), str_of(teams));
        }
        Ok(done)
    }

    /// `team_meta`: Team Select's summary of each NHL team (the template the player's league would start from)
    fn team_meta(&self, me: i64) -> R<J> {
        let tpl = self.template_for(me)?;
        let mut by_team: HashMap<HK, Vec<&J>> = HashMap::new();
        for pl in tpl.at("players")?.as_arr().into_iter().flat_map(|a| a.iter()) {
            by_team.entry(hk(bio(pl)?.at("teamID")?)?).or_default().push(pl);
        }
        let all: Vec<&J> = tpl.at("teams")?.as_arr().map(|a| a.iter().collect()).unwrap_or_default();
        let mut teams: HashMap<HK, &J> = HashMap::new();
        for t in &all {
            teams.insert(hk(t.at("teamId")?)?, t);
        }
        let n = tpl.gd("nhlTeams", &J::Int(30)).as_id().ok_or_else(|| Fail("TypeError: slice".into()))?;
        let (a, z) = json::slice(all.len(), 0, Some(n));
        let mut out = Vec::new();
        for t in &all[a..z] {
            let aff = teams.get(&hk(t.gd("ahlAffiliate", &J::Int(-1)))?).copied();
            let none = Vec::new();
            let mine = by_team.get(&hk(t.at("teamId")?)?).unwrap_or(&none);
            let aff_players = match aff {
                Some(af) => by_team.get(&hk(af.at("teamId")?)?).unwrap_or(&none),
                None => &none,
            };
            out.push(rules::team_summary(t, mine, aff, aff_players)?);
        }
        Ok(J::arr(out))
    }

    // --- a league ------------------------------------------------------------------------------

    pub(super) fn league_route(&self, db: &mut Inner, league: i64, rest: &str, q: &Q, b: &mut J, me: i64) -> A {
        let Some((info_s, settings_s)) = db
            .conn
            .prepare_cached("SELECT info, settings FROM gmc_leagues WHERE id = ?")?
            .query_row([league], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)))
            .map(Some)
            .or_else(|e| if e == rusqlite::Error::QueryReturnedNoRows { Ok(None) } else { Err(e) })?
        else {
            return err(404, "no such league");
        };
        let role = match db.one_text("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, me])? {
            Some(d) => Inner::parse(&d)?.g("role").clone(),
            None => J::Null,
        };
        let pending_or_none = role.is_null() || eq_s(&role, "pending");
        if pending_or_none && rules::writes(rest, b) && !re!(r"^member/-?\d+/join$").is_match(rest) {
            info!("gmc: league {league} {rest} from {me} refused: not a member");
            return err(403, "not a member of this league");
        }
        let commish = eq_s(&role, "commish");
        if !pending_or_none && note_seen(db, league, me)? && commish {
            super::voting::commissioner_back(db, league)?;
        }
        if !commish && commish_only(db, league, rest, me)? {
            info!("gmc: league {league} {rest} from {me} refused: not its commissioner");
            return err(403, "commissioner only");
        }
        fix_years(db, league)?;
        self.fix_ahl_rights(db, league)?;
        fix_free_agents(db, league)?;
        fix_free_agent_kinds(db, league)?;
        fix_released_free_agents(db, league)?;
        fix_draftable(db, league)?;
        fix_junior_teams(db, league)?;
        let mut info = Inner::parse(&info_s)?;
        let expanded = eq_i(info.g("teams"), 32);
        super::repair::league(db, league, expanded)?;
        let mut settings = Inner::parse(&settings_s)?;
        if let Some(day) = today(db, league, &info)?.int_like() {
            super::repair::injuries(db, league, day)?;
        }
        if rest == "info" {
            return ok(Out::one("competition", info));
        }
        if rest == "update" {
            for (k, v) in obj_of(b)?.iter() {
                if &**k != "competitionId" {
                    info.set(k, v.clone());
                }
            }
            db.exec("UPDATE gmc_leagues SET info = ? WHERE id = ?", rusqlite::params![json::dumps(&info, json::DEFAULT), league])?;
            set_today(db, league, &info)?;
            return empty();
        }
        if rest == "settings/info" {
            return ok(settings);
        }
        if rest == "settings/update" {
            let s = b.dget("settings")?;
            let upd = if s.truthy() { s } else { &*b };
            for (k, v) in obj_of(upd)?.iter() {
                settings.set(k, v.clone());
            }
            db.exec("UPDATE gmc_leagues SET settings = ? WHERE id = ?", rusqlite::params![json::dumps(&settings, json::DEFAULT), league])?;
            return empty();
        }
        if rest == "creationcomplete" {
            return empty();
        }
        if rest == "team/roster/update" || rest == "team/roster/org/update" || (re!(r"^team/\d+/roster(/update)?$").is_match(rest) && b.truthy()) {
            return roster_update(db, league, b);
        }
        if rest == "team/roster" {
            let ids = iter_or_empty(b.dget("listTeamId")?)?;
            let teams = keyed_by(&db.docs(league, "teams")?, "teamId")?;
            let (hurt, where_) = (injured(db, league)?, positions(db, league)?);
            let mut out = Vec::new();
            for i in &ids {
                if let Some(id) = i.as_id() {
                    db.moves.read(league, id, me);
                }
                if let Some(t) = teams.get(&hk(i)?) {
                    if let Some(r) = t.get("roster") {
                        out.push(served_roster(r, &hurt, &where_)?);
                    }
                }
            }
            return ok(Out::one("rosters", J::arr(out)));
        }
        if let Some(m) = re!(r"^team/(\d+)/roster$").captures(rest) {
            let want = pint(&m[1])?;
            let mut team = None;
            db.moves.read(league, want, me);
            for t in db.docs(league, "teams")? {
                if eq_i(t.at("teamId")?, want) {
                    team = Some(t);
                    break;
                }
            }
            let roster = team.as_ref().and_then(|t| t.get("roster").cloned()).unwrap_or_else(J::empty);
            return ok(served_roster(&roster, &injured(db, league)?, &positions(db, league)?)?);
        }
        if rest == "teamstrategy/list" {
            let ids = rules::hks(iter_or_empty(b.dget("listTeamId")?)?.iter())?;
            let mut out = Vec::new();
            for st in db.docs(league, "strategies")? {
                if ids.is_empty() || ids.contains(&hk(st.at("teamId")?)?) {
                    // A Build an AI File upload also stores that screen's own fields; listed, they make the game
                    // fail to read the reply, so no game with that team can start.
                    let st = ["name", "iscustomstrategyvalid", "iscpugameAllowed"].iter().fold((*st).clone(), |d, k| without(&d, k));
                    out.push(with(&st, "competitionId", J::Int(league))?);
                }
            }
            return ok(Out::one("teamstrategy", J::arr(out)));
        }
        if rest == "arena/info" {
            let mut ids = b.dget("arenaIds")?.clone();
            if ids.is_null() {
                if let Some(a) = q.get("arenaId") {
                    ids = J::arr(vec![J::Int(qint_str(a)?)]);
                }
            }
            let arenas = keyed_by(&db.docs(league, "arenas")?, "arenaid")?;
            if let Some(a) = q.get("arenaId") {
                return ok(match arenas.get(&HK::I(qint_str(a)?)) {
                    Some(r) => Out::Rec(r.clone()),
                    None => Out::empty(),
                });
            }
            let keys: Vec<HK> = if ids.truthy() { iter_or_empty(&ids)?.iter().map(hk).collect::<R<_>>()? } else { arenas.keys().cloned().collect() };
            let out = keys.iter().filter_map(|k| arenas.get(k)).map(|r| Out::Rec(r.clone())).collect();
            return ok(Out::Obj(vec![("arenas", Out::Arr(out))]));
        }
        if let Some(r) = rest.strip_prefix("schedule/") {
            return self.schedule_route(db, league, r, q, b);
        }
        if rest == "states/list" {
            let want = iter_or_empty(b.dget("states")?)?;
            let mut out = Vec::new();
            if !want.is_empty() {
                let mut st = db.conn.prepare_cached("SELECT value FROM gmc_states WHERE league = ? AND type = ? AND tier = ?")?;
                for s in &want {
                    let (t, r) = (s.dget("type")?, s.dget("tier")?);
                    let mut rows = st.query(rusqlite::params![league, P(t), P(r)])?;
                    if let Some(row) = rows.next()? {
                        out.push(J::obj(vec![("value".into(), col(row.get_ref(0)?)), ("type".into(), t.clone()), ("tier".into(), r.clone())]));
                    }
                }
            } else {
                let mut st = db.conn.prepare_cached("SELECT type, tier, value FROM gmc_states WHERE league = ?")?;
                let mut rows = st.query([league])?;
                while let Some(row) = rows.next()? {
                    out.push(J::obj(vec![("value".into(), col(row.get_ref(2)?)), ("type".into(), col(row.get_ref(0)?)),
                        ("tier".into(), col(row.get_ref(1)?))]));
                }
            }
            return ok(Out::one("states", J::arr(out)));
        }
        if rest == "states/update" {
            let states = iter_or_empty(b.dget("states")?)?;
            let mut st = db.conn.prepare_cached("INSERT OR REPLACE INTO gmc_states VALUES (?, ?, ?, ?)")?;
            for s in &states {
                st.execute(rusqlite::params![league, P(s.dget("type")?), P(s.dget("tier")?), P(s.gd("value", &J::Int(0)))])?;
            }
            return empty();
        }
        if rest.starts_with("member/") {
            return member_route(db, league, rest, q, b, me, &mut info);
        }
        if rest == "team/info" {
            let ids = rules::hks(iter_or_empty(b.dget("listTeamId")?)?.iter())?;
            let mut teams = Vec::new();
            for t in db.docs(league, "teams")? {
                if ids.is_empty() || ids.contains(&hk(t.g("teamId"))?) {
                    obj_of(&t)?;
                    teams.push(without(&t, "roster"));
                }
            }
            let teams = sort_by_key(teams, |t| Ok(vec![t.at("teamId")?.clone()]), false)?;
            return ok(Out::one("teams", J::arr(teams)));
        }
        // "Enable CPU and Sim Games vs. Your Team": the game reads the setting before it flips it, and gives up
        // (the menu just closes) when the reply has no record.
        if let Some(m) = re!(r"^team/(\d+)/teamsettings/(info|update)$").captures(rest) {
            let team = pint(&m[1])?;
            if &m[2] == "update" {
                let runs = members(db, league)?.iter().any(|x| eq_i(x.g("personaid"), me)
                    && (eq_i(x.g("teamid"), team) || eq_s(x.g("role"), "commish")));
                if !runs {
                    return err(403, "not this team's GM");
                }
                let allowed = b.g("iscpugameAllowed").truthy();
                db.put(league, "teamsettings", vec![jobj! {"competitionId" => league, "teamId" => team,
                    "iscpugameAllowed" => J::Bool(allowed)}])?;
                info!("gmc: league {league}: team {team} CPU games {}", if allowed { "allowed" } else { "off" });
                return empty();
            }
            let allowed = db.doc(league, "teamsettings", &m[1])?.is_some_and(|d| d.g("iscpugameAllowed").truthy());
            return ok(Out::J(jobj! {"competitionId" => league, "teamId" => team, "iscpugameAllowed" => J::Bool(allowed)}));
        }
        // "Build an AI File": the team's strategy. The game loads the screen from teambyaisettings/info and saves
        // it from teambyaisettings/update (the same fields teamstrategy/list serves, stored in `strategies`);
        // unanswered, the upload was never stored nor served and the screen opened on defaults every time.
        if let Some(m) = re!(r"^team/(\d+)/teambyaisettings/(info|update)$").captures(rest) {
            let team = pint(&m[1])?;
            if &m[2] == "update" {
                let runs = members(db, league)?.iter().any(|x| eq_i(x.g("personaid"), me)
                    && (eq_i(x.g("teamid"), team) || eq_s(x.g("role"), "commish")));
                if !runs {
                    return err(403, "not this team's GM");
                }
                let rec = if b.as_obj().is_some() {
                    b.with("teamId", J::Int(team)).with("competitionId", J::Int(league))
                } else {
                    jobj! {"teamId" => J::Int(team), "competitionId" => J::Int(league)}
                };
                db.put(league, "strategies", vec![rec])?;
                info!("gmc: league {league}: team {team} saved its Build Your AI strategy");
                return empty();
            }
            let saved = db.doc(league, "strategies", &m[1])?;
            return ok(match saved {
                Some(d) if d.truthy() => Out::J(with(&d, "competitionId", J::Int(league))?),
                _ => Out::empty(),
            });
        }
        if let (Some(m), J::Obj(bo)) = (re!(r"^team/(\d+)/update$").captures(rest), &*b) {
            if let Some(team) = db.doc(league, "teams", &m[1])? {
                let mut t = (*team).clone();
                for (k, v) in bo.iter() {
                    if v.int_like().is_some() && team.has(k) && &**k != "teamId" {
                        t.set(k, v.clone());
                    }
                }
                db.put(league, "teams", vec![t])?;
            }
            return empty();
        }
        if let Some(m) = re!(r"^team/(-?\d+)/players$").captures(rest) {
            let players = db.docs(league, "players")?;
            return ok(Out::Obj(vec![("players", org_page(&players, pint(&m[1])?, q, served)?)]));
        }
        // the game's own end-of-tick request for its injuries: it was unanswered, and nothing healed them
        if rest == "injury/update" {
            if let Some(day) = today(db, league, &info)?.int_like() {
                super::injuries::heal(db, league, day)?;
            }
            return empty();
        }
        if rest.starts_with("player/") {
            return player_route(db, league, rest, q, b);
        }
        if rest.starts_with("stats/") || rest.contains("/boxscore/") {
            return stats_route(db, league, rest, q, b);
        }
        if rest.starts_with("trades/") || rest.starts_with("waiver/") || rest == "rfaoffer/add" || rest.ends_with("/processtick") {
            return trade_route(db, league, rest, q, b, me);
        }
        if rest.starts_with("awards/") {
            return awards_route(db, league, rest, q, b);
        }
        // the hub's Top Free Agents: names and overalls only, read into 10 KB
        if rest == "freeagent/topranked/list" {
            let mut best = Vec::new();
            for p in db.docs(league, "players")? {
                let b = bio(&p)?;
                if eq_i(b.g("contStatus"), rules::UNSIGNED) && lt(b.gd("teamID", &J::Int(-1)), &J::Int(0))? && rules::signable(b) {
                    best.push(p);
                }
            }
            let best = rules::by_overall(best)?.iter().take(TOP_FREE_AGENTS).map(|p| {
                let b = bio(p)?;
                Ok(jobj! {"firstname" => b.gd("firstname", &J::s("")).clone(), "lastname" => b.gd("lastname", &J::s("")).clone(),
                    "overallRtg" => rules::overall(p)?})
            }).collect::<R<_>>()?;
            return ok(Out::one("freeagents", J::arr(best)));
        }
        if rest == "fa/list" {
            return ok(Out::Obj(vec![("players", free_agents(db, league, q)?)]));
        }
        if rest == "fa/resign/list" {
            return ok(Out::Obj(vec![("players", players_page(db, league, q, |b| Ok(rules::contract_year(b)))?)]));
        }
        if let Some(m) = re!(r"^mailboxitem/(-?\d+)/delete$").captures(rest) {
            let id = pint(&m[1])?;
            let item = db.docs(league, "mailBoxItem")?.into_iter().find(|d| eq_i(d.g("mailBoxItemId"), id));
            if let Some(item) = item {
                match mailbox::trade_delete(db, league, &item, me, commish)? {
                    Some(TradeDelete::Refuse) => {
                        info!("gmc: league {league} mail {id} delete from {me} refused: not its trade");
                        return err(403, "not your trade");
                    }
                    Some(TradeDelete::Keep) => return empty(),
                    Some(TradeDelete::CommishReject) => {
                        // the commissioner turns the accepted trade down: the advance never carries it out, and
                        // its two GMs get the game's own commissioner-reject mail
                        let no = with(&with(&item, "mailBoxItemType", J::s(TRADE_COMMISH_REJECT))?, "status", J::s("unread"))?;
                        replace_mail(db, league, no)?;
                        info!("gmc: league {league} trade {id} turned down by the commissioner {me}");
                        return empty();
                    }
                    Some(TradeDelete::Delete) => {}
                    None => match mailbox::mail_delete(db, league, &item, me, commish)? {
                        MailDelete::Refuse => {
                            info!("gmc: league {league} mail {id} delete from {me} refused: not his mail");
                            return err(403, "not your mail");
                        }
                        MailDelete::Hide => {
                            db.exec("INSERT OR IGNORE INTO gmc_mail_hidden VALUES (?, ?, ?)", [league, id, me])?;
                            return empty();
                        }
                        MailDelete::Delete => {}
                    },
                }
            }
            if let Some(mail) = join_request(db, league, id)? {
                if !commish {
                    return err(403, "commissioner only");
                }
                let who = mail.g("senderId").as_id().unwrap_or(-1);
                let pending = db.one_text("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, who])?;
                if pending.is_some_and(|d| d.contains("\"pending\"")) {
                    db.exec("DELETE FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, who])?;
                    info!("gmc: league {league}: {me} declined {who}");
                }
            }
            // an offer sheet the advance settled is no longer the GM's to match
            let settled = db.docs(league, "mailBoxItem")?.into_iter().find(|d| eq_i(d.g("mailBoxItemId"), id) && mailbox::for_advance(d));
            let gone: Vec<String> =
                db.doc_map(league, "mailBoxItem")?.iter().filter(|(_, d)| eq_i(d.g("mailBoxItemId"), id)
                    || settled.as_ref().is_some_and(|s| eq_s(d.g("mailBoxItemType"), RFA_OFFER) && eq(d.g("metaData"), s.g("metaData")))).map(|(k, _)| k.to_string()).collect();
            db.delete_keys(league, "mailBoxItem", &gone)?;
            db.exec("DELETE FROM gmc_mail_hidden WHERE league = ? AND mail = ?", [league, id])?;
            db.exec("DELETE FROM gmc_votes WHERE league = ? AND mail = ?", [league, id])?;
            return empty();
        }
        if rest == "voting/becomecommissioner" {
            return super::voting::ask(db, league, me);
        }
        if let Some(m) = re!(r"^voting/(-?\d+)/approvecommissioner$").captures(rest) {
            return super::voting::approve(db, league, pint(&m[1])?, me);
        }
        // Leave League by the only member: the game leaves to the menu, and the league goes with him.
        if rest == "delete" {
            if members(db, league)?.iter().any(|m| !eq_s(m.g("role"), "pending") && !eq_i(m.g("personaid"), me)) {
                info!("gmc: league {league} delete from {me} refused: it has other members");
                return err(403, "not the last member");
            }
            db.drop_league(league)?;
            info!("gmc: league {league} deleted: {me} was its last member");
            return empty();
        }
        collection_route(db, league, rest, q, b, me, commish, expanded)
    }

    /// `fix_ahl_rights`: lost NHL rights restored where it is provably safe, once
    fn fix_ahl_rights(&self, db: &mut Inner, league: i64) -> R<()> {
        if fixed(db, league, "ahlrights")? {
            return Ok(());
        }
        let tpl = self.template()?;
        if !tpl.g("ahlRights").truthy() || db.exists("SELECT 1 FROM gmc_tick_info WHERE league = ?", [league])? {
            return Ok(());
        }
        let info = Inner::parse(&db.one_text("SELECT info FROM gmc_leagues WHERE id = ?", [league])?.ok_or_else(|| Fail("no league".into()))?)?;
        let fields = ["contCurrVal", "contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way", "contNeedsEntryLevel",
            "contMultiYear", "contStatus"];
        let m1 = J::Int(-1);
        let mut by_world: HashMap<HK, Vec<&J>> = HashMap::new();
        for p in iter_ref(tpl.g("players"))? {
            let b = bio(p)?;
            let w = b.gd("worldPlayerID", &m1);
            if !lt(w, &J::Int(0))? {
                by_world.entry(hk(w)?).or_default().push(b);
            }
        }
        let teams = keyed_by(&db.docs(league, "teams")?, "teamId")?;
        let pool = rules::hks(db.docs(league, "freeagent")?.iter().map(|r| r.g("playerId")))?;
        let nhl = tpl.gd("nhlTeams", &J::Int(30)).clone();
        let (mut fixed_players, mut skipped) = (Vec::new(), 0);
        for p in db.docs(league, "players")? {
            let b = bio(&p)?;
            let found = by_world.get(&hk(b.g("worldPlayerID"))?).map(Vec::as_slice).unwrap_or(&[]);
            if !eq_i(b.g("proTeamID"), -1) || found.len() != 1 {
                continue;
            }
            let source = found[0];
            let parent = source.gd("proTeamID", &m1).clone();
            let club = b.gd("teamID", &m1);
            if lt(&parent, &J::Int(0))? || !lt(&parent, &nhl)? {
                continue;
            }
            let aff = teams.get(&hk(&parent)?).map(|t| t.gd("ahlAffiliate", &J::Int(-2)).clone()).unwrap_or(J::Int(-2));
            let own = [source.gd("teamID", &m1).clone(), parent.clone(), aff];
            let unsafe_ = !eq_i(info.g("season"), 0)
                || pool.contains(&hk(b.g("playerId"))?)
                || !(eq_i(b.g("contStatus"), 0) || eq_i(b.g("contStatus"), 1))
                || fields.iter().any(|f| !b.has(f) || !source.has(f) || !eq(b.g(f), source.g(f)))
                || !own.iter().any(|o| eq(o, club));
            if unsafe_ {
                skipped += 1;
                continue;
            }
            let mut nb = b.clone();
            for f in fields {
                nb.set(f, source.g(f).clone());
            }
            nb.set("proTeamID", parent);
            fixed_players.push(p.with("bio", nb));
        }
        let n = fixed_players.len();
        db.put(league, "players", fixed_players)?;
        mark(db, league, "ahlrights")?;
        info!("gmc: league {league}: NHL rights restored for {n} players, {skipped} left unchanged by safety guards");
        Ok(())
    }

    // --- the schedule ------------------------------------------------------------------------------

    fn make_schedule(&self, db: &mut Inner, league: i64, year: i64) -> R<()> {
        clear_schedule(db, league)?;
        let tpl = self.template()?;
        let mut games = Vec::new();
        for (n, g) in iter_ref(tpl.g("schedule"))?.into_iter().enumerate() {
            let y = if !lt(g.at("month")?, &J::Int(SEASON_FIRST_MONTH))? { year } else { year + 1 };
            let mut g = with(g, "year", J::Int(y))?;
            g.set("status", J::Int(0));
            g.set("competitionId", J::Int(league));
            g.set("gameId", J::from(n));
            games.push(g);
        }
        let count = games.len();
        put_games(db, league, games)?;
        info!("gmc: league {league} schedule for {year}: {count} games");
        Ok(())
    }

    fn schedule_route(&self, db: &mut Inner, league: i64, rest: &str, q: &Q, b: &J) -> A {
        if rest == "list" {
            let mut games = sorted_games(db, league)?;
            if games.is_empty() && q.contains_key("startYear") {
                self.make_schedule(db, league, qint(q, "startYear", 0)?)?;
                games = sorted_games(db, league)?;
            }
            if q.contains_key("startYear") {
                let lo = [qint(q, "startYear", 0)?, qint(q, "startMonth", 0)?, qint(q, "startDay", 0)?].map(J::Int);
                let hi = [qint(q, "endYear", 9999)?, qint(q, "endMonth", 11)?, qint(q, "endDay", 31)?].map(J::Int);
                let mut kept = Vec::new();
                for g in games {
                    let d = [g.at("year")?.clone(), g.at("month")?.clone(), g.at("day")?.clone()];
                    if json::cmp_seq(&lo, &d)?.is_le() && json::cmp_seq(&d, &hi)?.is_le() {
                        kept.push(g);
                    }
                }
                games = kept;
            }
            return ok(Out::Obj(vec![("schedule", Out::recs(games))]));
        }
        if let Some(m) = re!(r"^gen/year/(\d+)$").captures(rest) {
            self.make_schedule(db, league, pint(&m[1])?)?;
            return empty();
        }
        if rest == "delete" {
            clear_schedule(db, league)?;
            return empty();
        }
        if let Some(m) = re!(r"^update/game/(\d+)/status/(\d+)$").captures(rest) {
            let row = db.one_text("SELECT doc FROM gmc_docs WHERE league = ? AND coll = 'schedule' AND key = ?", rusqlite::params![league, &m[1]])?;
            if let Some(row) = row {
                let g = with(&Inner::parse(&row)?, "status", J::Int(pint(&m[2])?))?;
                put_games(db, league, vec![g])?;
            }
            return empty();
        }
        if rest.starts_with("add/game") || rest == "update/game" {
            let items: Vec<J> = match b.get("schedule") {
                Some(J::Arr(a)) if b.as_obj().is_some() => (**a).clone(),
                _ if b.as_obj().is_some() && b.truthy() => vec![b.clone()],
                _ => Vec::new(),
            };
            let adding = rest.starts_with("add/game");
            let current = db.docs(league, "schedule")?;
            let mut known: HashSet<HK> = HashSet::new();
            let mut known_vals: Vec<J> = Vec::new();
            for g in &current {
                let id = g.at("gameId")?;
                if known.insert(hk(id)?) {
                    known_vals.push(id.clone());
                }
            }
            let mut same: HashMap<Vec<HK>, J> = HashMap::new();
            for g in &current {
                same.insert(rules::game_slot(g)?, g.at("gameId")?.clone());
            }
            let mut nxt = addi(&max_of(known_vals.iter(), J::Int(-1))?, 1)?;
            let mut out = Vec::new();
            for g in items {
                // As a season starts the game updates one it no longer has: teams -16 and -16, gameId 0, the rest stale
                // memory. Stored, it took the place of the new season's first game.
                if !adding && (lt(g.gd("homeTeamId", &J::Int(0)), &J::Int(0))? || lt(g.gd("awayTeamId", &J::Int(0)), &J::Int(0))?) {
                    info!("gmc: league {league} schedule/{rest}: a game without teams, not stored");
                    continue;
                }
                let mut g = with(&g, "competitionId", J::Int(league))?;
                if adding {
                    let slot = rules::game_slot(&g)?;
                    if let Some(id) = same.get(&slot) {
                        g.set("gameId", id.clone());
                    } else {
                        let id = g.g("gameId");
                        let fresh = id.is_null() || lt(g.gd("gameId", &J::Int(-1)), &J::Int(0))? || known.contains(&hk(id)?);
                        if fresh {
                            g.set("gameId", nxt.clone());
                            nxt = addi(&nxt, 1)?;
                        }
                    }
                    let id = g.at("gameId")?.clone();
                    if !lt(&id, &nxt)? {
                        nxt = addi(&id, 1)?; // the first game onto an empty schedule keeps its id 0
                    }
                    known.insert(hk(&id)?);
                    same.insert(rules::game_slot(&g)?, id);
                }
                out.push(g);
            }
            let echo = adding.then(|| out.clone());
            put_games(db, league, out)?;
            return match echo {
                Some(o) => ok(Out::one("schedule", J::arr(o))),
                None => empty(),
            };
        }
        info!("gmc: unhandled schedule/{rest} {q:?}");
        empty()
    }
}

/// what `for x in v` goes over, by reference, for a list (else nothing; TypeError for a number)
fn iter_ref(v: &J) -> R<Vec<&J>> {
    match v {
        J::Arr(a) => Ok(a.iter().collect()),
        J::Null | J::Obj(_) | J::Str(_) => Ok(Vec::new()),
        _ => fail("TypeError: not iterable"),
    }
}

/// `{t[field]: t for t in records}`
fn keyed_by(records: &[Arc<J>], field: &str) -> R<indexmap::IndexMap<HK, Arc<J>>> {
    let mut out = indexmap::IndexMap::new();
    for r in records {
        out.insert(hk(r.at(field)?)?, r.clone());
    }
    Ok(out)
}

fn fixed(db: &Inner, league: i64, name: &str) -> R<bool> {
    db.exists("SELECT 1 FROM gmc_fixes WHERE league = ? AND name = ?", rusqlite::params![league, name])
}

fn mark(db: &Inner, league: i64, name: &str) -> R<()> {
    db.exec("INSERT OR IGNORE INTO gmc_fixes VALUES (?, ?)", rusqlite::params![league, name])?;
    Ok(())
}

/// `fill_league`: a league's states and records as the template starts them
fn fill_league(db: &mut Inner, league: i64, tpl: &J, states: &[((i64, i64), i64)]) -> R<()> {
    {
        let mut st = db.conn.prepare_cached("INSERT OR REPLACE INTO gmc_states VALUES (?, ?, ?, ?)")?;
        for ((t, tier), v) in states {
            st.execute(rusqlite::params![league, t, tier, v])?;
        }
    }
    for (name, records) in tpl.as_obj().into_iter().flat_map(|o| o.iter()) {
        let J::Arr(records) = records else { continue };
        if &**name == "schedule" {
            continue;
        }
        let coll = rules::template_collection(name);
        let mut rows = Vec::with_capacity(records.len());
        for (i, d) in records.iter().enumerate() {
            rows.push((doc_key(coll, d, i as i64)?, json::dumps(d, json::STORED)));
        }
        db.write_docs("gmc_docs", league, coll, &rows)?;
        db.forget(league, coll);
    }
    mark(db, league, "years")
}

fn set_today(db: &Inner, league: i64, info: &J) -> R<()> {
    if !info.has("tickStartYear") {
        return Ok(());
    }
    let today = rules::game_day(info.at("tickStartYear")?, info.at("tickStartMonth")?, info.at("tickStartDay")?)?;
    db.exec("INSERT OR REPLACE INTO gmc_states VALUES (?, 0, 0, ?)", [league, today])?;
    Ok(())
}

pub(super) fn today(db: &Inner, league: i64, info: &J) -> R<J> {
    let v: Option<J> = {
        let mut st = db.conn.prepare_cached("SELECT value FROM gmc_states WHERE league = ? AND type = 0 AND tier = 0")?;
        let mut rows = st.query([league])?;
        match rows.next()? {
            Some(r) => Some(col(r.get_ref(0)?)),
            None => None,
        }
    };
    if let Some(v) = v.filter(|v| lt(&J::Int(0), v).unwrap_or(false)) {
        return Ok(v);
    }
    if info.has("tickStartYear") {
        return Ok(J::Int(rules::game_day(info.at("tickStartYear")?, info.at("tickStartMonth")?, info.at("tickStartDay")?)?));
    }
    Ok(J::Null)
}

/// the GM's (or the advance's) rosters: {"teamIds": [...], "rosters": [...]} or one roster
fn roster_update(db: &mut Inner, league: i64, b: &J) -> A {
    let rosters: Vec<J> = match b.dget("rosters")? {
        J::Arr(a) => (**a).clone(),
        _ => vec![b.clone()],
    };
    let ids = iter_or_empty(b.dget("teamIds")?)?;
    let teams = keyed_by(&db.docs(league, "teams")?, "teamId")?;
    let mut changed = Vec::new();
    for (i, roster) in rosters.iter().enumerate() {
        let team = match ids.get(i) {
            Some(t) => t.clone(),
            None => roster.dget("teamId")?.clone(),
        };
        let Some(t) = teams.get(&hk(&team)?) else { continue };
        let Some(ro) = roster.as_obj() else { continue };
        if ro.iter().any(|(k, _)| &**k == "teamId") {
            return fail("TypeError: dict() got multiple values for keyword argument 'teamId'");
        }
        let base = t.gd("roster", &J::Null);
        let mut r = merged(base, &Obj::from(vec![(Key::from("teamId"), team.clone())]))?;
        for (k, v) in ro.iter() {
            r.set(k, v.clone());
        }
        if let Some(id) = team.as_id() {
            let was = super::advance::listed(base);
            super::advance::merge_unseen(db, league, id, &was, &mut r)?;
            if super::advance::advancing(db, league)? {
                if !super::mailbox::gms_of(&members(db, league)?, id).is_empty() {
                    super::lines::keep(base, &mut r, &positions(db, league)?);
                }
            } else if base.has("playerID") {
                super::lines::finish_swap(&served_roster(base, &injured(db, league)?, &positions(db, league)?)?, &mut r);
            }
            let (is, who) = (super::advance::listed(&r), db.who);
            for p in is.iter().filter(|p| !was.contains(p)) {
                db.moves.note(league, id, *p, true, who);
            }
            for p in was.iter().filter(|p| !is.contains(p)) {
                db.moves.note(league, id, *p, false, who);
            }
            db.moves.read(league, id, who);
        }
        changed.push(with(t, "roster", r)?);
    }
    db.put(league, "teams", changed.clone())?;
    // a player sent down shows on his AHL team when the game did not post that team's roster itself
    let mut farms: HashMap<i64, J> = HashMap::new();
    for (player, farm, jersey) in super::repair::send_down_unlisted(db, league, &changed)? {
        if changed.iter().any(|t| eq_i(t.g("teamId"), farm)) {
            continue;
        }
        let Some(t) = teams.get(&HK::I(farm)).filter(|t| t.g("roster").has("playerID")) else { continue };
        let r = farms.entry(farm).or_insert_with(|| t.gd("roster", &J::Null).clone());
        if super::advance::put_on(r, player, &jersey) {
            let who = db.who;
            db.moves.note(league, farm, player, true, who);
        }
    }
    let farms = farms.into_iter().filter_map(|(farm, r)| teams.get(&HK::I(farm)).map(|t| with(t, "roster", r))).collect::<R<_>>()?;
    db.put(league, "teams", farms)?;
    empty()
}

/// `injured`: the league's players who cannot play now
fn injured(db: &mut Inner, league: i64) -> R<HashSet<i64>> {
    let mut out = HashSet::new();
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        if lt(&J::Int(0), b.gd("injuryDaysLeft", &J::Int(0)))? && !b.g("isInjuryPlayable").truthy() {
            if let Some(id) = b.at("playerId")?.as_id() {
                out.insert(id);
            }
        }
    }
    Ok(out)
}

/// `positions`: each player's bio position
fn positions(db: &mut Inner, league: i64) -> R<HashMap<i64, Option<i64>>> {
    let mut out = HashMap::new();
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        if let Some(id) = b.at("playerId")?.as_id() {
            out.insert(id, b.g("position").as_id());
        }
    }
    Ok(out)
}

fn clear_schedule(db: &mut Inner, league: i64) -> R<()> {
    for coll in ["schedule", "gamestats"] {
        db.exec("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", rusqlite::params![league, coll])?;
        db.forget(league, coll);
    }
    Ok(())
}

fn put_games(db: &mut Inner, league: i64, games: Vec<J>) -> R<()> {
    let mut rows = Vec::with_capacity(games.len());
    let mut keyed = Vec::with_capacity(games.len());
    for g in games {
        let k = str_of(g.at("gameId")?);
        rows.push((k.clone(), json::dumps(&g, json::DEFAULT)));
        keyed.push((k, Arc::new(g)));
    }
    db.write_docs("gmc_docs", league, "schedule", &rows)?;
    db.cached_put(league, "schedule", keyed);
    Ok(())
}

fn sorted_games(db: &mut Inner, league: i64) -> R<Vec<Arc<J>>> {
    sort_by_key(db.docs(league, "schedule")?, |g| Ok(vec![g.at("year")?.clone(), g.at("month")?.clone(), g.at("day")?.clone(), g.at("gameId")?.clone()]), false)
}

// --- the one-time fixes --------------------------------------------------------------------------

fn fix_years(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "years")? {
        return Ok(());
    }
    let mut n = 0;
    for table in ["gmc_docs", "gmc_tick_docs"] {
        for (coll, fix) in [("players", rules::player_years as fn(&mut J) -> bool), ("draftPick", rules::pick_years)] {
            let rows: Vec<(String, String)> = db
                .conn
                .prepare(&format!("SELECT key, doc FROM {table} WHERE league = ? AND coll = ?"))?
                .query_map(rusqlite::params![league, coll], |r| Ok((r.get(0)?, r.get(1)?)))?
                .collect::<Result<_, _>>()?;
            let mut out = Vec::new();
            for (key, doc) in rows {
                let mut d = Inner::parse(&doc)?;
                if d.as_obj().is_none() {
                    return fail("AttributeError: a record is not a dict");
                }
                if fix(&mut d) {
                    out.push((json::dumps(&d, json::STORED), key));
                }
            }
            let mut st = db.conn.prepare(&format!("UPDATE {table} SET doc = ? WHERE league = ? AND coll = ? AND key = ?"))?;
            for (d, k) in &out {
                st.execute(rusqlite::params![d, league, coll, k])?;
            }
            drop(st);
            n += out.len();
            db.forget(league, coll);
        }
    }
    mark(db, league, "years")?;
    if n > 0 {
        info!("gmc: league {league}: years of {n} records fixed");
    }
    Ok(())
}

fn fix_free_agents(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "freeagents")? {
        return Ok(());
    }
    if db.docs(league, "freeagent")?.is_empty() {
        let mut pool = Vec::new();
        for p in db.docs(league, "players")? {
            let b = bio(&p)?;
            if eq_i(b.g("contStatus"), rules::UNSIGNED) && rules::signable(b) {
                pool.push(p);
            }
        }
        let pool = rules::by_overall(pool)?;
        let n = pool.len();
        let year = season_year(db, league)?;
        let recs = pool.iter().enumerate().map(|(i, p)| rules::free_agent_record(p, league, i, year)).collect::<R<_>>()?;
        db.put(league, "freeagent", recs)?;
        info!("gmc: league {league}: {n} free agents");
    }
    mark(db, league, "freeagents")
}

/// The year the league's season began in: the game keeps it in state 13, else by the league's day (state 0; the
/// season turns over in July).
fn season_year(db: &Inner, league: i64) -> R<i64> {
    use chrono::Datelike;
    let state = db.one_text("SELECT CAST(value AS TEXT) FROM gmc_states WHERE league = ? AND type = 13 AND tier = 0", [league])?;
    if let Some(year) = state.and_then(|v| v.parse::<i64>().ok()).filter(|y| *y >= rules::SEASON_YEAR) {
        return Ok(year);
    }
    let day = db.one_text("SELECT CAST(value AS TEXT) FROM gmc_states WHERE league = ? AND type = 0 AND tier = 0", [league])?
        .and_then(|v| v.parse::<i64>().ok()).filter(|v| *v > 0);
    let date = day.and_then(|d| chrono::NaiveDate::from_ymd_opt(1900, 1, 1)?.checked_add_signed(chrono::Duration::try_days(d)?));
    Ok(date.map_or(rules::SEASON_YEAR, |d| i64::from(d.year()) - i64::from(d.month() < 7)))
}

/// A pool record for each of `players` that is a free agent and has none. The pool is made once, and the game
/// never adds to it: a player it releases as it advances (a team over the 50-contract limit lets AHL players go)
/// or one a CPU team signed (his record deleted) and let go was missing from Free Agents. How many were made.
pub(super) fn add_free_agents<T: AsRef<J>>(db: &mut Inner, league: i64, players: Vec<T>) -> R<usize> {
    let have = rules::hks(db.docs(league, "freeagent")?.iter().map(|r| r.g("playerId")))?;
    let mut new = Vec::new();
    for p in players {
        let b = bio(p.as_ref())?;
        if !have.contains(&hk(b.g("playerId"))?) && eq_i(b.g("contStatus"), rules::UNSIGNED) && rules::signable(b) {
            new.push(p);
        }
    }
    let n = new.len();
    if n == 0 {
        return Ok(0);
    }
    let year = season_year(db, league)?;
    let recs = rules::by_overall(new)?.iter().enumerate()
        .map(|(i, p)| rules::free_agent_record(p.as_ref(), league, have.len() + i, year)).collect::<R<_>>()?;
    db.put(league, "freeagent", recs)?;
    Ok(n)
}

/// Pool records for the players released before `add_free_agents` ran on player updates, once.
fn fix_released_free_agents(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "releasedfreeagents")? {
        return Ok(());
    }
    let players = db.docs(league, "players")?;
    let n = add_free_agents(db, league, players)?;
    if n > 0 {
        info!("gmc: league {league}: {n} released players added to the free agent pool");
    }
    mark(db, league, "releasedfreeagents")
}

fn fix_free_agent_kinds(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "freeagentkinds")? {
        return Ok(());
    }
    db.doc_map(league, "players")?;
    let mut out = Vec::new();
    for rec in db.docs(league, "freeagent")? {
        let Some(p) = db.doc(league, "players", &str_of(rec.g("playerId")))? else { continue };
        let b = bio(&p)?;
        let mut kind = rules::free_agent_kind(b);
        if eq_i(rec.g("restrictedStatus"), 0) && eq_i(b.g("contStatus"), rules::UNSIGNED) {
            json::set(&mut kind, "restrictedStatus", J::Int(rules::UNSIGNED));
        } else {
            kind.retain(|k, _| &**k != "restrictedStatus");
        }
        if kind.iter().any(|(k, v)| !eq(rec.g(k), v)) {
            out.push(merged(&rec, &kind)?);
        }
    }
    let n = out.len();
    db.put(league, "freeagent", out)?;
    mark(db, league, "freeagentkinds")?;
    if n > 0 {
        info!("gmc: league {league}: {n} free agent records' position and status fixed");
    }
    Ok(())
}

/// `coming_draft`: the earliest year with picks to make
fn coming_draft(db: &mut Inner, league: i64) -> R<Option<J>> {
    let mut best: Option<J> = None;
    for d in db.docs(league, "draftPick")? {
        if lt(d.gd("playerIndex", &J::Int(-1)), &J::Int(0))? {
            let y = d.g("year").clone();
            best = Some(match best {
                None => y,
                Some(b) => {
                    if lt(&y, &b)? {
                        y
                    } else {
                        b
                    }
                }
            });
        }
    }
    Ok(best.filter(|y| !y.is_null()))
}

fn fix_draftable(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "draftable")? {
        return Ok(());
    }
    let year = coming_draft(db, league)?;
    let mut out = Vec::new();
    if let Some(year) = &year {
        for p in db.docs(league, "players")? {
            if rules::not_draftable(bio(&p)?, year)? {
                out.push(p.with("bio", bio(&p)?.with("isDraftable", J::Int(0))));
            }
        }
    }
    let gone = rules::hks(out.iter().map(|p| p.g("bio").g("playerId")))?;
    let n = out.len();
    db.put(league, "players", out)?;
    for (coll, field) in [("rookies", "playerId"), ("scoutvisit", "playerid")] {
        let mut keys = Vec::new();
        for (k, d) in db.doc_map(league, coll)?.iter() {
            if gone.contains(&hk(d.g(field))?) && lt(d.gd("draftTeam", &J::Int(-1)), &J::Int(0))? {
                keys.push(k.to_string());
            }
        }
        if !keys.is_empty() {
            db.forget(league, coll);
            db.delete_keys(league, coll, &keys)?;
        }
    }
    mark(db, league, "draftable")?;
    if n > 0 {
        info!("gmc: league {league}: {n} players no longer draftable");
    }
    Ok(())
}

fn fix_junior_teams(db: &mut Inner, league: i64) -> R<()> {
    if fixed(db, league, "juniorteams")? {
        return Ok(());
    }
    let mut out = Vec::new();
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        let jt = rules::roster_junior_team(b)?;
        if !eq(&jt, b.g("juniorTeam")) {
            out.push(p.with("bio", b.with("juniorTeam", jt)));
        }
    }
    let n = out.len();
    db.put(league, "players", out)?;
    mark(db, league, "juniorteams")?;
    if n > 0 {
        info!("gmc: league {league}: {n} players' junior clubs fixed");
    }
    Ok(())
}

// --- members ---------------------------------------------------------------------------------------

pub(crate) fn members(db: &Inner, league: i64) -> R<Vec<J>> {
    let rows: Vec<String> =
        db.conn.prepare_cached("SELECT doc FROM gmc_members WHERE league = ?")?.query_map([league], |r| r.get(0))?.collect::<Result<_, _>>()?;
    rows.iter().map(|r| Inner::parse(r)).collect()
}

pub(super) fn save_member(db: &Inner, league: i64, m: &J) -> R<()> {
    db.exec("INSERT OR REPLACE INTO gmc_members VALUES (?, ?, ?)",
        rusqlite::params![league, P(m.at("personaid")?), json::dumps(m, json::DEFAULT)])?;
    Ok(())
}

pub(super) fn recount(db: &Inner, league: i64, info: &mut J) -> R<()> {
    let n = members(db, league)?.iter().filter(|m| !eq_s(m.g("role"), "pending")).count();
    info.set("mbrs", J::from(n));
    db.exec("UPDATE gmc_leagues SET info = ? WHERE id = ?", rusqlite::params![json::dumps(info, json::DEFAULT), league])?;
    Ok(())
}

/// `as_seen`: a commissioner who runs a team is listed as the commissioner and as its GM
fn as_seen(members: Vec<J>) -> R<Vec<J>> {
    let mut out = Vec::new();
    for m in members {
        let gm = eq_s(m.g("role"), "commish") && !lt(m.gd("teamid", &J::Int(-1)), &J::Int(0))?;
        let extra = gm.then(|| m.with("role", J::s("gm")));
        out.push(m);
        out.extend(extra);
    }
    Ok(out)
}

pub(super) fn exists(db: &Inner, league: i64) -> R<bool> {
    db.exists("SELECT 1 FROM gmc_leagues WHERE id = ?", [league])
}

pub(super) fn is_commish(db: &Inner, league: i64, me: i64) -> R<bool> {
    let row = db.one_text("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, me])?;
    Ok(match row {
        Some(d) => eq_s(Inner::parse(&d)?.g("role"), "commish"),
        None => false,
    })
}

fn commish_only(db: &Inner, league: i64, rest: &str, me: i64) -> R<bool> {
    const ONLY: &[&str] = &["update", "delete", "settings/update", "schedule/delete", "player/delete", "stats/game/delete",
        "stats/player/periodType/latest/delete"];
    if ONLY.contains(&rest) || rest.starts_with("tickprocessing/") || rest.starts_with("schedule/gen/") {
        return Ok(true);
    }
    if re!(r"^(?:member|trades)/-?\d+/approve$").is_match(rest) {
        return Ok(true);
    }
    if let Some(m) = re!(r"^member/(-?\d+)/(?:delete|team/-?\d+/update/role/(\w+))$").captures(rest) {
        let id = pint(&m[1])?;
        for x in members(db, league)? {
            if eq_i(x.at("id")?, id) {
                return Ok(!eq_i(x.g("personaid"), me) || m.get(2).map(|g| g.as_str()) == Some("commish"));
            }
        }
        return Ok(false);
    }
    Ok(false)
}

fn member_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &J, me: i64, info: &mut J) -> A {
    let all = members(db, league)?;
    let mut by_id: HashMap<HK, J> = HashMap::new();
    let mut ids: Vec<J> = Vec::new();
    for m in &all {
        let id = m.at("id")?;
        if by_id.insert(hk(id)?, m.clone()).is_none() {
            ids.push(id.clone());
        }
    }
    let mut members = as_seen(all)?;
    let by = |id: i64| by_id.get(&HK::I(id));
    if rest == "member/list" {
        // A team's member is also listed as a "player": League Members takes each row's member id from that
        // record (without one it asks member/-1/info and offers nothing), and offers Kick and Leave only when the
        // role=player query for the member's team returns exactly one record. A team two members ran (joins
        // before one GM a team) keeps a "player" record for each in the plain list, and the role=player query
        // returns one a team (its lowest id), so both can be kicked.
        let mut players = Vec::new();
        for id in &ids {
            let m = by_id.get(&hk(id)?).expect("listed id");
            if !eq_s(m.g("role"), "pending") && !lt(m.gd("teamid", &J::Int(-1)), &J::Int(0))? {
                players.push(m.with("role", J::s("player")));
            }
        }
        match q.get("role").map(String::as_str) {
            Some("player") => {
                players.sort_by_key(|m| m.g("id").as_id());
                let mut teams_listed = Vec::new();
                players.retain(|m| {
                    let t = m.g("teamid").as_id();
                    let first = !teams_listed.contains(&t);
                    teams_listed.push(t);
                    first
                });
                members = players
            }
            Some(role) => members.retain(|m| eq_s(m.g("role"), role)),
            // a join request is the commissioner's mail until he accepts it
            None => {
                members.retain(|m| !eq_s(m.g("role"), "pending"));
                members.extend(players);
            }
        }
        if let Some(t) = q.get("teamId") {
            let t = qint_str(t)?;
            members.retain(|m| eq_i(m.g("teamid"), t));
        }
        return ok(Out::one("member", J::arr(members)));
    }
    if rest == "member/info" {
        let mine: Vec<J> = members.into_iter().filter(|m| eq_i(m.g("personaid"), me)).collect();
        let mine = sort_by_key(mine, |m| Ok(vec![J::Bool(eq_s(m.g("role"), "commish"))]), false)?;
        return ok(Out::one("member", J::arr(mine)));
    }
    if let Some(m) = re!(r"^member/(-?\d+)/info$").captures(rest) {
        let who = pint(&m[1])?;
        let mut out = Vec::new();
        for x in members {
            if eq_i(x.at("id")?, who) || eq_i(x.g("personaid"), who) {
                out.push(x);
            }
        }
        return ok(Out::one("member", J::arr(out)));
    }
    if let Some(m) = re!(r"^member/(-?\d+)/join$").captures(rest) {
        let mine = match members.iter().find(|x| eq_i(x.g("personaid"), me)) {
            // asked again: a request from before 0.32.9 had no mail, so the commissioner gets one now
            Some(x) if eq_s(x.g("role"), "pending") => {
                join_mail(db, league, me, x.g("teamid").as_id().unwrap_or(-1))?;
                x.clone()
            }
            Some(x) => x.clone(),
            None => {
                let team = pint(&m[1])?;
                // only a member's invite lets a player straight in (a team can have several GMs); anyone else
                // asks the commissioner
                let open = db.exists("SELECT 1 FROM gmc_invites WHERE league = ? AND persona = ?", rusqlite::params![league, me])?;
                let top = max_of(ids.iter(), J::Int(0))?.as_id().unwrap_or(0);
                let id = db.next_id(league, "member", top)?;
                let mine = jobj! {"competitionid" => league, "id" => id, "teamid" => team, "personaid" => me,
                    "countcpugamestarted" => 0, "countcpugameended" => 0, "counthumangamestarted" => 0,
                    "counthumangameended" => 0, "role" => if open { "gm" } else { "pending" }};
                save_member(db, league, &mine)?;
                recount(db, league, info)?;
                if !open {
                    join_mail(db, league, me, team)?;
                }
                info!("gmc: {me} joined league {league} ({})", str_of(mine.g("role")));
                mine
            }
        };
        return ok(Out::one("member", J::arr(vec![mine])));
    }
    if let Some(m) = re!(r"^member/(-?\d+)/approve$").captures(rest) {
        // the game approves a join request by its mail's id
        if let Some(mail) = join_request(db, league, pint(&m[1])?)? {
            let who = mail.g("senderId").as_id().unwrap_or(-1);
            drop_join_mails(db, league, who)?;
            if let Some(t) = by_id.values().find(|x| eq_i(x.g("personaid"), who) && eq_s(x.g("role"), "pending")) {
                save_member(db, league, &t.with("role", J::s("gm")))?;
                recount(db, league, info)?;
                info!("gmc: league {league}: {me} accepted {who}");
            }
            return empty();
        }
        // Only a waiting member without a mail is approved by his own id: a repeated approve names a mail that is
        // gone, whose id can be another member's (it made the commissioner a GM, and the league had none).
        if let Some(t) = by(pint(&m[1])?).filter(|t| eq_s(t.g("role"), "pending")) {
            let who = t.g("personaid").as_id().unwrap_or(-1);
            if !db.docs(league, "mailBoxItem")?.iter().any(|d| eq_s(d.g("mailBoxItemType"), JOIN_MAIL) && eq_i(d.g("senderId"), who)) {
                save_member(db, league, &t.with("role", J::s("gm")))?;
                recount(db, league, info)?;
                return empty();
            }
        }
        info!("gmc: league {league} approve {} from {me}: no such join request", &m[1]);
        return empty();
    }
    if let Some(m) = re!(r"^member/(-?\d+)/delete$").captures(rest) {
        if let Some(t) = by(pint(&m[1])?) {
            let who = t.at("personaid")?;
            db.exec("DELETE FROM gmc_members WHERE league = ? AND persona = ?", rusqlite::params![league, P(who)])?;
            // kicked or gone: an old invite must not let him straight back in
            db.exec("DELETE FROM gmc_invites WHERE league = ? AND persona = ?", rusqlite::params![league, P(who)])?;
            drop_join_mails(db, league, who.as_id().unwrap_or(-1))?;
            mailbox::member_gone(db, league, t)?;
            recount(db, league, info)?;
            info!("gmc: league {league}: {} left (by {me})", str_of(who));
            return empty();
        }
    }
    if let Some(m) = re!(r"^member/(-?\d+)/team/(-?\d+)/update/role/(\w+)$").captures(rest) {
        if let Some(t) = by(pint(&m[1])?) {
            let mut t = t.with("teamid", J::Int(pint(&m[2])?));
            t.set("role", J::s(&m[3]));
            save_member(db, league, &t)?;
            return empty();
        }
    }
    if let Some(m) = re!(r"^member/(-?\d+)/team/(-?\d+)/isCpugame/(\w+)/game(Started|Ended)/update$").captures(rest) {
        let who = pint(&m[1])?;
        let target = if who >= 0 { by(who).cloned() } else { members.iter().find(|x| eq_i(x.g("personaid"), me)).cloned() };
        if let Some(t) = target {
            let kind = if m[3].to_lowercase() == "true" { "cpu" } else { "human" };
            let key = format!("count{kind}game{}", m[4].to_lowercase());
            let n = addi(t.gd(&key, &J::Int(0)), 1)?;
            save_member(db, league, &t.with(&key, n))?;
        }
        return empty();
    }
    info!("gmc: unhandled {rest} {q:?} {}", crate::py::cut(&json::repr(b), 200));
    empty()
}

/// A member's last request is written down this often at most.
const SEEN_EVERY: f64 = 3600.0;

/// Whether it was written down now: nothing was heard of him for an hour or more.
pub(super) fn note_seen(db: &Inner, league: i64, me: i64) -> R<bool> {
    let now = crate::py::now();
    if !db.exists("SELECT 1 FROM gmc_seen WHERE league = ? AND persona = ? AND at > ?", rusqlite::params![league, me, now - SEEN_EVERY])? {
        db.exec("INSERT OR REPLACE INTO gmc_seen VALUES (?, ?, ?)", rusqlite::params![league, me, now])?;
        return Ok(true);
    }
    Ok(false)
}

pub(crate) const JOIN_MAIL: &str = "join";

/// A join request in the commissioner's mailbox: the game shows it with the team (metaData) the sender asked for,
/// and its Accept sends `member/<mailBoxItemId>/approve`.
pub(crate) fn join_mail(db: &mut Inner, league: i64, me: i64, team: i64) -> R<()> {
    let commish = members(db, league)?.into_iter().find(|m| eq_s(m.g("role"), "commish"));
    let to = commish.map(|m| m.g("personaid").clone()).unwrap_or(J::Int(-1));
    let item = jobj! {"mailBoxItemId" => -1, "locString" => "TXT_JOIN_REQUEST", "senderType" => "member", "senderId" => me,
        "recipientType" => "commish", "recipientId" => to, "status" => "unread", "metaData" => team.to_string()};
    drop_join_mails(db, league, me)?;
    new_mail(db, league, &item, me, JOIN_MAIL)?;
    Ok(())
}

fn join_request(db: &mut Inner, league: i64, id: i64) -> R<Option<Arc<J>>> {
    Ok(db.docs(league, "mailBoxItem")?.into_iter().find(|d| eq_i(d.g("mailBoxItemId"), id) && eq_s(d.g("mailBoxItemType"), JOIN_MAIL)))
}

fn drop_join_mails(db: &mut Inner, league: i64, who: i64) -> R<()> {
    let gone: Vec<String> = db
        .doc_map(league, "mailBoxItem")?
        .iter()
        .filter(|(_, d)| eq_s(d.g("mailBoxItemType"), JOIN_MAIL) && eq_i(d.g("senderId"), who))
        .map(|(k, _)| k.to_string())
        .collect();
    db.delete_keys(league, "mailBoxItem", &gone)
}

// --- free agents, trades, awards -------------------------------------------------------------------

fn free_agents(db: &mut Inner, league: i64, q: &Q) -> R<Out> {
    let mut wanted = HashSet::new();
    for (k, v) in q {
        if (k == "ufa" || k == "rfa") && is_int(v) {
            wanted.insert(HK::I(qint_str(v)?));
        }
    }
    players_page(db, league, q, |b| Ok(wanted.contains(&hk(b.g("contStatus"))?) && rules::signable(b)))
}

/// One page of the league's players whose bio `takes`, by player id. The game asks for the next page until one comes
/// back short.
fn players_page(db: &mut Inner, league: i64, q: &Q, takes: impl Fn(&J) -> R<bool>) -> R<Out> {
    let mut mine = Vec::new();
    for p in db.docs(league, "players")? {
        if takes(bio(&p)?)? {
            mine.push(p);
        }
    }
    let mine = sort_by_key(mine, |p| Ok(vec![bio(p)?.at("playerId")?.clone()]), false)?;
    let first = qint(q, "firstResult", 0)?;
    let count = qint(q, "maxResults", 100)?;
    let (a, z) = json::slice(mine.len(), first, Some(first.saturating_add(count)));
    Ok(Out::Arr(mine[a..z].iter().map(served).collect::<R<_>>()?))
}

pub(super) fn mail_top(db: &mut Inner, league: i64) -> R<i64> {
    Ok(db.docs(league, "mailBoxItem")?.iter().filter_map(|d| d.g("mailBoxItemId").as_id()).max().unwrap_or(0).max(0))
}

fn replace_mail(db: &mut Inner, league: i64, item: J) -> R<()> {
    let key = db.doc_map(league, "mailBoxItem")?.iter().find(|(_, d)| eq(d.g("mailBoxItemId"), item.g("mailBoxItemId"))).map(|(k, _)| k.to_string());
    let Some(key) = key else { return db.put(league, "mailBoxItem", vec![item]) };
    db.exec("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'mailBoxItem' AND key = ?",
        rusqlite::params![json::dumps(&item, json::STORED), league, key])?;
    db.cached_put(league, "mailBoxItem", vec![(key, Arc::new(item))]);
    Ok(())
}

/// The sender a new mail from `me` names: his member id (the mailbox names a sender by it; a persona showed
/// "Unknown User"), else the persona.
fn mail_sender(db: &mut Inner, league: i64, me: i64) -> R<i64> {
    let id = members(db, league)?.iter().find(|x| eq_i(x.g("personaid"), me) && !eq_s(x.g("role"), "pending")).and_then(|x| x.g("id").as_id());
    Ok(id.unwrap_or(me))
}

pub(super) fn new_mail(db: &mut Inner, league: i64, item: &J, me: i64, kind: &str) -> R<J> {
    let top = mail_top(db, league)?;
    let mut item = with(item, "mailBoxItemId", J::Int(db.next_id(league, "mail", top)?))?;
    item.set("mailBoxItemType", J::s(kind));
    item.set("competitionId", J::Int(league));
    for (k, v) in rules::sent_now() {
        item.set(&k, v);
    }
    if eq_i(item.gd("senderId", &J::Int(-1)), -1) && me != 0 {
        item.set("senderId", J::Int(mail_sender(db, league, me)?));
    }
    // unread: the hub only fetches mail through mailboxitem/list?status=unread, an empty status never showed
    if !item.g("status").truthy() {
        item.set("status", J::s("unread"));
    }
    db.put(league, "mailBoxItem", vec![item.clone()])?;
    Ok(item)
}

/// The game retries a trades/add or waiver/add it read as failed (three tries, 170 ms apart): the same mail from the
/// same sender within this many seconds is that retry.
/// The third try comes a little over 30 s after the first when each waits its full 15 s for an answer.
const MAIL_REPEAT_SECONDS: i64 = 60;
/// The game reads a trades/add or waiver/add answer into a buffer of about 1 KB: a longer one (a trade of 6 or more
/// pieces) read as a failure (player reports 2026-12-15..17).
const MAIL_ANSWER_BYTES: usize = 1000;

/// The mail `base` would make, already held: the game's retry of an add it read as failed.
fn repeated_mail(db: &mut Inner, league: i64, base: &J, me: i64, kind: &str) -> R<Option<J>> {
    if me == 0 {
        return Ok(None);
    }
    let sender = match base.gd("senderId", &J::Int(-1)).as_id() {
        Some(-1) | None => mail_sender(db, league, me)?,
        Some(named) => named,
    };
    let now = chrono::Utc::now().timestamp();
    Ok(db.docs(league, "mailBoxItem")?.iter().rev().find(|d| {
        eq_s(d.g("mailBoxItemType"), kind)
            && eq_i(d.g("senderId"), sender)
            && eq(d.g("recipientId"), base.g("recipientId"))
            && eq(d.g("metaData"), base.g("metaData"))
            && (kind != RFA_OFFER || eq(d.g("recipientType"), base.g("recipientType")))
            && rules::sent_at(d).is_some_and(|t| (now - t).abs() <= MAIL_REPEAT_SECONDS)
    }).map(|d| (**d).clone()))
}

/// The answer to an add: the new mail, without its `metaData` when the whole would not fit the game's buffer (the
/// game holds the pieces it sent; the mailbox lists them in full).
fn mail_answer(item: J) -> A {
    let mut buf = Vec::new();
    json::write(&mut buf, &item, json::ANSWER);
    if buf.len() <= MAIL_ANSWER_BYTES {
        return ok(item);
    }
    let mut small = item;
    small.remove("metaData");
    ok(small)
}

fn trade_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &J, me: i64) -> A {
    if rest.ends_with("/processtick") {
        if rest == "mailboxitem/processtick" {
            let kinds = if b.as_obj().is_some() { iter_or_empty(b.g("listString"))? } else { Vec::new() };
            rules::hks(kinds.iter())?;
            if kinds.iter().any(|k| eq_s(k, TRADE_ACCEPTED)) {
                let done: Vec<J> = db
                    .docs(league, "mailBoxItem")?
                    .iter()
                    .filter(|d| eq_s(d.g("mailBoxItemType"), TRADE_ACCEPTED))
                    .map(|d| with(d, "mailBoxItemType", J::s(TRADE_DONE)))
                    .collect::<R<_>>()?;
                for d in done {
                    let id = str_of(d.g("mailBoxItemId"));
                    replace_mail(db, league, d)?;
                    info!("gmc: league {league} trade {id} goes through");
                }
            }
            // The advance's waiver step (each day of it) lists the waivers and the claims, moves each claimed
            // player, then asks this with both types (sub_83170E78). A claim kept would be carried out again
            // the next day. The waivers stay: the game deletes one itself once its player has left the team.
            if kinds.iter().any(|k| eq_s(k, WAIVER_CLAIM)) {
                let gone: Vec<String> = db
                    .doc_map(league, "mailBoxItem")?
                    .iter()
                    .filter(|(_, d)| eq_s(d.g("mailBoxItemType"), WAIVER_CLAIM))
                    .map(|(k, _)| k.to_string())
                    .collect();
                if !gone.is_empty() {
                    info!("gmc: league {league} {} waiver claims processed", gone.len());
                }
                db.delete_keys(league, "mailBoxItem", &gone)?;
            }
        }
        return empty();
    }
    if let Some(m) = re!(r"^trades(/cpu(?:/user|/cpu)?)?/add$").captures(rest) {
        let mut base = if b.as_obj().is_some() { b.clone() } else { J::empty() };
        let all = members(db, league)?;
        let advance = db.advancing(league)? && is_commish(db, league, me)?;
        if !advance && m.get(1).is_none_or(|c| c.as_str() == "/cpu") {
            base.set("senderId", J::Int(mail_sender(db, league, me)?));
        }
        let kind = match m.get(1).map(|c| c.as_str()) {
            // to the GM of the one other team in it: the member the game named, if that is who he is
            None => {
                let Some(to) = mailbox::asked(&all, &base, me)? else {
                    info!("gmc: league {league} trade from {me} refused: not between his team and its recipient's");
                    return err(403, "not your trade");
                };
                base.set("recipientId", J::Int(to));
                TRADE_REQUEST
            }
            // With a CPU team: agreed as it is made. One that takes from another GM is an offer to him.
            Some("/cpu") => {
                let (mine, teams) = (mailbox::team_of(&all, me), mailbox::trade_teams(&base));
                let his = mailbox::giving(&base, "teamid").is_some_and(|t| t.contains(&mine) && t.len() <= 2);
                if !advance && !his {
                    info!("gmc: league {league} trade from {me} refused: not his team's");
                    return err(403, "not your trade");
                }
                match mailbox::offer_to(&all, teams.into_iter().filter(|t| *t != mine)) {
                    Some(to) if !advance => {
                        base.set("recipientId", J::Int(to));
                        TRADE_REQUEST
                    }
                    _ => TRADE_ACCEPTED,
                }
            }
            // The advance's own trades for CPU teams. These name teams, not members: `senderId` the CPU team,
            // `recipientId` the other one, whose GM is asked. The newest offer of a CPU team replaces its last.
            Some(_) => {
                if !is_commish(db, league, me)? {
                    info!("gmc: league {league} {rest} from {me} refused: not its commissioner");
                    return err(403, "commissioner only");
                }
                let (from, to) = (base.g("senderId").as_id().unwrap_or(-1), base.g("recipientId").as_id().unwrap_or(-1));
                let gm = if rest == "trades/cpu/user/add" { mailbox::offer_to(&all, [to]) } else { None };
                base.set("senderId", J::Int(NO_MEMBER));
                base.set("recipientId", J::Int(gm.unwrap_or(NO_MEMBER)));
                if gm.is_some() {
                    let old: Vec<String> = db.doc_map(league, "mailBoxItem")?.iter().filter(|(_, d)| {
                        let teams = mailbox::trade_teams(d);
                        mailbox::is_offer(d) && eq_i(d.g("senderId"), NO_MEMBER) && !eq(d.g("metaData"), base.g("metaData"))
                            && teams.contains(&from) && teams.contains(&to)
                    }).map(|(k, _)| k.to_string()).collect();
                    db.delete_keys(league, "mailBoxItem", &old)?;
                    TRADE_REQUEST
                } else {
                    TRADE_ACCEPTED
                }
            }
        };
        if let Some(held) = repeated_mail(db, league, &base, me, kind)? {
            info!("gmc: league {league} trade {} from {me} posted again: the one held", str_of(held.g("mailBoxItemId")));
            return mail_answer(held);
        }
        let item = new_mail(db, league, &base, me, kind)?;
        info!("gmc: league {league} trade {} ({}) from {me}: {}", str_of(item.g("mailBoxItemId")), str_of(item.g("mailBoxItemType")),
            json::repr(item.g("metaData")));
        return mail_answer(item);
    }
    // An offer sheet for a restricted free agent; its terms are the `rfas` records. It was unhandled, so the player's
    // GM never heard of it and no advance settled it.
    if rest == "rfaoffer/add" {
        let mut base = if b.as_obj().is_some() { b.clone() } else { J::empty() };
        if !(db.advancing(league)? && is_commish(db, league, me)?) {
            let all = members(db, league)?;
            let mine = mailbox::team_of(&all, me);
            if mine < 0 || mailbox::giving(&base, "offerteamid") != Some(HashSet::from([mine])) {
                info!("gmc: league {league} offer sheet from {me} refused: not his team's");
                return err(403, "not your offer");
            }
            base.set("senderId", J::Int(mail_sender(db, league, me)?));
            // the GM who may match it is the one who runs the player's team; a CPU team's, the advance answers
            let players = mailbox::offered_players(&base);
            let mut team = None;
            if let [player] = players[..] {
                if let Some(p) = db.doc(league, "players", &player.to_string())? {
                    team = bio(&p)?.g("proTeamID").as_id().filter(|t| *t >= 0 && *t != mine);
                }
            }
            let Some(team) = team else {
                info!("gmc: league {league} offer sheet from {me} refused: no other team's player {players:?}");
                return err(403, "not a player to offer to");
            };
            let gms = mailbox::gms_of(&all, team);
            if !base.g("recipientId").as_id().is_some_and(|to| gms.contains(&to)) {
                base.set("recipientId", J::Int(gms.first().copied().unwrap_or(-1)));
            }
        }
        let gm = base.g("recipientId").as_id().filter(|t| *t >= 0);
        base.set("recipientType", J::s(if gm.is_some() { "gm" } else { "commish" }));
        if let Some(held) = repeated_mail(db, league, &base, me, RFA_OFFER)? {
            return mail_answer(held);
        }
        let item = new_mail(db, league, &base, me, RFA_OFFER)?;
        if gm.is_some() {
            new_mail(db, league, &base.with("recipientType", J::s("commish")), me, RFA_OFFER)?;
        }
        info!("gmc: league {league} offer sheet {} from {me}: {}", str_of(item.g("mailBoxItemId")), json::repr(item.g("metaData")));
        return mail_answer(item);
    }
    // A waiver the game posts at the end of a tick: a mail item to the member the game named (the
    // commissioner), of the type the game's own processtick lists. It was unhandled, so no waiver
    // ever reached a mailbox.
    if re!(r"^waiver/add$").captures(rest).is_some() {
        let base = if b.as_obj().is_some() { b.clone() } else { J::empty() };
        if !is_commish(db, league, me)? {
            let all = members(db, league)?;
            let mine = mailbox::team_of(&all, me);
            if mine < 0 || mailbox::giving(&base, "teamid") != Some(HashSet::from([mine])) {
                // Pregame cleanup (sub_82A281C8) can send a waiver for the CPU opponent. A 403
                // aborts game setup. Acknowledge it without putting anyone up for claims.
                if let Some((team, player)) = mailbox::cpu_waiver(&all, &base).filter(|_| mine >= 0) {
                    let p = db.doc(league, "players", &player.to_string())?;
                    if p.is_some_and(|p| eq_i(p.g("bio").g("proTeamID"), team)) {
                        info!("gmc: league {league} ignored pregame waiver from {me} for CPU team {team}, player {player}");
                        return empty();
                    }
                }
                info!("gmc: league {league} waiver from {me} refused: not his team's player");
                return err(403, "not your player");
            }
        }
        if let Some(held) = repeated_mail(db, league, &base, me, WAIVER_REQUEST)? {
            return mail_answer(held);
        }
        let item = new_mail(db, league, &base, me, WAIVER_REQUEST)?;
        info!("gmc: league {league} waiver mail {} from {me}: {}", str_of(item.g("mailBoxItemId")),
            json::repr(item.g("metaData")));
        return mail_answer(item);
    }
    // A GM claims a waiver: a claim mail from him, which the advance's waiver step carries out. It was
    // unhandled, so no claim ever reached an advance (player report 2026-12-20).
    if let Some(m) = re!(r"^waiver/(-?\d+)/accept$").captures(rest) {
        let id = pint(&m[1])?;
        let waiver = db.docs(league, "mailBoxItem")?.into_iter()
            .find(|d| eq_i(d.g("mailBoxItemId"), id) && eq_s(d.g("mailBoxItemType"), WAIVER_REQUEST));
        let Some(waiver) = waiver else {
            info!("gmc: league {league} claim on waiver {id} from {me}: no such waiver");
            return err(404, "no such waiver");
        };
        let claimer = members(db, league)?.into_iter()
            .find(|x| eq_i(x.g("personaid"), me) && !eq_s(x.g("role"), "pending") && !lt(x.gd("teamid", &J::Int(-1)), &J::Int(0)).unwrap_or(true));
        let Some(claimer) = claimer else {
            info!("gmc: league {league} claim on waiver {id} from {me} refused: no team");
            return err(403, "no team");
        };
        let sender = claimer.at("id")?.clone();
        let held = db.docs(league, "mailBoxItem")?.into_iter().any(|d| {
            eq_s(d.g("mailBoxItemType"), WAIVER_CLAIM) && eq(d.g("senderId"), &sender) && eq(d.g("metaData"), waiver.g("metaData"))
        });
        if !held {
            let mut claim = jobj! {"mailBoxItemId" => -1, "locString" => waiver.gd("locString", &J::s("")).clone(),
                "senderType" => "", "senderId" => sender.clone(), "recipientType" => "", "recipientId" => sender,
                "status" => "read", "metaData" => waiver.gd("metaData", &J::s("")).clone()};
            claim = new_mail(db, league, &claim, me, WAIVER_CLAIM)?;
            info!("gmc: league {league} waiver {id} claimed by {me} (team {}): claim {}", str_of(claimer.g("teamid")),
                str_of(claim.g("mailBoxItemId")));
        }
        return empty();
    }
    if let Some(m) = re!(r"^trades/(-?\d+)/(accept|approve)$").captures(rest) {
        let id = pint(&m[1])?;
        // An offer, or a trade already accepted: one withdrawn, turned down or carried out is no trade to accept (the
        // answer was 200, and the game then posted its own copy of it, which the next advance carried out).
        let item = db.docs(league, "mailBoxItem")?.into_iter()
            .find(|d| eq_i(d.g("mailBoxItemId"), id) && (mailbox::is_offer(d) || eq_s(d.g("mailBoxItemType"), TRADE_ACCEPTED)));
        let Some(item) = item else {
            info!("gmc: league {league} trade {id} {} from {me} refused: no such trade", &m[2]);
            return err(404, "no such trade");
        };
        {
            if &m[2] == "accept" && !mailbox::may_accept(db, league, &item, me)? {
                // only the GM the offer went to accepts it (its sender accepted his own offers for the other GM)
                info!("gmc: league {league} trade {id} accept from {me} refused: not its recipient");
                return err(403, "not your trade");
            }
            let mut accepted = with(&item, "mailBoxItemType", J::s(TRADE_ACCEPTED))?;
            if &m[2] == "accept" {
                // a new notice for the commissioner, who may turn it down before the advance: the hub only
                // fetches unread mail, and the GM who accepted had read it
                accepted.set("status", J::s("unread"));
            }
            replace_mail(db, league, accepted)?;
            info!("gmc: league {league} trade {} {}ed", &m[1], &m[2]);
        }
        return empty();
    }
    info!("gmc: unhandled {rest} {q:?} {}", crate::py::cut(&json::repr(b), 200));
    empty()
}

fn awards_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &J) -> A {
    if let Some(m) = re!(r"^awards/(player|team)/add$").captures(rest) {
        let coll = rules::award_coll(&m[1]);
        let items: Vec<J> = match b.get("awards") {
            Some(J::Arr(a)) if b.as_obj().is_some() => (**a).clone(),
            _ => vec![b.clone()],
        };
        let items: Vec<J> = items.into_iter().filter(|x| x.has("awardId")).collect();
        let known = db.doc_map(league, coll)?.clone();
        let mut top = max_of(known.values().map(|d| d.gd("leagueAwardId", &J::Int(0))).collect::<Vec<_>>().into_iter(), J::Int(0))?;
        let mut out = Vec::new();
        for x in items {
            let award_id = match known.get(doc_key(coll, &x, 0)?.as_str()) {
                Some(old) => old.at("leagueAwardId")?.clone(),
                None => {
                    top = addi(&top, 1)?;
                    top.clone()
                }
            };
            let mut r = x.with("competitionId", J::Int(league));
            r.set("leagueAwardId", award_id);
            out.push(r);
        }
        db.put(league, coll, out)?;
        return empty();
    }
    if let Some(m) = re!(r"^awards/(player|team)(?:/awardId/(-?\d+)/year/(-?\d+))?/list$").captures(rest) {
        let award = m.get(2).map(|g| g.as_str().to_string()).or_else(|| q.get("awardId").cloned());
        let year = m.get(3).map(|g| g.as_str().to_string()).or_else(|| q.get("year").cloned());
        let docs = db.docs(league, rules::award_coll(&m[1]))?;
        let parse = |s: &Option<String>| -> R<Option<i64>> { s.as_deref().map(qint_str).transpose() };
        let (award, year) = if docs.is_empty() { (None, None) } else { (parse(&award)?, parse(&year)?) };
        let mut out = Vec::new();
        for d in docs {
            if award.is_none_or(|a| eq_i(d.g("awardId"), a)) && year.is_none_or(|y| eq_i(d.g("year"), y)) {
                out.push(d);
            }
        }
        // when they no longer fit the game's buffer, the oldest seasons' go
        let mut out = sort_by_key(out, |d| Ok(vec![d.gd("year", &J::Int(0)).clone()]), false)?;
        let out = out.split_off(out.len() - newest_that_fit("awards", &out));
        let out = sort_by_key(out, |d| Ok(vec![d.gd("leagueAwardId", &J::Int(0)).clone()]), false)?;
        if q.get("count").map(String::as_str) == Some("true") {
            return ok(jobj! {"number" => out.len()});
        }
        return if out.is_empty() { empty() } else { ok(Out::Obj(vec![("awards", Out::recs(out))])) };
    }
    info!("gmc: unhandled {rest} {q:?} {}", crate::py::cut(&json::repr(b), 200));
    empty()
}

// --- stats -------------------------------------------------------------------------------------------

fn stats_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &mut J) -> A {
    if let Some(m) = re!(r"^periodType/(\w+)/game/(\d+)/boxscore/update$").captures(rest) {
        let period = J::s(&m[1]);
        let game = J::Int(pint(&m[2])?);
        if let Some(result) = b.get("gameresult").filter(|r| r.as_obj().is_some() && b.as_obj().is_some()) {
            let id = str_of(result.gd("gameid", &game));
            if db.doc_map(league, "gamestats")?.contains_key(id.as_str()) {
                info!("gmc: league {league} game {id}: box score already in, this copy's ignored");
                return empty();
            }
        }
        let (mut teams, mut players) = (Vec::new(), Vec::new());
        if let J::Obj(bo) = &*b {
            for (key, value) in bo.iter() {
                if key.ends_with("teamstats") && value.as_obj().is_some() {
                    teams.push(value.with("periodType", period.clone()));
                } else if key.ends_with("playerstats") || key.ends_with("goaliestats") {
                    for p in iter_or_empty(value)? {
                        if p.as_obj().is_some() {
                            players.push(p.with("periodType", period.clone()));
                        }
                    }
                } else if &**key == "gameresult" && value.as_obj().is_some() {
                    let mut record = J::empty();
                    for (k, v) in obj_of(value)?.iter().filter(|(k, _)| &***k != "id") {
                        let name = GAME_RESULT.iter().find(|(f, _)| *f == &**k).map(|(_, t)| *t).unwrap_or(k);
                        record.set(name, v.clone());
                    }
                    record.set("gameId", value.gd("gameid", &game).clone());
                    record.set("competitionid", J::Int(league));
                    super::results::note(db, league, &str_of(record.g("gameId")), &record)?;
                    db.put(league, "gamestats", vec![record])?;
                } else if (&**key == "gamestats" || &**key == "gamestat") && matches!(value, J::Obj(_) | J::Arr(_)) {
                    let gs = if let J::Arr(a) = value { (**a).clone() } else { vec![value.clone()] };
                    for g in gs {
                        let mut r = with(&g, "gameId", g.gd("gameId", &game).clone())?;
                        r.set("competitionid", J::Int(league));
                        db.put(league, "gamestats", vec![r])?;
                    }
                }
            }
        }
        db.put(league, "teamstats", teams)?;
        db.put(league, "playerstats", players)?;
        return empty();
    }
    if let Some(m) = re!(r"^stats/team/key(?:/(\d+))?/periodType/(\w+)$").captures(rest) {
        let keys: Vec<J> = match m.get(1) {
            Some(k) => vec![J::Int(pint(k.as_str())?)],
            None => iter_or_empty(b.dget("consoleKeys")?)?,
        };
        let mut wanted: HashSet<Vec<HK>> = HashSet::new();
        for k in &keys {
            let k = k.as_id().ok_or_else(|| Fail("TypeError: a console key is not an int".into()))?;
            wanted.insert(vec![HK::I(k.div_euclid(TEAM_STATS_KEY)), HK::I(k.rem_euclid(TEAM_STATS_KEY).div_euclid(TEAM_STATS_SEASON)),
                HK::I(k.rem_euclid(TEAM_STATS_SEASON))]);
        }
        let zero = J::Int(0);
        let mut out = Vec::new();
        for d in db.docs(league, "teamstats")? {
            if !eq_s(d.g("periodType"), &m[2]) {
                continue;
            }
            if wanted.is_empty() || wanted.contains(&vec![hk(d.g("team_id"))?, hk(d.gd("year", &zero))?, hk(d.gd("league", &zero))?]) {
                out.push(without(&d, "periodType"));
            }
        }
        if m.get(1).is_some() {
            return ok(out.into_iter().next().unwrap_or_else(J::empty));
        }
        return if out.is_empty() { empty() } else { ok(Out::one("stats", J::arr(out))) };
    }
    if let Some(m) = re!(r"^stats/player(?:/(\d+))?/periodType/(\w+)(?:/year/(-?\d+))?(?:/type/(\w+))?$").captures(rest) {
        let player = m.get(1).map(|g| pint(g.as_str())).transpose()?;
        let year = m.get(3).map(|g| pint(g.as_str())).transpose()?;
        let league_q = q.get("league");
        let wanted = if b.as_obj().is_some() { rules::hks(iter_or_empty(b.g("listPlayerId"))?.iter())? } else { HashSet::new() };
        let mut out = Vec::new();
        for d in db.docs(league, "playerstats")? {
            if !eq_s(d.g("periodType"), &m[2])
                || player.is_some_and(|p| !eq_i(d.g("playerId"), p))
                || (!wanted.is_empty() && !wanted.contains(&hk(d.g("playerId"))?))
                || year.is_some_and(|y| !eq_i(d.g("year"), y))
            {
                continue;
            }
            if let Some(l) = league_q {
                if !eq_i(d.g("league"), qint_str(l)?) {
                    continue;
                }
            }
            out.push(d);
        }
        if m.get(4).map(|g| g.as_str()) != Some("split") {
            let mut best: indexmap::IndexMap<Vec<HK>, Arc<J>> = indexmap::IndexMap::new();
            let zero = J::Int(0);
            for d in out {
                let k = vec![hk(d.g("playerId"))?, hk(d.g("year"))?, hk(d.g("league"))?, hk(d.g("type"))?];
                let replace = match best.get(&k) {
                    None => true,
                    Some(old) => !lt(d.gd("games", &zero), old.gd("games", &zero))?,
                };
                if replace {
                    best.insert(k, d);
                }
            }
            out = best.into_values().collect();
        }
        let out: Vec<J> = out.iter().map(|d| without(d, "periodType")).collect();
        if player.is_some() {
            return ok(out.into_iter().next().unwrap_or_else(J::empty));
        }
        return if out.is_empty() { empty() } else { ok(Out::one("stats", J::arr(out))) };
    }
    if let Some(m) = re!(r"^stats/player/(skater|goalie)/periodType/(\w+)/year/(-?\d+)/league/(\d+)$").captures(rest) {
        let board = super::leaders::Board { goalies: &m[1] == "goalie", period: &m[2], year: pint(&m[3])?, league: pint(&m[4])? };
        let max = q.get("maxRanked").map(|v| qint_str(v)).transpose()?.map(|n| n.max(0) as usize);
        return ok(super::leaders::leaders(db, league, &board, super::leaders::stat(q), max)?);
    }
    if rest == "stats/game/list" {
        let mut want = HashSet::new();
        for g in iter_or_empty(b.dget("gamestats")?)? {
            if g.as_obj().is_some() {
                want.insert(hk(g.g("gameId"))?);
            }
        }
        let mut out = Vec::new();
        for g in db.docs(league, "gamestats")? {
            if want.is_empty() || want.contains(&hk(g.g("gameId"))?) {
                out.push(g);
            }
        }
        return ok(Out::Obj(vec![("gamestats", Out::recs(out))]));
    }
    if rest == "stats/game/delete" || rest == "stats/player/periodType/latest/delete" {
        let coll = if rest.contains("game") { "gamestats" } else { "playerstats" };
        db.exec("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", rusqlite::params![league, coll])?;
        db.forget(league, coll);
        return empty();
    }
    info!("gmc: unhandled {rest} {q:?}");
    empty()
}

// --- players -----------------------------------------------------------------------------------------

/// `put_players`: players added or updated (a record's sections replace the stored ones)
fn put_players(db: &mut Inner, league: i64, records: Vec<J>) -> R<()> {
    let (mut out, mut moved) = (Vec::with_capacity(records.len()), Vec::new());
    for rec in records {
        let J::Obj(ro) = rec else { continue };
        match ro.get("bio") {
            None => continue,
            Some(J::Obj(b)) if b.get("playerId").is_none() => continue,
            Some(J::Obj(_)) => {}
            Some(J::Arr(a)) if !a.iter().any(|x| eq_s(x, "playerId")) => continue,
            Some(J::Str(s)) if !s.contains("playerId") => continue,
            Some(_) => return fail("TypeError: bio is not a dict"),
        }
        let key = str_of(ro.get("bio").map_or(&json::NULL, |b| b.g("playerId")));
        // `dict(known.get(...), {})`, then each section given replaces the stored one's fields
        let mut m: J = match db.doc(league, "players", &key)? {
            Some(old) => (*old).clone(),
            None => J::empty(),
        };
        for (section, value) in *ro {
            match value {
                J::Obj(mut vo) => {
                    let old = match m.get_mut(&section) {
                        Some(slot) => std::mem::replace(slot, J::Null),
                        None => J::empty(),
                    };
                    let J::Obj(mut oo) = old else { return fail("AttributeError: a stored section is not a dict") };
                    for k in OVERALLS {
                        if let Some(e) = vo.get_mut(k) {
                            if eq_i(e, 0) {
                                if let Some(o) = oo.get(k).filter(|o| o.truthy()) {
                                    *e = o.clone();
                                }
                            }
                        }
                    }
                    merge_into(&mut oo, *vo);
                    m.set(&section, J::Obj(oo));
                }
                v => m.set(&section, v),
            }
        }
        let jt = rules::roster_junior_team(m.at("bio")?)?;
        match m.get_mut("bio") {
            Some(J::Obj(b)) => b.set("juniorTeam", jt),
            _ => return fail("TypeError: bio is not a dict"),
        }
        let team = |p: &J| p.g("bio").g("teamID").as_id().unwrap_or(-1);
        let (was, is, who) = (db.doc(league, "players", &key)?.map_or(-1, |p| team(&p)), team(&m), db.who);
        if let (true, Some(id)) = (was != is, m.g("bio").g("playerId").as_id()) {
            db.moves.note(league, was, id, false, who);
            db.moves.note(league, is, id, true, who);
            moved.push((id, was, is, m.g("bio").gd("jersey", &J::Int(0)).clone()));
        }
        out.push(m);
    }
    super::advance::follow(db, league, &moved)?;
    let n = add_free_agents(db, league, out.iter().collect())?;
    if n > 0 {
        info!("gmc: league {league}: {n} released players added to the free agent pool");
    }
    db.put(league, "players", out)
}
/// `dict(old, **new)` in place. The game sends a section's fields in the stored order, so each is
/// looked for at its own index first.
fn merge_into(old: &mut Obj, new: Obj) {
    for (j, (k, v)) in new.into_iter().enumerate() {
        let at = if j < old.len() && **old.key(j) == *k { Some(j) } else { old.position(&k) };
        match at {
            Some(i) => *old.val_mut(i) = v,
            None => old.push(k, v),
        }
    }
}
/// `add_players`: new players get the next free ids (below NO_PLAYER); the ids in order
fn add_players(db: &mut Inner, league: i64, records: Vec<J>) -> R<Vec<J>> {
    // The game sends a request again when it read no answer: the same new players are the ones already added.
    let body = crate::py::sha256(json::dumps(&J::arr(records.clone()), json::STORED).as_bytes()).to_vec();
    let (who, now) = (db.who, crate::py::now());
    if let Some((was, at, ids)) = db.added.get(&(league, who)) {
        if *was == body && now - at < MAIL_REPEAT_SECONDS as f64 {
            info!("gmc: league {league}: {} players from {who} are already added", ids.len());
            return Ok(ids.clone());
        }
    }
    let mut top: i64 = 0;
    for k in db.doc_map(league, "players")?.keys() {
        if rules::all_digits(k) {
            top = top.max(pint(k)?);
        }
    }
    let (mut ids, mut out) = (Vec::new(), Vec::new());
    for rec in records {
        if rec.as_obj().is_none() || rec.g("bio").as_obj().is_none() {
            continue;
        }
        let mut pid = rec.g("bio").gd("playerId", &J::Int(0)).clone();
        let mut rec = rec;
        let good = pid.int_like().is_some_and(|p| 0 < p && p < NO_PLAYER);
        if !good {
            top += 1;
            pid = J::Int(top);
            let nb = rec.g("bio").with("playerId", pid.clone());
            rec.set("bio", nb);
        }
        ids.push(pid);
        out.push(rec);
    }
    put_players(db, league, out)?;
    db.added.insert((league, who), (body, now, ids.clone()));
    Ok(ids)
}

fn player_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &mut J) -> A {
    if let Some(m) = re!(r"^player/(\d+)/info$").captures(rest) {
        let key = pint(&m[1])?.to_string();
        return ok(match db.doc(league, "players", &key)? {
            Some(rec) if rec.truthy() => {
                let out = served(&rec)?;
                let mut text = Vec::new();
                out.write(&mut text, json::ANSWER);
                if text.len() >= PLAYER_BUFFER {
                    warn!("gmc: league {league} player {key} is {} bytes: a game before 0.33.16 cannot read him", text.len());
                }
                out
            }
            _ => Out::empty(),
        });
    }
    let players_or_b = |b: &mut J| -> R<Vec<J>> {
        b.dget("players")?;
        Ok(take_list(b, "players").unwrap_or_else(|| vec![b.clone()]))
    };
    if re!(r"^player/[^/]+/add$").is_match(rest) {
        let records = players_or_b(b)?;
        return ok(Out::one("playerIds", J::arr(add_players(db, league, records)?)));
    }
    if re!(r"^player/(\d+)/update$").is_match(rest) {
        let records = players_or_b(b)?;
        put_players(db, league, records)?;
        return empty();
    }
    if rest.starts_with("player/update/") {
        b.dget("players")?;
        let records = match take_list(b, "players") {
            Some(v) => v,
            None => iter_or_empty(b.g("players"))?,
        };
        put_players(db, league, records)?;
        return empty();
    }
    if rest == "player/delete" {
        let gone: Vec<String> = {
            let mut seen = HashSet::new();
            iter_or_empty(b.dget("listPlayerId")?)?.iter().map(str_of).filter(|k| seen.insert(k.clone())).collect()
        };
        if !gone.is_empty() {
            db.forget(league, "players");
            db.delete_keys(league, "players", &gone)?;
            mailbox::players_gone(db, league, &gone)?;
        }
        return empty();
    }
    if let Some(m) = re!(r"^player/contract/remaining/(\d+)/list$").captures(rest) {
        let players = db.docs(league, "players")?;
        return ok(Out::one("players", J::arr(rules::contract_remaining(&players, &J::Int(pint(&m[1])?))?)));
    }
    if let Some(m) = re!(r"^player/rookies/(\d+)/promoterookies$").captures(rest) {
        // On a live advance this precedes the final priority period. The game posts
        // its own selections on the following tick. Keep the standalone draft route.
        if !db.advancing(league)? {
            run_draft(db, league, &J::Int(pint(&m[1])? + 1 - 1900))?;
        }
        return empty();
    }
    if let Some(m) = re!(r"^player/draftable/(\d+)$").captures(rest) {
        let players = db.docs(league, "players")?;
        let class = rules::draft_class(&players, &J::Int(pint(&m[1])?))?;
        let ids = class.iter().map(|p| Ok(bio(p)?.at("playerId")?.clone())).collect::<R<_>>()?;
        return ok(Out::one("players", J::arr(ids)));
    }
    if rest == "player/injured/list" {
        let mut out = Vec::new();
        let zero = J::Int(0);
        for x in db.docs(league, "players")? {
            let b = bio(&x)?;
            if lt(&zero, b.gd("injuryDaysLeft", &zero))? || b.gd("imsInjuryStatus", &zero).truthy() {
                out.push(rules::injury_record(b)?);
            }
        }
        return ok(Out::one("players", J::arr(out)));
    }
    info!("gmc: unhandled {rest} {q:?}");
    empty()
}

/// `standings_order`: the picks numbered by the season's standings, worst team first
fn standings_order(db: &mut Inner, league: i64, picks: Vec<Arc<J>>) -> R<Vec<Arc<J>>> {
    let zero = J::Int(0);
    let mut points: HashMap<HK, J> = HashMap::new();
    let stats: Vec<Arc<J>> = db.docs(league, "teamstats")?.into_iter()
        .filter(|d| eq_s(d.g("periodType"), "season") && eq_i(d.gd("league", &zero), 0)).collect();
    // Team stats count seasons from 0: the draft of 2016 (116) comes after season 0. The latest one held up to it.
    let last = picks.first().and_then(|d| d.g("year").as_id()).unwrap_or(0) - (rules::SEASON_YEAR - rules::GAME_YEAR_BASE + 1);
    let season = stats.iter().filter_map(|d| d.gd("year", &zero).as_id()).filter(|y| *y <= last).max().unwrap_or(0);
    for d in stats {
        if eq_i(d.gd("year", &zero), season) {
            let wins = add(d.gd("homewins", &zero), d.gd("awaywins", &zero))?;
            let mut extra = J::Int(0);
            for k in ["homeotlosses", "awayotlosses", "homesolosses", "awaysolosses"] {
                extra = add(&extra, d.gd(k, &zero))?;
            }
            points.insert(hk(d.g("team_id"))?, add(&json::mul_i(&wins, 2)?, &extra)?);
        }
    }
    let mut teams: Vec<J> = Vec::new();
    let mut seen = HashSet::new();
    for d in &picks {
        let t = d.g("origTeamId").clone();
        if seen.insert(hk(&t)?) {
            teams.push(t);
        }
    }
    let teams = sort_by_key(teams, |t| Ok(vec![points.get(&hk(t)?).cloned().unwrap_or(J::Int(0)), t.clone()]), false)?;
    let rank: HashMap<HK, usize> = teams.iter().enumerate().map(|(n, t)| Ok((hk(t)?, n))).collect::<R<_>>()?;
    let n = teams.len() as i64;
    let mut out = Vec::new();
    for d in &picks {
        let round = json::sub(d.gd("round", &J::Int(1)), &J::Int(1))?;
        let r = rank.get(&hk(d.g("origTeamId"))?).copied().unwrap_or(0) as i64;
        out.push(d.with("pickOverAll", add(&json::mul_i(&round, n)?, &J::Int(r))?));
    }
    db.put(league, "draftPick", out.clone())?;
    Ok(shared(out))
}

/// Only retire the board on a committed advance that assigned picks. The order
/// and the owners can change independently in the preceding preparation period.
pub(super) fn finish_draft(db: &mut Inner, league: i64) -> R<()> {
    if let Some(doc) = db.one_text(
        "SELECT p.doc FROM gmc_tick_docs t JOIN gmc_docs p USING (league, coll, key)
         WHERE t.league = ? AND t.coll = 'draftPick' AND p.doc != t.doc
         AND json_extract(t.doc, '$.year') = json_extract(p.doc, '$.year')
         AND json_extract(t.doc, '$.playerIndex') = -1
         AND json_extract(p.doc, '$.playerIndex') >= 0 LIMIT 1",
        [league],
    )? {
        clear_draft_class(db, league, Inner::parse(&doc)?.at("year")?)?;
    }
    Ok(())
}

fn clear_draft_class(db: &mut Inner, league: i64, year: &J) -> R<()> {
    let next_year = addi(year, 1)?;
    let mut aged_out = Vec::new();
    for p in db.docs(league, "players")? {
        let b = bio(&p)?;
        if rules::not_draftable(b, &next_year)? {
            aged_out.push(p.with("bio", b.with("isDraftable", J::Int(0))));
        }
    }
    db.put(league, "players", aged_out)?;
    db.exec("DELETE FROM gmc_docs WHERE league = ? AND coll = 'draftList'", [league])?;
    db.forget(league, "draftList");
    Ok(())
}

/// `run_draft`: the Entry Draft of `year` (years since 1900), made once
fn run_draft(db: &mut Inner, league: i64, year: &J) -> R<()> {
    let m1 = J::Int(-1);
    let mut picks: Vec<Arc<J>> = db.docs(league, "draftPick")?.into_iter().filter(|d| eq(d.g("year"), year)).collect();
    if picks.is_empty() {
        return Ok(());
    }
    for d in &picks {
        if !lt(d.gd("playerIndex", &m1), &J::Int(0))? {
            return Ok(());
        }
    }
    if !db.docs(league, "draftOrder")?.iter().any(|d| eq(d.g("year"), year)) {
        picks = standings_order(db, league, picks)?;
    }
    let zero = J::Int(0);
    let picks = sort_by_key(picks, |d| Ok(vec![d.gd("pickOverAll", &zero).clone()]), false)?;
    let all_players = db.docs(league, "players")?;
    let board: Vec<J> = rules::draft_class(&all_players, year)?.iter().map(|p| Ok(bio(p)?.at("playerId")?.clone())).collect::<R<_>>()?;
    let mut left: HashSet<HK> = rules::hks(board.iter())?;
    let lists_src = sort_by_key(db.docs(league, "draftList")?, |d| Ok(vec![d.gd("rank", &zero).clone()]), false)?;
    let mut lists: HashMap<HK, Vec<J>> = HashMap::new();
    for d in &lists_src {
        lists.entry(hk(d.g("teamId"))?).or_default().push(d.g("consoleKey").clone());
    }
    let players: indexmap::IndexMap<Box<str>, Arc<J>> = db.doc_map(league, "players")?.clone();
    let mut goalies: HashMap<HK, i64> = HashMap::new();
    for p in players.values() {
        let b = bio(p)?;
        if eq_i(b.g("position"), rules::GOALIE) && !lt(b.gd("proTeamID", &m1), &J::Int(0))? {
            *goalies.entry(hk(b.g("proTeamID"))?).or_default() += 1;
        }
    }
    let mut drafted_goalies: HashMap<HK, i64> = HashMap::new();
    let is_goalie = |pid: &J| -> R<bool> {
        Ok(match players.get(str_of(pid).as_str()) {
            Some(rec) if rec.truthy() => eq_i(bio(rec)?.g("position"), rules::GOALIE),
            _ => false,
        })
    };
    let (mut made, mut changed) = (Vec::new(), Vec::new());
    for pick in &picks {
        let owner = match pick.get("owner") {
            Some(o) => o.clone(),
            None => pick.g("origTeamId").clone(),
        };
        let ok_owner = hk(&owner)?;
        let allowed = |pid: &J, dg: &HashMap<HK, i64>, g: &HashMap<HK, i64>| -> R<bool> {
            if !is_goalie(pid)? {
                return Ok(true);
            }
            Ok(dg.get(&ok_owner).copied().unwrap_or(0) < DRAFT_GOALIES && g.get(&ok_owner).copied().unwrap_or(0) < ORG_GOALIES)
        };
        let mut choice = None;
        for i in lists.get(&ok_owner).map(Vec::as_slice).unwrap_or(&[]) {
            if left.contains(&hk(i)?) && allowed(i, &drafted_goalies, &goalies)? {
                choice = Some(i.clone());
                break;
            }
        }
        if choice.is_none() {
            for i in &board {
                if left.contains(&hk(i)?) && allowed(i, &drafted_goalies, &goalies)? {
                    choice = Some(i.clone());
                    break;
                }
            }
        }
        let Some(choice) = choice else { break };
        left.remove(&hk(&choice)?);
        made.push(pick.with("playerIndex", choice.clone()));
        let rec = players.get(str_of(&choice).as_str()).filter(|r| r.truthy());
        if let Some(rec) = rec {
            let b = bio(rec)?;
            if eq_i(b.g("position"), rules::GOALIE) {
                *drafted_goalies.entry(ok_owner.clone()).or_default() += 1;
                *goalies.entry(ok_owner.clone()).or_default() += 1;
            }
            let mut nb = b.clone();
            for (k, v) in [
                ("proTeamID", owner.clone()),
                ("draftTeam", owner.clone()),
                ("draftYear", year.clone()),
                ("draftRound", pick.gd("round", &J::Int(1)).clone()),
                ("draftPosition", addi(pick.gd("pickOverAll", &zero), 1)?),
                ("isDraftable", J::Int(0)),
                ("contStatus", J::Int(0)),
                ("contCurrLen", J::Int(ENTRY_LEVEL_SEASONS)),
                ("contCurrVal", max2(b.gd("contCurrVal", &zero), &J::Int(rules::MIN_CONTRACT_UNITS))?.clone()),
                ("contCurr2Way", J::Int(1)),
                ("wiYearFirstSigned", json::sub(year, &J::Int(1))?),
            ] {
                nb.set(k, v);
            }
            changed.push(rec.with("bio", nb));
        }
    }
    let n = made.len();
    db.put(league, "draftPick", made)?;
    let drafted = rules::hks(changed.iter().map(|p| p.g("bio").g("playerId")))?;
    let mut rookies = Vec::new();
    for r in db.docs(league, "rookies")? {
        if drafted.contains(&hk(r.g("playerId"))?) {
            let team = changed
                .iter()
                .find(|p| eq(p.g("bio").g("playerId"), r.g("playerId")))
                .map(|p| p.g("bio").g("draftTeam").clone())
                .ok_or_else(|| Fail("StopIteration".into()))?;
            rookies.push(with(&r, "draftTeam", team)?);
        }
    }
    db.put(league, "players", changed)?;
    db.put(league, "rookies", rookies)?;
    clear_draft_class(db, league, year)?;
    info!("gmc: league {league} Entry Draft {}: {n} picks made", json::repr(&addi(year, 1900)?));
    Ok(())
}

fn default_draft_list(db: &mut Inner, league: i64, team: i64) -> R<Vec<J>> {
    let Some(year) = coming_draft(db, league)? else { return Ok(Vec::new()) };
    let players = db.docs(league, "players")?;
    // Project the missing board from the rookie evaluations, retaining overall
    // order for ties without changing the separate scouting class.
    let values: HashMap<_, _> = db.docs(league, "rookies")?.iter().filter_map(|r| {
        Some((r.g("playerId").int_like()?, r.g("adjTradEval").int_like()?))
    }).collect();
    let mut board = rules::draft_class(&players, &year)?;
    board.sort_by_key(|p| std::cmp::Reverse(p.g("bio").g("playerId").int_like()
        .and_then(|id| values.get(&id).copied()).unwrap_or(0)));
    board.iter()
        .enumerate()
        .map(|(n, p)| Ok(jobj! {"consoleKey" => bio(p)?.at("playerId")?.clone(), "rank" => n + 1, "teamId" => team}))
        .collect()
}

/// `stamped_news`: posted news gets its own id, the poster and the time
fn stamped_news(db: &mut Inner, league: i64, items: Vec<J>, me: i64) -> R<Vec<J>> {
    let ids: Vec<J> = db.docs(league, "newsItems")?.iter().map(|d| d.gd("newsItemId", &J::Int(0)).clone()).collect();
    let top = max_of(ids.iter(), J::Int(0))?;
    let now = rules::sent_now();
    let mut out = Vec::new();
    for (i, x) in items.into_iter().enumerate() {
        let mut x = x;
        if !x.g("newsItemId").truthy() {
            x.set("newsItemId", add(&addi(&top, 1)?, &J::from(i))?);
        }
        if eq_i(x.gd("senderId", &J::Int(-1)), -1) && me != 0 && !eq_i(x.g("msgtype"), 5) {
            x.set("senderId", J::Int(me));
        }
        if !x.g("creationYear").truthy() {
            for (k, v) in &now {
                x.set(k, v.clone());
            }
        }
        out.push(x);
    }
    Ok(out)
}

/// How many of a list's last records its game buffer holds: a longer answer reads as "error: connection", and these
/// lists grow with every advance and are asked for whole.
fn newest_that_fit(root: &str, records: &[Arc<J>]) -> usize {
    let (bytes, most) = match root {
        "newsItems" | "awards" => (102_400, usize::MAX),
        "leaguetransaction" => (307_200, 500),
        "mailBoxItem" => (122_880, usize::MAX),
        _ => return records.len(),
    };
    let mut left = bytes - 256;
    records.iter().rev().take(most).take_while(|d| {
        let n = json::dumps(d, json::STORED).len() + 1;
        let fits = n <= left;
        left -= n.min(left);
        fits
    }).count()
}

// --- every other collection --------------------------------------------------------------------------

fn collection_route(db: &mut Inner, league: i64, rest: &str, q: &Q, b: &mut J, me: i64, commish: bool, expanded: bool) -> A {
    let mut parts: Vec<&str> = rest.split('/').collect();
    if parts.len() == 4 && parts[0] == "team" && parts[2].to_lowercase() == "draftpick" {
        parts = parts[2..].to_vec();
        if parts.last() == Some(&"update") && b.as_obj().is_some() {
            let mut years: Vec<J> = Vec::new();
            let mut seen = HashSet::new();
            for x in iter_or_empty(b.g("draftPick"))? {
                if x.as_obj().is_some() {
                    let y = x.g("year").clone();
                    if seen.insert(hk(&y)?) && !y.is_null() {
                        years.push(y);
                    }
                }
            }
            db.put(league, "draftOrder", years.into_iter().map(|y| J::obj(vec![("year".into(), y)])).collect())?;
        }
    }
    let name = parts[0].to_lowercase();
    let Some((root, ids)) = collection(&name) else {
        info!("gmc: unhandled {rest} {q:?} {}", crate::py::cut(&json::repr(b), 200));
        return empty();
    };
    let mut verb = *parts.last().unwrap_or(&"");
    if name == "scoutstaff" && parts.len() == 3 && parts[1] == "update" {
        verb = "update";
    }
    if rest == "draftpick/deleteolddata" {
        let coming = coming_draft(db, league)?;
        let zero = J::Int(0);
        let mut gone = Vec::new();
        if let Some(c) = &coming {
            for (k, d) in db.doc_map(league, root)?.iter() {
                if lt(d.gd("year", &zero), c)? {
                    gone.push(k.to_string());
                }
            }
        }
        if !gone.is_empty() {
            db.forget(league, root);
            db.delete_keys(league, root, &gone)?;
        }
        return empty();
    }
    if rest == "scoutmisc/update/seasoncompletevalue" && q.get("pct").is_some_and(|p| rules::all_digits(p)) {
        let pct = qint_str(&q["pct"])?;
        let recs = db.docs(league, root)?.iter().map(|d| with(d, "seasonCompletionPct", J::Int(pct))).collect::<R<_>>()?;
        db.put(league, root, recs)?;
        return empty();
    }
    let mut q = q.clone();
    let team = if parts.len() == 3 && is_int(parts[1]) { Some(pint(parts[1])?) } else { None };
    if let Some(t) = team {
        q.insert("teamid".into(), t.to_string());
    }
    if parts.len() == 4 && parts[1] == "player" && is_int(parts[2]) {
        q.insert("player".into(), parts[2].to_string());
    }
    if verb == "list" {
        let mut records: Vec<Arc<J>> = if ids.is_none() {
            let keys = db.log_keys(league, root)?;
            let map = db.doc_map(league, root)?;
            let stored = keys.iter().filter_map(|k| Some((k, map.get(k.as_str())?.clone())));
            if root == "leaguetransaction" {
                // The game posts every transaction with the id 1000 and shows the highest id first; its sort
                // (sub_83129678) scrambles equal ids. Each gets its place in the log.
                stored.map(|(k, d)| Ok(Arc::new(with(&d, "leaguetransactionId", J::Int(pint(k.trim_start_matches('#'))?))?))).collect::<R<_>>()?
            } else {
                stored.map(|(_, d)| d).collect()
            }
        } else {
            db.docs(league, root)?
        };
        records.retain(|d| rules::matches(d, &q));
        if root == "mailBoxItem" {
            records = mailbox::own_mail(db, league, records, me, commish)?;
        }
        if root == "draftList" && records.is_empty() && team.is_none() {
            if let Some(t) = q.get("teamId").filter(|t| rules::all_digits(t.trim_start_matches('-'))) {
                records = shared(default_draft_list(db, league, qint_str(t)?)?);
            }
        }
        if root == "draftList" {
            records.sort_by_key(|d| d.g("rank").int_like().unwrap_or(0));
        }
        if root == "playerworth" && records.is_empty() {
            records = shared(rules::PLAYER_WORTH.iter().enumerate().map(|(k, v)| jobj! {"consoleKey" => k, "keyValue" => *v}).collect());
        }
        if root == "draftPick" {
            let zero = J::Int(0);
            records = sort_by_key(records, |d| {
                Ok(vec![d.gd("year", &zero).clone(), d.gd("round", &zero).clone(), d.gd("pickOverAll", &zero).clone()])
            }, false)?;
        }
        if q.get("count").map(String::as_str) == Some("true") {
            return ok(jobj! {"number" => records.len()});
        }
        let first = match q.get("firstResult").or_else(|| q.get("firstresult")) {
            Some(v) => qint_str(v)?,
            None => 0,
        };
        let count = [q.get("maxResults"), q.get("maxRecords"), q.get("numrecords")].into_iter().flatten().find(|v| !v.is_empty());
        let stop = match count {
            Some(c) => Some(first.saturating_add(qint_str(c)?)),
            None => None,
        };
        let (mut a, z) = json::slice(records.len(), first, stop);
        if stop.is_none() {
            a = z - newest_that_fit(root, &records[a..z]);
        }
        let compact = rules::COMPACT.contains(&root);
        let out: Vec<Out> = records[a..z]
            .iter()
            .map(|d| {
                let owned = rules::own(d, league);
                match (owned, compact) {
                    (Some(o), true) => Out::J(rules::compact(&o)),
                    (Some(o), false) => Out::J(o),
                    (None, true) => Out::J(rules::compact(d)),
                    (None, false) => Out::Rec(d.clone()),
                }
            })
            .collect();
        return if out.is_empty() { empty() } else { ok(Out::Obj(vec![(root, Out::Arr(out))])) };
    }
    if ["add", "update", "addupdate", "addOrUpdate", "Update"].contains(&verb) {
        if b.as_obj().is_none() {
            return fail("TypeError: 'NoneType' object is not iterable");
        }
        let items: Vec<J> = match take_list(b, root) {
            Some(v) => v,
            None => match b.g(root) {
                J::Null => {
                    let first_list = b.as_obj().and_then(|o| o.iter().position(|(_, v)| matches!(v, J::Arr(_))));
                    match first_list {
                        Some(i) => {
                            let k = b.as_obj().map(|o| o.key(i).clone()).unwrap_or_else(|| Key::from(""));
                            take_list(b, &k).unwrap_or_default()
                        }
                        None if b.truthy() => vec![b.clone()],
                        None => Vec::new(),
                    }
                }
                other => iter_or_empty(other)?,
            },
        };
        let mut items: Vec<J> = items
            .into_iter()
            .filter(|x| x.as_obj().is_some())
            .map(|x| if x.has("competitionId") { x.with("competitionId", J::Int(league)) } else { x })
            .collect();
        if root == "draftPick" {
            let mut stored: HashMap<Vec<HK>, Arc<J>> = HashMap::new();
            for d in db.docs(league, root)? {
                stored.insert(vec![hk(d.g("year"))?, hk(d.g("round"))?, hk(d.g("origTeamId"))?], d);
            }
            for x in &mut items {
                let k = vec![hk(x.g("year"))?, hk(x.g("round"))?, hk(x.g("origTeamId"))?];
                let old = stored.get(&k).map(Arc::as_ref);
                if let Some(s) = old {
                    x.set("consoleKey", s.at("consoleKey")?.clone());
                }
                if expanded {
                    if let Some(owner) = super::repair::pick_owner(x, old) {
                        x.set("owner", J::Int(owner));
                    }
                }
            }
        }
        if rest == "scoutstaff/update/target" {
            items = items
                .into_iter()
                .map(|x| J::obj(x.as_obj().map(|o| o.iter().filter(|(k, _)| &***k == "teamId" || k.starts_with("scoutTarget")).map(|(k, v)| (k.clone(), v.clone())).collect::<Obj>()).unwrap_or_default()))
                .collect();
        }
        if ids.is_some() {
            let mut known: HashMap<String, Arc<J>> = HashMap::new();
            for d in db.docs(league, root)? {
                known.insert(doc_key(root, &d, 0)?, d);
            }
            let mut out = Vec::with_capacity(items.len());
            for x in items {
                out.push(match known.get(&doc_key(root, &x, 0)?) {
                    Some(old) => merged(old, obj_of(&x)?)?,
                    None => x,
                });
            }
            items = out;
        }
        if root == "newsItems" && verb == "add" {
            items = stamped_news(db, league, items, me)?;
        }
        if root == "mailBoxItem" && !commish {
            let from = mail_sender(db, league, me)?;
            items.retain(|x| {
                let ok = mailbox::members_own(x, &verb);
                if !ok {
                    info!("gmc: league {league} {} mail from {me} dropped: not his to post", json::repr(x.g("mailBoxItemType")));
                }
                ok
            });
            for x in items.iter_mut() {
                x.set("senderId", J::Int(from));
                x.set("mailBoxItemId", J::Int(-1));
            }
        }
        if root == "mailBoxItem" && verb == "add" {
            let held = db.docs(league, root)?;
            items.retain(|x| !mailbox::is_accept_copy(&held, x));
            if !(commish && db.advancing(league)?) {
                // The accepting GM's game posts its own copy of the trade next to `trades/<id>/accept`. The copy alone
                // accepts an offer he holds, and is nothing without one (the offer was withdrawn or turned down).
                let (copies, rest): (Vec<J>, Vec<J>) = items.into_iter().partition(|x| eq_s(x.g("mailBoxItemType"), TRADE_ACCEPTED));
                items = rest;
                for x in copies {
                    let offer = held.iter().find(|d| mailbox::is_offer(d) && eq(d.g("metaData"), x.g("metaData")));
                    match offer {
                        Some(d) if mailbox::may_accept(db, league, d, me)? => {
                            info!("gmc: league {league} trade {} accepted by {me}'s own copy", str_of(d.g("mailBoxItemId")));
                            replace_mail(db, league, with(&with(d, "mailBoxItemType", J::s(TRADE_ACCEPTED))?, "status", J::s("unread"))?)?;
                        }
                        _ => info!("gmc: league {league} accepted trade posted by {me} dropped: no such offer to him"),
                    }
                }
            }
        }
        if root == "mailBoxItem" {
            let top = mail_top(db, league)?;
            let now = rules::sent_now();
            for x in items.iter_mut() {
                let id = x.gd("mailBoxItemId", &J::Int(-1));
                if eq_i(id, -1) || id.is_null() {
                    let id = db.next_id(league, "mail", top)?;
                    x.set("mailBoxItemId", J::Int(id));
                } else if let Some(id) = id.as_id() {
                    db.note_id(league, "mail", id)?;
                }
                if verb == "add" && !rules::sent_time_ok(x) {
                    for (k, v) in &now {
                        x.set(k, v.clone());
                    }
                }
            }
        }
        db.put(league, root, items)?;
        return empty();
    }
    if ["delete", "deleteall", "drop"].contains(&verb) {
        let filtered = verb == "delete" && !b.truthy() && q.keys().any(|k| rules::is_filter(k));
        if !filtered && (verb == "deleteall" || !b.truthy()) {
            if verb != "delete" && !commish {
                info!("gmc: league {league} {rest} from {me} refused: not its commissioner");
                return err(403, "commissioner only");
            }
            db.exec("DELETE FROM gmc_docs WHERE league = ? AND coll = ?", rusqlite::params![league, root])?;
            db.forget(league, root);
            return empty();
        }
        let stored: Vec<(String, Arc<J>)> = db.doc_map(league, root)?.iter().map(|(k, d)| (k.to_string(), d.clone())).collect();
        let mut gone = Vec::new();
        if filtered {
            for (k, d) in &stored {
                if rules::matches(d, &q) {
                    gone.push(k.clone());
                }
            }
        } else {
            let bo = obj_of(b)?;
            let mut gone_players = HashSet::new();
            for (k, v) in bo.iter() {
                // settled contract offers go as plain player ids: {"contractoffers": [100, 101]}
                if let (true, J::Arr(a)) = (k.to_lowercase() == root.to_lowercase(), v) {
                    for x in a.iter().filter(|x| x.as_id().is_some()) {
                        gone_players.insert(hk(x)?);
                    }
                }
                if k.to_lowercase().starts_with("listplayer") {
                    let (J::Arr(_) | J::Obj(_) | J::Str(_)) = v else { return fail("TypeError: not iterable") };
                    for x in iter_or_empty(v)? {
                        gone_players.insert(hk(&x)?);
                    }
                }
            }
            let mut gone_keys = HashSet::new();
            for (_, v) in bo.iter() {
                if let J::Arr(a) = v {
                    for x in a.iter().filter(|x| x.as_obj().is_some()) {
                        gone_keys.insert(doc_key(root, x, 0)?);
                    }
                }
            }
            for (k, d) in &stored {
                if !rules::matches(d, &q) {
                    continue;
                }
                if gone_players.contains(&hk(d.g("playerId"))?) || gone_keys.contains(&doc_key(root, d, 0)?) {
                    gone.push(k.clone());
                }
            }
        }
        db.delete_keys(league, root, &gone)?;
        return empty();
    }
    info!("gmc: unhandled {rest} {q:?} {}", crate::py::cut(&json::repr(b), 200));
    empty()
}
