//! A card put up for auction or quick sold from the website (web.rs has the rest). A listing is what the game's My Collection, Trade Pile
//! and listing screens do in three steps, in one transaction. The game's screens hold the rules (hut-config.yml's Values, the pile's size, no card in use);
//! here the server does, as a page can send anything.

use serde_json::json;

use super::web::{no, Told, NO_TEAM};
use super::{col, trade, Hut, R};
use crate::args;
use crate::log::log_info;

/// The most cards the game's Trade Pile holds (guest sub_82FA0CB0 drops the rest).
pub const TRADE_PILE: i64 = 30;
/// The listing screen's times: 1 hour to 3 days.
const HOURS: [i64; 7] = [1, 3, 6, 12, 24, 48, 72];

/// hut-config.yml's price slots: (the step, the lowest starting price, the lowest Buy Now, the highest price).
fn prices(hut: &Hut) -> (i32, i32, i32, i32) {
    let v = |slot: usize, unset: i32| hut.files.values.get(slot).copied().filter(|v| *v > 0).unwrap_or(unset);
    (v(52, 50), v(54, 200), v(56, 250), v(55, 100_000).min(v(57, 100_000)))
}

/// Why the player's card cannot be listed (or, not `listing`, quick sold) now; None: it can.
async fn held_back(c: &impl crate::db::Q, user: i64, card: i64, listing: bool) -> R<Option<&'static str>> {
    let r = c.rows("SELECT h.state_id, h.sub_type, EXISTS (SELECT 1 FROM hut_squad_info s WHERE s.user_id = h.user_id AND s.active \
            AND (h.card_id = ANY(s.players[1:20]) OR s.manager = h.card_id)) AS dressed, \
            (SELECT COUNT(*) FROM hut_cards x WHERE x.user_id = h.user_id AND x.deck_type = 5 AND x.card_id <> h.card_id) AS pile \
        FROM hut_cards h WHERE h.card_id = $1::bigint AND h.user_id = $2::bigint", args![card, user]).await?;
    let Some(r) = r.first() else { return Ok(Some("This card isn't yours any more.")) };
    let (state, sub) = (col::<i16>(r, "state_id"), col::<i16>(r, "sub_type"));
    Ok(if state == 4 {
        Some("This card is up for trade already.")
    } else if super::TROPHY_TYPES.iter().any(|t| t.0 == sub) {
        Some("Trophies can't be sold.")
    } else if r.get::<_, bool>("dressed") {
        Some("This card is in your lineup. Take it out first.")
    } else if (100..=104).contains(&state) {
        Some("Your team is using this card. Pick another one in the game first.")
    } else if listing && r.get::<_, i64>("pile") >= TRADE_PILE {
        Some("Your Trade Pile is full. Clear it first.")
    } else {
        None
    })
}

/// Takes a card that is being sold off its club's scratches (places 21 and up), as the game does before it sells one.
async fn leave_scratches(c: &impl crate::db::Q, user: i64, card: i64) -> R<()> {
    c.rows(&format!("UPDATE hut_squad_info SET players = array_replace(players, $1::bigint, 0), site_rev = {} WHERE user_id = $2::bigint AND $1::bigint = ANY(players[21:]) RETURNING 1", super::web_lineup::SITE_REV),
        args![card, user]).await?;
    Ok(())
}

/// What the game pays for a quick sale of the card (card_house.rs discard_card).
fn quick_price(c: &blaze_proto::types::CardData) -> i32 {
    if super::is_free_card(c) { 0 } else { (c.discard_price as i32).max(0) }
}

/// The price a card may be listed at, what it goes for (the game's Auction Assistant), and its quick sale.
pub async fn quote(hut: &Hut, user: i64, card: i64) -> R<Told> {
    let (c, _) = hut.card_of(card, user).await?;
    let (step, low, low_buy, high) = prices(hut);
    let why = held_back(hut.db.as_ref(), user, card, true).await?;
    let quick_why = if why.is_some() { held_back(hut.db.as_ref(), user, card, false).await? } else { None };
    let market = hut.auction_history(&[c.card_db_id as i32]).await?;
    let m = market.first();
    Ok(Ok(json!({"why": why, "quick": quick_price(&c), "quick_why": quick_why, "step": step, "min": low, "min_buy": low_buy, "max": trade::price_ceiling(&c).min(high) / step * step, "hours": HOURS,
        "average": m.map_or(0, |m| m.average_price), "last": m.map_or(0, |m| m.last_price), "up": m.map_or(0, |m| m.available), "cheapest": m.map_or(0, |m| m.buy_low)})))
}

/// Lists the card. The same listing sent twice is answered twice, and made once.
pub async fn sell(hut: &Hut, user: i64, card: i64, start: i32, buy: i32, hours: i64) -> R<Told> {
    // An auction of it that ran out is over first.
    hut.settle_expired_trades().await;
    let (step, low, low_buy, high) = prices(hut);
    if !HOURS.contains(&hours) {
        return no("Pick how long the auction lasts.");
    }
    if start < low || buy < low_buy || start % step != 0 || buy % step != 0 {
        return no(&format!("Prices go up in steps of {step}. The starting price is {low} or more, Buy Now {low_buy} or more."));
    }
    if buy < start {
        return no("Buy Now can't be lower than the starting price.");
    }
    let name = hut.db.rows("SELECT k.name FROM known_users k JOIN hut_gamer_info g ON g.user_id = k.blaze_id WHERE k.blaze_id = $1::bigint", args![user]).await?;
    let Some(name) = name.first().and_then(|r| r.get::<_, Option<String>>(0)) else { return no(NO_TEAM) };

    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    // One listing of a club at a time, so that two cannot take the pile's last place; then the card, against the game's own
    // (not one up for trade: a sale of it holds the card and waits for the club, and the two would wait for each other).
    tx.query("SELECT 1 FROM hut_general_info WHERE user_id = $1 FOR UPDATE", &[&user]).await?;
    let from = tx.query("SELECT deck_type FROM hut_cards WHERE card_id = $1 AND user_id = $2 AND state_id <> 4 FOR UPDATE", &[&card, &user]).await?;
    let same = tx.query("SELECT trade_id FROM hut_trade_info WHERE card_id = $1 AND user_id = $2 AND trade_state = 1 AND starting_price = $3 AND buy_out_price = $4 \
        AND duration_seconds >= $5", &[&card, &user, &start, &buy, &((hours * 3600) as i32)]).await?;
    if let Some(t) = same.first() {
        return Ok(Ok(json!({"id": t.get::<_, i64>(0)})));
    }
    if let Some(why) = held_back(&tx, user, card, true).await? {
        return no(why);
    }
    let most = trade::price_ceiling(&hut.card_of(card, user).await?.0).min(high);
    if buy > most {
        return no(&format!("This card can cost {} coins at most.", most / step * step));
    }
    leave_scratches(&tx, user, card).await?;
    tx.execute("UPDATE hut_cards SET deck_type = 5 WHERE card_id = $1", &[&card]).await?;
    let q = blaze_proto::types::ISStartRequest { card_id: card, reserve: start, credits: buy, period: (hours * 3600) as i32, ..Default::default() };
    let id = hut.insert_trade_on(&tx, &q, user, &name).await?;
    hut.increment_version_on(&tx, user, super::store::Version::Escrow).await?;
    if from.first().is_some_and(|r| r.get::<_, i32>(0) == 6) {
        hut.increment_version_on(&tx, user, super::store::Version::Unassigned).await?;
    }
    tx.commit().await?;
    log_info!("HutWeb", "{user} listed card {card} at {start}/{buy} for {hours} h on the website (trade {id})");
    Ok(Ok(json!({"id": id})))
}

/// Quick sells the card for `price`, the one the page showed: the game's own price for it. The card goes and the coins come in one
/// transaction, so a card is paid for once however often and from wherever it is asked.
pub async fn quick(hut: &Hut, user: i64, card: i64, price: i32) -> R<Told> {
    // An auction of it that ran out is over first.
    hut.settle_expired_trades().await;
    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    // The locks of `sell`, in its order.
    tx.query("SELECT 1 FROM hut_general_info WHERE user_id = $1 FOR UPDATE", &[&user]).await?;
    let row = tx.query("SELECT * FROM hut_cards WHERE card_id = $1 AND user_id = $2 AND state_id <> 4 FOR UPDATE", &[&card, &user]).await?;
    if let Some(why) = held_back(&tx, user, card, false).await? {
        return no(why);
    }
    let Some(row) = row.first() else { return no("This card isn't yours any more.") };
    let from = match col::<i32>(row, "deck_type") {
        5 => Some(super::store::Version::Escrow),
        6 => Some(super::store::Version::Unassigned),
        7 => None,
        _ => return no("Look at this card in the game first."),
    };
    let coins = quick_price(&hut.card(row));
    if coins != price {
        return no("This card's quick sell price has changed. Look at it again.");
    }
    leave_scratches(&tx, user, card).await?;
    tx.execute("DELETE FROM hut_cards WHERE card_id = $1", &[&card]).await?;
    if coins > 0 {
        hut.deposit_on(&tx, user, coins).await?;
    }
    if let Some(deck) = from {
        hut.increment_version_on(&tx, user, deck).await?;
    }
    tx.commit().await?;
    log_info!("HutWeb", "{user} quick sold card {card} for {coins} on the website");
    Ok(Ok(json!({"coins": coins})))
}
