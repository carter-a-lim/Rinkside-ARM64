//! Opening a pack (C# HutPackFactory): its cards rolled from the static tables as packs.yml says,
//! then its price and its cards in one transaction, so a failure part way takes nothing and gives
//! nothing.

use blaze_proto::types::{CardData, CardIdPair, CardSubType, DeckType, VersionInfo};

use super::config::{Filters, Pack, Randomized};
use super::statics::Statics;
use super::store::Version;
use super::{other, Hut, R};

/// A card type's table and, where the table does not say it, its sub type.
fn table(card_type: &str) -> Option<(&'static str, Option<CardSubType>)> {
    Some(match card_type {
        "Badge" => ("fcc_badges", Some(CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_BADGE)),
        "Contract" => ("fcc_contractcards", Some(CardSubType::CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER)),
        "Kit" => ("fcc_kitcards", None),
        "Player" => ("fcc_playercards", None),
        "Stadium" => ("fcc_stadium", Some(CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM)),
        "Training" => ("fcc_trainingcards", None),
        "Coach" => ("fcc_headcoachcards", Some(CardSubType::CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH)),
        "Healing" => ("fcc_healingcards", None),
        _ => return None,
    })
}

/// A pack may hold the same consumable twice, nothing else.
fn can_repeat(card_type: &str) -> bool {
    matches!(card_type, "Contract" | "Healing" | "Training")
}

/// The cards a roll picks from (C#'s query less its `ORDER BY RANDOM() LIMIT 1`: statics.rs holds
/// the result and picks the row); None for a card type with no table. The table is from the fixed
/// list above and every value is a number or a boolean from packs.yml, so the text holds nothing
/// from a client.
pub fn roll_query(card_type: &str, f: Option<&Filters>) -> Option<String> {
    let (table, _) = table(card_type)?;
    let mut c: Vec<String> = Vec::new();
    if let Some(f) = f {
        for (col, r) in [("rating", f.rating), ("zrating", f.z_rating), ("zcat", f.zcat)] {
            if let Some(r) = r {
                c.push(format!("{col} >= {} AND {col} <= {}", r.start, r.end));
            }
        }
        for (col, v) in [("rare", f.rare), ("zvictory", f.z_victory), ("zlegendary", f.z_legendary), ("preferredposition", f.preferred_position)] {
            if let Some(v) = v {
                c.push(format!("{col} = {v}"));
            }
        }
        for (col, v) in [("isaway", f.is_away), ("alternative", f.alternative)] {
            if let Some(v) = v {
                c.push(format!("{col} = {v}"));
            }
        }
    }
    if table == "fcc_playercards" {
        c.push(format!("legacy = {}", if f.and_then(|f| f.legacy) == Some(true) { 1 } else { 0 }));
    }
    let w = if c.is_empty() { String::new() } else { format!("WHERE {}", c.join(" AND ")) };
    Some(format!("SELECT carddbid::bigint FROM {table} {w}"))
}

fn random_unit() -> f64 {
    let mut b = [0u8; 8];
    getrandom::fill(&mut b).expect("system random");
    (u64::from_le_bytes(b) >> 11) as f64 / (1u64 << 53) as f64
}

fn pick(pool: &Randomized) -> R<usize> {
    let mut roll = (random_unit() * pool.weights.iter().map(|w| w.1 as f64).sum::<f64>()) as f32;
    for (i, item) in pool.items.iter().enumerate() {
        let Some(w) = pool.weights.iter().find(|w| w.0 == item.category) else {
            return other(format!("packs.yml: no weight for category {:?}", item.category));
        };
        roll -= w.1;
        if roll < 0.0 {
            return Ok(i);
        }
    }
    if pool.items.is_empty() {
        return other("packs.yml: a randomized pool with no items");
    }
    Ok(pool.items.len() - 1)
}

/// No pack holds a contract (super::PLAYER_CONTRACTS), even one a server's own packs.yml still lists.
const NO_CARD_TYPE: &str = "Contract";

/// Tries before a roll gives up (C# loops for good when a table runs out of cards to pick).
const MAX_TRIES: usize = 1000;

impl Hut {
    fn roll_card(&self, s: &Statics, card_type: &str, filters: Option<&Filters>, rolled: &[CardData]) -> R<CardData> {
        let (Some((_, sub_type)), Some(sql)) = (table(card_type), roll_query(card_type, filters)) else {
            return other(format!("Card type: {card_type} not mapped to a table"));
        };
        let mut db_id = None;
        for _ in 0..MAX_TRIES {
            let Some(id) = s.roll(&sql)? else { return other("Roll returned 0 available matches") };
            let id = id as u32;
            if can_repeat(card_type) || !rolled.iter().any(|c| c.card_db_id == id) {
                db_id = Some(id);
                break;
            }
        }
        let Some(db_id) = db_id else { return other(format!("{card_type}: no card left that the pack lacks")) };
        match (card_type, sub_type) {
            ("Player", _) => self.build_player_card(s, db_id),
            (_, Some(t)) => self.build_non_player_card(s, db_id, t, 0),
            ("Healing", _) => self.build_non_player_card(s, db_id, CardSubType(s.healing(db_id)?.0 as i16), 0),
            ("Training", _) => self.build_non_player_card(s, db_id, CardSubType(s.training(db_id)?.sub_type as i16), 0),
            ("Kit", _) => self.build_non_player_card(s, db_id, CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT, s.kit_is_away(db_id)? as u8),
            _ => other(format!("Card type {card_type}")),
        }
    }

    fn roll_pack(&self, s: &Statics, pack: &Pack) -> R<Vec<CardData>> {
        let mut cards = Vec::new();
        for spec in pack.loot.guaranteed.iter().filter(|g| g.card_type != NO_CARD_TYPE) {
            for _ in 0..spec.count {
                let c = self.roll_card(s, &spec.card_type, spec.filters.as_ref(), &cards)?;
                cards.push(c);
            }
        }
        let mut counts: Vec<(String, i64)> = Vec::new();
        for pool in pack.loot.randomized.iter().filter(|p| !p.items.iter().all(|i| i.card_type == NO_CARD_TYPE)) {
            for _ in 0..pool.count {
                let mut item = None;
                for _ in 0..MAX_TRIES {
                    let i = &pool.items[pick(pool)?];
                    let limit = pack.loot.limits.iter().find(|l| l.0 == i.card_type).map(|l| l.1);
                    let n = counts.iter().find(|c| c.0 == i.card_type).map(|c| c.1).unwrap_or(0);
                    if i.card_type != NO_CARD_TYPE && limit.is_none_or(|l| n < l) {
                        item = Some(i);
                        break;
                    }
                }
                let Some(item) = item else { return other("packs.yml: every item of a pool is over its limit") };
                let c = self.roll_card(s, &item.card_type, item.filters.as_ref(), &cards)?;
                match counts.iter_mut().find(|c| c.0 == item.card_type) {
                    Some(c) => c.1 += 1,
                    None => counts.push((item.card_type.clone(), 1)),
                }
                cards.push(c);
            }
        }
        // Fisher-Yates.
        for i in (1..cards.len()).rev() {
            cards.swap(i, super::random_in(0, i as u32 + 1) as usize);
        }
        Ok(cards)
    }

    /// The pack's cards, saved as the club's, those the collection already holds and the club's
    /// versions after; None when the club cannot pay for it.
    pub async fn open_pack(&self, pack: &Pack, user: i64) -> R<Option<(Vec<CardData>, Vec<CardIdPair>, VersionInfo)>> {
        let cost = if self.eco.sandbox() { 0 } else { pack.coin_cost as i32 };
        // Everything on the pack's own connection, none of it queued behind other players' queries
        // on the shared ones. No price check first (C# reads the club's coins before rolling):
        // add_pucks refuses what the club cannot pay, with the same minimum.
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let rolled = self.roll_pack(&*self.statics_on(&tx).await?, pack)?;
        // The price, the cards (one statement), the versions and the duplicates' lookup sent at
        // once (tokio-postgres pipelines them, in this order, on the transaction's connection): one
        // round trip instead of one a statement, so the connection goes back to the pool sooner.
        // Whatever ran before a refused price is rolled back with the rest. The lookup reads the
        // collection (deck 7), where none of the new cards go.
        let pay = async { Ok::<_, super::HutError>(cost == 0 || self.add_pucks(&tx, user, -cost).await?) };
        let saves = self.insert_cards(&tx, rolled.clone(), user, DeckType::CARDHOUSE_DECK_UNASSIGNED);
        // The new cards are in the club's unassigned items: the game reloads them on this.
        let unassigned = self.increment_version_on(&tx, user, Version::Unassigned);
        let general = async { if cost > 0 { self.increment_version_on(&tx, user, Version::General).await.map(Some) } else { Ok(None) } };
        let held = self.collection_copies(&tx, user, &rolled);
        let (paid, cards, v, g, held) = futures_util::future::try_join5(pay, saves, unassigned, general, held).await?;
        if !paid {
            return Ok(None); // rolled back as it drops
        }
        tx.commit().await?;
        let duplicates = super::store::duplicate_pairs(&held, &cards);
        Ok(Some((cards, duplicates, g.unwrap_or(v))))
    }
}
