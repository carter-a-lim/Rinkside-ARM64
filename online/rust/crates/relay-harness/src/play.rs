//! `play --server <ip:port> --seconds n`: two players on a relay already running (a deployed server's), who send inputs
//! and count what comes back. Exit 0: the match started and no round was missing or late by more than `GAP`.

use crate::client::Game;
use crate::wire;
use std::net::{IpAddr, Ipv4Addr, SocketAddr};
use std::time::{Duration, Instant};

const GAP: Duration = Duration::from_millis(500);

pub fn run(server: SocketAddr, seconds: u64) -> i32 {
    let from = IpAddr::V4(Ipv4Addr::LOCALHOST);
    let mut games: Vec<Game> = vec![];
    for i in 0..2 {
        let mut g = Game::new(from, server, 1000 + i);
        let begin = Instant::now();
        while !g.accepted {
            if begin.elapsed() > Duration::from_secs(10) {
                println!("play: player {i} was not accepted by {server}");
                return 1;
            }
            g.connect();
            std::thread::sleep(Duration::from_millis(100));
            g.pump();
        }
        games.push(g);
    }
    let begin = Instant::now();
    let (mut n, mut next, mut readied) = (0u32, begin, false);
    let (mut last, mut worst, mut rounds) = ([begin; 2], Duration::ZERO, [0usize; 2]);
    while begin.elapsed() < Duration::from_secs(seconds) {
        for (i, g) in games.iter_mut().enumerate() {
            g.pump();
            for r in g.got.drain(..) {
                if r.entry.kind == wire::K_COMBINED {
                    if rounds[i] > 0 {
                        worst = worst.max(r.at - last[i]);
                    }
                    rounds[i] += 1;
                    last[i] = r.at;
                }
            }
            if g.disconnected {
                println!("play: player {i} was disconnected after {:.1} s, {} rounds", begin.elapsed().as_secs_f64(), rounds[i]);
                return 1;
            }
        }
        if !readied && games.iter().all(|g| g.mask == 3) {
            games.iter_mut().for_each(Game::ready);
            readied = true;
        }
        if games.iter().all(|g| g.started) {
            for (i, g) in games.iter_mut().enumerate() {
                let (k, p) = wire::synth_input(n, i as u8, 1, 0, false);
                g.input(k, &p);
            }
            n += 1;
        } else {
            games.iter_mut().for_each(|g| g.keepalive(begin.elapsed().as_millis() as u32));
        }
        next += Duration::from_micros(33_333);
        std::thread::sleep(next.saturating_duration_since(Instant::now()));
    }
    // The last round may have stopped coming before the end.
    worst = last.iter().fold(worst, |w, l| w.max(l.elapsed()));
    games.iter().for_each(Game::leave);
    println!("play: {n} inputs each, {rounds:?} rounds, longest wait for one {} ms", worst.as_millis());
    if n > 0 && rounds.iter().all(|&r| r as u32 + 30 > n) && worst < GAP { 0 } else { 1 }
}
