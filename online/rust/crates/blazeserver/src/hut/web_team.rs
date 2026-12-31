//! A club's name and abbreviation changed from the website (web.rs has the rest). The game has no screen for it: it names a club once,
//! at its creation, by the rules of its fcc_createclub screen, which hold here too. It reads both at each entry to HUT (login), and
//! sends back the ones it remembers after the starter pack and the tutorial: store.rs set_gamer_info keeps the ones here.

use serde_json::{json, Value as Json};

use super::web::{no, Told, NO_TEAM};
use super::{Hut, R};
use crate::args;
use crate::db::Q;
use crate::log::log_info;

/// fcc_createclub's CLUBS_NAME_MIN_LENGTH, CLUBS_NAME_MAX_LENGTH and CLUBS_ABBR_LENGTH.
const NAME: std::ops::RangeInclusive<usize> = 5..=13;
const ABBREVIATION: usize = 3;

/// The club's `[name, abbreviation, logo's team]` for its owner's page.
pub async fn named(hut: &Hut, user: i64) -> R<Json> {
    let r = hut.db.rows("SELECT g.team_name, g.team_abbreviation, (SELECT team_id FROM hut_cards c WHERE c.user_id = g.user_id AND c.sub_type = 13 \
        ORDER BY (state_id = 100) DESC, card_id LIMIT 1) FROM hut_gamer_info g WHERE g.user_id = $1::bigint", args![user]).await?;
    Ok(r.first().map_or(json!([]), |r| json!([r.get::<_, Option<String>>(0), r.get::<_, Option<String>>(1), r.get::<_, Option<i32>>(2)])))
}

/// Renames the club; the same again changes nothing and is answered the same.
pub async fn rename(hut: &Hut, user: i64, name: &str, abbreviation: &str) -> R<Told> {
    if !hut.has_player_cards(user).await? {
        return no(NO_TEAM);
    }
    let name = name.split_whitespace().collect::<Vec<_>>().join(" ");
    let abbreviation = abbreviation.trim().to_ascii_uppercase();
    let mut c = hut.db.checkout().await?;
    let tx = c.transaction().await?;
    hut.lock_names(&tx).await?;
    let had = Q::rows(&tx, "SELECT COALESCE(team_name, ''), COALESCE(team_abbreviation, '') FROM hut_gamer_info WHERE user_id = $1::bigint FOR UPDATE", args![user]).await?;
    let Some(had) = had.first() else { return no(NO_TEAM) };
    let (old, old_abbreviation): (String, String) = (had.get(0), had.get(1));
    // What the club has already may stay, whatever it is.
    if name != old {
        if !NAME.contains(&name.chars().count()) {
            return no("A team name has 5 to 13 characters.");
        }
        if !name.chars().all(|c| c.is_ascii_alphanumeric() || " -_.'".contains(c)) || !name.chars().any(|c| c.is_ascii_alphanumeric()) {
            return no("A team name can have letters, numbers, spaces and - _ . '");
        }
        if !hut.team_name_available(&tx, &name, user).await? {
            return no("Another team has this name.");
        }
    }
    if abbreviation != old_abbreviation && (abbreviation.len() != ABBREVIATION || !abbreviation.chars().all(|c| c.is_ascii_alphanumeric())) {
        return no("The abbreviation is 3 letters or numbers.");
    }
    if name != old || abbreviation != old_abbreviation {
        let a = [user.to_string(), name.clone(), abbreviation.clone(), old.clone()];
        let a: Vec<&str> = a.iter().map(String::as_str).collect();
        tx.exec("UPDATE hut_gamer_info SET team_name = $2, team_abbreviation = $3 WHERE user_id = $1::bigint", &a[..3]).await?;
        // The game names a club's first lineup after it, and My Team shows that name.
        tx.exec("UPDATE hut_squad_info SET squad_name = $2 WHERE user_id = $1::bigint AND squad_name = $3 \
            AND NOT EXISTS (SELECT 1 FROM hut_squad_info o WHERE o.user_id = $1::bigint AND o.squad_name = $2)", &[a[0], a[1], a[3]]).await?;
        // The reservation moves with it: the old name is free, and the club still counts as the player's first (claim_starting_credits).
        let moved = Q::rows(&tx, "UPDATE hut_name_reservations SET team_name = $2, team_abbreviation = $3 \
            WHERE user_id = $1::bigint AND deleted_at IS NULL AND LOWER(team_name) = LOWER($4) RETURNING 1", &a).await?;
        if moved.is_empty() {
            tx.exec("INSERT INTO hut_name_reservations (user_id, user_name, team_name, team_abbreviation) \
                SELECT $1::bigint, (SELECT name FROM known_users WHERE blaze_id = $1::bigint), $2, $3", &a[..3]).await?;
        }
        tx.commit().await?;
        log_info!("HutWeb", "{user} renamed their team {old} ({old_abbreviation}) to {name} ({abbreviation}) on the website");
    }
    Ok(Ok(json!({"team": name, "abbr": abbreviation})))
}
