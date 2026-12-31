//! Joining an Online Team Play match in progress, from Blaze's side (documentation/online/mid-match-join.md):
//! lobbies of up to 12 scripted players, with this harness as the game's node, so joins, leaves and
//! rejoins come in any order without a game copy. A whole run takes seconds.

use std::io::{BufRead, BufReader, Write};
use std::net::{SocketAddr, TcpStream};
use std::path::Path;
use std::sync::{mpsc, Arc, Mutex};
use std::time::{Duration, Instant};

use blaze_proto::tdf::{Map, ObjectType, Struct, Value, T_INT, T_STRING};
use rinkside_node::auth::{self, Channel, FROM_BLAZE, FROM_NODE};
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::client::{self, map_strings, Client};
use crate::conformance::Report;
use crate::fakematch::FakeMatch;
use crate::gameservers::{attrs, e, game_id, has, leave, roster, sign, until};
use crate::proto::*;

const S: Duration = Duration::from_secs(1);
const KEY: &str = "1111111111111111111111111111111111111111111111111111111111111111";
const CHAT: u32 = 0x6368_6174; // 'chat'
const FORFEIT: u32 = 0x6672_6674; // 'frft'
const SEATS: [&str; 12] = ["H:C", "H:RW", "H:LW", "H:RD", "H:LD", "H:G", "A:C", "A:RW", "A:LW", "A:RD", "A:LD", "A:G"];

/// This harness as a game host: it answers every command and keeps what Blaze told it.
struct Node {
    out: mpsc::Sender<String>,
    told: Arc<Mutex<Vec<Json>>>,
}

impl Node {
    fn connect(link: SocketAddr) -> Result<Node, String> {
        let s = TcpStream::connect_timeout(&link, 5 * S).map_err(e)?;
        let mut r = BufReader::new(s.try_clone().map_err(e)?);
        let mut w = s;
        let mut line = String::new();
        r.read_line(&mut line).map_err(e)?;
        let theirs = serde_json::from_str::<Json>(&line).map_err(e)?["nonce"].as_str().and_then(auth::unhex).ok_or("no nonce")?;
        let mine = auth::nonce();
        let session = auth::session_key(&auth::unhex(KEY).unwrap(), &theirs, &mine);
        let (mut tx, mut rx) = (Channel::new(session, FROM_NODE), Channel::new(session, FROM_BLAZE));
        let hello = json!({"t": "hello", "node": "node_1", "nonce": auth::hex(&mine), "site": "this", "ports_total": 8, "instances": []});
        w.write_all(tx.seal(&hello.to_string()).as_bytes()).map_err(e)?;
        let (out, frames) = mpsc::channel::<String>();
        std::thread::spawn(move || loop {
            let frame = match frames.recv_timeout(S) {
                Ok(f) => f,
                Err(mpsc::RecvTimeoutError::Timeout) => json!({"t": "heartbeat", "in_use": 0, "total": 8}).to_string(),
                Err(_) => return,
            };
            if w.write_all(tx.seal(&frame).as_bytes()).is_err() {
                return;
            }
        });
        let told = Arc::new(Mutex::new(Vec::new()));
        let (reply, list) = (out.clone(), told.clone());
        std::thread::spawn(move || {
            let mut line = Vec::new();
            while r.read_until(b'\n', &mut line).is_ok_and(|n| n > 0) {
                line.pop();
                let Ok(f) = rx.open(&line) else { return };
                line.clear();
                if f["t"] == "heartbeat" {
                    continue;
                }
                if let Some(id) = f["id"].as_i64() {
                    let _ = reply.send(json!({"t": "result", "id": id, "status": "ok", "host": "127.0.0.1", "port": 40000}).to_string());
                }
                list.lock().unwrap().push(f);
            }
        });
        Ok(Node { out, told })
    }

    fn say(&self, uuid: &str, mut f: Json) {
        f["uuid"] = json!(uuid);
        let _ = self.out.send(f.to_string());
    }

    /// The first command `t` for which `field` is `value`, taken off the list.
    fn heard(&self, t: &str, field: &str, value: Json) -> bool {
        until(5 * S, || {
            let mut told = self.told.lock().unwrap();
            let at = told.iter().position(|f| f["t"] == t && f[field] == value);
            at.map(|i| told.remove(i)).is_some()
        })
    }
}

/// A match in play, its humans' seats as the games' lineups would show them.
struct Match<'a> {
    node: &'a Node,
    gid: i128,
    uuid: String,
    seats: Vec<(String, &'static str)>,
}

impl Match<'_> {
    /// The faceoff's lineup, as a player's game sends it.
    fn lineup(&self) {
        let text: Vec<String> = self.seats.iter().map(|(n, s)| {
            let i = SEATS.iter().position(|x| x == s).unwrap();
            format!("{}:{}:{n}", i / 6, i % 6)
        }).collect();
        self.node.say(&self.uuid, json!({"t": "lineup", "text": text.join(",")}));
    }

    /// The player's game quits: Blaze hears it from the game, then from the relay.
    fn quit(&mut self, c: &mut Client) -> Result<(), String> {
        leave(c, self.gid)?;
        self.seats.retain(|(n, _)| *n != c.name);
        self.lineup();
        Ok(())
    }

    /// `c` asks for the seat. The setup its game is given, or the refusal.
    fn ask(&self, c: &mut Client, seat: &str) -> Result<Result<Struct, u32>, String> {
        c.notes.clear();
        let r = c.call("GameManager.joinGame", &Struct::new().with("GID", self.gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[("RSSEAT", seat)]))).map_err(e)?;
        if r.error != 0 {
            return Ok(Err(r.error));
        }
        c.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == self.gid).map(Ok).ok_or("no NotifyGameSetup".into())
    }

    /// The joiner's game loads, plays live and takes the seat at a faceoff, in this relay slot.
    /// True when it never heard that it left.
    fn enter(&mut self, c: &mut Client, seat: &'static str, slot: u8) -> Result<bool, String> {
        c.call("GameManager.updateMeshConnection", &Struct::new().with("GID", self.gid).with("TARG", client::structs(vec![
            Struct::new().with("PID", 123).with("STAT", 2u8)]))).map_err(e)?;
        let name = format!("@{}", c.name);
        self.node.say(&self.uuid, json!({"t": "observer_loaded", "name": name}));
        if !self.node.heard("promote", "name", json!(name)) {
            return Err(format!("{name}: the relay was not asked to place it"));
        }
        self.node.say(&self.uuid, json!({"t": "joined", "name": name, "slot": slot}));
        self.seats.push((c.name.clone(), seat));
        self.lineup();
        let own = c.id as i128;
        Ok(c.wait_note("GameManager.NotifyPlayerRemoved", S / 2, |n| n.int("PID") == Some(own)).is_none())
    }
}

fn line(c: &mut Client, kind: u32, text: &str) -> Result<(), String> {
    let m = Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
        .with("FLAG", 0u32).with("TYPE", kind).with("TIDS", client::ints(&[]))
        .with("TTYP", Value::ObjectType(ObjectType { component: 4, ty: 1 }));
    c.call("MessagingComponent.sendMessage", &m).map(drop).map_err(e)
}

fn hears(c: &mut Client, prefix: &str) -> bool {
    c.wait_note("MessagingComponent.NotifyMessage", 3 * S, |n| {
        n.strukt("PYLD").is_some_and(|p| map_strings(p, "ATTR").iter().any(|(_, v)| v.starts_with(prefix)))
    }).is_some()
}

/// `count` players in a Team Play lobby with Club Rules on, its match just begun, each in their seat.
fn start<'a>(blaze: &Blaze, node: &'a Node, tag: &str, count: usize, xuid: u64) -> Result<(Match<'a>, Vec<Client>), String> {
    start_with(blaze, node, tag, count, xuid, &[])
}

/// ... with `more` among the lobby's settings.
fn start_with<'a>(blaze: &Blaze, node: &'a Node, tag: &str, count: usize, xuid: u64, more: &[(&str, &str)]) -> Result<(Match<'a>, Vec<Client>), String> {
    let mut players = Vec::new();
    for i in 0..count {
        players.push(sign(blaze.core, &format!("{tag}_{i}"), xuid + i as u64)?);
    }
    let settings = if more.iter().any(|(k, _)| *k == "MudCompetitionId") { 4u32 } else { 15 };
    let mut req = Struct::new();
    for (t, v) in client::create_game("3", 12).with("GSET", settings).fields {
        req.fields.push((t, if t == blaze_proto::tdf::tag("ATTR") {
            client::str_map(&[&[("ClubRules", "1"), ("OSDK_gameMode", "3"), ("OSDK_rosterVersion", "harness")], more].concat())
        } else { v }));
    }
    let r = players[0].call("GameManager.resetDedicatedServer", &req).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let setup = players[0].wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("no NotifyGameSetup")?;
    let uuid = setup.strukt("GAME").and_then(|g| g.str("UUID")).ok_or("no UUID")?.to_string();
    for p in &mut players[1..] {
        let r = p.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[]))).map_err(e)?;
        if r.error != 0 {
            return Err(format!("{} joining the lobby: {}", p.name, error_name(r.error)));
        }
    }
    players[0].call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    // Home and away in turn, so both sides have humans in a small lobby too.
    let seats = players.iter().enumerate().map(|(i, p)| (p.name.clone(), SEATS[i % 2 * 6 + i / 2])).collect();
    let m = Match { node, gid, uuid, seats };
    m.lineup();
    // It comes by the node's link, a Join by the player's: no seat is free before it is in.
    std::thread::sleep(Duration::from_millis(300));
    Ok((m, players))
}

pub fn only(exe: &Path, out: &Path) -> Json {
    let report = Report::default();
    let started = Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    report.section("mid-match", || run(&report, exe, out, &fake));
    crate::conformance::finish(report, started, json!({}))
}

fn run(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch) -> Result<(), String> {
    let dir = out.join("blaze");
    std::fs::create_dir_all(&dir).map_err(e)?;
    let keys = dir.join("node-keys.txt");
    std::fs::write(&keys, format!("node_1 {KEY}\n")).map_err(e)?;
    let extra = vec!["ObserverKey: harness-observer-key".into(), "Telemetry: false".into(), "MidMatchJoins: true".into(),
        "ProviderLink: NodeLink".into(), format!("NodeKeysFile: '{}'", keys.display())];
    let blaze = Blaze::start(exe, &dir, &Settings { redirector: false, match_server: Some(fake.addr), extra, local_provider: None, db: None })
        .map_err(e)?;
    let node = Node::connect(blaze.node_link)?;
    full_lobby(report, &blaze, &node, fake)?;
    starters_gone(report, &blaze, &node)?;
    walkovers(report, &blaze, &node)?;
    together(report, &blaze, &node)?;
    small_lobby(report, &blaze, &node)?;
    host_choice(report, &blaze, &node)?;
    watching(report, &blaze, &node)
}

/// Twelve players: one leaves and comes back, again and again, then another takes the seat.
fn full_lobby(report: &Report, blaze: &Blaze, node: &Node, fake: &FakeMatch) -> Result<(), String> {
    let (mut m, mut p) = start(blaze, node, "user_f", 12, 7000)?;
    let mut late = sign(blaze.core, "user_late", 7050)?;
    let r = m.ask(&mut late, "H:LW")?;
    report.check("12 players: a 13th is refused", r.is_err(), format!("{:?}", r.err().map(error_name)));
    let seat = m.seats[5].1;
    let own = p[5].id as i128;
    for round in 1..=3 {
        m.quit(&mut p[5])?;
        let setup = m.ask(&mut p[5], seat)?;
        let Ok(setup) = setup else {
            report.check(&format!("12 players: one who left comes back ({round})"), false, format!("{:?}", setup.err().map(error_name)));
            return Ok(());
        };
        let entries = roster(&setup);
        let last = entries.last().cloned().unwrap_or_default();
        // Themself is the entry their game plays as; the one who left before is someone else to it.
        report.check(&format!("12 players: one who left comes back ({round}): themself once in the setup, past the last slot"),
            entries.len() == 13 && entries.iter().filter(|x| x.int("PID") == Some(own)).count() == 1
                && last.int("PID") == Some(own) && last.int("SID") == Some(12) && has(&attrs(&setup), "RSSEAT", seat),
            format!("{} entries, last slot {:?}", entries.len(), last.int("SID")));
        let kept = m.enter(&mut p[5], seat, 5)?;
        report.check(&format!("12 players: one who left comes back ({round}): never told that they left"), kept, "");
    }
    // A leaver's seat is another's.
    m.quit(&mut p[5])?;
    let r = m.ask(&mut late, seat)?;
    let kept = r.is_ok() && m.enter(&mut late, seat, 5)?;
    report.check("12 players: another player takes a leaver's seat", kept, "");
    // The lobby lists get everyone's side and position, a joiner's too, and nothing of one who left.
    let want: serde_json::Map<String, Json> = m.seats.iter().map(|(n, s)| {
        let (team, position) = s.split_once(':').unwrap();
        (n.clone(), json!({"side": if team == "H" { "home" } else { "away" }, "position": position}))
    }).collect();
    let listed = fake.wait("/api/server/presence", 10 * S, |c| c.body["games"].as_array().is_some_and(|g| g.iter()
        .any(|x| x["id"] == m.gid.to_string() && x["seats"] == Json::Object(want.clone()))));
    report.check("12 players: the match server is told who plays where", want.len() == 12 && listed.is_some(), "");
    let r = m.ask(&mut p[5], seat)?;
    report.check("12 players: the leaver finds the match full again", r.is_err(), "");
    // Chat, both ways, and not to one who only waits.
    line(&mut late, CHAT, "from the joiner")?;
    let out = hears(&mut p[0], "from the joiner");
    std::thread::sleep(S);
    line(&mut p[0], CHAT, "from a starter")?;
    report.check("a joiner's chat reaches the players, and theirs the joiner", out && hears(&mut late, "from a starter"), format!("out {out}"));
    // A forfeit vote needs the joiner's word. Sides as each game reports them.
    for (i, c) in p.iter_mut().enumerate().filter(|(i, _)| *i != 5) {
        line(c, FORFEIT, &format!("side\t{}", i % 2))?;
    }
    line(&mut late, FORFEIT, "side\t1")?;
    line(&mut p[1], FORFEIT, "start\t0\t5\t3")?;
    let asked = hears(&mut late, "vote\t");
    line(&mut late, FORFEIT, "no")?;
    report.check("a joiner votes on a forfeit", asked && hears(&mut p[1], "failed\tsomeone voted no"), format!("asked {asked}"));
    for c in &mut p {
        let _ = leave(c, m.gid);
    }
    leave(&mut late, m.gid)?;
    Ok(())
}

/// Both who started leave while two who came in play on: the match is theirs, until the last one goes.
fn starters_gone(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    let (mut m, mut p) = start(blaze, node, "user_s", 2, 7100)?;
    let (mut a, mut b) = (sign(blaze.core, "user_a", 7150)?, sign(blaze.core, "user_b", 7151)?);
    m.ask(&mut a, "H:LW")?.map_err(error_name)?;
    m.enter(&mut a, "H:LW", 2)?;
    m.ask(&mut b, "A:LW")?.map_err(error_name)?;
    m.enter(&mut b, "A:LW", 3)?;
    let gid = m.gid;
    for c in &mut p {
        m.quit(c)?;
    }
    let ended = a.wait_note("GameManager.NotifyGameRemoved", 2 * S, |n| n.int("GID") == Some(gid)).is_some();
    report.check("both starters leave: the match goes on for those who came in", !ended, "");
    let back = m.ask(&mut p[0], "H:C")?;
    let kept = back.is_ok() && m.enter(&mut p[0], "H:C", 4)?;
    report.check("a starter comes back to a match only joiners are in", kept, "");
    for c in [&mut p[0], &mut a] {
        m.quit(c)?;
    }
    let ended = b.wait_note("GameManager.NotifyGameRemoved", S, |n| n.int("GID") == Some(gid)).is_some();
    m.quit(&mut b)?;
    let destroyed = node.heard("destroy", "uuid", json!(m.uuid));
    report.check("the last player leaves: the match and its relay end", !ended && destroyed, format!("early {ended} destroyed {destroyed}"));
    Ok(())
}

/// Spectate as the lists send it: the website's Watch, which needs no free position.
fn watch(c: &mut Client, gid: i128) -> Result<Result<Struct, u32>, String> {
    c.notes.clear();
    let r = c.call("GameManager.joinGame", &Struct::new().with("GID", 0u32).with("GVER", PROTOCOL).with("JMET", 4u8)
        .with("USER", Struct::new().with("EXID", (0x5253_5750u64 << 32) | gid as u64))).map_err(e)?;
    if r.error != 0 {
        return Ok(Err(r.error));
    }
    c.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == gid).map(Ok).ok_or("no NotifyGameSetup".into())
}

/// Matches with every slot held: a 12 player lobby watched by twice as many, and a Versus match.
fn watching(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    let (m, mut p) = start(blaze, node, "user_w", 12, 7700)?;
    let (mut watchers, mut right) = (Vec::new(), 0);
    for i in 0..24u64 {
        let mut w = sign(blaze.core, &format!("user_v{i}"), 7720 + i)?;
        let setup = watch(&mut w, m.gid)?;
        let entries = setup.as_ref().map(roster).unwrap_or_default();
        let last = entries.last().cloned().unwrap_or_default();
        right += usize::from(entries.len() == 13 && last.int("PID") == Some(w.id as i128) && last.int("SID") == Some(12));
        watchers.push(w);
    }
    report.check("a full 12 player match is watched by 24, each past the last slot", right == 24, format!("{right} of 24"));
    let said = p[11].wait_note("GameManager.NotifyGameAttribChange", 5 * S, |n| map_strings(n, "ATTR").iter().any(|(k, v)| k == "RSWCH" && v == "24"));
    report.check("the players hear that 24 watch", said.is_some(), "");
    let own = p[0].id as i128;
    for w in &mut watchers {
        leave(w, m.gid)?;
    }
    let ended = p[0].wait_note("GameManager.NotifyGameRemoved", S, |n| n.int("GID") == Some(m.gid)).is_some();
    let lost = p[0].wait_note("GameManager.NotifyPlayerRemoved", S / 2, |n| n.int("PID") != Some(own)).is_some();
    report.check("they all stop watching: the match hears nothing of it", !ended && !lost, format!("ended {ended} lost {lost}"));
    for c in &mut p {
        let _ = leave(c, m.gid);
    }

    let (mut h, mut g) = (sign(blaze.core, "user_vh", 7760)?, sign(blaze.core, "user_vg", 7761)?);
    let r = h.call("GameManager.resetDedicatedServer", &client::create_game("1", 2).with("GSET", 15u32)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    h.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("Versus: no NotifyGameSetup")?;
    let joined = g.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(e)?.error;
    h.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    let mut w = sign(blaze.core, "user_vw", 7762)?;
    let setup = watch(&mut w, gid)?;
    let mode = setup.as_ref().map(attrs).unwrap_or_default();
    let last = setup.as_ref().map(roster).unwrap_or_default().last().cloned().unwrap_or_default();
    report.check("a Versus match is watched, past its two slots", joined == 0 && has(&mode, "RSMODE", "versus") && last.int("SID") == Some(12),
        format!("{} {:?} slot {:?}", error_name(joined), setup.as_ref().err().map(|c| error_name(*c)), last.int("SID")));
    // The match's chat: a spectator reads it, and is heard in it under its own label.
    let line = |text: &str| Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
        .with("FLAG", 0u32).with("TYPE", 0x67636874u32).with("TIDS", client::ints(&[gid]))
        .with("TTYP", Value::ObjectType(ObjectType { component: 4, ty: 1 }));
    let heard = |c: &mut Client, text: &str, name: &str| c.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| n.str("NAME") == Some(name)
        && n.strukt("PYLD").map(|p| map_strings(p, "ATTR")).unwrap_or_default().iter().any(|(_, v)| v == text)).is_some();
    w.call("MessagingComponent.sendMessage", &line("from the stands")).map_err(e)?;
    let both = heard(&mut h, "from the stands", "(Spectator) user_vw") && heard(&mut g, "from the stands", "(Spectator) user_vw");
    h.call("MessagingComponent.sendMessage", &line("from the ice")).map_err(e)?;
    let reads = heard(&mut g, "from the ice", "user_vh") && heard(&mut w, "from the ice", "user_vh");
    report.check("a spectator reads the match's chat and writes in it as (Spectator)", both && reads, format!("heard {both}, reads {reads}"));
    // Nobody plays in it but its two players: not from the stands, not by asking for a position.
    let _ = leave(&mut w, gid);
    let mut asks = Vec::new();
    for seat in ["H:LW", "A:C"] {
        asks.push(w.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[("RSSEAT", seat)]))).map_err(e)?.error);
    }
    report.check("a Versus match gives nobody a position", asks.iter().all(|a| *a != 0), format!("{:?}", asks.iter().map(|a| error_name(*a)).collect::<Vec<_>>()));
    for c in [&mut w, &mut g, &mut h] {
        let _ = leave(c, gid);
    }

    // A friends' Versus match: a friend of a player in it (the match server says who is) watches it, nobody else.
    let (mut h, mut g) = (sign(blaze.core, "user_fh", 7770)?, sign(blaze.core, "user_fg", 7771)?);
    let r = h.call("GameManager.resetDedicatedServer", &client::create_game("1", 2).with("GSET", 4u32)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    h.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("friends' Versus: no NotifyGameSetup")?;
    g.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(e)?;
    h.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    let stranger = watch(&mut w, gid)?.is_ok();
    let let_in = crate::conformance::http("POST", &format!("{}/join-grant", blaze.api), Some("harness-observer-key"),
        Some(&json!({"player": "user_vw", "game": gid as u64, "password": "", "friend": true}).to_string()));
    let friend = watch(&mut w, gid)?;
    report.check("a friends' Versus match is watched by a friend, not by a stranger", !stranger && let_in == 200 && friend.is_ok(),
        format!("stranger {stranger}, let in {let_in}, friend {:?}", friend.err().map(error_name)));
    for c in [&mut w, &mut g, &mut h] {
        let _ = leave(c, gid);
    }

    // Players connected directly to each other: no game server has the match, so nobody can watch it.
    let mut h = sign(blaze.core, "user_ph", 7780)?;
    let r = h.call("GameManager.createGame", &client::create_game("1", 2)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    h.wait_note("GameManager.NotifyGameSetup", 10 * S, |n| game_id(n) == gid).ok_or("peer-hosted: no NotifyGameSetup")?;
    h.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    let r = watch(&mut w, gid)?;
    report.check("a match its players host is not watched", r.is_err(), format!("game {gid}, {:?}", r.err().map(error_name)));
    let _ = leave(&mut h, gid);

    // HUT and GM Connected are watched too, and give nobody from outside a position.
    for (what, more, id) in [("HUT", vec![("OSDK_gameMode", "6")], 7800),
        // As the game makes a league's: invite only.
        ("GM Connected", vec![("OSDK_gameMode", "1"), ("MudCompetitionId", "12")], 7820)] {
        let (m, mut p) = start_with(blaze, node, &format!("user_x{id}"), 2, id, &more)?;
        let r = watch(&mut w, m.gid)?;
        report.check(&format!("a {what} match is watched"), r.is_ok(), format!("{:?}", r.err().map(error_name)));
        let _ = leave(&mut w, m.gid);
        let r = w.call("GameManager.joinGame", &Struct::new().with("GID", m.gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[("RSSEAT", "H:LD")]))).map_err(e)?.error;
        report.check(&format!("a {what} match gives nobody a position"), r != 0, error_name(r));
        for c in p.iter_mut().chain([&mut w]) {
            let _ = leave(c, m.gid);
        }
    }
    Ok(())
}

/// Several at once: one seat for two, joins waiting while others leave.
fn together(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    let (mut m, mut p) = start(blaze, node, "user_t", 4, 7200)?;
    let (mut a, mut b) = (sign(blaze.core, "user_c", 7250)?, sign(blaze.core, "user_d", 7251)?);
    let first = m.ask(&mut a, "H:LD")?;
    let second = m.ask(&mut b, "H:LD")?;
    report.check("two ask for one seat: one gets it", first.is_ok() && second.as_ref().is_err_and(|c| *c == 917508),
        format!("{:?}", second.err().map(error_name)));
    let other = m.ask(&mut b, "A:LD")?;
    // The first leaves before it ever got in, and so does a starter.
    leave(&mut a, m.gid)?;
    m.quit(&mut p[3])?;
    let kept = other.is_ok() && m.enter(&mut b, "A:LD", 4)?;
    report.check("a waiting joiner gives up while a starter leaves: the next one gets in", kept, "");
    let again = m.ask(&mut a, "H:LD")?;
    let kept = again.is_ok() && m.enter(&mut a, "H:LD", 5)?;
    report.check("the one who gave up asks again and gets in", kept, "");
    // The relay loses a joiner's link: the seat opens, and they come back.
    node.say(&m.uuid, json!({"t": "player_leaving", "slot": 5}));
    m.seats.retain(|(n, _)| *n != a.name);
    m.lineup();
    leave(&mut a, m.gid)?;
    let again = m.ask(&mut a, "H:LD")?;
    let kept = again.is_ok() && m.enter(&mut a, "H:LD", 6)?;
    report.check("a joiner who lost the link comes back", kept, format!("{:?}", again.err().map(error_name)));
    for c in p.iter_mut().chain([&mut a, &mut b]) {
        let _ = leave(c, m.gid);
    }
    Ok(())
}

/// The only opponent leaves: a win for the player still there, but not in a club's practice.
fn walkovers(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    for (club, wins, id) in [("0", true, 7800), ("1", false, 7850)] {
        let (mut m, mut p) = start_with(blaze, node, &format!("user_k{club}"), 2, id, &[("ClubIDPractice", club)])?;
        m.quit(&mut p[1])?;
        let line = format!("game {}: all opponents left", m.gid);
        let won = until(S, || blaze.log().contains(&line));
        report.check(&format!("the only opponent leaves {}", if wins { "a match: a win" } else { "a club practice: no win" }), won == wins, format!("won {won}"));
        let _ = leave(&mut p[0], m.gid);
    }
    Ok(())
}

/// Two players, the match ends while a third is still loading into it.
fn small_lobby(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    let (m, mut p) = start(blaze, node, "user_e", 2, 7300)?;
    let mut a = sign(blaze.core, "user_g", 7350)?;
    m.ask(&mut a, "H:LW")?.map_err(error_name)?;
    for c in &mut p {
        leave(c, m.gid)?;
    }
    let gid = m.gid;
    let told = a.wait_note("GameManager.NotifyGameRemoved", 3 * S, |n| n.int("GID") == Some(gid)).is_some();
    report.check("the match ends while a joiner loads: the joiner hears it", told, "");
    let (m2, mut q) = start(blaze, node, "user_h", 2, 7400)?;
    let next = m2.ask(&mut a, "H:LW")?;
    report.check("and can join another match", next.is_ok(), format!("{:?}", next.err().map(error_name)));
    for c in q.iter_mut().chain([&mut a]) {
        let _ = leave(c, m2.gid);
    }
    Ok(())
}

/// Create Session's "Allow Mid-Game Joining": off, nobody comes in; on or absent (`start`), they do.
fn host_choice(report: &Report, blaze: &Blaze, node: &Node) -> Result<(), String> {
    for (setting, comes_in, id) in [("0", false, 7500), ("1", true, 7600)] {
        let (m, mut p) = start_with(blaze, node, &format!("user_i{setting}"), 2, id, &[("MidJoins", setting)])?;
        let mut a = sign(blaze.core, &format!("user_j{setting}"), id + 50)?;
        let r = m.ask(&mut a, "H:LW")?;
        report.check(&format!("the host set mid-game joining to {setting}: a joiner {}", if comes_in { "gets in" } else { "is refused" }),
            r.is_ok() == comes_in, format!("{:?}", r.err().map(error_name)));
        for c in p.iter_mut().chain([&mut a]) {
            let _ = leave(c, m.gid);
        }
    }
    Ok(())
}
