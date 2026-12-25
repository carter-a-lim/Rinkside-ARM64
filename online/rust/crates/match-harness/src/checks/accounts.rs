//! Accounts and sign-in, usernames, passwords, staging and main-server sign-in, the website,
//! HTTP edge cases (bodies, chunked, refusals), the route table's auth answers, one-shot admin
//! commands, and databases written by the other implementation.

use crate::check::{Check, Ctx};
use crate::http::{Fake, Reply};
use crate::server::{Impl, Opts, Server, KEY, PW};
use crate::udp::Game;
use crate::util::{xuid_for, R};
use crate::{ensure, eq, fail};
use serde_json::{json, Value};
use std::io::{Read, Write};
use std::net::TcpStream;
use std::time::Duration;

const T: &str = "test_matchserver.MatchServerTest.";

macro_rules! c {
    ($name:expr, [$($t:expr),*], $f:expr) => { Check { name: $name, covers: &[$($t),*], run: $f } };
}

pub fn checks() -> Vec<Check> {
    vec![
        c!("accounts.sign_up_and_in", ["test_matchserver.MatchServerTest.test_accounts"], sign_up_and_in),
        c!("accounts.password_change_and_logout", ["test_matchserver.MatchServerTest.test_password_change_and_logout"],
           password_change),
        c!("accounts.login_rate_limit", ["test_matchserver.MatchServerTest.test_login_rate_limit"], login_rate_limit),
        c!("accounts.register_rate_limit", [], register_rate_limit),
        c!("accounts.username_change", ["test_matchserver.MatchServerTest.test_username_change"], username_change),
        c!("accounts.refused_usernames", ["test_matchserver.MatchServerTest.test_refused_usernames",
           "test_namefilter.Format.test_refused"], refused_usernames),
        c!("accounts.name_filter_words", ["test_namefilter.Words.test_refused", "test_namefilter.Words.test_accepted"],
           name_filter_words),
        c!("accounts.staging_is_for_devs_only", ["test_matchserver.MatchServerTest.test_staging_is_for_devs_only"],
           staging_devs_only),
        c!("accounts.main_server_sign_in", ["test_matchserver.MainServerSignInTest.test_dev_gets_a_staging_session",
           "test_matchserver.MainServerSignInTest.test_non_dev_is_refused",
           "test_matchserver.MainServerSignInTest.test_bad_token_is_refused",
           "test_matchserver.MainServerSignInTest.test_same_main_user_same_staging_account",
           "test_matchserver.MainServerSignInTest.test_name_taken_by_unlinked_account"], main_server_sign_in),
        c!("admin_cli.set_role_and_verified", [], oneshot_role_verified),
        c!("admin_cli.reset_password", [], oneshot_reset_password),
        c!("admin_cli.announce_restart", [], oneshot_announce_restart),
        c!("db.survives_restart", [], survives_restart),
        c!("db.written_by_the_other_impl", [], other_impl_db),
        c!("web.site_served", ["test_matchserver.MatchServerTest.test_website_served"], website_served),
        c!("web.files_revalidate", ["test_matchserver.MatchServerTest.test_website_files_revalidate"], files_revalidate),
        c!("web.player_page_and_card", [], player_page),
        c!("web.rosters", [], rosters),
        c!("http.refusal_reads_the_body_first", ["test_matchserver.MatchServerTest.test_refusal_reads_the_body_first"],
           refusal_reads_body),
        c!("http.chunked_server_result", ["test_matchserver.MatchServerTest.test_server_result_chunked"], chunked_result),
        c!("http.bad_bodies", [], bad_bodies),
        c!("http.unframed_bodies", [], unframed_bodies),
        c!("http.stalled_client_let_go", [], stalled_client),
        c!("accounts.xuid_collisions_refused", [], xuid_collisions),
        c!("routes.auth_answers", [], route_auth),
        c!("routes.off_unless_configured", [], routes_off),
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[
    ("test_matchserver.MatchServerTest.test_stop_ends_the_threads",
     "checks that MatchServer.stop() ends the tunnel and sampler threads inside one Python process; from outside \
      the server is a process that is killed, which every check does"),
    ("test_matchserver.MatchServerTest.test_avatars_query_uses_the_username_index",
     "checks the SQL query plan of Accounts.avatars (no table scan); the query is the implementation's own"),
];

// ---------------------------------------------------------------------------------------------

/// Opens the server's database (stop the server first when writing).
fn db(s: &Server) -> R<rusqlite::Connection> {
    Ok(rusqlite::Connection::open(&s.db)?)
}

fn err_text(v: &Value) -> String {
    v["error"].as_str().unwrap_or("").to_string()
}

fn sign_up_and_in(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("Alice_1")?;
    eq!(s.get_t("/api/me", &token)?.1["username"], json!("Alice_1"));
    // Usernames are unique case-insensitively; too short a name or password is refused.
    eq!(s.post("/api/register", json!({"username": "alice_1", "password": "whatever123"}))?.0, 409);
    eq!(s.post("/api/register", json!({"username": "x", "password": "whatever123"}))?.0, 400);
    eq!(s.post("/api/register", json!({"username": "Bobby", "password": "short"}))?.0, 400);
    // "rinkside" is the server's own chat name.
    eq!(s.post("/api/register", json!({"username": "rinkSIDE", "password": "whatever123"}))?.0, 409);
    eq!(s.post("/api/login", json!({"username": "alice_1", "password": "nope nope"}))?.0, 401);
    eq!(s.post("/api/login", json!({"username": "nobody_here", "password": "nope nope"}))?.0, 401);
    let (st, b) = s.post("/api/login", json!({"username": "alice_1", "password": PW}))?;
    eq!((st, b["username"].clone(), b["id_name"].clone()), (200, json!("Alice_1"), json!("Alice_1")));
    ensure!(b["token"].as_str().is_some_and(|t| !t.is_empty()));
    eq!(s.get_t("/api/me", "bogus")?.0, 401);
    eq!(s.get("/api/me")?.0, 401);
    let me = s.get_t("/api/me", &token)?.1;
    for k in ["user_id", "username", "discord", "has_password", "id_name", "next_rename", "admin"] {
        ensure!(me.get(k).is_some(), "/api/me lacks {k}: {me}");
    }
    eq!((me["has_password"].clone(), me["admin"].clone(), me["discord"].clone(), me["next_rename"].clone()),
        (json!(true), json!(false), json!(null), json!(0)));
    // Registering answers the token and the stored name.
    let (st, b) = s.call("POST", "/api/register", Some(&json!({"username": "Bob_1", "password": PW})), None,
                         &[("X-Forwarded-For", "192.0.2.200")])?;
    eq!((st, b["username"].clone()), (200, json!("Bob_1")));
    Ok(())
}

fn password_change(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register_pw("Carol", "first password")?;
    let other = s.login("Carol", "first password")?;
    let ticket = s.ticket(&token, json!({}))?;
    eq!(s.post_t("/api/password", json!({"password": "wrong one!", "new_password": "x".repeat(10)}), &token)?.0, 403);
    eq!(s.post_t("/api/password", json!({"password": "first password", "new_password": "short"}), &token)?.0, 400);
    let (st, b) = s.post_t("/api/password", json!({"password": "first password", "new_password": "second password"}), &token)?;
    eq!(st, 200, "{b}");
    let new = b["token"].as_str().unwrap_or_default().to_string();
    // Every other sign-in and game ticket ended; the new password works, the old one does not.
    eq!(s.get_t("/api/me", &other)?.0, 401);
    eq!(s.get_t("/api/me", &token)?.0, 401);
    eq!(s.get_t("/api/me", &new)?.0, 200);
    eq!(s.call("POST", "/api/reports", None, None, &[("X-RinkSide-Ticket", &ticket)])?.0, 401, "old ticket");
    eq!(s.post("/api/login", json!({"username": "carol", "password": "first password"}))?.0, 401);
    eq!(s.post("/api/login", json!({"username": "carol", "password": "second password"}))?.0, 200);
    eq!(s.post_t("/api/logout", json!({}), &new)?.0, 200);
    eq!(s.get_t("/api/me", &new)?.0, 401);
    Ok(())
}

fn login_rate_limit(c: &Ctx) -> R {
    let s = c.server()?;
    s.register_pw("Dave", "the right one")?;
    // LOGIN_FAILS_PER_USER (10) failed tries in LOGIN_WINDOW, from different addresses.
    for i in 0..10 {
        let ip = format!("192.0.2.{}", 100 + i);
        let r = s.call("POST", "/api/login", Some(&json!({"username": "dave", "password": "guess"})), None,
                       &[("X-Forwarded-For", &ip)])?;
        eq!(r.0, 401, "try {i}");
    }
    // Locked out, even with the right password.
    let (st, b) = s.post("/api/login", json!({"username": "Dave", "password": "the right one"}))?;
    eq!(st, 429, "{b}");
    ensure!(err_text(&b).contains("try again"), "{b}");
    // LOGIN_FAILS_PER_IP (20) from one address, over other names: that address is locked out too.
    for i in 0..20 {
        let r = s.call("POST", "/api/login", Some(&json!({"username": format!("nobody{i}"), "password": "guess"})), None,
                       &[("X-Forwarded-For", "198.51.100.77")])?;
        eq!(r.0, 401, "ip try {i}");
    }
    s.register_pw("Erin", "the right one")?;
    let r = s.call("POST", "/api/login", Some(&json!({"username": "Erin", "password": "the right one"})), None,
                   &[("X-Forwarded-For", "198.51.100.77")])?;
    eq!(r.0, 429);
    eq!(s.post("/api/login", json!({"username": "Erin", "password": "the right one"}))?.0, 200);
    Ok(())
}

fn register_rate_limit(c: &Ctx) -> R {
    // REGISTERS_PER_IP (5) sign-ups an hour per address; refused ones don't count.
    let s = c.server()?;
    let reg = |name: &str| s.call("POST", "/api/register", Some(&json!({"username": name, "password": PW})), None,
                                  &[("X-Forwarded-For", "203.0.113.9")]);
    eq!(reg("x")?.0, 400);
    for i in 0..5 {
        eq!(reg(&format!("user_{i}"))?.0, 200, "sign-up {i}");
    }
    let (st, b) = reg("user_9")?;
    eq!(st, 429, "{b}");
    eq!(s.call("POST", "/api/register", Some(&json!({"username": "user_9", "password": PW})), None,
               &[("X-Forwarded-For", "203.0.113.10")])?.0, 200);
    Ok(())
}

fn username_change(c: &Ctx) -> R {
    let mut s = c.server()?;
    let (alice, bob) = (s.register("Alice_1")?, s.register("Bob_1")?);
    let me = s.get_t("/api/me", &alice)?.1;
    eq!((me["id_name"].clone(), me["next_rename"].clone()), (json!("Alice_1"), json!(0)));
    let rename = |s: &Server, name: &str, t: &str| s.post_t("/api/account/username", json!({"username": name}), t);
    eq!(rename(&s, "Bob_1", &alice)?.0, 409);
    eq!(rename(&s, "no spaces", &alice)?.0, 400);
    eq!(rename(&s, "Alice_1", &alice)?.0, 400, "already the name");
    eq!(rename(&s, "rinkside", &alice)?.0, 409);
    eq!(s.post("/api/account/username", json!({"username": "Ace"}))?.0, 401);
    let (st, b) = rename(&s, "Ace", &alice)?;
    eq!(st, 200, "{b}");
    eq!((b["username"].clone(), b["id_name"].clone()), (json!("Ace"), json!("Alice_1")));
    ensure!(b["next_rename"].as_f64().unwrap_or(0.0) > crate::util::now_unix(), "{b}");
    // Signed in still, under the new name; the password goes with it.
    eq!(s.get_t("/api/me", &alice)?.1["username"], json!("Ace"));
    eq!(s.post("/api/login", json!({"username": "ace", "password": PW}))?.1["id_name"], json!("Alice_1"));
    // A week before the next change; capitals only are free.
    let (st, b) = rename(&s, "Ace_2", &alice)?;
    eq!(st, 429);
    ensure!(err_text(&b).contains("7 days"), "{b}");
    eq!(rename(&s, "ACE", &alice)?.1["username"], json!("ACE"));
    // The sign-up name stays the account's for good, the old name too for a week; the old
    // profile link shows the player under the new name.
    eq!(s.post("/api/register", json!({"username": "alice_1", "password": "x".repeat(10)}))?.0, 409);
    eq!(rename(&s, "Alice_1", &bob)?.0, 409);
    eq!(s.get("/api/players/Alice_1")?.1["username"], json!("ACE"));
    eq!(s.get("/api/players/Alice_1/history")?.1["username"], json!("ACE"));

    // The game signs in with the XUID of the sign-up name, and is verified as ACE.
    let ticket = s.ticket(&alice, json!({}))?;
    let xuid = xuid_for("Alice_1");
    let g = Game::join(s.tunnel_port, xuid, &ticket)?;
    let verified = |s: &Server| -> R<Value> { Ok(s.key_get(&format!("/api/server/verify?xuid={xuid}&ip=127.0.0.1"))?.1) };
    let ok = crate::util::wait_for(Duration::from_secs(3), || verified(&s).is_ok_and(|v| v["verified"] == json!(true)));
    ensure!(ok, "never verified");
    eq!(verified(&s)?, json!({"verified": true, "username": "ACE"}));
    // Friends know the account by its new name and the old XUID.
    s.post_t("/api/friends", json!({"username": "ACE"}), &bob)?;
    s.post_t("/api/friends", json!({"username": "Bob_1"}), &alice)?;
    eq!(s.key_get(&format!("/api/server/name?xuid={xuid}"))?.1, json!({"username": "ACE"}));
    eq!(s.get_t("/api/friends", &bob)?.1["friends"][0]["online"], json!(true));
    drop(g);

    // A week on (the database's clock moved back while the server is down): another change,
    // and the name given up a week ago is free to take.
    s.stop();
    {
        let d = db(&s)?;
        d.execute("UPDATE users SET renamed_at = renamed_at - 8 * 86400 WHERE renamed_at IS NOT NULL", [])?;
        d.execute("UPDATE name_history SET changed = changed - 8 * 86400", [])?;
    }
    s.restart()?;
    eq!(rename(&s, "Alfie", &alice)?.0, 200);
    eq!(rename(&s, "ACE", &bob)?.0, 409, "held a week");
    s.stop();
    db(&s)?.execute("UPDATE name_history SET changed = changed - 8 * 86400", [])?;
    s.restart()?;
    eq!(rename(&s, "ace", &bob)?.0, 200);
    eq!(s.get("/api/players/ace")?.1["username"], json!("ace"));
    eq!(s.get("/api/players/Alice_1")?.1["username"], json!("Alfie"));
    eq!(s.key_get(&format!("/api/server/name?xuid={xuid}"))?.1, json!({"username": "Alfie"}));
    eq!(s.key_get(&format!("/api/server/name?xuid={}", xuid_for("Bob_1")))?.1, json!({"username": "ace"}));
    eq!(s.key_get(&format!("/api/server/name?xuid={}", xuid_for("Nobody")))?.1, json!({"username": null}));
    eq!(s.get(&format!("/api/server/name?xuid={xuid}"))?.0, 403);
    Ok(())
}

const REFUSED_FORMAT: &[&str] = &["ab", "aaaaaaaaaaaaaaaa", "has space", " lead", "trail ", "tab\tname", "new\nline",
    "name\n", "dash-name", "dot.name", "at@name", "excl!", "emoji\u{1F600}", "acc\u{e9}nt", "\u{ff46}\u{ff55}\u{ff4c}\u{ff4c}",
    "\u{13aa}lpha", "\u{200b}zero", "123", "1_2_3", "___", "_lead", "trail_", "two__under", "",
    // test_refused_usernames
    "f_u_c_k", "Sh1tHead", "xXbigdickXx", "sixteen_chars_xx", "1234"];

fn refused_usernames(c: &Ctx) -> R {
    let s = c.server()?;
    let reg = |name: &Value| s.call("POST", "/api/register", Some(&json!({"username": name, "password": PW})), None,
                                    &[("X-Forwarded-For", &s.next_ip())]);
    for name in REFUSED_FORMAT {
        let (st, b) = reg(&json!(name))?;
        eq!(st, 400, "{name:?}: {b}");
        ensure!(!err_text(&b).is_empty(), "{name:?} needs a message: {b}");
    }
    // Not a string at all.
    for name in [json!(null), json!(42)] {
        eq!(reg(&name)?.0, 400, "{name}");
    }
    let token = s.register("Clean_Name")?;
    for name in ["Fuuuck_U", "n1gg4", "bad name"] {
        let (st, b) = s.post_t("/api/account/username", json!({"username": name}), &token)?;
        eq!(st, 400, "rename {name}: {b}");
    }
    eq!(s.get_t("/api/me", &token)?.1["username"], json!("Clean_Name"));
    Ok(())
}

const BAD_WORDS: &[&str] = &[
    "fuck", "FUCK", "FuCkEr", "xXfuckXx", "bigdick", "BigDick69", "dick_lover", "iamacunt",
    "shithead", "bullshit", "Asshole", "dumbass", "jackass", "fatass", "nigger", "nigga",
    "faggot", "retarded", "whore", "slut", "porn", "penis", "pussy", "boobs", "tits",
    "hitler", "nazi", "kkk", "1488", "14_88", "rapist", "raping", "pedo", "kys", "sexy",
    "cumslut", "cocksucker", "ass", "assman", "bigass",
    "fuk", "fuq", "phuck", "fvck", "f4ck", "sh1t", "shlt", "5hit", "a55", "a5s",
    "d1ck", "c0ck", "n1gger", "n1gg4", "b1tch", "p0rn", "pr0n", "cvnt",
    "p3nis", "c0cksucker", "fa66ot", "azz", "b00bs", "t1ts", "seggs", "secks", "shyt",
    "f_u_c_k", "f_uck", "fu_ck", "f2u3c4k", "fuuuuck", "ffuucckk", "shiiiit", "assss",
    "d_i_c_k", "n_i_g_g_e_r", "c_u_n_t", "p_o_r_n",
    "kcuf", "tihs", "reggin", "tnuc", "hctib",
    "classdick", "Dicksonfuck", "passcunt", "Hancockass",
    "a_s_s", "aSs", "AsS", "big_a_s_s", "BigAss", "fu_ck_er", "FuCk", "fUcK", "XfuCkY",
    "Xx_D_i_C_k_xX", "dumb_ass", "sPeRm", "k_y_s",
];

const GOOD_NAMES: &[&str] = &[
    "Puck_Head", "Gretzky99", "Sidney87", "Ovechkin8", "class_act", "Classic", "Glass",
    "Grasshopper", "Bassett", "Cassidy", "Assist_King", "Assassin", "Passion", "Compass",
    "Massive", "Embarrass", "Ambassador", "Kassian", "Larsen", "Larsson", "Arsenal",
    "Dickson", "Dickinson", "Hancock", "Babcock", "Cockburn", "Peacock", "Hitchcock",
    "Scunthorpe", "Penistone", "Matsushita", "Analyst", "Canal", "Cucumber", "Document",
    "Cumming", "Grape", "Scraping", "Therapist", "Essex", "Sexton", "Spicy", "Raccoon",
    "Tycoon", "Japan", "Title", "Titan", "Petit", "Attitude", "Stitch", "Shoe", "Phoenix",
    "Simpson", "Benedikt", "Torpedo", "Speedo", "Higgins", "Tulsa", "Wagging", "Thorny", "Montenegro",
    "Semenko", "Semenov", "Titov", "Jazz", "Computation", "Skyscraper", "Pakistan",
    "Hockey", "Goalie", "Slapshot", "Zamboni", "Hattrick", "Rinkside_Fan", "Puckster",
    "Lukas_Strnad", "DylanAllie", "Elias_Schneider", "JesperMattila", "Nolan_Allan",
    "TristanAllard", "KasperMarco", "Thomas_Zocco",
    "Bobby_Orr", "Lemieux66", "Crosby87", "Mario_66", "Habs_Fan", "LeafsNation", "Oilers97",
];

fn name_filter_words(c: &Ctx) -> R {
    // namefilter.bad_word through sign-up: refused names get 400, harmless look-alikes sign up.
    let s = c.server()?;
    for name in BAD_WORDS {
        let (st, b) = s.call("POST", "/api/register", Some(&json!({"username": name, "password": PW})), None,
                             &[("X-Forwarded-For", &s.next_ip())])?;
        eq!(st, 400, "{name}: {b}");
    }
    for name in GOOD_NAMES {
        let (st, b) = s.call("POST", "/api/register", Some(&json!({"username": name, "password": PW})), None,
                             &[("X-Forwarded-For", &s.next_ip())])?;
        eq!(st, 200, "{name}: {b}");
    }
    Ok(())
}

fn status_of(s: &Server, path: &str, token: Option<&str>) -> R<u16> {
    let auth = token.map(|t| format!("Bearer {t}"));
    let h: Vec<(&str, &str)> = auth.iter().map(|a| ("Authorization", a.as_str())).collect();
    Ok(s.raw("GET", path, &h, b"")?.status)
}

fn staging_devs_only(c: &Ctx) -> R {
    let s = c.server()?;
    let (dev, player, donator) = (s.register("Dev_1")?, s.register("Player_1")?, s.register("Donor_1")?);
    // Roles come from the one-shot admin command, against the running server's database.
    eq!(s.oneshot(&["--set-role", "dev_1", "dev"])?.0, 0);
    eq!(s.oneshot(&["--set-role", "Donor_1", "donator"])?.0, 0);
    // Caddy's forward_auth in front of the staging /updates/: 2xx lets the request through.
    for path in ["/api/auth/dev", "/api/staging"] {
        eq!(status_of(&s, path, None)?, 401, "{path}");
        eq!(status_of(&s, path, Some("not-a-token"))?, 401, "{path}");
        eq!(status_of(&s, path, Some(&player))?, 403, "{path}");
        eq!(status_of(&s, path, Some(&donator))?, 403, "{path}");
    }
    let r = s.raw("GET", "/api/auth/dev", &[("Authorization", &format!("Bearer {dev}"))], b"")?;
    eq!((r.status, r.body.len()), (204, 0));
    // No --staging-url-file: nowhere to send a dev.
    eq!(status_of(&s, "/api/staging", Some(&dev))?, 404);

    let dir = s.dir.join("staging");
    std::fs::create_dir_all(&dir)?;
    let url_file = dir.join("staging.url");
    std::fs::write(&url_file, "https://staging.example\n")?;
    let staged = c.start(Opts::new().args(["--staging-url-file", &url_file.to_string_lossy()]))?;
    let dev2 = staged.register("Dev_2")?;
    staged.oneshot(&["--set-role", "Dev_2", "dev"])?;
    eq!(status_of(&staged, "/api/staging", Some(&staged.register("Player_2")?))?, 403);
    eq!(staged.get_t("/api/staging", &dev2)?, (200, json!({"url": "https://staging.example"})));
    Ok(())
}

/// The main server's /api/auth/dev and /api/me for token -> (user id, name, role).
fn fake_main() -> R<Fake> {
    Fake::start(|req| {
        let users = [("dev-tok", 7, "Dev_1", "dev"), ("player-tok", 8, "Player_1", "")];
        let tok = req.header("Authorization").and_then(|a| a.strip_prefix("Bearer ")).unwrap_or("");
        let Some(&(_, id, name, role)) = users.iter().find(|u| u.0 == tok) else {
            return Reply::json(401, &json!({"error": "not logged in"}));
        };
        match req.path.as_str() {
            "/api/auth/dev" if role == "dev" => Reply::empty(204),
            "/api/auth/dev" => Reply::json(403, &json!({"error": "developers only"})),
            "/api/me" => Reply::json(200, &json!({"user_id": id, "username": name})),
            _ => Reply::json(404, &json!({"error": "not found"})),
        }
    })
}

fn main_server_sign_in(c: &Ctx) -> R {
    let main = fake_main()?;
    let s = c.start(Opts::new().args(["--main-server-url", &main.url()]))?;
    let sign_in = |t: &str| s.post("/api/auth/main", json!({"token": t}));
    // A dev's main-server session signs in to a staging account of its own, a dev here too.
    let (st, b) = sign_in("dev-tok")?;
    eq!((st, b["username"].clone()), (200, json!("Dev_1")), "{b}");
    let tok = b["token"].as_str().unwrap_or_default().to_string();
    let first = s.get_t("/api/me", &tok)?;
    eq!((first.0, first.1["username"].clone()), (200, json!("Dev_1")));
    eq!(status_of(&s, "/api/auth/dev", Some(&tok))?, 204);
    // The same main account: the same staging account.
    let again = sign_in("dev-tok")?.1["token"].as_str().unwrap_or_default().to_string();
    eq!(s.get_t("/api/me", &again)?.1["user_id"], first.1["user_id"]);
    eq!(sign_in("player-tok")?.0, 403);
    eq!(sign_in("not-a-token")?.0, 401);
    eq!(sign_in("")?.0, 401);
    eq!(s.post("/api/auth/main", json!({}))?.0, 401);
    // A name taken by an account not linked to it: refused, that account left alone.
    let main2 = fake_main()?;
    let s2 = c.start(Opts::new().args(["--main-server-url", &main2.url()]))?;
    let token = s2.register("Dev_1")?;
    let (st, b) = s2.post("/api/auth/main", json!({"token": "dev-tok"}))?;
    eq!((st, b["error"].clone()), (409, json!("that name is taken on the staging server")));
    eq!(s2.get("/api/players/Dev_1")?.1["role"], json!(""));
    eq!(status_of(&s2, "/api/auth/dev", Some(&token))?, 403);
    // The main server can't be reached: 502.
    let port = crate::util::free_port();
    let s3 = c.start(Opts::new().args(["--main-server-url", &format!("http://127.0.0.1:{port}")]))?;
    eq!(s3.post("/api/auth/main", json!({"token": "dev-tok"}))?.0, 502);
    Ok(())
}

fn oneshot_role_verified(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("User_1")?;
    let (code, out) = s.oneshot(&["--set-role", "user_1", "donator"])?;
    eq!(code, 0, "{out}");
    ensure!(out.contains("User_1: donator"), "{out}");
    let p = s.get("/api/players/User_1")?.1;
    eq!(p["role"], json!("donator"));
    let donor_tag = p["tag"].clone();
    s.oneshot(&["--set-role", "User_1", "dev"])?;
    eq!(s.get("/api/players/User_1")?.1["role"], json!("dev"));
    ensure!(s.get("/api/players/User_1")?.1["tag"] != donor_tag, "the tag follows the role");
    s.oneshot(&["--set-role", "User_1", "none"])?;
    eq!(s.get("/api/players/User_1")?.1["role"], json!(""));
    ensure!(s.oneshot(&["--set-role", "User_1", "king"])?.0 != 0, "bad role");
    ensure!(s.oneshot(&["--set-role", "Nobody_9", "dev"])?.0 != 0, "no such player");
    let (code, out) = s.oneshot(&["--set-verified", "User_1", "on"])?;
    eq!(code, 0, "{out}");
    ensure!(out.contains("User_1: verified on"), "{out}");
    eq!(s.get("/api/players/User_1")?.1["verified"], json!(true));
    s.oneshot(&["--set-verified", "User_1", "off"])?;
    eq!(s.get("/api/players/User_1")?.1["verified"], json!(false));
    ensure!(s.oneshot(&["--set-verified", "User_1", "maybe"])?.0 != 0, "bad state");
    ensure!(s.oneshot(&["--set-verified", "Nobody_9", "on"])?.0 != 0, "no such player");
    Ok(())
}

fn oneshot_reset_password(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("User_1")?;
    let (code, out) = s.oneshot(&["--reset-password", "user_1"])?;
    eq!(code, 0, "{out}");
    let temp = out.split("temporary password ").nth(1).and_then(|t| t.split_whitespace().next())
        .ok_or_else(|| crate::util::Fail(format!("no temporary password in {out:?}")))?.to_string();
    ensure!(out.contains("User_1:"), "{out}");
    // Every sign-in ended; the temporary password signs in, the old one doesn't.
    eq!(s.get_t("/api/me", &token)?.0, 401);
    eq!(s.post("/api/login", json!({"username": "User_1", "password": PW}))?.0, 401);
    let fresh = s.login("User_1", &temp)?;
    eq!(s.post_t("/api/password", json!({"password": temp, "new_password": "a new password"}), &fresh)?.0, 200);
    ensure!(s.oneshot(&["--reset-password", "Nobody_9"])?.0 != 0, "no such player");
    Ok(())
}

fn oneshot_announce_restart(c: &Ctx) -> R {
    let s = c.server()?;
    let (code, out) = s.oneshot(&["--announce-restart", "10"])?;
    eq!(code, 0, "{out}");
    ensure!(out.contains("servers restart at"), "{out}");
    let b = s.get("/api/release?version=&platform=windows")?.1;
    eq!(b["title"], json!("Server restart"), "{b}");
    ensure!(b["restart_at"].as_f64().is_some_and(|t| (t - crate::util::now_unix() - 600.0).abs() < 30.0), "{b}");
    let (code, out) = s.oneshot(&["--announce-restart", "0"])?;
    eq!(code, 0);
    ensure!(out.contains("taken back"), "{out}");
    eq!(s.get("/api/release?version=&platform=windows")?.1["restart_at"], json!(null));
    ensure!(s.oneshot(&["--announce-restart", "-1"])?.0 != 0, "negative minutes");
    Ok(())
}

/// Accounts, a friendship and a ranked result made on `s`.
fn fill(s: &Server) -> R<String> {
    let a = s.register("Keeper_1")?;
    let b = s.register("Keeper_2")?;
    s.post_t("/api/friends", json!({"username": "Keeper_2"}), &a)?;
    s.post_t("/api/friends", json!({"username": "Keeper_1"}), &b)?;
    let (st, r) = s.key_post("/api/server/results", json!({"match_id": "keep-1", "mode": "ranked_versus",
        "host": "Keeper_1", "guest": "Keeper_2", "host_score": 3, "guest_score": 1}))?;
    eq!((st, r["status"].clone()), (200, json!("confirmed")));
    Ok(a)
}

/// What `fill` made, read back from `s`: sessions, passwords, friends, the record.
fn read_back(s: &Server, token: &str) -> R {
    eq!(s.get_t("/api/me", token)?.1["username"], json!("Keeper_1"), "the session");
    let t2 = s.login("keeper_2", PW)?;
    eq!(s.get_t("/api/friends", &t2)?.1["friends"][0]["username"], json!("Keeper_1"));
    let p = s.get("/api/players/Keeper_1")?.1;
    eq!((p["rating"].clone(), p["wins"].clone(), p["games"].clone()), (json!(1016), json!(1), json!(1)));
    eq!(s.get("/api/matches/keep-1")?.1["status"], json!("confirmed"));
    eq!(s.key_post("/api/server/results", json!({"match_id": "keep-1", "mode": "ranked_versus", "host": "Keeper_1",
        "guest": "Keeper_2", "host_score": 3, "guest_score": 1}))?.1["status"], json!("already recorded"));
    Ok(())
}

fn survives_restart(c: &Ctx) -> R {
    let mut s = c.start(Opts::production())?;
    let token = fill(&s)?;
    s.restart()?;
    read_back(&s, &token)
}

fn other_impl_db(c: &Ctx) -> R {
    // Production swaps implementations on the same database: what one wrote (real scrypt cost)
    // the other signs in with and reads.
    let other: Impl = c.other()?.clone();
    for (first, second) in [(c.imp.clone(), other.clone()), (other.clone(), c.imp.clone())] {
        let mut s = Server::start(&first, Opts::production())?;
        let token = fill(&s)?;
        s.restart_as(&second)?;
        read_back(&s, &token).map_err(|e| crate::util::Fail(format!("{} db read by {}: {}", first.name(), second.name(), e.0)))?;
        // And the second's own writes, back on the first.
        let t3 = s.register("Keeper_3")?;
        s.restart_as(&first)?;
        eq!(s.get_t("/api/me", &t3)?.1["username"], json!("Keeper_3"));
        s.login("Keeper_3", PW)?;
    }
    Ok(())
}

fn website_served(c: &Ctx) -> R {
    let s = c.server()?;
    let r = s.raw("GET", "/", &[], b"")?;
    eq!(r.status, 200);
    ensure!(r.text().to_lowercase().contains("<html"));
    ensure!(r.header("Content-Type").unwrap_or("").starts_with("text/html"), "{:?}", r.headers);
    // No escaping the web root.
    for path in ["/..%2fmatchserver.py", "/../matchserver.py", "/%2e%2e/matchserver.py", "/no-such-file.png"] {
        eq!(s.raw("GET", path, &[], b"")?.status, 404, "{path}");
    }
    let admin = s.raw("GET", "/admin", &[], b"")?;
    eq!(admin.status, 200);
    ensure!(admin.text().to_lowercase().contains("<html"));
    let png = s.raw("GET", "/ranks/rookie.png", &[], b"")?;
    eq!((png.status, png.header("Content-Type")), (200, Some("image/png")));
    ensure!(png.body.starts_with(b"\x89PNG"));
    Ok(())
}

fn files_revalidate(c: &Ctx) -> R {
    let s = c.server()?;
    let get = |path: &str, etag: Option<&str>| -> R<crate::http::Resp> {
        let h: Vec<(&str, &str)> = etag.iter().map(|e| ("If-None-Match", *e)).collect();
        s.raw("GET", path, &h, b"")
    };
    let r = get("/ranks/rookie.png", None)?;
    eq!((r.status, r.header("Cache-Control")), (200, Some("public, max-age=3600")));
    let etag = r.header("ETag").unwrap_or("").to_string();
    ensure!(!etag.is_empty() && !r.body.is_empty());
    let again = get("/ranks/rookie.png", Some(&etag))?;
    eq!((again.status, again.body.len()), (304, 0));
    // As Caddy's encode passes it back for a compressed answer, and weak.
    eq!(get("/ranks/rookie.png", Some(&format!("{}-gzip\"", &etag[..etag.len() - 1])))?.status, 304);
    eq!(get("/ranks/rookie.png", Some(&format!("{}-zstd\"", &etag[..etag.len() - 1])))?.status, 304);
    eq!(get("/ranks/rookie.png", Some(&format!("W/{etag}")))?.status, 304);
    eq!(get("/ranks/rookie.png", Some(&format!("\"other\", {etag}")))?.status, 304);
    eq!(get("/ranks/rookie.png", Some("\"other\""))?.status, 200);
    let page = get("/", None)?;
    eq!((page.status, page.header("Cache-Control")), (200, Some("no-cache")));
    eq!(get("/", page.header("ETag"))?.status, 304);
    Ok(())
}

fn player_page(c: &Ctx) -> R {
    let s = c.server()?;
    s.register("Card_1")?;
    let r = s.raw("GET", "/player/Card_1", &[], b"")?;
    eq!(r.status, 200);
    let html = r.text();
    ensure!(html.contains("<title>") && html.contains("Card_1"), "the page names the player");
    ensure!(html.contains("og:title") && html.contains("/player/Card_1"), "link preview tags");
    eq!(r.header("Cache-Control"), Some("no-cache"));
    // Unknown: the website still, with a 404 status.
    let missing = s.raw("GET", "/player/Nobody_9", &[], b"")?;
    eq!(missing.status, 404);
    ensure!(missing.text().to_lowercase().contains("<html"));
    // The share picture: 1200x630 PNG with Pillow (a 404 without it, which the docs allow).
    let card = s.raw("GET", "/og/player/Card_1.png", &[], b"")?;
    if card.status == 200 {
        eq!(card.header("Content-Type"), Some("image/png"));
        ensure!(card.body.len() > 24 && card.body.starts_with(b"\x89PNG"));
        let (w, h) = (u32::from_be_bytes(card.body[16..20].try_into().unwrap()), u32::from_be_bytes(card.body[20..24].try_into().unwrap()));
        eq!((w, h), (1200, 630));
        ensure!(html.contains("/og/player/Card_1.png?v="), "og:image points at the card");
    } else {
        eq!(card.status, 404);
    }
    eq!(s.raw("GET", "/og/player/Nobody_9.png", &[], b"")?.status, 404);
    Ok(())
}

fn rosters(c: &Ctx) -> R {
    let off = c.server()?;
    eq!(off.raw("GET", "/rosters/latest.json", &[], b"")?.status, 404);
    eq!(off.raw("GET", "/rosters/latest.nhlpack", &[], b"")?.status, 404);
    drop(off);
    // A pack as tools/content/roster_pack.py writes it: magic, u32 header length, JSON header, data.
    let header = br#"{"name": "Rosters 2026-11-01"}"#;
    let mut pack = b"NHLRPAK1".to_vec();
    pack.extend_from_slice(&(header.len() as u32).to_le_bytes());
    pack.extend_from_slice(header);
    pack.extend((0..3_000_001u32).map(|i| (i % 251) as u8)); // many pieces, the last one short
    let dir = crate::server::Opts::new();
    let tmp = std::env::temp_dir().join(format!("mh-rosters-{}-{}.nhlpack", std::process::id(), crate::util::free_port()));
    std::fs::write(&tmp, &pack)?;
    let s = c.start(dir.args(["--rosters", &tmp.to_string_lossy()]))?;
    use sha2::Digest;
    let sha = hex::encode(sha2::Sha256::digest(&pack));
    let info = s.get("/rosters/latest.json");
    let raw = s.raw("GET", "/rosters/latest.nhlpack", &[], b"");
    let _ = std::fs::remove_file(&tmp);
    eq!(info?, (200, json!({"name": "Rosters 2026-11-01", "sha256": sha, "size": pack.len()})));
    let raw = raw?;
    eq!((raw.status, raw.header("Content-Type")), (200, Some("application/octet-stream")));
    ensure!(raw.body == pack, "the pack's bytes");
    Ok(())
}

fn refusal_reads_body(c: &Ctx) -> R {
    // The body arrives after the headers, as a later segment: a server that answers and closes
    // without reading it gets it on a closed socket and resets the connection, losing its answer.
    let s = c.server()?;
    for (path, status) in [("/api/live", "401"), ("/api/no-such-route", "404")] {
        let mut t = TcpStream::connect(("127.0.0.1", s.http_port))?;
        t.set_read_timeout(Some(Duration::from_secs(5)))?;
        t.write_all(format!("POST {path} HTTP/1.0\r\nContent-Length: 2\r\n\r\n").as_bytes())?;
        std::thread::sleep(Duration::from_millis(200));
        t.write_all(b"{}")?;
        std::thread::sleep(Duration::from_millis(200));
        let mut got = Vec::new();
        t.read_to_end(&mut got)?;
        let text = String::from_utf8_lossy(&got);
        eq!(text.split(' ').nth(1).unwrap_or(""), status, "{path}: {text}");
    }
    Ok(())
}

fn chunked_result(c: &Ctx) -> R {
    // The Blaze server's HttpClient may send the body chunked (no Content-Length).
    let s = c.server()?;
    s.register("Alice")?;
    s.register("Bob")?;
    let body = json!({"match_id": "m-chunk", "mode": "ranked_versus", "host": "Alice", "guest": "Bob",
                      "host_score": 3, "guest_score": 2}).to_string();
    let (a, b) = body.split_at(10);
    let chunked = format!("{:x}\r\n{a}\r\n{:x}\r\n{b}\r\n0\r\n\r\n", a.len(), b.len());
    let r = s.raw("POST", "/api/server/results", &[("Content-Type", "application/json"), ("X-Server-Key", KEY),
                  ("Transfer-Encoding", "chunked")], chunked.as_bytes())?;
    eq!((r.status, r.json()["status"].clone()), (200, json!("confirmed")), "{}", r.text());
    eq!(s.get("/api/players/Alice")?.1["wins"], json!(1));
    Ok(())
}

fn bad_bodies(c: &Ctx) -> R {
    let s = c.server()?;
    let json_h = [("Content-Type", "application/json")];
    let r = s.raw("POST", "/api/login", &json_h, b"not json")?;
    eq!((r.status, r.json()), (400, json!({"error": "invalid JSON"})));
    eq!(s.raw("POST", "/api/login", &json_h, b"[1, 2]")?.status, 400, "not an object");
    // Ordinary JSON bodies are small (4 KB): past that, 413, and the answer still arrives.
    let big = format!("{{\"username\": \"{}\", \"password\": \"x\"}}", "a".repeat(5000));
    let r = s.raw("POST", "/api/login", &json_h, big.as_bytes())?;
    eq!((r.status, r.json()), (413, json!({"error": "request too large"})));
    // Every error is {"error": text}.
    let r = s.raw("GET", "/api/me", &[], b"")?;
    eq!(r.status, 401);
    ensure!(r.json()["error"].is_string(), "{}", r.text());
    ensure!(r.header("Content-Type").unwrap_or("").starts_with("application/json"), "{:?}", r.headers);
    Ok(())
}

/// Two valid usernames whose XUIDs (32 bits of FNV-1a) are the same, found by a birthday search.
fn colliding_names() -> (String, String) {
    let mut seen = std::collections::HashMap::new();
    for n in 0u32.. {
        let name = format!("Cx{n:07}");
        if let Some(first) = seen.insert(xuid_for(&name), name.clone()) {
            return (first, name);
        }
    }
    unreachable!()
}

fn xuid_collisions(c: &Ctx) -> R {
    // Two accounts with one XUID would be one player to the tunnel, Blaze and the leagues: a name
    // whose XUID is another account's is taken, at sign-up and at rename.
    let s = c.server()?;
    let (a, b) = colliding_names();
    eq!(xuid_for(&a), xuid_for(&b));
    s.register(&a)?;
    let (st, body) = s.call("POST", "/api/register", Some(&json!({"username": b, "password": PW})), None,
                            &[("X-Forwarded-For", &s.next_ip())])?;
    eq!((st, err_text(&body)), (409, "username is taken".to_string()), "{b} after {a}");
    let other = s.register("Plain_1")?;
    let (st, body) = s.post_t("/api/account/username", json!({"username": b}), &other)?;
    eq!((st, err_text(&body)), (409, "username is taken".to_string()), "rename to {b}");
    // A refused sign-up used no sign-up of the address's five.
    for i in 0..5 {
        let r = s.call("POST", "/api/register", Some(&json!({"username": format!("Free_{i}"), "password": PW})), None,
                       &[("X-Forwarded-For", "203.0.113.200")])?;
        eq!(r.0, 200, "sign-up {i}");
    }
    Ok(())
}

/// The status line of the answer to raw request bytes, and whether the server then closed.
fn raw_exchange(port: u16, bytes: &[u8]) -> R<(String, bool)> {
    let mut t = TcpStream::connect(("127.0.0.1", port))?;
    t.set_read_timeout(Some(Duration::from_secs(10)))?;
    t.write_all(bytes)?;
    let mut got = Vec::new();
    let closed = t.read_to_end(&mut got).is_ok();
    let text = String::from_utf8_lossy(&got).to_string();
    Ok((text.lines().next().unwrap_or("").to_string(), closed))
}

fn unframed_bodies(c: &Ctx) -> R {
    // A body that can't be framed gets 400 and the connection closes, also on a route that
    // refused the request first.
    let s = c.server()?;
    let cases: Vec<(&str, Vec<u8>)> = vec![
        ("non-numeric length", b"POST /api/login HTTP/1.1\r\nHost: x\r\nContent-Length: abc\r\n\r\n{}".to_vec()),
        ("negative length on a refused route", b"POST /api/live HTTP/1.1\r\nHost: x\r\nContent-Length: -5\r\n\r\n{}".to_vec()),
        ("chunk size not hex", b"POST /api/login HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\nzz\r\n{}\r\n0\r\n\r\n".to_vec()),
        ("chunk size line over 64 KB", [&b"POST /api/login HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n"[..],
            &vec![b'1'; 70000][..], b"\r\n"].concat()),
    ];
    for (what, bytes) in cases {
        let (line, closed) = raw_exchange(s.http_port, &bytes)?;
        ensure!(line.contains(" 400 "), "{what}: {line:?}");
        ensure!(closed, "{what}: the connection should close");
    }
    // Still serving.
    eq!(s.get("/api/modes")?.0, 200);
    Ok(())
}

fn stalled_client(c: &Ctx) -> R {
    // Every socket read has a 60 s timeout: a client that sends half a request and stops is let go.
    let s = c.server()?;
    let mut t = TcpStream::connect(("127.0.0.1", s.http_port))?;
    t.set_read_timeout(Some(Duration::from_secs(90)))?;
    t.write_all(b"POST /api/login HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n{")?;
    let t0 = std::time::Instant::now();
    let mut got = Vec::new();
    let _ = t.read_to_end(&mut got);
    let waited = t0.elapsed();
    ensure!(waited < Duration::from_secs(85), "the server held a stalled client {waited:?}");
    ensure!(waited > Duration::from_secs(50), "let go too soon ({waited:?}): the timeout is 60 s");
    eq!(s.get("/api/modes")?.0, 200);
    Ok(())
}

/// Every route's answer without the sign-in or key it needs.
fn route_auth(c: &Ctx) -> R {
    let s = c.server()?;
    let token = s.register("User_1")?;
    // Signing out without a session is fine: nothing to end.
    eq!(s.post("/api/logout", json!({}))?, (200, json!({"status": "signed out"})));
    for (method, path) in [("GET", "/api/me"), ("POST", "/api/password"),
                           ("POST", "/api/game-ticket"), ("POST", "/api/account/username"), ("GET", "/api/friends"),
                           ("POST", "/api/friends"), ("DELETE", "/api/friends/User_1"), ("GET", "/api/chat"),
                           ("POST", "/api/chat"), ("POST", "/api/live"), ("POST", "/api/discord/unlink"),
                           ("GET", "/api/auth/dev"), ("GET", "/api/staging"), ("POST", "/api/spectate/ack"),
                           ("GET", "/api/spectate/status"), ("GET", "/api/spectate/pending"), ("POST", "/api/reports"),
                           ("POST", "/api/desync"), ("POST", "/api/netstats"), ("GET", "/api/admin/me"),
                           ("GET", "/api/admin/overview")] {
        let body: &[u8] = if method == "POST" { b"{}" } else { b"" };
        let r = s.raw(method, path, &[("Content-Type", "application/json")], body)?;
        eq!(r.status, 401, "{method} {path} without a sign-in: {}", r.text());
    }
    for (method, path) in [("GET", "/api/server/verify?xuid=1&ip=127.0.0.1"), ("GET", "/api/server/name?xuid=1"),
                           ("POST", "/api/server/results"), ("POST", "/api/server/forfeit"),
                           ("POST", "/api/server/club-game"), ("POST", "/api/server/presence"),
                           ("POST", "/api/server/tunnel"), ("GET", "/api/server/telemetry"),
                           ("POST", "/api/server/telemetry")] {
        for key in [None, Some("wrong")] {
            let h: Vec<(&str, &str)> = key.iter().map(|k| ("X-Server-Key", *k)).collect();
            let body: &[u8] = if method == "POST" { b"{}" } else { b"" };
            let r = s.raw(method, path, &h, body)?;
            eq!(r.status, 403, "{method} {path} with key {key:?}: {}", r.text());
        }
    }
    // Admin routes for a signed-in player who isn't an admin (no --admins-file: nobody is).
    eq!(s.get_t("/api/admin/me", &token)?.0, 403);
    // Public routes, and the optional-token ones.
    for path in ["/api/modes", "/api/leaderboard", "/api/eashl", "/api/players", "/api/summary", "/api/status",
                 "/api/lobbies", "/api/online", "/api/release"] {
        eq!(s.get(path)?.0, 200, "{path}");
        eq!(s.get_t(path, "not-a-token")?.0, 200, "{path} with a bad token");
    }
    eq!(s.get("/api/modes")?.1, json!({"modes": ["versus", "ranked_versus"]}));
    // Unknown routes and methods: 404 {"error": "not found"}.
    // Methods the server has no handler for at all (PUT, PATCH): 501 from the HTTP layer.
    for method in ["PUT", "PATCH"] {
        eq!(s.raw(method, "/api/me", &[], b"")?.status, 501, "{method}");
    }
    for (method, path) in [("GET", "/api/no-such-route"), ("POST", "/api/no-such-route"), ("DELETE", "/api/me"),
                           ("GET", "/api/register"), ("GET", "/api/login"), ("POST", "/api/modes"),
                           ("DELETE", "/api/friends"), ("POST", "/api/queue"), ("GET", "/api/queue/anything"),
                           ("POST", "/api/matches/m1/result")] {
        let r = s.raw(method, path, &[("Authorization", &format!("Bearer {token}"))], b"")?;
        eq!((r.status, r.json()), (404, json!({"error": "not found"})), "{method} {path}");
    }
    Ok(())
}

/// Routes that exist only with their flags.
fn routes_off(c: &Ctx) -> R {
    let s = c.start(Opts::new().args(["--telemetry-dir", "off"]))?;
    let token = s.register("User_1")?;
    for (method, path, headers) in [
        ("POST", "/api/rink/42", vec![("X-Rink-Key", "YOUR_RINK_KEY_HERE")]),
        ("GET", "/api/rink/42/stream", vec![]),
        ("POST", "/api/ticklog/00000000-0000-4000-8000-000000000001?offset=0", vec![]),
        ("GET", "/api/discord/app", vec![]),
        ("POST", "/api/auth/main", vec![]),
        ("GET", "/nhl16_hm/2016/global/competition/list", vec![]),
        ("POST", "/api/server/telemetry", vec![("X-Server-Key", KEY)]),
        ("GET", "/api/server/telemetry", vec![("X-Server-Key", KEY)]),
    ] {
        let body: &[u8] = if method == "POST" { b"{}" } else { b"" };
        let r = s.raw(method, path, &headers, body)?;
        eq!(r.status, 404, "{method} {path} while off: {}", r.text());
    }
    let auth = format!("Bearer {token}");
    eq!(s.raw("POST", "/api/netstats", &[("Authorization", &auth)], b"{\"rtt_ms\": 50}")?.status, 404, "netstats off");
    // The interactions route is always there (the docs say "only when the in-process bot is on"):
    // with no Discord public key every request fails the signature check.
    eq!(s.raw("POST", "/api/discord/interactions", &[], b"{}")?.status, 401);
    // Discord sign-in off: 503.
    eq!(s.post("/api/discord/start", json!({"mode": "login"}))?.0, 503);
    if s.raw("GET", "/api/discord/app", &[], b"")?.status != 404 {
        fail!("/api/discord/app answered while Discord is off");
    }
    Ok(())
}

#[allow(dead_code)]
const _T: &str = T;
