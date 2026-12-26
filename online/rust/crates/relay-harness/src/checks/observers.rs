//! Observers (documentation/online/spectating.md), translated from tools/tests/test_observer_relay.cs
//! (Run, LobbyAndLimits, DelayAndLive, Snapshots) and driven only through the relay's ports.

use crate::checks::ticklog::{read_until_end, scratch};
use crate::client::Game;
use crate::harness::{sleep_ms, until, R, T};
use crate::lobby::{addr, Lobby};
use crate::observe::{self, checkpoint, hello, open, token, upload, Frames, KEY, LIVE, LOBBY, SNAP, TICK};
use crate::relay::Exe;
use crate::wire::GUARANTEED;
use base64::Engine;
use serde_json::Value;
use std::thread;
use std::time::{Duration, Instant};

const GAME: u64 = 42;

fn env(dir: &std::path::Path) -> Vec<(&'static str, String)> {
    vec![("NHL_DEDICATED_OBSERVER_KEY", KEY.to_string()), ("NHL_DEDICATED_TICKLOG", dir.display().to_string())]
}

type Round = (u32, bool, u8, Vec<(u8, u8, Vec<u8>)>);

fn log_rounds(lines: &[Value]) -> Vec<Round> {
    lines.iter().filter(|l| l["k"] == "tick").map(|l| {
        let e = l["e"].as_array().unwrap().iter().map(|e| {
            let p = base64::engine::general_purpose::STANDARD.decode(e["p"].as_str().unwrap_or("")).unwrap_or_default();
            (e["s"].as_u64().unwrap() as u8, e["k"].as_u64().unwrap() as u8, p)
        }).collect();
        (l["n"].as_u64().unwrap() as u32, l["cu"] == 1, l["rv"].as_u64().unwrap() as u8, e)
    }).collect()
}

fn frame_round(f: &observe::Frame) -> Round {
    (f.n(), f.body[5] & 1 != 0, f.body[6], f.entries())
}

pub fn token_vector(t: &mut T, _exe: &Exe) -> R {
    // The harness's own token must match the documented vector before it judges a relay with it.
    t.check(token(KEY, 42, 1900000000, "@Observer1") == "42:1900000000:cce8e2818def94c061161900bf40dd46:@Observer1", "token vector (test_observer_relay.cs)")
}

/// Run(observers: true) and Compare: an observer before the start that is ready only after it,
/// killed halfway; a second joins late; both get the tick log's rounds; players see no observer.
pub fn stream(t: &mut T, exe: &Exe) -> R {
    let dir = scratch(t, "obs-stream");
    let mut early = None;
    let mut early_game: Option<Game> = None;
    let mut l = Lobby::open_hook(t, exe, 4, &[addr(2), addr(3)], GAME, &env(&dir), |t, relay| {
        let p = relay.port;
        let from = addr(5);
        t.check(hello(from, p, &format!("RSOBS 1 {}", token("other-key", GAME, observe::unix() + 600, "@Observer1"))).0 == "NO bad-token", "a token of another key: NO bad-token")?;
        t.check(hello(from, p, &format!("RSOBS 1 {}", token(KEY, GAME + 1, observe::unix() + 600, "@Observer1"))).0 == "NO wrong-game", "another game's token: NO wrong-game")?;
        t.check(hello(from, p, &format!("RSOBS 1 {}", token(KEY, GAME, observe::unix() - 1, "@Observer1"))).0 == "NO expired", "an expired token: NO expired")?;
        t.check(hello(from, p, "HELLO").0 == "NO bad-token", "a malformed hello: NO bad-token")?;
        t.check(observe::hello_raw(from, p, "x".repeat(512).as_bytes()).0 == "NO bad-token", "512 bytes without a newline: NO bad-token")?;
        let (answer, s) = open(addr(4), p, GAME, "@Observer1");
        t.check(answer == "OK", format!("a good token gets OK ({answer})"))?;
        t.check(relay.expect(Duration::from_secs(3), |e| e == r#"{"ev":"observer_hello","name":"@Observer1","ip":"127.0.0.4"}"#).is_some(), "observer_hello names the observer and its address")?;
        early = s;
        // Its game connects before the players, while their reservations wait: it takes none.
        let mut g = Game::new(addr(4), Lobby::server_of(p), 1);
        g.connect();
        t.check(until(3000, || { g.pump(); g.accepted }), "the observer's game is accepted from the observer's address")?;
        early_game = Some(g);
        Ok(())
    })?;
    let mut eg = early_game.unwrap();
    let early = Frames::read(early.unwrap());
    t.check(until(2000, || { eg.pump(); eg.mask == 0b11 }), format!("the observer's game hears the players' roster ({:#b})", eg.mask))?;
    l.start()?;
    eg.pump();
    t.check(!eg.started, "the match started while the observer was not ready, without telling it")?;
    eg.ready();
    t.check(until(2000, || { eg.pump(); eg.started }), "the observer's game is told to start once it is ready")?;
    let t0 = Instant::now();
    let mut late = None;
    let mut kill_at = 0;
    while t0.elapsed() < Duration::from_secs(6) {
        l.play(100, &[0, 1]);
        eg.pump();
        if late.is_none() && t0.elapsed() > Duration::from_secs(2) {
            let (answer, s) = open(addr(4), l.relay.port, GAME, "@Observer2");
            t.check(answer == "OK", "a second observer joins late")?;
            late = Some(Frames::read(s.unwrap()));
            eg.input(GUARANTEED, &[9, 9, 9]);
            eg.lobby(&[7, 7]);
        }
        if kill_at == 0 && t0.elapsed() > Duration::from_secs(3) {
            kill_at = early.of(TICK).last().map(|f| f.n()).unwrap_or(1);
            early.close();
            drop(std::mem::replace(&mut eg, Game::new(addr(4), l.server(), 1)));
        }
    }
    let late = late.unwrap();
    for g in &l.games {
        g.leave();
    }
    t.check(l.relay.wait_exit(Duration::from_secs(8)).is_some(), "the relay ends when its players leave")?;
    t.check(until(4000, || late.ended()), "the late observer's stream ends with the relay")?;
    let lines = read_until_end(&dir, GAME)?;
    let ticks = log_rounds(&lines);
    t.check(ticks.len() > 100, format!("the tick log has the match ({} rounds)", ticks.len()))?;
    let e: Vec<Round> = early.of(TICK).iter().map(frame_round).collect();
    t.check(e.len() > 30 && e[..] == ticks[..e.len()], format!("the early observer's TICK frames are the tick log's rounds, in order, until it was killed ({})", e.len()))?;
    let lt: Vec<Round> = late.of(TICK).iter().map(frame_round).collect();
    t.check(lt == ticks, format!("a late observer gets every round from the first, then live ({}/{})", lt.len(), ticks.len()))?;
    t.check(ticks.iter().all(|r| r.3.len() == 2 && r.3[0].0 == 0 && r.3[1].0 == 1), "every round has both players, in slot order")?;
    let lives = late.of(LIVE);
    t.check(lives.len() >= 2 && lives.iter().all(|f| f.n() <= ticks.last().unwrap().0), format!("LIVE frames about once a second ({})", lives.len()))?;
    let obs: Vec<String> = lines.iter().filter(|l| l["k"] == "observer").map(|l| format!("{}:{}", l["ev"].as_str().unwrap_or(""), l["name"].as_str().unwrap_or(""))).collect();
    for want in ["join:@Observer1", "connect:@Observer1", "leave:@Observer1", "join:@Observer2"] {
        t.check(obs.iter().any(|o| o == want), format!("tick log: observer line {want}"))?;
    }
    t.check(lines.iter().filter(|l| l["k"] == "join").count() == 2, "tick log: two players joined, the observer never did")?;
    t.check(lines.iter().filter(|l| l["k"] == "roster").all(|l| l["mask"].as_u64().unwrap() <= 0b11), "tick log: the roster never names a third slot")?;
    for g in &l.games {
        t.check(g.rounds().iter().all(|r| r.entries.len() == 1), format!("player {}: every round holds one entry (the other player)", g.id))?;
        t.check(g.lobbies().iter().all(|p| p != &vec![7, 7]), "nothing from the observer reaches a player")?;
    }
    let after: Vec<u32> = ticks.iter().map(|r| r.0).filter(|n| *n > kill_at).collect();
    t.check(after.len() > 50 && after.windows(2).all(|w| w[1] - w[0] <= 2), format!("killing an observer changes nothing for the players ({} rounds after)", after.len()))?;
    Ok(())
}

/// A long match for who comes late: the relay keeps the newest 256 KB of it and the rest in a file. What can go wrong:
/// a round missing, twice or out of order where file and memory meet; a block moved while an observer reads it; two
/// observers reading the file in turn getting each other's place; the relay growing with the match anyway; the file
/// left behind. Large inputs make 20 s as long as 10 minutes of a 1v1; each is different, so a wrong block shows.
pub fn late_join(t: &mut T, exe: &Exe) -> R {
    const PLAYERS: usize = 8;
    let dir = scratch(t, "obs-late-join");
    let mut l = Lobby::open(t, exe, 12, PLAYERS, GAME, &env(&dir))?;
    let (port, pid) = (l.relay.port, l.relay.pid());
    let anon = || -> u64 {
        std::fs::read_to_string(format!("/proc/{pid}/status")).unwrap_or_default().lines()
            .find_map(|l| l.strip_prefix("RssAnon:")?.split_whitespace().next()?.parse().ok()).unwrap_or(0)
    };
    l.start()?;
    let mut late: Vec<Frames> = Vec::new();
    let mut early_kb = 0; // once the 256 KB are full
    let (t0, mut next, mut n) = (Instant::now(), Instant::now(), 0u32);
    while t0.elapsed() < Duration::from_secs(20) {
        l.pump();
        for (i, g) in l.games.iter_mut().enumerate() {
            let p: Vec<u8> = (0..60u32).flat_map(|k| (n.wrapping_mul(2_654_435_761) ^ (k << 8) ^ i as u32).to_le_bytes()).collect();
            g.input(GUARANTEED, &p);
        }
        n += 1;
        if n == 240 {
            early_kb = anon();
        }
        // One while blocks go to the file, two at once near the end.
        for _ in 0..[(300, 1), (510, 2)].iter().find(|w| w.0 == n).map_or(0, |w| w.1) {
            let (ok, s) = open(addr(100 + late.len() as u8), port, GAME, &format!("@Observer{}", late.len() + 1));
            t.check(ok == "OK", format!("an observer joins after {} s", n / 30))?;
            late.push(Frames::read(s.unwrap()));
        }
        next += Duration::from_micros(33_333);
        thread::sleep(next.saturating_duration_since(Instant::now()));
    }
    let end_kb = anon();
    for g in &l.games {
        g.leave();
    }
    t.check(l.relay.wait_exit(Duration::from_secs(8)).is_some(), "the relay ends when its players leave")?;
    t.check(until(4000, || late.iter().all(|f| f.ended())), "the streams end with the relay")?;
    let ticks = log_rounds(&read_until_end(&dir, GAME)?);
    let kb = ticks.iter().map(|r| 12 + r.3.iter().map(|e| 4 + e.2.len()).sum::<usize>()).sum::<usize>() as u64 / 1024;
    t.check(kb > 800, format!("the match is longer than what stays in memory ({kb} KB, {} rounds)", ticks.len()))?;
    for (i, f) in late.iter().enumerate() {
        let got: Vec<Round> = f.of(TICK).iter().map(frame_round).collect();
        t.check(got == ticks, format!("late observer {}: every round from the first, once and in order ({}/{})", i + 1, got.len(), ticks.len()))?;
    }
    let left = std::fs::read_dir(std::env::temp_dir()).map(|d| d.flatten().filter(|e| e.file_name().to_string_lossy().starts_with(&format!("rinkside-observers-{GAME}-{port}-"))).count());
    t.check(left.unwrap_or(0) == 0, "the file is gone with the relay")?;
    // Read from /proc: Linux only.
    t.check(end_kb.saturating_sub(early_kb) < (kb - kb * 240 / ticks.len() as u64) / 2, format!("the relay does not grow with the match ({early_kb} KB after 8 s, {end_kb} KB at the end of {kb} KB)"))?;
    Ok(())
}

/// LobbyAndLimits: the pre-match lobby replay to an observer's game, what it sends, the cap.
pub fn limits(t: &mut T, exe: &Exe) -> R {
    let dir = scratch(t, "obs-limits");
    let mut e = env(&dir);
    e.push(("NHL_DEDICATED_OBSERVER_MAX", "4".into()));
    let mut l = Lobby::open(t, exe, 4, 2, GAME, &e)?;
    let port = l.relay.port;
    l.games[0].lobby(&[0xAB, 0xCD]);
    t.check(l.wait(3000, |l| l.games[1].lobbies().contains(&vec![0xAB, 0xCD])), "a player's lobby message reaches the other")?;
    let (ok, s1) = open(addr(6), port, GAME, "@Observer1");
    t.check(ok == "OK", "an observer joins before the match")?;
    let mut s1 = s1.unwrap();
    let mut obs = Game::new(addr(6), l.server(), 1);
    obs.connect();
    t.check(until(3000, || { obs.pump(); l.pump(); obs.accepted }), "its game is accepted")?;
    sleep_ms(200);
    obs.pump();
    t.check(obs.lobbies().is_empty(), "no lobby before the observer's game sends one (its streams may not be up)")?;
    l.games[1].lobby(&[0xEF]);
    obs.lobby(&[0x11]);
    t.check(until(3000, || { l.pump(); obs.pump(); obs.lobbies().len() >= 2 }), "then it gets the lobby so far")?;
    t.check(obs.lobbies() == vec![vec![0xAB, 0xCD], vec![0xEF]], format!("in order ({:?})", obs.lobbies()))?;
    l.games[0].lobby(&[0x22]);
    t.check(until(3000, || { l.pump(); obs.pump(); obs.lobbies().len() >= 3 }), "and each new one")?;
    t.check(until(2000, || { obs.pump(); obs.mask == 0b11 }), "the observer's roster is the players'")?;
    l.pump();
    t.check(l.games.iter().all(|g| !g.lobbies().contains(&vec![0x11])) && l.games[0].rosters.len() == 2 && l.games[1].rosters.len() == 1, "nothing from the observer reaches a player (lobby or roster)")?;
    let more: Vec<_> = (2..5).map(|k| open(addr(6), port, GAME, &format!("@Observer{k}"))).collect();
    t.check(more.iter().all(|(a, _)| a == "OK"), "four observers at once")?;
    t.check(open(addr(7), port, GAME, "@Observer5").0 == "NO full", "a fifth: NO full")?;
    use std::io::Write;
    let _ = s1.write_all(&[1]);
    let mut sixth = String::new();
    for _ in 0..10 {
        sixth = open(addr(10), port, GAME, "@Observer6").0;
        if sixth == "OK" {
            break;
        }
        sleep_ms(300);
    }
    t.check(sixth == "OK", "a byte after the hello drops that observer; its place is free")?;
    // The same token again replaces its stream (one stream per token).
    let (_, s2) = &more[0];
    let old = Frames::read(s2.as_ref().unwrap().try_clone().unwrap());
    t.check(open(addr(11), port, GAME, "@Observer2").0 == "OK", "a token opens a second stream")?;
    t.check(until(3000, || old.ended()), "which ends its first")?;
    // Hellos are rate limited per address: 20 a minute.
    let answers: Vec<String> = (0..21).map(|_| hello(addr(8), port, "HELLO").0).collect();
    t.check(answers[..20].iter().all(|a| a == "NO bad-token") && answers[20].is_empty(), format!("the 21st hello in a minute from one address is closed unanswered ({:?})", answers[20]))?;
    // Revoke (C11): the stream ends and the token is refused after. The player's next one is good: they
    // joined the match again.
    let again = |life: i64| hello(addr(9), port, &format!("RSOBS 1 {}", token(KEY, GAME, life, "@Observer7")));
    let life = observe::unix() + 600;
    let (_, s6) = again(life);
    let f6 = Frames::read(s6.unwrap());
    l.relay.cmd(r#"{"cmd":"revoke","name":"@Observer7"}"#);
    t.check(l.relay.expect(Duration::from_secs(3), |e| e == r#"{"ev":"revoked","name":"@Observer7"}"#).is_some(), "revoke answers revoked")?;
    t.check(until(3000, || f6.ended()), "a revoked observer's stream ends")?;
    t.check(again(life).0 == "NO expired", "and its token is refused after: NO expired")?;
    t.check(again(life + 1).0 == "OK", "a new token for the same player is taken")?;
    Ok(())
}

/// The two team records of a HUT or GM Connected match: from a player before the first round, to who watches
/// already and to who comes later, ahead of everything else.
pub fn teams(t: &mut T, exe: &Exe) -> R {
    const TEAMS: u8 = 7;
    let dir = scratch(t, "obs-teams");
    let mut l = Lobby::open(t, exe, 4, 2, GAME, &env(&dir))?;
    let port = l.relay.port;
    let (ok, s) = open(addr(6), port, GAME, "@Observer1");
    t.check(ok == "OK", "an observer joins before the match")?;
    let early = Frames::read(s.unwrap());
    let body = [b"RSTD".as_slice(), &[7u8; 9000]].concat();
    let send = |from, size: u32, b: &[u8]| observe::send(from, port, "RSTD 1", size, b).0;
    t.check(send(addr(9), body.len() as u32, &body) == "NO not-a-player", "team records from an address no player has: NO not-a-player")?;
    t.check(send(addr(2), 90000, &[]) == "NO bad-size", "over 80 KB: NO bad-size")?;
    t.check(send(addr(2), 8, b"XXXXXXXX") == "NO bad-teams", "not team records: NO bad-teams")?;
    t.check(send(addr(2), body.len() as u32, &body) == "OK", "a player's: OK")?;
    l.games[0].lobby(&[0x21]);
    t.check(l.wait(3000, |l| l.games[1].lobbies().contains(&vec![0x21])), "the lobby goes on as before the match")?;
    t.check(early.of(LOBBY).is_empty() && early.of(TEAMS).is_empty(), "nothing in the stream before the first round")?;
    l.start()?;
    l.play(600, &[0, 1]);
    t.check(until(3000, || early.of(TEAMS).len() == 1), "who watched already gets them with the match")?;
    t.check(early.of(TEAMS)[0].body[1..] == body[..], "as uploaded")?;
    let (ok, s) = open(addr(7), port, GAME, "@Observer2");
    t.check(ok == "OK", "an observer joins the match")?;
    let late = Frames::read(s.unwrap());
    t.check(until(3000, || !late.of(TICK).is_empty()) && late.all()[0].kind == TEAMS && late.all()[0].body[1..] == body[..], "who comes later gets them first")?;
    Ok(())
}

/// A full lobby is over 1000 messages, which a joiner gets at once, and their game answers each. In
/// production that counted as a flood and threw out 117 of 193 joiners (2026-12-23 and 24).
pub fn full_lobby(t: &mut T, exe: &Exe) -> R {
    const MESSAGES: usize = 1200;
    let dir = scratch(t, "obs-full-lobby");
    let mut l = Lobby::open(t, exe, 4, 2, GAME, &env(&dir))?;
    for i in 0..MESSAGES {
        l.games[0].lobby(&(i as u16).to_be_bytes());
        if i % 20 == 0 {
            sleep_ms(5);
            l.pump();
        }
    }
    t.check(l.wait(10000, |l| l.games[1].lobbies().len() == MESSAGES), "the players have the whole lobby")?;
    let (ok, s) = open(addr(6), l.relay.port, GAME, "@Observer1");
    t.check(ok == "OK", "an observer joins")?;
    let f = Frames::read(s.unwrap());
    let mut obs = Game::new(addr(6), l.server(), 1);
    obs.connect();
    t.check(until(3000, || { obs.pump(); l.pump(); obs.accepted }), "its game is accepted")?;
    obs.lobby(&[0x11]);
    let mut answered = 0;
    let all = until(10000, || {
        l.pump();
        obs.pump();
        for _ in answered..obs.got.len() {
            obs.keepalive(0);
        }
        answered = obs.got.len();
        obs.lobbies().len() >= MESSAGES || obs.disconnected
    });
    t.check(all && !obs.disconnected && !f.ended(), format!("it answers every message and stays ({} of {MESSAGES})", obs.lobbies().len()))?;
    // A flood that answers nothing still ends it.
    for i in 0..6000 {
        obs.keepalive(0);
        if i % 200 == 0 {
            sleep_ms(2);
        }
    }
    t.check(until(3000, || { obs.pump(); l.pump(); f.ended() }), "a flood drops it")?;
    Ok(())
}

/// DelayAndLive through a relay: a lobby message forwarded in the match is a LOBBY frame in
/// tick order; at the stop what is left still goes out.
pub fn in_match(t: &mut T, exe: &Exe) -> R {
    let dir = scratch(t, "obs-match");
    let mut l = Lobby::open(t, exe, 4, 2, GAME, &env(&dir))?;
    l.start()?;
    let (ok, s) = open(addr(6), l.relay.port, GAME, "@Observer1");
    t.check(ok == "OK", "an observer joins the match")?;
    let f = Frames::read(s.unwrap());
    l.play(600, &[0, 1]);
    l.games[0].lobby(&[0xEE]);
    l.play(600, &[0, 1]);
    let all = f.all();
    let at = all.iter().position(|x| x.kind == LOBBY).ok_or("no LOBBY frame")?;
    let lf = &all[at];
    t.check(lf.body[5] == 0 && u16::from_le_bytes([lf.body[6], lf.body[7]]) == 1 && lf.body[8..] == [0xEE], "LOBBY: tick, sender slot 0, length 1, the message")?;
    let before = all[..at].iter().filter(|x| x.kind == TICK).map(|x| x.n()).max().unwrap_or(0);
    let after = all[at + 1..].iter().filter(|x| x.kind == TICK).map(|x| x.n()).min().unwrap_or(u32::MAX);
    t.check(before < lf.n() + 1 && after >= lf.n(), format!("it sits in tick order (TICK {before} < LOBBY {} <= TICK {after})", lf.n()))?;
    t.check(l.games[1].lobbies().contains(&vec![0xEE]), "the player got it too")?;
    l.play(300, &[0, 1]);
    l.relay.stop();
    t.check(until(4000, || f.ended()), "the stream ends after the stop")?;
    let lines = read_until_end(&dir, GAME)?;
    let last = log_rounds(&lines).last().map(|r| r.0);
    t.check(f.of(TICK).last().map(|x| x.n()) == last, "at the stop what was left still went out (last TICK = last logged round)")?;
    Ok(())
}

/// Snapshots and the faceoff agreement (votes by ordinal, take tick and X within 1800; majority by
/// archive; else the first after every player voted or 1000 ms; SAME to a copy that has it).
pub fn checkpoints(t: &mut T, exe: &Exe) -> R {
    let dir = scratch(t, "obs-snaps");
    let mut l = Lobby::open(t, exe, 4, 3, GAME, &env(&dir))?;
    l.start()?;
    let port = l.relay.port;
    let p = [addr(2), addr(3), addr(4)];
    let cp = |x, ord, tick, arch: &[u8], seq| checkpoint(x, ord, tick, arch, seq);
    let a = cp(10, 1, 5, b"x", 0);
    t.check(upload(addr(9), port, false, a.len() as u32, &a).0 == "NO not-a-player", "a checkpoint from an address no player has: NO not-a-player")?;
    t.check(upload(p[0], port, false, 8, &a[..8]).0 == "NO bad-size", "under 12 bytes: NO bad-size")?;
    t.check(upload(p[0], port, false, 70000, &[]).0 == "NO bad-size", "over 64 KB: NO bad-size")?;
    let mut bad = a.clone();
    bad[0] = b'X';
    let answer = upload(p[0], port, false, bad.len() as u32, &bad).0;
    t.check(answer == "NO bad-checkpoint", format!("no RSC1 magic: NO bad-checkpoint ({answer})"))?;
    t.check(upload(p[0], port, false, a.len() as u32, &a).0 == "OK", "a player's checkpoint (RSC1 1): OK")?;

    // Runs uploads on threads while the players play (the relay decides on its tick).
    let run = |l: &mut Lobby, ups: Vec<(std::net::IpAddr, Vec<u8>, u64)>| -> Vec<(String, Vec<u8>, Duration)> {
        let hs: Vec<_> = ups.into_iter().map(|(from, c, delay)| thread::spawn(move || {
            sleep_ms(delay);
            let t0 = Instant::now();
            let (a, d) = upload(from, port, true, c.len() as u32, &c);
            (a, d, t0.elapsed())
        })).collect();
        let t0 = Instant::now();
        while hs.iter().any(|h| !h.is_finished()) && t0.elapsed() < Duration::from_secs(8) {
            l.play(100, &[0, 1, 2]);
        }
        hs.into_iter().map(|h| h.join().unwrap()).collect()
    };
    // Majority: two copies with the same take tick and archive (other fields differ) outvote a first one
    // with the same take tick and another archive. A copy that loads the answer already gets SAME.
    let b = cp(99, 5, 9, b"bbbb", 1);
    let a1 = cp(100, 5, 9, b"aaaa", 2);
    let a2 = cp(101, 5, 9, b"aaaa", 3);
    let got = run(&mut l, vec![(p[0], b.clone(), 0), (p[1], a1.clone(), 150), (p[2], a2.clone(), 300)]);
    t.check(got[0].0 == format!("C1 {}", a1.len()) && got[0].1 == a1 && got[1].0 == "SAME" && got[2].0 == "SAME", format!("majority by take tick + archive: the outvoted copy gets the majority's first checkpoint, the others SAME ({:?})", got.iter().map(|g| &g.0).collect::<Vec<_>>()))?;
    let later = run(&mut l, vec![(p[0], cp(120, 5, 9, b"zz", 4), 0)]);
    t.check(later[0].1 == a1, "a decided faceoff keeps its answer (X within 1800 of its first, same take tick)")?;
    // #368: the same ordinal within 1800 records but another take tick (overtime faceoffs, shootout
    // attempts, short periods) is another faceoff: never the earlier decision.
    let other = cp(130, 5, 11, b"oooo", 0);
    let got = run(&mut l, vec![(p[0], other.clone(), 0)]);
    t.check(got[0].0 == "SAME", format!("the same ordinal with another take tick is a faceoff of its own ({})", got[0].0))?;
    // No majority, everyone voted: the first vote, at once.
    let c: Vec<Vec<u8>> = (0..3).map(|i| cp(200 + i, 6, 20, &[i as u8; 3], 0)).collect();
    let got = run(&mut l, vec![(p[0], c[0].clone(), 0), (p[1], c[1].clone(), 100), (p[2], c[2].clone(), 200)]);
    t.check(got[0].0 == "SAME" && got[1..].iter().all(|g| g.1 == c[0]), "no majority once every player voted: the first vote's checkpoint")?;
    t.check(got[2].2 < Duration::from_millis(700), format!("decided as the last vote came ({} ms)", got[2].2.as_millis()))?;
    // No majority and a player missing: the first vote after 1000 ms.
    let d: Vec<Vec<u8>> = (0..2).map(|i| cp(300 + i, 7, 30, &[0x70 + i as u8; 3], 0)).collect();
    let got = run(&mut l, vec![(p[0], d[0].clone(), 0), (p[1], d[1].clone(), 0)]);
    let same: Vec<usize> = (0..2).filter(|&i| got[i].0 == "SAME").collect();
    t.check(same.len() == 1 && got[1 - same[0]].1 == d[same[0]], "two of three disagreeing: both get the same, the first one's")?;
    t.check(got.iter().all(|g| g.2 >= Duration::from_millis(800) && g.2 < Duration::from_millis(2500)), format!("after the 1000 ms wait ({:?})", got.iter().map(|g| g.2.as_millis()).collect::<Vec<_>>()))?;
    // The same ordinal 2000 records on (a later period): a faceoff of its own.
    let e = cp(2100, 5, 50, b"eeee", 0);
    let got = run(&mut l, vec![(p[0], e.clone(), 0)]);
    t.check(got[0].0 == "SAME", "the same ordinal more than 1800 records later is a new faceoff")?;
    // Not version 2 (no ordinal): agreement answers OK.
    let mut v1 = cp(400, 8, 1, b"v", 0);
    v1[4] = 1;
    t.check(upload(p[0], port, true, v1.len() as u32, &v1).0 == "OK", "a version-1 checkpoint to RSC1 2: OK")?;

    // Spectators: a joiner gets the newest SNAP first, then the log with each decided faceoff once.
    l.play(1500, &[0, 1, 2]);
    let (ok, s) = open(addr(7), port, GAME, "@Observer1");
    t.check(ok == "OK", "an observer joins")?;
    let f = Frames::read(s.unwrap());
    l.play(800, &[0, 1, 2]);
    let all = f.all();
    t.check(all.first().map(|x| (x.kind, x.n())) == Some((SNAP, 2100)), format!("the newest checkpoint first ({:?})", all.first().map(|x| (x.kind, x.n()))))?;
    let snaps: Vec<u32> = all[1..].iter().filter(|x| x.kind == SNAP).map(|x| x.n()).collect();
    t.check(snaps.windows(2).all(|w| w[1] > w[0]) && snaps.contains(&100) && snaps.contains(&2100), format!("then the log, one SNAP per faceoff in order ({snaps:?})"))?;
    t.check(all.iter().any(|x| x.kind == TICK), "with the TICK rounds")?;
    let first_snap = &all[0];
    t.check(first_snap.body[1..] == e[..], "a SNAP frame is the checkpoint as uploaded")?;
    Ok(())
}
