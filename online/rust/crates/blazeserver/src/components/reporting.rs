//! GameReportingComponent (28) and GameReportingLegacyComponent (12): a game's report to the
//! database (db/reports.rs), a Versus result to the match server (state/results.rs) and the result
//! notification back. Who may report (GameReportTrust Log/Enforce): the game's own players, from
//! the rosters kept an hour (state/results.rs). An observer's report is neither stored nor counted.
//! Telemetry's "end" event notes each report; an EASHL game's reports go to state/club_games.rs
//! (the EASHL game note, club records, club-game posts) first.

use std::sync::Arc;

use blaze_proto::types::*;
use blaze_proto::{Message, Struct, Value};

use crate::db::fields::info;
use crate::db::reports::REPORT;
use crate::log::{log_info, log_warn};
use crate::net::dispatch::{Answer, Fail, ERR_AUTHENTICATION_REQUIRED};
use crate::net::Conn;
use crate::state::{results, Server};

const REPORTING: u16 = 28;
const REPORTING_LEGACY: u16 = 12;
const NOTIFY_RESULT: u16 = 114;

/// ReportTrust.IsParticipant: Some(true) the reporter played in the game, Some(false) not, None
/// the server does not know the game.
fn participant(_srv: &Server, game: u64, reporter: i64) -> Option<bool> {
    results::players(game).map(|p| p.contains(&reporter))
}

fn mode_name(game_type: &str) -> &str {
    match game_type {
        "gameType1" => "Versus",
        "gameType2" => "Shootout",
        "gameType3" => "Team Play",
        "gameType6" => "HUT",
        t => t,
    }
}

/// GameReportingComponent.FromParticipant.
fn from_participant(srv: &Server, game: u64, game_type: &str, reporter: i64) -> bool {
    let trust = srv.cfg.game_report_trust.as_str();
    if trust.eq_ignore_ascii_case("Off") {
        return true;
    }
    match participant(srv, game, reporter) {
        Some(true) => true,
        None => {
            log_info!("GameReportingComponent", "game {game}: report for a game the server does not know dropped");
            false
        }
        Some(false) => {
            let enforce = trust.eq_ignore_ascii_case("Enforce");
            log_info!("GameReportingComponent", "game {game} ({}): report from a player not in the game {}", mode_name(game_type),
                if enforce { "dropped" } else { "(Enforce would drop it)" });
            !enforce
        }
    }
}

/// A player who left and came back reports their earlier self as another player (observers::Earlier).
fn not_the_earlier_self(r: &mut GameReportingGameReport, p: &crate::state::Player) {
    let Some(var) = r.report.as_deref_mut().filter(|v| info().by_tdf_id(v.tdf_id) == Some(REPORT)) else { return };
    let earlier = crate::state::observers::Earlier::of(p).id(p.user.blaze_id);
    if let Value::Struct(report) = &mut var.value {
        for (t, v) in report.fields.iter_mut().filter(|(t, _)| *t == blaze_proto::tag("PLYR")) {
            let _ = t;
            if let Value::Map(m) = v {
                m.items.retain(|(k, _)| k.as_int() != Some(earlier as i128));
            }
        }
    }
}

/// The line of a player who came in during the match has a made-up id (the game's midjoin_report.cpp): it is the reporter's.
fn own_line(r: &mut GameReportingGameReport, reporter: i64) {
    const OWN: i128 = 1;
    let Some(var) = r.report.as_deref_mut().filter(|v| info().by_tdf_id(v.tdf_id) == Some(REPORT)) else { return };
    let Value::Struct(report) = &mut var.value else { return };
    for (_, v) in report.fields.iter_mut().filter(|(t, _)| *t == blaze_proto::tag("PLYR")) {
        if let Value::Map(m) = v {
            for (k, _) in m.items.iter_mut().filter(|(k, _)| k.as_int() == Some(OWN)) {
                *k = Value::Int(reporter as i128);
            }
        }
    }
}

/// Enforce: only the reporter's own line (every game reports every player's line).
fn own_line_only(r: &mut GameReportingGameReport, reporter: i64) {
    let Some(var) = r.report.as_deref_mut() else { return };
    if info().by_tdf_id(var.tdf_id) != Some(REPORT) {
        return;
    }
    let Value::Struct(report) = &mut var.value else { return };
    for (t, v) in report.fields.iter_mut() {
        if *t == blaze_proto::tag("PLYR") {
            if let Value::Map(m) = v {
                m.items.retain(|(k, _)| k.as_int() == Some(reporter as i128));
            }
        }
    }
}

pub async fn submit_game_report(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let mut req = SubmitGameReportRequest::from_struct(req)?;
    let p = srv.player_of(conn).ok_or(Fail::Code(ERR_AUTHENTICATION_REQUIRED))?;
    let reporter = p.user.account_id;
    let game = req.game_report.game_reporting_id;
    let game_type = req.game_report.game_type_name.clone().unwrap_or_default();
    // An observer gets a player's answer; its report is neither stored, forwarded nor counted. One who
    // came in during the match is its participant (midmatch_flow::joined).
    let watched = p.observer().is_some() && participant(srv, game, reporter) != Some(true);
    // Nor is a club practice's: it would count as an EASHL game (its Club Rules are on).
    let practice = srv.gm.lock().unwrap().games.get(&game).is_some_and(|g| g.is_practice());
    if practice {
        log_info!("GameReportingComponent", "game {game}: report of {} not counted: a practice", p.name);
    }
    if !watched && !practice && from_participant(srv, game, &game_type, reporter) {
        if p.observer().is_some() {
            own_line(&mut req.game_report, reporter);
        }
        // Noted before the report goes in: the EASHL stats count only these games.
        crate::state::club_games::note_report(srv, game, &req.game_report, reporter).await;
        not_the_earlier_self(&mut req.game_report, &p);
        if let Some(db) = &srv.db {
            if srv.cfg.game_report_trust.eq_ignore_ascii_case("Enforce") {
                own_line_only(&mut req.game_report, reporter);
            }
            let _one_at_a_time = db.report_lock.lock().await;
            if let Err(e) = db.insert_report(&req.game_report, reporter as u64).await {
                // C# answers ERR_SYSTEM; the report is lost there too. The game gets its result.
                log_warn!("GameReportingComponent", "game {game}: report not stored: {e}");
            }
        }
        let lines = req.game_report.report.as_deref().and_then(|v| match (&v.value, info().by_tdf_id(v.tdf_id)) {
            (Value::Struct(s), Some(REPORT)) => s.map("PLYR"),
            _ => None,
        });
        log_info!("GameReportingComponent", "game {game}: report of {} ({:?}) with {}", p.name, req.finished_status, line_list(lines));
        reported(srv, game, reporter, req.finished_status, lines);
        let finished = req.finished_status == GameReportPlayerFinishedStatus::GAMEREPORT_FINISHED_STATUS_FINISHED;
        results::add(srv, game, &game_type, finished, lines, reporter);
        crate::hut::seasons::note_report(srv, game, &game_type, lines, reporter);
    }
    conn.notify(REPORTING, NOTIFY_RESULT, &GameReportingResultNotification {
        blaze_error: 0, final_result: true, game_history_id: game, game_reporting_id: game, custom_data: None,
    }, true);
    Ok(Struct::new())
}

/// Whose lines a report has, and what each says: "Player1 home, Player2 away quit win".
fn line_list(lines: Option<&[(Value, Value)]>) -> String {
    let all: Vec<String> = lines.unwrap_or(&[]).iter().map(|(id, v)| {
        let Some(l) = v.as_struct() else { return format!("{id:?}") };
        let set = |tag: &str| l.int(tag).is_some_and(|n| n != 0);
        let mut one = format!("{} {}", l.str("NAME").filter(|n| !n.is_empty()).map(str::to_string)
            .unwrap_or_else(|| id.as_int().unwrap_or(0).to_string()), if set("HOME") { "home" } else { "away" });
        for (tag, word) in [("QUIT", " quit"), ("DISC", " disc"), ("WINS", " win"), ("LOSS", " loss")] {
            if set(tag) { one += word; }
        }
        one
    }).collect();
    if all.is_empty() { "no lines".into() } else { all.join(", ") }
}

/// TelemetryForwarder.Reported: the reporter's slot and side (its own line's HOME, the match
/// server's slot-to-team mapping), for a game the server still has.
fn reported(srv: &Server, game: u64, reporter: i64, status: GameReportPlayerFinishedStatus, lines: Option<&[(Value, Value)]>) {
    let slot = {
        let gm = srv.gm.lock().unwrap();
        let Some(g) = gm.games.get(&game) else { return };
        g.member_by_id(reporter).map(|m| m.entry.slot_id)
    };
    let side = lines.and_then(|l| l.iter().find(|(k, _)| k.as_int() == Some(reporter as i128)))
        .and_then(|(_, v)| v.as_struct()).map(|s| if s.int("HOME").is_some_and(|h| h != 0) { "home" } else { "away" });
    let status = match status {
        GameReportPlayerFinishedStatus::GAMEREPORT_FINISHED_STATUS_DEFAULT => "GAMEREPORT_FINISHED_STATUS_DEFAULT".to_string(),
        GameReportPlayerFinishedStatus::GAMEREPORT_FINISHED_STATUS_FINISHED => "GAMEREPORT_FINISHED_STATUS_FINISHED".into(),
        GameReportPlayerFinishedStatus::GAMEREPORT_FINISHED_STATUS_DNF => "GAMEREPORT_FINISHED_STATUS_DNF".into(),
        other => other.0.to_string(),
    };
    srv.telemetry.event(game, "end", slot, Some("report".into()), Some(serde_json::json!({"status": status, "team": side})));
}

pub async fn submit_legacy_game_report(srv: &Arc<Server>, conn: &Conn, req: &Struct) -> Answer {
    let mut req = GameReportingLegacyGameReport::from_struct(req)?;
    let p = srv.player_of(conn).ok_or(Fail::Code(ERR_AUTHENTICATION_REQUIRED))?;
    let (reporter, observer) = (p.user.account_id, p.observer().is_some());
    let game = req.game_reporting_id;
    let trust = srv.cfg.game_report_trust.as_str();
    let enforce = trust.eq_ignore_ascii_case("Enforce");
    let in_game = if trust.eq_ignore_ascii_case("Off") { Some(true) } else { participant(srv, game, reporter) };
    match in_game {
        None => log_info!("GameReportingLegacyComponent", "game {game} (legacy): report for a game the server does not know dropped"),
        Some(false) => log_info!("GameReportingLegacyComponent", "game {game} ({}, legacy): report from a player not in the game {}",
            mode_name(&format!("gameType{}", req.game_type_id)), if enforce { "dropped" } else { "(Enforce would drop it)" }),
        Some(true) => {}
    }
    if enforce {
        if let Some(m) = req.player_report_map.as_mut() {
            m.retain(|(id, _)| *id == reporter);
        }
    }
    if let (Some(db), Some(p), false) = (&srv.db, in_game, observer) {
        if p || !enforce {
            let _one_at_a_time = db.report_lock.lock().await;
            if let Err(e) = db.insert_legacy_report(&req, reporter).await {
                log_warn!("GameReportingLegacyComponent", "game {game}: report not stored: {e}");
            }
        }
    }
    conn.notify(REPORTING_LEGACY, NOTIFY_RESULT, &GameReportingLegacyResultNotification {
        blaze_error: 0, final_result: true, game_reporting_id: game,
    }, true);
    Ok(Struct::new())
}
