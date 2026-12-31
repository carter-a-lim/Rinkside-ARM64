//! Results, ratings and records, EASHL clubs, the players/online/lobbies lists and their caches,
//! Blaze presence (also per blue/green slot), the release gate and restart warning, the menus'
//! chat, and the admin dashboard.

use crate::check::{Check, Ctx};
use crate::server::{Opts, Server, KEY};
use crate::udp::Game;
use crate::util::{now_unix, sleep_ms, wait_for, xuid_for, R};
use crate::{ensure, eq, fail};
use serde_json::{json, Value};
use std::path::Path;
use std::time::{Duration, Instant, SystemTime};

const MS: &str = "test_matchserver.MatchServerTest.";

macro_rules! ms {
    ($t:literal) => {
        concat!("test_matchserver.MatchServerTest.", $t)
    };
}

pub fn checks() -> Vec<Check> {
    let _ = MS;
    vec![
        Check { name: "records.players_cache", run: players_cache,
                covers: &[ms!("test_players_list_is_cached"), ms!("test_players_cache_survives_junk_posts")] },
        Check { name: "records.offline_activity", run: offline_activity, covers: &[ms!("test_offline_activity")] },
        Check { name: "records.release_gate", run: release_gate, covers: &[ms!("test_game_ticket_needs_newest_release")] },
        Check { name: "records.results_stats_and_leaderboard", run: results_stats,
                covers: &[ms!("test_results_stats_and_leaderboard")] },
        Check { name: "records.eashl_clubs", run: eashl_clubs, covers: &[ms!("test_eashl_clubs")] },
        Check { name: "records.placement", run: placement, covers: &[ms!("test_placement")] },
        Check { name: "records.leaderboard_periods", run: leaderboard_periods, covers: &[] },
        Check { name: "records.history_h2h_last_ranked", run: history_h2h,
                covers: &[ms!("test_history_head_to_head_and_last_ranked")] },
        Check { name: "records.rebuilt_ranked_only", run: rebuilt_ranked_only, covers: &[ms!("test_records_rebuilt_ranked_only")] },
        Check { name: "records.forfeits", run: forfeits, covers: &[ms!("test_forfeits")] },
        Check { name: "records.forfeit_keeps_the_score", run: forfeit_score, covers: &[ms!("test_forfeit_keeps_the_score")] },
        Check { name: "records.server_results", run: server_results, covers: &[ms!("test_server_results")] },
        Check { name: "records.server_posts_idempotent", run: idempotent, covers: &[ms!("test_server_posts_idempotent")] },
        Check { name: "records.online_players", run: online_players, covers: &[ms!("test_online_players")] },
        Check { name: "records.online_cached", run: online_cached, covers: &[ms!("test_online_is_cached")] },
        Check { name: "records.lobbies", run: lobbies, covers: &[ms!("test_lobbies")] },
        Check { name: "records.admin_dashboard", run: admin_dashboard, covers: &[ms!("test_admin_dashboard")] },
        Check { name: "records.admin_routes", run: admin_routes, covers: &[] },
        Check { name: "records.global_chat", run: global_chat, covers: &[ms!("test_global_chat")] },
        Check { name: "records.restart_warning", run: restart_warning, covers: &[ms!("test_restart_warning")] },
        Check { name: "records.no_player_results", run: no_player_results,
                covers: &[ms!("test_players_cannot_queue_or_report_results")] },
        Check { name: "records.routes", run: routes, covers: &[] },
        Check { name: "slots.merge", run: slots_merge, covers: &["test_slots.PresenceSlotsTest.test_slots_merge"] },
        Check { name: "slots.quiet_slot_expires", run: quiet_slot_expires,
                covers: &["test_slots.PresenceSlotsTest.test_a_quiet_slot_expires"] },
        Check { name: "slots.rooms_and_games_kept_per_slot", run: rooms_games_per_slot,
                covers: &["test_slots.PresenceSlotsTest.test_rooms_and_games_kept_per_slot"] },
        Check { name: "slots.slot_from_header_or_body", run: slot_header_or_body,
                covers: &["test_slots.PresenceRouteSlotsTest.test_slot_from_header_or_body"] },
        Check { name: "slots.no_slot", run: no_slot, covers: &["test_slots.PresenceRouteSlotsTest.test_no_slot_is_todays_behaviour"] },
        Check { name: "slots.draining_and_outdated", run: draining_and_outdated,
                covers: &["test_slots.PresenceRouteSlotsTest.test_outdated_in_the_answer",
                          "test_slots.UpdateNoticeTest.test_draining_and_outdated_players"] },
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[
    ("test_slots.PresenceSlotsTest.test_snapshot_round_trip",
     "Presence.snapshot()/load() is the internal format the api hands a --role tunnel process; its effect (voice and \
      invites in a tunnel process from the api's presence) is what the tunnel module's split checks observe"),
];

// --- helpers ------------------------------------------------------------------------------------

const GAME: &str = r#"{"id": "501", "mode": "Versus", "players": ["Ann_1", "Ben_1"], "playing": true}"#;

fn game501() -> Value {
    serde_json::from_str(GAME).unwrap()
}

fn result(s: &Server, id: &str, host: &str, guest: &str, hs: i64, gs: i64, mode: &str) -> R<(u16, Value)> {
    s.key_post("/api/server/results", json!({"match_id": id, "mode": mode, "host": host, "guest": guest,
                                              "host_score": hs, "guest_score": gs}))
}

fn ranked(s: &Server, id: &str, host: &str, guest: &str, hs: i64, gs: i64) -> R<Value> {
    let (st, b) = result(s, id, host, guest, hs, gs, "ranked_versus")?;
    eq!(st, 200, "result {id}: {b}");
    Ok(b)
}

fn player(s: &Server, name: &str) -> R<Value> {
    let (st, b) = s.get(&format!("/api/players/{name}"))?;
    eq!(st, 200, "player {name}: {b}");
    Ok(b)
}

fn presence(s: &Server, body: Value, slot: Option<&str>) -> R<Value> {
    let mut h = vec![("X-Server-Key", KEY)];
    if let Some(sl) = slot {
        h.push(("X-Blaze-Slot", sl));
    }
    let (st, b) = s.call("POST", "/api/server/presence", Some(&body), None, &h)?;
    eq!(st, 200, "presence: {b}");
    Ok(b)
}

/// username -> status, from /api/players.
fn statuses(s: &Server) -> R<Value> {
    let mut m = serde_json::Map::new();
    for p in s.get("/api/players")?.1["players"].as_array().cloned().unwrap_or_default() {
        m.insert(p["username"].as_str().unwrap_or("").to_string(), p["status"].clone());
    }
    Ok(Value::Object(m))
}

fn field(list: &Value, key: &str) -> Vec<Value> {
    list.as_array().map(|a| a.iter().map(|x| x[key].clone()).collect()).unwrap_or_default()
}

fn strs(list: &Value, key: &str) -> Vec<String> {
    field(list, key).into_iter().map(|v| v.as_str().map(str::to_string).unwrap_or_else(|| v.to_string())).collect()
}

fn rank_for_rating(r: f64) -> &'static str {
    match r {
        r if r >= 1500.0 => "Hall of Fame",
        r if r >= 1300.0 => "All-Star",
        r if r >= 1100.0 => "Starter",
        r if r >= 900.0 => "Prospect",
        _ => "Rookie",
    }
}

/// Stops the server, changes its database (the file both implementations share), starts it again.
pub(crate) fn edit_db(s: &mut Server, sql: &str) -> R {
    s.stop();
    {
        let db = rusqlite::Connection::open(&s.db)?;
        db.execute_batch(sql)?;
    }
    s.restart()
}

/// The corner notice for a player: (title, text).
fn notice(s: &Server, version: &str, token: Option<&str>) -> R<(String, String)> {
    let (st, b) = s.call("GET", &format!("/api/release?version={version}&platform=windows"), None, token, &[])?;
    eq!(st, 200, "release: {b}");
    Ok((b["title"].as_str().unwrap_or("?").into(), b["notice"].as_str().unwrap_or("?").into()))
}

/// Publishes a release as publish_update.ps1 writes it (BOM included), with an mtime of `stamp`.
fn publish(folder: &Path, version: &str, stamp: u64) -> R {
    std::fs::create_dir_all(folder)?;
    let p = folder.join("manifest.json");
    std::fs::write(&p, format!("\u{feff}{}", json!({"version": version, "files": []})))?;
    std::fs::File::options().write(true).open(&p)?
        .set_modified(SystemTime::UNIX_EPOCH + Duration::from_secs(stamp))?;
    Ok(())
}

fn verified(s: &Server, xuid: u64) -> R<bool> {
    let (st, b) = s.key_get(&format!("/api/server/verify?xuid={xuid}&ip=127.0.0.1"))?;
    eq!(st, 200, "verify: {b}");
    Ok(b["verified"] == json!(true))
}

/// A verified game in the tunnel for a signed-in player (ticket from `ticket_body`).
fn game_for(s: &Server, token: &str, name: &str, ticket_body: Value) -> R<Game> {
    let t = s.ticket(token, ticket_body)?;
    let g = Game::join(s.tunnel_port, xuid_for(name), &t)?;
    ensure!(wait_for(Duration::from_secs(5), || verified(s, xuid_for(name)).unwrap_or(false)), "{name} not verified");
    Ok(g)
}

/// Keeps posting `body` (every 8 s) until `secs` have passed, so the report stays fresh.
fn hold_presence(s: &Server, body: &Value, slot: Option<&str>, secs: u64) -> R {
    let end = Instant::now() + Duration::from_secs(secs);
    while Instant::now() < end {
        presence(s, body.clone(), slot)?;
        std::thread::sleep(Duration::from_secs(8).min(end.saturating_duration_since(Instant::now())));
    }
    Ok(())
}

// --- caches -------------------------------------------------------------------------------------

/// At production settings a registration (a write) shows in /api/players at the next rebuild,
/// which comes no sooner than PLAYERS_REBUILD_MIN (1 s) after the last; posts to no route are
/// writes too and must not force a rebuild each.
fn players_cache(c: &Ctx) -> R {
    let s = c.start(Opts::production())?;
    s.register("Old_1")?;
    for attempt in 0..3 {
        let t0 = Instant::now();
        eq!(s.get("/api/players")?.0, 200);
        let name = format!("Newcomer_{attempt}");
        s.register(&name)?;
        let mut cached = true;
        for _ in 0..3 {
            eq!(s.post("/api/no-such-route", json!({}))?.0, 404);
            let names = strs(&s.get("/api/players")?.1["players"], "username");
            if t0.elapsed() >= Duration::from_millis(900) {
                cached = false; // too slow a machine to tell; try again
                break;
            }
            ensure!(!names.contains(&name), "{name} shown before the rebuild floor: {names:?}");
        }
        sleep_ms(1100);
        let names = strs(&s.get("/api/players")?.1["players"], "username");
        ensure!(names.contains(&name), "{name} missing after the floor: {names:?}");
        if cached {
            return Ok(());
        }
    }
    fail!("the requests were never fast enough to see the cache")
}

/// /api/online is built at most every ONLINE_CACHE_TTL (2 s); /api/summary counts now.
fn online_cached(c: &Ctx) -> R {
    let s = c.start(Opts::production())?;
    let token = s.register("Alice")?;
    eq!(s.get("/api/online")?.1["players"], json!([]));
    let t0 = Instant::now();
    s.get_t("/api/online", &token)?;
    let still = s.get("/api/online")?.1["players"].clone();
    if t0.elapsed() < Duration::from_millis(1500) {
        eq!(still, json!([]), "the answer built before");
    }
    eq!(s.get("/api/summary")?.1["players_online"], json!(1), "counted now");
    sleep_ms(2100);
    eq!(strs(&s.get("/api/online")?.1["players"], "username"), vec!["Alice".to_string()]);
    Ok(())
}

// --- the release gate -----------------------------------------------------------------------------

fn release_gate(c: &Ctx) -> R {
    // No --updates folder: any launcher gets a ticket.
    {
        let s = c.server()?;
        let t = s.register("Alice_1")?;
        eq!(s.post_t("/api/game-ticket", json!({}), &t)?.0, 200);
        eq!(s.post_t("/api/game-ticket", json!({"version": "0.0.1", "platform": "windows"}), &t)?.0, 200);
    }
    let mut s = c.server()?;
    s.stop();
    let updates = s.dir.join("updates");
    std::fs::create_dir_all(updates.join("linux"))?;
    s.opts.args.extend(["--updates".to_string(), updates.to_string_lossy().into()]);
    s.restart()?;
    let mut stamp = 1_000_000u64;
    let mut pub_ = |folder: &Path, v: &str| {
        stamp += 10;
        publish(folder, v, stamp)
    };
    let token = s.register("Bob_1")?;
    let ticket = |body: Value| s.post_t("/api/game-ticket", body, &token);
    // Nothing published yet: no check.
    eq!(ticket(json!({"version": "0.1.0", "platform": "windows"}))?.0, 200);
    pub_(&updates, "0.17.1")?;
    pub_(&updates.join("linux"), "0.17.0")?;
    eq!(ticket(json!({"version": "0.17.1", "platform": "windows"}))?.0, 200);
    eq!(ticket(json!({"version": "0.17.2", "platform": "windows"}))?.0, 200);
    let (st, b) = ticket(json!({"version": "0.17.0", "platform": "windows"}))?;
    eq!(st, 426);
    ensure!(b["error"].as_str().unwrap_or("").contains("0.17.1"), "{b}");
    eq!(ticket(json!({"version": "dev", "platform": "windows"}))?.0, 426);
    eq!(ticket(json!({"version": "0.17.0", "platform": "linux"}))?.0, 200);
    // 0.9 < 0.17: numbers, not text.
    eq!(ticket(json!({"version": "0.9.9", "platform": "linux"}))?.0, 426);
    // A launcher from before the check: fine until both channels moved past 0.17.0.
    eq!(ticket(json!({}))?.0, 200);
    pub_(&updates.join("linux"), "0.17.1")?;
    eq!(ticket(json!({}))?.0, 426);
    eq!(ticket(json!({"version": "0.17.1", "platform": "linux"}))?.0, 200);
    eq!(s.get("/api/release?platform=linux")?.1["latest"], json!("0.17.1"));

    // Games already running when a release comes out: named in the presence answer (lower
    // case), refused at the Blaze sign-in, and told in the chat once.
    let carl = s.register("Carl_1")?;
    let v = json!({"version": "0.17.1", "platform": "windows"});
    let _gb = game_for(&s, &token, "Bob_1", v.clone())?;
    let _gc = game_for(&s, &carl, "Carl_1", v)?;
    eq!(presence(&s, json!({"players": {}}), None)?["outdated"], json!([]));
    pub_(&updates, "0.17.2")?;
    eq!(presence(&s, json!({"players": {}}), None)?["outdated"], json!(["bob_1", "carl_1"]));
    ensure!(!verified(&s, xuid_for("Bob_1"))?, "an outdated game still verifies");
    ensure!(s.get("/api/release?version=0.17.1&platform=windows")?.1["notice"].as_str().unwrap_or("").contains("0.17.2"));
    eq!(s.get("/api/release?version=0.17.2&platform=windows")?.1["notice"], json!(""));
    let lines = s.get_t("/api/chat?after=0", &token)?.1["messages"].clone();
    eq!(strs(&lines, "from"), vec!["RinkSide".to_string()]);
    ensure!(lines[0]["text"].as_str().unwrap_or("").contains("0.17.2"), "{lines}");
    presence(&s, json!({"players": {}}), None)?; // said once
    eq!(s.get_t("/api/chat?after=0", &token)?.1["messages"].as_array().map(|a| a.len()), Some(1));
    // "rinkside" is the server's own name in the chat.
    eq!(s.post("/api/register", json!({"username": "rinkSIDE", "password": "whatever123"}))?.0, 409);
    Ok(())
}

// --- results and records ----------------------------------------------------------------------------

fn results_stats(c: &Ctx) -> R {
    let s = c.server()?;
    for n in ["HostA", "GuestB", "GuestC"] {
        s.register(n)?;
    }
    // Scores are validated; equal ratings move 16 each way.
    eq!(result(&s, "r1", "HostA", "GuestB", -1, 1, "ranked_versus")?.0, 400);
    eq!(result(&s, "r1", "HostA", "GuestB", 100, 1, "ranked_versus")?.0, 400);
    eq!(result(&s, "r1", "HostA", "GuestB", 3, 1, "nope")?.0, 400);
    eq!(result(&s, "r1", "HostA", "hosta", 3, 1, "ranked_versus")?.0, 400, "a player can't play themselves");
    eq!(ranked(&s, "r1", "HostA", "GuestB", 3, 1)?, json!({"status": "confirmed"}));
    let m = s.get("/api/matches/r1")?.1;
    eq!((m["status"].clone(), m["host"].clone(), m["guest"].clone(), m["host_score"].clone()),
        (json!("confirmed"), json!("HostA"), json!("GuestB"), json!(3)));
    // Every account, also those without games (the game's Community leaderboard), best first.
    let everyone = s.get("/api/players")?.1["players"].clone();
    eq!(strs(&everyone, "username"), vec!["HostA", "GuestC", "GuestB"]);
    eq!(field(&everyone, "rating"), vec![json!(1016), json!(1000), json!(984)]);
    eq!(field(&everyone, "wins"), vec![json!(1), json!(0), json!(0)]);
    eq!(field(&everyone, "rank"), vec![json!("Unranked"); 3], "one game is no placement");
    // Not placed yet: off the ranked leaderboard.
    eq!(s.get("/api/leaderboard?mode=ranked_versus")?.1["players"], json!([]));
    for i in 2..=5 {
        ranked(&s, &format!("r{i}"), "HostA", "GuestB", 3, 1)?;
    }
    let board = s.get("/api/leaderboard?mode=ranked_versus")?.1;
    eq!(strs(&board["players"], "username"), vec!["HostA", "GuestB"]);
    eq!(board["placement_games"], json!(5));
    let r = board["players"][0]["rating"].as_f64().unwrap_or(0.0);
    eq!(board["players"][0]["rank"], json!(rank_for_rating(r)));
    // Unranked (casual Versus): off the record entirely.
    eq!(result(&s, "v1", "HostA", "GuestC", 2, 4, "versus")?.1["status"], json!("confirmed"));
    let host = player(&s, "HostA")?;
    eq!((host["games"].clone(), host["wins"].clone(), host["losses"].clone(), host["goals_for"].clone(),
         host["goals_against"].clone()), (json!(5), json!(5), json!(0), json!(15), json!(5)));
    eq!(player(&s, "GuestC")?["games"], json!(0));
    eq!(strs(&host["recent"], "mode"), vec!["ranked_versus"; 5], "ranked only");
    eq!(player(&s, "GuestB")?["games"], json!(5));
    eq!(s.get("/api/players/Nobody")?.0, 404);
    // The casual leaderboard: by wins, any games.
    let casual = s.get("/api/leaderboard?mode=versus")?.1;
    eq!(casual["mode"], json!("versus"));
    Ok(())
}

fn eashl_clubs(c: &Ctx) -> R {
    let s = c.server()?;
    let club = |id: &str, home: Value, away: Value, ot: bool, key: &str| {
        s.call("POST", "/api/server/club-game", Some(&json!({"game_id": id, "home": home, "away": away, "overtime": ot})),
               None, &[("X-Server-Key", key)])
    };
    let (a, b) = (json!({"id": 1, "name": "Ducks", "score": 2}), json!({"id": 2, "name": "Kings", "score": 1}));
    let with = |v: &Value, score: i64| {
        let mut v = v.clone();
        v["score"] = json!(score);
        v
    };
    eq!(club("g1", a.clone(), b.clone(), false, "wrong")?.0, 403);
    eq!(club("g1", a.clone(), b.clone(), false, KEY)?.1["status"], json!("recorded"));
    eq!(club("g1", a.clone(), b.clone(), false, KEY)?.1["status"], json!("already recorded"));
    eq!(club("g2", with(&b, 4), with(&a, 3), true, KEY)?.1["status"], json!("recorded"));
    eq!(club("g3", a.clone(), with(&a, 3), false, KEY)?.0, 400, "a club can't play itself");
    eq!(club("g3", a.clone(), with(&b, 2), false, KEY)?.0, 400, "no winner");
    eq!(club("g3", json!(5), b.clone(), false, KEY)?.0, 400, "not an object");
    eq!(club("g3", json!({"id": 0, "name": "X", "score": 1}), b.clone(), false, KEY)?.0, 400, "club id");
    eq!(club("g3", with(&a, 100), b.clone(), false, KEY)?.0, 400, "score range");
    let board = s.get("/api/eashl")?.1;
    let clubs = &board["clubs"];
    eq!(strs(clubs, "name"), vec!["Ducks", "Kings"]);
    eq!((field(clubs, "wins"), field(clubs, "losses"), field(clubs, "otl"), field(clubs, "points")),
        (vec![json!(1), json!(1)], vec![json!(0), json!(1)], vec![json!(1), json!(0)], vec![json!(3), json!(2)]));
    let games = &board["games"];
    eq!((strs(games, "home"), field(games, "home_score"), field(games, "overtime")),
        (vec!["Kings".to_string(), "Ducks".to_string()], vec![json!(4), json!(2)], vec![json!(1), json!(0)]));
    Ok(())
}

fn placement(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("NewA")?;
    s.register("NewB")?;
    for i in 0..4 {
        ranked(&s, &format!("p{i}"), "NewA", "NewB", 3, 1)?;
    }
    let a = player(&s, "NewA")?;
    eq!((a["rank"].clone(), a["placement"].clone()), (json!("Unranked"), json!({"played": 4, "required": 5})));
    ensure!(a["rating"].as_f64().unwrap_or(0.0) > 1000.0, "placement games still move the rating");
    eq!(s.get("/api/leaderboard?mode=ranked_versus")?.1["players"], json!([]));
    ranked(&s, "p4", "NewA", "NewB", 3, 1)?;
    let a = player(&s, "NewA")?;
    eq!(a["placement"], json!({"played": 5, "required": 5}));
    let rank = rank_for_rating(a["rating"].as_f64().unwrap_or(0.0));
    eq!(a["rank"], json!(rank));
    let community = s.get("/api/players")?.1["players"].clone();
    let find = |n: &str| community.as_array().and_then(|a| a.iter().find(|p| p["username"] == json!(n)).cloned()).unwrap_or_default();
    eq!(find("NewA")["rank"], json!(rank));
    eq!(strs(&s.get("/api/leaderboard?mode=ranked_versus")?.1["players"], "username"), vec!["NewA", "NewB"]);
    // Unranked versus games never count toward placement.
    s.register("NewC")?;
    result(&s, "v0", "NewC", "NewA", 1, 0, "versus")?;
    eq!(player(&s, "NewC")?["placement"]["played"], json!(0));
    let community = s.get("/api/players")?.1["players"].clone();
    let c3 = community.as_array().and_then(|a| a.iter().find(|p| p["username"] == json!("NewC")).cloned()).unwrap_or_default();
    eq!((c3["rank"].clone(), c3["placement"].clone()), (json!("Unranked"), json!({"played": 0, "required": 5})));
    Ok(())
}

/// The ranked board of this week and month, and its leaders' tags, with no Blaze to ask for EASHL's
/// (the Blaze half, end to end: rinkside-blaze-harness leaders).
fn leaderboard_periods(c: &Ctx) -> R {
    if c.imp.kind != crate::server::Kind::Rust {
        return Ok(()); // the Rust server's only
    }
    let mut s = c.server()?;
    for n in ["Lb_A", "Lb_B", "Lb_C", "Lb_D", "Lb_E"] {
        s.register(n)?;
    }
    for (id, host, guest) in [("w0", "Lb_A", "Lb_B"), ("w1", "Lb_A", "Lb_B"), ("w2", "Lb_C", "Lb_B"), ("w3", "Lb_D", "Lb_B"), ("w4", "Lb_E", "Lb_B")] {
        ranked(&s, id, host, guest, 3, 1)?;
    }
    result(&s, "cas", "Lb_E", "Lb_A", 9, 0, "versus")?;
    // w0 a second before the week, w1 at its first second; w4 a second before the month.
    let day = now_unix() as i64 / 86400;
    let week = (day - (day + 3) % 7) * 86400;
    let month: i64 = rusqlite::Connection::open(&s.db)?.query_row("SELECT strftime('%s', strftime('%Y-%m-01', 'now')) + 0", [], |r| r.get(0))?;
    edit_db(&mut s, &format!("UPDATE matches SET resolved_at = {} WHERE id = 'w0'; UPDATE matches SET resolved_at = {week} WHERE id = 'w1'; \
                              UPDATE matches SET resolved_at = {} WHERE id = 'w4';", week - 1, month.min(week) - 1))?;
    let board = |p: &str| -> R<Value> {
        let (st, b) = s.get(&format!("/api/leaderboard?period={p}"))?;
        eq!(st, 200, "{p}: {b}");
        Ok(b["players"].clone())
    };
    let w = board("week")?;
    let games = |b: &Value| -> Vec<(String, i64)> {
        let mut v: Vec<_> = strs(b, "username").into_iter().zip(field(b, "games").iter().map(|g| g.as_i64().unwrap_or(-1))).collect();
        v.sort();
        v
    };
    eq!(games(&w), [("Lb_A", 1), ("Lb_B", 3), ("Lb_C", 1), ("Lb_D", 1)].map(|(n, g)| (n.to_string(), g)).to_vec(), "ranked games since Monday 00:00 UTC");
    ensure!(field(&w, "change").windows(2).all(|x| x[0].as_i64() >= x[1].as_i64()), "by the rating gained: {w}");
    eq!(w[3]["username"], json!("Lb_B"));
    let m = games(&board("month")?);
    ensure!(!m.iter().any(|x| x.0 == "Lb_E"), "a game before the month: {m:?}");
    eq!(m.iter().find(|x| x.0 == "Lb_A").map(|x| x.1), Some(1 + (week > month) as i64), "{m:?}");
    eq!(board("all")?, s.get("/api/leaderboard")?.1["players"], "all is the board without a period");
    for q in ["period=year", "period=week&mode=versus"] {
        eq!(s.get(&format!("/api/leaderboard?{q}"))?.0, 400, "{q}");
    }
    // Without Blaze: the ranked boards' leaders still have their colours, at once.
    let t = Instant::now();
    let a = player(&s, "Lb_C")?;
    ensure!(a["leader"].as_array().is_some_and(|l| !l.is_empty()) && a["tag"]["glow"].is_i64(), "{a}");
    let b = player(&s, "Lb_B")?;
    // The only one placed, so first of all time; a rating lost leads no week or month.
    eq!(b["leader"], json!([{"place": 1, "period": "all", "board": "Ranked Versus"}]));
    let online = s.get("/api/online")?.1;
    eq!(online["leaders"]["Lb_C"], a["tag"], "the menus' colour is the ice's");
    ensure!(online["leaders"].get("Lb_E").is_none() || month < week, "{online}");
    ensure!(t.elapsed() < Duration::from_secs(3), "waited for a Blaze that isn't there: {:?}", t.elapsed());
    eq!(s.get("/api/eashl/players?period=week")?.0, 503);
    eq!(s.get("/api/eashl/players?period=nope")?.0, 400);
    Ok(())
}

fn history_h2h(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("Alpha")?;
    s.register("Beta")?;
    eq!(s.get("/api/players/Alpha/last-ranked")?.0, 404);
    eq!(s.get("/api/players/Nobody/history")?.0, 404);
    for i in 0..6 {
        ranked(&s, &format!("h{i}"), "Alpha", "Beta", 4, 1)?;
    }
    ranked(&s, "h6", "Beta", "Alpha", 3, 0)?;
    result(&s, "v0", "Alpha", "Beta", 2, 2, "versus")?;
    let history = s.get("/api/players/Alpha/history")?.1;
    let points = history["points"].as_array().cloned().unwrap_or_default();
    eq!(points.len(), 7, "ranked games only");
    eq!(points[0]["change"], json!(16));
    eq!(points[6]["rating"], player(&s, "Alpha")?["rating"]);
    let h2h = s.get("/api/players/alpha/vs/BETA")?.1;
    eq!(["player", "opponent", "games", "wins", "losses", "draws"].map(|k| h2h[k].clone()),
        [json!("Alpha"), json!("Beta"), json!(7), json!(6), json!(1), json!(0)], "ranked only");
    eq!(s.get("/api/players/Alpha/vs/Nobody")?.0, 404);
    let last = s.get("/api/players/Alpha/last-ranked")?.1;
    ensure!(last["change"].as_f64().unwrap_or(0.0) < 0.0, "{last}");
    let rating = last["rating"].as_f64().unwrap_or(0.0);
    eq!((last["rank"].clone(), last["promoted"].clone(), last["forfeit"].clone()),
        (json!(rank_for_rating(rating)), json!(false), json!(false)));
    eq!(last["next_rank"], json!("Starter"));
    eq!(last["to_next"].as_f64().map(|x| x.round()), Some((1100.0 - rating).round()));
    // Gamma's 5th ranked game placed it: a promotion out of Unranked.
    s.register("Gamma")?;
    s.register("Delta")?;
    for i in 0..5 {
        ranked(&s, &format!("g{i}"), "Gamma", "Delta", 5, 0)?;
    }
    let g = s.get("/api/players/Gamma/last-ranked")?.1;
    eq!((g["rank_before"].clone(), g["rank"].clone(), g["promoted"].clone()), (json!("Unranked"), json!("Prospect"), json!(true)));
    Ok(())
}

fn rebuilt_ranked_only(c: &Ctx) -> R {
    // A database from before records were ranked-only: casual games on the record.
    let mut s = c.server()?;
    s.register("Old1")?;
    s.register("Old2")?;
    ranked(&s, "r0", "Old1", "Old2", 3, 1)?;
    ranked(&s, "r1", "Old2", "Old1", 2, 2)?;
    result(&s, "v0", "Old1", "Old2", 0, 5, "versus")?;
    let rating = player(&s, "Old2")?["rating"].clone();
    edit_db(&mut s, "UPDATE stats SET games = games + 1, wins = wins + 1, goals_for = goals_for + 5 \
                     WHERE user_id = (SELECT id FROM users WHERE username = 'Old2'); PRAGMA user_version = 0;")?;
    let o = player(&s, "Old2")?;
    eq!(["rating", "games", "wins", "losses", "draws", "goals_for", "goals_against"].map(|k| o[k].clone()),
        [rating, json!(2), json!(0), json!(1), json!(1), json!(3), json!(5)]);
    let db = rusqlite::Connection::open(&s.db)?;
    let v: i64 = db.query_row("PRAGMA user_version", [], |r| r.get(0))?;
    eq!(v, 1);
    Ok(())
}

fn forfeits(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("Stayer")?;
    s.register("Quitter")?;
    let forfeit = |id: &str, elapsed: Value, quitter: &str| {
        s.key_post("/api/server/forfeit", json!({"match_id": id, "mode": "ranked_versus", "quitter": quitter,
                                                  "opponent": "Stayer", "elapsed": elapsed}))
    };
    eq!(s.call("POST", "/api/server/forfeit", Some(&json!({})), None, &[("X-Server-Key", "no")])?.0, 403);
    eq!(forfeit("f0", json!(-1), "Quitter")?.0, 400);
    eq!(forfeit("f0", json!("soon"), "Quitter")?.0, 400);
    eq!(forfeit("f0", json!(true), "Quitter")?.0, 400);
    eq!(forfeit("f0", json!(100), "stayer")?.0, 400, "a player can't play themselves");
    eq!(s.key_post("/api/server/forfeit", json!({"match_id": "f0", "mode": "x", "quitter": "Quitter",
                                                  "opponent": "Stayer", "elapsed": 100}))?.0, 400);
    // Early disconnect: voided, nobody's record changes.
    eq!(forfeit("f1", json!(29.5), "Quitter")?.1["status"], json!("voided"));
    for n in ["Stayer", "Quitter"] {
        let p = player(&s, n)?;
        eq!((p["games"].clone(), p["rating"].clone()), (json!(0), json!(1000)), "{n}");
    }
    eq!(s.get("/api/matches/f1")?.1["status"], json!("voided"));
    // Rage quit after the grace period: a loss for the quitter.
    eq!(forfeit("f2", json!(600), "Quitter")?.1["status"], json!("forfeit"));
    let (st, q) = (player(&s, "Stayer")?, player(&s, "Quitter")?);
    eq!((st["wins"].clone(), q["losses"].clone()), (json!(1), json!(1)));
    eq!((st["rating"].clone(), q["rating"].clone()), (json!(1016), json!(984)));
    eq!(q["placement"]["played"], json!(1));
    // The game's own result for the same match doesn't count twice; a forfeit for a reported
    // match stands as reported.
    eq!(result(&s, "f2", "Stayer", "Quitter", 0, 5, "ranked_versus")?.1["status"], json!("already recorded"));
    ranked(&s, "f3", "Stayer", "Quitter", 2, 1)?;
    eq!(forfeit("f3", json!(900), "Quitter")?.1["status"], json!("already recorded"));
    eq!(forfeit("f4", json!(900), "Nobody")?.1["status"], json!("no account Nobody"));
    // Both games dropped together: voided, records unchanged.
    let (st, b) = s.key_post("/api/server/forfeit", json!({"match_id": "f5", "mode": "ranked_versus", "quitter": "Quitter",
                                                            "opponent": "Stayer", "elapsed": 900, "no_forfeit": true}))?;
    eq!((st, b["status"].clone()), (200, json!("voided")));
    eq!((player(&s, "Stayer")?["games"].clone(), player(&s, "Quitter")?["games"].clone()), (json!(2), json!(2)));
    Ok(())
}

/// A forfeit is saved with the score both players' games showed (POST /api/live with their side)
/// when the player who stayed was ahead; any doubt saves 1-0. Not checked here: a scoreboard
/// older than FORFEIT_SCORE_TTL (120 s; the Python test moves the clock instead of waiting).
fn forfeit_score(c: &Ctx) -> R {
    let s = c.server()?;
    let mut tok = std::collections::HashMap::new();
    for n in ["Stayer", "Quitter", "Silent"] {
        tok.insert(n, s.register(n)?);
    }
    let board = |side: Option<&str>, away_score: i64, home_score: i64, away: &str| {
        let mut b = json!({"away": away, "home": "MTL", "away_score": away_score, "home_score": home_score,
                           "period": "2nd", "clock": "7:37"});
        if let Some(side) = side {
            b["side"] = json!(side);
        }
        b
    };
    let live = |name: &str, b: Value| -> R {
        eq!(s.post_t("/api/live", b, &tok[name])?.0, 200);
        Ok(())
    };
    let forfeit = |id: &str, stayer: &str, quitter: &str| -> R<(Value, Value)> {
        let (st, b) = s.key_post("/api/server/forfeit", json!({"match_id": id, "mode": "ranked_versus", "quitter": quitter,
                                                                "opponent": stayer, "elapsed": 900}))?;
        eq!((st, b["status"].clone()), (200, json!("forfeit")), "{id}");
        let m = s.get(&format!("/api/matches/{id}"))?.1;
        eq!((m["host"].clone(), m["guest"].clone()), (json!(stayer), json!(quitter)), "{id}");
        Ok((m["host_score"].clone(), m["guest_score"].clone()))
    };
    let both = |id: &str, stayer: Value, quitter: Value| -> R<(Value, Value)> {
        live("Stayer", stayer)?;
        live("Quitter", quitter)?;
        forfeit(id, "Stayer", "Quitter")
    };
    let score = |a: i64, b: i64| (json!(a), json!(b));
    // The stayer home (MTL) and up 12-1; then away.
    eq!(both("s1", board(Some("home"), 1, 12, "TOR"), board(Some("away"), 1, 12, "TOR"))?, score(12, 1));
    eq!(both("s2", board(Some("away"), 4, 2, "TOR"), board(Some("home"), 4, 2, "TOR"))?, score(4, 2));
    // The games disagree: each team's lower count.
    eq!(both("s3", board(Some("home"), 1, 9, "TOR"), board(Some("away"), 1, 8, "TOR"))?, score(8, 1));
    eq!(both("s4", board(Some("home"), 3, 99, "TOR"), board(Some("away"), 1, 5, "TOR"))?, score(5, 1));
    // Not ahead on the agreed score: 1-0.
    eq!(both("s5", board(Some("home"), 2, 2, "TOR"), board(Some("away"), 2, 2, "TOR"))?, score(1, 0));
    eq!(both("s6", board(Some("home"), 5, 3, "TOR"), board(Some("away"), 5, 3, "TOR"))?, score(1, 0));
    eq!(both("s7", board(Some("home"), 1, 3, "TOR"), board(Some("away"), 3, 1, "TOR"))?, score(1, 0));
    // No side from one or both games (an older game), or both claiming the same side: 1-0.
    eq!(both("s10", board(None, 1, 12, "TOR"), board(None, 1, 12, "TOR"))?, score(1, 0));
    eq!(both("s11", board(Some("home"), 1, 12, "TOR"), board(None, 1, 12, "TOR"))?, score(1, 0));
    eq!(both("s12", board(Some("home"), 1, 12, "TOR"), board(Some("home"), 1, 12, "TOR"))?, score(1, 0));
    // A scoreboard of other teams (another game): 1-0.
    eq!(both("s13", board(Some("home"), 1, 12, "TOR"), board(Some("away"), 1, 12, "BOS"))?, score(1, 0));
    // Only one game's scoreboard (Silent never sent one): 1-0.
    live("Stayer", board(Some("home"), 1, 12, "TOR"))?;
    live("Quitter", board(Some("away"), 1, 12, "TOR"))?;
    eq!(forfeit("s8", "Stayer", "Silent")?, score(1, 0));
    eq!(forfeit("s9", "Silent", "Quitter")?, score(1, 0));
    // A bad side is refused.
    eq!(s.post_t("/api/live", board(Some("left"), 1, 1, "TOR"), &tok["Stayer"])?.0, 400);
    // The saved goals are on the records: 12+4+8+5 from s1-s4 and 1 from each of s5-s7, s10-s13
    // and s8 for Stayer.
    let st = player(&s, "Stayer")?;
    eq!((st["wins"].clone(), st["goals_for"].clone()), (json!(12), json!(12 + 4 + 8 + 5 + 8)));
    // An early leave is still voided, whatever the score.
    let (_, b) = s.key_post("/api/server/forfeit", json!({"match_id": "s16", "mode": "ranked_versus", "quitter": "Quitter",
                                                           "opponent": "Stayer", "elapsed": 10}))?;
    eq!(b["status"], json!("voided"));
    Ok(())
}

fn server_results(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("Home1")?;
    s.register("Away1")?;
    let r = json!({"match_id": "g-1", "mode": "ranked_versus", "host": "home1", "guest": "Away1",
                   "host_score": 1, "guest_score": 0});
    eq!(s.post("/api/server/results", r.clone())?.0, 403);
    eq!(s.call("POST", "/api/server/results", Some(&r), None, &[("X-Server-Key", "wrong")])?.0, 403);
    eq!(s.key_post("/api/server/results", r.clone())?.1["status"], json!("confirmed"));
    // Both games report; the second copy changes nothing.
    eq!(s.key_post("/api/server/results", r.clone())?.1["status"], json!("already recorded"));
    let (home, away) = (player(&s, "Home1")?, player(&s, "Away1")?);
    eq!((home["wins"].clone(), home["games"].clone(), home["goals_for"].clone()), (json!(1), json!(1), json!(1)));
    eq!((away["losses"].clone(), away["goals_against"].clone()), (json!(1), json!(1)));
    ensure!(home["rating"].as_f64() > away["rating"].as_f64());
    let mut unknown = r.clone();
    unknown["match_id"] = json!("g-2");
    unknown["guest"] = json!("Nobody");
    eq!(s.key_post("/api/server/results", unknown)?.1["status"], json!("no account Nobody"));
    let mut boolean = r;
    boolean["match_id"] = json!("g-3");
    boolean["host_score"] = json!(true);
    eq!(s.key_post("/api/server/results", boolean)?.0, 400, "a bool is no score");
    Ok(())
}

fn idempotent(c: &Ctx) -> R {
    // A retried post (same Idempotency-Key) gets the first answer and changes nothing; the key
    // is per endpoint, and a post without one behaves as before.
    let s = c.server()?;
    s.register("Home1")?;
    s.register("Away1")?;
    let h = [("X-Server-Key", KEY), ("Idempotency-Key", "uuid-1")];
    let res = json!({"match_id": "uuid-1", "mode": "ranked_versus", "host": "Home1", "guest": "Away1",
                     "host_score": 1, "guest_score": 0});
    let forf = json!({"match_id": "uuid-1", "mode": "ranked_versus", "quitter": "Away1", "opponent": "Home1", "elapsed": 600});
    let club = json!({"game_id": "uuid-1", "home": {"id": 1, "name": "Ducks", "score": 2}, "away": {"id": 2, "name": "Kings", "score": 1}});
    for (path, body, first) in [("/api/server/results", &res, "confirmed"), ("/api/server/forfeit", &forf, "already recorded"),
                                ("/api/server/club-game", &club, "recorded")] {
        for _ in 0..2 {
            eq!(s.call("POST", path, Some(body), None, &h)?, (200, json!({"status": first})), "{path}");
        }
    }
    eq!(s.key_post("/api/server/results", res.clone())?, (200, json!({"status": "already recorded"})));
    // A bad server key never reads the stored answer.
    eq!(s.call("POST", "/api/server/results", Some(&res), None, &[("X-Server-Key", "no"), ("Idempotency-Key", "uuid-1")])?.0, 403);
    eq!(player(&s, "Home1")?["games"], json!(1));
    // An error stores nothing: the retry runs again.
    let bad = json!({"match_id": "uuid-2", "mode": "nope", "host": "Home1", "guest": "Away1", "host_score": 1, "guest_score": 0});
    let h2 = [("X-Server-Key", KEY), ("Idempotency-Key", "uuid-2")];
    eq!(s.call("POST", "/api/server/results", Some(&bad), None, &h2)?.0, 400);
    let mut good = bad;
    good["mode"] = json!("ranked_versus");
    eq!(s.call("POST", "/api/server/results", Some(&good), None, &h2)?, (200, json!({"status": "confirmed"})));
    Ok(())
}

// --- who is online ------------------------------------------------------------------------------------

fn online_players(c: &Ctx) -> R {
    let s = c.server()?;
    eq!(s.get("/api/online")?.1, json!({"players": [], "in_game": 0}));
    let ta = s.register("Alice")?;
    s.register("Bob")?;
    s.get_t("/api/online", &ta)?; // RinkSide's poll
    eq!(s.get("/api/online")?.1, json!({"players": [{"username": "Alice", "in_game": false, "avatar": "", "verified": false,
                                                      "status": "In launcher"}], "in_game": 0}));
    eq!(s.get("/api/summary")?.1["players_online"], json!(1));
    // The Blaze server's statuses: only with its key, and they win over "In launcher".
    let report = json!({"players": {"alice": "Queue: Ranked", "Bob": "Playing Versus"}});
    eq!(s.call("POST", "/api/server/presence", Some(&report), None, &[("X-Server-Key", "no")])?.0, 403);
    eq!(presence(&s, report, None)?, json!({"players": 2, "outdated": [], "chat_muted": [], "banned": [], "boards": {}}));
    eq!(s.get("/api/online")?.1["players"][0]["status"], json!("Queue: Ranked"));
    eq!(statuses(&s)?, json!({"Alice": "Queue: Ranked", "Bob": "Playing Versus"}));
    let tb = s.login("Bob", crate::server::PW)?;
    s.post_t("/api/friends", json!({"username": "Bob"}), &ta)?;
    s.post_t("/api/friends", json!({"username": "Alice"}), &tb)?;
    eq!(s.get_t("/api/friends", &ta)?.1["friends"][0]["status"], json!("Playing Versus"));
    let last_seen = Instant::now();
    // Statuses the Blaze server stopped sending expire after PRESENCE_TTL (30 s).
    sleep_ms(31_500);
    eq!(statuses(&s)?, json!({"Alice": "In launcher", "Bob": "In launcher"}));
    // Signed-in players count as online for ONLINE_TTL (120 s) after their last request.
    std::thread::sleep(Duration::from_secs(121).saturating_sub(last_seen.elapsed()));
    eq!(s.get("/api/online")?.1["players"], json!([]));
    eq!(statuses(&s)?, json!({"Alice": null, "Bob": null}));
    Ok(())
}

// --- lobbies ---------------------------------------------------------------------------------------

fn lobbies(c: &Ctx) -> R {
    let mut s = c.server()?;
    eq!(s.get("/api/lobbies")?.1, json!({"rooms": [], "games": [], "queues": [], "players": 0}));
    let alice = s.register("Alice")?;
    let pic = "https://cdn.discordapp.com/embed/avatars/1.png";
    edit_db(&mut s, &format!("UPDATE users SET discord_avatar = '{pic}' WHERE username = 'Alice'"))?;
    let mut report = json!({"players": {"Alice": "Lobby: Versus", "bob": "In menus"},
        "rooms": [{"name": "Versus Lobby", "kind": "versus", "locked": false, "capacity": 100, "host": "",
                   "members": ["bob", "Alice"]},
                  {"name": "Late night", "kind": "player", "locked": true, "capacity": 24, "host": "bob",
                   "members": ["bob"], "password": "secret"},
                  {"name": 5}, "junk"]});
    presence(&s, report.clone(), None)?;
    let l = s.get("/api/lobbies")?.1;
    eq!(l["players"], json!(3));
    let (versus, mine) = (&l["rooms"][0], &l["rooms"][1]);
    eq!(l["rooms"].as_array().map(|a| a.len()), Some(2));
    eq!((versus["name"].clone(), versus["kind"].clone(), versus["capacity"].clone()), (json!("Versus Lobby"), json!("versus"), json!(100)));
    eq!(versus["members"], json!([{"username": "Alice", "avatar": pic, "status": "Lobby: Versus"},
                                  {"username": "bob", "avatar": "", "status": "In menus"}]));
    eq!((mine["locked"].clone(), mine["host"].clone()), (json!(true), json!("bob")));
    ensure!(mine.get("password").is_none(), "the room's password is shown: {mine}");
    // The games going on: being played first, an EASHL club game's players by club.
    report["games"] = json!([
        {"id": "7", "mode": "Versus", "playing": false, "minutes": 0, "players": ["Alice", "bob"], "clubs": null},
        {"id": "9", "mode": "EASHL Club", "playing": true, "minutes": 12, "players": ["Alice", "bob", "cy"],
         "clubs": [{"name": "Night Owls", "players": ["Alice", "cy"]}, {"name": "Ice Dogs", "players": ["bob"]}]},
        {"id": "x", "players": []}, "junk"]);
    presence(&s, report.clone(), None)?;
    let games = s.get("/api/lobbies")?.1["games"].clone();
    eq!(strs(&games, "id"), vec!["9", "7"]);
    eq!(games[0]["clubs"][0]["name"], json!("Night Owls"));
    eq!(games[0]["clubs"][0]["players"][0], json!({"username": "Alice", "avatar": pic}));
    eq!(games[1]["clubs"], json!(null));
    // The scoreboard a player's game sends shows on the game they're playing in.
    eq!(games[0]["score"], json!(null));
    let board = json!({"away": "NOWL", "home": "DOGS", "away_score": 2, "home_score": 1, "period": "2nd", "clock": "12:34"});
    let with = |k: &str, v: Value| {
        let mut b = board.clone();
        b[k] = v;
        b
    };
    eq!(s.post("/api/live", board.clone())?.0, 401);
    eq!(s.post_t("/api/live", with("away", json!("<b>")), &alice)?.0, 400);
    eq!(s.post_t("/api/live", with("home_score", json!(-1)), &alice)?.0, 400);
    eq!(s.post_t("/api/live", with("clock", json!("soon")), &alice)?.0, 400);
    eq!(s.post_t("/api/live", json!({"away": "A"}), &alice)?.0, 400);
    let mut both = with("away", json!("(A)"));
    both["home"] = json!("(H)");
    eq!(s.post_t("/api/live", both, &alice)?.0, 200);
    eq!(s.post_t("/api/live", board.clone(), &alice)?.0, 200);
    let games = s.get("/api/lobbies")?.1["games"].clone();
    eq!(games[0]["score"], board);
    eq!(games[1]["score"], json!(null), "being set up: no scoreboard");
    // Nobody's game named its side: Blaze's lineup places them (issue #666). A made-up side places nobody.
    eq!(games[0]["sides"], json!(null));
    report["games"][1]["seats"] = json!({"Alice": {"side": "home", "position": "LW"}, "BOB": {"side": "away", "position": null},
                                         "cy": {"side": "bench", "position": "C"}});
    presence(&s, report.clone(), None)?;
    let placed = |g: &Value, side: &str| g["sides"][side].as_array().into_iter().flatten()
        .map(|p| (p["username"].clone(), p["position"].clone())).collect::<Vec<_>>();
    let game = s.get("/api/lobbies")?.1["games"][0].clone();
    eq!(placed(&game, "home"), vec![(json!("Alice"), json!("LW"))]);
    eq!(placed(&game, "away"), vec![(json!("bob"), json!(null))]);
    // A player's own game knows better than the last lineup.
    let mut own = with("side", json!("away"));
    own["position"] = json!("G");
    eq!(s.post_t("/api/live", own, &alice)?.0, 200);
    let game = s.get("/api/lobbies")?.1["games"][0].clone();
    eq!(placed(&game, "home"), vec![]);
    eq!(placed(&game, "away"), vec![(json!("Alice"), json!("G")), (json!("bob"), json!(null))]);
    let scored = Instant::now();
    // Who is searching, by mode.
    report["players"] = json!({"Alice": "Queue: EASHL Drop-In", "bob": "Queue: EASHL Drop-In", "cy": "Queue: Ranked"});
    presence(&s, report.clone(), None)?;
    eq!(s.get("/api/lobbies")?.1["queues"], json!([{"mode": "EASHL Drop-In", "players": 2}, {"mode": "Ranked", "players": 1}]));
    // A scoreboard holds LIVE_SCORE_TTL (60 s); the Blaze report is kept fresh meanwhile.
    hold_presence(&s, &report, None, 61u64.saturating_sub(scored.elapsed().as_secs()))?;
    sleep_ms(1200);
    presence(&s, report.clone(), None)?;
    eq!(s.get("/api/lobbies")?.1["games"][0]["score"], json!(null));
    // An older Blaze server's report (no rooms) keeps the last rooms; a quiet one empties them.
    presence(&s, json!({"players": {"Alice": "In menus"}}), None)?;
    eq!(s.get("/api/lobbies")?.1["rooms"].as_array().map(|a| a.len()), Some(2));
    sleep_ms(31_500);
    let l = s.get("/api/lobbies")?.1;
    eq!((l["rooms"].clone(), l["games"].clone(), l["queues"].clone()), (json!([]), json!([]), json!([])));
    eq!(s.key_post("/api/server/presence", json!({"players": []}))?.0, 400, "players must be an object");
    // A busy server's report (2026-12-23: past 4 KB every one was refused, and the list stayed empty).
    let names = |g: usize| (0..12).map(|k| format!("user_{}", g * 12 + k)).collect::<Vec<_>>();
    let games: Vec<Value> = (0..100).map(|g| json!({"id": (1000 + g).to_string(), "mode": "EASHL Drop-In", "playing": true,
        "minutes": 1, "capacity": 12, "players": names(g)})).collect();
    let players: serde_json::Map<String, Value> = (0..100).flat_map(names).map(|n| (n, json!("Playing EASHL Drop-In"))).collect();
    presence(&s, json!({"players": players, "games": games}), None)?;
    eq!(s.get("/api/lobbies")?.1["games"].as_array().map(|a| a.len()), Some(100));
    Ok(())
}

/// POST /api/activity: the offline mode a game reports, and how it mixes with the Blaze status.
fn offline_activity(c: &Ctx) -> R {
    let s = c.server()?;
    let alice = s.register("Alice")?;
    s.register("Bob")?;
    let status_of = |who: &str, path: &str| -> R<Value> {
        let rows = s.get(path)?.1["players"].clone();
        let row = rows.as_array().and_then(|a| a.iter().find(|p| p["username"] == who)).cloned();
        Ok(row.map(|p| p["status"].clone()).unwrap_or(Value::Null))
    };
    let report = |mode: Value, in_match: Value| s.post_t("/api/activity", json!({"mode": mode, "in_match": in_match, "username": "Bob"}), &alice);
    let blaze = |status: &str| s.call("POST", "/api/server/presence", Some(&json!({"players": {"Alice": status}})), None, &[("X-Server-Key", KEY)]);

    eq!(s.post("/api/activity", json!({}))?.0, 401);
    let msg = json!({"error": "activity needs a known offline mode and boolean in_match"});
    for (mode, m) in [(json!("<script>"), json!(true)), (json!([]), json!(true)), (json!(null), json!(true)),
                      (json!("Play Now"), json!("true")), (json!("Play Now"), json!(1)), (json!("Play Now"), json!(null))] {
        eq!(report(mode.clone(), m.clone())?, (400, msg.clone()), "{mode} {m}");
    }
    eq!(s.post_t("/api/activity", json!({}), &alice)?, (400, msg.clone()));
    eq!(s.post_t("/api/activity", json!({"mode": "Play Now"}), &alice)?.0, 400);
    for mode in ["Play Now", "Be a Pro", "Be a GM", "Playoffs", "Shootout", "Winter Classic", "Practice", "Classic Mode",
                 "Hockey Ultimate Team"] {
        eq!(report(json!(mode), json!(false))?, (200, json!({})));
        eq!(status_of("Alice", "/api/players")?, json!(format!("Menus: {mode}")));
        eq!(report(json!(mode), json!(true))?.0, 200);
        eq!(status_of("Alice", "/api/players")?, json!(format!("Playing {mode}")));
    }
    eq!(report(json!(""), json!(true))?.0, 200);
    eq!(status_of("Alice", "/api/players")?, json!("Playing Offline Match"));
    eq!(report(json!(""), json!(false))?.0, 200);
    eq!(status_of("Alice", "/api/players")?, json!("In menus"));
    eq!(report(json!("Be a GM"), json!(true))?.0, 200);
    eq!(status_of("Alice", "/api/online")?, json!("Playing Be a GM"));
    // The report is Alice's own (the body's username is ignored).
    eq!(status_of("Bob", "/api/players")?, json!(null));
    // A Blaze status wins, except "In menus", which the activity fills in.
    for online in ["Queue: Ranked", "Lobby: Versus", "Playing Versus"] {
        eq!(blaze(online)?.0, 200);
        eq!(status_of("Alice", "/api/players")?, json!(online));
    }
    eq!(blaze("In menus")?.0, 200);
    eq!(status_of("Alice", "/api/players")?, json!("Playing Be a GM"));
    // It expires ACTIVITY_TTL (45 s) after the last report.
    sleep_ms(46_500);
    eq!(blaze("In menus")?.0, 200); // the Blaze report itself lapses after 30 s
    eq!(status_of("Alice", "/api/players")?, json!("In menus"));
    Ok(())
}

// --- the admin dashboard -----------------------------------------------------------------------------

fn admin_dashboard(c: &Ctx) -> R {
    let mut s = c.server()?;
    let (alice, bob) = (s.register("Alice")?, s.register("Bob")?);
    s.register("Cara")?;
    // No admins file: nobody gets in.
    eq!(s.get("/api/admin/overview")?.0, 401);
    eq!(s.get_t("/api/admin/overview", &alice)?.0, 403);
    let admins = s.dir.join("admins.txt");
    s.opts.args.extend(["--admins-file".to_string(), admins.to_string_lossy().into()]);
    edit_db(&mut s, "UPDATE users SET discord_id = '42' WHERE username = 'Alice'; \
                     UPDATE users SET discord_id = '77' WHERE username = 'Bob';")?;
    eq!(s.get_t("/api/admin/overview", &alice)?.0, 403, "the file doesn't exist yet");
    std::fs::write(&admins, "# admins\n42  # alice\nnot-an-id\n")?;
    eq!(s.get_t("/api/admin/me", &alice)?.1, json!({"admin": true, "username": "Alice"}));
    eq!(s.get_t("/api/admin/overview", &bob)?.0, 403);
    eq!(s.get_t("/api/me", &alice)?.1["admin"], json!(true));
    eq!(s.get_t("/api/me", &bob)?.1["admin"], json!(false));

    ranked(&s, "m1", "Alice", "Bob", 3, 1)?;
    ranked(&s, "m2", "Bob", "Cara", 2, 0)?;
    ranked(&s, "m3", "Alice", "Cara", 1, 4)?;
    let rating = |n: &str| -> R<Value> { Ok(player(&s, n)?["rating"].clone()) };
    let before: Vec<Value> = ["Alice", "Bob", "Cara"].iter().map(|n| rating(n)).collect::<R<_>>()?;
    let edit = |id: &str, body: Value, token: &str| s.post_t(&format!("/api/admin/matches/{id}"), body, token);
    // Counting them all again (an edit that changes nothing) gives the same ratings.
    eq!(edit("m3", json!({"action": "score", "host_score": 1, "guest_score": 4}), &alice)?.0, 200);
    let again: Vec<Value> = ["Alice", "Bob", "Cara"].iter().map(|n| rating(n)).collect::<R<_>>()?;
    eq!(again, before, "a recount");
    // Change a score: Bob won m1 after all; ratings and records counted again.
    let (st, b) = edit("m1", json!({"action": "score", "host_score": 1, "guest_score": 3}), &alice)?;
    eq!(st, 200, "{b}");
    eq!((b["match"]["host_score"].clone(), b["match"]["guest_score"].clone()), (json!(1), json!(3)));
    let bp = player(&s, "Bob")?;
    eq!((bp["wins"].clone(), bp["losses"].clone()), (json!(2), json!(0)));
    ensure!(rating("Alice")?.as_f64() < before[0].as_f64());
    eq!(edit("m1", json!({"action": "score", "host_score": -1, "guest_score": 3}), &alice)?.0, 400);
    eq!(edit("m1", json!({"action": "nope"}), &alice)?.0, 400);
    eq!(edit("nope", json!({"action": "void"}), &alice)?.0, 404);
    eq!(edit("m1", json!({"action": "void"}), &bob)?.0, 403);
    // Void one: off both records.
    eq!(edit("m2", json!({"action": "void"}), &alice)?.1["match"]["status"], json!("voided"));
    let cara = player(&s, "Cara")?;
    eq!((cara["games"].clone(), cara["wins"].clone(), cara["losses"].clone()), (json!(1), json!(1), json!(0)));
    // The lists.
    let found = s.get_t("/api/admin/matches?player=cara", &alice)?.1;
    let mut ids = strs(&found["matches"], "id");
    ids.sort();
    eq!(ids, vec!["m2", "m3"]);
    eq!(s.get_t("/api/admin/matches?status=voided", &alice)?.1["total"], json!(1));
    let players = s.get_t("/api/admin/players?sort=rating", &alice)?.1;
    eq!(players["total"], json!(3));
    eq!(players["players"][0]["username"], json!("Bob"));
    eq!(strs(&s.get_t("/api/admin/players?q=car", &alice)?.1["players"], "username"), vec!["Cara"]);
    eq!(s.post_t("/api/admin/players/Cara/role", json!({"role": "donator"}), &alice)?.0, 200);
    eq!(player(&s, "Cara")?["role"], json!("donator"));
    let log = s.get_t("/api/admin/log", &alice)?.1["entries"].clone();
    let rows: Vec<(String, String, String)> = log.as_array().cloned().unwrap_or_default().iter()
        .map(|e| (e["admin"].as_str().unwrap_or("").into(), e["action"].as_str().unwrap_or("").into(),
                  e["target"].as_str().unwrap_or("").into())).collect();
    let want = [("Alice", "set role", "Cara"), ("Alice", "void match", "m2"), ("Alice", "set score", "m1"), ("Alice", "set score", "m3")];
    eq!(rows, want.iter().map(|(a, b, c)| (a.to_string(), b.to_string(), c.to_string())).collect::<Vec<_>>());
    ensure!(log[2]["detail"].as_str().unwrap_or("").contains("Alice 3-1 Bob (confirmed) -> 1-3 (confirmed)"), "{}", log[2]);

    // Now and over time.
    let o = s.get_t("/api/admin/overview", &alice)?.1;
    eq!((o["totals"]["accounts"].clone(), o["totals"]["matches"].clone(), o["totals"]["voided_7d"].clone()),
        (json!(3), json!(2), json!(1)));
    eq!(o["per_day"].as_array().map(|a| a.len()), Some(30));
    eq!(o["per_day"].as_array().map(|a| a.iter().map(|d| d["matches"].as_i64().unwrap_or(0)).sum::<i64>()), Some(2));
    eq!(o["modes_7d"], json!([{"mode": "ranked_versus", "matches": 2}]));
    for k in ["now", "restart_at", "totals", "games_on", "queues"] {
        ensure!(o.get(k).is_some(), "overview lacks {k}");
    }
    // The online sampler runs every SAMPLE_EVERY (60 s) from the start: Alice and Bob used the
    // API within ONLINE_TTL of its first sample.
    let mut history = Value::Null;
    ensure!(wait_for(Duration::from_secs(80), || {
        s.get_t("/api/me", &bob).ok();
        history = s.get_t("/api/admin/history?days=1", &alice).map(|r| r.1).unwrap_or_default();
        history["points"].as_array().is_some_and(|p| !p.is_empty())
    }), "no online sample in 80 s");
    eq!(history["points"].as_array().map(|a| a.len()), Some(1));
    ensure!(history["points"][0]["online"].as_i64().unwrap_or(0) >= 2, "{history}");
    eq!(history["peak"]["online"], history["points"][0]["online"]);
    // The admins file changes: Alice is out, no restart.
    std::fs::write(&admins, "77\n")?;
    std::fs::File::options().write(true).open(&admins)?.set_modified(SystemTime::now() + Duration::from_secs(5))?;
    eq!(s.get_t("/api/admin/overview", &alice)?.0, 403);
    eq!(s.get_t("/api/admin/overview", &bob)?.0, 200);
    Ok(())
}

/// Every admin route's answers, including the refusals.
fn admin_routes(c: &Ctx) -> R {
    let mut s = c.server()?;
    let (admin, plain) = (s.register("Boss_1")?, s.register("Pat_1")?);
    s.register("Rude_1")?;
    let admins = s.dir.join("admins.txt");
    std::fs::write(&admins, "4242\n")?;
    s.opts.args.extend(["--admins-file".to_string(), admins.to_string_lossy().into()]);
    edit_db(&mut s, "UPDATE users SET discord_id = '4242' WHERE username = 'Boss_1'; \
                     UPDATE users SET discord_avatar = 'https://cdn.discordapp.com/avatars/1/a.png' WHERE username = 'Rude_1';")?;
    let get = |p: &str| s.get_t(&format!("/api/admin/{p}"), &admin);
    let post = |p: &str, b: Value| s.post_t(&format!("/api/admin/{p}"), b, &admin);
    for p in ["me", "overview", "history", "matches", "club-games", "players", "log"] {
        eq!(s.get(&format!("/api/admin/{p}"))?.0, 401, "{p} signed out");
        eq!(s.get_t(&format!("/api/admin/{p}"), &plain)?.0, 403, "{p} not an admin");
        eq!(get(p)?.0, 200, "{p}");
    }
    eq!(get("nope")?.0, 404);
    eq!(post("me", json!({}))?.0, 404, "GET only");
    // history: days clamped to 1 hour .. 90 days; not a number is refused.
    eq!(get("history?days=soon")?.0, 400);
    eq!(get("history?days=0")?.1["days"].as_f64().map(|d| (d * 24.0).round()), Some(1.0));
    eq!(get("history?days=1000")?.1["days"].as_f64(), Some(90.0));
    // matches: filters, limit and offset.
    ranked(&s, "a1", "Boss_1", "Pat_1", 2, 1)?;
    result(&s, "a2", "Pat_1", "Rude_1", 0, 1, "versus")?;
    eq!(get("matches")?.1["total"], json!(2));
    eq!(strs(&get("matches?mode=versus")?.1["matches"], "id"), vec!["a2"]);
    eq!(get("matches?status=confirmed&player=PAT_1")?.1["total"], json!(2));
    eq!(get("matches?limit=1")?.1["matches"].as_array().map(|a| a.len()), Some(1));
    eq!(strs(&get("matches?limit=1&offset=1")?.1["matches"], "id"), vec!["a1"]);
    let m = &get("matches?mode=ranked_versus")?.1["matches"][0];
    for k in ["id", "mode", "host", "guest", "status", "host_score", "guest_score", "created", "resolved_at",
              "host_elo_change", "guest_elo_change", "forfeit_by"] {
        ensure!(m.get(k).is_some(), "admin match lacks {k}: {m}");
    }
    eq!(post("matches/a1", json!({"action": "score", "host_score": 1.5, "guest_score": 1}))?.0, 400);
    // club-games: the latest EASHL club games.
    s.key_post("/api/server/club-game", json!({"game_id": "c1", "home": {"id": 1, "name": "Ducks", "score": 2},
                                                "away": {"id": 2, "name": "Kings", "score": 1}}))?;
    eq!(strs(&get("club-games")?.1["games"], "home"), vec!["Ducks"]);
    // players: sort and search.
    eq!(strs(&get("players?sort=games")?.1["players"], "username").last().cloned(), Some("Rude_1".to_string()),
        "no ranked games: last");
    eq!(strs(&get("players?q=pat")?.1["players"], "username"), vec!["Pat_1"]);
    eq!(get("players?q=%25")?.1["players"], json!([]), "a % is searched for, not a wildcard");
    let p = &get("players?q=boss")?.1["players"][0];
    for k in ["username", "joined", "rating", "ranked_games", "wins", "losses", "draws", "role", "discord",
              "avatar", "placed", "verified", "online"] {
        ensure!(p.get(k).is_some(), "admin player lacks {k}: {p}");
    }
    eq!(p["online"], json!("launcher"));
    // role / verified.
    eq!(post("players/Pat_1/role", json!({"role": "dev"}))?.1, json!({"username": "Pat_1", "role": "dev"}));
    eq!(post("players/Pat_1/role", json!({"role": "king"}))?.0, 400);
    eq!(post("players/Nobody_9/role", json!({"role": "dev"}))?.0, 404);
    eq!(post("players/Pat_1/role", json!({"role": ""}))?.1["role"], json!(""));
    eq!(post("players/pat_1/verified", json!({"verified": true}))?.1, json!({"username": "Pat_1", "verified": true}));
    eq!(player(&s, "Pat_1")?["verified"], json!(true));
    eq!(post("players/Pat_1/verified", json!({"verified": "yes"}))?.0, 400);
    eq!(post("players/Nobody_9/verified", json!({"verified": true}))?.0, 404);
    // reset-avatar: taken down; 400 without one.
    eq!(post("players/Rude_1/reset-avatar", json!({}))?.1, json!({"username": "Rude_1"}));
    eq!(player(&s, "Rude_1")?["avatar"], json!(""));
    eq!(post("players/Rude_1/reset-avatar", json!({}))?.0, 400);
    eq!(post("players/Nobody_9/reset-avatar", json!({}))?.0, 404);
    // reset-username: Player + 6 digits, the old name held for good, the XUID kept.
    let (st, b) = post("players/Rude_1/reset-username", json!({}))?;
    eq!(st, 200, "{b}");
    eq!(b["old"], json!("Rude_1"));
    let new = b["username"].as_str().unwrap_or("").to_string();
    ensure!(new.len() == 12 && new.starts_with("Player") && new[6..].chars().all(|c| c.is_ascii_digit()), "{new}");
    eq!(s.post("/api/register", json!({"username": "rude_1", "password": "whatever123"}))?.0, 409, "held");
    eq!(s.key_get(&format!("/api/server/name?xuid={}", xuid_for("Rude_1")))?.1["username"], json!(new));
    eq!(post("players/Nobody_9/reset-username", json!({}))?.0, 404);
    // restart: set and taken back; bad numbers refused.
    let at = post("restart", json!({"minutes": 10}))?.1["restart_at"].as_f64().unwrap_or(0.0);
    ensure!((at - now_unix() - 600.0).abs() < 5.0, "{at}");
    eq!(get("overview")?.1["restart_at"].as_f64().map(|x| x.round()), Some(at.round()));
    eq!(post("restart", json!({"minutes": 0}))?.1, json!({"restart_at": null}));
    eq!(post("restart", json!({"minutes": "soon"}))?.0, 400);
    eq!(post("restart", json!({"minutes": -1}))?.0, 400);
    eq!(post("restart", json!({"minutes": 24 * 60 + 1}))?.0, 400);
    // The log names each change.
    let actions = strs(&get("log")?.1["entries"], "action");
    for a in ["restart warning", "reset username", "reset picture", "set verified", "set role"] {
        ensure!(actions.contains(&a.to_string()), "log lacks {a}: {actions:?}");
    }
    Ok(())
}

// --- chat, restart warning ---------------------------------------------------------------------------

fn global_chat(c: &Ctx) -> R {
    let s = c.server()?;
    let (ta, tb) = (s.register("Alice")?, s.register("Bob")?);
    eq!(s.get("/api/chat")?.0, 401);
    eq!(s.post("/api/chat", json!({"text": "hi"}))?.0, 401);
    eq!(s.get_t("/api/chat", &ta)?.1, json!({"messages": [], "last": 0}));
    eq!(s.get_t("/api/chat?after=x", &ta)?.0, 400);
    eq!(s.post_t("/api/chat", json!({"text": "   "}), &ta)?.0, 400);
    eq!(s.post_t("/api/chat", json!({"text": "hi all\n"}), &ta)?.1, json!({"id": 1}));
    eq!(s.post_t("/api/chat", json!({"text": "x".repeat(500)}), &tb)?.1, json!({"id": 2}));
    let got = s.get_t("/api/chat?after=0", &tb)?.1;
    eq!(got["last"], json!(2));
    eq!((strs(&got["messages"], "from"), strs(&got["messages"], "text")),
        (vec!["Alice".to_string(), "Bob".to_string()], vec!["hi all".to_string(), "x".repeat(96)]));
    ensure!(got["messages"][0]["at"].as_f64().is_some(), "{got}");
    eq!(field(&s.get_t("/api/chat?after=1", &ta)?.1["messages"], "id"), vec![json!(2)]);
    // Control characters are stripped.
    eq!(s.post_t("/api/chat", json!({"text": "a\u{1}b\tc"}), &tb)?.0, 200);
    eq!(s.get_t("/api/chat?after=2", &tb)?.1["messages"][0]["text"], json!("abc"));
    for _ in 0..4 {
        s.post_t("/api/chat", json!({"text": "spam"}), &ta)?;
    }
    eq!(s.post_t("/api/chat", json!({"text": "spam"}), &ta)?.0, 429);
    Ok(())
}

fn restart_warning(c: &Ctx) -> R {
    let s = c.server()?;
    let release = || -> R<Value> { Ok(s.get("/api/release?version=&platform=windows")?.1) };
    let b = release()?;
    eq!((b["notice"].clone(), b["title"].clone(), b["restart_at"].clone()), (json!(""), json!(""), json!(null)));
    let (code, out) = s.oneshot(&["--announce-restart", "10"])?;
    eq!(code, 0, "{out}");
    let at = now_unix() + 600.0;
    let b = release()?;
    eq!(b["title"], json!("Server restart"));
    eq!(b["notice"], json!("The servers restart in 10 minutes. Finish your games before then."));
    ensure!((b["restart_at"].as_f64().unwrap_or(0.0) - at).abs() < 3.0, "{b}");
    eq!(s.get("/api/status")?.1["restart_at"], b["restart_at"]);
    // Said once in the menus' chat, on the Blaze server's next presence push.
    let token = s.register("Alice")?;
    for _ in 0..2 {
        presence(&s, json!({"players": {}}), None)?;
    }
    eq!(strs(&s.get_t("/api/chat?after=0", &token)?.1["messages"], "text"),
        vec!["The servers restart in 10 minutes. Finish your games before then."]);
    // A minute out, then past the time, then long past it (shown no more).
    eq!(s.oneshot(&["--announce-restart", "0.016667"])?.0, 0);
    ensure!(release()?["notice"].as_str().unwrap_or("").contains("in 1 minute."), "{}", release()?);
    let file = format!("{}.restart", s.db.display());
    std::fs::write(&file, format!("{}", now_unix() - 60.0))?;
    ensure!(release()?["notice"].as_str().unwrap_or("").starts_with("The servers are restarting now."), "{}", release()?);
    std::fs::write(&file, format!("{}", now_unix() - 15.0 * 60.0 - 5.0))?;
    eq!(release()?["notice"], json!(""));
    // Taken back; a bad number is refused.
    eq!(s.oneshot(&["--announce-restart", "5"])?.0, 0);
    eq!(s.oneshot(&["--announce-restart", "0"])?.0, 0);
    eq!(release()?["notice"], json!(""));
    ensure!(!Path::new(&file).exists(), "0 removes the restart file");
    ensure!(s.oneshot(&["--announce-restart", "soon"])?.0 != 0, "soon accepted");
    ensure!(s.oneshot(&["--announce-restart", "-1"])?.0 != 0, "-1 accepted");
    eq!(release()?["notice"], json!(""));
    Ok(())
}

fn no_player_results(c: &Ctx) -> R {
    // Ranked results come only from Blaze (the server key). Old databases keep the rows the
    // removed player queue made (issue #153); they count for nothing.
    let mut s = c.server()?;
    let (ta, tb) = (s.register("Solo_1")?, s.register("Solo_2")?);
    edit_db(&mut s, "INSERT INTO matches (id, mode, host_id, guest_id, created) VALUES ('m1', 'ranked_versus', \
                     (SELECT id FROM users WHERE username = 'Solo_1'), (SELECT id FROM users WHERE username = 'Solo_2'), 0); \
                     INSERT INTO matches (id, mode, host_id, guest_id, created, status, host_score, guest_score, reported_at) \
                     VALUES ('m2', 'ranked_versus', (SELECT id FROM users WHERE username = 'Solo_1'), \
                     (SELECT id FROM users WHERE username = 'Solo_2'), 0, 'reported', 9, 0, 0);")?;
    for (method, path, body, token) in [("POST", "/api/queue", Some(json!({"mode": "ranked_versus"})), &ta),
                                        ("GET", "/api/queue/anything", None, &ta),
                                        ("DELETE", "/api/queue/anything", None, &ta),
                                        ("POST", "/api/matches/m1/result", Some(json!({"host_score": 9, "guest_score": 0})), &ta),
                                        ("POST", "/api/matches/m1/confirm", Some(json!({"agree": true})), &tb)] {
        eq!(s.call(method, path, body.as_ref(), Some(token), &[])?, (404, json!({"error": "not found"})), "{method} {path}");
    }
    eq!(field(&s.get("/api/players")?.1["players"], "rating"), vec![json!(1000), json!(1000)]);
    Ok(())
}

// --- routes ------------------------------------------------------------------------------------------

fn routes(c: &Ctx) -> R {
    let s = c.server()?;
    eq!(s.get("/api/modes")?, (200, json!({"modes": ["versus", "ranked_versus"]})));
    eq!(s.get("/api/matches/nope")?, (404, json!({"error": "no such match"})));
    eq!(s.get("/api/no-such-route")?, (404, json!({"error": "not found"})));
    eq!(s.call("DELETE", "/api/modes", None, None, &[])?.0, 404);
    // Leaderboard: the mode is checked, the limit a number clamped to 1..200.
    eq!(s.get("/api/leaderboard?mode=nope")?.0, 400);
    eq!(s.get("/api/leaderboard?limit=x")?.0, 400);
    let lb = s.get("/api/leaderboard")?.1;
    eq!((lb["mode"].clone(), lb["placement_games"].clone(), lb["players"].clone()), (json!("ranked_versus"), json!(5), json!([])));
    for n in ["Lim_1", "Lim_2", "Lim_3"] {
        s.register(n)?;
    }
    // Casual games stay off the stats: the versus board lists players with ranked games, by wins.
    ranked(&s, "l1", "Lim_1", "Lim_2", 1, 0)?;
    ranked(&s, "l2", "Lim_3", "Lim_2", 1, 0)?;
    eq!(s.get("/api/leaderboard?mode=versus&limit=0")?.1["players"].as_array().map(|a| a.len()), Some(1));
    eq!(s.get("/api/leaderboard?mode=versus&limit=500")?.1["players"].as_array().map(|a| a.len()), Some(3));
    let row = &s.get("/api/leaderboard?mode=versus")?.1["players"][0];
    for k in ["username", "rating", "games", "wins", "losses", "draws", "goals_for", "goals_against", "avatar", "rank"] {
        ensure!(row.get(k).is_some(), "leaderboard row lacks {k}: {row}");
    }
    eq!(s.get("/api/eashl")?.1, json!({"clubs": [], "games": []}));
    // Summary and the bot's status: counts only.
    let sum = s.get("/api/summary")?.1;
    eq!((sum["players"].clone(), sum["games"].clone(), sum["online"].clone(), sum["players_online"].clone()),
        (json!(3), json!(2), json!(0), json!(0)));
    eq!(strs(&sum["recent"], "id"), vec!["l2", "l1"]);
    let st = s.get("/api/status")?.1;
    for k in ["uptime_s", "blaze", "matches", "tunnel_games", "latency", "release", "restart_at"] {
        ensure!(st.get(k).is_some(), "status lacks {k}: {st}");
    }
    eq!(st["blaze"], json!({"up": false, "reporting_s": 0, "players": 0}));
    presence(&s, json!({"players": {"Lim_1": "Playing Versus"}, "games": [{"id": "3", "players": ["Lim_1", "Lim_2"], "playing": true}]}), None)?;
    let st = s.get("/api/status")?.1;
    eq!((st["blaze"]["up"].clone(), st["blaze"]["players"].clone(), st["matches"].clone()), (json!(true), json!(1), json!(1)));
    // Release: no --updates folder, no release.
    let rel = s.get("/api/release?version=0.1.0&platform=linux")?.1;
    eq!(rel, json!({"latest": "", "notice": "", "title": "", "restart_at": null}));
    // Server name lookup by XUID (the account's sign-up name).
    eq!(s.get(&format!("/api/server/name?xuid={}", xuid_for("Lim_1")))?.0, 403);
    eq!(s.key_get(&format!("/api/server/name?xuid={}", xuid_for("lim_1")))?.1, json!({"username": "Lim_1"}));
    eq!(s.key_get("/api/server/name?xuid=12345")?.1, json!({"username": null}));
    eq!(s.key_get("/api/server/name?xuid=abc")?.0, 400);
    eq!(s.key_get("/api/server/verify?xuid=abc&ip=127.0.0.1")?.0, 400);
    eq!(s.key_get(&format!("/api/server/verify?xuid={}&ip=127.0.0.1", xuid_for("Lim_1")))?.1,
        json!({"verified": false, "username": null}));
    // Server-key posts: 403 without the key, 400 for bad bodies.
    for p in ["/api/server/results", "/api/server/forfeit", "/api/server/club-game", "/api/server/presence", "/api/server/tunnel"] {
        eq!(s.post(p, json!({}))?.0, 403, "{p} without a key");
        eq!(s.call("POST", p, Some(&json!({})), None, &[("X-Server-Key", "wrong")])?.0, 403, "{p} wrong key");
    }
    eq!(s.key_post("/api/server/results", json!({}))?.0, 400);
    eq!(s.key_post("/api/server/forfeit", json!({}))?.0, 400);
    eq!(s.key_post("/api/server/club-game", json!({}))?.0, 400);
    eq!(s.key_post("/api/server/presence", json!({}))?.0, 400);
    eq!(s.key_post("/api/server/presence", json!({"players": {}}))?.1, json!({"players": 0, "outdated": [], "chat_muted": [], "banned": [], "boards": {}}));
    let r = s.raw("POST", "/api/server/results", &[("X-Server-Key", KEY), ("Content-Type", "application/json")], b"{not json")?;
    eq!(r.status, 400, "{}", r.text());
    eq!(s.get("/api/players")?.1["players"].as_array().map(|a| a.len()), Some(3));
    let p = player(&s, "lim_1")?;
    for k in ["username", "joined", "rating", "rank", "placement", "role", "tag", "avatar", "verified", "games",
              "wins", "losses", "draws", "goals_for", "goals_against", "recent"] {
        ensure!(p.get(k).is_some(), "profile lacks {k}: {p}");
    }
    eq!(p["username"], json!("Lim_1"));
    Ok(())
}

// --- Blaze slots ---------------------------------------------------------------------------------------

fn slots_merge(c: &Ctx) -> R {
    let s = c.server()?;
    let tokens: Vec<String> = ["Ann_1", "Ben_1", "Cal_1"].iter().map(|n| s.register(n)).collect::<R<_>>()?;
    presence(&s, json!({"players": {"Ann_1": "Playing Versus", "Ben_1": "Playing Versus"},
                        "rooms": [{"name": "Old room", "members": ["Ann_1"]}], "games": [game501()], "draining": true}), Some("a"))?;
    let mut g502 = game501();
    g502["id"] = json!("502");
    g502["players"] = json!(["Cal_1"]);
    g502["playing"] = json!(false);
    presence(&s, json!({"players": {"Cal_1": "Queue: Ranked", "Ann_1": "In menus"},
                        "rooms": [{"name": "New room", "members": ["Cal_1", "Ben_1"]}], "games": [g502]}), Some("b"))?;
    // The newer report wins a player both slots list.
    eq!(statuses(&s)?, json!({"Ann_1": "In menus", "Ben_1": "Playing Versus", "Cal_1": "Queue: Ranked"}));
    let l = s.get("/api/lobbies")?.1;
    let mut ids = strs(&l["games"], "id");
    ids.sort();
    eq!(ids, vec!["501", "502"]);
    let mut rooms = strs(&l["rooms"], "name");
    rooms.sort();
    eq!(rooms, vec!["New room", "Old room"]);
    eq!(l["queues"], json!([{"mode": "Ranked", "players": 1}]));
    eq!(field(&l["games"], "playing"), vec![json!(true), json!(false)], "501 played first");
    eq!(s.get("/api/status")?.1["matches"], json!(1));
    // Draining: the slot that reports the player last.
    let ready = ("Update ready".to_string(), "Finish your match, then restart RinkSide.".to_string());
    eq!(notice(&s, "", Some(&tokens[1]))?, ready, "Ben_1 is on the draining slot");
    eq!(notice(&s, "", Some(&tokens[0]))?, (String::new(), String::new()), "Ann_1 moved to slot b");
    eq!(notice(&s, "", Some(&tokens[2]))?, (String::new(), String::new()));
    Ok(())
}

fn quiet_slot_expires(c: &Ctx) -> R {
    let s = c.server()?;
    let ann = s.register("Ann_1")?;
    s.register("Cal_1")?;
    presence(&s, json!({"players": {"Ann_1": "Playing Versus"}, "rooms": [], "games": [game501()], "draining": true}), Some("a"))?;
    let b = json!({"players": {"Cal_1": "In menus"}, "rooms": [], "games": []});
    presence(&s, b.clone(), Some("b"))?;
    eq!(statuses(&s)?, json!({"Ann_1": "Playing Versus", "Cal_1": "In menus"}));
    // Slot a exits; slot b keeps reporting.
    hold_presence(&s, &b, Some("b"), 31)?;
    presence(&s, b, Some("b"))?;
    eq!(statuses(&s)?, json!({"Ann_1": null, "Cal_1": "In menus"}));
    eq!(s.get("/api/lobbies")?.1["games"], json!([]));
    eq!(notice(&s, "", Some(&ann))?, (String::new(), String::new()), "no longer draining");
    Ok(())
}

fn rooms_games_per_slot(c: &Ctx) -> R {
    // A report without rooms or games keeps that slot's last ones, not another slot's.
    let s = c.server()?;
    presence(&s, json!({"players": {}, "rooms": [{"name": "A room", "members": []}], "games": [game501()]}), Some("a"))?;
    presence(&s, json!({"players": {}, "rooms": [{"name": "B room", "members": []}], "games": []}), Some("b"))?;
    presence(&s, json!({"players": {"Ann_1": "In menus"}}), Some("a"))?;
    let l = s.get("/api/lobbies")?.1;
    let mut rooms = strs(&l["rooms"], "name");
    rooms.sort();
    eq!(rooms, vec!["A room", "B room"]);
    eq!(strs(&l["games"], "id"), vec!["501"]);
    Ok(())
}

fn slot_header_or_body(c: &Ctx) -> R {
    let s = c.server()?;
    let ann = s.register("Ann_1")?;
    s.register("Cal_1")?;
    presence(&s, json!({"players": {"Ann_1": "Playing Versus"}, "games": [game501()], "draining": true}), Some("a"))?;
    presence(&s, json!({"players": {"Cal_1": "In menus"}, "games": [], "slot": "b", "draining": false}), None)?;
    eq!(statuses(&s)?, json!({"Ann_1": "Playing Versus", "Cal_1": "In menus"}));
    eq!(notice(&s, "", Some(&ann))?.0, "Update ready", "Ann_1 on the draining slot a");
    // Slot b's next report (by header) replaces the one sent with the slot in the body and
    // leaves slot a's game alone.
    presence(&s, json!({"players": {}, "games": []}), Some("b"))?;
    eq!(strs(&s.get("/api/lobbies")?.1["games"], "id"), vec!["501"]);
    eq!(statuses(&s)?["Cal_1"], json!(null), "slot b's report by body was slot b");
    Ok(())
}

fn no_slot(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("Ann_1")?;
    presence(&s, json!({"players": {"Ann_1": "Playing Versus"}, "games": [game501()]}), None)?;
    eq!(strs(&s.get("/api/lobbies")?.1["games"], "id"), vec!["501"]);
    presence(&s, json!({"players": {}, "games": []}), None)?;
    eq!(statuses(&s)?, json!({"Ann_1": null}));
    eq!(s.get("/api/lobbies")?.1["games"], json!([]));
    Ok(())
}

/// Outdated games (a release came out while they run) are named in the presence answer and
/// shown "Update ready", as are players on a draining slot.
fn draining_and_outdated(c: &Ctx) -> R {
    let mut s = c.server()?;
    s.stop();
    let updates = s.dir.join("updates");
    publish(&updates, "0.17.1", 1_000_000)?;
    s.opts.args.extend(["--updates".to_string(), updates.to_string_lossy().into()]);
    s.restart()?;
    let (ann, ben, cal) = (s.register("Ann_1")?, s.register("Ben_1")?, s.register("Cal_1")?);
    let v = json!({"version": "0.17.1", "platform": "windows"});
    let _gb = game_for(&s, &ben, "Ben_1", v.clone())?;
    let _gc = game_for(&s, &cal, "Cal_1", v)?;
    eq!(presence(&s, json!({"players": {}}), Some("a"))?["outdated"], json!([]));
    publish(&updates, "0.17.2", 1_000_100)?;
    eq!(presence(&s, json!({"players": {}}), Some("a"))?["outdated"], json!(["ben_1", "cal_1"]));
    // Ann on a draining slot a; Ben and Cal (outdated games) on slot b.
    presence(&s, json!({"players": {"Ann_1": "Playing Versus"}, "draining": true}), Some("a"))?;
    presence(&s, json!({"players": {"Ben_1": "In menus", "Cal_1": "In menus"}}), Some("b"))?;
    let ready = ("Update ready".to_string(), "Finish your match, then restart RinkSide.".to_string());
    let none = (String::new(), String::new());
    eq!(notice(&s, "0.17.2", Some(&ann))?, ready, "on the draining slot");
    eq!(notice(&s, "0.17.2", Some(&cal))?, ready, "outdated game");
    eq!(notice(&s, "0.17.2", None)?, none, "no sign-in: today's answer");
    eq!(notice(&s, "0.17.2", Some("not-a-token"))?, none);
    // A release to update to names it.
    let (t, text) = notice(&s, "0.17.1", None)?;
    eq!((t.as_str(), text.as_str()), ("Update ready", "RinkSide 0.17.2 is ready. Finish your match, then restart RinkSide."));
    // A restart warning still adds its sentence.
    eq!(s.oneshot(&["--announce-restart", "10"])?.0, 0);
    eq!(notice(&s, "0.17.2", Some(&cal))?, ("Update ready".to_string(),
        "Finish your match, then restart RinkSide. The servers restart in 10 minutes.".to_string()));
    eq!(s.oneshot(&["--announce-restart", "0"])?.0, 0);
    // Slot a exits: Ann is no longer on a draining slot.
    hold_presence(&s, &json!({"players": {"Ben_1": "In menus", "Cal_1": "In menus"}}), Some("b"), 31)?;
    eq!(notice(&s, "0.17.2", Some(&ann))?, none);
    Ok(())
}
