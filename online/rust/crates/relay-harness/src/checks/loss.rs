//! Lost packets on a player's way down: how long their picture freezes, and what repairs cost.
//!
//! Ways the repair could fail, and what catches each:
//! - a lost round waits for a resend round trip: the lossy players' frozen time and freeze count
//! - copies are sent, but not of rounds, or not before the gap is noticed: the same
//! - copies arrive as new packets or out of order: the rounds' sequences must rise by one
//! - a clean, far player is resent packets that were only on their way: copies per round, .4
//! - a far player's resend is asked again and answered twice before it could arrive: .5's copies
//! - someone else's loss reaches the others: .6's frozen time
//! - what a dropout took waits for a resend after the link is back: .7's frozen time past the
//!   dropouts themselves (run with NHL_DEDICATED_LOSSY_COPIES=1 to see it)

use crate::harness::{R, T};
use crate::lobby::Lobby;
use crate::relay::Exe;
use crate::wire;
use std::thread;
use std::time::{Duration, Instant};

const PLAY_S: u64 = 40;
const PERIOD: Duration = Duration::from_micros(33_333);

struct Seen {
    rounds: usize,
    packets: usize,
    /// Gaps between rounds over 80 ms (more than two ticks), and their time past one tick.
    freezes: usize,
    frozen_ms: f64,
    worst_ms: f64,
    copies: u32,
    asked: u32,
}

pub fn loss(t: &mut T, exe: &Exe) -> R {
    // Down only, except the delay. .2: 2% lost at a 60 ms round trip. .3: bursts of 2 on average.
    // .4: 180 ms with jitter, nothing lost. .5: 180 ms and 2% lost. .6: no profile.
    let spec = "127.0.0.2,delay=30,loss=0.02,dir=down,seed=11;127.0.0.3,delay=30,burst=0.01:2,dir=down,seed=12;\
                127.0.0.4,delay=90,jitter=15,seed=13;127.0.0.5,delay=90,loss=0.02,seed=14;127.0.0.7,delay=30,cut=1.5:70,dir=down,seed=16";
    let env = [("NHL_DEDICATED_LAG", spec.to_string()), ("NHL_DEDICATED_LAGKICK", "0".to_string())];
    let mut l = Lobby::open(t, exe, 7, 6, 0, &env)?;
    l.start()?;
    l.play(1500, &l.all());
    let from: Vec<(usize, u32, u32)> = l.games.iter().map(|g| (g.got.len(), g.duplicates, g.resends_asked)).collect();

    // Its own loop: arrivals are stamped when pumped, so pump every 2 ms.
    let start = Instant::now();
    let mut due = start;
    let mut tick = 0u32;
    while start.elapsed() < Duration::from_secs(PLAY_S) {
        l.pump();
        if Instant::now() >= due {
            due += PERIOD;
            tick += 1;
            for (i, g) in l.games.iter_mut().enumerate() {
                let (k, p) = wire::synth_input(l.sent[i], i as u8, 0, 0, false);
                l.sent[i] += 1;
                g.input(k, &p);
                // Sync blocks both ways are how the relay learns the round trip.
                if tick % 6 == 0 {
                    g.keepalive(tick);
                }
            }
        }
        thread::sleep(Duration::from_millis(2));
    }

    let names = ["2% lost, 60 ms", "bursts, 60 ms", "clean, 180 ms", "2% lost, 180 ms", "clean, near", "dropouts, 60 ms"];
    let mut seen = vec![];
    for (i, g) in l.games.iter().enumerate() {
        let (at, dup, asked) = from[i];
        let got = &g.got[at..];
        t.check(got.windows(2).all(|w| w[1].seq == w[0].seq + 1), format!("{}: every packet once, in order", names[i]))?;
        let rounds: Vec<Instant> = got.iter().filter(|g| g.entry.kind == wire::K_COMBINED).map(|g| g.at).collect();
        let gaps: Vec<f64> = rounds.windows(2).map(|w| (w[1] - w[0]).as_secs_f64() * 1000.0).filter(|g| *g > 80.0).collect();
        let s = Seen {
            rounds: rounds.len(),
            packets: got.len(),
            freezes: gaps.len(),
            frozen_ms: gaps.iter().map(|g| g - 33.3).sum(),
            worst_ms: gaps.iter().cloned().fold(0.0, f64::max),
            copies: g.duplicates - dup,
            asked: g.resends_asked - asked,
        };
        println!("  loss {:<16} rounds {} freezes {} frozen {:.0} ms worst {:.0} ms copies {} resends asked {}", names[i], s.rounds, s.freezes, s.frozen_ms, s.worst_ms, s.copies, s.asked);
        seen.push(s);
    }
    let want = (PLAY_S * 30) as usize;
    t.check(seen.iter().all(|s| s.rounds + 15 >= want), format!("everyone got the match's rounds (about {want})"))?;
    t.check(seen[0].freezes <= 3, format!("single losses, near: {} freezes over 80 ms, want 3 at most", seen[0].freezes))?;
    t.check(seen[3].freezes <= 3, format!("single losses, far: {} freezes over 80 ms, want 3 at most", seen[3].freezes))?;
    // The copy is lost with the round when both fall in the burst: a resend repairs it, as before.
    t.check(seen[1].worst_ms <= 400.0, format!("bursts, near: worst freeze {:.0} ms, want 400 at most", seen[1].worst_ms))?;
    t.check(seen[4].freezes == 0, format!("the others' losses never freeze a clean player ({})", seen[4].freezes))?;
    // One copy of each packet is the price; more means resends of packets still on their way.
    t.check(seen[2].copies as usize <= seen[2].packets + 10, format!("a clean far player gets each packet at most twice ({} copies of {})", seen[2].copies, seen[2].packets))?;
    Ok(())
}
