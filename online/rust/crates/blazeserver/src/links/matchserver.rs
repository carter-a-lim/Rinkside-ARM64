//! Calls to the match server (`MatchServerUrl`, header `X-Server-Key`, plus `X-Blaze-Slot` on a
//! slot): sign-in checks, account names, presence. ureq is blocking, so each call runs on tokio's
//! blocking pool.

use std::time::Duration;

use serde_json::Value as Json;

use crate::config::Config;
use crate::log::{log_info, log_warn};

fn request(cfg: &Config, method: &str, path: &str, timeout: Duration) -> ureq::Request {
    let mut r = ureq::request(method, &format!("{}{path}", cfg.match_server_url.trim_end_matches('/')))
        .timeout(timeout)
        .set("X-Server-Key", &cfg.match_server_key);
    if !cfg.slot.is_empty() {
        r = r.set("X-Blaze-Slot", &cfg.slot);
    }
    r
}

/// What `/api/server/verify` says the game signing in from `ip` with `xuid` is: its account name,
/// or None (ResultForwarder.VerifiedName: 4 tries a second apart, the game may register late).
pub async fn verified_name(cfg: &Config, xuid: u64, ip: &str) -> Option<String> {
    let path = format!("/api/server/verify?xuid={xuid}&ip={}", urlencode(ip));
    for _ in 0..4 {
        let r = request(cfg, "GET", &path, Duration::from_secs(10));
        let got = tokio::task::spawn_blocking(move || r.call().map_err(|e| e.to_string()).and_then(|r| r.into_json::<Json>().map_err(|e| e.to_string()))).await;
        match got {
            Ok(Ok(body)) if body["verified"] == true => return body["username"].as_str().map(String::from),
            Ok(Ok(_)) => {}
            Ok(Err(e)) => log_warn!("ResultForwarder", "sign-in check failed: {e}"),
            Err(e) => log_warn!("ResultForwarder", "sign-in check failed: {e}"),
        }
        tokio::time::sleep(Duration::from_secs(1)).await;
    }
    None
}

/// `ResultForwarder.PeerProbe`: the two games' direct round trip (the slower side's, -1 no answer)
/// and each one's to the tunnel (-1 not known), from `/api/server/peer-probe`; Err(why) when the
/// probe could not run.
pub async fn peer_probe(cfg: &Config, a: u64, b: u64) -> Result<(i32, i32, i32), String> {
    let r = request(cfg, "POST", "/api/server/peer-probe", Duration::from_secs(10)).set("Content-Type", "application/json");
    let body = serde_json::json!({"a": a, "b": b}).to_string();
    let got = tokio::task::spawn_blocking(move || {
        r.send_string(&body).map_err(|e| e.to_string()).and_then(|r| r.into_json::<Json>().map_err(|e| e.to_string()))
    })
    .await
    .map_err(|e| e.to_string())??;
    if got["ok"] != true {
        return Err(got["why"].as_str().unwrap_or("no answer").to_string());
    }
    let n = |v: &Json| v.as_i64().map(|x| x as i32).unwrap_or(-1);
    Ok((n(&got["direct_ms"]), n(&got["server_ms"][0]), n(&got["server_ms"][1])))
}

/// The account a XUID belongs to (`/api/server/name`), one try of at most 3 s.
pub async fn account_name(cfg: &Config, xuid: u64) -> Option<String> {
    if cfg.match_server_url.is_empty() {
        return None;
    }
    let r = request(cfg, "GET", &format!("/api/server/name?xuid={xuid}"), Duration::from_secs(3));
    let body = tokio::task::spawn_blocking(move || r.call().ok()?.into_json::<Json>().ok()).await.ok()??;
    let name = body["username"].as_str()?.to_string();
    log_info!("KnownUsers", "known_users: {xuid:016X} is {name} (match server)");
    Some(name)
}

/// An account on the match server's board (`/api/players`, MatchServerClient.PlayerRecord).
/// Status: what the match server knows the player is doing (RinkSide open), None when offline.
#[derive(Clone)]
pub struct PlayerRecord {
    pub name: String,
    pub rating: i32,
    pub games: i32,
    pub wins: i32,
    pub losses: i32,
    pub rank: String,
    pub status: Option<String>,
    /// A period's board: the rating gained in it.
    pub change: Option<i32>,
}

/// Every account, best rating first, as the match server lists them; Err when it is unreachable or
/// a record lacks a field (C# fails the whole list then too).
pub async fn players(cfg: &Config) -> Result<Vec<PlayerRecord>, String> {
    records(cfg, "/api/players").await
}

/// This "week"'s or "month"'s ranked players, most rating gained first; wins, losses and games are
/// the period's.
pub async fn ranked_period(cfg: &Config, period: &str) -> Result<Vec<PlayerRecord>, String> {
    records(cfg, &format!("/api/leaderboard?mode=ranked_versus&limit=200&period={period}")).await
}

async fn records(cfg: &Config, path: &str) -> Result<Vec<PlayerRecord>, String> {
    let r = request(cfg, "GET", path, Duration::from_secs(5));
    let body = tokio::task::spawn_blocking(move || r.call().map_err(|e| e.to_string())?.into_json::<Json>().map_err(|e| e.to_string()))
        .await.map_err(|e| e.to_string())??;
    let int = |p: &Json, k: &str| p[k].as_i64().filter(|v| i32::try_from(*v).is_ok()).map(|v| v as i32).ok_or(format!("{k}: not a number"));
    body["players"].as_array().ok_or("no players list")?.iter().map(|p| {
        int(p, "draws")?; // C# reads draws too, which no board shows
        Ok(PlayerRecord {
            name: p["username"].as_str().unwrap_or("").to_string(),
            rating: int(p, "rating")?, games: int(p, "games")?, wins: int(p, "wins")?, losses: int(p, "losses")?,
            rank: p["rank"].as_str().unwrap_or("Unranked").to_string(),
            status: p["status"].as_str().map(String::from),
            change: p["change"].as_i64().and_then(|c| i32::try_from(c).ok()),
        })
    }).collect()
}

/// POSTs presence; the answer's body on success.
pub async fn post_presence(cfg: &Config, body: String) -> Result<String, String> {
    let r = request(cfg, "POST", "/api/server/presence", Duration::from_secs(5)).set("Content-Type", "application/json");
    tokio::task::spawn_blocking(move || match r.send_string(&body) {
        Ok(resp) => resp.into_string().map_err(|e| e.to_string()),
        Err(ureq::Error::Status(code, _)) => Err(format!("match server answered {code}")),
        Err(e) => Err(e.to_string()),
    }).await.map_err(|e| e.to_string())?
}

/// POSTs `body` with these extra headers; the status the match server answered.
pub async fn post(cfg: &Config, path: &str, content_type: &str, body: String, headers: &[(&str, &str)], timeout: Duration) -> Result<u16, String> {
    let mut r = request(cfg, "POST", path, timeout).set("Content-Type", content_type);
    for (k, v) in headers {
        r = r.set(k, v);
    }
    tokio::task::spawn_blocking(move || match r.send_string(&body) {
        Ok(resp) => Ok(resp.status()),
        Err(ureq::Error::Status(code, _)) => Ok(code),
        Err(e) => Err(e.to_string()),
    }).await.map_err(|e| e.to_string())?
}

/// Uri.EscapeDataString.
pub fn urlencode(s: &str) -> String {
    s.bytes().map(|b| match b {
        b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'.' | b'_' | b'~' => (b as char).to_string(),
        _ => format!("%{b:02X}"),
    }).collect()
}
