//! What the website's HUT page shows (`GET /<id>/hut/...`, asked for by the match server's hut_site.rs): every
//! club with its online record, one club's lineup and cards, and the open auctions. Coins, bidders
//! and Blaze ids stay out: the page is public. A card goes as its DBID: the page has the card set (names, ratings, pictures)
//! from the card database site, and a player's name and rating are here for a card that site does not have yet.

use std::collections::HashMap;

use serde_json::{json, Value as Json};
use tokio_postgres::Row;

use super::{col, Hut, R};
use crate::args;
use crate::state::Server;

/// The most auctions sent (the ones ending first); `total` counts them all.
const MAX_AUCTIONS: i64 = 2000;

/// Trophies are not cards of the set.
pub const CARDS: &str = "sub_type NOT BETWEEN 145 AND 148";

/// The average rating of a squad `s`'s 20 dressed players (none missing), else NULL.
const LINEUP_RATING: &str = "(SELECT CASE WHEN COUNT(*) = 20 THEN round(AVG(c.rating))::int END FROM unnest(s.players[1:20]) p \
    JOIN hut_cards c ON c.card_id = p AND c.user_id = s.user_id AND c.sub_type <= 5)";

/// A player card's name in the set `f`; NULL for another card.
pub const NAME: &str = "NULLIF(concat_ws(' ', f.firstname, f.lastname), '')";

/// `[DBID, sub type, rating, rare, team, name]`.
pub fn card(r: &Row) -> Vec<Json> {
    vec![json!(col::<i32>(r, "db_id")), json!(col::<i16>(r, "sub_type")), json!(col::<i16>(r, "rating")),
        json!((col::<i16>(r, "rare_flag") != 0) as u8), json!(col::<i32>(r, "team_id")), json!(r.get::<_, Option<String>>("name"))]
}

/// Every club, best online record first (seasons.rs `score`), the ones that never played online last.
pub async fn clubs(srv: &Server, hut: &Hut) -> R<Json> {
    let mut extra: HashMap<i64, Row> = hut.db.rows(&format!("SELECT g.user_id, k.name, k.seen, g.team_abbreviation, \
            COALESCE(i.stats[12], 0) AS cups, b.team_id AS logo, s.lineup, COALESCE(n.cards, 0)::int AS cards, COALESCE(n.gold, 0)::int AS gold \
        FROM hut_gamer_info g LEFT JOIN known_users k ON k.blaze_id = g.user_id LEFT JOIN hut_general_info i ON i.user_id = g.user_id \
        LEFT JOIN (SELECT DISTINCT ON (user_id) user_id, team_id FROM hut_cards WHERE sub_type = 13 ORDER BY user_id, (state_id = 100) DESC, card_id) b \
            ON b.user_id = g.user_id \
        LEFT JOIN (SELECT DISTINCT ON (s.user_id) s.user_id, {LINEUP_RATING} AS lineup FROM hut_squad_info s WHERE s.active ORDER BY s.user_id, s.squad_id) s \
            ON s.user_id = g.user_id \
        LEFT JOIN (SELECT user_id, COUNT(*) AS cards, COUNT(*) FILTER (WHERE sub_type <= 5 AND rating >= 80) AS gold FROM hut_cards \
            WHERE {CARDS} GROUP BY user_id) n ON n.user_id = g.user_id"), &[]).await?
        .into_iter().map(|r| (r.get(0), r)).collect();
    // Two accounts can have had one name: it is the last seen one's, as `club` finds it.
    let mut named: HashMap<String, (i64, i64)> = HashMap::new();
    for (user, r) in &extra {
        let Some(name) = r.get::<_, Option<String>>("name") else { continue };
        let at = (col::<i64>(r, "seen"), *user);
        named.entry(name.to_lowercase()).and_modify(|x| *x = at.max(*x)).or_insert(at);
    }
    let mut all = super::seasons::standings(srv).await;
    // Stable: equal ones keep the game's order.
    all.sort_by(|a, b| b.score().unwrap_or(-1.0).total_cmp(&a.score().unwrap_or(-1.0)));
    let mut clubs = vec![];
    for s in all {
        let Some(r) = extra.remove(&s.user) else { continue };
        let player = r.get::<_, Option<String>>("name").filter(|n| named[&n.to_lowercase()].1 == s.user);
        let mut c = s.json();
        c["player"] = json!(player);
        c["abbr"] = json!(col::<String>(&r, "team_abbreviation"));
        c["cups"] = json!(col::<i32>(&r, "cups"));
        for k in ["logo", "lineup"] {
            c[k] = json!(r.get::<_, Option<i32>>(k));
        }
        for k in ["cards", "gold"] {
            c[k] = json!(col::<i32>(&r, k));
        }
        clubs.push(c);
    }
    Ok(json!({"clubs": clubs}))
}

/// One club's lineup and every card it has: None for a player with no club.
pub async fn club(hut: &Hut, player: &str) -> R<Option<Json>> {
    let rows = hut.db.rows("SELECT k.blaze_id, k.name, g.team_name FROM known_users k JOIN hut_gamer_info g ON g.user_id = k.blaze_id \
        WHERE lower(k.name) = lower($1) ORDER BY k.seen DESC, k.blaze_id DESC LIMIT 1", &[player]).await?;
    let Some(r) = rows.first() else { return Ok(None) };
    let user: i64 = r.get(0);
    let cards = format!("SELECT h.card_id, h.db_id, h.sub_type, h.rating, h.rare_flag, h.team_id, {NAME} AS name, h.state_id, h.deck_type \
        FROM hut_cards h LEFT JOIN fcc_playercards f ON f.carddbid = h.db_id AND h.sub_type <= 5 WHERE h.user_id = $1::bigint AND h.{CARDS} ORDER BY h.card_id");
    let (u, squad) = (user.to_string(), "SELECT squad_name, players[1:20] AS players, players[21:] AS scratches, manager FROM hut_squad_info WHERE user_id = $1::bigint AND active ORDER BY squad_id LIMIT 1");
    let u = [u.as_str()];
    let (cards, squad) = tokio::try_join!(hut.db.rows(&cards, &u), hut.db.rows(squad, &u))?;
    // The lineup's cards by their place in `cards`; a card sold since is left out.
    let at: HashMap<i64, usize> = cards.iter().enumerate().map(|(i, r)| (r.get(0), i)).collect();
    let squad = squad.first().map(|s| json!({
        "name": col::<String>(s, "squad_name"),
        "players": col::<Vec<i64>>(s, "players").iter().filter_map(|c| at.get(c)).collect::<Vec<_>>(),
        "scratches": col::<Vec<i64>>(s, "scratches").iter().filter_map(|c| at.get(c)).collect::<Vec<_>>(),
        "coach": at.get(&col::<i64>(s, "manager")),
    }));
    // After the card: 1 up for trade, 2 not looked at yet in New Items, 3 in the Trade Pile but not listed; then its id.
    let cards: Vec<Json> = cards.iter().map(|r| {
        let mark = if col::<i16>(r, "state_id") == 4 { 1 } else { match col::<i32>(r, "deck_type") { 6 => 2, 5 => 3, _ => 0 } };
        let mut c = card(r);
        c.push(json!(mark));
        c.push(json!(r.get::<_, i64>("card_id")));
        Json::Array(c)
    }).collect();
    Ok(Some(json!({"player": r.get::<_, String>("name"), "team": col::<String>(r, "team_name"), "squad": squad, "cards": cards})))
}

/// The most games sent of one player, the newest ones.
const MAX_GAMES: i64 = 500;

/// A player's online games, newest first: None for a player with no club. Cup games and games against friends are here
/// too, which the online record leaves out. Who won is the score's, but a player who left early lost to the one who stayed
/// (the reports' own win and loss flags only say who was home); a tie nobody left alone was never finished ("").
pub async fn club_games(hut: &Hut, player: &str) -> R<Option<Json>> {
    let rows = hut.db.rows("SELECT k.blaze_id, k.name FROM known_users k JOIN hut_gamer_info g ON g.user_id = k.blaze_id \
        WHERE lower(k.name) = lower($1) ORDER BY k.seen DESC, k.blaze_id DESC LIMIT 1", &[player]).await?;
    let Some(r) = rows.first() else { return Ok(None) };
    let (user, name): (i64, String) = (r.get(0), r.get(1));
    // The reports bring these columns: none before the first HUT game.
    let (cols, games) = (hut.db.columns("reports_hut").await?, hut.db.columns("games").await?);
    if !cols.contains("scor") {
        return Ok(Some(json!({"player": name, "games": []})));
    }
    let left = |t: &str| {
        let on: Vec<String> = ["quit", "disc"].iter().filter(|c| cols.contains(**c)).map(|c| format!("COALESCE({t}.{c}, 0) <> 0")).collect();
        if on.is_empty() { "false".to_string() } else { format!("({})", on.join(" OR ")) }
    };
    let overtime = if games.contains("ovrt") { "COALESCE(g.ovrt::text, '0') NOT IN ('0', 'false')" } else { "false" };
    // A club that is gone has the name it played under.
    let team = if cols.contains("tnam") { "COALESCE(NULLIF(i.team_name, ''), a.tnam)" } else { "i.team_name" };
    let rows = hut.db.rows(&format!("SELECT h.scor::int AS gf, a.scor::int AS ga, {} AS i_left, {} AS they_left, {overtime} AS ot, \
            EXTRACT(EPOCH FROM h.created_at::timestamptz)::float8 AS at, k.name AS player, {team} AS team \
        FROM reports_hut h JOIN reports_hut a ON a.game_id = h.game_id AND a.user_id <> h.user_id \
        LEFT JOIN games g ON g.game_id = h.game_id LEFT JOIN known_users k ON k.blaze_id = a.user_id \
        LEFT JOIN hut_gamer_info i ON i.user_id = a.user_id \
        WHERE h.user_id = $1::bigint::numeric AND h.scor IS NOT NULL AND a.scor IS NOT NULL ORDER BY h.created_at DESC, h.game_id DESC LIMIT $2::bigint",
        left("h"), left("a")), args![user, MAX_GAMES]).await?;
    let list: Vec<Json> = rows.iter().map(|r| {
        let (gf, ga, me, they, ot) = (r.get::<_, i32>("gf"), r.get::<_, i32>("ga"), r.get::<_, bool>("i_left"), r.get::<_, bool>("they_left"), r.get::<_, bool>("ot"));
        let (result, left) = match (me, they) {
            (true, false) => ("l", "player"),
            (false, true) => ("w", "opponent"),
            _ => (if gf > ga { "w" } else if gf == ga { "" } else if ot { "otl" } else { "l" }, ""),
        };
        json!({"result": result, "gf": gf, "ga": ga, "overtime": ot, "left": left, "created": r.get::<_, f64>("at"),
            "opponent": {"player": r.get::<_, Option<String>>("player"), "team": r.get::<_, Option<String>>("team")}})
    }).collect();
    Ok(Some(json!({"player": name, "games": list})))
}

/// The newest finished online games between two players. One dropped before a goal decided it has no winner, and is left out.
pub async fn games(hut: &Hut) -> R<Json> {
    // The reports bring these columns: none before the first HUT game.
    let cols = hut.db.columns("reports_hut").await?;
    if !["scor", "home"].iter().all(|c| cols.contains(*c)) {
        return Ok(json!({"games": []}));
    }
    let overtime = if hut.db.columns("games").await?.contains("ovrt") { "COALESCE(g.ovrt::text, '0') NOT IN ('0', 'false')" } else { "false" };
    let rows = hut.db.rows(&format!("SELECT h.scor::int AS hs, a.scor::int AS vs, EXTRACT(EPOCH FROM h.created_at::timestamptz)::float8 AS at, \
            {overtime} AS ot, hk.name AS hp, ak.name AS ap, hg.team_name AS ht, ag.team_name AS at_team \
        FROM reports_hut h JOIN reports_hut a ON a.game_id = h.game_id AND a.user_id <> h.user_id AND a.home::text IN ('0', 'false') \
        LEFT JOIN games g ON g.game_id = h.game_id LEFT JOIN known_users hk ON hk.blaze_id = h.user_id LEFT JOIN known_users ak ON ak.blaze_id = a.user_id \
        LEFT JOIN hut_gamer_info hg ON hg.user_id = h.user_id LEFT JOIN hut_gamer_info ag ON ag.user_id = a.user_id \
        WHERE h.home::text IN ('1', 'true') AND h.scor <> a.scor ORDER BY h.created_at DESC LIMIT 25"), &[]).await?;
    let side = |r: &Row, team: &str, player: &str| json!({"team": r.get::<_, Option<String>>(team), "player": r.get::<_, Option<String>>(player)});
    Ok(json!({"games": rows.iter().map(|r| json!({"home": side(r, "ht", "hp"), "away": side(r, "at_team", "ap"), "home_score": r.get::<_, i32>("hs"),
        "away_score": r.get::<_, i32>("vs"), "overtime": r.get::<_, bool>("ot"), "created": r.get::<_, f64>("at")})).collect::<Vec<_>>()}))
}

/// The open auctions, those ending first first. Those whose time ran out are settled first, as for a search in the game: somebody
/// who won one here has the card at once.
pub async fn auctions(hut: &Hut) -> R<Json> {
    hut.settle_expired_trades().await;
    let rows = hut.db.rows(&format!("SELECT t.trade_id, h.db_id, h.sub_type, h.rating, h.rare_flag, h.team_id, {NAME} AS name, \
            COALESCE(k.name, t.seller_name) AS seller, t.starting_price, t.highest_bid, t.buy_out_price, t.created_at_seconds + t.duration_seconds AS ends, \
            (SELECT COUNT(*) FROM hut_offer_info o WHERE o.trade_id = t.trade_id AND cardinality(o.card_ids) = 0)::int AS bids, COUNT(*) OVER () AS total \
        FROM hut_trade_info t JOIN hut_cards h ON h.card_id = t.card_id LEFT JOIN known_users k ON k.blaze_id = t.user_id \
        LEFT JOIN fcc_playercards f ON f.carddbid = h.db_id AND h.sub_type <= 5 \
        WHERE t.trade_state = 1 AND t.created_at_seconds + t.duration_seconds > EXTRACT(EPOCH FROM NOW()) \
        ORDER BY ends, t.trade_id LIMIT $1::bigint"), args![MAX_AUCTIONS]).await?;
    let list: Vec<Json> = rows.iter().map(|r| json!({"id": r.get::<_, i64>("trade_id"), "card": card(r), "seller": col::<String>(r, "seller"),
        "start": col::<i32>(r, "starting_price"), "bid": col::<i32>(r, "highest_bid"), "buy": col::<i32>(r, "buy_out_price"),
        "bids": col::<i32>(r, "bids"), "ends": col::<i64>(r, "ends")})).collect();
    Ok(json!({"total": rows.first().map_or(0, |r| r.get::<_, i64>("total")), "auctions": list}))
}
