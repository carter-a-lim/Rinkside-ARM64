//! Hockey Ultimate Team (C# `online/zamboni/ZamboniUltimateTeam` and its host
//! `online/blazeserver/UltimateTeamHost.cs`): the CardHouse component's data on the PostgreSQL
//! database, in C#'s tables and with C#'s queries, so one database serves both servers.
//!
//! Every query names the signed-in player (`user`, never one from the request) wherever C#
//! filters by owner; a request needs a player (dispatch refuses one without, so there is no user 0).
//! SQL text is fixed: values are parameters, and the few lists C# pastes in (sub types, pack
//! filters from packs.yml) are numbers this server owns.

pub mod best;
pub mod coach;
pub mod daily;
pub mod lineup;
pub mod lineup_math;
pub mod offline;
pub mod outside;
pub mod config;
pub mod packs;
pub mod schema;
pub mod seasons;
pub mod site;
pub mod web;
pub mod web_lineup;
pub mod web_sell;
pub mod web_team;
pub mod statics;
pub mod store;
pub mod trade;

use std::collections::HashMap;
use std::path::PathBuf;
use std::sync::{Arc, Mutex};

use blaze_proto::types::{CardData, CardState, CardSubType};
use tokio_postgres::Row;

use crate::config::Config;
use crate::db::Db;
use crate::log::{log_error, log_info, log_warn};

pub const CARDHOUSE: u16 = 2148;

// Blaze3RpcError values (BlazeSDK Blaze3RpcError.cs).
pub const ERR_NO_PLAYER_INFO: u32 = 67684;
pub const ERR_NOT_ENOUGH_CREDITS: u32 = 329828;
pub const ERR_NO_SUCH_TRADE: u32 = 1050724;
pub const ERR_CARD_MISMATCH: u32 = 919652;
pub const ERR_TRADE_CLOSED: u32 = 1181796;
pub const ERR_TRADE_YOUR_CARD: u32 = 1247332;
pub const ERR_CARD_ALREADY_OFFERED: u32 = 1640548;
pub const ERR_TRADE_MISMATCH: u32 = 1706084;
pub const ERR_NAME_EXISTS: u32 = 2295908;
pub const ERR_DELETE_LAST_SQUAD: u32 = 2623588;
pub const ERR_NOT_IMPLEMENTED: u32 = 6162532;
pub const ERR_NO_TOURNAMENT_DATA: u32 = 6293604;
pub const ERR_UNKNOWN: u32 = 6490212;

/// A failed request: a CardHouse error, or anything else (C#'s unhandled exceptions: ERR_SYSTEM).
#[derive(Debug)]
pub enum HutError {
    Code(u32),
    Other(String),
}

impl From<tokio_postgres::Error> for HutError {
    fn from(e: tokio_postgres::Error) -> Self {
        HutError::Other(format!("database: {}", crate::db::describe(&e)))
    }
}

pub type R<T> = Result<T, HutError>;

pub fn code<T>(c: u32) -> R<T> {
    Err(HutError::Code(c))
}

pub fn other<T>(why: impl Into<String>) -> R<T> {
    Err(HutError::Other(why.into()))
}

// Card sub types (CardHouseComponent's lists).
const fn s(v: i16) -> CardSubType {
    CardSubType(v)
}
pub const PLAYER_TYPES: [CardSubType; 6] = [s(0), s(1), s(2), s(3), s(4), s(5)];
pub const FIELD_PLAYER_TYPES: [CardSubType; 5] = [s(0), s(1), s(2), s(3), s(4)];
pub const TROPHY_TYPES: [CardSubType; 4] = [s(145), s(146), s(147), s(148)];
pub const TRAINING_PLAYER_TYPES: [CardSubType; 6] = [s(57), s(58), s(59), s(60), s(61), s(62)];
pub const TRAINING_GOALIE_TYPES: [CardSubType; 6] = [s(51), s(52), s(53), s(54), s(55), s(56)];
pub const TRAINING_POSITION_TYPES: [CardSubType; 8] = [s(71), s(72), s(73), s(74), s(75), s(76), s(77), s(78)];
/// A Change Team training card (the game's CARDHOUSE_CARD_SUBTYPE_TRAINING_CHANGE_TEAM): its amount is the
/// NHL team (0-31) its player card then plays for.
pub const CHANGE_TEAM: CardSubType = CardSubType::CARDHOUSE_CARD_TYPE_TRAINING_CHANGE_TEAM;
pub const HEALING_TYPES: [CardSubType; 4] = [s(211), s(212), s(213), s(214)];
pub const TEAM_INFORMATION_TYPES: [CardSubType; 2] = [CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT, CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_BADGE];
pub const ACTIVE_STATES: [CardState; 4] = [CardState(102), CardState(101), CardState(100), CardState(104)];

pub fn training_types() -> Vec<CardSubType> {
    [&TRAINING_PLAYER_TYPES[..], &TRAINING_GOALIE_TYPES, &TRAINING_POSITION_TYPES, &[CHANGE_TEAM]].concat()
}

pub fn consumable_types() -> Vec<CardSubType> {
    let mut v = training_types();
    v.extend(HEALING_TYPES);
    v.push(CardSubType::CARDHOUSE_CARD_TYPE_CONTRACT_PLAYER);
    v
}

/// `{0,1,2}` of sub types, for `= ANY($n::smallint[])`.
pub fn sub_types(t: &[CardSubType]) -> String {
    crate::db::arr(t.iter().map(|s| s.0))
}

/// The economy (ZamboniConfig's Hut* keys, as UltimateTeamHost sets them). A game pays its Game
/// Awards total (hut-config.yml Awards), not HutWin/Draw/LossCredits, which are read and unused.
pub struct Economy {
    pub minimum: i32,
    pub starting: i32,
    /// Every club has this many credits, always (0: the real economy).
    pub sandbox: i32,
}

impl Economy {
    pub fn sandbox(&self) -> bool {
        self.sandbox > 0
    }
}

/// What C#'s CardHouseComponent keeps per club in memory between calls.
#[derive(Default)]
pub struct Club {
    pub season_game: Option<i64>,
    pub last_season_game: Option<i64>,
    /// The cards a game started with (playGame STARTING): their training ends with it.
    pub game_cards: Option<Vec<i64>>,
    /// The jerseys and logos were put back in the collection (once a club in this process).
    pub kits_checked: bool,
    pub started: Option<u32>,
    /// The website's last change (site_rev) of the squad the game has read; None: not read from this server yet.
    pub squad_rev: Option<i64>,
    /// The game being played is online (matchRegisterStart): it pays its awards x Values[1] %.
    pub online: bool,
    /// The last tournament eligibility check (trnmnt 908): its tournament and time.
    pub trn_checked: Option<(i32, u32)>,
    /// The tournament of the game being played (components/card_house_trnmnt.rs).
    pub trn_game: Option<i32>,
}

pub struct Hut {
    pub db: Arc<Db>,
    pub eco: Economy,
    pub files: config::HutFiles,
    /// fcc_playercards.jerseynum by card db id.
    pub jerseys: HashMap<u32, u8>,
    /// fcc_kituniforms: team -> (home, away).
    pub uniforms: HashMap<u32, (u32, u32)>,
    /// fcc_badges: logo card db id -> team.
    pub badge_teams: HashMap<u32, u32>,
    /// fcc_headcoachcards by card db id (coach.rs).
    pub coach_cards: HashMap<u32, coach::Coach>,
    /// The leagues My Collection counts (stickerBookStats2's year context): fcc_leagues' up to 15. The game keeps
    /// those counts for leagues 0-15 only: one of the PWHL's league (16) zeroes every league's count.
    pub league_ids: Vec<i32>,
    pub clubs: Mutex<HashMap<i64, Club>>,
    /// This server's start, as a site_rev.
    pub began: i64,
    /// Each club's head coach boosts as last read (coach.rs); a card read adds its owner's.
    pub coaches: Mutex<HashMap<i64, [i32; coach::VALUES]>>,
    /// The static card tables in memory (statics.rs).
    pub statics: tokio::sync::Mutex<Arc<statics::Statics>>,
}

/// UTC seconds as C#'s `UltimateTeam.TimeNowSeconds` (uint).
pub fn now() -> u32 {
    crate::db::now() as u32
}

/// Where HUT's files are: `hut` beside the executable (C#'s build copies them there), else the
/// source folder they come from (online/zamboni/ZamboniUltimateTeam: Static/*.sql and *.yml), so a
/// cargo build runs on the same files C# does without copying them anywhere.
fn hut_dir() -> PathBuf {
    let beside = std::env::current_exe().ok().and_then(|e| e.parent().map(|p| p.join("hut")));
    match beside {
        Some(d) if d.join("Static").is_dir() => d,
        _ => PathBuf::from(concat!(env!("CARGO_MANIFEST_DIR"), "/../../../zamboni/ZamboniUltimateTeam")),
    }
}

/// UltimateTeamHost.Start: None (HUT off, CardHouse not registered) when anything fails.
pub async fn start(db: &Arc<Db>, cfg: &Config) -> Option<Arc<Hut>> {
    match try_start(db, cfg).await {
        Ok(h) => {
            log_info!("UltimateTeamHost", "Hockey Ultimate Team on");
            Some(Arc::new(h))
        }
        Err(e) => {
            log_error!("UltimateTeamHost", "Hockey Ultimate Team off: {e}");
            None
        }
    }
}

/// UltimateTeamHost.SyncConfigFiles: the yml files in the working folder take this build's copy
/// unless an operator edited them. `<file>.shipped` keeps the copy the last build put there; a file
/// still equal to it (line endings aside) is replaced, one that differs stays (with a warning). A
/// file from before `.shipped` existed is kept as `<file>.bak-<time>` and replaced once.
fn sync_config_files(dir: &std::path::Path) -> Result<(), String> {
    use std::path::Path;
    let norm = |p: &Path| std::fs::read_to_string(p).map(|t| t.replace("\r\n", "\n")).map_err(|e| format!("{}: {e}", p.display()));
    let copy = |from: &Path, to: &Path| std::fs::copy(from, to).map(|_| ()).map_err(|e| format!("{}: {e}", to.display()));
    let entries = std::fs::read_dir(dir).map_err(|e| format!("{}: {e}", dir.display()))?;
    for source in entries.flatten().map(|f| f.path()).filter(|p| p.extension().is_some_and(|x| x == "yml")) {
        let Some(name) = source.file_name().and_then(|n| n.to_str()) else { continue };
        let (target, shipped) = (Path::new(name), format!("{name}.shipped"));
        let shipped = Path::new(&shipped);
        if !target.exists() {
            copy(&source, target)?;
            copy(&source, shipped)?;
            continue;
        }
        let now = norm(target)?;
        if now == norm(&source)? {
            copy(&source, shipped)?;
            continue;
        }
        if shipped.exists() && now != norm(shipped)? {
            log_warn!("UltimateTeamHost", "HUT: {name} was edited on this server: kept (this build ships a different one in {})", dir.display());
            continue;
        }
        if !shipped.exists() {
            copy(target, Path::new(&format!("{name}.bak-{}", chrono::Utc::now().format("%Y%m%d%H%M%S"))))?;
        }
        copy(&source, target)?;
        copy(&source, shipped)?;
        log_info!("UltimateTeamHost", "HUT: {name} updated to this build's");
    }
    Ok(())
}

async fn try_start(db: &Arc<Db>, cfg: &Config) -> Result<Hut, String> {
    let dir = hut_dir();
    sync_config_files(&dir)?;
    let e = |e: tokio_postgres::Error| crate::db::describe(&e);
    // Deliberate deviation: C# resets before any table exists and so never starts on an empty
    // database (42P01 on hut_gamer_info); the tables come first here.
    schema::create_tables(db).await.map_err(e)?;
    schema::reset_clubs(db).await.map_err(e)?;
    schema::load_static_tables(db, &dir.join("Static")).await?;
    schema::remove_contracts(db).await.map_err(e)?;
    schema::migrate_training(db).await.map_err(e)?;
    schema::fix_up(db).await.map_err(e)?;
    schema::replace_undrawable_jerseys(db).await.map_err(e)?;
    let jerseys = schema::jersey_numbers(db).await.map_err(e)?;
    log_info!("UltimateTeamHost", "HUT: jersey numbers for {} player cards", jerseys.len());
    let uniforms = schema::kit_uniforms(db).await.map_err(e)?;
    log_info!("UltimateTeamHost", "HUT: uniforms for {} teams' jerseys", uniforms.len());
    let badge_teams = schema::badge_teams(db).await.map_err(e)?;
    let coach_cards = schema::coach_cards(db).await.map_err(e)?;
    let league_ids = db.rows("SELECT DISTINCT leagueid FROM fcc_leagues WHERE leagueid < 16 ORDER BY leagueid ASC", &[]).await.map_err(e)?
        .iter().map(|r| r.get::<_, i32>(0)).collect();
    let files = config::load()?;
    if files.values.is_empty() {
        log_warn!("UltimateTeamHost", "hut-config.yml: no Values (the friend list limit)");
    }
    let statics = statics::Statics::load(db, &files.packs).await.map_err(e)?;
    Ok(Hut {
        db: db.clone(),
        eco: Economy {
            minimum: cfg.hut_minimum_credits.max(0),
            starting: cfg.hut_starting_credits.max(0),
            sandbox: cfg.hut_sandbox_credits.max(0),
        },
        files,
        jerseys,
        uniforms,
        badge_teams,
        coach_cards,
        league_ids,
        clubs: Mutex::default(),
        began: crate::db::now() * 1_000_000,
        coaches: Mutex::default(),
        statics: tokio::sync::Mutex::new(Arc::new(statics)),
    })
}

/// A column, 0 / empty when NULL (C# reads every column of hut_cards as set).
pub fn col<'a, T: tokio_postgres::types::FromSql<'a> + Default>(r: &'a Row, name: &str) -> T {
    r.get::<_, Option<T>>(name).unwrap_or_default()
}

impl Hut {
    pub fn jersey_of(&self, db_id: u32) -> u8 {
        self.jerseys.get(&db_id).copied().unwrap_or(0)
    }

    /// A club's logo as the game takes it for an opponent: its team, not the card's db id.
    pub fn logo_of(&self, logo_card: u32) -> u32 {
        match self.badge_teams.get(&logo_card) {
            Some(t) => *t,
            None if logo_card >= 6_000_000 => logo_card - 6_000_000,
            None => logo_card,
        }
    }

    pub fn uniform_of(&self, kit: &CardData, away: bool) -> u32 {
        if let Some(number) = other_jersey(kit) {
            return number;
        }
        let team = if kit.card_db_id != 0 { kit.team_id } else { 0 };
        match self.uniforms.get(&team).or_else(|| self.uniforms.get(&0)) {
            Some((home, a)) => if away { *a } else { *home },
            None => 0,
        }
    }

    /// What a card, new or read, is sent with beyond its row: a coach's face, its jersey number, and every
    /// stat and string. The game reads a list of cards into one record and writes only what it is sent
    /// (sub_82FAAC00), so a card with fewer keeps those of the card before it: a jersey after a coach took his
    /// STAT[0] as its jersey, one the team has not, and New Items hung for good (issues 541, 549).
    pub fn complete(&self, c: &mut CardData) {
        self.fill_coach(c);
        // A jersey card's number is the jersey it is (team * 100 + it, online/client/hut/uniforms.cpp).
        c.jersey_number = if c.card_sub_type_id == CardSubType::CARDHOUSE_CARD_TYPE_CUSTOM_KIT {
            self.uniform_of(c, c.formation_id == 1) as u8
        } else {
            self.jersey_of(c.card_db_id)
        };
        c.list_stats.get_or_insert_default().resize(STAT_SLOTS, 0);
        c.list_strings.get_or_insert_default().resize(STRING_SLOTS, String::new());
    }

    /// A hut_cards row as its own club has it (HutHelper.ReadCardData).
    pub fn card(&self, r: &Row) -> CardData {
        self.card_for(r, col(r, "user_id"))
    }

    /// A hut_cards row as `club` has it, or would: with that club's head coach. A card another club may get (a
    /// listing, an offer) is shown so to each club; with its owner's coach its boosts changed as it was sold.
    pub fn card_for(&self, r: &Row, club: i64) -> CardData {
        let attrs: Vec<i16> = col(r, "attributes");
        let stats: Vec<i32> = col(r, "list_stats");
        let mut c = CardData {
            attributes: Some(attrs.iter().map(|&a| a as u8).collect()),
            card_state_id: CardState(col::<i16>(r, "state_id") as u8),
            card_id: col(r, "card_id"),
            card_db_id: col::<i32>(r, "db_id") as u32,
            formation_id: col::<i16>(r, "formation_id") as u8,
            free: col::<i16>(r, "free") as u8,
            career_remaining: col::<i16>(r, "career_remaining") as u8,
            injury_games: col::<i16>(r, "injury_games") as u8,
            injury_type: col::<i16>(r, "injury_type") as u8,
            max_training_cards_can_apply: col::<i16>(r, "morale") as u8,
            number_of_owners: col::<i16>(r, "owners") as u8,
            preferred_position_id: col::<i16>(r, "preferred_position_id") as u8,
            discard_price: col(r, "discard_price"),
            rare_flag: col::<i16>(r, "rare_flag") as u8,
            rating: col::<i16>(r, "rating") as u8,
            salary_cap: col::<i32>(r, "salary_cap") as i16,
            list_stats: Some(stats.into_iter().take(STAT_SLOTS).collect()),
            card_sub_type_id: CardSubType(col(r, "sub_type")),
            date_issued: col::<i64>(r, "date_issued") as u32,
            team_id: col::<i32>(r, "team_id") as u32,
            list_training_cards: Some(col(r, "list_training_cards")),
            uses_remaining: col::<i16>(r, "uses_remaining") as u8,
            ..Default::default()
        };
        c.grade = grade(c.rating, c.rare_flag);
        self.complete(&mut c);
        if c.discard_price <= 0 || is_free_card(&c) {
            c.discard_price = quick_sell_price(&c);
        }
        // A player card as sent: its own training plus the club's head coach.
        if let Some(coach) = self.coaches.lock().unwrap().get(&club) {
            coach::add_to(&mut c, coach);
        }
        c
    }
}

/// One of a team's other jerseys (tools/content/hut_cards.py OTHER_JERSEYS: 6500000 + 50000 for an away one +
/// number * 1000 + team): its number. The game names the jersey from the DBID too (online/client/hut/uniforms.cpp).
pub fn other_jersey(kit: &CardData) -> Option<u32> {
    (6_500_000..6_600_000).contains(&kit.card_db_id)
        .then(|| kit.card_db_id % 50_000 / 1_000)
}

/// Trophies, jerseys and logos sell for nothing.
pub fn is_free_card(c: &CardData) -> bool {
    TROPHY_TYPES.contains(&c.card_sub_type_id) || TEAM_INFORMATION_TYPES.contains(&c.card_sub_type_id)
}

/// RinkSide has no contracts: every player card holds this many games and never loses one, and no
/// pack holds a contract card.
pub const PLAYER_CONTRACTS: u8 = 99;

/// NHL Legacy keeps 6 stats per card (more ran over its jersey numbers).
pub const STAT_SLOTS: usize = 6;
/// And 4 strings (a coach's names; sub_82FAAC00).
pub const STRING_SLOTS: usize = 4;

/// Gold from 80, silver from 70, else bronze; items (no rating) gold when rare.
pub fn grade(rating: u8, rare: u8) -> u8 {
    if rating >= 80 || (rating == 0 && rare != 0) { 3 } else if rating >= 70 { 2 } else { 1 }
}

/// Quick sell: players bronze 30 / silver 60 / gold 120, double when rare; others 15 (30 rare);
/// trophies, jerseys and logos nothing.
pub fn quick_sell_price(c: &CardData) -> i16 {
    if is_free_card(c) {
        return 0;
    }
    let rare = if c.rare_flag != 0 { 2 } else { 1 };
    if c.card_sub_type_id.0 <= CardSubType::CARDHOUSE_CARD_TYPE_PLAYER_GK.0 {
        return rare * match grade(c.rating, c.rare_flag) { 3 => 120, 2 => 60, _ => 30 };
    }
    15 * rare
}

/// HutHelper.DetermineSalary: (sum of the first five attributes)^3 / 500000, rounded half to even, less 5.
pub fn salary(attrs: &[u8]) -> i16 {
    let sum: i64 = attrs.iter().take(5).map(|&a| a as i64).sum();
    ((sum * sum * sum) as f64 / 500000.0).round_ties_even() as i16 - 5
}

/// A random integer in [lo, hi).
pub fn random_in(lo: u32, hi: u32) -> u32 {
    let mut b = [0u8; 4];
    getrandom::fill(&mut b).expect("system random");
    lo + u32::from_le_bytes(b) % (hi - lo)
}
