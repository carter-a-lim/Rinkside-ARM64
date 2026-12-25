//! The database checks (phase 4.4, documentation/servers/blaze-rust-port.md section 6), against a
//! throwaway PostgreSQL (`pg.rs`): what one server writes, a server started afterwards on the same
//! database reads back. `persistence` takes two executables, so the same checks prove a database
//! made by C# opens in Rust and the reverse (`dbcompat`); `conformance --db` runs them with one.
//! Also: reports of real games to the reports tables and the result post (`game_reports`), and
//! Hockey Ultimate Team's login and starter pack (`hut`).

use std::path::Path;
use std::time::Duration;

use blaze_proto::tdf::{tag, Map, Struct, Value, Variable, T_INT, T_STRING, T_STRUCT};
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::client::{self, map_strings, Client};
use crate::conformance::Report;
use crate::fakematch::FakeMatch;
use crate::pg::Pg;
use crate::proto::*;

const S: Duration = Duration::from_secs(1);

// Blaze3RpcError values the checks look for.
const CLUBS_ERR_CLUB_NAME_IN_USE: u32 = 65798155;
const CLUBS_ERR_INVALID_CLUB_ID: u32 = 66125835;
const CARDHOUSE_ERR_NO_PLAYER_INFO: u32 = 67684;

/// The report variables' TDF ids (schema.json tdf_ids).
pub const REPORT: u32 = 2086059867;
const VERSUS_PLAYER: u32 = 3283259520;

pub const CLUB_NAME: &str = "Harness HC";
const U1: (&str, u64) = ("user_db1", 4001);
const U2: (&str, u64) = ("user_db2", 4002);
const U3: (&str, u64) = ("user_db3", 4003);

pub fn e<E: std::fmt::Display>(x: E) -> String {
    x.to_string()
}

pub fn sign(core: std::net::SocketAddr, (name, xuid): (&str, u64)) -> Result<(Client, Vec<(&'static str, client::Reply)>), String> {
    let (c, steps) = client::sign_in(core, name, xuid).map_err(e)?;
    match steps.iter().find(|(_, r)| r.error != 0) {
        Some((step, r)) => Err(format!("{name}: {step} answered {}", error_name(r.error))),
        None => Ok((c, steps)),
    }
}

pub fn start(exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch, extra: &[&str]) -> Result<Blaze, String> {
    Blaze::start(exe, dir, &Settings {
        redirector: false,
        match_server: Some(fake.addr),
        db: Some(pg.conn_string()),
        local_provider: None,
        extra: extra.iter().map(|s| s.to_string()).collect(),
    }).map_err(e)
}

pub fn var(tdf_id: u32, name: &str, s: Struct) -> Value {
    Value::Variable(Some(Box::new(Variable { tdf_id, tag: tag(name), value: Value::Struct(s) })))
}

pub fn int_map(items: Vec<(u64, Struct)>) -> Value {
    Value::Map(Map { key: T_INT, val: T_STRUCT, items: items.into_iter().map(|(k, v)| (Value::Int(k as i128), Value::Struct(v))).collect() })
}

fn str_map(items: &[(&str, &str)]) -> Value {
    Value::Map(Map { key: T_STRING, val: T_STRING, items: items.iter().map(|(k, v)| (Value::from(*k), Value::from(*v))).collect() })
}

/// One player's line: gamertag, score, side, Versus stats, and a private attribute map whose keys
/// become column names (one of them is not a plain name).
pub fn player_line(name: &str, score: i32, home: bool, shots: i32) -> Struct {
    Struct::new().with("GTAG", name).with("SCOR", score).with("HOME", home).with("TEAM", if home { 0 } else { 1 })
        .with("CPRT", var(VERSUS_PLAYER, "CPRT", Struct::new().with("SHTS", shots).with("HITS", 12)))
        .with("OPPR", Struct::new().with("PPAM", str_map(&[("good_key", "v"), ("bad key\"; DROP TABLE games; --", "x")])))
}

/// submitGameReport (component 28): one finished game's report with these player lines.
pub fn game_report(game: u128, game_type: &str, lines: Vec<(u64, Struct)>) -> Struct {
    let report = Struct::new()
        .with("GAMR", Struct::new().with("GTIM", 3600).with("TYPE", "harness").with("OVRT", 0))
        .with("PLYR", int_map(lines));
    Struct::new().with("FNSH", 1u8).with("RPRT", Struct::new()
        .with("GAME", var(REPORT, "GAME", report)).with("GRID", Value::Int(game as i128)).with("GTYP", game_type))
}

/// The legacy submitGameReport (component 12) with attribute names that are not plain names.
fn legacy_report(game: u64, player: u64) -> Struct {
    let attrs = str_map(&[("goals", "5"), ("avg", "1.5"), ("venue", "Garden"), ("ctid", "9"),
        ("Bad Name\"); DROP TABLE games_l; --", "1"), ("a b", "2")]);
    let player_attrs = str_map(&[("pts", "2"), ("UPPER", "7"), ("x\"y", "bad")]);
    Struct::new().with("ATRB", attrs).with("FNSH", true).with("GRID", game).with("GTYP", 1u32).with("PRCS", false)
        .with("RPRT", int_map(vec![(player, Struct::new().with("RPRT", player_attrs))]))
}

fn club_settings() -> Struct {
    Struct::new().with("CLDS", "harness club").with("CLRG", 1u32).with("HSPW", false).with("JONA", 2).with("LANG", "en")
        .with("NUQN", "HHC").with("PTNA", 2).with("PSWD", "").with("TMID", 5u32)
}

/// The club ids an extended-data update carries (UserSessionExtendedData.ULST, component 11).
fn session_clubs(n: &Struct) -> Vec<i64> {
    n.strukt("DATA").and_then(|d| d.list("ULST")).unwrap_or(&[]).iter()
        .filter_map(|v| match v { Value::ObjectId(o) if o.ty.component == 11 => Some(o.id), _ => None }).collect()
}

fn members(c: &mut Client, club: i128) -> Result<Vec<(String, i128)>, String> {
    let r = c.call("ClubsComponent.getMembers", &Struct::new().with("CLID", club)).map_err(e)?;
    if r.error != 0 {
        return Err(format!("getMembers: {}", error_name(r.error)));
    }
    Ok(r.body.list("CMLS").unwrap_or(&[]).iter().filter_map(|m| m.as_struct())
        .map(|m| (m.str("PERS").unwrap_or("").to_string(), m.int("CMTP").unwrap_or(-1))).collect())
}

/// Every column name of the reports tables, and those that are not plain names.
fn odd_columns(pg: &Pg) -> String {
    pg.sql("SELECT table_name || '.' || column_name FROM information_schema.columns WHERE table_schema = 'public' \
            AND column_name !~ '^[a-z0-9_]+$' ORDER BY 1").unwrap_or_else(|e| e)
}

/// The first server: user settings, clubs, a known user and reports (GameReportTrust Off, so a
/// report needs no game: the database side alone). Returns the club's id.
pub fn write_phase(report: &Report, label: &str, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch) -> Option<i128> {
    let mut club = None;
    let chk = |name: &str, ok: bool, detail: String| report.check(&format!("{label}{name}"), ok, detail);
    let srv = match start(exe, dir, pg, fake, &["GameReportTrust: Off"]) {
        Ok(s) => s,
        Err(err) => {
            chk("server with the database starts", false, err);
            return None;
        }
    };
    chk("server with the database starts", true, format!("{:.2} s", srv.startup.as_secs_f64()));
    report.section(&format!("{label}write"), || {
        let (mut u1, _) = sign(srv.core, U1)?;
        let (mut u2, _) = sign(srv.core, U2)?;
        let (u3, _) = sign(srv.core, U3)?;
        drop(u3); // user_db3 is known now, and offline

        // ---- user settings ----
        for (k, v) in [("hk_opt", "on"), ("skproglevel", "12"), ("FirstTimeFlag", "1")] {
            let r = u1.call("UtilComponent.userSettingsSave", &Struct::new().with("KEY", k).with("DATA", v)).map_err(e)?;
            if r.error != 0 {
                return Err(format!("userSettingsSave {k}: {}", error_name(r.error)));
            }
        }
        let r = u1.call("UtilComponent.userSettingsLoad", &Struct::new().with("KEY", "hk_opt")).map_err(e)?;
        chk("userSettingsLoad: the saved value", r.body.str("DATA") == Some("on"), format!("{:?}", r.body.str("DATA")));
        let rows = pg.sql(&format!("SELECT config_key || '=' || config_value FROM user_settings WHERE user_id = {} ORDER BY 1", U1.1)).map_err(e)?;
        chk("user_settings: the two rows (FirstTimeFlag is not stored)", rows == "hk_opt=on\nskproglevel=12", rows);

        // ---- clubs ----
        let r = u1.call("ClubsComponent.createClub", &Struct::new().with("CNAM", CLUB_NAME).with("CSET", club_settings())
            .with("CLTG", client::strings(&["harness"])).with("DMID", 1u32)).map_err(e)?;
        let id = r.body.int("CLID").unwrap_or(0);
        chk("createClub: a club id", r.error == 0 && id > 0, format!("{} {id}", error_name(r.error)));
        club = Some(id);
        let ext = u1.wait_note("UserSessions.UserSessionExtendedDataUpdate", 5 * S, |n| session_clubs(n).contains(&(id as i64)));
        chk("createClub: the owner's session carries the club", ext.is_some(), String::new());
        let r = u2.call("ClubsComponent.createClub", &Struct::new().with("CNAM", CLUB_NAME.to_lowercase()).with("CSET", club_settings())).map_err(e)?;
        chk("createClub with a taken name (any case): CLUBS_ERR_CLUB_NAME_IN_USE", r.error == CLUBS_ERR_CLUB_NAME_IN_USE, error_name(r.error));
        let r = u2.call("ClubsComponent.joinClub", &Struct::new().with("CLID", id + 1000)).map_err(e)?;
        chk("joinClub of a club that does not exist: CLUBS_ERR_INVALID_CLUB_ID", r.error == CLUBS_ERR_INVALID_CLUB_ID, error_name(r.error));
        let r = u2.call("ClubsComponent.joinClub", &Struct::new().with("CLID", id)).map_err(e)?;
        chk("joinClub", r.error == 0, error_name(r.error));
        let m = members(&mut u1, id)?;
        chk("getMembers: owner first, then the new member", m == [(U1.0.to_string(), 2), (U2.0.to_string(), 0)], format!("{m:?}"));
        let r = u2.call("ClubsComponent.getClubMembershipForUsers", &Struct::new().with("IDLT", client::ints(&[U1.1 as i128, U2.1 as i128, 999]))).map_err(e)?;
        chk("getClubMembershipForUsers: both members, nobody else", r.body.map("MMAP").map(|m| m.len()) == Some(2), format!("{:?}", r.body.map("MMAP").map(|m| m.len())));
        let r = u2.call("ClubsComponent.findClubs", &Struct::new().with("CNAM", "harness")).map_err(e)?;
        let found: Vec<String> = r.body.list("CLST").unwrap_or(&[]).iter().filter_map(|c| c.as_struct()?.str("NAME").map(String::from)).collect();
        chk("findClubs by part of the name", found == [CLUB_NAME] && r.body.int("CTCT") == Some(1), format!("{found:?}"));
        u2.notes.clear(); // the sign-in's updates carry no club either
        let r = u2.call("ClubsComponent.removeMember", &Struct::new().with("CLID", id).with("BLID", U2.1)).map_err(e)?;
        let m = members(&mut u1, id)?;
        chk("removeMember (leave): the member is gone", r.error == 0 && m.len() == 1, format!("{} {m:?}", error_name(r.error)));
        let ext = u2.wait_note("UserSessions.UserSessionExtendedDataUpdate", 5 * S, |n| n.strukt("DATA").is_some() && session_clubs(n).is_empty()
            && n.int("USID") == Some(U2.1 as i128));
        chk("removeMember (leave): the session's club is cleared", ext.is_some(), String::new());
        let (mut u3, _) = sign(srv.core, U3)?;
        let r = u3.call("ClubsComponent.joinClub", &Struct::new().with("CLID", id)).map_err(e)?;
        chk("joinClub (a second member, kept for the next server)", r.error == 0, error_name(r.error));
        drop(u3);
        let settings = pg.sql("SELECT settings FROM clubs").map_err(e)?;
        chk("clubs.settings: the settings as C#'s JSON (field names)", settings.contains("\"mTeamId\":5") && settings.contains("\"mHasPassword\":false"),
            settings.chars().take(160).collect::<String>());

        // ---- known users ----
        let k = pg.poll(&format!("SELECT name FROM known_users WHERE blaze_id = {}", U3.1), 5 * S, |r| r == U3.0);
        chk("known_users: a signed-in player is stored", k == U3.0, k);

        // ---- reports, the database side ----
        let r = u1.call("GameReportingComponent.submitGameReport", &game_report(777001, "gameType1", vec![
            (U1.1, player_line(U1.0, 3, true, 30)), (U2.1, player_line(U2.0, 1, false, 25))])).map_err(e)?;
        chk("submitGameReport (Versus): answered", r.error == 0, error_name(r.error));
        let n = u1.wait_note("GameReportingComponent.ResultNotification", 5 * S, |n| n.int("GRID") == Some(777001));
        chk("submitGameReport: ResultNotification to the reporter", n.is_some(), String::new());
        // The other player's copy disagrees on user_db1's line: the line from user_db1's own report stays.
        let r = u2.call("GameReportingComponent.submitGameReport", &game_report(777001, "gameType1", vec![
            (U1.1, player_line(U1.0, 0, true, 1)), (U2.1, player_line(U2.0, 2, false, 26))])).map_err(e)?;
        let g = pg.sql("SELECT gtyp || '|' || gtim || '|' || type FROM games WHERE game_id = 777001").map_err(e)?;
        chk("games: the game's row (type, game info columns)", r.error == 0 && g == "gameType1|3600|harness", g);
        let rows = pg.sql("SELECT user_id || '|' || gtag || '|' || scor || '|' || shts || '|' || good_key FROM reports_vs WHERE game_id = 777001 ORDER BY 1").map_err(e)?;
        chk("reports_vs: each line, a player's own report's copy kept", rows == "4001|user_db1|3|30|v\n4002|user_db2|2|26|v", rows);
        let big: u128 = 18_446_744_073_709_551_000;
        let r = u1.call("GameReportingComponent.submitGameReport", &game_report(big, "gameType3", vec![(U1.1, player_line(U1.0, 4, true, 9))])).map_err(e)?;
        let rows = pg.sql("SELECT game_id || '|' || user_id || '|' || scor FROM reports_otp ORDER BY 1").map_err(e)?;
        chk("reports_otp: an OTP line, a game id past i64", r.error == 0 && rows == format!("{big}|4001|4"), rows);
        let r = u1.call("GameReportingLegacyComponent.submitGameReport", &legacy_report(778001, U1.1)).map_err(e)?;
        chk("legacy submitGameReport: answered, ResultNotification", r.error == 0
            && u1.wait_note("GameReportingLegacyComponent.ResultNotification", 5 * S, |n| n.int("GRID") == Some(778001)).is_some(), error_name(r.error));
        let g = pg.sql("SELECT fnsh || '|' || gtyp || '|' || goals || '|' || avg || '|' || venue || '|' || ct_id FROM games_l WHERE game_id = 778001").map_err(e)?;
        chk("games_l: plain attribute names become typed columns (ctid as ct_id)", g == "true|1|5|1.5|Garden|9", g);
        let p = pg.sql("SELECT user_id || '|' || pts || '|' || upper FROM reports_l WHERE game_id = 778001").map_err(e)?;
        chk("reports_l: the player's attributes", p == "4001|2|7", p);
        let odd = odd_columns(pg);
        let tables = pg.sql("SELECT count(*) FROM information_schema.tables WHERE table_name IN ('games', 'games_l')").map_err(e)?;
        chk("column allow-list: no column from a name that is not plain, no table dropped", odd.is_empty() && tables == "2",
            format!("odd columns: {odd:?}, tables: {tables}"));

        // ---- Hockey Ultimate Team: a named club, a squad, a listed card ----
        crate::hutchecks::compat_write(&chk, &mut u1)?;
        Ok(())
    });
    drop(srv);
    club
}

/// A second server on the database the first left: everything is still there.
pub fn read_phase(report: &Report, label: &str, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch, club: i128) {
    let chk = |name: &str, ok: bool, detail: String| report.check(&format!("{label}{name}"), ok, detail);
    let srv = match start(exe, dir, pg, fake, &[]) {
        Ok(s) => s,
        Err(err) => {
            chk("server on the earlier database starts", false, err);
            return;
        }
    };
    chk("server on the earlier database starts", true, format!("{:.2} s", srv.startup.as_secs_f64()));
    report.section(&format!("{label}read"), || {
        let (mut u1, steps) = sign(srv.core, U1)?;
        let all = map_strings(&steps.iter().find(|(s, _)| *s == "userSettingsLoadAll").unwrap().1.body, "SMAP");
        chk("userSettingsLoadAll after a restart: the saved settings", all == [("hk_opt".into(), "on".into()), ("skproglevel".into(), "12".into())],
            format!("{all:?}"));
        let r = u1.call("UtilComponent.userSettingsLoad", &Struct::new().with("KEY", "skproglevel")).map_err(e)?;
        chk("userSettingsLoad after a restart: the stored pro level, not 17", r.body.str("DATA") == Some("12"), format!("{:?}", r.body.str("DATA")));
        let ext = u1.wait_note("UserSessions.UserSessionExtendedDataUpdate", 5 * S, |n| session_clubs(n).contains(&(club as i64)));
        chk("sign-in: the session carries the player's club", ext.is_some(), String::new());
        let r = u1.call("UserSessions.lookupUsers", &Struct::new().with("LTYP", 0u8)
            .with("ULST", client::structs(vec![Struct::new().with("ID", U3.1).with("NAME", "")]))).map_err(e)?;
        let names: Vec<String> = r.body.list("ULST").unwrap_or(&[]).iter()
            .filter_map(|u| u.as_struct()?.strukt("USER")?.str("NAME").map(String::from)).collect();
        chk("lookupUsers of an offline id after a restart: from known_users", names == [U3.0], format!("{names:?}"));
        let r = u1.call("ClubsComponent.getClubs", &Struct::new().with("CLID", client::ints(&[club]))).map_err(e)?;
        let c = r.body.list("CLST").and_then(|l| l.first()).and_then(|c| c.as_struct());
        chk("getClubs after a restart: name, settings, member count",
            c.and_then(|c| c.str("NAME")) == Some(CLUB_NAME) && c.and_then(|c| c.strukt("CLST")).and_then(|s| s.int("TMID")) == Some(5)
                && c.and_then(|c| c.strukt("CLIN")).and_then(|i| i.int("CIMC")) == Some(2),
            format!("{c:?}").chars().take(200).collect::<String>());
        let m = members(&mut u1, club)?;
        chk("getMembers after a restart", m == [(U1.0.to_string(), 2), (U3.0.to_string(), 0)], format!("{m:?}"));
        let r = u1.call("UtilComponent.userSettingsSave", &Struct::new().with("KEY", "hk_opt").with("DATA", "off")).map_err(e)?;
        let v = pg.sql(&format!("SELECT config_value FROM user_settings WHERE user_id = {} AND config_key = 'hk_opt'", U1.1)).map_err(e)?;
        chk("userSettingsSave over a stored value", r.error == 0 && v == "off", v);
        let (mut u2, _) = sign(srv.core, U2)?;
        crate::hutchecks::compat_read(&chk, &mut u1, &mut u2)?;
        Ok(())
    });
}

/// Write with `a`, read with `b`, on a fresh database; the schema must not change under `b`.
pub fn persistence(report: &Report, label: &str, a: &Path, b: &Path, out: &Path, pg: &Pg, fake: &FakeMatch) -> Json {
    if let Err(err) = pg.reset().and_then(|_| seed_hut(pg)) {
        report.check(&format!("{label}database reset"), false, err);
        return json!({});
    }
    let Some(club) = write_phase(report, label, a, &out.join("db-write"), pg, fake) else { return json!({}) };
    let before = pg.schema().unwrap_or_default();
    read_phase(report, label, b, &out.join("db-read"), pg, fake, club);
    let after = pg.schema().unwrap_or_default();
    let changed = diff(&before, &after);
    report.check(&format!("{label}the second server leaves the first one's schema unchanged"), changed.is_empty(), changed.join("; "));
    json!({"schema_changes_by_reader": changed})
}

/// Lines only in one of two dumps ("-" in `a`, "+" in `b`).
pub fn diff(a: &str, b: &str) -> Vec<String> {
    let set = |s: &str| s.lines().map(str::trim).filter(|l| !l.is_empty() && !l.starts_with("--")).map(String::from).collect::<std::collections::BTreeSet<_>>();
    let (x, y) = (set(a), set(b));
    x.difference(&y).map(|l| format!("-{l}")).chain(y.difference(&x).map(|l| format!("+{l}"))).collect()
}

/// Reports of games the server made (GameReportTrust Log, the default): a Versus match's two
/// reports to reports_vs and its result to the match server, an OTP lobby's to reports_otp.
pub fn game_reports(report: &Report, core: std::net::SocketAddr, fake: &FakeMatch, pg: &Pg) {
    report.section("db: Versus report", || {
        let (mut host, mut guest, gid) = crate::conformance::matched(core, "reported", 1400)?;
        let r = host.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
        if r.error != 0 {
            return Err(format!("advanceGameState: {}", error_name(r.error)));
        }
        let (h, g) = ((host.id as u64, host.name.clone()), (guest.id as u64, guest.name.clone()));
        for (c, own_home) in [(&mut host, true), (&mut guest, false)] {
            // Each game's report: its own line in full, the other player's as the game copies it.
            let lines = vec![(h.0, player_line(&h.1, 3, true, 20)), (g.0, player_line(&g.1, 2, false, 18))];
            let r = c.call("GameReportingComponent.submitGameReport", &game_report(gid as u128, "gameType1", lines)).map_err(e)?;
            if r.error != 0 {
                return Err(format!("submitGameReport ({}): {}", if own_home { "host" } else { "guest" }, error_name(r.error)));
            }
        }
        let res = fake.wait("/api/server/results", 15 * S, |c| c.body["host"] == h.1.as_str());
        report.check("Versus reports: the result posted to the match server", res.as_ref().is_some_and(|c|
            c.body["guest"] == g.1.as_str() && c.body["host_score"] == 3 && c.body["guest_score"] == 2
            && c.body["mode"].as_str().is_some_and(|m| m.ends_with("versus"))
            && c.headers.get("idempotency-key").is_some_and(|k| Some(k.as_str()) == c.body["match_id"].as_str())),
            format!("{:?}", res.map(|c| c.body)));
        let rows = pg.sql(&format!("SELECT user_id || '|' || scor FROM reports_vs WHERE game_id = {gid} ORDER BY 1")).map_err(e)?;
        let want = { let mut v = [format!("{}|3", h.0), format!("{}|2", g.0)]; v.sort(); v.join("\n") };
        report.check("Versus reports: both lines in reports_vs", rows == want, rows);
        let gt = pg.sql(&format!("SELECT gtyp FROM games WHERE game_id = {gid}")).map_err(e)?;
        report.check("Versus reports: the games row", gt == "gameType1", gt);
        Ok(())
    });
    report.section("db: OTP report", || {
        let (mut host, _) = sign(core, ("otp_host", 1450))?;
        let (mut mate, _) = sign(core, ("otp_mate", 1451))?;
        let r = host.call("GameManager.createGame", &client::create_game("3", 12)).map_err(e)?;
        let gid = r.body.int("GID").unwrap_or(-1);
        if r.error != 0 {
            return Err(format!("createGame: {}", error_name(r.error)));
        }
        let r = mate.call("GameManager.joinGame", &Struct::new().with("GID", gid).with("GVER", PROTOCOL).with("JMET", 1u8)
            .with("ATTR", client::str_map(&[]))).map_err(e)?;
        if r.error != 0 {
            return Err(format!("joinGame: {}", error_name(r.error)));
        }
        host.call("GameManager.advanceGameState", &Struct::new().with("GID", gid).with("GSTA", GAME_STATE_IN_GAME)).map_err(e)?;
        for c in [&mut host, &mut mate] {
            let lines = vec![(1450, player_line("otp_host", 2, true, 10)), (1451, player_line("otp_mate", 2, true, 11))];
            let r = c.call("GameReportingComponent.submitGameReport", &game_report(gid as u128, "gameType3", lines)).map_err(e)?;
            if r.error != 0 {
                return Err(format!("submitGameReport: {}", error_name(r.error)));
            }
        }
        let rows = pg.sql(&format!("SELECT user_id || '|' || shts FROM reports_otp WHERE game_id = {gid} ORDER BY 1")).map_err(e)?;
        report.check("OTP reports: both players' lines in reports_otp", rows == "1450|10\n1451|11", rows);
        Ok(())
    });
}

/// `hut_reset` at generation 2 and `hut_cards` (C#'s DDL), as a production database has them: a
/// server that makes the HUT schema finds the clubs reset already done. (`hut` starts on an empty
/// database instead: C# before 6f28f085 queried both before it made any table and left HUT off.)
pub fn seed_hut(pg: &Pg) -> Result<(), String> {
    pg.sql("CREATE TABLE hut_reset (generation INTEGER NOT NULL); INSERT INTO hut_reset VALUES (2); \
        CREATE TABLE hut_cards (card_id BIGSERIAL PRIMARY KEY, user_id BIGINT, attributes SMALLINT[] DEFAULT '{}', state_id SMALLINT, \
        db_id INTEGER, formation_id SMALLINT, free SMALLINT, career_remaining SMALLINT, injury_games SMALLINT, injury_type SMALLINT, \
        morale SMALLINT, owners SMALLINT, preferred_position_id SMALLINT, discard_price SMALLINT, rare_flag SMALLINT, rating SMALLINT, \
        salary_cap INTEGER, list_stats INTEGER[] DEFAULT '{}', sub_type SMALLINT, date_issued BIGINT, team_id INTEGER, \
        list_training_cards INTEGER[] DEFAULT '{}', uses_remaining SMALLINT, deck_type INTEGER DEFAULT 1)").map(|_| ())
}

/// Hockey Ultimate Team on a database that has never had its tables (a new install): login, no
/// club yet, name a club, open the starter pack.
pub fn hut(report: &Report, exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch) {
    if let Err(err) = pg.reset() {
        report.check("HUT: database reset", false, err);
        return;
    }
    let srv = match start(exe, dir, pg, fake, &[]) {
        Ok(s) => s,
        Err(err) => {
            report.check("HUT: server starts", false, err);
            return;
        }
    };
    report.section("HUT", || {
        report.check("HUT: on with a database that never had its tables", srv.log().contains("Hockey Ultimate Team on"),
            srv.log().lines().find(|l| l.contains("Hockey Ultimate Team off")).unwrap_or_default().to_string());
        let (mut c, _) = sign(srv.core, ("hut_user", 4101))?;
        let r = c.call("CardHouseComponent.login", &Struct::new().with("PERS", "hut_user")).map_err(e)?;
        report.check("HUT: CardHouse login before a club: answered, no club name", r.error == 0 && r.body.str("NAME").is_none_or(str::is_empty),
            format!("{} {:?}", error_name(r.error), r.body.str("NAME")));
        let r = c.call("CardHouseComponent.gamerGetInfo", &Struct::new()).map_err(e)?;
        report.check("HUT: gamerGetInfo before a club: CARDHOUSE_ERR_NO_PLAYER_INFO", r.error == CARDHOUSE_ERR_NO_PLAYER_INFO, error_name(r.error));
        let r = c.call("CardHouseComponent.gamerSetInfo", &Struct::new().with("INFO", Struct::new().with("NAME", "Harness HT").with("TMAB", "HHT"))).map_err(e)?;
        report.check("HUT: gamerSetInfo names the club", r.error == 0, error_name(r.error));
        let r = c.call("CardHouseComponent.createPack", &Struct::new().with("PTYP", 1u32)).map_err(e)?;
        let cards = r.body.list("CDAT").map(|l| l.len()).unwrap_or(0);
        report.check("HUT: createPack opens the starter pack", r.error == 0 && cards > 0, format!("{} {cards} cards", error_name(r.error)));
        let owned = pg.sql("SELECT count(*) FROM hut_cards WHERE user_id = 4101").map_err(e)?;
        report.check("HUT: the pack's cards are the player's in hut_cards", owned.parse::<usize>().is_ok_and(|n| n >= cards && n > 0), owned);
        let r = c.call("CardHouseComponent.createPack", &Struct::new().with("PTYP", 1u32)).map_err(e)?;
        report.check("HUT: a second starter pack is refused", r.error != 0, error_name(r.error));
        let r = c.call("CardHouseComponent.login", &Struct::new().with("PERS", "hut_user")).map_err(e)?;
        report.check("HUT: login names the club", r.body.str("NAME") == Some("Harness HT"), format!("{:?}", r.body.str("NAME")));
        let credits = crate::hutchecks::deck_credits(&mut c)?;
        report.check("HUT: a new club starts on 1000 credits (HutStartingCredits' default, ZamboniUltimateTeam's) and day 1 of the daily reward, 250", credits == 1250, credits.to_string());
        let me = c.id as i128;
        crate::eashl::hut_board(report, &mut c, me, "Harness HT");
        Ok(())
    });
}

/// `dbcompat`: the schema each server makes on an empty database, then a database made by one
/// opened by the other, both ways.
pub fn compat(a: &Path, b: &Path, out: &Path) -> Json {
    let report = Report::default();
    let started = std::time::Instant::now();
    let fake = FakeMatch::start().expect("fake match server");
    let pg = match Pg::start("compat") {
        Ok(p) => p,
        Err(err) => {
            report.check("PostgreSQL container starts", false, err);
            return crate::conformance::finish(report, started, json!({}));
        }
    };
    let mut schemas = Vec::new();
    for (i, exe) in [a, b].iter().enumerate() {
        let dump = pg.reset().and_then(|_| seed_hut(&pg)).and_then(|_| start(exe, &out.join(format!("schema-{i}")), &pg, &fake, &[]).map(drop)).and_then(|_| pg.schema());
        let dump = dump.unwrap_or_else(|err| format!("error: {err}"));
        let _ = std::fs::write(out.join(format!("schema-{i}.sql")), &dump);
        schemas.push(dump);
    }
    let d = diff(&schemas[0], &schemas[1]);
    report.check("an empty database gets the same schema from both", d.is_empty() && !schemas[0].starts_with("error"), d.join("; "));
    let ab = persistence(&report, "A->B: ", a, b, &out.join("a-to-b"), &pg, &fake);
    let ba = persistence(&report, "B->A: ", b, a, &out.join("b-to-a"), &pg, &fake);
    crate::conformance::finish(report, started, json!({"a": a.display().to_string(), "b": b.display().to_string(),
        "schema_diff": d, "a_to_b": ab, "b_to_a": ba}))
}
