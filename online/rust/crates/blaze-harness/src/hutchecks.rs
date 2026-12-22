//! Hockey Ultimate Team checks (CardHouse, component 2148, and the seasons it shares a club with),
//! against a throwaway PostgreSQL, written from what the game and the database show, not from a
//! server's code, so the C# server and the Rust port are held to the same ones. `run` is the whole
//! set (conformance --db); the helpers are also what `dbchecks` (dbcompat) and `bench` (--hut) use.
//!
//! Every section signs in players of its own, so one failing section leaves the rest running on
//! the same server. The database is seeded with `hut_reset` at generation 1 (dbchecks::seed_hut):
//! C# turns HUT off on a database that never had its tables.

use std::path::Path;
use std::time::Duration;

use blaze_proto::tdf::{Struct, Value};

use crate::client::{self, Client, Reply};
use crate::conformance::Report;
use crate::dbchecks::{self, e, sign};
use crate::fakematch::FakeMatch;
use crate::pg::Pg;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);

// Full Blaze error codes (CardHouse component 2148 in the low 16 bits).
pub const NOT_ENOUGH_CREDITS: u32 = 329828;
pub const NOT_IMPLEMENTED: u32 = 6162532;
pub const UNKNOWN: u32 = 6490212;
pub const NO_SUCH_TRADE: u32 = 1050724;
pub const NO_TOURNAMENT_DATA: u32 = 6293604;

/// The HutStartingCredits the HUT set's server runs with, so its clubs can buy packs and bid (the
/// default is 0: dbchecks::hut checks it).
pub const STARTING_CREDITS: i64 = 20_000;
/// hut-config.yml's Awards at their caps (HutConfig.MaxGameCredits): 400 + 50*10 + 5*40 + 5*30 +
/// 5*30 + 5*20 + 0 + 1*100 + 100*10.
pub const MAX_GAME_CREDITS: i64 = 2600;
/// fcc_headcoachcards 2000010: amount 36, skating +4 and shooting +4.
const COACH: (i64, [i64; 5]) = (2_000_010, [4, 4, 0, 0, 0]);
/// Store packs of packs.yml: PackStoreId (what createPack's PTYP takes) and CoinCost.
pub const PEEWEE: (u32, i64) = (60, 250);
pub const CONSUMABLES: (u32, i64) = (64, 150);
/// A starter pack is PackId 1, free, once per club.
const STARTER: u32 = 1;

/// The ids of tournaments.yml (TournamentId), the list tournamentList has to give.
const TOURNAMENTS_YML: &str = include_str!("../../../../zamboni/ZamboniUltimateTeam/tournaments.yml");

pub fn err(code: u32) -> String {
    match code {
        NOT_ENOUGH_CREDITS => "CARDHOUSE_ERR_NOT_ENOUGH_CREDITS".into(),
        NOT_IMPLEMENTED => "CARDHOUSE_ERR_NOT_IMPLEMENTED".into(),
        UNKNOWN => "CARDHOUSE_ERR_UNKNOWN".into(),
        NO_SUCH_TRADE => "CARDHOUSE_ERR_NO_SUCH_TRADE".into(),
        NO_TOURNAMENT_DATA => "CARDHOUSE_ERR_NO_TOURNAMENT_DATA".into(),
        c => error_name(c),
    }
}

// ---- the requests, as the game makes them ----

/// A CardHouse call; the reply whatever its error.
pub fn ch(c: &mut Client, cmd: &str, body: Struct) -> Result<Reply, String> {
    c.call(&format!("CardHouseComponent.{cmd}"), &body).map_err(|x| format!("{cmd}: {x}"))
}

/// A CardHouse call that has to succeed.
pub fn must(c: &mut Client, cmd: &str, body: Struct) -> Result<Reply, String> {
    let r = ch(c, cmd, body)?;
    if r.error != 0 {
        return Err(format!("{cmd} answered {}", err(r.error)));
    }
    Ok(r)
}

/// The `CID`s of a response's card list.
pub fn cids(s: &Struct, list: &str) -> Vec<i64> {
    s.list(list).unwrap_or(&[]).iter().filter_map(|c| c.as_struct()?.int("CID")).map(|v| v as i64).collect()
}

pub fn ids_value(v: &[i64]) -> Value {
    client::ints(&v.iter().map(|x| *x as i128).collect::<Vec<_>>())
}

/// Names a new club (gamerSetInfo) and loads its deck (getDeckInfo makes the credits row): the club's credits.
pub fn club(c: &mut Client, name: &str) -> Result<i64, String> {
    must(c, "gamerSetInfo", Struct::new().with("INFO", Struct::new().with("NAME", name).with("TMAB", "HUT")))?;
    deck_credits(c)
}

pub fn deck_credits(c: &mut Client) -> Result<i64, String> {
    let name = c.name.clone();
    let r = must(c, "getDeckInfo", Struct::new().with("PERS", name).with("VER", Struct::new()))?;
    Ok(r.body.strukt("GEN").and_then(|g| g.int("CRED")).unwrap_or(-1) as i64)
}

/// Opens the starter pack: its cards' ids.
pub fn starter(c: &mut Client) -> Result<Vec<i64>, String> {
    Ok(cids(&must(c, "createPack", Struct::new().with("PTYP", STARTER))?.body, "CDAT"))
}

/// The ids of those among `cards` that are players (sub types 0-5: C, LW, RW, LD, RD, GK), by viewCards.
pub fn players(c: &mut Client, cards: &[i64]) -> Result<Vec<i64>, String> {
    let r = must(c, "viewCards", Struct::new().with("CARD", ids_value(cards)))?;
    Ok(r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|c| c.as_struct())
        .filter(|c| c.int("SUB").is_some_and(|s| (0..=5).contains(&s))).filter_map(|c| c.int("CID")).map(|v| v as i64).collect())
}

/// Puts cards in the sticker book (where squads and the collection take them from).
pub fn to_sticker_book(c: &mut Client, cards: &[i64]) -> Result<(), String> {
    for id in cards {
        must(c, "stickerBookCard", Struct::new().with("CID", *id).with("SWAP", 0))?;
    }
    Ok(())
}

pub fn squad_save(c: &mut Client, squad: i64, name: &str, formation: u32, lines: &[i64], players: &[i64]) -> Result<Reply, String> {
    ch(c, "squadSave", Struct::new().with("SQID", squad).with("NAME", name).with("FORM", formation).with("CHEM", 5u32)
        .with("LINE", ids_value(lines)).with("MNGR", 0).with("PLRS", ids_value(players)).with("RTNG", 3u32)
        .with("RDEF", 50u8).with("RGK", 60u8).with("ROFF", 70u8).with("COPY", 0u8))
}

/// Squads in brief: (id, name) in the order given, and the active one.
pub fn squad_list(c: &mut Client) -> Result<(Vec<(i64, String)>, i64), String> {
    let r = must(c, "getSquadList", Struct::new())?;
    let list = r.body.list("SQDS").unwrap_or(&[]).iter().filter_map(|s| s.as_struct())
        .map(|s| (s.int("SQID").unwrap_or(0) as i64, s.str("SQNM").unwrap_or("").to_string())).collect();
    Ok((list, r.body.int("ACTV").unwrap_or(0) as i64))
}

/// A listing: the trade id.
pub fn list_card(c: &mut Client, card: i64, reserve: i32, buy_out: i32, period: i32) -> Result<i64, String> {
    let r = must(c, "ISStart", Struct::new().with("CID", card).with("RESV", reserve).with("CRED", buy_out).with("PRD", period).with("OFTX", ""))?;
    Ok(r.body.int("TID").unwrap_or(0) as i64)
}

/// The auction search with no filter ("-1" is any), other players' listings or (`mine`) the player's own.
pub fn search(c: &mut Client, mine: bool) -> Result<Vec<Struct>, String> {
    let r = must(c, "ISSearch", Struct::new().with("CTYP", -1).with("CAT", 0).with("LEAG", -1).with("POS", -1).with("TEAM", -1)
        .with("PLRT", -1).with("IRET", 1u8).with("NUMR", 100).with("NOAC", 0).with("MYTR", mine as i32).with("STRT", 0))?;
    Ok(r.body.list("SRES").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()).cloned().collect())
}

pub fn trade(list: &[Struct], tid: i64) -> Option<&Struct> {
    list.iter().find(|t| t.int("TID") == Some(tid as i128))
}

pub fn bid(c: &mut Client, tid: i64, credits: i32) -> Result<Reply, String> {
    ch(c, "ISOfferTrade", Struct::new().with("TID", tid).with("CRED", credits))
}

// ---- the database side ----

fn n(pg: &Pg, q: &str) -> i64 {
    pg.sql(q).ok().and_then(|s| s.trim().parse().ok()).unwrap_or(-1)
}

fn pucks(pg: &Pg, user: i64) -> i64 {
    n(pg, &format!("SELECT pucks FROM hut_general_info WHERE user_id = {user}"))
}

/// A card's owner, state and deck (empty: no such card).
fn card_row(pg: &Pg, card: i64) -> String {
    pg.sql(&format!("SELECT user_id || '|' || state_id || '|' || deck_type || '|' || salary_cap FROM hut_cards WHERE card_id = {card}")).unwrap_or_else(|x| x)
}

fn owned(pg: &Pg, user: i64, cards: &[i64]) -> i64 {
    n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {user} AND card_id = ANY(ARRAY[{}]::bigint[])",
        cards.iter().map(i64::to_string).collect::<Vec<_>>().join(",")))
}

// ---- dbcompat: what one server writes, the other reads back ----

const COMPAT_CLUB: &str = "Harness HUT";
const COMPAT_SQUAD: &str = "Harness Squad";

/// The first server's HUT data: a named club, its starter pack, a squad of three players and a listing of a fourth card.
pub fn compat_write(chk: &dyn Fn(&str, bool, String) -> bool, c: &mut Client) -> Result<(), String> {
    let credits = club(c, COMPAT_CLUB)?;
    let cards = starter(c)?;
    let team: Vec<i64> = players(c, &cards)?.into_iter().take(3).collect();
    to_sticker_book(c, &team)?;
    let sq = squad_save(c, 0, COMPAT_SQUAD, 1, &[1, 2, 3], &team)?;
    let listed = *cards.iter().find(|x| !team.contains(x)).ok_or("no card to list")?;
    let tid = list_card(c, listed, 100, 500, 86_400)?;
    chk("HUT: a club (on HutStartingCredits' default, 0), its starter pack, a squad and a listing are written", credits == 0 && team.len() == 3 && sq.error == 0 && tid > 0,
        format!("credits {credits}, {} cards, squad {}, trade {tid}", cards.len(), err(sq.error)));
    Ok(())
}

/// The second server: the club by its login, its credits, the squad, and another player's search finds the listing.
pub fn compat_read(chk: &dyn Fn(&str, bool, String) -> bool, owner: &mut Client, other: &mut Client) -> Result<(), String> {
    let name = owner.name.clone();
    let r = must(owner, "login", Struct::new().with("PERS", name.clone()))?;
    chk("HUT: login names the club the other server made", r.body.str("NAME") == Some(COMPAT_CLUB), format!("{:?}", r.body.str("NAME")));
    let credits = deck_credits(owner)?;
    chk("HUT: the club's credits are as the other server left them (0)", credits == 0, credits.to_string());
    let (list, active) = squad_list(owner)?;
    let loaded = match list.first() {
        Some((id, _)) => must(owner, "squadLoad", Struct::new().with("SQID", *id))?.body,
        None => Struct::new(),
    };
    let team = cids(&loaded, "PLRS");
    chk("HUT: getSquadList and squadLoad give the squad the other server saved", list.len() == 1 && list[0].1 == COMPAT_SQUAD && active == list[0].0
        && team.len() == 3 && team.iter().all(|c| *c != 0), format!("{list:?} active {active}, players {team:?}"));
    let found = search(other, false)?;
    let t = found.iter().find(|t| t.str("SELN") == Some(name.as_str()));
    chk("HUT: another player's ISSearch finds the other server's listing", t.is_some_and(|t| t.int("CRED") == Some(500) && t.int("RESV") == Some(100) && t.int("STAT") == Some(1)),
        format!("{} listings", found.len()));
    Ok(())
}

/// Opens the sections of the HUT set on a fresh database and one server.
pub fn run(report: &Report, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch) {
    if let Err(x) = pg.reset().and_then(|_| dbchecks::seed_hut(pg)) {
        report.check("HUT: database seeded for the HUT sections", false, x);
        return;
    }
    let srv = match dbchecks::start(exe, &dir.join("main"), pg, fake, &[format!("HutStartingCredits: {STARTING_CREDITS}").as_str()]) {
        Ok(s) => s,
        Err(x) => {
            report.check("HUT: server for the HUT sections starts", false, x);
            return;
        }
    };
    let core = srv.core;
    std::thread::scope(|s| {
        // A game pays its coins only 4 minutes after its start: that game runs beside the sections.
        let long = s.spawn(|| long_game(core, pg));
        report.section("HUT: before sign-in", || unauthenticated(report, &srv));
        report.section("HUT: pack opening", || packs(report, &srv, pg));
        report.section("HUT: credit grants", || credits(report, &srv, pg));
        report.section("HUT: squads", || squads(report, &srv, pg));
        report.section("HUT: trades", || trades(report, &srv, pg));
        report.section("HUT: offers", || offers(report, &srv, pg));
        report.section("HUT: watching", || watching(report, &srv, pg));
        report.section("HUT: tournaments", || tournaments(report, &srv, pg));
        report.section("HUT: ownership", || ownership(report, &srv, pg));
        report.section("HUT: discardCard", || discard(report, &srv, pg));
        report.section("HUT: online seasons", || seasons(report, &srv, pg));
        report.section("HUT: training", || training(report, &srv, pg));
        report.section("HUT: the head coach", || coach(report, &srv, pg));
        report.section("HUT: no contracts", || contracts(report, &srv, pg));
        report.section("HUT: the favourite team's logo and jerseys", || favourite(report, &srv, pg));
        report.section("HUT: game awards", || awards(report, &srv, pg));
        // Last: it changes the training cards' amount for the rest of this server's run.
        report.section("HUT: a card set reloaded by another server", || reloaded(report, &srv, pg));
        report.section("HUT: a game of 4 minutes", || {
            for (name, ok, detail) in long.join().map_err(|_| "the long game panicked".to_string())?? {
                report.check(&name, ok, detail);
            }
            Ok(())
        });
    });
    drop(srv);
    report.section("HUT: clubs reset", || reset(report, exe, &dir.join("reset"), pg, fake));
}

fn unauthenticated(report: &Report, srv: &crate::blaze::Blaze) -> Result<(), String> {
    let mut c = Client::connect(srv.core).map_err(e)?;
    let mut got = Vec::new();
    for (cmd, body) in [("getDeckInfo", Struct::new()), ("createPack", Struct::new().with("PTYP", STARTER)), ("ISSearch", Struct::new())] {
        got.push(format!("{cmd}: {}", error_name(ch(&mut c, cmd, body)?.error)));
    }
    report.check("HUT: CardHouse calls before sign-in answer ERR_AUTHENTICATION_REQUIRED",
        got.iter().all(|g| g.ends_with("ERR_AUTHENTICATION_REQUIRED")), got.join(", "));
    Ok(())
}

// 1. Store packs, repeated.
fn packs(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_pk", 4210))?;
    let id = c.id;
    let start = club(&mut c, "HUT Packs")?;
    report.check("HUT: packs: the first club starts on HutStartingCredits", start == STARTING_CREDITS && pucks(pg, id) == STARTING_CREDITS,
        format!("deckInfo {start}, hut_general_info {}", pucks(pg, id)));
    let (mut coins, mut cards) = (STARTING_CREDITS, 0);
    for i in 1..=3 {
        let r = must(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
        let got = cids(&r.body, "CDAT");
        coins -= PEEWEE.1;
        cards += got.len() as i64;
        let (db, deck) = (pucks(pg, id), deck_credits(&mut c)?);
        let (rows, mine) = (n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}")), owned(pg, id, &got));
        report.check(&format!("HUT: packs: store pack {i}: coins down by its CoinCost, its cards in hut_cards"),
            !got.is_empty() && db == coins && deck == coins && rows == cards && mine == got.len() as i64 && r.body.int("NUM") == Some(got.len() as i128),
            format!("{} cards, coins hut_general_info {db} getDeckInfo {deck} want {coins}, rows {rows} want {cards}, owned {mine}", got.len()));
    }
    // 400 coins: one Peewee pack (250), then 150 left, which a Peewee pack cannot be bought with.
    pg.sql(&format!("UPDATE hut_general_info SET pucks = 400 WHERE user_id = {id}"))?;
    must(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    let rows = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}"));
    let r = ch(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    report.check("HUT: packs: a pack the club cannot pay for: NOT_ENOUGH_CREDITS, coins and cards unchanged",
        r.error == NOT_ENOUGH_CREDITS && pucks(pg, id) == 150 && n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}")) == rows,
        format!("{} coins {} (want 150)", err(r.error), pucks(pg, id)));
    let r = ch(&mut c, "createPack", Struct::new().with("PTYP", CONSUMABLES.0))?;
    report.check("HUT: packs: a pack that costs exactly the coins left is bought, down to 0", r.error == 0 && pucks(pg, id) == 0,
        format!("{} coins {}", err(r.error), pucks(pg, id)));
    let r = ch(&mut c, "createPack", Struct::new().with("PTYP", CONSUMABLES.0))?;
    report.check("HUT: packs: at 0 coins every store pack is refused", r.error == NOT_ENOUGH_CREDITS && pucks(pg, id) == 0, err(r.error));
    let before = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}"));
    let r = ch(&mut c, "createPack", Struct::new().with("PTYP", 9999u32))?;
    report.check("HUT: packs: an unknown pack type: CARDHOUSE_ERR_NOT_IMPLEMENTED, nothing given",
        r.error == NOT_IMPLEMENTED && n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}")) == before, err(r.error));
    Ok(())
}

// 2. The starting credits, once.
fn credits(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_cr", 4211))?;
    let id = c.id;
    let first = club(&mut c, "HUT Credits")?;
    let grants = || n(pg, &format!("SELECT count(*) FROM hut_credit_grants WHERE user_id = {id}"));
    report.check("HUT: credits: the first club gets HutStartingCredits once (hut_credit_grants row)", first == STARTING_CREDITS && grants() == 1,
        format!("credits {first}, grant rows {}", grants()));
    let r = must(&mut c, "resetUser", Struct::new().with("UID", id))?;
    let left: Vec<i64> = ["hut_gamer_info", "hut_general_info", "hut_cards"].iter()
        .map(|t| n(pg, &format!("SELECT count(*) FROM {t} WHERE user_id = {id}"))).collect();
    report.check("HUT: credits: resetUser deletes the club (gamer, general info) and keeps the grant row",
        left == [0, 0, 0] && grants() == 1, format!("{} rows left {left:?}, grant rows {}", err(r.error), grants()));
    let again = club(&mut c, "HUT Credits 2")?;
    report.check("HUT: credits: the club made again after resetUser starts at 0 credits",
        again == 0 && pucks(pg, id) == 0 && grants() == 1, format!("credits {again}, hut_general_info {}, grant rows {}", pucks(pg, id), grants()));
    let (mut d, _) = sign(srv.core, ("hut_cr2", 4212))?;
    let other = club(&mut d, "HUT Credits Other")?;
    report.check("HUT: credits: another player's first club still gets them", other == STARTING_CREDITS, other.to_string());
    Ok(())
}

// 3. Squads.
fn squads(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_sqa", 4220))?;
    let (mut b, _) = sign(srv.core, ("hut_sqb", 4221))?;
    club(&mut a, "HUT Squads A")?;
    club(&mut b, "HUT Squads B")?;
    let cards = starter(&mut a)?;
    let team: Vec<i64> = players(&mut a, &cards)?.into_iter().take(6).collect();
    to_sticker_book(&mut a, &team)?;
    let saved = squad_save(&mut a, 0, "Squad One", 1, &[1, 2, 3], &team)?;
    let sq = saved.body.int("SQID").unwrap_or(0) as i64;
    let (list, active) = squad_list(&mut a)?;
    report.check("HUT: squads: squadSave of a new squad (SQID 0), getSquadList shows it, the first is active",
        saved.error == 0 && sq > 0 && list == [(sq, "Squad One".to_string())] && active == sq, format!("{} {sq} {list:?} active {active}", err(saved.error)));
    let r = must(&mut a, "squadLoad", Struct::new().with("SQID", sq))?;
    let loaded = cids(&r.body, "PLRS");
    let lines: Vec<i128> = r.body.list("LINE").unwrap_or(&[]).iter().filter_map(Value::as_int).collect();
    report.check("HUT: squads: squadLoad returns its players and lines, the club's name", loaded == team && lines == [1, 2, 3]
        && r.body.int("FORM") == Some(1) && r.body.str("NAME") == Some("HUT Squads A"),
        format!("players {loaded:?} want {team:?}, lines {lines:?}, form {:?}, name {:?}", r.body.int("FORM"), r.body.str("NAME")));
    let r = ch(&mut a, "squadRename", Struct::new().with("SQID", sq).with("NAME", "Renamed"))?;
    let (list, _) = squad_list(&mut a)?;
    report.check("HUT: squads: squadRename", r.error == 0 && list == [(sq, "Renamed".to_string())], format!("{} {list:?}", err(r.error)));
    let r = squad_save(&mut a, sq, "Overwritten", 2, &[7, 8], &team[..3])?;
    let (list, _) = squad_list(&mut a)?;
    let rows = n(pg, &format!("SELECT count(*) FROM hut_squad_info WHERE user_id = {}", a.id));
    let l = must(&mut a, "squadLoad", Struct::new().with("SQID", sq))?;
    report.check("HUT: squads: squadSave over an existing squad keeps its id and replaces its content",
        r.error == 0 && r.body.int("SQID") == Some(sq as i128) && list == [(sq, "Overwritten".to_string())] && rows == 1
            && cids(&l.body, "PLRS") == team[..3] && l.body.int("FORM") == Some(2),
        format!("{} {list:?} rows {rows} form {:?}", err(r.error), l.body.int("FORM")));
    // B tries A's squad: nothing of A's changes, B gains nothing.
    let mine = |pg: &Pg| pg.sql(&format!("SELECT squad_name || '|' || formation_id || '|' || array_to_string(players, ',') FROM hut_squad_info WHERE squad_id = {sq}")).unwrap_or_default();
    let before = mine(pg);
    let s = squad_save(&mut b, sq, "Hijacked", 9, &[9], &[])?;
    let rn = ch(&mut b, "squadRename", Struct::new().with("SQID", sq).with("NAME", "Hijacked"))?;
    let ld = ch(&mut b, "squadLoad", Struct::new().with("SQID", sq))?;
    let _ = ch(&mut b, "squadDelete", Struct::new().with("SQID", sq))?;
    report.check("HUT: squads: another player's squadSave with this squad's id: CARDHOUSE_ERR_UNKNOWN, nothing changes",
        s.error == UNKNOWN && mine(pg) == before && n(pg, &format!("SELECT count(*) FROM hut_squad_info WHERE user_id = {}", b.id)) == 0,
        format!("{} {} rows {}", err(s.error), mine(pg), n(pg, &format!("SELECT count(*) FROM hut_squad_info WHERE user_id = {}", b.id))));
    report.check("HUT: squads: another player's squadRename and squadLoad (as own) of it are refused, its squadDelete changes nothing",
        rn.error == UNKNOWN && ld.error == UNKNOWN && mine(pg) == before, format!("rename {} load {} row {}", err(rn.error), err(ld.error), mine(pg)));
    // A second squad is not active; squadDelete removes one.
    let second = squad_save(&mut a, 0, "Squad Two", 1, &[1], &team)?.body.int("SQID").unwrap_or(0) as i64;
    let (list, active) = squad_list(&mut a)?;
    let d = ch(&mut a, "squadDelete", Struct::new().with("SQID", sq))?;
    let (after, _) = squad_list(&mut a)?;
    report.check("HUT: squads: a second squad takes the next id and is not active; squadDelete removes a squad",
        second > 0 && second != sq && list.len() == 2 && active == sq && d.error == 0 && after == [(second, "Squad Two".to_string())],
        format!("second {second} list {list:?} active {active}, delete {}, after {after:?}", err(d.error)));
    Ok(())
}

// 4. Trades between players.
fn trades(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_ta", 4230))?;
    let (mut b, _) = sign(srv.core, ("hut_tb", 4231))?;
    let (mut c, _) = sign(srv.core, ("hut_tc", 4232))?;
    for (u, name) in [(&mut a, "HUT Trades A"), (&mut b, "HUT Trades B"), (&mut c, "HUT Trades C")] {
        club(u, name)?;
    }
    let cards = starter(&mut a)?;
    let (ca, cb, cc) = (a.id, b.id, c.id);
    let (x, y, z, w) = (cards[0], cards[1], cards[2], cards[3]);

    let tid = list_card(&mut a, x, 100, 1000, 3600)?;
    let row = pg.sql(&format!("SELECT trade_state || '|' || starting_price || '|' || buy_out_price || '|' || user_id FROM hut_trade_info WHERE trade_id = {tid}")).unwrap_or_default();
    report.check("HUT: trades: ISStart lists a card: it goes to state 4 (up for trade), the listing is stored",
        tid > 0 && card_row(pg, x).split('|').nth(1) == Some("4") && row == format!("1|100|1000|{ca}"), format!("trade {tid} {row}, card {}", card_row(pg, x)));
    let again = ch(&mut a, "ISStart", Struct::new().with("CID", x).with("RESV", 1).with("CRED", 2).with("PRD", 60).with("OFTX", ""))?;
    report.check("HUT: trades: a card already listed cannot be listed again", again.error != 0
        && n(pg, &format!("SELECT count(*) FROM hut_trade_info WHERE card_id = {x}")) == 1, err(again.error));
    let found = search(&mut b, false)?;
    let t = trade(&found, tid);
    report.check("HUT: trades: another player's ISSearch finds the listing (state, reserve, buy-out, seller, no bid)",
        t.is_some_and(|t| t.int("STAT") == Some(1) && t.int("RESV") == Some(100) && t.int("CRED") == Some(1000) && t.int("HBID") == Some(0)
            && t.str("SELN") == Some("hut_ta") && t.int("YBID") == Some(0)),
        format!("{} listings, {:?}", found.len(), t.map(|t| (t.int("STAT"), t.int("RESV"), t.int("CRED"), t.str("SELN").map(String::from)))));
    report.check("HUT: trades: the seller's own search does not list it (it is in their own trades)",
        trade(&search(&mut a, false)?, tid).is_none() && trade(&search(&mut a, true)?, tid).is_some(), String::new());

    let r = bid(&mut b, tid, 200)?;
    let found = search(&mut c, false)?;
    report.check("HUT: trades: a bid below the buy-out: B's coins drop by it, it is the high bid",
        r.error == 0 && pucks(pg, cb) == 19_800 && trade(&found, tid).is_some_and(|t| t.int("HBID") == Some(200) && t.int("STAT") == Some(1)),
        format!("{} coins {}", err(r.error), pucks(pg, cb)));
    let r = bid(&mut c, tid, 300)?;
    let low = bid(&mut b, tid, 250)?;
    let seen = search(&mut b, false)?;
    report.check("HUT: trades: an outbid bidder is refunded, the new high bid is taken, a bid under it is refused",
        r.error == 0 && pucks(pg, cb) == STARTING_CREDITS && pucks(pg, cc) == 19_700 && low.error != 0
            && trade(&seen, tid).is_some_and(|t| t.int("HBID") == Some(300) && t.int("YBID") == Some(1)),
        format!("B {} C {} low bid {}", pucks(pg, cb), pucks(pg, cc), err(low.error)));
    let r = bid(&mut b, tid, 1000)?;
    let state = n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {tid}"));
    report.check("HUT: trades: a buy-out: the card moves to the buyer (hut_cards.user_id), the seller gets the coins, the other bid is refunded",
        r.error == 0 && card_row(pg, x).starts_with(&format!("{cb}|1|")) && state == 4 && pucks(pg, ca) == STARTING_CREDITS + 1000
            && pucks(pg, cb) == STARTING_CREDITS - 1000 && pucks(pg, cc) == STARTING_CREDITS,
        format!("{} card {} trade state {state}, coins A {} B {} C {}", err(r.error), card_row(pg, x), pucks(pg, ca), pucks(pg, cb), pucks(pg, cc)));
    let late = bid(&mut c, tid, 1200)?;
    report.check("HUT: trades: a bid on a closed trade is refused and takes no coins", late.error != 0 && pucks(pg, cc) == STARTING_CREDITS, err(late.error));

    // A short listing with a bid that met the reserve. The bid lands in the last 30 s of the
    // period, which C# answers by adding 30 s (an auction sniper's extension): the expiry is
    // brought forward in the database instead, so both servers are held to the same settlement.
    let (before_a, before_b) = (pucks(pg, ca), pucks(pg, cb));
    let t2 = list_card(&mut a, y, 100, 5000, 2)?;
    let r = bid(&mut b, t2, 150)?;
    pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 600 WHERE trade_id = {t2}"))?;
    search(&mut c, false)?;
    let state = n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {t2}"));
    report.check("HUT: trades: a short listing with a bid that met the reserve settles to the high bidder after it expires (the next search settles it)",
        r.error == 0 && state == 4 && card_row(pg, y).starts_with(&format!("{cb}|1|")) && pucks(pg, ca) == before_a + 150 && pucks(pg, cb) == before_b - 150,
        format!("{} trade state {state}, card {}, coins A {} B {}", err(r.error), card_row(pg, y), pucks(pg, ca), pucks(pg, cb)));
    // A listing nobody bid on: after its period the card is back, free.
    let t3 = list_card(&mut a, z, 100, 0, 1)?;
    std::thread::sleep(2 * S);
    search(&mut b, false)?;
    report.check("HUT: trades: a listing without a bid expires after its period: the card is back with the seller, free",
        n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {t3}")) == 3 && card_row(pg, z).starts_with(&format!("{ca}|1|")), card_row(pg, z));
    // A bid under the reserve: the card goes back and the bid is refunded.
    let before_b = pucks(pg, cb);
    let t4 = list_card(&mut a, w, 500, 0, 2000)?;
    bid(&mut b, t4, 100)?;
    let held = pucks(pg, cb);
    pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 5000 WHERE trade_id = {t4}"))?;
    search(&mut c, false)?;
    report.check("HUT: trades: a bid under the reserve at the end: the listing expires, the card is back with the seller, the bid is refunded",
        held == before_b - 100 && n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {t4}")) == 3
            && card_row(pg, w).starts_with(&format!("{ca}|1|")) && pucks(pg, cb) == before_b,
        format!("coins while held {held}, after {} (want {before_b}), card {}", pucks(pg, cb), card_row(pg, w)));
    Ok(())
}

// 5. Offers made with cards.
fn offers(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_oa", 4240))?;
    let (mut b, _) = sign(srv.core, ("hut_ob", 4241))?;
    club(&mut a, "HUT Offers A")?;
    club(&mut b, "HUT Offers B")?;
    let acards = starter(&mut a)?;
    let bcards = starter(&mut b)?;
    let (x, b1, b2) = (acards[0], bcards[0], bcards[1]);
    let (ca, cb) = (a.id, b.id);
    let tid = list_card(&mut a, x, 0, 0, 3600)?;
    let offer = |c: &mut Client, card: i64| -> Result<Reply, String> {
        ch(c, "ISOfferTrade", Struct::new().with("TID", tid).with("CRED", 0).with("CARD", ids_value(&[card])))
    };
    let get = |c: &mut Client| -> Result<Vec<Struct>, String> {
        let r = must(c, "ISGetOffers", Struct::new().with("TID", tid).with("NUMR", 50).with("STRT", 0u32).with("NOAC", 0u32).with("MSID", 0u32))?;
        Ok(r.body.list("LIST").unwrap_or(&[]).iter().filter_map(|o| o.as_struct()).cloned().collect())
    };
    let r1 = offer(&mut b, b1)?;
    let o1 = r1.body.int("OID").unwrap_or(0);
    let seen = get(&mut a)?;
    report.check("HUT: offers: B offers one of B's cards for the listing: the card is up for trade, A sees the offer (ISGetOffers)",
        r1.error == 0 && o1 > 0 && card_row(pg, b1).split('|').nth(1) == Some("4")
            && seen.iter().any(|o| o.int("OID") == Some(o1) && o.int("STAT") == Some(1) && cids(o, "CDAT") == [b1]),
        format!("{} offer {o1} card {} offers {}", err(r1.error), card_row(pg, b1), seen.len()));
    let r = ch(&mut a, "ISAdminOffer", Struct::new().with("OID", o1).with("STAT", 3))?;
    report.check("HUT: offers: A rejects (state 3): B's card is free again, the offer is stored as rejected, no longer listed",
        r.error == 0 && card_row(pg, b1).split('|').nth(1) == Some("1") && n(pg, &format!("SELECT offer_state FROM hut_offer_info WHERE offer_id = {o1}")) == 3
            && get(&mut a)?.is_empty(), format!("{} card {}", err(r.error), card_row(pg, b1)));
    let r2 = offer(&mut b, b2)?;
    let o2 = r2.body.int("OID").unwrap_or(0);
    let nope = ch(&mut b, "ISAdminOffer", Struct::new().with("OID", o2).with("STAT", 2))?;
    let nope_reject = ch(&mut b, "ISAdminOffer", Struct::new().with("OID", o2).with("STAT", 3))?;
    report.check("HUT: offers: B (not the seller) deciding on an offer is refused: CARDHOUSE_ERR_NO_SUCH_TRADE, nothing changes",
        nope.error == NO_SUCH_TRADE && nope_reject.error == NO_SUCH_TRADE
            && n(pg, &format!("SELECT offer_state FROM hut_offer_info WHERE offer_id = {o2}")) == 1 && n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {tid}")) == 1
            && card_row(pg, x).starts_with(&format!("{ca}|4|")),
        format!("accept {} reject {}", err(nope.error), err(nope_reject.error)));
    let r = ch(&mut a, "ISAdminOffer", Struct::new().with("OID", o2).with("STAT", 2))?;
    report.check("HUT: offers: A accepts (state 2): the cards swap (A's to B, B's to A), the trade closes",
        r.error == 0 && card_row(pg, x).starts_with(&format!("{cb}|1|")) && card_row(pg, b2).starts_with(&format!("{ca}|1|"))
            && n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {tid}")) == 4
            && n(pg, &format!("SELECT offer_state FROM hut_offer_info WHERE offer_id = {o2}")) == 2,
        format!("{} A's card {} B's card {}", err(r.error), card_row(pg, x), card_row(pg, b2)));
    Ok(())
}

// 6. Watching.
fn watching(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_wa", 4250))?;
    let (mut b, _) = sign(srv.core, ("hut_wb", 4251))?;
    club(&mut a, "HUT Watch A")?;
    club(&mut b, "HUT Watch B")?;
    let cards = starter(&mut a)?;
    let tid = list_card(&mut a, cards[0], 10, 500, 3600)?;
    let bid_ = b.id;
    let rows = |pg: &Pg| n(pg, &format!("SELECT count(*) FROM hut_watching WHERE user_id = {bid_}"));
    let ghost = ch(&mut b, "ISWatchTrade", Struct::new().with("TID", 987_654_321i64))?;
    report.check("HUT: watching: watching a trade id that does not exist stores nothing", rows(pg) == 0, format!("{} rows {}", err(ghost.error), rows(pg)));
    let r = ch(&mut b, "ISWatchTrade", Struct::new().with("TID", tid))?;
    let list = must(&mut b, "ISWatchList", Struct::new().with("NUM", 20u8).with("ST", 0i16))?;
    let listed: Vec<Struct> = list.body.list("SRES").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()).cloned().collect();
    report.check("HUT: watching: ISWatchTrade, ISWatchList shows the trade (watched)", r.error == 0 && rows(pg) == 1
        && trade(&listed, tid).is_some_and(|t| t.int("ISW") == Some(1)), format!("{} rows {} listed {}", err(r.error), rows(pg), listed.len()));
    let r = ch(&mut b, "ISRemoveWatch", Struct::new().with("TID", tid).with("TIDL", ids_value(&[tid])).with("DEL", 0u8))?;
    let list = must(&mut b, "ISWatchList", Struct::new().with("NUM", 20u8).with("ST", 0i16))?;
    report.check("HUT: watching: ISRemoveWatch removes it", r.error == 0 && rows(pg) == 0 && list.body.list("SRES").is_none_or(|l| l.is_empty()),
        format!("{} rows {}", err(r.error), rows(pg)));
    Ok(())
}

// 7. Tournaments.
fn tournaments(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_tn", 4260))?;
    let (mut b, _) = sign(srv.core, ("hut_tn2", 4261))?;
    let r = must(&mut a, "tournamentList", Struct::new())?;
    let mut got: Vec<i128> = r.body.list("TRNS").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()?.int("TID")).collect();
    let mut want: Vec<i128> = TOURNAMENTS_YML.lines().filter_map(|l| l.trim().strip_prefix("TournamentId:")?.trim().parse().ok()).collect();
    got.sort_unstable();
    want.sort_unstable();
    report.check("HUT: tournaments: tournamentList lists tournaments.yml's", !want.is_empty() && got == want, format!("{} listed, {} in the file", got.len(), want.len()));
    let load = |c: &mut Client, ty: i32| ch(c, "tournamentLoadData", Struct::new().with("TYPE", ty));
    let save = |c: &mut Client, ty: i32, d: Vec<u8>| ch(c, "tournamentSaveData", Struct::new().with("TYPE", ty).with("DATA", Value::Blob(d)));
    let blob = |r: &Reply| match r.body.get("DATA") {
        Some(Value::Blob(b)) => b.clone(),
        _ => Vec::new(),
    };
    let r = load(&mut a, 0)?;
    report.check("HUT: tournaments: load with nothing saved: CARDHOUSE_ERR_NO_TOURNAMENT_DATA", r.error == NO_TOURNAMENT_DATA, err(r.error));
    let (d0, d1): (Vec<u8>, Vec<u8>) = ((0..=255u8).chain(0..44).collect(), b"online \x00 data".to_vec());
    let s0 = save(&mut a, 0, d0.clone())?;
    let s1 = save(&mut a, 1, d1.clone())?;
    let (l0, l1) = (load(&mut a, 0)?, load(&mut a, 1)?);
    report.check("HUT: tournaments: tournamentSaveData then tournamentLoadData returns the same bytes (each type its own)",
        s0.error == 0 && s1.error == 0 && blob(&l0) == d0 && blob(&l1) == d1, format!("save {} {}, load {} and {} bytes", err(s0.error), err(s1.error), blob(&l0).len(), blob(&l1).len()));
    let d2: Vec<u8> = vec![9, 8, 7];
    save(&mut a, 0, d2.clone())?;
    report.check("HUT: tournaments: a second save replaces the first (one row per type)",
        blob(&load(&mut a, 0)?) == d2 && n(pg, &format!("SELECT count(*) FROM hut_tournaments WHERE user_id = {}", a.id)) == 2, String::new());
    let bad = save(&mut a, 7, d2.clone())?;
    report.check("HUT: tournaments: a save of an unknown tournament type is refused and stores nothing",
        bad.error != 0 && n(pg, &format!("SELECT count(*) FROM hut_tournaments WHERE user_id = {}", a.id)) == 2, err(bad.error));
    let other = load(&mut b, 0)?;
    report.check("HUT: tournaments: another player has none of it", other.error == NO_TOURNAMENT_DATA, err(other.error));
    Ok(())
}

// 8. Another club's cards.
fn ownership(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_xa", 4270))?;
    let (mut b, _) = sign(srv.core, ("hut_xb", 4271))?;
    club(&mut a, "HUT Own A")?;
    club(&mut b, "HUT Own B")?;
    let acards = starter(&mut a)?;
    let bcards = starter(&mut b)?;
    let (aplayers, bplayers) = (players(&mut a, &acards)?, players(&mut b, &bcards)?);
    let (asb, bsb): (Vec<i64>, Vec<i64>) = (aplayers[..2].to_vec(), bplayers[..2].to_vec());
    to_sticker_book(&mut a, &asb)?;
    to_sticker_book(&mut b, &bsb)?;
    let x = *acards.iter().find(|c| !asb.contains(c)).ok_or("no card left")?;
    let (before, coins) = (card_row(pg, x), pucks(pg, a.id));
    let tries = [
        ("discardCard", ch(&mut b, "discardCard", Struct::new().with("CID", x).with("CRED", 5))?),
        ("moveCard", ch(&mut b, "moveCard", Struct::new().with("CID", x).with("DECK", 5u32).with("SWAP", 0))?),
        ("applySalaryCap", ch(&mut b, "applySalaryCap", Struct::new().with("PID", x).with("SAL", 77i16))?),
        ("activateCard", ch(&mut b, "activateCard", Struct::new().with("CID", x).with("ATYP", 100u8))?),
        ("ISStart", ch(&mut b, "ISStart", Struct::new().with("CID", x).with("RESV", 10).with("CRED", 20).with("PRD", 60).with("OFTX", ""))?),
    ];
    for (cmd, r) in &tries {
        report.check(&format!("HUT: ownership: B cannot {cmd} A's card"), r.error != 0, err(r.error));
    }
    report.check("HUT: ownership: after those, A's card, coins and trades are unchanged",
        card_row(pg, x) == before && pucks(pg, a.id) == coins && n(pg, &format!("SELECT count(*) FROM hut_trade_info WHERE card_id = {x}")) == 0,
        format!("{} -> {}", before, card_row(pg, x)));
    let view = must(&mut b, "viewCards", Struct::new().with("CARD", ids_value(&acards[..3])))?;
    report.check("HUT: ownership: viewCards of A's card ids works for B (read-only, by design)", cids(&view.body, "CDAT") == acards[..3], format!("{:?}", cids(&view.body, "CDAT")));
    let search = |c: &mut Client| -> Result<Vec<i64>, String> {
        let r = must(c, "stickerBookSearch", Struct::new().with("CTYP", 0).with("LEAG", -1).with("TEAM", -1).with("NUMR", 0).with("STRT", 0))?;
        let mut v = cids(&r.body, "SRES");
        v.sort_unstable();
        Ok(v)
    };
    let (sb, sa) = (search(&mut b)?, search(&mut a)?);
    let (mut bs, mut a_s) = (bsb.clone(), asb.clone());
    bs.sort_unstable();
    a_s.sort_unstable();
    report.check("HUT: ownership: stickerBookSearch shows only the searching club's own cards", sb == bs && sa == a_s, format!("B {sb:?} want {bs:?}; A {sa:?} want {a_s:?}"));
    Ok(())
}

// 11. Quick sell.
fn discard(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_dc", 4290))?;
    let id = c.id;
    club(&mut c, "HUT Discard")?;
    let cards = starter(&mut c)?;
    let x = cards[0];
    let view = must(&mut c, "viewCards", Struct::new().with("CARD", ids_value(&[x])))?;
    let price = view.body.list("CDAT").and_then(|l| l.first()).and_then(|c| c.as_struct()).and_then(|c| c.int("PRIC")).unwrap_or(0) as i64;
    let before = pucks(pg, id);
    let r = ch(&mut c, "discardCard", Struct::new().with("CID", x).with("CRED", 99_999))?;
    report.check("HUT: discardCard pays the card's own quick-sell price, not the client's CRED",
        price > 0 && r.error == 0 && r.body.int("CRED") == Some(price as i128) && pucks(pg, id) == before + price && card_row(pg, x).is_empty(),
        format!("price {price}, {} CRED {:?}, coins {before} -> {}, card row {:?}", err(r.error), r.body.int("CRED"), pucks(pg, id), card_row(pg, x)));
    let again = ch(&mut c, "discardCard", Struct::new().with("CID", x).with("CRED", 99_999))?;
    report.check("HUT: discardCard of the same card a second time is refused and pays nothing", again.error != 0 && pucks(pg, id) == before + price,
        format!("{} coins {}", err(again.error), pucks(pg, id)));
    Ok(())
}

/// Cards as viewCards shows them, in the order asked.
fn view(c: &mut Client, ids: &[i64]) -> Result<Vec<Struct>, String> {
    let r = must(c, "viewCards", Struct::new().with("CARD", ids_value(ids)))?;
    Ok(r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).cloned().collect())
}

fn view_one(c: &mut Client, id: i64) -> Result<Struct, String> {
    view(c, &[id])?.into_iter().next().ok_or_else(|| format!("viewCards {id}: no card"))
}

fn ints_of(s: &Struct, tag: &str) -> Vec<i128> {
    s.list(tag).unwrap_or(&[]).iter().filter_map(Value::as_int).collect()
}

fn sub(card: &Struct) -> i128 {
    card.int("SUB").unwrap_or(-1)
}

fn cid(card: &Struct) -> i64 {
    card.int("CID").unwrap_or(0) as i64
}

/// playGame as the game sends it: STAT 1 starting, 2 ending; PGMR 1 won, 2 lost; CRED the Game
/// Awards total; ACID the club's cards in the game.
fn play(state: i32, result: i32, credits: i32, cards: &[i64]) -> Struct {
    Struct::new().with("STAT", state).with("PGMR", result).with("CRED", credits).with("ACID", ids_value(cards))
        .with("TID", 0).with("TTYP", 0).with("GTIC", 0).with("PRES", 0)
}

/// A card's stored training (list_training_cards as PostgreSQL prints it).
fn stored_training(pg: &Pg, card: i64) -> String {
    pg.sql(&format!("SELECT list_training_cards FROM hut_cards WHERE card_id = {card}")).unwrap_or_else(|x| x)
}

fn pg_array(v: &[i128]) -> String {
    format!("{{{}}}", v.iter().map(i128::to_string).collect::<Vec<_>>().join(","))
}

// 13. Training: a player card's five category boosts (TRNG), from a training card, for one game.
fn training(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_tr", 4310))?;
    club(&mut c, "HUT Training")?;
    let ids = starter(&mut c)?;
    let cards = view(&mut c, &ids)?;
    let tc = cards.iter().find(|x| (51..=62).contains(&sub(x))).ok_or("no training card in the starter pack")?;
    let (tid, db) = (cid(tc), tc.int("DBID").unwrap_or(0));
    let amount = n(pg, &format!("SELECT amount FROM fcc_trainingcards WHERE carddbid = {db}")) as i128;
    let slot = n(pg, &format!("SELECT attributeslot FROM fcc_trainingcards WHERE carddbid = {db}")) as i128;
    report.check("HUT: training: a training card shows its amount in STAT[3] (the card face) and in every attribute",
        amount > 0 && ints_of(tc, "STAT") == [0, 0, 0, amount, 0, 0] && ints_of(tc, "ATTR") == [amount; 8],
        format!("amount {amount}, STAT {:?}, ATTR {:?}", ints_of(tc, "STAT"), ints_of(tc, "ATTR")));
    // 51-56 train a goalie, 57-62 a skater.
    let goalie = sub(tc) <= 56;
    let target = cards.iter().find(|x| if goalie { sub(x) == 5 } else { (0..=4).contains(&sub(x)) }).map(cid).ok_or("no player to train")?;
    let want: Vec<i128> = (0..5).map(|i| if slot < 0 || i == slot { amount.min(40) } else { 0 }).collect();
    let apply = |c: &mut Client| ch(c, "applyCard", Struct::new().with("CID", tid).with("CIDT", ids_value(&[target])));
    let r = apply(&mut c)?;
    let shown = r.body.list("CDAT").and_then(|l| l.first()).and_then(|x| x.as_struct()).map(|x| ints_of(x, "TRNG")).unwrap_or_default();
    report.check("HUT: training: applyCard adds the card's amount to its category (TRNG), stores it and uses the training card up",
        r.error == 0 && shown == want && stored_training(pg, target) == pg_array(&want) && card_row(pg, tid).is_empty(),
        format!("{} TRNG {shown:?} want {want:?}, stored {}, training card row {:?}", err(r.error), stored_training(pg, target), card_row(pg, tid)));
    let again = apply(&mut c)?;
    report.check("HUT: training: the used-up training card a second time is refused and adds nothing",
        again.error != 0 && stored_training(pg, target) == pg_array(&want), format!("{} stored {}", err(again.error), stored_training(pg, target)));
    must(&mut c, "playGame", play(1, 0, 0, &[target]))?;
    must(&mut c, "playGame", play(2, 2, 0, &[]))?;
    report.check("HUT: training: it lasts one game: the end of a game the card started in clears it", stored_training(pg, target) == "{}",
        stored_training(pg, target));
    pg.sql(&format!("UPDATE hut_cards SET list_training_cards = '{{1,2,3,4,5}}' WHERE card_id = {target}"))?;
    must(&mut c, "playGame", play(2, 2, 0, &[target]))?;
    report.check("HUT: training: a game's end clears its cards' training even when its start was not seen", stored_training(pg, target) == "{}",
        stored_training(pg, target));
    Ok(())
}

// 14. The head coach (the active squad's manager): its boosts on every player card as it is read,
// never stored with the card.
fn coach(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_co", 4320))?;
    let id = c.id;
    club(&mut c, "HUT Coach")?;
    let ids = starter(&mut c)?;
    let cards = view(&mut c, &ids)?;
    let skater = cards.iter().find(|x| (0..=4).contains(&sub(x))).map(cid).ok_or("no skater")?;
    let goalie = cards.iter().find(|x| sub(x) == 5).map(cid).ok_or("no goalie")?;
    to_sticker_book(&mut c, &[skater, goalie])?;
    let manager: i64 = pg.sql(&format!("WITH i AS (INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, \
        career_remaining, injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
        list_stats, sub_type, date_issued, team_id, list_training_cards, uses_remaining, deck_type) VALUES ({id}, '{{}}', 1, {}, 0, 0, 0, 0, \
        0, 0, 1, 7, 0, 0, 75, 0, '{{}}', 7, 0, 0, '{{}}', 0, 7) RETURNING card_id) SELECT card_id FROM i", COACH.0))?.trim().parse().map_err(e)?;
    pg.sql(&format!("UPDATE hut_cards SET list_training_cards = '{{1,0,0,0,0}}' WHERE card_id = {skater}"))?;
    let sq = ch(&mut c, "squadSave", Struct::new().with("SQID", 0).with("NAME", "Coached").with("FORM", 1u32).with("CHEM", 5u32)
        .with("LINE", ids_value(&[1])).with("MNGR", manager).with("PLRS", ids_value(&[skater, goalie])).with("RTNG", 3u32)
        .with("RDEF", 50u8).with("RGK", 60u8).with("ROFF", 70u8).with("COPY", 0u8))?;
    let shown = |c: &mut Client| -> Result<(Vec<i128>, Vec<i128>), String> {
        let v = view(c, &[skater, goalie])?;
        Ok((v.first().map(|x| ints_of(x, "TRNG")).unwrap_or_default(), v.get(1).map(|x| ints_of(x, "TRNG")).unwrap_or_default()))
    };
    let (s, g) = shown(&mut c)?;
    let want: Vec<i128> = COACH.1.iter().zip([1, 0, 0, 0, 0]).map(|(a, b)| (*a + b) as i128).collect();
    report.check("HUT: coach: after squadSave with a head coach, a skater shows its own training plus the coach's (TRNG), a goalie the coach's goalie boosts (none)",
        sq.error == 0 && s == want && g == [0, 0, 0, 0, 0], format!("{} skater {s:?} want {want:?}, goalie {g:?}", err(sq.error)));
    must(&mut c, "applySalaryCap", Struct::new().with("PID", skater).with("SAL", 77i16))?;
    report.check("HUT: coach: the coach's boosts are never stored with the card, even after an update of it",
        stored_training(pg, skater) == "{1,0,0,0,0}", stored_training(pg, skater));
    pg.sql(&format!("UPDATE hut_squad_info SET manager = 0 WHERE user_id = {id}"))?;
    let r = ch(&mut c, "squadLoadActive", Struct::new().with("TUID", id))?;
    let (s, _) = shown(&mut c)?;
    report.check("HUT: coach: squadLoadActive reads the coach again (none now): the card shows its own training",
        r.error == 0 && s == [1, 0, 0, 0, 0], format!("{} skater {s:?}", err(r.error)));
    Ok(())
}

// 15. No contracts: a player card holds 99 games and never loses one; no pack holds a contract.
fn contracts(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_nc", 4340))?;
    let id = c.id;
    club(&mut c, "HUT No Contracts")?;
    let ids = starter(&mut c)?;
    let cards = view(&mut c, &ids)?;
    let players: Vec<&Struct> = cards.iter().filter(|x| (0..=5).contains(&sub(x))).collect();
    let uses: Vec<i128> = players.iter().filter_map(|x| x.int("USRE")).filter(|u| *u != 99).collect();
    report.check("HUT: contracts: the starter pack holds no contract card, every player card 99 games (USRE)",
        !players.is_empty() && uses.is_empty() && !cards.iter().any(|x| matches!(sub(x), 86 | 201)),
        format!("{} players, other USRE {uses:?}, subs {:?}", players.len(), cards.iter().map(sub).collect::<Vec<_>>()));
    for _ in 0..3 {
        must(&mut c, "createPack", Struct::new().with("PTYP", CONSUMABLES.0))?;
    }
    let held = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id} AND sub_type IN (86, 201)"));
    report.check("HUT: contracts: Consumables packs hold none either", held == 0, format!("{held} contract cards"));
    let (p, t) = (cid(players[0]), cards.iter().find(|x| (51..=62).contains(&sub(x))).map(cid).ok_or("no training card")?);
    let face = view_one(&mut c, t)?;
    let sent = |card: i64, stats: &[i128]| Struct::new().with("CID", card).with("STAT", client::ints(stats)).with("USRE", 3u8)
        .with("INJG", 0u8).with("INJT", 0u8);
    let r = ch(&mut c, "changePlayers", Struct::new().with("CARD", client::structs(vec![sent(p, &[1, 2, 3, 4, 5, 6]), sent(t, &[9, 9, 9, 9, 9, 9])])))?;
    let (pv, tv) = (view_one(&mut c, p)?, view_one(&mut c, t)?);
    report.check("HUT: contracts: changePlayers after a game: a player takes the game's STAT and keeps 99 games; a consumable keeps its STAT (its face)",
        r.error == 0 && ints_of(&pv, "STAT") == [1, 2, 3, 4, 5, 6] && pv.int("USRE") == Some(99) && ints_of(&tv, "STAT") == ints_of(&face, "STAT"),
        format!("{} player STAT {:?} USRE {:?}, consumable STAT {:?} was {:?}", err(r.error), ints_of(&pv, "STAT"), pv.int("USRE"),
            ints_of(&tv, "STAT"), ints_of(&face, "STAT")));
    Ok(())
}

// 16. A club's logo and jerseys are its favourite team's: the game sends the team with createPack
// (DCID 0x7F000000 | team); they sell for nothing.
fn favourite(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    const TEAM: u32 = 5;
    let (mut c, _) = sign(srv.core, ("hut_fv", 4350))?;
    let id = c.id;
    must(&mut c, "gamerSetInfo", Struct::new().with("INFO", Struct::new().with("NAME", "HUT Favourite").with("TMAB", "FAV")))?;
    let r = must(&mut c, "createPack", Struct::new().with("PTYP", STARTER).with("DCID", 0x7F00_0000u32 | TEAM))?;
    let kit = |away: bool| pg.sql(&format!("SELECT carddbid FROM fcc_kitcards WHERE teamid = {TEAM} AND isaway = {away} AND NOT alternative \
        ORDER BY carddbid LIMIT 1")).unwrap_or_default();
    let badge = pg.sql(&format!("SELECT carddbid FROM fcc_badges WHERE teamid = {TEAM} ORDER BY carddbid LIMIT 1"))?;
    let gear = |pg: &Pg| pg.sql(&format!("SELECT string_agg(sub_type || '|' || db_id || '|' || state_id || '|' || deck_type || '|' || formation_id, ' ' \
        ORDER BY sub_type, formation_id) FROM hut_cards WHERE user_id = {id} AND sub_type IN (11, 13)")).unwrap_or_else(|x| x);
    let want = format!("11|{}|101|7|0 11|{}|102|7|1 13|{badge}|100|7|0", kit(false), kit(true));
    let in_pack = view(&mut c, &cids(&r.body, "CDAT"))?.iter().filter(|x| matches!(sub(x), 11 | 13)).count();
    report.check("HUT: favourite team: a new club's starter pack gives its favourite team's logo and home and away jerseys, active, in the collection (not in the pack)",
        gear(pg) == want && in_pack == 0, format!("{} want {want}, {in_pack} in the pack", gear(pg)));
    // One sent out of the collection (or active in a state the server did not give) is back at the first deck load.
    pg.sql(&format!("UPDATE hut_cards SET deck_type = 1, state_id = 60 WHERE user_id = {id} AND sub_type = 13"))?;
    deck_credits(&mut c)?;
    let logo = pg.sql(&format!("SELECT deck_type || '|' || state_id FROM hut_cards WHERE user_id = {id} AND sub_type = 13"))?;
    report.check("HUT: favourite team: getDeckInfo puts a logo back in the collection, free", logo == "7|1", logo);
    must(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0).with("DCID", 0x7F00_0000u32 | 7))?;
    let logos = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id} AND sub_type IN (11, 13)"));
    report.check("HUT: favourite team: a club that has a logo gets no more", logos == 3, format!("{logos} jerseys and logos"));
    let (mut d, _) = sign(srv.core, ("hut_fv2", 4351))?;
    let other = d.id;
    club(&mut d, "HUT No Favourite")?;
    must(&mut d, "createPack", Struct::new().with("PTYP", STARTER).with("DCID", TEAM))?;
    let none = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {other} AND sub_type IN (11, 13)"));
    report.check("HUT: favourite team: a DCID without the tag gives nothing", none == 0, format!("{none} jerseys and logos"));
    let card = n(pg, &format!("SELECT card_id FROM hut_cards WHERE user_id = {id} AND sub_type = 13"));
    let price = view_one(&mut c, card)?.int("PRIC");
    let before = pucks(pg, id);
    let r = ch(&mut c, "discardCard", Struct::new().with("CID", card).with("CRED", 99))?;
    report.check("HUT: favourite team: a logo is worth 0 (PRIC) and quick selling it pays 0",
        price == Some(0) && r.error == 0 && r.body.int("CRED") == Some(0) && pucks(pg, id) == before && card_row(pg, card).is_empty(),
        format!("PRIC {price:?}, {} CRED {:?}, coins {before} -> {}", err(r.error), r.body.int("CRED"), pucks(pg, id)));
    Ok(())
}

// 17. Game awards: the client's config list carries the award slots it adds up; getGameRewards.
fn awards(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_ga", 4360))?;
    let id = c.id;
    club(&mut c, "HUT Awards")?;
    let r = must(&mut c, "getConfig", Struct::new())?;
    let l = ints_of(&r.body, "CFGL");
    let slots: [i128; 24] = [400, 1, 50, 10, 5, 40, 5, 30, 5, 30, 5, 20, 0, 0, 1, 100, -25, 10, -5, 10, -5, 5, -5, 5];
    let rest = l.iter().enumerate().filter(|(i, v)| !(27..=50).contains(i) && *i != 138 && **v != 0).count();
    report.check("HUT: awards: getConfig's CFGL: 144 entries, hut-config.yml's Awards at 27-50 (rate, cap) and 138, every other 0",
        l.len() == 144 && l[27..=50] == slots && l[138] == 100 && rest == 0, format!("{} entries, 27-50 {:?}, 138 {:?}, {rest} others set",
            l.len(), l.get(27..=50), l.get(138)));
    let before = pucks(pg, id);
    must(&mut c, "playGame", play(1, 0, 0, &[]))?;
    let r = must(&mut c, "playGame", play(2, 1, 466, &[]))?;
    report.check("HUT: awards: a game that ends within 4 minutes of its start pays nothing", pucks(pg, id) == before
        && r.body.int("CRED") == Some(before as i128), format!("coins {before} -> {}", pucks(pg, id)));
    let r = must(&mut c, "getGameRewards", Struct::new().with("GMID", 123_456_789u64).with("UID", id))?;
    report.check("HUT: getGameRewards echoes the game, with no consumable or pack (the post-game screen loads)",
        r.body.int("GMID") == Some(123_456_789) && r.body.int("CONS").unwrap_or(0) == 0 && r.body.int("PKID").unwrap_or(0) == 0,
        format!("GMID {:?} CONS {:?} PKID {:?}", r.body.int("GMID"), r.body.int("CONS"), r.body.int("PKID")));
    Ok(())
}

/// Two games of 4 minutes (run beside the other sections): one ends with the Game Awards total it
/// sends, one with more than every award at its cap.
fn long_game(core: std::net::SocketAddr, pg: &Pg) -> Result<Vec<(String, bool, String)>, String> {
    let (mut a, _) = sign(core, ("hut_lg", 4370))?;
    let (mut b, _) = sign(core, ("hut_lg2", 4371))?;
    club(&mut a, "HUT Long A")?;
    club(&mut b, "HUT Long B")?;
    must(&mut a, "playGame", play(1, 0, 0, &[]))?;
    must(&mut b, "playGame", play(1, 0, 0, &[]))?;
    let started = std::time::Instant::now();
    while started.elapsed() < Duration::from_secs(245) {
        std::thread::sleep((Duration::from_secs(245).saturating_sub(started.elapsed())).min(20 * S));
        for c in [&mut a, &mut b] {
            c.call("UtilComponent.ping", &Struct::new()).map_err(e)?;
        }
    }
    let (before_a, before_b) = (pucks(pg, a.id), pucks(pg, b.id));
    let ra = must(&mut a, "playGame", play(2, 1, 466, &[]))?;
    let rb = must(&mut b, "playGame", play(2, 2, 1_000_000, &[]))?;
    let (after_a, after_b) = (pucks(pg, a.id), pucks(pg, b.id));
    Ok(vec![
        ("HUT: awards: a game of 4 minutes pays the Game Awards total the client sends (CRED 466)".into(),
            after_a == before_a + 466 && ra.body.int("CRED") == Some(after_a as i128), format!("coins {before_a} -> {after_a}")),
        (format!("HUT: awards: a total above every award at its cap pays the cap ({MAX_GAME_CREDITS})"),
            after_b == before_b + MAX_GAME_CREDITS && rb.body.int("CRED") == Some(after_b as i128), format!("coins {before_b} -> {after_b}")),
    ])
}

// 10. Online seasons and cups.
fn seasons(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_se", 4280))?;
    let id = c.id;
    club(&mut c, "HUT Season")?;
    let call = |c: &mut Client, name: &str, body: Struct| c.call(name, &body).map_err(e);
    // The client takes a higher division id as the better division: division d goes as 11 - d.
    let cfg = call(&mut c, "SportsSeasonsComponent.getSeasonConfig", Struct::new().with("SEAS", 1))?;
    let divs: Vec<(i128, String)> = cfg.body.list("DIVL").unwrap_or(&[]).iter().filter_map(|d| d.as_struct())
        .map(|d| (d.int("DID").unwrap_or(0), d.str("ABBR").unwrap_or("").to_string())).collect();
    let group = cfg.body.list("GRPL").and_then(|l| l.first()).and_then(|g| g.as_struct());
    report.check("HUT: seasons: getSeasonConfig gives 10 divisions, worst first (division 10 as id 1, its shield number 10), the group's tint and trophies",
        cfg.error == 0 && divs.len() == 10 && divs[0] == (1, "10".to_string()) && divs[9] == (10, "1".to_string())
            && group.is_some_and(|g| g.int("COL") == Some(0xFFFFFF) && g.int("ASS") == Some(1)) && cfg.body.int("LASS") == Some(2),
        format!("{} {divs:?} group {:?} LASS {:?}", err(cfg.error), group.map(|g| (g.int("COL"), g.int("ASS"))), cfg.body.int("LASS")));
    let cur = call(&mut c, "SportsSeasonsComponent.getCurrentSeasonInfo", Struct::new().with("MID", id).with("SEAS", 1))?;
    report.check("HUT: seasons: getCurrentSeasonInfo for a new club: season 1, division 10 (id 1), no games, no projection (PPTS -1)",
        cur.error == 0 && cur.body.int("SEA") == Some(1) && cur.body.int("CDIV") == Some(1) && cur.body.int("GP") == Some(0)
            && cur.body.int("PPTS") == Some(-1),
        format!("{} season {:?} division {:?} PPTS {:?}", err(cur.error), cur.body.int("SEA"), cur.body.int("CDIV"), cur.body.int("PPTS")));
    let all = call(&mut c, "SportsSeasonsComponent.getOverallSeasonInfo", Struct::new().with("MID", id).with("SEAS", 1))?;
    let o = |t: &str| all.body.int(t).unwrap_or(-99);
    report.check("HUT: seasons: getOverallSeasonInfo for a new club: no season finished (BDIV -1), division id 1, no career",
        all.error == 0 && o("BDIV") == -1 && o("CDIV") == 1 && o("SEA") == 1 && o("STA") == 0 && o("TITW") == 0 && o("PRO") == 0,
        format!("{} BDIV {} CDIV {} SEA {} STA {}", err(all.error), o("BDIV"), o("CDIV"), o("SEA"), o("STA")));
    let recent = call(&mut c, "SportsSeasonsComponent.getRecentGames", Struct::new().with("MID", id).with("SEAS", 1))?;
    report.check("HUT: seasons: getRecentGames answers with no games", recent.error == 0 && recent.body.list("GAML").is_none_or(|l| l.is_empty()),
        err(recent.error));
    let sizes = call(&mut c, "SportsSeasonsComponent.getDivisionSizes", Struct::new().with("SID", 1))?;
    let map: Vec<(i128, i128)> = sizes.body.map("DMAP").unwrap_or(&[]).iter().filter_map(|(k, v)| Some((k.as_int()?, v.as_int()?))).collect();
    let clubs = n(pg, "SELECT count(*) FROM hut_gamer_info") as i128;
    let in_ten = map.iter().find(|(k, _)| *k == 1).map(|(_, v)| *v).unwrap_or(-1);
    let total: i128 = map.iter().map(|(_, v)| *v).sum();
    report.check("HUT: seasons: getDivisionSizes counts the HUT clubs, all of them in division 10 (id 1; none has played)",
        sizes.error == 0 && clubs >= 1 && in_ten == clubs && total == clubs && map.len() == 10,
        format!("{} clubs in hut_gamer_info {clubs}, division 10 {in_ten}, all {total}, {} divisions", err(sizes.error), map.len()));
    // A record from before the career fields that finished a season (division 10, 16 points: its
    // title and a promotion to 9), three games into the next: its career is filled from that season.
    // (json_build_object: the record's quotes never pass through a command line.)
    let record = |pairs: &str| pg.sql(&format!("DELETE FROM user_settings WHERE user_id = {id} AND config_key = 'HutSeason'; \
        INSERT INTO user_settings (user_id, config_key, config_value) VALUES ({id}, 'HutSeason', json_build_object({pairs})::text)"));
    record("'Season', 2, 'Division', 9, 'Wins', 3, 'Losses', 0, 'OvertimeLosses', 0, 'Ties', 0, 'GoalsFor', 9, 'GoalsAgainst', 2, \
        'PrevSeason', 1, 'PrevWins', 8, 'PrevLosses', 2, 'PrevOvertimeLosses', 0, 'PrevTies', 0, 'PrevPoints', 16, 'PrevDivision', 10, \
        'LastGamePoints', 2")?;
    let stored = pg.sql(&format!("SELECT config_value FROM user_settings WHERE user_id = {id} AND config_key = 'HutSeason'"))?;
    // MID 0: the asking player's own club. A member id is an EASHL club's id or, when no EASHL club
    // has it, a HUT club's Blaze id (C# before 2026-11-29 answered an empty club record: Clubs.Get
    // of a missing club was a default struct, never null).
    let by_id = call(&mut c, "SportsSeasonsComponent.getOverallSeasonInfo", Struct::new().with("MID", id).with("SEAS", 2))?;
    report.check("HUT: seasons: getOverallSeasonInfo naming the club's own Blaze id (no EASHL club has it) gives its HUT career",
        by_id.error == 0 && by_id.body.int("TITW") == Some(1),
        format!("{} TITW {:?} (1 is its career, 0 an empty club record)", err(by_id.error), by_id.body.int("TITW")));
    let all = call(&mut c, "SportsSeasonsComponent.getOverallSeasonInfo", Struct::new().with("MID", 0).with("SEAS", 2))?;
    let o = |t: &str| all.body.int(t).unwrap_or(-99);
    let titles: Vec<(i128, i128)> = all.body.map("GRT").unwrap_or(&[]).iter().filter_map(|(k, v)| Some((k.as_int()?, v.as_int()?))).collect();
    report.check("HUT: seasons: getOverallSeasonInfo of an older record: its finished season's title and promotion, best finish, all-time totals",
        all.error == 0 && o("TITW") == 1 && o("PRO") == 1 && o("REL") == 0 && o("HOL") == 0 && o("LEAW") == 0 && o("BDIV") == 1
            && o("BPTS") == 16 && o("CDIV") == 2 && o("PDIV") == 1 && o("STA") == 0 && o("WIN") == 11 && o("LOSS") == 2
            && o("GL") == 9 && o("RPTS") == 6 && titles == [(1, 1)],
        format!("{} TITW {} PRO {} BDIV {} BPTS {} CDIV {} PDIV {} STA {} WIN {} LOSS {} GL {} RPTS {} GRT {titles:?}; user {id} record {stored}",
            err(all.error), o("TITW"), o("PRO"), o("BDIV"), o("BPTS"), o("CDIV"), o("PDIV"), o("STA"), o("WIN"), o("LOSS"), o("GL"), o("RPTS")));
    let cur = call(&mut c, "SportsSeasonsComponent.getCurrentSeasonInfo", Struct::new().with("MID", 0).with("SEAS", 2))?;
    let o = |t: &str| cur.body.int(t).unwrap_or(-99);
    report.check("HUT: seasons: getCurrentSeasonInfo mid-season: points before the last game (PSEA 4), projected now and before (PPTS 20, PPPT 20)",
        cur.error == 0 && o("SPTS") == 6 && o("PSEA") == 4 && o("PPTS") == 20 && o("PPPT") == 20 && o("CDIV") == 2 && o("PWIN") == 8,
        format!("{} SPTS {} PSEA {} PPTS {} PPPT {} CDIV {}", err(cur.error), o("SPTS"), o("PSEA"), o("PPTS"), o("PPPT"), o("CDIV")));
    // The same season with no game yet: the result panel shows how the last one ended (a title).
    record("'Season', 2, 'Division', 9, 'PrevSeason', 1, 'PrevWins', 8, 'PrevLosses', 2, 'PrevPoints', 16, 'PrevDivision', 10")?;
    let all = call(&mut c, "SportsSeasonsComponent.getOverallSeasonInfo", Struct::new().with("MID", 0).with("SEAS", 2))?;
    report.check("HUT: seasons: getOverallSeasonInfo before the next season's first game: the last one's end (STA 2, a title)",
        all.error == 0 && all.body.int("STA") == Some(2), format!("{} STA {:?}", err(all.error), all.body.int("STA")));
    let cup = call(&mut c, "SportsCupsComponent.getCupInfo", Struct::new().with("MID", id).with("MTYP", 0))?;
    report.check("HUT: seasons: getCupInfo answers (season 1, no cup)", cup.error == 0 && cup.body.int("SID") == Some(1) && cup.body.int("CID") == Some(0),
        format!("{} season {:?} cup {:?}", err(cup.error), cup.body.int("SID"), cup.body.int("CID")));
    Ok(())
}

// 12. A card set another server loads while this one runs (the other blue/green slot): the next
// pack is made from it. Its training cards' amount, which a starter pack's training card shows in
// its attributes and STAT[3], is changed as that server's load would, with the file's SHA-256 in
// hut_static_files. The next server start (the reset section) loads the real file again.
fn reloaded(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_st", 4295))?;
    let id = c.id;
    club(&mut c, "HUT Static")?;
    pg.sql("BEGIN; UPDATE fcc_trainingcards SET amount = 77; \
        UPDATE hut_static_files SET sha = 'another server' WHERE file = 'fcc12_trainingcards.sql'; COMMIT;")?;
    starter(&mut c)?;
    let got = pg.sql(&format!("SELECT string_agg(attributes::text || ' ' || list_stats::text, ' ') FROM hut_cards \
        WHERE user_id = {id} AND sub_type BETWEEN 51 AND 62"))?;
    report.check("HUT: a training card table another server reloads shows in the next pack's training card (attributes, STAT[3])",
        got.trim() == "{77,77,77,77,77,77,77,77} {0,0,0,77,0,0}", format!("training card attributes and STAT {got:?}"));
    Ok(())
}

// 9. ClubsGeneration: a server start on an older generation deletes every club.
fn reset(report: &Report, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch) -> Result<(), String> {
    const CLUB_TABLES: [&str; 10] = ["hut_watching", "hut_offer_info", "hut_trade_info", "hut_cards", "hut_squad_info", "hut_gamer_info",
        "hut_version_info", "hut_general_info", "hut_tournaments", "hut_name_reservations"];
    pg.reset().and_then(|_| dbchecks::seed_hut(pg))?;
    // The first server makes the tables and a real club; rows in the tables no request fills are put in by hand.
    let (user, trade_id);
    {
        let srv = dbchecks::start(exe, &dir.join("1"), pg, fake, &[])?;
        let (mut c, _) = sign(srv.core, ("hut_rs", 4300))?;
        user = c.id;
        club(&mut c, "HUT Reset")?;
        let cards = starter(&mut c)?;
        let team = players(&mut c, &cards)?;
        to_sticker_book(&mut c, &team[..2])?;
        squad_save(&mut c, 0, "Reset Squad", 1, &[1], &team[..2])?;
        must(&mut c, "tournamentSaveData", Struct::new().with("TYPE", 0).with("DATA", Value::Blob(vec![1, 2, 3])))?;
        trade_id = list_card(&mut c, team[3], 1, 2, 3600)?;
    }
    pg.sql(&format!("INSERT INTO hut_watching VALUES ({user}, {trade_id}); \
        INSERT INTO hut_offer_info (trade_id, user_id, offer_state, credits, created_at_seconds) VALUES ({trade_id}, {user}, 1, 1, 1); \
        INSERT INTO user_settings VALUES ({user}, 'HutSeason', '{{}}'), ({user}, 'hk_opt', 'on'); UPDATE hut_reset SET generation = 0"))?;
    let count = |t: &str| n(pg, &format!("SELECT count(*) FROM {t}"));
    let seeded: Vec<(&str, i64)> = CLUB_TABLES.iter().map(|t| (*t, count(t))).collect();
    report.check("HUT: reset: setup, every club table has rows and hut_reset says generation 0", seeded.iter().all(|(_, c)| *c > 0)
        && n(pg, "SELECT max(generation) FROM hut_reset") == 0, format!("{seeded:?}"));
    let srv = dbchecks::start(exe, &dir.join("2"), pg, fake, &[])?;
    pg.poll("SELECT count(*) FROM hut_cards", 10 * S, |r| r == "0");
    let left: Vec<(&str, i64)> = CLUB_TABLES.iter().map(|t| (*t, count(t))).collect();
    report.check("HUT: reset: a start on an older generation deletes every club's rows (all ten club tables)", left.iter().all(|(_, c)| *c == 0), format!("{left:?}"));
    report.check("HUT: reset: the HutSeason settings go, other user_settings stay",
        n(pg, "SELECT count(*) FROM user_settings WHERE config_key = 'HutSeason'") == 0 && n(pg, "SELECT count(*) FROM user_settings WHERE config_key = 'hk_opt'") == 1, String::new());
    let generation = pg.sql("SELECT string_agg(generation::text, ',') FROM hut_reset")?;
    report.check("HUT: reset: the new generation (1) is stored, one row", generation == "1", generation);
    let (mut c, _) = sign(srv.core, ("hut_rs", 4300))?;
    let info = ch(&mut c, "gamerGetInfo", Struct::new())?;
    report.check("HUT: reset: the player has no club afterwards (CARDHOUSE_ERR_NO_PLAYER_INFO)", info.error == 67684, err(info.error));
    // The pre-reset grant row stays (hut_credit_grants is not a club table): what a new club gets then is the server's.
    let new = club(&mut c, "HUT Reset New")?;
    println!("note HUT: reset: a new club of a player who had the starting credits before the reset starts on {new} credits (hut_credit_grants rows: {})",
        count("hut_credit_grants"));
    starter(&mut c)?;
    drop(c);
    drop(srv);
    // What the next start fixes: training stored the old way (a training card's id, 1: slot 0 +3)
    // with the migration not done yet, a player card on 5 games, a contract card and its listing, a
    // training card without its face amount; and the yml files it syncs (an old hut-config.yml
    // from before .shipped, an operator's tournaments.yml).
    let player = n(pg, &format!("SELECT min(card_id) FROM hut_cards WHERE user_id = {user} AND sub_type <= 5"));
    let trained = n(pg, &format!("SELECT min(card_id) FROM hut_cards WHERE user_id = {user} AND sub_type BETWEEN 51 AND 62"));
    pg.sql(&format!("DELETE FROM hut_migrations; \
        UPDATE hut_cards SET list_training_cards = '{{1}}', uses_remaining = 5 WHERE card_id = {player}; \
        UPDATE hut_cards SET list_stats = '{{}}' WHERE card_id = {trained}; \
        INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, injury_type, morale, \
            owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, date_issued, team_id, \
            list_training_cards, uses_remaining, deck_type) \
        VALUES ({user}, '{{5,5,5,5,5,5,5,5}}', 4, 4000000, 0, 0, 0, 0, 0, 0, 1, 201, 0, 0, 0, 0, '{{}}', 201, 0, 0, '{{}}', 0, 1); \
        INSERT INTO hut_trade_info (user_id, card_id, starting_price, highest_bid, buy_out_price, seller_name, trade_state, duration_seconds, \
            created_at_seconds) SELECT {user}, card_id, 1, 0, 2, 'hut_rs', 1, 3600, 0 FROM hut_cards WHERE user_id = {user} AND sub_type = 201"))?;
    let third = dir.join("3");
    std::fs::create_dir_all(&third).map_err(e)?;
    let (edited, older) = (format!("{TOURNAMENTS_YML}\n# edited on this server\n"), format!("{TOURNAMENTS_YML}\n# an older build's\n"));
    for (file, text) in [("hut-config.yml", "Values:\n  - 999\n"), ("tournaments.yml", edited.as_str()), ("tournaments.yml.shipped", older.as_str())] {
        std::fs::write(third.join(file), text).map_err(e)?;
    }
    let srv = dbchecks::start(exe, &third, pg, fake, &[])?;
    let name = pg.sql("SELECT team_name FROM hut_gamer_info")?;
    report.check("HUT: reset: a second start (same generation) leaves the new club alone", name == "HUT Reset New" && n(pg, "SELECT max(generation) FROM hut_reset") == 1
        && n(pg, "SELECT count(*) FROM hut_reset") == 1, format!("club {name:?}"));
    let row = pg.sql(&format!("SELECT list_training_cards::text || '|' || uses_remaining FROM hut_cards WHERE card_id = {player}"))?;
    report.check("HUT: start: training stored as card ids becomes category boosts (once: hut_migrations), a player card holds 99 games",
        row == "{3,0,0,0,0}|99" && n(pg, "SELECT count(*) FROM hut_migrations WHERE name = 'training-boosts'") == 1, row);
    let gone = n(pg, "SELECT count(*) FROM hut_cards WHERE sub_type IN (86, 201)") + n(pg, "SELECT count(*) FROM hut_trade_info WHERE card_id NOT IN (SELECT card_id FROM hut_cards)");
    report.check("HUT: start: contract cards and their listings are deleted", gone == 0, format!("{gone} left"));
    let face = pg.sql(&format!("SELECT h.list_stats::text = ARRAY[0, 0, 0, t.amount, 0, 0]::text FROM hut_cards h \
        JOIN fcc_trainingcards t ON t.carddbid = h.db_id WHERE h.card_id = {trained}"))?;
    report.check("HUT: start: a training card made without its face amount gets it (STAT[3])", face == "t", face);
    let read = |f: &str| std::fs::read_to_string(third.join(f)).unwrap_or_default().replace("\r\n", "\n");
    let shipped = std::fs::read_to_string(Path::new(env!("CARGO_MANIFEST_DIR")).join("../../../zamboni/ZamboniUltimateTeam/hut-config.yml"))
        .unwrap_or_default().replace("\r\n", "\n");
    let backups = std::fs::read_dir(&third).map_err(e)?.flatten()
        .filter(|f| f.file_name().to_string_lossy().starts_with("hut-config.yml.bak-")).count();
    report.check("HUT: start: a hut-config.yml from before .shipped is kept as .bak-<time> and replaced by this build's (and its .shipped)",
        !shipped.is_empty() && read("hut-config.yml") == shipped && read("hut-config.yml.shipped") == shipped && backups == 1,
        format!("replaced {}, .shipped {}, {backups} backups", read("hut-config.yml") == shipped, read("hut-config.yml.shipped") == shipped));
    report.check("HUT: start: a tournaments.yml an operator edited (not this build's, not its .shipped) is kept",
        read("tournaments.yml") == edited.replace("\r\n", "\n"), String::new());
    drop(srv);
    Ok(())
}
