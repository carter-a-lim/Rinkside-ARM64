//! `leaders`: the weekly, monthly and all-time leaderboards end to end: this Blaze server on a throwaway
//! PostgreSQL and a real match server (`--match <rinkside-match>`) asking each other. EASHL reports are put on both sides of the
//! week's and the month's start (computed here, apart from the servers' SQL), then the boards are read as the game reads them
//! and as the website does, and the leaders' name tags as the game's menus and ice do.
//!
//! `--hold <s>` keeps the servers up afterwards, to look at the website with this data.
//!
//! What could fail: a game on the wrong side of a boundary (or a boundary in local time), a period's
//! board that is the all-time one, walkovers left out, one perfect game leading Save %, a zero leading a
//! board, a place in the tree the game's dropdowns ask for that has another board, a tag that isn't the
//! best place's, a leader who is offline missing from the menus' list, and an old Blaze (no /boards) taking the profile with it.

use std::path::Path;
use std::process::{Child, Command, Stdio};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use blaze_proto::tdf::Struct;
use serde_json::{json, Value as Json};

use crate::blaze::{Blaze, Settings};
use crate::conformance::Report;
use crate::dbchecks::{e, sign};
use crate::eashl::{board, club_tree, columns, leaf, main_tree, ok};
use crate::fakematch::FakeMatch;
use crate::pg::Pg;

const KEY: &str = "harness-observer-key";
const DAY: i64 = 86400;

struct Stop(Child);
impl Drop for Stop {
    fn drop(&mut self) {
        let _ = self.0.kill();
        let _ = self.0.wait();
    }
}

/// (this week's Monday, the 1st of this month), 00:00 UTC, in unix seconds.
fn starts(now: i64) -> (i64, i64) {
    let day = now.div_euclid(DAY);
    // Day of the month by walking the years and months from 1970.
    let (mut left, mut year) = (day, 1970);
    let leap = |y: i64| y % 4 == 0 && (y % 100 != 0 || y % 400 == 0);
    while left >= 365 + leap(year) as i64 {
        left -= 365 + leap(year) as i64;
        year += 1;
    }
    for n in [31, 28 + leap(year) as i64, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31] {
        if left < n {
            break;
        }
        left -= n;
    }
    // 1970-01-01 was a Thursday.
    ((day - (day + 3) % 7) * DAY, (day - left) * DAY)
}

fn get(url: &str) -> Result<Json, String> {
    ureq::get(url).timeout(Duration::from_secs(20)).call().map_err(e)?.into_json().map_err(e)
}

struct Game {
    player: usize,
    at: i64,
    goalie: bool,
    goals: i64,
    saves: i64, // of 100 shots
}

/// The boards with as many reports as the production server had on 2026-12-25 (585 players, 14,000 reports), made up: a
/// first count there took 10 to 14 s, past the API's 10 s, and no small database showed it. Most of it was PostgreSQL's JIT,
/// which a PostgreSQL built without LLVM (Windows' portable one) does not have: 2 s there. The answer is left in
/// `<out>/boards-full.json` (the same rows each run on the same day), to compare two builds.
fn full_size(report: &Report, pg: &Pg, blaze: &dyn Fn() -> Result<Blaze, String>, out: &Path) -> Result<(), String> {
    pg.sql("CREATE TABLE IF NOT EXISTS forfeit_players (game_id NUMERIC(20,0) NOT NULL, user_id NUMERIC(20,0) NOT NULL, won BOOLEAN NOT NULL, PRIMARY KEY (game_id, user_id));
        INSERT INTO known_users (blaze_id, xuid, name, seen) SELECT 20000 + n, 20000 + n, 'Player_' || n, 0 FROM generate_series(0, 584) n;
        CREATE FUNCTION pick(what TEXT, a BIGINT, b BIGINT, n INT) RETURNS INT LANGUAGE SQL IMMUTABLE AS
            $$ SELECT ((('x' || substr(md5(what || a || '.' || b), 1, 7))::bit(28)::int) % n)::int $$;
        INSERT INTO games (game_id, gtyp, created_at) SELECT 100000 + g, 'gameType5', date_trunc('day', timezone('utc', now())) - g * interval '30 minutes' FROM generate_series(1, 2400) g;
        INSERT INTO eashl_games (game_id, created) SELECT 100000 + g, 0 FROM generate_series(1, 2400) g;
        INSERT INTO reports_otp (game_id, user_id, created_at, post, swin, gwin, got, gendphase, quit, disc, sgls, sass, splu, shit, gsht, gsav, gso, gmin, sovr, spos, stem, ssta, govr, gpos, gtem, gsta)
            SELECT 100000 + g, u, date_trunc('day', timezone('utc', now())) - g * interval '30 minutes', CASE WHEN pick('null', g, i, 13) = 0 THEN NULL ELSE post END,
                CASE WHEN post <> 0 THEN won ELSE 0 END, CASE WHEN post = 0 THEN won ELSE 0 END, CASE WHEN post = 0 AND won = 0 THEN pick('ot', g, 0, 2) ELSE 0 END,
                CASE WHEN pick('end', g, 0, 20) = 0 THEN 1 ELSE 0 END, (pick('quit', g, i, 25) = 0)::int, (pick('disc', g, i, 30) = 0)::int,
                pick('goal', g, i, 4), pick('assist', g, i, 4), pick('plus', g, i, 7) - 3, pick('hit', g, i, 9), 30, 20 + pick('save', g, i, 11), (pick('save', g, i, 11) = 10)::int, 60,
                pick('r1', g, i, 101), pick('r2', g, i, 101), pick('r3', g, i, 101), pick('r4', g, i, 101), pick('r5', g, i, 101), pick('r6', g, i, 101), pick('r7', g, i, 101), pick('r8', g, i, 101)
            FROM (SELECT g, i, 20000 + (pick('who', g, 0, 585) * (1 + pick('who', g, 1, 3)) + i * 97) % 585 AS u, (ARRAY[0, 1, 3, 4, 5, 4])[1 + i % 6] AS post,
                ((pick('won', g, 0, 2) + i / 3) % 2) AS won FROM generate_series(1, 2400) g, generate_series(0, 5) i) x;
        INSERT INTO forfeit_players SELECT game_id, user_id, swin + gwin > 0 FROM reports_otp WHERE game_id > 100000 AND game_id % 250 = 0;
        INSERT INTO eashl_games (game_id, created) SELECT 110000 + n, 0 FROM generate_series(1, 56) n;
        INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, created_at, post)
            SELECT 110000 + n, 20000 + n * 7, 50, 25, date_trunc('day', timezone('utc', now())) - n * interval '9 hours', n % 5 FROM generate_series(1, 56) n;
        ALTER DATABASE rinkside SET log_min_duration_statement = 300;
        ANALYZE;")?;
    let blaze = blaze()?;
    let at = Instant::now();
    let answer = ureq::get(&format!("{}/boards", blaze.api)).set("X-Observer-Key", KEY).timeout(Duration::from_secs(60)).call();
    let took = at.elapsed().as_secs_f64();
    let text = answer.map_err(|x| format!("after {took:.1} s: {x}")).and_then(|r| r.into_string().map_err(e));
    if let Ok(t) = &text {
        std::fs::write(out.join("boards-full.json"), t).map_err(e)?;
    }
    let rows = text.as_ref().ok().and_then(|t| serde_json::from_str::<Json>(t).ok()).and_then(|v| v["boards"].as_array().map(|b| b.iter().filter(|b| b["rows"].as_array().map(Vec::len) == Some(50)).count()));
    std::fs::write(out.join("postgres-slow.log"), pg.log()).map_err(e)?;
    report.check("full size: every board's first count, all 21 of them", rows == Some(21), format!("{rows:?} full boards; {}", text.err().unwrap_or_default()));
    report.check("full size: the first count takes under 5 s (the API drops an answer after 10)", took < 5.0, format!("{took:.2} s"));
    println!("full size: the first count took {took:.2} s");
    Ok(())
}

pub fn run(exe: &Path, match_exe: &Path, out: &Path, hold: u64) -> Json {
    let report = Report::default();
    let started = Instant::now();
    report.section("leaderboards by period", || {
        let fake = FakeMatch::start().map_err(e)?;
        let pg = Pg::start("leaders")?;
        let extra = [format!("ObserverKey: {KEY}")];
        let blaze = |dir: &str| Blaze::start(exe, &out.join(dir), &Settings { redirector: false, match_server: Some(fake.addr), db: Some(pg.conn_string()),
            local_provider: None, extra: extra.to_vec() }).map_err(e);
        drop(blaze("tables")?); // makes the tables
        let now = SystemTime::now().duration_since(UNIX_EPOCH).map_err(e)?.as_secs() as i64;
        let (week, month) = starts(now);

        // Skaters, then goalies. A minute's margin on each side of the starts.
        let names = ["Old_Star", "Last_Week", "This_Monday", "Today_Two", "Last_Month", "The_First", "No_Goals", "One_Perfect", "Three_Good", "Three_Better"];
        let skater = |player, at, goals| Game { player, at, goalie: false, goals, saves: 0 };
        let goalie = |player, at, saves| Game { player, at, goalie: true, goals: 0, saves };
        let recent = now - 30;
        let mut games = vec![skater(0, now - 300 * DAY, 50), skater(1, week - 60, 9), skater(2, week + 1, 5), skater(3, recent, 4), skater(4, month - 60, 8),
            skater(5, month + 1, 7), skater(6, recent, 0), goalie(7, recent, 100)];
        for n in 0..3 {
            games.push(goalie(8, recent - n, 90));
            games.push(goalie(9, recent - n, 95));
        }
        let mut sql = String::from("DO $$ DECLARE c TEXT; BEGIN FOREACH c IN ARRAY string_to_array('post,swin,gwin,got,gendphase,quit,disc,sgls,sass,splu,shit,gsht,gsav,gso,gmin,sovr,spos,stem,ssta,govr,gpos,gtem,gsta', ',') LOOP
            EXECUTE format('ALTER TABLE reports_otp ADD COLUMN IF NOT EXISTS %I BIGINT', c); END LOOP; END $$;\n");
        for (i, name) in names.iter().chain(&["Walk_Over"]).enumerate() {
            sql += &format!("INSERT INTO known_users (blaze_id, xuid, name, seen) VALUES ({0}, {0}, '{name}', 0);\n", 9000 + i);
        }
        for (i, g) in games.iter().enumerate() {
            let id = 500 + i;
            sql += &format!("INSERT INTO games (game_id, gtyp, created_at) VALUES ({id}, 'gameType5', timezone('utc', to_timestamp({0})));
                INSERT INTO eashl_games (game_id, created) VALUES ({id}, 0);
                INSERT INTO reports_otp (game_id, user_id, created_at, post, swin, gwin, gendphase, sgls, sass, gsht, gsav, gso, gmin)
                    VALUES ({id}, {1}, timezone('utc', to_timestamp({0})), {2}, {3}, {4}, 0, {5}, 0, {6}, {7}, {8}, 60);\n",
                g.at, 9000 + g.player, if g.goalie { 0 } else { 4 }, !g.goalie as i32, g.goalie as i32, g.goals, if g.goalie { 100 } else { 0 }, g.saves, (g.saves == 100) as i32);
        }
        // Won today because every opponent left, and nothing else.
        sql += "INSERT INTO eashl_games (game_id, created) VALUES (900, 0);
            INSERT INTO eashl_walkovers (game_id, user_id, xp_game, xp_win, created_at, post) VALUES (900, 9010, 50, 25, timezone('utc', now()), 4);\n";
        pg.sql(&sql)?;

        // Independent of the servers' SQL: a skater's goals since `from`, those with a game, most first.
        let goals = |from: i64| {
            let mut v: Vec<(i64, &str)> = (0..7).filter(|p| games.iter().any(|g| g.player == *p && g.at >= from))
                .map(|p| (games.iter().filter(|g| g.player == p && g.at >= from).map(|g| g.goals).sum(), names[p])).collect();
            v.sort_by_key(|x| -x.0);
            v
        };
        let start = blaze;
        let blaze = start("blaze")?;
        let port = std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
        let udp = std::net::UdpSocket::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(e)?.port();
        let key = out.join("observer.key");
        std::fs::write(&key, KEY).map_err(e)?;
        let log = std::fs::File::create(out.join("match.log")).map_err(e)?;
        let _server = Stop(Command::new(match_exe).args(["--db", &out.join("match.db").to_string_lossy(), "--host", "127.0.0.1", "--http-port", &port.to_string(),
            "--tunnel-port", &udp.to_string(), "--server-key", "harness-key", "--test-tuning", "--blaze-api", &blaze.api, "--observer-key-file", &key.to_string_lossy()])
            .stdin(Stdio::null()).stdout(Stdio::null()).stderr(log).spawn().map_err(e)?);
        let site = format!("http://127.0.0.1:{port}");
        let deadline = Instant::now() + Duration::from_secs(15);
        while get(&format!("{site}/api/status")).is_err() {
            if Instant::now() > deadline {
                return Err("the match server did not start (match.log)".into());
            }
            std::thread::sleep(Duration::from_millis(100));
        }
        for name in ["Old_Star", "This_Monday", "Today_Two", "No_Goals"] {
            ureq::post(&format!("{site}/api/register")).send_json(json!({"username": name, "password": "leaders-check-1"})).map_err(e)?;
        }
        ureq::post(&format!("{site}/api/server/results")).set("X-Server-Key", "harness-key")
            .send_json(json!({"match_id": "lb1", "mode": "ranked_versus", "host": "Today_Two", "guest": "No_Goals", "host_score": 3, "guest_score": 1})).map_err(e)?;
        // Blaze's calls for the ranked boards reach the real match server.
        fake.state.lock().unwrap().forward = Some(site.clone());

        // As the game reads them.
        let (mut c, _) = sign(blaze.core, ("lb_reader", 7801))?;
        let t = club_tree(&mut c)?;
        for (i, (suffix, from)) in [("", 0), ("_month", month), ("_week", week)].into_iter().enumerate() {
            let when = ["all-time", "month", "week"][i];
            let name = leaf(&t, &[1, i, 1]);
            report.check(&format!("game, {when}: the Goals board's place in the dropdowns"), name == format!("ClubPlayerGoalsLB{suffix}"), &name);
            let got: Vec<(i64, String)> = board(&mut c, &name)?.into_iter().map(|r| (r.3.parse().unwrap_or(-1), r.1)).collect();
            // The walkover's player has a game in it, for a period (the all-time board lists who has a report).
            let got: Vec<_> = got.iter().filter(|r| r.1 != "Walk_Over").map(|r| (r.0, r.1.as_str())).collect();
            let want = goals(from);
            let sorted = |a: &[(i64, &str)]| { let mut a: Vec<(i64, String)> = a.iter().map(|x| (x.0, x.1.to_string())).collect(); a.sort(); a };
            report.check(&format!("game, {when}: goals count from its start, most first"), sorted(&got) == sorted(&want) && got.windows(2).all(|w| w[0].0 >= w[1].0),
                format!("{got:?} want {want:?}"));
            let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", name.as_str()))?;
            report.check(&format!("game, {when}: the board answers with its own name and size"), g.str("BNAM") == Some(name.as_str()) && g.int("LBSZ").unwrap_or(0) as usize >= want.len(),
                format!("{:?} {:?}", g.str("BNAM"), g.int("LBSZ")));
        }
        let wins = board(&mut c, "ClubPlayerWinsLB_week")?;
        report.check("game, week: a win by walkover counts", wins.iter().any(|r| r.1 == "Walk_Over" && r.3 == "1"), format!("{wins:?}"));
        let saves: Vec<String> = board(&mut c, "ClubGoalieSavesLB_week")?.into_iter().map(|r| r.1).collect();
        report.check("game, week: Save %: one perfect game is under three good ones", saves == ["Three_Better", "Three_Good", "One_Perfect"], format!("{saves:?}"));
        let t = main_tree(&mut c)?;
        report.check("game: Ranked Versus' boards by place", (0..3).map(|i| leaf(&t, &[0, i, 0])).collect::<Vec<_>>() == ["RinkSide_Elo", "RinkSide_Elo_month", "RinkSide_Elo_week"], format!("{t:?}"));
        let g = ok(&mut c, "StatsComponent.getLeaderboardGroup", Struct::new().with("NAME", "RinkSide_Elo_week"))?;
        let b = board(&mut c, "RinkSide_Elo_week")?;
        report.check("game, week: Ranked Versus by the rating gained, the cells in the player card's order", columns(&g).len() == 8 && b.len() == 2 && b[0].1 == "Today_Two"
            && b[0].4 == ["1", "Today_Two", "+16", "Unranked", "1016", "1", "0", "1"] && b[1].4[2] == "-16", format!("{b:?}"));

        // As the website reads them.
        for (period, from) in [("all", 0), ("month", month), ("week", week)] {
            let d = get(&format!("{site}/api/eashl/players?period={period}&board=ClubPlayerGoalsLB"))?;
            let rows = d["players"].as_array().cloned().unwrap_or_default();
            let first = goals(from)[0];
            report.check(&format!("website, {period}: the Goals board"), d["period"] == period && rows.first().is_some_and(|r| r["name"] == first.1 && r["goals"] == first.0)
                && d["boards"].as_array().map(Vec::len) == Some(7), d.to_string());
        }
        let d = get(&format!("{site}/api/eashl/players?period=week&board=ClubGoalieSavesLB"))?;
        report.check("website, week: Save % asks for 3 games: 2 leaders", d["min_games"] == 3 && d["leaders"] == 2 && d["players"][0]["save_pct"] == ".950", d.to_string());

        // The names' colours.
        let place = |p: &Json, board: &str, period: &str| p["leader"].as_array().and_then(|l| l.iter().find(|x| x["board"] == board && x["period"] == period).map(|x| x["place"].clone()));
        let p = get(&format!("{site}/api/players/Old_Star"))?;
        report.check("tag: the all-time goals leader has gold, with a glow", place(&p, "EASHL Goals", "all") == Some(json!(1)) && p["leader"][0]["place"] == 1
            && p["tag"] == json!({"color": 0xB87400, "glow": 0xFFC52E}), p.to_string());
        let p = get(&format!("{site}/api/players/Today_Two"))?;
        report.check("tag: this week's ranked leader too, though not placed yet", place(&p, "Ranked Versus", "week") == Some(json!(1)) && place(&p, "Ranked Versus", "all").is_none()
            && p["tag"]["glow"] == 0xFFC52E, p.to_string());
        let p = get(&format!("{site}/api/players/No_Goals"))?;
        report.check("tag: no goals and rating lost lead neither board", place(&p, "EASHL Goals", "week").is_none() && place(&p, "Ranked Versus", "week").is_none(), p.to_string());
        let o = get(&format!("{site}/api/online"))?;
        report.check("menus: the leaders' colours, online or not", o["leaders"]["Old_Star"]["glow"] == 0xFFC52E && o["leaders"]["Three_Better"]["glow"].is_i64(), o.to_string());
        let l = get(&format!("{site}/api/leaders"))?;
        report.check("website: /api/leaders has the best place of each", l["leaders"]["Old_Star"]["place"] == 1 && l["leaders"].as_object().map(|m| m.len()) == o["leaders"].as_object().map(|m| m.len()), l.to_string());
        let warned: Vec<String> = blaze.log().lines().filter(|l| l.contains("player boards:") || l.contains("match server players:")).map(String::from).collect();
        report.check("Blaze logged no failed board", warned.is_empty(), warned.join(" | "));
        full_size(&report, &pg, &|| start("full"), out)?;
        if hold > 0 {
            println!("holding {hold} s with the website at {site} (a file {} ends it)", out.join("stop").display());
            let end = Instant::now() + Duration::from_secs(hold);
            while Instant::now() < end && !out.join("stop").exists() {
                std::thread::sleep(Duration::from_millis(500));
            }
        }
        Ok(())
    });
    crate::conformance::finish(report, started, json!({}))
}
