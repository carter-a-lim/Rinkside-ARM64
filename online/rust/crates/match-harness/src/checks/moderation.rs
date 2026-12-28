//! Moderation: admins' bans (by account and by hardware ID) and chat / voice mutes, over HTTP and
//! the tunnel. The hardware ID is the launcher's X-RinkSide-Hwid header; its parts match by weight
//! (tpm 3, smb 2, dsk 2, mac 1; one machine at 3).

use crate::check::{Check, Ctx};
use crate::checks::records::edit_db;
use crate::http::{Fake, Reply};
use crate::server::{Opts, Server, PW};
use crate::udp::{u64_at, Game};
use crate::util::{now_unix, sleep_ms, xuid_for, R};
use crate::{ensure, eq};
use serde_json::{json, Value};
use std::collections::{BTreeSet, HashMap};
use std::sync::{Arc, Mutex};
use std::time::Duration;

pub fn checks() -> Vec<Check> {
    vec![
        Check { name: "moderation.mutes", covers: &[], run: mutes },
        Check { name: "moderation.hwid_ban", covers: &[], run: hwid_ban },
        Check { name: "moderation.require_hwid", covers: &[], run: require_hwid },
        Check { name: "moderation.admin_not_linked", covers: &[], run: admin_not_linked },
        Check { name: "moderation.voice_and_verify", covers: &[], run: voice_and_verify },
        Check { name: "moderation.game_chat", covers: &[], run: game_chat },
        Check { name: "moderation.name_colors", covers: &[], run: name_colors },
        Check { name: "moderation.card_backgrounds", covers: &[], run: card_backgrounds },
        Check { name: "moderation.card_redeem", covers: &[], run: card_redeem },
        #[cfg(feature = "c_tunnel")]
        Check { name: "moderation.split_voice", covers: &[], run: split_voice },
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[];

const HW: &str = "X-RinkSide-Hwid";

fn h(part: &str, c: char) -> String {
    format!("{part}={}", c.to_string().repeat(32))
}

/// The machine of the banned player: TPM, SMBIOS and a network adapter.
fn machine() -> String {
    format!("v1;{};{};{}", h("tpm", 'a'), h("smb", 'b'), h("mac", 'c'))
}

/// A server with an admin (Boss_1, Discord id 42 in the admins file): (server, admin token).
fn admin_server(c: &Ctx, o: Opts) -> R<(Server, String)> {
    let mut s = c.start(o)?;
    let boss = s.register("Boss_1")?;
    let admins = s.dir.join("admins.txt");
    std::fs::write(&admins, "42\n")?;
    s.opts.args.extend(["--admins-file".to_string(), admins.to_string_lossy().into()]);
    s.stop();
    {
        let db = rusqlite::Connection::open(&s.db)?;
        db.execute_batch("UPDATE users SET discord_id = '42' WHERE username = 'Boss_1';")?;
    }
    s.restart()?;
    Ok((s, boss))
}

fn register_hw(s: &Server, name: &str, hw: &str) -> R<(u16, Value)> {
    let ip = s.next_ip();
    s.call("POST", "/api/register", Some(&json!({"username": name, "password": PW})), None, &[("X-Forwarded-For", &ip), (HW, hw)])
}

fn login_hw(s: &Server, name: &str, hw: &str) -> R<(u16, Value)> {
    s.call("POST", "/api/login", Some(&json!({"username": name, "password": PW})), None, &[(HW, hw)])
}

fn token_of(r: &(u16, Value)) -> R<String> {
    eq!(r.0, 200, "{}", r.1);
    Ok(r.1["token"].as_str().unwrap_or("").to_string())
}

fn admin(s: &Server, boss: &str, name: &str, action: &str, body: Value) -> R<(u16, Value)> {
    s.post_t(&format!("/api/admin/players/{name}/{action}"), body, boss)
}

/// `time.strftime("%Y-%m-%d %H:%M UTC", time.gmtime(t))`
fn utc(t: f64) -> String {
    let secs = t.floor() as i64;
    let (days, rest) = (secs.div_euclid(86400), secs.rem_euclid(86400));
    // civil_from_days (Howard Hinnant)
    let z = days + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 };
    format!("{y:04}-{m:02}-{d:02} {:02}:{:02} UTC", rest / 3600, rest % 3600 / 60)
}

fn log_lines(s: &Server, boss: &str) -> R<Vec<String>> {
    let log = s.get_t("/api/admin/log", boss)?.1;
    Ok(log["entries"].as_array().cloned().unwrap_or_default().iter()
        .map(|e| format!("{} {} {}", e["action"].as_str().unwrap_or(""), e["target"].as_str().unwrap_or(""), e["detail"].as_str().unwrap_or("")))
        .collect())
}

/// Name colours (GET/POST /api/name-colors, the profile's tag and name_color, the menus' leaders). What
/// could go wrong, each checked: a locked or unknown one put on; a rank's kept
/// after the rating drops, or not following a promotion; another rank's picked; a leaderboard's kept after the place is lost, or not
/// back with it; a role's kept after the role; a pick not reaching the menus; "auto" changed for those who never picked.
fn name_colors(c: &Ctx) -> R {
    if c.imp.kind != crate::server::Kind::Rust {
        return Ok(()); // the Rust server's only
    }
    let (mut s, boss) = admin_server(c, Opts::new())?;
    let ace = s.register("Ace_1")?;
    let foe = s.register("Foe_2")?;
    eq!(s.get("/api/name-colors")?.0, 401);
    let list = |s: &Server, t: &str| -> R<Value> {
        let (st, b) = s.get_t("/api/name-colors", t)?;
        eq!(st, 200, "{b}");
        Ok(b)
    };
    let open = |b: &Value| -> Vec<String> {
        b["colors"].as_array().cloned().unwrap_or_default().iter().filter(|r| r["unlocked"] == json!(true))
            .map(|r| r["id"].as_str().unwrap_or("").to_string()).collect()
    };
    let pick = |s: &Server, id: &str, t: &str| s.post_t("/api/name-colors", json!({"id": id}), t);
    let me = |s: &Server| -> R<(Value, Value)> {
        let p = s.get("/api/players/Ace_1")?.1;
        Ok((p["name_color"].clone(), p["tag"].clone()))
    };
    // New: the rank's (Rookie's) and automatic, which is what the name had before there were picks.
    let b = list(&s, &ace)?;
    eq!(b["equipped"], json!("auto"));
    eq!(open(&b), vec!["auto", "rank"]);
    eq!(b["colors"].as_array().map(Vec::len), Some(9), "{b}");
    let plain = json!({"color": 0x2B2F36, "glow": null});
    eq!(me(&s)?, (json!("auto"), plain.clone()));
    for (id, st) in [("gold", 403), ("starter", 403), ("role", 403), ("pink", 400), ("", 400)] {
        eq!(pick(&s, id, &ace)?.0, st, "{id}");
    }
    eq!(s.post_t("/api/name-colors", json!({"id": 5}), &ace)?.0, 400);
    eq!(s.post("/api/name-colors", json!({"id": "rank"}))?.0, 401);
    // Seven ranked wins: placed, and first of the board. The rank is the rating's now, whatever it was after a game.
    for i in 0..7 {
        s.key_post("/api/server/results", json!({"match_id": format!("n{i}"), "mode": "ranked_versus", "host": "Ace_1", "guest": "Foe_2",
                                          "host_score": 3, "guest_score": 1}))?;
    }
    let rate = |s: &mut Server, rating: i64| {
        edit_db(s, &format!("UPDATE matches SET host_elo_after = 1350 WHERE id = 'n5'; \
                             UPDATE stats SET rating = {rating} WHERE user_id = (SELECT id FROM users WHERE username = 'Ace_1');"))
    };
    rate(&mut s, 1310)?;
    let b = list(&s, &ace)?;
    eq!(open(&b), vec!["auto", "gold", "rank"], "{b}");
    eq!(b["colors"].as_array().and_then(|a| a.iter().find(|r| r["id"] == json!("rank")).cloned()).unwrap_or_default()["name"], json!("All-Star"));
    let gold = json!({"color": 0xB87400, "glow": 0xFFC52E});
    eq!(me(&s)?, (json!("auto"), gold.clone()));
    eq!((b["colors"][0]["color"].clone(), b["colors"][0]["glow"].clone()), (gold["color"].clone(), gold["glow"].clone()));
    for id in ["hall_of_fame", "starter", "rookie"] {
        eq!(pick(&s, id, &ace)?.0, 403, "{id}");
    }
    // The rank's instead of the leaderboard's: on the ice, and no leader's colour on the menus.
    eq!(pick(&s, "rank", &ace)?, (200, json!({"equipped": "rank"})));
    let purple = json!({"color": 0x6330B5, "glow": 0x6330B5});
    eq!(me(&s)?, (json!("rank"), purple.clone()));
    // Down a rank: that colour is gone. Up again: back.
    rate(&mut s, 1120)?;
    eq!(me(&s)?, (json!("rank"), json!({"color": 0x0643A3, "glow": null})));
    eq!(pick(&s, "all_star", &ace)?.0, 403);
    rate(&mut s, 1310)?;
    eq!(me(&s)?, (json!("rank"), purple));
    eq!(list(&s, &ace)?["equipped"], json!("rank"));
    let menus = |s: &Server| -> R<Value> {
        sleep_ms(3_000); // the listing is kept a moment
        Ok(s.get("/api/online")?.1["leaders"]["Ace_1"].clone())
    };
    eq!(menus(&s)?, Value::Null);
    // The role's, while it lasts.
    eq!(admin(&s, &boss, "Ace_1", "role", json!({"role": "dev"}))?.0, 200);
    let dev = json!({"color": 0xA71936, "glow": 0xA71936});
    eq!(pick(&s, "role", &ace)?.0, 200);
    eq!(me(&s)?, (json!("role"), dev));
    eq!(list(&s, &ace)?["colors"][1]["name"], json!("Dev"));
    eq!(admin(&s, &boss, "Ace_1", "role", json!({"role": ""}))?.0, 200);
    eq!(me(&s)?, (json!("auto"), gold.clone()));
    eq!(list(&s, &ace)?["equipped"], json!("auto"));
    // Gold: gone with the place, back with it.
    eq!(pick(&s, "gold", &ace)?.0, 200);
    eq!(menus(&s)?, gold.clone());
    edit_db(&mut s, "UPDATE matches SET resolved_at = 1; UPDATE stats SET ranked_games = 0 WHERE user_id = (SELECT id FROM users WHERE username = 'Ace_1');")?;
    eq!(me(&s)?, (json!("auto"), plain.clone()));
    eq!(pick(&s, "gold", &ace)?.0, 403);
    edit_db(&mut s, "UPDATE stats SET ranked_games = 7;")?;
    eq!(me(&s)?, (json!("gold"), gold));
    // Someone else's pick is their own.
    eq!(list(&s, &foe)?["equipped"], json!("auto"));
    Ok(())
}

/// Player card backgrounds (GET/POST /api/card-backgrounds, the admin grant-card / revoke-card,
/// the profile's card_bg): the server decides what's unlocked; with no Blaze API the EASHL line
/// can't be read, so only the default and granted ones can be equipped.
fn card_backgrounds(c: &Ctx) -> R {
    let (s, boss) = admin_server(c, Opts::new())?;
    let ace = s.register("Ace_1")?;
    eq!(s.get("/api/players/Ace_1")?.1["card_bg"], json!("classic"));
    eq!(s.get("/api/card-backgrounds")?.0, 401);
    let (code, list) = s.get_t("/api/card-backgrounds", &ace)?;
    eq!(code, 200, "{list}");
    eq!(list["equipped"], json!("classic"));
    eq!(list["line"], json!(false));
    let ids: Vec<(String, bool)> = list["backgrounds"].as_array().cloned().unwrap_or_default().iter()
        .map(|b| (b["id"].as_str().unwrap_or("").to_string(), b["unlocked"] == json!(true)))
        .collect();
    eq!(ids.len(), 53, "{list}");
    eq!(ids.iter().filter(|(_, u)| *u).map(|(i, _)| i.as_str()).collect::<Vec<_>>(), vec!["classic"]);
    eq!(list["backgrounds"][6], json!({"id": "tournament_champion", "stat": "granted", "need": 1, "progress": 0,
                                       "granted": false, "unlocked": false}));
    let equip = |id: &str| s.post_t("/api/card-backgrounds", json!({"id": id}), &ace);
    eq!(equip("neon")?.0, 503);
    eq!(equip("frutiger_aero")?.0, 503);
    eq!(list["backgrounds"][7], json!({"id": "frutiger_aero", "stat": "level", "need": 10, "progress": 0,
                                       "granted": false, "unlocked": false}));
    eq!(equip("no_such")?.0, 400);
    eq!(equip("tournament_champion")?.0, 403);
    // The admin's grant (scorer_cards) unlocks it, and a challenge one whatever its challenge.
    eq!(admin(&s, &boss, "Ace_1", "grant-card", json!({"card": "neon"}))?.0, 200);
    eq!(s.get_t("/api/card-backgrounds", &ace)?.1["backgrounds"][3]["unlocked"], json!(true));
    eq!(equip("neon")?, (200, json!({"equipped": "neon"})));
    eq!(admin(&s, &boss, "Ace_1", "revoke-card", json!({"card": "neon"}))?.0, 200);
    eq!(s.get("/api/players/Ace_1")?.1["card_bg"], json!("classic"));
    eq!(admin(&s, &boss, "Ace_1", "grant-card", json!({"card": "tournament_champion"}))?.0, 200);
    eq!(s.get_t("/api/card-backgrounds", &ace)?.1["backgrounds"][6]["unlocked"], json!(true));
    eq!(s.get_t("/api/card-backgrounds", &ace)?.1["backgrounds"][6]["granted"], json!(true));
    eq!(equip("tournament_champion")?, (200, json!({"equipped": "tournament_champion"})));
    eq!(s.get("/api/players/Ace_1")?.1["card_bg"], json!("tournament_champion"));
    eq!(s.get_t("/api/card-backgrounds", &ace)?.1["equipped"], json!("tournament_champion"));
    // Taken back: the equipped one goes back to the default.
    eq!(admin(&s, &boss, "Ace_1", "revoke-card", json!({"card": "tournament_champion"}))?.0, 200);
    eq!(s.get("/api/players/Ace_1")?.1["card_bg"], json!("classic"));
    eq!(equip("tournament_champion")?.0, 403);
    eq!(equip("classic")?, (200, json!({"equipped": "classic"})));
    // The secret one (the game's Konami code): not listed, can't be equipped, until its code comes.
    let ids_of = |list: &Value| -> Vec<String> {
        list["backgrounds"].as_array().cloned().unwrap_or_default().iter()
            .map(|b| b["id"].as_str().unwrap_or("").to_string()).collect()
    };
    eq!(ids_of(&s.get_t("/api/card-backgrounds", &ace)?.1).contains(&"piracy_screen".to_string()), false);
    eq!(equip("piracy_screen")?.0, 403);
    let secret = |code: &str| s.post_t("/api/card-backgrounds/secret", json!({"code": code}), &ace);
    eq!(s.post("/api/card-backgrounds/secret", json!({"code": "UUDDLRLRBA"}))?.0, 401);
    eq!(secret("UUDDLRLRAB")?.0, 404);
    eq!(secret("")?.0, 404);
    eq!(s.post_t("/api/card-backgrounds/secret", json!({"code": 5}), &ace)?.0, 404);
    eq!(ids_of(&s.get_t("/api/card-backgrounds", &ace)?.1).len(), 53);
    eq!(secret("UUDDLRLRBA")?, (200, json!({"unlocked": "piracy_screen"})));
    eq!(secret("UUDDLRLRBA")?, (200, json!({"unlocked": "piracy_screen"})));  // again: still fine
    let list = s.get_t("/api/card-backgrounds", &ace)?.1;
    eq!(ids_of(&list).len(), 54, "{list}");
    eq!(list["backgrounds"][13], json!({"id": "piracy_screen", "stat": "secret", "need": 1, "progress": 0,
                                        "granted": true, "unlocked": true}));
    eq!(equip("piracy_screen")?, (200, json!({"equipped": "piracy_screen"})));
    eq!(s.get("/api/players/Ace_1")?.1["card_bg"], json!("piracy_screen"));
    // Someone else's list still hides it.
    let bee = s.register("Bee_2")?;
    eq!(ids_of(&s.get_t("/api/card-backgrounds", &bee)?.1).contains(&"piracy_screen".to_string()), false);
    Ok(())
}

/// Random card backgrounds: one for every 5 EASHL games (POST /api/card-backgrounds/redeem), against a
/// stand-in Blaze that says how many games each player has. What could go wrong, each checked here: a
/// redeem before it is earned; two at once both getting the last one; the same background twice; one that
/// belongs to a challenge, a grant or a secret; the same order for everyone; a redeem that is lost, or
/// given back, by a revoke or a restart; one spent while Blaze is down; a count a minute old after a game;
/// a locked random one equipped.
fn card_redeem(c: &Ctx) -> R {
    // Games per player (lower case); -1: Blaze is broken for them.
    let games: Arc<Mutex<HashMap<String, i64>>> = Arc::default();
    let g2 = games.clone();
    let blaze = Fake::start(move |req| {
        let name = req.path.rsplit('/').nth(1).unwrap_or("").to_lowercase();
        match g2.lock().unwrap().get(&name) {
            None => Reply::empty(404),
            Some(-1) => Reply::empty(500),
            Some(n) => Reply::json(200, &json!({"games": n, "wins": 0, "losses": n, "otl": 0, "points": 0})),
        }
    })?;
    let key = std::env::temp_dir().join(format!("match-harness-card-redeem-{}.key", std::process::id()));
    std::fs::write(&key, "observer-key-for-card-redeem")?;
    let (mut s, boss) = admin_server(c, Opts::new().args(["--blaze-api".to_string(), format!("{}/nhl14", blaze.url()),
                                                          "--observer-key-file".into(), key.to_string_lossy().into_owned()]))?;
    let set = |name: &str, n: i64| games.lock().unwrap().insert(name.to_lowercase(), n);
    let next_line = || sleep_ms(3_200);  // a line is kept 3 s even when asked for fresh
    let ace = s.register("Ace_1")?;
    let state = |s: &Server, t: &str| -> R<Value> { Ok(s.get_t("/api/card-backgrounds?fresh=1", t)?.1["redeem"].clone()) };
    let redeem = |s: &Server, t: &str| s.post_t("/api/card-backgrounds/redeem", json!({}), t);
    let want = |games: i64, earned: i64, used: i64, available: i64, next_in: i64, left: i64| {
        json!({"games": games, "every": 5, "earned": earned, "used": used, "available": available, "next_in": next_in, "left": left})
    };
    eq!(s.post("/api/card-backgrounds/redeem", json!({}))?.0, 401);
    // Never on EASHL, then four games: nothing yet.
    eq!(state(&s, &ace)?, want(0, 0, 0, 0, 5, 40));
    eq!(redeem(&s, &ace)?, (409, json!({"error": "play 5 more EASHL games for the next one"})));
    set("Ace_1", 4);
    next_line();
    eq!(state(&s, &ace)?, want(4, 0, 0, 0, 1, 40));
    eq!(redeem(&s, &ace)?, (409, json!({"error": "play 1 more EASHL game for the next one"})));
    // Twelve games: two, however many ask at once.
    set("Ace_1", 12);
    next_line();
    eq!(state(&s, &ace)?, want(12, 2, 0, 2, 3, 40));
    let got: Vec<(u16, Value)> = std::thread::scope(|scope| {
        let asks: Vec<_> = (0..8).map(|_| scope.spawn(|| redeem(&s, &ace).unwrap_or((0, Value::Null)))).collect();
        asks.into_iter().map(|a| a.join().unwrap()).collect()
    });
    let mut held: Vec<String> =
        got.iter().filter(|(code, _)| *code == 200).map(|(_, b)| b["unlocked"].as_str().unwrap_or("").to_string()).collect();
    eq!(held.len(), 2, "{got:?}");
    eq!(got.iter().filter(|(code, _)| *code == 409).count(), 6, "{got:?}");
    eq!(state(&s, &ace)?, want(12, 2, 2, 0, 3, 38));
    // They are random ones, unlocked and equippable; the rest are not; the game hears of them.
    let list = s.get_t("/api/card-backgrounds", &ace)?.1;
    let rows = list["backgrounds"].as_array().cloned().unwrap_or_default();
    let pool: BTreeSet<String> =
        rows.iter().filter(|b| b["stat"] == json!("random")).map(|b| b["id"].as_str().unwrap_or("").to_string()).collect();
    eq!(pool.len(), 40);
    for b in rows.iter().filter(|b| b["stat"] == json!("random")) {
        let has = held.iter().any(|h| b["id"] == json!(h));
        eq!((b["unlocked"].clone(), b["granted"].clone(), b["progress"].clone()), (json!(has), json!(has), json!(has as i64)), "{b}");
    }
    let locked = pool.iter().find(|id| !held.contains(id)).cloned().unwrap_or_default();
    eq!(s.post_t("/api/card-backgrounds", json!({"id": locked}), &ace)?.0, 403);
    eq!(s.post_t("/api/card-backgrounds", json!({"id": held[0]}), &ace)?.0, 200);
    let profile = s.get("/api/players/Ace_1")?.1;
    eq!(profile["card_bg"], json!(held[0]));
    let mut told: Vec<String> = profile["scorer_cards"].as_array().cloned().unwrap_or_default().iter()
        .map(|v| v.as_str().unwrap_or("").to_string()).collect();
    told.sort();
    let mut sorted = held.clone();
    sorted.sort();
    eq!(told, sorted);
    // Blaze down: nothing is spent. A restart forgets nothing.
    set("Ace_1", -1);
    next_line();
    eq!(redeem(&s, &ace)?, (503, json!({"error": "your EASHL games can't be read right now"})));
    set("Ace_1", 14);
    s.restart()?;
    eq!(state(&s, &ace)?, want(14, 2, 2, 0, 1, 38));
    eq!(redeem(&s, &ace)?.0, 409);
    // A long career: all the rest, each once, then no more.
    set("Ace_1", 1_003);
    next_line();
    while let (200, b) = redeem(&s, &ace)? {
        held.push(b["unlocked"].as_str().unwrap_or("").to_string());
        eq!(b["redeem"]["left"], json!(40 - held.len()), "{b}");
    }
    eq!(held.len(), 40);
    eq!(held.iter().cloned().collect::<BTreeSet<_>>(), pool);
    eq!(redeem(&s, &ace)?, (409, json!({"error": "you have every random banner already"})));
    eq!(state(&s, &ace)?, want(1_003, 200, 40, 0, 2, 0));
    // Revoked: the redeem stays used, and with games to spare the next draw can only be that one.
    eq!(admin(&s, &boss, "Ace_1", "revoke-card", json!({"card": held[7]}))?.0, 200);
    eq!(state(&s, &ace)?, want(1_003, 200, 40, 1, 2, 1));
    eq!(redeem(&s, &ace)?.1["unlocked"], json!(held[7]));
    // Someone else draws in another order.
    let bee = s.register("Bee_2")?;
    set("Bee_2", 200);
    let mut other = vec![];
    while let (200, b) = redeem(&s, &bee)? {
        other.push(b["unlocked"].as_str().unwrap_or("").to_string());
    }
    eq!(other.len(), 40);
    ensure!(other != held, "two players drew all forty in the same order: {other:?}");
    Ok(())
}

/// Post-game rooms (GET/POST /api/chat with "game"): the players Blaze listed in the game only,
/// never the global room.
fn game_chat(c: &Ctx) -> R {
    let s = c.start(Opts::new())?;
    let (ann, bob, eve) = (s.register("Ann_1")?, s.register("Bob_1")?, s.register("Eve_1")?);
    eq!(s.key_post("/api/server/presence", json!({"players": {}, "games": [{"id": "777", "players": ["Ann_1", "BOB_1"]}]}))?.0, 200);
    eq!(s.post_t("/api/chat", json!({"text": " gg \u{7}", "game": "777"}), &ann)?, (200, json!({"id": 1})));
    let page = s.get_t("/api/chat?after=0&game=777", &bob)?.1;
    let line = &page["messages"][0];
    eq!((page["last"].clone(), line["from"].clone(), line["text"].clone()), (json!(1), json!("Ann_1"), json!("gg")));
    eq!(s.get_t("/api/chat?after=1&game=777", &ann)?.1, json!({"messages": [], "last": 1}));
    eq!(s.get_t("/api/chat?after=0&game=777", &eve)?, (403, json!({"error": "not a player of this game"})));
    eq!(s.post_t("/api/chat", json!({"text": "hi", "game": "777"}), &eve)?, (403, json!({"error": "not a player of this game"})));
    eq!(s.get_t("/api/chat?after=0&game=999", &ann)?, (404, json!({"error": "no such game"})));
    eq!(s.post_t("/api/chat", json!({"text": " ", "game": "777"}), &bob)?, (400, json!({"error": "empty message"})));
    // The global room never saw it; a global line stays out of the game room.
    eq!(s.get_t("/api/chat?after=0", &eve)?.1["messages"], json!([]));
    eq!(s.post_t("/api/chat", json!({"text": "hello all"}), &eve)?.0, 200);
    eq!(s.get_t("/api/chat?after=0&game=777", &bob)?.1["last"], json!(1));
    Ok(())
}

fn mutes(c: &Ctx) -> R {
    let (s, boss) = admin_server(c, Opts::new())?;
    let bad = s.register("Bad")?;
    let bad_id = s.get_t("/api/me", &bad)?.1["user_id"].clone();
    eq!(s.post_t("/api/chat", json!({"text": "hi"}), &bad)?.0, 200);
    // Only admins; bad requests refused.
    eq!(admin(&s, &bad, "Bad", "mute", json!({"chat": true, "voice": false}))?.0, 403);
    eq!(admin(&s, &boss, "Bad", "mute", json!({"chat": false, "voice": false}))?,
        (400, json!({"error": "say chat, voice or both (true / false)"})));
    eq!(admin(&s, &boss, "Bad", "mute", json!({"chat": "yes", "voice": false}))?.0, 400);
    for minutes in [json!(-1), json!(5256001), json!("60"), json!(true)] {
        eq!(admin(&s, &boss, "Bad", "mute", json!({"chat": true, "voice": false, "minutes": minutes}))?,
            (400, json!({"error": "minutes must be 1 to 5256000, or 0 / null for no end"})), "minutes {minutes}");
    }
    eq!(admin(&s, &boss, "Bad", "mute", json!({"chat": true, "voice": false, "reason": 5}))?,
        (400, json!({"error": "reason must be text"})));
    eq!(admin(&s, &boss, "Nobody", "mute", json!({"chat": true, "voice": false}))?, (404, json!({"error": "no such player"})));
    eq!(admin(&s, &boss, "Bad", "unmute", json!({"chat": true, "voice": false}))?, (400, json!({"error": "Bad is not muted"})));
    // A chat mute for an hour.
    let t0 = now_unix();
    let (st, out) = admin(&s, &boss, "Bad", "mute", json!({"chat": true, "voice": false, "minutes": 60, "reason": " spam\u{7} "}))?;
    eq!(st, 200, "{out}");
    let until = out["until"].as_f64().unwrap_or(0.0);
    ensure!((until - (t0 + 3600.0)).abs() < 30.0, "{out}");
    eq!(out, json!({"username": "Bad", "chat": true, "voice": false, "until": until}));
    eq!(s.post_t("/api/chat", json!({"text": "hi"}), &bad)?,
        (403, json!({"error": format!("You are muted in chat until {}.", utc(until))})));
    let reply = s.key_post("/api/server/presence", json!({"players": {}}))?.1;
    eq!((reply["chat_muted"].clone(), reply["banned"].clone()), (json!(["bad"]), json!([])));
    // The players list and the player's page.
    let rows = s.get_t("/api/admin/players?only=sanctioned", &boss)?.1;
    eq!(rows["players"].as_array().map(|a| a.len()), Some(1), "{rows}");
    eq!(rows["players"][0]["sanctions"], json!({"ban": false, "chat": true, "voice": false}));
    let all = s.get_t("/api/admin/players", &boss)?.1;
    let boss_row = all["players"].as_array().cloned().unwrap_or_default().into_iter().find(|p| p["username"] == "Boss_1");
    eq!(boss_row.map(|p| p["sanctions"].clone()), Some(json!({"ban": false, "chat": false, "voice": false})));
    let page = s.get_t("/api/admin/players/Bad/moderation", &boss)?.1;
    eq!((page["active"]["chat"]["reason"].clone(), page["active"]["chat"]["active"].clone(), page["active"]["ban"].clone()),
        (json!("spam"), json!(true), Value::Null));
    eq!(page["history"].as_array().map(|a| a.len()), Some(1));
    // A voice mute with no end: the split tunnel learns the account in its presence pull.
    let (st, out) = admin(&s, &boss, "Bad", "mute", json!({"chat": false, "voice": true, "minutes": 0}))?;
    eq!((st, out), (200, json!({"username": "Bad", "chat": false, "voice": true, "until": null})));
    let pulled = s.key_post("/api/server/tunnel", json!({"op": "presence"}))?.1;
    eq!(pulled["voice_muted"], json!([bad_id]));
    // Unmuted: chat again.
    eq!(admin(&s, &boss, "Bad", "unmute", json!({"chat": true, "voice": true}))?,
        (200, json!({"username": "Bad", "chat": true, "voice": true})));
    eq!(s.post_t("/api/chat", json!({"text": "hi"}), &bad)?.0, 200);
    eq!(s.key_post("/api/server/presence", json!({"players": {}}))?.1["chat_muted"], json!([]));
    eq!(s.key_post("/api/server/tunnel", json!({"op": "presence"}))?.1["voice_muted"], json!([]));
    let page = s.get_t("/api/admin/players/Bad/moderation", &boss)?.1;
    eq!(page["history"].as_array().map(|a| a.iter().all(|h| h["active"] == json!(false) && h["lifted_by"] == json!("Boss_1"))),
        Some(true), "{page}");
    eq!(log_lines(&s, &boss)?, vec![
        "unmute Bad chat and voice".to_string(),
        "mute Bad voice, no end".to_string(),
        format!("mute Bad chat, until {}: spam", utc(until)),
    ]);
    Ok(())
}

fn hwid_ban(c: &Ctx) -> R {
    let (mut s, boss) = admin_server(c, Opts::new())?;
    let bad = token_of(&register_hw(&s, "Bad", &machine())?)?;
    let alt = token_of(&register_hw(&s, "Alt", &format!("v1;{}", h("tpm", 'a')))?)?; // the same TPM: 3
    let pal = token_of(&register_hw(&s, "Pal", &format!("v1;{}", h("mac", 'c')))?)?; // one adapter: 1
    // Headers that aren't a v1 ID are no ID (and record nothing).
    token_of(&register_hw(&s, "Odd1", &format!("v2;{}", h("tpm", 'a')))?)?;
    token_of(&register_hw(&s, "Odd2", &format!("v1;tpm={}", "A".repeat(32)))?)?;
    token_of(&register_hw(&s, "Odd3", &format!("v1;xyz={};tpm=123", "a".repeat(32)))?)?;
    eq!(admin(&s, &boss, "Bad", "ban", json!({"hwid": "yes"}))?, (400, json!({"error": "hwid must be true or false"})));
    eq!(admin(&s, &boss, "Bad", "unban", json!({}))?, (400, json!({"error": "Bad is not banned"})));
    // A hardware ban: Alt (same TPM) goes with it, Pal (one shared adapter) and the odd ones don't.
    let (st, out) = admin(&s, &boss, "Bad", "ban", json!({"minutes": 0, "reason": "cheating", "hwid": true}))?;
    eq!((st, out), (200, json!({"username": "Bad", "until": null, "linked": ["Alt"]})));
    eq!(s.get_t("/api/me", &bad)?.0, 401);
    eq!(s.get_t("/api/me", &alt)?.0, 401);
    eq!(s.get_t("/api/me", &pal)?.0, 200);
    eq!(login_hw(&s, "Bad", "")?, (403, json!({"error": "This account is banned. Reason: cheating"})));
    eq!(login_hw(&s, "Alt", "")?, (403, json!({"error": "This account is banned. Reason: cheating"})));
    let reply = s.key_post("/api/server/presence", json!({"players": {}}))?.1;
    eq!((reply["chat_muted"].clone(), reply["banned"].clone()), (json!(["alt", "bad"]), json!(["alt", "bad"])));
    // New accounts: refused on the machine (SMBIOS 2 + adapter 1), not for one adapter alone.
    eq!(register_hw(&s, "New1", &format!("v1;{};{}", h("smb", 'b'), h("mac", 'c')))?,
        (403, json!({"error": "This computer is banned. Reason: cheating"})));
    token_of(&register_hw(&s, "New2", &format!("v1;{}", h("mac", 'c')))?)?;
    let page = s.get_t("/api/admin/players/Bad/moderation", &boss)?.1;
    eq!(page["linked"], json!([{"username": "Alt", "score": 3, "banned": true}]), "{page}");
    eq!((page["hardware_parts"].clone(), page["active"]["ban"]["hwid"].clone()), (json!(3), json!(true)));
    // Pal signs in on the banned machine: banned along with it.
    eq!(login_hw(&s, "Pal", &machine())?, (403, json!({"error": "This account is banned. Reason: cheating"})));
    eq!(s.get_t("/api/me", &pal)?.0, 401);
    let page = s.get_t("/api/admin/players/Pal/moderation", &boss)?.1;
    eq!((page["active"]["ban"]["admin"].clone(), page["active"]["ban"]["linked_to"].is_i64()), (json!("RinkSide"), true), "{page}");
    // The other implementation reads the same sanctions.
    if let Ok(other) = c.other() {
        let mine = s.imp.clone();
        s.restart_as(other)?;
        eq!(login_hw(&s, "Bad", "")?.0, 403, "after a restart as {}", other.name());
        s.restart_as(&mine)?;
    }
    // Lifted: Bad and the accounts banned with it.
    let (st, out) = admin(&s, &boss, "Bad", "unban", json!({}))?;
    eq!((st, out), (200, json!({"username": "Bad", "linked": ["Alt", "Pal"]})));
    token_of(&login_hw(&s, "Bad", &machine())?)?;
    token_of(&login_hw(&s, "Alt", "")?)?;
    token_of(&login_hw(&s, "Pal", "")?)?;
    // An account-only ban for a day: the machine stays welcome.
    let t0 = now_unix();
    let (st, out) = admin(&s, &boss, "Bad", "ban", json!({"minutes": 1440, "reason": "toxic", "hwid": false}))?;
    eq!((st, out["linked"].clone()), (200, json!([])));
    let until = out["until"].as_f64().unwrap_or(0.0);
    ensure!((until - (t0 + 86400.0)).abs() < 30.0, "{out}");
    eq!(login_hw(&s, "Bad", &machine())?,
        (403, json!({"error": format!("This account is banned until {}. Reason: toxic", utc(until))})));
    token_of(&register_hw(&s, "New3", &machine())?)?;
    let lines = log_lines(&s, &boss)?;
    eq!(lines[0], format!("ban Bad account only, until {}: toxic", utc(until)));
    eq!(lines[1], "unban Bad also Alt, Pal");
    eq!(lines[2], "ban Bad hardware, no end; also Alt: cheating");
    Ok(())
}

/// An admin who signed in on a player's machine is never banned along with it; a plain alt is.
fn admin_not_linked(c: &Ctx) -> R {
    let (s, boss) = admin_server(c, Opts::new())?;
    token_of(&login_hw(&s, "Boss_1", &machine())?)?;
    token_of(&register_hw(&s, "Cheat", &machine())?)?;
    let alt = token_of(&register_hw(&s, "Alt", &machine())?)?;
    let (st, out) = admin(&s, &boss, "Cheat", "ban", json!({"reason": "aimbot", "hwid": true}))?;
    eq!((st, out), (200, json!({"username": "Cheat", "until": null, "linked": ["Alt"]})));
    eq!(s.get_t("/api/admin/me", &boss)?.0, 200);
    eq!(s.get_t("/api/me", &alt)?.0, 401);
    // Signing in again on the banned machine: the admin is let in, the alt is not.
    let boss = token_of(&login_hw(&s, "Boss_1", &machine())?)?;
    eq!(s.get_t("/api/admin/me", &boss)?.0, 200);
    eq!(login_hw(&s, "Alt", &machine())?, (403, json!({"error": "This account is banned. Reason: aimbot"})));
    eq!(s.get_t("/api/admin/players/Boss_1/moderation", &boss)?.1["active"]["ban"], Value::Null);
    Ok(())
}

fn require_hwid(c: &Ctx) -> R {
    let s = c.start(Opts::new().arg("--require-hwid"))?;
    let update = json!({"error": "Update RinkSide to sign in: this server needs the newest launcher."});
    eq!(register_hw(&s, "Old", "")?, (403, update.clone()));
    let tok = token_of(&register_hw(&s, "Newer", &machine())?)?;
    eq!(login_hw(&s, "Newer", "")?, (403, update.clone()));
    token_of(&login_hw(&s, "Newer", &machine())?)?;
    eq!(s.post_t("/api/game-ticket", json!({}), &tok)?, (403, update));
    let r = s.call("POST", "/api/game-ticket", Some(&json!({})), Some(&tok), &[(HW, &machine())])?;
    eq!(r.0, 200, "{}", r.1);
    Ok(())
}

fn voice_pkt(game: u64, seq: u16, payload: &[u8]) -> Vec<u8> {
    [&game.to_le_bytes()[..], &seq.to_le_bytes(), &[0, 0], payload].concat()
}

fn vjoin(g: &Game, game: u64) -> R<Vec<u8>> {
    g.send(12, &[&game.to_le_bytes()[..], &[0]].concat())?;
    g.expect(13)
}

fn voice_and_verify(c: &Ctx) -> R {
    let (s, boss) = admin_server(c, Opts::new())?;
    let game = |name: &str| -> R<Game> {
        let token = s.register(name)?;
        let ticket = s.ticket(&token, json!({}))?;
        Game::join(s.tunnel_port, xuid_for(name), &ticket)
    };
    let (a, b) = (game("VoiceA")?, game("VoiceB")?);
    let (xa, xb) = (xuid_for("VoiceA"), xuid_for("VoiceB"));
    let verified = |x: u64| -> R<Value> { Ok(s.key_get(&format!("/api/server/verify?xuid={x}&ip=127.0.0.1"))?.1["verified"].clone()) };
    eq!(s.key_post("/api/server/presence", json!({"players": {}, "games": [{"id": "77", "players": ["VoiceA", "VoiceB"], "playing": true}]}))?.0, 200);
    vjoin(&a, 77)?;
    let r = vjoin(&b, 77)?;
    eq!((r[16], r[17], u64_at(&r, 18), r[18 + 25]), (0, 1, xa, 1));
    a.send(10, &voice_pkt(77, 1, b"opus"))?;
    eq!(u64_at(&b.expect(11)?, 16), xa);
    // Muted in voice: A's frames reach no one, the roster shows A without voice, B is heard.
    eq!(admin(&s, &boss, "VoiceA", "mute", json!({"chat": false, "voice": true}))?.0, 200);
    a.send(10, &voice_pkt(77, 2, b"opus"))?;
    b.silent()?;
    let r = vjoin(&b, 77)?;
    eq!((u64_at(&r, 18), r[18 + 25]), (xa, 0));
    b.send(10, &voice_pkt(77, 3, b"opus"))?;
    eq!(u64_at(&a.expect(11)?, 16), xb);
    eq!(verified(xa)?, json!(true), "a mute is no ban");
    // Unmuted: heard again.
    eq!(admin(&s, &boss, "VoiceA", "unmute", json!({"chat": false, "voice": true}))?.0, 200);
    sleep_ms(50);
    a.send(10, &voice_pkt(77, 4, b"opus"))?;
    ensure!(b.recv_within(Duration::from_secs(2)).is_some(), "VoiceA heard again");
    // Banned: no Blaze sign-in and no voice; the other player stays.
    eq!(admin(&s, &boss, "VoiceA", "ban", json!({"reason": "x", "hwid": false}))?.0, 200);
    eq!(verified(xa)?, json!(false));
    eq!(verified(xb)?, json!(true));
    a.send(10, &voice_pkt(77, 5, b"opus"))?;
    b.silent()?;
    Ok(())
}

/// `--role tunnel`: the voice mute reaches the tunnel with its presence pull from the api.
#[cfg(feature = "c_tunnel")]
fn split_voice(c: &Ctx) -> R {
    use crate::checks::tunnel::{split, split_player};
    use crate::server::KEY;
    use crate::util::wait_for;
    let admins = std::env::temp_dir().join(format!("mh-admins-{}-{}.txt", std::process::id(), now_unix() as u64));
    std::fs::write(&admins, "42\n")?;
    let sp = split(&c.imp, &c.imp, &["--admins-file".to_string(), admins.to_string_lossy().into()])?;
    let boss = sp.api.register("Boss_1")?;
    rusqlite::Connection::open(&sp.api.db)?.execute_batch("UPDATE users SET discord_id = '42' WHERE username = 'Boss_1';")?;
    let (_, ga) = split_player(&sp, "Ann_1", json!({}))?;
    let (_, gb) = split_player(&sp, "Ben_1", json!({}))?;
    let (st, _) = sp.api.call("POST", "/api/server/presence", Some(&json!({"players": {}, "games": [
        {"id": "77", "players": ["Ann_1", "Ben_1"], "playing": true}]})), None, &[("X-Server-Key", KEY)])?;
    eq!(st, 200);
    ensure!(wait_for(Duration::from_secs(8), || vjoin(&ga, 77).is_ok_and(|r| r[16] == 0)), "presence never reached the tunnel");
    vjoin(&gb, 77)?;
    ga.send(10, &voice_pkt(77, 1, b"opus"))?;
    eq!(u64_at(&gb.expect(11)?, 16), xuid_for("Ann_1"));
    eq!(admin(&sp.api, &boss, "Ann_1", "mute", json!({"chat": false, "voice": true}))?.0, 200);
    let mut seq = 2;
    let quiet = wait_for(Duration::from_secs(8), || {
        gb.drain();
        seq += 1;
        let _ = ga.send(10, &voice_pkt(77, seq, b"opus"));
        gb.recv_within(Duration::from_millis(300)).is_none()
    });
    ensure!(quiet, "the voice mute never reached the tunnel");
    let r = vjoin(&gb, 77)?;
    eq!((u64_at(&r, 18), r[18 + 25]), (xuid_for("Ann_1"), 0));
    let _ = std::fs::remove_file(&admins);
    Ok(())
}
