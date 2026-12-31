//! The HTTP API (C# `Api/Api.cs`): `GET /<ApiServerIdentifier>/status`, and with `ObserverKey`
//! set the observer routes, which need the key in `X-Observer-Key` (compared in constant time):
//! `POST /observers` (`{"player"}`: a name and relay token for a hidden copy that plays the game
//! that player is in), `GET /observers` (who watches which game) and `GET /spectatable` (the
//! matches a player can watch). Only a game on a relay with an input stream (a dedicated game
//! server) takes observers; a mint answers 404 for any other. A request is its first 8 KiB at most,
//! read within 10 s.

use std::net::SocketAddr;
use std::sync::Arc;
use std::time::Duration;

use serde_json::{json, Value as Json};
use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;

use crate::log::{log_error, log_info, log_warn};
use crate::state::{self, Server};

const MAX_REQUEST: usize = 8192;

pub async fn listen(srv: Arc<Server>, addr: SocketAddr) -> std::io::Result<()> {
    let listener = crate::net::bind(addr).inspect_err(|e| log_error!("Api", "API not started on {addr}: {e}"))?;
    log_info!("Api", "Now listening on: http://{addr}");
    loop {
        let Ok((stream, _)) = listener.accept().await else {
            tokio::time::sleep(Duration::from_millis(10)).await;
            continue;
        };
        let srv = srv.clone();
        tokio::spawn(async move {
            let _ = tokio::time::timeout(Duration::from_secs(10), serve(srv, stream)).await;
        });
    }
}

/// Names in C#'s OrdinalIgnoreCase order.
fn sorted_names(names: impl Iterator<Item = String>) -> Vec<String> {
    let mut v: Vec<String> = names.collect();
    v.sort_by_key(|n| n.to_uppercase());
    v
}

/// POST /observers: a name and relay token for a hidden copy that plays the game `player` is in.
fn mint(srv: &Server, player: &str) -> (u16, String) {
    let Some(p) = srv.player_by_name(player) else { return (404, String::new()) };
    // One at a time under the games lock, so concurrent mints cannot pass the cap together.
    let mut gm = srv.gm.lock().unwrap();
    let Some(g) = gm.playing_in(&p).and_then(|id| gm.games.get_mut(&id)) else { return (404, String::new()) };
    let Some((host, port)) = state::observers::relay(g).cloned() else { return (404, String::new()) };
    let id = g.id();
    if let Some(status) = state::observers::refusal(&srv.cfg, g) {
        log_info!("Api", "observer for game {id} refused: {status}");
        return (status, String::new());
    }
    let t = srv.observers.mint(&srv.cfg.observer_key, id, state::games::now_s(), None, false);
    g.pending_observers.retain(|_, at| at.elapsed() < state::observers::PENDING_WINDOW);
    g.pending_observers.insert(t.name.to_uppercase(), std::time::Instant::now());
    let mode = state::observers::mode(g);
    log_info!("Api", "observer {} minted for game {id} ({mode}, {} s behind, {})", t.name, state::observers::DELAY_SECONDS,
        state::games::state_name(g.data.game_state));
    (200, json!({"name": t.name, "token": t.token, "relay": format!("{host}:{port}"), "gameId": id, "mode": mode,
        "delay": state::observers::DELAY_SECONDS}).to_string())
}

/// A player's blaze id by name (any case; C# `KnownUsers.IdByName`): signed in now, then the
/// players seen this run, then known_users; 0 for no one.
async fn id_by_name(srv: &Server, name: &str) -> i64 {
    if let Some(p) = srv.player_by_name(name) {
        return p.user.blaze_id;
    }
    let upper = name.to_uppercase();
    let cached = srv.known.lock().unwrap().values()
        .find(|u| u.name.as_deref().is_some_and(|n| n.to_uppercase() == upper)).map(|u| u.blaze_id);
    if let Some(id) = cached {
        return id;
    }
    let Some(db) = &srv.db else { return 0 };
    match db.known_user_by_name(name).await {
        Ok(id) => id.unwrap_or(0),
        Err(e) => {
            log_warn!("KnownUsers", "known_users: couldn't look up {name}: {e}");
            0
        }
    }
}

async fn otp_line(srv: &Server, name: &str) -> (u16, String) {
    let id = id_by_name(srv, name).await;
    if id == 0 {
        return (404, String::new());
    }
    match crate::components::eashl_stats::team_play_line(srv, id).await {
        Ok(l) => (200, json!({"games": l.games, "wins": l.wins, "losses": l.losses, "otl": l.otl, "points": l.points, "goals": l.goals, "assists": l.assists,
            "level": l.level.number, "level_xp": l.level.into, "level_next": l.level.next, "xp": l.xp,
            "last_game": l.last.game_id, "last_xp_game": l.last.game, "last_xp_win": l.last.win,
            "last_xp_grade": l.last.grade, "last_xp_stats": l.last.stats}).to_string()),
        Err(e) => {
            log_warn!("Api", "otp line for {name}: {e}");
            (503, String::new())
        }
    }
}

/// `GET /<id>/hut/clubs`, `/hut/auctions`, `/hut/games`, `/hut/packs`, `/hut/club/<player>` and `/hut/games/<player>`: the website's HUT page (hut::site). 404 for a player
/// with no club, 503 with HUT off.
async fn hut_page(srv: &Server, what: &str) -> (u16, String) {
    let Some(hut) = srv.hut.get() else { return (503, String::new()) };
    let got = match what {
        "clubs" => crate::hut::site::clubs(srv, hut).await.map(Some),
        "auctions" => crate::hut::site::auctions(hut).await.map(Some),
        "games" => crate::hut::site::games(hut).await.map(Some),
        "packs" => Ok(Some(crate::hut::web::packs(hut))),
        _ => match what.split_once('/').and_then(|(of, name)| Some((of, unquote(name).filter(|n| (1..=40).contains(&n.chars().count()))?))) {
            Some(("club", name)) => crate::hut::site::club(hut, &name).await,
            Some(("games", name)) => crate::hut::site::club_games(hut, &name).await,
            _ => return (404, String::new()),
        },
    };
    match got {
        Ok(Some(v)) => (200, v.to_string()),
        Ok(None) => (404, String::new()),
        Err(e) => {
            log_warn!("Api", "hut/{what}: {e:?}");
            (503, String::new())
        }
    }
}

/// `POST /<id>/hut/me`, `/bid`, `/open`, `/keep`, `/quote`, `/sell`, `/quick` and `/rename`: the club of the player `user` (the match server knows who is signed in) in
/// hut::web. 409 {"error"} is a refusal to show the player; 404 a route this build does not have.
async fn hut_own(srv: &Server, what: &str, j: &Json) -> (u16, String) {
    use crate::hut::{web, web_lineup, web_sell, web_team};
    let Some(hut) = srv.hut.get() else { return (503, String::new()) };
    let int = |k: &str| j[k].as_i64();
    let price = |k: &str| int(k).and_then(|c| i32::try_from(c).ok()).filter(|c| *c > 0);
    let Some(user) = int("user").filter(|u| *u > 0) else { return (400, String::new()) };
    let got = match what {
        "me" => web::me(hut, user).await.map(Ok),
        "lineup" => web_lineup::lineup(hut, user, live(srv, user)).await,
        "dress" => web_lineup::dress(hut, user, j, live(srv, user)).await,
        "keep" => web::keep(hut, user, int("card").unwrap_or(0)).await.map(Ok),
        "quote" => web_sell::quote(hut, user, int("card").unwrap_or(0)).await,
        "sell" => match (int("card"), price("start"), price("price"), int("hours")) {
            (Some(card), Some(start), Some(buy), Some(hours)) => web_sell::sell(hut, user, card, start, buy, hours).await,
            _ => return (400, String::new()),
        },
        "quick" => match (int("card"), int("price").and_then(|p| i32::try_from(p).ok()).filter(|p| *p >= 0)) {
            (Some(card), Some(price)) => web_sell::quick(hut, user, card, price).await,
            _ => return (400, String::new()),
        },
        "bid" => match (int("trade"), price("credits")) {
            (Some(trade), Some(credits)) => web::bid(hut, user, trade, credits, j["buy"] == true).await,
            _ => return (400, String::new()),
        },
        "open" => match (int("pack"), int("cost"), j["order"].as_str().filter(|o| (8..=64).contains(&o.len()))) {
            (Some(pack), Some(cost), Some(order)) => web::open(hut, user, pack, cost, order).await,
            _ => return (400, String::new()),
        },
        "rename" => match (j["name"].as_str(), j["abbr"].as_str()) {
            (Some(name), Some(abbreviation)) => web_team::rename(hut, user, name, abbreviation).await,
            _ => return (400, String::new()),
        },
        _ => return (404, String::new()),
    };
    match got {
        Ok(Ok(v)) => (200, v.to_string()),
        Ok(Err(why)) => (409, json!({"error": why}).to_string()),
        Err(e) => {
            log_warn!("Api", "hut/{what} of {user}: {e:?}");
            (503, String::new())
        }
    }
}

/// What a player's game is doing: "playing" in a match or a search, "open", or nothing (None).
fn live(srv: &Server, user: i64) -> Option<&'static str> {
    let p = srv.player_by_id(user)?;
    let gm = srv.gm.lock().unwrap();
    Some(if gm.playing_in(&p).is_some() || gm.queued(&p).is_some() { "playing" } else { "open" })
}

/// A path segment's %XX escapes decoded (None when they are not UTF-8).
fn unquote(s: &str) -> Option<String> {
    let b = s.as_bytes();
    let mut out = Vec::with_capacity(b.len());
    let mut i = 0;
    while i < b.len() {
        let hex = |c: u8| (c as char).to_digit(16).map(|d| d as u8);
        if b[i] == b'%' && i + 2 < b.len() {
            if let (Some(h), Some(l)) = (hex(b[i + 1]), hex(b[i + 2])) {
                out.push(h << 4 | l);
                i += 3;
                continue;
            }
        }
        out.push(b[i]);
        i += 1;
    }
    String::from_utf8(out).ok()
}

/// Equal without saying where they differ (FixedTimeEquals; the length is not secret).
fn same(a: &[u8], b: &[u8]) -> bool {
    a.len() == b.len() && a.iter().zip(b).fold(0u8, |d, (x, y)| d | (x ^ y)) == 0
}

fn header<'a>(head: &'a str, name: &str) -> Option<&'a str> {
    head.lines().skip(1).find_map(|l| l.split_once(':').filter(|(k, _)| k.trim().eq_ignore_ascii_case(name)).map(|(_, v)| v.trim()))
}

async fn serve(srv: Arc<Server>, mut s: TcpStream) -> std::io::Result<()> {
    let mut buf = Vec::with_capacity(1024);
    let mut chunk = [0u8; 1024];
    let head_end = loop {
        if let Some(i) = buf.windows(4).position(|w| w == b"\r\n\r\n") {
            break i + 4;
        }
        let n = s.read(&mut chunk).await?;
        if n == 0 || buf.len() + n > MAX_REQUEST {
            return Ok(());
        }
        buf.extend_from_slice(&chunk[..n]);
    };
    let head = String::from_utf8_lossy(&buf[..head_end]).into_owned();
    let mut parts = head.split_whitespace();
    let (method, path) = (parts.next().unwrap_or(""), parts.next().unwrap_or(""));
    let path = path.split('?').next().unwrap_or("");
    let length: usize = header(&head, "content-length").and_then(|v| v.parse().ok()).unwrap_or(0);
    if head_end + length > MAX_REQUEST {
        return Ok(());
    }
    while buf.len() < head_end + length {
        let n = s.read(&mut chunk).await?;
        if n == 0 {
            return Ok(());
        }
        buf.extend_from_slice(&chunk[..n]);
    }
    let body = &buf[head_end..(head_end + length).min(buf.len())];
    let id = &srv.cfg.api_server_identifier;
    let key = &srv.cfg.observer_key;
    let key_ok = || same(header(&head, "x-observer-key").unwrap_or("").as_bytes(), key.as_bytes());
    let observers = !key.is_empty();
    let (status, body) = match (method, path) {
        ("GET", p) if p == format!("/{id}/status") => {
            let players = srv.players();
            let names: Vec<&str> = players.iter().map(|p| p.name.as_str()).collect();
            let gm = srv.gm.lock().unwrap();
            (200, json!({
                "serverVersion": id,
                "onlineUsersCount": players.len(),
                "onlineUsers": names.join(", "),
                "queuedUsers": gm.queue.len(),
                "activeGames": gm.games.len(),
            }).to_string())
        }
        ("POST", p) if observers && p == format!("/{id}/observers") => {
            if !key_ok() {
                (403, String::new())
            } else {
                match serde_json::from_slice::<Json>(body).ok().and_then(|j| j.get("player").cloned()) {
                    Some(Json::String(name)) => mint(&srv, &name),
                    // C#: a null name is nobody's.
                    Some(Json::Null) => (404, String::new()),
                    // A missing member or one that is not a string cannot be read.
                    _ => (400, String::new()),
                }
            }
        }
        ("GET", p) if observers && p == format!("/{id}/observers") => {
            if !key_ok() {
                (403, String::new())
            } else {
                // Who watches which game (minted copies and in-game spectators by session name).
                let gm = srv.gm.lock().unwrap();
                let list: serde_json::Map<String, Json> = gm.games.values().filter(|g| !g.observers.is_empty())
                    .map(|g| (g.id().to_string(), json!(sorted_names(g.observers.iter().map(|o| o.player.name.clone()))))).collect();
                (200, Json::Object(list).to_string())
            }
        }
        ("POST", p) if observers && p == format!("/{id}/join-grant") => {
            // Mid-match join from the launcher or the in-game list (the match server, which knows
            // friends): {"player", "game", "password", "friend"}. 200 {"access"} when the player may
            // take a position in that game; 403 {"error"} (a wrong password, not a friend).
            if !key_ok() {
                (403, String::new())
            } else {
                let j: Json = serde_json::from_slice(body).unwrap_or_default();
                let game = j["game"].as_u64().or_else(|| j["game"].as_str().and_then(|s| s.parse().ok()));
                match (j["player"].as_str(), game) {
                    (Some(player), Some(game)) => match state::join_access::grant(&srv, player, game, j["password"].as_str().unwrap_or(""), j["friend"] == true) {
                        Ok(a) => (200, json!({"access": a.name()}).to_string()),
                        Err((status, why)) => (status, json!({"error": why}).to_string()),
                    },
                    _ => (400, String::new()),
                }
            }
        }
        ("GET", p) if observers && p == format!("/{id}/spectatable") => {
            if !key_ok() {
                (403, String::new())
            } else {
                // C2b: every game a player can watch from their own game now, with its watchers.
                let gm = srv.gm.lock().unwrap();
                let list: serde_json::Map<String, Json> = gm.games.values().filter(|g| state::observers::spectatable(&srv.cfg, g))
                    .map(|g| (g.id().to_string(), json!({
                        "delay": state::observers::DELAY_SECONDS, "mode": state::observers::mode(g),
                        "watchers": sorted_names(g.observers.iter().filter(|o| o.player.observer().is_some_and(|t| t.spectator)).map(|o| o.player.name.clone())),
                    }))).collect();
                (200, Json::Object(list).to_string())
            }
        }
        ("GET", p) if observers && p == format!("/{id}/boards") => {
            // The Player Stats boards, all-time, this month and this week (the match server's
            // website boards and the leaders' name colours).
            if !key_ok() { (403, String::new()) } else { (200, crate::components::stats::boards_json(&srv, 50).await.to_string()) }
        }
        ("GET" | "POST", p) if observers && p.starts_with(&format!("/{id}/hut/")) => {
            let what = &p[format!("/{id}/hut/").len()..];
            match method {
                _ if !key_ok() => (403, String::new()),
                "GET" => hut_page(&srv, what).await,
                _ => hut_own(&srv, what, &serde_json::from_slice(body).unwrap_or_default()).await,
            }
        }
        ("GET", p) if observers && p.starts_with(&format!("/{id}/players/")) && p.ends_with("/otp") => {
            // The lobby player card's Team Play line (eashl_stats::team_play_line), asked for
            // by the match server's /api/players/<name>/otp: 404 for a name the server never saw.
            let raw = &p[format!("/{id}/players/").len()..p.len() - "/otp".len()];
            if !key_ok() {
                (403, String::new())
            } else {
                match unquote(raw) {
                    Some(name) if !name.is_empty() && name.chars().count() <= 40 && !name.contains('/') => otp_line(&srv, &name).await,
                    _ => (400, String::new()),
                }
            }
        }
        ("POST", p) if observers && p.starts_with(&format!("/{id}/players/")) && p.ends_with("/sign-out") => {
            // A renamed account (the match server, after a rename): its session is closed so the
            // game signs in again under the new name. Not during a game or a search: 409 then, and
            // the new name comes with the next sign-in. 404 for a name not signed in here.
            let raw = &p[format!("/{id}/players/").len()..p.len() - "/sign-out".len()];
            if !key_ok() {
                (403, String::new())
            } else {
                match unquote(raw) {
                    Some(name) if !name.is_empty() && name.chars().count() <= 40 && !name.contains('/') => sign_out(&srv, &name),
                    _ => (400, String::new()),
                }
            }
        }
        _ => (404, String::new()),
    };
    let reason = match status {
        200 => "OK",
        400 => "Bad Request",
        403 => "Forbidden",
        409 => "Conflict",
        429 => "Too Many Requests",
        503 => "Service Unavailable",
        _ => "Not Found",
    };
    let ctype = if status == 200 { "Content-Type: application/json; charset=utf-8\r\n" } else { "" };
    let resp = format!("HTTP/1.1 {status} {reason}\r\n{ctype}Content-Length: {}\r\nConnection: close\r\n\r\n{body}", body.len());
    s.write_all(resp.as_bytes()).await?;
    s.shutdown().await
}

/// `POST /<id>/players/<name>/sign-out`: closes a player's session when it is not in a game or a search.
fn sign_out(srv: &Arc<Server>, name: &str) -> (u16, String) {
    let Some(p) = srv.player_by_name(name).filter(|p| p.observer().is_none()) else { return (404, String::new()) };
    {
        let gm = srv.gm.lock().unwrap();
        if gm.playing_in(&p).is_some() || gm.queued(&p).is_some() {
            return (409, json!({"busy": true}).to_string());
        }
    }
    log_info!("ExternalApi", "{}: signed out for a rename", p.name);
    p.conn.close();
    (200, json!({"signed_out": true}).to_string())
}
