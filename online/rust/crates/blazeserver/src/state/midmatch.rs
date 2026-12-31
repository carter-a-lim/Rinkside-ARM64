//! Joining an EASHL match in progress (documentation/online/mid-match-join.md; C# MidMatch.cs). One
//! per game: which positions humans hold, who waits to enter at the next faceoff, and who played
//! when, for the result. Kept under the game manager's lock; free of the server so the tests
//! below can check it.

use std::collections::{BTreeMap, HashMap};
use std::fmt;
use std::time::{Duration, Instant};

/// A joiner whose copy left this soon before the match ended played to its end: a joiner's copy
/// leaves the game at the final whistle, before the host's moves it out of play (run r34
/// 2026-12-20: a joiner there to the end counted as having left, by 2 ms).
const FINISH_GRACE: Duration = Duration::from_secs(15);

/// A position, named as the game's lineup screens name them.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub enum Seat { G, LD, RD, LW, C, RW }

const SEATS: [Seat; 6] = [Seat::G, Seat::LD, Seat::RD, Seat::LW, Seat::C, Seat::RW];
// The game's lineup entries (6 a team; online/client/spectating/midjoin.h LineupText) in the side
// select's order: C, RW, LW, RD, LD, G. Its lineup 0 is the home team.
const ENTRY_SEATS: [Seat; 6] = [Seat::C, Seat::RW, Seat::LW, Seat::RD, Seat::LD, Seat::G];

/// Team 0 home, 1 away.
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Hash, Debug)]
pub struct SeatId { pub team: u8, pub seat: Seat }

impl SeatId {
    /// The report's `post` (EashlStats): 0 goalie, 1 defence, 3 left wing, 4 centre, 5 right wing.
    pub fn post(self) -> i32 {
        match self.seat { Seat::G => 0, Seat::LD | Seat::RD => 1, Seat::LW => 3, Seat::C => 4, Seat::RW => 5 }
    }
    pub fn entry(self) -> usize {
        ENTRY_SEATS.iter().position(|s| *s == self.seat).unwrap()
    }
    pub fn from_entry(team: i64, entry: i64) -> Option<SeatId> {
        if !(0..=1).contains(&team) || !(0..6).contains(&entry) {
            return None;
        }
        Some(SeatId { team: team as u8, seat: ENTRY_SEATS[entry as usize] })
    }
    pub fn parse(text: &str) -> Option<SeatId> {
        let (t, s) = text.split_once(':')?;
        let team = match t { "H" => 0, "A" => 1, _ => return None };
        let seat = match s { "G" => Seat::G, "LD" => Seat::LD, "RD" => Seat::RD, "LW" => Seat::LW, "C" => Seat::C, "RW" => Seat::RW, _ => return None };
        Some(SeatId { team, seat })
    }
    pub fn all() -> impl Iterator<Item = SeatId> {
        (0..2u8).flat_map(|team| SEATS.iter().map(move |&seat| SeatId { team, seat }))
    }
}

impl fmt::Display for SeatId {
    fn fmt(&self, f: &mut fmt::Formatter) -> fmt::Result {
        write!(f, "{}:{:?}", if self.team == 0 { "H" } else { "A" }, self.seat)
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Claim {
    /// The seat is the player's at the next faceoff.
    Queued,
    /// The match ended (or is not in play).
    MatchOver,
    /// A player holds the seat or waits for it.
    Taken,
    /// No lineup from the game yet: nothing can be claimed.
    Unknown,
    /// The player is in the match or already waits for a seat.
    AlreadyIn,
    /// A club game's side the player is not a member of.
    WrongClub,
}

/// What a player's part in the match counts as, once it ended.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Outcome {
    /// There at the start and at the end: the game's own result.
    Normal,
    /// Played, and was not there at the end: a loss.
    Left,
    /// Came in during the match and was there at the end: a win counts, a loss does not.
    Substitute,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Leave { None, CancelledQueue, LeftPlay }

#[derive(Default)]
struct Part {
    started: bool,
    entered: bool,
    in_play: bool,
    seat: Option<SeatId>,
    left_at: Option<Instant>,
}

fn is_wing(s: Seat) -> bool {
    matches!(s, Seat::LW | Seat::RW)
}

/// RINKSIDE_TEST_FULL=1 (rigs): every match counts as full, as if every position were a human's.
fn test_full() -> bool {
    static V: std::sync::OnceLock<bool> = std::sync::OnceLock::new();
    *V.get_or_init(|| std::env::var("RINKSIDE_TEST_FULL").as_deref() == Ok("1"))
}

#[derive(Default)]
pub struct MidMatch {
    parts: HashMap<i64, Part>,
    holders: BTreeMap<SeatId, i64>,
    queued: BTreeMap<SeatId, i64>,
    in_play: bool,
    over: bool,
    lineup_known: bool,
    settled: bool,
    /// The players left when the other team's last one went (take_walkover), and that it happened.
    walkover: Option<Vec<(i64, SeatId)>>,
    walked_over: bool,
    /// EASHL 3 on 3: a side is G, C, the D (LD) and one wing, LW or RW; never RD. A wing is open
    /// while neither wing of that side is a human's or claimed.
    pub three_on_three: bool,
    full_for_test: bool,
}

impl MidMatch {
    pub fn new(three_on_three: bool) -> MidMatch {
        MidMatch { three_on_three, full_for_test: test_full(), ..Default::default() }
    }

    fn allowed(&self, seat: SeatId) -> bool {
        if self.full_for_test {
            return false;
        }
        if !self.three_on_three {
            return true;
        }
        if seat.seat == Seat::RD {
            return false;
        }
        if !is_wing(seat.seat) {
            return true;
        }
        let used = |s: &SeatId| s.team == seat.team && is_wing(s.seat) && *s != seat;
        !self.holders.keys().any(used) && !self.queued.keys().any(used)
    }

    /// The game's lineup reached the server: vacant() means something.
    pub fn lineup_known(&self) -> bool {
        self.in_play && self.lineup_known
    }

    /// The seats players hold, as the game's last lineup had them.
    pub fn held(&self) -> impl Iterator<Item = (i64, SeatId)> + '_ {
        self.holders.iter().map(|(seat, player)| (*player, *seat))
    }

    /// The match began with these players. Their seats come with the first lineup.
    pub fn begin(&mut self, players: impl IntoIterator<Item = i64>) {
        if self.in_play || self.over {
            return;
        }
        self.in_play = true;
        for p in players {
            self.parts.insert(p, Part { started: true, entered: true, in_play: true, seat: None, left_at: None });
        }
    }

    /// The game's own lineup at a faceoff: the seats humans hold. Only players in play count.
    /// Returns the waiting players whose seat a human now holds: their join is cancelled.
    pub fn lineup(&mut self, humans: &[(i64, SeatId)]) -> Vec<i64> {
        let mut cancelled = vec![];
        if !self.in_play {
            return cancelled;
        }
        self.holders.clear();
        for (player, seat) in humans {
            let Some(part) = self.parts.get_mut(player).filter(|p| p.in_play) else { continue };
            self.holders.insert(*seat, *player);
            part.seat = Some(*seat);
        }
        self.lineup_known = true;
        let three = self.three_on_three;
        let holders = &self.holders;
        let gone: Vec<SeatId> = self.queued.keys().copied().filter(|seat| {
            holders.contains_key(seat) || (three && is_wing(seat.seat) && holders.keys().any(|h| h.team == seat.team && is_wing(h.seat)))
        }).collect();
        for seat in gone {
            cancelled.push(self.queued.remove(&seat).unwrap());
        }
        cancelled
    }

    /// The seats a player may ask for now, in SeatId::all's order.
    pub fn vacant(&self) -> Vec<SeatId> {
        if !self.in_play || !self.lineup_known {
            return vec![];
        }
        SeatId::all().filter(|s| !self.holders.contains_key(s) && !self.queued.contains_key(s) && self.allowed(*s)).collect()
    }

    /// How many players may still come in (RSNOPEN): an open wing pair of a 3 on 3 side counts once.
    pub fn open_count(&self) -> usize {
        let v = self.vacant();
        if !self.three_on_three {
            return v.len();
        }
        let mut wing_teams: Vec<u8> = v.iter().filter(|s| is_wing(s.seat)).map(|s| s.team).collect();
        wing_teams.dedup();
        v.iter().filter(|s| !is_wing(s.seat)).count() + wing_teams.len()
    }

    /// The player asks for a seat: checked and taken in one step (two asking for one seat at
    /// once: one Queued, the other Taken). `may_play_for`: a club game's member check.
    pub fn claim(&mut self, player: i64, seat: SeatId, may_play_for: impl Fn(u8) -> bool) -> Claim {
        if !self.in_play {
            return Claim::MatchOver;
        }
        if self.parts.get(&player).is_some_and(|p| p.in_play) || self.queued.values().any(|p| *p == player) {
            return Claim::AlreadyIn;
        }
        if !self.lineup_known {
            return Claim::Unknown;
        }
        if self.holders.contains_key(&seat) || self.queued.contains_key(&seat) || !self.allowed(seat) {
            return Claim::Taken;
        }
        if !may_play_for(seat.team) {
            return Claim::WrongClub;
        }
        self.queued.insert(seat, player);
        Claim::Queued
    }

    /// Moves a waiting player's claim. Refusals leave the old position held.
    pub fn move_claim(&mut self, player: i64, seat: SeatId, may_play_for: impl Fn(u8) -> bool) -> Claim {
        if !self.in_play {
            return Claim::MatchOver;
        }
        if self.parts.get(&player).is_some_and(|p| p.in_play) {
            return Claim::AlreadyIn;
        }
        let Some(previous) = self.queued_seat(player) else { return Claim::AlreadyIn };
        if !self.lineup_known {
            return Claim::Unknown;
        }
        if (self.holders.contains_key(&seat) || self.queued.contains_key(&seat)) && previous != seat {
            return Claim::Taken;
        }
        if !may_play_for(seat.team) {
            return Claim::WrongClub;
        }
        self.queued.remove(&previous);
        // Judged without the old claim: moving from one wing to the other is fine.
        if !self.allowed(seat) {
            self.queued.insert(previous, player);
            return Claim::Taken;
        }
        self.queued.insert(seat, player);
        Claim::Queued
    }

    /// In the match now: there from the start, or came in during it.
    pub fn plays(&self, player: i64) -> bool {
        self.parts.get(&player).is_some_and(|p| p.in_play)
    }

    pub fn queued_seat(&self, player: i64) -> Option<SeatId> {
        self.queued.iter().find(|(_, p)| **p == player).map(|(s, _)| *s)
    }

    pub fn queued(&self) -> Vec<(i64, SeatId)> {
        self.queued.iter().map(|(s, p)| (*p, *s)).collect()
    }

    /// The faceoff the waiting player enters at: the seat is theirs. None when nothing waits for
    /// them; a repeat for a player already in gives its seat and changes nothing.
    pub fn enter(&mut self, player: i64) -> Option<SeatId> {
        if !self.in_play {
            return None;
        }
        let queued = self.queued_seat(player);
        if let (Some(part), None) = (self.parts.get(&player), queued) {
            if part.in_play {
                return part.seat;
            }
        }
        let seat = queued?;
        self.queued.remove(&seat);
        self.holders.insert(seat, player);
        let part = self.parts.entry(player).or_default();
        part.entered = true;
        part.in_play = true;
        part.seat = Some(seat);
        Some(seat)
    }

    /// The player left the game (or dropped). A waiting player's join is cancelled and leaves no
    /// trace; a player in play frees their seat. Nothing after the match ended.
    pub fn leave(&mut self, player: i64) -> Leave {
        self.leave_at(player, Instant::now())
    }

    fn leave_at(&mut self, player: i64, at: Instant) -> Leave {
        if !self.in_play {
            return Leave::None;
        }
        if let Some(seat) = self.queued_seat(player) {
            self.queued.remove(&seat);
            return Leave::CancelledQueue;
        }
        let Some(part) = self.parts.get_mut(&player).filter(|p| p.in_play) else { return Leave::None };
        part.in_play = false;
        part.left_at = Some(at);
        let team = part.seat.map(|s| s.team);
        self.holders.retain(|_, p| *p != player);
        self.note_walkover(team);
        Leave::LeftPlay
    }

    /// `team` lost a player: nobody of it left while the other team still plays is a walkover for them.
    fn note_walkover(&mut self, team: Option<u8>) {
        let playing: Vec<(i64, Option<SeatId>)> = self.parts.iter().filter(|(_, p)| p.in_play).map(|(id, p)| (*id, p.seat)).collect();
        let Some(team) = team.filter(|_| !self.walked_over && !playing.is_empty()) else { return };
        // A player whose seat no lineup has shown yet may be on the leaver's team.
        if playing.iter().all(|(_, s)| s.is_some_and(|s| s.team != team)) {
            self.walked_over = true;
            self.walkover = Some(playing.into_iter().filter_map(|(id, s)| Some((id, s?))).collect());
        }
    }

    /// The winners of a walkover and where they played, once.
    pub fn take_walkover(&mut self) -> Option<Vec<(i64, SeatId)>> {
        self.walkover.take()
    }

    /// The match ended. Returns the players whose join was still waiting (cancelled).
    pub fn end(&mut self) -> Vec<i64> {
        if !self.in_play {
            return vec![];
        }
        self.in_play = false;
        self.over = true;
        for part in self.parts.values_mut() {
            if !part.started && !part.in_play && part.left_at.is_some_and(|t| t.elapsed() < FINISH_GRACE) {
                part.in_play = true;
            }
        }
        std::mem::take(&mut self.queued).into_values().collect()
    }

    /// Each player's part, by who was in play at the end. A player who only waited has none.
    pub fn outcomes(&self) -> HashMap<i64, (Outcome, i32)> {
        self.parts.iter().filter(|(_, p)| p.entered).map(|(id, p)| {
            let o = if !p.in_play { Outcome::Left } else if p.started { Outcome::Normal } else { Outcome::Substitute };
            (*id, (o, p.seat.map_or(-1, SeatId::post)))
        }).collect()
    }

    /// The outcomes, once: for the first call after the match ended.
    pub fn try_settle(&mut self) -> Option<HashMap<i64, (Outcome, i32)>> {
        if !self.over || self.settled {
            return None;
        }
        self.settled = true;
        Some(self.outcomes())
    }

    /// Where the player played last.
    pub fn seat_of(&self, player: i64) -> Option<SeatId> {
        self.parts.get(&player).and_then(|p| p.seat)
    }

    /// Everyone who has played for the team, gone or not.
    pub fn players_of(&self, team: u8) -> Vec<i64> {
        self.parts.iter().filter(|(_, p)| p.seat.is_some_and(|s| s.team == team)).map(|(id, _)| *id).collect()
    }

    /// The open seats for the lobby's list, e.g. "H:LW,H:C,A:G" ("" when none).
    pub fn vacant_text(&self) -> String {
        self.vacant().iter().map(ToString::to_string).collect::<Vec<_>>().join(",")
    }

    /// The claims held, "<seat>=<gamertag>,..." (RSWAIT), in SeatId::all's order.
    pub fn waiting_text(&self, name_of: impl Fn(i64) -> Option<String>) -> String {
        self.queued.iter().filter_map(|(s, p)| name_of(*p).map(|n| format!("{s}={n}"))).collect::<Vec<_>>().join(",")
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn s(t: &str) -> SeatId {
        SeatId::parse(t).unwrap()
    }
    fn any(_: u8) -> bool {
        true
    }
    fn started(three: bool) -> MidMatch {
        let mut m = MidMatch { three_on_three: three, ..Default::default() };
        m.begin([1, 2]);
        m.lineup(&[(1, s("H:C")), (2, s("A:G"))]);
        m
    }

    #[test]
    fn seats_parse_and_print() {
        for seat in SeatId::all() {
            assert_eq!(SeatId::parse(&seat.to_string()), Some(seat));
            assert_eq!(SeatId::from_entry(seat.team as i64, seat.entry() as i64), Some(seat));
        }
        assert_eq!(SeatId::parse("X:C"), None);
        assert_eq!(SeatId::parse("H:0"), None);
        assert_eq!(SeatId::parse("H:"), None);
        assert_eq!(SeatId::from_entry(2, 0), None);
    }

    #[test]
    fn no_claim_before_lineup_or_after_end() {
        let mut m = MidMatch::default();
        assert_eq!(m.claim(3, s("H:LW"), any), Claim::MatchOver);
        m.begin([1]);
        assert_eq!(m.claim(3, s("H:LW"), any), Claim::Unknown);
        assert!(m.vacant().is_empty());
        m.lineup(&[(1, s("H:C"))]);
        m.end();
        assert_eq!(m.claim(3, s("H:LW"), any), Claim::MatchOver);
    }

    #[test]
    fn same_seat_at_once_one_wins() {
        let mut m = started(false);
        assert_eq!(m.claim(3, s("H:LW"), any), Claim::Queued);
        assert_eq!(m.claim(4, s("H:LW"), any), Claim::Taken);
        assert_eq!(m.claim(4, s("H:C"), any), Claim::Taken);
        assert_eq!(m.claim(3, s("H:RW"), any), Claim::AlreadyIn);
        assert_eq!(m.claim(1, s("H:RW"), any), Claim::AlreadyIn);
        assert_eq!(m.claim(4, s("H:RW"), any), Claim::Queued);
        assert_eq!(m.vacant().len(), 12 - 2 - 2);
        assert_eq!(m.waiting_text(|p| Some(format!("p{p}"))), "H:LW=p3,H:RW=p4");
    }

    #[test]
    fn a_team_nobody_is_left_in_is_a_walkover() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        m.enter(3);
        m.leave(1);
        assert_eq!(m.take_walkover(), None); // 3 still plays for home
        m.claim(4, s("H:RW"), any);
        m.leave(3);
        assert_eq!(m.take_walkover().map(|w| w.into_iter().map(|(id, _)| id).collect()), Some(vec![2])); // 4 only waits
        m.leave(2);
        assert_eq!(m.take_walkover(), None);
        // After the final whistle, and before any lineup, leaving is no walkover.
        let mut m = started(false);
        m.end();
        m.leave(1);
        assert_eq!(m.take_walkover(), None);
        let mut m = MidMatch::new(false);
        m.begin([1, 2]);
        m.leave(1);
        assert_eq!(m.take_walkover(), None);
    }

    #[test]
    fn move_claim_keeps_old_on_refusal() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        m.claim(4, s("H:RW"), any);
        assert_eq!(m.move_claim(3, s("H:RW"), any), Claim::Taken);
        assert_eq!(m.queued_seat(3), Some(s("H:LW")));
        assert_eq!(m.move_claim(3, s("A:LD"), any), Claim::Queued);
        assert_eq!(m.queued_seat(3), Some(s("A:LD")));
        assert_eq!(m.move_claim(5, s("A:RD"), any), Claim::AlreadyIn);
        assert_eq!(m.move_claim(3, s("A:LW"), |t| t == 0), Claim::WrongClub);
        assert_eq!(m.queued_seat(3), Some(s("A:LD")));
    }

    #[test]
    fn human_taking_seat_cancels_queue() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        assert_eq!(m.lineup(&[(1, s("H:LW")), (2, s("A:G"))]), vec![3]);
        assert_eq!(m.queued_seat(3), None);
    }

    #[test]
    fn enter_leave_outcomes() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        assert_eq!(m.enter(3), Some(s("H:LW")));
        assert_eq!(m.enter(3), Some(s("H:LW")));
        assert_eq!(m.enter(4), None);
        assert!(!m.vacant().contains(&s("H:LW")));
        assert_eq!(m.leave_at(2, Instant::now() - FINISH_GRACE * 2), Leave::LeftPlay);
        assert!(m.vacant().contains(&s("A:G")));
        m.claim(5, s("A:G"), any);
        assert_eq!(m.leave(5), Leave::CancelledQueue);
        assert_eq!(m.leave(5), Leave::None);
        // The leaver's seat can be rejoined by someone else.
        m.claim(6, s("A:G"), any);
        assert_eq!(m.enter(6), Some(s("A:G")));
        assert!(m.end().is_empty());
        assert_eq!(m.leave(1), Leave::None);
        let o = m.try_settle().unwrap();
        assert_eq!(o[&1], (Outcome::Normal, 4));
        assert_eq!(o[&2], (Outcome::Left, 0));
        assert_eq!(o[&3], (Outcome::Substitute, 3));
        assert_eq!(o[&6], (Outcome::Substitute, 0));
        assert!(!o.contains_key(&5));
        assert!(m.try_settle().is_none());
    }

    #[test]
    fn joiner_who_leaves_at_the_final_whistle_finished() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        m.enter(3);
        assert_eq!(m.leave(3), Leave::LeftPlay);
        m.end();
        assert_eq!(m.outcomes()[&3], (Outcome::Substitute, 3));
    }

    #[test]
    fn joiner_who_leaves_and_comes_back() {
        let mut m = started(false);
        m.claim(3, s("H:LW"), any);
        m.enter(3);
        assert_eq!(m.leave(3), Leave::LeftPlay);
        assert_eq!(m.claim(3, s("H:RW"), any), Claim::Queued);
        assert_eq!(m.enter(3), Some(s("H:RW")));
        m.end();
        assert_eq!(m.outcomes()[&3], (Outcome::Substitute, 5));
    }

    #[test]
    fn three_on_three_seats() {
        let mut m = started(true);
        let v = m.vacant();
        assert!(!v.iter().any(|x| x.seat == Seat::RD));
        assert_eq!(m.open_count(), 2 + 2 + 1 + 1); // H: G LD wing; A: LD C wing
        assert_eq!(m.claim(3, s("H:RD"), any), Claim::Taken);
        assert_eq!(m.claim(3, s("H:LW"), any), Claim::Queued);
        assert_eq!(m.claim(4, s("H:RW"), any), Claim::Taken);
        assert_eq!(m.move_claim(3, s("H:RW"), any), Claim::Queued);
        assert_eq!(m.queued_seat(3), Some(s("H:RW")));
        assert_eq!(m.lineup(&[(1, s("H:C")), (2, s("A:G")), (1, s("H:LW"))]), vec![3]);
    }
}
