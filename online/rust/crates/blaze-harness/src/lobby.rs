//! Playgroups (EASHL's club lobby: its members, attributes, chat, a search that brings the group),
//! a lobby room's game list (getUserSetGameListSubscription), the menus' small components (news,
//! ticker, settings, seasonal play, ...) and the in-process provider's port alerts as telemetry.
//! Written against the C# server first.

use std::net::SocketAddr;
use std::path::Path;
use std::time::Duration;

use blaze_proto::tdf::{Map, ObjectId, ObjectType, Struct, Value, T_INT, T_STRING};

use crate::blaze::{Blaze, Settings};
use crate::client::{self, map_strings, Client};
use crate::conformance::Report;
use crate::fakematch::FakeMatch;
use crate::gameservers::free_ports;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);
const PLAYGROUPS_ERR_NOT_IN_GROUP: u32 = 65542;
const PLAYGROUPS_ERR_NOT_AUTHORIZED: u32 = 131078;
const PLAYGROUPS_ERR_GROUP_CLOSED: u32 = 393222;
const PLAYGROUPS_ERR_GROUP_NOT_FOUND: u32 = 327686;
const LEADER: i128 = 31;

fn e<E: std::fmt::Display>(x: E) -> String {
    x.to_string()
}

fn sign(core: SocketAddr, name: &str, xuid: u64) -> Result<Client, String> {
    let (c, steps) = client::sign_in(core, name, xuid).map_err(e)?;
    match steps.iter().find(|(_, r)| r.error != 0) {
        Some((step, r)) => Err(format!("{name}: {step} answered {}", error_name(r.error))),
        None => Ok(c),
    }
}

fn has(a: &[(String, String)], k: &str, v: &str) -> bool {
    a.iter().any(|(x, y)| x == k && y == v)
}

fn noted(c: &Client, name: &str) -> bool {
    c.notes.iter().any(|n| (n.component, n.command) == id(name))
}

fn pg(c: &mut Client, cmd: &str, body: Struct) -> Result<client::Reply, String> {
    c.call(&format!("PlaygroupsComponent.{cmd}"), &body).map_err(e)
}

fn chat(target: (u16, u16), id: i128, text: &str) -> Struct {
    Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
        .with("FLAG", 0u32).with("TYPE", 0x67636874u32).with("TIDS", client::ints(&[id]))
        .with("TTYP", Value::ObjectType(ObjectType { component: target.0, ty: target.1 }))
}

fn said(n: &Struct, text: &str) -> bool {
    n.strukt("PYLD").map(|p| map_strings(p, "ATTR")).unwrap_or_default().iter().any(|(_, v)| v == text)
}

/// A Team Play search (mode 3, up to 6) with its own roster version; `group`: the playgroup it is for.
fn team_search(roster: &str, group: Option<i128>) -> Struct {
    let s = Struct::new()
        .with("CRIT", Struct::new()
            .with("RLST", client::structs(vec![
                Struct::new().with("NAME", "OSDK_gameMode").with("THLD", "").with("VALU", client::strings(&["3"])),
                Struct::new().with("NAME", "OSDK_rosterVersion").with("THLD", "").with("VALU", client::strings(&[roster])),
            ]))
            .with("SIZE", Struct::new().with("PCAP", 6u16).with("PMIN", 2u16).with("THLD", "")))
        .with("GNAM", "").with("GSET", 2u32).with("GVER", PROTOCOL).with("PMAX", 6u16).with("NTOP", 0u8);
    match group {
        Some(g) => s.with("BTPL", Value::ObjectId(ObjectId { ty: ObjectType { component: 6, ty: 1 }, id: g as i64 })),
        None => s,
    }
}

fn game_id(n: &Struct) -> i128 {
    n.strukt("GAME").and_then(|g| g.int("GID")).unwrap_or(-1)
}

/// Server A's checks (database off or on, peer hosted, telemetry on).
pub fn run(report: &Report, core: SocketAddr, fake: &FakeMatch) {
    report.section("private rosters", || private_rosters(report, core));
    report.section("playgroups", || playgroups(report, core));
    report.section("user-set game lists", || user_set_lists(report, core));
    report.section("menu components", || menus(report, core));
    report.section("report telemetry", || report_telemetry(report, core, fake));
}

/// A game's report is telemetry's "end" event with reason "report": the reporter's slot, the
/// report's finished status and the reporter's side from its own line.
fn report_telemetry(report: &Report, core: SocketAddr, fake: &FakeMatch) -> Result<(), String> {
    let mut host = sign(core, "user_rep_h", 3401)?;
    let mut mate = sign(core, "user_rep_m", 3402)?;
    let r = host.call("GameManager.createGame", &client::create_game("3", 12)).map_err(e)?;
    let gid = r.body.int("GID").filter(|_| r.error == 0).ok_or(format!("createGame: {}", error_name(r.error)))?;
    let r = mate.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
        .with("ATTR", client::str_map(&[]))).map_err(e)?;
    if r.error != 0 {
        return Err(format!("joinGame: {}", error_name(r.error)));
    }
    host.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    // A batch the stand-in match server fails to take is dropped (both servers drop what is queued then),
    // so the report is sent again until its event arrives, three times at most.
    let mut r = None;
    let mut ended = None;
    for _ in 0..3 {
        let lines = vec![(3401, crate::dbchecks::player_line("user_rep_h", 1, false, 5)), (3402, crate::dbchecks::player_line("user_rep_m", 1, true, 6))];
        let sent = host.call("GameReportingComponent.submitGameReport", &crate::dbchecks::game_report(gid as u128, "gameType3", lines)).map_err(e)?;
        r = Some(sent.error);
        ended = fake.wait("/api/server/telemetry", 13 * S, |c| c.body.as_str().map_or_else(|| c.body.to_string(), String::from).lines()
        .filter_map(|l| serde_json::from_str::<serde_json::Value>(l).ok())
        .any(|l| l["event"] == "end" && l["reason"] == "report" && l["game"].as_i64().map(i128::from) == Some(gid)
            && l["src"] == "blaze" && l["slot"].is_u64() && l["detail"]["status"] == "GAMEREPORT_FINISHED_STATUS_FINISHED" && l["detail"]["team"] == "away"));
        if ended.is_some() {
            break;
        }
    }
    let err = r.unwrap_or(0);
    report.check("submitGameReport: telemetry's end event (report, the reporter's slot, status and side)", err == 0 && ended.is_some(), error_name(err));
    Ok(())
}

fn playgroups(report: &Report, core: SocketAddr) -> Result<(), String> {
    let mut a = sign(core, "user_pg_a", 3001)?;
    let mut b = sign(core, "user_pg_b", 3002)?;
    let mut c = sign(core, "user_pg_c", 3003)?;
    let (aid, bid) = (a.id as i128, b.id as i128);
    let info = Struct::new().with("MLIM", 6u16).with("NAME", "harness club").with("UKEY", "club_harness")
        .with("ATTR", client::str_map(&[("lineup", "0")]));

    // Made by its first member, joined by the next through the same key (a club's home group).
    let r = pg(&mut a, "createPlaygroup", Struct::new().with("JOIN", true).with("PGRP", info.clone()))?;
    let gid = r.body.strukt("INFO").and_then(|i| i.int("PGID")).unwrap_or(-1);
    let early = noted(&a, "PlaygroupsComponent.NotifyJoinPlaygroup");
    let joined = a.wait_note("PlaygroupsComponent.NotifyJoinPlaygroup", 5 * S, |n| n.int("USER") == Some(aid)).is_some();
    report.check("createPlaygroup: led by its maker, NotifyJoinPlaygroup after the answer", r.error == 0 && gid > 0
        && r.body.strukt("INFO").and_then(|i| i.int("OWNR")) == Some(aid) && !early && joined,
        format!("{} group {gid} early {early} joined {joined}", error_name(r.error)));
    let r = pg(&mut b, "createPlaygroup", Struct::new().with("JOIN", true).with("PGRP", info))?;
    let same = r.body.strukt("INFO").and_then(|i| i.int("PGID")) == Some(gid);
    let whole = b.wait_note("PlaygroupsComponent.NotifyJoinPlaygroup", 5 * S, |n| n.list("MLST").map(|l| l.len()) == Some(2)).is_some();
    let told = a.wait_note("PlaygroupsComponent.NotifyMemberJoinedPlaygroup", 5 * S,
        |n| n.int("PGID") == Some(gid) && n.strukt("MEMB").and_then(|m| m.strukt("USER")).and_then(|u| u.int("ID")) == Some(bid)).is_some();
    report.check("createPlaygroup with JOIN and a taken key: joins it, the joiner gets the whole group, the others the new member",
        r.error == 0 && same && whole && told, format!("{} same {same} whole {whole} told {told}", error_name(r.error)));
    let room = b.wait_note("PlaygroupsComponent.NotifyPlaygroupAttributesSet", 3 * S,
        |n| n.int("PGID") == Some(gid) && has(&map_strings(n, "ATTR"), "lineup", "0")).is_some();
    let member = b.wait_note("PlaygroupsComponent.NotifyMemberAttributesSet", 3 * S, |n| n.int("EID") == Some(aid)).is_some();
    report.check("a joiner is told the group's and the other members' attributes again (the dressing room's wait)", room && member,
        format!("group {room} member {member}"));

    let r = pg(&mut c, "setPlaygroupAttributes", Struct::new().with("PGID", gid).with("ATTR", client::str_map(&[("lineup", "9")])))?;
    report.check("setPlaygroupAttributes from outside the group: PLAYGROUPS_ERR_NOT_IN_GROUP", r.error == PLAYGROUPS_ERR_NOT_IN_GROUP, error_name(r.error));
    let r = pg(&mut a, "setPlaygroupAttributes", Struct::new().with("PGID", gid).with("ATTR", client::str_map(&[("lineup", "2")])))?;
    report.check("setPlaygroupAttributes: every member told", r.error == 0 && b.wait_note("PlaygroupsComponent.NotifyPlaygroupAttributesSet", 5 * S,
        |n| has(&map_strings(n, "ATTR"), "lineup", "2")).is_some(), error_name(r.error));
    let r = pg(&mut b, "setMemberAttributes", Struct::new().with("PGID", gid).with("EID", a.id).with("ATTR", client::str_map(&[("pos", "G")])))?;
    report.check("setMemberAttributes of another member by one who does not lead: PLAYGROUPS_ERR_NOT_AUTHORIZED",
        r.error == PLAYGROUPS_ERR_NOT_AUTHORIZED, error_name(r.error));
    let r = pg(&mut b, "setMemberAttributes", Struct::new().with("PGID", gid).with("ATTR", client::str_map(&[("pos", "C")])))?;
    report.check("setMemberAttributes of one's own entry: every member told", r.error == 0 && a.wait_note("PlaygroupsComponent.NotifyMemberAttributesSet",
        5 * S, |n| n.int("EID") == Some(bid) && has(&map_strings(n, "ATTR"), "pos", "C")).is_some(), error_name(r.error));

    let lookup = |x: &mut Client| -> Result<Option<Struct>, String> {
        let r = pg(x, "lookupPlaygroupInfo", Struct::new().with("PLST", client::ints(&[gid, 987654])))?;
        Ok(r.body.list("PGPS").and_then(|l| (l.len() == 1).then(|| l[0].as_struct().cloned()).flatten()))
    };
    let (inside, outside) = (lookup(&mut b)?, lookup(&mut c)?);
    report.check("lookupPlaygroupInfo: known groups only; the leader's address only to members",
        inside.as_ref().is_some_and(|i| i.get("HNET").is_some()) && outside.as_ref().is_some_and(|i| i.get("HNET").is_none() && i.int("OWNR") == Some(aid)),
        format!("member sees address {:?}, outsider {:?}", inside.map(|i| i.get("HNET").is_some()), outside.map(|i| i.get("HNET").is_some())));

    // Chat to the group (EASHL's club lobby).
    let r = a.call("MessagingComponent.sendMessage", &chat((6, 1), gid, "hi group")).map_err(e)?;
    report.check("sendMessage to a playgroup: its members hear it", r.error == 0
        && b.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| said(n, "hi group")).is_some(), error_name(r.error));
    let r = c.call("MessagingComponent.sendMessage", &chat((6, 1), gid, "from outside")).map_err(e)?;
    let heard = b.wait_note("MessagingComponent.NotifyMessage", 2 * S, |n| said(n, "from outside")).is_some();
    report.finding("a chat line to a playgroup from a player outside it", "review g08a: any sender can message any playgroup",
        format!("{}, the members heard it: {heard}", error_name(r.error)));

    // A search by a member brings the group along (indirect matchmaking).
    let mut d = sign(core, "user_pg_d", 3004)?;
    let r = a.call("GameManager.startMatchmaking", &team_search("pgroup", Some(gid))).map_err(e)?;
    let r2 = d.call("GameManager.startMatchmaking", &team_search("pgroup", None)).map_err(e)?;
    if r.error != 0 || r2.error != 0 {
        return Err(format!("searches: {} {}", error_name(r.error), error_name(r2.error)));
    }
    let game = a.wait_note("GameManager.NotifyGameSetup", 20 * S, |_| true).map(|n| game_id(&n)).unwrap_or(-1);
    let follow = b.wait_note("GameManager.NotifyGameSetup", 20 * S, |n| game_id(n) == game);
    let indirect = follow.as_ref().and_then(|n| n.get("REAS")).is_some_and(|v| matches!(v, Value::Union(u) if u.member == 4));
    report.check("a member's search brings the group: the others follow into its game (indirect matchmaking)", game > 0 && indirect,
        format!("game {game}, followed {}, indirect {indirect}", follow.is_some()));
    drop(d);

    let r = pg(&mut a, "finalizePlaygroupCreation", Struct::new().with("PGID", gid).with("XSES", Value::Blob(vec![1, 2, 3, 4, 5, 6, 7, 8]))
        .with("XNNC", Value::Blob(vec![9; 8])))?;
    report.check("finalizePlaygroupCreation: the members get the Xbox session", r.error == 0 && b.wait_note("PlaygroupsComponent.NotifyXboxSessionInfo",
        5 * S, |n| matches!(n.get("XSES"), Some(Value::Blob(s)) if s.len() == 8)).is_some(), error_name(r.error));
    let r = pg(&mut a, "setPlaygroupJoinControls", Struct::new().with("PGID", gid).with("OPEN", 1i32))?;
    let told = b.wait_note("PlaygroupsComponent.NotifyJoinControlsChange", 5 * S, |n| n.int("OPEN") == Some(1)).is_some();
    let r2 = pg(&mut c, "joinPlaygroup", Struct::new().with("PGID", gid))?;
    report.check("setPlaygroupJoinControls closed: the members told, an outsider's join PLAYGROUPS_ERR_GROUP_CLOSED",
        r.error == 0 && told && r2.error == PLAYGROUPS_ERR_GROUP_CLOSED, format!("{} {told} {}", error_name(r.error), error_name(r2.error)));
    let r = pg(&mut c, "resetPlaygroupSession", Struct::new().with("PGID", gid).with("PRES", true))?;
    let r2 = pg(&mut c, "resetPlaygroupSession", Struct::new().with("PGID", 987654))?;
    report.check("resetPlaygroupSession: answered for the group, PLAYGROUPS_ERR_GROUP_NOT_FOUND for none", r.error == 0
        && r.body.int("PGID") == Some(gid) && r2.error == PLAYGROUPS_ERR_GROUP_NOT_FOUND, format!("{} {}", error_name(r.error), error_name(r2.error)));

    let r = pg(&mut b, "kickPlaygroupMember", Struct::new().with("PGID", gid).with("EID", a.id))?;
    report.check("kickPlaygroupMember by one who does not lead: PLAYGROUPS_ERR_NOT_AUTHORIZED", r.error == PLAYGROUPS_ERR_NOT_AUTHORIZED, error_name(r.error));
    let r = pg(&mut a, "kickPlaygroupMember", Struct::new().with("PGID", gid).with("EID", b.id).with("REAS", 2i32))?;
    report.check("kickPlaygroupMember by the leader: the member told (KICKED)", r.error == 0 && b.wait_note("PlaygroupsComponent.NotifyMemberRemovedFromPlaygroup",
        5 * S, |n| n.int("MLST") == Some(bid) && n.int("REAS") == Some(2)).is_some(), error_name(r.error));

    // The leader leaving hands the group to the longest member.
    let r = pg(&mut a, "setPlaygroupJoinControls", Struct::new().with("PGID", gid).with("OPEN", 0i32))?;
    let r2 = pg(&mut b, "joinPlaygroup", Struct::new().with("PGID", 0u32).with("UKEY", "club_harness"))?;
    if r.error != 0 || r2.error != 0 {
        return Err(format!("reopen and rejoin: {} {}", error_name(r.error), error_name(r2.error)));
    }
    let r = pg(&mut a, "leavePlaygroup", Struct::new().with("PGID", gid))?;
    let leader = b.wait_note("PlaygroupsComponent.NotifyLeaderChange", 5 * S, |n| n.int("LID") == Some(bid)).is_some();
    let perms = b.wait_note("PlaygroupsComponent.NotifyMemberPermissionsChange", 5 * S, |n| n.int("LID") == Some(bid) && n.int("PERM") == Some(LEADER)).is_some();
    report.check("leavePlaygroup by the leader: the next member leads (NotifyLeaderChange, then the leader's permissions)",
        r.error == 0 && leader && perms, format!("{} {leader} {perms}", error_name(r.error)));
    let r = pg(&mut a, "destroyPlaygroup", Struct::new().with("PGID", gid))?;
    report.check("destroyPlaygroup by one who does not lead: PLAYGROUPS_ERR_NOT_AUTHORIZED", r.error == PLAYGROUPS_ERR_NOT_AUTHORIZED, error_name(r.error));
    let r = pg(&mut b, "destroyPlaygroup", Struct::new().with("PGID", gid))?;
    let gone = b.wait_note("PlaygroupsComponent.NotifyDestroyPlaygroup", 5 * S, |n| n.int("PGID") == Some(gid)).is_some();
    let after = lookup(&mut b)?;
    report.check("destroyPlaygroup by the leader: the members told, the group gone", r.error == 0 && gone && after.is_none(),
        format!("{} told {gone}", error_name(r.error)));

    // A member who signs off leaves the group.
    let r = pg(&mut a, "createPlaygroup", Struct::new().with("PGRP", Struct::new().with("NAME", "second").with("UKEY", "")))?;
    let g2 = r.body.strukt("INFO").and_then(|i| i.int("PGID")).unwrap_or(-1);
    let r2 = pg(&mut c, "joinPlaygroup", Struct::new().with("PGID", g2))?;
    if r.error != 0 || r2.error != 0 {
        return Err(format!("second group: {} {}", error_name(r.error), error_name(r2.error)));
    }
    let cid = c.id as i128;
    drop(c);
    report.check("a member's connection closing: the others told (DISCONNECTED)", a.wait_note("PlaygroupsComponent.NotifyMemberRemovedFromPlaygroup",
        5 * S, |n| n.int("PGID") == Some(g2) && n.int("MLST") == Some(cid) && n.int("REAS") == Some(1)).is_some(), "");
    Ok(())
}

/// An EASHL club search (mode 5) for `club`, with its Skaters rule if it names one.
fn club_search(club: &str, skaters: Option<&str>, group: i128) -> Struct {
    format_search("5", club, skaters, group)
}

/// A team mode's search for up to 12 players.
fn format_search(mode: &str, club: &str, skaters: Option<&str>, group: i128) -> Struct {
    let rule = |name: &str, value: &str| Struct::new().with("NAME", name).with("THLD", "").with("VALU", client::strings(&[value]));
    let mut rules = vec![rule("OSDK_gameMode", mode), rule("OSDK_rosterVersion", "clubfmt"), rule("OSDK_clubIdInverse", club), rule("PeriodLength", "abstain")];
    rules.extend(skaters.map(|v| rule("Skaters", v)));
    let s = Struct::new()
        .with("CRIT", Struct::new().with("RLST", client::structs(rules)).with("SIZE", Struct::new().with("PCAP", 12u16).with("PMIN", 2u16).with("THLD", "")))
        .with("GNAM", "").with("GSET", 2u32).with("GVER", PROTOCOL).with("PMAX", 12u16).with("NTOP", 0u8);
    if group == 0 { s } else { s.with("BTPL", Value::ObjectId(ObjectId { ty: ObjectType { component: 6, ty: 1 }, id: group as i64 })) }
}

/// A club's lobby of `n` players (its playgroup, 0 for one player); the first one searches.
fn party(core: SocketAddr, tag: &str, xuid: u64, n: u64) -> Result<(Vec<Client>, i128), String> {
    let mut all = Vec::new();
    let mut group = 0;
    for i in 0..n {
        let mut c = sign(core, &format!("user_{tag}{i}"), xuid + i)?;
        if n > 1 {
            let key = format!("club_{tag}");
            let r = pg(&mut c, "createPlaygroup", Struct::new().with("JOIN", true)
                .with("PGRP", Struct::new().with("MLIM", 6u16).with("NAME", tag).with("UKEY", key.as_str())))?;
            group = r.body.strukt("INFO").and_then(|i| i.int("PGID")).filter(|_| r.error == 0).ok_or(format!("{tag}: {}", error_name(r.error)))?;
        }
        all.push(c);
    }
    Ok((all, group))
}

fn search(c: &mut Client, s: &Struct) -> Result<u32, String> {
    c.call("GameManager.startMatchmaking", s).map(|r| r.error).map_err(e)
}

/// A Drop-In host needs no party. Check that its format reaches every guest, an
/// oversized request still caps at eight, and plain Team Play cannot become Arcade.
pub fn arcade_drop_in(report: &Report, core: SocketAddr, fake: &FakeMatch) -> Result<(), String> {
    let mut players = Vec::new();
    for i in 0..9 {
        players.push(sign(core, &format!("user_arc{i}"), 3690 + i)?);
    }
    let create = |host: &mut Client, rules: &str, format: &str| -> Result<i128, String> {
        let mut req = client::create_game("3", 12).with("GSET", 15u32);
        req.fields.retain(|(t, _)| *t != blaze_proto::tdf::tag("ATTR"));
        let attrs = client::str_map(&[("OSDK_gameMode", "3"), ("ClubRules", rules), ("Skaters", format),
            ("PeriodLength", "5"), ("OSDK_rosterVersion", "harness")]);
        let r = host.call("GameManager.createGame", &req.with("ATTR", attrs)).map_err(e)?;
        r.body.int("GID").ok_or_else(|| error_name(r.error).to_string())
    };
    // Browse from a second client before it joins. The room list must distinguish
    // Arcade from ordinary 3v3 even if both games have the same player count.
    let room = players[0].call("RoomsComponent.createRoom", &Struct::new().with("RNAM", "arcade room")
        .with("PASS", "").with("RCAP", 12i32).with("CTID", 3u32).with("ATTR", client::str_map(&[]))).map_err(e)?;
    let room = room.body.strukt("RDAT").and_then(|d| d.int("RMID")).ok_or("no Arcade room")?;
    players[1].call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "")).map_err(e)?;
    let mut standard = sign(core, "user_arc_standard", 3699)?;
    standard.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "")).map_err(e)?;
    let other = create(&mut standard, "1", "3")?;
    let gid = create(&mut players[0], "1", "33")?;
    let list = players[1].call("GameManager.getUserSetGameListSubscription", &Struct::new()
        .with("USID", Value::ObjectId(ObjectId { ty: ObjectType { component: 21, ty: 1 }, id: room as i64 }))).map_err(e)?;
    let list = list.body.int("GLID").ok_or("no room subscription")?;
    let update = players[1].wait_note("GameManager.NotifyGameListUpdate", 5*S, |n| lists_game(n, list, gid, false));
    let listed = |id| update.as_ref().and_then(|n| n.list("UPDT")).unwrap_or(&[]).iter()
        .filter_map(|v| v.as_struct()?.strukt("GAM")).find(|g| g.int("GID") == Some(id))
        .map(|g| map_strings(g, "ATTR")).unwrap_or_default();
    for (id, format, label) in [(gid, "33", "Arcade"), (other, "3", "3v3")] {
        let game = listed(id);
        let band = game.iter().find(|(k, _)| k == "band").map_or("", |(_, v)| v.as_str());
        report.check(&format!("Room lists {label} with the correct format"),
            has(&game, "Skaters", format) && has(&game, "ClubRules", "1") && has(&game, "OSDK_gameMode", "3") &&
            (band == format!("{label}  1/8") || band == label), format!("game {id} {band}"));
    }
    let attrs = |c: &mut Client, id| -> Result<_, String> {
        let n = c.wait_note("GameManager.NotifyGameSetup", 5*S, |n| game_id(n) == id).ok_or("missing Drop-In setup")?;
        Ok(map_strings(n.strukt("GAME").ok_or("missing GAME")?, "ATTR"))
    };
    for (i, p) in players.iter_mut().enumerate() {
        if i > 0 {
            let r = p.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL)
                .with("JMET", 1u8).with("ATTR", client::str_map(&[]))).map_err(e)?;
            if i == 8 {
                report.check("Arcade Drop-In refuses a ninth player", r.error == GM_ERR_GAME_FULL, error_name(r.error));
                break;
            }
            if r.error != 0 { return Err(format!("join {i}: {}", error_name(r.error))); }
        }
        let a = attrs(p, gid)?;
        report.check(&format!("Arcade Drop-In player {} has created pros and three-minute periods", i+1),
            has(&a, "ClubRules", "1") && has(&a, "Skaters", "33") && has(&a, "PeriodLength", "3"), format!("game {gid}"));
    }
    let shown = fake.wait("/api/server/presence", 15*S, |c| c.body["games"].as_array().is_some_and(|games|
        games.iter().any(|g| g["id"] == gid.to_string() && g["mode"] == "EASHL Drop-In (Arcade Threes)" && g["capacity"] == 8)));
    report.check("Arcade Drop-In presence shows eight seats", shown.is_some(), format!("game {gid}"));
    let plain = create(&mut players[8], "0", "33")?;
    report.check("Team Play without Club Rules keeps its period length", has(&attrs(&mut players[8], plain)?, "PeriodLength", "5"), format!("game {plain}"));
    Ok(())
}

/// A club search names its format (the Skaters rule; none in older games: 5 on 5). How it could fail:
/// a 3v3 search meets a 5v5 one, or two of one club; a 5v5 search meets no older game's; the game is
/// not marked 3v3, keeps 12 places or 5 minute periods, or a companion is left behind; a party too
/// big for 3v3 gets a broken game, or one of 5 is refused in 5v5 too; the rule splits other modes.
pub fn club_formats(report: &Report, core: SocketAddr, fake: &FakeMatch) -> Result<(), String> {
    let setup = |c: &mut Client, wait: Duration| c.wait_note("GameManager.NotifyGameSetup", wait, |_| true);
    let game = |n: &Option<Struct>| n.as_ref().map_or(-1, game_id);
    // (Skaters, PeriodLength, places) of a game's setup.
    let format = |n: &Option<Struct>| {
        let g = n.as_ref().and_then(|n| n.strukt("GAME")).cloned().unwrap_or_default();
        let a = map_strings(&g, "ATTR");
        let get = |k: &str| a.iter().find(|(x, _)| x == k).map_or(String::new(), |(_, v)| v.clone());
        (get("Skaters"), get("PeriodLength"), g.list("CAP").unwrap_or(&[]).iter().filter_map(|v| v.as_int()).sum::<i128>())
    };
    let status = |name: &str, want: &str| fake.wait("/api/server/presence", 15 * S, |c| c.body["players"][name] == want).is_some();

    let (mut a, ga) = party(core, "cf_a", 3601, 4)?;
    let (mut twin, _) = party(core, "cf_t", 3611, 1)?;
    let (mut five, _) = party(core, "cf_f", 3621, 1)?;
    let errors = [search(&mut a[0], &club_search("71", Some("3"), ga))?, search(&mut twin[0], &club_search("71", Some("3"), 0))?,
        search(&mut five[0], &club_search("72", Some("5"), 0))?];
    // Two passes of the queue at least.
    let early = [game(&setup(&mut a[0], 12 * S)), game(&setup(&mut twin[0], S)), game(&setup(&mut five[0], S))];
    report.check("club search: 3v3 does not meet another club's 5v5, nor its own club's 3v3", errors == [0; 3] && early == [-1; 3], format!("{errors:?} games {early:?}"));
    let (q3, q5) = (status("user_cf_a0", "Queue: EASHL Club (3v3)"), status("user_cf_f0", "Queue: EASHL Club"));
    report.check("club search: its status says 3v3; a 5v5 one's stays EASHL Club", q3 && q5, format!("3v3 {q3} 5v5 {q5}"));
    twin[0].call("GameManager.cancelMatchmaking", &Struct::new().with("MSID", 0u32)).map_err(e)?;

    let (mut b, gb) = party(core, "cf_b", 3631, 4)?;
    let err = search(&mut b[0], &club_search("73", Some("3"), gb))?;
    let first = setup(&mut a[0], 20 * S);
    let gid = game(&first);
    let all: Vec<i128> = a[1..].iter_mut().chain(b.iter_mut()).map(|c| game(&setup(c, 15 * S))).collect();
    report.check("club search: two clubs' 3v3 searches meet, four players each", err == 0 && gid > 0 && all.iter().all(|g| *g == gid), format!("{} game {gid}, the others {all:?}", error_name(err)));
    let f = format(&first);
    report.check("club search: the 3v3 game says Skaters 3, 8 places, 5 minute periods as 5v5", f == ("3".into(), "5".into(), 8), format!("{f:?}"));
    let r = twin[0].call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8).with("ATTR", client::str_map(&[]))).map_err(e)?;
    report.check("club search: a 9th player of the 3v3 game: GAMEMANAGER_ERR_GAME_FULL", r.error == GM_ERR_GAME_FULL, error_name(r.error));
    let shown = fake.wait("/api/server/presence", 15 * S, |c| c.body["players"]["user_cf_a0"] == "Lobby: EASHL Club (3v3)" && c.body["games"].as_array().is_some_and(|g|
        g.iter().any(|x| x["id"] == gid.to_string() && x["mode"] == "EASHL Club (3v3)" && x["capacity"] == 8)));
    report.check("presence: the game and its players say EASHL Club (3v3)", shown.is_some(), format!("game {gid}"));

    // The 5v5 search still waits: an older game's (no Skaters rule) meets it, and "abstain" means 5v5.
    for (tag, xuid, theirs) in [("cf_o", 3641, None), ("cf_n", 3651, Some("abstain"))] {
        let (mut old, _) = party(core, tag, xuid, 1)?;
        let err = search(&mut old[0], &club_search(&xuid.to_string(), theirs, 0))?;
        let (x, y) = (setup(&mut five[0], 20 * S), setup(&mut old[0], 20 * S));
        let f = format(&x);
        report.check(&format!("club search: 5v5 meets one with Skaters {}: 12 places, 5 minute periods", theirs.unwrap_or("left out")),
            err == 0 && game(&x) > 0 && game(&x) == game(&y) && f.0 != "3" && f.1 == "5" && f.2 == 12, format!("{} games {} {} {f:?}", error_name(err), game(&x), game(&y)));
        // Searching again leaves that game.
        if theirs.is_none() {
            search(&mut five[0], &club_search("72", Some("5"), 0))?;
        }
    }

    let (mut big, gg) = party(core, "cf_g", 3661, 5)?;
    let err = search(&mut big[0], &club_search("74", Some("3"), gg))?;
    report.check("club search: a party of 5 for 3v3: GAMEMANAGER_ERR_MATCHMAKING_NO_JOINABLE_GAMES", err == GM_ERR_NO_JOINABLE_GAMES, error_name(err));
    let (mut last, _) = party(core, "cf_l", 3671, 1)?;
    let errors = [search(&mut big[0], &club_search("74", Some("5"), gg))?, search(&mut last[0], &club_search("75", None, 0))?];
    let gid = game(&setup(&mut last[0], 20 * S));
    let all: Vec<i128> = big.iter_mut().map(|c| game(&setup(c, 15 * S))).collect();
    report.check("club search: the same party plays 5v5", errors == [0; 2] && gid > 0 && all.iter().all(|g| *g == gid), format!("{errors:?} game {gid}, the party {all:?}"));

    // Team Play's searches do not go by the rule.
    let (mut t, _) = party(core, "cf_p", 3681, 2)?;
    let errors = [search(&mut t[0], &format_search("3", "", Some("3"), 0))?, search(&mut t[1], &format_search("3", "", None, 0))?];
    let (x, y) = (game(&setup(&mut t[0], 20 * S)), game(&setup(&mut t[1], 20 * S)));
    report.check("team search: Skaters does not split Team Play's searches", errors == [0; 2] && x > 0 && x == y, format!("{errors:?} games {x} {y}"));
    Ok(())
}

/// An EASHL practice search (mode 3, ClubRules 1) names its club in ClubIDPractice. How it could fail:
/// one player alone waits forever, or gets a broken or a second game; a club mate who searches later
/// gets a game of their own; a practice takes another club's player or a Drop-In's; a Drop-In search
/// alone (no club, or club "0") gets a game too; the game has 2 places as the search asks (the relay
/// never starts such a game for one player).
pub fn practices(report: &Report, core: SocketAddr) -> Result<(), String> {
    let practice = |club: Option<&str>| {
        let rule = |name: &str, value: &str| Struct::new().with("NAME", name).with("THLD", "").with("VALU", client::strings(&[value]));
        let mut rules = vec![rule("OSDK_gameMode", "3"), rule("OSDK_rosterVersion", "practice"), rule("ClubRules", "1")];
        rules.extend(club.map(|c| rule("ClubIDPractice", c)));
        Struct::new()
            .with("CRIT", Struct::new().with("RLST", client::structs(rules)).with("SIZE", Struct::new().with("PCAP", 2u16).with("PMIN", 2u16).with("THLD", "")))
            .with("GNAM", "").with("GSET", 2u32).with("GVER", PROTOCOL).with("PMAX", 2u16).with("NTOP", 0u8)
    };
    let setup = |c: &mut Client, wait: Duration| c.wait_note("GameManager.NotifyGameSetup", wait, |_| true).as_ref().map_or(-1, game_id);
    let mut all = Vec::new();
    for i in 0..5 {
        all.push(sign(core, &format!("user_pr{i}"), 3701 + i)?);
    }
    let [a, mate, other, lobby, zero] = &mut all[..] else { unreachable!() };
    let errors = [search(lobby, &practice(None))?, search(a, &practice(Some("81")))?];
    let made = a.wait_note("GameManager.NotifyGameSetup", 14 * S, |_| true);
    let alone = made.as_ref().map_or(-1, game_id);
    let places: i128 = made.as_ref().and_then(|n| n.strukt("GAME")).and_then(|g| g.list("CAP")).unwrap_or(&[]).iter().filter_map(Value::as_int).sum();
    report.check("practice search: one player gets a game, of 4 places", errors == [0; 2] && alone > 0 && places == 4, format!("{errors:?} game {alone}, {places} places"));
    // Two passes of the queue: a Drop-In search alone waits, and no second game is made.
    let (drop_in, again) = (setup(lobby, 11 * S), setup(a, S));
    report.check("practice search: a Drop-In search alone gets no game, nor the player a second one", drop_in == -1 && again == -1, format!("Drop-In {drop_in}, second {again}"));
    let errors = [search(mate, &practice(Some("81")))?, search(other, &practice(Some("82")))?, search(zero, &practice(Some("0")))?];
    let (m, o, z, d) = (setup(mate, 12 * S), setup(other, 14 * S), setup(zero, 12 * S), setup(lobby, 12 * S));
    report.check("practice search: a club mate who searches later joins the practice", errors[0] == 0 && m == alone, format!("{} game {m}", error_name(errors[0])));
    report.check("practice search: another club's player gets their own", errors[1] == 0 && o > 0 && o != alone, format!("{} game {o}", error_name(errors[1])));
    report.check("practice search: club 0 is a Drop-In: it meets the other one", errors[2] == 0 && z > 0 && z == d && ![alone, o].contains(&z), format!("{} games {z} {d}", error_name(errors[2])));
    Ok(())
}

/// A list update naming `gid` among its games (`removed`: among the games that left it).
fn lists_game(n: &Struct, list: i128, gid: i128, removed: bool) -> bool {
    if n.int("GLID") != Some(list) {
        return false;
    }
    if removed {
        return n.list("REMV").unwrap_or(&[]).iter().any(|v| v.as_int() == Some(gid));
    }
    n.list("UPDT").unwrap_or(&[]).iter().filter_map(|v| v.as_struct()).any(|m| m.strukt("GAM").and_then(|g| g.int("GID")) == Some(gid))
}

fn user_set_lists(report: &Report, core: SocketAddr) -> Result<(), String> {
    let mut x = sign(core, "user_us_x", 3101)?;
    let mut y = sign(core, "user_us_y", 3102)?;
    let mut z = sign(core, "user_us_z", 3103)?;
    let r = x.call("RoomsComponent.createRoom", &Struct::new().with("RNAM", "user set room").with("PASS", "").with("RCAP", 8i32).with("CTID", 3u32)
        .with("ATTR", client::str_map(&[]))).map_err(e)?;
    let room = r.body.strukt("RDAT").and_then(|d| d.int("RMID")).unwrap_or(-1);
    let r2 = y.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "")).map_err(e)?;
    if r.error != 0 || r2.error != 0 {
        return Err(format!("room: {} {}", error_name(r.error), error_name(r2.error)));
    }
    let create = |c: &mut Client, settings: u32| -> Result<i128, String> {
        let r = c.call("GameManager.createGame", &client::create_game("1", 2).with("GSET", settings)).map_err(e)?;
        r.body.int("GID").filter(|_| r.error == 0).ok_or(format!("createGame: {}", error_name(r.error)))
    };
    let open = create(&mut x, 15)?;
    let stranger = create(&mut z, 15)?;
    let subscribe = |c: &mut Client, component: u16, set: i128| {
        c.call("GameManager.getUserSetGameListSubscription", &Struct::new()
            .with("USID", Value::ObjectId(ObjectId { ty: ObjectType { component, ty: 1 }, id: set as i64 }))).map_err(e)
    };
    let r = subscribe(&mut y, 21, room)?;
    let list = r.body.int("GLID").unwrap_or(-1);
    let early = noted(&y, "GameManager.NotifyGameListUpdate");
    let update = y.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| n.int("GLID") == Some(list));
    let shown = update.as_ref().is_some_and(|n| lists_game(n, list, open, false) && !lists_game(n, list, stranger, false));
    report.check("getUserSetGameListSubscription of a room: the games its members are in, after the answer", r.error == 0 && list > 0
        && r.body.int("NGD") == Some(1) && !early && shown, format!("{} games {:?} early {early} shown {shown}", error_name(r.error), r.body.int("NGD")));

    let private = create(&mut y, 0)?;
    let r = x.call("GameManager.advanceGameState", &Struct::new().with("GID", open).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    let started = y.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| lists_game(n, list, open, false)).is_some();
    report.check("a room's list keeps a member's game once it starts", r.error == 0 && started, error_name(r.error));
    let mut w = sign(core, "user_us_w", 3104)?;
    let r = w.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "")).map_err(e)?;
    let r2 = subscribe(&mut w, 21, room)?;
    let wl = r2.body.int("GLID").unwrap_or(-1);
    let seen = w.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| n.int("GLID") == Some(wl));
    report.check("a room's list: a member's invite-only game only for its own players", r.error == 0 && r2.error == 0
        && seen.as_ref().is_some_and(|n| lists_game(n, wl, open, false) && !lists_game(n, wl, private, false)), error_name(r2.error));
    let r = x.call("RoomsComponent.leaveRoom", &Struct::new().with("RMID", room)).map_err(e)?;
    report.check("a member leaving the room: their game leaves its list", r.error == 0
        && y.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| lists_game(n, list, open, true)).is_some(), error_name(r.error));
    let r = subscribe(&mut z, 4, 1)?;
    report.check("getUserSetGameListSubscription of a set that is no room: an empty list", r.error == 0 && r.body.int("NGD") == Some(0), error_name(r.error));
    Ok(())
}

fn menus(report: &Report, core: SocketAddr) -> Result<(), String> {
    let mut c = sign(core, "user_menus", 3201)?;
    let ok = |c: &mut Client, name: &str, body: Struct| -> Result<Struct, String> {
        let r = c.call(name, &body).map_err(e)?;
        if r.error != 0 {
            return Err(format!("{name}: {}", error_name(r.error)));
        }
        Ok(r.body)
    };
    let census = ok(&mut c, "CensusDataComponent.subscribeToCensusData", Struct::new()).is_ok() && ok(&mut c, "CensusDataComponent.unsubscribeFromCensusData", Struct::new()).is_ok();
    let lists = ok(&mut c, "AssociationListsComponent.getLists", Struct::new())?;
    let leagues = ok(&mut c, "LeagueComponent.getLeaguesByUser", Struct::new())?;
    let inv = ok(&mut c, "LeagueComponent.getInvitations", Struct::new()).is_ok();
    report.check("census, association lists, leagues: answered, empty", census && inv && lists.get("LMAP").is_none() && leagues.get("LLST").is_none(), "");

    let conf = ok(&mut c, "OSDKSeasonalPlayComponent.getSeasonConfiguration", Struct::new())?;
    let cfg = conf.list("CFGL").unwrap_or(&[]);
    let details = ok(&mut c, "OSDKSeasonalPlayComponent.getSeasonDetails", Struct::new().with("SID", 7u32))?;
    let now = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap().as_secs() as i128;
    report.check("seasonal play: one user season, a regular season under way (its id echoed)", cfg.len() == 1
        && cfg[0].as_struct().and_then(|s| s.int("MTYP")) == Some(1) && details.int("SID") == Some(7) && details.int("SNUM") == Some(7)
        && details.int("STAT") == Some(1) && details.int("RST").is_some_and(|t| (t - (now - 1000)).abs() < 30)
        && details.int("RET").is_some_and(|t| (t - (now + 4500)).abs() < 30), format!("{cfg:?} {details:?}"));
    let r6 = c.call_id((2257, 6), &Struct::new(), 10 * S).map_err(e)?;
    let r9 = c.call_id((2257, 9), &Struct::new(), 10 * S).map_err(e)?;
    report.check("seasonal play commands 6 and 9 (EASHL's Club Info): answered empty", r6.error == 0 && r9.error == 0,
        format!("{} {}", error_name(r6.error), error_name(r9.error)));
    let t = ok(&mut c, "OSDKTournamentsComponent.getMyTournamentDetails", Struct::new())?;
    report.check("getMyTournamentDetails: in no tournament", t.int("ACTI") == Some(0) && t.list("TREE").is_some_and(|l| l.is_empty()), format!("{t:?}"));

    let nc = ok(&mut c, "OsdkDynamicMessagingComponent.getConfig", Struct::new())?;
    let news = ok(&mut c, "OsdkDynamicMessagingComponent.getMessages", Struct::new().with("MODE", "MAIN"))?;
    let hut = ok(&mut c, "OsdkDynamicMessagingComponent.getMessages", Struct::new().with("MODE", "HUT_HUB"))?;
    let item = |m: &Struct| m.list("MSGS").and_then(|l| l.first()).and_then(|v| v.as_struct()).cloned();
    let (n1, n2) = (item(&news), item(&hut));
    report.check("news: the config, the server's news as plain text, Ultimate Team's with the store link",
        nc.int("CDRD") == Some(300) && nc.int("CMMC") == Some(1) && news.int("ENUM") == Some(1)
        && n1.as_ref().is_some_and(|m| m.str("TITL") == Some("RinkSide") && m.int("TYPE") == Some(4) && m.int("MUID") == Some(1))
        && n2.as_ref().is_some_and(|m| m.str("DATA") == Some("STORE") && m.int("TYPE") == Some(0) && m.int("MUID") == Some(2)),
        format!("{n1:?} / {n2:?}"));
    let s = ok(&mut c, "OsdkWebOfferSurveyComponent.getSurveyList", Struct::new())?;
    let set = ok(&mut c, "OSDKSettingsComponent.fetchSettings", Struct::new())?;
    let groups = ok(&mut c, "OSDKSettingsComponent.fetchSettingsGroups", Struct::new())?;
    let gates = ok(&mut c, "OsdkOnlinePassComponent.fetchGates", Struct::new())?;
    let first_id = |s: &Struct, list: &str| s.list(list).and_then(|l| l.first()).and_then(|v| v.as_struct()).and_then(|x| x.str("ID").map(String::from));
    report.check("no surveys, the ticker filter setting and its group, no feature gates",
        s.list("LIST").is_some_and(|l| l.is_empty()) && first_id(&set, "LSST").as_deref() == Some("O_TKfilter")
        && first_id(&groups, "LGRP").as_deref() == Some("O_SG_TCKR") && gates.list("LIST").is_some_and(|l| l.is_empty()), "");

    let reg = ok(&mut c, "OsdkTicker2Component.registerArgs", Struct::new())?;
    let msgs = ok(&mut c, "OsdkTicker2Component.getMessages", Struct::new())?;
    let lines = msgs.list("DATA").unwrap_or(&[]);
    let filt = ok(&mut c, "OsdkTicker2Component.updateFilters", Struct::new().with("FILT", Struct::new().with("BOT_", 3i64).with("TOP_", 9i64)))?;
    report.check("ticker: the configured lines, counted by registerArgs; updateFilters echoes the filter", !lines.is_empty()
        && reg.int("MSGS") == Some(lines.len() as i128)
        && lines.iter().all(|l| l.as_struct().is_some_and(|m| m.str("PROV") == Some("RinkSide") && m.int("TYPE") == Some(2)))
        && filt.int("BOT_") == Some(3) && filt.int("TOP_") == Some(9), format!("{} lines, registerArgs {:?}", lines.len(), reg.int("MSGS")));
    Ok(())
}

/// With the database: an EASHL club game's players in presence, grouped by club (clubs by id, then
/// those in none).
pub fn club_presence(report: &Report, core: SocketAddr, fake: &FakeMatch) {
    report.section("db: club game in presence", || {
        let mut one = sign(core, "user_cp_1", 3501)?;
        let mut two = sign(core, "user_cp_2", 3502)?;
        let mut three = sign(core, "user_cp_3", 3503)?;
        for (c, name, abbr) in [(&mut one, "presence club a", "PCA"), (&mut two, "presence club b", "PCB")] {
            let settings = Struct::new().with("CLDS", "harness").with("CLRG", 1u32).with("HSPW", false).with("JONA", 2).with("LANG", "en")
                .with("NUQN", abbr).with("PTNA", 2).with("PSWD", "").with("TMID", 5u32);
            let r = c.call("ClubsComponent.createClub", &Struct::new().with("CNAM", name).with("CSET", settings)).map_err(e)?;
            if r.error != 0 {
                return Err(format!("createClub {name}: {}", error_name(r.error)));
            }
        }
        let r = one.call("GameManager.createGame", &client::create_game("5", 6)).map_err(e)?;
        let gid = r.body.int("GID").filter(|_| r.error == 0).ok_or(format!("createGame: {}", error_name(r.error)))?;
        for c in [&mut two, &mut three] {
            let r = c.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
                .with("ATTR", client::str_map(&[]))).map_err(e)?;
            if r.error != 0 {
                return Err(format!("joinGame: {}", error_name(r.error)));
            }
        }
        let want = serde_json::json!([{"name": "presence club a", "players": ["user_cp_1"]}, {"name": "presence club b", "players": ["user_cp_2"]},
            {"name": "", "players": ["user_cp_3"]}]);
        let p = fake.wait("/api/server/presence", 30 * S, |c| c.body["games"].as_array().is_some_and(|g| g.iter()
            .any(|x| x["id"] == gid.to_string() && x["clubs"] == want)));
        report.check("presence: a club game's players grouped by club, then those in none", p.is_some(), format!("game {gid}"));
        Ok(())
    });
}

/// The first ticker line, for the drain section (an update notice while draining).
pub fn first_ticker_line(c: &mut Client) -> Option<String> {
    let r = c.call("OsdkTicker2Component.getMessages", &Struct::new()).ok()?;
    let first = r.body.list("DATA")?.first()?.as_struct()?.list("DATA")?.first()?.as_str()?.to_string();
    Some(first)
}

/// The provider in Blaze's process posts a port alert as telemetry once 80% of its relay ports are
/// in use: through Blaze's telemetry when that is on, else straight to its own MatchServerUrl.
pub fn port_alerts(report: &Report, exe: &Path, out: &Path, fake: &FakeMatch) {
    std::thread::scope(|s| {
        s.spawn(|| report.section("port alert (telemetry on)", || port_alert(report, exe, &out.join("blaze-e"), fake, true)));
        s.spawn(|| report.section("port alert (telemetry off)", || port_alert(report, exe, &out.join("blaze-f"), fake, false)));
    });
}

fn port_alert(report: &Report, exe: &Path, dir: &Path, fake: &FakeMatch, telemetry: bool) -> Result<(), String> {
    let port = free_ports(1, if telemetry { 7100 } else { 7300 })?;
    let key = if telemetry { "harness-key" } else { "provider-key" };
    let mut extra = vec!["ZamboniTopology: Relayed".into(), format!("Telemetry: {telemetry}")];
    if !telemetry {
        extra.push(format!("Provider.MatchServerUrl: http://{}", fake.addr));
        extra.push(format!("Provider.MatchServerKey: {key}"));
    }
    let blaze = Blaze::start(exe, dir, &Settings { redirector: false, match_server: Some(fake.addr), extra, local_provider: Some((port, port + 1)), db: None })
        .map_err(e)?;
    let mut host = sign(blaze.core, if telemetry { "user_alert_on" } else { "user_alert_off" }, if telemetry { 3301 } else { 3302 })?;
    let r = host.call("GameManager.createGame", &client::create_game("1", 2)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let alert = fake.wait("/api/server/telemetry", 25 * S, |c| c.headers.get("x-server-key").map(String::as_str) == Some(key)
        && c.body.as_str().unwrap_or(&c.body.to_string()).lines().filter_map(|l| serde_json::from_str::<serde_json::Value>(l).ok())
            .any(|l| l["event"] == "port_alert" && l["src"] == "relay" && l["game"].as_i64().map(i128::from) == Some(gid)
                && l["detail"]["in_use"] == 1 && l["detail"]["capacity"] == 1));
    report.check(&format!("the provider in Blaze's process: its only relay port taken posts port_alert ({})",
        if telemetry { "through Blaze's telemetry" } else { "straight, Blaze's telemetry off" }), r.error == 0 && gid > 0 && alert.is_some(),
        format!("{} game {gid}", error_name(r.error)));
    Ok(())
}

// Drive real Blaze sessions. Check both private modes, public exclusion, ordinary / stale
// joins, a guest trying to release the lock, and start before and after the load acknowledgement.
fn private_rosters(report: &Report, core: SocketAddr) -> Result<(), String> {
    for (i, mode) in ["1", "3"].into_iter().enumerate() {
        let xuid = 3951 + i as u64 * 2;
        let mut h = sign(core, &format!("user_rs{i}h"), xuid - 1)?;
        let mut g = sign(core, &format!("user_rs{i}g"), xuid)?;
        let create = |h: &mut Client, flags: u32| -> Result<i128, String> {
            let r = h.call("GameManager.createGame", &client::create_game(mode, if i == 0 { 2 } else { 12 })
                .with("GSET", flags)).map_err(e)?;
            r.body.int("GID").ok_or_else(|| error_name(r.error).to_string())
        };
        let control = |c: &mut Client, gid: i128, text: &str| -> Result<(), String> {
            let body = Struct::new()
                .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
                .with("TYPE", 0x72737472u32).with("TIDS", client::ints(&[gid]));
            c.call("MessagingComponent.sendMessage", &body).map_err(e)?;
            Ok(())
        };
        let changed = |c: &mut Client, v: &str| c.wait_note("GameManager.NotifyGameAttribChange", 2*S,
            |n| has(&map_strings(n, "ATTR"), "RSRoster", v)).is_some();
        let public = create(&mut h, 15)?;
        control(&mut h, public, "set custom1")?;
        report.check("public lobby refuses custom roster", !changed(&mut h, "custom1"), mode);
        let gid = create(&mut h, 4)?;
        control(&mut h, gid, "board")?;
        let can_choose = |h: &mut Client| h.wait_note("GameManager.NotifyGameAttribChange", 2*S,
            |n| has(&map_strings(n, "ATTR"), "RSHost", "choose")).is_some();
        report.check("creator gets the roster menu", can_choose(&mut h), mode);
        control(&mut h, gid, "set custom1")?;
        report.check("private host selects roster", changed(&mut h, "custom1"), mode);
        let start = |h: &mut Client| h.call("GameManager.advanceGameState",
            &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map(|r| r.error).map_err(e);
        let join = |g: &mut Client, tag: u64| g.call("GameManager.joinGame",
            &Struct::new().with("GID", 0u32).with("GVER", PROTOCOL).with("JMET", 4u8)
                .with("USER", Struct::new().with("EXID", tag))).map(|r| r.error).map_err(e);
        let settings = |h: &mut Client, flags: u32| h.call("GameManager.setGameSettings",
            &Struct::new().with("GID", gid).with("GSET", flags)).map(|r| r.error).map_err(e);
        report.check("custom lobby cannot become public", settings(&mut h, 15)? != 0, mode);
        let tag = 0x5252_0000_0000_0001u64;
        control(&mut h, gid, &format!("hold {xuid} {tag}"))?;
        report.check("download blocks closing the lobby", settings(&mut h, 0)? != 0, mode);
        control(&mut h, gid, &format!("cancel {xuid} {tag}"))?;
        report.check("cancellation reopens selection", can_choose(&mut h), mode);
        control(&mut h, gid, &format!("hold {xuid} {tag}"))?;
        report.check("download blocks start", start(&mut h)? != 0, mode);
        report.check("ordinary and stale invites rejected", join(&mut g, xuid-1)? != 0 && join(&mut g, tag+1)? != 0, mode);
        report.check("matching invite joins", join(&mut g, tag)? == 0, mode);
        control(&mut g, gid, "off")?;
        control(&mut g, gid, "ready wrong")?;
        report.check("loading blocks start, guest cannot disable", start(&mut h)? != 0, mode);
        if mode == "3" {
            let mut second = sign(core, "user_rs_second", 3955)?;
            control(&mut h, gid, &format!("hold 3955 {}", tag+1))?;
            control(&mut g, gid, "ready custom1")?;
            report.check("another download keeps start blocked", start(&mut h)? != 0, mode);
            report.check("second guest loads under lock", join(&mut second, tag+1)? == 0 && start(&mut h)? != 0, mode);
            let leave = Struct::new().with("GID", gid).with("PID", second.id).with("REAS", REMOVED_PLAYER_LEFT);
            report.check("loading guest can leave", second.call("GameManager.removePlayer", &leave).map_err(e)?.error == 0, mode);
        } else {
            control(&mut g, gid, "ready custom1")?;
        }
        report.check("verified join releases start", start(&mut h)? == 0, mode);
    }
    Ok(())
}
