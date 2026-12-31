//! HUT's tables (UltimateDatabase.CreateTables, statement for statement), the one-time club reset
//! (UltimateTeamHost.ResetClubs, `ClubsGeneration`), the static card tables (`fcc_*`) loaded from
//! the pg_dump files in `Static/` by COPY, and the start-up fixes C# runs on old rows.

use std::collections::HashMap;
use std::path::Path;

use sha2::{Digest, Sha256};

use crate::db::{copy_text, Db, Error};
use crate::log::{log_info, log_warn};

/// Every club starts over once per generation (UltimateTeamHost.ClubsGeneration; master #243):
/// the first start with a higher one than hut_reset holds deletes every club's cards, squads,
/// coins, trades, tournaments, season record and name reservations, and who had the starting coins
/// (every new club gets them again). Generation 1 (2026-11-27): the end of the unlimited-coins
/// sandbox. Generation 2 (2026-12-24): everyone starts over on the new packs, odds and prices.
pub const CLUBS_GENERATION: i32 = 2;

/// The tables a club lives in (the reset empties them). hut_version_info stays and is raised: a game left running
/// holds its decks by these numbers, and a new club counting from 1 again could match them and show the old cards.
const CLUB_TABLES: [&str; 11] = [
    "hut_watching", "hut_offer_info", "hut_trade_info", "hut_sales", "hut_cards", "hut_squad_info",
    "hut_gamer_info", "hut_general_info", "hut_tournaments", "hut_name_reservations", "hut_credit_grants",
];

/// The user setting holding a club's Online Seasons record (SportsSeasonsComponent.SettingKey).
pub const SEASON_KEY: &str = "HutSeason";

const TABLES: &[&str] = &[
    "CREATE TABLE IF NOT EXISTS hut_trade_info (
                    trade_id BIGSERIAL PRIMARY KEY,
                    user_id BIGINT,
                    card_id BIGINT,
                    starting_price INTEGER,
                    highest_bid INTEGER DEFAULT 0,
                    buy_out_price INTEGER,
                    seller_name VARCHAR,
                    trade_state INTEGER,
                    duration_seconds INTEGER,
                    created_at_seconds BIGINT
                );",
    "CREATE TABLE IF NOT EXISTS hut_offer_info (
                    offer_id BIGSERIAL PRIMARY KEY,
                    trade_id BIGINT,
                    user_id BIGINT,
                    offer_state INTEGER,
                    credits INTEGER,
                    card_ids BIGINT[] DEFAULT '{}',
                    created_at_seconds BIGINT
                );",
    "CREATE TABLE IF NOT EXISTS hut_watching (
                user_id BIGINT,
                trade_id BIGINT,
                PRIMARY KEY (user_id, trade_id)
            );",
    "CREATE TABLE IF NOT EXISTS hut_gamer_info (
                    user_id BIGINT PRIMARY KEY,
                    custom_tactics VARCHAR,
                    team_formation INTEGER,
                    kick_takers VARCHAR,
                    lineup VARCHAR,
                    logo_url VARCHAR,
                    team_name VARCHAR,
                    playoffs_qualified INTEGER,
                    playoff_won INTEGER,
                    quick_tactics VARCHAR,
                    special_packs_bought INTEGER,
                    team_abbreviation VARCHAR,
                    tournaments VARCHAR,
                    tppl INTEGER,
                    trophies VARCHAR
                );",
    "CREATE TABLE IF NOT EXISTS hut_squad_info (
                    squad_id SERIAL PRIMARY KEY,
                    user_id BIGINT,
                    chemistry INTEGER,
                    formation_id INTEGER,
                    lines INTEGER[] DEFAULT '{}',
                    manager BIGINT,
                    squad_name VARCHAR,
                    players BIGINT[] DEFAULT '{}',
                    rating_def INTEGER,
                    rating_gk INTEGER,
                    rating_off INTEGER,
                    star_rating INTEGER,
                    active BOOLEAN
                );",
    "CREATE TABLE IF NOT EXISTS hut_version_info (
                    user_id BIGINT PRIMARY KEY,
                    escrow_version INTEGER,
                    general_version INTEGER,
                    unassigned_version INTEGER
                );",
    "CREATE TABLE IF NOT EXISTS hut_general_info (
                    user_id BIGINT PRIMARY KEY,
                    pucks INTEGER,
                    stats INTEGER[] DEFAULT '{}'
                );",
    "CREATE TABLE IF NOT EXISTS hut_cards (
                    card_id BIGSERIAL PRIMARY KEY,
                    user_id BIGINT,

                    attributes SMALLINT[] DEFAULT '{}',
                    state_id SMALLINT,
                    db_id INTEGER,
                    formation_id SMALLINT,
                    free SMALLINT,
                    career_remaining SMALLINT,
                    injury_games SMALLINT,
                    injury_type SMALLINT,
                    morale SMALLINT, --mMaxTrainingCardsCanApply/Potential
                    owners SMALLINT,
                    preferred_position_id SMALLINT,
                    discard_price SMALLINT,
                    rare_flag SMALLINT,
                    rating SMALLINT,
                    salary_cap INTEGER,
                    list_stats INTEGER[] DEFAULT '{}',
                    sub_type SMALLINT,
                    date_issued BIGINT,
                    team_id INTEGER,
                    list_training_cards INTEGER[] DEFAULT '{}',
                    uses_remaining SMALLINT,
                    deck_type INTEGER DEFAULT 1
                );
                -- Every query of a player's cards names the player, most the deck and some the sub type.
                CREATE INDEX IF NOT EXISTS hut_cards_user_deck_sub ON hut_cards (user_id, deck_type, sub_type);",
    // A Change Team card's team (store.rs change_team): NULL for a card on its player's own team.
    "ALTER TABLE hut_cards ADD COLUMN IF NOT EXISTS changed_team INTEGER",
    // When the website last changed a squad (web_lineup.rs).
    "ALTER TABLE hut_squad_info ADD COLUMN IF NOT EXISTS site_rev BIGINT NOT NULL DEFAULT 0",
    "CREATE TABLE IF NOT EXISTS hut_tournaments (
                    user_id BIGINT,
                    tournament_type INTEGER,
                    tournament_id INTEGER,
                    blaze_tournament_id  INTEGER,
                    active BOOLEAN,
                    tournament_data BYTEA,
                    PRIMARY KEY (user_id, tournament_type)
                );",
    "CREATE TABLE IF NOT EXISTS hut_name_reservations (
                    user_id BIGINT,
                    user_name VARCHAR,
                    team_name VARCHAR,
                    team_abbreviation VARCHAR,
                    created_at TIMESTAMP DEFAULT CURRENT_TIMESTAMP,
                    deleted_at TIMESTAMP,
                    set_free BOOLEAN DEFAULT false
                );",
    "CREATE TABLE IF NOT EXISTS hut_credit_grants (user_id BIGINT PRIMARY KEY);
                CREATE INDEX IF NOT EXISTS hut_offer_info_trade ON hut_offer_info (trade_id);
                CREATE INDEX IF NOT EXISTS hut_trade_info_state ON hut_trade_info (trade_state);
                -- The Auction Assistant: a card's trades, by its DBID.
                CREATE INDEX IF NOT EXISTS hut_trade_info_card ON hut_trade_info (card_id);
                CREATE INDEX IF NOT EXISTS hut_cards_db_id ON hut_cards (db_id);
                -- Every trade done, for good: a trade's own rows go once a side has seen it closed.
                CREATE TABLE IF NOT EXISTS hut_sales (
                    sale_id BIGSERIAL PRIMARY KEY,
                    db_id INTEGER,
                    credits INTEGER,
                    cards INTEGER,
                    seller_id BIGINT,
                    buyer_id BIGINT,
                    sold_at_seconds BIGINT
                );
                CREATE INDEX IF NOT EXISTS hut_sales_card ON hut_sales (db_id, sold_at_seconds);
                CREATE INDEX IF NOT EXISTS hut_sales_pair ON hut_sales (seller_id, buyer_id, sold_at_seconds);
                CREATE INDEX IF NOT EXISTS hut_squad_info_user ON hut_squad_info (user_id);",
    // The last pack a club opened in the game (order_id '') and a day of the website's orders (packs.rs pack_turn).
    "CREATE TABLE IF NOT EXISTS hut_pack_opens (user_id BIGINT NOT NULL, order_id TEXT NOT NULL, opened_at TIMESTAMPTZ NOT NULL, \
        card_ids BIGINT[] NOT NULL DEFAULT '{}', PRIMARY KEY (user_id, order_id))",
    "CREATE TABLE IF NOT EXISTS hut_reset (generation INTEGER NOT NULL)",
    "CREATE TABLE IF NOT EXISTS hut_static_files (file VARCHAR PRIMARY KEY, sha VARCHAR)",
];

pub async fn create_tables(db: &Db) -> Result<(), Error> {
    for t in TABLES {
        db.batch(t).await?;
    }
    Ok(())
}

/// The club reset, once per generation; both blue/green slots may start at once: one resets, the
/// other waits on the lock and finds it done.
pub async fn reset_clubs(db: &Db) -> Result<(), Error> {
    let mut c = db.checkout().await?;
    let tx = c.transaction().await?;
    tx.batch_execute("SELECT pg_advisory_xact_lock(2148)").await?;
    let stored: Option<i32> = tx.query_one("SELECT MAX(generation) FROM hut_reset", &[]).await?.get(0);
    if stored.unwrap_or(0) >= CLUBS_GENERATION {
        return tx.commit().await;
    }
    let clubs: i64 = tx.query_one("SELECT COUNT(*) FROM hut_gamer_info", &[]).await?.get(0);
    for t in CLUB_TABLES {
        // A fixed list of this server's own table names.
        tx.batch_execute(&format!("DELETE FROM {t}")).await?;
    }
    tx.batch_execute("UPDATE hut_version_info SET escrow_version = COALESCE(escrow_version, 0) + 1, \
        general_version = COALESCE(general_version, 0) + 1, unassigned_version = COALESCE(unassigned_version, 0) + 1").await?;
    tx.execute("DELETE FROM user_settings WHERE config_key = $1", &[&SEASON_KEY]).await?;
    tx.batch_execute("DELETE FROM hut_reset").await?;
    tx.execute("INSERT INTO hut_reset (generation) VALUES ($1)", &[&CLUBS_GENERATION]).await?;
    tx.commit().await?;
    log_warn!("UltimateTeamHost", "Hockey Ultimate Team: clubs reset to generation {CLUBS_GENERATION} ({clubs} clubs deleted): every player makes a new team");
    Ok(())
}

/// Legacy cards were numbered 40 << 24 | player, which the game draws as legends; they are 24 << 24 | player,
/// its Team of the Week design (tools/content/hut_cards.py LEGACY). A club's cards and the sales keep theirs.
const LEGACY_NUMBERS: &str = "UPDATE hut_cards SET db_id = db_id - 268435456 WHERE db_id >> 24 = 40 \
      AND db_id - 268435456 IN (SELECT carddbid FROM fcc_playercards); \
    UPDATE hut_sales SET db_id = db_id - 268435456 WHERE db_id >> 24 = 40 \
      AND db_id - 268435456 IN (SELECT carddbid FROM fcc_playercards);";

/// A club's player card whose player a new card set lacks becomes another player of its position,
/// the closest in rating the club lacks; then every card is as the new set has it: its position, team (but a
/// team a Change Team card gave it stays), rating, rare flag, attributes and the salary that follows from them (super::salary; round() of a float is half to
/// even). A price of 0 is worked out when read; a free pack's card keeps its 1 (packs.rs FREE_PACK_QUICK_SELL).
const ORPHANS: &str = "WITH o AS (SELECT card_id, user_id, sub_type, rating FROM hut_cards \
      WHERE sub_type <= 5 AND db_id NOT IN (SELECT carddbid FROM fcc_playercards)), \
    p AS (SELECT o.card_id, (SELECT f.carddbid FROM fcc_playercards f \
      WHERE f.fieldpos = o.sub_type AND f.legacy = 0 \
      AND f.carddbid NOT IN (SELECT db_id FROM hut_cards x WHERE x.user_id = o.user_id) \
      ORDER BY abs(f.rating - o.rating), random() LIMIT 1) AS db_id FROM o) \
    UPDATE hut_cards h SET db_id = f.carddbid, rating = f.rating, rare_flag = f.rare, \
      preferred_position_id = f.preferredposition, attributes = ARRAY[f.attribute1, f.attribute2, \
      f.attribute3, f.attribute4, f.attribute5, f.attribute6, f.attribute7, f.attribute8]::smallint[] \
    FROM p JOIN fcc_playercards f ON f.carddbid = p.db_id WHERE h.card_id = p.card_id; \
    DELETE FROM hut_cards WHERE sub_type <= 5 AND db_id NOT IN (SELECT carddbid FROM fcc_playercards); \
    UPDATE hut_cards h SET team_id = COALESCE(h.changed_team, f.teamid), sub_type = f.fieldpos, preferred_position_id = f.preferredposition, \
      rating = f.rating, rare_flag = f.rare, attributes = ARRAY[f.attribute1, f.attribute2, f.attribute3, \
      f.attribute4, f.attribute5, f.attribute6, f.attribute7, f.attribute8]::smallint[], \
      salary_cap = round((f.attribute1 + f.attribute2 + f.attribute3 + f.attribute4 + f.attribute5)::float8 ^ 3 / 500000)::int - 5, \
      discard_price = CASE WHEN h.discard_price = 1 THEN 1 ELSE 0 END \
    FROM fcc_playercards f WHERE h.sub_type <= 5 AND h.db_id = f.carddbid;";

/// Each dump's CREATE TABLE, then its rows between `COPY ... FROM stdin;` and `\.`. A table is
/// (re)loaded when its file changed (hut_static_files keeps each file's SHA-256, upper-case hex as
/// C# writes it, so neither server reloads what the other loaded), in one transaction: the other
/// slot sees the old table until the new one is complete.
pub async fn load_static_tables(db: &Db, dir: &Path) -> Result<(), String> {
    let mut files: Vec<_> = std::fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))?
        .flatten().map(|f| f.path()).filter(|p| p.extension().is_some_and(|x| x == "sql")).collect();
    files.sort();
    for path in files {
        let name = path.file_name().unwrap().to_string_lossy().to_string();
        let bytes = std::fs::read(&path).map_err(|e| format!("{name}: {e}"))?;
        let sha: String = Sha256::digest(&bytes).iter().map(|b| format!("{b:02X}")).collect();
        let known = db.rows("SELECT sha FROM hut_static_files WHERE file = $1", &[name.as_str()]).await.map_err(|e| crate::db::describe(&e))?;
        if known.first().and_then(|r| r.get::<_, Option<String>>(0)).as_deref() == Some(sha.as_str()) {
            continue;
        }
        load_one(db, &name, &sha, &bytes).await.map_err(|e| format!("{name}: {e}"))?;
    }
    Ok(())
}

async fn load_one(db: &Db, name: &str, sha: &str, bytes: &[u8]) -> Result<(), String> {
    let text = String::from_utf8_lossy(bytes);
    // The dumps of the NHL card set name some tables fcc12_*; the code reads fcc_*.
    let text = text.trim_start_matches('\u{feff}').replace("public.fcc12_", "public.fcc_");
    let lines: Vec<&str> = text.lines().collect();
    let mut create = String::new();
    let mut table: Option<String> = None;
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        if let Some(rest) = line.strip_prefix("CREATE TABLE ") {
            let t = rest.split(' ').next().unwrap_or("").to_string();
            // Only a table of this server's static set: the name goes into SQL text.
            if !t.strip_prefix("public.fcc_").is_some_and(|n| !n.is_empty() && n.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')) {
                return Err(format!("unexpected table {t:?}"));
            }
            table = Some(t);
            while i < lines.len() {
                create.push_str(lines[i]);
                create.push('\n');
                if lines[i].trim_end().ends_with(");") {
                    break;
                }
                i += 1;
            }
            i += 1;
            continue;
        }
        let Some(t) = table.as_deref().filter(|_| line.starts_with("COPY ")) else {
            i += 1;
            continue;
        };
        let copy = line.trim_end().trim_end_matches(';').replace(" FROM stdin", " FROM STDIN");
        let rows: Vec<&str> = lines[i + 1..].iter().take_while(|l| **l != "\\.").copied().collect();
        let e = |e: Error| crate::db::describe(&e);
        let mut c = db.checkout().await.map_err(e)?;
        let tx = c.transaction().await.map_err(e)?;
        tx.batch_execute(&format!("DROP TABLE IF EXISTS {t}")).await.map_err(e)?;
        tx.batch_execute(&create).await.map_err(e)?;
        copy_text(&tx, &copy, &rows).await.map_err(e)?;
        tx.execute("INSERT INTO hut_static_files (file, sha) VALUES ($1, $2) ON CONFLICT (file) DO UPDATE SET sha = $2", &[&name, &sha])
            .await.map_err(e)?;
        log_info!("UltimateTeamHost", "HUT: loaded {t} ({} rows) from {name}", rows.len());
        if t == "public.fcc_playercards" {
            tx.batch_execute(LEGACY_NUMBERS).await.map_err(e)?;
            tx.batch_execute(ORPHANS).await.map_err(e)?;
        }
        tx.commit().await.map_err(e)?;
        return Ok(());
    }
    Ok(())
}

/// RinkSide has no contracts (UltimateTeamHost.RemoveContracts): every player card holds
/// PLAYER_CONTRACTS games, and contract cards are gone with their auction listings.
pub async fn remove_contracts(db: &Db) -> Result<(), Error> {
    db.exec("UPDATE hut_cards SET uses_remaining = $1::smallint WHERE sub_type <= 5 AND uses_remaining IS DISTINCT FROM $1::smallint",
        &[&super::PLAYER_CONTRACTS.to_string()]).await?;
    db.batch("DELETE FROM hut_trade_info WHERE card_id IN (SELECT card_id FROM hut_cards WHERE sub_type IN (201, 86)); \
        DELETE FROM hut_cards WHERE sub_type IN (201, 86);").await
}

/// A player card's training list used to hold the applied training cards' ids
/// (fcc_trainingcards.indexedconsumableid), which the game reads as boosts: once per database
/// (hut_migrations 'training-boosts', UltimateTeamHost.MigrateTraining) each old list's ids become
/// their slot and amount.
pub async fn migrate_training(db: &Db) -> Result<(), Error> {
    let mut c = db.checkout().await?;
    let tx = c.transaction().await?;
    tx.batch_execute("SELECT pg_advisory_xact_lock(2149); CREATE TABLE IF NOT EXISTS hut_migrations (name VARCHAR PRIMARY KEY)").await?;
    if !tx.query("SELECT 1 FROM hut_migrations WHERE name = 'training-boosts'", &[]).await?.is_empty() {
        return tx.commit().await;
    }
    let slots: HashMap<i32, (i32, i32)> = tx.query("SELECT DISTINCT indexedconsumableid::int, attributeslot::int, amount::int \
        FROM fcc_trainingcards WHERE cardsubtype BETWEEN 51 AND 62", &[]).await?.iter()
        .filter_map(|r| Some((r.get::<_, Option<i32>>(0)?, (r.get::<_, Option<i32>>(1)?, r.get::<_, Option<i32>>(2)?)))).collect();
    let cards = tx.query("SELECT card_id, list_training_cards FROM hut_cards WHERE sub_type <= 5 \
        AND cardinality(list_training_cards) > 0", &[]).await?;
    for r in &cards {
        let old: Vec<i32> = r.get(1);
        let mut boosts = Vec::new();
        for (slot, amount) in old.iter().filter_map(|i| slots.get(i)) {
            boosts = super::coach::train(&boosts, *slot, *amount);
        }
        tx.execute("UPDATE hut_cards SET list_training_cards = $1 WHERE card_id = $2", &[&boosts, &r.get::<_, i64>(0)]).await?;
    }
    tx.batch_execute("INSERT INTO hut_migrations (name) VALUES ('training-boosts')").await?;
    tx.commit().await?;
    log_info!("UltimateTeamHost", "HUT: {} trained cards moved to category boosts", cards.len());
    Ok(())
}

/// The start-up fixes of old rows: consumables made before they carried their amount get it
/// (FillConsumableAttributes; an attribute training or health card's face reads it from STAT[3]),
/// logo cards of the old numbering get the new one
/// (RenumberLogoCards), and a card left up for trade with no open trade or offer is its owner's
/// again (the tail of CreateTables).
pub async fn fix_up(db: &Db) -> Result<(), Error> {
    db.exec("UPDATE hut_cards h SET attributes = array_fill(LEAST(c.value, 255), ARRAY[8])::smallint[] \
          FROM fcc_contractcards c WHERE c.carddbid = h.db_id AND h.sub_type IN (86, 201) AND cardinality(h.attributes) = 0", &[]).await?;
    db.exec("UPDATE hut_cards h SET attributes = array_fill(LEAST(t.amount, 255), ARRAY[8])::smallint[] \
          FROM fcc_trainingcards t WHERE t.carddbid = h.db_id AND h.sub_type BETWEEN 51 AND 78 AND cardinality(h.attributes) = 0", &[]).await?;
    db.exec("UPDATE hut_cards h SET list_stats = ARRAY[0, 0, 0, LEAST(t.amount, 127), 0, 0] \
          FROM fcc_trainingcards t WHERE t.carddbid = h.db_id AND h.sub_type BETWEEN 51 AND 62 \
          AND h.list_stats IS DISTINCT FROM ARRAY[0, 0, 0, LEAST(t.amount, 127), 0, 0]", &[]).await?;
    db.exec("UPDATE hut_cards h SET list_stats = ARRAY[0, 0, 0, LEAST(x.amount, 127), 0, 0] \
          FROM fcc_healingcards x WHERE x.carddbid = h.db_id AND h.sub_type BETWEEN 211 AND 214 \
          AND h.list_stats IS DISTINCT FROM ARRAY[0, 0, 0, LEAST(x.amount, 127), 0, 0]", &[]).await?;
    db.exec("UPDATE hut_cards h SET attributes = array_fill(LEAST(x.amount, 255), ARRAY[8])::smallint[] \
          FROM fcc_healingcards x WHERE x.carddbid = h.db_id AND h.sub_type IN (95, 96, 97, 98, 211, 212, 213, 214) AND cardinality(h.attributes) = 0", &[]).await?;
    db.exec("UPDATE hut_cards h SET db_id = b.carddbid FROM fcc_badges b \
          WHERE h.sub_type = 13 AND h.team_id = b.teamid AND h.db_id = 6000000 + h.team_id AND h.db_id <> b.carddbid", &[]).await?;
    // A club with no active squad (older servers unset them all on a squad id that was not the club's):
    // its first squad is.
    db.exec("UPDATE hut_squad_info s SET active = true WHERE s.squad_id = (SELECT min(x.squad_id) FROM hut_squad_info x WHERE x.user_id = s.user_id) AND NOT EXISTS (SELECT 1 FROM hut_squad_info y WHERE y.user_id = s.user_id AND y.active)", &[]).await?;
    db.exec("UPDATE hut_cards c SET state_id = 1 WHERE c.state_id = 4 \
          AND NOT EXISTS (SELECT 1 FROM hut_trade_info t WHERE t.card_id = c.card_id AND t.trade_state = 1) \
          AND NOT EXISTS (SELECT 1 FROM hut_offer_info o WHERE c.card_id = ANY(o.card_ids) AND o.offer_state IN (1, 7))", &[]).await
}

/// A jersey card the card set no longer has (tools/content/hut_cards.py leaves out one whose picture the game lacks)
/// keeps the list it is in blank and without input for good; in New Items, the first screen, that is all of Hockey
/// Ultimate Team (issue 541). It becomes another jersey of its side, one the club lacks, if there is one of its team, else of
/// its league; the card stays the same one (id, pile, active or listed). The clubs' versions rise, so the game
/// reads its lists again. Same SQL as C# UltimateTeamHost.ReplaceUndrawableJerseys.
const UNDRAWABLE_JERSEYS: &str = "WITH bad AS (SELECT card_id, user_id, db_id, team_id, formation_id FROM hut_cards h WHERE sub_type = 11 \
      AND NOT EXISTS (SELECT 1 FROM fcc_kitcards k WHERE k.carddbid = h.db_id)), \
    pick AS (SELECT b.card_id, b.db_id AS old_id, k.carddbid, k.teamid FROM bad b CROSS JOIN LATERAL ( \
      SELECT f.carddbid, f.teamid FROM fcc_kitcards f WHERE f.isaway = (b.formation_id = 1) AND (NOT f.alternative OR f.teamid = b.team_id) \
      ORDER BY EXISTS (SELECT 1 FROM hut_cards o WHERE o.user_id = b.user_id AND o.db_id = f.carddbid), f.teamid <> b.team_id, \
        (SELECT l.leagueid FROM fcc_leagues l WHERE l.teamid = f.teamid LIMIT 1) IS DISTINCT FROM \
        (SELECT l.leagueid FROM fcc_leagues l WHERE l.teamid = b.team_id LIMIT 1), random() LIMIT 1) k), \
    moved AS (UPDATE hut_cards h SET db_id = p.carddbid, team_id = p.teamid FROM pick p \
      WHERE h.card_id = p.card_id AND h.db_id = p.old_id RETURNING h.user_id), \
    raised AS (UPDATE hut_version_info SET escrow_version = escrow_version + 1, general_version = general_version + 1, \
      unassigned_version = unassigned_version + 1 WHERE user_id IN (SELECT user_id FROM moved)) \
    SELECT COUNT(*) FROM moved";

pub async fn replace_undrawable_jerseys(db: &Db) -> Result<(), Error> {
    let n: i64 = db.rows(UNDRAWABLE_JERSEYS, &[]).await?[0].get(0);
    if n > 0 {
        log_info!("UltimateTeamHost", "HUT: {n} jersey cards with no picture became another jersey");
    }
    Ok(())
}

/// fcc_playercards.jerseynum (none from a card set made before the column).
pub async fn jersey_numbers(db: &Db) -> Result<HashMap<u32, u8>, Error> {
    let has = db.rows("SELECT 1 FROM information_schema.columns WHERE table_name = 'fcc_playercards' AND column_name = 'jerseynum'", &[]).await?;
    if has.is_empty() {
        return Ok(HashMap::new());
    }
    Ok(db.rows("SELECT carddbid::int, jerseynum::int FROM fcc_playercards WHERE jerseynum > 0", &[]).await?.iter()
        .map(|r| (r.get::<_, i32>(0) as u32, r.get::<_, i32>(1).min(99) as u8)).collect())
}

/// fcc_kituniforms: each team's home and away jersey numbers.
pub async fn kit_uniforms(db: &Db) -> Result<HashMap<u32, (u32, u32)>, Error> {
    let has = db.rows("SELECT to_regclass('public.fcc_kituniforms')::text", &[]).await?;
    if has.first().and_then(|r| r.get::<_, Option<String>>(0)).is_none() {
        return Ok(HashMap::new());
    }
    Ok(db.rows("SELECT teamid::int, home::int, away::int FROM fcc_kituniforms", &[]).await?.iter()
        .map(|r| (r.get::<_, i32>(0) as u32, (r.get::<_, i32>(1) as u32, r.get::<_, i32>(2) as u32))).collect())
}

pub async fn coach_cards(db: &Db) -> Result<HashMap<u32, super::coach::Coach>, Error> {
    let s = |r: &tokio_postgres::Row, i: usize| r.get::<_, Option<String>>(i).unwrap_or_default();
    Ok(db.rows("SELECT carddbid::int, attribute::int, amount::int, assetid::int, rare::int, firstname::text, lastname::text \
        FROM fcc_headcoachcards", &[]).await?.iter()
        .map(|r| (r.get::<_, i32>(0) as u32, super::coach::Coach {
            mask: r.get(1),
            amount: r.get(2),
            picture: r.get::<_, i32>(3) as u32,
            rare: r.get::<_, i32>(4) as u8,
            first_name: s(r, 5),
            last_name: s(r, 6),
        })).collect())
}

pub async fn badge_teams(db: &Db) -> Result<HashMap<u32, u32>, Error> {
    Ok(db.rows("SELECT carddbid::bigint, teamid::int FROM fcc_badges", &[]).await?.iter()
        .map(|r| (r.get::<_, i64>(0) as u32, r.get::<_, i32>(1) as u32)).collect())
}
