//! HUT's own files, as C# reads them (YamlDotNet, property names matched ignoring case, unknown
//! keys ignored): `packs.yml` (the store and what each pack holds), `tournaments.yml` and
//! `hut-config.yml` (getConfig's numbers), from the working folder.

use blaze_proto::types::*;

use crate::config::{parse, Node};

#[derive(Clone, Copy, Default)]
pub struct Range {
    pub start: i64,
    pub end: i64,
}

/// A pack filter (HutPackFactory.BuildQuery): numbers and booleans only.
#[derive(Clone, Default)]
pub struct Filters {
    pub rating: Option<Range>,
    pub z_rating: Option<Range>,
    pub zcat: Option<Range>,
    pub rare: Option<i64>,
    pub z_victory: Option<i64>,
    pub z_legendary: Option<i64>,
    pub is_away: Option<bool>,
    pub alternative: Option<bool>,
    pub preferred_position: Option<i64>,
    pub legacy: Option<bool>,
}

#[derive(Clone)]
pub struct CardSpec {
    pub card_type: String,
    pub count: i64,
    pub category: String,
    pub filters: Option<Filters>,
}

#[derive(Clone, Default)]
pub struct Randomized {
    pub count: i64,
    pub weights: Vec<(String, f32)>,
    pub items: Vec<CardSpec>,
}

#[derive(Clone, Default)]
pub struct Loot {
    pub guaranteed: Vec<CardSpec>,
    pub randomized: Vec<Randomized>,
    pub limits: Vec<(String, i64)>,
}

#[derive(Clone, Default)]
pub struct Pack {
    pub pack_id: i64,
    pub pack_store_id: i64,
    pub coin_cost: i64,
    pub attributes: i64,
    pub availability: i64,
    pub start_date: i64,
    pub end_date: i64,
    pub quantity: i64,
    pub sale_type: i64,
    pub state: i64,
    pub name: String,
    pub description: String,
    pub folder: i64,
    pub category: i64,
    pub art_id: i64,
    pub premium: i64,
    pub loot: Loot,
}

pub struct Folder {
    pub id: i64,
    pub name: String,
    pub description: String,
}

#[derive(Default)]
pub struct Tournament {
    pub info: TournamentInfo,
}

pub struct HutFiles {
    pub folders: Vec<Folder>,
    pub packs: Vec<Pack>,
    pub tournaments: Vec<Tournament>,
    /// Settings by index ([0] the friend list limit); the client gets only CLIENT_VALUE_SLOTS.
    pub values: Vec<i32>,
    pub awards: Awards,
    /// The most coins offline games pay a club a day (offline.rs); 0: no limit.
    pub offline_coins_per_day: i32,
}

/// Coins per count (a deduction is negative) and the most counts paid.
#[derive(Clone, Copy)]
pub struct Award {
    pub rate: i32,
    pub cap: i32,
}

/// hut-config.yml `Awards` (C# HutConfig.GameAwards): the coins of a game's Game Awards screen,
/// which the client works out from getConfig's list and sends as playGame CRED.
pub struct Awards {
    pub completion: i32,
    pub goals: Award,
    pub shots: Award,
    pub hits: Award,
    pub faceoffs_won: Award,
    pub time_on_attack: Award,
    pub power_play: Award,
    pub passes: Award,
    pub goals_against: Award,
    pub penalties: Award,
    pub icings: Award,
    pub offsides: Award,
    pub fan_appreciation: i32,
}

const fn award(rate: i32, cap: i32) -> Award {
    Award { rate, cap }
}

impl Default for Awards {
    fn default() -> Self {
        Awards {
            // ZamboniUltimateTeam's rates (hut-config.yml); Completion and the caps are RinkSide's.
            completion: 1000, goals: award(50, 10), shots: award(2, 40), hits: award(2, 30), faceoffs_won: award(2, 30),
            time_on_attack: award(5, 20), power_play: award(1, 100), passes: award(1, 100), goals_against: award(-50, 10),
            penalties: award(-2, 10), icings: award(-2, 5), offsides: award(-2, 5), fan_appreciation: 100,
        }
    }
}

/// hut-config.yml `OfflineCoinsPerDay` when the file has none: about 12 offline games.
pub const OFFLINE_COINS_PER_DAY: i32 = 15_000;

/// The slots of hut-config.yml's Values the client reads (getConfig's CFGL). The auction house's
/// (52-59 listing prices, 63-74 search ranges and steps, 75-76 bids, 77-79 trade offer coins) are
/// named by the client itself: guest sub_82F8C9D8 copies them into its data under keys such as
/// MINIMUMPRICE_INTERVAL, at CFGL offset slot * 8. A probe (each slot sent as 1000 + its index)
/// agreed: Starting Price showed 1,054 (its default 53 under its minimum 54), Buy Now Price 1,057
/// (its maximum 57), search Maximum Price 1,069. 103 is the Consumables pile's size (New Items
/// showed "1/1,103"). Sent as 0 until 2026-12-19, they left every price fixed and room for one
/// consumable. 60-62 (DURATION_*) are left out: the client lists 1 hour to 3 days by itself.
pub const CLIENT_VALUE_SLOTS: [usize; 26] = [
    52, 53, 54, 55, 56, 57, 58, 59, 63, 64, 65, 66, 67, 68, 69, 70, 71, 72, 73, 74, 75, 76, 77, 78, 79, 103,
];

/// getConfig's CFGL (144 entries): the Game Awards slots from `awards`, the slots in
/// CLIENT_VALUE_SLOTS from `values` (a slot past its end stays 0); every other slot stays 0.
/// Online games (matchRegisterStart's online flag) pay their Game Awards total x Values[1] %
/// (ZamboniUltimateTeam's online multiplier is 200; the shipped file's 250); 100 without it.
pub fn online_percent(values: &[i32]) -> i32 {
    values.get(1).copied().filter(|v| *v > 0).unwrap_or(100)
}

/// `offline_left`: what offline games can still pay the club today (hut/offline.rs), None without a limit.
pub fn client_config(values: &[i32], awards: &Awards, offline_left: Option<i64>) -> Vec<i64> {
    let mut list = awards.client_config();
    // Slot 1: the online percent, which the client scales an online game's award rates by
    // (online/client/hut/hut_coins.cpp; an older client does not read it).
    list[1] = online_percent(values) as i64;
    // Slot 2: one more than it, so that 0 says nothing: the client then tells the player his game was over the limit.
    list[2] = offline_left.map_or(0, |c| c + 1);
    for i in CLIENT_VALUE_SLOTS {
        list[i] = values.get(i).copied().unwrap_or(0) as i64;
    }
    list
}

impl Awards {
    /// The award slots of getConfig's CFGL (144 entries): each rate at an odd index from 27 and
    /// its cap at the next, the Fan Appreciation base at 138; every other slot 0.
    pub fn client_config(&self) -> Vec<i64> {
        let mut list = vec![0i64; 144];
        let pairs = [award(self.completion, 1), self.goals, self.shots, self.hits, self.faceoffs_won, self.time_on_attack,
            self.power_play, self.passes, self.goals_against, self.penalties, self.icings, self.offsides];
        for (i, a) in pairs.iter().enumerate() {
            list[27 + 2 * i] = a.rate as i64;
            list[28 + 2 * i] = a.cap as i64;
        }
        list[138] = self.fan_appreciation as i64;
        list
    }

    /// The most a game can award: every positive award at its cap and the Fan Appreciation base
    /// ten times over (its formula is the client's); a playGame CRED above it is clamped.
    pub fn max_game_credits(&self) -> i32 {
        let positive = [self.goals, self.shots, self.hits, self.faceoffs_won, self.time_on_attack, self.power_play, self.passes];
        self.completion.max(0) + positive.iter().map(|a| a.rate.max(0) * a.cap.max(0)).sum::<i32>() + self.fan_appreciation.max(0) * 10
    }
}

fn awards(m: &[(String, Node)]) -> Result<Awards, String> {
    let d = Awards::default();
    // A pair named in the file is read as given (a missing Rate or Cap 0, as YamlDotNet makes a new Award).
    let a = |key: &str, def: Award| -> Result<Award, String> {
        match get(m, key) {
            Some(Node::Map(p)) => Ok(Award { rate: int(p, "Rate", 0)? as i32, cap: int(p, "Cap", 0)? as i32 }),
            Some(_) => Err(format!("Awards {key}: not a map")),
            None => Ok(def),
        }
    };
    Ok(Awards {
        completion: int(m, "Completion", d.completion as i64)? as i32,
        goals: a("Goals", d.goals)?,
        shots: a("Shots", d.shots)?,
        hits: a("Hits", d.hits)?,
        faceoffs_won: a("FaceoffsWon", d.faceoffs_won)?,
        time_on_attack: a("TimeOnAttack", d.time_on_attack)?,
        power_play: a("PowerPlay", d.power_play)?,
        passes: a("Passes", d.passes)?,
        goals_against: a("GoalsAgainst", d.goals_against)?,
        penalties: a("Penalties", d.penalties)?,
        icings: a("Icings", d.icings)?,
        offsides: a("Offsides", d.offsides)?,
        fan_appreciation: int(m, "FanAppreciation", d.fan_appreciation as i64)? as i32,
    })
}

impl Pack {
    /// How many cards it holds.
    pub fn size(&self) -> i64 {
        self.loot.guaranteed.iter().map(|c| c.count).chain(self.loot.randomized.iter().map(|r| r.count)).sum()
    }

    /// What the store shows (C# `Pack.StorePackTypeData`), C#'s casts kept.
    pub fn store_data(&self) -> StorePackTypeData {
        StorePackTypeData {
            id: StorePackId(self.pack_store_id as i16),
            coin_cost: self.coin_cost as i32,
            attributes: StorePackAttribute(self.attributes as u8),
            availability: StorePackAvailability(self.availability as u8),
            start_date: self.start_date as u32,
            end_date: self.end_date as u32,
            quantity: self.quantity as i32,
            sale_type: StoreSaleType(self.sale_type as u8),
            state: StorePackState(self.state as u8),
            name: Some(self.name.clone()),
            description: Some(self.description.clone()),
            description_extra: Some(String::new()),
            dimensions: Some(String::new()),
            folder: self.folder as u8,
            category: self.category as u8,
            art_id: self.art_id as u16,
            asset_id: self.art_id as u32,
            pack_id: self.pack_store_id as i16,
            pack_type_id: self.pack_id as i16,
            premium: self.premium as u8,
            // No jumbo version of any pack: the purchase popup offers the coin price alone.
            jumbo_pack_id: -1,
            ..Default::default()
        }
    }
}

fn get<'a>(m: &'a [(String, Node)], key: &str) -> Option<&'a Node> {
    m.iter().find(|(k, _)| k.eq_ignore_ascii_case(key)).map(|(_, v)| v)
}

fn text(n: Option<&Node>) -> Option<&str> {
    match n {
        Some(Node::Scalar(s)) if !s.is_empty() => Some(s),
        _ => None,
    }
}

fn int(m: &[(String, Node)], key: &str, default: i64) -> Result<i64, String> {
    match text(get(m, key)) {
        Some(s) => s.trim().parse().map_err(|_| format!("{key}: {s:?} is not a number")),
        None => Ok(default),
    }
}

fn opt_int(m: &[(String, Node)], key: &str) -> Result<Option<i64>, String> {
    text(get(m, key)).map(|s| s.trim().parse().map_err(|_| format!("{key}: {s:?} is not a number"))).transpose()
}

fn opt_bool(m: &[(String, Node)], key: &str) -> Result<Option<bool>, String> {
    text(get(m, key)).map(|s| match s.to_ascii_lowercase().as_str() {
        "true" => Ok(true),
        "false" => Ok(false),
        _ => Err(format!("{key}: {s:?} is not true or false")),
    }).transpose()
}

fn string(m: &[(String, Node)], key: &str, default: &str) -> String {
    text(get(m, key)).unwrap_or(default).to_string()
}

fn map(n: &Node) -> &[(String, Node)] {
    match n {
        Node::Map(m) => m,
        _ => &[],
    }
}

fn list(n: Option<&Node>) -> &[Node] {
    match n {
        Some(Node::List(l)) => l,
        _ => &[],
    }
}

fn range(m: &[(String, Node)], key: &str) -> Result<Option<Range>, String> {
    get(m, key).filter(|n| matches!(n, Node::Map(_))).map(|n| {
        let r = map(n);
        Ok(Range { start: int(r, "RangeStart", 0)?, end: int(r, "RangeEnd", 0)? })
    }).transpose()
}

fn card_spec(n: &Node) -> Result<CardSpec, String> {
    let m = map(n);
    let filters = match get(m, "Filters") {
        Some(f @ Node::Map(_)) => {
            let f = map(f);
            Some(Filters {
                rating: range(f, "Rating")?,
                z_rating: range(f, "ZRating")?,
                zcat: range(f, "Zcat")?,
                rare: opt_int(f, "Rare")?,
                z_victory: opt_int(f, "ZVictory")?,
                z_legendary: opt_int(f, "ZLegendary")?,
                is_away: opt_bool(f, "IsAway")?,
                alternative: opt_bool(f, "Alternative")?,
                preferred_position: opt_int(f, "PreferredPosition")?,
                legacy: opt_bool(f, "Legacy")?,
            })
        }
        _ => None,
    };
    Ok(CardSpec { card_type: string(m, "CardType", ""), count: int(m, "Count", 1)?, category: string(m, "Category", ""), filters })
}

fn pack(n: &Node) -> Result<Pack, String> {
    let m = map(n);
    let mut p = Pack {
        pack_id: int(m, "PackId", 0)?,
        pack_store_id: int(m, "PackStoreId", 0)?,
        coin_cost: int(m, "CoinCost", 0)?,
        attributes: int(m, "Attributes", 0)?,
        availability: int(m, "Availability", 0)?,
        start_date: int(m, "StartDate", 0)?,
        end_date: int(m, "EndDate", 0)?,
        quantity: int(m, "Quantity", 0)?,
        sale_type: int(m, "SaleType", 0)?,
        state: int(m, "State", 0)?,
        name: string(m, "Name", ""),
        description: string(m, "Description", ""),
        folder: int(m, "Folder", 1)?,
        category: int(m, "Category", 0)?,
        art_id: int(m, "ArtId", 0)?,
        premium: int(m, "Premium", 0)?,
        loot: Loot::default(),
    };
    if let Some(l) = get(m, "Loot") {
        let l = map(l);
        p.loot.guaranteed = list(get(l, "Guaranteed")).iter().map(card_spec).collect::<Result<_, _>>()?;
        for r in list(get(l, "Randomized")) {
            let r = map(r);
            let weights = map(get(r, "Weights").unwrap_or(&Node::Map(vec![]))).iter()
                .map(|(k, v)| match v {
                    Node::Scalar(s) => s.trim().parse::<f32>().map(|w| (k.clone(), w)).map_err(|_| format!("Weights {k}: {s:?}")),
                    _ => Err(format!("Weights {k}: not a number")),
                })
                .collect::<Result<_, _>>()?;
            p.loot.randomized.push(Randomized {
                count: int(r, "Count", 0)?,
                weights,
                items: list(get(r, "Items")).iter().map(card_spec).collect::<Result<_, _>>()?,
            });
        }
        p.loot.limits = map(get(l, "Limits").unwrap_or(&Node::Map(vec![]))).iter()
            .map(|(k, v)| match v {
                Node::Scalar(s) => s.trim().parse::<i64>().map(|n| (k.clone(), n)).map_err(|_| format!("Limits {k}: {s:?}")),
                _ => Err(format!("Limits {k}: not a number")),
            })
            .collect::<Result<_, _>>()?;
    }
    Ok(p)
}

fn tournament(n: &Node) -> Result<Tournament, String> {
    let m = map(n);
    let i = |k: &str| int(m, k, 0);
    Ok(Tournament {
        info: TournamentInfo {
            ai_group: AiGroup(i("AiGroup")? as i32),
            blaze_tournament_id: i("BlazeTournamentId")? as i32,
            difficulty: i("Difficulty")? as i32,
            elg1_type: ElgType(i("Elg1Type")? as i32),
            elg1_data: i("Elg1Data")? as i32,
            elg2_type: ElgType(i("Elg2Type")? as i32),
            elg2_data: i("Elg2Data")? as i32,
            end_time: i("EndTime")? as u32,
            match_lenght: i("MatchLenght")? as i32,
            prize: i("Prize")? as i32,
            reward1: i("Reward1")? as i32,
            reward2: i("Reward2")? as i32,
            reward3: i("Reward3")? as i32,
            reward4: i("Reward4")? as i32,
            salary_cap: i("SalaryCap")? as i32,
            start_time: i("StartTime")? as u32,
            trophy_card_db_id: i("TrophyCardDbId")? as i32,
            tournament_id: i("TournamentId")? as i32,
            r#type: i("Type")? as i32,
            trophies_required_to_enter: i("TrophiesRequiredToEnter")? as i32,
        },
    })
}

/// A missing file is C#'s default (it writes that file; this port does not).
fn read(path: &str) -> Result<Option<Node>, String> {
    match std::fs::read_to_string(path) {
        Ok(t) => parse(&t).map(Some).map_err(|e| format!("{path}: {e}")),
        Err(_) => Ok(None),
    }
}

pub fn load() -> Result<HutFiles, String> {
    let packs = read("packs.yml")?;
    let packs = packs.as_ref().map(map).unwrap_or(&[]);
    let folders = match get(packs, "Folders") {
        Some(Node::List(l)) => l.iter().map(|f| {
            let f = map(f);
            Ok(Folder { id: int(f, "Id", 1)?, name: string(f, "Name", "Packs"), description: string(f, "Description", "") })
        }).collect::<Result<_, String>>()?,
        _ => vec![Folder { id: 1, name: "Packs".into(), description: String::new() }],
    };
    let packs = list(get(packs, "Packs")).iter().map(pack).collect::<Result<_, _>>().map_err(|e| format!("packs.yml: {e}"))?;
    let tournaments = read("tournaments.yml")?;
    let tournaments = list(tournaments.as_ref().and_then(|t| get(map(t), "Tournaments"))).iter().map(tournament)
        .collect::<Result<_, _>>().map_err(|e| format!("tournaments.yml: {e}"))?;
    let hut = read("hut-config.yml")?;
    let hut = hut.as_ref().map(map).unwrap_or(&[]);
    let values = list(get(hut, "Values")).iter().map(|v| match v {
        // YAML reads `- 370# text: more` as a one-entry map, which YamlDotNet makes 0 (the file
        // shipped before 2026-11-29 ran its last entry into a comment; a server may keep an
        // operator's edit of it).
        Node::Scalar(s) if s.contains(": ") => Ok(0),
        Node::Scalar(s) => s.trim().parse::<i32>().map_err(|_| format!("hut-config.yml: {s:?} is not a number")),
        _ => Err("hut-config.yml: Values holds a block".to_string()),
    }).collect::<Result<_, _>>()?;
    let awards = match get(hut, "Awards") {
        Some(a) => awards(map(a)).map_err(|e| format!("hut-config.yml: {e}"))?,
        None => Awards::default(),
    };
    let offline_coins_per_day = int(hut, "OfflineCoinsPerDay", OFFLINE_COINS_PER_DAY as i64).map_err(|e| format!("hut-config.yml: {e}"))? as i32;
    Ok(HutFiles { folders, packs, tournaments, values, awards, offline_coins_per_day })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn shipped_values_are_all_numbers() {
        let path = concat!(env!("CARGO_MANIFEST_DIR"), "/../../../zamboni/ZamboniUltimateTeam/hut-config.yml");
        let doc = parse(&std::fs::read_to_string(path).unwrap()).unwrap();
        let bad: Vec<_> = list(get(map(&doc), "Values")).iter()
            .filter(|v| !matches!(v, Node::Scalar(s) if s.trim().parse::<i32>().is_ok())).collect();
        assert!(bad.is_empty(), "hut-config.yml Values that are not numbers: {bad:?}");
    }
}
