//! `hutlineup --match <rinkside-match>`: the lineup changed on the website and in the game, by one player with both open.
//!
//! What could fail: the game loading another squad than the page shows, a line naming an emptied place, a player twice or a goalie
//! at left wing, a listed or somebody else's card dressed, a request done twice, two changes at once losing one, the game's older squad
//! saved over the website's (or the website's over the game's), a card sold and dressed at the same moment, a coach's boosts left behind.

use std::time::Duration;

use blaze_proto::tdf::Struct;
use serde_json::{json, Value as Json};

use crate::client::Client;
use crate::conformance::Report;
use crate::hutchecks::{ch, squad_save};
use crate::hutsite::{at_once, Web};
use crate::pg::Pg;

const COACH: i64 = 7;

fn ints(j: &Json) -> Vec<i64> {
    j.as_array().map(|a| a.iter().filter_map(Json::as_i64).collect()).unwrap_or_default()
}

/// The squad as the game reads it when its My Team opens: places (30), lines, coach.
fn in_game(c: &mut Client, user: i64) -> Result<(Vec<i64>, Vec<i64>, i64), String> {
    let r = ch(c, "squadLoadActive", Struct::new().with("TUID", user))?;
    let s = r.body.strukt("SQAD").cloned().ok_or("no SQAD")?;
    let list = |k: &str| s.list(k).unwrap_or(&[]).to_vec();
    let mut places: Vec<i64> = list("PLRS").iter().filter_map(|c| c.as_struct()).map(|c| c.int("CID").unwrap_or(0) as i64).collect();
    places.truncate(30);
    let coach = s.strukt("MNGR").and_then(|m| m.int("CID")).unwrap_or(0) as i64;
    Ok((places, list("LINE").iter().filter_map(|v| v.as_int()).map(|v| v as i64).collect(), coach))
}

pub fn lineup(report: &Report, pg: &Pg, web: &Web, nobody: &Web, game: &mut Client, user: i64, stranger: i64) -> Result<(), String> {
    let n = |q: &str| pg.sql(q).ok().and_then(|s| s.trim().parse::<i64>().ok()).unwrap_or(-1);
    // The site takes 20 actions in 10 s from a player.
    let rest = || std::thread::sleep(Duration::from_millis(10_200));
    let error = |r: &(u16, Json)| r.1["error"].as_str().unwrap_or("").to_string();
    // A club of 8 of each position, three goalies and two coaches, with nobody in the squad.
    pg.sql(&format!("DELETE FROM hut_cards WHERE user_id = {user} AND sub_type <= 5 AND state_id <> 4;
        INSERT INTO hut_cards (user_id, attributes, state_id, db_id, rating, sub_type, team_id, deck_type, salary_cap, uses_remaining, injury_games, rare_flag)
            SELECT {user}, '{{80,80,80,80,80}}', 1, carddbid, rating, fieldpos, teamid, 7, 100, 10, 0, 0 FROM (SELECT *, row_number() OVER (PARTITION BY fieldpos ORDER BY rating DESC, carddbid) AS k
                FROM fcc_playercards WHERE carddbid < 16777216 AND fieldpos BETWEEN 0 AND 5) f WHERE k <= CASE WHEN fieldpos = 5 THEN 3 ELSE 8 END;
        INSERT INTO hut_cards (user_id, state_id, db_id, rating, sub_type, deck_type, uses_remaining) SELECT {user}, 1, carddbid, 80, {COACH}, 7, 10 FROM fcc_headcoachcards ORDER BY amount DESC LIMIT 2;
        UPDATE hut_squad_info SET players = array_fill(0::bigint, ARRAY[31]), lines = '{{}}', manager = 0 WHERE user_id = {user}"))?;
    let saved = || pg.sql(&format!("SELECT array_to_json(players[1:30])::text || '|' || array_to_json(lines)::text || '|' || manager FROM hut_squad_info WHERE user_id = {user} AND active"))
        .unwrap_or_default().trim().to_string();
    let state = || web.post("lineup", json!({})).1;
    let version = |s: &Json| s["v"].as_str().unwrap_or("").to_string();
    let dress = |s: &Json, body: Json| {
        let mut b = body;
        b["v"] = s["v"].clone();
        web.post("dress", b)
    };
    let as_saved = |s: &Json| saved() == format!("{}|{}|{}", s["places"], s["lines"], s["coach"]);
    let who = |s: &Json, line: usize| usize::try_from(ints(&s["lines"])[line]).map_or(0, |i| ints(&s["places"])[i]);

    rest();
    let r = nobody.post("lineup", json!({}));
    report.check("lineup: a player without a team is told so", r.0 == 409 && error(&r).contains("team"), format!("{r:?}"));
    let empty = state();
    report.check("lineup: an empty squad is empty places, all cards beside it", ints(&empty["places"]) == [0; 30] && ints(&empty["lines"]) == [-1; 59]
        && empty["cards"].as_array().map(Vec::len) == Some(45), format!("{} {}", empty["places"], empty["cards"].as_array().map_or(0, Vec::len)));
    let kind = |s: &Json, card: i64| s["cards"].as_array().and_then(|c| c.iter().find(|c| c["id"] == card)).and_then(|c| c["sub"].as_i64()).unwrap_or(-1);

    // ---- Equip Best Team ----
    let r = dress(&empty, json!({"op": "best"}));
    let best = r.1.clone();
    let (places, lines) = (ints(&best["places"]), ints(&best["lines"]));
    let kinds: Vec<i64> = places.iter().map(|p| kind(&best, *p)).collect();
    report.check("best: 18 skaters, two goalies in their places, ten reserves, a coach, every line full", r.0 == 200 && kinds[..18].iter().all(|k| (0..=4).contains(k))
        && kinds[18..20] == [5, 5] && kinds.iter().all(|k| *k >= 0) && lines.iter().all(|l| (0..20).contains(l)) && best["coach"].as_i64() > Some(0), format!("{kinds:?} {lines:?}"));
    let even: std::collections::BTreeSet<_> = lines[..18].iter().collect();
    report.check("best: everybody dressed plays on one even-strength line", even.len() == 18, format!("{lines:?}"));
    let (p, l, c) = in_game(game, user)?;
    report.check("best: the game loads the same places, lines and coach", (p, l, json!(c)) == (places.clone(), lines.clone(), best["coach"].clone()) && as_saved(&best), saved());
    let kept = pg.sql(&format!("SELECT chemistry || '/' || star_rating || '/' || rating_off || '/' || rating_def || '/' || rating_gk FROM hut_squad_info WHERE user_id = {user} AND active"))?;
    report.check("best: the chemistry and ratings shown are the ones saved", kept.trim() == format!("{}/{}/{}/{}/{}", best["chemistry"], best["star"], best["offence"], best["defence"], best["goalies"])
        && best["chemistry"].as_i64() > Some(0) && best["star"].as_i64() > Some(50), format!("{} {}", kept.trim(), best["chemistry"]));

    // ---- moves ----
    let r = dress(&best, json!({"op": "swap", "a": 1, "b": 4}));
    let s = r.1.clone();
    report.check("swap: two centres change lines, nobody else moves", r.0 == 200 && who(&s, 1) == who(&best, 4) && who(&s, 4) == who(&best, 1) && s["places"] == best["places"]
        && (0..59).filter(|i| s["lines"][*i] != best["lines"][*i]).count() == 2 && as_saved(&s), format!("{r:?}"));
    let again = dress(&best, json!({"op": "swap", "a": 1, "b": 4}));
    report.check("swap: the same request again (a lost answer) is refused, not undone", again.0 == 409 && as_saved(&s), format!("{again:?}"));
    for (why, body) in [("a goalie on a wing", json!({"op": "swap", "a": 0, "b": 50})), ("a goalie's card on a wing", json!({"op": "put", "slot": 0, "card": places[18]})),
        ("a skater in goal", json!({"op": "put", "slot": 50, "card": places[0]})), ("a place that isn't there", json!({"op": "put", "slot": 400, "card": places[0]})),
        ("no slot at all", json!({"op": "put", "card": places[0]})), ("a reserve on the power play", json!({"op": "put", "slot": 18, "card": places[22]})),
        ("somebody else's card", json!({"op": "put", "slot": 0, "card": stranger})), ("a player as coach", json!({"op": "coach", "card": places[0]})),
        ("an unknown change", json!({"op": "trade"}))] {
        let r = dress(&s, body);
        report.check(&format!("refused with a reason: {why}"), r.0 == 409 && !error(&r).is_empty() && as_saved(&s), format!("{r:?}"));
    }
    rest();
    let reserve = ints(&s["places"]).iter().skip(20).copied().find(|c| kind(&s, *c) <= 4).unwrap_or(0);
    let (out, before) = (who(&s, 0), s["lines"].clone());
    let r = dress(&s, json!({"op": "put", "slot": 0, "card": reserve}));
    let s = r.1.clone();
    report.check("reserve: he and the winger change places, on every line", r.0 == 200 && who(&s, 0) == reserve && ints(&s["places"])[20..].contains(&out) && s["lines"] == before && as_saved(&s), format!("{r:?}"));
    let outside = s["cards"].as_array().and_then(|c| c.iter().find(|c| c["sub"].as_i64() <= Some(4) && !ints(&s["places"]).contains(&c["id"].as_i64().unwrap_or(0))))
        .and_then(|c| c["id"].as_i64()).unwrap_or(0);
    let r = dress(&s, json!({"op": "put", "slot": 3, "card": outside}));
    let left = who(&s, 3);
    let s = r.1.clone();
    report.check("collection: a new player takes the other's place and lines", r.0 == 200 && who(&s, 3) == outside && !ints(&s["places"]).contains(&left) && as_saved(&s), format!("{r:?}"));
    // The same player on another card (a Legacy card of him has his id too).
    let copy = n(&format!("WITH i AS (INSERT INTO hut_cards (user_id, attributes, state_id, db_id, rating, sub_type, team_id, deck_type) SELECT user_id, attributes, 1, (24 << 24) + db_id, 99, sub_type, team_id, 7 \
        FROM hut_cards WHERE card_id = {outside} RETURNING card_id) SELECT card_id FROM i"));
    let r = dress(&s, json!({"op": "put", "slot": 6, "card": copy}));
    report.check("one player on two cards is refused", r.0 == 409 && error(&r).contains("already") && as_saved(&s), format!("{r:?}"));
    let r = dress(&s, json!({"op": "put", "slot": 3, "card": copy}));
    let s = r.1.clone();
    report.check("his other card takes the place of the first", r.0 == 200 && who(&s, 3) == copy && as_saved(&s), format!("{r:?}"));

    // ---- out and in ----
    let (gone, at) = (who(&s, 1), ints(&s["lines"])[1]);
    let r = dress(&s, json!({"op": "remove", "card": gone}));
    let s = r.1.clone();
    let l = ints(&s["lines"]);
    report.check("remove: his place and every line of his are empty", r.0 == 200 && ints(&s["places"])[at as usize] == 0 && !l.contains(&at) && l.iter().any(|x| *x < 0) && as_saved(&s), format!("{l:?}"));
    let (p, gl, _) = in_game(game, user)?;
    report.check("remove: the game loads the hole", p[at as usize] == 0 && gl == l, format!("{p:?} {gl:?}"));
    let r = dress(&s, json!({"op": "put", "slot": 1, "card": gone}));
    let s = r.1.clone();
    report.check("add: he is back in the empty place and on the special teams", r.0 == 200 && who(&s, 1) == gone && ints(&s["lines"]).iter().all(|x| *x >= 0) && as_saved(&s), format!("{r:?}"));
    let r = dress(&s, json!({"op": "reserve", "slot": 29, "card": gone}));
    let s = r.1.clone();
    report.check("bench: a dressed player and the last reserve change places", r.0 == 200 && ints(&s["places"])[29] == gone && who(&s, 1) != gone && as_saved(&s), format!("{r:?}"));

    // ---- the coach ----
    rest();
    let other = s["cards"].as_array().and_then(|c| c.iter().find(|c| c["sub"] == COACH && c["id"] != s["coach"])).and_then(|c| c["id"].as_i64()).unwrap_or(0);
    let r = dress(&s, json!({"op": "coach", "card": other}));
    let s = r.1.clone();
    let trained = ch(game, "viewCards", Struct::new().with("CARD", crate::hutchecks::ids_value(&[who(&s, 0)])))?;
    let trng: Vec<i64> = trained.body.list("CDAT").and_then(|c| c.first()).and_then(|c| c.as_struct()).and_then(|c| c.list("TRNG")).unwrap_or(&[]).iter().filter_map(|v| v.as_int()).map(|v| v as i64).collect();
    report.check("coach: the new one's boosts are the page's and the game's at once", r.0 == 200 && s["coach"] == other && trng == ints(&s["boosts"])[..5] && as_saved(&s), format!("{trng:?} {}", s["boosts"]));

    // ---- both open ----
    let squad = n(&format!("SELECT squad_id FROM hut_squad_info WHERE user_id = {user} AND active"));
    let (gp, gl, _) = in_game(game, user)?;
    let r = dress(&s, json!({"op": "swap", "a": 0, "b": 3}));
    let s = r.1.clone();
    let mut old = gl.clone();
    old.swap(12, 14);
    let g = squad_save(game, squad, "x", 1, &old, &gp)?;
    report.check("both open: the game may not save the squad it read before the website's change", r.0 == 200 && g.error != 0 && as_saved(&s), format!("{} {}", g.error, saved()));
    let (gp, mut gl, _) = in_game(game, user)?;
    gl.swap(12, 14);
    let g = squad_save(game, squad, "x", 1, &gl, &gp)?;
    let now = state();
    report.check("both open: after reading it again the game saves on top of it", g.error == 0 && ints(&now["lines"]) == gl && ints(&now["places"]) == gp, format!("{}", g.error));
    let r = dress(&s, json!({"op": "swap", "a": 0, "b": 3}));
    report.check("both open: a page from before the game's change is refused and can go on from the new one", r.0 == 409 && error(&r).contains("changed") && version(&state()) == version(&now), format!("{r:?}"));

    // ---- at once ----
    rest();
    type Job = Box<dyn FnOnce() -> (u16, Json) + Send>;
    let jobs: Vec<Job> = (0..6).map(|i| { let (w, v) = (web.clone(), now["v"].clone()); Box::new(move || w.post("dress", json!({"op": "swap", "a": 0, "b": 3 + 3 * (i % 3), "v": v}))) as Job }).collect();
    let r = at_once(jobs);
    report.check("at once: of six changes to one squad one is made, the others are told", r.iter().filter(|x| x.0 == 200).count() == 1 && r.iter().filter(|x| x.0 == 409).count() == 5
        && r.iter().find(|x| x.0 == 200).is_some_and(|x| as_saved(&x.1)), format!("{:?}", r.iter().map(|x| x.0).collect::<Vec<_>>()));
    let mut both = vec![];
    for _ in 0..4 {
        let s = state();
        let free = s["cards"].as_array().and_then(|c| c.iter().find(|c| c["sub"].as_i64() <= Some(4) && c["id"] != copy && c["id"] != outside && !ints(&s["places"]).contains(&c["id"].as_i64().unwrap_or(0))))
            .and_then(|c| c["id"].as_i64()).unwrap_or(0);
        let (w1, w2, v) = (web.clone(), web.clone(), s["v"].clone());
        at_once(vec![Box::new(move || w1.post("sell", json!({"card": free, "start": 200, "price": 1000, "hours": 1}))) as Job,
            Box::new(move || w2.post("dress", json!({"op": "put", "slot": 9, "card": free, "v": v})))]);
        let listed = n(&format!("SELECT COUNT(*) FROM hut_cards WHERE card_id = {free} AND state_id = 4"));
        let dressed = n(&format!("SELECT COUNT(*) FROM hut_squad_info WHERE user_id = {user} AND {free} = ANY(players)"));
        both.push(listed + dressed);
    }
    report.check("at once: a card is listed or dressed, never both", both.iter().all(|x| *x == 1), format!("{both:?}"));
    rest();
    let s = state();
    let scratch = ints(&s["places"])[25];
    let (gp, gl, _) = in_game(game, user)?;
    let r = web.post("sell", json!({"card": scratch, "start": 200, "price": 1000, "hours": 1}));
    let g = squad_save(game, squad, "x", 1, &gl, &gp)?;
    report.check("sold on the website: the game's older squad does not bring the card back", r.0 == 200 && g.error != 0 && ints(&state()["places"])[25] == 0, format!("{r:?} {}", g.error));
    Ok(())
}
