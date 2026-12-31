//! The parts of gmc_template32.py that gmc_roster.py uses (roster.rs): the roster database's player
//! lookups and records, a team's roster record (lines made from positions and overalls when the
//! roster's are not whole), the GM data's salaries and the 32-team template's check.

use super::json::{self, add, eq, fail, hk, lt, max2, mul_i, sort_by_key, str_of, Fail, Key, Obj, HK, J, R};
use super::rules::bio;
use super::roster::Tables;
use rinkside_datatools::gmc_template::{self as gt, Rec, Tab};
use rinkside_datatools::pyjson::Value as PV;
use std::collections::{HashMap, HashSet};

const LEAGUE_TEAMS: i64 = 64;
const NHL: i64 = 32;
const MONEY_UNIT: i64 = 5000;

/// An IndexError apart from other failures: roster_from_rows falls back on made-up lines for it.
pub(super) enum Bad {
    Index,
    Fail(Fail),
}

impl From<Fail> for Bad {
    fn from(f: Fail) -> Bad {
        Bad::Fail(f)
    }
}

impl From<Bad> for Fail {
    fn from(b: Bad) -> Fail {
        match b {
            Bad::Index => Fail("IndexError: list index out of range".into()),
            Bad::Fail(f) => f,
        }
    }
}

// --- Python's values over the tables' -------------------------------------------------------------

fn j(v: &PV) -> J {
    match v {
        PV::Null => J::Null,
        PV::Bool(b) => J::Bool(*b),
        PV::Int(i) => i64::try_from(*i).map(J::Int).unwrap_or_else(|_| J::Big(Box::new(i.to_string()))),
        PV::Float(f) => J::Float(*f),
        PV::Str(s) => J::s(s.clone()),
        PV::List(l) => J::arr(l.iter().map(j).collect()),
        PV::Obj(o) => J::obj(o.iter().map(|(k, v)| (Key::from(k.as_str()), j(v))).collect::<Obj>()),
    }
}

pub(super) fn num(r: &Rec, k: &str) -> R<i128> {
    r.num(k).map_err(Fail)
}

pub(super) fn table<'a>(e: &'a Tables, name: &str) -> R<&'a Tab> {
    e.get(name).ok_or_else(|| Fail(format!("KeyError: '{name}'")))
}

/// `exhibition(E)`: link index -> link, game id -> bio, ratings, gear
pub(super) struct X<'a> {
    pub(super) players: HashMap<i128, Rec<'a>>,
    pub(super) bio: HashMap<i128, Rec<'a>>,
    skaters: HashMap<i128, Rec<'a>>,
    goalies: HashMap<i128, Rec<'a>>,
    sgear: HashMap<i128, Rec<'a>>,
    ggear: HashMap<i128, Rec<'a>>,
}

fn by<'a>(e: &'a Tables, name: &str, key: &str) -> R<HashMap<i128, Rec<'a>>> {
    table(e, name)?.recs().map(|r| Ok((num(&r, key)?, r))).collect()
}

pub(super) fn exhibition(e: &Tables) -> R<X<'_>> {
    Ok(X {
        players: by(e, "exhibitionplayers", "index")?,
        bio: by(e, "exhibitionplayerbiotable", "game_id")?,
        skaters: by(e, "exhibitionskaterai", "game_id")?,
        goalies: by(e, "exhibitiongoalieai", "game_id")?,
        sgear: by(e, "exhibitionskaterequipment", "game_id")?,
        ggear: by(e, "exhibitiongoalieequipment", "game_id")?,
    })
}

impl X<'_> {
    /// The world id of a roster row's player (None without his link).
    pub(super) fn world(&self, r: &Rec) -> R<Option<i128>> {
        match self.players.get(&num(r, "playerindex")?) {
            Some(p) => Ok(Some(num(p, "playerid")?)),
            None => Ok(None),
        }
    }
}

/// `{k: gear.get(k, 0) for k in keys}`
fn gear(g: Option<&Rec>, keys: impl Iterator<Item = String>) -> J {
    J::obj(keys.map(|k| {
        let v = g.and_then(|g| g.opt(&k)).map_or(J::Int(0), j);
        (Key::from(k.as_str()), v)
    }).collect::<Obj>())
}

/// `player_record(X, r, player_id)`: the template record of roster row `r`'s player (his link known);
/// None without a bio or ratings.
pub(super) fn player_record(x: &X, r: &Rec, player_id: i128) -> R<Option<J>> {
    let p = x.players[&num(r, "playerindex")?];
    let pid = num(&p, "playerid")?;
    let Some(b) = x.bio.get(&pid) else { return Ok(None) };
    let mut rb = j(&gt::bio_of(*b, player_id).map_err(Fail)?);
    let cont = max2(rb.at("contStatus")?, &J::Int(0))?.clone();
    rb.set("contStatus", cont);
    let draft = num(b, "draftteam")?;
    rb.set("draftTeam", J::Int(if (0..62).contains(&draft) { draft as i64 } else { -1 }));
    let mut rec = Obj::default();
    rec.push(Key::from("bio"), rb);
    let goalie = b.get("position").map_err(Fail)? == PV::Int(gt::GOALIE_POSITION) || p.get("table").map_err(Fail)? == PV::Int(gt::GOALIE);
    if goalie && x.goalies.contains_key(&pid) {
        rec.push(Key::from("attributesGoalie"), j(&gt::goalie_of(x.goalies[&pid]).map_err(Fail)?));
        rec.push(Key::from("equipmentGoalie"), gear(x.ggear.get(&pid), gt::goalie_gear().into_iter()));
    } else if let Some(s) = x.skaters.get(&pid) {
        rec.push(Key::from("attributesSkater"), j(&gt::skater_of(*s, num(b, "position")?).map_err(Fail)?));
        rec.push(Key::from("equipmentSkater"), gear(x.sgear.get(&pid), gt::SKATER_GEAR.split(' ').map(String::from)));
    } else {
        return Ok(None);
    }
    Ok(Some(J::obj(rec)))
}

/// `{w: gt.bio_of(b, 0, None) for w, b in X["bio"].items()}`
pub(super) fn bios(x: &X) -> R<HashMap<i128, J>> {
    x.bio.iter().map(|(w, b)| Ok((*w, j(&gt::bio_of(*b, 0).map_err(Fail)?)))).collect()
}

// --- players -----------------------------------------------------------------------------------

/// gmc_template32.overall
pub(super) fn overall(p: &J) -> R<J> {
    let a = [p.dget("attributesSkater")?, p.dget("attributesGoalie")?].into_iter().find(|a| a.truthy());
    match a {
        None => Ok(J::Int(0)),
        Some(a @ J::Obj(_)) => Ok(a.gd("p_overall", a.gd("g_overall", &J::Int(0))).clone()),
        Some(_) => fail("AttributeError: get"),
    }
}

/// gmc_template32.position
pub(super) fn position(p: &J) -> R<&'static str> {
    let v = bio(p)?.at("position")?;
    hk(v)?;
    Ok(match v.as_id() {
        Some(1) => "LW",
        Some(2) => "RW",
        Some(3) => "D",
        Some(4) => "G",
        _ => "C",
    })
}

/// gmc_roster.kind
pub(super) fn kind(p: &J) -> R<&'static str> {
    Ok(match position(p)? {
        "G" => "G",
        "D" => "D",
        _ => "F",
    })
}

pub(super) fn pid(p: &J) -> R<J> {
    Ok(bio(p)?.at("playerId")?.clone())
}

// --- rosters (gmc_template32.roster_of and its helpers) ----------------------------------------

fn sorted_refs<'a>(players: Vec<&'a J>, reverse: bool) -> R<Vec<&'a J>> {
    sort_by_key(players, |p| Ok(vec![overall(p)?]), reverse)
}

/// `dress`: the 20 a team dresses, 2 goalies, 6 defencemen and 12 forwards, the best of each.
fn dress<'a>(players: &[&'a J]) -> R<Vec<&'a J>> {
    let best = sorted_refs(players.to_vec(), true)?;
    let (mut g, mut d, mut f) = (Vec::new(), Vec::new(), Vec::new());
    for &p in &best {
        match kind(p)? {
            "G" => g.push(p),
            "D" => d.push(p),
            _ => f.push(p),
        }
    }
    let mut out: Vec<&J> = g.into_iter().take(2).chain(d.into_iter().take(6)).chain(f.into_iter().take(12)).collect();
    let mut rest = Vec::new();
    for &p in &best {
        if !out.iter().any(|o| std::ptr::eq(*o, p)) && position(p)? != "G" {
            rest.push(p);
        }
    }
    let room = 20 - out.len();
    out.extend(rest.into_iter().take(room));
    Ok(out)
}

type Lines = HashMap<String, J>;

/// `lineup`: four lines and three pairs without a player twice, the special teams and shootout
/// from them. IndexError when the dressed players can't fill them.
fn lineup(dressed: &[&J]) -> Result<Lines, Bad> {
    let best = sorted_refs(dressed.to_vec(), true)?;
    let mut pos = Vec::new();
    for &p in &best {
        pos.push((p, position(p)?));
    }
    let goalies: Vec<&J> = pos.iter().filter(|x| x.1 == "G").map(|x| x.0).collect();
    let defence: Vec<&J> = pos.iter().filter(|x| x.1 == "D").map(|x| x.0).collect();
    let mut left: Vec<(&J, &str)> = pos.iter().filter(|x| x.1 != "G" && x.1 != "D").copied().collect();
    let mut pick = |want: &str| -> Result<&J, Bad> {
        let i = left.iter().position(|x| x.1 == want).unwrap_or(0);
        if left.is_empty() {
            return Err(Bad::Index);
        }
        Ok(left.remove(i).0)
    };
    let mut lines: Vec<Vec<&J>> = Vec::new();
    for want in ["C", "LW", "RW"] {
        lines.push((0..4).map(|_| pick(want)).collect::<Result<_, _>>()?);
    }
    let at = |v: &[&J], i: usize| -> Result<J, Bad> { Ok(pid(v.get(i).ok_or(Bad::Index)?)?) };
    let mut out = Lines::new();
    out.insert("g1".into(), at(&goalies, 0)?);
    out.insert("g2".into(), at(&goalies, 1)?);
    let (c, lw, rw) = (&lines[0], &lines[1], &lines[2]);
    for n in 0..4 {
        out.insert(format!("l{}c", n + 1), at(c, n)?);
        out.insert(format!("l{}lw", n + 1), at(lw, n)?);
        out.insert(format!("l{}rw", n + 1), at(rw, n)?);
    }
    for n in 0..3 {
        out.insert(format!("l{}ld", n + 1), at(&defence, 2 * n)?);
        out.insert(format!("l{}rd", n + 1), at(&defence, 2 * n + 1)?);
    }
    let d = &defence;
    for (n, u) in ["pp1", "pp2"].into_iter().enumerate() {
        for (s, v) in [("c", at(c, n)?), ("lw", at(lw, n)?), ("rw", at(rw, n)?), ("ld", at(d, 2 * n)?), ("rd", at(d, 2 * n + 1)?)] {
            out.insert(format!("{u}{s}"), v);
        }
    }
    for (n, u) in ["pp4_1", "pp4_2"].into_iter().enumerate() {
        for (s, v) in [("c", at(c, n)?), ("lw", at(lw, n)?), ("ld", at(d, 2 * n)?), ("rd", at(d, 2 * n + 1)?)] {
            out.insert(format!("{u}{s}"), v);
        }
    }
    for (n, u) in ["pk3_1", "pk3_2"].into_iter().enumerate() {
        for (s, v) in [("c", at(c, n + 1)?), ("ld", at(d, 2 * n)?), ("rd", at(d, 2 * n + 1)?)] {
            out.insert(format!("{u}{s}"), v);
        }
    }
    for (n, u) in ["pk4_1", "pk4_2"].into_iter().enumerate() {
        for (s, v) in [("c", at(c, n + 1)?), ("lw", at(rw, n + 1)?), ("ld", at(d, 2 * n)?), ("rd", at(d, 2 * n + 1)?)] {
            out.insert(format!("{u}{s}"), v);
        }
    }
    for (n, u) in ["ot_1", "ot_2", "ot_3"].into_iter().enumerate() {
        for (s, v) in [("c", at(c, n)?), ("lw", at(lw, n)?), ("ld", at(d, 2 * n)?), ("rd", at(d, 2 * n + 1)?)] {
            out.insert(format!("{u}{s}"), v);
        }
    }
    for (n, v) in [at(c, 0)?, at(lw, 0)?, at(rw, 0)?, at(c, 1)?, at(lw, 1)?].into_iter().enumerate() {
        out.insert(format!("s{}", n + 1), v);
    }
    out.insert("x1".into(), at(c, 0)?);
    out.insert("x2".into(), at(lw, 0)?);
    Ok(out)
}

/// gmc_template32.REGULAR: the four lines, three pairs and two goalies
fn regular() -> Vec<String> {
    let mut v: Vec<String> = (1..5).flat_map(|n| ["c", "lw", "rw"].map(|s| format!("l{n}{s}"))).collect();
    v.extend((1..4).flat_map(|n| ["ld", "rd"].map(|s| format!("l{n}{s}"))));
    v.extend(["g1".into(), "g2".into()]);
    v
}

/// `lines_ok`: lines a GM's game takes (20 dressed, 2 goalies, every slot one of them, the regular
/// slots 20 different players, the goalies in goal).
fn lines_ok(lines: &Lines, dressed: &HashSet<HK>, positions: &HashMap<HK, &str>) -> R<bool> {
    if dressed.len() != 20 || dressed.iter().filter(|i| positions.get(*i) == Some(&"G")).count() != 2 {
        return Ok(false);
    }
    let none = J::Int(-1);
    for s in gt::LINE_SLOTS.split(' ') {
        if !dressed.contains(&hk(lines.get(s).unwrap_or(&none))?) {
            return Ok(false);
        }
    }
    let mut seen = HashSet::new();
    for s in regular() {
        seen.insert(hk(lines.get(&s).ok_or_else(|| Fail(format!("KeyError: '{s}'")))?)?);
    }
    let g = |s: &str| -> R<Option<&str>> { Ok(positions.get(&hk(lines.get(s).unwrap_or(&none))?).copied()) };
    Ok(seen.len() == 20 && g("g1")? == Some("G") && g("g2")? == Some("G"))
}

/// `(p.get("attributesSkater") or {}).get("p_style", (p.get("attributesGoalie") or {}).get("g_style", 0))`
fn style(p: &J) -> R<J> {
    let get = |k: &str, field: &str, default: &J| -> R<J> {
        match p.dget(k)? {
            a if !a.truthy() => Ok(default.clone()),
            a @ J::Obj(_) => Ok(a.gd(field, default).clone()),
            _ => fail("AttributeError: get"),
        }
    };
    let g = get("attributesGoalie", "g_style", &J::Int(0))?;
    get("attributesSkater", "p_style", &g)
}

fn pad(mut vals: Vec<J>, fill: i64) -> J {
    let room = gt::ROSTER_SIZE.saturating_sub(vals.len());
    vals.extend(std::iter::repeat_n(J::Int(fill), room));
    J::arr(vals)
}

/// `roster_of`: a team's roster record of `players`, `dressed` (else `dress`) dressed, `lines` (else a
/// lineup of the dressed players' positions and overalls).
pub(super) fn roster_of(key: i64, players: &[&J], lines: Option<Lines>, dressed: Option<Vec<&J>>) -> Result<J, Bad> {
    let (mut goalies, mut skaters) = (Vec::new(), Vec::new());
    for &p in players {
        if position(p)? == "G" {
            goalies.push(p);
        } else {
            skaters.push(p);
        }
    }
    let mut order = sorted_refs(goalies, true)?;
    order.extend(sorted_refs(skaters, true)?);
    let dressed = match dressed {
        Some(d) => d,
        None => dress(players)?,
    };
    let ids: HashSet<HK> = dressed.iter().map(|p| hk(&pid(p)?)).collect::<R<_>>()?;
    let col = |f: &dyn Fn(&J) -> R<J>| -> R<Vec<J>> { order.iter().map(|p| f(p)).collect() };
    let player_ids = col(&|p| pid(p))?;
    let status = col(&|p| Ok(J::Int(ids.contains(&hk(&pid(p)?)?) as i64)))?;
    let jerseys = col(&|p| Ok(bio(p)?.at("jersey")?.clone()))?;
    let styles = col(&style)?;
    let zeros = vec![J::Int(0); order.len()];
    let mut roster = Obj::default();
    for (k, v) in [("numPlayers", J::from(order.len())), ("teamId", J::Int(key)), ("playerID", pad(player_ids, -1)),
        ("rosterStatus", pad(status, 0)), ("jerseys", pad(jerseys, 0)), ("playerStyles", pad(styles, 0)),
        ("isCaptain", pad(zeros.clone(), 0)), ("isAssistant", pad(zeros, 0))] {
        roster.push(Key::from(k), v);
    }
    let lines = match lines {
        Some(l) => l,
        None => lineup(&dressed)?,
    };
    for s in gt::LINE_SLOTS.split(' ') {
        roster.push(Key::from(s), lines.get(s).cloned().unwrap_or(J::Int(-1)));
    }
    Ok(J::obj(roster))
}

/// `roster_from_rows`: `key`'s roster record of `players`, with the roster rows' lines, dressed
/// players and captains when they are whole, else made from positions and overalls.
pub(super) fn roster_from_rows(key: i64, rows: &[Rec], players: &[&J], x: &X) -> Result<J, Bad> {
    let mut ids: HashMap<i128, J> = HashMap::new();
    let mut positions: HashMap<HK, &str> = HashMap::new();
    for &p in players {
        if let Some(w) = bio(p)?.at("worldPlayerID")?.as_id() {
            ids.insert(w as i128, pid(p)?);
        }
    }
    for &p in players {
        positions.insert(hk(&pid(p)?)?, position(p)?);
    }
    let mut world = Vec::with_capacity(rows.len());
    for r in rows {
        world.push(x.world(r)?.ok_or_else(|| Fail("KeyError: playerindex".into()))?);
    }
    let mut lines = Lines::new();
    for s in gt::LINE_SLOTS.split(' ') {
        let found = rows.iter().zip(&world).find(|(r, w)| r.truthy(s) && ids.contains_key(w));
        lines.insert(s.into(), found.map_or(J::Int(-1), |(_, w)| ids[w].clone()));
    }
    let mut dressed = HashSet::new();
    for (r, w) in rows.iter().zip(&world) {
        if r.get("rosterstatus").map_err(Fail)? == PV::Int(1) && ids.contains_key(w) {
            dressed.insert(hk(&ids[w])?);
        }
    }
    let own = lines_ok(&lines, &dressed, &positions)?;
    let mut roster = if own {
        let mut chosen = Vec::new();
        for &p in players {
            if dressed.contains(&hk(&pid(p)?)?) {
                chosen.push(p);
            }
        }
        roster_of(key, players, Some(lines), Some(chosen))?
    } else {
        roster_of(key, players, None, None)?
    };
    for (r, w) in rows.iter().zip(&world) {
        let Some(id) = ids.get(w) else { continue };
        let captain = r.get("captain").map_err(Fail)?;
        if captain != PV::Int(1) && captain != PV::Int(2) {
            continue;
        }
        let at = roster.g("playerID").as_arr().and_then(|a| a.iter().position(|v| eq(v, id)))
            .ok_or_else(|| Fail("ValueError: not in list".into()))?;
        let field = if captain == PV::Int(1) { "isCaptain" } else { "isAssistant" };
        if let Some(J::Arr(a)) = roster.get_mut(field) {
            a[at] = J::Int(1);
        }
    }
    Ok(roster)
}

/// gmc_template32.team_salary
pub(super) fn team_salary(tpl: &J, key: &J) -> R<J> {
    let mut sum = J::Int(0);
    for p in list(tpl, "players")? {
        let b = bio(p)?;
        if eq(b.at("teamID")?, key) {
            sum = add(&sum, b.at("contCurrVal")?)?;
        }
    }
    mul_i(&sum, MONEY_UNIT)
}

/// `collections.Counter` of `values`, in first-seen order
fn counter<'a>(values: impl Iterator<Item = R<&'a J>>) -> R<(Vec<(&'a J, i64)>, HashMap<HK, usize>)> {
    let (mut order, mut at): (Vec<(&J, i64)>, HashMap<HK, usize>) = (Vec::new(), HashMap::new());
    for v in values {
        let v = v?;
        let k = hk(v)?;
        match at.get(&k) {
            Some(&i) => order[i].1 += 1,
            None => {
                at.insert(k, order.len());
                order.push((v, 1));
            }
        }
    }
    Ok((order, at))
}

/// `sorted(values) == list(range(n))`
fn is_range(values: Vec<J>, n: i64) -> R<(bool, Vec<J>)> {
    let sorted = sort_by_key(values, |v| Ok(vec![v.clone()]), false)?;
    let ok = sorted.len() as i64 == n && sorted.iter().enumerate().all(|(i, v)| eq(v, &J::Int(i as i64)));
    Ok((ok, sorted))
}

/// gmc_template32.check: problems of a 32-team template (texts; empty when right).
pub fn check(tpl: &J) -> R<Vec<String>> {
    let mut problems = Vec::new();
    let teams = list(tpl, "teams")?;
    let (ok, keys) = is_range(teams.iter().map(|t| t.at("teamId").cloned()).collect::<R<_>>()?, LEAGUE_TEAMS)?;
    if !ok {
        problems.push(format!("teams are not keys 0-63: {}", json::repr(&J::arr(keys))));
    }
    let schedule = list(tpl, "schedule")?;
    let sides = schedule.iter().flat_map(|g| [g.at("homeTeamId"), g.at("awayTeamId")]);
    let (games, _) = counter(sides)?;
    let teams_ok = games.len() == NHL as usize && (0..NHL).all(|k| games.iter().any(|(v, _)| eq(v, &J::Int(k))));
    if !teams_ok || games.iter().any(|(_, n)| *n != 84) || games.is_empty() {
        let shown: Vec<String> = games.iter().map(|(k, n)| format!("{}: {n}", json::repr(k))).collect();
        problems.push(format!("the schedule is not 84 games for 32 teams: {{{}}}", shown.join(", ")));
    }
    let players = list(tpl, "players")?;
    let (on, at) = counter(players.iter().map(|p| bio(p).and_then(|b| b.at("teamID"))))?;
    for t in teams {
        let (tid, r) = (t.at("teamId")?, t.at("roster")?);
        let mut ids = 0usize;
        for i in r.at("playerID")?.as_arr().ok_or_else(|| Fail("TypeError: playerID".into()))? {
            ids += !lt(i, &J::Int(0))? as usize;
        }
        let count = at.get(&hk(tid)?).map_or(0, |&i| on[i].1);
        if !eq(&J::from(ids), r.at("numPlayers")?) || count != ids as i64 {
            problems.push(format!("team {}: roster {ids} / {}, players on it {count}", str_of(tid), str_of(r.at("numPlayers")?)));
        }
        let mut dressed = J::Int(0);
        for v in r.at("rosterStatus")?.as_arr().ok_or_else(|| Fail("TypeError: rosterStatus".into()))? {
            dressed = add(&dressed, v)?;
        }
        if !eq(&dressed, &J::Int(20)) {
            problems.push(format!("team {}: {} dressed", str_of(tid), str_of(&dressed)));
        }
        for s in ["g1", "g2", "l1c", "l1lw", "l1rw", "l1ld", "l1rd"] {
            if lt(r.at(s)?, &J::Int(0))? {
                problems.push(format!("team {}: empty first line", str_of(tid)));
                break;
            }
        }
    }
    for coll in ["gmdata", "staff", "strategies"] {
        let ids: Vec<J> = list(tpl, coll)?.iter().map(|r| r.at("teamId").cloned()).collect::<R<_>>()?;
        if !is_range(ids, NHL)?.0 {
            problems.push(format!("{coll} is not 32 NHL teams"));
        }
    }
    let picks = list(tpl, "draftpicks")?;
    let (pk, _) = counter(picks.iter().map(|d| d.at("consoleKey")))?;
    if pk.iter().any(|(_, n)| *n > 1) || picks.len() > (NHL * 42) as usize {
        problems.push("draft picks: keys doubled or too many".into());
    }
    let (ids, _) = counter(players.iter().map(|p| bio(p).and_then(|b| b.at("playerId"))))?;
    if ids.iter().any(|(_, n)| *n > 1) {
        problems.push("player ids doubled".into());
    }
    Ok(problems)
}

fn list<'a>(tpl: &'a J, k: &str) -> R<&'a Vec<J>> {
    tpl.at(k)?.as_arr().ok_or_else(|| Fail(format!("TypeError: {k} is not a list")))
}
