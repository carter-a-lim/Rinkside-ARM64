//! `eashlstats`: every answer the EASHL stats query (blazeserver `eashl_stats::count_sql`) gives, over
//! many players: each stat group at each position, the player boards and the lobby card's line. Then the
//! memory PostgreSQL holds for each of the server's connections, which keep every query text they ran
//! parsed and planned: on 2026-12-23 one text of 1.3 MB took production's PostgreSQL out of memory.
//!
//! With `--blaze2 <exe>` a second build answers the same questions on the same database and every
//! difference is a failed check: for a change to the query that must change no number. `--data <file.sql>`
//! uses a `pg_dump` of the stats tables in place of the made-up games (`SEED`).
//! Each database is asked twice: as it is, and with columns and tables that come with later reports missing.

use std::collections::BTreeMap;
use std::path::Path;
use std::time::{Duration, Instant};

use blaze_proto::tdf::Struct;
use serde_json::{json, Value as Json};

use crate::conformance::Report;
use crate::dbchecks::{e, sign, start};
use crate::eashl::{ok, rows, stats};
use crate::fakematch::FakeMatch;
use crate::pg::Pg;

/// The most one connection may hold once it ran every text (a new one: about 1.3 MB). A quiet server asks them all
/// on one connection (blazeserver `Db::pick`): 10 MB, where 17 taken in turn held up to 7 each.
const MAX_CONNECTION_MB: f64 = 14.0;
const KEY: &str = "harness-observer-key";
const CLIENTS: usize = 8;
/// Ids a stats request; the server answers them one after another.
const CHUNK: usize = 8;
const GROUPS: [&str; 5] = ["StatPerformanceTracker", "StatPerformanceTrackerRankedOTP", "StatClubRulesPlayer", "ClubMemberStats", "StatClubRulesPlayerPrev"];
/// The game's positions, and 2, which is none.
const POSITIONS: [i128; 7] = [0, 1, 2, 3, 4, 5, 9];
const BOARDS: [&str; 7] = ["ClubPlayerPointsLB", "ClubPlayerGoalsLB", "ClubPlayerAssistsLB", "ClubPlayerWinsLB", "ClubGoalieWinsLB", "ClubGoalieSavesLB", "ClubGoalieShutoutsLB"];

/// 60 players in 600 games of six: wins, overtime, quits, games never finished, reports without a
/// position, ranked and unranked, EASHL and not, forfeits, substitutes, walkovers (one of them reported).
pub const SEED: &str = "SELECT setseed(0.5);
ALTER TABLE games ADD COLUMN IF NOT EXISTS rank BOOLEAN, ADD COLUMN IF NOT EXISTS ovrt BIGINT, ADD COLUMN IF NOT EXISTS shoo BIGINT;
DO $$ DECLARE c TEXT; BEGIN
  FOREACH c IN ARRAY string_to_array('post,swin,gwin,got,gendphase,quit,disc,sgls,sass,sgwg,sppg,sshg,splu,spim,soff,sfgt,sftw,sfot,sfow,shit,sbs,ssht,sdkm,sdek,sgva,stak,sscc,sscg,gsht,gsav,gso,gsop,gmin,gdsv,gbsh,gbsv,gpns,gpsv,sovr,spos,stem,ssta,govr,gpos,gtem,gsta', ',') LOOP
    EXECUTE format('ALTER TABLE reports_otp ADD COLUMN IF NOT EXISTS %I BIGINT', c);
  END LOOP; END $$;
INSERT INTO games (game_id, gtyp, created_at, rank, ovrt, shoo) SELECT g, 'gameType5', TIMESTAMP '2026-12-01' + g * INTERVAL '50 minutes',
  CASE WHEN random() < 0.1 THEN NULL ELSE random() < 0.3 END, (random() < 0.2)::int, (random() < 0.1)::int FROM generate_series(1, 600) g;
INSERT INTO eashl_games (game_id, created) SELECT g, 0 FROM generate_series(1, 640) g WHERE random() < 0.8;
INSERT INTO reports_otp (game_id, user_id, created_at, post, swin, gwin, got, gendphase, quit, disc)
  SELECT g, 1000 + (g * 7 + k * 11) % 60, TIMESTAMP '2026-12-01' + g * INTERVAL '50 minutes' + k * INTERVAL '1 second',
    CASE WHEN random() < 0.03 THEN NULL ELSE (ARRAY[0, 1, 3, 4, 5, 2])[CASE WHEN random() < 0.02 THEN 6 ELSE 1 + k % 5 END] END,
    CASE WHEN random() < 0.05 THEN NULL ELSE ((g + k) % 2 = 0 AND k % 5 <> 0)::int END, ((g + k) % 2 = 0 AND k % 5 = 0)::int,
    (random() < 0.1)::int, CASE WHEN g % 17 = 0 THEN 1 + 2 * (k % 2) WHEN random() < 0.1 THEN NULL ELSE 0 END, (random() < 0.05)::int, (random() < 0.03)::int
  FROM generate_series(1, 600) g, generate_series(0, 5) k;
DO $$ DECLARE c TEXT; BEGIN
  FOREACH c IN ARRAY string_to_array('sgls,sass,sgwg,sppg,sshg,splu,spim,soff,sfgt,sftw,sfot,sfow,shit,sbs,ssht,sdkm,sdek,sgva,stak,sscc,sscg,gsht,gsav,gso,gsop,gmin,gdsv,gbsh,gbsv,gpns,gpsv,sovr,spos,stem,ssta,govr,gpos,gtem,gsta', ',') LOOP
    EXECUTE format('UPDATE reports_otp SET %I = CASE WHEN random() < 0.05 THEN NULL ELSE floor(random() * %s) - 1 END', c, CASE WHEN c ~ '(ovr|pos|tem|sta)$' THEN 110 ELSE 9 END);
  END LOOP; END $$;
CREATE TABLE IF NOT EXISTS forfeit_players (game_id NUMERIC(20,0) NOT NULL, user_id NUMERIC(20,0) NOT NULL, won BOOLEAN NOT NULL, PRIMARY KEY (game_id, user_id));
INSERT INTO forfeit_players SELECT game_id, user_id, user_id % 2 = 0 FROM reports_otp WHERE game_id % 23 = 0;
INSERT INTO eashl_outcomes SELECT game_id, user_id, 1 + (random() < 0.5)::int FROM reports_otp WHERE random() < 0.05;
INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, created_at, post) SELECT g, 1000 + g % 60, 50, 25, TIMESTAMP '2026-12-01' + g * INTERVAL '45 minutes',
  CASE WHEN random() < 0.1 THEN NULL ELSE (ARRAY[0, 1, 3, 4, 5])[1 + g % 5] END FROM generate_series(601, 640) g;
INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, created_at, post) SELECT game_id, user_id, 50, 25, created_at, 4 FROM reports_otp WHERE game_id % 41 = 0 ON CONFLICT DO NOTHING;
ANALYZE;";

/// A database whose reports came before these columns and tables.
const OLDER: &str = "ALTER TABLE reports_otp DROP COLUMN IF EXISTS gendphase, DROP COLUMN IF EXISTS disc, DROP COLUMN IF EXISTS shit, DROP COLUMN IF EXISTS gsop, DROP COLUMN IF EXISTS govr;
ALTER TABLE games DROP COLUMN IF EXISTS rank, DROP COLUMN IF EXISTS shoo; DROP TABLE IF EXISTS forfeit_players; ANALYZE;";

type Answers = BTreeMap<String, String>;

struct Asked {
    answers: Answers,
    /// The largest connection and all of them together, MB; how many.
    memory: (f64, f64, usize),
    seconds: BTreeMap<&'static str, f64>,
}

/// What PostgreSQL holds for each connection of the server, from its log.
pub fn memory(pg: &Pg) -> Result<Vec<f64>, String> {
    let before = pg.log().len();
    let n: usize = pg.sql("SELECT count(pg_log_backend_memory_contexts(pid)) FROM pg_stat_activity WHERE datname = current_database() AND pid <> pg_backend_pid()")?.parse().map_err(e)?;
    let deadline = Instant::now() + Duration::from_secs(10);
    loop {
        let log = pg.log();
        let v: Vec<f64> = log[before.min(log.len())..].lines().filter_map(|l| l.split_once("Grand total: ")).filter_map(|(_, t)| t.split(' ').next()?.parse::<f64>().ok())
            .map(|b| b / 1048576.0).collect();
        if v.len() >= n {
            return Ok(v);
        }
        if Instant::now() > deadline {
            return Err(format!("{} of {n} connections logged their memory", v.len()));
        }
        std::thread::sleep(Duration::from_millis(200));
    }
}

fn ask(exe: &Path, dir: &Path, pg: &Pg, fake: &FakeMatch, ids: &[i128]) -> Result<Asked, String> {
    let blaze = start(exe, dir, pg, fake, &[&format!("ObserverKey: {KEY}"), "EashlLevelSince: 2026-12-05"])?;
    let mut answers = Answers::new();
    let mut seconds = BTreeMap::new();
    let at = Instant::now();
    let parts: Vec<Result<Answers, String>> = std::thread::scope(|s| {
        let tasks: Vec<_> = (0..CLIENTS).map(|n| {
            let mine: Vec<i128> = ids.iter().copied().skip(n).step_by(CLIENTS).collect();
            let core = blaze.core;
            s.spawn(move || {
                let (mut c, _) = sign(core, (&format!("statsasker{n}"), 7700 + n as u64))?;
                let mut a = Answers::new();
                for part in mine.chunks(CHUNK) {
                    for g in GROUPS {
                        for pos in POSITIONS {
                            for (id, v) in stats(&mut c, g, part, &[("pos", pos)])?.1 {
                                a.insert(format!("{g} pos {pos} of {id}"), v.join(","));
                            }
                        }
                    }
                    let r = ok(&mut c, "StatsComponent.getFilteredLeaderboard", Struct::new().with("NAME", "ClubInviteLB").with("IDLS", crate::client::ints(part)))?;
                    a.extend(rows(&r).into_iter().map(|r| (format!("career of {}", r.0), format!("{} {:?}", r.3, r.4))));
                }
                Ok(a)
            })
        }).collect();
        tasks.into_iter().map(|t| t.join().unwrap_or_else(|_| Err("a client panicked".into()))).collect()
    });
    for p in parts {
        answers.extend(p?);
    }
    seconds.insert("groups", at.elapsed().as_secs_f64());

    let at = Instant::now();
    for id in ids {
        let r = ureq::get(&format!("{}/players/p{id}/otp", blaze.api)).set("X-Observer-Key", KEY).timeout(Duration::from_secs(30)).call().map_err(e)?;
        answers.insert(format!("lobby card of {id}"), r.into_string().map_err(e)?);
    }
    seconds.insert("cards", at.elapsed().as_secs_f64());

    let at = Instant::now();
    let (mut c, _) = sign(blaze.core, ("statsboards", 7799))?;
    for b in BOARDS {
        let r = ok(&mut c, "StatsComponent.getLeaderboard", Struct::new().with("NAME", b).with("STRT", 0).with("COUN", 100000))?;
        for r in rows(&r) {
            answers.insert(format!("{b} row {}", r.2), format!("{r:?}"));
        }
    }
    seconds.insert("boards", at.elapsed().as_secs_f64());
    let warned: Vec<String> = blaze.log().lines().filter(|l| l.contains("EASHL: stats") || l.contains("player boards:") || l.contains("otp line for")).take(3).map(String::from).collect();
    if !warned.is_empty() {
        return Err(format!("the server logged {}", warned.join(" | ")));
    }
    let m = memory(pg)?;
    Ok(Asked { answers, memory: (m.iter().copied().fold(0.0, f64::max), m.iter().sum(), m.len()), seconds })
}

pub fn run(exe: &Path, other: Option<&Path>, data: Option<&Path>, out: &Path) -> Json {
    let report = Report::default();
    let started = Instant::now();
    let mut measured = Vec::new();
    report.section("EASHL stats query", || {
        let fake = FakeMatch::start().map_err(e)?;
        let pg = Pg::start("statsq")?;
        if let Some(f) = data {
            pg.file(f)?;
        }
        drop(start(exe, &out.join("tables"), &pg, &fake, &[])?);
        if data.is_none() {
            pg.sql(SEED)?;
        }
        pg.sql("INSERT INTO known_users (blaze_id, xuid, name, seen) SELECT DISTINCT user_id::bigint, user_id::bigint, 'p' || user_id, 0 FROM reports_otp ON CONFLICT DO NOTHING")?;
        let ids: Vec<i128> = pg.sql("SELECT DISTINCT user_id FROM reports_otp ORDER BY 1")?.lines().filter_map(|l| l.parse().ok()).collect();
        for shape in ["all columns", "older reports"] {
            if shape == "older reports" {
                pg.sql(OLDER)?;
            }
            let a = ask(exe, &out.join(format!("a-{}", &shape[..3])), &pg, &fake, &ids)?;
            let counted = a.answers.iter().filter(|(k, v)| k.starts_with("career of") && !v.starts_with("0 ")).count();
            report.check(&format!("{shape}: every question answered"), a.answers.len() > ids.len() * 37 && counted > ids.len() / 2,
                format!("{} answers over {} players, {counted} with points; {:?} s", a.answers.len(), ids.len(), a.seconds));
            report.check(&format!("{shape}: no connection holds over {MAX_CONNECTION_MB} MB after every query"), a.memory.0 <= MAX_CONNECTION_MB,
                format!("largest {:.1} MB, {:.1} MB over {} connections", a.memory.0, a.memory.1, a.memory.2));
            let mut m = json!({"shape": shape, "answers": a.answers.len(), "players": ids.len(), "a": {"largest_mb": a.memory.0, "total_mb": a.memory.1, "connections": a.memory.2, "seconds": a.seconds}});
            if let Some(other) = other {
                let b = ask(other, &out.join(format!("b-{}", &shape[..3])), &pg, &fake, &ids)?;
                m["b"] = json!({"largest_mb": b.memory.0, "total_mb": b.memory.1, "connections": b.memory.2, "seconds": b.seconds});
                println!("     --blaze2: largest {:.1} MB, {:.1} MB over {} connections; {:?} s", b.memory.0, b.memory.1, b.memory.2, b.seconds);
                let d: Vec<String> = a.answers.keys().chain(b.answers.keys().filter(|k| !a.answers.contains_key(*k))).filter(|k| a.answers.get(*k) != b.answers.get(*k))
                    .map(|k| format!("{k}: {:?} / {:?}", a.answers.get(k), b.answers.get(k))).collect();
                let _ = std::fs::write(out.join(format!("differences-{}.txt", &shape[..3])), d.join("\n"));
                report.check(&format!("{shape}: both builds give the same answers"), d.is_empty(), format!("{} of {} differ {}", d.len(), a.answers.len(), d.iter().take(2).cloned().collect::<Vec<_>>().join("; ")));
            }
            measured.push(m);
        }
        Ok(())
    });
    crate::conformance::finish(report, started, json!({"measured": measured}))
}
