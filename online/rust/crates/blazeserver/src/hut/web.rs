//! What a player signed in to the website does with their own club (`POST /<id>/hut/...`, asked for by the match server's
//! hut_site.rs, which knows who is signed in): coins, bids, buy-outs and packs. Every coin and card moves through the calls the
//! game's own requests use (trade.rs insert_offer, packs.rs), in their transactions: there is one balance, one New Items and
//! one auction house. A request may come twice (a lost answer, a double click): a bid that already stands and an
//! order already opened are answered again, never charged again.
//!
//! What could go wrong, each checked by `rinkside-blaze-harness hutsite`: two buyers at once, a buyer without the coins, one's own listing, a price
//! that changed since the page showed it, a bid under the start or over the ceiling, coins going twice for one order,
//! a pack opened here and in the game at once, New Items past what the game can hold, the free starter pack, no club.

use blaze_proto::types::ISOfferTradeRequest;
use serde_json::{json, Value as Json};

use super::packs::Turn;
use super::site::{card, CARDS, NAME};
use super::{col, Hut, HutError, ERR_CARD_MISMATCH, ERR_NOT_ENOUGH_CREDITS, ERR_TRADE_CLOSED, ERR_TRADE_MISMATCH, ERR_TRADE_YOUR_CARD, R};
use crate::args;
use crate::db::arr;
use crate::log::{log_info, log_warn};

/// The most cards the game's New Items holds (guest sub_82FA0CB0 drops the rest).
const NEW_ITEMS: i64 = 40;
/// hut-config.yml's Values: the Consumables pile's size.
const PILE_SLOT: usize = 103;
/// How much a bid is over the one before.
const BID_STEP_SLOT: usize = 76;

/// What the player is told: Ok, or why not (409).
pub type Told = Result<Json, String>;

pub fn no<T>(why: &str) -> R<Result<T, String>> {
    Ok(Err(why.into()))
}

pub const NO_TEAM: &str = "Make your team in the game's Hockey Ultimate Team first.";

/// The club's name, coins, New Items and standing or beaten bids; `{"club": false}` for a player without one.
pub async fn me(hut: &Hut, user: i64) -> R<Json> {
    hut.settle_expired_trades().await;
    let bids = format!("SELECT DISTINCT ON (t.trade_id) t.trade_id, o.offer_state, o.credits FROM hut_offer_info o \
        JOIN hut_trade_info t ON t.trade_id = o.trade_id AND t.trade_state = 1 WHERE o.user_id = $1::bigint AND cardinality(o.card_ids) = 0 \
        AND o.offer_state IN (5, 7) ORDER BY t.trade_id, o.offer_id DESC");
    let listed = "SELECT trade_id FROM hut_trade_info WHERE user_id = $1::bigint AND trade_state = 1";
    let new = format!("SELECT COUNT(*) FROM hut_cards WHERE user_id = $1::bigint AND deck_type = 6 AND state_id <> 4 AND {CARDS}");
    let (general, starter, u) = (hut.general_info(user).await?, hut.has_player_cards(user).await?, user.to_string());
    let Some(general) = general.filter(|_| starter) else { return Ok(json!({"club": false})) };
    let a = [u.as_str()];
    let (bids, listed, new) = tokio::try_join!(hut.db.rows(&bids, &a), hut.db.rows(listed, &a), hut.db.rows(&new, &a))?;
    let named = super::web_team::named(hut, user).await?;
    Ok(json!({"club": true, "team": named[0], "abbr": named[1], "logo": named[2], "coins": general.credits, "new_items": new[0].get::<_, i64>(0), "new_items_max": NEW_ITEMS, "bid_step": hut.files.values.get(BID_STEP_SLOT).copied().unwrap_or(1).max(1),
        "listed": listed.iter().map(|r| r.get::<_, i64>(0)).collect::<Vec<_>>(),
        "bids": bids.iter().map(|r| json!({"id": r.get::<_, i64>("trade_id"), "bid": col::<i32>(r, "credits"), "leading": col::<i32>(r, "offer_state") == 7}))
            .collect::<Vec<_>>()}))
}

/// A bid of `credits`, or with `buy` the buy-out at the price the page showed.
pub async fn bid(hut: &Hut, user: i64, trade: i64, credits: i32, buy: bool) -> R<Told> {
    if !hut.has_player_cards(user).await? {
        return no(NO_TEAM);
    }
    // The listing's prices never change, and insert_offer looks at the bids again under the trade's lock.
    let t = hut.db.rows("SELECT starting_price, highest_bid, buy_out_price, trade_state FROM hut_trade_info WHERE trade_id = $1::bigint", args![trade]).await?;
    let Some(t) = t.first() else { return no("This auction is over.") };
    let (start, high, out): (i32, i32, i32) = (col(t, "starting_price"), col(t, "highest_bid"), col(t, "buy_out_price"));
    if buy && (out <= 0 || credits != out) {
        return no("The Buy Now price has changed.");
    }
    let step = hut.files.values.get(BID_STEP_SLOT).copied().unwrap_or(1).max(1);
    // The buy-out is the most this card costs.
    let credits = if out > 0 { credits.min(out) } else { credits };
    if let Some(done) = landed(hut, user, trade, credits).await? {
        return Ok(Ok(done));
    }
    if col::<i32>(t, "trade_state") != 1 {
        return no("This auction is over.");
    }
    if credits < start.max(1) {
        return no(&format!("The lowest bid is {} coins.", start.max(1)));
    }
    if !buy && high > 0 && credits < high + step && credits != out {
        return no(&format!("The bid is at {high} coins now. Bid {} or more.", high + step));
    }
    let q = ISOfferTradeRequest { trade_id: trade, credits, ..Default::default() };
    let failed = match hut.insert_offer(&q, user).await {
        Ok(_) => None,
        Err(HutError::Code(c)) => Some(match c {
            ERR_NOT_ENOUGH_CREDITS => "You don't have enough coins.",
            ERR_TRADE_CLOSED => "This auction is over.",
            ERR_TRADE_YOUR_CARD => "This is your own auction.",
            ERR_CARD_MISMATCH => "That is more than this card can cost.",
            ERR_TRADE_MISMATCH => "Someone just bid as much. Bid more than that.",
            _ => "The auction house refused it.",
        }),
        // It may have failed after its commit (the versions, the watch list): only the offers tell.
        Err(HutError::Other(e)) => {
            log_warn!("HutWeb", "{user} bidding {credits} on trade {trade}: {e}");
            Some("The auction house is busy. Try again.")
        }
    };
    if let Some(done) = landed(hut, user, trade, credits).await? {
        log_info!("HutWeb", "{user} {} trade {trade} for {credits} on the website", if done["bought"] == true { "bought" } else { "bid on" });
        return Ok(Ok(done));
    }
    no(failed.unwrap_or("Someone outbid you right away."))
}

/// The player's bid of `credits` that stands on the trade or won it.
async fn landed(hut: &Hut, user: i64, trade: i64, credits: i32) -> R<Option<Json>> {
    let r = hut.db.rows("SELECT offer_state FROM hut_offer_info WHERE trade_id = $1::bigint AND user_id = $2::bigint AND credits = $3::int \
        AND cardinality(card_ids) = 0 AND offer_state IN (2, 7) ORDER BY offer_id DESC LIMIT 1", args![trade, user, credits]).await?;
    Ok(r.first().map(|r| json!({"bought": col::<i32>(r, "offer_state") == 2, "credits": credits})))
}

/// The store's shelf, as the game's store shows it.
pub fn packs(hut: &Hut) -> Json {
    json!({"packs": hut.files.packs.iter().filter(|p| p.state != 0).map(|p| json!({"id": p.pack_store_id, "name": p.name,
        "about": p.description, "cost": if hut.eco.sandbox() { 0 } else { p.coin_cost }, "art": p.art_id, "cards": p.size()})).collect::<Vec<_>>()})
}

/// Opens a pack of the shelf at the price the page showed. `order`: the page's own id for this click, sent again until it is
/// answered; an order opens one pack.
pub async fn open(hut: &Hut, user: i64, pack: i64, cost: i64, order: &str) -> R<Told> {
    let Some(p) = hut.files.packs.iter().find(|p| p.state != 0 && p.pack_store_id == pack) else { return no("The store doesn't have this pack.") };
    // The club's free starter pack comes first, in the game.
    if !hut.has_player_cards(user).await? {
        return no(NO_TEAM);
    }
    if cost != if hut.eco.sandbox() { 0 } else { p.coin_cost } {
        return no("This pack's price has changed. Reload the page.");
    }
    let ids: Vec<i64> = {
        let mut c = hut.db.checkout().await?;
        let tx = c.transaction().await?;
        match hut.pack_turn(&tx, user, Some(order)).await? {
            Turn::Opened(ids) => ids,
            Turn::Busy => return no("You just opened a pack. Wait a moment, then try again."),
            Turn::Open => {
                let new = tx.query_one("SELECT COUNT(*) FROM hut_cards WHERE user_id = $1 AND deck_type = 6 AND state_id <> 4", &[&user]).await?;
                if new.get::<_, i64>(0) + p.size() > NEW_ITEMS {
                    return no("New Items is too full for this pack. Send your new cards to your collection first.");
                }
                let Some((cards, ..)) = hut.open_pack_on(&tx, p, user).await? else { return no("You don't have enough coins.") };
                let ids: Vec<i64> = cards.iter().map(|c| c.card_id).collect();
                tx.execute("UPDATE hut_pack_opens SET card_ids = $3 WHERE user_id = $1 AND order_id = $2", &[&user, &order, &ids]).await?;
                tx.commit().await?;
                log_info!("HutWeb", "{user} opened a {} on the website", p.name);
                ids
            }
        }
    };
    let rows = hut.db.rows(&format!("SELECT h.db_id, h.sub_type, h.rating, h.rare_flag, h.team_id, {NAME} AS name, \
            EXISTS (SELECT 1 FROM hut_cards x WHERE x.user_id = h.user_id AND x.db_id = h.db_id AND x.deck_type = 7 AND x.card_id <> h.card_id) AS held \
        FROM hut_cards h LEFT JOIN fcc_playercards f ON f.carddbid = h.db_id AND h.sub_type <= 5 \
        WHERE h.user_id = $1::bigint AND h.card_id = ANY($2::bigint[]) ORDER BY h.card_id"), args![user, arr(&ids)]).await?;
    Ok(Ok(json!({"cards": rows.iter().map(card).collect::<Vec<_>>(), "held": rows.iter().map(|r| r.get::<_, bool>("held")).collect::<Vec<_>>()})))
}

/// New Items, or one `card` of New Items or the Trade Pile, into the collection, as the game's "send to collection" does one by
/// one: a card the collection has already stays (the player sells or trades it), and so does a consumable past the pile's size.
pub async fn keep(hut: &Hut, user: i64, card: i64) -> R<Json> {
    let consumables = arr(super::consumable_types().iter().map(|t| t.0).chain([super::CHANGE_TEAM.0]));
    let pile = hut.files.values.get(PILE_SLOT).copied().unwrap_or(0);
    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    // The lock a pack takes: two of these at once would both find a card missing from the collection.
    tx.query("SELECT 1 FROM hut_general_info WHERE user_id = $1 FOR UPDATE", &[&user]).await?;
    let moved = crate::db::Q::rows(&tx, "WITH n AS (SELECT card_id, db_id, sub_type = ANY($2::int[]) AS consumable, \
            row_number() OVER (PARTITION BY db_id ORDER BY card_id) AS copy, \
            row_number() OVER (PARTITION BY sub_type = ANY($2::int[]) ORDER BY card_id) AS place \
            FROM hut_cards WHERE user_id = $1::bigint AND state_id <> 4 AND CASE WHEN $4::bigint = 0 THEN deck_type = 6 ELSE card_id = $4::bigint AND deck_type IN (5, 6) END) \
        UPDATE hut_cards h SET deck_type = 7, state_id = 1 FROM n WHERE h.card_id = n.card_id AND h.user_id = $1::bigint AND h.deck_type IN (5, 6) AND h.state_id <> 4 \
        AND CASE WHEN n.consumable THEN n.place + (SELECT COUNT(*) FROM hut_cards x WHERE x.user_id = $1::bigint AND x.deck_type = 7 \
                AND x.sub_type = ANY($2::int[])) <= $3::bigint \
            ELSE n.copy = 1 AND NOT EXISTS (SELECT 1 FROM hut_cards x WHERE x.user_id = $1::bigint AND x.deck_type = 7 AND x.db_id = n.db_id) END \
        RETURNING 1", args![user, consumables, pile, card]).await?.len();
    if moved > 0 {
        hut.increment_version_on(&tx, user, super::store::Version::Unassigned).await?;
        if card != 0 {
            hut.increment_version_on(&tx, user, super::store::Version::Escrow).await?;
        }
    }
    tx.commit().await?;
    Ok(json!({"moved": moved}))
}
