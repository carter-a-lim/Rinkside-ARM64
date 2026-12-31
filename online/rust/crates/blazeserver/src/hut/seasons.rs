//! HUT Online Seasons (C# SportsSeasonsComponent, 2070, and SportsCupsComponent, 2069): ten
//! divisions of ten-game seasons; enough points hold a division, more promote, the most win its
//! title. A club's record is the user setting "HutSeason", as C#'s System.Text.Json writes it.
//! EASHL's Online Seasons are the same component and rules without the coins: an EASHL club's
//! record is its row's `season` (the same JSON), fed by its club games, 5 on 5 and 3 on 3.
//! Registered with the database off too, as in C# (every record then new, no standings).

use std::collections::HashMap;
use std::sync::{Arc, Mutex, OnceLock};

use blaze_proto::tdf::Value;
use blaze_proto::types::*;
use blaze_proto::{Message, Struct};
use serde_json::Value as Json;

use super::schema::SEASON_KEY;
use super::Hut;
use crate::log::{log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_SYSTEM};
use crate::net::Conn;
use crate::state::Server;

pub const SEASONS: u16 = 2070;
pub const CUPS: u16 = 2069;
pub const SEASON_ID: i32 = 1;
/// The season id the game asks with from EASHL's hub (HUT's is 1).
const CLUB_SEASON_ID: i64 = 2;
const GAMES_PER_SEASON: i32 = 10;
const DIVISIONS: i32 = 10;
/// The one cup of the season config, every division's. No playoffs are played, but the World Table
/// draws its bars a cup at a time (guest sub_8318D810): without one it was empty. No name: the hub
/// says what cup the club is "Currently Qualified For".
const CUP: i32 = 1;
const POINTS_WIN: i32 = 2;
const POINTS_OTL: i32 = 1;
const POINTS_TIE: i32 = 1;
const POINTS_LOSS: i32 = 0;

/// The id the client gets for a division: it takes a higher id as the better division (the hub
/// bar's "Div N Promotion" is id + 1), so division 1 (the top) goes as 10; -1 and 0 stay.
fn wire(division: i32) -> i32 {
    if division > 0 { DIVISIONS + 1 - division } else { division }
}

/// Division 1 is the top.
fn division(id: i32) -> BlazeDivision {
    BlazeDivision {
        id: wire(id),
        name: Some(format!("Division {id}")),
        short_name: Some(format!("Div {id}")),
        // The number in the division shield.
        abbreviation: Some(format!("{id}")),
        sort_name: Some(format!("{id:02}")),
        group_id: 1,
        cup_id: CUP,
        next_id: if id > 1 { wire(id - 1) } else { 0 },
        previous_id: if id < DIVISIONS { wire(id + 1) } else { 0 },
        hold_points: if id == DIVISIONS { 0 } else { 8 },
        promotion_points: if id == 1 { 0 } else { 12 },
        title_points: 16,
        last_title: id == 1,
        reward_hold: 500 + (DIVISIONS - id) * 100,
        reward_promotion: 1000 + (DIVISIONS - id) * 150,
        reward_title: 2000 + (DIVISIONS - id) * 250,
        reward_relegation: 0,
    }
}

/// A club's season (C# `Record`): the current one's games and goals, how the last one ended, and
/// the career (getOverallSeasonInfo).
#[derive(Clone, Copy)]
pub struct Record {
    season: i32,
    division: i32,
    wins: i32,
    losses: i32,
    otl: i32,
    ties: i32,
    goals_for: i32,
    goals_against: i32,
    prev_season: i32,
    prev_wins: i32,
    prev_losses: i32,
    prev_otl: i32,
    prev_ties: i32,
    prev_points: i32,
    prev_division: i32,
    /// The points of the club's latest game (the post-game bar grows from before it).
    last_game_points: i32,
    /// SeasonState of the last season's end: 0 none yet, 2 title, 4 promoted, 6 relegated, 8 held.
    last_state: i32,
    promotions: i32,
    relegations: i32,
    holds: i32,
    titles: i32,
    /// Titles of division 1.
    leagues_won: i32,
    /// -1: no season finished.
    best_division: i32,
    best_points: i32,
    past_wins: i32,
    past_losses: i32,
    past_otl: i32,
    past_ties: i32,
    past_goals_for: i32,
    past_goals_against: i32,
}

impl Default for Record {
    fn default() -> Self {
        Record { season: 1, division: DIVISIONS, wins: 0, losses: 0, otl: 0, ties: 0, goals_for: 0, goals_against: 0, prev_season: 0,
            prev_wins: 0, prev_losses: 0, prev_otl: 0, prev_ties: 0, prev_points: 0, prev_division: 0, last_game_points: 0, last_state: 0,
            promotions: 0, relegations: 0, holds: 0, titles: 0, leagues_won: 0, best_division: -1, best_points: 0, past_wins: 0,
            past_losses: 0, past_otl: 0, past_ties: 0, past_goals_for: 0, past_goals_against: 0 }
    }
}

/// The season's points at its pace (the hub's "Projected"); -1 = N/A (no game yet).
fn projected(points: i32, games: i32) -> i32 {
    if games > 0 { points * GAMES_PER_SEASON / games } else { -1 }
}

/// How a season ended (SeasonState): title 2, promoted 4, relegated 6, held 8.
fn season_state(title: bool, from: i32, to: i32) -> i32 {
    if title { 2 } else if to < from { 4 } else if to > from { 6 } else { 8 }
}

impl Record {
    /// A finished game (won 1 or 3, lost 2 or 5, an overtime loss 4) with its goals. The tenth
    /// ends the season: enough points hold the division (more go up, the most win its title, too
    /// few go down). Returns the coins it is worth in HUT; None: no result.
    fn play(&mut self, result: u8, goals: Option<(i32, i32)>) -> Option<i32> {
        let r = self;
        match result {
            1 | 3 => (r.wins, r.last_game_points) = (r.wins + 1, POINTS_WIN),
            2 | 5 => (r.losses, r.last_game_points) = (r.losses + 1, POINTS_LOSS),
            4 => (r.otl, r.last_game_points) = (r.otl + 1, POINTS_OTL),
            _ => return None,
        }
        if let Some((f, a)) = goals {
            r.goals_for += f;
            r.goals_against += a;
        }
        if r.games() < GAMES_PER_SEASON {
            return Some(0);
        }
        let mut reward = 0;
        let d = division(r.division);
        let points = r.points();
        let mut next = r.division;
        let title = points >= d.title_points;
        if title {
            reward = d.reward_title;
        }
        if d.promotion_points > 0 && points >= d.promotion_points {
            next = r.division - 1;
            reward = reward.max(d.reward_promotion);
        } else if points >= d.hold_points {
            reward = reward.max(d.reward_hold);
        } else if r.division < DIVISIONS {
            next = r.division + 1;
        }
        let better = r.best_division < 0 || r.division < r.best_division || (r.division == r.best_division && points > r.best_points);
        *r = Record {
            season: r.season + 1, division: next, prev_season: r.season, prev_division: r.division, prev_points: points,
            prev_wins: r.wins, prev_losses: r.losses, prev_otl: r.otl, prev_ties: r.ties,
            last_game_points: r.last_game_points, last_state: season_state(title, r.division, next),
            promotions: r.promotions + (next < r.division) as i32,
            relegations: r.relegations + (next > r.division) as i32,
            holds: r.holds + (next == r.division && !title) as i32,
            titles: r.titles + title as i32,
            leagues_won: r.leagues_won + (title && r.division == 1) as i32,
            best_division: if better { r.division } else { r.best_division },
            best_points: if better { points } else { r.best_points },
            past_wins: r.past_wins + r.wins, past_losses: r.past_losses + r.losses, past_otl: r.past_otl + r.otl,
            past_ties: r.past_ties + r.ties, past_goals_for: r.past_goals_for + r.goals_for,
            past_goals_against: r.past_goals_against + r.goals_against,
            ..Record::default()
        };
        Some(reward)
    }

    fn games(&self) -> i32 {
        self.wins + self.losses + self.otl + self.ties
    }

    fn points(&self) -> i32 {
        self.wins * POINTS_WIN + self.otl * POINTS_OTL + self.ties * POINTS_TIE + self.losses * POINTS_LOSS
    }

    /// C#'s JSON (System.Text.Json's property names), the computed Games and Points too.
    fn to_json(self) -> String {
        let fields = [("Season", self.season), ("Division", self.division), ("Wins", self.wins), ("Losses", self.losses),
            ("OvertimeLosses", self.otl), ("Ties", self.ties), ("GoalsFor", self.goals_for), ("GoalsAgainst", self.goals_against),
            ("PrevSeason", self.prev_season), ("PrevWins", self.prev_wins), ("PrevLosses", self.prev_losses),
            ("PrevOvertimeLosses", self.prev_otl), ("PrevTies", self.prev_ties), ("PrevPoints", self.prev_points),
            ("PrevDivision", self.prev_division), ("LastGamePoints", self.last_game_points), ("LastState", self.last_state),
            ("Promotions", self.promotions), ("Relegations", self.relegations), ("Holds", self.holds), ("Titles", self.titles),
            ("LeaguesWon", self.leagues_won), ("BestDivision", self.best_division), ("BestPoints", self.best_points),
            ("PastWins", self.past_wins), ("PastLosses", self.past_losses), ("PastOvertimeLosses", self.past_otl),
            ("PastTies", self.past_ties), ("PastGoalsFor", self.past_goals_for), ("PastGoalsAgainst", self.past_goals_against),
            ("Games", self.games()), ("Points", self.points())];
        Json::Object(fields.into_iter().map(|(k, v)| (k.to_string(), v.into())).collect()).to_string()
    }

    /// A record C# or this server wrote; anything unreadable is a new record (as C#).
    fn from_json(s: &str) -> Option<Record> {
        let Ok(Json::Object(m)) = serde_json::from_str::<Json>(s) else { return None };
        let d = Record::default();
        let i = |k: &str, def: i32| m.get(k).and_then(Json::as_i64).map(|v| v as i32).unwrap_or(def);
        Some(Record {
            season: i("Season", d.season), division: i("Division", d.division), wins: i("Wins", 0), losses: i("Losses", 0),
            otl: i("OvertimeLosses", 0), ties: i("Ties", 0), goals_for: i("GoalsFor", 0), goals_against: i("GoalsAgainst", 0),
            prev_season: i("PrevSeason", 0), prev_wins: i("PrevWins", 0), prev_losses: i("PrevLosses", 0),
            prev_otl: i("PrevOvertimeLosses", 0), prev_ties: i("PrevTies", 0), prev_points: i("PrevPoints", 0),
            prev_division: i("PrevDivision", 0), last_game_points: i("LastGamePoints", 0), last_state: i("LastState", 0),
            promotions: i("Promotions", 0), relegations: i("Relegations", 0), holds: i("Holds", 0), titles: i("Titles", 0),
            leagues_won: i("LeaguesWon", 0), best_division: i("BestDivision", -1), best_points: i("BestPoints", 0),
            past_wins: i("PastWins", 0), past_losses: i("PastLosses", 0), past_otl: i("PastOvertimeLosses", 0),
            past_ties: i("PastTies", 0), past_goals_for: i("PastGoalsFor", 0), past_goals_against: i("PastGoalsAgainst", 0),
        })
    }

    /// A record from before the career fields that already finished a season: its last season is
    /// known (prev_*), the ones before it are not.
    fn backfill(&mut self) {
        if self.prev_season <= 0 || self.best_division >= 0 {
            return;
        }
        self.best_division = self.prev_division;
        self.best_points = self.prev_points;
        self.past_wins = self.prev_wins;
        self.past_losses = self.prev_losses;
        self.past_otl = self.prev_otl;
        self.past_ties = self.prev_ties;
        let title = self.prev_points >= division(self.prev_division).title_points;
        if title {
            self.titles = 1;
            if self.prev_division == 1 {
                self.leagues_won = 1;
            }
        }
        if self.division < self.prev_division {
            self.promotions = 1;
        } else if self.division > self.prev_division {
            self.relegations = 1;
        } else if !title {
            self.holds = 1;
        }
        self.last_state = season_state(title, self.prev_division, self.division);
    }

    fn info(&self) -> CurrentSeasonInfo {
        let before = if self.games() > 0 { self.points() - self.last_game_points } else { 0 };
        CurrentSeasonInfo {
            season: self.season, division: wire(self.division), wins: self.wins, losses: self.losses, overtime_losses: self.otl,
            ties: self.ties, games_played: self.games(), goals_for: self.goals_for, goals_against: self.goals_against,
            season_points: self.points(), ranking_points: self.points(), projected_points: projected(self.points(), self.games()),
            prev_points: before, prev_projected_points: projected(before, self.games() - 1), prev_wins: self.prev_wins,
            prev_losses: self.prev_losses, prev_overtime_losses: self.prev_otl, prev_ties: self.prev_ties,
        }
    }

    /// The career: Career History, Best Season Finish and, while the next season has no game yet,
    /// how the last one ended.
    fn overall(&self) -> OverallSeasonInfo {
        OverallSeasonInfo {
            titles_won: self.titles, leagues_won: self.leagues_won, promotions: self.promotions, holds: self.holds,
            relegations: self.relegations, ranking_points: self.points(), division: wire(self.division),
            prev_division: wire(self.prev_division), best_division: wire(self.best_division), best_points: self.best_points,
            state: if self.games() == 0 { self.last_state } else { 0 }, season: self.season,
            wins: self.past_wins + self.wins, losses: self.past_losses + self.losses, ties: self.past_ties + self.ties,
            overtime_losses: self.past_otl + self.otl, prev_wins: self.prev_wins, prev_losses: self.prev_losses,
            prev_ties: self.prev_ties, prev_overtime_losses: self.prev_otl, goals_for: self.past_goals_for + self.goals_for,
            goals_against: self.past_goals_against + self.goals_against, star_level: 0,
            group_titles: Some(vec![(1, self.titles)]), cup_results: Some(vec![]),
        }
    }
}

async fn load(srv: &Server, user: i64) -> Record {
    let Some(db) = srv.db.as_ref().filter(|_| user != 0) else { return Record::default() };
    match db.user_setting(user, SEASON_KEY).await {
        Ok(s) => {
            let mut r = Record::from_json(&s).unwrap_or_default();
            r.backfill();
            r
        }
        Err(e) => {
            log_warn!("SportsSeasonsComponent", "{user}: season record not read: {e}");
            Record::default()
        }
    }
}

/// A season game's goals, from its HUT game report (which comes before the result), by player.
fn goals() -> &'static Mutex<HashMap<i64, (i32, i32)>> {
    static G: OnceLock<Mutex<HashMap<i64, (i32, i32)>>> = OnceLock::new();
    G.get_or_init(Default::default)
}

/// A HUT season game's report (GameReportingComponent's hook): only a matchmade HUT game, only
/// its players' lines, and (ReportTrust not Off) each player's own goals from their own report.
pub fn note_report(srv: &Server, game: u64, game_type: &str, lines: Option<&[(Value, Value)]>, reporter: i64) {
    if game_type != "gameType6" || srv.cfg.hut_sandbox_credits > 0 {
        return;
    }
    let season_game = srv.gm.lock().unwrap().games.get(&game).is_some_and(|g| g.matchmade && g.is_ultimate_team());
    let (Some(lines), Some(players), true) = (lines, crate::state::results::players(game), season_game) else { return };
    let all: Vec<(i64, i32)> = lines.iter().filter_map(|(k, v)| {
        let id = k.as_int()? as i64;
        let Value::Struct(s) = v else { return None };
        players.contains(&id).then(|| (id, s.int("SCOR").unwrap_or(0) as i32))
    }).collect();
    if all.len() != 2 {
        return;
    }
    let only = (!srv.cfg.game_report_trust.eq_ignore_ascii_case("Off")).then_some(reporter);
    let mut g = goals().lock().unwrap();
    if only.is_none_or(|o| o == all[0].0) {
        g.insert(all[0].0, (all[0].1, all[1].1));
    }
    if only.is_none_or(|o| o == all[1].0) {
        g.insert(all[1].0, (all[1].1, all[0].1));
    }
}

/// The goals (for, against) the game report gave the club's last game, taken: a tournament
/// game's bracket score (they are not a season game's).
pub fn take_goals(user: i64) -> Option<(i32, i32)> {
    goals().lock().unwrap().remove(&user)
}

/// A season game's result (MatchResult: won 1 or 3, lost 2 or 5, a draw 4). The tenth game ends the
/// season: enough points hold the division (more go up, the most win its title, too few go down).
pub async fn record_result(srv: &Server, hut: &Hut, user: i64, result: u8) {
    let mut r = load(srv, user).await;
    let goals = goals().lock().unwrap().remove(&user);
    let Some(reward) = r.play(result, goals) else { return };
    if let Some(db) = &srv.db {
        if let Err(e) = db.set_user_setting(user, SEASON_KEY, &r.to_json()).await {
            log_warn!("SportsSeasonsComponent", "{user}: season record not saved: {e}");
        }
    }
    if reward > 0 {
        if let Err(e) = hut.deposit(user, reward).await {
            log_warn!("SportsSeasonsComponent", "{user}: season reward not paid: {e:?}");
        }
    }
    log_info!("SportsSeasonsComponent", "HUT season: {user} {}season {} division {} {}-{}-{}",
        if reward > 0 { format!("season over, {reward} coins, ") } else { String::new() }, r.season, r.division, r.wins, r.losses, r.otl);
}

/// An EASHL club's season; the finished seasons' totals are its all-time record less this season,
/// so the games from before seasons counted (2026-12-23) stay in its overall record.
fn club_season(json: &str, wins: i32, losses: i32, otl: i32) -> Record {
    let mut r = Record::from_json(json).unwrap_or_default();
    r.past_wins = (wins - r.wins).max(0);
    r.past_losses = (losses - r.losses).max(0);
    r.past_otl = (otl - r.otl).max(0);
    r
}

/// EASHL asks for a club by its club id (HUT by the player's Blaze id): the club's season.
async fn club_record(srv: &Server, member: i64) -> Option<Record> {
    if member <= 0 || member > u32::MAX as i64 {
        return None;
    }
    let (w, l, otl, json) = srv.db.as_ref()?.club_season(member as u32).await.ok()??;
    Some(club_season(&json, w, l, otl))
}

/// A club game ("W", "OTL" or "L"), already on the club's all-time record, in its season (C#
/// SportsSeasonsComponent.RecordClubResult). One at a time: a club can finish two games at once.
pub async fn record_club_result(db: &crate::db::Db, club: u32, result: &str, goals_for: i32, goals_against: i32) {
    static ONE: tokio::sync::Mutex<()> = tokio::sync::Mutex::const_new(());
    let _one = ONE.lock().await;
    let mut r = match db.club_season(club).await {
        Ok(Some((w, l, otl, json))) => club_season(&json, w, l, otl),
        Ok(None) => return,
        // Not over with a new record: the season would be lost.
        Err(e) => return log_warn!("SportsSeasonsComponent", "club {club}: season not read: {}", crate::db::describe(&e)),
    };
    let season = r.season;
    r.play(match result { "W" => 1, "OTL" => 4, _ => 2 }, Some((goals_for, goals_against)));
    if let Err(e) = db.set_club_season(club, &r.to_json()).await {
        log_warn!("SportsSeasonsComponent", "club {club}: season not saved: {}", crate::db::describe(&e));
    }
    log_info!("SportsSeasonsComponent", "EASHL season: club {club} {}season {} division {} {}-{}-{}",
        if r.season > season { "season over, " } else { "" }, r.season, r.division, r.wins, r.losses, r.otl);
}

/// An EASHL club on the season boards.
pub struct ClubSeason {
    pub id: u32,
    pub name: String,
    pub region: i64,
    season: Record,
    wins: i32,
    losses: i32,
    otl: i32,
}

impl ClubSeason {
    /// The ranked stat and the columns: the HUT board's, then the summary card's own
    /// (stats.rs club_season_columns).
    pub fn board(&self) -> (String, Vec<String>) {
        let (ranked, mut cells) = season_columns(&self.season, self.wins, self.losses, self.otl);
        let s = &self.season;
        // Before a first finished season the best division is the one they play in.
        let best = if s.best_division < 0 { s.division } else { s.best_division };
        cells.extend([s.otl, s.season, s.leagues_won, 0, 0, s.titles, s.promotions, s.relegations, best, 11 - s.division].map(|v| v.to_string()));
        (ranked, cells)
    }
}

/// Every EASHL club, best first, as HUT's standings: the top division, season points, goal
/// difference, all-time points, wins, then the oldest (C# SportsSeasonsComponent.ClubStandings).
pub async fn club_standings(srv: &Server) -> Vec<ClubSeason> {
    let Some(db) = &srv.db else { return vec![] };
    let mut all: Vec<ClubSeason> = match db.club_standings().await {
        Ok(rows) => rows.into_iter().map(|c| ClubSeason { season: club_season(&c.season, c.wins, c.losses, c.otl), id: c.id, name: c.name,
            region: c.region, wins: c.wins, losses: c.losses, otl: c.otl }).collect(),
        Err(e) => {
            log_warn!("SportsSeasonsComponent", "club standings: {}", crate::db::describe(&e));
            return vec![];
        }
    };
    let gd = |s: &ClubSeason| s.season.goals_for - s.season.goals_against;
    // Stable: equal ones keep the all-time order.
    all.sort_by(|a, b| a.season.division.cmp(&b.season.division).then(b.season.points().cmp(&a.season.points())).then(gd(b).cmp(&gd(a))));
    all
}

fn season_columns(s: &Record, wins: i32, losses: i32, otl: i32) -> (String, Vec<String>) {
    // The board's player card reads cells by position, as on the Elo board (stats.rs entries).
    (s.points().to_string(), vec![format!("{wins}-{losses}-{otl}"), format!("Division {}", s.division),
        s.points().to_string(), s.wins.to_string(), s.losses.to_string(), (s.wins + s.losses + s.otl).to_string()])
}

/// A HUT club in the standings: its name, this season's record and its all-time one.
pub struct Standing {
    pub user: i64,
    pub name: String,
    season: Record,
    wins: i32,
    losses: i32,
    otl: i32,
}

impl Standing {
    /// The HUT board's ranked stat and columns (StatsComponent): division, points, the season's
    /// record, goals for and against, the all-time record.
    pub fn board(&self) -> (String, Vec<String>) {
        season_columns(&self.season, self.wins, self.losses, self.otl)
    }

    /// Every online game: wins, losses, overtime losses (`wins` and the others here count Single Player's too).
    fn online(&self) -> (i32, i32, i32) {
        let s = &self.season;
        (s.past_wins + s.wins, s.past_losses + s.losses, s.past_otl + s.otl)
    }

    /// What the website ranks by: the win rate the online record proves (the lower end of its 95% Wilson
    /// interval), so 84-1 beats 80-8 and neither a 1-0 nor a 100-100 gets past them. None: no online game.
    pub fn score(&self) -> Option<f64> {
        let (w, l, otl) = self.online();
        let (n, z2) = ((w + l + otl) as f64, 1.96f64 * 1.96);
        let p = w as f64 / n;
        (n > 0.0).then(|| ((p + z2 / (2.0 * n) - 1.96 * (p * (1.0 - p) / n + z2 / (4.0 * n * n)).sqrt()) / (1.0 + z2 / n)).max(0.0))
    }

    /// The website's row (site.rs): the online record.
    pub fn json(&self) -> Json {
        let (s, (w, l, otl)) = (&self.season, self.online());
        serde_json::json!({"team": self.name, "w": w, "l": l, "otl": otl,
            "gf": s.past_goals_for + s.goals_for, "ga": s.past_goals_against + s.goals_against})
    }
}

/// A club's place this season (OSDK seasonal play getMySeasonDetails, the club summary card's
/// "Monthly Rank"): its division as sent (11 - division), its rank by season and by all-time
/// points, from 1; None for a club not here.
pub async fn club_ranks(srv: &Server, club: i64) -> Option<(i32, usize, usize)> {
    let all = club_standings(srv).await;
    let at = all.iter().position(|c| c.id as i64 == club)?;
    let points = |c: &ClubSeason| (2 * c.wins + c.otl, c.wins);
    let mine = points(&all[at]);
    // Clubs level on both are ordered by age (db club_standings).
    let ahead = all.iter().filter(|c| points(c) > mine || (points(c) == mine && c.id < all[at].id)).count();
    Some((11 - all[at].season.division, at + 1, ahead + 1))
}

/// Every HUT club (hut_gamer_info: made at its first visit), best first: the top division, then
/// season points, goal difference, all-time wins (SportsSeasonsComponent.Standings).
pub async fn standings(srv: &Server) -> Vec<Standing> {
    let Some(db) = &srv.db else { return vec![] };
    let seasons: HashMap<i64, Record> = match db.rows("SELECT user_id, config_value FROM user_settings WHERE config_key = $1", &[SEASON_KEY]).await {
        Ok(rows) => rows.iter().filter_map(|r| Some((r.get::<_, i64>(0), Record::from_json(&r.get::<_, String>(1))?))).collect(),
        Err(_) => HashMap::new(),
    };
    // hut_general_info.stats: index 8 wins, 9 losses, 10 OTL (SQL arrays count from 1). HUT's
    // tables are not there when it is off: no clubs.
    let Ok(rows) = db.rows("SELECT g.user_id, COALESCE(NULLIF(g.team_name, ''), g.user_id::text), \
        COALESCE(i.stats[9], 0), COALESCE(i.stats[10], 0), COALESCE(i.stats[11], 0) \
        FROM hut_gamer_info g LEFT JOIN hut_general_info i ON i.user_id = g.user_id", &[]).await else { return vec![] };
    let mut all: Vec<Standing> = rows.iter().map(|r| {
        let user: i64 = r.get(0);
        let mut season = seasons.get(&user).copied().unwrap_or_default();
        season.backfill();
        Standing { user, name: r.get(1), season, wins: r.get(2), losses: r.get(3), otl: r.get(4) }
    }).collect();
    let gd = |s: &Standing| s.season.goals_for - s.season.goals_against;
    all.sort_by(|a, b| a.season.division.cmp(&b.season.division).then(b.season.points().cmp(&a.season.points()))
        .then(gd(b).cmp(&gd(a))).then(b.wins.cmp(&a.wins)).then(a.user.cmp(&b.user)));
    all
}

pub async fn dispatch(srv: &Arc<Server>, conn: &Conn, command: u16, req: &Struct) -> Answer {
    match command {
        // reportGameResult, registerMember, deregisterMember
        1..=3 => Ok(Struct::new()),
        4 => {
            // COL tints the division shield (0 drew it black), ASS is the title trophy, LASS division 1's.
            let club = req.int("SEAS") == Some(CLUB_SEASON_ID as i128);
            let groups = vec![DivisionGroup { id: 1, name: Some(if club { "EASHL" } else { "Hockey Ultimate Team" }.into()), color: 0xFFFFFF, asset_id: 1 }];
            Ok(SeasonConfig {
                season_id: if club { CLUB_SEASON_ID as i32 } else { SEASON_ID }, member_type: 0, max_games: GAMES_PER_SEASON, matches_per_game: 1, points_win: POINTS_WIN,
                points_overtime_loss: POINTS_OTL, points_tie: POINTS_TIE, points_loss: POINTS_LOSS,
                // Worst division first: the hub bar takes the first and last entries' ids as its bounds.
                divisions: Some((1..=DIVISIONS).rev().map(|d| {
                    // EASHL seasons pay no coins.
                    if club { BlazeDivision { reward_hold: 0, reward_promotion: 0, reward_title: 0, ..division(d) } } else { division(d) }
                }).collect()), groups: Some(groups), league_asset_id: 2,
                cups: Some(vec![DivisionGroup { id: CUP, name: Some(String::new()), color: 0xFFFFFF, asset_id: 1 }]), trophies: Some(vec![]),
                ..Default::default()
            }.to_struct())
        }
        // getCurrentSeasonInfo, getOverallSeasonInfo (the career).
        5 | 6 => {
            let q = SeasonMemberRequest::from_struct(req)?;
            let r = match club_record(srv, q.member_id).await {
                Some(c) => c,
                None => load(srv, if q.member_id != 0 { q.member_id } else { srv.player_of(conn).map(|p| p.id()).unwrap_or(0) }).await,
            };
            Ok(if command == 5 { r.info().to_struct() } else { r.overall().to_struct() })
        }
        7 => Ok(RecentGames { games: Some(vec![]) }.to_struct()),
        // How many clubs each division holds (the World Table), by the id the client gets; a club
        // with no season game yet is in the bottom division.
        8 => {
            let mut sizes: Vec<(i32, i32)> = (1..=DIVISIONS).rev().map(|d| (wire(d), 0)).collect();
            let divisions: Vec<i32> = if req.int("SID") == Some(CLUB_SEASON_ID as i128) {
                club_standings(srv).await.iter().map(|c| c.season.division).collect()
            } else {
                standings(srv).await.iter().map(|c| c.season.division).collect()
            };
            for d in divisions {
                if let Some(s) = sizes.iter_mut().find(|s| s.0 == wire(d)) {
                    s.1 += 1;
                }
            }
            Ok(DivisionSizes { division_sizes: Some(sizes) }.to_struct())
        }
        _ => Err(Fail::Code(ERR_SYSTEM)),
    }
}

/// SportsCups: no cup runs, so a club is in none.
pub fn cups_dispatch(command: u16) -> Answer {
    match command {
        1 => Ok(CupInfo { season_id: SEASON_ID as u32, ..Default::default() }.to_struct()),
        _ => Ok(Struct::new()),
    }
}
