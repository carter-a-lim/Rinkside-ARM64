//! Equip Best Team (My Team > the Line Assistant button; online/client/hut/hut_lineup_assets.inc): the active squad gets the
//! club's best players and head coach. The game asks with a collection search of its own type (EQUIP_BEST), then loads the
//! squad and builds the lines itself (ION_FantasyTeam.BuildLines / ImproveChemistry), which orders them. Jerseys, logo and
//! arena are not the squad's and stay.

use std::collections::HashSet;

use blaze_proto::types::CardSubType;

use super::{code, col, Hut, ERR_UNKNOWN, R};
use crate::args;
use crate::db::arr;

/// The stickerBookSearch type that asks for it (the game's own end at 143).
pub const EQUIP_BEST: i32 = 900;

const FORWARDS: usize = 12;
const DEFENSEMEN: usize = 6;
const GOALIES: usize = 2;
const RESERVES: usize = 10;
/// A squad's places: 1-18 the skaters, 19-20 the goalies, then the reserves.
const PLACES: usize = 31;

struct Player {
    card: i64,
    kind: i16,
}

/// The best squad from players given best first.
fn pick(mut left: Vec<Player>) -> [i64; PLACES] {
    let mut take = |n: usize, fits: fn(i16) -> bool| -> Vec<i64> {
        let mut got = vec![];
        left.retain(|p| {
            let take = got.len() < n && fits(p.kind);
            if take {
                got.push(p.card);
            }
            !take
        });
        got
    };
    let mut skaters = take(FORWARDS, |k| k <= 2);
    skaters.extend(take(DEFENSEMEN, |k| k == 3 || k == 4));
    // A club short of one kind of skater dresses the other rather than leave a hole.
    skaters.extend(take(FORWARDS + DEFENSEMEN - skaters.len(), |k| k <= 4));
    let goalies = take(GOALIES, |k| k == 5);
    let reserves = take(RESERVES, |_| true);
    let mut places = [0; PLACES];
    for (at, cards) in [(0, skaters), (FORWARDS + DEFENSEMEN, goalies), (FORWARDS + DEFENSEMEN + GOALIES, reserves)] {
        places[at..at + cards.len()].copy_from_slice(&cards);
    }
    places
}

impl Hut {
    pub async fn equip_best(&self, user: i64) -> R<()> {
        // A player without contracts or injured cannot play: only when nobody else can.
        let rows = self.db.rows("SELECT card_id, db_id, sub_type FROM hut_cards \
            WHERE user_id = $1::bigint AND deck_type = 7 AND state_id <> 4 AND sub_type BETWEEN 0 AND 5 \
            ORDER BY (uses_remaining > 0 AND injury_games = 0) DESC, rating DESC, card_id", args![user]).await?;
        // One card of a player: the game refuses a second in a squad (the low 24 bits are the player).
        let mut seen = HashSet::new();
        let players = rows.iter().filter(|r| seen.insert(col::<i32>(r, "db_id") & 0xFF_FFFF))
            .map(|r| Player { card: col(r, "card_id"), kind: col(r, "sub_type") }).collect();

        let coaches = self.db.rows("SELECT h.card_id, c.attribute, c.amount, h.rating, (h.uses_remaining > 0) AS ready FROM hut_cards h \
            JOIN fcc_headcoachcards c ON c.carddbid = h.db_id \
            WHERE h.user_id = $1::bigint AND h.deck_type = 7 AND h.state_id <> 4 AND h.sub_type = $2::int",
            args![user, CardSubType::CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH.0]).await?;
        // The coach whose boosts add up to the most.
        let coach = coaches.iter().map(|r| {
            let boosts = super::coach::decode(col(r, "attribute"), col(r, "amount"));
            ((col::<bool>(r, "ready"), boosts.iter().sum::<i32>(), col::<i16>(r, "rating")), col::<i64>(r, "card_id"), boosts)
        }).max_by_key(|c| c.0);

        // No coach owned: the squad's stays as it is.
        let saved = self.db.rows("UPDATE hut_squad_info SET players = $2::bigint[], manager = CASE WHEN $3::bigint = 0 THEN manager ELSE $3::bigint END \
            WHERE user_id = $1::bigint AND active RETURNING squad_id",
            args![user, arr(pick(players)), coach.as_ref().map_or(0, |c| c.1)]).await?;
        if saved.is_empty() {
            return code(ERR_UNKNOWN);
        }
        if let Some((_, _, boosts)) = coach {
            self.coaches.lock().unwrap().insert(user, boosts);
        }
        Ok(())
    }
}
