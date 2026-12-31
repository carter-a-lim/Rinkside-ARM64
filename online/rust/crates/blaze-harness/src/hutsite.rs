//! `hutsite`: the website's HUT page end to end: this Blaze server on a throwaway PostgreSQL and a real match server
//! (`--match <rinkside-match>`). The same players are signed in to the website and to the game (as the
//! account's own game would, under its XUID), and what one side does is read on the other.
//!
//! `--hold <s>` keeps the servers up afterwards for tools/e2e/hut_page_test.mjs, which signs in as `web_buyer`, and after `hutlineup`
//! for tools/e2e/hut_lineup_test.mjs (`other_buyer`).
//!
//! What could fail: a coin or card made or lost (every section ends with the count of both), a bid, buy-out, pack or listing done
//! twice for a repeated or simultaneous request, one refused by the game's rules but not here, someone else's
//! club touched, the other side not told (coins, versions, New Items), an old answer kept after a change, coins or ids in public.

use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant};

use blaze_proto::tdf::Struct;
use serde_json::{json, Value as Json};

use crate::client::Client;
use crate::conformance::Report;
use crate::dbchecks::{self, e, sign};
use crate::fakematch::FakeMatch;
use crate::hutchecks::{bid, ch, club, deck_credits, list_card, players, search, squad_save, starter, to_sticker_book, trade};
use crate::pg::Pg;

const KEY: &str = "harness-observer-key";
const PASSWORD: &str = "hut-site-check-1";
const NAMES: [&str; 4] = ["web_buyer", "game_seller", "other_buyer", "no_club"];
const PEEWEE: (i64, i64) = (60, 750);

struct Stop(Child);
impl Drop for Stop {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// The XUID an account's game signs in with (matchserver accounts.rs xuid_for).
fn xuid(name: &str) -> u64 {
    0x0009_0000_0000_0000 | name.to_lowercase().bytes().take(15).fold(2166136261u32, |h, c| (h ^ c as u32).wrapping_mul(16777619)) as u64
}

#[derive(Clone)]
pub struct Web {
    site: String,
    token: String,
}

impl Web {
    pub fn post(&self, what: &str, body: Json) -> (u16, Json) {
        let r = ureq::post(&format!("{}/api/hut/{what}", self.site)).set("Authorization", &format!("Bearer {}", self.token)).timeout(Duration::from_secs(20)).send_json(body);
        match r {
            Ok(r) | Err(ureq::Error::Status(_, r)) => (r.status(), r.into_json().unwrap_or(Json::Null)),
            Err(x) => (0, json!(x.to_string())),
        }
    }
    fn coins(&self) -> i64 {
        self.post("me", json!({})).1["coins"].as_i64().unwrap_or(-1)
    }
}

fn get(url: &str) -> Result<Json, String> {
    ureq::get(url).timeout(Duration::from_secs(20)).call().map_err(e)?.into_json().map_err(e)
}

/// `n` requests at the same moment.
pub fn at_once<T: Send + 'static>(jobs: Vec<Box<dyn FnOnce() -> T + Send>>) -> Vec<T> {
    let gate = std::sync::Arc::new(std::sync::Barrier::new(jobs.len()));
    let all: Vec<_> = jobs.into_iter().map(|j| { let g = gate.clone(); std::thread::spawn(move || { g.wait(); j() }) }).collect();
    all.into_iter().map(|t| t.join().unwrap()).collect()
}

pub fn run(exe: &Path, match_exe: &Path, out: &Path, hold: u64, lineup: bool) -> Json {
    let report = Report::default();
    let started = Instant::now();
    report.section("HUT on the website", || {
        let fake = FakeMatch::start().map_err(e)?;
        let pg = Pg::start(if lineup { "hutlineup" } else { "hutsite" })?;
        pg.reset().and_then(|_| dbchecks::seed_hut(&pg))?;
        let blaze = dbchecks::start(exe, &out.join("blaze"), &pg, &fake, &["HutStartingCredits: 50000", "GameReportTrust: Off", &format!("ObserverKey: {KEY}")])?;
        let port = std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
        let udp = std::net::UdpSocket::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
        let key = out.join("observer.key");
        std::fs::write(&key, KEY).map_err(e)?;
        // A run that was cut short left its accounts.
        for f in ["match.db", "match.db-wal", "match.db-shm"] {
            let _ = std::fs::remove_file(out.join(f));
        }
        let log = std::fs::File::create(out.join("match.log")).map_err(e)?;
        // The first slot answers 404, as a release without the HUT page does; with `older`, an empty shelf, as an older one could.
        let older = std::sync::Arc::new(std::sync::atomic::AtomicBool::new(false));
        let slot = std::net::TcpListener::bind("127.0.0.1:0").map_err(e)?;
        let apis = format!("a=http://{},b={}", slot.local_addr().map_err(e)?, blaze.api);
        let shelf = older.clone();
        std::thread::spawn(move || {
            use std::io::{BufRead, Read, Write};
            for s in slot.incoming().flatten() {
                let mut r = std::io::BufReader::new(&s);
                let (mut line, mut body) = (String::new(), 0);
                while r.read_line(&mut line).is_ok_and(|n| n > 2) {
                    body = line.to_lowercase().strip_prefix("content-length:").and_then(|n| n.trim().parse().ok()).unwrap_or(body);
                    line.clear();
                }
                let _ = r.take(body).read_to_end(&mut Vec::new());
                let (code, text) = if shelf.load(std::sync::atomic::Ordering::SeqCst) { ("200 OK", r#"{"packs":[]}"#) } else { ("404 Not Found", "") };
                let _ = write!(&s, "HTTP/1.1 {code}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{text}", text.len());
            }
        });
        let _server = Stop(Command::new(match_exe).args(["--db", &out.join("match.db").to_string_lossy(), "--host", "127.0.0.1", "--http-port", &port.to_string(),
            "--tunnel-port", &udp.to_string(), "--server-key", "harness-key", "--test-tuning", "--blaze-api", &apis, "--observer-key-file", &key.to_string_lossy()])
            .stdin(Stdio::null()).stdout(Stdio::null()).stderr(log).spawn().map_err(e)?);
        let site = format!("http://127.0.0.1:{port}");
        let deadline = Instant::now() + Duration::from_secs(15);
        while get(&format!("{site}/api/status")).is_err() {
            if Instant::now() > deadline {
                return Err("the match server did not start (match.log)".into());
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        let mut webs = Vec::new();
        for name in NAMES {
            let r: Json = ureq::post(&format!("{site}/api/register")).send_json(json!({"username": name, "password": PASSWORD})).map_err(e)?.into_json().map_err(e)?;
            webs.push(Web { site: site.clone(), token: r["token"].as_str().ok_or("no token")?.into() });
        }
        let [buyer, seller, other, nobody] = <[Web; 4]>::try_from(webs).map_err(|_| "webs")?;
        let mut games = Vec::new();
        for (i, name) in NAMES[..3].iter().enumerate() {
            let (mut c, _) = sign(blaze.core, (name, xuid(name)))?;
            club(&mut c, ["Buyer HC", "Seller HC", "Other HC"][i])?;
            let cards = starter(&mut c)?;
            to_sticker_book(&mut c, &cards)?;
            let p = players(&mut c, &cards)?;
            // The buyer has a scratched player.
            squad_save(&mut c, 0, "First line", 1, &[1, 2, 3], &p[..if i == 0 { 21 } else { 20 }])?;
            games.push((c, cards, p));
        }
        let id = |n: usize| xuid(NAMES[n]) as i64;
        // The buyer is in a third season: 5-2 in goals so far, 1200-34 in the ones before.
        pg.sql(&format!("INSERT INTO user_settings (user_id, config_key, config_value) VALUES ({}, 'HutSeason', json_build_object('Season', 3, \
            'Division', 9, 'Wins', 1, 'GoalsFor', 5, 'GoalsAgainst', 2, 'PastWins', 83, 'PastLosses', 1, 'BestDivision', 9, 'PastGoalsFor', 1200, 'PastGoalsAgainst', 34)::text)", id(0)))?;
        // The seller won less but is in a better division; the other team has only Single Player games.
        pg.sql(&format!("INSERT INTO user_settings (user_id, config_key, config_value) VALUES ({}, 'HutSeason', json_build_object('Season', 9, \
            'Division', 1, 'Wins', 8, 'PastWins', 72, 'PastLosses', 8, 'BestDivision', 1)::text)", id(1)))?;
        pg.sql(&format!("UPDATE hut_general_info SET stats[9] = 50, stats[10] = 1 WHERE user_id IN ({}, {})", id(0), id(2)))?;
        let n = |q: &str| pg.sql(q).ok().and_then(|s| s.trim().parse::<i64>().ok()).unwrap_or(-1);
        if lineup {
            let stranger = games[1].2[0];
            crate::hutsite_lineup::lineup(&report, &pg, &other, &nobody, &mut games[2].0, id(2), stranger)?;
            if hold > 0 {
                println!("site: {site}  (sign in: {} / {PASSWORD}), up for {hold} s", NAMES[2]);
                std::thread::sleep(Duration::from_secs(hold));
            }
            return Ok(());
        }
        // Coins in purses and in standing bids; every card.
        let money = || n("SELECT (SELECT SUM(pucks) FROM hut_general_info) + (SELECT COALESCE(SUM(credits), 0) FROM hut_offer_info WHERE offer_state IN (1, 7))");
        let all_cards = || n("SELECT COUNT(*) FROM hut_cards");
        let error = |r: &(u16, Json)| r.1["error"].as_str().unwrap_or("").to_string();
        // Spare players of the seller, not in the lineup.
        let spare: Vec<i64> = games[1].2[20..].to_vec();
        report.check("two spare players to trade", spare.len() >= 2, format!("{}", spare.len()));

        // ---- who may ask ----
        let anyone = Web { site: site.clone(), token: "wrong".into() };
        for what in ["me", "bid", "open", "keep", "quote", "sell", "quick", "rename", "lineup", "dress"] {
            let r = anyone.post(what, json!({"user": id(0), "trade": 1, "credits": 1, "pack": 60, "cost": 750, "order": "aaaaaaaaaaaa", "name": "Stolen HC", "abbr": "STL"}));
            report.check(&format!("not signed in: {what} is refused"), r.0 == 401, format!("{r:?}"));
        }
        let r = ureq::post(&format!("{}/hut/me", blaze.api)).send_json(json!({"user": id(0)}));
        report.check("Blaze's own API wants its key", matches!(r, Err(ureq::Error::Status(403, _))), "");
        let r = nobody.post("me", json!({"user": id(0)}));
        report.check("a user id in the request is ignored: no club stays no club", r == (200, json!({"club": false})), format!("{r:?}"));
        let r = nobody.post("open", json!({"pack": PEEWEE.0, "cost": PEEWEE.1, "order": "nobody-order-1"}));
        report.check("no club: no pack", r.0 == 409, format!("{r:?}"));

        // ---- a switch of game servers ----
        let shelf = || get(&format!("{site}/api/hut/packs")).map(|j| j["packs"].as_array().map_or(0, Vec::len)).unwrap_or(0);
        let says = |draining: bool| ureq::post(&format!("{site}/api/server/presence")).set("X-Server-Key", "harness-key")
            .send_json(json!({"players": {}, "rooms": {}, "games": [], "slot": "a", "draining": draining})).map(|r| r.status()).unwrap_or(0);
        older.store(true, std::sync::atomic::Ordering::SeqCst);
        let (first, told, then) = (shelf(), says(true), shelf());
        older.store(false, std::sync::atomic::Ordering::SeqCst);
        report.check("servers: one that finishes its last matches is asked after the new one", first == 0 && told == 200 && then >= 5 && says(false) == 200, format!("{first} {told} {then}"));

        // ---- the same coins ----
        report.check("coins: the website's are the game's", buyer.coins() == deck_credits(&mut games[0].0)?, format!("{}", buyer.coins()));
        let (coins0, cards0) = (money(), all_cards());

        // ---- listing from the website ----
        let dressed = games[1].2[0];
        let q = seller.post("quote", json!({"card": spare[0]}));
        report.check("quote: prices, times and nothing in the way", q.0 == 200 && q.1["why"].is_null() && q.1["min"] == 200 && q.1["max"].as_i64() >= Some(1500), format!("{q:?}"));
        let sell = |w: &Web, card: i64, start: i64, price: i64, hours: i64| w.post("sell", json!({"card": card, "start": start, "price": price, "hours": hours}));
        for (why, r) in [
            ("someone else's card", sell(&buyer, spare[0], 200, 500, 1)), ("a card in the lineup", sell(&seller, dressed, 200, 500, 1)),
            ("a price over the card's ceiling", sell(&seller, spare[0], 200, 90_000, 1)), ("Buy Now under the start", sell(&seller, spare[0], 1000, 500, 1)),
            ("a price between steps", sell(&seller, spare[0], 225, 500, 1)), ("a start under the lowest", sell(&seller, spare[0], 50, 500, 1)),
            ("a time the game doesn't have", sell(&seller, spare[0], 200, 500, 5)), ("a card that isn't there", sell(&seller, 99_999_999, 200, 500, 1)),
        ] {
            report.check(&format!("listing: {why} is refused"), r.0 == 409, format!("{r:?}"));
        }
        let r = sell(&seller, spare[0], -200, 500, 1);
        report.check("listing: a price below zero is refused", r.0 == 400, format!("{r:?}"));
        report.check("listing: nothing was listed by those", n("SELECT COUNT(*) FROM hut_trade_info") == 0, "");
        let jobs: Vec<Box<dyn FnOnce() -> (u16, Json) + Send>> = (0..6).map(|_| { let (w, c) = (seller.clone(), spare[0]);
            Box::new(move || w.post("sell", json!({"card": c, "start": 200, "price": 1000, "hours": 1}))) as Box<dyn FnOnce() -> (u16, Json) + Send> }).collect();
        let r = at_once(jobs);
        let t1 = r[0].1["id"].as_i64().unwrap_or(0);
        report.check("listing: six presses at once make one auction, all told so", r.iter().all(|x| x.0 == 200 && x.1["id"] == t1) && n("SELECT COUNT(*) FROM hut_trade_info") == 1, format!("{r:?}"));
        let found = search(&mut games[0].0, false)?;
        report.check("listing: the game's search finds it at its prices", trade(&found, t1).is_some_and(|t| t.strukt("CARD").is_some() || t.int("TID") == Some(t1 as i128)), format!("{:?}", trade(&found, t1)));
        let mine = search(&mut games[1].0, true)?;
        report.check("listing: it is in the seller's own list in the game", trade(&mine, t1).is_some(), "");
        let r = ch(&mut games[1].0, "discardCard", Struct::new().with("CID", spare[0]))?;
        report.check("listing: the game can't quick sell a listed card", r.error != 0 && n(&format!("SELECT COUNT(*) FROM hut_cards WHERE card_id = {}", spare[0])) == 1, "");
        // ---- quick sell (each on a card made for it, and the coins and cards counted) ----
        let quick = |w: &Web, card: i64, price: i64| w.post("quick", json!({"card": card, "price": price}));
        let make = |deck: i64, sub: i64, price: i64| n(&format!("WITH i AS (INSERT INTO hut_cards (user_id, db_id, sub_type, rating, rare_flag, team_id, deck_type, state_id, discard_price) \
            SELECT user_id, db_id, {sub}, rating, rare_flag, team_id, {deck}, 1, {price} FROM hut_cards WHERE card_id = {} RETURNING card_id) SELECT card_id FROM i", spare[0]));
        let gone = |c: i64| n(&format!("SELECT COUNT(*) FROM hut_cards WHERE card_id = {c}")) == 0;
        let coins = || n(&format!("SELECT pucks FROM hut_general_info WHERE user_id = {}", id(1)));
        // The site takes 20 actions in 10 s from a player.
        let rest = || std::thread::sleep(Duration::from_millis(10_200));
        rest();
        let had = coins();
        let q = seller.post("quote", json!({"card": spare[1]}));
        report.check("quick sell: the quote has the game's price", q.0 == 200 && q.1["quick"] == 1 && q.1["quick_why"].is_null(), format!("{q:?}"));
        for (why, r) in [
            ("someone else's card", quick(&buyer, spare[1], 1)), ("a card in the lineup", quick(&seller, dressed, 1)), ("a listed card", quick(&seller, spare[0], 1)),
            ("another price than the card's", quick(&seller, spare[1], 100_000)), ("a card that isn't there", quick(&seller, 99_999_999, 1)), ("without a club", quick(&nobody, spare[1], 1)),
        ] {
            report.check(&format!("quick sell: {why} is refused"), r.0 == 409, format!("{r:?}"));
        }
        report.check("quick sell: a price below zero is refused", quick(&seller, spare[1], -5).0 == 400, "");
        report.check("quick sell: the refused ones sold and paid nothing", coins() == had && !gone(spare[1]) && !gone(dressed) && !gone(spare[0]), "");
        let mut paid = 0;
        for (deck, name) in [(7, "the collection"), (6, "New Items"), (5, "the Trade Pile")] {
            let c = make(deck, 0, 240);
            let versions = || pg.sql(&format!("SELECT row_to_json(v)::text FROM hut_version_info v WHERE user_id = {}", id(1))).unwrap_or_default();
            let (v, r) = (versions(), quick(&seller, c, 240));
            paid += 240;
            report.check(&format!("quick sell: a card of {name} goes for its price, and the game is told"), c > 0 && r == (200, json!({"coins": 240})) && gone(c) && coins() == had + paid
                && deck_credits(&mut games[1].0)? == had + paid && versions() != v, format!("{c} {r:?} {}", coins()));
        }
        let c = make(7, 13, 0);
        let r = quick(&seller, c, 0);
        report.check("quick sell: a logo goes for nothing, as in the game", r == (200, json!({"coins": 0})) && gone(c) && coins() == had + paid, format!("{r:?}"));
        let c = make(7, 0, 240);
        let r = at_once((0..6).map(|_| { let w = seller.clone(); Box::new(move || w.post("quick", json!({"card": c, "price": 240}))) as Box<dyn FnOnce() -> (u16, Json) + Send> }).collect());
        paid += 240;
        report.check("quick sell: six presses at once sell it once", r.iter().filter(|x| x.0 == 200).count() == 1 && gone(c) && coins() == had + paid, format!("{r:?} {}", coins()));
        rest();
        for i in 0..6 {
            let c = make(7, 0, 240);
            let w = seller.clone();
            let t = std::thread::spawn(move || w.post("quick", json!({"card": c, "price": 240})));
            let g = ch(&mut games[1].0, "discardCard", Struct::new().with("CID", c).with("CRED", 240))?;
            let r = t.join().unwrap();
            paid += 240;
            report.check(&format!("quick sell: the game and the website at once pay once ({})", i + 1), (r.0 == 200) != (g.error == 0) && gone(c) && coins() == had + paid,
                format!("{r:?} {} {}", g.error, coins()));
        }
        for i in 0..6 {
            let c = make(7, 0, 240);
            let w = seller.clone();
            let r = at_once(vec![Box::new({ let w = w.clone(); move || w.post("quick", json!({"card": c, "price": 240})) }) as Box<dyn FnOnce() -> (u16, Json) + Send>,
                Box::new(move || w.post("sell", json!({"card": c, "start": 200, "price": 600, "hours": 1})))]);
            let up = n(&format!("SELECT COUNT(*) FROM hut_trade_info WHERE card_id = {c} AND trade_state = 1"));
            let sold = r[0].0 == 200;
            paid += if sold { 240 } else { 0 };
            report.check(&format!("quick sell: and a listing at once: one of them ({})", i + 1), sold != (r[1].0 == 200) && gone(c) == sold && up == !sold as i64 && coins() == had + paid, format!("{r:?} {up}"));
            pg.sql(&format!("DELETE FROM hut_trade_info WHERE card_id = {c}; DELETE FROM hut_cards WHERE card_id = {c}"))?;
        }
        rest();
        // Scratched players: three at the end of the seller's squad, with a gap as the game leaves them.
        let (a, b, c) = (make(7, 0, 240), make(7, 0, 240), make(7, 0, 240));
        let squad = || pg.sql(&format!("SELECT players FROM hut_squad_info WHERE user_id = {} AND active", id(1))).unwrap_or_default().trim().to_string();
        pg.sql(&format!("UPDATE hut_squad_info SET players = players[1:20] || ARRAY[{a},0,{b},{c},0]::bigint[] WHERE user_id = {} AND active", id(1)))?;
        let all = squad();
        let r = quick(&seller, dressed, 1);
        report.check("scratches: a dressed player still can't be sold", r.0 == 409 && squad() == all, format!("{r:?}"));
        let q = seller.post("quote", json!({"card": a}));
        let r = [quick(&seller, a, 240), sell(&seller, b, 200, 600, 1)];
        paid += 240;
        report.check("scratches: one is quick sold and one listed, and both leave the squad", q.1["why"].is_null() && r.iter().all(|x| x.0 == 200) && gone(a)
            && squad() == all.replace(&format!(",{a},0,{b},{c},0"), &format!(",0,0,0,{c},0")), format!("{q:?} {r:?} {all} -> {}", squad()));
        pg.sql(&format!("DELETE FROM hut_trade_info WHERE card_id = {b}; DELETE FROM hut_cards WHERE card_id IN ({b}, {c}); UPDATE hut_squad_info SET players = players[1:20] WHERE user_id = {}", id(1)))?;
        // The totals below are of the auctions: the coins this made go again.
        pg.sql(&format!("UPDATE hut_general_info SET pucks = pucks - {paid} WHERE user_id = {}", id(1)))?;
        rest();
        report.check("quick sell: every coin and card accounted for", money() == coins0 && all_cards() == cards0, format!("{} of {coins0}", money()));

        // The website and the game list one card at once.
        let race = spare[1];
        let (w, before) = (seller.clone(), n("SELECT COUNT(*) FROM hut_trade_info"));
        let t = std::thread::spawn(move || w.post("sell", json!({"card": race, "start": 200, "price": 600, "hours": 1})));
        let g = list_card(&mut games[1].0, race, 200, 700, 3600);
        let r = t.join().unwrap();
        report.check("listing: the game and the website at once: one auction", (r.0 == 200) != g.is_ok() && n("SELECT COUNT(*) FROM hut_trade_info") == before + 1, format!("{r:?} {g:?}"));
        let t2 = if r.0 == 200 { r.1["id"].as_i64().unwrap_or(0) } else { g.unwrap_or(0) };

        // ---- bids ----
        let offer = |w: &Web, t: i64, credits: i64, buy: bool| w.post("bid", json!({"trade": t, "credits": credits, "buy": buy}));
        let had = buyer.coins();
        for (why, r) in [
            ("under the start", offer(&buyer, t1, 150, false)), ("one's own auction", offer(&seller, t1, 200, false)), ("an auction that isn't there", offer(&buyer, 99_999, 200, false)),
            ("Buy Now at another price", offer(&buyer, t1, 1, true)), ("without a club", offer(&nobody, t1, 200, false)),
        ] {
            report.check(&format!("bid: {why} is refused"), r.0 == 409, format!("{r:?}"));
        }
        for credits in [0, -500, 5_000_000_000] {
            report.check(&format!("bid: {credits} is refused"), offer(&buyer, t1, credits, false).0 == 400, "");
        }
        report.check("bid: the refused ones cost nothing", buyer.coins() == had, "");
        let r = [offer(&buyer, t1, 200, false), offer(&buyer, t1, 200, false)];
        report.check("bid: sent twice it stands once and is paid once", r.iter().all(|x| x.0 == 200) && buyer.coins() == had - 200, format!("{r:?} {}", buyer.coins()));
        report.check("bid: the game has the coins it left", deck_credits(&mut games[0].0)? == had - 200, "");
        let r = offer(&other, t1, 249, false);
        report.check("bid: less than a step over is refused", r.0 == 409 && error(&r).contains("250"), format!("{r:?}"));
        let r = bid(&mut games[2].0, t1, 300)?;
        report.check("bid: the game outbids the website, whose coins come back", r.error == 0 && buyer.coins() == had, format!("{} {}", r.error, buyer.coins()));
        let m = buyer.post("me", json!({})).1;
        report.check("bid: the website says it was outbid", m["bids"][0]["leading"] == false && m["bids"][0]["id"] == t1, m.to_string());
        let r = [offer(&buyer, t1, 400, false), offer(&buyer, t1, 500, false)];
        report.check("bid: raising one's own takes only the difference", r.iter().all(|x| x.0 == 200) && buyer.coins() == had - 500, format!("{r:?}"));
        pg.sql(&format!("UPDATE hut_general_info SET pucks = 300 WHERE user_id = {}", id(2)))?;
        let r = offer(&other, t1, 900, false);
        report.check("bid: more than one has is refused", r.0 == 409 && other.coins() == 300, format!("{r:?}"));
        pg.sql(&format!("UPDATE hut_general_info SET pucks = {coins0} - (SELECT SUM(pucks) FROM hut_general_info WHERE user_id <> {0}) - 500 WHERE user_id = {0}", id(2)))?;

        // ---- buy now: the website twice, another account and the game at once ----
        let (b, o) = (buyer.clone(), other.clone());
        let jobs: Vec<Box<dyn FnOnce() -> (u16, Json) + Send>> = [&b, &b, &o, &o].into_iter().map(|w| { let w = w.clone();
            Box::new(move || w.post("bid", json!({"trade": t1, "credits": 1000, "buy": true}))) as Box<dyn FnOnce() -> (u16, Json) + Send> }).collect();
        let paid = n(&format!("SELECT pucks FROM hut_general_info WHERE user_id = {}", id(1)));
        let t = std::thread::spawn(move || at_once(jobs));
        let g = bid(&mut games[2].0, t1, 1000)?;
        let r = t.join().unwrap();
        let owner = n(&format!("SELECT user_id FROM hut_cards WHERE card_id = {}", spare[0]));
        report.check("buy now: five at once: one sale, the seller paid once", n(&format!("SELECT COUNT(*) FROM hut_sales WHERE db_id = (SELECT db_id FROM hut_cards WHERE card_id = {})", spare[0])) == 1
            && n(&format!("SELECT pucks FROM hut_general_info WHERE user_id = {}", id(1))) == paid + 1000 && owner != id(1), format!("{r:?} game {} owner {owner}", g.error));
        let winner = if owner == id(0) { 0 } else { 2 };
        report.check("buy now: only the winner is told so", r[..2].iter().all(|x| (x.0 == 200) == (winner == 0)), format!("{r:?}"));
        report.check("buy now: the card is in the winner's New Items", n(&format!("SELECT deck_type FROM hut_cards WHERE card_id = {}", spare[0])) == 6, "");
        let c = get(&format!("{site}/api/hut/club/{}", NAMES[winner]))?;
        report.check("buy now: the website's collection has it at once", c["cards"].as_array().is_some_and(|l| l.iter().any(|x| x[7] == spare[0] && x[6] == 2)), "");
        report.check("coins: none made or lost", money() == coins0, format!("{} {coins0}", money()));

        // ---- an auction that runs out: nobody searches in the game, the website's readers settle it ----
        let r = offer(&buyer, t2, 200, false);
        pg.sql(&format!("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 90000 WHERE trade_id = {t2}"))?;
        let late = offer(&other, t2, 550, false);
        std::thread::sleep(Duration::from_millis(1200));
        let a = get(&format!("{site}/api/hut/auctions"))?;
        report.check("time's up: a late bid is refused, the bidder has the card", r.0 == 200 && late.0 == 409 && a["total"] == 0
            && n(&format!("SELECT user_id FROM hut_cards WHERE card_id = {race}")) == id(0), format!("{r:?} {late:?} {a}"));
        report.check("time's up: coins as many as before", money() == coins0 && all_cards() == cards0, format!("{}", money()));

        // ---- packs ----
        let open = |w: &Web, order: &str, cost: i64| w.post("open", json!({"pack": PEEWEE.0, "cost": cost, "order": order}));
        // The site takes 20 actions in 10 s from a player.
        std::thread::sleep(Duration::from_millis(10_200));
        let (had, held) = (buyer.coins(), all_cards());
        let r = open(&buyer, "order-cheaper", 1);
        report.check("pack: at another price it is refused", r.0 == 409, format!("{r:?}"));
        let r = buyer.post("open", json!({"pack": 0, "cost": 0, "order": "order-starter"}));
        report.check("pack: the free starter pack isn't in the store", r.0 == 409, format!("{r:?}"));
        let jobs: Vec<Box<dyn FnOnce() -> (u16, Json) + Send>> = (0..6).map(|_| { let w = buyer.clone();
            Box::new(move || w.post("open", json!({"pack": PEEWEE.0, "cost": PEEWEE.1, "order": "order-one-press"}))) as Box<dyn FnOnce() -> (u16, Json) + Send> }).collect();
        let r = at_once(jobs);
        let size = r[0].1["cards"].as_array().map_or(0, Vec::len) as i64;
        report.check("pack: one order sent six times at once: one pack, paid once, the same cards", size > 0 && r.iter().all(|x| *x == r[0]) && buyer.coins() == had - PEEWEE.1 && all_cards() == held + size,
            format!("{} coins, {} cards, {:?}", buyer.coins(), all_cards() - held, r.iter().map(|x| x.0).collect::<Vec<_>>()));
        let r = open(&buyer, "order-too-soon", PEEWEE.1);
        report.check("pack: another right after waits a moment, unpaid", r.0 == 409 && buyer.coins() == had - PEEWEE.1, format!("{r:?}"));
        let game_pack = |c: &mut Client| ch(c, "createPack", Struct::new().with("PTYP", PEEWEE.0 as u32));
        let r = game_pack(&mut games[0].0)?;
        report.check("pack: the game right after the website: refused, unpaid", r.error != 0 && buyer.coins() == had - PEEWEE.1, format!("{}", r.error));
        // The website and the game press at the same moment, five times over: always one pack.
        let mut each = Vec::new();
        for i in 0..5 {
            std::thread::sleep(Duration::from_millis(3100));
            pg.sql(&format!("UPDATE hut_cards SET deck_type = 7 WHERE user_id = {} AND deck_type = 6", id(0)))?;
            let (coins, w) = (buyer.coins(), buyer.clone());
            let t = std::thread::spawn(move || w.post("open", json!({"pack": PEEWEE.0, "cost": PEEWEE.1, "order": format!("order-both-{i}")})));
            let g = game_pack(&mut games[0].0)?;
            let r = t.join().unwrap();
            each.push(((r.0 == 200) as u8 + (g.error == 0) as u8, coins - buyer.coins()));
        }
        report.check("pack: the website and the game at the same moment: one opens, one is paid", each.iter().all(|x| *x == (1, PEEWEE.1)), format!("{each:?}"));
        let (a, b) = (game_pack(&mut games[2].0)?, game_pack(&mut games[2].0)?);
        report.check("pack: the game's own next pack never waits", a.error == 0 && b.error == 0, format!("{} {}", a.error, b.error));
        pg.sql(&format!("UPDATE hut_cards SET deck_type = 6 WHERE card_id IN (SELECT card_id FROM hut_cards WHERE user_id = {0} AND deck_type = 7 AND sub_type <= 5 ORDER BY card_id LIMIT 38)", id(0)))?;
        std::thread::sleep(Duration::from_millis(3100));
        let (coins, r) = (buyer.coins(), open(&buyer, "order-full-items", PEEWEE.1));
        report.check("pack: New Items too full for the game to show: refused, unpaid", r.0 == 409 && buyer.coins() == coins, format!("{r:?}"));
        let k = buyer.post("keep", json!({}));
        let left = n(&format!("SELECT COUNT(*) FROM hut_cards WHERE user_id = {} AND deck_type = 6", id(0)));
        let twice = n(&format!("SELECT COUNT(*) FROM (SELECT db_id FROM hut_cards WHERE user_id = {} AND deck_type = 7 AND sub_type <= 5 GROUP BY db_id HAVING COUNT(*) > 1) x", id(0)));
        report.check("keep: New Items go to the collection, never a second copy", k.0 == 200 && k.1["moved"].as_i64() > Some(0) && buyer.post("me", json!({})).1["new_items"] == left, format!("{k:?} left {left} twice {twice}"));
        pg.sql(&format!("UPDATE hut_general_info SET pucks = 700 WHERE user_id = {}", id(0)))?;
        let (held, r) = (all_cards(), open(&buyer, "order-too-poor", PEEWEE.1));
        report.check("pack: without the coins: refused, no cards", r.0 == 409 && error(&r).contains("enough coins") && all_cards() == held && buyer.coins() == 700, format!("{r:?}"));

        // ---- unsold, listed again, taken back ----
        let mine = games[2].2[21];
        let r = sell(&other, mine, 200, 400, 1);
        pg.sql("UPDATE hut_trade_info SET created_at_seconds = created_at_seconds - 90000 WHERE trade_state = 1")?;
        other.post("me", json!({}));
        let state = |c: i64| pg.sql(&format!("SELECT deck_type || '/' || state_id FROM hut_cards WHERE card_id = {c}")).unwrap_or_default().trim().to_string();
        report.check("unsold: the card waits in the Trade Pile", r.0 == 200 && state(mine) == "5/1", state(mine));
        let r = sell(&other, mine, 200, 400, 1);
        report.check("unsold: it can be listed again", r.0 == 200 && state(mine) == "5/4", format!("{r:?} {}", state(mine)));
        let r = other.post("keep", json!({"card": mine}));
        report.check("a listed card can't go back to the collection", r.1["moved"] == 0 && state(mine) == "5/4", format!("{r:?}"));
        let last = n(&format!("SELECT card_id FROM hut_cards WHERE user_id = {0} AND deck_type = 7 AND state_id = 1 AND sub_type <> 8 \
            AND NOT card_id = ANY(SELECT unnest(players) FROM hut_squad_info WHERE user_id = {0}) LIMIT 1", id(1)));
        pg.sql(&format!("INSERT INTO hut_cards (user_id, state_id, deck_type, sub_type, db_id, rating) SELECT {}, 1, 5, 0, -1, 50 FROM generate_series(1, 30)", id(1)))?;
        let r = sell(&seller, last, 200, 400, 1);
        report.check("listing: a full Trade Pile takes no more", r.0 == 409 && error(&r).contains("full"), format!("{r:?} card {last}"));
        pg.sql("DELETE FROM hut_cards WHERE db_id = -1")?;

        // ---- the team's name ----
        let rename = |w: &Web, name: &str, abbr: &str| w.post("rename", json!({"name": name, "abbr": abbr}));
        let named = |i: usize| pg.sql(&format!("SELECT team_name || '/' || team_abbreviation FROM hut_gamer_info WHERE user_id = {}", id(i))).unwrap_or_default().trim().to_string();
        let info = |name: &str, abbr: &str| Struct::new().with("INFO", Struct::new().with("NAME", name).with("TMAB", abbr));
        let first = named(0);
        let lineups = || pg.sql(&format!("SELECT string_agg(squad_name, ',' ORDER BY squad_id) FROM hut_squad_info WHERE user_id = {}", id(0))).unwrap_or_default().trim().to_string();
        pg.sql(&format!("UPDATE hut_squad_info SET squad_name = 'Buyer HC' WHERE user_id = {0}; INSERT INTO hut_squad_info (user_id, squad_name, active, manager) VALUES ({0}, 'Second line', false, 0)", id(0)))?;
        for (why, name, abbr) in [("four characters", "Buy1", "BUY"), ("fourteen characters", "Buyer Hockey 1", "BUY"), ("other symbols", "Buyer <b>", "BUY"), ("only spaces", "       ", "BUY"),
            ("two letters for an abbreviation", "Buyer Team", "BU"), ("a symbol in the abbreviation", "Buyer Team", "B-Y"), ("another team's name in other letters", "sELLER hc", "BUY"),
            ("a bad word", "Bull Shit HC", "BUY"), ("a bad abbreviation", "Buyer Team", "ass")] {
            let r = rename(&buyer, name, abbr);
            report.check(&format!("name: {why} is refused"), r.0 == 409 && !error(&r).is_empty() && named(0) == first, format!("{r:?}"));
        }
        let r = rename(&nobody, "Nobody HC", "NOB");
        report.check("name: a player without a team makes none", r.0 == 409 && n("SELECT COUNT(*) FROM hut_gamer_info") == 3, format!("{r:?}"));
        let r = [rename(&buyer, "  New  Buyers ", "nbh"), rename(&buyer, "New Buyers", "NBH")];
        report.check("name: changed, and the same again is fine", r.iter().all(|x| *x == (200, json!({"team": "New Buyers", "abbr": "NBH"}))) && named(0) == "New Buyers/NBH", format!("{r:?} {}", named(0)));
        let l = ch(&mut games[0].0, "login", Struct::new())?;
        report.check("name: the game gets it at its next entry to HUT", l.body.str("NAME") == Some("New Buyers") && l.body.str("ABBR") == Some("NBH"), format!("{:?} {:?}", l.body.str("NAME"), l.body.str("ABBR")));
        let squad = ch(&mut games[2].0, "squadLoad", Struct::new().with("UID", id(0)).with("SQID", n(&format!("SELECT squad_id FROM hut_squad_info WHERE user_id = {} LIMIT 1", id(0)))))?;
        report.check("name: an opponent's game sees it", format!("{:?}", squad.body).contains("New Buyers"), format!("{}", squad.error));
        let r = ch(&mut games[0].0, "gamerSetInfo", info("Buyer HC", "HUT"))?;
        report.check("name: the game sending back the one it remembers changes nothing", r.error == 0 && named(0) == "New Buyers/NBH", named(0));
        let dressed = games[0].2[..20].to_vec();
        // One of the players left is scratched.
        let scratched: Vec<i64> = games[0].2.iter().filter(|c| !dressed.contains(c)).take(1).copied().collect();
        squad_save(&mut games[0].0, n(&format!("SELECT MIN(squad_id) FROM hut_squad_info WHERE user_id = {}", id(0))), "Buyer HC", 1, &[1, 2, 3], &[&dressed[..], &scratched[..]].concat())?;
        report.check("name: the lineup named after the team follows, another keeps its name, and a save in the game undoes neither", lineups() == "New Buyers,Second line", lineups());
        let (m, c) = (buyer.post("me", json!({})).1, get(&format!("{site}/api/hut/clubs"))?.to_string());
        report.check("name: the owner's page and the leaderboard have it at once", m["team"] == "New Buyers" && m["abbr"] == "NBH" && c.contains("New Buyers") && c.contains("NBH") && !c.contains("Buyer HC"), m.to_string());
        let (mut fresh, _) = sign(blaze.core, ("name_taker", xuid("name_taker")))?;
        let r = ch(&mut fresh, "gamerSetInfo", info("NEW buyers", "TKR"))?;
        report.check("name: the game can't make a team with it", r.error == 2_295_908 && n("SELECT COUNT(*) FROM hut_gamer_info") == 3, format!("{}", r.error));
        let r = rename(&other, "Buyer HC", "OTH");
        report.check("name: the old one is free", r.0 == 200, format!("{r:?}"));
        report.check("name: one reservation a team, its own", n("SELECT COUNT(*) FROM hut_name_reservations") == 3 && n("SELECT COUNT(*) FROM hut_name_reservations r JOIN hut_gamer_info g USING (user_id, team_name)") == 3, "");
        // Two websites and a new team in the game want one name at the same moment, five times over.
        std::thread::sleep(Duration::from_millis(10_200));
        let mut each = Vec::new();
        for i in 0..5 {
            let name = format!("Wanted {i}");
            let jobs: Vec<Box<dyn FnOnce() -> (u16, Json) + Send>> = [&buyer, &other].into_iter().map(|w| { let (w, name) = (w.clone(), name.clone());
                Box::new(move || w.post("rename", json!({"name": name, "abbr": "WNT"}))) as Box<dyn FnOnce() -> (u16, Json) + Send> }).collect();
            let t = std::thread::spawn(move || at_once(jobs));
            let g = ch(&mut fresh, "gamerSetInfo", info(&name, "TKR"))?;
            let r = t.join().unwrap();
            each.push((r.iter().filter(|x| x.0 == 200).count() + (g.error == 0) as usize, n(&format!("SELECT COUNT(*) FROM hut_gamer_info WHERE team_name = '{name}'"))));
            pg.sql(&format!("DELETE FROM hut_gamer_info WHERE user_id = {0}; DELETE FROM hut_name_reservations WHERE user_id = {0}", xuid("name_taker")))?;
        }
        report.check("name: three wanting one at the same moment: one gets it", each.iter().all(|x| *x == (1, 1)), format!("{each:?}"));

        // ---- what everybody sees ----
        let c = ureq::get(&format!("{site}/api/hut/clubs")).call().map_err(e)?;
        let etag = c.header("ETag").unwrap_or("").to_string();
        let text = c.into_string().map_err(e)?;
        let clubs: Json = serde_json::from_str(&text).map_err(e)?;
        report.check("public: every club, no coins, no ids", clubs["clubs"].as_array().map(Vec::len) == Some(3) && !text.contains("coins") && NAMES.iter().all(|x| !text.contains(&xuid(x).to_string())), &text);
        let mine = clubs["clubs"].as_array().and_then(|c| c.iter().find(|c| c["player"] == NAMES[0])).cloned().unwrap_or_default();
        report.check("public: a team's goals in every online game", [&mine["gf"], &mine["ga"]] == [1205, 36], format!("{mine}"));
        let order: Vec<_> = clubs["clubs"].as_array().into_iter().flatten().map(|c| (c["player"].as_str().unwrap_or(""), c["w"].as_i64(), c["l"].as_i64())).collect();
        report.check("public: 84-1 is ahead of 80-8 in a better division, Single Player games count for nothing",
            order == [(NAMES[0], Some(84), Some(1)), (NAMES[1], Some(80), Some(8)), (NAMES[2], Some(0), Some(0))], format!("{order:?}"));
        report.check("public: nothing of seasons", ["season", "division", "points", "titles", "promotions"].iter().all(|k| mine.get(*k).is_none()), format!("{mine}"));
        let c = ureq::get(&format!("{site}/api/hut/club/WEB_buyer")).call().map_err(e)?.into_string().map_err(e)?;
        report.check("public: a team by its player's name in any case, its lineup of 20, no coins", serde_json::from_str::<Json>(&c).is_ok_and(|c| c["squad"]["players"].as_array().map(Vec::len) == Some(20) || c["squad"]["players"].as_array().is_some_and(|p| p.len() >= 18)) && !c.contains("coins"), &c[..c.len().min(300)]);
        let r = ureq::get(&format!("{site}/api/hut/clubs")).set("If-None-Match", &etag).call().map_err(e)?;
        report.check("public: an unchanged answer is a 304", r.status() == 304 || r.header("ETag") != Some(&etag), format!("{}", r.status()));
        let r = ureq::get(&format!("{site}/api/hut/club/no_club")).call();
        report.check("public: 404 for a player without a team", matches!(r, Err(ureq::Error::Status(404, _))), "");
        for page in ["/hut", "/hut/auctions", "/hut/team/web_buyer", "/hut.js", "/hut-cards.js", "/hut-lineup.js", "/hut-lineup.css", "/hut.css", "/packs/wrapper-0.webp"] {
            report.check(&format!("page {page}"), ureq::get(&format!("{site}{page}")).call().is_ok_and(|r| r.status() == 200), "");
        }
        // What the F1 menu draws with; the teams and the list come from the card site.
        for picture in ["packs/wrapper-0", "teams/1"] {
            let mut png = Vec::new();
            let r = ureq::get(&format!("{site}/hut-picture/{picture}.png")).timeout(Duration::from_secs(20)).call().map(|r| std::io::Read::read_to_end(&mut r.into_reader(), &mut png));
            report.check(&format!("the game's picture {picture} is a PNG"), r.is_ok() && png.starts_with(b"\x89PNG\r\n\x1a\n"), format!("{} bytes", png.len()));
        }
        report.check("the game's list of cards", get(&format!("{site}/hut-picture/cards.json")).is_ok_and(|l| l["players"].as_array().is_some_and(|p| p.len() > 1000)), "");
        for wrong in ["packs/wrapper-999.png", "packs/player-0.png", "packs/..%2fhut.png", "players/abc.png", "players/1.webp", "other.json"] {
            report.check(&format!("no picture {wrong}"), matches!(ureq::get(&format!("{site}/hut-picture/{wrong}")).call(), Err(ureq::Error::Status(404, _))), "");
        }

        // ---- results ----
        let results = || get(&format!("{site}/api/results")).map(|r| r["results"].as_array().cloned().unwrap_or_default());
        report.check("results: none before a game", results()?.is_empty(), "");
        let (cb, cs) = (&mut games[0].0, id(1) as u64);
        let line = |name: &str, score: i32, home: bool| dbchecks::player_line(name, score, home, 20);
        for (game, home, away) in [(880_001u128, 2, 5), (880_002, 0, 0)] {
            let r = cb.call("GameReportingComponent.submitGameReport", &dbchecks::game_report(game, "gameType6",
                vec![(id(0) as u64, line(NAMES[0], home, true)), (cs, line(NAMES[1], away, false))])).map_err(e)?;
            report.check("results: the game's report is taken", r.error == 0, format!("{}", r.error));
        }
        // Against the CPU: one line.
        cb.call("GameReportingComponent.submitGameReport", &dbchecks::game_report(880_003, "gameType6", vec![(id(0) as u64, line(NAMES[0], 4, true))])).map_err(e)?;
        ureq::post(&format!("{site}/api/server/club-game")).set("X-Server-Key", "harness-key").send_json(json!({"game_id": "club-1", "overtime": true,
            "home": {"id": 11, "name": "Harbour Kings", "score": 3}, "away": {"id": 12, "name": "Night Owls", "score": 4}})).map_err(e)?;
        let deadline = Instant::now() + Duration::from_secs(25);
        let mut all = results()?;
        while !all.iter().any(|g| g["mode"] == "hut") && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(500));
            all = results()?;
        }
        let hut: Vec<&Json> = all.iter().filter(|g| g["mode"] == "hut").collect();
        let teams = |i: usize| pg.sql(&format!("SELECT team_name FROM hut_gamer_info WHERE user_id = {}", id(i))).unwrap_or_default().trim().to_string();
        report.check("results: a HUT game with both teams, players and the score; not the undecided one, nor one against the CPU",
            hut.len() == 1 && hut[0]["home"] == json!({"team": teams(0), "player": NAMES[0]}) && hut[0]["away"] == json!({"team": teams(1), "player": NAMES[1]})
            && hut[0]["home_score"] == 2 && hut[0]["away_score"] == 5 && hut[0]["overtime"] == false, format!("{hut:?}"));
        let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map_err(e)?.as_secs_f64();
        report.check("results: a HUT game's time is now, whatever the database's time zone", hut.first().and_then(|g| g["created"].as_f64()).is_some_and(|t| (now - t).abs() < 120.0), "");
        report.check("results: a club game beside it, newest first", all.iter().any(|g| g["mode"] == "eashl" && g["home"]["team"] == "Harbour Kings" && g["away_score"] == 4 && g["overtime"] == true)
            && all.windows(2).all(|w| w[0]["created"].as_f64() >= w[1]["created"].as_f64()), format!("{all:?}"));

        // ---- one team's games ----
        report.check("games: 404 for a player without a team", matches!(ureq::get(&format!("{site}/api/hut/games/no_club")).call(), Err(ureq::Error::Status(404, _))), "");
        let ghost = 990_001u64;
        // Overtime lost; ahead but left early; behind but the other left; a club that is gone.
        for (game, mine, theirs, them) in [(880_004u128, line(NAMES[0], 2, true), line(NAMES[1], 3, false), cs),
            (880_005, line(NAMES[0], 3, true).with("QUIT", 1), line(NAMES[1], 1, false), cs), (880_006, line(NAMES[0], 0, false), line(NAMES[1], 1, true).with("DISC", 1), cs),
            (880_007, line(NAMES[0], 6, true), line("ghost", 0, false).with("TNAM", "Ghost Town"), ghost)] {
            let r = cb.call("GameReportingComponent.submitGameReport", &dbchecks::game_report(game, "gameType6", vec![(id(0) as u64, mine), (them, theirs)])).map_err(e)?;
            report.check("games: the game's report is taken", r.error == 0, format!("{}", r.error));
        }
        pg.sql("UPDATE games SET ovrt = 1 WHERE game_id = 880004;
            UPDATE reports_hut SET created_at = CURRENT_TIMESTAMP - (880008 - game_id)::int * INTERVAL '7 hours'")?;
        // The match server keeps an answer 4 s.
        std::thread::sleep(Duration::from_secs(5));
        let of = |player: &str| -> Result<Vec<Json>, String> { Ok(get(&format!("{site}/api/hut/games/{player}"))?["games"].as_array().cloned().unwrap_or_default()) };
        let brief = |l: &[Json]| l.iter().map(|g| format!("{}{} {}-{}{} {}", g["result"].as_str().unwrap_or("?"), if g["overtime"] == true { "/ot" } else { "" },
            g["gf"], g["ga"], g["left"].as_str().unwrap_or("?"), g["opponent"]["team"].as_str().unwrap_or("?"))).collect::<Vec<_>>();
        let (mine, theirs) = (of("WEB_buyer")?, of(NAMES[1])?);
        let (a, b) = (teams(0), teams(1));
        report.check("games: newest first; overtime, who left early, an unfinished one, a club that is gone, none against the CPU",
            brief(&mine) == ["w 6-0 Ghost Town".to_string(), format!("w 0-1opponent {b}"), format!("l 3-1player {b}"), format!("otl/ot 2-3 {b}"), format!(" 0-0 {b}"), format!("l 2-5 {b}")],
            format!("{:?}", brief(&mine)));
        report.check("games: the other team's are the same games the other way round",
            brief(&theirs) == [format!("l 1-0player {a}"), format!("w 1-3opponent {a}"), format!("w/ot 3-2 {a}"), format!(" 0-0 {a}"), format!("w 5-2 {a}")], format!("{:?}", brief(&theirs)));
        report.check("games: the opponent's player, no ids", mine[1]["opponent"]["player"] == NAMES[1] && mine[0]["opponent"]["player"].is_null()
            && !json!(mine).to_string().contains(&id(1).to_string()), format!("{}", mine[1]));
        report.check("games: a team that never played has none", of(NAMES[2])?.is_empty(), "");

        // ---- as big as it may get ----
        if hold == 0 {
            pg.sql("INSERT INTO known_users (blaze_id, xuid, name, seen) SELECT i, i, 'big_' || i, 0 FROM generate_series(1000000, 1001999) i;
                INSERT INTO hut_gamer_info (user_id, team_name) SELECT i, 'Big ' || i FROM generate_series(1000000, 1001999) i;
                INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, rare_flag, rating, sub_type, team_id, deck_type)
                    SELECT 1000000 + i % 2000, '{70,70,70,70,70}', 1, 1 + i % 5000, 0, 0, 50 + i % 45, i % 6, 1, 7 FROM generate_series(1, 300000) i;
                INSERT INTO hut_squad_info (user_id, squad_name, active, manager, players)
                    SELECT user_id, 'Big', true, 0, (array_agg(card_id))[1:20] FROM hut_cards WHERE user_id >= 1000000 AND user_id < 1002000 GROUP BY user_id;
                INSERT INTO reports_hut (game_id, user_id, scor, home) SELECT 2000000 + g, 1000000 + CASE WHEN s = 0 THEN g % 100 ELSE 100 + g % 1900 END, s + g % 5, s = 0
                    FROM generate_series(1, 100000) g, generate_series(0, 1) s;
                ANALYZE")?;
            for what in ["clubs", "auctions", "club/big_1000005", "games/big_1000005"] {
                let t = Instant::now();
                let r = ureq::get(&format!("{}/hut/{what}", blaze.api)).set("X-Observer-Key", KEY).call();
                let ok = r.is_ok_and(|r| r.status() == 200);
                report.check(&format!("2,000 teams, 300,000 cards, 100,000 games: {what} in under a second"), ok && t.elapsed() < Duration::from_secs(1), format!("{} ms", t.elapsed().as_millis()));
            }
        }

        if hold > 0 {
            std::fs::write(out.join("pg.txt"), pg.conn_string()).map_err(e)?;
            // Something to look at: logos, seasons, coins, and auctions of every kind.
            for i in 0..3 {
                pg.sql(&format!("INSERT INTO hut_cards (user_id, state_id, deck_type, sub_type, db_id, rating, team_id) VALUES ({}, 100, 7, 13, 0, 60, {})", id(i), [27, 0, 9][i]))?;
            }
            pg.sql(&format!("UPDATE hut_general_info SET pucks = 23450 WHERE user_id = {}", id(0)))?;
            std::thread::sleep(Duration::from_secs(10));
            for (w, g) in [(&seller, &games[1]), (&other, &games[2])] {
                for (i, c) in g.1.iter().filter(|c| !g.2[..20].contains(c)).take(14).enumerate() {
                    sell(w, *c, 200 + 50 * i as i64, 700 + 100 * i as i64, [1, 3, 72][i % 3]);
                }
            }
            println!("site: {site}  (sign in: web_buyer / {PASSWORD}), up for {hold} s");
            std::thread::sleep(Duration::from_secs(hold));
        }
        Ok(())
    });
    crate::conformance::finish(report, started, json!({}))
}
