//! HUT's clubs, cards and squads (C# HutManager, UltimateDatabase, HutCardFactory, HutHelper,
//! HutTournamentManager): the same queries on the same tables. A card is only ever changed for its
//! owner and never while it is up for trade (state 4, ONLINESWAP: trade.rs alone changes those).

use std::collections::HashMap;

use blaze_proto::types::*;

use super::statics::Statics;
use super::{code, col, other, sub_types, Hut, HutError, R, ERR_UNKNOWN, STAT_SLOTS};
use crate::args;
use crate::db::{arr, Q};
use crate::log::log_info;

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub enum Version {
    Escrow,
    General,
    Unassigned,
}

impl Version {
    fn name(self) -> &'static str {
        match self {
            Version::Escrow => "Escrow",
            Version::General => "General",
            Version::Unassigned => "Unassigned",
        }
    }
}

pub enum Outcome {
    Win,
    Loss,
    Otl,
}

pub struct Training {
    pub sub_type: i32,
    pub amount: i32,
    pub indexed_consumable_id: i32,
    /// The category an attribute training card boosts (-1: every one).
    pub attribute_slot: i32,
}

/// The team a card `h` of hut_cards came with: its player's own, whatever team a Change Team card gave it
/// (a coach has none: his TMID is his picture).
const OWN_TEAM: &str = "(CASE WHEN h.sub_type = 7 THEN 0 WHEN h.changed_team IS NULL THEN h.team_id ELSE \
    COALESCE((SELECT f.teamid FROM fcc_playercards f WHERE f.carddbid = h.db_id LIMIT 1), h.team_id) END)";

/// A squad `s` of hut_squad_info that can take the ice. Its first 20 places are the game's lineup (18 skaters, then
/// the 2 goalies; the rest are scratches), and a card sold, quick sold or put on the Trade Pile stays there by its id:
/// the game gives such a place no player (guest sub_82F82DE0), so a club that sold its goalie played with six skaters.
const FULL_LINEUP: &str = "(SELECT COUNT(DISTINCT c.card_id) FROM unnest(s.players[1:20]) WITH ORDINALITY AS p (card_id, place) \
    JOIN hut_cards c ON c.card_id = p.card_id AND c.user_id = s.user_id AND c.deck_type = 7 \
    AND c.sub_type BETWEEN 0 AND 5 AND (c.sub_type = 5) = (p.place > 18)) = 20";

const DECK_STICKERBOOK: DeckType = DeckType::CARDHOUSE_DECK_STICKERBOOK;

fn deck(d: DeckType) -> i32 {
    d.0 as i32
}

/// New cards the collection already holds (by card db id), from `collection_copies`.
pub fn duplicate_pairs(held: &[(u32, i64)], new: &[CardData]) -> Vec<CardIdPair> {
    held.iter().map(|&(db_id, duplicate_card_id)| CardIdPair {
        card_id: new.iter().find(|c| c.card_db_id == db_id).map(|c| c.card_id).unwrap_or(0),
        duplicate_card_id,
    }).collect()
}

fn version_of(r: &tokio_postgres::Row) -> VersionInfo {
    VersionInfo {
        version_escrow: col::<i32>(r, "escrow_version") as u32,
        version_general: col::<i32>(r, "general_version") as u32,
        version_unassigned: col::<i32>(r, "unassigned_version") as u32,
    }
}

impl Hut {
    // ---- the club ----

    pub async fn gamer_info(&self, user: i64) -> R<Option<GamerInfo>> {
        let rows = self.db.rows("SELECT * FROM hut_gamer_info WHERE user_id = $1::bigint", args![user]).await?;
        Ok(rows.first().map(|r| {
            let s = |n: &str| Some(col::<String>(r, n));
            let u = |n: &str| col::<i32>(r, n) as u32;
            GamerInfo {
                custom_tactics: s("custom_tactics"),
                team_formation: u("team_formation"),
                kick_takers: s("kick_takers"),
                lineup: s("lineup"),
                logo_url: s("logo_url"),
                team_name: s("team_name"),
                playoffs_qualified: u("playoffs_qualified"),
                playoff_won: u("playoff_won"),
                quick_tactics: s("quick_tactics"),
                special_packs_bought: u("special_packs_bought"),
                team_abbreviation: s("team_abbreviation"),
                tournaments: s("tournaments"),
                tppl: u("tppl"),
                trophies: s("trophies"),
            }
        }))
    }

    /// A text field the game left out is stored empty, as C# does. A club that has its name keeps it: the game sends the one it read
    /// at its login, and the website may have changed it since (web_team.rs).
    pub async fn set_gamer_info(&self, g: &GamerInfo, user: i64) -> R<()> {
        let t = |s: &Option<String>| s.clone().unwrap_or_default();
        self.db.exec("INSERT INTO hut_gamer_info (user_id, custom_tactics, team_formation, kick_takers, lineup, \
                logo_url, team_name, playoffs_qualified, playoff_won, quick_tactics, special_packs_bought, team_abbreviation, \
                tournaments, tppl, trophies) \
            VALUES ($1::bigint, $2, $3::int, $4, $5, $6, $7, $8::int, $9::int, $10, $11::int, $12, $13, $14::int, $15) \
            ON CONFLICT (user_id) DO UPDATE SET custom_tactics = EXCLUDED.custom_tactics, team_formation = EXCLUDED.team_formation, \
                kick_takers = EXCLUDED.kick_takers, lineup = EXCLUDED.lineup, logo_url = EXCLUDED.logo_url, \
                team_name = COALESCE(NULLIF(hut_gamer_info.team_name, ''), EXCLUDED.team_name), \
                playoffs_qualified = EXCLUDED.playoffs_qualified, playoff_won = EXCLUDED.playoff_won, quick_tactics = EXCLUDED.quick_tactics, \
                special_packs_bought = EXCLUDED.special_packs_bought, \
                team_abbreviation = COALESCE(NULLIF(hut_gamer_info.team_abbreviation, ''), EXCLUDED.team_abbreviation), \
                tournaments = EXCLUDED.tournaments, tppl = EXCLUDED.tppl, trophies = EXCLUDED.trophies",
            args![user, t(&g.custom_tactics), g.team_formation as i32, t(&g.kick_takers), t(&g.lineup), t(&g.logo_url), t(&g.team_name),
                g.playoffs_qualified as i32, g.playoff_won as i32, t(&g.quick_tactics), g.special_packs_bought as i32,
                t(&g.team_abbreviation), t(&g.tournaments), g.tppl as i32, t(&g.trophies)]).await?;
        Ok(())
    }

    /// The club's coins and stats; the sandbox's credits, or at least the minimum.
    pub async fn general_info(&self, user: i64) -> R<Option<GeneralInfo>> {
        let rows = self.db.rows("SELECT * FROM hut_general_info WHERE user_id = $1::bigint", args![user]).await?;
        Ok(rows.first().map(|r| GeneralInfo {
            credits: if self.eco.sandbox() { self.eco.sandbox } else { col::<i32>(r, "pucks").max(self.eco.minimum) },
            stats: Some(col(r, "stats")),
        }))
    }

    /// The club's coins and stats, made on its first visit: the starting credits for a player's
    /// first club only, once for good. Two requests at once both add what they were given (only one
    /// is given the starting credits) and lose nothing paid in between.
    pub async fn general_info_or_new(&self, user: i64) -> R<GeneralInfo> {
        if let Some(g) = self.general_info(user).await? {
            return Ok(g);
        }
        let credits = if self.claim_starting_credits(user).await? { self.eco.starting } else { 0 };
        let mut stats = vec![0; 13];
        stats[7] = super::now() as i32; // CARDHOUSE_GIS_EST_DATE
        // Two rows of their own, at once: their commits share a WAL flush.
        let save = async {
            self.db.exec("INSERT INTO hut_general_info (user_id, pucks, stats) VALUES ($1::bigint, $2::int, $3::int[]) \
                ON CONFLICT (user_id) DO UPDATE SET pucks = hut_general_info.pucks + EXCLUDED.pucks",
                args![user, credits, arr(&stats)]).await?;
            Ok::<_, super::HutError>(())
        };
        tokio::try_join!(save, self.increment_version(user, Version::General))?;
        Ok(self.general_info(user).await?.unwrap_or(GeneralInfo { credits, stats: Some(stats) }))
    }

    /// Adds delta to the club's pucks in one statement (a balance under the minimum counts as the
    /// minimum); false, and nothing changes, when the club has no record or cannot pay.
    pub async fn add_pucks(&self, c: &impl Q, user: i64, delta: i32) -> R<bool> {
        let rows = c.rows("UPDATE hut_general_info SET pucks = GREATEST(pucks, $2::int) + $3::int \
            WHERE user_id = $1::bigint AND GREATEST(pucks, $2::int) + $3::int >= 0 RETURNING 1",
            args![user, self.eco.minimum, delta]).await?;
        Ok(rows.len() == 1)
    }

    /// HutHelper.Deposit: nothing moves in the sandbox; only a positive amount.
    pub async fn deposit(&self, user: i64, amount: i32) -> R<bool> {
        self.deposit_on(self.db.as_ref(), user, amount).await
    }

    /// `deposit` in the caller's transaction, with what the coins are paid for.
    pub async fn deposit_on(&self, c: &impl Q, user: i64, amount: i32) -> R<bool> {
        if self.eco.sandbox() {
            return Ok(true);
        }
        if amount <= 0 || !self.add_pucks(c, user, amount).await? {
            return Ok(false);
        }
        self.increment_version_on(c, user, Version::General).await?;
        Ok(true)
    }

    /// One more cup won: the hub's "Tournament Wins" is club stat 11 (SQL 12).
    pub async fn count_cup(&self, user: i64) -> R<()> {
        self.db.exec("UPDATE hut_general_info SET stats[12] = stats[12] + 1 \
            WHERE user_id = $1::bigint AND array_length(stats, 1) >= 12", args![user]).await?;
        self.increment_version(user, Version::General).await?;
        Ok(())
    }

    /// One more win, loss or overtime loss (stats 8, 9, 10; SQL arrays count from 1).
    pub async fn count_game(&self, user: i64, o: Outcome) -> R<()> {
        let i = match o {
            Outcome::Win => 8,
            Outcome::Loss => 9,
            Outcome::Otl => 10,
        } + 1;
        self.db.exec("UPDATE hut_general_info SET stats[$2::int] = stats[$2::int] + 1 \
            WHERE user_id = $1::bigint AND array_length(stats, 1) >= $2::int", args![user, i]).await?;
        self.increment_version(user, Version::General).await?;
        Ok(())
    }

    pub async fn version_info(&self, user: i64) -> R<Option<VersionInfo>> {
        let rows = self.db.rows("SELECT * FROM hut_version_info WHERE user_id = $1::bigint", args![user]).await?;
        Ok(rows.first().map(version_of))
    }

    /// The version, made (1, 1, 1) when the club has none yet: C# reads `.Value` of a null one
    /// (ERR_SYSTEM) where deckInfo has not made it first.
    pub async fn version(&self, user: i64) -> R<VersionInfo> {
        match self.version_info(user).await? {
            Some(v) => Ok(v),
            None => other("no hut_version_info row"),
        }
    }

    pub async fn create_version_info(&self, v: VersionInfo, user: i64) -> R<VersionInfo> {
        self.db.exec("INSERT INTO hut_version_info (user_id, escrow_version, general_version, unassigned_version) \
            VALUES ($1::bigint, $2::int, $3::int, $4::int)",
            args![user, v.version_escrow as i32, v.version_general as i32, v.version_unassigned as i32]).await?;
        Ok(v)
    }

    pub async fn increment_version(&self, user: i64, v: Version) -> R<VersionInfo> {
        self.increment_version_on(self.db.as_ref(), user, v).await
    }

    pub async fn increment_version_on(&self, c: &impl Q, user: i64, v: Version) -> R<VersionInfo> {
        let rows = c.rows("INSERT INTO hut_version_info (user_id, escrow_version, general_version, unassigned_version) \
            VALUES ($1::bigint, 1, 1, 1) ON CONFLICT (user_id) DO UPDATE SET \
            escrow_version = CASE WHEN $2 = 'Escrow' THEN hut_version_info.escrow_version + 1 ELSE hut_version_info.escrow_version END, \
            general_version = CASE WHEN $2 = 'General' THEN hut_version_info.general_version + 1 ELSE hut_version_info.general_version END, \
            unassigned_version = CASE WHEN $2 = 'Unassigned' THEN hut_version_info.unassigned_version + 1 ELSE hut_version_info.unassigned_version END \
            RETURNING escrow_version, general_version, unassigned_version", args![user, v.name()]).await?;
        Ok(rows.first().map(version_of).unwrap_or(VersionInfo { version_escrow: 1, version_general: 1, version_unassigned: 1 }))
    }

    // ---- names ----

    /// Held until the transaction ends: one club is named at a time, so that two cannot both find a name free.
    pub async fn lock_names(&self, tx: &impl Q) -> R<()> {
        tx.exec("SELECT pg_advisory_xact_lock(103)", &[]).await?;
        Ok(())
    }

    /// The player's own reservation (a club creation that did not finish) does not count.
    pub async fn team_name_available(&self, c: &impl Q, name: &str, user: i64) -> R<bool> {
        let r = c.rows("SELECT COUNT(*) FROM hut_name_reservations WHERE LOWER(team_name) = LOWER($1) \
            AND set_free = false AND user_id <> $2::bigint", &[name, &user.to_string()]).await?;
        Ok(r[0].get::<_, i64>(0) == 0)
    }

    /// True the first time only, for good (resetUser keeps hut_credit_grants), and only for the
    /// player's first club: one with at most one reservation of theirs.
    pub async fn claim_starting_credits(&self, user: i64) -> R<bool> {
        let r = self.db.rows("INSERT INTO hut_credit_grants (user_id) SELECT $1::bigint \
            WHERE (SELECT COUNT(*) FROM hut_name_reservations WHERE user_id = $1::bigint) <= 1 \
            ON CONFLICT (user_id) DO NOTHING RETURNING 1", args![user]).await?;
        Ok(r.len() == 1)
    }

    pub async fn insert_name_reservation(&self, c: &impl Q, user: i64, user_name: &str, team: &str, abbreviation: &str) -> R<()> {
        c.exec("INSERT INTO hut_name_reservations (user_id, user_name, team_name, team_abbreviation) VALUES ($1::bigint, $2, $3, $4)",
            &[&user.to_string(), user_name, team, abbreviation]).await?;
        Ok(())
    }

    // ---- cards ----

    /// One of the user's cards, with its deck; an empty card (id 0) when it is not theirs.
    pub async fn card_of(&self, card_id: i64, user: i64) -> R<(CardData, DeckType)> {
        let rows = self.db.rows("SELECT * FROM hut_cards WHERE card_id = $1::bigint AND user_id = $2::bigint", args![card_id, user]).await?;
        Ok(rows.first().map(|r| (self.card(r), DeckType(col::<i32>(r, "deck_type") as u32)))
            .unwrap_or((CardData::default(), DeckType::CARDHOUSE_DECK_INVALID)))
    }

    /// One of the caller's cards, or the request fails (gone, or another club's).
    pub async fn owned_card(&self, card_id: i64, user: i64) -> R<(CardData, DeckType)> {
        let c = self.card_of(card_id, user).await?;
        if c.0.card_id == 0 {
            return code(ERR_UNKNOWN);
        }
        Ok(c)
    }

    /// A card whoever owns it, as `viewer`'s club would have it: only to show it (a listing), never to change it.
    pub async fn any_card(&self, card_id: i64, viewer: i64) -> R<CardData> {
        let rows = self.db.rows("SELECT * FROM hut_cards WHERE card_id = $1::bigint", args![card_id]).await?;
        Ok(rows.first().map(|r| self.card_for(r, viewer)).unwrap_or_default())
    }

    /// `club`'s cards by id in one query, in the order asked (an empty card for one that is missing).
    pub async fn cards(&self, ids: &[i64], club: i64, deck_type: Option<DeckType>) -> R<Vec<CardData>> {
        self.cards_by_id(ids, Some(club), deck_type, club).await
    }

    /// Cards by id whoever owns them (viewCards, offers), as `viewer`'s club would have them: only to show them.
    pub async fn any_cards(&self, ids: &[i64], viewer: i64) -> R<Vec<CardData>> {
        self.cards_by_id(ids, None, None, viewer).await
    }

    async fn cards_by_id(&self, ids: &[i64], owner: Option<i64>, deck_type: Option<DeckType>, coach_of: i64) -> R<Vec<CardData>> {
        let mut sql = String::from("SELECT * FROM hut_cards WHERE card_id = ANY($1::bigint[])");
        let mut a = vec![arr(ids)];
        if let Some(o) = owner {
            a.push(o.to_string());
            sql += &format!(" AND user_id = ${}::bigint", a.len());
        }
        if let Some(d) = deck_type {
            a.push(deck(d).to_string());
            sql += &format!(" AND deck_type = ${}::int", a.len());
        }
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        let found: HashMap<i64, CardData> = self.db.rows(&sql, &a).await?.iter().map(|r| {
            let c = self.card_for(r, coach_of);
            (c.card_id, c)
        }).collect();
        Ok(ids.iter().map(|id| found.get(id).cloned().unwrap_or_default()).collect())
    }

    /// The user's card of this card db id (a trophy is looked up so), deck GENERAL when none.
    pub async fn card_by_db_id(&self, db_id: u32, user: i64) -> R<(CardData, DeckType)> {
        let rows = self.db.rows("SELECT * FROM hut_cards WHERE db_id = $1::int AND user_id = $2::bigint", args![db_id as i32, user]).await?;
        Ok(rows.first().map(|r| (self.card(r), DeckType(col::<i32>(r, "deck_type") as u32)))
            .unwrap_or((CardData::default(), DeckType::CARDHOUSE_DECK_GENERAL)))
    }

    /// The card db ids from `lo` to `hi` the club owns (each once).
    pub async fn owned_db_ids(&self, user: i64, lo: i32, hi: i32) -> R<Vec<i32>> {
        let rows = self.db.rows("SELECT DISTINCT db_id FROM hut_cards WHERE user_id = $1::bigint AND db_id BETWEEN $2::int AND $3::int",
            args![user, lo, hi]).await?;
        Ok(rows.iter().map(|r| col::<i32>(r, "db_id")).collect())
    }

    pub async fn card_list(&self, user: i64, d: DeckType, state: CardState) -> R<Vec<CardData>> {
        let rows = self.db.rows("SELECT * FROM hut_cards WHERE user_id = $1::bigint AND deck_type = $2::int AND state_id = $3::smallint",
            args![user, deck(d), state.0]).await?;
        Ok(rows.iter().map(|r| self.card(r)).collect())
    }

    pub async fn has_player_cards(&self, user: i64) -> R<bool> {
        let r = self.db.rows("SELECT EXISTS (SELECT 1 FROM hut_cards WHERE user_id = $1::bigint AND sub_type <= 5)", args![user]).await?;
        Ok(r[0].get(0))
    }

    /// New cards the collection already holds (by card db id).
    pub async fn find_duplicates(&self, user: i64, new: &[CardData]) -> R<Vec<CardIdPair>> {
        let held = self.collection_copies(self.db.as_ref(), user, new).await?;
        Ok(duplicate_pairs(&held, new))
    }

    /// The collection's (card db id, card id) of these cards' db ids.
    pub async fn collection_copies(&self, c: &impl Q, user: i64, new: &[CardData]) -> R<Vec<(u32, i64)>> {
        let rows = c.rows("SELECT card_id, db_id FROM hut_cards WHERE user_id = $1::bigint AND db_id = ANY($2::int[]) AND deck_type = 7",
            args![user, arr(new.iter().map(|c| c.card_db_id as i32))]).await?;
        Ok(rows.iter().map(|r| (col::<i32>(r, "db_id") as u32, col(r, "card_id"))).collect())
    }

    /// HutCardFactory.CreateOrUpdateCard: a new card when its id is 0; an existing one only for its
    /// owner and not while up for trade, else the request fails (ERR_UNKNOWN). An update leaves the
    /// card's training alone (as read it holds its coach's too: coach.rs; set_training saves it).
    pub async fn save_card(&self, c: &impl Q, mut card: CardData, owner: i64, deck_type: Option<DeckType>) -> R<CardData> {
        let v = |l: &Option<Vec<i32>>| arr(l.as_deref().unwrap_or_default());
        let mut a: Vec<String> = vec![
            owner.to_string(),
            arr(card.attributes.as_deref().unwrap_or_default()),
            card.card_state_id.0.to_string(),
            card.card_db_id.to_string(),
            card.formation_id.to_string(),
            card.free.to_string(),
            card.career_remaining.to_string(),
            card.injury_games.to_string(),
            card.injury_type.to_string(),
            card.max_training_cards_can_apply.to_string(),
            card.number_of_owners.to_string(),
            card.preferred_position_id.to_string(),
            card.discard_price.to_string(),
            card.rare_flag.to_string(),
            card.rating.to_string(),
            card.salary_cap.to_string(),
            v(&card.list_stats),
            card.card_sub_type_id.0.to_string(),
            card.team_id.to_string(),
            v(&card.list_training_cards),
            card.uses_remaining.to_string(),
        ];
        let types = "$1::bigint, $2::smallint[], $3::smallint, $4::bigint, $5::smallint, $6::smallint, $7::smallint, $8::smallint, \
            $9::smallint, $10::smallint, $11::smallint, $12::smallint, $13::smallint, $14::smallint, $15::smallint, $16::int, \
            $17::int[], $18::smallint, $19::int, $20::int[], $21::smallint";
        let sql = if card.card_id == 0 {
            a.push(super::now().to_string());
            let (dc, dv) = match deck_type {
                Some(d) => {
                    a.push(deck(d).to_string());
                    (", deck_type", ", $23::int")
                }
                None => ("", ""),
            };
            format!("INSERT INTO hut_cards (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, \
                injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, \
                team_id, list_training_cards, uses_remaining, date_issued{dc}) VALUES ({types}, $22::bigint{dv}) RETURNING card_id")
        } else {
            a.push(card.card_id.to_string());
            let dset = match deck_type {
                Some(d) => {
                    a.push(deck(d).to_string());
                    ", deck_type = $23::int"
                }
                None => "",
            };
            format!("WITH v (user_id, attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, injury_type, morale, \
                owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, team_id, \
                list_training_cards, uses_remaining) AS (VALUES ({types})) \
                UPDATE hut_cards h SET attributes = v.attributes, state_id = v.state_id, db_id = v.db_id, formation_id = v.formation_id, \
                free = v.free, career_remaining = v.career_remaining, injury_games = v.injury_games, injury_type = v.injury_type, \
                morale = v.morale, owners = v.owners, preferred_position_id = v.preferred_position_id, discard_price = v.discard_price, \
                rare_flag = v.rare_flag, rating = v.rating, salary_cap = v.salary_cap, list_stats = v.list_stats, sub_type = v.sub_type, \
                team_id = v.team_id, uses_remaining = v.uses_remaining{dset} \
                FROM v WHERE h.card_id = $22::bigint AND h.user_id = v.user_id AND h.state_id <> 4 RETURNING h.card_id")
        };
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        let rows = c.rows(&sql, &a).await?;
        card.card_id = match rows.first() {
            Some(r) => r.get(0),
            None => return code(ERR_UNKNOWN),
        };
        Ok(card)
    }

    /// New cards (card id 0) in one statement, as save_card would make them one by one: a pack's
    /// cards were an INSERT each, over half of PostgreSQL's time in the HUT bench. Each row takes its
    /// id from the sequence beside its position (`ids`), so the ids come back in the cards' order.
    pub async fn insert_cards(&self, c: &impl Q, mut cards: Vec<CardData>, owner: i64, deck_type: DeckType) -> R<Vec<CardData>> {
        if cards.is_empty() {
            return Ok(cards);
        }
        // A text[] of array literals, each quoted: {"{1,2}","{}"}.
        fn lists<T: std::fmt::Display>(cards: &[CardData], f: impl Fn(&CardData) -> Option<&[T]>) -> String {
            arr(cards.iter().map(|c| format!("\"{}\"", arr(f(c).unwrap_or_default()))))
        }
        let a = [
            owner.to_string(),
            lists(&cards, |c| c.attributes.as_deref()),
            arr(cards.iter().map(|c| c.card_state_id.0)),
            arr(cards.iter().map(|c| c.card_db_id)),
            arr(cards.iter().map(|c| c.formation_id)),
            arr(cards.iter().map(|c| c.free)),
            arr(cards.iter().map(|c| c.career_remaining)),
            arr(cards.iter().map(|c| c.injury_games)),
            arr(cards.iter().map(|c| c.injury_type)),
            arr(cards.iter().map(|c| c.max_training_cards_can_apply)),
            arr(cards.iter().map(|c| c.number_of_owners)),
            arr(cards.iter().map(|c| c.preferred_position_id)),
            arr(cards.iter().map(|c| c.discard_price)),
            arr(cards.iter().map(|c| c.rare_flag)),
            arr(cards.iter().map(|c| c.rating)),
            arr(cards.iter().map(|c| c.salary_cap)),
            lists(&cards, |c| c.list_stats.as_deref()),
            arr(cards.iter().map(|c| c.card_sub_type_id.0)),
            arr(cards.iter().map(|c| c.team_id)),
            lists(&cards, |c| c.list_training_cards.as_deref()),
            arr(cards.iter().map(|c| c.uses_remaining)),
            super::now().to_string(),
            deck(deck_type).to_string(),
        ];
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        let rows = c.rows("WITH u AS (SELECT * FROM unnest($2::text[], $3::smallint[], $4::bigint[], $5::smallint[], $6::smallint[], \
                $7::smallint[], $8::smallint[], $9::smallint[], $10::smallint[], $11::smallint[], $12::smallint[], $13::smallint[], \
                $14::smallint[], $15::smallint[], $16::int[], $17::text[], $18::smallint[], $19::int[], $20::text[], $21::smallint[]) \
                WITH ORDINALITY AS u (attributes, state_id, db_id, formation_id, free, career_remaining, injury_games, injury_type, \
                morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, list_stats, sub_type, team_id, \
                list_training_cards, uses_remaining, ord)), \
            ids AS MATERIALIZED (SELECT u.*, nextval(pg_get_serial_sequence('hut_cards', 'card_id')) AS card_id FROM u), \
            ins AS (INSERT INTO hut_cards (card_id, user_id, attributes, state_id, db_id, formation_id, free, career_remaining, \
                injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
                list_stats, sub_type, team_id, list_training_cards, uses_remaining, date_issued, deck_type) \
                SELECT card_id, $1::bigint, attributes::smallint[], state_id, db_id, formation_id, free, career_remaining, \
                injury_games, injury_type, morale, owners, preferred_position_id, discard_price, rare_flag, rating, salary_cap, \
                list_stats::int[], sub_type, team_id, list_training_cards::int[], uses_remaining, $22::bigint, $23::int FROM ids) \
            SELECT card_id FROM ids ORDER BY ord", &a).await?;
        if rows.len() != cards.len() {
            return other(format!("insert_cards: {} ids for {} cards", rows.len(), cards.len()));
        }
        for (card, r) in cards.iter_mut().zip(&rows) {
            card.card_id = r.get(0);
        }
        Ok(cards)
    }

    pub async fn update_card(&self, card: CardData, owner: i64, deck_type: Option<DeckType>) -> R<CardData> {
        self.save_card(self.db.as_ref(), card, owner, deck_type).await
    }

    /// A new player card from fcc_playercards, not saved yet.
    pub fn build_player_card(&self, s: &Statics, db_id: u32) -> R<CardData> {
        let r = s.player(db_id)?;
        let i = |n: usize| r[n];
        let attributes: Vec<u8> = (1..=8).map(|n| i(n) as u8).collect();
        let rating = i(0) as i16 as u8;
        let rare = i(13) as u8;
        let mut card = CardData {
            salary_cap: super::salary(&attributes),
            card_state_id: CardState::CARDHOUSE_CARDSTATE_FREE,
            card_db_id: db_id,
            formation_id: i(9) as u8,
            career_remaining: attributes[7],
            injury_games: i(10) as u8,
            injury_type: i(11) as u8,
            number_of_owners: 1,
            max_training_cards_can_apply: attributes[6],
            preferred_position_id: i(12) as u8,
            discard_price: 0,
            rare_flag: rare,
            rating,
            grade: super::grade(rating, rare),
            list_stats: Some(vec![0; STAT_SLOTS]),
            card_sub_type_id: CardSubType(i(14) as i16),
            date_issued: super::now(),
            team_id: i(15) as u32,
            list_training_cards: Some(vec![]),
            uses_remaining: super::PLAYER_CONTRACTS,
            attributes: Some(attributes),
            ..Default::default()
        };
        self.complete(&mut card);
        Ok(card)
    }

    /// A new card that is not a player, not saved yet.
    pub fn build_non_player_card(&self, s: &Statics, db_id: u32, t: CardSubType, formation: u8) -> R<CardData> {
        let attributes = s.consumable_attributes(db_id, t)?;
        // An attribute training card (51-62) and a health card show "+N" from STAT[3], not from
        // their attributes; a Change Team card shows the team of that number.
        let face = (matches!(t.0, 51..=62) || t == super::CHANGE_TEAM || super::HEALING_TYPES.contains(&t)) && !attributes.is_empty();
        let rare = (t == super::CHANGE_TEAM) as u8;
        let mut card = CardData {
            list_stats: Some(if face { vec![0, 0, 0, attributes[0] as i32, 0, 0] } else { vec![] }),
            attributes: Some(attributes),
            card_state_id: CardState::CARDHOUSE_CARDSTATE_FREE,
            card_db_id: db_id,
            formation_id: formation,
            preferred_position_id: t.0 as u8,
            rare_flag: rare,
            grade: super::grade(0, rare),
            card_sub_type_id: t,
            date_issued: super::now(),
            team_id: s.team_id(db_id) as u32,
            list_training_cards: Some(vec![]),
            uses_remaining: if super::TROPHY_TYPES.contains(&t) { 1 } else { 0 },
            ..Default::default()
        };
        self.complete(&mut card);
        Ok(card)
    }

    /// A Change Team card used on a player card, both the user's and neither up for trade: the player
    /// card is on `team` (and stays on it when a new card set loads: schema.rs ORPHANS) and the consumable
    /// is gone, or nothing happens (false): the player is on that team already, or it is no player card.
    pub async fn change_team(&self, user: i64, card_id: i64, consumable: i64, team: i32) -> R<bool> {
        let r = self.db.rows("WITH target AS (SELECT card_id FROM hut_cards WHERE card_id = $2::bigint AND user_id = $1::bigint \
                AND state_id <> 4 AND sub_type <= 5 AND team_id <> $4::int FOR UPDATE), \
            used AS (DELETE FROM hut_cards WHERE card_id = $3::bigint AND user_id = $1::bigint AND state_id <> 4 \
                AND EXISTS (SELECT 1 FROM target) RETURNING 1) \
            UPDATE hut_cards h SET team_id = $4::int, changed_team = $4::int FROM target \
            WHERE h.card_id = target.card_id AND EXISTS (SELECT 1 FROM used) RETURNING 1",
            args![user, card_id, consumable, team]).await?;
        Ok(r.len() == 1)
    }

    pub async fn create_non_player_card(&self, owner: i64, db_id: u32, t: CardSubType) -> R<CardData> {
        let d = if super::TROPHY_TYPES.contains(&t) { DECK_STICKERBOOK } else { DeckType::CARDHOUSE_DECK_UNASSIGNED };
        let c = self.build_non_player_card(&*self.statics().await?, db_id, t, 0)?;
        self.update_card(c, owner, Some(d)).await
    }

    /// A club's jerseys and logos stay in its collection: one sent to the trade pile comes back, one
    /// made active in a state the server did not give is freed; one up for trade is left to it.
    pub async fn keep_kits_and_badges_in_collection(&self, owner: i64) -> R<()> {
        self.db.exec("UPDATE hut_cards SET deck_type = 7, state_id = CASE WHEN state_id IN (1, 100, 101, 102, 104) \
            THEN state_id ELSE 1 END WHERE user_id = $1::bigint AND sub_type IN (11, 13) AND state_id <> 4 \
            AND (deck_type <> 7 OR state_id NOT IN (1, 100, 101, 102, 104))", args![owner]).await?;
        Ok(())
    }

    /// A club with no logo gets its owner's favourite team's logo and regular home and away jerseys,
    /// made active, in its collection (HutFavoriteTeam.GiveIfNone). The game sends the team with
    /// createPack as DCID 0x7F000000 | team (0-31); any other DCID gives nothing.
    pub async fn give_favourite_team(&self, owner: i64, dcid: u32) -> R<()> {
        let team = dcid & 0xFF;
        if dcid & 0xFFFF_FF00 != 0x7F00_0000 || team >= 32 {
            return Ok(());
        }
        if !self.db.rows("SELECT 1 FROM hut_cards WHERE user_id = $1::bigint AND sub_type = 13 LIMIT 1", args![owner]).await?.is_empty() {
            return Ok(());
        }
        let rows = self.db.rows("(SELECT carddbid::bigint, 13, 0 FROM fcc_badges WHERE teamid = $1::int ORDER BY carddbid LIMIT 1) \
            UNION ALL (SELECT carddbid::bigint, 11, 0 FROM fcc_kitcards WHERE teamid = $1::int AND NOT isaway AND NOT alternative \
                ORDER BY carddbid LIMIT 1) \
            UNION ALL (SELECT carddbid::bigint, 11, 1 FROM fcc_kitcards WHERE teamid = $1::int AND isaway AND NOT alternative \
                ORDER BY carddbid LIMIT 1)", args![team]).await?;
        let s = self.statics().await?;
        let mut given = Vec::new();
        for r in rows {
            let (db_id, t, away) = (r.get::<_, i64>(0) as u32, CardSubType(r.get::<_, i32>(1) as i16), r.get::<_, i32>(2) as u8);
            let state = if t == CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_BADGE {
                CardState::CARDHOUSE_CARDSTATE_ACTIVE_BADGE
            } else if away == 1 {
                CardState::CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT
            } else {
                CardState::CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT
            };
            given.push(db_id.to_string());
            let card = CardData {
                attributes: Some(vec![]),
                card_state_id: state,
                card_db_id: db_id,
                formation_id: away,
                preferred_position_id: t.0 as u8,
                grade: 1,
                list_stats: Some(vec![]),
                card_sub_type_id: t,
                date_issued: super::now(),
                team_id: s.team_id(db_id) as u32,
                list_training_cards: Some(vec![]),
                ..Default::default()
            };
            self.update_card(card, owner, Some(DECK_STICKERBOOK)).await?;
        }
        log_info!("CardHouseComponent", "HUT: club {owner} gets favourite team {team}'s logo and jerseys ({})", given.join(", "));
        Ok(())
    }

    // ---- counts (the collection screens) ----
    //
    // A player card on a Change Team card's team stays in his own team's folder, as the game's
    // help says: OWN_TEAM, not `team_id`, wherever My Collection sorts cards by team.

    pub async fn card_count(&self, user: i64, d: DeckType, formation: Option<u8>, legends: bool, types: &[CardSubType]) -> R<i32> {
        let mut sql = String::from("SELECT COUNT(*) FROM hut_cards WHERE user_id = $1::bigint AND deck_type = $2::int");
        let mut a = vec![user.to_string(), deck(d).to_string()];
        if let Some(f) = formation {
            a.push(f.to_string());
            sql += &format!(" AND formation_id = ${}::smallint", a.len());
        }
        if legends {
            sql += " AND (db_id >> 28) & 7 = 2";
        }
        if !types.is_empty() {
            a.push(sub_types(types));
            sql += &format!(" AND sub_type = ANY(${}::smallint[])", a.len());
        }
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        Ok(self.db.rows(&sql, &a).await?[0].get::<_, i64>(0) as i32)
    }

    /// Each team's cards of these sub types in one league, in the order PostgreSQL groups them.
    pub async fn team_card_counts(&self, user: i64, league: i32, d: DeckType, types: &[CardSubType]) -> R<Vec<(i32, i32)>> {
        let rows = self.db.rows(&format!("SELECT l.teamid::int AS team_id, COUNT(*) FROM hut_cards h INNER JOIN fcc_leagues l ON {OWN_TEAM} = l.teamid \
            WHERE h.user_id = $1::bigint AND l.leagueid = $2::int AND h.deck_type = $3::int AND h.sub_type = ANY($4::smallint[]) \
            GROUP BY l.teamid"), args![user, league, deck(d), sub_types(types)]).await?;
        Ok(rows.iter().map(|r| (col::<i32>(r, "team_id"), r.get::<_, i64>(1) as i32)).collect())
    }

    /// Each league's (players, kits, badges) at once; a league with none is missing.
    pub async fn league_card_counts(&self, user: i64, d: DeckType) -> R<HashMap<i32, (i32, i32, i32)>> {
        let rows = self.db.rows(&format!("SELECT l.leagueid::int, COUNT(*) FILTER (WHERE h.sub_type = ANY($3::smallint[])), \
            COUNT(*) FILTER (WHERE h.sub_type = 11), COUNT(*) FILTER (WHERE h.sub_type = 13) \
            FROM hut_cards h INNER JOIN fcc_leagues l ON {OWN_TEAM} = l.teamid \
            WHERE h.user_id = $1::bigint AND h.deck_type = $2::int GROUP BY l.leagueid"),
            args![user, deck(d), sub_types(&super::PLAYER_TYPES)]).await?;
        Ok(rows.iter().map(|r| (r.get::<_, Option<i32>>(0).unwrap_or(0),
            (r.get::<_, i64>(1) as i32, r.get::<_, i64>(2) as i32, r.get::<_, i64>(3) as i32))).collect())
    }

    /// stickerBookSearch: the caller's collection, filtered as the game asks.
    pub async fn sticker_search(&self, user: i64, q: &StickerBookSearchRequest) -> R<Vec<CardData>> {
        let mut sql = format!("SELECT h.* FROM hut_cards h LEFT JOIN fcc_leagues l ON {OWN_TEAM} = l.teamid \
            WHERE h.user_id = $1::bigint AND h.deck_type = $2::int");
        let mut a = vec![user.to_string(), deck(DECK_STICKERBOOK).to_string()];
        let mut add = |sql: &mut String, frag: &str, v: String| {
            a.push(v);
            *sql += &frag.replace('#', &format!("${}", a.len()));
        };
        let one = |t: CardSubType| Some(vec![t]);
        let filter: Option<Vec<CardSubType>> = match q.collection_search_card_type.0 {
            0 => None,
            3 => one(CardSubType::CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH),
            101 => one(CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_BADGE),
            // My Collection > Jerseys: home and away.
            102 => one(CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT),
            103 => one(CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_STADIUM),
            130..=135 => one(CardSubType((q.collection_search_card_type.0 - 130) as i16)),
            136 => Some(super::FIELD_PLAYER_TYPES.to_vec()),
            1 => Some(super::PLAYER_TYPES.to_vec()),
            // Golden Tickets: there are none here.
            15 => Some(vec![]),
            6 => Some(super::consumable_types()),
            110 => one(CardSubType::CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_OFFLINE),
            111 => one(CardSubType::CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_ONLINE),
            112 => one(CardSubType::CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_LIVE),
            113 => one(CardSubType::CARDHOUSE_CARD_TYPE_UNLOCKS_TROPHY_PLAYOFF),
            // The card's design, bits 28-30 of its id: 1 Team of the Week (the Legacy cards), 2 legends.
            137 => {
                sql += " AND (db_id >> 28) & 7 = 1";
                None
            }
            138 => {
                sql += " AND (db_id >> 28) & 7 = 2";
                None
            }
            other_type => return other(format!("stickerBookSearch type {other_type} not implemented")),
        };
        if let Some(f) = filter {
            add(&mut sql, " AND sub_type = ANY(#::smallint[])", sub_types(&f));
        }
        if q.card_state == CardState::CARDHOUSE_CARDSTATE_SEARCH_ACTIVE {
            add(&mut sql, " AND state_id = ANY(#::smallint[])", arr(super::ACTIVE_STATES.iter().map(|s| s.0)));
        }
        if q.league_id >= 0 {
            add(&mut sql, " AND l.leagueid = #::int", q.league_id.to_string());
        }
        if q.team_id >= 0 {
            add(&mut sql, " AND l.teamid = #::int", q.team_id.to_string());
        }
        sql += " ORDER BY rating DESC";
        if q.num_retrieve > 0 {
            add(&mut sql, " LIMIT #::bigint", q.num_retrieve.to_string());
        }
        if q.start > 0 {
            add(&mut sql, " OFFSET #::bigint", q.start.to_string());
        }
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        Ok(self.db.rows(&sql, &a).await?.iter().map(|r| self.card(r)).collect())
    }

    // ---- squads ----

    /// The club's squads in brief, the active one first.
    pub async fn squad_list(&self, user: i64) -> R<Vec<SquadSmall>> {
        let rows = self.db.rows("SELECT s.squad_id, s.squad_name, s.chemistry, s.formation_id, s.star_rating FROM hut_squad_info AS s \
            INNER JOIN hut_gamer_info AS g ON s.user_id = g.user_id WHERE s.user_id = $1::bigint ORDER BY s.active DESC", args![user]).await?;
        Ok(rows.iter().map(|r| SquadSmall {
            squad_id: col(r, "squad_id"),
            squad_name: Some(col(r, "squad_name")),
            chemistry: col::<i32>(r, "chemistry") as u32,
            formation: col::<i32>(r, "formation_id") as u32,
            rating: col::<i32>(r, "star_rating") as u32,
        }).collect())
    }

    /// One of the user's squads with its cards (made the active one when asked; only when the squad is
    /// the user's: a squad id that is not left every squad inactive, and the club was then never an
    /// offline opponent).
    pub async fn squad(&self, user: i64, squad_id: i32, make_active: bool) -> R<Option<SquadInfo>> {
        // Only the squads whose flag changes: loading the active squad writes nothing, so it does not
        // wait for a WAL flush (most of a write's time under load).
        let rows = self.db.rows("WITH updated AS (UPDATE hut_squad_info SET active = (squad_id = $2::int) \
                WHERE user_id = $1::bigint AND $3::boolean = true AND active IS DISTINCT FROM (squad_id = $2::int) \
                AND EXISTS (SELECT 1 FROM hut_squad_info o WHERE o.user_id = $1::bigint AND o.squad_id = $2::int)) \
            SELECT s.*, g.team_abbreviation FROM hut_squad_info AS s INNER JOIN hut_gamer_info AS g ON s.user_id = g.user_id \
            WHERE s.user_id = $1::bigint AND s.squad_id = $2::int", args![user, squad_id, make_active]).await?;
        let Some(r) = rows.first() else { return Ok(None) };
        let players: Vec<i64> = col(r, "players");
        let list = |s| self.card_list(user, DECK_STICKERBOOK, s);
        // At once, each on the next shared connection: one at a time, they queued behind every other
        // club's queries six times (C# runs the four lists at once too).
        let (players, logo, home, away, stadium, (manager, _)) = tokio::try_join!(
            self.cards(&players, user, Some(DECK_STICKERBOOK)),
            list(CardState::CARDHOUSE_CARDSTATE_ACTIVE_BADGE),
            list(CardState::CARDHOUSE_CARDSTATE_ACTIVE_HOME_KIT),
            list(CardState::CARDHOUSE_CARDSTATE_ACTIVE_AWAY_KIT),
            list(CardState::CARDHOUSE_CARDSTATE_ACTIVE_STADIUM),
            self.card_of(col(r, "manager"), user),
        )?;
        let first = |l: Vec<CardData>| l.into_iter().next().unwrap_or_default();
        let (logo, home, away, stadium) = (first(logo), first(home), first(away), first(stadium));
        Ok(Some(SquadInfo {
            chemistry: col::<i32>(r, "chemistry") as u32,
            chng: 0,
            formation_id: col::<i32>(r, "formation_id") as u32,
            jersey_away_db_id: away.card_db_id,
            jersey_home_db_id: home.card_db_id,
            jersey_home_asset: self.uniform_of(&home, false),
            jersey_away_asset: self.uniform_of(&away, true),
            lines: Some(col(r, "lines")),
            manager,
            squad_name: Some(col(r, "squad_name")),
            players: Some(players),
            star_rating: col::<i32>(r, "star_rating") as u32,
            squad_id: col(r, "squad_id"),
            stadium_db_id: stadium.card_db_id,
            team_abbreviation: Some(col(r, "team_abbreviation")),
            logo_card_db_id: logo.card_db_id,
        }))
    }

    /// Single Player's opponents: ten other clubs at random, each with its active squad (or its first, if
    /// none is active) of those that can take the ice (FULL_LINEUP). With none, the game offers only its own teams.
    /// The clubs are shuffled first, so only the first few lineups are looked at.
    pub async fn offline_opponents(&self, excluded: i64) -> R<Vec<OfflineOpponentTeam>> {
        let rows = self.db.rows(&format!("SELECT s.* FROM (SELECT user_id FROM (SELECT DISTINCT user_id FROM hut_squad_info WHERE user_id <> $1::bigint) d ORDER BY RANDOM()) u \
            CROSS JOIN LATERAL (SELECT s.* FROM hut_squad_info s WHERE s.user_id = u.user_id AND {FULL_LINEUP} ORDER BY s.active DESC, s.squad_id LIMIT 1) s LIMIT 10"), args![excluded]).await?;
        let mut out = Vec::new();
        for r in rows {
            let user: i64 = col(&r, "user_id");
            let logo = self.card_list(user, DECK_STICKERBOOK, CardState::CARDHOUSE_CARDSTATE_ACTIVE_BADGE).await?
                .first().map(|c| c.card_db_id).unwrap_or(0);
            let gamer = self.gamer_info(user).await?;
            out.push(OfflineOpponentTeam {
                logo_db_id: self.logo_of(logo),
                opponent_id: user,
                rating_defensive: col::<i32>(&r, "rating_def") as u8,
                rating_goalie: col::<i32>(&r, "rating_gk") as u8,
                rating_offensive: col::<i32>(&r, "rating_off") as u8,
                star_rating: col::<i32>(&r, "star_rating") as u8,
                squad_id: col(&r, "squad_id"),
                team_abbreviation: gamer.as_ref().and_then(|g| g.team_abbreviation.clone()),
                team_name: Some(gamer.and_then(|g| g.team_name).unwrap_or_else(|| col(&r, "squad_name"))),
                topt: 10,
            });
        }
        Ok(out)
    }

    /// Whether a squad can take the ice (FULL_LINEUP).
    pub async fn full_lineup(&self, user: i64, squad_id: i32) -> R<bool> {
        let r = self.db.rows(&format!("SELECT 1 FROM hut_squad_info s WHERE s.user_id = $1::bigint AND s.squad_id = $2::int AND {FULL_LINEUP}"),
            args![user, squad_id]).await?;
        Ok(!r.is_empty())
    }

    /// The game is about to read its squad: what it saves from then on is a change of what it has read. Asked before the
    /// squad itself, so a change the website makes in between is not taken for read.
    pub async fn reading_squad(&self, user: i64) -> R<()> {
        let r = self.db.rows("SELECT COALESCE(MAX(site_rev), 0) FROM hut_squad_info WHERE user_id = $1::bigint", args![user]).await?;
        self.clubs.lock().unwrap().entry(user).or_default().squad_rev = Some(r[0].get(0));
        Ok(())
    }

    pub async fn rename_squad(&self, name: &str, user: i64, squad_id: i32) -> R<i32> {
        let r = self.db.rows("UPDATE hut_squad_info SET squad_name = $1 WHERE squad_id = $2::int AND user_id = $3::bigint RETURNING squad_id",
            &[name, &squad_id.to_string(), &user.to_string()]).await?;
        r.first().map(|r| r.get(0)).ok_or(HutError::Code(ERR_UNKNOWN))
    }

    pub async fn delete_squad(&self, user: i64, squad_id: i32) -> R<()> {
        self.db.exec("DELETE FROM hut_squad_info WHERE squad_id = $1::int AND user_id = $2::bigint", args![squad_id, user]).await?;
        Ok(())
    }

    /// A copy of the active squad, a new squad (id 0; the first one is active), or one of the
    /// caller's squads changed. No row (not theirs, nothing to copy): ERR_UNKNOWN. The club's coach
    /// (its manager may be a new head coach) is read in the same statement, one round trip instead
    /// of two: the saved squad's when it is the active one, else the active squad's, which the
    /// statement leaves alone (its subqueries see the squads as they were before it).
    pub async fn save_squad(&self, q: &SquadSaveRequest, user: i64) -> R<i32> {
        let with_coach = |save: &str| format!("WITH saved AS ({save} RETURNING squad_id, manager, active) \
            SELECT s.squad_id, (SELECT ARRAY[c.attribute, c.amount]::int[] FROM hut_cards h JOIN fcc_headcoachcards c ON c.carddbid = h.db_id \
                WHERE h.user_id = $1::bigint AND h.card_id = CASE WHEN s.active THEN s.manager \
                ELSE (SELECT a.manager FROM hut_squad_info a WHERE a.user_id = $1::bigint AND a.active LIMIT 1) END LIMIT 1) \
            FROM saved s");
        let name = q.squad_name.clone().unwrap_or_default();
        let rows = if q.copy_current == 1 {
            self.db.rows(&with_coach("INSERT INTO hut_squad_info (user_id, chemistry, formation_id, lines, manager, squad_name, players, \
                    rating_def, rating_gk, rating_off, star_rating, active) \
                SELECT user_id, chemistry, formation_id, lines, manager, $2, players, rating_def, rating_gk, rating_off, star_rating, false \
                FROM hut_squad_info WHERE user_id = $1::bigint AND active = true"), &[&user.to_string(), &name]).await?
        } else {
            let players = match &q.players {
                Some(p) => arr(p),
                None => arr([0i64; 31]),
            };
            let a = [user.to_string(), (q.chemistry as i32).to_string(), (q.formation as i32).to_string(),
                arr(q.lines.as_deref().unwrap_or_default()), q.manager.to_string(), name, players, q.rating_defensive.to_string(),
                q.rating_goalies.to_string(), q.rating_offensive.to_string(), (q.star_rating as i32).to_string(), q.squad_id.to_string()];
            let mut a: Vec<&str> = a.iter().map(String::as_str).collect();
            if q.squad_id == 0 {
                self.db.rows(&with_coach("INSERT INTO hut_squad_info (user_id, chemistry, formation_id, lines, manager, squad_name, players, \
                        rating_def, rating_gk, rating_off, star_rating, active) \
                    SELECT $1::bigint, $2::int, $3::int, $4::int[], $5::bigint, $6, $7::bigint[], $8::int, $9::int, $10::int, $11::int, \
                        NOT EXISTS (SELECT 1 FROM hut_squad_info WHERE user_id = $1::bigint) WHERE $12::int = 0"), &a).await?
            } else {
                // Only a squad of the caller's that exists: a new squad always takes the next id. Its name stays: squadRename changes
                // it, and the one sent here can be from before the website renamed the team. A game that has not read the website's
                // last change to the squad would undo it with the squad it has in memory (web_lineup.rs).
                let read = self.clubs.lock().unwrap().get(&user).and_then(|c| c.squad_rev).unwrap_or(self.began).to_string();
                a.push(&read);
                self.db.rows(&with_coach("UPDATE hut_squad_info SET chemistry = $2::int, formation_id = $3::int, lines = $4::int[], \
                        manager = $5::bigint, squad_name = COALESCE(NULLIF(squad_name, ''), $6), players = $7::bigint[], rating_def = $8::int, rating_gk = $9::int, \
                        rating_off = $10::int, star_rating = $11::int \
                    WHERE squad_id = $12::int AND user_id = $1::bigint AND site_rev <= $13::bigint"), &a).await?
            }
        };
        let r = rows.first().ok_or(HutError::Code(ERR_UNKNOWN))?;
        let coach: Vec<i32> = r.get::<_, Option<Vec<i32>>>(1).unwrap_or_default();
        let v = |i: usize| coach.get(i).copied().unwrap_or(0);
        self.coaches.lock().unwrap().insert(user, super::coach::decode(v(0), v(1)));
        Ok(r.get(0))
    }

    // ---- deleting ----

    /// A card of the user's that is not up for trade, in one statement: false when there is none.
    pub async fn delete_card(&self, user: i64, card_id: i64) -> R<bool> {
        let r = self.db.rows("DELETE FROM hut_cards WHERE card_id = $1::bigint AND user_id = $2::bigint AND state_id <> 4 RETURNING 1",
            args![card_id, user]).await?;
        Ok(r.len() == 1)
    }

    /// resetUser: the whole club, but not while it has trades or offers open (false).
    pub async fn delete_club(&self, user: i64) -> R<bool> {
        let mut c = self.db.checkout().await?;
        let tx = c.transaction().await?;
        let u = user.to_string();
        let open = tx.rows("SELECT (SELECT COUNT(*) FROM hut_trade_info WHERE user_id = $1::bigint AND trade_state = 1) \
            + (SELECT COUNT(*) FROM hut_offer_info WHERE user_id = $1::bigint AND (offer_state = 1 OR offer_state = 7))", &[&u]).await?;
        if open[0].get::<_, i64>(0) > 0 {
            return Ok(false);
        }
        let team = tx.rows("SELECT team_name FROM hut_gamer_info WHERE user_id = $1::bigint", &[&u]).await?
            .first().and_then(|r| r.get::<_, Option<String>>(0));
        for t in ["hut_watching", "hut_offer_info", "hut_trade_info", "hut_cards", "hut_squad_info", "hut_gamer_info",
            "hut_version_info", "hut_general_info", "hut_tournaments"] {
            // A fixed list of this server's own table names.
            tx.exec(&format!("DELETE FROM {t} WHERE user_id = $1::bigint"), &[&u]).await?;
        }
        if let Some(team) = team {
            tx.exec("UPDATE hut_name_reservations SET deleted_at = CURRENT_TIMESTAMP WHERE LOWER(team_name) = LOWER($1) \
                AND deleted_at IS NULL", &[&team]).await?;
        }
        tx.commit().await?;
        Ok(true)
    }

    // ---- the friends screens ----

    /// The clubs with the most wins (stats[9] in SQL), numbered "01. name" to the limit's width.
    pub async fn team_stats(&self, limit: i32) -> R<Vec<FriendHistoryEntry>> {
        let rows = self.db.rows("SELECT g.user_id, g.stats, n.user_name FROM hut_general_info g \
            LEFT JOIN hut_name_reservations n ON g.user_id = n.user_id AND n.deleted_at IS NULL \
            ORDER BY g.stats[9] DESC LIMIT $1::int", args![limit]).await?;
        let width = limit.to_string().trim_start_matches('-').len();
        Ok(rows.iter().enumerate().map(|(i, r)| {
            let stats: Vec<i32> = col(r, "stats");
            let s = |n: usize| stats.get(n).copied().unwrap_or(0) as i16;
            let name = r.get::<_, Option<String>>("user_name").unwrap_or_else(|| "Unknown User".into());
            FriendHistoryEntry {
                losses: s(9),
                opponent_id: col::<i64>(r, "user_id") as u32 as i64,
                opponent_name: Some(format!("{:0width$}. {name}", i + 1)),
                over_time_losses: s(10),
                wins: s(8),
            }
        }).collect())
    }

    /// The games against one opponent from the HUT legacy reports (hut_reports_l, games_l).
    pub async fn friend_games(&self, user: i64, q: &GetFriendGameListRequest) -> R<Vec<FriendGameEntry>> {
        let rows = self.db.rows("SELECT mine.score::bigint, opp.score::bigint AS opp_score, mine.disc::bigint, mine.quit::bigint, \
                g.ot::bigint, g.shootout::bigint, EXTRACT(EPOCH FROM mine.created_at)::bigint AS played \
            FROM hut_reports_l mine INNER JOIN hut_reports_l opp ON mine.game_id = opp.game_id AND mine.user_id != opp.user_id \
            INNER JOIN games_l g ON mine.game_id = g.game_id \
            WHERE mine.user_id = $1::bigint AND opp.user_id = $2::bigint AND mine.score IS NOT NULL AND opp.score IS NOT NULL \
            ORDER BY mine.created_at DESC LIMIT $3::int", args![user, q.opponent_id, q.max_results]).await?;
        Ok(rows.iter().map(|r| {
            let i = |n: usize| r.get::<_, Option<i64>>(n).unwrap_or(0);
            let (mine, opp) = (i(0), i(1));
            let result = if i(2) == 1 {
                CardHouseGameResult::GAME_RESULT_DISC
            } else if i(3) == 1 {
                CardHouseGameResult::GAME_RESULT_QUIT
            } else if mine > opp {
                CardHouseGameResult::GAME_RESULT_WIN
            } else if i(4) == 1 || i(5) == 1 {
                CardHouseGameResult::GAME_RESULT_OT
            } else {
                CardHouseGameResult::GAME_RESULT_LOSS
            };
            FriendGameEntry { my_goals: mine as u8, opponents_goals: opp as u8, result, played_at: i(6) as u32 }
        }).collect())
    }

    // ---- tournaments ----

    pub async fn save_tournament(&self, user: i64, t: SaveTournamentType, data: &[u8]) -> R<()> {
        let hex: String = data.iter().map(|b| format!("{b:02x}")).collect();
        self.db.exec("INSERT INTO hut_tournaments (user_id, tournament_type, tournament_data) VALUES ($1::bigint, $2::int, $3::bytea) \
            ON CONFLICT (user_id, tournament_type) DO UPDATE SET tournament_data = EXCLUDED.tournament_data",
            args![user, t.0, format!("\\x{hex}")]).await?;
        Ok(())
    }

    pub async fn load_tournament(&self, user: i64, t: SaveTournamentType) -> R<Vec<u8>> {
        let r = self.db.rows("SELECT tournament_data FROM hut_tournaments WHERE user_id = $1::bigint AND tournament_type = $2::int",
            args![user, t.0]).await?;
        Ok(r.first().and_then(|r| r.get::<_, Option<Vec<u8>>>(0)).unwrap_or_default())
    }
}
