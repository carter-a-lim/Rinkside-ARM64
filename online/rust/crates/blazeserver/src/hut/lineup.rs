//! A squad and what the game's My Team lets a player do with it (guest script HUTLineups over ION_CardsRosterManagement and
//! ION_FantasyTeam), so the website's lineup editor leaves a squad as the game would have. No database here: web_lineup.rs.
//!
//! What could go wrong: a line naming a place that was emptied, a goalie among the skaters, one player twice, a card in
//! two places, a special-teams line keeping somebody who left, a change of a full squad pushing somebody out unseen.

use std::collections::HashMap;

use super::lineup_math::{line_chemistry, RATINGS};

/// `places`: 0-17 skaters, 18-19 goalies, then the reserves. The game's 31st is never used.
pub const PLACES: usize = 31;
pub const SKATERS: usize = 18;
pub const DRESSED: usize = 20;
pub const LAST_RESERVE: usize = 30;
pub const LINES: usize = 59;

/// The slots of a line.
pub const LW: usize = 0;
pub const RW: usize = 2;
pub const LD: usize = 3;
pub const RD: usize = 4;

/// (first of `lines`, players a line, lines): forward lines and pairs are one group (0-17), then the power plays of five and
/// four, the penalty kills of four and three, the extra attackers and the shootout.
const SPECIAL: [(usize, usize, usize); 6] = [(18, 5, 2), (28, 4, 2), (36, 4, 2), (44, 3, 2), (52, 2, 1), (54, 5, 1)];
const GOALIES: std::ops::Range<usize> = 50..52;

pub struct Player {
    /// The player, whatever the card: the game takes one card of him in a squad.
    pub who: u32,
    /// C 0, LW 1, RW 2, LD 3, RD 4, G 5.
    pub kind: i16,
    pub rating: i32,
    pub team: i32,
    pub salary: i32,
    pub hurt: bool,
    pub hand: u8,
    pub style: u8,
    pub training: [i32; 5],
    pub ratings: [i32; RATINGS],
}

impl Player {
    fn goalie(&self) -> bool {
        self.kind == 5
    }
    fn defender(&self) -> bool {
        self.kind == 3 || self.kind == 4
    }
}

/// The club's player cards that can be in a squad, by card id.
pub type Cards = HashMap<i64, Player>;

#[derive(Clone, PartialEq)]
pub struct Squad {
    pub places: [i64; PLACES],
    /// Which of the 20 dressed places plays there; -1 nobody.
    pub lines: [i32; LINES],
}

type Done = Result<(), &'static str>;

const NOT_YOURS: &str = "This card isn't in your collection any more.";
const TWICE: &str = "This player is already on your team with another card.";
const GOALIE_ONLY: &str = "Only a goalie can play there.";
const SKATER_ONLY: &str = "A goalie can't play there.";
const DRESSED_ONLY: &str = "Put this player in lines 1 to 4 first.";

fn goalie_slot(line: usize) -> bool {
    GOALIES.contains(&line)
}

fn even(line: usize) -> bool {
    line < SKATERS || goalie_slot(line)
}

/// The slots among which a player has one place.
fn group(line: usize) -> std::ops::Range<usize> {
    if line < SKATERS {
        return 0..SKATERS;
    }
    if goalie_slot(line) {
        return GOALIES;
    }
    SPECIAL.iter().map(|(at, size, n)| *at..at + size * n).find(|g| g.contains(&line)).unwrap_or(0..0)
}

impl Squad {
    /// A saved squad; a card sold since leaves its place and lines empty.
    pub fn read(cards: &Cards, players: &[i64], lines: &[i32]) -> Squad {
        let mut s = Squad { places: [0; PLACES], lines: [-1; LINES] };
        for (to, p) in s.places.iter_mut().zip(players) {
            *to = if cards.contains_key(p) { *p } else { 0 };
        }
        for (to, i) in s.lines.iter_mut().zip(lines) {
            *to = if (0..DRESSED as i32).contains(i) && s.places[*i as usize] != 0 { *i } else { -1 };
        }
        s
    }

    /// Who plays in a slot of the lines.
    pub fn at<'a>(&self, cards: &'a Cards, line: usize) -> Option<&'a Player> {
        usize::try_from(self.lines[line]).ok().and_then(|i| cards.get(&self.places[i]))
    }

    fn place_of(&self, card: i64) -> Option<usize> {
        self.places.iter().position(|p| *p == card && card != 0)
    }

    fn full(&self) -> bool {
        self.places[..DRESSED].iter().all(|p| *p != 0)
    }

    /// Two slots of the lines change players.
    pub fn swap(&mut self, a: usize, b: usize) -> Done {
        if !even(a) || !even(b) || goalie_slot(a) != goalie_slot(b) {
            return Err(if goalie_slot(a) || goalie_slot(b) { "A goalie and a skater can't change places." } else { DRESSED_ONLY });
        }
        if self.lines[a] < 0 && self.lines[b] < 0 {
            return Err("There's no player in either place.");
        }
        self.lines.swap(a, b);
        Ok(())
    }

    /// A card into a slot of the lines: one who is dressed changes places with who is there, a reserve changes with him, and one of
    /// the collection takes his place, on every line he was on.
    pub fn put(&mut self, cards: &Cards, line: usize, card: i64) -> Done {
        let p = cards.get(&card).ok_or(NOT_YOURS)?;
        if line >= LINES {
            return Err("There's no such place.");
        }
        if p.goalie() != goalie_slot(line) {
            return Err(if p.goalie() { SKATER_ONLY } else { GOALIE_ONLY });
        }
        let from = self.place_of(card);
        if let Some(i) = from.filter(|i| *i < DRESSED) {
            match group(line).find(|l| self.lines[*l] == i as i32) {
                Some(l) => self.lines.swap(l, line),
                None => self.lines[line] = i as i32,
            }
            return Ok(());
        }
        if !even(line) {
            return Err(DRESSED_ONLY);
        }
        let there = usize::try_from(self.lines[line]).ok();
        if from.is_none() {
            self.alone(cards, p.who, there)?;
        }
        let to = match there {
            Some(i) => i,
            None => self.empty_dressed(p.goalie())?,
        };
        let out = std::mem::replace(&mut self.places[to], card);
        if let Some(r) = from {
            self.places[r] = out;
        }
        if there.is_none() {
            self.lines[line] = to as i32;
            self.join_special(cards, to);
        }
        Ok(())
    }

    /// A card into a reserve place.
    pub fn reserve(&mut self, cards: &Cards, place: usize, card: i64) -> Done {
        let p = cards.get(&card).ok_or(NOT_YOURS)?;
        if !(DRESSED..LAST_RESERVE).contains(&place) {
            return Err("There's no such place.");
        }
        match self.place_of(card) {
            None => {
                self.alone(cards, p.who, Some(place))?;
                self.places[place] = card;
            }
            Some(i) if i < DRESSED => match cards.get(&self.places[place]) {
                Some(other) if other.goalie() != p.goalie() => return Err("A goalie and a skater can't change places."),
                Some(_) => self.places.swap(i, place),
                None => {
                    self.remove(card);
                    self.places[place] = card;
                }
            },
            Some(i) => self.places.swap(i, place),
        }
        Ok(())
    }

    /// A card out of the squad, back to the collection. One that is not in it stays there.
    pub fn remove(&mut self, card: i64) {
        let Some(i) = self.place_of(card) else { return };
        self.places[i] = 0;
        self.lines.iter_mut().filter(|l| **l == i as i32).for_each(|l| *l = -1);
    }

    /// Nobody but the one in `but` is this player.
    fn alone(&self, cards: &Cards, who: u32, but: Option<usize>) -> Done {
        let twice = self.places.iter().enumerate().any(|(i, c)| Some(i) != but && cards.get(c).is_some_and(|p| p.who == who));
        if twice { Err(TWICE) } else { Ok(()) }
    }

    fn empty_dressed(&self, goalie: bool) -> Result<usize, &'static str> {
        let mut among = if goalie { SKATERS..DRESSED } else { 0..SKATERS };
        among.find(|i| self.places[*i] == 0)
            .ok_or(if goalie { "You already have 2 goalies in the lineup." } else { "You already have 18 skaters in the lineup." })
    }

    /// A new skater fills the empty places of the special teams, one a group.
    fn join_special(&mut self, cards: &Cards, i: usize) {
        let Some(p) = cards.get(&self.places[i]).filter(|p| !p.goalie()) else { return };
        for (at, size, n) in SPECIAL {
            if self.lines[at..at + size * n].contains(&(i as i32)) {
                continue;
            }
            let column = |c: usize| if p.defender() { size - 1 - c } else { c };
            let free = (0..size).flat_map(|c| (0..n).map(move |l| at + l * size + column(c))).find(|l| self.lines[*l] < 0);
            if let Some(l) = free {
                self.lines[l] = i as i32;
            }
        }
    }

    /// The game's Line Assistant (BuildLines, then ImproveChemistry): the best of the 30 dressed, every line made again.
    pub fn build(&mut self, cards: &Cards) {
        self.dress(cards);
        self.fill(cards);
        if self.full() && self.lines.iter().all(|l| *l >= 0) {
            self.improve(cards);
        }
    }

    fn dress(&mut self, cards: &Cards) {
        const NEED: [i32; 5] = [4, 4, 4, 3, 3];
        let pl = &mut self.places;
        let reserves = DRESSED..LAST_RESERVE;
        let kind = |c: i64| cards.get(&c).map(|p| p.kind);
        let rating = |c: i64| cards.get(&c).map_or(0, |p| p.rating);
        let defender = |c: i64| cards.get(&c).is_some_and(Player::defender);

        // A goalie among the skaters, or the other way round, goes for the first reserve who fits.
        let mut defenders = 0;
        for i in 0..DRESSED {
            let Some(k) = kind(pl[i]) else { continue };
            if (k == 5) != (i >= SKATERS) {
                if let Some(r) = reserves.clone().find(|r| kind(pl[*r]).is_some_and(|o| (o == 5) == (i >= SKATERS))) {
                    pl.swap(i, r);
                }
            }
            defenders += defender(pl[i]) as i32;
        }
        for r in reserves.clone() {
            if defenders < 6 && defender(pl[r]) {
                if let Some(i) = (0..SKATERS).rev().find(|i| !defender(pl[*i])) {
                    pl.swap(i, r);
                    defenders += 1;
                }
            }
        }
        for r in reserves.clone() {
            if defenders > 6 && matches!(kind(pl[r]), Some(0..=2)) {
                if let Some(i) = (0..SKATERS).rev().find(|i| defender(pl[*i])) {
                    pl.swap(i, r);
                    defenders -= 1;
                }
            }
        }
        let mut over: [i32; 5] = std::array::from_fn(|k| pl[..DRESSED].iter().filter(|c| kind(**c) == Some(k as i16)).count() as i32 - NEED[k]);
        for k in 0..5 {
            let mut more = true;
            while over[k] < 0 && more {
                let before = over[k];
                for q in (0..5).filter(|q| *q != k) {
                    if over[q] <= 0 {
                        more = false;
                        continue;
                    }
                    let Some(i) = (0..DRESSED).find(|i| kind(pl[*i]) == Some(q as i16)) else { continue };
                    let Some(r) = reserves.clone().find(|r| kind(pl[*r]) == Some(k as i16)) else {
                        more = false;
                        continue;
                    };
                    pl.swap(i, r);
                    over[q] -= 1;
                    over[k] += 1;
                }
                more &= over[k] != before;
            }
        }
        // The worst dressed of a position against its best reserve.
        for (k, times) in [4, 4, 4, 3, 3, 1].into_iter().enumerate() {
            let is = |c: i64| kind(c) == Some(k as i16);
            for _ in 0..times {
                let worst = (0..DRESSED).filter(|i| is(pl[*i])).min_by_key(|i| rating(pl[*i]));
                let best = reserves.clone().rev().filter(|r| is(pl[*r])).max_by_key(|r| rating(pl[*r]));
                if let (Some(w), Some(b)) = (worst, best) {
                    if rating(pl[w]) < rating(pl[b]) {
                        pl.swap(w, b);
                    }
                }
            }
        }
        if let (Some(a), Some(b)) = (cards.get(&pl[18]), cards.get(&pl[19])) {
            if a.rating < b.rating && !b.hurt {
                pl.swap(18, 19);
            }
        }
        pl[..SKATERS].sort_by_key(|c| std::cmp::Reverse(rating(*c)));
    }

    fn fill(&mut self, cards: &Cards) {
        self.lines = [-1; LINES];
        let who: [Option<&Player>; DRESSED] = std::array::from_fn(|i| cards.get(&self.places[i]));
        for (i, p) in who.iter().enumerate() {
            let Some(p) = p else { continue };
            let own: Vec<usize> = match p.kind {
                0 => (1..12).step_by(3).collect(),
                1 => (0..12).step_by(3).collect(),
                2 => (2..12).step_by(3).collect(),
                3 => (12..18).step_by(2).collect(),
                4 => (13..18).step_by(2).collect(),
                _ => GOALIES.collect(),
            };
            if let Some(l) = own.into_iter().find(|l| self.lines[*l] < 0) {
                self.lines[l] = i as i32;
            }
        }
        for (i, p) in who.iter().enumerate() {
            let Some(p) = p.filter(|p| !p.goalie()) else { continue };
            if self.lines[..SKATERS].contains(&(i as i32)) {
                continue;
            }
            let order: Vec<usize> = if p.defender() { (12..18).chain(0..12).collect() } else { (0..18).collect() };
            if let Some(l) = order.into_iter().find(|l| self.lines[*l] < 0) {
                self.lines[l] = i as i32;
            }
        }
        for n in 0..2 {
            let f: [i32; 3] = std::array::from_fn(|k| self.lines[3 * n + k]);
            let d: [i32; 2] = std::array::from_fn(|k| self.lines[12 + 2 * n + k]);
            for (at, team) in [(18 + 5 * n, vec![f[0], f[1], f[2], d[0], d[1]]), (28 + 4 * n, vec![f[1], f[2], d[0], d[1]]),
                (36 + 4 * n, vec![f[1], f[2], d[0], d[1]]), (44 + 3 * n, vec![f[1], d[0], d[1]])] {
                self.lines[at..at + team.len()].copy_from_slice(&team);
            }
        }
        let l = self.lines;
        self.lines[52..54].copy_from_slice(&l[0..2]);
        self.lines[54..59].copy_from_slice(&[l[0], l[1], l[2], l[12], l[13]]);
    }

    /// Players of a line and of the ones after it change places while the line's chemistry gains by it. The two kinds of line differ
    /// in one case, as in the game.
    fn improve(&mut self, cards: &Cards) {
        for (at, size, lines, first) in [(0, 3, 4, 0), (12, 2, 3, 4)] {
            for n in 0..lines {
                for (a, other, b) in (0..size).flat_map(|a| (n..lines).rev().flat_map(move |o| (0..size).map(move |b| (a, o, b)))) {
                    if a == b {
                        continue;
                    }
                    let (x, y) = (at + n * size + a, at + other * size + b);
                    let rating = |s: &Squad, l: usize| s.at(cards, l).map_or(0, |p| p.rating);
                    let (before, worse_by) = (line_chemistry(cards, self, first + n), rating(self, x) - rating(self, y));
                    self.lines.swap(x, y);
                    let gain = line_chemistry(cards, self, first + n) - before;
                    if !((first == 0 && other == n && gain > 0) || gain >= 8 || (gain > 0 && worse_by <= 7)) {
                        self.lines.swap(x, y);
                    }
                }
            }
        }
    }
}
