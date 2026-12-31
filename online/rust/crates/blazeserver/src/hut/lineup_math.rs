//! What the game works out of a squad and saves with it: line and team chemistry, the offence, defence and goalie ratings
//! and the star rating, by the game's own numbers (its gLineMix_*, gInPosition_*, gFamiliarity_* tunables and
//! fe/teamanalysis.bin). A squad changed on the website must read the same in the game, so nothing here is ours to tune.

use std::collections::HashMap;
use std::sync::LazyLock;

use super::lineup::{Cards, Squad, LD, LW, RD, RW, SKATERS};

/// Hands, player types, ratings and leagues, made by tools/content/hut_lineup_data.py.
const DATA: &str = include_str!("../../data/hut-players.txt");

pub const RATINGS: usize = 26;

#[derive(Default)]
pub struct Data {
    /// (hand: 0 left, 1 right; player type) by player id
    pub players: HashMap<u32, (u8, u8)>,
    ratings: HashMap<u32, [i32; RATINGS]>,
    legacy: HashMap<u32, [i32; RATINGS]>,
    leagues: HashMap<i32, i32>,
}

pub static PLAYERS: LazyLock<Data> = LazyLock::new(|| {
    let mut d = Data::default();
    let ratings = |s: &str| {
        let mut r = [0; RATINGS];
        r.iter_mut().skip(1).zip(s.bytes()).for_each(|(r, b)| *r = b as i32 - 48);
        r
    };
    for line in DATA.lines() {
        let f: Vec<&str> = line.split(' ').collect();
        let id = f[1].parse().unwrap_or(0);
        match f[0] {
            "T" => _ = d.leagues.insert(id as i32, f[2].parse().unwrap_or(-1)),
            "L" => _ = d.legacy.insert(id, ratings(f[2])),
            _ => {
                d.players.insert(id, (f[2].parse().unwrap_or(0), f[3].parse().unwrap_or(0)));
                if let Some(r) = f.get(4) {
                    d.ratings.insert(id, ratings(r));
                }
            }
        }
    }
    d
});

impl Data {
    /// A skater card's 25 ratings less 36, from slot 1: a Legacy or legend card's are the shipped game's.
    pub fn ratings(&self, db_id: u32) -> [i32; RATINGS] {
        let who = db_id & 0xFF_FFFF;
        let own = if db_id >> 28 != 0 { self.legacy.get(&who) } else { None };
        own.or_else(|| self.ratings.get(&who)).copied().unwrap_or_default()
    }

    fn league(&self, team: i32) -> i32 {
        self.leagues.get(&team).copied().unwrap_or(-1)
    }
}

/// How well a card sits in a slot (LW, C, RW, LD, RD).
fn fit(kind: i16, hand: u8, slot: usize) -> f32 {
    let on_side = (hand == 0) == (slot == LW);
    match (kind, slot) {
        (0, 1) | (1, LW) | (2, RW) | (3, LD) | (4, RD) => 1.0,
        (0..=2, LD | RD) => 0.2,
        (3 | 4, LD | RD) => 0.75,
        (3 | 4, _) => 0.1,
        (0, _) => if on_side { 0.6 } else { 0.4 },
        (_, 1) => 0.25,
        _ => if on_side { 0.55 } else { 0.6 },
    }
}

/// Three forwards' player types (5 grinder, 6 playmaker, 7 sniper, 8 power, 9 two-way, 10 enforcer), sorted; x100.
fn forwards(t: [u8; 3]) -> f32 {
    let v = match t {
        [5, 5, 5] | [5, 5, 9] | [5, 6, 7] | [6, 6, 7] | [6, 7, 9] | [6, 8, 9] | [9, 9, 9] => 100,
        [5, 5, 8] => 95,
        [5, 8, 10] => 85,
        [5, 5, 10] | [5, 7, 7] | [5, 7, 10] | [7, 8, 10] | [7, 9, 10] | [8, 8, 10] => 80,
        [5, 6, 10] | [9, 10, 10] => 75,
        [5, 10, 10] | [6, 6, 6] | [7, 7, 7] | [7, 7, 10] | [8, 8, 8] => 70,
        [6, 6, 10] | [6, 10, 10] | [7, 10, 10] | [8, 10, 10] => 60,
        [10, 10, 10] => 40,
        _ if t.iter().all(|x| (5..=10).contains(x)) => 90,
        _ => 0,
    };
    v as f32 / 100.0
}

/// A pair's player types (1 defensive, 2 offensive, 3 enforcer, 4 two-way), sorted; x100.
fn defence(t: [u8; 2]) -> f32 {
    let v = match t {
        [1, 2] | [4, 4] => 100,
        [1, 4] | [2, 4] | [3, 4] => 90,
        [1, 1] => 85,
        [1, 3] | [2, 2] => 80,
        [2, 3] => 75,
        [3, 3] => 50,
        _ => 0,
    };
    v as f32 / 100.0
}

/// How many of `ids` are the most common one's.
fn most(ids: &[i32]) -> usize {
    ids.iter().map(|a| ids.iter().filter(|b| *b == a).count()).max().unwrap_or(0)
}

/// Even-strength line `n`'s chemistry, 0 to 1: forward lines 0-3, then the pairs 4-6 (their starting goalie counts).
fn score(cards: &Cards, s: &Squad, n: usize) -> f32 {
    let (at, slots): (usize, &[usize]) = if n < 4 { (3 * n, &[LW, 1, RW]) } else { (12 + 2 * (n - 4), &[LD, RD]) };
    let held: Vec<_> = (at..at + slots.len()).map(|l| s.at(cards, l)).collect();
    let mut size = slots.len();
    let mut position = 0.0;
    for (p, slot) in held.iter().zip(slots) {
        position += p.map_or(0.0, |p| fit(p.kind, p.hand, *slot)) / size as f32;
    }
    let mut types: Vec<u8> = held.iter().map(|p| p.map_or(0, |p| p.style)).collect();
    types.sort_unstable();
    let defenders = types.iter().filter(|t| (1..=4).contains(*t)).count();
    let mix = match (types.as_slice(), defenders) {
        ([_, _, _], 1..) => [0.4, 0.3, 0.2][defenders - 1],
        ([a, b, c], _) => forwards([*a, *b, *c]),
        ([a, b], 2) => defence([*a, *b]),
        ([a, b], _) => match [a, b].iter().filter(|t| ***t >= 5).count() {
            2 => 0.2,
            1 => 0.4,
            _ => 0.0,
        },
        _ => 0.0,
    };
    let mut teams: Vec<i32> = held.iter().flatten().map(|p| p.team).collect();
    if let Some(g) = s.at(cards, 50).filter(|_| n >= 4) {
        teams.push(g.team);
        size += 1;
    }
    let leagues: Vec<i32> = teams.iter().map(|t| PLAYERS.league(*t)).collect();
    let share = |n: usize| n.saturating_sub(1) as f32 / (size - 1) as f32;
    let familiar = 0.6 * share(most(&teams)) + 0.4 * share(most(&leagues));
    (0.3 * position + 0.4 * mix + 0.3 * familiar).clamp(0.0, 1.0)
}

fn shown(score: f32) -> i32 {
    (score * 99.0 + 0.5) as i32
}

pub fn line_chemistry(cards: &Cards, s: &Squad, n: usize) -> i32 {
    shown(score(cards, s, n))
}

pub fn team_chemistry(cards: &Cards, s: &Squad) -> i32 {
    shown((0..7).map(|n| score(cards, s, n)).sum::<f32>() / 7.0)
}

/// What the line between two players says: 3 one team, 2 one league, 1 neither, 0 somebody missing.
pub fn link(cards: &Cards, s: &Squad, a: usize, b: usize) -> u8 {
    match (s.at(cards, a), s.at(cards, b)) {
        (Some(a), Some(b)) if a.team == b.team => 3,
        (Some(a), Some(b)) if PLAYERS.league(a.team) == PLAYERS.league(b.team) => 2,
        (Some(_), Some(_)) => 1,
        _ => 0,
    }
}

/// teamanalysis.bin: each rating's (slot, weight in %).
const OFFENCE: &[(usize, i32)] = &[(14, 25), (25, 10), (24, 20), (15, 20), (17, 15), (7, 10)];
const DEFENCE: &[(usize, i32)] = &[(6, 35), (5, 35), (18, 20), (11, 10)];
const ATHLETICISM: &[(usize, i32)] = &[(21, 30), (3, 25), (4, 20), (10, 25)];
/// The best skater counts most: (up to this one, weight).
const RANKS: [(usize, i32); 7] = [(1, 40), (2, 35), (3, 30), (5, 25), (8, 20), (11, 15), (14, 10)];
const LAST_RANK: i32 = 5;
const SHOWN: [(i32, i32); 8] = [(99, 99), (90, 95), (85, 90), (80, 85), (70, 75), (60, 65), (50, 60), (0, 50)];
const STARS: [(i32, i32); 8] = [(99, 99), (92, 94), (87, 88), (82, 80), (75, 75), (65, 65), (50, 55), (0, 50)];
/// The ratings each of a card's five categories stands for: what training and the coach raise.
const CATEGORIES: [&[usize]; 5] = [&[1, 3, 4, 21, 10], &[19, 20, 24, 25], &[7, 13, 15, 17], &[5, 23, 2, 9], &[6, 18, 22, 11]];
const MAX_STORED: i32 = 63;

fn curve(v: f64, points: &[(i32, i32); 8]) -> i32 {
    points.windows(2).find(|p| v >= p[1].0 as f64 && v <= p[0].0 as f64).map_or(0, |p| {
        let ((x1, y1), (x0, y0)) = (p[0], p[1]);
        (y0 as f64 + (y1 - y0) as f64 * (v - x0 as f64) / (x1 - x0) as f64 + 0.5) as i32
    })
}

pub struct Ratings {
    pub offence: i32,
    pub defence: i32,
    pub goalies: i32,
    pub star: i32,
}

/// `coach`: the head coach's ten boosts (coach.rs), the skaters' first.
pub fn ratings(cards: &Cards, s: &Squad, coach: &[i32]) -> Ratings {
    let dressed: Vec<_> = s.places[..20].iter().filter_map(|p| cards.get(p)).collect();
    let skaters: Vec<[i32; RATINGS]> = dressed.iter().filter(|p| p.kind <= 4).map(|p| {
        let mut r = p.ratings;
        for (c, slots) in CATEGORIES.iter().enumerate() {
            let boost = coach.get(c).copied().unwrap_or(0) + p.training[c];
            slots.iter().for_each(|i| r[*i] = MAX_STORED.min(r[*i] + boost));
        }
        r
    }).collect();
    let team = |weights: &[(usize, i32)]| {
        let mut v: Vec<i32> = skaters.iter().map(|r| weights.iter().map(|(i, w)| w * (r[*i] + 36)).sum::<i32>() / 100).collect();
        v.sort_unstable_by(|a, b| b.cmp(a));
        let (mut sum, mut of) = (0, 0);
        for (i, v) in v.iter().enumerate().take(SKATERS) {
            let w = RANKS.iter().find(|r| i < r.0).map_or(LAST_RANK, |r| r.1);
            sum += w * v;
            of += w;
        }
        if of == 0 { 0 } else { curve(sum as f64 / of as f64, &SHOWN) }
    };
    let (offence, defence, athleticism) = (team(OFFENCE), team(DEFENCE), team(ATHLETICISM));
    let goalies = (dressed.iter().filter(|p| p.kind == 5).map(|p| p.rating).sum::<i32>() + 1) / 2;
    let star = curve((40 * offence + 25 * defence + 5 * athleticism + 30 * goalies) as f64 / 100.0, &STARS);
    Ratings { offence, defence, goalies, star }
}

/// As the game shows it: ten times what the cards say.
pub fn salary(cards: &Cards, s: &Squad) -> i32 {
    s.places[..20].iter().filter_map(|p| cards.get(p)).map(|p| p.salary).sum::<i32>() * 10
}
