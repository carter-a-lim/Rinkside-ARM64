//! The transfer market (C# HutTradeManager). Every change to a trade runs in one transaction that
//! first locks the trade's row (FOR UPDATE, or the UPDATE of its state): an offer, a decision or a
//! settlement is all done or not at all, and two on one trade (from either Blaze slot) take turns.
//! Cards up for trade are in state 4 (ONLINESWAP): only this file changes them.

use blaze_proto::types::*;
use tokio_postgres::Row;

use super::store::Version;
use super::{code, col, other, sub_types, Hut, R, ERR_CARD_ALREADY_OFFERED, ERR_CARD_MISMATCH, ERR_NOT_ENOUGH_CREDITS, ERR_NO_SUCH_TRADE,
    ERR_TRADE_CLOSED, ERR_TRADE_MISMATCH, ERR_TRADE_YOUR_CARD, ERR_UNKNOWN};
use crate::args;
use crate::db::{arr, Tx, Q};
use crate::log::log_error;

const MAX_SEARCH_PAGE: i32 = 100;

/// The most coins a card may be listed, bid or offered for: a ceiling by rating (rares half
/// again), so a junk card cannot carry a second account's coins across. It sits above what packs
/// make such a card worth: a real sale is never refused. Selling cheap is the seller's business.
pub fn price_ceiling(c: &CardData) -> i32 {
    let player = c.card_sub_type_id.0 <= CardSubType::CARDHOUSE_CARD_TYPE_PLAYER_GK.0;
    let high = if player {
        match c.rating { 0..=69 => 1_500, 70..=74 => 3_000, 75..=79 => 7_500, 80..=84 => 25_000, 85..=89 => 60_000, _ => 150_000 }
    } else if c.card_sub_type_id == super::CHANGE_TEAM {
        // The rarest item, and a club wants one team's.
        25_000
    } else {
        5_000
    };
    let high = if c.rare_flag != 0 { high * 3 / 2 } else { high };
    high.max(super::quick_sell_price(c) as i32)
}

/// A trade's columns under names that do not clash with a card's (searches join hut_cards).
const TRADE: &str = "t.trade_id AS t_trade_id, t.user_id AS t_user_id, t.card_id AS t_card_id, t.starting_price AS t_starting_price, \
    t.highest_bid AS t_highest_bid, t.buy_out_price AS t_buy_out_price, t.seller_name AS t_seller_name, t.trade_state AS t_trade_state, \
    GREATEST(0, (t.created_at_seconds + t.duration_seconds) - EXTRACT(EPOCH FROM NOW()))::INT AS expire_time";

type Bumps = Vec<(i64, Version)>;

/// The nationalities the Search screen names (fcc_playercards.nation: Canada, USA, Finland, Norway, Sweden, Russia,
/// Austria, Czech Republic, Germany, Slovakia, Switzerland); the rest are its Rest of the World.
const NATIONS: [i32; 11] = [0, 14, 67, 68, 69, 76, 78, 82, 85, 95, 97];
const REST_OF_THE_WORLD: i32 = 999;

/// What a search asks for: (category, quality), below 1 for any. A quality (the screen's Item Level) is 1 bronze,
/// 2 silver, 3 gold; the categories it offers are from 8. Player and staff searches send them in CAT and LEV;
/// training, healing, contracts and team information the other way round (their screen passes the quality first,
/// and sub_82F91520 and its likes take the first for the category).
fn category_and_quality(q: &ISSearchRequest) -> (i32, i32) {
    let (cat, lev) = (q.category.0, q.level);
    if (1..=3).contains(&cat) || lev > 3 { (lev, cat) } else { (cat, lev) }
}

fn ended(s: TradeState) -> bool {
    s == TradeState::CARDHOUSE_TRADESTATE_CLOSED || s == TradeState::CARDHOUSE_TRADESTATE_EXPIRED
}

impl Hut {
    /// HutHelper.ReadTrade: `card` when the row already holds the listed card. The card is shown with the
    /// reader's coach, not its owner's: it is the same to him before and after the sale.
    async fn read_trade(&self, r: &Row, reader: i64, card: Option<CardData>) -> R<ISTradeInfo> {
        let trade_id: i64 = col(r, "t_trade_id");
        let seller: i64 = col(r, "t_user_id");
        let card_id: i64 = col(r, "t_card_id");
        let bid = self.my_bid_state(trade_id, reader).await?;
        let card = match card {
            Some(c) => c,
            None => self.any_card(card_id, reader).await?,
        };
        let state = TradeState(col(r, "t_trade_state"));
        let glow = (ended(state) && bid == YourBid::CARDHOUSE_YOURBID_HIGHEST) as u8;
        Ok(ISTradeInfo {
            blaze_user_id: seller,
            card_db_id: card.card_db_id,
            card_data: card,
            trade_id,
            user_id: seller,
            your_bid_state: bid,
            card_id,
            starting_price: col(r, "t_starting_price"),
            highest_bid: col(r, "t_highest_bid"),
            buy_out_price: col(r, "t_buy_out_price"),
            seller_name: Some(col(r, "t_seller_name")),
            seller_id: seller,
            trade_state: state,
            seconds_left: if ended(state) { 0 } else { col(r, "expire_time") },
            inbox: glow,
            glow,
            is_watched: self.is_watching(reader, trade_id).await? as u8,
            offer_pending_count: self.active_offers_count(trade_id).await? as i32,
            ..Default::default()
        })
    }

    async fn read_offer(&self, r: &Row, reader: i64) -> R<ISOfferInfo> {
        let ids: Vec<i64> = col(r, "card_ids");
        Ok(ISOfferInfo {
            card_data_list: Some(self.any_cards(&ids, reader).await?),
            card_list: Some(ids),
            credits: col(r, "credits"),
            offer_id: col(r, "offer_id"),
            offer_state: OfferState(col(r, "offer_state")),
            trade_id: col(r, "trade_id"),
            ..Default::default()
        })
    }

    pub async fn search_trades(&self, q: &ISSearchRequest, user: i64) -> R<ISSearchResponse> {
        self.settle_expired_trades().await;
        let mut sql = format!("SELECT {TRADE}, c.*, COUNT(*) OVER() AS total_matches FROM hut_trade_info t \
            INNER JOIN hut_cards c ON t.card_id = c.card_id LEFT JOIN fcc_leagues l ON c.team_id = l.teamid WHERE 1=1");
        let mut a = vec![user.to_string()];
        let mut add = |sql: &mut String, frag: &str, v: String| {
            a.push(v);
            *sql += &frag.replace('#', &format!("${}", a.len()));
        };
        let types = |t: &[CardSubType]| sub_types(t);
        let one = |t: i16| sub_types(&[CardSubType(t)]);
        let by_type = match q.card_type.0 {
            1 => Some(types(&super::PLAYER_TYPES)),
            2 => Some(one(7)),
            3 => Some(types(&super::TEAM_INFORMATION_TYPES)),
            4 => Some(types(&super::training_types())),
            5 => Some(one(201)),
            6 => Some(one(12)),
            // Golden Tickets: there are none here.
            7 => Some(types(&[])),
            8 => Some(types(&super::HEALING_TYPES)),
            -1 => None,
            t => return other(format!("ISSearch card type {t} not implemented")),
        };
        if let Some(t) = by_type {
            add(&mut sql, " AND c.sub_type = ANY(#::smallint[])", t);
        }
        // Formation and field zone (NHL 12's search) are not searched on, nor is the player type (STYL): no card
        // data here has it.
        let (category, quality) = category_and_quality(q);
        if category >= 1 {
            let t = match category {
                8 => one(7),
                12 => one(13),
                13 => one(11),
                15 => types(&super::TRAINING_PLAYER_TYPES),
                16 => types(&super::TRAINING_GOALIE_TYPES),
                17 => types(&super::TRAINING_POSITION_TYPES),
                // The game's search offers captaincy and duration items too; there are none here.
                18 => sub_types(&[CardSubType(79), CardSubType(80)]),
                19 => one(super::CHANGE_TEAM.0),
                22 => one(82),
                26 => one(211),
                27 => one(212),
                28 => one(213),
                29 => one(214),
                c => return other(format!("ISSearch category {c} not implemented")),
            };
            add(&mut sql, " AND c.sub_type = ANY(#::smallint[])", t);
        }
        if quality >= 1 {
            // The quality each card is drawn with: super::grade.
            add(&mut sql, " AND (CASE WHEN c.rating >= 80 OR (c.rating = 0 AND c.rare_flag <> 0) THEN 3 \
                WHEN c.rating >= 70 THEN 2 ELSE 1 END) = #::int", quality.to_string());
        }
        if q.nation == REST_OF_THE_WORLD {
            add(&mut sql, " AND c.db_id IN (SELECT carddbid FROM fcc_playercards WHERE nation <> ALL(#::int[]))", arr(NATIONS));
        } else if q.nation >= 0 {
            add(&mut sql, " AND c.db_id IN (SELECT carddbid FROM fcc_playercards WHERE nation = #::int)", q.nation.to_string());
        }
        match q.special_player_type_parameter {
            SpecialPlayerTypeParameter::STARS_OF_THE_WEEK_PLAYER => sql += " AND (c.db_id >> 28) & 7 = 1",
            SpecialPlayerTypeParameter::LEGENDS_PLAYER => sql += " AND (c.db_id >> 28) & 7 = 2",
            _ => {}
        }
        if q.include_retired == 0 {
            // Retired: a player out of career games; other cards never retire.
            sql += " AND (c.sub_type > 5 OR (c.career_remaining - c.list_stats[1]) > 0)";
        }
        if q.league_id >= 0 {
            add(&mut sql, " AND l.leagueid = #::int", q.league_id.to_string());
        }
        if q.position >= 0 {
            add(&mut sql, " AND c.sub_type = #::int", q.position.to_string());
        }
        if q.team_id >= 0 {
            add(&mut sql, " AND c.team_id = #::int", q.team_id.to_string());
        }
        sql += if q.non_active == 0 { " AND t.trade_state = 1" } else { " AND t.trade_state != 3" };
        sql += if q.my_trades == 0 { " AND t.user_id != $1::bigint" } else { " AND t.user_id = $1::bigint" };
        let price = "(CASE WHEN t.highest_bid > 0 THEN t.highest_bid ELSE t.starting_price END)";
        if q.min_credits > 0 {
            add(&mut sql, &format!(" AND {price} >= #::int"), q.min_credits.to_string());
        }
        if q.max_credits > 0 {
            add(&mut sql, &format!(" AND {price} <= #::int"), q.max_credits.to_string());
        }
        if q.min_buy_price > 0 {
            add(&mut sql, " AND t.buy_out_price >= #::int", q.min_buy_price.to_string());
        }
        if q.max_buy_price > 0 {
            add(&mut sql, " AND t.buy_out_price <= #::int AND t.buy_out_price > 0", q.max_buy_price.to_string());
        }
        // The trade's id too: listings that end in the same second keep their order from page to page.
        sql += " ORDER BY expire_time ASC, t.trade_id ASC";
        // A page at most: each listing costs a few lookups.
        let page = if q.num_retrieve > 0 && q.num_retrieve <= MAX_SEARCH_PAGE { q.num_retrieve } else { MAX_SEARCH_PAGE };
        add(&mut sql, " LIMIT #::int", page.to_string());
        if q.start > 0 {
            add(&mut sql, " OFFSET #::int", q.start.to_string());
        }
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        let rows = self.db.rows(&sql, &a).await?;
        let mut results = Vec::with_capacity(rows.len());
        for r in &rows {
            results.push(self.read_trade(r, user, Some(self.card_for(r, user))).await?);
        }
        let total = rows.first().map(|r| r.get::<_, i64>("total_matches") as i32).unwrap_or(0);
        Ok(ISSearchResponse { search_results: Some(results), total_count: total })
    }

    pub async fn view_trade(&self, q: &ISViewTradeRequest, user: i64) -> R<ISViewTradeResponse> {
        self.settle_expired_trades().await;
        if !(0..=1).contains(&q.remove) {
            return other(format!("ISViewTrade remove {}", q.remove));
        }
        if q.remove == 1 {
            self.delete_trade(q.trade_id, user).await?;
            return Ok(ISViewTradeResponse::default());
        }
        let rows = self.db.rows(&format!("SELECT {TRADE} FROM hut_trade_info t WHERE t.trade_id = $1::bigint"), args![q.trade_id]).await?;
        let Some(r) = rows.first() else { return Ok(ISViewTradeResponse::default()) };
        let info = self.read_trade(r, user, None).await?;
        let Some(g) = self.general_info(user).await? else { return other("no hut_general_info row") };
        Ok(ISViewTradeResponse { credits: g.credits, is_trade_info: info })
    }

    /// Settles the auctions that have run out, each on its own (no timer: searches and views run it).
    pub async fn settle_expired_trades(&self) {
        let expired = match self.db.rows("SELECT trade_id FROM hut_trade_info WHERE trade_state = 1 \
            AND (created_at_seconds + duration_seconds) < EXTRACT(EPOCH FROM NOW())", &[]).await {
            Ok(r) => r.iter().map(|r| r.get::<_, i64>(0)).collect::<Vec<_>>(),
            Err(e) => {
                log_error!("HutTradeManager", "HUT: finding expired trades failed: {e}");
                return;
            }
        };
        for t in expired {
            // Its transaction rolled back: the trade is still active and the next sweep retries it.
            if let Err(e) = self.settle_expired(t).await {
                log_error!("HutTradeManager", "HUT: settling trade {t} failed: {e:?}");
            }
        }
    }

    /// Sold to the highest bid when it reached the starting price; otherwise expired, the card
    /// back to the seller. Every other offer is refunded.
    async fn settle_expired(&self, trade: i64) -> R<()> {
        let mut bumps = Bumps::new();
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let rows = tx.rows("SELECT user_id, card_id, highest_bid, starting_price FROM hut_trade_info WHERE trade_id = $1::bigint \
            AND trade_state = 1 AND (created_at_seconds + duration_seconds) < EXTRACT(EPOCH FROM NOW()) FOR UPDATE", args![trade]).await?;
        let Some(r) = rows.first() else { return Ok(()) }; // settled meanwhile, or a late bid extended it
        let (seller, card, high, start): (i64, i64, i32, i32) = (col(r, "user_id"), col(r, "card_id"), col(r, "highest_bid"), col(r, "starting_price"));
        let mut winner = None;
        if high > 0 && high >= start {
            winner = tx.rows("SELECT offer_id FROM hut_offer_info WHERE trade_id = $1::bigint AND credits = $2::int AND offer_state = 7 LIMIT 1",
                args![trade, high]).await?.first().map(|r| r.get::<_, i64>(0));
        }
        let state = if winner.is_some() { TradeState::CARDHOUSE_TRADESTATE_CLOSED } else { TradeState::CARDHOUSE_TRADESTATE_EXPIRED };
        set_trade_state(&tx, trade, state).await?;
        match winner {
            Some(w) => {
                set_offer_state(&tx, w, OfferState::CARDHOUSE_OFFERSTATE_ACCEPTED).await?;
                self.refund_losers(&tx, trade, OfferState::CARDHOUSE_OFFERSTATE_REJECTED, true, w, &mut bumps).await?;
                self.execute_trade(&tx, trade, w, &mut bumps).await?;
            }
            None => {
                free_card(&tx, card, seller).await?;
                bumps.push((seller, Version::Escrow));
                self.refund_losers(&tx, trade, OfferState::CARDHOUSE_OFFERSTATE_REJECTED, true, 0, &mut bumps).await?;
            }
        }
        tx.commit().await?;
        self.bump(bumps).await
    }

    /// Coins in the trade's transaction (none move in the sandbox).
    async fn add_coins(&self, tx: &Tx<'_>, user: i64, delta: i32, bumps: &mut Bumps) -> R<bool> {
        if self.eco.sandbox() || delta == 0 {
            return Ok(true);
        }
        if !self.add_pucks(tx, user, delta).await? {
            return Ok(false);
        }
        bumps.push((user, Version::General));
        Ok(true)
    }

    /// After the commit: the client reloads the decks and credits these name.
    async fn bump(&self, bumps: Bumps) -> R<()> {
        let mut seen = Vec::new();
        for b in bumps {
            if !seen.contains(&b) {
                seen.push(b);
                self.increment_version(b.0, b.1).await?;
            }
        }
        Ok(())
    }

    /// ISStart: the card goes up for trade with its listing, or neither happens (it must be the
    /// seller's and not already listed or offered).
    pub async fn insert_trade(&self, q: &ISStartRequest, user: i64, seller_name: &str) -> R<i64> {
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let id = self.insert_trade_on(&tx, q, user, seller_name).await?;
        tx.commit().await?;
        drop(c);
        self.increment_version(user, Version::Escrow).await?;
        Ok(id)
    }

    /// The listing in the caller's transaction.
    pub async fn insert_trade_on(&self, tx: &Tx<'_>, q: &ISStartRequest, user: i64, seller_name: &str) -> R<i64> {
        if !lock_card(tx, q.card_id, user).await? {
            return code(ERR_UNKNOWN);
        }
        if q.reserve < 0 || q.credits < 0 || (q.credits > 0 && q.credits < q.reserve) {
            return code(ERR_TRADE_MISMATCH);
        }
        // A price over the card's ceiling is listed at the ceiling (the Trade Pile shows it): the
        // game's only word for a refusal is "There was a server error".
        let high = price_ceiling(&self.card_of(q.card_id, user).await?.0);
        let (start, buy_out) = (q.reserve.min(high), q.credits.min(high));
        let r = tx.rows("INSERT INTO hut_trade_info (user_id, card_id, starting_price, seller_name, buy_out_price, trade_state, \
                duration_seconds, created_at_seconds) VALUES ($1::bigint, $2::bigint, $3::int, $4, $5::int, 1, $6::int, $7::bigint) RETURNING trade_id",
            &[&user.to_string(), &q.card_id.to_string(), &start.to_string(), seller_name, &buy_out.to_string(),
                &q.period.to_string(), &super::now().to_string()]).await?;
        Ok(r[0].get(0))
    }

    /// ISOfferTrade: a bid or a card offer, its cards put up for trade, its coins taken and, for a
    /// bid, the new high bid (and a buy-out's settlement), in one transaction. Each refusal has its own
    /// code: the game shows that code's text (tools/content/roster_default.py HUT_TRADE_ERRORS).
    pub async fn insert_offer(&self, q: &ISOfferTradeRequest, user: i64) -> R<i64> {
        let cards: Vec<i64> = q.card_list.clone().unwrap_or_default();
        let has_cards = !cards.is_empty();
        if q.credits < 0 {
            return code(ERR_TRADE_MISMATCH);
        }
        let mut bumps = Bumps::new();
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let t = tx.rows("SELECT user_id, card_id, starting_price, buy_out_price FROM hut_trade_info WHERE trade_id = $1::bigint AND trade_state = 1 \
            AND created_at_seconds + duration_seconds > EXTRACT(EPOCH FROM NOW()) FOR UPDATE", args![q.trade_id]).await?;
        // Bought, ended, or its time ran out and nobody's search has settled it yet.
        let Some(t) = t.first() else { return code(ERR_TRADE_CLOSED) };
        let (seller, card): (i64, i64) = (col(t, "user_id"), col(t, "card_id"));
        // Not one's own listing; no more coins than the card can be listed for
        // (coins moved between two accounts of one player).
        if seller == user {
            return code(ERR_TRADE_YOUR_CARD);
        }
        // The listing's own prices were held to the ceiling when it went up: a new card set that rates
        // the player lower since must not make its Buy Now an error until it runs out.
        let high = price_ceiling(&self.card_of(card, seller).await?.0).max(col(t, "starting_price")).max(col(t, "buy_out_price"));
        if q.credits > high {
            log_error!("CardHouseComponent", "HUT: {user} offer of {} on trade {} refused (seller {seller}, ceiling {high})", q.credits, q.trade_id);
            return code(ERR_CARD_MISMATCH);
        }
        // A bid must beat the bids standing (state 7); refused and refunded offers do not count.
        let state = if has_cards { OfferState::CARDHOUSE_OFFERSTATE_ACTIVE } else { OfferState::CARDHOUSE_OFFERSTATE_WINNINGBID };
        let r = tx.rows("INSERT INTO hut_offer_info (trade_id, user_id, offer_state, credits, card_ids, created_at_seconds) \
            SELECT $1::bigint, $2::bigint, $3::int, $4::int, $5::bigint[], $6::bigint WHERE $7::boolean = TRUE \
            OR NOT EXISTS (SELECT 1 FROM hut_offer_info WHERE trade_id = $1::bigint AND offer_state = 7 AND credits >= $4::int) RETURNING offer_id",
            args![q.trade_id, user, state.0, q.credits, arr(&cards), super::now(), has_cards]).await?;
        let Some(offer) = r.first().map(|r| r.get::<_, i64>(0)) else { return code(ERR_TRADE_MISMATCH) };
        for card in &cards {
            if !lock_card(&tx, *card, user).await? {
                return code(ERR_CARD_ALREADY_OFFERED);
            }
        }
        if has_cards {
            bumps.push((user, Version::Escrow));
        }
        // The buyer's own standing bid comes back first: its coins are part of what he can pay.
        if !has_cards {
            let own = tx.rows("UPDATE hut_offer_info SET offer_state = 5 WHERE trade_id = $1::bigint AND user_id = $2::bigint \
                AND offer_id <> $3::bigint AND offer_state = 7 RETURNING credits", args![q.trade_id, user, offer]).await?;
            for o in &own {
                self.add_coins(&tx, user, col(o, "credits"), &mut bumps).await?;
            }
        }
        if !self.add_coins(&tx, user, -q.credits, &mut bumps).await? {
            return code(ERR_NOT_ENOUGH_CREDITS);
        }
        if !has_cards {
            self.after_bid(&tx, q.trade_id, offer, q.credits, &mut bumps).await?;
        }
        tx.commit().await?;
        drop(c);
        self.bump(bumps).await?;
        self.insert_watching(q.trade_id, user).await?;
        Ok(offer)
    }

    /// The new high bid; a buy-out closes the trade, else the bid before it is refunded. A late bid
    /// (under 30 s left) adds 30 s.
    async fn after_bid(&self, tx: &Tx<'_>, trade: i64, offer: i64, bid: i32, bumps: &mut Bumps) -> R<()> {
        let r = tx.rows("UPDATE hut_trade_info SET highest_bid = $1::int, \
                trade_state = CASE WHEN buy_out_price > 0 AND $1::int >= buy_out_price THEN 4 ELSE 1 END, \
                duration_seconds = CASE WHEN (buy_out_price <= 0 OR $1::int < buy_out_price) \
                    AND (created_at_seconds + duration_seconds) - EXTRACT(EPOCH FROM NOW()) < 30 \
                THEN duration_seconds + 30 ELSE duration_seconds END \
            WHERE trade_id = $2::bigint AND trade_state = 1 AND $1::int > highest_bid RETURNING trade_state", args![bid, trade]).await?;
        match r.first().map(|r| TradeState(r.get(0))) {
            Some(TradeState::CARDHOUSE_TRADESTATE_CLOSED) => {
                set_offer_state(tx, offer, OfferState::CARDHOUSE_OFFERSTATE_ACCEPTED).await?;
                self.refund_losers(tx, trade, OfferState::CARDHOUSE_OFFERSTATE_OUTBID, true, offer, bumps).await?;
                self.execute_trade(tx, trade, offer, bumps).await
            }
            Some(TradeState::CARDHOUSE_TRADESTATE_ACTIVE) => {
                self.refund_losers(tx, trade, OfferState::CARDHOUSE_OFFERSTATE_OUTBID, false, offer, bumps).await
            }
            _ => Ok(()),
        }
    }

    /// The trade's other offers end: coins and cards back to their bidders.
    async fn refund_losers(&self, tx: &Tx<'_>, trade: i64, to: OfferState, trade_ended: bool, except: i64, bumps: &mut Bumps) -> R<()> {
        let states = if trade_ended { "{1,7}" } else { "{7}" };
        let losers = tx.rows("UPDATE hut_offer_info SET offer_state = $1::int WHERE trade_id = $2::bigint AND offer_id != $3::bigint \
            AND offer_state = ANY($4::int[]) RETURNING user_id, credits, card_ids", args![to.0, trade, except, states]).await?;
        for l in losers {
            let cards: Vec<i64> = col(&l, "card_ids");
            self.return_offer(tx, col(&l, "user_id"), col(&l, "credits"), &cards, bumps).await?;
        }
        Ok(())
    }

    async fn return_offer(&self, tx: &Tx<'_>, user: i64, credits: i32, cards: &[i64], bumps: &mut Bumps) -> R<()> {
        self.add_coins(tx, user, credits, bumps).await?;
        for c in cards {
            free_card(tx, *c, user).await?;
        }
        if !cards.is_empty() {
            bumps.push((user, Version::Escrow));
        }
        Ok(())
    }

    /// The seller takes an offer (the caller checked it is the seller's trade).
    pub async fn accept_offer(&self, trade: i64, offer: i64) -> R<()> {
        let mut bumps = Bumps::new();
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        if tx.rows("UPDATE hut_trade_info SET trade_state = 4 WHERE trade_id = $1::bigint AND trade_state = 1 RETURNING 1", args![trade]).await?.is_empty() {
            return code(ERR_NO_SUCH_TRADE);
        }
        if tx.rows("UPDATE hut_offer_info SET offer_state = 2 WHERE offer_id = $1::bigint AND trade_id = $2::bigint AND offer_state = 1 RETURNING 1",
            args![offer, trade]).await?.is_empty() {
            return code(ERR_NO_SUCH_TRADE);
        }
        self.refund_losers(&tx, trade, OfferState::CARDHOUSE_OFFERSTATE_OUTBID, true, offer, &mut bumps).await?;
        self.execute_trade(&tx, trade, offer, &mut bumps).await?;
        tx.commit().await?;
        drop(c);
        self.bump(bumps).await
    }

    pub async fn reject_offer(&self, offer: i64) -> R<()> {
        let mut bumps = Bumps::new();
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let r = tx.rows("UPDATE hut_offer_info SET offer_state = 3 WHERE offer_id = $1::bigint AND offer_state = 1 \
            RETURNING user_id, credits, card_ids", args![offer]).await?;
        let Some(r) = r.first() else { return code(ERR_NO_SUCH_TRADE) };
        let cards: Vec<i64> = col(r, "card_ids");
        self.return_offer(&tx, col(r, "user_id"), col(r, "credits"), &cards, &mut bumps).await?;
        tx.commit().await?;
        drop(c);
        self.bump(bumps).await
    }

    /// The sale, inside the settling transaction: the card to the buyer, any cards offered for it
    /// to the seller, then the seller's coins (the buyer's went with the bid). A card no longer up
    /// for trade fails it, and nothing of the sale happens.
    async fn execute_trade(&self, tx: &Tx<'_>, trade: i64, offer: i64, bumps: &mut Bumps) -> R<()> {
        let t = tx.rows("SELECT user_id, card_id FROM hut_trade_info WHERE trade_id = $1::bigint", args![trade]).await?;
        let Some(t) = t.first() else { return other("Trade not found") };
        let o = tx.rows("SELECT user_id, credits, card_ids FROM hut_offer_info WHERE offer_id = $1::bigint", args![offer]).await?;
        let Some(o) = o.first() else { return other("Offer not found") };
        let (seller, card): (i64, i64) = (col(t, "user_id"), col(t, "card_id"));
        let (buyer, price, back): (i64, i32, Vec<i64>) = (col(o, "user_id"), col(o, "credits"), col(o, "card_ids"));
        move_card(tx, card, seller, buyer).await?;
        bumps.push((buyer, Version::Unassigned));
        bumps.push((seller, Version::Escrow));
        for c in &back {
            move_card(tx, *c, buyer, seller).await?;
        }
        if !back.is_empty() {
            bumps.push((seller, Version::Unassigned));
            bumps.push((buyer, Version::Escrow));
        }
        // The Auction Assistant's prices read it.
        tx.exec("INSERT INTO hut_sales (db_id, credits, cards, seller_id, buyer_id, sold_at_seconds) \
            SELECT db_id, $2::int, $3::int, $4::bigint, $5::bigint, $6::bigint FROM hut_cards WHERE card_id = $1::bigint",
            args![card, price, back.len() as i32, seller, buyer, super::now()]).await?;
        self.add_coins(tx, seller, price, bumps).await?;
        Ok(())
    }

    /// Only a trade that exists (a watch row for any id would be stored for good).
    pub async fn insert_watching(&self, trade: i64, user: i64) -> R<()> {
        self.db.exec("INSERT INTO hut_watching (user_id, trade_id) SELECT $1::bigint, $2::bigint \
            WHERE EXISTS (SELECT 1 FROM hut_trade_info WHERE trade_id = $2::bigint) ON CONFLICT (user_id, trade_id) DO NOTHING",
            args![user, trade]).await?;
        Ok(())
    }

    pub async fn remove_watching(&self, trades: &[i64], user: i64) -> R<()> {
        self.db.exec("DELETE FROM hut_watching WHERE user_id = $1::bigint AND trade_id = ANY($2::bigint[])", args![user, arr(trades)]).await?;
        Ok(())
    }

    /// The trades the user watches; one whose card they have claimed drops off the list. Auctions
    /// that ran out are settled first, as for a search: the Watch List alone (a bidder who never
    /// searches again) showed a won auction at 0 seconds, still open, and the card never came.
    pub async fn watched_trades(&self, user: i64) -> R<Vec<ISTradeInfo>> {
        self.settle_expired_trades().await;
        let rows = self.db.rows(&format!("SELECT {TRADE}, (c.user_id = $1::bigint AND c.deck_type != 6) AS claimed \
            FROM hut_trade_info t INNER JOIN hut_watching w ON t.trade_id = w.trade_id INNER JOIN hut_cards c ON t.card_id = c.card_id \
            WHERE w.user_id = $1::bigint"), args![user]).await?;
        let (mut out, mut claimed) = (Vec::new(), Vec::new());
        for r in &rows {
            if col::<bool>(r, "claimed") {
                claimed.push(col::<i64>(r, "t_trade_id"));
            } else {
                out.push(self.read_trade(r, user, None).await?);
            }
        }
        if !claimed.is_empty() {
            self.remove_watching(&claimed, user).await?;
        }
        Ok(out)
    }

    pub async fn is_watching(&self, user: i64, trade: i64) -> R<bool> {
        let r = self.db.rows("SELECT EXISTS(SELECT 1 FROM hut_watching WHERE user_id = $1::bigint AND trade_id = $2::bigint)",
            args![user, trade]).await?;
        Ok(r[0].get(0))
    }

    /// The seller has no bid; a standing or taken one is the highest; only outbid ones: previous.
    pub async fn my_bid_state(&self, trade: i64, user: i64) -> R<YourBid> {
        let seller = self.trade_seller(trade).await?;
        if seller == user && seller != 0 {
            return Ok(YourBid::CARDHOUSE_YOURBID_NONE);
        }
        let states: Vec<i32> = self.db.rows("SELECT offer_state FROM hut_offer_info WHERE trade_id = $1::bigint AND user_id = $2::bigint",
            args![trade, user]).await?.iter().map(|r| col::<i32>(r, "offer_state")).collect();
        Ok(if states.is_empty() {
            YourBid::CARDHOUSE_YOURBID_NONE
        } else if states.contains(&7) || states.contains(&2) {
            YourBid::CARDHOUSE_YOURBID_HIGHEST
        } else if states.iter().all(|&s| s == 5) {
            YourBid::CARDHOUSE_YOURBID_PREVIOUS
        } else {
            YourBid::CARDHOUSE_YOURBID_NONE
        })
    }

    pub async fn search_offers(&self, q: &ISGetOffersRequest, user: i64) -> R<Vec<ISOfferInfo>> {
        let mut sql = String::from("SELECT * FROM hut_offer_info WHERE trade_id = $1::bigint AND offer_state = 1");
        let mut a = vec![q.trade_id.to_string()];
        if q.num_retrieve > 0 {
            a.push(q.num_retrieve.to_string());
            sql += &format!(" LIMIT ${}::int", a.len());
        }
        if q.start > 0 {
            a.push(q.start.to_string());
            sql += &format!(" OFFSET ${}::bigint", a.len());
        }
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        let mut out = Vec::new();
        for r in self.db.rows(&sql, &a).await? {
            out.push(self.read_offer(&r, user).await?);
        }
        Ok(out)
    }

    /// The trade an offer is for (0: no such offer).
    pub async fn trade_of_offer(&self, offer: i64) -> R<i64> {
        let r = self.db.rows("SELECT trade_id FROM hut_offer_info WHERE offer_id = $1::bigint", args![offer]).await?;
        Ok(r.first().and_then(|r| r.get::<_, Option<i64>>(0)).unwrap_or(0))
    }

    /// Who listed the trade (0: no such trade).
    pub async fn trade_seller(&self, trade: i64) -> R<i64> {
        let r = self.db.rows("SELECT user_id FROM hut_trade_info WHERE trade_id = $1::bigint", args![trade]).await?;
        Ok(r.first().and_then(|r| r.get::<_, Option<i64>>(0)).unwrap_or(0))
    }

    /// Clears a finished (settled) trade from the trade pile of its seller or a bidder; an active
    /// one, or anyone else's, is left alone.
    pub async fn delete_trade(&self, trade: i64, user: i64) -> R<()> {
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let gone = tx.rows("DELETE FROM hut_trade_info WHERE trade_id = $1::bigint AND trade_state <> 1 AND (user_id = $2::bigint \
            OR EXISTS (SELECT 1 FROM hut_offer_info o WHERE o.trade_id = $1::bigint AND o.user_id = $2::bigint)) RETURNING 1",
            args![trade, user]).await?;
        if gone.is_empty() {
            return Ok(());
        }
        tx.exec("DELETE FROM hut_offer_info WHERE trade_id = $1::bigint", args![trade]).await?;
        tx.commit().await?;
        Ok(())
    }

    pub async fn active_offers_count(&self, trade: i64) -> R<i64> {
        let r = self.db.rows("SELECT COUNT(*) FROM hut_offer_info WHERE trade_id = $1::bigint AND offer_state = 1", args![trade]).await?;
        Ok(r[0].get(0))
    }
}

async fn set_trade_state(tx: &Tx<'_>, trade: i64, s: TradeState) -> R<()> {
    tx.exec("UPDATE hut_trade_info SET trade_state = $1::int WHERE trade_id = $2::bigint", args![s.0, trade]).await?;
    Ok(())
}

async fn set_offer_state(tx: &Tx<'_>, offer: i64, s: OfferState) -> R<()> {
    tx.exec("UPDATE hut_offer_info SET offer_state = $1::int WHERE offer_id = $2::bigint", args![s.0, offer]).await?;
    Ok(())
}

/// Puts one of the user's cards up for trade: false when it is not theirs or already up.
async fn lock_card(tx: &Tx<'_>, card: i64, user: i64) -> R<bool> {
    let r = tx.rows("UPDATE hut_cards SET state_id = 4 WHERE card_id = $1::bigint AND user_id = $2::bigint AND state_id <> 4 RETURNING 1",
        args![card, user]).await?;
    Ok(r.len() == 1)
}

/// A card up for trade back to its owner, free.
async fn free_card(tx: &Tx<'_>, card: i64, user: i64) -> R<()> {
    tx.exec("UPDATE hut_cards SET state_id = 1 WHERE card_id = $1::bigint AND user_id = $2::bigint AND state_id = 4", args![card, user]).await?;
    Ok(())
}

/// A card up for trade to its new owner's unassigned items, free, one more owner; fails (the whole
/// settlement rolls back) when the old owner no longer has it up for trade.
async fn move_card(tx: &Tx<'_>, card: i64, from: i64, to: i64) -> R<()> {
    let r = tx.rows("UPDATE hut_cards SET user_id = $3::bigint, state_id = 1, owners = owners + 1, deck_type = 6 \
        WHERE card_id = $1::bigint AND user_id = $2::bigint AND state_id = 4 RETURNING 1", args![card, from, to]).await?;
    if r.len() != 1 {
        return code(ERR_TRADE_MISMATCH);
    }
    Ok(())
}

impl Hut {
    /// The Auction Assistant's prices (AHST: Blaze::CardHouse::AHCardData, one per DBID) from the
    /// market itself. My Collection's panel shows AHAS (AVG. PRICE, as a low and a high around it),
    /// AHLS (LAST PRICE SOLD), AHAT (AVAILABILITY, the number up for auction) and AHRR (RARITY
    /// RATING; 0: the game's own by rating). Sales are the coin offers accepted (a card offer has
    /// no price): the last 24 hours' average, low and high, and the last one of all. Every card
    /// asked has a row, zeros for one never traded (the game shows N/A), so a price the client
    /// keeps is cleared too.
    pub async fn auction_history(&self, db_ids: &[i32]) -> R<Vec<AHCardData>> {
        if db_ids.is_empty() {
            return Ok(vec![]);
        }
        let now = super::now();
        let rows = self.db.rows("WITH m AS (SELECT c.db_id, t.trade_id, t.buy_out_price, \
                CASE WHEN t.highest_bid > 0 THEN t.highest_bid ELSE t.starting_price END AS cur, \
                t.trade_state = 1 AND t.created_at_seconds + t.duration_seconds > $2::bigint AS up \
                FROM hut_trade_info t JOIN hut_cards c ON c.card_id = t.card_id WHERE c.db_id = ANY($1::int[])), \
                u AS (SELECT db_id, COUNT(*) AS up, AVG(cur) AS cap, MIN(cur) AS clp, MAX(cur) AS chp, \
                AVG(NULLIF(GREATEST(buy_out_price, 0), 0)) AS bap, MIN(NULLIF(GREATEST(buy_out_price, 0), 0)) AS blp, \
                MAX(NULLIF(GREATEST(buy_out_price, 0), 0)) AS bhp \
                FROM m WHERE up GROUP BY db_id), \
                s AS (SELECT db_id, AVG(credits) FILTER (WHERE sold_at_seconds > $3::bigint) AS sap, \
                MIN(credits) FILTER (WHERE sold_at_seconds > $3::bigint) AS slp, \
                MAX(credits) FILTER (WHERE sold_at_seconds > $3::bigint) AS shp, \
                (ARRAY_AGG(credits ORDER BY sold_at_seconds DESC, sale_id DESC))[1] AS last \
                FROM hut_sales WHERE db_id = ANY($1::int[]) AND credits > 0 AND cards = 0 GROUP BY db_id) \
                SELECT i.db_id, up::float8, cap::float8, clp::float8, chp::float8, bap::float8, blp::float8, bhp::float8, \
                sap::float8, slp::float8, shp::float8, last::float8 \
                FROM (SELECT DISTINCT UNNEST($1::int[]) AS db_id) i LEFT JOIN u USING (db_id) LEFT JOIN s USING (db_id)", args![arr(db_ids), now, now - 86_400]).await?;
        let n = |r: &Row, c: &str| -> u32 { r.get::<_, Option<f64>>(c).map_or(0, |v| v.round().max(0.0) as u32) };
        Ok(rows.iter().map(|r| AHCardData {
            db_id: col::<i32>(r, "db_id"),
            available: n(r, "up"), average_price: n(r, "sap"), last_price: n(r, "last"), rarity: 0,
            cur_avg: n(r, "cap"), cur_low: n(r, "clp"), cur_high: n(r, "chp"),
            buy_avg: n(r, "bap"), buy_low: n(r, "blp"), buy_high: n(r, "bhp"),
            sold_avg: n(r, "sap"), sold_low: n(r, "slp"), sold_high: n(r, "shp"),
        }).collect())
    }
}
