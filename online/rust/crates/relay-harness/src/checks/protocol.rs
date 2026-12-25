//! Packet framing, the reliable layer and the input rounds, seen from the games' side.

use crate::client::Game;
use crate::harness::{sleep_ms, until, R, T};
use crate::lobby::{addr, Lobby};
use crate::relay::Exe;
use crate::wire::{self, Entry, EMPTY, GUARANTEED, SUPERSEDABLE};
use std::time::{Duration, Instant};

pub fn framing(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 4, 2, 0, &[])?;
    let g = &l.games[0];
    let first = g.got.first().ok_or("nothing reliable after the accept")?;
    t.check(first.seq == 256 && first.entry.kind == wire::K_ROSTER, format!("the relay's first reliable packet is seq 256, a roster update ({} kind {:#x})", first.seq, first.entry.kind))?;
    t.check(l.games[0].rosters.iter().map(|r| r.1).collect::<Vec<_>>() == vec![1, 3], "player 0 hears the roster 0b1 then 0b11")?;
    let rv: Vec<u8> = l.games[0].rosters.iter().map(|r| r.0).collect();
    t.check(rv.windows(2).all(|w| w[1] == (w[0] + 1) % 32), format!("the roster version goes up by one per update ({rv:?})"))?;
    t.check(l.games[1].got[0].ack == wire::SEQ_MAX, "before any reliable packet of ours the relay's ack is 'nothing accepted' (16777215)")?;
    // A bundle: [ready (newest), sync]; entry j is seq - j, decoded last-first.
    let b = l.games[1].bundle(&[Entry::ready(), Entry::sync(5, 0)]);
    t.check(l.wait(3000, |l| l.games[1].got.last().is_some_and(|g| g.ack >= b && g.ack != wire::SEQ_MAX)), "the relay acknowledges both entries of a bundle")?;
    l.games[0].ready();
    t.check(l.wait(3000, |l| l.games.iter().all(|g| g.started)), "the bundled Readiness counted: the match starts")?;
    // A 2-byte trailing size (an entry over 250 bytes) and a 1-byte one in one packet.
    let big: Vec<u8> = (0..300u32).map(|i| (i * 7) as u8).collect();
    let small = vec![0xAB, 0xCD];
    l.games[1].bundle(&[Entry::new(wire::K_LOBBY, small.clone()), Entry::new(wire::K_LOBBY, big.clone())]);
    t.check(l.wait(3000, |l| l.games[0].lobbies().len() >= 2), "both lobby entries of the bundle are forwarded")?;
    let got = l.games[0].lobbies();
    t.check(got[got.len() - 2] == big && got[got.len() - 1] == small, "in sequence order, the 300-byte one (2-byte size) intact")?;
    t.check(l.games[1].lobbies().is_empty(), "a sender never gets its own lobby message")?;

    // A packet after a gap: ResendRequest for the missing one, at most one per 50 ms.
    let g = &mut l.games[1];
    let missing = g.next_seq;
    g.next_seq += 1;
    let t0 = Instant::now();
    for _ in 0..5 {
        g.lobby(&[1]);
    }
    let asked = until(1000, || { g.pump(); g.signals.iter().any(|(at, h)| *at > t0 && h.seq == wire::RESEND) });
    t.check(asked, "a packet after a gap gets a ResendRequest")?;
    sleep_ms(20);
    g.pump();
    let reqs: Vec<u32> = g.signals.iter().filter(|(at, h)| *at > t0 && h.seq == wire::RESEND).map(|s| s.1.ack).collect();
    t.check(reqs.first() == Some(&missing), format!("it names the first missing sequence ({reqs:?}, missing {missing})"))?;
    t.check(reqs.len() == 1, format!("five packets after the gap within 50 ms: one request ({})", reqs.len()))?;
    let n0 = l.games[0].lobbies().len();
    sleep_ms(200);
    l.pump();
    t.check(l.games[0].lobbies().len() == n0, "packets after a gap are dropped (go-back-N), not forwarded")?;
    // Fill the gap, then resend what the relay dropped.
    let g = &mut l.games[1];
    let resume = g.next_seq;
    g.next_seq = missing;
    g.lobby(&[0x10]);
    g.next_seq = resume - 5;
    for b in [0x11, 0x12, 0x13, 0x14, 0x15] {
        g.lobby(&[b]);
    }
    // A copy of an accepted sequence: an old one, ignored.
    g.raw_send(&wire::reliable(missing + 1, wire::SEQ_MAX, &[Entry::new(wire::K_LOBBY, vec![0x11])]));
    let tail = vec![vec![0x10], vec![0x11], vec![0x12], vec![0x13], vec![0x14], vec![0x15]];
    t.check(l.wait(3000, |l| l.games[0].lobbies().len() >= n0 + 6), "after the gap is filled the rest is accepted")?;
    sleep_ms(200);
    l.pump();
    let got = l.games[0].lobbies();
    t.check(got.len() == n0 + 6 && got[n0..] == tail[..], "each exactly once, in order; a repeated sequence is ignored")?;
    Ok(())
}

pub fn reliable(t: &mut T, exe: &Exe) -> R {
    // Without the copy every round brings (checks/loss.rs has those): only resends repeat a packet.
    let mut l = Lobby::open(t, exe, 4, 2, 0, &[("NHL_DEDICATED_DUPLICATE", "0".to_string())])?;
    l.start()?;
    l.play(1500, &[0, 1]);
    t.check(l.games[0].duplicates == 0 && l.games[1].duplicates == 0, format!("acknowledging games get no duplicates ({}, {})", l.games[0].duplicates, l.games[1].duplicates))?;
    // Keepalive: a quiet connection gets a Sync every ~500 ms, its echo reflecting ours.
    l.games[0].keepalive(12345);
    let held = Instant::now();
    l.games[0].keep_raw = true;
    let t0 = Instant::now();
    // No syncs of ours, which would move the echo on: header-only packets carry our acks (with
    // packets unacknowledged the relay keeps resending and never idles into a keepalive).
    let g0 = &mut l.games[0];
    let ok = until(2000, || {
        g0.pump();
        g0.raw_send(&wire::head(0, g0.next_seq, g0.ack()));
        g0.got.iter().any(|g| g.at > t0 && g.entry.kind == wire::K_SYNC && g.entry.sync.is_some())
    });
    t.check(ok, "the relay sends Sync sub-packets (keepalive or sync ping)")?;
    let s = l.games[0].got.iter().find(|g| g.at > t0 && g.entry.kind == wire::K_SYNC).unwrap();
    let block = s.entry.sync.unwrap();
    t.check(block[11] == 12 && s.entry.body.is_empty(), "a Sync is an empty body with a 12-byte block whose last byte is 12")?;
    // A ping sent just before ours was read reflects an older echo; one after it reflects ours.
    let held_ms = held.elapsed().as_millis() as u32 + 600;
    let reflects = |g: &crate::client::Got| g.entry.sync.map(|b| u32::from_be_bytes(b[0..4].try_into().unwrap()));
    let ours = l.games[0].got.iter().filter(|g| g.at > t0).filter_map(reflects).any(|r| (12345..12345 + held_ms).contains(&r));
    t.check(ours, "its reflected timestamp is our last sync's plus the time held")?;

    // Not acked: resent (the oldest after ~300 ms, in bursts of at most 24).
    let oldest = l.games[0].expected;
    l.games[0].acks = false;
    l.games[0].raw.clear();
    l.play(3000, &[0, 1]);
    let after: Vec<u32> = l.games[0].raw.iter().filter_map(|(_, d)| wire::Header::parse(d)).filter(|h| h.is_reliable()).map(|h| h.seq).collect();
    let mut seen = std::collections::HashSet::new();
    let repeats = after.iter().filter(|s| !seen.insert(**s)).count();
    t.check(repeats > 0, format!("unacknowledged packets are resent ({repeats} repeats)"))?;
    // A ResendRequest past the last overdue burst (bursts start at the oldest unacknowledged,
    // and a request one covers waits): a burst of exactly 24 from the sequence asked.
    let g = &mut l.games[0];
    let from = oldest + 30;
    t.check(from + 30 < g.expected, format!("enough unacknowledged packets for a full burst ({} from {oldest})", g.expected))?;
    g.raw.clear();
    g.raw_send(&wire::signal(wire::RESEND, from));
    until(300, || { g.pump(); false });
    let burst: Vec<u32> = g.raw.iter().filter_map(|(_, d)| wire::Header::parse(d)).filter(|h| h.is_reliable() && (from..from + 30).contains(&h.seq)).map(|h| h.seq).collect();
    t.check(burst.first() == Some(&from), format!("a ResendRequest is answered from the sequence asked ({:?})", burst.first()))?;
    t.check(burst == (from..from + 24).collect::<Vec<_>>(), format!("with that and the 23 after it, in order, once ({} packets)", burst.len()))?;
    // After a resend each new packet goes out with a copy of the one before it (while unacked).
    g.raw.clear();
    l.play(700, &[0, 1]);
    let seqs: Vec<u32> = l.games[0].raw.iter().filter_map(|(_, d)| wire::Header::parse(d)).filter(|h| h.is_reliable()).map(|h| h.seq).collect();
    let mut seen = std::collections::HashSet::new();
    let (mut new, mut paired) = (0, 0);
    for (i, s) in seqs.iter().enumerate() {
        if seen.insert(*s) {
            new += 1;
            if i > 0 && seqs[i - 1] + 1 == *s {
                paired += 1;
            }
        }
    }
    t.check(paired * 10 >= new * 8, format!("after a resend new packets come right behind a copy of the one before ({paired} of {new})"))?;
    Ok(())
}

pub fn rounds(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 4, 3, 0, &[])?;
    l.start()?;
    for g in &mut l.games {
        g.got.clear();
    }
    // One tick: 0 sends a Guaranteed input, 1 two Supersedable (folded), 2 nothing.
    l.games[0].input(GUARANTEED, &[0xA0, 0xA1]);
    l.games[1].bundle(&[Entry::input(SUPERSEDABLE, &[0xB2]), Entry::input(SUPERSEDABLE, &[0xB1])]);
    t.check(l.wait(2000, |l| l.games.iter().all(|g| !g.rounds().is_empty())), "everyone gets a round")?;
    let r0 = l.games[0].rounds()[0].clone();
    let r1 = l.games[1].rounds()[0].clone();
    let r2 = l.games[2].rounds()[0].clone();
    t.check(r2.entries == vec![(GUARANTEED, vec![0xA0, 0xA1]), (SUPERSEDABLE, vec![0xB2])], format!("slot 2 gets slots 0 and 1 in slot order, 1's newer input in place of the folded one ({:?})", r2.entries))?;
    t.check(r0.entries == vec![(SUPERSEDABLE, vec![0xB2]), (EMPTY, vec![])], format!("a player with nothing queued is an Empty entry ({:?})", r0.entries))?;
    t.check(r1.entries[0] == (GUARANTEED, vec![0xA0, 0xA1]), "players never get their own input")?;
    t.check(r0.consumed == 1 && r1.consumed == 2 && r2.consumed == 0, format!("consumed counts: 1, 2 (a fold counts both), 0 ({}, {}, {})", r0.consumed, r1.consumed, r2.consumed))?;
    let rv = l.games[0].rv;
    t.check(r0.rv == rv && r2.rv == rv, "rounds carry the roster version")?;
    // With no input at all: three all-Empty rounds, then nothing.
    sleep_ms(400);
    l.pump();
    let all = l.games[2].rounds();
    let empties = all.iter().skip(1).filter(|r| r.entries.iter().all(|e| e.0 == EMPTY)).count();
    t.check(all.len() == 4 && empties == 3, format!("after the last input three Empty rounds, then sending pauses ({} rounds)", all.len()))?;
    // A Guaranteed tail is never replaced: [Supersedable (newest), Guaranteed] are two rounds.
    for g in &mut l.games {
        g.got.clear();
    }
    l.games[0].bundle(&[Entry::input(SUPERSEDABLE, &[0xC2]), Entry::input(GUARANTEED, &[0xC1])]);
    t.check(l.wait(2000, |l| l.games[1].rounds().iter().filter(|r| r.entries[0].0 != EMPTY).count() >= 2), "an input after a Guaranteed one waits for the next round")?;
    let firsts: Vec<_> = l.games[1].rounds().iter().map(|r| r.entries[0].clone()).filter(|e| e.0 != EMPTY).collect();
    t.check(firsts == vec![(GUARANTEED, vec![0xC1]), (SUPERSEDABLE, vec![0xC2])], format!("in order ({firsts:?})"))?;
    Ok(())
}

pub fn catch_up(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 4, 2, 0, &[])?;
    l.start()?;
    for g in &mut l.games {
        g.got.clear();
    }
    // 12 Guaranteed inputs at once (one bundle): over the backlog of 4, so extra rounds follow
    // each tick until it is down to 4; nothing skipped or folded.
    let entries: Vec<Entry> = (0..12u8).rev().map(|i| Entry::input(GUARANTEED, &[0xD0 + i])).collect();
    l.games[0].bundle(&entries);
    t.check(l.wait(3000, |l| l.games[1].rounds().iter().filter(|r| r.entries[0].0 == GUARANTEED).count() >= 12), "all 12 reach the other player")?;
    let rounds = l.games[1].rounds();
    let got: Vec<u8> = rounds.iter().filter(|r| r.entries[0].0 == GUARANTEED).map(|r| r.entries[0].1[0]).collect();
    t.check(got == (0..12u8).map(|i| 0xD0 + i).collect::<Vec<_>>(), "in order, none skipped")?;
    let times: Vec<Instant> = l.games[1].of_kind(wire::K_COMBINED).map(|g| g.at).collect();
    let pairs = times.windows(2).filter(|w| w[1] - w[0] < Duration::from_millis(8)).count();
    t.check(pairs >= 3, format!("catch-up rounds go out right behind their tick ({pairs} back-to-back pairs)"))?;
    let consumed: u32 = l.games[0].rounds().iter().map(|r| r.consumed as u32).sum();
    t.check(consumed == 12, format!("the sender's consumed counts add up to 12 ({consumed})"))?;
    Ok(())
}

pub fn head_to_head(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 2, 2, 0, &[])?;
    l.start()?;
    l.play(500, &[0, 1]);
    l.games[1].leave();
    t.check(l.relay.expect(Duration::from_secs(5), |e| e == r#"{"ev":"player_leaving","slot":1}"#).is_some(), "the leave answers player_leaving")?;
    sleep_ms(100);
    l.pump();
    let n = l.games[0].got.len();
    let rosters = l.games[0].rosters.len();
    l.play(1000, &[0]);
    let later = l.games[0].got[n..].iter().filter(|g| g.entry.kind == wire::K_COMBINED || g.entry.kind == wire::K_ROSTER).count();
    t.check(later == 0 && l.games[0].rosters.len() == rosters, format!("a head-to-head match one player left gets no more rounds or rosters ({later})"))?;
    // A full relay refuses more reservations.
    l.relay.cmd(r#"{"cmd":"join","id":9,"slot":1,"ip":"127.0.0.9"}"#);
    t.check(l.relay.expect(Duration::from_secs(5), |e| e.contains("join_result")).as_deref() == Some(r#"{"ev":"join_result","id":9,"ok":true}"#), "a reservation with a free slot is taken")?;
    let mut f = Lobby::open(t, exe, 1, 1, 0, &[])?;
    f.relay.cmd(r#"{"cmd":"join","id":9,"slot":0,"ip":"127.0.0.9"}"#);
    t.check(f.relay.expect(Duration::from_secs(5), |e| e.contains("join_result")).as_deref() == Some(r#"{"ev":"join_result","id":9,"ok":false}"#), "a full relay answers ok false")?;
    Ok(())
}

/// Garbage of every shape, from a stranger and from a player: dropped, nothing breaks.
pub fn malformed(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 4, 2, 0, &[])?;
    l.start()?;
    let stranger = Game::new(addr(9), l.server(), 77);
    let mut bad: Vec<(&str, Vec<u8>)> = vec![("empty", vec![]), ("3 bytes", vec![1, 2, 3]), ("7 bytes", vec![0; 7])];
    let h = |extra: u8, seq: u32| wire::head(extra, seq, wire::SEQ_MAX);
    bad.push(("an unknown kind", [h(0, 300), vec![0x55]].concat()));
    bad.push(("inbound CombinedInputs", [h(0, 300), vec![1, 2, 0x04]].concat()));
    bad.push(("inbound RosterUpdate", [h(0, 300), vec![0, 0, 0, 0, 1, 0x0B]].concat()));
    bad.push(("15 extra entries, 3 bytes", [h(15, 300), vec![3, 3, 3]].concat()));
    bad.push(("a trailing size past the body", [h(1, 300), vec![9, 0x09, 200]].concat()));
    bad.push(("a 2-byte size past the body", [h(1, 300), vec![0x03, 0xFF, 0xFF]].concat()));
    bad.push(("a sync flag on a 5-byte entry", [h(0, 300), vec![1, 2, 3, 4, 0x43]].concat()));
    bad.push(("a 1-byte Readiness", [h(0, 300), vec![1, 0x09]].concat()));
    bad.push(("a Sync with a body", [h(0, 300), vec![1, 2, 0x00]].concat()));
    bad.push(("an input with no body", [h(0, 300), vec![0x03]].concat()));
    bad.push(("signal sequence 5..255", [h(0, 77), vec![1, 0x03]].concat()));
    let mut x = 0x1234_5678u32;
    let mut noise = |n: usize| -> Vec<u8> {
        (0..n).map(|_| { x ^= x << 13; x ^= x >> 17; x ^= x << 5; x as u8 }).collect()
    };
    bad.push(("1400 random bytes", noise(1400)));
    bad.push(("60000 random bytes", noise(60000)));
    for _ in 0..200 {
        let n = (noise(1)[0] as usize) % 64;
        bad.push(("short random", noise(n)));
    }
    for (_, d) in &bad {
        stranger.raw_send(d);
        l.games[0].raw_send(d);
    }
    let n = l.games[1].rounds().len();
    l.play(1500, &[0, 1]);
    t.check(l.relay.child.try_wait().ok().flatten().is_none(), format!("the relay runs on after {} malformed datagrams from a stranger and a player", bad.len() * 2))?;
    t.check(l.games[1].rounds().len() > n + 20 && !l.games[0].disconnected, "rounds go on and the player who sent them is not dropped")?;
    let mask = l.games[1].mask;
    t.check(mask == 0b11, "the roster is unchanged")?;
    sleep_ms(5200);
    l.play(300, &[0, 1]);
    let counted = l.relay.log_has("undecodable datagrams");
    t.check(counted, "undecodable datagrams are counted in the log (NETSTATS)")?;
    t.check(!l.relay.log().iter().any(|line| line.contains("7F-") || line.contains("Data:")), "and never hex-dumped")?;
    Ok(())
}

/// Inputs the games' CombinedInputs framing cannot carry (the 2026-11-23 review found the relay
/// forwarded any size): the current code kicks the sender before the input is queued.
pub fn bad_inputs(t: &mut T, exe: &Exe) -> R {
    for (what, kind, len, kicked) in [
        ("a 252-byte input", GUARANTEED, 252usize, false),
        ("kind 9 (Guaranteed with bit 8)", 9u8, 4, false),
        ("a 253-byte input", GUARANTEED, 253, true),
        ("a 1400-byte input", GUARANTEED, 1400, true),
        ("kind 0", 0, 4, true),
        ("kind 5", 5, 4, true),
        ("kind 16", 16, 4, true),
    ] {
        let mut l = Lobby::open(t, exe, 4, 3, 0, &[])?;
        l.start()?;
        for g in &mut l.games {
            g.got.clear();
        }
        let payload: Vec<u8> = (0..len).map(|i| i as u8).collect();
        l.games[0].input(kind, &payload);
        if kicked {
            t.check(l.wait(3000, |l| l.games[0].disconnected), format!("{what}: its sender gets a Disconnect"))?;
            t.check(l.wait(3000, |l| l.games[1].mask == 0b110 && l.games[2].mask == 0b110), format!("{what}: the others get a roster without it"))?;
            t.check(l.relay.expect(Duration::from_secs(3), |e| e == r#"{"ev":"player_leaving","slot":0}"#).is_some(), format!("{what}: player_leaving slot 0"))?;
            t.check(l.games[1].rounds().iter().all(|r| r.entries.iter().all(|e| e.1 != payload)), format!("{what}: never forwarded"))?;
            t.check(l.relay.log_has("LAGKICK") && l.relay.log_has("bad input"), format!("{what}: logged as LAGKICK ... bad input"))?;
        } else {
            t.check(l.wait(3000, |l| l.games[1].rounds().iter().any(|r| r.entries[0].1 == payload)), format!("{what} is forwarded intact"))?;
            let r = l.games[1].rounds().into_iter().find(|r| r.entries[0].1 == payload).unwrap();
            t.check(r.entries[0].0 == kind && !l.games[0].disconnected, format!("{what}: kind {kind} in its nibble, sender kept"))?;
        }
    }
    // A queue no stall explains: 1100 Guaranteed inputs at once (bundles of 16).
    let mut l = Lobby::open(t, exe, 4, 2, 0, &[])?;
    l.start()?;
    for chunk in 0..69u32 {
        let entries: Vec<Entry> = (0..16u32).map(|i| Entry::input(GUARANTEED, &(chunk * 16 + i).to_be_bytes())).collect();
        l.games[0].bundle(&entries);
    }
    t.check(l.wait(3000, |l| l.games[0].disconnected), "1100 queued inputs: kicked (cap 1024)")?;
    Ok(())
}

/// A lobby message's fragments as the game sends them: a 12-byte header ('osdk', the stream's kind,
/// the whole message's size, big-endian) and up to 200 bytes of it each (2026-12-19 rig tick log).
fn osdk_fragments(kind: &[u8; 4], tag: u8, size: usize) -> Vec<Vec<u8>> {
    let body: Vec<u8> = (0..size).map(|i| tag ^ i as u8).collect();
    body.chunks(200)
        .map(|c| [b"osdk".as_slice(), kind, &(size as u32).to_be_bytes(), c].concat())
        .collect()
}

/// The game rebuilds lobby messages in arrival order with no sender field, so two senders'
/// fragments must reach the others one whole message at a time (prod 2026-12-19: interleaved
/// CreatedPlayer records lost a human's pro on most copies, and the match split at puck drop).
pub fn lobby_messages(t: &mut T, exe: &Exe) -> R {
    let mut l = Lobby::open(t, exe, 4, 3, 0, &[])?;
    let a = osdk_fragments(b"osdk", 0x11, 653);
    let b = osdk_fragments(b"osdk", 0x22, 653);
    for i in 0..a.len() {
        l.games[1].lobby(&a[i]);
        l.games[2].lobby(&b[i]);
        sleep_ms(5);
    }
    t.check(l.wait(3000, |l| l.games[0].lobbies().len() >= a.len() + b.len()), "every fragment of both messages reaches the third player")?;
    let got = l.games[0].lobbies();
    let whole = (got[..a.len()] == a[..] && got[a.len()..] == b[..]) || (got[..b.len()] == b[..] && got[b.len()..] == a[..]);
    t.check(whole, format!("each sender's message arrives whole, in its own order (first bytes after the header: {:?})",
        got.iter().map(|f| f.get(12).copied().unwrap_or(0)).collect::<Vec<_>>()))?;
    // A message that ends on a full fragment (400 bytes) is closed by its size, not held for the stall limit.
    let c = osdk_fragments(b"brcs", 0x33, 400);
    let before = l.games[0].lobbies().len();
    l.games[1].lobby(&c[0]);
    l.games[1].lobby(&c[1]);
    sleep_ms(30);
    l.games[2].lobby(&[0x44]);
    let t0 = Instant::now();
    t.check(l.wait(3000, |l| l.games[0].lobbies().len() >= before + 3), "a fragment without a header follows a message that ended on a full fragment")?;
    t.check(t0.elapsed() < Duration::from_millis(300), format!("and is not held for the stall limit ({} ms)", t0.elapsed().as_millis()))?;
    Ok(())
}
