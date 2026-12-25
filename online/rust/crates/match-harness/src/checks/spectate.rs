//! Spectating (Watch requests, the Blaze watcher lists per slot), the live 2D rink feed (SSE),
//! telemetry and netstats, relay tick logs, and players' report/desync uploads.

use crate::check::{Check, Ctx};
use crate::http::{self, Fake, Reply};
use crate::server::{Opts, Server, KEY};
use crate::util::{now_unix, sleep_ms, wait_for, Fail, R};
use crate::{ensure, eq, fail};
use hmac::{Hmac, Mac};
use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::TcpStream;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::{Arc, Mutex};
use std::time::{Duration, Instant, SystemTime};

const OBSERVER_KEY: &str = "YOUR_OBSERVER_KEY_HERE";
const RINK_KEY: &str = "YOUR_RINK_KEY_HERE";
const UUID: &str = "00000000-0000-4000-8000-000000000001";

pub fn checks() -> Vec<Check> {
    vec![
        // --- watcher lists and Watch ---
        Check { name: "spectate.watch_flow", covers: &["test_spectate.SpectateRoutesTest.test_watch_flow"], run: watch_flow },
        Check { name: "spectate.long_poll_route_and_cached_sign_in",
                covers: &["test_spectate.SpectateRoutesTest.test_long_poll_route_and_cached_sign_in"], run: long_poll_route },
        Check { name: "spectate.watch_rate_limit", covers: &["test_spectate.SpectateRoutesTest.test_rate_limit"], run: watch_rate_limit },
        Check { name: "spectate.request_expires", covers: &["test_spectate.RemoteSpectateTest.test_expiry"], run: request_expires },
        Check { name: "spectate.new_request_replaces_old",
                covers: &["test_spectate.RemoteSpectateTest.test_new_request_replaces_old",
                          "test_spectate.RemoteSpectateTest.test_accounts_apart"], run: new_request_replaces_old },
        Check { name: "spectate.long_poll_times_out_and_cap",
                covers: &["test_spectate.RemoteSpectateTest.test_long_poll_times_out",
                          "test_spectate.RemoteSpectateTest.test_long_poll_cap"], run: long_poll_cap },
        Check { name: "spectate.delay_from_server", covers: &["test_spectate.WatchableTest.test_delay_from_server"], run: delay_from_server },
        Check { name: "spectate.failed_poll_keeps_the_last_list",
                covers: &["test_spectate.WatchableTest.test_failed_poll_keeps_the_last_list"], run: failed_poll_keeps_list },
        Check { name: "spectate.slots_polled_routed_and_draining",
                covers: &["test_slots.ObserverSlotsTest.test_blaze_apis", "test_slots.ObserverSlotsTest.test_polled_and_routed_per_slot",
                          "test_slots.WatchDrainingSlotTest.test_draining_slot_not_offered"], run: slots_polled },
        Check { name: "spectate.private_games", covers: &[], run: private_games },
        Check { name: "spectate.one_url_is_todays_observers",
                covers: &["test_slots.ObserverSlotsTest.test_one_url_is_todays_observers"], run: one_url },
        // --- the rink feed ---
        Check { name: "rink.batches_cleaned", covers: &["test_spectate.BatchTest.test_clean", "test_spectate.BatchTest.test_unknowns_become_null"],
                run: batches_cleaned },
        Check { name: "rink.batches_refused", covers: &["test_spectate.BatchTest.test_refused"], run: batches_refused },
        Check { name: "rink.delay_and_ingest", covers: &["test_spectate.FeedTest.test_delay_and_ingest"], run: rink_delay_and_ingest },
        Check { name: "rink.stream_wakes_on_ingest", covers: &["test_spectate.FeedTest.test_stream_wakes_on_ingest"], run: stream_wakes },
        Check { name: "rink.stream_ends_when_quiet", covers: &["test_spectate.FeedTest.test_stream_ends_when_quiet"], run: stream_ends_when_quiet },
        Check { name: "rink.stream_limit_and_rink_off", covers: &[], run: stream_limit },
        // --- telemetry ---
        Check { name: "telemetry.valid_lines", covers: &["test_telemetry.TelemetryTest.test_valid", "test_telemetry.TelemetryTest.test_valid_strict"],
                run: telemetry_valid },
        Check { name: "telemetry.ingest_retention_and_teams",
                covers: &["test_telemetry.TelemetryTest.test_ingest_and_retention", "test_telemetry.TelemetryTest.test_retention_only_own_files"],
                run: telemetry_ingest_retention },
        Check { name: "telemetry.line_without_rtt_keeps_player",
                covers: &["test_telemetry.TelemetryTest.test_line_without_rtt_keeps_player"], run: telemetry_line_without_rtt },
        Check { name: "telemetry.goals", covers: &["test_telemetry.TelemetryTest.test_goals"], run: telemetry_goals },
        Check { name: "telemetry.robust_summary",
                covers: &["test_telemetry.TelemetryTest.test_robust_summary", "test_telemetry.TelemetryTest.test_robust_summary_mostly_equal"],
                run: telemetry_robust },
        Check { name: "telemetry.intake_and_live_view", covers: &["test_telemetry.TelemetryServerTest.test_intake_and_live_view"],
                run: telemetry_intake },
        Check { name: "telemetry.quality_expires", covers: &[], run: quality_expires },
        Check { name: "telemetry.oversized_body_413", covers: &["test_telemetry.TelemetryServerTest.test_oversized_body_gets_413"],
                run: oversized_413 },
        Check { name: "telemetry.negative_length_400", covers: &["test_telemetry.TelemetryServerTest.test_negative_length_gets_400"],
                run: negative_length_400 },
        Check { name: "telemetry.rate_limit", covers: &["test_telemetry.TelemetryServerTest.test_telemetry_rate_limit"], run: telemetry_rate_limit },
        Check { name: "uploads.limited_per_account", covers: &["test_telemetry.TelemetryServerTest.test_uploads_limited_per_account"],
                run: uploads_limited },
        Check { name: "uploads.netstats_limited_without_guard",
                covers: &["test_telemetry.TelemetryServerTest.test_netstats_limited_without_guard"], run: netstats_without_guard },
        Check { name: "uploads.netstats", covers: &["test_telemetry.TelemetryServerTest.test_netstats"], run: netstats },
        Check { name: "uploads.netstats_probe_keys", covers: &["test_telemetry.TelemetryServerTest.test_netstats_probe_keys"],
                run: netstats_probe },
        Check { name: "uploads.reports", covers: &["test_matchserver.MatchServerTest.test_reports"], run: reports },
        Check { name: "uploads.desync_trace", covers: &["test_matchserver.MatchServerTest.test_desync_trace"], run: desync },
        Check { name: "telemetry.off", covers: &[], run: telemetry_off },
        // --- tick logs ---
        Check { name: "ticklog.appends_and_acknowledges",
                covers: &["test_ticklogs.TickLogsTest.test_appends_in_order_and_acknowledges_repeats",
                          "test_ticklogs.TickLogsTest.test_gap_is_refused_with_the_size",
                          "test_ticklogs.TickLogsTest.test_mac_matches_the_node", "test_ticklogs.TickLogServerTest.test_endpoint"],
                run: ticklog_appends },
        Check { name: "ticklog.refusals", covers: &["test_ticklogs.TickLogsTest.test_refuses_bad_mac_node_uuid_and_size",
                                                     "test_ticklogs.TickLogsTest.test_parse_keys"], run: ticklog_refusals },
        Check { name: "ticklog.match_file_cap", covers: &["test_ticklogs.TickLogsTest.test_refuses_bad_mac_node_uuid_and_size"],
                run: ticklog_file_cap },
        Check { name: "ticklog.total_capped_oldest_first", covers: &["test_ticklogs.TickLogsTest.test_total_is_capped_oldest_first"],
                run: ticklog_total_cap },
        Check { name: "ticklog.old_files_deleted", covers: &["test_ticklogs.TickLogsTest.test_old_files_are_deleted"], run: ticklog_old_files },
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[
    ("test_telemetry.TelemetryTest.test_netstats_past_a_day_are_dropped_from_memory",
     "needs NETSTATS_TTL (24 h) to pass; netstats in the admin view are otherwise checked by uploads.netstats"),
];

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------

static TMP_N: AtomicU32 = AtomicU32::new(0);

/// A folder for key files and pre-made data, made before a server starts in it. Removed on drop
/// (declare it before the Server, or keep it last in a struct, so the server stops first).
struct Tmp(PathBuf);

impl Tmp {
    fn new() -> R<Tmp> {
        let d = std::env::temp_dir().join("match-harness-spectate")
            .join(format!("{}-{}", std::process::id(), TMP_N.fetch_add(1, Ordering::SeqCst)));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d)?;
        Ok(Tmp(d))
    }
    fn file(&self, name: &str, text: &str) -> R<String> {
        let p = self.0.join(name);
        if let Some(parent) = p.parent() {
            std::fs::create_dir_all(parent)?;
        }
        std::fs::write(&p, text)?;
        Ok(p.to_string_lossy().into_owned())
    }
}

impl Drop for Tmp {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

/// A stand-in Blaze API: GET /spectatable answers `list` (status, body), changeable meanwhile.
fn blaze(list: Value) -> R<(Fake, Arc<Mutex<(u16, Value)>>)> {
    let shared = Arc::new(Mutex::new((200u16, list)));
    let s2 = shared.clone();
    let fake = Fake::start(move |req| {
        if req.path.ends_with("/spectatable") {
            let (st, v) = s2.lock().unwrap().clone();
            Reply::json(st, &v)
        } else if req.path.ends_with("/join-grant") {
            // The lobby's password is "secret"; the match server says who is a friend.
            let b: Value = serde_json::from_slice(&req.body).unwrap_or_default();
            if b["password"] == json!("secret") || b["friend"] == json!(true) { Reply::json(200, &json!({})) }
            else { Reply::json(403, &json!({"error": "wrong password"})) }
        } else {
            Reply::empty(404)
        }
    })?;
    Ok((fake, shared))
}

/// A server with a Blaze watcher list stand-in and the rink on. Fields drop in order: the server
/// stops before its folder goes.
struct Env {
    s: Server,
    blaze: Fake,
    list: Arc<Mutex<(u16, Value)>>,
    _tmp: Tmp,
}

impl Env {
    fn new(c: &Ctx, list: Value) -> R<Env> {
        let tmp = Tmp::new()?;
        let (blaze, list) = blaze(list)?;
        let ok = tmp.file("observer.key", OBSERVER_KEY)?;
        let rk = tmp.file("rink.key", RINK_KEY)?;
        let s = c.start(Opts::new().in_dir(&tmp.0).args(["--blaze-api".to_string(), format!("{}/nhl14", blaze.url()),
                                                         "--observer-key-file".into(), ok, "--rink-key-file".into(), rk]))?;
        Ok(Env { s, blaze, list, _tmp: tmp })
    }

    fn set_list(&self, st: u16, v: Value) {
        *self.list.lock().unwrap() = (st, v);
    }

    fn polls(&self) -> usize {
        self.blaze.hits_to("/nhl14/spectatable").len()
    }
}

/// The Blaze presence report: these games (ids as strings) going on.
fn presence(s: &Server, slot: Option<&str>, games: Value, draining: bool) -> R {
    let mut h = vec![("X-Server-Key", KEY)];
    if let Some(sl) = slot {
        h.push(("X-Blaze-Slot", sl));
    }
    let (st, b) = s.call("POST", "/api/server/presence", Some(&json!({"players": {}, "games": games, "draining": draining})), None, &h)?;
    eq!(st, 200, "presence {b}");
    Ok(())
}

fn game(id: &str, players: &[&str]) -> Value {
    json!({"id": id, "mode": "Versus", "players": players, "playing": true, "minutes": 3})
}

fn lobbies_game(s: &Server, id: &str) -> R<Option<Value>> {
    let (_, b) = s.get("/api/lobbies")?;
    Ok(b["games"].as_array().and_then(|g| g.iter().find(|g| g["id"] == json!(id)).cloned()))
}

/// Waits (12 s at most: a poll every WATCHERS_POLL 5 s) until /api/lobbies shows game `id`'s
/// `watchable` as `want`.
fn wait_watchable(s: &Server, id: &str, want: bool) -> R {
    let ok = wait_for(Duration::from_secs(12), || {
        lobbies_game(s, id).ok().flatten().is_some_and(|g| g["watchable"] == json!(want))
    });
    ensure!(ok, "game {id} watchable never became {want}: {:?}", lobbies_game(s, id)?);
    Ok(())
}

/// A watch environment with game 42 listed and watchable.
fn watch_env(c: &Ctx) -> R<Env> {
    let e = Env::new(c, json!({"42": {"delay": 0, "mode": "teamplay", "watchers": ["@Observer1", "@Observer2"]}}))?;
    presence(&e.s, None, json!([game("42", &["user_9"])]), false)?;
    wait_watchable(&e.s, "42", true)?;
    Ok(e)
}

/// Numbers compare by value (Python writes -10.0 where another writer may write -10).
fn same(a: &Value, b: &Value) -> bool {
    match (a, b) {
        (Value::Number(x), Value::Number(y)) => x.as_f64() == y.as_f64(),
        (Value::Array(x), Value::Array(y)) => x.len() == y.len() && x.iter().zip(y).all(|(p, q)| same(p, q)),
        (Value::Object(x), Value::Object(y)) => x.len() == y.len() && x.iter().all(|(k, v)| y.get(k).is_some_and(|w| same(v, w))),
        _ => a == b,
    }
}

fn sample() -> Value {
    json!({"puck": [1.0, 0.1, -2.0], "players": [[0, 3, 4.5, -1.25], [1, 19, -10, 6]], "score": [1, 2], "period": 2, "clock": 754})
}

fn with(mut v: Value, k: &str, x: Value) -> Value {
    v[k] = x;
    v
}

fn rink_post(s: &Server, id: &str, body: &[u8], key: &str) -> R<(u16, Value)> {
    let r = s.raw("POST", &format!("/api/rink/{id}"), &[("X-Rink-Key", key), ("Content-Type", "application/json")], body)?;
    Ok((r.status, r.json()))
}

fn batch(t: i64, samples: Value) -> Vec<u8> {
    json!({"t": t, "hz": 10, "samples": samples}).to_string().into_bytes()
}

/// A browser's GET /api/rink/<id>/stream.
struct Sse {
    status: u16,
    headers: Vec<(String, String)>,
    r: BufReader<TcpStream>,
}

impl Sse {
    fn open(port: u16, id: &str) -> R<Sse> {
        Sse::open_from(port, id, None)
    }

    /// A viewer at `ip` (X-Forwarded-For, trusted from loopback): streams are limited per address.
    fn open_from(port: u16, id: &str, ip: Option<&str>) -> R<Sse> {
        let mut t = TcpStream::connect(("127.0.0.1", port))?;
        t.set_read_timeout(Some(Duration::from_secs(10)))?;
        let xff = ip.map(|a| format!("X-Forwarded-For: {a}\r\n")).unwrap_or_default();
        t.write_all(format!("GET /api/rink/{id}/stream HTTP/1.1\r\nHost: 127.0.0.1\r\n{xff}\r\n").as_bytes())?;
        let mut r = BufReader::new(t);
        let (status, headers) = http::read_head(&mut r)?;
        Ok(Sse { status, headers, r })
    }

    fn header(&self, n: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case(n)).map(|(_, v)| v.as_str())
    }

    /// The next event block (its lines, without the blank line ending it), or None on timeout/close.
    fn next(&mut self, timeout: Duration) -> Option<String> {
        let _ = self.r.get_ref().set_read_timeout(Some(timeout));
        let mut block = String::new();
        loop {
            let mut line = String::new();
            match self.r.read_line(&mut line) {
                Ok(0) | Err(_) => return None,
                Ok(_) => {}
            }
            if line == "\n" || line == "\r\n" {
                if block.is_empty() {
                    continue;
                }
                return Some(block);
            }
            block.push_str(&line);
        }
    }

    /// The next event carrying data, parsed (comments and retry blocks skipped).
    fn next_data(&mut self, timeout: Duration) -> Option<Value> {
        let end = Instant::now() + timeout;
        loop {
            let left = end.checked_duration_since(Instant::now())?;
            let b = self.next(left.max(Duration::from_millis(1)))?;
            if let Some(d) = b.lines().find_map(|l| l.strip_prefix("data: ")) {
                if b.contains("event: end") {
                    return Some(json!({"__end": true}));
                }
                return serde_json::from_str(d).ok();
            }
        }
    }
}

fn player_line() -> Value {
    json!({"v": 1, "src": "relay", "game": 42, "ts": 1_700_000_000_000u64, "kind": "player", "slot": 0,
           "interval_s": 10, "rtt_ms": 60, "jitter_ms": 4, "resend_requests": 0, "arrival_offset_ms_p50": -3})
}

fn telemetry_post(s: &Server, body: &str) -> R<(u16, Value)> {
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY), ("Content-Type", "application/x-ndjson")], body.as_bytes())?;
    Ok((r.status, r.json()))
}

fn admin(s: &Server) -> R<Value> {
    let (st, b) = s.key_get("/api/server/telemetry")?;
    eq!(st, 200, "{b}");
    Ok(b)
}

/// An admin-view game's players without their "last" line.
fn admin_players(s: &Server, game: i64) -> R<Vec<Value>> {
    let a = admin(s)?;
    let g = a["games"].as_array().and_then(|g| g.iter().find(|g| g["game"] == json!(game)).cloned());
    Ok(g.map(|g| g["players"].as_array().cloned().unwrap_or_default().into_iter()
        .map(|mut p| { p.as_object_mut().map(|o| o.remove("last")); p }).collect()).unwrap_or_default())
}

fn utc_day() -> String {
    // Days since 1970 to a civil date (Howard Hinnant's algorithm).
    let days = (now_unix() / 86400.0).floor() as i64;
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 };
    format!("{y:04}-{m:02}-{d:02}")
}

fn bearer(token: &str) -> String {
    format!("Bearer {token}")
}

// ---------------------------------------------------------------------------------------------
// Watch
// ---------------------------------------------------------------------------------------------

fn watch_flow(c: &Ctx) -> R {
    let e = watch_env(c)?;
    let s = &e.s;
    // The stand-in saw the observer key.
    ensure!(e.blaze.hits_to("/nhl14/spectatable").iter().all(|r| r.header("X-Observer-Key") == Some(OBSERVER_KEY)));
    let g = lobbies_game(s, "42")?.ok_or("game 42 not listed")?;
    eq!(g["watchers"], json!(["@Observer1", "@Observer2"]));
    let token = s.register("user_1")?;
    eq!(s.post("/api/spectate", json!({"gameId": "42"}))?.0, 401);
    eq!(s.post_t("/api/spectate", json!({"gameId": "7"}), &token)?.0, 404);
    let (st, sent) = s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?;
    eq!((st, sent["status"].clone()), (200, json!("no_client")), "{sent}");
    let (st, p) = s.get_t("/api/spectate/pending", &token)?;
    eq!((st, p["gameId"].clone(), p["mode"].clone()), (200, json!("42"), json!("teamplay")), "{p}");
    eq!(p["id"], sent["id"]);
    // Handed out again until a game says what became of it: the one that took it may have closed.
    eq!(s.get_t("/api/spectate/pending", &token)?, (200, p.clone()));
    eq!(s.post_t("/api/spectate/ack", json!({"id": p["id"], "result": "nope"}), &token)?.0, 400);
    eq!(s.post_t("/api/spectate/ack", json!({"id": "made-up", "result": "busy"}), &token)?.0, 404);
    eq!(s.post_t("/api/spectate/ack", json!({"id": p["id"], "result": "busy"}), &token)?.0, 200);
    eq!(s.get_t("/api/spectate/pending", &token)?, (204, Value::Null));
    let (_, st2) = s.get_t("/api/spectate/status", &token)?;
    eq!((st2["state"].clone(), st2["client"].clone(), st2["gameId"].clone()), (json!("busy"), json!(true), json!("42")), "{st2}");
    eq!(s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?.1["status"], json!("sent"));
    eq!(s.get_t("/api/spectate/status", &token)?.1["state"], json!("waiting"));
    s.get_t("/api/spectate/pending", &token)?;
    eq!(s.get_t("/api/spectate/status", &token)?.1["state"], json!("joining"));
    for p in ["/api/spectate/pending", "/api/spectate/status"] {
        eq!(s.get(p)?.0, 401, "{p}");
    }
    Ok(())
}

fn long_poll_route(c: &Ctx) -> R {
    let e = watch_env(c)?;
    let s = &e.s;
    let token = s.register("user_3")?;
    let port = s.http_port;
    let t2 = token.clone();
    let held = std::thread::spawn(move || {
        let a = bearer(&t2);
        http::request(port, "GET", "/api/spectate/pending?wait=10", &[("Authorization", &a)], b"")
    });
    sleep_ms(300);
    eq!(s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?.1["status"], json!("sent"));
    let t0 = Instant::now();
    let r = held.join().map_err(|_| Fail("poll thread panicked".into()))??;
    ensure!(t0.elapsed() < Duration::from_secs(3), "the held poll was not woken by the request");
    eq!((r.status, r.json()["gameId"].clone()), (200, json!("42")), "{}", r.text());
    // Signing out ends the cached sign-in at once.
    s.post_t("/api/logout", json!({}), &token)?;
    eq!(s.get_t("/api/spectate/status", &token)?.0, 401);
    Ok(())
}

fn watch_rate_limit(c: &Ctx) -> R {
    let e = watch_env(c)?;
    let token = e.s.register("user_2")?;
    for i in 0..10 {
        eq!(e.s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?.0, 200, "press {i}");
    }
    eq!(e.s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?.0, 429);
    // Per account: another one still may.
    let other = e.s.register("user_4")?;
    eq!(e.s.post_t("/api/spectate", json!({"gameId": "42"}), &other)?.0, 200);
    Ok(())
}

fn request_expires(c: &Ctx) -> R {
    let e = watch_env(c)?;
    let token = e.s.register("user_1")?;
    eq!(e.s.post_t("/api/spectate", json!({"gameId": "42"}), &token)?.0, 200);
    eq!(e.s.get_t("/api/spectate/status", &token)?.1["state"], json!("waiting"));
    std::thread::sleep(Duration::from_secs(182)); // SPECTATE_TTL 180 s
    eq!(e.s.get_t("/api/spectate/status", &token)?.1["state"], json!("expired"));
    eq!(e.s.get_t("/api/spectate/pending", &token)?.0, 204);
    Ok(())
}

fn new_request_replaces_old(c: &Ctx) -> R {
    let e = Env::new(c, json!({"42": {"delay": 0, "mode": "teamplay", "watchers": []},
                               "43": {"delay": 0, "mode": "versus", "watchers": []}}))?;
    let s = &e.s;
    presence(s, None, json!([game("42", &["user_8"]), game("43", &["user_9"])]), false)?;
    wait_watchable(s, "42", true)?;
    wait_watchable(s, "43", true)?;
    let (a, b) = (s.register("user_1")?, s.register("user_2")?);
    let first = s.post_t("/api/spectate", json!({"gameId": "42"}), &a)?.1;
    sleep_ms(5);
    let second = s.post_t("/api/spectate", json!({"gameId": "43"}), &a)?.1;
    ensure!(first["id"] != second["id"], "{first} {second}");
    // Accounts apart: the other account has nothing.
    eq!(s.get_t("/api/spectate/pending", &b)?.0, 204);
    eq!(s.get_t("/api/spectate/status", &b)?.1["state"], json!("none"));
    let (st, p) = s.get_t("/api/spectate/pending", &a)?;
    eq!((st, p["gameId"].clone(), p["mode"].clone()), (200, json!("43"), json!("versus")));
    eq!(s.post_t("/api/spectate/ack", json!({"id": first["id"], "result": "joined"}), &a)?.0, 404);
    eq!(s.post_t("/api/spectate/ack", json!({"id": second["id"], "result": "joined"}), &a)?.0, 200);
    Ok(())
}

fn long_poll_cap(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("user_1")?;
    // Held up to its wait, then 204.
    let t0 = Instant::now();
    eq!(s.get_t("/api/spectate/pending?wait=1", &token)?.0, 204);
    ensure!(t0.elapsed() >= Duration::from_millis(900), "not held: {:?}", t0.elapsed());
    // SPECTATE_MAX_HELD (400) held at once server-wide: one more is answered at once.
    let auth = bearer(&token);
    let mut held = Vec::new();
    for _ in 0..400 {
        let mut t = TcpStream::connect(("127.0.0.1", s.http_port))?;
        t.write_all(format!("GET /api/spectate/pending?wait=20 HTTP/1.1\r\nHost: x\r\nAuthorization: {auth}\r\n\r\n").as_bytes())?;
        held.push(t);
    }
    sleep_ms(3000);
    let t0 = Instant::now();
    eq!(s.get_t("/api/spectate/pending?wait=10", &token)?.0, 204);
    ensure!(t0.elapsed() < Duration::from_secs(2), "the poll past the cap was held {:?}", t0.elapsed());
    // The held ones are still waiting (none answered yet).
    let mut answered = 0;
    for t in &held {
        t.set_read_timeout(Some(Duration::from_millis(5)))?;
        let mut b = [0u8; 1];
        if matches!((&*t).read(&mut b), Ok(n) if n > 0) {
            answered += 1;
        }
    }
    eq!(answered, 0, "held polls answered early");
    Ok(())
}

fn delay_from_server(c: &Ctx) -> R {
    let e = Env::new(c, json!({"42": {"delay": 5, "mode": "teamplay", "watchers": []}}))?;
    let s = &e.s;
    presence(s, None, json!([game("42", &["user_9"]), game("7", &["user_8"])]), false)?;
    wait_watchable(s, "42", true)?;
    // Delay 5: a batch reaches viewers 5 s after it came.
    eq!(rink_post(s, "42", &batch(1, json!([sample()])), RINK_KEY)?.0, 200);
    let t0 = Instant::now();
    let mut v = Sse::open(s.http_port, "42")?;
    eq!(v.status, 200);
    ensure!(v.next_data(Duration::from_secs(10)).is_some(), "no batch within 10 s");
    let took = t0.elapsed();
    ensure!(took >= Duration::from_secs(3), "a delay-5 game's batch came after {took:?}");
    // A game not in the list (7): no delay.
    eq!(rink_post(s, "7", &batch(1, json!([sample()])), RINK_KEY)?.0, 200);
    let t0 = Instant::now();
    let mut v7 = Sse::open(s.http_port, "7")?;
    ensure!(v7.next_data(Duration::from_secs(3)).is_some() && t0.elapsed() < Duration::from_secs(2), "game 7 delayed");
    // A delay that isn't a number counts as 0, from the next poll on.
    let before = e.polls();
    e.set_list(200, json!({"42": {"delay": "x", "mode": "teamplay", "watchers": []}}));
    ensure!(wait_for(Duration::from_secs(12), || e.polls() > before + 1), "not polled again");
    eq!(rink_post(s, "42", &batch(2, json!([sample()])), RINK_KEY)?.0, 200);
    let t0 = Instant::now();
    let mut v2 = Sse::open(s.http_port, "42")?;
    ensure!(v2.next_data(Duration::from_secs(3)).is_some() && t0.elapsed() < Duration::from_secs(2),
            "delay \"x\" still held the batch back");
    Ok(())
}

fn failed_poll_keeps_list(c: &Ctx) -> R {
    let e = Env::new(c, json!({"42": {"delay": 0, "mode": "teamplay", "watchers": ["@Observer1"]}}))?;
    presence(&e.s, None, json!([game("42", &["user_9"])]), false)?;
    wait_watchable(&e.s, "42", true)?;
    let before = e.polls();
    e.set_list(500, json!({}));
    ensure!(wait_for(Duration::from_secs(12), || e.polls() > before), "not polled again");
    sleep_ms(1200);
    eq!(lobbies_game(&e.s, "42")?.ok_or("no game")?["watchable"], json!(true), "after a failed poll");
    // But a list older than WATCHERS_TTL (20 s) is dropped. Presence holds 30 s: refresh it.
    std::thread::sleep(Duration::from_secs(12));
    presence(&e.s, None, json!([game("42", &["user_9"])]), false)?;
    ensure!(wait_for(Duration::from_secs(15), || lobbies_game(&e.s, "42").ok().flatten()
        .is_some_and(|g| g["watchable"] == json!(false))), "an old list was kept past WATCHERS_TTL");
    Ok(())
}

fn slots_polled(c: &Ctx) -> R {
    let tmp = Tmp::new()?;
    let (fa, _) = blaze(json!({"501": {"delay": 30, "mode": "versus", "watchers": ["@O1"]}}))?;
    let (fb, _) = blaze(json!({"502": {"delay": 0, "mode": "teamplay", "watchers": []}}))?;
    let key = tmp.file("observer.key", OBSERVER_KEY)?;
    let rk = tmp.file("rink.key", RINK_KEY)?;
    // As production writes it: two slots, a space after the comma.
    let apis = format!("a={}/nhl14, b={}/nhl14", fa.url(), fb.url());
    let s = c.start(Opts::new().in_dir(&tmp.0).args(["--blaze-api".to_string(), apis, "--observer-key-file".into(), key,
                                                     "--rink-key-file".into(), rk]))?;
    let g501 = json!({"id": "501", "mode": "Versus", "players": ["Ann_1", "Ben_1"], "playing": true});
    let g502 = json!({"id": "502", "mode": "Versus", "players": ["Cal_1", "Eve_1"], "playing": true});
    // Only slot a lists a game: only slot a's Blaze is asked.
    presence(&s, Some("a"), json!([g501]), false)?;
    presence(&s, Some("b"), json!([]), false)?;
    ensure!(wait_for(Duration::from_secs(8), || !fa.hits_to("/nhl14/spectatable").is_empty()), "slot a never polled");
    sleep_ms(6000);
    eq!(fb.hits_to("/nhl14/spectatable").len(), 0, "slot b polled with no game");
    presence(&s, Some("b"), json!([g502]), false)?;
    ensure!(wait_for(Duration::from_secs(8), || !fb.hits_to("/nhl14/spectatable").is_empty()), "slot b never polled");
    wait_watchable(&s, "501", true)?;
    wait_watchable(&s, "502", true)?;
    eq!(lobbies_game(&s, "501")?.unwrap()["watchers"], json!(["@O1"]));
    // Routed per slot: 502's mode is slot b's.
    let viewer = s.register("Dee_1")?;
    eq!(s.post_t("/api/spectate", json!({"gameId": "502"}), &viewer)?.0, 200);
    eq!(s.get_t("/api/spectate/pending", &viewer)?.1["mode"], json!("teamplay"));
    // Slot a drains: its game is no longer offered, slot b's is.
    presence(&s, Some("a"), json!([g501]), true)?;
    wait_watchable(&s, "501", false)?;
    eq!(lobbies_game(&s, "502")?.unwrap()["watchable"], json!(true));
    let (st, out) = s.post_t("/api/spectate", json!({"gameId": "501"}), &viewer)?;
    eq!(st, 404, "{out}");
    eq!(s.post_t("/api/spectate", json!({"gameId": "502"}), &viewer)?.0, 200);
    eq!(s.post_t("/api/spectate", json!({"gameId": "503"}), &viewer)?.0, 404);
    // The rink keeps 501's delay (30 s) while draining.
    eq!(rink_post(&s, "501", &batch(1, json!([sample()])), RINK_KEY)?.0, 200);
    let mut v = Sse::open(s.http_port, "501")?;
    ensure!(v.next_data(Duration::from_secs(2)).is_none(), "a delay-30 game's batch came at once");
    drop(v);
    drop(s);
    Ok(())
}

/// Spectate on a match that is on no public list: its password or a friend in it lets the account
/// watch, as they let it join. One Blaze does not call watchable, or one's own, is refused.
fn private_games(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let live = |id: &str, player: &str, access: &str, watch: bool| {
        let mut g = game(id, &[player]);
        g["join"] = json!({"ok": false, "why": "every position is taken", "access": access, "in_progress": true, "watch": watch, "open": []});
        g
    };
    let (viewer, friend) = (e.s.register("Dee_1")?, e.s.register("Fay_1")?);
    presence(&e.s, None, json!([live("61", "Ann_1", "password", true), live("62", "Fay_1", "friends", true),
                                live("63", "Ann_1", "public", false), live("64", "Dee_1", "public", true)]), false)?;
    let watch = |body: Value| e.s.post_t("/api/spectate", body, &viewer);
    eq!(lobbies_game(&e.s, "61")?.unwrap()["join"]["watch"], json!(true));
    eq!(watch(json!({"gameId": "61"}))?.0, 403);
    eq!(watch(json!({"gameId": "61", "password": "nope"}))?.0, 403);
    eq!(watch(json!({"gameId": "61", "password": "secret"}))?.0, 200);
    eq!(e.s.get_t("/api/spectate/pending", &viewer)?.1["seat"], json!(""));
    eq!(watch(json!({"gameId": "62"}))?.0, 403);
    eq!(watch(json!({"gameId": "63"}))?.0, 404);
    eq!(watch(json!({"gameId": "64"}))?.0, 409);
    eq!(e.s.post_t("/api/friends", json!({"username": "Fay_1"}), &viewer)?.0, 200);
    eq!(e.s.post_t("/api/friends", json!({"username": "Dee_1"}), &friend)?.0, 200);
    eq!(watch(json!({"gameId": "62"}))?.0, 200);
    presence(&e.s, None, json!([live("61", "Ann_1", "public", true)]), true)?;
    eq!(lobbies_game(&e.s, "61")?.unwrap()["join"]["watch"], json!(false), "a draining server's game");
    eq!(watch(json!({"gameId": "61"}))?.0, 404);
    Ok(())
}

fn one_url(c: &Ctx) -> R {
    let tmp = Tmp::new()?;
    let (f, _) = blaze(json!({}))?;
    let key = tmp.file("observer.key", OBSERVER_KEY)?;
    let s = c.start(Opts::new().in_dir(&tmp.0).args(["--blaze-api".to_string(), format!("{}/nhl14", f.url()),
                                                     "--observer-key-file".into(), key]))?;
    sleep_ms(1500);
    eq!(f.hits.lock().unwrap().len(), 0, "polled with no game going on");
    // A slot's game still turns the one list's poll on.
    presence(&s, Some("a"), json!([game("501", &["Ann_1"])]), false)?;
    ensure!(wait_for(Duration::from_secs(8), || !f.hits_to("/nhl14/spectatable").is_empty()), "never polled");
    eq!(lobbies_game(&s, "501")?.ok_or("no game")?["watchable"], json!(false));
    drop(s);
    Ok(())
}

// ---------------------------------------------------------------------------------------------
// The rink
// ---------------------------------------------------------------------------------------------

/// Posts a batch to game `id` and reads back the event a new viewer gets.
fn cleaned(e: &Env, id: &str, body: &[u8]) -> R<Value> {
    let (st, b) = rink_post(&e.s, id, body, RINK_KEY)?;
    eq!(st, 200, "{b}");
    let mut v = Sse::open(e.s.http_port, id)?;
    v.next_data(Duration::from_secs(5)).ok_or_else(|| Fail("no event".into()))
}

fn batches_cleaned(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let raw = json!({"t": 100, "hz": 10, "samples": [sample()], "extra": 1}).to_string();
    let (st, b) = rink_post(&e.s, "42", raw.as_bytes(), RINK_KEY)?;
    eq!((st, b.clone()), (200, json!({"samples": 1})));
    let mut v = Sse::open(e.s.http_port, "42")?;
    eq!(v.status, 200);
    ensure!(v.header("Content-Type").is_some_and(|t| t.starts_with("text/event-stream")), "{:?}", v.headers);
    eq!(v.header("Cache-Control"), Some("no-cache"));
    let first = v.next(Duration::from_secs(5)).ok_or("no first block")?;
    ensure!(first.starts_with("retry: "), "{first}");
    let ev = v.next(Duration::from_secs(5)).ok_or("no batch")?;
    ensure!(ev.starts_with("id: "), "{ev}");
    let data: Value = serde_json::from_str(ev.lines().find_map(|l| l.strip_prefix("data: ")).ok_or("no data line")?)?;
    ensure!(same(&data, &json!({"t": 100, "hz": 10, "samples": [sample()]})), "{data}");
    // Unknowns become null.
    let d = cleaned(&e, "43", &batch(1, json!([with(with(with(sample(), "score", Value::Null), "period", Value::Null), "clock", Value::Null)])))?;
    eq!((d["samples"][0]["score"].clone(), d["samples"][0]["period"].clone(), d["samples"][0]["clock"].clone()),
        (Value::Null, Value::Null, Value::Null));
    let d = cleaned(&e, "44", &batch(1, json!([with(sample(), "puck", json!([1, 2, 1e9]))])))?;
    eq!(d["samples"][0]["puck"], Value::Null);
    Ok(())
}

fn batches_refused(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let s = &e.s;
    let bad = [json!({}), json!({"t": -1, "hz": 10, "samples": [sample()]}), json!({"t": 1, "hz": 0, "samples": [sample()]}),
               json!({"t": 1, "hz": 10, "samples": []}), json!({"t": 1, "hz": 10, "samples": [with(sample(), "players", json!([[2, 1, 0, 0]]))]}),
               json!({"t": 1, "hz": 10, "samples": [with(sample(), "players", json!(vec![json!([0, 1, 0, 0]); 41]))]})];
    for b in &bad {
        eq!(rink_post(s, "42", b.to_string().as_bytes(), RINK_KEY)?.0, 400, "{b}");
    }
    eq!(rink_post(s, "42", b"not json", RINK_KEY)?.0, 400);
    // A refused batch makes no rink.
    eq!(Sse::open(s.http_port, "42")?.status, 404);
    // Too big (RINK_MAX_BODY 64 KB).
    let big = format!("{{\"pad\": \"{}\"}}", "x".repeat(70 * 1024));
    eq!(rink_post(s, "42", big.as_bytes(), RINK_KEY)?.0, 413);
    Ok(())
}

fn rink_delay_and_ingest(c: &Ctx) -> R {
    let e = Env::new(c, json!({"42": {"delay": 30, "mode": "teamplay", "watchers": []}}))?;
    let s = &e.s;
    presence(s, None, json!([game("42", &["user_9"])]), false)?;
    wait_watchable(s, "42", true)?;
    let raw = batch(5, json!([sample()]));
    eq!(rink_post(s, "42", &raw, "wrong")?.0, 403);
    eq!(rink_post(s, "42", &raw, "")?.0, 403);
    eq!(rink_post(s, "42", &raw, RINK_KEY)?, (200, json!({"samples": 1})));
    // Live: the lobby shows the rink.
    ensure!(wait_for(Duration::from_secs(3), || lobbies_game(s, "42").ok().flatten().is_some_and(|g| g["rink"] == json!(true))),
            "rink not shown live");
    // A game with a delay: held back.
    let mut v = Sse::open(s.http_port, "42")?;
    eq!(v.status, 200);
    ensure!(v.next_data(Duration::from_secs(2)).is_none(), "delayed batch came at once");
    eq!(rink_post(s, "42", b"{}", RINK_KEY)?.0, 400);
    eq!(rink_post(s, "x1", &raw, RINK_KEY)?.0, 404);
    eq!(Sse::open(s.http_port, "999")?.status, 404, "a game with no rink");
    Ok(())
}

fn stream_wakes(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let s = &e.s;
    let raw = batch(5, json!([sample()]));
    eq!(rink_post(s, "42", &raw, RINK_KEY)?.0, 200);
    let mut v = Sse::open(s.http_port, "42")?;
    ensure!(v.next_data(Duration::from_secs(3)).is_some(), "no first batch");
    sleep_ms(300);
    let sent = Instant::now();
    eq!(rink_post(s, "42", &raw, RINK_KEY)?.0, 200);
    let ev = v.next(Duration::from_secs(5)).ok_or("no second batch")?;
    ensure!(ev.starts_with("id: ") && ev.contains("\ndata: {"), "{ev}");
    ensure!(sent.elapsed() < Duration::from_secs(1), "woken after {:?}", sent.elapsed());
    Ok(())
}

fn stream_ends_when_quiet(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let s = &e.s;
    eq!(rink_post(s, "42", &batch(5, json!([sample()])), RINK_KEY)?.0, 200);
    let mut v = Sse::open(s.http_port, "42")?;
    ensure!(v.next_data(Duration::from_secs(3)).is_some(), "no batch");
    // RINK_IDLE 90 s with no batch: heartbeats (every 15 s), then the end event.
    let (mut beats, mut end) = (0, String::new());
    let deadline = Instant::now() + Duration::from_secs(120);
    while Instant::now() < deadline {
        let Some(b) = v.next(Duration::from_secs(30)) else { break };
        if b.starts_with(": keepalive") {
            beats += 1;
        } else if b.contains("event: end") {
            end = b;
            break;
        }
    }
    ensure!(beats >= 4, "{beats} heartbeats in 90 s");
    eq!(end.trim_end(), "event: end\ndata: {}");
    eq!(Sse::open(s.http_port, "42")?.status, 404, "a quiet rink is gone");
    Ok(())
}

fn stream_limit(c: &Ctx) -> R {
    let e = Env::new(c, json!({}))?;
    let s = &e.s;
    eq!(rink_post(s, "42", &batch(5, json!([sample()])), RINK_KEY)?.0, 200);
    // RINK_STREAMS_EACH (8) per viewer address; the next from that address is 503.
    let mut open = Vec::new();
    for i in 0..8 {
        let v = Sse::open_from(s.http_port, "42", Some("192.0.2.1"))?;
        eq!(v.status, 200, "stream {i} from one address");
        open.push(v);
    }
    eq!(Sse::open_from(s.http_port, "42", Some("192.0.2.1"))?.status, 503, "a 9th from one address");
    // RINK_MAX_STREAMS (200) at once over all addresses; the next one is 503.
    for i in 8..200 {
        let ip = format!("192.0.2.{}", 2 + i / 8);
        let v = Sse::open_from(s.http_port, "42", Some(&ip))?;
        eq!(v.status, 200, "stream {i}");
        open.push(v);
    }
    eq!(Sse::open_from(s.http_port, "42", Some("198.51.100.1"))?.status, 503, "past 200 in all");
    drop(open);
    ensure!(wait_for(Duration::from_secs(20), || Sse::open(s.http_port, "42").is_ok_and(|v| v.status == 200)),
            "a stream slot never came free after viewers left");
    // Without a rink key the routes don't exist.
    let plain = c.server()?;
    eq!(rink_post(&plain, "42", &batch(5, json!([sample()])), RINK_KEY)?.0, 404);
    eq!(Sse::open(plain.http_port, "42")?.status, 404);
    eq!(plain.get("/api/lobbies")?.1["games"], json!([]));
    Ok(())
}

// ---------------------------------------------------------------------------------------------
// Telemetry
// ---------------------------------------------------------------------------------------------

fn telemetry_valid(c: &Ctx) -> R {
    let s = c.server()?;
    let p = player_line();
    let good = [p.clone(),
                json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "join", "slot": 3, "detail": {"team": "home"}}),
                json!({"v": 1, "src": "relay", "game": 42, "ts": 1, "kind": "ticks", "ticks": 300, "interval_ms_p99": 34.1})];
    for g in &good {
        eq!(telemetry_post(&s, &g.to_string())?, (200, json!({"accepted": 1, "rejected": 0})), "{g}");
    }
    let ev = json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "join"});
    let mut no_ts = p.clone();
    no_ts.as_object_mut().unwrap().remove("ts");
    let mut bad: Vec<String> = [with(p.clone(), "v", json!(2)), with(p.clone(), "v", json!(true)), with(p.clone(), "src", json!("client")),
                                with(p.clone(), "game", json!("42")), with(p.clone(), "game", json!(0)), with(p.clone(), "kind", json!("other")),
                                with(p.clone(), "rtt_ms", json!(-1)), with(p.clone(), "rtt_ms", json!("60")),
                                with(p.clone(), "ip", json!("192.0.2.1")), with(p.clone(), "slot", Value::Null), no_ts, json!([]), json!("x"),
                                json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "dance"}),
                                with(with(ev.clone(), "event", json!("kick")), "reason", json!("from 192.0.2.1")),
                                with(ev.clone(), "detail", json!({"peer": "2001:db8::1"})),
                                with(ev.clone(), "detail", json!({"port": 3659})),
                                with(ev.clone(), "detail", json!({"Host": "relay.example.invalid"}))]
        .iter().map(|v| v.to_string()).collect();
    // NaN, which strict JSON readers of the file would choke on.
    bad.push(p.to_string().replace("\"rtt_ms\":60", "\"rtt_ms\":NaN"));
    bad.push(with(ev, "detail", json!({"x": 1})).to_string().replace("\"x\":1", "\"x\":NaN"));
    bad.push("not json".into());
    for b in &bad {
        eq!(telemetry_post(&s, b)?, (200, json!({"accepted": 0, "rejected": 1})), "{b}");
    }
    Ok(())
}

fn telemetry_ingest_retention(c: &Ctx) -> R {
    let mut s = c.server()?;
    s.stop();
    // Made while the server is down: an old day of ours, and someone else's file in the folder.
    let dir = s.dir.join("tel");
    std::fs::create_dir_all(&dir)?;
    std::fs::write(dir.join("telemetry-2000-01-01.jsonl"), "{}\n")?;
    std::fs::write(dir.join("netstats-2000-01-01.jsonl"), "{}\n")?;
    std::fs::write(dir.join("backup-2000-01-01.jsonl"), "x")?;
    s.opts.args = vec!["--telemetry-dir".into(), dir.to_string_lossy().into(), "--telemetry-days".into(), "2".into()];
    s.restart()?;
    let p = player_line();
    let body = format!("{}\n\nnot json\n{}\n", p, with(p.clone(), "ip", json!("192.0.2.1")));
    eq!(telemetry_post(&s, &body)?, (200, json!({"accepted": 1, "rejected": 2})));
    ensure!(!dir.join("telemetry-2000-01-01.jsonl").exists(), "old telemetry day kept");
    ensure!(!dir.join("netstats-2000-01-01.jsonl").exists(), "old netstats day kept");
    ensure!(dir.join("backup-2000-01-01.jsonl").exists(), "a file not ours was deleted");
    let day = std::fs::read_to_string(dir.join(format!("telemetry-{}.jsonl", utc_day())))?;
    let lines: Vec<Value> = day.lines().map(|l| serde_json::from_str(l).unwrap_or(Value::Null)).collect();
    eq!(lines, vec![p.clone()]);
    eq!(admin_players(&s, 42)?, vec![json!({"slot": 0, "team": null, "grade": "good", "rtt_ms": 60, "jitter_ms": 4, "loss_pct": 0.0})]);
    // A Blaze event naming the slot's side maps it.
    let join = json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "join", "slot": 0, "detail": {"team": "away"}});
    telemetry_post(&s, &join.to_string())?;
    eq!(admin_players(&s, 42)?[0]["team"], json!("away"));
    // Blaze's report event: the reporter's own side; a null team maps nothing.
    let report = json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "end", "slot": 0, "reason": "report",
                        "detail": {"status": "FINISHED", "team": "home"}});
    eq!(telemetry_post(&s, &report.to_string())?.1, json!({"accepted": 1, "rejected": 0}));
    eq!(admin_players(&s, 42)?[0]["team"], json!("home"));
    let nulled = with(report, "detail", json!({"status": "FINISHED", "team": null}));
    eq!(telemetry_post(&s, &nulled.to_string())?.1, json!({"accepted": 1, "rejected": 0}));
    eq!(admin_players(&s, 42)?[0]["team"], json!("home"));
    eq!(admin_players(&s, 7)?, Vec::<Value>::new());
    Ok(())
}

fn telemetry_line_without_rtt(c: &Ctx) -> R {
    let s = c.server()?;
    let p = player_line();
    telemetry_post(&s, &p.to_string())?;
    let mut flush = p.clone();
    flush.as_object_mut().unwrap().remove("rtt_ms");
    flush.as_object_mut().unwrap().remove("jitter_ms");
    telemetry_post(&s, &with(with(flush.clone(), "interval_s", json!(1)), "resend_requests", json!(3)).to_string())?;
    eq!(admin_players(&s, 42)?, vec![json!({"slot": 0, "team": null, "grade": "poor", "rtt_ms": 60, "jitter_ms": 4, "loss_pct": 10.0})]);
    let a = admin(&s)?;
    ensure!(a["games"][0]["players"][0]["last"].get("rtt_ms").is_none(), "{}", a["games"][0]);
    // Never measured: not listed.
    telemetry_post(&s, &with(flush.clone(), "slot", json!(1)).to_string())?;
    eq!(admin_players(&s, 42)?.iter().map(|p| p["slot"].clone()).collect::<Vec<_>>(), vec![json!(0)]);
    // A slot reused after a leave doesn't inherit the old RTT.
    telemetry_post(&s, &json!({"v": 1, "src": "blaze", "game": 42, "ts": 1, "kind": "event", "event": "leave", "slot": 0}).to_string())?;
    telemetry_post(&s, &flush.to_string())?;
    eq!(admin_players(&s, 42)?, Vec::<Value>::new());
    Ok(())
}

fn board(home: i64, away: i64) -> Value {
    json!({"away": "NOWL", "home": "DOGS", "away_score": away, "home_score": home, "period": "1", "clock": "20:00"})
}

fn telemetry_goals(c: &Ctx) -> R {
    let s = c.server()?;
    let (u1, u2, u3) = (s.register("User_1")?, s.register("User_2")?, s.register("User_3")?);
    presence(&s, None, json!([game("42", &["User_1", "User_2"]), game("43", &["User_3"])]), false)?;
    let push = |t: &str, b: Value| -> R { eq!(s.post_t("/api/live", b, t)?.0, 200); sleep_ms(20); Ok(()) };
    push(&u1, board(0, 0))?;
    let before = (now_unix() * 1000.0) as i64;
    push(&u1, with(with(board(1, 0), "period", json!("2")), "clock", json!("5:00")))?; // home scores
    let after = (now_unix() * 1000.0) as i64;
    push(&u2, board(0, 0))?; // user_2's first board: no goal
    push(&u2, board(1, 0))?; // the same goal, reported later
    push(&u1, board(2, 1))?; // both rose: no goal
    push(&u1, with(board(2, 2), "period", json!("OT")))?; // away scores
    push(&u2, board(0, 0))?; // a reset: a new baseline
    push(&u2, board(1, 0))?; // counts again, for user_2 only: the same goal
    let g = lobbies_game(&s, "42")?.ok_or("no game 42")?;
    let ev = g["events"].as_array().cloned().unwrap_or_default();
    eq!(ev.iter().map(|e| (e["team"].clone(), e["home_score"].clone(), e["away_score"].clone(), e["period"].clone())).collect::<Vec<_>>(),
        vec![(json!("home"), json!(1), json!(0), json!(2)), (json!("away"), json!(2), json!(2), json!("OT"))], "{g}");
    let t = ev[0]["t_ms"].as_i64().unwrap_or(0);
    ensure!(t >= before - 5 && t <= after + 5, "t_ms {t} not the first report's time ({before}..{after})");
    eq!(ev[0], json!({"t_ms": t, "type": "goal", "team": "home", "home_score": 1, "away_score": 0, "period": 2, "clock": "5:00"}));
    // Other teams on a player's board: another game, no goals from before.
    push(&u3, board(0, 0))?;
    push(&u3, board(1, 0))?;
    eq!(lobbies_game(&s, "43")?.unwrap()["events"].as_array().map(|a| a.len()), Some(1));
    push(&u3, json!({"away": "(A)", "home": "(H)", "away_score": 0, "home_score": 3, "period": "1", "clock": ""}))?;
    let g43 = lobbies_game(&s, "43")?.unwrap();
    ensure!(g43.get("events").is_none(), "{g43}");
    Ok(())
}

fn netstat(s: &Server, token: &str, body: Value) -> R<u16> {
    Ok(s.post_t("/api/netstats", body, token)?.0)
}

fn telemetry_robust(c: &Ctx) -> R {
    // One account uploading a lot of huge values moves nothing.
    let s = c.server()?;
    let t: Vec<String> = (1..=5).map(|i| s.register(&format!("user_{i}"))).collect::<R<_>>()?;
    for (i, vals) in [vec![50, 52], vec![60], vec![55], vec![58], vec![9999; 100]].iter().enumerate() {
        for v in vals {
            eq!(netstat(&s, &t[i], json!({"rtt_ms": v}))?, 200);
        }
    }
    let r = &admin(&s)?["netstats"]["rtt_ms"];
    eq!((r["accounts"].clone(), r["dropped"].clone(), r["p50"].as_f64()), (json!(4), json!(1), Some(56.5)), "{r}");
    // Most accounts at 0 makes the IQR 0: the few with resends still count.
    let s = c.server()?;
    for i in 0..23 {
        let tok = s.register(&format!("user_{i}"))?;
        let v = match i { 20 => 1, 21 => 3, 22 => 5, _ => 0 };
        eq!(netstat(&s, &tok, json!({"resend_requests": v}))?, 200);
    }
    let r = &admin(&s)?["netstats"]["resend_requests"];
    eq!((r["accounts"].clone(), r["dropped"].clone()), (json!(23), json!(0)), "{r}");
    ensure!(r["mean"].as_f64().unwrap_or(0.0) > 0.0, "{r}");
    // No netstats at all: an empty summary.
    eq!(admin(&c.server()?)?["netstats"], json!({}));
    Ok(())
}

fn telemetry_intake(c: &Ctx) -> R {
    let s = c.server()?;
    let p = player_line();
    let lines = [p.clone(), with(with(with(p.clone(), "slot", json!(1)), "rtt_ms", json!(200)), "jitter_ms", json!(30)),
                 json!({"v": 1, "src": "relay", "game": 42, "ts": 1, "kind": "ticks", "ticks": 300, "interval_ms_p99": 34}),
                 json!({"bad": 1})].iter().map(|v| v.to_string()).collect::<Vec<_>>().join("\n");
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", "wrong")], lines.as_bytes())?;
    eq!(r.status, 403);
    eq!(s.raw("POST", "/api/server/telemetry", &[], lines.as_bytes())?.status, 403);
    eq!(telemetry_post(&s, &lines)?, (200, json!({"accepted": 3, "rejected": 1})));
    // The game on the website: Blaze game 42, being played, with a scoreboard.
    let token = s.register("User_1")?;
    let (st, _) = s.key_post("/api/server/presence", json!({"players": {"User_1": "Playing"}, "games": [
        {"id": "42", "mode": "Versus", "playing": true, "minutes": 3, "players": ["User_1", "user_2"]}]}))?;
    eq!(st, 200);
    let g = lobbies_game(&s, "42")?.ok_or("no game")?;
    ensure!(g.get("quality").is_none(), "quality shown without a scoreboard: {g}");
    eq!(s.post_t("/api/live", board(0, 0), &token)?.0, 200);
    eq!(s.post_t("/api/live", board(0, 1), &token)?.0, 200);
    let g = lobbies_game(&s, "42")?.ok_or("no game")?;
    eq!(g["quality"]["players"].as_array().map(|a| a.iter().map(|p| (p["slot"].clone(), p["grade"].clone())).collect::<Vec<_>>()),
        Some(vec![(json!(0), json!("good")), (json!(1), json!("poor"))]), "{g}");
    ensure!(g["quality"]["updated_ms"].as_i64().is_some(), "{g}");
    eq!(g["events"].as_array().map(|a| a.iter().map(|e| (e["team"].clone(), e["away_score"].clone())).collect::<Vec<_>>()),
        Some(vec![(json!("away"), json!(1))]));
    // The admin view.
    eq!(s.get("/api/server/telemetry")?.0, 403);
    let a = admin(&s)?;
    eq!(a["games"][0]["game"], json!(42));
    eq!(a["games"][0]["ticks"]["interval_ms_p99"].as_f64(), Some(34.0));
    eq!(a["games"][0]["ticks"]["ticks"].as_f64(), Some(300.0));
    eq!(a["games"][0]["players"][1]["last"]["rtt_ms"], json!(200));
    // /api/status's latency averages the recent players.
    let st = s.get("/api/status")?.1;
    eq!(st["latency"]["players"], json!(2), "{st}");
    Ok(())
}

fn quality_expires(c: &Ctx) -> R {
    // QUALITY_TTL 60 s after the relay's last line the live view shows no quality.
    let s = c.server()?;
    telemetry_post(&s, &player_line().to_string())?;
    let token = s.register("User_1")?;
    let report = json!({"players": {}, "games": [{"id": "42", "mode": "Versus", "playing": true, "minutes": 3, "players": ["User_1"]}]});
    s.key_post("/api/server/presence", report.clone())?;
    s.post_t("/api/live", board(0, 0), &token)?;
    ensure!(lobbies_game(&s, "42")?.unwrap().get("quality").is_some(), "no quality at first");
    for _ in 0..6 {
        // Presence (30 s) and the scoreboard (60 s) kept fresh meanwhile.
        std::thread::sleep(Duration::from_secs(11));
        s.key_post("/api/server/presence", report.clone())?;
        s.post_t("/api/live", board(0, 0), &token)?;
    }
    let g = lobbies_game(&s, "42")?.ok_or("no game")?;
    ensure!(g.get("quality").is_none(), "quality past QUALITY_TTL: {g}");
    Ok(())
}

fn oversized_413(c: &Ctx) -> R {
    // A body past the limit (256 KB), sent whole: the server reads (up to a bound) and drops it
    // first, then answers 413. With a Content-Length and chunked.
    let s = c.server()?;
    let body = vec![b'x'; 256 * 1024 + 512 * 1024];
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY)], &body)?;
    eq!((r.status, r.json()), (413, json!({"error": "request too large"})));
    let mut chunked = Vec::new();
    for c in body.chunks(65536) {
        chunked.extend_from_slice(format!("{:x}\r\n", c.len()).as_bytes());
        chunked.extend_from_slice(c);
        chunked.extend_from_slice(b"\r\n");
    }
    chunked.extend_from_slice(b"0\r\n\r\n");
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY), ("Transfer-Encoding", "chunked")], &chunked)?;
    eq!((r.status, r.json()), (413, json!({"error": "request too large"})));
    Ok(())
}

fn negative_length_400(c: &Ctx) -> R {
    let s = c.server()?;
    for (header, body) in [("Content-Length: -1", vec![b'x'; 4096]),
                           ("Transfer-Encoding: chunked", [b"-1\r\n".to_vec(), vec![b'x'; 4096]].concat())] {
        let mut t = TcpStream::connect(("127.0.0.1", s.http_port))?;
        t.set_read_timeout(Some(Duration::from_secs(5)))?;
        t.write_all(format!("POST /api/server/telemetry HTTP/1.1\r\nHost: x\r\nX-Server-Key: {KEY}\r\n{header}\r\n\r\n").as_bytes())?;
        t.write_all(&body)?;
        let mut buf = [0u8; 4096];
        let n = t.read(&mut buf)?;
        let first = String::from_utf8_lossy(&buf[..n]).lines().next().unwrap_or("").to_string();
        ensure!(first.contains(" 400 "), "{header}: {first}");
    }
    Ok(())
}

fn telemetry_rate_limit(c: &Ctx) -> R {
    // TELEMETRY_POSTS_PER_MIN (600) per sender address.
    let s = c.server()?;
    let line = player_line().to_string();
    for i in 0..600 {
        let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY), ("X-Forwarded-For", "192.0.2.10")], line.as_bytes())?;
        eq!(r.status, 200, "post {i}");
    }
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY), ("X-Forwarded-For", "192.0.2.10")], line.as_bytes())?;
    eq!(r.status, 429);
    let r = s.raw("POST", "/api/server/telemetry", &[("X-Server-Key", KEY), ("X-Forwarded-For", "192.0.2.11")], line.as_bytes())?;
    eq!(r.status, 200, "another address");
    Ok(())
}

fn upload(s: &Server, path: &str, body: &[u8], headers: &[(&str, &str)]) -> R<(u16, Value)> {
    let r = s.raw("POST", path, headers, body)?;
    Ok((r.status, r.json()))
}

fn uploads_limited(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Tracer1")?;
    let a = bearer(&token);
    let auth = [("Authorization", a.as_str())];
    for i in 0..20 {
        eq!(upload(&s, "/api/desync", b"NHLDSY1\0data", &auth)?.0, 200, "desync {i}");
    }
    eq!(upload(&s, "/api/desync", b"NHLDSY1\0data", &auth)?.0, 429);
    for i in 0..10 {
        eq!(upload(&s, "/api/reports", b"log", &auth)?.0, 200, "report {i}");
    }
    eq!(upload(&s, "/api/reports", b"log", &auth)?.0, 429);
    // The game ticket the launcher hands the game works too; a made-up one doesn't.
    let other = s.register("Tracer2")?;
    let ticket = s.ticket(&other, json!({}))?;
    let (st, b) = upload(&s, "/api/desync", b"NHLDSY1\0x", &[("X-RinkSide-Ticket", &ticket)])?;
    eq!(st, 200, "{b}");
    ensure!(b["trace"].as_str().is_some_and(|n| n.ends_with("-Tracer2.bin")), "{b}");
    eq!(upload(&s, "/api/desync", b"NHLDSY1\0x", &[("X-RinkSide-Ticket", "nope")])?.0, 401);
    eq!(upload(&s, "/api/reports", b"log", &[("X-RinkSide-Ticket", &ticket)])?.0, 200);
    // Too large (MAX_REPORT 4 MB).
    let big = vec![b'x'; 4 * 1024 * 1024 + 1];
    eq!(upload(&s, "/api/reports", &big, &auth)?.0, 413);
    Ok(())
}

fn netstats_without_guard(c: &Ctx) -> R {
    let s = c.start(Opts::new().args(["--upload-guard", "off"]))?;
    let token = s.register("Netter2")?;
    for i in 0..120 {
        eq!(netstat(&s, &token, json!({"rtt_ms": 50}))?, 200, "upload {i}");
    }
    eq!(netstat(&s, &token, json!({"rtt_ms": 50}))?, 429);
    // Guard off: reports/desync take a sign-in only, no ticket, and aren't counted.
    let other = s.register("Netter3")?;
    let ticket = s.ticket(&other, json!({}))?;
    eq!(upload(&s, "/api/desync", b"NHLDSY1\0x", &[("X-RinkSide-Ticket", &ticket)])?.0, 401);
    let a = bearer(&other);
    for i in 0..21 {
        eq!(upload(&s, "/api/desync", b"NHLDSY1\0x", &[("Authorization", &a)])?.0, 200, "desync {i}");
    }
    Ok(())
}

fn netstats(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Netter1")?;
    eq!(s.post("/api/netstats", json!({"rtt_ms": 50}))?.0, 401);
    eq!(netstat(&s, &token, json!({"name": "x"}))?, 400);
    eq!(netstat(&s, &token, json!({"rtt_ms": 50, "game": 42, "junk": 1}))?, 200);
    eq!(netstat(&s, &token, json!({"junk": 1}))?, 400);
    eq!(netstat(&s, &token, json!([1]))?, 400);
    let a = bearer(&token);
    eq!(upload(&s, "/api/netstats", b"not json", &[("Authorization", &a)])?.0, 400);
    eq!(upload(&s, "/api/netstats", &vec![b' '; 65 * 1024], &[("Authorization", &a)])?.0, 413);
    let ad = admin(&s)?;
    eq!(ad["netstats"]["rtt_ms"]["p50"].as_f64(), Some(50.0), "{ad}");
    ensure!(ad["netstats"].get("junk").is_none() && ad["netstats"].get("game").is_none(), "{ad}");
    // Kept on disk, by account, with the game.
    let day = std::fs::read_to_string(s.dir.join("telemetry").join(format!("netstats-{}.jsonl", utc_day())))?;
    let line: Value = serde_json::from_str(day.lines().next().unwrap_or("null"))?;
    eq!((line["stats"].clone(), line["game"].clone()), (json!({"rtt_ms": 50}), json!(42)), "{line}");
    Ok(())
}

fn netstats_probe(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Prober1")?;
    let body = json!({"interval_s": 90.0, "ticks": 2700, "l1b_sampled_ms_mean": 1.5, "l1b_presented_ms_ci95": 0.2,
                      "l1b_presses": 12, "l1b_dropped": 0, "r3_a_ms_p99": 4.1, "r3_frames_per_pass_max": 3,
                      "r3_idle_passes": 7, "digest_ticks": 2700, "digest_last_index": 2701, "digest_chain48": 281474976710655u64,
                      "l1b_other": 1, "r3_a_ms_p95": "fast", "digest_chain": 5});
    eq!(netstat(&s, &token, body)?, 200);
    let a = admin(&s)?;
    let stats = &a["netstats"];
    for k in ["l1b_sampled_ms_mean", "l1b_presented_ms_ci95", "l1b_presses", "l1b_dropped", "r3_a_ms_p99",
              "r3_frames_per_pass_max", "r3_idle_passes"] {
        ensure!(stats.get(k).is_some(), "{k} missing: {stats}");
    }
    for k in ["l1b_other", "r3_a_ms_p95", "digest_chain", "digest_ticks", "digest_last_index", "digest_chain48"] {
        ensure!(stats.get(k).is_none(), "{k} averaged: {stats}");
    }
    let d = a["digests"].as_array().cloned().unwrap_or_default();
    eq!(d.len(), 1, "{a}");
    eq!((d[0]["digest_ticks"].clone(), d[0]["digest_last_index"].clone(), d[0]["digest_chain48"].clone()),
        (json!(2700), json!(2701), json!(281474976710655u64)));
    ensure!(d[0].get("account").is_none(), "{}", d[0]);
    Ok(())
}

fn reports(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Reporter1")?;
    let a = bearer(&token);
    let (st, b) = upload(&s, "/api/reports", b"line 1\nline 2\n", &[("Authorization", &a)])?;
    eq!(st, 200, "{b}");
    let name = b["report"].as_str().unwrap_or("").to_string();
    ensure!(name.ends_with("-Reporter1.log"), "{name}");
    eq!(std::fs::read(s.dir.join("reports").join(&name))?, b"line 1\nline 2\n".to_vec());
    eq!(upload(&s, "/api/reports", b"x", &[])?.0, 401);
    Ok(())
}

fn desync(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Tracer1")?;
    let a = bearer(&token);
    let (st, b) = upload(&s, "/api/desync", b"NHLDSY1\0data", &[("Authorization", &a)])?;
    eq!(st, 200, "{b}");
    let name = b["trace"].as_str().unwrap_or("").to_string();
    ensure!(name.ends_with("-Tracer1.bin"), "{name}");
    eq!(std::fs::read(s.dir.join("reports").join("desync").join(&name))?, b"NHLDSY1\0data".to_vec());
    eq!(upload(&s, "/api/desync", b"junk", &[("Authorization", &a)])?.0, 400);
    eq!(upload(&s, "/api/desync", b"NHLDSY1", &[])?.0, 401);
    Ok(())
}

fn telemetry_off(c: &Ctx) -> R {
    // --telemetry-dir off: no telemetry routes (404), no netstats.
    let s = c.start(Opts::new().args(["--telemetry-dir", "off"]))?;
    let token = s.register("user_1")?;
    eq!(telemetry_post(&s, &player_line().to_string())?.0, 404);
    eq!(s.key_get("/api/server/telemetry")?.0, 404);
    eq!(netstat(&s, &token, json!({"rtt_ms": 50}))?, 404);
    ensure!(!s.dir.join("telemetry").exists(), "telemetry folder made while off");
    Ok(())
}

// ---------------------------------------------------------------------------------------------
// Tick logs
// ---------------------------------------------------------------------------------------------

fn key() -> Vec<u8> {
    (0u8..32).collect()
}

/// hex HMAC-SHA256(key, "rinkside-ticklog-v1" | uuid | offset as 8 bytes big-endian | body).
fn mac(key: &[u8], uuid: &str, offset: u64, body: &[u8]) -> String {
    let mut m = Hmac::<sha2::Sha256>::new_from_slice(key).unwrap();
    m.update(b"rinkside-ticklog-v1");
    m.update(uuid.as_bytes());
    m.update(&offset.to_be_bytes());
    m.update(body);
    hex::encode(m.finalize().into_bytes())
}

/// A server with node-1's key (and a second line, a comment and a blank one, as Blaze's file has).
struct TickEnv {
    s: Server,
    dir: PathBuf,
    _tmp: Tmp,
}

impl TickEnv {
    fn new(c: &Ctx, extra: &[&str], premade: impl FnOnce(&Path) -> R) -> R<TickEnv> {
        let tmp = Tmp::new()?;
        let keys = tmp.file("node-keys.txt", &format!("# node keys\n\nnode-1 {}\nnode-3 {}\n", hex::encode(key()), "ab".repeat(32)))?;
        let dir = tmp.0.join("ticks");
        std::fs::create_dir_all(&dir)?;
        premade(&dir)?;
        let mut args = vec!["--node-keys".to_string(), keys, "--ticklog-dir".into(), dir.to_string_lossy().into()];
        args.extend(extra.iter().map(|s| s.to_string()));
        let s = c.start(Opts::new().in_dir(&tmp.0).args(args))?;
        Ok(TickEnv { s, dir, _tmp: tmp })
    }

    fn post(&self, offset: Option<u64>, body: &[u8], uuid: &str, k: &[u8], node: &str, signed_offset: u64) -> R<(u16, Value)> {
        let m = mac(k, uuid, signed_offset, body);
        let q = offset.map(|o| format!("?offset={o}")).unwrap_or_default();
        let r = self.s.raw("POST", &format!("/api/ticklog/{uuid}{q}"), &[("X-Node", node), ("X-Node-Mac", &m)], body)?;
        Ok((r.status, r.json()))
    }

    fn put(&self, offset: u64, body: &[u8]) -> R<(u16, Value)> {
        self.post(Some(offset), body, UUID, &key(), "node-1", offset)
    }

    fn file(&self, uuid: &str) -> PathBuf {
        self.dir.join(format!("{uuid}.jsonl"))
    }
}

fn ticklog_appends(c: &Ctx) -> R {
    // The vector rinkside-node's auth::ticklog_mac test checks.
    eq!(mac(&[0x11; 32], UUID, 5, b"{}\n"), "77cee667755e9e6956f5f81945c1a2eca55e20b34691de6f3f1dafd440224dda");
    let e = TickEnv::new(c, &[], |_| Ok(()))?;
    eq!(e.put(0, b"{\"k\":\"setup\"}\n")?, (200, json!({"size": 14})));
    eq!(e.put(14, b"{\"k\":\"tick\"}\n")?, (200, json!({"size": 27})));
    // A retry whose answer was lost: acknowledged, not written twice.
    eq!(e.put(14, b"{\"k\":\"tick\"}\n")?, (200, json!({"size": 27})));
    // Overlapping: only the new part is written.
    eq!(e.put(14, b"{\"k\":\"tick\"}\n{\"k\":\"end\"}\n")?, (200, json!({"size": 39})));
    eq!(std::fs::read(e.file(UUID))?, b"{\"k\":\"setup\"}\n{\"k\":\"tick\"}\n{\"k\":\"end\"}\n".to_vec());
    // A gap: refused with the size to resend from.
    eq!(e.put(45, b"b\n")?, (409, json!({"size": 39})));
    eq!(std::fs::metadata(e.file(UUID))?.len(), 39);
    // The route: the offset is signed; no offset is 400.
    let other = "00000000-0000-4000-8000-0000000000aa";
    let body = b"{\"t\":0,\"k\":\"setup\"}\n";
    eq!(e.post(Some(0), body, other, &key(), "node-1", 0)?, (200, json!({"size": 20})));
    eq!(e.post(Some(1), body, other, &key(), "node-1", 0)?.0, 403, "offset is signed");
    eq!(e.post(None, body, other, &key(), "node-1", 0)?.0, 400);
    eq!(e.post(Some(0), b"", other, &key(), "node-1", 0)?, (200, json!({"size": 20})), "an empty body acknowledges");
    eq!(std::fs::read(e.file(other))?, body.to_vec());
    // The second key in the file works for its node.
    let k3 = hex::decode("ab".repeat(32)).unwrap();
    eq!(e.post(Some(0), b"x\n", "00000000-0000-4000-8000-0000000000bb", &k3, "node-3", 0)?.0, 200);
    Ok(())
}

fn ticklog_refusals(c: &Ctx) -> R {
    let e = TickEnv::new(c, &[], |_| Ok(()))?;
    eq!(e.post(Some(0), b"a\n", UUID, &[0u8; 32], "node-1", 0)?.0, 403, "wrong key");
    eq!(e.post(Some(0), b"a\n", UUID, &key(), "node-2", 0)?.0, 403, "unknown node");
    // A tampered body under the MAC of another.
    let m = mac(&key(), UUID, 0, b"a\n");
    let r = e.s.raw("POST", &format!("/api/ticklog/{UUID}?offset=0"), &[("X-Node", "node-1"), ("X-Node-Mac", &m)], b"b\n")?;
    eq!(r.status, 403);
    eq!(e.s.raw("POST", &format!("/api/ticklog/{UUID}?offset=0"), &[], b"a\n")?.status, 403, "no headers");
    // The uuid is the file name: nothing but a lowercase GUID.
    for bad in [UUID.replace('1', "A"), format!("{UUID}x"), "..%2F..%2Fetc%2Fpasswd".into()] {
        eq!(e.post(Some(0), b"a\n", &bad, &key(), "node-1", 0)?.0, 400, "{bad}");
    }
    eq!(e.put(0, &vec![b'x'; 64 * 1024 + 1])?.0, 413);
    eq!(std::fs::read_dir(&e.dir)?.count(), 0, "something was written");
    // A bad keys file: the server won't start, and says so without echoing the key.
    let tmp = Tmp::new()?;
    let keys = tmp.file("bad-keys.txt", "node-1 abc\n")?;
    let mut s = c.start(Opts::new().in_dir(&tmp.0).args(["--node-keys".to_string(), keys]))
        .map(Some).or_else(|err| if err.0.contains("exited") { Ok(None) } else { Err(err) })?;
    if let Some(s) = s.as_mut() {
        fail!("started with a bad node keys file: {}", s.log_tail(5));
    }
    let log = std::fs::read_to_string(tmp.0.join("server.log")).unwrap_or_default();
    ensure!(!log.contains("abc"), "the key line was echoed: {log}");
    Ok(())
}

fn ticklog_file_cap(c: &Ctx) -> R {
    // MAX_FILE 64 MB for one match's log.
    let e = TickEnv::new(c, &[], |_| Ok(()))?;
    let chunk = vec![b'x'; 64 * 1024];
    for i in 0..1024u64 {
        let (st, b) = e.put(i * 65536, &chunk)?;
        if st != 200 {
            fail!("chunk {i}: {st} {b}");
        }
    }
    let (st, b) = e.put(64 << 20, b"y")?;
    eq!(st, 413, "{b}");
    eq!(b["size"], json!(64u64 << 20));
    eq!(std::fs::metadata(e.file(UUID))?.len(), 64 << 20);
    Ok(())
}

fn set_mtime(p: &Path, secs_ago: u64) -> R {
    let f = std::fs::OpenOptions::new().write(true).open(p)?;
    f.set_modified(SystemTime::now() - Duration::from_secs(secs_ago))?;
    Ok(())
}

fn ticklog_total_cap(c: &Ctx) -> R {
    let other = ["00000000-0000-4000-8000-000000000002", "00000000-0000-4000-8000-000000000003"];
    // --ticklog-max-gb so the cap is exactly 10 bytes (10 * 2^-30 GB is exact in binary).
    let e = TickEnv::new(c, &["--ticklog-max-gb", "9.313225746154785e-09"], |dir| {
        for (i, u) in other.iter().enumerate() {
            let p = dir.join(format!("{u}.jsonl"));
            std::fs::write(&p, if i == 0 { b"aaaa\n" } else { b"bbbb\n" })?;
            set_mtime(&p, if i == 0 { 2 * 86400 } else { 86400 })?;
        }
        Ok(())
    })?;
    // 5 + 5 + 5 > 10: the oldest file goes, the others stay.
    eq!(e.put(0, b"cccc\n")?.0, 200);
    let mut names: Vec<String> = std::fs::read_dir(&e.dir)?.filter_map(|d| d.ok()).map(|d| d.file_name().to_string_lossy().into_owned()).collect();
    names.sort();
    eq!(names, vec![format!("{UUID}.jsonl"), format!("{}.jsonl", other[1])]);
    // One match alone past the cap: refused, nothing written.
    let (st, b) = e.put(5, &[b'd'; 20])?;
    eq!(st, 507, "{b}");
    eq!(b["size"], json!(5));
    eq!(std::fs::read(e.file(UUID))?, b"cccc\n".to_vec());
    Ok(())
}

fn ticklog_old_files(c: &Ctx) -> R {
    let old = "00000000-0000-4000-8000-000000000002";
    let recent = "00000000-0000-4000-8000-000000000003";
    let e = TickEnv::new(c, &["--ticklog-days", "14"], |dir| {
        std::fs::write(dir.join(format!("{old}.jsonl")), "b\n")?;
        set_mtime(&dir.join(format!("{old}.jsonl")), 15 * 86400)?;
        std::fs::write(dir.join(format!("{recent}.jsonl")), "c\n")?;
        set_mtime(&dir.join(format!("{recent}.jsonl")), 13 * 86400)?;
        Ok(())
    })?;
    eq!(e.put(0, b"a\n")?.0, 200);
    ensure!(!e.file(old).exists(), "a file past --ticklog-days kept");
    ensure!(e.file(recent).exists() && e.file(UUID).exists(), "a recent file deleted");
    Ok(())
}
