//! My Team on the website (`POST /<id>/hut/lineup` and `/hut/dress`): the signed-in player's active squad, and each change the
//! game's own My Team can make to it (lineup.rs), saved as the game's squadSave would have it: places, lines, coach, chemistry and
//! ratings together.
//!
//! The game has the squad in memory while HUT is open and saves all of it at each change there, so the two can cross:
//! - a page that shows an older squad (`v`) is refused and shown the new one;
//! - a game that read the squad before the website's last change (`site_rev`) may not save over it (store.rs save_squad): it reads
//!   the squad again at the HUT hub and at My Team.
//!
//! What else could go wrong, each checked by `rinkside-blaze-harness hutsite`: a card sold, listed or somebody else's, a
//! request sent twice, a change while a sale takes the same card, no squad, a coach who is a player.

use blaze_proto::types::CardSubType;
use serde_json::{json, Value as Json};

use super::lineup::{Cards, Player, Squad, DRESSED};
use super::lineup_math::{line_chemistry, link, ratings, salary, team_chemistry, PLAYERS};
use super::site::NAME;
use super::web::{no, Told, NO_TEAM};
use super::{code, col, Hut, ERR_UNKNOWN, R};
use crate::args;
use crate::db::{arr, Q};
use crate::log::log_info;

/// The pairs of slots with a line between them, a forward line's (LW, C, RW) and a pair's with the starting goalie.
const FORWARD_LINKS: [(usize, usize); 3] = [(0, 1), (1, 2), (0, 2)];
const GOALIE: usize = 50;

struct Club {
    squad_id: i32,
    name: String,
    squad: Squad,
    coach: i64,
    /// The player cards that can play.
    cards: Cards,
    /// The same and the coaches, as the page shows them.
    shown: Vec<Json>,
    /// Each coach's boosts, by card id.
    coaches: std::collections::HashMap<i64, [i32; super::coach::VALUES]>,
}

/// None: no squad. `lock`: nobody else saves it until the transaction ends.
async fn read(c: &impl Q, user: i64, lock: bool) -> R<Option<Club>> {
    let squads = c.rows(&format!("SELECT squad_id, squad_name, players, lines, manager FROM hut_squad_info WHERE user_id = $1::bigint AND active \
        ORDER BY squad_id LIMIT 1{}", if lock { " FOR UPDATE" } else { "" }), args![user]).await?;
    let Some(s) = squads.first() else { return Ok(None) };
    let rows = c.rows(&format!("SELECT h.card_id, h.db_id, h.sub_type, h.rating, h.rare_flag, h.team_id, h.salary_cap, h.uses_remaining, h.injury_games, \
            h.attributes, h.list_training_cards, c.attribute AS mask, c.amount, CASE WHEN h.sub_type <= 5 THEN {NAME} \
                ELSE NULLIF(concat_ws(' ', c.firstname, c.lastname), '') END AS name \
        FROM hut_cards h LEFT JOIN fcc_playercards f ON f.carddbid = h.db_id AND h.sub_type <= 5 \
        LEFT JOIN fcc_headcoachcards c ON c.carddbid = h.db_id AND h.sub_type = $2::int \
        WHERE h.user_id = $1::bigint AND h.deck_type = 7 AND h.state_id <> 4 AND (h.sub_type BETWEEN 0 AND 5 OR h.sub_type = $2::int) \
        ORDER BY h.rating DESC, h.card_id"), args![user, CardSubType::CARDHOUSE_CARD_TYPE_STAFF_HEADCOACH.0]).await?;
    let (mut cards, mut shown, mut coaches) = (Cards::new(), vec![], std::collections::HashMap::new());
    for r in &rows {
        let (id, db_id, kind) = (col::<i64>(r, "card_id"), col::<i32>(r, "db_id") as u32, col::<i16>(r, "sub_type"));
        let (hand, style) = PLAYERS.players.get(&(db_id & 0xFF_FFFF)).copied().unwrap_or_default();
        let training: Vec<i32> = col(r, "list_training_cards");
        let training: [i32; 5] = std::array::from_fn(|i| training.get(i).copied().unwrap_or(0));
        let player = kind <= 5;
        shown.push(json!({"id": id, "db": db_id, "sub": kind, "rating": col::<i16>(r, "rating"), "rare": (col::<i16>(r, "rare_flag") != 0) as u8,
            "team": col::<i32>(r, "team_id"), "name": r.get::<_, Option<String>>("name"), "uses": col::<i16>(r, "uses_remaining"),
            "hurt": col::<i16>(r, "injury_games"), "salary": col::<i32>(r, "salary_cap") * 10, "hand": hand, "type": style,
            "attrs": if player { col::<Vec<i16>>(r, "attributes").into_iter().take(5).collect() } else { vec![] }, "training": training}));
        if player {
            cards.insert(id, Player { who: db_id & 0xFF_FFFF, kind, rating: col::<i16>(r, "rating") as i32, team: col(r, "team_id"),
                salary: col(r, "salary_cap"), hurt: col::<i16>(r, "injury_games") > 0, hand, style, training, ratings: PLAYERS.ratings(db_id) });
        } else {
            coaches.insert(id, super::coach::decode(col(r, "mask"), col(r, "amount")));
        }
    }
    let squad = Squad::read(&cards, &col::<Vec<i64>>(s, "players"), &col::<Vec<i32>>(s, "lines"));
    let coach = Some(col::<i64>(s, "manager")).filter(|m| coaches.contains_key(m)).unwrap_or(0);
    Ok(Some(Club { squad_id: col(s, "squad_id"), name: col(s, "squad_name"), squad, coach, cards, shown, coaches }))
}

impl Club {
    /// Names this squad as it stands (FNV-1a).
    fn version(&self) -> String {
        let all = std::iter::once(self.squad_id as i64).chain(self.squad.places).chain(self.squad.lines.iter().map(|l| *l as i64)).chain([self.coach]);
        let h = all.flat_map(i64::to_le_bytes).fold(0xcbf2_9ce4_8422_2325_u64, |h, b| (h ^ b as u64).wrapping_mul(0x100_0000_01b3));
        format!("{h:016x}")
    }

    fn boosts(&self) -> [i32; super::coach::VALUES] {
        self.coaches.get(&self.coach).copied().unwrap_or_default()
    }

    async fn best(&mut self, hut: &Hut, tx: &impl Q, user: i64) -> R<()> {
        let (places, coach) = hut.best(tx, user).await?;
        self.squad.places = places;
        self.coach = coach.unwrap_or(self.coach);
        // The Line Assistant takes the best of all 30 for each position by rating alone: a reserve who cannot play stays out of its sight.
        let out: std::collections::HashSet<i64> = self.shown.iter().filter(|c| c["uses"].as_i64() <= Some(0) || c["hurt"].as_i64() > Some(0))
            .filter_map(|c| c["id"].as_i64()).collect();
        let hidden: Vec<(usize, i64)> = (DRESSED..self.squad.places.len()).map(|i| (i, self.squad.places[i])).filter(|(_, c)| out.contains(c)).collect();
        hidden.iter().for_each(|(i, _)| self.squad.places[*i] = 0);
        self.squad.build(&self.cards);
        hidden.iter().for_each(|(i, c)| self.squad.places[*i] = *c);
        Ok(())
    }

    async fn save(&self, tx: &impl Q, user: i64) -> R<()> {
        let r = ratings(&self.cards, &self.squad, &self.boosts());
        tx.exec(&format!("UPDATE hut_squad_info SET players = $3::bigint[], lines = $4::int[], manager = $5::bigint, chemistry = $6::int, \
                rating_off = $7::int, rating_def = $8::int, rating_gk = $9::int, star_rating = $10::int, site_rev = {SITE_REV} \
            WHERE user_id = $1::bigint AND squad_id = $2::int"), args![user, self.squad_id, arr(self.squad.places), arr(self.squad.lines), self.coach,
            team_chemistry(&self.cards, &self.squad), r.offence, r.defence, r.goalies, r.star]).await?;
        Ok(())
    }

    fn json(&self, live: Option<&str>) -> Json {
        let (s, c) = (&self.squad, &self.cards);
        let r = ratings(c, s, &self.boosts());
        let forwards = (0..4).map(|n| FORWARD_LINKS.map(|(a, b)| link(c, s, 3 * n + a, 3 * n + b)));
        let pairs = (0..3).map(|n| 12 + 2 * n).map(|d| [link(c, s, d, d + 1), link(c, s, d, GOALIE), link(c, s, d + 1, GOALIE)]);
        json!({"v": self.version(), "name": self.name, "places": s.places[..30], "lines": s.lines[..], "coach": self.coach, "boosts": self.boosts(),
            "cards": self.shown, "salary": salary(c, s), "chemistry": team_chemistry(c, s),
            "line_chemistry": (0..7).map(|n| line_chemistry(c, s, n)).collect::<Vec<_>>(), "links": forwards.chain(pairs).collect::<Vec<_>>(),
            "offence": r.offence, "defence": r.defence, "goalies": r.goalies, "star": r.star, "live": live})
    }
}

/// `live`: what the player's game does now ("playing" or "open"), for the page to say when a change counts.
pub async fn lineup(hut: &Hut, user: i64, live: Option<&str>) -> R<Told> {
    match read(hut.db.as_ref(), user, false).await? {
        Some(club) => Ok(Ok(club.json(live))),
        None => no(NO_TEAM),
    }
}

/// One change (`j`: op, v, and what the op needs), and the squad after it.
pub async fn dress(hut: &Hut, user: i64, j: &Json, live: Option<&str>) -> R<Told> {
    let int = |k: &str| j[k].as_i64().unwrap_or(-1);
    let at = |k: &str| usize::try_from(int(k)).unwrap_or(usize::MAX);
    let card = int("card");
    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    // The lock the club's sales and packs take: a card on its way out is not put in the lineup.
    tx.query("SELECT 1 FROM hut_general_info WHERE user_id = $1 FOR UPDATE", &[&user]).await?;
    let Some(mut club) = read(&tx, user, true).await? else { return no(NO_TEAM) };
    if j["v"].as_str() != Some(club.version().as_str()) {
        return no("Your lineup has changed since. Here it is now.");
    }
    let done = match j["op"].as_str().unwrap_or("") {
        "swap" if at("a") < 52 && at("b") < 52 => club.squad.swap(at("a"), at("b")),
        "put" => club.squad.put(&club.cards, at("slot"), card),
        "reserve" => club.squad.reserve(&club.cards, at("slot"), card),
        "remove" => {
            club.squad.remove(card);
            Ok(())
        }
        "coach" if card == 0 || club.coaches.contains_key(&card) => {
            club.coach = card;
            Ok(())
        }
        "coach" => Err("This card isn't in your collection any more."),
        "best" => {
            club.best(hut, &tx, user).await?;
            Ok(())
        }
        _ => Err("The website asked for something it can't do. Reload the page."),
    };
    if let Err(why) = done {
        return no(why);
    }
    club.save(&tx, user).await?;
    tx.commit().await?;
    hut.coaches.lock().unwrap().insert(user, club.boosts());
    let dressed = club.squad.places[..DRESSED].iter().filter(|p| **p != 0).count();
    log_info!("HutWeb", "{user} changed the lineup on the website ({}, {dressed} dressed)", j["op"].as_str().unwrap_or(""));
    Ok(Ok(club.json(live)))
}

/// Equip Best Team pressed in the game, which reads the squad next. The lines too: it refuses to make its own while a slot is empty.
pub async fn equip_best(hut: &Hut, user: i64) -> R<()> {
    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    tx.query("SELECT 1 FROM hut_general_info WHERE user_id = $1 FOR UPDATE", &[&user]).await?;
    let Some(mut club) = read(&tx, user, true).await? else { return code(ERR_UNKNOWN) };
    club.best(hut, &tx, user).await?;
    club.save(&tx, user).await?;
    tx.commit().await?;
    hut.coaches.lock().unwrap().insert(user, club.boosts());
    Ok(())
}

/// The time of the website's change to a squad, later than any before it.
pub const SITE_REV: &str = "GREATEST(site_rev + 1, (EXTRACT(EPOCH FROM clock_timestamp()) * 1000000)::bigint)";
