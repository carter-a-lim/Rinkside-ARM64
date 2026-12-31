//! `conformance`: black-box checks of a Blaze server, written against the C# server and meant to
//! pass unchanged against the Rust port. Translated from tools/tests/test_slot_processes.ps1 (redirect,
//! presence, outdated players, drain), tools/tests/test_versus_afk.cs (matchmaking, away players) and
//! the sign-in the game performs. `findings` records probes of known C# flaws (the 2026-11-23
//! code review): they describe C# behaviour and do not count as failures.

use std::fs;
use std::net::SocketAddr;
use std::path::Path;
use std::sync::Mutex;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use blaze_proto::frame::{Header, MSG_MESSAGE, OPT_JUMBO_FRAME};
use blaze_proto::tdf::{tag, Map, ObjectType, Struct, Value, T_INT, T_STRING, T_STRUCT};
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::client::{self, map_strings, Client};
use crate::dbchecks;
use crate::fakematch::FakeMatch;
use crate::pg::Pg;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);

#[derive(Default)]
pub struct Report {
    checks: Mutex<Vec<Json>>,
    findings: Mutex<Vec<Json>>,
}

impl Report {
    pub fn check(&self, name: &str, ok: bool, detail: impl Into<String>) -> bool {
        let detail = detail.into();
        println!("{} {name}{}", if ok { "ok  " } else { "FAIL" }, if detail.is_empty() { String::new() } else { format!(": {detail}") });
        self.checks.lock().unwrap().push(json!({"check": name, "ok": ok, "detail": detail}));
        ok
    }

    pub fn finding(&self, name: &str, review: &str, detail: impl Into<String>) {
        let detail = detail.into();
        println!("note {name}: {detail}");
        self.findings.lock().unwrap().push(json!({"probe": name, "review": review, "observed": detail}));
    }

    /// Runs a section; an error inside it (lost connection, timeout) is one failed check.
    pub fn section(&self, name: &str, f: impl FnOnce() -> Result<(), String>) {
        if let Err(e) = f() {
            self.check(name, false, e);
        }
    }

}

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

fn status(api: &str) -> Json {
    ureq::get(&format!("{api}/status")).timeout(5 * S).call().ok().and_then(|r| r.into_json().ok()).unwrap_or(Json::Null)
}

pub fn http(method: &str, url: &str, key: Option<&str>, body: Option<&str>) -> u16 {
    let mut req = ureq::request(method, url).timeout(5 * S);
    if let Some(k) = key {
        req = req.set("X-Observer-Key", k);
    }
    let r = match body {
        Some(b) => req.set("Content-Type", "application/json").send_string(b),
        None => req.call(),
    };
    match r {
        Ok(r) => r.status(),
        Err(ureq::Error::Status(code, _)) => code,
        Err(_) => 0,
    }
}

fn game_id(n: &Struct) -> i128 {
    n.strukt("GAME").and_then(|g| g.int("GID")).unwrap_or(-1)
}

/// Two players matched by a Versus search with their own roster version (scenarios never meet).
pub fn matched(core: SocketAddr, tag_: &str, xuid: u64) -> Result<(Client, Client, i128), String> {
    matched_setup(core, tag_, xuid).map(|(a, b, setup)| (a, b, game_id(&setup)))
}

/// The same, with the game as its setup tells it.
pub fn matched_setup(core: SocketAddr, tag_: &str, xuid: u64) -> Result<(Client, Client, Struct), String> {
    let mut a = sign(core, &format!("{tag_}_a"), xuid)?;
    let mut b = sign(core, &format!("{tag_}_b"), xuid + 1)?;
    for c in [&mut a, &mut b] {
        let r = c.call("GameManager.startMatchmaking", &client::versus_search(tag_)).map_err(e)?;
        if r.error != 0 {
            return Err(format!("{tag_}: search answered {}", error_name(r.error)));
        }
    }
    let ga = a.wait_note("GameManager.NotifyGameSetup", 20 * S, |_| true).ok_or(format!("{tag_}: no game for {}", a.name))?;
    let gb = b.wait_note("GameManager.NotifyGameSetup", 20 * S, |_| true).ok_or(format!("{tag_}: no game for {}", b.name))?;
    if game_id(&ga) != game_id(&gb) {
        return Err(format!("{tag_}: matched into different games"));
    }
    let host = ga.strukt("GAME").and_then(|g| g.strukt("PHST")).and_then(|h| h.int("HPID")).unwrap_or(0) as i64;
    Ok(if host == a.id { (a, b, ga) } else { (b, a, ga) })
}

fn leave(c: &mut Client, game: i128, player: i64) -> Result<u32, String> {
    let r = c.call("GameManager.removePlayer", &Struct::new().with("GID", game).with("PID", player)
        .with("REAS", REMOVED_PLAYER_LEFT)).map_err(e)?;
    Ok(r.error)
}

fn now_s() -> i128 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i128
}

/// `db`: server A runs with a PostgreSQL container, and the database checks (dbchecks.rs) run.
pub fn run(exe: &Path, out: &Path, db: bool) -> Json {
    let report = Report::default();
    let started = Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    let pg = if db {
        match Pg::start("conf") {
            Ok(p) => Some(p),
            Err(err) => {
                report.check("PostgreSQL container starts", false, err);
                return finish(report, started, json!({}));
            }
        }
    } else {
        None
    };
    let dir_a = out.join("blaze-a");
    let observer_key = "harness-observer-key";
    // A drain file an earlier run into this folder left would end the server at once.
    let _ = fs::remove_file(dir_a.join("drain"));
    let a = Blaze::start(exe, &dir_a, &Settings {
        local_provider: None,
        redirector: true,
        match_server: Some(fake.addr),
        db: pg.as_ref().map(Pg::conn_string),
        extra: vec![
            format!("ObserverKey: {observer_key}"),
            "Slot: a".into(),
            format!("DrainFile: '{}'", dir_a.join("drain").display()),
            format!("RedirectTargetFile: '{}'", dir_a.join("active-slot").display()),
            "Telemetry: true".into(),
        ],
    });
    let mut a = match a {
        Ok(a) => a,
        Err(err) => {
            report.check("server A starts", false, err.to_string());
            return finish(report, started, json!({}));
        }
    };
    report.check("server A starts (core, API, redirector answering)", true, format!("{:.2} s", a.startup.as_secs_f64()));
    let core = a.core;
    let api = a.api.clone();

    // ---- redirector (test_slot_processes.ps1) ----
    report.section("redirector", || {
        let red = a.redirector.unwrap();
        let target = dir_a.join("active-slot");
        let (r, t) = client::redirect(red).map_err(e)?;
        report.check("redirect without a target file: this server's core address", t == Some(core) && r.body.int("SECU") == Some(0),
            format!("{t:?}"));
        fs::write(&target, "16768").map_err(e)?;
        let (_, t) = client::redirect(red).map_err(e)?;
        report.check("redirect follows the target file's port, no restart", t == Some(SocketAddr::from((a.ip, 16768))), format!("{t:?}"));
        fs::write(&target, "192.0.2.7:16999").map_err(e)?;
        let (_, t) = client::redirect(red).map_err(e)?;
        report.check("redirect follows the target file's ip:port", t == "192.0.2.7:16999".parse().ok(), format!("{t:?}"));
        fs::write(&target, "not a port").map_err(e)?;
        let (_, t) = client::redirect(red).map_err(e)?;
        report.check("an unreadable target file falls back to this server", t == Some(core), format!("{t:?}"));
        fs::remove_file(&target).map_err(e)?;
        Ok(())
    });

    // ---- routing errors, before any sign-in ----
    report.section("routing", || {
        let mut c = Client::connect(core).map_err(e)?;
        let r = c.call_id((999, 1), &Struct::new(), 10 * S).map_err(e)?;
        report.check("unknown component: ERR_COMPONENT_NOT_FOUND", r.error == ERR_COMPONENT_NOT_FOUND, error_name(r.error));
        let r = c.call_id((9, 999), &Struct::new(), 10 * S).map_err(e)?;
        report.check("unknown command: ERR_COMMAND_NOT_FOUND", r.error == ERR_COMMAND_NOT_FOUND, error_name(r.error));
        let r = c.call("UtilComponent.getTickerServer", &Struct::new()).map_err(e)?;
        report.check("an SDK command the server leaves out: ERR_COMMAND_NOT_FOUND", r.error == ERR_COMMAND_NOT_FOUND, error_name(r.error));
        let r = c.call("UtilComponent.ping", &Struct::new()).map_err(e)?;
        report.check("ping before sign-in answers the server time", r.error == 0 && r.body.int("STIM").is_some_and(|t| (t - now_s()).abs() < 10),
            format!("{:?}", r.body.int("STIM")));
        Ok(())
    });

    // ---- the game's sign-in ----
    let mut user1 = None;
    report.section("sign-in", || {
        let (mut c, steps) = client::sign_in(core, "user_1", 1001).map_err(e)?;
        let failed: Vec<String> = steps.iter().filter(|(_, r)| r.error != 0).map(|(s, r)| format!("{s}={}", error_name(r.error))).collect();
        report.check("sign-in: every step answers", failed.is_empty(), failed.join(", "));
        let get = |n: &str| &steps.iter().find(|(s, _)| *s == n).unwrap().1.body;
        let pre = get("preAuth");
        let cids: Vec<i128> = pre.list("CIDS").unwrap_or(&[]).iter().filter_map(|v| v.as_int()).collect();
        report.check("preAuth: component ids", cids == [1, 4, 5, 7, 9, 10, 11, 12, 13, 15, 21, 25, 28, 2249, 2250, 2251, 2262, 2268, 30722], format!("{cids:?}"));
        report.check("preAuth: server version, platform, services",
            pre.str("SVER") == Some("Zamboni3 rolling") && pre.str("PLAT") == Some("xenon") && pre.str("ESRC") == Some("nhl-2016-xbl2"),
            format!("{:?} {:?}", pre.str("SVER"), pre.str("PLAT")));
        let sites = pre.strukt("QOSS").and_then(|q| q.map("LTPS")).unwrap_or(&[]);
        let site = sites.iter().find(|(k, _)| k.as_str() == Some("this")).and_then(|(_, v)| v.as_struct());
        report.check("preAuth: the configured ping site", site.and_then(|s| s.str("PSA")) == Some(&a.ip.to_string()),
            format!("{:?}", site.and_then(|s| s.str("PSA"))));
        let login = get("xboxLogin");
        let sess = login.strukt("SESS");
        report.check("xboxLogin: blaze id from the XUID, name from the gamertag",
            sess.and_then(|s| s.int("BUID")) == Some(1001) && sess.and_then(|s| s.strukt("PDTL")).and_then(|p| p.str("DSNM")) == Some("user_1"),
            format!("{:?}", sess.and_then(|s| s.int("BUID"))));
        report.check("xboxLogin: UserAdded and UserAuthenticated notifications",
            c.wait_note("UserSessions.UserAdded", 3 * S, |_| true).is_some() && c.wait_note("UserSessions.UserAuthenticated", 3 * S, |_| true).is_some(), "");
        let tele = get("postAuth").strukt("TELE");
        report.check("postAuth: telemetry server address", tele.and_then(|t| t.str("ADRS")) == Some(&a.ip.to_string()) && tele.and_then(|t| t.int("PORT")) == Some(6767),
            format!("{:?}", tele.and_then(|t| t.str("ADRS"))));
        let conf = map_strings(get("fetchClientConfig"), "CONF");
        let has = |k: &str, v: &str| conf.iter().any(|(a, b)| a == k && b == v);
        report.check("fetchClientConfig: config file keys and club keys", has("OSDK_MAX_PER_OTP_SIDE", "6") && has("OSDK_CLUBS_MIN_USERS_FOR_GAME", "1"),
            format!("{} keys", conf.len()));
        report.check("userSettingsLoadAll: nothing for a new player", get("userSettingsLoadAll").map("SMAP").is_none_or(|m| m.is_empty()), "");
        let strings = map_strings(get("localizeStrings"), "SMAP");
        report.check("localizeStrings: the welcome header", strings.iter().any(|(k, v)| k == "SDB_EA_ACCT_WELCOME_BACK_HEADER" && v == "Welcome to RinkSide"),
            format!("{strings:?}"));
        let ext = c.wait_note("UserSessions.UserSessionExtendedDataUpdate", 3 * S, |n| n.strukt("DATA").and_then(|d| d.str("BPS")) == Some("this"));
        report.check("updateNetworkInfo: extended data with the best ping site", ext.is_some(), "");
        let r = c.call("UtilComponent.userSettingsLoad", &Struct::new().with("KEY", "skproglevel")).map_err(e)?;
        report.check("userSettingsLoad: a new pro's level is 17", r.body.str("DATA") == Some("17"), format!("{:?}", r.body.str("DATA")));
        user1 = Some(c);
        Ok(())
    });
    let Some(mut user1) = user1 else { return finish(report, started, json!({})) };

    // ---- names and lookups ----
    report.section("names", || {
        let c = sign(core, "", 0x2_0002)?;
        report.check("an empty gamertag signs in as Player<id & 0xFFFF>", c.name == "Player2", c.name.clone());
        let r = user1.call("UserSessions.lookupUser", &Struct::new().with("NAME", "user_1")).map_err(e)?;
        report.check("lookupUser by name", r.body.strukt("USER").and_then(|u| u.str("NAME")) == Some("user_1"), error_name(r.error));
        let r = user1.call("UserSessions.lookupUser", &Struct::new().with("NAME", "nobody_here")).map_err(e)?;
        report.check("lookupUser of nobody: USER_ERR_USER_NOT_FOUND", r.error == USER_ERR_USER_NOT_FOUND, error_name(r.error));
        let r = user1.call("UserSessions.lookupUsers", &Struct::new().with("LTYP", 0u8)
            .with("ULST", client::structs(vec![Struct::new().with("ID", 1001).with("NAME", "")]))).map_err(e)?;
        report.check("lookupUsers by blaze id", r.body.list("ULST").map(|l| l.len()) == Some(1), error_name(r.error));
        Ok(())
    });
    // '@' names are kept for observers: refused after the server's 10 s wait for a relay hello.
    let reserved = std::thread::spawn(move || client::sign_in(core, "@watcher", 0x3_0003).map(|(_, s)| s.last().map(|(_, r)| r.error)));

    // ---- HTTP API ----
    report.section("api", || {
        let st = status(&api);
        report.check("GET /status: online users",
            st["onlineUsersCount"].as_u64().is_some_and(|n| n >= 1) && st["onlineUsers"].as_str().is_some_and(|s| s.contains("user_1")),
            st.to_string());
        let obs = format!("{api}/observers");
        report.check("POST /observers without the key: 403", http("POST", &obs, None, Some(r#"{"player":"user_1"}"#)) == 403, "");
        report.check("POST /observers with a wrong key: 403", http("POST", &obs, Some("wrong"), Some(r#"{"player":"user_1"}"#)) == 403, "");
        report.check("POST /observers with a bad body: 400", http("POST", &obs, Some(observer_key), Some("not json")) == 400, "");
        report.check("POST /observers for a player in no game: 404", http("POST", &obs, Some(observer_key), Some(r#"{"player":"user_1"}"#)) == 404, "");
        report.check("GET /observers needs the key", http("GET", &obs, None, None) == 403 && http("GET", &obs, Some(observer_key), None) == 200, "");
        report.check("GET /spectatable needs the key", http("GET", &format!("{api}/spectatable"), None, None) == 403
            && http("GET", &format!("{api}/spectatable"), Some(observer_key), None) == 200, "");
        Ok(())
    });

    // ---- presence to the match server ----
    let p = fake.wait("/api/server/presence", 15 * S, |c| c.body["players"]["user_1"] == "In menus");
    report.check("presence: posted with the server key and slot, user_1 in menus", p.as_ref().is_some_and(|c|
        c.headers.get("x-server-key").map(String::as_str) == Some("harness-key") && c.headers.get("x-blaze-slot").map(String::as_str) == Some("a")
        && c.body["slot"] == "a" && c.body["draining"] == false), format!("{:?}", p.map(|c| c.body)));

    // ---- a lobby session: create, join, state ----
    let mut lobby = None;
    report.section("lobby game", || {
        let r = user1.call("GameManager.createGame", &client::create_game("3", 12)).map_err(e)?;
        let gid = r.body.int("GID").unwrap_or(-1);
        report.check("createGame: a game id", r.error == 0 && gid > 0, error_name(r.error));
        report.check("createGame: NotifyGameSetup to the host", user1.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == gid).is_some(), "");
        let mut j = sign(core, "user_3", 1003)?;
        let r = j.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[]))).map_err(e)?;
        report.check("joinGame: joined", r.error == 0 && r.body.int("GID") == Some(gid), error_name(r.error));
        report.check("joinGame: NotifyGameSetup to the joiner", j.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == gid).is_some(), "");
        report.check("joinGame: NotifyPlayerJoining to the host",
            user1.wait_note("GameManager.NotifyPlayerJoining", 5 * S, |n| n.int("GID") == Some(gid)).is_some(), "");
        let mut k = sign(core, "user_4", 1004)?;
        let r = k.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", "NHL15_0.01").with("JMET", 1u8)).map_err(e)?;
        report.check("joinGame with another protocol version: refused", r.error == GM_ERR_PROTOCOL_MISMATCH, error_name(r.error));
        let r = k.call("GameManager.joinGame", &Struct::new().with("GID", 987654).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(e)?;
        report.check("joinGame of an unknown game: refused", r.error != 0, error_name(r.error));
        let p = fake.wait("/api/server/presence", 15 * S, |c| c.body["players"]["user_1"].as_str().is_some_and(|s| s.starts_with("Lobby: ")));
        report.check("presence: the host is in a lobby", p.is_some(), "");
        let st = status(&api);
        report.check("GET /status: the active game", st["activeGames"].as_u64().is_some_and(|n| n >= 1), st.to_string());
        let r = user1.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
        report.check("advanceGameState by the host", r.error == 0, error_name(r.error));
        report.check("advanceGameState: NotifyGameStateChange to the players",
            j.wait_note("GameManager.NotifyGameStateChange", 5 * S, |n| n.int("GSTA") == Some(GAME_STATE_IN_GAME)).is_some(), "");
        let p = fake.wait("/api/server/presence", 15 * S, |c| c.body["players"]["user_1"].as_str().is_some_and(|s| s.starts_with("Playing ")));
        report.check("presence: the host is playing", p.is_some(), "");
        let t = fake.wait("/api/server/telemetry", 30 * S, |c| c.body.to_string().contains("topology"));
        report.check("telemetry: the game's topology event", t.is_some(), "");
        lobby = Some((j, k, gid));
        Ok(())
    });

    // ---- the rest of a lobby's life: game lists, settings, attributes, links, leaving, searches ----
    report.section("game details", || game_details(&report, core, &api, &fake));
    report.section("rooms", || rooms(&report, core, &fake));
    crate::lobby::run(&report, core, &fake);
    crate::eashl::run(&report, core, &fake);

    // ---- matchmaking (test_versus_afk.cs), and a forfeit, in parallel ----
    // The lobby's players are quiet from here on: the server drops a connection silent for 2 minutes.
    for c in lobby.iter_mut().flat_map(|(j, k, _)| [j, k]).chain([&mut user1]) {
        let _ = c.call("UtilComponent.ping", &Struct::new());
    }
    std::thread::scope(|s| {
        s.spawn(|| report.section("Arcade Drop-In", || crate::lobby::arcade_drop_in(&report, core, &fake)));
        s.spawn(|| report.section("club searches, 3v3 and 5v5", || crate::lobby::club_formats(&report, core, &fake)));
        s.spawn(|| report.section("practice searches", || crate::lobby::practices(&report, core)));
        s.spawn(|| report.section("away guest", || {
            let (mut host, mut guest, gid) = matched(core, "hostleaves", 1100)?;
            report.check("matchmaking: two Versus searches are matched into one game", gid > 0, format!("game {gid}"));
            let id = host.id;
            leave(&mut host, gid, id)?;
            report.check("the host leaves team select: the guest's game is removed",
                guest.wait_note("GameManager.NotifyGameRemoved", 5 * S, |n| n.int("GID") == Some(gid)).is_some(), "");
            std::thread::sleep(5 * S);
            let r = guest.call("GameManager.startMatchmaking", &client::versus_search("hostleaves")).map_err(e)?;
            report.check("the guest's quick search after the split is refused", r.error == GM_ERR_NO_JOINABLE_GAMES, error_name(r.error));
            let r = guest.call("GameManager.startMatchmaking", &client::versus_search("hostleaves")).map_err(e)?;
            report.check("the guest's next search is taken", r.error == 0, error_name(r.error));
            Ok(())
        }));
        s.spawn(|| report.section("HUT searches", || {
            // Mode 6: a match whose guest left before the start, and an open lobby, each with a player waiting.
            let hut = client::search("6", "hutopen");
            let mut p = (0..5).map(|i| sign(core, &format!("hutopen_{i}"), 1250 + i)).collect::<Result<Vec<_>, _>>()?;
            for c in &mut p[..2] {
                c.call("GameManager.startMatchmaking", &hut).map_err(e)?;
            }
            let mut setup = |i: usize, wait| p[i].wait_note("GameManager.NotifyGameSetup", wait, |_| true).map(|n| game_id(&n));
            let left = setup(0, 20 * S).ok_or("no HUT game")?;
            setup(1, 20 * S).ok_or("no HUT game for the second player")?;
            let id = p[1].id;
            leave(&mut p[1], left, id)?;
            let r = p[2].call("GameManager.createGame", &client::create_game("6", 2).with("GSET", 15u32)
                .with("ATTR", client::str_map(&[("OSDK_gameMode", "6"), ("OSDK_rosterVersion", "hutopen")]))).map_err(e)?;
            let lobby = r.body.int("GID").filter(|_| r.error == 0).ok_or(format!("createGame {}", error_name(r.error)))?;
            p[3].call("GameManager.startMatchmaking", &hut).map_err(e)?;
            let mut setup = |i: usize, wait| p[i].wait_note("GameManager.NotifyGameSetup", wait, |_| true).map(|n| game_id(&n));
            let into = setup(3, 12 * S);
            report.check("a HUT search is not put into a left match or an open lobby", into.is_none(), format!("{into:?}, open {left} and {lobby}"));
            p[4].call("GameManager.startMatchmaking", &hut).map_err(e)?;
            let mut setup = |i: usize, wait| p[i].wait_note("GameManager.NotifyGameSetup", wait, |_| true).map(|n| game_id(&n));
            let (a, b) = (setup(3, 20 * S), setup(4, 20 * S));
            report.check("two HUT searches get a game of their own", a.is_some() && a == b && ![left, lobby].contains(&a.unwrap()), format!("{a:?} {b:?}"));
            Ok(())
        }));
        s.spawn(|| report.section("dropped guest", || {
            let (mut host, mut guest, gid) = matched(core, "dropped", 1200)?;
            let r = host.call("GameManager.updateMeshConnection", &Struct::new().with("GID", gid).with("TARG", client::structs(vec![
                Struct::new().with("PID", guest.id).with("STAT", CONN_DISCONNECTED)]))).map_err(e)?;
            let gid_ = guest.id as i128;
            report.check("the host reports the guest's link lost: the guest is removed", r.error == 0 &&
                guest.wait_note("GameManager.NotifyPlayerRemoved", 5 * S, |n| n.int("PID") == Some(gid_)).is_some(), error_name(r.error));
            std::thread::sleep(5 * S);
            let r = guest.call("GameManager.startMatchmaking", &client::versus_search("dropped")).map_err(e)?;
            report.check("the dropped guest's quick search is refused", r.error == GM_ERR_NO_JOINABLE_GAMES, error_name(r.error));
            Ok(())
        }));
        s.spawn(|| report.section("forfeit", || {
            let (mut host, guest, gid) = matched(core, "forfeit", 1300)?;
            let (hname, gname) = (host.name.clone(), guest.name.clone());
            let r = host.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
            if r.error != 0 {
                return Err(format!("advanceGameState: {}", error_name(r.error)));
            }
            drop(guest); // the guest's game disconnects mid-match
            let f = fake.wait("/api/server/forfeit", 60 * S, |c| c.body["quitter"] == gname.as_str());
            report.check("a Versus player disconnecting in play: forfeit posted to the match server after the wait",
                f.as_ref().is_some_and(|c| c.body["opponent"] == hname.as_str() && c.body["mode"] == "versus" && c.body["no_forfeit"] == false
                    && c.headers.get("x-server-key").map(String::as_str) == Some("harness-key")
                    && c.headers.get("idempotency-key").is_some_and(|k| Some(k.as_str()) == c.body["match_id"].as_str())),
                format!("{:?}", f.map(|c| c.body)));
            Ok(())
        }));
    });

    if let Some(pg) = &pg {
        dbchecks::game_reports(&report, core, &fake, pg);
        crate::lobby::club_presence(&report, core, &fake);
        crate::eashl::db(&report, core, &fake, pg);
    }

    match reserved.join() {
        Ok(Ok(err)) => { report.check("a gamertag starting with '@': AUTH_ERR_INVALID_PERSONA", err == Some(AUTH_ERR_INVALID_PERSONA), format!("{err:?}")); }
        other => { report.check("a gamertag starting with '@': AUTH_ERR_INVALID_PERSONA", false, format!("{:?}", other.map(|r| r.map_err(|e| e.to_string())))); }
    }

    // ---- outdated players (presence answer) ----
    report.section("outdated", || {
        // A match made before the release: its host stays in it, outdated.
        let mut old_host = sign(core, "user_old_host", 1502)?;
        let r = old_host.call("GameManager.createGame", &client::create_game("3", 12)).map_err(e)?;
        let old_gid = r.body.int("GID").unwrap_or(-1);
        let r = old_host.call("GameManager.advanceGameState", &Struct::new().with("GID", old_gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
        if r.error != 0 {
            return Err(format!("advanceGameState: {}", error_name(r.error)));
        }
        fake.state.lock().unwrap().outdated = vec!["user_old".into(), "user_old_host".into()];
        let since = fake.calls("/api/server/presence").len();
        // Unchanged presence is resent every 20 s: wait for one answer carrying the list.
        fake.wait("/api/server/presence", 30 * S, |_| fake.calls("/api/server/presence").len() > since)
            .ok_or("no presence after the outdated list was set")?;
        let mut c = sign(core, "user_old", 1500)?;
        let r = c.call("GameManager.createGame", &client::create_game("1", 2)).map_err(e)?;
        report.check("an outdated player's createGame is refused", r.error == GM_ERR_PROTOCOL_MISMATCH, error_name(r.error));
        let d = c.wait_note("UserSessions.UserSessionDisconnected", 15 * S, |_| true);
        report.check("an outdated player out of a game is signed out (DUPLICATE_LOGIN) and disconnected",
            d.is_some_and(|n| n.int("SDR") == Some(0)) && c.closed_within(10 * S), "");
        let mut fresh = sign(core, "user_fresh", 1503)?;
        let r = fresh.call("GameManager.joinGame", &Struct::new().with("GID", old_gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[]))).map_err(e)?;
        report.check("joining a match whose host is outdated is refused", r.error == GM_ERR_PROTOCOL_MISMATCH, error_name(r.error));
        report.check("an outdated player in a match stays in it", !old_host.closed_within(S), "");
        fake.state.lock().unwrap().outdated.clear();
        Ok(())
    });

    // ---- banned players (presence answer, the match server's Moderation) ----
    report.section("banned", || {
        let mut c = sign(core, "user_banned", 1501)?;
        fake.state.lock().unwrap().banned = vec!["user_banned".into()];
        let d = c.wait_note("UserSessions.UserSessionDisconnected", 40 * S, |_| true);
        report.check("a banned player out of a game is signed out (DUPLICATE_LOGIN) and disconnected",
            d.is_some_and(|n| n.int("SDR") == Some(0)) && c.closed_within(10 * S), "");
        fake.state.lock().unwrap().banned.clear();
        Ok(())
    });

    // ---- game calls from outside the game (review blaze-games#0, fixed in C# by the fix pass) ----
    if let Some((j, _, gid)) = lobby.as_mut() {
        report.section("game calls without sign-in", || {
            let mut anon = Client::connect(core).map_err(e)?;
            let r = anon.call("GameManager.advanceGameState", &Struct::new().with("GID", *gid).with("GSTA", 130u8)).map_err(e)?;
            let seen = j.wait_note("GameManager.NotifyGameStateChange", 3 * S, |n| n.int("GSTA") == Some(130)).is_some();
            report.check("advanceGameState without sign-in: ERR_AUTHENTICATION_REQUIRED, the game unchanged",
                r.error == ERR_AUTHENTICATION_REQUIRED && !seen, format!("{}, players told: {seen}", error_name(r.error)));
            Ok(())
        });
    }

    // ---- drain (test_slot_processes.ps1) ----
    report.section("drain", || {
        let mut searcher = sign(core, "user_8", 1008)?;
        let r = searcher.call("GameManager.startMatchmaking", &client::versus_search("draining")).map_err(e)?;
        let sid = r.body.int("MSID").unwrap_or(-1);
        fs::write(dir_a.join("drain"), "").map_err(e)?;
        let deadline = Instant::now() + 10 * S;
        while !a.log().contains("drain: started") && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(100));
        }
        report.check("drain file: the server starts draining", a.log().contains("drain: started"), "");
        let line = crate::lobby::first_ticker_line(&mut user1);
        report.check("draining: the ticker leads with the update notice", line.as_deref() == Some("Update ready: finish your match, then restart RinkSide"),
            format!("{line:?}"));
        report.check("draining: a waiting search ends (NotifyMatchmakingFailed SESSION_TERMINATED)", r.error == 0
            && searcher.wait_note("GameManager.NotifyMatchmakingFailed", 5 * S, |n| n.int("MSID") == Some(sid) && n.int("RSLT") == Some(5)).is_some(),
            error_name(r.error));
        let r = user1.call("GameManager.createGame", &client::create_game("3", 12)).map_err(e)?;
        report.check("draining: createGame refused", r.error == GM_ERR_PROTOCOL_MISMATCH, error_name(r.error));
        let r = user1.call("GameManager.startMatchmaking", &client::versus_search("drain")).map_err(e)?;
        report.check("draining: startMatchmaking refused", r.error == GM_ERR_PROTOCOL_MISMATCH, error_name(r.error));
        let p = fake.wait("/api/server/presence", 15 * S, |c| c.body["draining"] == true);
        report.check("draining: presence says so", p.is_some(), "");
        report.check("draining: still running while a game is on", a.exited_within(3 * S).is_none(), "");
        Ok(())
    });
    lobby = None; // the lobby's players leave: its game ends
    drop(lobby);
    drop(user1);
    let exit = a.exited_within(40 * S);
    report.check("draining: exits with code 0 once nothing is left", exit.is_some_and(|s| s.code() == Some(0)), format!("{exit:?}"));
    drop(a);

    // ---- server B: verified sign-in, then the malformed-input probes ----
    fake.state.lock().unwrap().verified.insert("2001".into(), "acct_1".into());
    let b = Blaze::start(exe, &out.join("blaze-b"), &Settings {
        local_provider: None,
        redirector: false,
        match_server: Some(fake.addr),
        db: None,
        extra: vec!["RequireVerifiedPlayers: true".into(), "Telemetry: false".into()],
    });
    let mut probes = json!({});
    match b {
        Err(err) => { report.check("server B starts", false, err.to_string()); }
        Ok(mut b) => {
            report.section("verified sign-in", || {
                let c = sign(b.core, "typed_name", 2001)?;
                let v = fake.calls("/api/server/verify");
                report.check("RequireVerifiedPlayers: the name becomes the verified account's", c.name == "acct_1", c.name.clone());
                report.check("RequireVerifiedPlayers: asked with the XUID, address and server key",
                    v.iter().any(|c| c.path.contains("xuid=2001") && c.path.contains("ip=127.") && c.headers.get("x-server-key").is_some()),
                    format!("{:?}", v.first().map(|c| &c.path)));
                let (_, steps) = client::sign_in(b.core, "user_x", 2002).map_err(e)?;
                let err = steps.last().map(|(_, r)| r.error).unwrap_or(0);
                report.check("RequireVerifiedPlayers: an unverified game is refused", err == AUTH_ERR_INVALID_TOKEN, error_name(err));
                Ok(())
            });
            probes = probe_malformed(&report, &mut b);
        }
    }
    if let Some(pg) = &pg {
        probes["db"] = dbchecks::persistence(&report, "db: ", exe, exe, &out.join("db"), pg, &fake);
        dbchecks::hut(&report, exe, &out.join("db-hut"), pg, &fake);
        crate::hutchecks::run(&report, exe, &out.join("db-hut-set"), pg, &fake);
    }

    // ---- game servers: provider relays, the node link, observers, vote kick (gameservers.rs) ----
    crate::gameservers::run(&report, exe, out, &fake, observer_key);
    // ---- the report grace, reports and forfeits, the result queue folder, log pruning (resultchecks.rs) ----
    crate::resultchecks::run(&report, exe, out, &fake);
    finish(report, started, probes)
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

/// The session's game list (ULST) in an extended data update names `gid`.
fn session_lists(n: &Struct, gid: i128) -> bool {
    n.strukt("DATA").and_then(|d| d.list("ULST")).unwrap_or(&[]).iter()
        .any(|v| matches!(v, blaze_proto::Value::ObjectId(o) if o.ty.component == 4 && o.ty.ty == 1 && o.id as i128 == gid))
}

fn game_details(report: &Report, core: SocketAddr, api: &str, fake: &FakeMatch) -> Result<(), String> {
    let mut host = sign(core, "user_5", 1005)?;
    let mut guest = sign(core, "user_6", 1006)?;
    let mut other = sign(core, "user_7", 1007)?;
    let crit = Struct::new().with("RLST", client::structs(vec![
        Struct::new().with("NAME", "OSDK_gameMode").with("THLD", "OSDK_matchExact").with("VALU", client::strings(&["3"])),
    ]));
    let r = other.call("GameManager.getGameListSubscription", &Struct::new().with("GLID", crit).with("GVER", PROTOCOL).with("LCAP", 10u32)).map_err(e)?;
    let list = r.body.int("GLID").unwrap_or(-1);
    report.check("getGameListSubscription: a list id", r.error == 0 && list > 0, error_name(r.error));

    let r = host.call("GameManager.createGame", &client::create_game("3", 4)).map_err(e)?;
    let gid = r.body.int("GID").unwrap_or(-1);
    let setup_early = host.notes.iter().any(|n| (n.component, n.command) == crate::proto::id("GameManager.NotifyGameSetup"));
    let ext_early = host.notes.iter().any(|n| (n.component, n.command) == crate::proto::id("UserSessions.UserSessionExtendedDataUpdate")
        && session_lists(&n.body, gid));
    let setup = host.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == gid).is_some();
    report.check("createGame: the session's games before the reply, NotifyGameSetup after it", !setup_early && ext_early && setup,
        format!("setup before reply {setup_early}, session update before reply {ext_early}, setup {setup}"));
    let listed = other.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| lists_game(n, list, gid, false));
    let band = listed.as_ref().and_then(|n| n.list("UPDT")).and_then(|u| u.first()).and_then(|m| m.as_struct()).and_then(|m| m.strukt("GAM"))
        .map(|g| map_strings(g, "ATTR")).unwrap_or_default();
    report.check("game list: a new lobby it takes is listed, labelled for the rooms (band 5v5)",
        listed.is_some() && band.iter().any(|(k, v)| k == "band" && v == "5v5"), format!("{band:?}"));

    let r = guest.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)).map_err(e)?;
    if r.error != 0 || guest.wait_note("GameManager.NotifyGameSetup", 5 * S, |n| game_id(n) == gid).is_none() {
        return Err(format!("joinGame: {}", error_name(r.error)));
    }
    let r = other.call("GameManager.setGameSettings", &Struct::new().with("GID", gid).with("GSET", 1u32)).map_err(e)?;
    report.check("setGameSettings from outside the game: refused", r.error == GM_ERR_PERMISSION_DENIED, error_name(r.error));
    let r = host.call("GameManager.setGameSettings", &Struct::new().with("GID", gid).with("GSET", 3u32)).map_err(e)?;
    report.check("setGameSettings by the host: the players told", r.error == 0
        && guest.wait_note("GameManager.NotifyGameSettingsChange", 5 * S, |n| n.int("GID") == Some(gid) && n.int("ATTR") == Some(3)).is_some(), error_name(r.error));

    let r = guest.call("GameManager.setPlayerAttributes", &Struct::new().with("GID", gid).with("PID", guest.id)
        .with("ATTR", client::str_map(&[("team", "1"), ("RS_displayName", "forged")]))).map_err(e)?;
    let gpid = guest.id as i128;
    let change = host.wait_note("GameManager.NotifyPlayerAttribChange", 5 * S, |n| n.int("PID") == Some(gpid)).map(|n| map_strings(&n, "ATTR"));
    report.check("setPlayerAttributes: the players told, a client's own rank label dropped", r.error == 0 && change.as_ref()
        .is_some_and(|a| a.iter().any(|(k, v)| k == "team" && v == "1") && !a.iter().any(|(k, _)| k == "RS_displayName")), format!("{change:?}"));

    let hpid = host.id as i128;
    let r = guest.call("GameManager.updateMeshConnection", &Struct::new().with("GID", gid).with("TARG", client::structs(vec![
        Struct::new().with("PID", host.id).with("STAT", 2u8)]))).map_err(e)?;
    let state = host.wait_note("GameManager.NotifyGamePlayerStateChange", 5 * S, |n| n.int("PID") == Some(hpid) && n.int("STAT") == Some(4)).is_some();
    let done = host.wait_note("GameManager.NotifyPlayerJoinCompleted", 5 * S, |n| n.int("PID") == Some(hpid)).is_some();
    report.check("updateMeshConnection CONNECTED: player state ACTIVE_CONNECTED and join completed", r.error == 0 && state && done, format!("{state} {done}"));

    // In-game chat (MessagingComponent): 'gcht' with the text in attribute 0xFF02, to the game.
    let chat = |text: &str, flags: u32| Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from(text))] }))
        .with("FLAG", flags).with("TYPE", 0x67636874u32).with("TIDS", client::ints(&[gid]))
        .with("TTYP", Value::ObjectType(ObjectType { component: 4, ty: 1 }));
    let said = |n: &Struct, text: &str| n.strukt("PYLD").map(|p| map_strings(p, "ATTR")).unwrap_or_default().iter().any(|(_, v)| v == text);
    let r = guest.call("MessagingComponent.sendMessage", &chat("hello", 0)).map_err(e)?;
    let r2 = guest.call("MessagingComponent.sendMessage", &chat("again", 0)).map_err(e)?;
    let heard = host.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| said(n, "hello") && n.str("NAME") == Some("user_6")).is_some();
    let flood = host.wait_note("MessagingComponent.NotifyMessage", S, |n| said(n, "again")).is_some();
    let own = guest.wait_note("MessagingComponent.NotifyMessage", S, |_| true).is_some();
    report.check("sendMessage: a chat line reaches the game's other players, not its sender", r.error == 0 && r.body.int("MGID").is_some() && heard && !own,
        format!("{} heard {heard}, echoed {own}", error_name(r.error)));
    report.check("sendMessage: a line within 400 ms of the last is dropped", r2.error == 0 && !flood, "");
    std::thread::sleep(Duration::from_millis(500));
    let r = guest.call("MessagingComponent.sendMessage", &chat("echo", 2)).map_err(e)?;
    report.check("sendMessage with the echo flag: the sender gets its own copy", r.error == 0
        && guest.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| said(n, "echo")).is_some(), error_name(r.error));

    // An admin's chat mute (the presence answer's "chat_muted"): the line reaches no one, and the
    // sender gets one RinkSide line saying so, not one per line.
    fake.state.lock().unwrap().chat_muted = vec!["user_6".into()];
    let since = fake.calls("/api/server/presence").len();
    fake.wait("/api/server/presence", 30 * S, |_| fake.calls("/api/server/presence").len() > since)
        .ok_or("no presence after the mute list was set")?;
    let muted_text = "You are muted by an admin: your messages are not sent.";
    let r = guest.call("MessagingComponent.sendMessage", &chat("muted line", 0)).map_err(e)?;
    let notice = guest.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| said(n, muted_text) && n.str("NAME") == Some("RinkSide")).is_some();
    let leaked = host.wait_note("MessagingComponent.NotifyMessage", S, |n| said(n, "muted line")).is_some();
    std::thread::sleep(Duration::from_millis(500));
    let r2 = guest.call("MessagingComponent.sendMessage", &chat("muted again", 0)).map_err(e)?;
    let second = guest.wait_note("MessagingComponent.NotifyMessage", S, |n| said(n, muted_text)).is_some();
    let leaked2 = host.wait_note("MessagingComponent.NotifyMessage", S, |n| said(n, "muted again")).is_some();
    report.check("sendMessage from a chat-muted player: nobody hears it, the sender is told once", r.error == 0 && r2.error == 0
        && notice && !leaked && !leaked2 && !second, format!("notice {notice}, leaked {leaked}/{leaked2}, told again {second}"));
    fake.state.lock().unwrap().chat_muted.clear();
    let since = fake.calls("/api/server/presence").len();
    fake.wait("/api/server/presence", 30 * S, |_| fake.calls("/api/server/presence").len() > since)
        .ok_or("no presence after the mute list was cleared")?;
    std::thread::sleep(Duration::from_millis(500));
    let r = guest.call("MessagingComponent.sendMessage", &chat("unmuted", 0)).map_err(e)?;
    report.check("sendMessage after the mute is lifted: the line reaches the game again", r.error == 0
        && host.wait_note("MessagingComponent.NotifyMessage", 5 * S, |n| said(n, "unmuted")).is_some(), error_name(r.error));

    let r = host.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
    report.check("game list: a lobby that starts leaves it", r.error == 0
        && other.wait_note("GameManager.NotifyGameListUpdate", 5 * S, |n| lists_game(n, list, gid, true)).is_some(), error_name(r.error));

    // The Discord webhook feed (state/events.rs): Blaze posts its events to the match server each second.
    let event = |pred: &dyn Fn(&Json) -> bool| fake.wait("/api/server/events", 10 * S, |c| {
        c.body["events"].as_array().is_some_and(|l| l.iter().any(|ev| pred(ev)))
    }).is_some();
    let g = gid as i64;
    report.check("events: the game's creation, with its host and slot", event(&|ev| ev["kind"] == "game_created"
        && ev["game"] == g && ev["name"] == "user_5" && ev["slot"] == "a"), "");
    report.check("events: a delivered chat line, with its sender, xuid and game id", event(&|ev| ev["kind"] == "chat"
        && ev["text"] == "hello" && ev["name"] == "user_6" && ev["xuid"] == 1006 && ev["where"] == "game" && ev["target"] == g
        && ev["blocked"].is_null()), "");
    report.check("events: a muted player's line, marked blocked", event(&|ev| ev["kind"] == "chat" && ev["text"] == "muted line"
        && ev["blocked"] == "muted by an admin"), "");
    report.check("events: a line dropped by the 400 ms limit is not posted", !event(&|ev| ev["kind"] == "chat" && ev["text"] == "again"), "");
    report.check("events: the match start, with its players", event(&|ev| ev["kind"] == "match_started" && ev["game"] == g
        && ev["players"].as_array().is_some_and(|p| p.len() == 2)), "");

    let r = other.call("GameManager.removePlayer", &Struct::new().with("GID", 987654).with("PID", other.id).with("REAS", REMOVED_PLAYER_LEFT)).map_err(e)?;
    report.check("removePlayer of an unknown game: told it is out, then GAMEMANAGER_ERR_INVALID_GAME_ID", r.error == GM_ERR_INVALID_GAME_ID
        && other.wait_note("GameManager.NotifyPlayerRemoved", 3 * S, |n| n.int("GID") == Some(987654)).is_some(), error_name(r.error));
    let hid = host.id;
    leave(&mut host, gid, hid)?;
    report.check("the host leaves a peer-hosted game: it ends for the others",
        guest.wait_note("GameManager.NotifyGameRemoved", 5 * S, |n| n.int("GID") == Some(gid)).is_some(), "");
    report.check("events: the host leaving and the game's end", event(&|ev| ev["kind"] == "player_left" && ev["game"] == g
        && ev["name"] == "user_5") && event(&|ev| ev["kind"] == "game_ended" && ev["game"] == g), "");

    let r = other.call("GameManager.startMatchmaking", &client::versus_search("cancel")).map_err(e)?;
    let sid = r.body.int("MSID").unwrap_or(-1);
    let st = status(api);
    report.check("GET /status: a search is a queued user", r.error == 0 && st["queuedUsers"].as_u64().is_some_and(|n| n >= 1), st.to_string());
    let r = other.call("GameManager.cancelMatchmaking", &Struct::new().with("MSID", sid)).map_err(e)?;
    report.check("cancelMatchmaking: NotifyMatchmakingFailed SESSION_TERMINATED", r.error == 0
        && other.wait_note("GameManager.NotifyMatchmakingFailed", 5 * S, |n| n.int("MSID") == Some(sid) && n.int("RSLT") == Some(5)).is_some(), error_name(r.error));
    let r = other.call("GameManager.cancelMatchmaking", &Struct::new().with("MSID", sid)).map_err(e)?;
    report.check("cancelMatchmaking with no search: GAMEMANAGER_ERR_UNKNOWN_MATCHMAKING_SESSION_ID", r.error == GM_ERR_UNKNOWN_MATCHMAKING_SESSION_ID, error_name(r.error));
    Ok(())
}

/// The lobby (RoomsComponent): the room list, the Team Play Lobby, a player's room with a password,
/// its chat, a kick with a ban, and the room closing when it empties.
fn rooms(report: &Report, core: SocketAddr, fake: &FakeMatch) -> Result<(), String> {
    let mut a = sign(core, "user_9", 1009)?;
    let mut b = sign(core, "user_10", 1010)?;
    let r = a.call("RoomsComponent.selectViewUpdates", &Struct::new().with("UPDT", 1u32)).map_err(e)?;
    report.check("selectViewUpdates: the view, after the answer", r.error == 0
        && a.wait_note("RoomsComponent.RoomViewAddedNotification", 5 * S, |n| n.int("VWID") == Some(1)).is_some(), error_name(r.error));
    let r = a.call("RoomsComponent.selectCategoryUpdates", &Struct::new().with("VWID", 1u32)).map_err(e)?;
    let cat = a.wait_note("RoomsComponent.RoomCategoryAddedNotification", 5 * S, |n| n.int("CTID") == Some(2)).is_some();
    let lobby = a.wait_note("RoomsComponent.RoomAddedNotification", 5 * S, |n| n.str("NAME") == Some("Team Play Lobby")).is_some();
    report.check("selectCategoryUpdates: its categories and rooms, the Team Play Lobby among them", r.error == 0 && r.body.int("VWID") == Some(1) && cat && lobby,
        format!("{} category {cat} lobby {lobby}", error_name(r.error)));
    let r = a.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", 0u32).with("CTID", 2u32)).map_err(e)?;
    let lobby_id = r.body.strukt("RDAT").and_then(|d| d.int("RMID")).unwrap_or(-1);
    report.check("joinRoom by category: the Team Play Lobby, the member data", r.error == 0
        && r.body.strukt("RDAT").and_then(|d| d.str("NAME")) == Some("Team Play Lobby")
        && r.body.strukt("MDAT").and_then(|m| m.int("BZID")) == Some(a.id as i128), error_name(r.error));

    let r = b.call("RoomsComponent.createRoom", &Struct::new().with("RNAM", " harness room ").with("PASS", "pw").with("RCAP", 8i32).with("CTID", 3u32)
        .with("ATTR", client::str_map(&[]))).map_err(e)?;
    let room = r.body.strukt("RDAT").and_then(|d| d.int("RMID")).unwrap_or(-1);
    report.check("createRoom: hosted by its maker, the name trimmed", r.error == 0 && r.body.strukt("RDAT").and_then(|d| d.str("HNAM")) == Some("user_10")
        && r.body.strukt("RDAT").and_then(|d| d.str("NAME")) == Some("harness room"), error_name(r.error));
    report.check("createRoom: the room list hears of it",
        a.wait_note("RoomsComponent.RoomAddedNotification", 5 * S, |n| n.int("RMID") == Some(room)).is_some(), "");
    let r = a.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "nope")).map_err(e)?;
    report.check("joinRoom with a wrong password: ROOMS_ERR_JOIN_WRONG_PASSWORD", r.error == ROOMS_ERR_JOIN_WRONG_PASSWORD, error_name(r.error));
    let r = a.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "pw")).map_err(e)?;
    let early = a.notes.iter().any(|n| (n.component, n.command) == crate::proto::id("RoomsComponent.RoomMemberJoined"));
    let (aid, bid) = (a.id as i128, b.id as i128);
    let heard_b = a.wait_note("UserSessions.UserAdded", 5 * S, |n| n.strukt("USER").and_then(|u| u.int("ID")) == Some(bid)).is_some()
        && a.wait_note("RoomsComponent.RoomMemberJoined", 5 * S, |n| n.int("BZID") == Some(bid)).is_some();
    let b_heard = b.wait_note("RoomsComponent.RoomMemberJoined", 5 * S, |n| n.int("BZID") == Some(aid)).is_some();
    let left = a.wait_note("RoomsComponent.RoomMemberLeft", 5 * S, |n| n.int("RMID") == Some(lobby_id) && n.int("MBID") == Some(aid)).is_some();
    report.check("joinRoom: the answer first, then each member hears of the other; the last room is left",
        r.error == 0 && !early && heard_b && b_heard && left, format!("{} early {early} {heard_b} {b_heard} left {left}", error_name(r.error)));
    let p = fake.wait("/api/server/presence", 15 * S, |c| c.body["rooms"].as_array().is_some_and(|rs| rs.iter()
        .any(|x| x["name"] == "harness room" && x["locked"] == true && x["members"].as_array().is_some_and(|m| m.len() == 2))));
    report.check("presence: the rooms with their members, a password only as locked", p.is_some(), "");

    let chat = Struct::new()
        .with("ATTR", Value::Map(Map { key: T_INT, val: T_STRING, items: vec![(Value::Int(0xFF02), Value::from("hi room"))] }))
        .with("FLAG", 0u32).with("TYPE", 0x67636874u32).with("TIDS", client::ints(&[room]))
        .with("TTYP", Value::ObjectType(ObjectType { component: 21, ty: 1 }));
    let r = a.call("MessagingComponent.sendMessage", &chat).map_err(e)?;
    report.check("sendMessage to a room: its members hear it", r.error == 0 && b.wait_note("MessagingComponent.NotifyMessage", 5 * S,
        |n| n.strukt("PYLD").map(|p| map_strings(p, "ATTR")).unwrap_or_default().iter().any(|(_, v)| v == "hi room")).is_some(), error_name(r.error));

    let r = a.call("RoomsComponent.kickUser", &Struct::new().with("RMID", room).with("MBID", b.id).with("BANU", true)).map_err(e)?;
    report.check("kickUser by a member who is not the host: ROOMS_ERR_NO_PERMISSION", r.error == ROOMS_ERR_NO_PERMISSION, error_name(r.error));
    let r = b.call("RoomsComponent.kickUser", &Struct::new().with("RMID", room).with("MBID", a.id).with("BANU", true)).map_err(e)?;
    let kicked = a.wait_note("RoomsComponent.RoomKick", 5 * S, |n| n.int("MBID") == Some(aid)).is_some();
    let r2 = a.call("RoomsComponent.joinRoom", &Struct::new().with("RMID", room).with("PASS", "pw")).map_err(e)?;
    report.check("kickUser with a ban: the member told, a rejoin ROOMS_ERR_JOIN_BANNED", r.error == 0 && kicked && r2.error == ROOMS_ERR_JOIN_BANNED,
        format!("{} {kicked} {}", error_name(r.error), error_name(r2.error)));
    let r = b.call("RoomsComponent.leaveRoom", &Struct::new().with("RMID", room)).map_err(e)?;
    report.check("leaveRoom: a player's room that empties closes", r.error == 0 && r.body.int("RMID") == Some(room)
        && a.wait_note("RoomsComponent.RoomRemovedNotification", 5 * S, |n| n.int("RMID") == Some(room)).is_some(), error_name(r.error));
    Ok(())
}

/// What the C# server does with a frame claiming 256 MiB and with a 100,000-deep request.
fn probe_malformed(report: &Report, b: &mut Blaze) -> Json {
    #[cfg(windows)]
    let private = |b: &Blaze| {
        use std::os::windows::io::AsRawHandle;
        let s = crate::metrics::Sampler::start(b.child.as_raw_handle() as usize, Duration::from_millis(50));
        std::thread::sleep(Duration::from_millis(120));
        s.stop().last().map(|x| x.private).unwrap_or(0)
    };
    #[cfg(not(windows))]
    let private = |_: &Blaze| 0u64;
    let mut out = json!({});
    let before = private(b);
    if let Ok(mut c) = Client::connect(b.core) {
        let size: u32 = 256 << 20;
        let h = Header { component: 9, command: 2, msg_type: MSG_MESSAGE, msg_num: 1, options: OPT_JUMBO_FRAME, ..Header::default() };
        let mut bytes = Vec::new();
        h.write(&[], &mut bytes);
        // The header with the jumbo length, then one byte of the "payload".
        bytes.truncate(12);
        bytes[0] = (size >> 8) as u8;
        bytes[1] = size as u8;
        bytes.extend_from_slice(&[(size >> 24) as u8, (size >> 16) as u8, 0]);
        let _ = c.send_raw(&bytes);
        std::thread::sleep(Duration::from_millis(1500));
        let after = private(b);
        let grew = after.saturating_sub(before) / 1048576;
        report.finding("one 15-byte frame header claiming a 256 MiB payload", "transport (BlazeSDK ProtoFireConnection.ReadPacketAsync)",
            format!("private bytes grew {grew} MiB, before sign-in"));
        out["oversized_frame_private_growth_mib"] = json!(grew);
    }
    // 100,000 nested structs in a ping request: BlazeSDK's decoder recurses once per level.
    if let Ok(mut c) = Client::connect(b.core) {
        let mut unit = tag("DEEP").to_vec();
        unit.push(T_STRUCT);
        let payload = unit.repeat(100_000);
        let h = Header { component: 9, command: 2, msg_type: MSG_MESSAGE, msg_num: 1, ..Header::default() };
        let mut bytes = Vec::new();
        h.write(&payload, &mut bytes);
        let _ = c.send_raw(&bytes);
        let exit = b.exited_within(10 * S);
        report.finding("a ping request nesting 100,000 structs", "TDF decoder (BlazeSDK TdfDecoder.ReadTdfStruct recursion)",
            match exit {
                Some(s) => format!("the server process died (exit {:?}): one unauthenticated packet ends every match", s.code()),
                None => "the server survived".to_string(),
            });
        out["deep_nesting_killed_server"] = json!(exit.is_some());
        out["deep_nesting_exit_code"] = json!(exit.and_then(|s| s.code()));
    }
    out
}

pub fn finish(report: Report, started: Instant, probes: Json) -> Json {
    let undecoded = client::DECODE_ERRORS.lock().unwrap().clone();
    report.check("every reply and notification decodes with blaze-proto and the schema", undecoded.is_empty(),
        undecoded.iter().take(5).cloned().collect::<Vec<_>>().join("; "));
    let checks = report.checks.into_inner().unwrap();
    let failed = checks.iter().filter(|c| c["ok"] == false).count();
    json!({
        "passed": checks.len() - failed, "failed": failed, "seconds": started.elapsed().as_secs(),
        "checks": checks, "findings": report.findings.into_inner().unwrap(), "probes": probes,
    })
}
