//! Hockey Ultimate Team checks (CardHouse, component 2148, and the seasons it shares a club with),
//! against a throwaway PostgreSQL, written from what the game and the database show, not from a
//! server's code, so the C# server and the Rust port are held to the same ones. `run` is the whole
//! set (conformance --db); the helpers are also what `dbchecks` (dbcompat) and `bench` (--hut) use.
//!
//! Every section signs in players of its own, so one failing section leaves the rest running on
//! the same server. The database is seeded with `hut_reset` at generation 2 (dbchecks::seed_hut):
//! C# turns HUT off on a database that never had its tables.

use std::collections::BTreeMap;
use std::path::Path;
use std::time::Duration;

use blaze_proto::tdf::{tag_name, Struct, Value};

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
// What a refused bid, buy-out or card offer answers: the game shows each code's own text.
pub const CARD_MISMATCH: u32 = 919652; // over the card's price ceiling
pub const TRADE_CLOSED: u32 = 1181796;
pub const TRADE_YOUR_CARD: u32 = 1247332;
pub const CARD_ALREADY_OFFERED: u32 = 1640548;
pub const TRADE_MISMATCH: u32 = 1706084; // not over the standing bid
pub const NO_TOURNAMENT_DATA: u32 = 6293604;

/// The HutStartingCredits the HUT set's server runs with, so its clubs can buy packs and bid (the
/// default is 0: dbchecks::hut checks it).
/// Day 1 of the daily reward, which a new club gets with its first getDeckInfo, is in it.
pub const STARTING_CREDITS: i64 = 20_000;
const DAY_1: i64 = 250;
/// hut-config.yml's Awards at their caps (HutConfig.MaxGameCredits): 2500 + 50*10 + 2*40 + 2*30 +
/// 2*30 + 5*20 + 1*100 + 1*100 + 100*10.
pub const MAX_GAME_CREDITS: i64 = 3000;
/// fcc_headcoachcards 2000010: mask 3 (skating, shooting), amount 36: 4 and 4, each less 2.
const COACH: (i64, [i64; 5]) = (2_000_010, [2, 2, 0, 0, 0]);
/// Store packs of packs.yml: PackStoreId (what createPack's PTYP takes) and CoinCost.
pub const PEEWEE: (u32, i64) = (60, 750);
pub const CONSUMABLES: (u32, i64) = (64, 300);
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
        CARD_MISMATCH => "CARDHOUSE_ERR_CARD_MISMATCH".into(),
        TRADE_CLOSED => "CARDHOUSE_ERR_TRADE_CLOSED".into(),
        TRADE_YOUR_CARD => "CARDHOUSE_ERR_TRADE_YOUR_CARD".into(),
        CARD_ALREADY_OFFERED => "CARDHOUSE_ERR_TRADE_CARD_ALREADY_OFFERED".into(),
        TRADE_MISMATCH => "CARDHOUSE_ERR_TRADE_MISMATCH".into(),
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
        .with("NAT", -1).with("PLRT", -1).with("IRET", 1u8).with("NUMR", 100).with("NOAC", 0).with("MYTR", mine as i32).with("STRT", 0))?;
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
    chk("HUT: a club (on HutStartingCredits' default, 1000, and day 1's 250), its starter pack, a squad and a listing are written", credits == 1250 && team.len() == 3 && sq.error == 0 && tid > 0,
        format!("credits {credits}, {} cards, squad {}, trade {tid}", cards.len(), err(sq.error)));
    Ok(())
}

/// The second server: the club by its login, its credits, the squad, and another player's search finds the listing.
pub fn compat_read(chk: &dyn Fn(&str, bool, String) -> bool, owner: &mut Client, other: &mut Client) -> Result<(), String> {
    let name = owner.name.clone();
    let r = must(owner, "login", Struct::new().with("PERS", name.clone()))?;
    chk("HUT: login names the club the other server made", r.body.str("NAME") == Some(COMPAT_CLUB), format!("{:?}", r.body.str("NAME")));
    let credits = deck_credits(owner)?;
    chk("HUT: the club's credits are as the other server left them (1250), its day 1 not paid again by a login here", credits == 1250, credits.to_string());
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

/// `hutawards`: only the coins of a finished game, about 4 minutes (the shortest game that pays).
pub fn awards_only(exe: &Path, out: &Path) -> serde_json::Value {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("HUT: awards only", || {
        let pg = Pg::start("awards")?;
        pg.reset().and_then(|_| dbchecks::seed_hut(&pg))?;
        let srv = dbchecks::start(exe, &out.join("main"), &pg, &fake, &[format!("HutStartingCredits: {}", STARTING_CREDITS - DAY_1).as_str()])?;
        for (name, ok, detail) in long_game(srv.core, &pg)? {
            report.check(&name, ok, detail);
        }
        awards(&report, &srv, &pg)
    });
    crate::conformance::finish(report, started, serde_json::json!({}))
}

/// `hutpacks`: only the pack sections, in under a minute (`run` holds a game of 4 minutes).
pub fn packs_only(exe: &Path, out: &Path) -> serde_json::Value {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("HUT: packs only", || {
        let pg = Pg::start("packs")?;
        pg.reset().and_then(|_| dbchecks::seed_hut(&pg))?;
        let srv = dbchecks::start(exe, &out.join("main"), &pg, &fake, &[format!("HutStartingCredits: {}", STARTING_CREDITS - DAY_1).as_str()])?;
        packs(&report, &srv, &pg)?;
        report.section("HUT: jerseys with no picture", || undrawable_jerseys(&report, &srv, &pg, exe, &out.join("jerseys"), &fake));
        odds(&report, &srv, &pg)
    });
    crate::conformance::finish(report, started, serde_json::json!({}))
}

/// `hutcards`: only the coach cards and the Change Team cards, a few minutes less than the whole set.
pub fn cards_only(exe: &Path, out: &Path) -> serde_json::Value {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("HUT: cards only", || {
        let pg = Pg::start("cards")?;
        pg.reset().and_then(|_| dbchecks::seed_hut(&pg))?;
        let srv = dbchecks::start(exe, &out.join("main"), &pg, &fake, &[format!("HutStartingCredits: {}", STARTING_CREDITS - DAY_1).as_str()])?;
        report.section("HUT: training", || training(&report, &srv, &pg));
        report.section("HUT: the head coach", || coach(&report, &srv, &pg));
        report.section("HUT: equip best", || equip_best(&report, &srv, &pg));
        report.section("HUT: coach cards", || coach_cards(&report, &srv, &pg, exe, &out.join("coach"), &fake));
        report.section("HUT: whole cards", || whole_cards(&report, &srv, &pg));
        report.section("HUT: Change Team cards", || change_team(&report, &srv, &pg, exe, &out.join("team"), &fake));
        Ok(())
    });
    crate::conformance::finish(report, started, serde_json::json!({}))
}

/// `hutreset`: only the reset of every club at a server start, under a minute.
pub fn reset_only(exe: &Path, out: &Path) -> serde_json::Value {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("HUT: clubs reset", || {
        let pg = Pg::start("hutreset")?;
        reset(&report, exe, &out.join("reset"), &pg, &fake)
    });
    crate::conformance::finish(report, started, serde_json::json!({}))
}

/// `hutmarket`: only the auction house and Single Player's opponents, under a minute.
pub fn market_only(exe: &Path, out: &Path) -> serde_json::Value {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("HUT: market only", || {
        let pg = Pg::start("market")?;
        pg.reset().and_then(|_| dbchecks::seed_hut(&pg))?;
        let srv = dbchecks::start(exe, &out.join("main"), &pg, &fake, &[format!("HutStartingCredits: {}", STARTING_CREDITS - DAY_1).as_str()])?;
        report.section("HUT: opponents", || opponents(&report, &srv, &pg));
        report.section("HUT: trades", || trades(&report, &srv, &pg));
        report.section("HUT: refused purchases", || purchases(&report, &srv, &pg));
        report.section("HUT: offers", || offers(&report, &srv, &pg));
        report.section("HUT: search filters", || search_filters(&report, &srv, &pg));
        report.section("HUT: trades keep stats", || trades_keep_stats(&report, &srv, &pg));
        Ok(())
    });
    crate::conformance::finish(report, started, serde_json::json!({}))
}

/// Opens the sections of the HUT set on a fresh database and one server.
pub fn run(report: &Report, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch) {
    if let Err(x) = pg.reset().and_then(|_| dbchecks::seed_hut(pg)) {
        report.check("HUT: database seeded for the HUT sections", false, x);
        return;
    }
    let srv = match dbchecks::start(exe, &dir.join("main"), pg, fake, &[format!("HutStartingCredits: {}", STARTING_CREDITS - DAY_1).as_str()]) {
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
        report.section("HUT: pack odds", || odds(report, &srv, pg));
        report.section("HUT: jerseys with no picture", || undrawable_jerseys(report, &srv, pg, exe, &dir.join("jerseys"), fake));
        report.section("HUT: credit grants", || credits(report, &srv, pg));
        report.section("HUT: daily reward", || daily(report, &srv, pg));
        report.section("HUT: coins earned in other modes", || outside(report, &srv, pg));
        report.section("HUT: squads", || squads(report, &srv, pg));
        report.section("HUT: opponents", || opponents(report, &srv, pg));
        report.section("HUT: trades", || trades(report, &srv, pg));
        report.section("HUT: refused purchases", || purchases(report, &srv, pg));
        report.section("HUT: offers", || offers(report, &srv, pg));
        report.section("HUT: search filters", || search_filters(report, &srv, pg));
        report.section("HUT: trades keep stats", || trades_keep_stats(report, &srv, pg));
        report.section("HUT: watching", || watching(report, &srv, pg));
        report.section("HUT: tournaments", || tournaments(report, &srv, pg));
        report.section("HUT: ownership", || ownership(report, &srv, pg));
        report.section("HUT: discardCard", || discard(report, &srv, pg));
        report.section("HUT: online seasons", || seasons(report, &srv, pg));
        report.section("HUT: training", || training(report, &srv, pg));
        report.section("HUT: the head coach", || coach(report, &srv, pg));
        report.section("HUT: coach cards", || coach_cards(report, &srv, pg, exe, &dir.join("coach"), fake));
        report.section("HUT: whole cards", || whole_cards(report, &srv, pg));
        report.section("HUT: Change Team cards", || change_team(report, &srv, pg, exe, &dir.join("team"), fake));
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
    report.check("HUT: packs: the first club starts on HutStartingCredits and day 1 of the daily reward", start == STARTING_CREDITS && pucks(pg, id) == STARTING_CREDITS,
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
    // A Peewee pack's and a Consumables pack's coins: one Peewee pack, then a Consumables pack's
    // left, which a Peewee pack cannot be bought with.
    let left = CONSUMABLES.1;
    pg.sql(&format!("UPDATE hut_general_info SET pucks = {} WHERE user_id = {id}", PEEWEE.1 + left))?;
    must(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    let rows = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}"));
    let r = ch(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    report.check("HUT: packs: a pack the club cannot pay for: NOT_ENOUGH_CREDITS, coins and cards unchanged",
        r.error == NOT_ENOUGH_CREDITS && pucks(pg, id) == left && n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id}")) == rows,
        format!("{} coins {} (want {left})", err(r.error), pucks(pg, id)));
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

/// The odds players see: 300 packs of a kind and how many hold a player whose card shows 80+, 85+ or 87+.
/// packs.yml's odds (tools/analysis/hut_pack_odds.py) with room for chance: each bound is 4 or more standard
/// deviations away. Until 2026-12-23 the packs went by hidden grades: 171 of 300 Standards held an 85+ and
/// 225 of 300 Jumbos an 87+.
fn odds(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    const PACKS: i64 = 300;
    let (mut c, _) = sign(srv.core, ("hut_od", 4260))?;
    let id = c.id;
    club(&mut c, "HUT Odds")?;
    let r = must(&mut c, "createPack", Struct::new().with("PTYP", STARTER))?;
    let (cards, players) = (cids(&r.body, "CDAT").len(), n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id} AND sub_type <= 5")));
    let good = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id} AND sub_type <= 5 AND rating >= 80"));
    report.check("HUT: pack odds: the starter pack's 22 players show 79 or less", players == 22 && good == 0,
        format!("{cards} cards, {players} players, {good} at 80+"));
    // (pack, name, (overall, fewest packs, most packs), the fewest and most Change Team cards)
    let kinds: [(u32, &str, [(i64, i64, i64); 3], (i64, i64)); 5] = [
        (60, "Peewee", [(80, 14, 64), (85, 0, 10), (87, 0, 5)], (0, 12)),
        (61, "Standard", [(80, 70, 142), (85, 0, 24), (87, 0, 12)], (0, 23)),
        (62, "Premium", [(80, 145, 215), (85, 3, 42), (87, 0, 20)], (2, 33)),
        (63, "Jumbo", [(80, 245, 295), (85, 26, 84), (87, 3, 42)], (9, 57)),
        (66, "Legacy", [(80, 300, 300), (85, 71, 139), (87, 17, 67)], (0, 0)),
    ];
    for (ptyp, name, bounds, (fewest_changes, most_changes)) in kinds {
        pg.sql(&format!("DELETE FROM hut_cards WHERE user_id = {id}; UPDATE hut_general_info SET pucks = 100000000 WHERE user_id = {id}"))?;
        let mut best = Vec::new();
        for _ in 0..PACKS {
            let r = must(&mut c, "createPack", Struct::new().with("PTYP", ptyp))?;
            best.push(cids(&r.body, "CDAT"));
        }
        let changes = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {id} AND sub_type = 81"));
        report.check(&format!("HUT: pack odds: {PACKS} {name} packs, their Change Team cards"),
            (fewest_changes..=most_changes).contains(&changes), format!("{changes} (want {fewest_changes} to {most_changes})"));
        // Every pack's best overall: (pack, card) pairs against the cards the server saved, 50 packs a query
        // (Windows takes 32,767 characters of command line).
        let mut tops: Vec<i64> = Vec::new();
        for (i, group) in best.chunks(50).enumerate() {
            let pairs: Vec<String> = group.iter().enumerate().flat_map(|(k, ids)| ids.iter().map(move |x| format!("({},{x})", i * 50 + k))).collect();
            let rows = pg.sql(&format!("SELECT max(CASE WHEN h.sub_type <= 5 THEN h.rating ELSE 0 END) FROM (VALUES {}) v(p, c) \
                JOIN hut_cards h ON h.card_id = v.c GROUP BY v.p", pairs.join(",")))?;
            tops.extend(rows.lines().filter_map(|l| l.trim().parse::<i64>().ok()));
        }
        for (overall, fewest, most) in bounds {
            let hit = tops.iter().filter(|&&t| t >= overall).count() as i64;
            report.check(&format!("HUT: pack odds: {PACKS} {name} packs, those with a player at {overall}+"),
                tops.len() as i64 == PACKS && (fewest..=most).contains(&hit), format!("{hit} of {} (want {fewest} to {most})", tops.len()));
        }
    }
    Ok(())
}

/// What a HUT login says of the daily reward: (DLRW, not 0 shows the popup; COND, the days received: the card
/// that is lit). The game's popup marks day i received when i < COND (guest sub_82F74658).
fn daily_login(c: &mut Client) -> Result<(i64, i64), String> {
    let name = c.name.clone();
    let r = must(c, "login", Struct::new().with("PERS", name))?;
    Ok((r.body.int("DLRW").unwrap_or(0) as i64, r.body.int("COND").unwrap_or(0) as i64))
}

/// The club's daily reward row, moved back a day (the server's clock is not the harness's to turn).
fn a_day_later(pg: &Pg, user: i64) -> Result<(), String> {
    pg.sql(&format!("UPDATE hut_tournaments SET tournament_data = convert_to((split_part(convert_from(tournament_data, 'UTF8'), ':', 1)::int - 1) \
        || ':' || split_part(convert_from(tournament_data, 'UTF8'), ':', 2), 'UTF8') WHERE user_id = {user} AND tournament_type = 11")).map(drop)
}

// The daily reward: day 1 paid, shown and lit; a new club's too, before its deck was ever read.
fn daily(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_dr", 4213))?;
    let id = c.id;
    let none = daily_login(&mut c)?;
    let rows = n(pg, &format!("SELECT count(*) FROM hut_tournaments WHERE user_id = {id}"));
    report.check("HUT: daily: a login without a club (the game's only one on a first visit) announces day 1 for the hub's popup and pays nothing yet", none == (1, 1) && rows == 0, format!("{none:?}, {rows} rows"));
    let deck = club(&mut c, "HUT Daily")?;
    let coins = pucks(pg, id);
    report.check("HUT: daily: the new club's first getDeckInfo has day 1's 250 on its starting credits, for the hub to show",
        deck == STARTING_CREDITS && coins == deck, format!("getDeckInfo {deck}, hut_general_info {coins}"));
    let again = daily_login(&mut c)?;
    report.check("HUT: daily: the same day again pays nothing, no popup, day 1 still lit for View Daily Reward Status",
        again == (0, 1) && pucks(pg, id) == coins, format!("{again:?}, coins {}", pucks(pg, id)));
    let mut want = coins;
    let mut got = Vec::new();
    for pay in [300, 400, 500, 600, 750, 1000, 250] {
        a_day_later(pg, id)?;
        want += pay;
        let l = daily_login(&mut c)?;
        got.push((l.0, l.1, pucks(pg, id) == want));
    }
    report.check("HUT: daily: days 2 to 7 and round to 1 each pay their coins and light their own card",
        got == [2, 3, 4, 5, 6, 7, 1].map(|d| (d, d, true)), format!("{got:?}"));
    // A named club that logs in before any getDeckInfo. A login that cannot pay must not use the day up: here
    // the database first refuses this club's 250 coins.
    let (mut b, _) = sign(srv.core, ("hut_dr2", 4214))?;
    must(&mut b, "gamerSetInfo", Struct::new().with("INFO", Struct::new().with("NAME", "HUT Daily 2").with("TMAB", "HUT")))?;
    pg.sql(&format!("ALTER TABLE hut_general_info ADD CONSTRAINT hut_dr2 CHECK (user_id <> {0} OR pucks <= {1}) NOT VALID", b.id, STARTING_CREDITS - DAY_1))?;
    let failed = daily_login(&mut b)?;
    let row = n(pg, &format!("SELECT count(*) FROM hut_tournaments WHERE user_id = {}", b.id));
    pg.sql("ALTER TABLE hut_general_info DROP CONSTRAINT hut_dr2")?;
    let next = daily_login(&mut b)?;
    report.check("HUT: daily: a login before any getDeckInfo whose coins could not be paid does not use day 1 up: the next login pays it on the starting credits",
        failed == (0, 0) && row == 0 && next == (1, 1) && pucks(pg, b.id) == STARTING_CREDITS,
        format!("failed {failed:?} with {row} rows, next {next:?}, coins {}", pucks(pg, b.id)));
    Ok(())
}

/// Extras > Redeem Coin Reward: setSpecialReward with the balance the game holds; the coins it is told were paid.
fn redeem(c: &mut Client, flag: i32, amount: i32) -> Result<i64, String> {
    let r = must(c, "setSpecialReward", Struct::new().with("UID", 0).with("RWRD", flag).with("PARM", amount))?;
    Ok(r.body.int("COIN").unwrap_or(0) as i64)
}

// Coins earned in the game's other modes, handed in from its own balance.
fn outside(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (play, misc, persistence) = (512, 4096, 1024); // RewardFlag
    let (mut c, _) = sign(srv.core, ("hut_oc", 4215))?;
    let id = c.id;
    let none = redeem(&mut c, play, 900)?;
    report.check("HUT: other modes: nothing is paid without a club", none == 0, none.to_string());
    club(&mut c, "HUT Outside")?;
    let of = |g: i64| pucks(pg, id) - STARTING_CREDITS == g;
    let (scenario, earlier) = (redeem(&mut c, misc, 0)?, redeem(&mut c, persistence, -1)?);
    report.check("HUT: other modes: the Moments Live and earlier-HUT requests pay nothing", scenario == 0 && earlier == 0 && of(0),
        format!("COIN {scenario}, {earlier}, coins {}", pucks(pg, id)));
    let paid = redeem(&mut c, play, 900)?;
    let deck = deck_credits(&mut c)?;
    report.check("HUT: other modes: a balance of 900 is paid: COIN 900 (the game empties its balance by it), and getDeckInfo shows it",
        paid == 900 && of(900) && deck == STARTING_CREDITS + 900, format!("COIN {paid}, hut_general_info {}, getDeckInfo {deck}", pucks(pg, id)));
    let (second, third) = (redeem(&mut c, play, 2500)?, redeem(&mut c, play, 700)?);
    report.check("HUT: other modes: no daily limit: more balances the same day are paid whole", second == 2500 && third == 700 && of(4100),
        format!("COIN {second}, {third}, coins {}", pucks(pg, id)));
    let mut bad = Vec::new();
    for v in [0, -1, i32::MIN] {
        bad.push(redeem(&mut c, play, v)?);
    }
    report.check("HUT: other modes: nothing and negative amounts pay nothing", bad == [0; 3] && of(4100), format!("{bad:?}"));
    let forged = redeem(&mut c, play, i32::MAX)?;
    report.check("HUT: other modes: a forged amount pays the most a game can hold, 2,500", forged == 2500 && of(6600), format!("COIN {forged}"));
    Ok(())
}

// 2. The starting credits, once.
fn credits(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_cr", 4211))?;
    let id = c.id;
    let first = club(&mut c, "HUT Credits")?;
    let grants = || n(pg, &format!("SELECT count(*) FROM hut_credit_grants WHERE user_id = {id}"));
    report.check("HUT: credits: the first club gets HutStartingCredits (and day 1) once (hut_credit_grants row)", first == STARTING_CREDITS && grants() == 1,
        format!("credits {first}, grant rows {}", grants()));
    let r = must(&mut c, "resetUser", Struct::new().with("UID", id))?;
    let left: Vec<i64> = ["hut_gamer_info", "hut_general_info", "hut_cards"].iter()
        .map(|t| n(pg, &format!("SELECT count(*) FROM {t} WHERE user_id = {id}"))).collect();
    report.check("HUT: credits: resetUser deletes the club (gamer, general info) and keeps the grant row",
        left == [0, 0, 0] && grants() == 1, format!("{} rows left {left:?}, grant rows {}", err(r.error), grants()));
    let again = club(&mut c, "HUT Credits 2")?;
    report.check("HUT: credits: the club made again after resetUser starts without them, on day 1 of the daily reward alone",
        again == DAY_1 && pucks(pg, id) == DAY_1 && grants() == 1, format!("credits {again}, hut_general_info {}, grant rows {}", pucks(pg, id), grants()));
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
    report.check("HUT: squads: squadSave over an existing squad keeps its id and name and replaces its content",
        r.error == 0 && r.body.int("SQID") == Some(sq as i128) && list == [(sq, "Renamed".to_string())] && rows == 1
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
        r.error == 0 && pucks(pg, cb) == STARTING_CREDITS && pucks(pg, cc) == 19_700 && low.error == TRADE_MISMATCH
            && trade(&seen, tid).is_some_and(|t| t.int("HBID") == Some(300) && t.int("YBID") == Some(1)),
        format!("B {} C {} low bid {}", pucks(pg, cb), pucks(pg, cc), err(low.error)));
    let r = bid(&mut b, tid, 1000)?;
    let state = n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {tid}"));
    report.check("HUT: trades: a buy-out: the card moves to the buyer (hut_cards.user_id), the seller gets the coins, the other bid is refunded",
        r.error == 0 && card_row(pg, x).starts_with(&format!("{cb}|1|")) && state == 4 && pucks(pg, ca) == STARTING_CREDITS + 1000
            && pucks(pg, cb) == STARTING_CREDITS - 1000 && pucks(pg, cc) == STARTING_CREDITS,
        format!("{} card {} trade state {state}, coins A {} B {} C {}", err(r.error), card_row(pg, x), pucks(pg, ca), pucks(pg, cb), pucks(pg, cc)));
    let late = bid(&mut c, tid, 1200)?;
    report.check("HUT: trades: a bid on a closed trade is refused and takes no coins", late.error == TRADE_CLOSED && pucks(pg, cc) == STARTING_CREDITS, err(late.error));

    // The Auction Assistant: the sale's price on the card's type, by any reply that shows the card;
    // kept when a side clears the closed trade (the game does so once it has shown it).
    ch(&mut a, "ISViewTrade", Struct::new().with("TID", tid).with("REM", 1))?;
    let cleared = n(pg, &format!("SELECT count(*) FROM hut_trade_info WHERE trade_id = {tid}")) == 0;
    let db = n(pg, &format!("SELECT db_id FROM hut_cards WHERE card_id = {x}"));
    let v = must(&mut c, "viewCards", Struct::new().with("CARD", ids_value(&[x, z])).with("AHSD", true))?;
    let price = |id: i64, tag: &str| v.body.list("AHST").unwrap_or(&[]).iter().filter_map(|a| a.as_struct())
        .find(|a| a.int("DBID") == Some(id as i128)).and_then(|a| a.int(tag));
    let zdb = n(pg, &format!("SELECT db_id FROM hut_cards WHERE card_id = {z}"));
    report.check("HUT: trades: the Auction Assistant (AHST) has the sold card's average and last price, zeros for a card never sold",
        cleared && price(db, "AHAS") == Some(1000) && price(db, "AHLS") == Some(1000) && price(db, "AHAT") == Some(0) && price(zdb, "AHAS") == Some(0),
        format!("{:?} {:?} {:?}, unsold {:?}", price(db, "AHAS"), price(db, "AHLS"), price(db, "AHAT"), price(zdb, "AHAS")));
    // Coins cannot be moved to a second account through a junk card.
    let high = list_card(&mut a, cards[5], 1, 900_000, 3600)?;
    let at = n(pg, &format!("SELECT buy_out_price FROM hut_trade_info WHERE trade_id = {high}"));
    let own = list_card(&mut a, cards[4], 100, 0, 3600)?;
    let mine = bid(&mut a, own, 50)?;
    let over = bid(&mut b, own, 900_000)?;
    report.check("HUT: trades: a buy-out over the card's ceiling is listed at the ceiling; a bid over it and a bid on one's own listing are refused",
        (1_500..=225_000).contains(&at) && mine.error == TRADE_YOUR_CARD && over.error == CARD_MISMATCH && n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {own}")) == 1,
        format!("listed at {at} own {} bid {}", err(mine.error), err(over.error)));
    pg.sql(&format!("INSERT INTO hut_sales (db_id, credits, cards, seller_id, buyer_id, sold_at_seconds) \
        SELECT {zdb}, 100, 0, {ca}, {cc}, EXTRACT(EPOCH FROM now())::bigint FROM generate_series(1, 3)"))?;
    let fourth = bid(&mut c, own, 50)?;
    let other = bid(&mut b, own, 60)?;
    report.check("HUT: trades: a club that bought 3 cards of one seller today can buy a fourth, and so can another club",
        fourth.error == 0 && other.error == 0, format!("{} {}", err(fourth.error), err(other.error)));
    pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 5000 WHERE trade_id = {own}"))?;
    search(&mut c, false)?;

    // A short listing with a bid that met the reserve. The bid lands in the last 30 s of the
    // period, which C# answers by adding 30 s (an auction sniper's extension): the expiry is
    // brought forward in the database instead, so both servers are held to the same settlement.
    let (before_a, before_b) = (pucks(pg, ca), pucks(pg, cb));
    let t2 = list_card(&mut a, y, 100, 1500, 2)?;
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

/// A squad's 31 places as the game saves them: 18 skaters, the 2 goalies at 18 and 19, then the scratches (0: none).
fn lineup(c: &mut Client, cards: &[i64]) -> Result<(Vec<i64>, [i64; 2]), String> {
    let r = must(c, "viewCards", Struct::new().with("CARD", ids_value(cards)))?;
    let of = |goalie: bool| -> Vec<i64> {
        r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|c| c.as_struct())
            .filter(|c| c.int("SUB").is_some_and(|s| if goalie { s == 5 } else { (0..5).contains(&s) }))
            .filter_map(|c| c.int("CID")).map(|v| v as i64).collect()
    };
    let (skaters, goalies) = (of(false), of(true));
    if skaters.len() < 18 || goalies.len() < 2 {
        return Err(format!("the starter pack has {} skaters and {} goalies", skaters.len(), goalies.len()));
    }
    let mut team = skaters[..18].to_vec();
    team.extend(&goalies[..2]);
    team.resize(31, 0);
    Ok((team, [goalies[0], goalies[1]]))
}

/// squadSearch as Single Player's opponent list asks it, `times` over (it draws ten clubs at random): (club, squad).
fn search_opponents(c: &mut Client, times: usize) -> Result<Vec<(i64, i64)>, String> {
    let mut seen = Vec::new();
    for _ in 0..times {
        let r = must(c, "squadSearch", Struct::new().with("NAME", "").with("MAXN", 10))?;
        for t in r.body.list("RTLT").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()) {
            // OID the club, SQID its squad.
            let id = (t.int("OID").unwrap_or(0) as i64, t.int("SQID").unwrap_or(0) as i64);
            if !seen.contains(&id) {
                seen.push(id);
            }
        }
    }
    Ok(seen)
}

/// What is wrong with an opponent as the game would load it (squadLoad): "" for a full lineup.
fn lineup_fault(c: &mut Client, club: i64, squad: i64) -> Result<String, String> {
    let r = ch(c, "squadLoad", Struct::new().with("UID", club).with("SQID", squad))?;
    if r.error != 0 {
        return Ok(err(r.error));
    }
    let sub: Vec<i128> = r.body.list("PLRS").unwrap_or(&[]).iter().filter_map(|p| p.as_struct())
        .map(|p| if p.int("CID").unwrap_or(0) == 0 { -1 } else { p.int("SUB").unwrap_or(-1) }).collect();
    let goalies = (18..20).filter(|i| sub.get(*i) == Some(&5)).count();
    let skaters = (0..18).filter(|i| sub.get(*i).is_some_and(|s| (0..5).contains(s))).count();
    Ok(if (skaters, goalies) == (18, 2) { String::new() } else { format!("{skaters} skaters, {goalies} goalies") })
}

// 4a. Single Player's opponents. A squad keeps its cards' ids after they are gone, so every way a lineup loses its
// goalie (or a skater) is made here: sold, quick sold, moved to the Trade Pile, never filled, a skater in goal.
fn opponents(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut me, _) = sign(srv.core, ("hut_op0", 4300))?;
    club(&mut me, "HUT Opp Me")?;
    let faults = ["full", "goalie sold", "goalie quick sold", "goalie on the Trade Pile", "a skater in goal", "nothing saved", "a skater quick sold"];
    let (mut clubs, mut teams) = (Vec::new(), Vec::new());
    for (i, what) in faults.iter().enumerate() {
        let name = format!("hut_op{}", i + 1);
        let (mut c, _) = sign(srv.core, (&name, 4301 + i as u64))?;
        club(&mut c, &format!("HUT Opp {i}"))?;
        let cards = starter(&mut c)?;
        let (mut team, goalies) = lineup(&mut c, &cards)?;
        to_sticker_book(&mut c, &team[..20])?;
        match *what {
            "a skater in goal" => team.swap(0, 18),
            "nothing saved" => team = vec![0; 31],
            _ => {}
        }
        let sq = squad_save(&mut c, 0, what, 1, &[1, 2, 3], &team)?.body.int("SQID").unwrap_or(0) as i64;
        match *what {
            "goalie sold" => {
                let tid = list_card(&mut c, goalies[0], 100, 500, 3600)?;
                let r = bid(&mut me, tid, 500)?;
                if r.error != 0 {
                    return Err(format!("buying the goalie: {}", err(r.error)));
                }
            }
            "goalie quick sold" => { must(&mut c, "discardCard", Struct::new().with("CID", goalies[0]).with("CRED", 0))?; }
            "goalie on the Trade Pile" => { must(&mut c, "moveCard", Struct::new().with("CID", goalies[0]).with("DECK", 5u32).with("SWAP", 0))?; }
            "a skater quick sold" => { must(&mut c, "discardCard", Struct::new().with("CID", team[3]).with("CRED", 0))?; }
            _ => {}
        }
        teams.push((c.id, sq, goalies[0]));
        clubs.push(c);
    }
    let name = |club: i64| teams.iter().position(|t| t.0 == club).map_or(club.to_string(), |i| faults[i].to_string());
    // Every opponent the search can give, loaded as the game loads it.
    let offered = search_opponents(&mut me, 12)?;
    let mut bad = Vec::new();
    for (club, squad) in &offered {
        let fault = lineup_fault(&mut me, *club, *squad)?;
        if !fault.is_empty() {
            bad.push(format!("{}: {fault}", name(*club)));
        }
    }
    report.check("HUT: opponents: every club squadSearch offers has 18 skaters and 2 goalies when squadLoad gives its lineup",
        bad.is_empty() && !offered.is_empty(), format!("{} offered, wrong: {bad:?}", offered.len()));
    report.check("HUT: opponents: the club with a full lineup is offered", offered.contains(&(teams[0].0, teams[0].1)), format!("{:?}", offered.iter().map(|o| name(o.0)).collect::<Vec<_>>()));
    // Stats > Leaderboards' Challenge Team names the club alone (SQID 0).
    let play = |c: &mut Client, club: i64| ch(c, "squadLoad", Struct::new().with("UID", club).with("SQID", 0)).map(|r| r.error);
    let (whole, broken) = (play(&mut me, teams[0].0)?, play(&mut me, teams[1].0)?);
    report.check("HUT: opponents: Challenge Team on a club without its goalie is refused (the game says it has no valid roster), on a full one it loads",
        whole == 0 && broken == UNKNOWN, format!("full {} without {}", err(whole), err(broken)));
    // The Trade Pile's goalie goes back to the collection: the club is an opponent again.
    let back = &mut clubs[3];
    must(back, "stickerBookCard", Struct::new().with("CID", teams[3].2).with("SWAP", 0))?;
    // A second, whole squad stands in for a broken active one.
    let c = &mut clubs[4];
    let cards = pg.sql(&format!("SELECT array_to_string(array_agg(card_id ORDER BY sub_type = 5, card_id), ',') FROM hut_cards WHERE user_id = {} AND sub_type <= 5 AND deck_type = 7", teams[4].0))?;
    let mut ids: Vec<i64> = cards.trim().split(',').filter_map(|v| v.parse().ok()).collect();
    ids.resize(31, 0);
    let second = squad_save(c, 0, "Second", 1, &[1, 2, 3], &ids)?.body.int("SQID").unwrap_or(0) as i64;
    let offered = search_opponents(&mut me, 12)?;
    report.check("HUT: opponents: a club whose goalie is back in its collection is offered again; one with a broken active squad and a full second one, by the second",
        offered.contains(&(teams[3].0, teams[3].1)) && offered.contains(&(teams[4].0, second)), format!("{:?}, second {second}", offered.iter().map(|o| (name(o.0), o.1)).collect::<Vec<_>>()));
    Ok(())
}

// 4b. Purchases the server must not refuse, and the refusals' reasons.
fn purchases(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_pa", 4380))?;
    let (mut b, _) = sign(srv.core, ("hut_pb", 4381))?;
    let (mut c, _) = sign(srv.core, ("hut_pc", 4382))?;
    for (u, name) in [(&mut a, "HUT Buys A"), (&mut b, "HUT Buys B"), (&mut c, "HUT Buys C")] {
        club(u, name)?;
    }
    let cards = starter(&mut a)?;
    let mine = starter(&mut b)?; // before he buys any: a club with cards gets no starter pack
    let cards = players(&mut a, &cards)?;
    let (ca, cb, cc) = (a.id, b.id, c.id);
    let state = |t: i64| n(pg, &format!("SELECT trade_state FROM hut_trade_info WHERE trade_id = {t}"));

    // A new card set rates a listed player lower: his listing's own Buy Now is over the new ceiling (v0.35.0's Legacy cards).
    pg.sql(&format!("UPDATE hut_cards SET rating = 79, rare_flag = 0 WHERE card_id = {}", cards[0]))?;
    let t = list_card(&mut a, cards[0], 100, 7_500, 3600)?;
    pg.sql(&format!("UPDATE hut_cards SET rating = 74 WHERE card_id = {}", cards[0]))?;
    let r = bid(&mut b, t, 7_500)?;
    report.check("HUT: purchases: Buy Now at the listed price works after a new card set lowered the card's price ceiling",
        r.error == 0 && state(t) == 4 && card_row(pg, cards[0]).starts_with(&format!("{cb}|1|")), format!("{} state {}, card {}", err(r.error), state(t), card_row(pg, cards[0])));

    // The high bidder buys the card out: his own bid, still held, is part of the price.
    pg.sql(&format!("UPDATE hut_cards SET rating = 79, rare_flag = 0 WHERE card_id = {}", cards[1]))?;
    pg.sql(&format!("UPDATE hut_general_info SET pucks = 5000 WHERE user_id = {cc}"))?;
    let t = list_card(&mut a, cards[1], 100, 4_500, 3600)?;
    let before = pucks(pg, ca);
    let first = bid(&mut c, t, 3_000)?;
    let r = bid(&mut c, t, 4_500)?;
    report.check("HUT: purchases: the high bidder with 5,000 coins, 3,000 of them in the bid, can Buy Now at 4,500 and has 500 left",
        first.error == 0 && r.error == 0 && pucks(pg, cc) == 500 && pucks(pg, ca) == before + 4_500 && card_row(pg, cards[1]).starts_with(&format!("{cc}|1|")),
        format!("{} coins C {} A {} (from {before}), card {}", err(r.error), pucks(pg, cc), pucks(pg, ca), card_row(pg, cards[1])));
    let t = list_card(&mut a, cards[2], 100, 1_000, 3600)?;
    let r = bid(&mut c, t, 1_000)?;
    report.check("HUT: purchases: without the coins: CARDHOUSE_ERR_NOT_ENOUGH_CREDITS, nothing changes", r.error == NOT_ENOUGH_CREDITS && pucks(pg, cc) == 500 && state(t) == 1,
        format!("{} coins {}", err(r.error), pucks(pg, cc)));

    // An auction that ran out while the buyer looked at it, not settled yet: over, and the high bidder's.
    let held = bid(&mut c, t, 200)?;
    pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 5000 WHERE trade_id = {t}"))?;
    let r = bid(&mut b, t, 1_000)?;
    search(&mut b, false)?;
    report.check("HUT: purchases: Buy Now on an auction whose time ran out: CARDHOUSE_ERR_TRADE_CLOSED, and the card is its high bidder's",
        held.error == 0 && r.error == TRADE_CLOSED && card_row(pg, cards[2]).starts_with(&format!("{cc}|1|")), format!("{} card {}", err(r.error), card_row(pg, cards[2])));
    // Two buyers at once: one gets it, the other is told the auction is over.
    let t = list_card(&mut a, cards[3], 100, 300, 3600)?;
    let (r1, r2) = std::thread::scope(|s| {
        let one = s.spawn(|| bid(&mut b, t, 300));
        let two = bid(&mut c, t, 300);
        (one.join().map_err(|_| "a bid panicked".to_string()).and_then(|r| r), two)
    });
    let mut got = [r1?.error, r2?.error];
    got.sort_unstable();
    report.check("HUT: purchases: two Buy Nows at once: one buys, the other gets CARDHOUSE_ERR_TRADE_CLOSED", got == [0, TRADE_CLOSED], format!("{} {}", err(got[0]), err(got[1])));
    // An offered card already up for trade.
    list_card(&mut b, mine[0], 100, 0, 3600)?;
    let t = list_card(&mut a, cards[4], 0, 0, 3600)?;
    let r = ch(&mut b, "ISOfferTrade", Struct::new().with("TID", t).with("CRED", 0).with("CARD", ids_value(&[mine[0]])))?;
    report.check("HUT: purchases: offering a card that is up for trade: CARDHOUSE_ERR_TRADE_CARD_ALREADY_OFFERED, no offer is kept",
        r.error == CARD_ALREADY_OFFERED && n(pg, &format!("SELECT count(*) FROM hut_offer_info WHERE trade_id = {t}")) == 0, err(r.error));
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

/// What a card is, by the game's own tags: everything it is sent with but whose it is and where (CDST its state,
/// OWNR how many clubs have had it). No training is the same as five boosts of 0.
fn stats_of(x: &Struct) -> BTreeMap<String, String> {
    let mut m: BTreeMap<String, String> = x.fields.iter().map(|(t, v)| (tag_name(*t), format!("{v:?}"))).collect();
    m.retain(|t, _| t != "CDST" && t != "OWNR");
    let mut trng = ints_of(x, "TRNG");
    trng.resize(5, 0);
    m.insert("TRNG".into(), format!("{trng:?}"));
    m
}

/// The tags whose values differ, with both values (empty: the same card).
fn changed(a: &Struct, b: &Struct) -> Vec<String> {
    let (a, b) = (stats_of(a), stats_of(b));
    let keys: std::collections::BTreeSet<&String> = a.keys().chain(b.keys()).collect();
    keys.into_iter().filter(|k| a.get(*k) != b.get(*k)).map(|k| format!("{k} {:?} -> {:?}", a.get(k), b.get(k))).collect()
}

/// A card's whole row but whose it is and where.
fn stored_stats(pg: &Pg, card: i64) -> String {
    pg.sql(&format!("SELECT to_jsonb(c) - 'user_id' - 'state_id' - 'deck_type' - 'owners' FROM hut_cards c WHERE card_id = {card}")).unwrap_or_else(|x| x)
}

/// 5b. A trade changes whose a card is, never what it is (player report 2026-12-25: "after a trade is made, there
/// stats change"). The ways it could:
/// - the settlement writes the row's ratings, categories, career or season stats, position, team or training: each
///   card's whole row is compared, by Buy Now, an auction that ran out and an offer of cards;
/// - a listing or an offer shows a club the card with another club's head coach on it, so its categories change as
///   it changes hands: each club's own view of each card is compared before and after, in every screen that shows it
///   (ISSearch, ISViewTrade, ISGetOffers, the watch list, viewCards, New Items);
/// - the coach's boosts are saved with the card: its row, again once it is in the collection;
/// - another card of either club changes with the trade: both clubs' other cards are compared too.
fn trades_keep_stats(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut a, _) = sign(srv.core, ("hut_ka", 4242))?;
    let (mut b, _) = sign(srv.core, ("hut_kb", 4243))?;
    club(&mut a, "HUT Keep A")?;
    club(&mut b, "HUT Keep B")?;
    // Each club has a head coach of its own: 2000010 is +2 skating, +2 shooting; 2000021 +2, +3, 0, +3, -2.
    let pick = |c: &mut Client, coach: i64| -> Result<(Vec<i64>, Vec<i64>), String> {
        let ids = starter(c)?;
        let cards = view(c, &ids)?;
        let skaters: Vec<i64> = cards.iter().filter(|x| (0..=4).contains(&sub(x))).map(cid).collect();
        let manager = bare_card(pg, c.id, coach, 7, "{}", "{}")?;
        // The players that are traded have played, trained, been hurt and changed position and team.
        pg.sql(&format!("UPDATE hut_cards SET list_training_cards = '{{4,0,1,0,7}}', list_stats = '{{31,12,19,8,-3,2}}', injury_games = 3, \
            injury_type = 2, preferred_position_id = 4, team_id = 9, changed_team = 9 WHERE card_id IN ({}, {})", skaters[0], skaters[2]))?;
        must(c, "squadSave", Struct::new().with("SQID", 0).with("NAME", "Kept").with("FORM", 1u32).with("CHEM", 5u32)
            .with("LINE", ids_value(&[1])).with("MNGR", manager).with("PLRS", ids_value(&[])).with("RTNG", 3u32)
            .with("RDEF", 50u8).with("RGK", 60u8).with("ROFF", 70u8).with("COPY", 0u8))?;
        deck_credits(c)?;
        Ok((skaters, ids))
    };
    let (sa, all_a) = pick(&mut a, 2_000_010)?;
    let (sb, all_b) = pick(&mut b, 2_000_021)?;
    let kept_a: Vec<i64> = all_a.iter().copied().filter(|c| !sa[..3].contains(c)).collect();
    let kept_b: Vec<i64> = all_b.iter().copied().filter(|c| sb[0] != *c).collect();
    let (a_before, b_before) = (view(&mut a, &sa[..3])?, view_one(&mut b, sb[0])?);
    let (others_a, others_b) = (view(&mut a, &kept_a)?, view(&mut b, &kept_b)?);
    let rows: Vec<(i64, String)> = sa[..3].iter().chain(&sb[..1]).map(|c| (*c, stored_stats(pg, *c))).collect();
    let boosted = |x: &Struct| ints_of(x, "TRNG");
    report.check("HUT: trades keep stats: each club's players have its own coach's boosts before a trade (the case is a real one)",
        boosted(&a_before[0]) == [6, 2, 1, 0, 7] && boosted(&b_before) == [6, 3, 1, 3, 5], format!("A {:?} B {:?}", boosted(&a_before[0]), boosted(&b_before)));

    let listed = |found: &[Struct], tid: i64| -> Result<Struct, String> {
        trade(found, tid).and_then(|t| t.strukt("CDAT")).cloned().ok_or_else(|| format!("trade {tid} with no card"))
    };
    let one_trade = |c: &mut Client, tid: i64| -> Result<Struct, String> {
        let r = must(c, "ISViewTrade", Struct::new().with("TID", tid).with("REM", 0))?;
        r.body.strukt("INFO").and_then(|t| t.strukt("CDAT")).cloned().ok_or_else(|| format!("ISViewTrade {tid}: no card"))
    };
    let watched = |c: &mut Client, tid: i64| -> Result<Struct, String> {
        let r = must(c, "ISWatchList", Struct::new())?;
        let l: Vec<Struct> = r.body.list("SRES").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()).cloned().collect();
        listed(&l, tid)
    };
    let unassigned = |c: &mut Client, card: i64| -> Result<Struct, String> {
        let name = c.name.clone();
        let r = must(c, "getDeckInfo", Struct::new().with("PERS", name).with("VER", Struct::new()))?;
        r.body.list("UCDL").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).find(|x| cid(x) == card).cloned()
            .ok_or_else(|| format!("card {card} is not in New Items"))
    };

    // Buy Now, then an auction that runs out with a bid.
    for (i, how) in [(0usize, "Buy Now"), (1, "a won auction")] {
        let card = sa[i];
        let tid = list_card(&mut a, card, 100, 1000, 3600)?;
        let found = search(&mut b, false)?;
        let offered = listed(&found, tid)?;
        must(&mut b, "ISWatchTrade", Struct::new().with("TID", tid))?;
        let same = [one_trade(&mut b, tid)?, watched(&mut b, tid)?, view_one(&mut b, card)?];
        report.check(&format!("HUT: trades keep stats: {how}: the card is the same in the buyer's search, trade view, watch list and card view"),
            same.iter().all(|x| changed(&offered, x).is_empty()), format!("{:?}", same.iter().map(|x| changed(&offered, x)).collect::<Vec<_>>()));
        let own = [one_trade(&mut a, tid)?, listed(&search(&mut a, true)?, tid)?];
        report.check(&format!("HUT: trades keep stats: {how}: listing a card does not change it for its seller"),
            own.iter().all(|x| changed(&a_before[i], x).is_empty()), format!("{:?}", own.iter().map(|x| changed(&a_before[i], x)).collect::<Vec<_>>()));
        let r = bid(&mut b, tid, if i == 0 { 1000 } else { 150 })?;
        if i == 1 {
            pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 9000 WHERE trade_id = {tid}"))?;
            search(&mut b, false)?;
        }
        let bought = [unassigned(&mut b, card)?, view_one(&mut b, card)?];
        report.check(&format!("HUT: trades keep stats: {how}: the buyer gets the card as he saw it for sale"),
            r.error == 0 && card_row(pg, card).starts_with(&format!("{}|", b.id)) && bought.iter().all(|x| changed(&offered, x).is_empty()),
            format!("{} for sale -> bought {:?}", err(r.error), changed(&offered, &bought[0])));
        let sold = one_trade(&mut a, tid)?;
        report.check(&format!("HUT: trades keep stats: {how}: the seller's closed trade shows the card he sold"),
            changed(&a_before[i], &sold).is_empty(), format!("{:?}", changed(&a_before[i], &sold)));
    }

    // Cards for cards.
    let (x, y) = (sa[2], sb[0]);
    let tid = list_card(&mut a, x, 0, 0, 3600)?;
    let for_sale = listed(&search(&mut b, false)?, tid)?;
    let r = must(&mut b, "ISOfferTrade", Struct::new().with("TID", tid).with("CRED", 0).with("CARD", ids_value(&[y])))?;
    let offers = must(&mut a, "ISGetOffers", Struct::new().with("TID", tid).with("NUMR", 50).with("STRT", 0u32).with("NOAC", 0u32).with("MSID", 0u32))?;
    let offered = offers.body.list("LIST").and_then(|l| l.first()).and_then(|o| o.as_struct()).and_then(|o| o.list("CDAT"))
        .and_then(|l| l.first()).and_then(|x| x.as_struct()).cloned().ok_or("ISGetOffers: no card")?;
    must(&mut a, "ISAdminOffer", Struct::new().with("OID", r.body.int("OID").unwrap_or(0)).with("STAT", 2))?;
    let (got_a, got_b) = (unassigned(&mut a, y)?, unassigned(&mut b, x)?);
    report.check("HUT: trades keep stats: cards for cards: each club gets the card as it saw it in the offer",
        changed(&offered, &got_a).is_empty() && changed(&for_sale, &got_b).is_empty(),
        format!("A's new card {:?}, B's {:?}", changed(&offered, &got_a), changed(&for_sale, &got_b)));

    // Into the collection (the row is saved again), then every row and every other card.
    to_sticker_book(&mut b, &sa[..3])?;
    to_sticker_book(&mut a, &[y])?;
    let moved: Vec<String> = rows.iter().filter(|(c, was)| stored_stats(pg, *c) != *was || was.is_empty())
        .map(|(c, was)| format!("{c}: {was} -> {}", stored_stats(pg, *c))).collect();
    report.check("HUT: trades keep stats: the four traded cards' rows are the same but for owner, state, pile and number of owners",
        moved.is_empty(), format!("{moved:?}"));
    let diff = |was: &[Struct], now: &[Struct]| -> Vec<String> { was.iter().zip(now).flat_map(|(x, y)| changed(x, y)).collect() };
    let (now_a, now_b) = (view(&mut a, &kept_a)?, view(&mut b, &kept_b)?);
    let (da, db) = (diff(&others_a, &now_a), diff(&others_b, &now_b));
    report.check("HUT: trades keep stats: neither club's other cards change", da.is_empty() && db.is_empty() && others_a.len() + others_b.len() > 40,
        format!("{} cards, A {da:?} B {db:?}", others_a.len() + others_b.len()));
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
    // The starter pack is free and comes again for a club with no players (or a deleted one): its
    // cards quick-sell for 1 coin, so selling it and taking it again makes no coins.
    report.check("HUT: a starter pack card quick-sells for 1 coin (a free pack makes no coins)", price == 1, format!("price {price}"));
    let r = must(&mut c, "createPack", Struct::new().with("PTYP", PEEWEE.0))?;
    let bought = cids(&r.body, "CDAT");
    let prices: Vec<i64> = self::view(&mut c, &bought)?.iter().map(|x| x.int("PRIC").unwrap_or(0) as i64).collect();
    report.check("HUT: a bought pack's cards keep their quick-sell price (15 and up)", !prices.is_empty() && prices.iter().all(|p| *p >= 15),
        format!("prices {prices:?}"));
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

// Equip Best Team (stickerBookSearch type 900) and My Collection's Jerseys and Logos tabs.
fn equip_best(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_eq", 4330))?;
    let id = c.id;
    club(&mut c, "HUT Best")?;
    let search = |c: &mut Client, kind: i32, state: i32| ch(c, "stickerBookSearch", Struct::new().with("CTYP", kind).with("LEAG", -1)
        .with("TEAM", -1).with("NUMR", 0).with("STRT", 0).with("STAT", state));
    let refused = search(&mut c, 900, 0)?;
    report.check("HUT: equip best: a club without a squad is refused", refused.error != 0, err(refused.error));

    // (sub type, how many, first rating): one rating lower for each next card of a kind.
    let add = |kind: i32, db: i64, rating: i32, contracts: i32, injury: i32, state: i32, formation: i32| -> Result<i64, String> {
        pg.sql(&format!("WITH i AS (INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, \
            career_remaining, injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
            list_stats, sub_type, date_issued, team_id, list_training_cards, uses_remaining, deck_type) VALUES ({id}, '{{}}', {state}, {db}, \
            {formation}, 0, 0, {injury}, 0, 0, 1, 0, 0, 0, {rating}, 0, '{{}}', {kind}, 0, 0, '{{}}', {contracts}, 7) RETURNING card_id) \
            SELECT card_id FROM i"))?.trim().parse().map_err(e)
    };
    let mut kinds: Vec<Vec<i64>> = vec![];
    for (k, (kind, count)) in [(0, 6), (1, 6), (2, 6), (3, 4), (4, 4), (5, 3)].into_iter().enumerate() {
        kinds.push((0..count).map(|i| add(kind, 1000 * (k as i64 + 1) + i as i64, 80 - i, 10, 0, 1, 0)).collect::<Result<_, _>>()?);
    }
    // Better on paper, but: the same player again (another design of his card), no contracts, injured, up for trade.
    let twin = add(0, 1000 + (1 << 28), 79, 10, 0, 1, 0)?;
    let out = [add(1, 9001, 99, 0, 0, 1, 0)?, add(2, 9002, 99, 10, 3, 1, 0)?, add(3, 9003, 99, 10, 0, 4, 0)?];
    let weak_coach = add(7, COACH.0, 75, 10, 0, 1, 0)?;
    let coaches: Vec<(i64, i64)> = pg.sql("SELECT carddbid || ' ' || (SELECT COALESCE(sum(((amount >> (3 * i)) & 7) - 2), 0) \
            FROM generate_series(0, 9) i WHERE (attribute >> i) & 1 = 1) FROM fcc_headcoachcards")?
        .lines().filter_map(|l| l.trim().split_once(' ').and_then(|(a, b)| Some((a.parse().ok()?, b.parse().ok()?)))).collect();
    let most = coaches.iter().max_by_key(|x| x.1).ok_or("no coach cards")?;
    let coach = if most.0 == COACH.0 { weak_coach } else { add(7, most.0, 60, 10, 0, 1, 0)? };
    let gear = [add(11, 6300001, 50, 0, 0, 101, 0)?, add(11, 6400001, 50, 0, 0, 102, 1)?, add(11, 6300002, 50, 0, 0, 1, 0)?,
        add(13, 6000001, 50, 0, 0, 100, 0)?, add(13, 6000002, 50, 0, 0, 1, 0)?];
    let states = |pg: &Pg| pg.sql(&format!("SELECT string_agg(state_id::text, ',' ORDER BY card_id) FROM hut_cards WHERE user_id = {id} AND sub_type IN (11, 13)"));
    let before = states(pg)?;

    // Another club's cards, all better than ours: never ours to dress.
    let theirs: Vec<i64> = pg.sql(&format!("WITH i AS (INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, \
        career_remaining, injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
        list_stats, sub_type, date_issued, team_id, list_training_cards, uses_remaining, deck_type) \
        SELECT {id} + 1, '{{}}', 1, CASE WHEN k = 7 THEN {} ELSE 20000 + k END, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 99, 0, '{{}}', k, 0, 0, '{{}}', 99, 7 \
        FROM unnest(ARRAY[0, 1, 2, 3, 4, 5, 7]) k RETURNING card_id) SELECT card_id FROM i", most.0))?
        .split_whitespace().filter_map(|x| x.parse().ok()).collect();

    let worst = [kinds[0][5], kinds[5][2]];
    let sq = squad_save(&mut c, 0, "Best", 1, &[1], &worst)?;
    let r = search(&mut c, 900, 0)?;
    let places: Vec<i64> = pg.sql(&format!("SELECT array_to_string(players, ' ') FROM hut_squad_info WHERE user_id = {id} AND active"))?
        .split_whitespace().filter_map(|x| x.parse().ok()).collect();
    let manager = n(pg, &format!("SELECT manager FROM hut_squad_info WHERE user_id = {id} AND active"));
    let set = |v: &[i64]| v.iter().copied().collect::<std::collections::BTreeSet<_>>();
    let mut skaters: Vec<i64> = kinds[..3].iter().flat_map(|k| k[..4].to_vec()).collect();
    skaters.extend(kinds[3..5].iter().flat_map(|k| k[..3].to_vec()));
    report.check("HUT: equip best: the 12 best forwards and 6 best defensemen dress, the 2 best goalies are places 19-20",
        sq.error == 0 && r.error == 0 && places.len() == 31 && set(&places[..18]) == set(&skaters) && set(&places[18..20]) == set(&kinds[5][..2]),
        format!("{} {} places {places:?} want {skaters:?}", err(sq.error), err(r.error)));
    let full: Vec<i64> = places.iter().copied().filter(|p| *p != 0).collect();
    report.check("HUT: equip best: nobody twice, no second card of a player, nobody up for trade; who cannot play is no better than a reserve",
        set(&full).len() == full.len() && !full.contains(&twin) && !full.contains(&out[2]) && out[..2].iter().all(|o| !places[..20].contains(o)),
        format!("twin {twin} out {out:?} places {places:?}"));
    // The game makes its own lines of them, but not while one has an empty slot (the squad above had one player in the lines).
    let lines: Vec<i64> = pg.sql(&format!("SELECT array_to_string(lines, ' ') FROM hut_squad_info WHERE user_id = {id} AND active"))?
        .split_whitespace().filter_map(|x| x.parse().ok()).collect();
    report.check("HUT: equip best: every slot of the lines has a player of its own",
        lines.len() >= 52 && lines.iter().take(52).all(|l| (0..20).contains(l)) && set(&lines[..18]).len() == 18, format!("lines {lines:?}"));
    report.check("HUT: equip best: only the club's own cards, never another club's better ones",
        theirs.len() == 7 && !full.is_empty() && full.iter().chain([&manager]).all(|p| !theirs.contains(p))
            && n(pg, &format!("SELECT count(*) FROM hut_squad_info s, unnest(s.players || s.manager) p JOIN hut_cards h ON h.card_id = p \
                WHERE s.user_id = {id} AND s.active AND h.user_id <> {id}")) == 0,
        format!("theirs {theirs:?} places {places:?} manager {manager}"));
    report.check("HUT: equip best: the coach with the highest boosts; jerseys and logo keep their state", manager == coach && states(pg)? == before,
        format!("manager {manager} want {coach} (weak {weak_coach}), states {before}"));

    let kits = cids(&must(&mut c, "stickerBookSearch", Struct::new().with("CTYP", 102).with("LEAG", -1).with("TEAM", -1).with("NUMR", 0).with("STRT", 0))?.body, "SRES");
    let logos = cids(&must(&mut c, "stickerBookSearch", Struct::new().with("CTYP", 101).with("LEAG", -1).with("TEAM", -1).with("NUMR", 0).with("STRT", 0))?.body, "SRES");
    report.check("HUT: collection: the Jerseys search (102) has every home and away jersey, the Logos search (101) every logo",
        set(&kits) == set(&gear[..3]) && set(&logos) == set(&gear[3..]), format!("jerseys {kits:?} logos {logos:?} want {gear:?}"));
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

/// A card put straight in a club's collection, bare, as a server stored one that is not a player's.
fn bare_card(pg: &Pg, user: i64, db: i64, sub: i64, attributes: &str, stats: &str) -> Result<i64, String> {
    pg.sql(&format!("WITH i AS (INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, \
        career_remaining, injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
        list_stats, sub_type, date_issued, team_id, list_training_cards, uses_remaining, deck_type) VALUES ({user}, '{attributes}', 1, {db}, \
        0, 0, 0, 0, 0, 0, 1, {sub}, 0, 0, 0, 0, '{stats}', {sub}, 0, 0, '{{}}', 0, 7) RETURNING card_id) SELECT card_id FROM i"))?
        .trim().parse().map_err(e)
}

/// Jersey cards the game has no picture for since the 2026-12-19 roster (team 65's home and away). One in New Items
/// keeps that list, the first screen of Hockey Ultimate Team, blank and without input for good (issue 541).
const UNDRAWABLE: [i64; 2] = [6_300_065, 6_400_065];

// 1b. No pack holds a jersey with no picture, and a club that owns one gets another in its place when a server
// starts: the same card (id, owner, state, listing) as another jersey of its side that the club lacks. Nothing
// else changes, and a second start changes nothing. A club's first getDeckInfo of a server run also puts its free
// jerseys in the collection (keep_kits_and_badges_in_collection), only the first: signing in again on the same
// server leaves a club stuck.
fn undrawable_jerseys(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg, exe: &Path, dir: &Path, fake: &FakeMatch) -> Result<(), String> {
    let bad = UNDRAWABLE.map(|d| d.to_string()).join(",");
    let pool = n(pg, &format!("SELECT count(*) FROM fcc_kitcards WHERE carddbid IN ({bad})"));
    report.check("HUT: jerseys: no pack can hold team 65's home or away jersey (the game has no picture of them)", pool == 0, format!("{pool} in fcc_kitcards"));

    let (mut c, _) = sign(srv.core, ("hut_uj", 4218))?;
    let id = c.id;
    club(&mut c, "HUT No Picture")?;
    starter(&mut c)?;
    // As a pack left them: a card of the set (its team, and formation_id 1 for an away one).
    let give = |db: i64, away: i64, team: i64, deck: i64, state: i64| -> Result<i64, String> {
        let card = bare_card(pg, id, db, 11, "{}", "{}")?;
        pg.sql(&format!("UPDATE hut_cards SET formation_id = {away}, team_id = {team}, deck_type = {deck}, state_id = {state} WHERE card_id = {card}"))?;
        Ok(card)
    };
    let new = [give(UNDRAWABLE[0], 0, 65, 6, 1)?, give(UNDRAWABLE[1], 1, 65, 6, 1)?];
    let active = give(UNDRAWABLE[0], 0, 65, 7, 101)?;
    let listed = give(UNDRAWABLE[1], 1, 65, 5, 1)?;
    let tid = list_card(&mut c, listed, 100, 1000, 3600)?;
    let other_jersey = n(pg, "SELECT min(carddbid) FROM fcc_kitcards WHERE alternative");
    let good = [give(6_300_005, 0, 5, 6, 1)?, give(other_jersey, 0, other_jersey % 1000, 7, 1)?];
    let broken = [new[0], new[1], active, listed];
    let ids = broken.map(|x| x.to_string()).join(",");

    let deck = |c: &mut Client| -> Result<(Vec<Struct>, Vec<i128>), String> {
        let name = c.name.clone();
        let r = must(c, "getDeckInfo", Struct::new().with("PERS", name).with("VER", Struct::new()))?;
        let list = r.body.list("UCDL").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).cloned().collect();
        let v = r.body.strukt("VER").map(|v| ["VESC", "VGEN", "VUNA"].iter().map(|t| v.int(t).unwrap_or(-1)).collect()).unwrap_or_default();
        Ok((list, v))
    };
    let undrawable = |l: &[Struct]| l.iter().filter(|x| x.int("DBID").is_some_and(|d| UNDRAWABLE.contains(&(d as i64)))).count();
    let place = |pg: &Pg| pg.sql(&format!("SELECT string_agg(card_id || '|' || user_id || '|' || CASE WHEN sub_type = 11 AND state_id <> 4 THEN 7 ELSE deck_type END || '|' || state_id || '|' || formation_id || '|' || sub_type, ' ' \
        ORDER BY card_id) FROM hut_cards WHERE user_id = {id}")).unwrap_or_else(|x| x);
    let rest = |pg: &Pg| pg.sql(&format!("SELECT md5(string_agg((to_jsonb(h) - 'deck_type')::text, '|' ORDER BY card_id)) FROM hut_cards h WHERE user_id = {id} AND card_id NOT IN ({ids})"))
        .unwrap_or_else(|x| x);
    let dbs = |pg: &Pg| pg.sql(&format!("SELECT string_agg(db_id || ' team ' || team_id, ', ' ORDER BY card_id) FROM hut_cards WHERE card_id IN ({ids})"))
        .unwrap_or_else(|x| x);
    let versions = |pg: &Pg| pg.sql(&format!("SELECT escrow_version || '|' || general_version || '|' || unassigned_version FROM hut_version_info WHERE user_id = {id}"))
        .unwrap_or_else(|x| x);
    let (first, _) = deck(&mut c)?;
    drop(c);
    let (mut c, _) = sign(srv.core, ("hut_uj", 4218))?;
    let (before, _) = deck(&mut c)?;
    let (place0, rest0, v0) = (place(pg), rest(pg), versions(pg));
    report.check("HUT: jerseys: (set up) New Items holds two jerseys with no picture, as after such a pack, and signing in again leaves them there",
        undrawable(&first) == 2 && undrawable(&before) == 2, format!("{} of {} new items: {}", undrawable(&before), before.len(), dbs(pg)));
    drop(c);

    let owned_before = pg.sql(&format!("SELECT string_agg(DISTINCT db_id::text, ',') FROM hut_cards WHERE user_id = {id} AND sub_type = 11 AND card_id NOT IN ({ids})"))?;
    {
        let other = dbchecks::start(exe, &dir.join("first"), pg, fake, &[])?;
        let (mut c, _) = sign(other.core, ("hut_uj", 4218))?;
        let (after, _) = deck(&mut c)?;
        let shown = view(&mut c, &broken)?;
        report.check("HUT: jerseys: after a server start every one has its picture, wherever it is (New Items, collection, active, listed)",
            undrawable(&after) == 0 && shown.len() == 4 && undrawable(&shown) == 0, format!("{} of {} without one: {}", undrawable(&shown), shown.len(), dbs(pg)));
        report.check("HUT: jerseys: New Items lost its three jerseys to the collection and nothing else", after.len() + 3 == before.len(), format!("{} -> {}", before.len(), after.len()));
        report.check("HUT: jerseys: no card is gone or new; each kept its owner, pile, state (active, listed) and side", place(pg) == place0 && place0.len() > 100, format!("{place0} -> {}", place(pg)));
        let fits = n(pg, &format!("SELECT count(*) FROM hut_cards h JOIN fcc_kitcards k ON k.carddbid = h.db_id WHERE h.card_id IN ({ids}) \
            AND k.isaway = (h.formation_id = 1) AND k.teamid = h.team_id AND h.db_id NOT IN ({owned_before})"));
        report.check("HUT: jerseys: each became a jersey of the card set, of its own side, with that jersey's team, that the club lacked", fits == 4, format!("{fits} of 4: {}", dbs(pg)));
        report.check("HUT: jerseys: the club's other cards, jerseys included, are as they were", rest(pg) == rest0 && !good.is_empty(), String::new());
        report.check("HUT: jerseys: the club's versions rose, so a game that kept its lists reads them again",
            versions(pg).split('|').zip(v0.split('|')).all(|(a, b)| a.parse::<i64>().unwrap_or(0) > b.parse::<i64>().unwrap_or(0)), format!("{v0} -> {}", versions(pg)));
        let shown = search(&mut c, true)?;
        let on_sale = trade(&shown, tid).and_then(|t| t.strukt("CDAT")).and_then(|x| x.int("DBID"));
        report.check("HUT: jerseys: the listed one is still for sale, with a picture", on_sale.is_some_and(|d| !UNDRAWABLE.contains(&(d as i64))), format!("{on_sale:?}"));
    }
    let settled = (dbs(pg), versions(pg));
    let again = dbchecks::start(exe, &dir.join("second"), pg, fake, &[])?;
    report.check("HUT: jerseys: another start changes nothing", (dbs(pg), versions(pg)) == settled, format!("{} -> {}", settled.0, dbs(pg)));
    drop(again);
    Ok(())
}

/// A coach's first and last name (his card is sent with two empty strings after them, `whole`).
fn names_of(s: &Struct) -> Vec<String> {
    strings_of(s, "STRD").into_iter().take(2).collect()
}

fn strings_of(s: &Struct, tag: &str) -> Vec<String> {
    s.list(tag).unwrap_or(&[]).iter().filter_map(Value::as_str).map(String::from).collect()
}

/// The auction search as the game's Search screen sends it (searchcard.big, then sub_82F912B0 for players and
/// sub_82F91420..sub_82F91820 for the other kinds): -1 is Any, a quality 1 bronze, 2 silver, 3 gold. Team
/// information (3), training (4), contracts (5) and healing (8) send the quality in CAT and the type in LEV.
struct Wanted {
    kind: i32,
    quality: i32,
    category: i32,
    position: i32,
    nation: i32,
    league: i32,
    team: i32,
    min: i32,
    max: i32,
    min_buy: i32,
    max_buy: i32,
}

const ANY: Wanted = Wanted { kind: 1, quality: -1, category: -1, position: -1, nation: -1, league: -1, team: -1, min: 0, max: 0,
    min_buy: 0, max_buy: 0 };

fn game_search(c: &mut Client, w: &Wanted, start: i32, page: i32) -> Result<Reply, String> {
    let (cat, lev) = if matches!(w.kind, 3 | 4 | 5 | 8) { (w.quality, w.category) } else { (w.category, w.quality) };
    ch(c, "ISSearch", Struct::new().with("CTYP", w.kind).with("CAT", cat).with("LEV", lev).with("LEAG", w.league).with("POS", w.position)
        .with("TEAM", w.team).with("NAT", w.nation).with("FORM", -1).with("ZONE", -1).with("RTNG", 0u8).with("STYL", -1i8)
        .with("PLRT", if w.kind == 1 { 0 } else { -1 }).with("IRET", 1u8).with("MICR", w.min).with("MACR", w.max)
        .with("MINB", w.min_buy).with("MAXB", w.max_buy).with("NUMR", page).with("NOAC", 0).with("MYTR", 0).with("STRT", start))
}

// 6b. The Search screen's filters: every listing found has what was asked for, and every listing that has it is found.
// Ways this fails, written before the fix:
// - the quality (Item Level) is ignored, or cut at another rating than the one the card is drawn with (69/70, 79/80);
// - a Legacy card or a legend passes whatever its quality, or a gold one is left out;
// - the total (TOTC) or a later page counts listings the filter leaves out, or two pages overlap;
// - quality and type read from the wrong field for the kinds that send them swapped: gold refused, the type ignored;
// - the nationality is ignored, Any (-1) or Canada (0) taken for one another, or Rest of the World wrong;
// - a healing type finds another's cards; Golden Tickets (there are none) are an error, not an empty list;
// - two filters at once, or a filter and the player's own listings (which send quality 0), hide too much.
fn search_filters(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (seller, _) = sign(srv.core, ("hut_fs", 4390))?;
    let (mut c, _) = sign(srv.core, ("hut_fb", 4391))?;
    let u = seller.id;
    // Players of the real card set: each design, nationality and side of a quality's edge that it has.
    pg.sql(&format!("INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, \
        injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, date_issued, \
        team_id, list_training_cards, uses_remaining, deck_type) \
        SELECT {u}, '{{80,80,80,80,80}}', 4, carddbid, 1, 0, 90, 0, 0, 0, 1, preferredposition, 0, rare, rating, 0, '{{0,0,0,0,0,0}}', \
            fieldpos, 0, teamid, '{{}}', 99, 5 FROM ( \
            SELECT f.*, row_number() OVER (PARTITION BY (carddbid >> 28) & 7, CASE WHEN nation IN (0, 14, 69, 74, 82) THEN nation ELSE -1 END, \
                CASE WHEN rating IN (69, 70, 79, 80) THEN rating WHEN rating < 69 THEN 1 WHEN rating < 80 THEN 2 ELSE 3 END ORDER BY carddbid) AS n \
            FROM fcc_playercards f) x WHERE n = 1 ORDER BY carddbid LIMIT 80"))?;
    // Items: (sub type, rare).
    for (sub, rare) in [(57, 0), (51, 0), (71, 0), (81, 1), (211, 0), (212, 0), (213, 0), (214, 0), (11, 0), (13, 0), (7, 0)] {
        let id = bare_card(pg, u, 0, sub, "{1}", "{0,0,0,1,0,0}")?;
        pg.sql(&format!("UPDATE hut_cards SET rare_flag = {rare}, state_id = 4, deck_type = 5 WHERE card_id = {id}"))?;
    }
    pg.sql(&format!("INSERT INTO hut_trade_info (user_id, card_id, starting_price, buy_out_price, seller_name, trade_state, duration_seconds, \
        created_at_seconds) SELECT user_id, card_id, 100 + 50 * (card_id % 5), 1000 * (card_id % 4), 'hut_fs', 1, 86400, EXTRACT(EPOCH FROM NOW())::bigint \
        FROM hut_cards WHERE user_id = {u} AND state_id = 4"))?;

    // What is for sale: (trade, sub type, quality drawn, nationality, price, design).
    type Row = (i64, i32, i32, i32, i32, i32);
    let all: Vec<Row> = pg.sql(&format!("SELECT t.trade_id, c.sub_type, CASE WHEN c.rating >= 80 OR (c.rating = 0 AND c.rare_flag <> 0) THEN 3 \
            WHEN c.rating >= 70 THEN 2 ELSE 1 END, COALESCE(f.nation, -1), t.starting_price, (c.db_id >> 28) & 7 \
        FROM hut_trade_info t JOIN hut_cards c ON c.card_id = t.card_id LEFT JOIN fcc_playercards f ON f.carddbid = c.db_id AND c.sub_type <= 5 \
        WHERE t.user_id = {u}"))?.lines().filter_map(|l| {
            let v: Vec<i64> = l.split('|').filter_map(|x| x.trim().parse().ok()).collect();
            (v.len() == 6).then(|| (v[0], v[1] as i32, v[2] as i32, v[3] as i32, v[4] as i32, v[5] as i32))
        }).collect();
    let players = |f: &dyn Fn(&Row) -> bool| -> Vec<i64> { all.iter().filter(|r| r.1 <= 5 && f(r)).map(|r| r.0).collect() };
    let items = |subs: &[i32], quality: i32| -> Vec<i64> {
        all.iter().filter(|r| subs.contains(&r.1) && (quality < 0 || r.2 == quality)).map(|r| r.0).collect()
    };
    const NAMED: [i32; 11] = [0, 14, 67, 68, 69, 76, 78, 82, 85, 95, 97];
    report.check("HUT: search filters: the listings cover three qualities of players, Legacy cards, legends and five nationalities",
        (1..=3).all(|q| !players(&|r| r.2 == q).is_empty()) && (0..=2).all(|d| !players(&|r| r.5 == d).is_empty())
            && [0, 14, 69, 74, 82].iter().all(|n| !players(&|r| r.3 == *n).is_empty()), format!("{} listings", all.len()));

    let one = |c: &mut Client, name: &str, w: Wanted, mut want: Vec<i64>| -> Result<(), String> {
        let r = game_search(c, &w, 0, 100)?;
        let list = r.body.list("SRES").unwrap_or(&[]).to_vec();
        let mine: Vec<&Struct> = list.iter().filter_map(|t| t.as_struct()).filter(|t| t.str("SELN") == Some("hut_fs")).collect();
        let mut got: Vec<i64> = mine.iter().filter_map(|t| t.int("TID")).map(|t| t as i64).collect();
        let mut drawn = [0; 4];
        for t in &mine {
            drawn[t.strukt("CDAT").and_then(|x| x.int("GRAD")).unwrap_or(0).clamp(0, 3) as usize] += 1;
        }
        got.sort_unstable();
        want.sort_unstable();
        let wrong = got.iter().filter(|t| !want.contains(t)).count();
        report.check(&format!("HUT: search filters: {name}"), r.error == 0 && got == want, format!(
            "{}: {} found (bronze {}, silver {}, gold {}), {} wanted, {wrong} of the found not asked for", err(r.error), got.len(), drawn[1], drawn[2], drawn[3], want.len()));
        Ok(())
    };
    one(&mut c, "players, any quality", ANY, players(&|_| true))?;
    for (q, name) in [(3, "gold"), (2, "silver"), (1, "bronze")] {
        one(&mut c, &format!("players, {name}"), Wanted { quality: q, ..ANY }, players(&|r| r.2 == q))?;
    }
    for (n, name) in [(0, "Canada"), (14, "USA"), (69, "Sweden"), (82, "Czech Republic")] {
        one(&mut c, &format!("players from {name}"), Wanted { nation: n, ..ANY }, players(&|r| r.3 == n))?;
    }
    one(&mut c, "players from the rest of the world", Wanted { nation: 999, ..ANY }, players(&|r| !NAMED.contains(&r.3)))?;
    for p in 0..=5 {
        one(&mut c, &format!("players at position {p}"), Wanted { position: p, ..ANY }, players(&|r| r.1 == p))?;
    }
    one(&mut c, "players up to 200 coins", Wanted { max: 200, ..ANY }, players(&|r| r.4 <= 200))?;
    one(&mut c, "gold Canadian players up to 200 coins", Wanted { quality: 3, nation: 0, max: 200, ..ANY }, players(&|r| r.2 == 3 && r.3 == 0 && r.4 <= 200))?;

    // The rest as they are in the database: league, team, starting price and Buy Now (0: the listing has none).
    let of = |cond: &str| -> Result<Vec<i64>, String> {
        Ok(pg.sql(&format!("SELECT t.trade_id FROM hut_trade_info t JOIN hut_cards c ON c.card_id = t.card_id LEFT JOIN fcc_leagues l ON l.teamid = c.team_id \
            WHERE t.user_id = {u} AND c.sub_type <= 5 AND {cond}"))?.lines().filter_map(|l| l.trim().parse().ok()).collect())
    };
    one(&mut c, "players of the NHL (league 0)", Wanted { league: 0, ..ANY }, of("l.leagueid = 0")?)?;
    one(&mut c, "players of league 1", Wanted { league: 1, ..ANY }, of("l.leagueid = 1")?)?;
    let team: i32 = pg.sql(&format!("SELECT team_id FROM hut_cards WHERE user_id = {u} AND state_id = 4 AND sub_type <= 5 GROUP BY 1 ORDER BY count(*) DESC, 1 LIMIT 1"))?
        .trim().parse().map_err(e)?;
    one(&mut c, &format!("players of team {team}"), Wanted { team, ..ANY }, of(&format!("c.team_id = {team}"))?)?;
    one(&mut c, "players from 200 coins", Wanted { min: 200, ..ANY }, of("t.starting_price >= 200")?)?;
    one(&mut c, "players with a Buy Now from 2000", Wanted { min_buy: 2000, ..ANY }, of("t.buy_out_price >= 2000")?)?;
    one(&mut c, "players with a Buy Now up to 2000", Wanted { max_buy: 2000, ..ANY }, of("t.buy_out_price BETWEEN 1 AND 2000")?)?;

    // Training 4: player 15, goalie 16, position 17, Change Team 19. Healing 8: torso 26, arms 27, legs 28, any injury 29.
    let training = [57, 51, 71, 81];
    let healing = [211, 212, 213, 214];
    for q in [-1, 3, 2, 1] {
        one(&mut c, &format!("training, quality {q}"), Wanted { kind: 4, quality: q, ..ANY }, items(&training, q))?;
        one(&mut c, &format!("healing, quality {q}"), Wanted { kind: 8, quality: q, ..ANY }, items(&healing, q))?;
    }
    for (cat, sub) in [(15, 57), (16, 51), (17, 71), (19, 81)] {
        one(&mut c, &format!("training of type {cat}"), Wanted { kind: 4, category: cat, ..ANY }, items(&[sub], -1))?;
    }
    one(&mut c, "gold Change Team cards", Wanted { kind: 4, quality: 3, category: 19, ..ANY }, items(&[81], 3))?;
    one(&mut c, "gold player training", Wanted { kind: 4, quality: 3, category: 15, ..ANY }, items(&[57], 3))?;
    for (cat, sub) in [(26, 211), (27, 212), (28, 213), (29, 214)] {
        one(&mut c, &format!("healing of type {cat}"), Wanted { kind: 8, category: cat, ..ANY }, items(&[sub], -1))?;
    }
    for (cat, sub) in [(12, 13), (13, 11)] {
        one(&mut c, &format!("team information of type {cat}"), Wanted { kind: 3, category: cat, ..ANY }, items(&[sub], -1))?;
    }
    one(&mut c, "team information", Wanted { kind: 3, ..ANY }, items(&[11, 13], -1))?;
    one(&mut c, "head coaches", Wanted { kind: 2, category: 8, ..ANY }, items(&[7], -1))?;
    one(&mut c, "gold contracts (there are none)", Wanted { kind: 5, quality: 3, ..ANY }, vec![])?;
    one(&mut c, "Golden Tickets (there are none)", Wanted { kind: 7, ..ANY }, vec![])?;

    // Pages of 10, as the results screen asks: each gold listing once, and the same total on every page.
    let (mut seen, mut totals, mut start) = (vec![], vec![], 0);
    loop {
        let r = game_search(&mut c, &Wanted { quality: 3, ..ANY }, start, 10)?;
        let page: Vec<(i64, i128)> = r.body.list("SRES").unwrap_or(&[]).iter().filter_map(|t| t.as_struct())
            .map(|t| (t.int("TID").unwrap_or(0) as i64, t.strukt("CDAT").and_then(|x| x.int("GRAD")).unwrap_or(0))).collect();
        if page.is_empty() || start > 200 {
            break;
        }
        totals.push(r.body.int("TOTC").unwrap_or(-1));
        seen.extend(page);
        start += 10;
    }
    let mut ids: Vec<i64> = seen.iter().map(|s| s.0).collect();
    ids.sort_unstable();
    ids.dedup();
    report.check("HUT: search filters: gold players page by page: all gold, each once, the total the same",
        seen.iter().all(|s| s.1 == 3) && ids.len() == seen.len() && totals.iter().all(|t| *t == seen.len() as i128)
            && players(&|r| r.2 == 3).iter().all(|t| ids.contains(t)),
        format!("{} found, {} not gold, totals {totals:?}", seen.len(), seen.iter().filter(|s| s.1 != 3).count()));

    // My Collection's Golden Tickets (15): an empty list. The trade pile's own listings are searched with quality 0.
    let r = ch(&mut c, "stickerBookSearch", Struct::new().with("CTYP", 15).with("LEV", 10).with("LEAG", -1).with("TEAM", -1).with("NUMR", 0).with("STRT", 0))?;
    report.check("HUT: search filters: My Collection's Golden Tickets are an empty list", r.error == 0 && cids(&r.body, "SRES").is_empty(), err(r.error));
    let mut seller = seller;
    let own = search(&mut seller, true)?.len();
    report.check("HUT: search filters: the trade pile still lists all of the club's own", own == all.len().min(100), format!("{own} of {}", all.len()));
    Ok(())
}

/// An auction search by category, as the game's search screens send it.
fn search_by(c: &mut Client, kind: i32, category: i32, team: i32) -> Result<Reply, String> {
    ch(c, "ISSearch", Struct::new().with("CTYP", kind).with("CAT", category).with("LEAG", -1).with("POS", -1).with("TEAM", team)
        .with("NAT", -1).with("PLRT", -1).with("IRET", 1u8).with("NUMR", 100).with("NOAC", 0).with("MYTR", 0).with("STRT", 0))
}

fn found(r: &Reply, tid: i64) -> Option<Struct> {
    r.body.list("SRES").unwrap_or(&[]).iter().filter_map(|t| t.as_struct()).find(|t| t.int("TID") == Some(tid as i128))
        .and_then(|t| t.strukt("CDAT").cloned())
}

/// What a card must bring for the game to draw it by itself: 6 stats and 4 strings, whatever its kind.
fn whole(x: &Struct) -> bool {
    ints_of(x, "STAT").len() == 6 && strings_of(x, "STRD").len() == 4
}

// 14c. The game reads the cards of New Items one after another into one record and only writes the stats and strings
// it is sent (guest sub_82FB01B0, sub_82FAAC00), so a card sent without its own has those of the card before it: a
// jersey after a coach asked for a jersey his team has not, and New Items hung for good (issues 541, 549). Every card is
// sent with all of them, from a pack and read again, and cards made before too.
fn whole_cards(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_wc", 4323))?;
    let id = c.id;
    club(&mut c, "HUT Whole Cards")?;
    // A coach, then gear as it is stored with no stats (issue 541's pack held these jerseys).
    let old = [(2_000_005, 7), (6_551_013, 11), (6_513_004, 11), (6_000_015, 13), (6_200_001, 12), (5_003_060, 74)];
    for (db, sub) in old {
        let card = bare_card(pg, id, db, sub, "{}", "{}")?;
        pg.sql(&format!("UPDATE hut_cards SET deck_type = 6 WHERE card_id = {card}"))?;
    }
    let name = c.name.clone();
    let r = must(&mut c, "getDeckInfo", Struct::new().with("PERS", name).with("VER", Struct::new()))?;
    let new: Vec<Struct> = r.body.list("UCDL").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).cloned().collect();
    let stats = |db: i128| new.iter().find(|x| x.int("DBID") == Some(db)).map(|x| ints_of(x, "STAT"));
    let bad: Vec<_> = new.iter().filter(|x| !whole(x)).map(|x| (x.int("DBID"), ints_of(x, "STAT"))).collect();
    report.check("HUT: whole cards: every card of New Items is sent with its own 6 stats and 4 strings", new.len() == old.len() && bad.is_empty(),
        format!("{} cards, {} not whole: {bad:?}", new.len(), bad.len()));
    report.check("HUT: whole cards: a jersey, logo or arena has only zeros there (the game takes them as its asset and kind)",
        [6_551_013, 6_513_004, 6_000_015, 6_200_001].iter().all(|d| stats(*d) == Some(vec![0; 6])), format!("{:?}", stats(6_551_013)));
    // Packs of every kind that holds gear: Peewee to Jumbo and Team Items.
    let (mut seen, mut bad, mut number) = (0, Vec::new(), Vec::new());
    for pack in [60u32, 61, 62, 63, 65, 65, 65] {
        pg.sql(&format!("UPDATE hut_general_info SET pucks = 100000 WHERE user_id = {id}"))?;
        let r = must(&mut c, "createPack", Struct::new().with("PTYP", pack))?;
        let cards: Vec<Struct> = r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).cloned().collect();
        let again = view(&mut c, &cards.iter().map(cid).collect::<Vec<_>>())?;
        seen += cards.len();
        bad.extend(cards.iter().chain(&again).filter(|x| !whole(x)).map(|x| (pack, x.int("DBID"))));
        number.extend(cards.iter().zip(&again).filter(|(a, b)| a.int("JERS") != b.int("JERS")).map(|(a, b)| (a.int("DBID"), a.int("JERS"), b.int("JERS"))));
    }
    report.check("HUT: whole cards: and every card of a pack, in the pack's reply and read again", seen > 40 && bad.is_empty(),
        format!("{seen} cards, {} not whole, the first {:?}", bad.len(), bad.first()));
    report.check("HUT: whole cards: a card in the pack's reply has the jersey number it has afterwards", number.is_empty(),
        format!("{} differ, the first {:?}", number.len(), number.first()));
    Ok(())
}

// 14b. A head coach's card, as the game draws one (guest sub_82F991C8): picture heads_staff_<TMID>, first and
// last name STRD, boosts from STAT 0 (the categories, a bit each) and STAT 1 (3 bits a category, less 2),
// RARE. Those of the card set, on every coach a club owns, however old.
fn coach_cards(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg, exe: &Path, dir: &Path, fake: &FakeMatch) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_cc", 4322))?;
    let id = c.id;
    club(&mut c, "HUT Coach Cards")?;
    let rows = pg.sql("SELECT carddbid || '|' || attribute || '|' || assetid || '|' || firstname || '|' || lastname || '|' || amount || '|' || rare \
        FROM fcc_headcoachcards ORDER BY carddbid")?;
    let set: Vec<Vec<String>> = rows.lines().map(|l| l.trim().split('|').map(String::from).collect()).collect();
    let int = |s: &str| s.parse::<i128>().unwrap_or(-1);
    // A new pack's cards carry no price yet (0): the game asks again before it sells one.
    let wrong_but_price = |row: &[String], x: &Struct| -> bool {
        let rare = int(&row[6]);
        !(x.int("SUB") == Some(7) && x.int("TMID") == Some(int(&row[2])) && names_of(x) == row[3..5]
            && ints_of(x, "STAT").get(..2) == Some(&[int(&row[1]), int(&row[5])][..]) && x.int("RARE") == Some(rare)
            && x.int("GRAD") == Some(if rare == 1 { 3 } else { 1 }))
    };
    let wrong = |row: &[String], x: &Struct| wrong_but_price(row, x) || x.int("PRIC") != Some(15 * (int(&row[6]) + 1));
    let seen = |x: &Struct| format!("TMID {:?} STRD {:?} STAT {:?} RARE {:?} GRAD {:?} PRIC {:?}", x.int("TMID"), strings_of(x, "STRD"),
        ints_of(x, "STAT"), x.int("RARE"), x.int("GRAD"), x.int("PRIC"));
    let mut owned = Vec::new();
    for row in &set {
        owned.push(bare_card(pg, id, int(&row[0]) as i64, 7, "{}", "{}")?);
    }
    let shown = view(&mut c, &owned)?;
    let bad: Vec<String> = set.iter().zip(&shown).filter(|(r, x)| wrong(r, x)).map(|(r, x)| format!("{}: {}", r[0], seen(x))).collect();
    report.check("HUT: coach cards: each of the 26 coaches a club already owned shows his picture, name, boosts and rarity",
        set.len() == 26 && shown.len() == 26 && bad.is_empty(), format!("{} wrong, the first {:?}", bad.len(), bad.first()));
    // One from a pack: a Team Items pack in three holds a coach.
    let mut from_pack = None;
    for _ in 0..80 {
        pg.sql(&format!("UPDATE hut_general_info SET pucks = 1000 WHERE user_id = {id}"))?;
        let r = must(&mut c, "createPack", Struct::new().with("PTYP", 65u32))?;
        from_pack = r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).find(|x| sub(x) == 7).cloned();
        if from_pack.is_some() {
            break;
        }
    }
    let x = from_pack.ok_or("no coach in 80 Team Items packs")?;
    let row = set.iter().find(|r| Some(int(&r[0])) == x.int("DBID")).ok_or("a coach the card set lacks")?;
    let again = view_one(&mut c, cid(&x))?;
    report.check("HUT: coach cards: a coach from a pack shows the same in the pack and afterwards", !wrong_but_price(row, &x) && !wrong(row, &again), seen(&x));

    // Boosts below 0, and a goalie coach's.
    let ids = starter(&mut c)?;
    let cards = view(&mut c, &ids)?;
    let skater = cards.iter().find(|x| (0..=4).contains(&sub(x))).map(cid).ok_or("no skater")?;
    let goalie = cards.iter().find(|x| sub(x) == 5).map(cid).ok_or("no goalie")?;
    to_sticker_book(&mut c, &[skater, goalie])?;
    let save = |c: &mut Client, name: &str, manager: i64| -> Result<i64, String> {
        let r = must(c, "squadSave", Struct::new().with("SQID", 0).with("NAME", name).with("FORM", 1u32).with("CHEM", 5u32)
            .with("LINE", ids_value(&[1])).with("MNGR", manager).with("PLRS", ids_value(&[skater, goalie])).with("RTNG", 3u32)
            .with("RDEF", 50u8).with("RGK", 60u8).with("ROFF", 70u8).with("COPY", 0u8))?;
        Ok(r.body.int("SQID").unwrap_or(0) as i64)
    };
    let boosts = |c: &mut Client| -> Result<(Vec<i128>, Vec<i128>), String> {
        let v = view(c, &[skater, goalie])?;
        Ok((ints_of(&v[0], "TRNG"), ints_of(&v[1], "TRNG")))
    };
    // 2000021: skating +2, shooting +3, checking +3, defence -2; 2000019: a goalie coach, +2 low, -2 positioning, +2 rebounds.
    let (skuin, norris) = (([2, 3, 0, 3, -2], [0; 5]), ([0; 5], [2, 0, -2, 2, 0]));
    let one = save(&mut c, "Skaters", owned[21])?;
    let got = boosts(&mut c)?;
    report.check("HUT: coach cards: a skaters' coach with a weakness: the boosts his card shows, the minus too, and nothing on the goalie",
        got.0 == skuin.0 && [vec![], vec![0; 5]].contains(&got.1), format!("skater {:?} want {:?}, goalie {:?}", got.0, skuin.0, got.1));
    let two = save(&mut c, "Goalies", owned[19])?;
    must(&mut c, "squadLoad", Struct::new().with("SQID", two).with("UID", 0))?;
    let got = boosts(&mut c)?;
    // The goalie's own category order is the card set's: decoded here from the row itself.
    let (mask, amount) = (int(&set[19][1]), int(&set[19][5]));
    let want: Vec<i128> = (5..10).map(|i| if mask >> i & 1 == 1 { (amount >> (3 * i) & 7) - 2 } else { 0 }).collect();
    report.check("HUT: coach cards: loading a squad with another coach, a goalies' one: his boosts at once, the skaters' ones gone",
        got.1 == want && want.iter().any(|v| *v < 0) && want.iter().any(|v| *v > 0) && [vec![], vec![0; 5]].contains(&got.0),
        format!("goalie {:?} want {want:?} (squads {one}, {two}; {:?}), skater {:?}", got.1, norris.1, got.0));

    // Another club plays this one on a server that never saw it sign in (after a restart).
    {
        let other = dbchecks::start(exe, dir, pg, fake, &[])?;
        let (mut o, _) = sign(other.core, ("hut_cd", 4323))?;
        club(&mut o, "HUT Coach Rival")?;
        let r = must(&mut o, "squadLoad", Struct::new().with("SQID", two).with("UID", id))?;
        let line: Vec<Struct> = r.body.list("PLRS").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).cloned().collect();
        let g = line.iter().find(|x| cid(x) == goalie).map(|x| ints_of(x, "TRNG")).unwrap_or_default();
        let m = r.body.strukt("MNGR").map(|m| names_of(m)).unwrap_or_default();
        report.check("HUT: coach cards: an opponent's squad has its coach's boosts though its club has not signed in since the server started",
            g == want && m == set[19][3..5], format!("goalie {g:?} want {want:?}, coach {m:?}"));
    }

    // The auction's coach search (searchcard: role FUT_NEWCARDS_MANAGERS is category 8), and the sale.
    let tid = list_card(&mut c, owned[25], 100, 1000, 3600)?;
    let (mut b, _) = sign(srv.core, ("hut_cb", 4324))?;
    club(&mut b, "HUT Coach Buyer")?;
    let r = search_by(&mut b, 2, 8, -1)?;
    let listed = found(&r, tid);
    report.check("HUT: coach cards: the auction's coach search finds one, with his picture and name",
        r.error == 0 && listed.as_ref().is_some_and(|x| !wrong(&set[25], x)), format!("{} {:?}", err(r.error), listed.as_ref().map(&seen)));
    must(&mut b, "ISOfferTrade", Struct::new().with("TID", tid).with("CRED", 1000))?;
    let sold = view_one(&mut b, owned[25])?;
    let before = pucks(pg, b.id);
    let r = ch(&mut b, "discardCard", Struct::new().with("CID", owned[25]).with("CRED", 0))?;
    report.check("HUT: coach cards: his buyer sees the same coach and quick-sells a rare one for 30",
        !wrong(&set[25], &sold) && r.error == 0 && pucks(pg, b.id) == before + 30, format!("{}, {} coins {before} -> {}", seen(&sold), err(r.error), pucks(pg, b.id)));
    Ok(())
}

// 14c. Change Team training cards (sub type 81, the game's own), one for each NHL team: which shows by STAT[3],
// as the game reads it (guest sub_82F98F10, sub_82FE5670); on a player card, his team from then on.
fn change_team(report: &Report, srv: &crate::blaze::Blaze, pg: &Pg, exe: &Path, dir: &Path, fake: &FakeMatch) -> Result<(), String> {
    let (mut c, _) = sign(srv.core, ("hut_ct", 4326))?;
    let id = c.id;
    club(&mut c, "HUT Change Team")?;
    let teams = pg.sql("SELECT string_agg(amount::text, ',' ORDER BY amount) FROM fcc_trainingcards WHERE cardsubtype = 81")?;
    let nhl: Vec<String> = (0..32).map(|t| t.to_string()).collect();
    report.check("HUT: Change Team: the card set has one for each of the 32 NHL teams", teams == nhl.join(","), teams);

    // Jumbo packs hold one in ten: open them until one does.
    let (mut from_pack, mut opened) = (None, 0);
    while from_pack.is_none() && opened < 150 {
        pg.sql(&format!("UPDATE hut_general_info SET pucks = 10000 WHERE user_id = {id}"))?;
        let r = must(&mut c, "createPack", Struct::new().with("PTYP", 63u32))?;
        from_pack = r.body.list("CDAT").unwrap_or(&[]).iter().filter_map(|x| x.as_struct()).find(|x| sub(x) == 81).cloned();
        opened += 1;
    }
    let card = from_pack.ok_or(format!("no Change Team card in {opened} Jumbo packs"))?;
    let team = n(pg, &format!("SELECT amount FROM fcc_trainingcards WHERE carddbid = {}", card.int("DBID").unwrap_or(0))) as i128;
    let again = view_one(&mut c, cid(&card))?;
    report.check("HUT: Change Team: one from a Jumbo pack shows its team (STAT[3]) and is rare, in the pack and afterwards",
        [&card, &again].iter().all(|x| ints_of(x, "STAT") == [0, 0, 0, team, 0, 0] && x.int("RARE") == Some(1) && x.int("GRAD") == Some(3))
            && again.int("PRIC") == Some(30),
        format!("after {opened} packs: team {team}, STAT {:?} RARE {:?} GRAD {:?} PRIC {:?}", ints_of(&card, "STAT"), card.int("RARE"), card.int("GRAD"), again.int("PRIC")));

    let give = |t: i64| bare_card(pg, id, 5_003_065 + t, 81, &format!("{{{0},{0},{0},{0},{0},{0},{0},{0}}}", t), &format!("{{0,0,0,{t},0,0}}"));
    let apply = |c: &mut Client, card: i64, to: i64| ch(c, "applyCard", Struct::new().with("CID", card).with("CIDT", ids_value(&[to])));
    let team_of = |c: &mut Client, card: i64| -> Result<i128, String> { Ok(view_one(c, card)?.int("TMID").unwrap_or(-1)) };
    pg.sql(&format!("UPDATE hut_general_info SET pucks = 100000 WHERE user_id = {id}"))?;
    let legacy = cids(&must(&mut c, "createPack", Struct::new().with("PTYP", 66u32))?.body, "CDAT");
    let men: Vec<i64> = pg.sql(&format!("SELECT card_id FROM hut_cards WHERE user_id = {id} AND sub_type <= 5 AND db_id < 268435456 \
        ORDER BY card_id LIMIT 2"))?.lines().filter_map(|l| l.trim().parse().ok()).collect();
    let (p, q, l) = (men[0], men[1], legacy[0]);
    to_sticker_book(&mut c, &[p, q, l])?;
    let own = team_of(&mut c, p)? as i64;
    // Utah's number is 22, Seattle's 30, Vegas's 31.
    let to = if own == 22 { 30 } else { 22 };
    let first = give(to)?;
    let whole = |x: &Struct| -> String { ["SUB", "POSI", "RTNG", "RARE", "SCAP", "DBID", "JERS", "PRIC", "USRE"].iter().map(|t| format!("{:?}", x.int(t))).collect() };
    let before = view_one(&mut c, p)?;
    let r = apply(&mut c, first, p)?;
    let answered = r.body.list("CDAT").and_then(|l| l.first()).and_then(|x| x.as_struct()).and_then(|x| x.int("TMID"));
    let after = view_one(&mut c, p)?;
    report.check("HUT: Change Team: used on a player: he is on its team (TMID) in the answer and afterwards, nothing else changes, the card is gone",
        r.error == 0 && answered == Some(to as i128) && after.int("TMID") == Some(to as i128) && whole(&before) == whole(&after) && card_row(pg, first).is_empty(),
        format!("{} team {own} -> {answered:?}, {:?}; card row {:?}", err(r.error), after.int("TMID"), card_row(pg, first)));
    let r = apply(&mut c, first, q)?;
    report.check("HUT: Change Team: the used-up card a second time is refused", r.error != 0, err(r.error));
    // Every team, on a Legacy card.
    let mut missed = Vec::new();
    for t in 0..32 {
        if team_of(&mut c, l)? == t as i128 {
            let away = give((t + 1) % 32)?;
            apply(&mut c, away, l)?;
        }
        let card = give(t)?;
        if apply(&mut c, card, l)?.error != 0 || team_of(&mut c, l)? != t as i128 {
            missed.push(t);
        }
    }
    report.check("HUT: Change Team: a Legacy card goes to each of the 32 teams in turn", missed.is_empty(), format!("not to {missed:?}"));
    // Refused, and the card kept: his own team already, a card that is no player, one up for trade, another club's.
    let same = give(to)?;
    let training = bare_card(pg, id, 5_000_000, 57, "{}", "{}")?;
    let (r1, r2) = (apply(&mut c, same, p)?, apply(&mut c, same, training)?);
    let tid = list_card(&mut c, q, 100, 1000, 3600)?;
    let r3 = apply(&mut c, same, q)?;
    let (mut b, _) = sign(srv.core, ("hut_cu", 4327))?;
    club(&mut b, "HUT Change Buyer")?;
    let his = starter(&mut b)?;
    let his = players(&mut b, &his)?[0];
    let r4 = apply(&mut c, same, his)?;
    report.check("HUT: Change Team: refused with the card kept on a player already on the team, a training card, a listed card and another club's",
        [&r1, &r2, &r3, &r4].iter().all(|r| r.error != 0) && !card_row(pg, same).is_empty() && team_of(&mut c, training)? == 0,
        format!("{} {} {} {}, card row {:?}", err(r1.error), err(r2.error), err(r3.error), err(r4.error), card_row(pg, same)));
    let _ = tid;

    // My Collection: the game's help says he stays in his original team's folder.
    let folder = |c: &mut Client, t: i64| -> Result<bool, String> {
        let r = must(c, "stickerBookSearch", Struct::new().with("CTYP", 1).with("LEAG", -1).with("TEAM", t as i32).with("NUMR", 0).with("STRT", 0))?;
        Ok(cids(&r.body, "SRES").contains(&p))
    };
    let (mine, new) = (folder(&mut c, own)?, folder(&mut c, to)?);
    report.check("HUT: Change Team: My Collection keeps him in his own team's folder", mine && !new, format!("team {own}: {mine}, team {to}: {new}"));

    // Signed in again, on another server, which also loads the player cards again (a new card set).
    drop(c);
    pg.sql("UPDATE hut_static_files SET sha = 'an older card set' WHERE file = 'fcc12_playercards.sql'")?;
    pg.sql(&format!("UPDATE hut_cards SET team_id = 9 WHERE card_id = {q} AND user_id = {id}"))?;
    {
        let other = dbchecks::start(exe, dir, pg, fake, &[])?;
        let (mut c, _) = sign(other.core, ("hut_ct", 4326))?;
        let (now, untouched) = (team_of(&mut c, p)?, team_of(&mut c, q)?);
        let real = n(pg, &format!("SELECT f.teamid FROM fcc_playercards f JOIN hut_cards h ON h.db_id = f.carddbid WHERE h.card_id = {q}")) as i128;
        report.check("HUT: Change Team: after signing in again and a new card set he is still on it; a card never changed takes the set's team",
            now == to as i128 && untouched == real, format!("team {now} want {to}; the other {untouched} want {real}"));
    }

    // Sold: the auction finds him by his new team, and the buyer's card is on it.
    let (mut c, _) = sign(srv.core, ("hut_ct", 4326))?;
    let tid = list_card(&mut c, p, 100, 1000, 3600)?;
    let spare = list_card(&mut c, same, 100, 20_000, 3600)?;
    let by_team = search_by(&mut b, 1, 0, to as i32)?;
    let by_type = search_by(&mut b, 4, 19, -1)?;
    report.check("HUT: Change Team: the auction finds the player by his new team, and Change Team cards by their own category",
        found(&by_team, tid).is_some() && by_type.error == 0 && found(&by_type, spare).is_some_and(|x| ints_of(&x, "STAT").get(3) == Some(&(to as i128))),
        format!("team search {}, category search {}", found(&by_team, tid).is_some(), err(by_type.error)));
    must(&mut b, "ISOfferTrade", Struct::new().with("TID", tid).with("CRED", 1000))?;
    let sold = team_of(&mut b, p)?;
    let before = pucks(pg, b.id);
    let price = view_one(&mut b, p)?.int("PRIC").unwrap_or(-1) as i64;
    let r = ch(&mut b, "discardCard", Struct::new().with("CID", p).with("CRED", 0))?;
    report.check("HUT: Change Team: the buyer's card is on the new team, and quick-sells at its own price",
        sold == to as i128 && r.error == 0 && pucks(pg, b.id) == before + price, format!("team {sold}, {} coins {before} -> {} (price {price})", err(r.error), pucks(pg, b.id)));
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
    let slots: [i128; 24] = [1000, 1, 50, 10, 2, 40, 2, 30, 2, 30, 5, 20, 1, 100, 1, 100, -50, 10, -2, 10, -2, 5, -2, 5];
    // The auction house's own values (HutConfig.ClientValueSlots) are at 52-59, 63-79 and 103.
    let auction = |i: usize| (52..=59).contains(&i) || (63..=79).contains(&i) || i == 103;
    let rest = l.iter().enumerate().filter(|(i, v)| !(27..=50).contains(i) && *i != 138 && *i != 1 && *i != 2 && !auction(*i) && **v != 0).count();
    report.check("HUT: awards: getConfig's CFGL: 144 entries, the online percent at 1 (250), the day's offline coins left and 1 at 2 (15001), hut-config.yml's Awards at 27-50 (rate, cap) and 138, the auction house's values, every other 0",
        l.len() == 144 && l[27..=50] == slots && l[138] == 100 && l[1] == 250 && l[2] == 15_001 && rest == 0, format!("{} entries, 27-50 {:?}, 138 {:?}, {rest} others set",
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

/// Three games of 4 minutes (run beside the other sections): an offline one ends with the Game
/// Awards total it sends, one with more than every award at its cap, and an online one with the
/// online amount the client sends (its rates x hut-config.yml Values[1] %, 250), paid as sent. And the day's
/// offline limit (15,000): a club 200 under it, one at it, one at it yesterday, and the online one at it.
fn long_game(core: std::net::SocketAddr, pg: &Pg) -> Result<Vec<(String, bool, String)>, String> {
    let (mut a, _) = sign(core, ("hut_lg", 4370))?;
    let (mut b, _) = sign(core, ("hut_lg2", 4371))?;
    let (mut o, _) = sign(core, ("hut_lg3", 4372))?;
    club(&mut a, "HUT Long A")?;
    club(&mut b, "HUT Long B")?;
    club(&mut o, "HUT Long Online")?;
    let mut limited = Vec::new();
    let day = n(pg, "SELECT extract(epoch FROM now())::bigint / 86400");
    let paid = |id: i64, day: i64, coins: i64| pg.sql(&format!("INSERT INTO hut_tournaments (user_id, tournament_type, tournament_data) \
        VALUES ({id}, 12, convert_to('{day}:{coins}', 'UTF8'))")).map(drop);
    for (i, (name, row, pays)) in [("200 coins under the day's offline limit is paid 200", (day, 14_800), 200), ("at the day's offline limit is paid 0", (day, 15_000), 0),
        ("at the limit yesterday is paid whole", (day - 1, 15_000), 466)].into_iter().enumerate() {
        let (mut c, _) = sign(core, (["hut_lm1", "hut_lm2", "hut_lm3"][i], 4373 + i as u64))?;
        club(&mut c, &format!("HUT Limit {i}"))?;
        paid(c.id, row.0, row.1)?;
        limited.push((c, name, pays));
    }
    paid(o.id, day, 15_000)?;
    // As the game does before each game: offline (ONL 0) and online (ONL 1, a game id no season knows).
    must(&mut a, "matchRegisterStart", Struct::new().with("GMID", 0).with("ONL", 0))?;
    must(&mut o, "matchRegisterStart", Struct::new().with("GMID", 987_654).with("ONL", 1))?;
    must(&mut a, "playGame", play(1, 0, 0, &[]))?;
    must(&mut b, "playGame", play(1, 0, 0, &[]))?;
    must(&mut o, "playGame", play(1, 0, 0, &[]))?;
    for (c, ..) in &mut limited {
        must(c, "playGame", play(1, 0, 0, &[]))?;
    }
    let started = std::time::Instant::now();
    while started.elapsed() < Duration::from_secs(245) {
        std::thread::sleep((Duration::from_secs(245).saturating_sub(started.elapsed())).min(20 * S));
        for c in [&mut a, &mut b, &mut o].into_iter().chain(limited.iter_mut().map(|l| &mut l.0)) {
            c.call("UtilComponent.ping", &Struct::new()).map_err(e)?;
        }
    }
    let (before_a, before_b, before_o) = (pucks(pg, a.id), pucks(pg, b.id), pucks(pg, o.id));
    let ra = must(&mut a, "playGame", play(2, 1, 466, &[]))?;
    let rb = must(&mut b, "playGame", play(2, 2, 1_000_000, &[]))?;
    let ro = must(&mut o, "playGame", play(2, 1, 1165, &[]))?;
    let (after_a, after_b, after_o) = (pucks(pg, a.id), pucks(pg, b.id), pucks(pg, o.id));
    let mut checks = Vec::new();
    for (c, name, pays) in &mut limited {
        let before = pucks(pg, c.id);
        let left = |c: &mut Client| must(c, "getConfig", Struct::new()).map(|r| ints_of(&r.body, "CFGL").get(2).copied().unwrap_or(-1));
        let had = left(c)?;
        let r = must(c, "playGame", play(2, 1, 466, &[]))?;
        let (after, has) = (pucks(pg, c.id), left(c)?);
        checks.push((format!("HUT: awards: a club {name}, and getConfig says what is left"), after == before + *pays
            && r.body.int("CRED") == Some(after as i128) && had - has == *pays as i128 && has >= 1, format!("coins {before} -> {after}, slot 2 {had} -> {has}")));
    }
    checks.extend([
        ("HUT: awards: a game of 4 minutes pays the Game Awards total the client sends (CRED 466)".into(),
            after_a == before_a + 466 && ra.body.int("CRED") == Some(after_a as i128), format!("coins {before_a} -> {after_a}")),
        (format!("HUT: awards: a total above every award at its cap pays the cap ({MAX_GAME_CREDITS})"),
            after_b == before_b + MAX_GAME_CREDITS && rb.body.int("CRED") == Some(after_b as i128), format!("coins {before_b} -> {after_b}")),
        ("HUT: awards: an online game (matchRegisterStart ONL 1) pays its CRED as sent, the client's online amount (466 x 250% = 1165), over the day's offline limit too".into(),
            after_o == before_o + 1165 && ro.body.int("CRED") == Some(after_o as i128), format!("coins {before_o} -> {after_o}")),
    ]);
    Ok(checks)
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
    pg.sql("BEGIN; UPDATE fcc_trainingcards SET amount = 77 WHERE cardsubtype <> 81; \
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
    const CLUB_TABLES: [&str; 11] = ["hut_watching", "hut_offer_info", "hut_trade_info", "hut_sales", "hut_cards", "hut_squad_info", "hut_gamer_info",
        "hut_general_info", "hut_tournaments", "hut_name_reservations", "hut_credit_grants"];
    let versions = |user: i64| pg.sql(&format!("SELECT escrow_version || ',' || general_version || ',' || unassigned_version FROM hut_version_info WHERE user_id = {user}"));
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
        INSERT INTO hut_sales (db_id, credits, cards, seller_id, buyer_id, sold_at_seconds) VALUES (1, 1, 0, {user}, 1, 1); \
        INSERT INTO user_settings VALUES ({user}, 'HutSeason', '{{}}'), ({user}, 'hk_opt', 'on'); UPDATE hut_reset SET generation = 1; \
        INSERT INTO hut_cards (user_id, db_id, sub_type, deck_type, state_id) SELECT 9000000 + g % 5000, 1, 0, 7, 1 FROM generate_series(1, 500000) g"))?;
    let old_versions = versions(user)?;
    let count = |t: &str| n(pg, &format!("SELECT count(*) FROM {t}"));
    let seeded: Vec<(&str, i64)> = CLUB_TABLES.iter().map(|t| (*t, count(t))).collect();
    report.check("HUT: reset: setup, every club table has rows and hut_reset says generation 1", seeded.iter().all(|(_, c)| *c > 0)
        && n(pg, "SELECT max(generation) FROM hut_reset") == 1, format!("{seeded:?}"));
    let began = std::time::Instant::now();
    let srv = dbchecks::start(exe, &dir.join("2"), pg, fake, &["HutStartingCredits: 1000"])?;
    pg.poll("SELECT count(*) FROM hut_cards", 10 * S, |r| r == "0");
    let left: Vec<(&str, i64)> = CLUB_TABLES.iter().map(|t| (*t, count(t))).collect();
    report.check("HUT: reset: a start on an older generation deletes every club's rows (all eleven club tables)", left.iter().all(|(_, c)| *c == 0), format!("{left:?}"));
    report.check("HUT: reset: 500,000 cards go within 30 s of the start (a deploy waits 90 s for the server)", began.elapsed().as_secs() < 30, format!("{:?}", began.elapsed()));
    let raised = versions(user)?;
    let nums = |s: &str| s.split(',').filter_map(|v| v.parse::<i64>().ok()).collect::<Vec<_>>();
    report.check("HUT: reset: the deck versions rise (a game left running reads its decks again)", nums(&raised).len() == 3
        && nums(&raised).iter().zip(nums(&old_versions)).all(|(a, b)| *a > b), format!("{old_versions} -> {raised}"));
    report.check("HUT: reset: the HutSeason settings go, other user_settings stay",
        n(pg, "SELECT count(*) FROM user_settings WHERE config_key = 'HutSeason'") == 0 && n(pg, "SELECT count(*) FROM user_settings WHERE config_key = 'hk_opt'") == 1, String::new());
    let generation = pg.sql("SELECT string_agg(generation::text, ',') FROM hut_reset")?;
    report.check("HUT: reset: the new generation (2) is stored, one row", generation == "2", generation);
    let (mut c, _) = sign(srv.core, ("hut_rs", 4300))?;
    let info = ch(&mut c, "gamerGetInfo", Struct::new())?;
    report.check("HUT: reset: the player has no club afterwards (CARDHOUSE_ERR_NO_PLAYER_INFO)", info.error == 67684, err(info.error));
    // Someone else can have the old club's name.
    let (mut other, _) = sign(srv.core, ("hut_rs2", 4301))?;
    let taken = club(&mut other, "HUT Reset")?;
    let new = club(&mut c, "HUT Reset New")?;
    report.check("HUT: reset: every new club gets the starting coins (1,000) and day 1, a player's who had them before too; old names are free",
        new == 1000 + DAY_1 && taken == new, format!("{new} and {taken}"));
    let cards = starter(&mut c)?;
    let team = players(&mut c, &cards)?;
    let goalies = n(pg, &format!("SELECT count(*) FROM hut_cards WHERE user_id = {user} AND sub_type = 5"));
    to_sticker_book(&mut c, &team)?;
    let saved = squad_save(&mut c, 0, "New Squad", 1, &[1], &team)?;
    let squads = squad_list(&mut c)?.0.len();
    let lists = search(&mut other, false)?.len();
    let bought = ch(&mut c, "createPack", Struct::new().with("PTYP", 60))?;
    report.check("HUT: reset: the new club opens the starter pack (22 players, 2 goalies), saves a squad, buys a pack; the market is empty",
        team.len() == 22 && goalies == 2 && saved.error == 0 && squads == 1 && bought.error == 0 && lists == 0,
        format!("{} players, {goalies} goalies, save {}, {squads} squads, pack {}, {lists} listings", team.len(), err(saved.error), err(bought.error)));
    drop(other);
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
    let name = pg.sql(&format!("SELECT team_name FROM hut_gamer_info WHERE user_id = {user}"))?;
    report.check("HUT: reset: a second start (same generation) leaves the new club alone", name == "HUT Reset New" && n(pg, "SELECT max(generation) FROM hut_reset") == 2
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
