//! GM Connected's league service (/nhl16_hm/2016/...), through the match server started with
//! --gmc-template. A player is known by the game ticket (X-RinkSide-Ticket) as the XUID of the
//! account's name; X-Forwarded-For and X-RinkSide-Conn (trusted from loopback) give ticketless
//! requests their address and connection. The league database (gmconnected.db next to the match
//! server's) is read while the server runs and written only while it is stopped: it is an on-disk
//! format both implementations share.

use crate::check::{Check, Ctx};
use crate::server::Server;
use crate::udp::{name_at, u16_at, u32_at, u64_at, Game};
use crate::util::{xuid_for, Fail, R};
use crate::{ensure, eq};
use rusqlite::Connection;
use serde_json::{json, Value};
use std::cell::Cell;
use std::io::Write;
use std::time::{Duration, Instant};

const G: &str = "test_gmconnected.GmConnectedTest.";

macro_rules! t {
    ($($name:literal),+) => { &[$(concat!("test_gmconnected.GmConnectedTest.", $name)),+] };
}

pub fn checks() -> Vec<Check> {
    let _ = G;
    vec![
        Check { name: "gmc.tickets_and_connections", run: tickets_and_connections,
                covers: &["test_gmconnected.MatchServerLeagueTest.test_league_requests_need_a_game_ticket",
                          "test_gmconnected.GmConnectedTest.test_ticketless_request_is_its_connections_player",
                          "test_gmconnected.GmConnectedTest.test_ticketless_request_without_a_connection_is_nobody"] },
        Check { name: "gmc.bodies_inflate_and_caps", run: bodies, covers: t!("test_body_is_inflated_only_for_a_player_and_within_the_cap") },
        Check { name: "gmc.years_teams_and_rosters", run: years_teams_rosters,
                covers: t!("test_years_as_the_game_reads_them", "test_teams_without_rosters_and_rosters_apart") },
        Check { name: "gmc.players", run: players,
                covers: t!("test_players_by_organisation_in_pages", "test_player_updates_merge",
                           "test_writes_keep_the_parsed_records", "test_upcoming_free_agents") },
        Check { name: "gmc.contract_year", run: contract_year, covers: &[] },
        Check { name: "gmc.advance_filters", run: advance_filters, covers: &[] },
        Check { name: "gmc.schedule", run: schedule, covers: t!("test_schedule") },
        Check { name: "gmc.records_mail_and_news", run: records_mail_news,
                covers: t!("test_records_are_the_leagues", "test_mail_ids_and_deleting_one", "test_posted_news_gets_id_sender_and_time") },
        Check { name: "gmc.advance_and_snapshots", run: advance,
                covers: t!("test_advance_keeps_the_games_period_and_restore_undoes_it", "test_advance_snapshots_go_once_they_cannot_be_needed") },
        Check { name: "gmc.ahl_rights", run: ahl_rights, covers: t!("test_ahl_rights") },
        Check { name: "gmc.free_agents", run: free_agents, covers: t!("test_free_agents", "test_free_agents_position_and_status") },
        Check { name: "gmc.released_free_agents", run: released_free_agents, covers: t!("test_released_players_become_free_agents") },
        Check { name: "gmc.cpu_trade", run: cpu_trade, covers: t!("test_cpu_trade_goes_through_at_the_next_advance") },
        Check { name: "gmc.trade_mailbox", run: trade_mailbox, covers: t!("test_trade_reaches_the_recipients_mailbox") },
        Check { name: "gmc.waiver_mail", run: waiver_mail, covers: t!("test_waiver_reaches_a_mailbox") },
        Check { name: "gmc.build_your_ai", run: build_your_ai, covers: t!("test_build_your_ai_strategy") },
        Check { name: "gmc.many_leagues", run: many_leagues, covers: t!("test_only_a_few_leagues_stay_parsed") },
        Check { name: "gmc.idle_leagues_leave_memory", run: idle_leagues, covers: &[] },
        Check { name: "gmc.box_scores", run: box_scores,
                covers: t!("test_box_scores_feed_the_stats", "test_a_played_game_counts_once", "test_traded_player_has_one_single_stats_line") },
        Check { name: "gmc.results", run: results, covers: &[] },
        Check { name: "gmc.members_and_roles", run: members, covers: t!("test_join_and_roles") },
        Check { name: "gmc.invites", run: invites, covers: t!("test_invited_friend_joins_a_league_that_takes_requests") },
        Check { name: "gmc.tunnel_never_waits_for_a_league_request", run: never_waits,
                covers: t!("test_tunnel_calls_never_wait_for_a_league_request") },
        Check { name: "gmc.thirty_two_teams", run: thirty_two,
                covers: &["test_gmconnected.ThirtyTwoTeamTest.test_old_games_are_kept_out_of_32_team_leagues",
                          "test_gmconnected.ThirtyTwoTeamTest.test_leagues_of_30_teams_start_again_with_32"] },
        Check { name: "gmc.draft_priority", run: draft_priority, covers: &[] },
        Check { name: "gmc.draft_32", run: draft_32, covers: &[] },
        Check { name: "gmc.entry_draft", run: entry_draft,
                covers: &["test_gmconnected.EntryDraftTest.test_draft",
                          "test_gmconnected.DraftOrderTest.test_standings_order_without_the_games_order",
                          "test_gmconnected.NewPlayersTest.test_new_players_get_ids"] },
        Check { name: "gmc.served_rosters_and_players", run: served,
                covers: &["test_gmconnected.ServedRosterTest.test_slots_off_the_team_get_a_dressed_player",
                          "test_gmconnected.ServedRosterTest.test_the_regular_lines_are_dressed_when_the_count_is_wrong",
                          "test_gmconnected.ServedRosterTest.test_player_zero_is_an_empty_slot_on_his_own_team",
                          "test_gmconnected.ServedPlayerTest.test_ratings_fill_the_first_set_and_traits_are_flags"] },
        Check { name: "gmc.contracts_repaired", run: contracts, covers: &[] },
        Check { name: "gmc.salary_cap_repaired", run: salary_cap, covers: &[] },
        Check { name: "gmc.unlisted_players_sent_down", run: unlisted_players, covers: &[] },
        Check { name: "gmc.shared_team", run: shared_team, covers: &[] },
        Check { name: "gmc.veteran_rookies_cleared", run: veteran_rookies, covers: &[] },
        Check { name: "gmc.old_join_requests_mailed", run: old_join_requests, covers: &[] },
        Check { name: "gmc.cpu_games_setting", run: cpu_setting, covers: &[] },
        Check { name: "gmc.routes", run: routes, covers: &[] },
        Check { name: "gmc.who_may_write", run: who_may_write, covers: &[] },
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[
    ("test_gmconnected.DraftOrderTest.test_draft", "an empty override of EntryDraftTest.test_draft (the parent's, run there)"),
    ("test_gmconnected.NewPlayersTest.test_draft", "an empty override of EntryDraftTest.test_draft (the parent's, run there)"),
    ("test_gmconnected.StoreLockTest.test_error_in_body_rolls_back_and_releases",
     "the store's lock and transaction internals; a failing league request can't be caused from outside"),
    ("test_gmconnected.StoreLockTest.test_failed_commit_releases",
     "needs a failing SQLite COMMIT patched into the store; not reachable from outside"),
    ("test_gmconnected.MemoryTest.test_release_memory_is_safe_anywhere", "calls the malloc_trim wrapper directly"),
    ("test_gmconnected.MemoryTest.test_idle_template_is_dropped_and_its_team_count_kept",
     "when the parsed template is dropped from memory (TEMPLATE_IDLE_SECONDS) has no outside effect"),
    ("test_gmconnected.MemoryTest.test_template_in_use_is_kept", "the parsed template's lifetime in memory has no outside effect"),
    ("test_gmconnected.MemoryTest.test_evicting_a_league_hands_memory_back",
     "the parsed-league cache's eviction and malloc_trim calls have no outside effect (gmc.many_leagues checks answers stay right)"),
    ("test_gmconnected.MemoryTest.test_big_league_requests_hand_memory_back",
     "the malloc_trim call after a big request has no reliable outside effect (gmc.bodies_inflate_and_caps checks such a request is answered)"),
];

// ---------------------------------------------------------------------------------------------
// The test template (test_gmconnected.template) and helpers
// ---------------------------------------------------------------------------------------------

fn player(pid: i64, team: i64, org: i64, pos: i64, contract: i64, status: i64) -> Value {
    let mut rec = json!({"bio": {"playerId": pid, "teamID": team, "proTeamID": org, "position": pos, "firstname": "P",
        "lastname": format!("N{pid}"), "birthYear": 1990, "contCurrVal": contract, "contCurr2Way": 0, "contStatus": status}});
    if pos == 4 {
        rec["attributesGoalie"] = json!({"g_overall": 40});
    } else {
        rec["attributesSkater"] = json!({"p_overall": 40});
    }
    rec
}

/// Two NHL teams with an AHL affiliate each, five free agents.
pub(crate) fn template() -> Value {
    let teams: Vec<Value> = (0..4).map(|t: i64| {
        let mut ids = vec![t * 10, t * 10 + 1];
        ids.extend(std::iter::repeat_n(-1, 38));
        json!({"teamId": t, "fullname": format!("Team {t}"), "cityname": format!("City {t}"), "artabbr": format!("T{t}"),
               "artID": t, "league": if t < 2 { 0 } else { 1 }, "ahlAffiliate": if t < 2 { t + 2 } else { -1 },
               "roster": {"numPlayers": 2, "teamId": t, "playerID": ids}})
    }).collect();
    let mut players: Vec<Value> = Vec::new();
    for t in 0..4 {
        for k in 0..2 {
            players.push(player(t * 10 + k, t, t % 2, if k == 1 { 4 } else { 0 }, 200, 0));
        }
    }
    for k in 0..5 {
        players.push(player(100 + k, -1, -1, 0, 200, -1));
    }
    json!({"teams": teams, "players": players, "nhlTeams": 2,
        "schedule": [{"league": 0, "homeTeamId": 0, "awayTeamId": 1, "month": 9, "day": 9, "round": 0},
                     {"league": 0, "homeTeamId": 1, "awayTeamId": 0, "month": 1, "day": 4, "round": 0}],
        "gmdata": [{"competitionId": 0, "teamId": 0, "salary": 5}, {"competitionId": 0, "teamId": 1, "salary": 6}],
        "draftpicks": (0..4).map(|k| json!({"competitionId": 0, "consoleKey": k, "owner": k % 2, "year": 2016, "round": 1}))
            .collect::<Vec<_>>(),
        "rookies": [{"playerId": 100, "posType": 0, "isFranchise": 0}],
        "strategies": [{"teamId": 0, "defense": 1}, {"teamId": 1, "defense": 2}],
        "arenas": [{"arenaid": 0, "arenaName": "A"}, {"arenaid": 1, "arenaName": "B"}]})
}

/// template() with team 0's player 0 as player 9: a league renumbers a player 0 (the game takes a line slot
/// holding 0 as empty), which would move every id a check expects.
fn without_player_zero() -> Value {
    let mut tpl = template();
    for p in tpl["players"].as_array_mut().unwrap() {
        if p["bio"]["playerId"] == 0 {
            p["bio"]["playerId"] = json!(9);
        }
    }
    tpl["teams"][0]["roster"]["playerID"][0] = json!(9);
    tpl
}

pub(crate) fn arr(v: &Value) -> Vec<Value> {
    v.as_array().cloned().unwrap_or_default()
}
pub(crate) fn int(v: &Value) -> i64 {
    v.as_i64().unwrap_or(i64::MIN)
}
/// `field` of every record in a list.
fn col(v: &Value, field: &str) -> Vec<i64> {
    arr(v).iter().map(|x| int(&x[field])).collect()
}
fn sorted(mut v: Vec<i64>) -> Vec<i64> {
    v.sort();
    v
}

/// A signed-up player: their game ticket and league persona (the XUID of their name).
pub(crate) struct P {
    pub(crate) token: String,
    pub(crate) ticket: String,
    pub(crate) x: u64,
}

/// A match server with the league service.
pub(crate) struct Gm {
    pub(crate) s: Server,
    pub(crate) gmc32: Cell<bool>,
}

impl Gm {
    pub(crate) fn start(c: &Ctx, tpl: &Value) -> R<Gm> {
        let mut s = c.server()?;
        let path = s.dir.join("tpl.json");
        std::fs::write(&path, tpl.to_string())?;
        s.opts.args.extend(["--gmc-template".to_string(), path.to_string_lossy().to_string()]);
        s.restart()?;
        Ok(Gm { s, gmc32: Cell::new(false) })
    }

    /// Writes a new template; it is read at the next start.
    pub(crate) fn set_template(&self, tpl: &Value) -> R {
        std::fs::write(self.s.dir.join("tpl.json"), tpl.to_string())?;
        Ok(())
    }

    pub(crate) fn user(&self, name: &str) -> R<P> {
        let token = self.s.register(name)?;
        let ticket = self.s.ticket(&token, json!({}))?;
        Ok(P { token, ticket, x: xuid_for(name) })
    }

    /// A request to /nhl16_hm/2016/<path>: POST with a JSON body, GET without.
    pub(crate) fn raw(&self, path: &str, body: &[u8], post: bool, headers: &[(&str, &str)]) -> R<(u16, Value)> {
        let mut h: Vec<(&str, &str)> = headers.to_vec();
        if self.gmc32.get() {
            h.push(("X-RinkSide-Gmc", "32"));
        }
        let r = self.s.raw(if post { "POST" } else { "GET" }, &format!("/nhl16_hm/2016/{path}"), &h, body)?;
        Ok((r.status, r.json()))
    }

    pub(crate) fn req(&self, path: &str, body: Option<&Value>, headers: &[(&str, &str)]) -> R<(u16, Value)> {
        let raw = body.map(|b| b.to_string().into_bytes()).unwrap_or_default();
        self.raw(path, &raw, body.is_some(), headers)
    }

    /// As player `p`; must answer 200.
    pub(crate) fn as_(&self, p: &P, path: &str, body: Option<Value>) -> R<Value> {
        let (st, v) = self.req(path, body.as_ref(), &[("X-RinkSide-Ticket", &p.ticket)])?;
        if st != 200 {
            return Err(Fail(format!("{path}: {st} {v}")));
        }
        Ok(v)
    }

    /// protected/competition/<league>/<rest>
    pub(crate) fn lg(&self, p: &P, league: i64, rest: &str, body: Option<Value>) -> R<Value> {
        self.as_(p, &format!("protected/competition/{league}/{rest}"), body)
    }

    /// protected/competition/<league>/<rest>, any status.
    pub(crate) fn lg_status(&self, p: &P, league: i64, rest: &str, body: Option<Value>) -> R<(u16, Value)> {
        self.req(&format!("protected/competition/{league}/{rest}"), body.as_ref(), &[("X-RinkSide-Ticket", &p.ticket)])
    }

    /// `p` asks to join as `team`'s GM and the commissioner `boss` accepts the request in his mailbox
    /// (Accept sends member/<mailBoxItemId>/approve); `p`'s member record.
    pub(crate) fn join(&self, boss: &P, p: &P, league: i64, team: i64) -> R<Value> {
        self.lg(p, league, &format!("member/{team}/join"), None)?;
        let mail = arr(&self.lg(boss, league, "mailboxitem/list?mailBoxItemType=join", None)?["mailBoxItem"]);
        let request = mail.iter().find(|m| m["senderId"].as_u64() == Some(p.x))
            .ok_or_else(|| Fail(format!("no join request from {}: {mail:?}", p.x)))?;
        self.lg(boss, league, &format!("member/{}/approve", int(&request["mailBoxItemId"])), None)?;
        let me = self.lg(p, league, "member/info", None)?["member"][0].clone();
        eq!(me["role"], json!("gm"), "accepted");
        Ok(me)
    }

    pub(crate) fn create(&self, p: &P, name: &str, team: i64) -> R<i64> {
        let v = self.as_(p, "protected/global/competition/add", Some(json!({"name": name, "teamid": team,
            "settings": {"gametimeticklength": 2}})))?;
        Ok(int(&v["competitionId"]))
    }

    pub(crate) fn db(&self) -> R<Connection> {
        let c = Connection::open(self.s.dir.join("gmconnected.db"))?;
        c.busy_timeout(Duration::from_secs(5))?;
        Ok(c)
    }

    /// A league's stored records of one collection: key -> record.
    pub(crate) fn docs(&self, league: i64, coll: &str) -> R<std::collections::BTreeMap<String, Value>> {
        let db = self.db()?;
        let mut st = db.prepare("SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = ?")?;
        let rows = st.query_map(rusqlite::params![league, coll], |r| Ok((r.get::<_, String>(0)?, r.get::<_, String>(1)?)))?;
        let mut out = std::collections::BTreeMap::new();
        for row in rows {
            let (k, d) = row?;
            out.insert(k, serde_json::from_str(&d)?);
        }
        Ok(out)
    }

    pub(crate) fn count(&self, sql: &str, league: i64) -> R<i64> {
        Ok(self.db()?.query_row(sql, [league], |r| r.get(0))?)
    }
}

fn zlib(data: &[u8]) -> Vec<u8> {
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(data).unwrap();
    e.finish().unwrap()
}

// ---------------------------------------------------------------------------------------------

fn tickets_and_connections(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let alice = g.user("user_1")?;
    let path = "global/competition/list?memberOnly=true";
    eq!(g.req(path, None, &[])?.0, 401);
    eq!(g.req(path, None, &[("X-RinkSide-Ticket", "nope")])?.0, 401);
    eq!(g.req(path, None, &[("X-RinkSide-Ticket", &alice.ticket)])?, (200, json!({"competition": []})));
    // Through Caddy: the game's connection names its ticketless requests' player; another
    // connection from the same address is nobody, and so is a header that doesn't match the address.
    let (xff, conn) = (("X-Forwarded-For", "192.0.2.5"), ("X-RinkSide-Conn", "192.0.2.5:4001"));
    eq!(g.req(path, None, &[xff, conn, ("X-RinkSide-Ticket", &alice.ticket)])?.0, 200);
    eq!(g.req(path, None, &[xff, conn])?.0, 200);
    eq!(g.req(path, None, &[xff, ("X-RinkSide-Conn", "192.0.2.5:4002")])?.0, 401);
    eq!(g.req(path, None, &[("X-Forwarded-For", "192.0.2.6"), conn])?.0, 401);
    // Without the header: nobody (an address is shared by everyone behind it).
    eq!(g.req(path, None, &[xff])?.0, 401);
    // A player using GM Connected shows as playing it.
    eq!(g.s.get_t("/api/online", &alice.token)?.0, 200);
    let online = g.s.get("/api/online")?.1;
    let st = arr(&online["players"]).iter().find(|p| p["username"] == "user_1").map(|p| p["status"].clone());
    eq!(st, Some(json!("Playing GM Connected")), "{online}");

    // Behind one address, a ticketless request is the player whose ticket came on its connection.
    let (u8_, u9) = (g.user("user_8")?, g.user("user_9")?);
    let ip = ("X-Forwarded-For", "192.0.2.7");
    g.req("global/competition/list", None, &[ip, ("X-RinkSide-Conn", "192.0.2.7:4001"), ("X-RinkSide-Ticket", &u8_.ticket)])?;
    g.req("global/competition/list", None, &[ip, ("X-RinkSide-Conn", "192.0.2.7:4002"), ("X-RinkSide-Ticket", &u9.ticket)])?;
    let made = g.req("protected/global/competition/add", Some(&json!({"name": "Eight", "teamid": 1})),
                     &[ip, ("X-RinkSide-Conn", "192.0.2.7:4001")])?;
    eq!(made.0, 200, "{}", made.1);
    let mine = g.as_(&u8_, "global/competition/list?memberOnly=true", None)?;
    eq!(arr(&mine["competition"]).iter().map(|c| c["name"].clone()).collect::<Vec<_>>(), vec![json!("Eight")]);
    eq!(g.as_(&u9, "global/competition/list?memberOnly=true", None)?["competition"], json!([]));
    eq!(g.req("global/competition/list", None, &[ip, ("X-RinkSide-Conn", "192.0.2.7:4003")])?.0, 401);

    // A ticketless request with no connection is nobody, even from an address a ticket came from.
    let u10 = g.user("user_10")?;
    g.req("global/competition/list", None, &[("X-Forwarded-For", "192.0.2.8"), ("X-RinkSide-Ticket", &u10.ticket)])?;
    eq!(g.req("protected/global/competition/add", Some(&json!({"name": "Mine", "teamid": 1})),
              &[("X-Forwarded-For", "192.0.2.8")])?.0, 401);
    let mine = g.req("global/competition/list?memberOnly=true", None,
                     &[("X-Forwarded-For", "192.0.2.10"), ("X-RinkSide-Ticket", &u10.ticket)])?.1;
    eq!(mine["competition"], json!([]));
    eq!(g.req("global/competition/list", None, &[("X-Forwarded-For", "192.0.2.11")])?.0, 401);
    Ok(())
}

fn bodies(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u7 = g.user("user_7")?;
    let league = g.create(&u7, "L", 0)?;
    // Not inflated before the sender is known: garbage from nobody is refused, not parsed.
    eq!(g.raw("global/competition/list", b"not deflate", true,
              &[("Content-Encoding", "deflate"), ("X-Forwarded-For", "192.0.2.9")])?.0, 401);
    // Past 64 MB inflated: 413.
    let mut big = vec![b' '; (64 << 20) + 2];
    big[0] = b'[';
    *big.last_mut().unwrap() = b']';
    let bomb = zlib(&big);
    drop(big);
    ensure!(bomb.len() < 128 << 10, "bomb is {} bytes", bomb.len());
    let (st, v) = g.raw(&format!("protected/competition/{league}/team/info"), &bomb, true,
                        &[("Content-Encoding", "deflate"), ("X-RinkSide-Ticket", &u7.ticket)])?;
    eq!((st, v), (413, json!({"error": "too large"})));
    // Raw deflate (no zlib header) inflates too.
    let mut e = flate2::write::DeflateEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(json!({"listTeamId": [1]}).to_string().as_bytes())?;
    let raw = e.finish()?;
    let (st, v) = g.raw(&format!("protected/competition/{league}/team/info"), &raw, true,
                        &[("Content-Encoding", "deflate"), ("X-RinkSide-Ticket", &u7.ticket)])?;
    eq!((st, col(&v["teams"], "teamId")), (200, vec![1]), "{v}");
    // zlib deflate, as the game sends it.
    let (st, v) = g.raw(&format!("protected/competition/{league}/team/info"), &zlib(br#"{"listTeamId": [0]}"#), true,
                        &[("Content-Encoding", "deflate"), ("X-RinkSide-Ticket", &u7.ticket)])?;
    eq!((st, col(&v["teams"], "teamId")), (200, vec![0]));
    // A big request (past TRIM_AFTER_BYTES, 256 KB) is answered.
    let pad = json!({"pad": "x".repeat(300 << 10)});
    eq!(g.as_(&u7, "global/competition/list", Some(pad))?["competition"].as_array().map(|a| a.len()), Some(1));
    // Invalid JSON is an empty body.
    let (st, _) = g.raw("global/competition/list", b"{not json", true, &[("X-RinkSide-Ticket", &u7.ticket)])?;
    eq!(st, 200);
    Ok(())
}

fn years_teams_rosters(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    // A record's years count from 1900 (the game adds it); the template's full years are served so.
    let players = arr(&g.lg(&u, l, "team/0/players", None)?["players"]);
    ensure!(!players.is_empty() && players.iter().all(|p| int(&p["bio"]["birthYear"]) < 1000), "{players:?}");
    let picks = g.lg(&u, l, "draftpick/list", Some(json!({})))?;
    let picks = picks.as_object().and_then(|o| o.values().next().cloned()).unwrap_or(Value::Null);
    ensure!(!arr(&picks).is_empty() && arr(&picks).iter().all(|d| int(&d["year"]) < 1000), "{picks}");
    // Teams without rosters, rosters apart.
    let (st, v) = g.raw(&format!("protected/competition/{l}/team/info"), &zlib(br#"{"listTeamId": [0, 3]}"#), true,
                        &[("Content-Encoding", "deflate"), ("X-RinkSide-Ticket", &u.ticket)])?;
    eq!((st, col(&v["teams"], "teamId")), (200, vec![0, 3]));
    ensure!(v["teams"][0].get("roster").is_none(), "{v}");
    let rosters = g.lg(&u, l, "team/roster", Some(json!({"listTeamId": [1]})))?;
    eq!(rosters["rosters"][0]["playerID"].as_array().map(|a| a[..2].to_vec()), Some(vec![json!(10), json!(11)]));
    eq!(g.lg(&u, l, "team/2/roster", None)?["teamId"], json!(2));
    g.lg(&u, l, "team/roster/update", Some(json!({"teamIds": [1], "rosters": [{"numPlayers": 1, "playerID": [11]}]})))?;
    eq!(g.lg(&u, l, "team/1/roster", None)?["playerID"], json!([11]));
    Ok(())
}

fn players(c: &Ctx) -> R {
    let g = Gm::start(c, &without_player_zero())?;
    let u = g.user("user_7")?;
    // By organisation, in pages; the AHL affiliate's players are the NHL team's too.
    let l = g.create(&u, "L", 0)?;
    eq!(col(&arr(&g.lg(&u, l, "team/-1/players?firstResult=0&maxResults=3", None)?["players"]).iter()
        .map(|p| p["bio"].clone()).collect::<Value>(), "playerId"), vec![100, 101, 102]);
    eq!(col(&arr(&g.lg(&u, l, "team/-1/players?firstResult=3&maxResults=3", None)?["players"]).iter()
        .map(|p| p["bio"].clone()).collect::<Value>(), "playerId"), vec![103, 104]);
    let org = arr(&g.lg(&u, l, "team/0/players?firstResult=0&maxResults=100", None)?["players"]);
    eq!(sorted(org.iter().map(|p| int(&p["bio"]["playerId"])).collect()), vec![1, 9, 20, 21]);

    // Player updates merge; an overall sent as 0 keeps the stored one.
    g.lg(&u, l, "player/9/update", Some(json!({"bio": {"playerId": 9, "teamID": -1}})))?;
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 20, "jersey": 9}}]})))?;
    let rec = g.lg(&u, l, "player/9/info", None)?;
    eq!((rec["bio"]["teamID"].clone(), rec["bio"]["lastname"].clone()), (json!(-1), json!("N0")));
    eq!(g.lg(&u, l, "player/20/info", None)?["bio"]["jersey"], json!(9));
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 9}, "attributesSkater": {"p_overall": 0}}]})))?;
    eq!(g.lg(&u, l, "player/9/info", None)?["attributesSkater"]["p_overall"], json!(40));

    // Writes keep the records read before.
    let l = g.create(&u, "L2", 0)?;
    g.lg(&u, l, "team/0/players", None)?;
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 9, "jersey": 77}}]})))?;
    let org = arr(&g.lg(&u, l, "team/0/players", None)?["players"]);
    let p0 = org.iter().find(|p| p["bio"]["playerId"] == 9).cloned().unwrap_or(Value::Null);
    eq!((p0["bio"]["jersey"].clone(), p0["bio"]["lastname"].clone()), (json!(77), json!("N0")));
    g.lg(&u, l, "schedule/list?startYear=2015", None)?;
    g.lg(&u, l, "schedule/add/game", Some(json!({"league": 0, "homeTeamId": 1, "awayTeamId": 0, "year": 2016, "month": 2,
                                                  "day": 1, "round": 0})))?;
    eq!(arr(&g.lg(&u, l, "schedule/list", None)?["schedule"]).len(), 3);
    eq!(g.lg(&u, l, "player/9/info", None)?["bio"]["jersey"], json!(77));

    // Upcoming free agents: signed players with that many seasons left.
    let l = g.create(&u, "L3", 0)?;
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [
        {"bio": {"playerId": 9, "contCurrLen": 1, "ufaYear": 116}},
        {"bio": {"playerId": 10, "contCurrLen": 2, "ufaYear": 2014}}]})))?;
    let one = arr(&g.lg(&u, l, "player/contract/remaining/1/list", None)?["players"]);
    eq!(one.iter().map(|r| (int(&r["playerId"]), int(&r["ufaYear"]), int(&r["teamID"]))).collect::<Vec<_>>(), vec![(9, 116, 0)]);
    let two = arr(&g.lg(&u, l, "player/contract/remaining/2/list", None)?["players"]);
    eq!(two.iter().map(|r| (int(&r["playerId"]), int(&r["ufaYear"]))).collect::<Vec<_>>(), vec![(10, 114)]);
    let mut keys: Vec<String> = two[0].as_object().map(|o| o.keys().cloned().collect()).unwrap_or_default();
    keys.sort();
    eq!(keys, vec!["contStatus", "playerId", "position", "teamID", "ufaYear"]);
    // One whose rights an NHL team holds and who plays for no club: his contract runs out as any other.
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 9, "contCurrLen": 0, "teamID": -1}}]})))?;
    let none = arr(&g.lg(&u, l, "player/contract/remaining/0/list", None)?["players"]);
    ensure!(none.iter().any(|r| r["playerId"] == 9 && r["teamID"] == -1), "a player without a club is not listed: {none:?}");
    Ok(())
}

/// The summer takes a year off the contracts of `fa/resign/list` (the game does it; sub_82B49E28). Ways it could fail:
/// the list is empty, so no contract ever runs out; it names an unsigned player or a prospect, who would become a
/// restricted free agent; it leaves out a tendered one; it names an AHL club's own player,
/// whom the game never lets go; it takes a contract with no years below zero; a page before the
/// last is short, where the game stops, or a player is on two pages and loses two years; a player comes without his
/// record.
fn contract_year(c: &Ctx) -> R {
    let g = Gm::start(c, &without_player_zero())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let all = [9, 1, 10, 11, 20, 21, 30, 31];
    // status, years: signed 1 and 3 years; signed with none; unsigned; a prospect; tendered; restricted, not tendered;
    // the last is signed too, but of no NHL organisation
    let set = [(0, 1), (0, 3), (0, 0), (-1, 2), (1, 0), (2, 0), (4, 0), (0, 2)];
    let bios: Vec<Value> = all.iter().enumerate().map(|(i, p)| {
        let (status, years) = set.get(i).copied().unwrap_or((-1, 0));
        json!({"bio": {"playerId": p, "contStatus": status, "contCurrLen": years, "proTeamID": if i == 7 { -1 } else { 0 }}})
    }).collect();
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": bios})))?;
    let page = |first: usize, max: usize| -> R<Vec<Value>> {
        Ok(arr(&g.lg(&u, l, &format!("fa/resign/list?dummy=1&firstResult={first}&maxResults={max}"), None)?["players"]))
    };
    let whole = page(0, 90)?;
    let ids: Vec<i64> = whole.iter().map(|p| int(&p["bio"]["playerId"])).collect();
    eq!(ids, vec![1, 9, 21]);
    ensure!(whole.iter().all(|p| p["bio"]["lastname"].is_string()), "a player without his record: {whole:?}");
    let mut paged = Vec::new();
    for first in (0..).step_by(2) {
        let p = page(first, 2)?;
        paged.extend(p.iter().map(|p| int(&p["bio"]["playerId"])));
        if p.len() < 2 {
            break;
        }
    }
    eq!(paged, ids);
    Ok(())
}

/// The two lists the advance trusts to be filtered. Ways it could fail: a level's tasks hold another level's (the game
/// then runs the NHL's day, draft and contract year twice), or lack its own; a moved task is there twice or on its old
/// day; `not_void` is taken for a status (the advance then sees no offer sheet), or lets a withdrawn one through; the
/// other statuses stop working.
fn advance_filters(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let task = |id: i64, task: i64, tier: i64, day: i64| json!({"startDate": day, "endDate": day, "task": task, "tier": tier, "id": id});
    g.lg(&u, l, "leaguetasks/addOrUpdate?endoftick=true", Some(json!({"tasks": [task(102, 17, 0, 42543), task(78, 13, 0, 42469),
        task(79, 13, 1, 42470), task(12, 2, 0, 42256), task(13, 2, 1, 42256), task(164, 27, 2, 42612)]})))?;
    g.lg(&u, l, "leaguetasks/addOrUpdate?endoftick=true", Some(json!({"tasks": [task(102, 17, 0, 42545)]})))?;
    let ids = |q: &str| -> R<Vec<(i64, i64)>> {
        let mut v: Vec<_> = arr(&g.lg(&u, l, &format!("leaguetasks/list{q}"), None)?["tasks"]).iter()
            .map(|t| (int(&t["id"]), int(&t["startDate"]))).collect();
        v.sort();
        Ok(v)
    };
    eq!(ids("?tier=0&endoftick=true")?, vec![(12, 42256), (78, 42469), (102, 42545)]);
    eq!(ids("?tier=1&endoftick=true")?, vec![(13, 42256), (79, 42470)]);
    eq!(ids("?task=13&tier=1")?, vec![(79, 42470)]);
    eq!(ids("")?.len(), 6);

    for (player, status) in [(20, "active"), (21, "resolved"), (30, "void")] {
        g.lg(&u, l, "rfas/add", Some(json!({"playerId": player, "teamId": 1, "status": status})))?;
    }
    let sheets = |q: &str| -> R<Vec<i64>> {
        let j = g.lg(&u, l, &format!("rfa/list{q}"), None)?;
        let mut v: Vec<i64> = j.as_object().and_then(|o| o.values().next()).map(arr).unwrap_or_default().iter()
            .map(|r| int(&r["playerId"])).collect();
        v.sort();
        Ok(v)
    };
    eq!(sheets("?status=not_void&endoftick=true")?, vec![20, 21]);
    eq!(sheets("?status=active")?, vec![20]);
    eq!(sheets("?status=active&teamid=1")?, vec![20]);
    eq!(sheets("?status=not_void&teamid=0")?, Vec::<i64>::new());
    Ok(())
}

fn schedule(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let games = arr(&g.lg(&u, l, "schedule/list?startDay=0&startMonth=7&startYear=2015&endDay=30&endMonth=6&endYear=2016",
                          None)?["schedule"]);
    eq!(games.iter().map(|x| (int(&x["year"]), int(&x["month"]))).collect::<Vec<_>>(), vec![(2015, 9), (2016, 1)]);
    g.lg(&u, l, &format!("schedule/update/game/{}/status/2", int(&games[0]["gameId"])), None)?;
    let games = arr(&g.lg(&u, l, "schedule/list", None)?["schedule"]);
    eq!(games[0]["status"], json!(2));
    // The game sends the season again (gameId 0): no game twice.
    for x in &games {
        let mut x = x.clone();
        x["gameId"] = json!(0);
        g.lg(&u, l, "schedule/add/game", Some(x))?;
    }
    let again = arr(&g.lg(&u, l, "schedule/list", None)?["schedule"]);
    eq!(sorted(col(&Value::Array(again), "gameId")), sorted(col(&Value::Array(games), "gameId")));
    // gen/year rebuilds, delete empties.
    g.lg(&u, l, "schedule/delete", None)?;
    eq!(g.lg(&u, l, "schedule/list", None)?["schedule"], json!([]));
    g.lg(&u, l, "schedule/gen/year/2016", None)?;
    let new = g.lg(&u, l, "schedule/list", None)?["schedule"].clone();
    eq!(col(&new, "year"), vec![2016, 2017]);
    // As a season starts the game updates one it no longer has (its own record, 2026-12-21): it must not take the place
    // of the new season's game 0. A real update still does its work.
    g.lg(&u, l, "schedule/update/game", Some(json!({"awayTeamId": -16, "day": 0, "month": 0, "year": 2017, "homeTeamId": -16,
        "league": 1769472, "round": 1769499, "status": 1677721627, "competitionId": l, "gameId": 0})))?;
    eq!(g.lg(&u, l, "schedule/list", None)?["schedule"], new, "a game without teams");
    let mut played = new[0].clone();
    played["status"] = json!(2);
    g.lg(&u, l, "schedule/update/game", Some(played.clone()))?;
    eq!(g.lg(&u, l, "schedule/list", None)?["schedule"][0], played, "a real update");
    Ok(())
}

/// The sent time of a mail item is a real one (SENT_FIELDS within SENT_RANGES).
fn sent_time_ok(m: &Value) -> bool {
    let ranges = [("creationYear", 2000, 9999), ("creationMonth", 0, 11), ("creationDay", 0, 30), ("creationHour", 0, 23),
                  ("creationMinute", 0, 59), ("creationSecond", 0, 59)];
    ranges.iter().all(|(k, lo, hi)| m[*k].as_i64().is_some_and(|v| (*lo..=*hi).contains(&v)))
}

fn records_mail_news(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let (u, u8_) = (g.user("user_7")?, g.user("user_8")?);
    let l = g.create(&u, "L", 0)?;
    let gm = arr(&g.lg(&u, l, "gmdata/list", None)?["gmdata"]);
    ensure!(!gm.is_empty() && gm.iter().all(|x| int(&x["competitionId"]) == l), "{gm:?}");
    g.lg(&u, l, "gmdata/update", Some(json!({"gmdata": [{"teamId": 1, "salary": 9}]})))?;
    let gm = arr(&g.lg(&u, l, "gmdata/list", None)?["gmdata"]);
    let salary = |t: i64| gm.iter().find(|x| int(&x["teamId"]) == t).map(|x| int(&x["salary"]));
    eq!((salary(1), salary(0), gm.len()), (Some(9), Some(5), 2));
    eq!(sorted(col(&g.lg(&u, l, "draftpick/list?owner=1", None)?["draftPick"], "consoleKey")), vec![1, 3]);
    eq!(g.lg(&u, l, "mailboxitem/list?status=unread&count=true", None)?, json!({"number": 0}));
    g.lg(&u, l, "freeagent/update", Some(json!({"freeagent": [{"playerId": 100, "salary": 1}, {"playerId": 101}]})))?;
    g.lg(&u, l, "freeagent/delete", Some(json!({"listPlayerId": [100]})))?;
    eq!(sorted(col(&g.lg(&u, l, "freeagent/list", None)?["freeagent"], "playerId")), vec![101, 102, 103, 104]);

    // The game's own mail comes without an id; deleting one deletes that one.
    let l = g.create(&u, "M", 0)?;
    g.lg(&u, l, "mailboxitem/add", Some(json!({"mailBoxItem": [{"mailBoxItemType": "fa_offer_accept"}]})))?;
    g.lg(&u, l, "mailboxitem/add", Some(json!({"mailBoxItem": [{"mailBoxItemType": "member_mail"}]})))?;
    eq!(sorted(col(&g.lg(&u, l, "mailboxitem/list", None)?["mailBoxItem"], "mailBoxItemId")), vec![1, 2]);
    g.lg(&u, l, "mailboxitem/1/delete", None)?;
    let mail = arr(&g.lg(&u, l, "mailboxitem/list", None)?["mailBoxItem"]);
    eq!(col(&Value::Array(mail.clone()), "mailBoxItemId"), vec![2]);
    // ... and without the time it was sent: now; a time it has stays.
    ensure!(mail.iter().all(|m| sent_time_ok(m) && int(&m["creationYear"]) >= 2026), "{mail:?}");
    let sent = json!({"creationYear": 2025, "creationMonth": 0, "creationDay": 30, "creationHour": 23, "creationMinute": 59,
                      "creationSecond": 59});
    let mut a = sent.clone();
    a["mailBoxItemType"] = json!("member_mail");
    let mut b = sent.clone();
    b["mailBoxItemType"] = json!("x");
    b["creationMonth"] = json!(12);
    g.lg(&u, l, "mailboxitem/add", Some(json!({"mailBoxItem": [a]})))?;
    g.lg(&u, l, "mailboxitem/add", Some(json!({"mailBoxItem": [b]})))?;
    let mail = arr(&g.lg(&u, l, "mailboxitem/list", None)?["mailBoxItem"]);
    eq!(col(&Value::Array(mail.clone()), "mailBoxItemId"), vec![2, 3, 4]);
    eq!(mail[1]["creationYear"], json!(2025));
    ensure!(int(&mail[2]["creationYear"]) >= 2026, "a month past December: replaced {}", mail[2]);

    // Posted news gets an id, its sender and the time (only a league's members post to it).
    eq!(g.lg_status(&u8_, l, "newsitem/gm/add", Some(json!({"newsItems": []})))?.0, 403);
    g.join(&u, &u8_, l, 2)?;
    let post = json!({"newsItemId": 0, "msgtype": 1, "msg": "hi", "senderId": -1, "recipientType": "gm", "competitionId": 1,
                      "lifeSpan": 2, "creationYear": 0, "creationMonth": 0, "creationDay": 0});
    g.lg(&u8_, l, "newsitem/gm/add", Some(json!({"newsItems": [post.clone()]})))?;
    let mut again = post;
    again["msg"] = json!("again");
    g.lg(&u8_, l, "newsitem/gm/add", Some(json!({"newsItems": [again]})))?;
    let news = arr(&g.lg(&u, l, "newsitem/list", None)?["newsItems"]);
    eq!(sorted(col(&Value::Array(news.clone()), "newsItemId")), vec![1, 2]);
    ensure!(news.iter().all(|n| n["senderId"].as_u64() == Some(u8_.x) && int(&n["creationYear"]) >= 2026
                            && (0..=11).contains(&int(&n["creationMonth"]))), "{news:?}");
    // An empty list is {}.
    eq!(g.lg(&u, l, "tradeblock/list", None)?, json!({}));
    Ok(())
}

fn advance(c: &Ctx) -> R {
    let mut g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let today = |g: &Gm| -> R<i64> {
        Ok(int(&g.lg(&u, l, "states/list", Some(json!({"states": [{"type": 0, "tier": 0}]})))?["states"][0]["value"]))
    };
    let period = |g: &Gm| -> R<(i64, i64, i64, i64)> {
        let c = g.lg(&u, l, "info", None)?["competition"].clone();
        Ok((int(&c["tickStartDay"]), int(&c["tickStartMonth"]), int(&c["tickEndDay"]), int(&c["tickEndMonth"])))
    };
    g.lg(&u, l, "update", Some(json!({"tickStartDay": 8, "tickStartMonth": 8, "tickStartYear": 2015, "tickEndDay": 21,
                                       "tickEndMonth": 8, "tickEndYear": 2015})))?;
    eq!(today(&g)?, 42254); // 2015-09-09
    g.lg(&u, l, "tickprocessing/start", None)?;
    eq!(period(&g)?, (8, 8, 21, 8)); // the service leaves the period alone
    g.lg(&u, l, "player/0/update", Some(json!({"bio": {"playerId": 0, "jersey": 99}})))?;
    g.lg(&u, l, "update", Some(json!({"tickStartDay": 22, "tickStartMonth": 8, "tickStartYear": 2015, "tickEndDay": 5,
                                       "tickEndMonth": 9, "tickEndYear": 2015})))?;
    g.lg(&u, l, "tickprocessing/restore", None)?;
    eq!((period(&g)?, today(&g)?), ((8, 8, 21, 8), 42254));
    ensure!(g.lg(&u, l, "player/0/info", None)?["bio"].get("jersey").is_none());
    // The game plays the period, posts the next one and its date; the end moves nothing more.
    g.lg(&u, l, "tickprocessing/start", None)?;
    g.lg(&u, l, "update", Some(json!({"tickStartDay": 22, "tickStartMonth": 8, "tickStartYear": 2015, "tickEndDay": 5,
                                       "tickEndMonth": 9, "tickEndYear": 2015})))?;
    g.lg(&u, l, "states/update", Some(json!({"states": [{"type": 0, "tier": 0, "value": 42268}]})))?;
    g.lg(&u, l, "tickprocessing/end", None)?;
    eq!((period(&g)?, today(&g)?), ((22, 8, 5, 9), 42268));

    // Snapshots go once they can't be needed: at the end, or a week after a start that never ended.
    let rows = |g: &Gm, league: i64| g.count("SELECT COUNT(*) FROM gmc_tick_docs WHERE league = ?", league);
    let l2 = g.create(&u, "S", 0)?;
    g.lg(&u, l2, "tickprocessing/start", None)?;
    ensure!(rows(&g, l2)? > 0);
    g.lg(&u, l2, "tickprocessing/end", None)?;
    eq!(rows(&g, l2)?, 0);
    let other = g.create(&u, "O", 0)?;
    for league in [l2, other] {
        g.lg(&u, league, "tickprocessing/start", None)?;
    }
    g.s.stop();
    g.db()?.execute("UPDATE gmc_tick_info SET at = ? WHERE league = ?",
                    rusqlite::params![crate::util::now_unix() - 8.0 * 86400.0, l2])?;
    g.s.restart()?;
    eq!(rows(&g, l2)?, 0);
    ensure!(rows(&g, other)? > 0);
    let left: Vec<i64> = g.db()?.prepare("SELECT league FROM gmc_tick_info")?.query_map([], |r| r.get(0))?
        .collect::<Result<_, _>>()?;
    eq!(left, vec![other]);
    let _ = &mut g;
    Ok(())
}

/// Players on league teams without a contract are signed (repair.rs): the game leaves an unsigned prospect off his
/// team, and a team holding a player paid under the league minimum (salary 0) fails the roster check before each
/// game while Roster Moves shows nothing. Other contract states are the game's own and stay.
fn contracts(c: &Ctx) -> R {
    let fields = |p: &Value| ["contStatus", "contCurrLen", "contCurrVal", "contCurr2Way"].map(|f| int(&p["bio"][f]));
    let mut tpl = template();
    let mut add = |pid: i64, team: i64, status: i64, len: i64, val: i64| {
        let mut p = player(pid, team, 0, 0, val, status);
        p["bio"]["contCurrLen"] = json!(len);
        tpl["players"].as_array_mut().unwrap().push(p);
    };
    add(50, 2, 0, 0, 0); // an AHL-only player: no years, no salary
    add(51, 1, 1, 0, 0); // a prospect a custom roster put on a team
    add(52, 1, 2, 0, 0); // a restricted free agent
    add(53, -1, 0, 0, 0); // no team
    add(54, 3, 0, 2, 150); // signed
    add(55, 1, 1, 2, 150); // the game's own state 1 with years
    add(56, 0, 0, 1, 69); // signed under the league minimum
    let mut g = Gm::start(c, &tpl)?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "C", 0)?;
    let info = |g: &Gm, pid: i64| -> R<[i64; 4]> { Ok(fields(&g.lg(&u, l, &format!("player/{pid}/info"), None)?)) };
    eq!(info(&g, 50)?, [0, 1, 115, 1]);
    eq!(info(&g, 51)?, [0, 3, 115, 0]);
    eq!(info(&g, 52)?, [2, 0, 0, 0]);
    eq!(info(&g, 53)?, [0, 0, 0, 0]);
    eq!(info(&g, 54)?, [0, 2, 150, 0]);
    eq!(info(&g, 55)?, [1, 2, 150, 0]);
    eq!(info(&g, 56)?, [0, 1, 115, 0]);
    // A league made before the repair: repaired once, at its next request.
    g.s.stop();
    {
        let db = g.db()?;
        let (key, doc): (String, String) = db.query_row(
            "SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'players' AND json_extract(doc, '$.bio.playerId') = 50",
            [l], |r| Ok((r.get(0)?, r.get(1)?)))?;
        let mut p: Value = serde_json::from_str(&doc)?;
        p["bio"]["contCurrLen"] = json!(0);
        p["bio"]["contCurrVal"] = json!(0);
        db.execute("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'players' AND key = ?",
                   rusqlite::params![p.to_string(), l, key])?;
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'players'", [l])?;
    }
    g.s.restart()?;
    eq!(info(&g, 50)?, [0, 1, 115, 1]);
    Ok(())
}

/// An NHL team over the game's salary cap is brought under it (repair.rs): the game refuses every game of such a
/// team outside the regular season while Roster Moves shows nothing. Failure modes: the game's count (one-way AHL
/// contracts over $950k count, two-way ones and other contract states don't) done wrong, a team under the cap
/// changed, a salary under the league minimum, a cut deeper than the room for a call-up, a league made before the
/// repair left over the cap.
fn salary_cap(c: &Ctx) -> R {
    const CAP: i64 = 71_400_000;
    let mut tpl = without_player_zero();
    let mut add = |pid: i64, team: i64, val: i64, status: i64, two_way: i64| {
        let mut p = player(pid, team, 0, 0, val, status);
        p["bio"]["contCurr2Way"] = json!(two_way);
        tpl["players"].as_array_mut().unwrap().push(p);
    };
    add(60, 0, 13000, 0, 0);
    add(61, 2, 1500, 0, 0); // team 0's AHL affiliate, one-way: $6.55M counts
    add(62, 2, 3000, 0, 1); // two-way: doesn't count
    add(63, 0, 116, 0, 0);
    add(64, 0, 3000, 2, 0); // a restricted free agent
    add(65, 1, 13000, 0, 0); // team 1 stays under the cap
    for (team, at, pid) in [(0, 2, 60), (0, 3, 63), (0, 4, 64), (1, 2, 65)] {
        tpl["teams"][team]["roster"]["playerID"][at] = json!(pid);
    }
    let mut g = Gm::start(c, &tpl)?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "C", 0)?;
    let val = |g: &Gm, pid: i64| -> R<i64> { Ok(int(&g.lg(&u, l, &format!("player/{pid}/info"), None)?["bio"]["contCurrVal"])) };
    let payroll = |g: &Gm| -> R<i64> {
        let mut sum = 250_000;
        for pid in [9, 1, 60, 63] {
            sum += val(g, pid)? * 5000;
        }
        for pid in [20, 21, 61] {
            sum += (val(g, pid)? * 5000 - 950_000).max(0);
        }
        Ok(sum)
    };
    let check = |g: &Gm| -> R {
        let p = payroll(g)?;
        ensure!(p <= CAP - 575_000 && p > CAP - 575_000 - 1_000_000, "team 0's payroll {p}");
        ensure!(val(g, 60)? < 13000 && val(g, 61)? < 1500);
        eq!(val(g, 63)?, 115, "not under the league minimum");
        eq!([val(g, 62)?, val(g, 64)?, val(g, 65)?, val(g, 10)?], [3000, 3000, 13000, 200]);
        Ok(())
    };
    check(&g)?;
    // A league made before the repair: repaired once, at its next request.
    g.s.stop();
    {
        let db = g.db()?;
        for (pid, v) in [(60, 13000), (61, 1500), (63, 116)] {
            let (key, doc): (String, String) = db.query_row(
                "SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'players' AND json_extract(doc, '$.bio.playerId') = ?",
                rusqlite::params![l, pid], |r| Ok((r.get(0)?, r.get(1)?)))?;
            let mut p: Value = serde_json::from_str(&doc)?;
            p["bio"]["contCurrVal"] = json!(v);
            db.execute("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'players' AND key = ?",
                       rusqlite::params![p.to_string(), l, key])?;
        }
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'cap'", [l])?;
    }
    g.s.restart()?;
    check(&g)?;
    Ok(())
}

/// A player on an NHL team that its roster list leaves out: the game listed him under another player's record in
/// Trade Players (skaters in the Goalies tab). He goes to the team's AHL affiliate, in a new league, when the game
/// posts a roster without him, and in a league made before the repair.
fn unlisted_players(c: &Ctx) -> R {
    let mut tpl = without_player_zero();
    tpl["players"].as_array_mut().unwrap().extend([player(70, 0, 0, 4, 200, 0), player(71, 0, 0, 0, 200, 0)]);
    let mut g = Gm::start(c, &tpl)?;
    let u = g.user("user_8")?;
    let l = g.create(&u, "U", 0)?;
    let teams = |g: &Gm, pids: &[i64]| -> R<Vec<(i64, i64)>> {
        pids.iter().map(|pid| {
            let b = g.lg(&u, l, &format!("player/{pid}/info"), None)?["bio"].clone();
            Ok((int(&b["teamID"]), int(&b["proTeamID"])))
        }).collect()
    };
    eq!(teams(&g, &[70, 71, 9, 1, 10])?, vec![(2, 0), (2, 0), (0, 0), (0, 0), (1, 1)], "a new league");
    g.lg(&u, l, "team/roster/update", Some(json!({"teamIds": [0], "rosters": [{"numPlayers": 1, "playerID": [9]}]})))?;
    eq!(teams(&g, &[9, 1, 10])?, vec![(0, 0), (2, 0), (1, 1)], "after a roster without player 1");
    g.s.stop();
    {
        let db = g.db()?;
        let (key, doc): (String, String) = db.query_row(
            "SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'players' AND json_extract(doc, '$.bio.playerId') = 70",
            [l], |r| Ok((r.get(0)?, r.get(1)?)))?;
        let mut p: Value = serde_json::from_str(&doc)?;
        p["bio"]["teamID"] = json!(0);
        db.execute("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'players' AND key = ?",
                   rusqlite::params![p.to_string(), l, key])?;
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'unlisted'", [l])?;
    }
    g.s.restart()?;
    eq!(teams(&g, &[70, 9])?, vec![(2, 0), (0, 0)], "a league made before the repair");
    Ok(())
}

/// Shared teams (player report 2026-12-14: friends run one franchise together and play the CPU). A join to a
/// team someone already runs goes through like any other: straight in when invited, else a request the
/// commissioner accepts. League Members still offers Kick and Leave for each of a team's members: the plain list
/// has a "player" record for every member, and the role=player query returns one a team (#298, #303).
fn shared_team(c: &Ctx) -> R {
    let g = Gm::start(c, &without_player_zero())?;
    let (u7, u8_, u9, u10) = (g.user("user_7")?, g.user("user_8")?, g.user("user_9")?, g.user("user_10")?);
    let l = g.create(&u7, "O", 0)?;
    let m8 = int(&g.join(&u7, &u8_, l, 2)?["id"]);
    // Invited, to team 2 that user_8 runs: straight in.
    g.db()?.execute("INSERT INTO gmc_invites VALUES (?, ?, ?, ?)", rusqlite::params![l, u10.x as i64, u7.x as i64, 0.0])?;
    let m10 = int(&g.lg(&u10, l, "member/2/join", None)?["member"][0]["id"]);
    eq!(g.lg(&u10, l, "member/info", None)?["member"][0]["role"], json!("gm"), "invited to a taken team");
    // Not invited, to the commissioner's team: a request, and Accept lets him in.
    eq!(g.lg(&u9, l, "member/0/join", None)?["member"][0]["role"], json!("pending"), "uninvited");
    let mail = arr(&g.lg(&u7, l, "mailboxitem/list?mailBoxItemType=join", None)?["mailBoxItem"]);
    let mid = mail.iter().find(|m| m["senderId"].as_u64() == Some(u9.x)).map(|m| int(&m["mailBoxItemId"])).ok_or("no request")?;
    g.lg(&u7, l, &format!("member/{mid}/approve"), None)?;
    eq!(g.lg(&u9, l, "member/info", None)?["member"][0]["role"], json!("gm"), "accepted to a taken team");
    let m9 = int(&g.lg(&u9, l, "member/info", None)?["member"][0]["id"]);
    for (t, a, b) in [(0, m9, m9), (2, m8, m10)] {
        eq!(arr(&g.lg(&u7, l, &format!("member/list?teamId={t}&role=player"), None)?["member"]).len(), 1, "team {t}");
        // League Members takes each row's member id from his "player" record in the plain list (-1 without one:
        // member/-1/info, nothing to kick; player report after 0.32.10), so every member on the team keeps one.
        let ids: Vec<i64> = arr(&g.lg(&u7, l, "member/list", None)?["member"]).iter()
            .filter(|m| m["role"] == json!("player") && m["teamid"] == json!(t)).map(|m| int(&m["id"])).collect();
        eq!((ids.len(), ids.contains(&a), ids.contains(&b)), (2, true, true), "the whole list, team {t}: {ids:?}");
    }
    // Both of team 2's GMs can be kicked.
    g.lg(&u7, l, &format!("member/{m10}/delete"), None)?;
    g.lg(&u7, l, &format!("member/{m8}/delete"), None)?;
    eq!(arr(&g.lg(&u7, l, "member/list?teamId=2", None)?["member"]).len(), 0, "team 2 after both kicks");
    Ok(())
}

/// Rookie Skaters listed veterans: the roster flags some players 26 and over as rookies (`bio.rookie`), and the
/// game lists whoever has the flag. A player 26 by September 15 of the first season is no rookie (the Calder
/// Trophy's age rule): a new league clears his flag, and so does a league made before the repair.
fn veteran_rookies(c: &Ctx) -> R {
    let mut tpl = without_player_zero();
    // (id, birth year, month, day, rookie): 25, 26 (two-digit year), 25 on Sept 15 (turns 26 in December), not a rookie
    let born = [(80, 1990, 1, 1, 1), (81, 89, 6, 1, 1), (82, 1989, 12, 1, 1), (83, 1980, 1, 1, 0)];
    for (pid, y, m, d, rookie) in born {
        let mut p = player(pid, 0, 0, 0, 200, 0);
        for (k, v) in [("birthYear", y), ("birthMonth", m), ("birthDay", d), ("rookie", rookie)] {
            p["bio"][k] = json!(v);
        }
        tpl["players"].as_array_mut().unwrap().push(p);
    }
    let ids = born.map(|b| b.0);
    tpl["teams"][0]["roster"]["numPlayers"] = json!(2 + ids.len());
    for (i, pid) in ids.iter().enumerate() {
        tpl["teams"][0]["roster"]["playerID"][2 + i] = json!(pid);
    }
    let mut g = Gm::start(c, &tpl)?;
    let u = g.user("user_8")?;
    let l = g.create(&u, "R", 0)?;
    let flags = |g: &Gm| -> R<Vec<i64>> {
        ids.iter().map(|pid| Ok(int(&g.lg(&u, l, &format!("player/{pid}/info"), None)?["bio"]["rookie"]))).collect()
    };
    eq!(flags(&g)?, vec![1, 0, 1, 0], "a new league");
    g.s.stop();
    {
        let db = g.db()?;
        let (key, doc): (String, String) = db.query_row(
            "SELECT key, doc FROM gmc_docs WHERE league = ? AND coll = 'players' AND json_extract(doc, '$.bio.playerId') = 81",
            [l], |r| Ok((r.get(0)?, r.get(1)?)))?;
        let mut p: Value = serde_json::from_str(&doc)?;
        p["bio"]["rookie"] = json!(1);
        db.execute("UPDATE gmc_docs SET doc = ? WHERE league = ? AND coll = 'players' AND key = ?",
                   rusqlite::params![p.to_string(), l, key])?;
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'rookies'", [l])?;
    }
    g.s.restart()?;
    eq!(flags(&g)?, vec![1, 0, 1, 0], "a league made before the repair");
    Ok(())
}

/// A join request from before 0.32.9 is a pending member without a mail (player report 2026-12-08: "Player sent
/// join request, doesn't show into commissioner's mailbox"), and asking again returned the old record and sent none.
fn old_join_requests(c: &Ctx) -> R {
    let mut g = Gm::start(c, &template())?;
    let (u7, u8_) = (g.user("user_7")?, g.user("user_8")?);
    let l = g.create(&u7, "J", 0)?;
    eq!(g.lg(&u8_, l, "member/2/join", None)?["member"][0]["role"], json!("pending"));
    let senders = |g: &Gm| -> R<Vec<Option<u64>>> {
        Ok(arr(&g.lg(&u7, l, "mailboxitem/list?status=unread", None)?["mailBoxItem"]).iter()
            .filter(|m| m["mailBoxItemType"] == json!("join")).map(|m| m["senderId"].as_u64()).collect())
    };
    let unmail = |g: &mut Gm, refix: bool| -> R {
        g.s.stop();
        let db = g.db()?;
        db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = 'mailBoxItem'", [l])?;
        if refix {
            db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'join_mails'", [l])?;
        }
        drop(db);
        g.s.restart()
    };
    unmail(&mut g, true)?;
    eq!(senders(&g)?, vec![Some(u8_.x)], "a request from before mail, after the repair");
    unmail(&mut g, false)?;
    eq!(senders(&g)?, Vec::<Option<u64>>::new(), "the repair runs once");
    eq!(g.lg(&u8_, l, "member/2/join", None)?["member"][0]["role"], json!("pending"));
    eq!(senders(&g)?, vec![Some(u8_.x)], "asked again");
    g.lg(&u8_, l, "member/2/join", None)?;
    eq!(senders(&g)?, vec![Some(u8_.x)], "one mail a request");
    Ok(())
}

/// "Enable CPU and Sim Games vs. Your Team": the game reads team/<t>/teamsettings/info before it flips the setting
/// and gave up when the reply had no record, so the option did nothing and never turned into "Disable".
fn cpu_setting(c: &Ctx) -> R {
    let g = Gm::start(c, &without_player_zero())?;
    let (u7, u8_) = (g.user("user_7")?, g.user("user_8")?);
    let l = g.create(&u7, "S", 0)?;
    g.join(&u7, &u8_, l, 1)?;
    let info = |p: &P, t: i64| g.lg(p, l, &format!("team/{t}/teamsettings/info"), None);
    eq!(info(&u8_, 1)?, json!({"competitionId": l, "teamId": 1, "iscpugameAllowed": false}));
    let set = |p: &P, t: i64, on: bool| g.lg_status(p, l, &format!("team/{t}/teamsettings/update"),
        Some(json!({"competitionId": l, "teamId": t, "iscpugameAllowed": on})));
    eq!(set(&u8_, 1, true)?.0, 200);
    eq!(info(&u7, 1)?["iscpugameAllowed"], json!(true), "the other GMs see it");
    eq!(info(&u7, 0)?["iscpugameAllowed"], json!(false), "per team");
    eq!(set(&u8_, 0, true)?.0, 403, "another team's GM");
    eq!(set(&u7, 1, false)?.0, 200, "the commissioner");
    eq!(info(&u8_, 1)?["iscpugameAllowed"], json!(false));
    Ok(())
}

fn ahl_rights(c: &Ctx) -> R {
    // Failure modes: wrong world-id match, moves away from the roster club (including shared
    // affiliates/loans), changed status/current/extension contract, free-agent history (even
    // signed), unsigned rights, later seasons, duplicate world ids, repeat migration, and a
    // snapshot restore undoing the repair. Missing players must not come back.
    let mut g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let fields = ["contCurrVal", "contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way",
                  "contNeedsEntryLevel", "contMultiYear", "contStatus"];
    let mut clubs: Vec<i64> = vec![2, 0, 80, -1, 1, 3];
    clubs.extend(std::iter::repeat_n(2, fields.len() + 6));
    let (mut originals, mut records): (Vec<Value>, Vec<Value>) = (Vec::new(), Vec::new());
    for (n, club) in clubs.iter().enumerate() {
        let mut p = player(200 + n as i64, *club, 0, 0, 200, 0);
        for f in fields {
            p["bio"][f] = json!(0);
        }
        p["bio"]["worldPlayerID"] = json!(9000 + n);
        p["bio"]["contCurrVal"] = json!(150);
        p["bio"]["contCurrLen"] = json!(2);
        let mut r = p.clone();
        r["bio"]["playerId"] = json!(400 + n);
        r["bio"]["proTeamID"] = json!(-1);
        originals.push(p);
        records.push(r);
    }
    // Clubs 1 and 3 are moves away from the source; a loan on club 3 itself must keep rights.
    originals[4]["bio"]["teamID"] = json!(2);
    originals[5]["bio"]["teamID"] = json!(2);
    let mut loan = player(299, 3, 0, 0, 200, 0);
    loan["bio"] = originals[0]["bio"].clone();
    loan["bio"]["playerId"] = json!(299);
    loan["bio"]["worldPlayerID"] = json!(9099);
    loan["bio"]["teamID"] = json!(3);
    let mut loan_rec = loan.clone();
    loan_rec["bio"]["playerId"] = json!(499);
    loan_rec["bio"]["proTeamID"] = json!(-1);
    originals.push(loan);
    records.push(loan_rec);
    for (i, f) in fields.iter().enumerate() {
        let v = int(&records[6 + i]["bio"][*f]);
        records[6 + i]["bio"][*f] = json!(v + 1);
    }
    let pool_n = 6 + fields.len();
    records[pool_n + 1]["bio"]["proTeamID"] = json!(1);
    originals[pool_n + 2]["bio"]["contStatus"] = json!(-1);
    records[pool_n + 2]["bio"]["contStatus"] = json!(-1);
    originals[pool_n + 3]["bio"].as_object_mut().unwrap().remove("contExVal");
    records[pool_n + 3]["bio"].as_object_mut().unwrap().remove("contExVal");
    let dup = originals[pool_n + 4].clone();
    originals.push(dup);
    records[pool_n + 5]["bio"]["worldPlayerID"] = json!(-1);
    let mut tpl = template();
    tpl["ahlRights"] = json!(1);
    tpl["players"].as_array_mut().unwrap().extend(originals.iter().cloned());

    // The league's players replaced by these records, a free agent history for one, and a
    // pending advance snapshot (taken as tickprocessing/start takes one, before any fix ran).
    g.s.stop();
    {
        let db = g.db()?;
        for r in &records {
            db.execute("INSERT OR REPLACE INTO gmc_docs VALUES (?, 'players', ?, ?)",
                       rusqlite::params![l, int(&r["bio"]["playerId"]).to_string(), r.to_string()])?;
        }
        let pool_id = int(&records[pool_n]["bio"]["playerId"]);
        db.execute("INSERT OR REPLACE INTO gmc_docs VALUES (?, 'freeagent', ?, ?)", rusqlite::params![l, pool_id.to_string(),
                   json!({"playerId": pool_id, "availableStatus": 0, "signedTeamId": 1}).to_string()])?;
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'ahlrights'", [l])?;
        db.execute("INSERT INTO gmc_tick_docs SELECT * FROM gmc_docs WHERE league = ?", [l])?;
        db.execute("INSERT INTO gmc_tick_states SELECT * FROM gmc_states WHERE league = ?", [l])?;
        db.execute("INSERT INTO gmc_tick_info SELECT id, info, ? FROM gmc_leagues WHERE id = ?",
                   rusqlite::params![crate::util::now_unix(), l])?;
    }
    g.set_template(&tpl)?;
    g.s.restart()?;
    let fixed = |g: &Gm| g.count("SELECT COUNT(*) FROM gmc_fixes WHERE league = ? AND name = 'ahlrights'", l);
    // A pending snapshot must not be repaired and then restored over a permanent marker.
    g.lg(&u, l, "info", None)?;
    eq!(fixed(&g)?, 0, "repaired during a pending advance");
    g.lg(&u, l, "tickprocessing/restore", None)?;
    g.lg(&u, l, "info", None)?;
    let saved = g.docs(l, "players")?;
    for (n, p) in records.iter().enumerate() {
        let pid = int(&p["bio"]["playerId"]);
        let b = &saved.get(&pid.to_string()).ok_or_else(|| Fail(format!("player {pid} gone")))?["bio"];
        let want = if n < 4 || pid == 499 { 0 } else { int(&p["bio"]["proTeamID"]) };
        eq!(int(&b["proTeamID"]), want, "record {n}");
        for f in fields {
            eq!(b.get(f), p["bio"].get(f), "record {n} {f}");
        }
    }
    ensure!(!saved.contains_key("200"), "a template player came back");
    eq!(fixed(&g)?, 1);
    // A new league still gets the template's players as they are.
    let l9 = g.create(&u, "New", 0)?;
    let served = g.lg(&u, l9, "player/204/info", None)?["bio"].clone();
    for f in fields.iter().chain(&["proTeamID", "teamID", "worldPlayerID"]) {
        eq!(served.get(*f), originals[4]["bio"].get(*f), "{f}");
    }
    // Done once: the game's later change stays.
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 400, "proTeamID": -1}}]})))?;
    g.lg(&u, l, "info", None)?;
    eq!(g.docs(l, "players")?["400"]["bio"]["proTeamID"], json!(-1));
    // A later season is left alone even with the marker gone.
    g.lg(&u, l, "update", Some(json!({"season": 1})))?;
    g.s.stop();
    g.db()?.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'ahlrights'", [l])?;
    g.s.restart()?;
    g.lg(&u, l, "info", None)?;
    eq!(g.docs(l, "players")?["400"]["bio"]["proTeamID"], json!(-1));
    let _ = &mut g;
    Ok(())
}

fn kind(f: &Value) -> (i64, i64, i64) {
    let k = |n: &str| f.get(n).and_then(Value::as_i64).unwrap_or(0);
    (k("posType"), k("rightSideFlag"), k("restrictedStatus"))
}

fn free_agents(c: &Ctx) -> R {
    let mut g = Gm::start(c, &without_player_zero())?;
    let u = g.user("user_7")?;
    let bio_ids = |v: &Value| arr(&v["players"]).iter().map(|p| int(&p["bio"]["playerId"])).collect::<Vec<_>>();
    // fa/list: the unsigned players (contStatus -1 or 2), paged.
    let l = g.create(&u, "L", 0)?;
    eq!(bio_ids(&g.lg(&u, l, "fa/list?ufa=-1&rfa=2&firstResult=0&maxResults=3", None)?), vec![100, 101, 102]);
    eq!(bio_ids(&g.lg(&u, l, "fa/list?ufa=-1&rfa=2&firstResult=3&maxResults=3", None)?), vec![103, 104]);
    // The pool: every one available, signed by nobody.
    let pool = arr(&g.lg(&u, l, "freeagent/list?firstresult=0&numrecords=150", None)?["freeagent"]);
    eq!(sorted(col(&Value::Array(pool.clone()), "playerId")), vec![100, 101, 102, 103, 104]);
    ensure!(pool.iter().all(|f| f["availableStatus"] == 1 && f["signedTeamId"] == -1), "{pool:?}");
    eq!(pool[0]["salary"], json!(200));
    // Made once: what the game does to it stays.
    g.lg(&u, l, "freeagent/delete", Some(json!({"listPlayerId": [100, 101, 102, 103, 104]})))?;
    eq!(g.lg(&u, l, "freeagent/list", None)?, json!({}));

    // Position and status: 100 C, 101 LW, 102 RW, 103 D, 104 G; 105 an RFA, 106 a prospect a
    // team holds the rights to, 107 one the draft can still pick.
    let l = g.create(&u, "P", 0)?;
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": (0..5).map(|n| json!({"bio": {"playerId": 100 + n, "position": n}}))
        .collect::<Vec<_>>()})))?;
    let mut a = player(0, -1, 1, 0, 200, 2)["bio"].clone();
    a["position"] = json!(3);
    let b = player(0, -1, 1, 0, 200, -1)["bio"].clone();
    let mut d = player(0, -1, -1, 0, 200, -1)["bio"].clone();
    d["isDraftable"] = json!(1);
    let ids = g.lg(&u, l, "player/skater/add", Some(json!({"players": [{"bio": a}, {"bio": b}, {"bio": d}]})))?;
    eq!(ids["playerIds"], json!([105, 106, 107]));
    eq!(bio_ids(&g.lg(&u, l, "fa/list?ufa=-1&rfa=2&firstResult=0&maxResults=100", None)?), vec![100, 101, 102, 103, 104, 105]);
    let want: std::collections::BTreeMap<i64, (i64, i64, i64)> =
        [(100, (0, 0, -1)), (101, (1, 0, -1)), (102, (1, 1, -1)), (103, (2, 0, -1)), (104, (3, 0, -1))].into();
    // The pool made again from the players (as a new league's): stop, drop it and its fixes, start.
    let remake = |g: &mut Gm, old: Option<&[Value]>| -> R<std::collections::BTreeMap<i64, Value>> {
        g.s.stop();
        {
            let db = g.db()?;
            db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = 'freeagent'", [l])?;
            db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name IN ('freeagents', 'freeagentkinds')", [l])?;
            if let Some(old) = old {
                for f in old {
                    db.execute("INSERT INTO gmc_docs VALUES (?, 'freeagent', ?, ?)",
                               rusqlite::params![l, int(&f["playerId"]).to_string(), f.to_string()])?;
                }
                db.execute("INSERT INTO gmc_fixes VALUES (?, 'freeagents')", [l])?;
            }
        }
        g.s.restart()?;
        Ok(arr(&g.lg(&u, l, "freeagent/list", None)?["freeagent"]).into_iter().map(|f| (int(&f["playerId"]), f)).collect())
    };
    let pool = remake(&mut g, None)?;
    eq!(pool.iter().map(|(k, f)| (*k, kind(f))).collect::<std::collections::BTreeMap<_, _>>(), want);
    // A pool made before: fixed once; a status the game gave is kept.
    let before = |k: i64| [0, 0, 0, 1, 2][(k - 100) as usize];
    let mut old: Vec<Value> = pool.iter().map(|(k, f)| {
        let mut f = f.clone();
        f["posType"] = json!(before(*k));
        f["rightSideFlag"] = json!(0);
        f["restrictedStatus"] = json!(if *k == 100 { 2 } else { 0 });
        f
    }).collect();
    let mut rfa = old[1].clone();
    rfa["playerId"] = json!(105);
    rfa["posType"] = json!(1);
    rfa["restrictedStatus"] = json!(2);
    let mut gone = old[1].clone();
    gone["playerId"] = json!(999);
    old.push(rfa);
    old.push(gone);
    let pool = remake(&mut g, Some(&old))?;
    let mut want2 = want.clone();
    want2.insert(100, (0, 0, 2));
    want2.insert(105, (2, 0, 2));
    want2.insert(999, (0, 0, 0));
    eq!(pool.iter().map(|(k, f)| (*k, kind(f))).collect::<std::collections::BTreeMap<_, _>>(), want2);
    let mut f101 = pool[&101].clone();
    f101["posType"] = json!(0);
    g.lg(&u, l, "freeagent/update", Some(json!({"freeagent": [f101]})))?;
    let list = arr(&g.lg(&u, l, "freeagent/list", None)?["freeagent"]);
    eq!(list.iter().find(|f| f["playerId"] == 101).map(kind).map(|k| k.0), Some(0));
    Ok(())
}

fn released_free_agents(c: &Ctx) -> R {
    let mut g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let pool = |g: &Gm| -> R<std::collections::BTreeMap<i64, Value>> {
        Ok(arr(&g.lg(&u, l, "freeagent/list", None)?["freeagent"]).into_iter().map(|f| (int(&f["playerId"]), f)).collect())
    };
    eq!(pool(&g)?.keys().copied().collect::<Vec<_>>(), vec![100, 101, 102, 103, 104]);
    // The game releases player 10 as it advances (over the 50-contract limit): unsigned, his old deal kept;
    // player 11 only changes position.
    g.lg(&u, l, "player/update/skaters", Some(json!({"players": [
        {"bio": {"playerId": 10, "teamID": -1, "proTeamID": -1, "contStatus": -1, "contCurrLen": 3}},
        {"bio": {"playerId": 11, "position": 3}}]})))?;
    let now = pool(&g)?;
    eq!(now.keys().copied().collect::<Vec<_>>(), vec![10, 100, 101, 102, 103, 104]);
    eq!((now[&10]["availableStatus"].clone(), now[&10]["signedTeamId"].clone(), now[&10]["sortPosition"].clone()),
        (json!(1), json!(-1), json!(5)));
    // Players released before this: their records made once at the next request; a record the game marked
    // signed stays.
    let mut signed = now[&100].clone();
    signed["availableStatus"] = json!(0);
    g.lg(&u, l, "freeagent/update", Some(json!({"freeagent": [signed]})))?;
    {
        let db = g.db()?;
        db.execute("DELETE FROM gmc_docs WHERE league = ? AND coll = 'freeagent' AND key = '10'", [l])?;
        db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'releasedfreeagents'", [l])?;
    }
    g.s.restart()?;
    let now = pool(&g)?;
    eq!(now.keys().copied().collect::<Vec<_>>(), vec![10, 100, 101, 102, 103, 104]);
    eq!(now[&100].get("availableStatus").cloned().unwrap_or(json!(0)), json!(0));
    Ok(())
}

fn cpu_trade(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let items = json!([{"teamid": 0, "playerid": 0, "itemType": 1}, {"teamid": 1, "playerid": 10, "itemType": 1}]);
    let offer = json!({"mailBoxItemId": -1, "mailBoxItemType": "", "locString": "TXT_UNICORN_TRADE", "senderId": -1,
                       "competitionId": 0, "status": "", "metaData": items.to_string()});
    let item = g.lg(&u, l, "trades/cpu/add", Some(offer))?;
    eq!((int(&item["mailBoxItemId"]), item["mailBoxItemType"].clone(), item["senderId"].as_u64()),
        (1, json!("trade_gm_accept"), Some(1)), "sent by the commissioner, member 1");
    let accepted = || g.lg(&u, l, "mailboxitem/list?mailBoxItemType=trade_accept", None);
    g.lg(&u, l, "mailboxitem/processtick?endoftick=true", Some(json!({"listString": ["waiver_request"]})))?;
    eq!(accepted()?, json!({}));
    // The advance's processtick makes it trade_accept; the advance lists those.
    g.lg(&u, l, "mailboxitem/processtick?endoftick=true",
         Some(json!({"listString": ["fa_offer_accept", "trade_request", "trade_gm_accept"]})))?;
    let done = arr(&accepted()?["mailBoxItem"]);
    eq!(done.iter().map(|m| (int(&m["mailBoxItemId"]), serde_json::from_str::<Value>(m["metaData"].as_str().unwrap_or(""))
        .unwrap_or(Value::Null))).collect::<Vec<_>>(), vec![(1, items)]);
    eq!(arr(&g.lg(&u, l, "mailboxitem/list", None)?["mailBoxItem"]).len(), 1); // in its place
    // A GM's offer, accepted by the other GM (its sender may not: gmc.trade_offer_recipients).
    let u9 = g.user("user_9")?;
    let m9 = int(&g.join(&u, &u9, l, 1)?["id"]);
    let offer = g.lg(&u, l, "trades/add", Some(json!({"recipientId": m9, "metaData": "[]"})))?;
    eq!(offer["mailBoxItemType"], json!("trade_request"));
    g.lg(&u9, l, &format!("trades/{}/accept", int(&offer["mailBoxItemId"])), None)?;
    let m = arr(&g.lg(&u, l, "mailboxitem/list", None)?["mailBoxItem"]);
    eq!(m.iter().find(|x| x["mailBoxItemId"] == offer["mailBoxItemId"]).map(|x| x["mailBoxItemType"].clone()),
        Some(json!("trade_gm_accept")));
    Ok(())
}

/// A trade offer sent to another GM lands in that GM's mailbox: the recipient is the member id the game
/// sent, the asker is the sender, and the mail is unread so the hub's `status=unread` fetch shows it.
fn trade_mailbox(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u7 = g.user("user_7")?;
    let l = g.create(&u7, "L", 0)?;
    let u9 = g.user("user_9")?;
    let m9 = g.join(&u7, &u9, l, 1)?;
    let m9id = int(&m9["id"]);
    let items = json!([{"teamid": 0, "playerid": 0, "itemType": 1}, {"teamid": 1, "playerid": 10, "itemType": 1}]);
    let offer = json!({"mailBoxItemId": -1, "mailBoxItemType": "", "locString": "TXT_UNICORN_TRADE",
                       "senderId": -1, "recipientType": "", "recipientId": m9id, "status": "",
                       "metaData": items.to_string()});
    let item = g.lg(&u7, l, "trades/add", Some(offer))?;
    eq!(item["mailBoxItemType"].clone(), json!("trade_request"));
    eq!(int(&item["recipientId"]), m9id, "the recipient is the member the game named");
    let m7 = int(&g.lg(&u7, l, "member/info", None)?["member"][0]["id"]);
    eq!(int(&item["senderId"]), m7, "the asker's member id is the sender (the mailbox names him by it)");
    eq!(item["status"].clone(), json!("unread"), "unread: the hub only fetches status=unread");
    let mid = int(&item["mailBoxItemId"]);
    let inbox = arr(&g.lg(&u9, l, "mailboxitem/list?status=unread", None)?["mailBoxItem"]);
    ensure!(inbox.iter().any(|m| int(&m["mailBoxItemId"]) == mid), "the recipient's unread mailbox: {inbox:?}");
    let all = arr(&g.lg(&u9, l, "mailboxitem/list", None)?["mailBoxItem"]);
    ensure!(all.iter().any(|m| int(&m["mailBoxItemId"]) == mid), "a plain list has the offer");
    Ok(())
}

/// The waiver the game posts at the end of a tick (waiver/add) is a mail item to the member it names
/// (the commissioner), of the type the game's own processtick lists (waiver_request). It was
/// unhandled, so no waiver ever reached a mailbox.
fn waiver_mail(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let commish = &g.lg(&u, l, "member/info", None)?["member"][0];
    let cid = int(&commish["id"]);
    let body = json!({"mailBoxItemId": -1, "mailBoxItemType": "", "locString": "TXT_UNICORN_WAIVER",
                      "senderType": "", "senderId": -1, "recipientType": "", "recipientId": cid,
                      "status": "", "metaData": json!([{"teamid": 0, "playerid": 0}]).to_string()});
    let item = g.lg(&u, l, "waiver/add?endoftick=true", Some(body))?;
    eq!(item["mailBoxItemType"].clone(), json!("waiver_request"), "the type the game's processtick lists");
    eq!(int(&item["recipientId"]), cid, "the recipient is the member the game named");
    eq!(int(&item["senderId"]), cid, "the asker's member id is the sender (the mailbox names him by it)");
    eq!(item["status"].clone(), json!("unread"), "unread: the hub only fetches status=unread");
    let listed = arr(&g.lg(&u, l, "mailboxitem/list?mailBoxItemType=waiver_request", None)?["mailBoxItem"]);
    ensure!(listed.iter().any(|m| int(&m["mailBoxItemId"]) == int(&item["mailBoxItemId"])),
            "the waiver is in the mailbox: {listed:?}");
    Ok(())
}

/// "Build an AI File" (teambyaisettings): the game loads a team's strategy from info and saves it from
/// update. Both were unhandled, so the upload was never stored nor served and the screen opened on
/// defaults every time. The strategy is stored in `strategies` (what teamstrategy/list serves).
fn build_your_ai(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    // the template seeds team 0's strategy; info serves it for this league
    let info = g.lg(&u, l, "team/0/teambyaisettings/info", None)?;
    eq!((int(&info["teamId"]), int(&info["defense"]), int(&info["competitionId"])), (0, 1, l), "the template's");
    // the GM saves a new strategy: it is stored and served back
    let body = json!({"teamId": 0, "competitionId": 0, "name": "Mine", "defense": 5, "oz_forecheck": 2});
    eq!(g.lg(&u, l, "team/0/teambyaisettings/update", Some(body))?, json!({}));
    let saved = g.lg(&u, l, "team/0/teambyaisettings/info", None)?;
    eq!((saved["name"].clone(), int(&saved["defense"]), int(&saved["oz_forecheck"]), int(&saved["competitionId"])),
        (json!("Mine"), 5, 2, l), "the saved strategy comes back");
    // teamstrategy/list serves the same record
    let listed = arr(&g.lg(&u, l, "teamstrategy/list", Some(json!({"listTeamId": [0]})))?["teamstrategy"]);
    eq!(listed.len(), 1);
    eq!(int(&listed[0]["defense"]), 5, "the saved strategy is what the list serves");
    // a team nobody saved has no record (the game opens the screen on defaults)
    eq!(g.lg(&u, l, "team/2/teambyaisettings/info", None)?, json!({}));
    // only the team's GM (or the commissioner) may save it
    let u9 = g.user("user_9")?;
    g.join(&u, &u9, l, 1)?;
    eq!(g.lg_status(&u9, l, "team/0/teambyaisettings/update", Some(json!({"teamId": 0, "defense": 9})))?.0,
        403, "user 9 runs team 1, not team 0");
    eq!(g.lg_status(&u9, l, "team/1/teambyaisettings/update", Some(json!({"teamId": 1, "defense": 9})))?.0, 200);
    Ok(())
}

fn many_leagues(c: &Ctx) -> R {
    // More leagues than stay parsed in memory (CACHED_LEAGUES 6): the first still answers right.
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let mut leagues = Vec::new();
    for n in 0..8 {
        leagues.push(g.create(&u, &format!("L{n}"), 0)?);
    }
    g.lg(&u, leagues[0], "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 0, "jersey": 5}}]})))?;
    for &l in &leagues {
        eq!(arr(&g.lg(&u, l, "team/0/players", None)?["players"]).len(), 4);
    }
    eq!(arr(&g.lg(&u, leagues[0], "team/0/players", None)?["players"]).len(), 4);
    eq!(g.lg(&u, leagues[0], "player/0/info", None)?["bio"]["jersey"], json!(5));
    ensure!(g.lg(&u, leagues[1], "player/0/info", None)?["bio"].get("jersey").is_none());
    Ok(())
}

/// Leagues nobody asks for are forgotten (LEAGUE_IDLE, here 3 s) and read again as they were stored. What can go
/// wrong: they stay in memory (production kept 100 MB of six, 2026-12-26), one comes back without its last
/// changes, or a request fails as its league goes. Every other gmc check with RINKSIDE_TEST_LEAGUE_IDLE_MS=5 in
/// the environment covers the last two for each kind of request.
fn idle_leagues(c: &Ctx) -> R {
    // As many players as a real league, each record about as long.
    let mut t = template();
    let players = t["players"].as_array_mut().expect("the template's players");
    for pid in 1000..5400 {
        let mut p = player(pid, -1, -1, 0, 200, 0);
        for k in 0..150 {
            p["attributesSkater"][format!("p_attribute_{k}")] = json!(k % 90);
        }
        players.push(p);
    }
    let mut imp = c.imp.clone();
    imp.env.push(("RINKSIDE_TEST_LEAGUE_IDLE_MS".into(), "3000".into()));
    let g = Gm::start(&Ctx { imp, other: None }, &t)?;
    let u = g.user("user_7")?;
    let leagues = (0..4).map(|n| g.create(&u, &format!("L{n}"), 0)).collect::<R<Vec<_>>>()?;
    let ask = |l: i64| -> R<Value> { g.lg(&u, l, "player/1000/info", None) };
    for &l in &leagues {
        g.lg(&u, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": 1000, "jersey": l}}]})))?;
    }
    let before = leagues.iter().map(|&l| ask(l)).collect::<R<Vec<_>>>()?;
    let anon = |g: &Gm| -> f64 {
        let status = g.s.pid().and_then(|p| std::fs::read_to_string(format!("/proc/{p}/status")).ok()).unwrap_or_default();
        status.lines().find_map(|l| l.strip_prefix("RssAnon:")?.split_whitespace().next()?.parse::<f64>().ok()).unwrap_or(0.0) / 1024.0
    };
    let held = anon(&g);
    std::thread::sleep(Duration::from_secs(8));
    let left = anon(&g);
    let at = Instant::now();
    let again = ask(leagues[0])?;
    let (first, one) = (at.elapsed(), anon(&g));
    println!("     idle leagues: {held:.0} MB with 4 leagues, {left:.0} MB with none, {one:.0} MB with one read again in {} ms", first.as_millis());
    eq!(again, before[0]);
    for (l, b) in leagues.iter().zip(&before) {
        eq!(&ask(*l)?, b);
        eq!(b["bio"]["jersey"], json!(l));
    }
    // Read from /proc: Linux only. The parsed template goes later (TEMPLATE_IDLE).
    ensure!(held == 0.0 || held - left > 0.5 * (held - left + 3.0 * (one - left)), "{held:.0} MB, {left:.0} MB after the leagues went idle");
    ensure!(first < Duration::from_secs(3), "the first request after took {first:?}");
    Ok(())
}

/// The website's results: a played game once, with its teams and GMs; never one an advance simulated.
fn results(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let (u, v) = (g.user("user_7")?, g.user("user_8")?);
    let l = g.create(&u, "Shown", 0)?;
    g.join(&u, &v, l, 1)?;
    let day = |home: i64, away: i64, day: i64| json!({"league": 0, "homeTeamId": home, "awayTeamId": away, "year": 2015, "month": 8, "day": day});
    g.lg(&u, l, "schedule/add/games", Some(json!({"schedule": [day(0, 1, 10), day(1, 2, 11), day(2, 0, 12)]})))?;
    let ids: Vec<i64> = g.docs(l, "schedule")?.values().map(|d| int(&d["gameId"])).collect();
    ensure!(ids.len() >= 3, "{ids:?}");
    let score = |p: &P, game: i64, home: i64, away: i64| g.lg(p, l, &format!("periodType/season/game/{game}/boxscore/update"),
        Some(json!({"gameresult": {"gameid": game, "id": game, "scorehome": home, "scoreaway": away, "otgame": (home - away == 1) as i64}})));
    let shown = || -> R<Vec<Value>> { Ok(arr(&g.s.get("/api/results")?.1["results"])) };
    eq!(shown()?, Vec::<Value>::new());
    // Both copies send the game; then the commissioner's advance simulates one, and is undone.
    score(&v, ids[0], 3, 2)?;
    score(&u, ids[0], 3, 2)?;
    g.lg(&u, l, "tickprocessing/start", None)?;
    score(&u, ids[1], 5, 1)?;
    g.lg(&u, l, "tickprocessing/restore", None)?;
    // One against a CPU team, played for real.
    score(&u, ids[2], 1, 4)?;
    let got = shown()?;
    eq!(got.len(), 2, "{got:?}");
    let (cpu, both) = (&got[0], &got[1]);
    eq!((both["mode"].clone(), both["home"]["player"].clone(), both["away"]["player"].clone(), both["home_score"].clone(), both["away_score"].clone(), both["overtime"].clone()),
        (json!("gmc"), json!("user_7"), json!("user_8"), json!(3), json!(2), json!(true)));
    eq!((cpu["home"]["cpu"].clone(), cpu["away"]["player"].clone(), cpu["away_score"].clone()), (json!(true), json!("user_7"), json!(4)));
    Ok(())
}

fn box_scores(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let mut bx = json!({"hometeamstats": {"team_id": 0, "year": 0, "league": 0, "reg_w": 1},
                        "awayteamstats": {"team_id": 1, "year": 0, "league": 0, "reg_l": 1},
                        "homeplayerstats": [{"playerId": 0, "team": 0, "year": 0, "league": 0, "type": 1, "goals": 2}],
                        "awayplayerstats": [{"playerId": 10, "team": 1, "year": 0, "league": 0, "type": 1, "goals": 0}]});
    g.lg(&u, l, "periodType/season/game/0/boxscore/update", Some(bx.clone()))?;
    bx["hometeamstats"]["reg_w"] = json!(2);
    bx["gameresult"] = json!({"gameid": 1, "id": 1, "scorehome": 3, "scoreaway": 1, "ppchanceshome": 2});
    g.lg(&u, l, "periodType/season/game/1/boxscore/update", Some(bx))?;
    let played = arr(&g.lg(&u, l, "stats/game/list", Some(json!({"gamestats": [{"gameId": 1}, {"gameId": 2}]})))?["gamestats"]);
    eq!(played.iter().map(|x| (int(&x["gameId"]), int(&x["scorehome"]), int(&x["pphome"]))).collect::<Vec<_>>(), vec![(1, 3, 2)]);
    let teams = |keys: Value, period: &str| -> R<Vec<(i64, i64, i64)>> {
        let v = g.lg(&u, l, &format!("stats/team/key/periodType/{period}"), Some(json!({"consoleKeys": keys})))?;
        let mut out: Vec<_> = arr(&v["stats"]).iter().map(|t| (int(&t["team_id"]), t["year"].as_i64().unwrap_or(0),
            t["reg_w"].as_i64().unwrap_or(0))).collect();
        out.sort();
        Ok(out)
    };
    eq!(teams(json!([0, 150]), "season")?, vec![(0, 0, 2), (1, 0, 0)]);
    eq!(g.lg(&u, l, "stats/team/key/periodType/playoffs", Some(json!({"consoleKeys": [0]})))?, json!({}));
    eq!(g.lg(&u, l, "stats/team/key/150/periodType/season", None)?["team_id"], json!(1));
    // Season 2 (year 1): keys + 6, and season 1's records are not in its reply.
    let box2 = json!({"hometeamstats": {"team_id": 0, "year": 1, "league": 0, "reg_w": 7},
                      "awayteamstats": {"team_id": 1, "year": 1, "league": 0, "reg_l": 7}});
    g.lg(&u, l, "periodType/season/game/2/boxscore/update", Some(box2))?;
    eq!(teams(json!([6, 156]), "season")?, vec![(0, 1, 7), (1, 1, 0)]);
    eq!(teams(json!([0, 150]), "season")?.iter().map(|t| (t.0, t.1)).collect::<Vec<_>>(), vec![(0, 0), (1, 0)]);
    let ps = g.lg(&u, l, "stats/player/periodType/season/year/0/type/single?league=0", Some(json!({})))?;
    eq!(sorted(col(&ps["stats"], "playerId")), vec![0, 10]);
    eq!(g.lg(&u, l, "stats/player/10/periodType/season", None)?["playerId"], json!(10));

    // Both copies of a played game send its box score: the first counts.
    let l = g.create(&u, "Once", 0)?;
    let bx = |wins: i64, goals: i64, game: i64| json!({
        "hometeamstats": {"team_id": 9, "year": 0, "league": 0, "reg_w": wins, "reg_gf": 3 * wins},
        "awayteamstats": {"team_id": 24, "year": 0, "league": 0, "reg_l": wins},
        "homeplayerstats": [{"playerId": 5, "team": 9, "year": 0, "league": 0, "type": 1, "goals": goals}],
        "gameresult": {"gameid": game, "id": game, "scorehome": 3, "scoreaway": 0}});
    g.lg(&u, l, "periodType/season/game/19/boxscore/update", Some(bx(1, 2, 19)))?;
    g.lg(&u, l, "periodType/season/game/19/boxscore/update", Some(bx(2, 4, 19)))?;
    let v = g.lg(&u, l, "stats/team/key/periodType/season", Some(json!({"consoleKeys": [1350, 3600]})))?;
    let mut t: Vec<_> = arr(&v["stats"]).iter().map(|t| (int(&t["team_id"]), t["reg_w"].as_i64().unwrap_or(0),
        t["reg_l"].as_i64().unwrap_or(0), t["reg_gf"].as_i64().unwrap_or(0))).collect();
    t.sort();
    eq!(t, vec![(9, 1, 0, 3), (24, 0, 1, 0)]);
    let ps = arr(&g.lg(&u, l, "stats/player/periodType/season/year/0/type/single?league=0", Some(json!({})))?["stats"]);
    eq!(ps.iter().map(|p| (int(&p["playerId"]), int(&p["goals"]))).collect::<Vec<_>>(), vec![(5, 2)]);
    g.lg(&u, l, "periodType/season/game/20/boxscore/update", Some(bx(2, 4, 20)))?;
    eq!(g.lg(&u, l, "stats/team/key/1350/periodType/season", None)?["reg_w"], json!(2));
    // stats/game/delete empties the played games.
    g.lg(&u, l, "stats/game/delete", None)?;
    eq!(g.lg(&u, l, "stats/game/list", Some(json!({})))?["gamestats"], json!([]));

    // A traded player has one line per kind, his new team's, except in the split.
    let l = g.create(&u, "Trade", 0)?;
    for (game, team, goals) in [(0, 0, 2), (1, 1, 3)] {
        g.lg(&u, l, &format!("periodType/season/game/{game}/boxscore/update"), Some(json!({"homeplayerstats": [
            {"playerId": 0, "team": team, "year": 0, "league": 0, "type": 1, "games": game + 1, "goals": goals}]})))?;
    }
    for k in ["single", "aggregate"] {
        let one = arr(&g.lg(&u, l, &format!("stats/player/periodType/season/year/0/type/{k}?league=0"),
                            Some(json!({"listPlayerId": [0]})))?["stats"]);
        eq!(one.iter().map(|p| (int(&p["team"]), int(&p["goals"]))).collect::<Vec<_>>(), vec![(1, 3)], "{k}");
    }
    let split = g.lg(&u, l, "stats/player/periodType/season/year/0/type/split?league=0", Some(json!({"listPlayerId": [0]})))?;
    eq!(sorted(col(&split["stats"], "team")), vec![0, 1]);
    Ok(())
}

/// A verified game in the tunnel for a player.
fn game(g: &Gm, p: &P) -> R<Game> {
    Game::join(g.s.tunnel_port, p.x, &p.ticket)
}

/// INVITE (7) from `from` to `to`: the INVITE-ACK status.
fn invite(from: &Game, to: u64, id: u32) -> R<u8> {
    let mut b = id.to_le_bytes().to_vec();
    b.extend_from_slice(&to.to_le_bytes());
    b.push(0);
    from.send(7, &b)?;
    loop {
        let d = from.expect(9).or_else(|_| from.expect(9))?;
        if u32_at(&d, 8) == id {
            return Ok(d[12]);
        }
    }
}

/// MESSAGE (14): returns (ack status, the league named in what `to_game` got, if it got one).
fn message(from: &Game, to: &Game, id: u32, text: &str) -> R<(u8, Option<String>)> {
    let mut b = id.to_le_bytes().to_vec();
    b.extend_from_slice(&to.xuid.to_le_bytes());
    b.extend_from_slice(&(text.len() as u16).to_le_bytes());
    b.extend_from_slice(text.as_bytes());
    from.send(14, &b)?;
    let ack = from.expect(9)?;
    eq!(u32_at(&ack, 8), id);
    let league = match to.recv_within(Duration::from_millis(500)) {
        Some(d) if d.len() >= 38 && d[4] == 15 => {
            eq!((u32_at(&d, 8), u64_at(&d, 12)), (id, from.xuid));
            let n = u16_at(&d, 36) as usize;
            eq!(String::from_utf8_lossy(&d[38..38 + n]), text);
            let m = d[38 + n] as usize;
            let _ = name_at(&d, 20, 16);
            Some(String::from_utf8_lossy(&d[39 + n..39 + n + m]).into_owned())
        }
        _ => None,
    };
    Ok((ack[12], league))
}

fn befriend(g: &Gm, a: &P, an: &str, b: &P, bn: &str) -> R {
    g.s.post_t("/api/friends", json!({"username": bn}), &a.token)?;
    g.s.post_t("/api/friends", json!({"username": an}), &b.token)?;
    Ok(())
}

fn members(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let (u7, u8_, u9) = (g.user("user_7")?, g.user("user_8")?, g.user("user_9")?);
    let l = g.create(&u7, "L", 0)?;
    // Not invited: a join request in the commissioner's mailbox; the asker is not yet a member.
    eq!(g.lg(&u8_, l, "member/2/join", None)?["member"][0]["role"], json!("pending"));
    ensure!(!arr(&g.lg(&u7, l, "member/list", None)?["member"]).iter().any(|m| m["personaid"].as_u64() == Some(u8_.x)));
    eq!(arr(&g.as_(&u8_, "global/competition/list?memberOnly=true", None)?["competition"]).len(), 0);
    let mail = arr(&g.lg(&u7, l, "mailboxitem/list?mailBoxItemType=join", None)?["mailBoxItem"]);
    eq!(mail.iter().map(|m| (m["senderId"].as_u64(), m["recipientType"].clone(), m["metaData"].clone())).collect::<Vec<_>>(),
        vec![(Some(u8_.x), json!("commish"), json!("2"))]);
    eq!(g.lg(&u8_, l, "mailboxitem/list?mailBoxItemType=join", None)?, json!({}), "only the commissioner sees it");
    let mid = int(&mail[0]["mailBoxItemId"]);
    eq!(g.lg_status(&u8_, l, &format!("member/{mid}/approve"), None)?.0, 403);
    // Declined (its mail deleted): gone. Accepted: a GM, and the mail is gone.
    g.lg(&u9, l, "member/3/join", None)?;
    let mail9 = arr(&g.lg(&u7, l, "mailboxitem/list?mailBoxItemType=join", None)?["mailBoxItem"]);
    let m9 = mail9.iter().find(|m| m["senderId"].as_u64() == Some(u9.x)).map(|m| int(&m["mailBoxItemId"])).unwrap_or(-1);
    g.lg(&u7, l, &format!("mailboxitem/{m9}/delete"), None)?;
    eq!(g.count("SELECT COUNT(*) FROM gmc_members WHERE league = ?", l)?, 2, "u7 and u8's request");
    g.lg(&u7, l, &format!("member/{mid}/approve"), None)?;
    eq!(g.lg(&u7, l, "mailboxitem/list?mailBoxItemType=join", None)?, json!({}));
    let joined = g.lg(&u8_, l, "member/2/join", None)?["member"][0].clone(); // team 2
    eq!((joined["personaid"].as_u64(), joined["role"].clone(), joined["teamid"].clone()), (Some(u8_.x), json!("gm"), json!(2)));
    // League Members asks for a team's one member with role=player (Kick and Leave need exactly one), from its
    // cache of the whole list when it has one: every team member is also listed as a "player".
    let players = arr(&g.lg(&u7, l, "member/list?teamId=0&role=player", None)?["member"]);
    eq!(players.iter().map(|m| (m["personaid"].as_u64(), m["role"].clone())).collect::<Vec<_>>(), vec![(Some(u7.x), json!("player"))]);
    let mut listed: Vec<(Option<u64>, String)> = arr(&g.lg(&u7, l, "member/list", None)?["member"]).iter()
        .map(|m| (m["personaid"].as_u64(), m["role"].as_str().unwrap_or_default().to_string())).collect();
    listed.sort();
    let mut want = vec![(Some(u7.x), "commish"), (Some(u7.x), "gm"), (Some(u7.x), "player"), (Some(u8_.x), "gm"), (Some(u8_.x), "player")]
        .into_iter().map(|(p, r)| (p, r.to_string())).collect::<Vec<_>>();
    want.sort();
    eq!(listed, want);
    let creator = g.lg(&u7, l, "member/list?role=commish", None)?["member"][0]["personaid"].as_u64();
    eq!(creator, Some(u7.x));
    // League mates may invite each other in the tunnel, friends or not; others may not.
    let (g7, g8, g9) = (game(&g, &u7)?, game(&g, &u8_)?, game(&g, &u9)?);
    crate::util::sleep_ms(200);
    eq!(invite(&g8, u7.x, 1)?, 0);
    let got = g7.expect(8)?;
    eq!(u64_at(&got, 12), u8_.x);
    eq!(invite(&g8, u9.x, 2)?, 2);
    g9.silent()?;
    // The commissioner's own records: the GM's (team menus), then the commissioner's (Advance).
    let roles: Vec<Value> = arr(&g.lg(&u7, l, "member/info", None)?["member"]).iter().map(|m| m["role"].clone()).collect();
    eq!(roles, vec![json!("gm"), json!("commish")]);
    let jid = int(&joined["id"]);
    g.lg(&u7, l, &format!("member/{jid}/team/1/update/role/gm"), None)?;
    eq!(sorted(col(&g.lg(&u7, l, "member/list?role=gm", None)?["member"], "teamid")), vec![0, 1]);
    eq!(g.lg(&u7, l, "info", None)?["competition"]["mbrs"], json!(2));
    eq!(arr(&g.as_(&u8_, "global/competition/list?memberOnly=true", None)?["competition"]).len(), 1);
    g.lg(&u8_, l, "member/-1/team/1/isCpugame/true/gameStarted/update", None)?;
    g.lg(&u8_, l, "member/-1/team/1/isCpugame/true/gameEnded/update", None)?;
    g.lg(&u7, l, &format!("member/{jid}/team/1/isCpugame/false/gameStarted/update"), None)?;
    let me = g.lg(&u8_, l, "member/info", None)?["member"][0].clone();
    eq!((int(&me["countcpugamestarted"]), int(&me["countcpugameended"]), int(&me["counthumangamestarted"])), (1, 1, 1));
    eq!(g.lg(&u7, l, &format!("member/{jid}/info"), None)?["member"][0]["personaid"].as_u64(), Some(u8_.x));
    eq!(g.lg_status(&u9, l, &format!("member/{jid}/delete"), None)?.0, 403, "not a member");
    g.lg(&u7, l, &format!("member/{jid}/delete"), None)?; // kicked
    eq!(g.lg(&u7, l, "info", None)?["competition"]["mbrs"], json!(1));
    eq!(g.lg(&u8_, l, "member/2/join", None)?["member"][0]["role"], json!("pending"), "kicked: asks again");
    // A join request waits for the commissioner's approval.
    eq!(g.lg(&u9, l, "member/3/join", None)?["member"][0]["role"], json!("pending"));
    eq!(g.lg(&u7, l, "info", None)?["competition"]["mbrs"], json!(1));
    g.join(&u7, &u9, l, 3)?;
    eq!(g.lg(&u7, l, "info", None)?["competition"]["mbrs"], json!(2));
    let roles: Vec<(u64, Value)> = arr(&g.lg(&u7, l, "member/list?teamId=3", None)?["member"]).iter()
        .map(|m| (m["personaid"].as_u64().unwrap_or(0), m["role"].clone())).collect();
    eq!(roles, vec![(u9.x, json!("gm")), (u9.x, json!("player"))]);
    // A rename: the game keeps signing in with the sign-up name's XUID (Accounts.xuid, id_name).
    // The league persona is the sign-up name's XUID too, so a renamed member keeps their leagues.
    eq!(g.s.post_t("/api/account/username", json!({"username": "user_19"}), &u9.token)?.0, 200);
    let t2 = g.s.ticket(&u9.token, json!({}))?;
    let mine = g.req("global/competition/list?memberOnly=true", None, &[("X-RinkSide-Ticket", &t2)])?.1;
    eq!(arr(&mine["competition"]).len(), 1, "the renamed member's leagues: {mine}");
    Ok(())
}

fn who_may_write(c: &Ctx) -> R {
    // Reads are open to anyone signed in; writes need a member; the advance, settings, approvals,
    // kicks and role changes need the commissioner; a player makes at most 10 leagues.
    let g = Gm::start(c, &template())?;
    let (boss, gm, stranger) = (g.user("user_1")?, g.user("user_2")?, g.user("user_3")?);
    let l = g.create(&boss, "L", 0)?;
    eq!(g.lg_status(&stranger, l, "info", None)?.0, 200, "a read");
    eq!(g.lg_status(&stranger, l, "player/0/update", Some(json!({"bio": {"playerId": 0, "jersey": 9}})))?,
        (403, json!({"error": "not a member of this league"})));
    eq!(g.lg_status(&stranger, l, "tickprocessing/start", None)?.0, 403);
    let joined = g.join(&boss, &gm, l, 1)?;
    eq!(g.lg_status(&gm, l, "player/0/update", Some(json!({"bio": {"playerId": 0, "jersey": 9}})))?.0, 200, "a member writes");
    for (path, body) in [("update", Some(json!({"season": 1}))), ("settings/update", Some(json!({"ispublic": false}))),
                         ("tickprocessing/start", None), ("schedule/delete", None),
                         (&*format!("member/{}/team/1/update/role/commish", int(&joined["id"])), None)] {
        eq!(g.lg_status(&gm, l, path, body)?, (403, json!({"error": "commissioner only"})), "{path}");
    }
    eq!(g.lg_status(&boss, l, "settings/update", Some(json!({"ispublic": false})))?.0, 200);
    // A GM may remove himself.
    eq!(g.lg_status(&gm, l, &format!("member/{}/delete", int(&joined["id"])), None)?.0, 200);
    eq!(g.lg(&boss, l, "info", None)?["competition"]["mbrs"], json!(1));
    // MAX_LEAGUE_NAME 64, MAX_LEAGUES_EACH 10.
    let add = |name: String| g.req("protected/global/competition/add", Some(&json!({"name": name, "teamid": 0})),
                                   &[("X-RinkSide-Ticket", &boss.ticket)]);
    eq!(add("x".repeat(65))?, (403, json!({"error": "no more leagues"})));
    for i in 1..10 {
        eq!(add(format!("L{i}"))?.0, 200, "league {i}");
    }
    eq!(add("L10".into())?, (403, json!({"error": "no more leagues"})));
    eq!(g.req("protected/global/competition/add", Some(&json!({"name": "Mine", "teamid": 0})),
              &[("X-RinkSide-Ticket", &gm.ticket)])?.0, 200, "another player still may");
    Ok(())
}

const INVITE_TEXT: &str = "I would like to notify you to play NHL GM Connected with me by joining my new league L.";

fn invites(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let names = ["user_5", "user_7", "user_8", "user_9", "user_10", "user_11", "user_12"];
    let mut us = Vec::new();
    for n in names {
        us.push(g.user(n)?);
    }
    let (u5, u7, u8_, u9, u10, u11, u12) = (&us[0], &us[1], &us[2], &us[3], &us[4], &us[5], &us[6]);
    let l = g.create(u7, "L", 0)?;
    g.lg(u7, l, "settings/update", Some(json!({"ispublic": false})))?;
    eq!(g.lg(u7, l, "settings/info", None)?["ispublic"], json!(false));
    let other = g.create(u5, "Other", 1)?;
    // Not invited: a join request (pending).
    eq!(g.lg(u8_, l, "member/2/join", None)?["member"][0]["role"], json!("pending"));
    // The commissioner invites 8 (a pending member: a league mate) and 9 (a friend) with the
    // game's message, which names the league: 8's waiting request is taken, 9 joins as a GM.
    befriend(&g, u7, "user_7", u9, "user_9")?;
    befriend(&g, u5, "user_5", u10, "user_10")?;
    befriend(&g, u11, "user_11", u12, "user_12")?;
    let games: Vec<Game> = us.iter().map(|p| game(&g, p)).collect::<R<_>>()?;
    let (g5, g7, g8, g9, g10, g11, g12) = (&games[0], &games[1], &games[2], &games[3], &games[4], &games[5], &games[6]);
    crate::util::sleep_ms(200);
    eq!(message(g7, g8, 1, INVITE_TEXT)?, (0, Some("L".to_string())));
    eq!(message(g7, g9, 2, INVITE_TEXT)?, (0, Some("L".to_string())));
    let role8 = || -> R<Option<Value>> {
        Ok(arr(&g.lg(u7, l, "member/list", None)?["member"]).iter().find(|m| m["personaid"].as_u64() == Some(u8_.x))
            .map(|m| m["role"].clone()))
    };
    ensure!(crate::util::wait_for(Duration::from_secs(5), || role8().ok().flatten() == Some(json!("gm"))), "{:?}", role8());
    eq!(g.lg(u9, l, "member/3/join", None)?["member"][0]["role"], json!("gm"));
    eq!(g.lg(u7, l, "info", None)?["competition"]["mbrs"], json!(3));
    // Search Leagues lists the leagues a player was invited to first.
    eq!(col(&g.as_(u9, "global/competition/list", None)?["competition"], "competitionId"), vec![l, other]);
    // A text that names none of the sender's leagues: the sender's only league.
    eq!(message(g5, g10, 3, INVITE_TEXT)?, (0, Some("Other".to_string())));
    let first = || g.as_(u10, "global/competition/list", None).map(|v| int(&v["competition"][0]["competitionId"]));
    ensure!(crate::util::wait_for(Duration::from_secs(5), || first().ok() == Some(other)));
    // Someone who isn't a member invites nobody anywhere (the message still goes, naming no league).
    eq!(message(g11, g12, 4, INVITE_TEXT)?, (0, Some(String::new())));
    eq!(col(&g.as_(u12, "global/competition/list", None)?["competition"], "competitionId"), vec![l, other]);
    // A friend whose game isn't in the tunnel: kept for when they look (status 1).
    let _ = g12;
    Ok(())
}

fn never_waits(c: &Ctx) -> R {
    // The tunnel asks the league service whether two players are league mates and records
    // invites: a long league request holding the store must not hold up the game tunnel.
    let g = Gm::start(c, &template())?;
    let (u7, u8_, u9) = (g.user("user_7")?, g.user("user_8")?, g.user("user_9")?);
    let l = g.create(&u7, "L", 0)?;
    g.join(&u7, &u8_, l, 2)?;
    befriend(&g, &u7, "user_7", &u9, "user_9")?;
    let (g7, g8, g9) = (game(&g, &u7)?, game(&g, &u8_)?, game(&g, &u9)?);
    // A long request: tens of thousands of players merged under the store's lock.
    let many: Vec<Value> = (1000..200_000).map(|n| json!({"bio": {"playerId": n, "teamID": -1, "proTeamID": -1, "lastname": "X"}}))
        .collect();
    let body = zlib(json!({"players": many}).to_string().as_bytes());
    drop(many);
    let port = g.s.http_port;
    let ticket = u7.ticket.clone();
    let path = format!("/nhl16_hm/2016/protected/competition/{l}/player/update/skaters");
    let t0 = Instant::now();
    let long = std::thread::spawn(move || {
        let r = crate::http::request_timeout(port, "POST", &path, &[("X-RinkSide-Ticket", &ticket), ("Content-Encoding", "deflate")], &body,
                                             Duration::from_secs(120));
        (r.map(|r| r.status), Instant::now())
    });
    // Ask once the request is in (its body sent and being worked on).
    std::thread::sleep(Duration::from_millis(1500));
    let asked = Instant::now();
    eq!(invite(&g8, u7.x, 1)?, 0);
    g7.expect(8)?;
    eq!(message(&g7, &g9, 2, "join my league L")?, (0, Some("L".to_string())));
    let answered = Instant::now();
    let (status, long_done) = long.join().map_err(|_| Fail("long request thread".into()))?;
    eq!(status?, 200);
    if long_done <= answered {
        // A fast implementation is no fault: the check just didn't get to test the overlap.
        crate::skip!("the league request ({:?}) ended before the tunnel was asked: no overlap to test; \
                      raise its player count", long_done - t0);
    }
    ensure!(answered - asked < Duration::from_secs(1), "the tunnel waited {:?} for the league request", answered - asked);
    // Recorded once the request is done.
    let rows = || -> R<Vec<u64>> {
        let db = g.db()?;
        let mut st = db.prepare("SELECT sender FROM gmc_invites WHERE persona = ?")?;
        let v = st.query_map([u9.x as i64], |r| r.get::<_, i64>(0))?.collect::<Result<Vec<_>, _>>()?;
        Ok(v.into_iter().map(|x| x as u64).collect())
    };
    ensure!(crate::util::wait_for(Duration::from_secs(5), || rows().map(|r| !r.is_empty()).unwrap_or(false)));
    eq!(rows()?, vec![u7.x]);
    Ok(())
}

fn thirty_two(c: &Ctx) -> R {
    let mut tpl32 = template();
    tpl32["nhlTeams"] = json!(32);
    // A 32-team template keeps old games out.
    {
        let g = Gm::start(c, &tpl32)?;
        let u = g.user("user_7")?;
        eq!(g.req("global/competition/list", None, &[("X-RinkSide-Ticket", &u.ticket)])?,
            (426, json!({"error": "update the game"})));
        eq!(g.req("global/competition/list", None, &[("X-RinkSide-Ticket", &u.ticket), ("X-RinkSide-Gmc", "30")])?.0, 426);
        g.gmc32.set(true);
        eq!(g.req("global/competition/list", None, &[("X-RinkSide-Ticket", &u.ticket)])?.0, 200);
    }
    // A league made on a 30-team template starts again on the 32-team one.
    let mut g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "Old", 1)?;
    g.lg(&u, l, "update", Some(json!({"tickStartYear": 2015, "tickStartMonth": 9, "tickStartDay": 11})))?;
    ensure!(g.lg(&u, l, "info", None)?["competition"].get("tickStartDay").is_some());
    g.s.stop();
    {
        let db = g.db()?;
        db.execute("UPDATE gmc_states SET value = 99999 WHERE league = ? AND type = 0", [l])?;
        db.execute("INSERT INTO gmc_docs VALUES (?, 'newsItems', '1', '{\"id\": 1}')", [l])?;
        db.execute("INSERT INTO gmc_docs VALUES (?, 'tradeblock', '1', '{}')", [l])?;
    }
    g.set_template(&tpl32)?;
    g.s.restart()?;
    g.gmc32.set(true);
    let check = |g: &Gm| -> R {
        let db = g.db()?;
        let info: Value = serde_json::from_str(&db.query_row("SELECT info FROM gmc_leagues WHERE id = ?", [l],
                                                            |r| r.get::<_, String>(0))?)?;
        eq!((info["name"].clone(), info["teams"].clone()), (json!("Old"), json!(32)));
        let member: Value = serde_json::from_str(&db.query_row("SELECT doc FROM gmc_members WHERE league = ?", [l],
                                                              |r| r.get::<_, String>(0))?)?;
        eq!(member["teamid"], json!(1));
        let state = |t: i64| db.query_row("SELECT value FROM gmc_states WHERE league = ? AND type = ? AND tier = 0",
                                          rusqlite::params![l, t], |r| r.get::<_, i64>(0));
        eq!(state(0)?, 42271); // 26 Sep 2015, as a new league's Create League screen sets it
        eq!((info["tickStartMonth"].clone(), info["tickStartDay"].clone()), (json!(8), json!(25)));
        eq!(state(20)?, 32);
        Ok(())
    };
    check(&g)?;
    let colls: Vec<String> = g.db()?.prepare("SELECT DISTINCT coll FROM gmc_docs WHERE league = ?")?
        .query_map([l], |r| r.get(0))?.collect::<Result<_, _>>()?;
    ensure!(colls.iter().any(|c| c == "newsItems") && !colls.iter().any(|c| c == "tradeblock"), "{colls:?}");
    eq!(g.lg(&u, l, "info", None)?["competition"]["teams"], json!(32));
    // Once: the next start leaves it alone.
    g.s.stop();
    g.db()?.execute("INSERT INTO gmc_docs VALUES (?, 'tradeblock', '2', '{}')", [l])?;
    g.s.restart()?;
    eq!(g.count("SELECT COUNT(*) FROM gmc_docs WHERE league = ? AND coll = 'tradeblock'", l)?, 1);
    // A new league on it gets the 32-team states.
    let n = g.create(&u, "New", 0)?;
    let s = g.lg(&u, n, "states/list", Some(json!({"states": [{"type": 20, "tier": 0}, {"type": 23, "tier": 0}]})))?;
    eq!(col(&s["states"], "value"), vec![32, 84]);
    let _ = &mut g;
    Ok(())
}

fn draft_template() -> Value {
    let mut tpl = template();
    let mut players: Vec<Value> = arr(&tpl["players"]).into_iter().filter(|p| int(&p["bio"]["teamID"]) >= 0).take(40).collect();
    for i in 0..6 {
        let mut p = players[0].clone();
        for (k, v) in [("playerId", 900 + i), ("teamID", -1), ("proTeamID", -1), ("draftTeam", -1), ("draftYear", 116),
                       ("isDraftable", 1)] {
            p["bio"][k] = json!(v);
        }
        p["attributesSkater"]["p_overall"] = json!(10 + i);
        players.push(p);
    }
    tpl["players"] = json!(players);
    tpl["draftpicks"] = json!((0..3).map(|n| json!({"competitionId": 0, "consoleKey": 448 + n, "playerIndex": -1, "origTeamId": n,
        "year": 116, "round": 1, "pickOverAll": n, "owner": n})).collect::<Vec<_>>());
    tpl
}

/// The old 32-team template moved traded picks owned by Seattle and Vegas to their
/// former AHL key positions. Exercise the list, a stale order post and the actual draft.
fn draft_32(c: &Ctx) -> R {
    let mut tpl = template();
    tpl["nhlTeams"] = json!(32);
    let mut picks = Vec::new();
    for n in 0..224 {
        let mut p = player(900 + n, -1, -1, 0, 0, -1);
        p["bio"]["draftTeam"] = json!(-1);
        p["bio"]["draftYear"] = json!(116);
        p["bio"]["isDraftable"] = json!(1);
        tpl["players"].as_array_mut().unwrap().push(p);
        let owner = match n { 26 => 32, 27 => 33, 11 | 12 => 6, 45 => 41, _ => n % 32 };
        picks.push(json!({"competitionId": 0, "consoleKey": 448 + n, "playerIndex": -1, "origTeamId": n % 32,
            "year": 116, "round": 1 + n / 32, "pickOverAll": n, "owner": owner}));
    }
    tpl["draftpicks"] = json!(picks);
    let mut g = Gm::start(c, &tpl)?;
    g.gmc32.set(true);
    let u = g.user("user_7")?;
    let l = g.create(&u, "Draft", 1)?;
    let check = |g: &Gm| -> R {
        let list = arr(&g.lg(&u, l, "draftpick/list", None)?["draftPick"]);
        eq!(list.len(), 224);
        for (n, d) in list.iter().enumerate() {
            eq!(d["origTeamId"].as_u64().unwrap_or(0), (n % 32) as u64);
            eq!(int(&d["round"]), 1 + n as i64 / 32);
            let owner = match n { 26 => 30, 27 => 31, 11 | 12 => 6, _ => n % 32 };
            eq!(d["owner"].as_u64().unwrap_or(0), owner as u64);
        }
        Ok(())
    };
    check(&g)?;
    // Reopen an existing league with the bad owner and a pick already traded to another NHL club.
    g.s.stop();
    let db = g.db()?;
    db.execute("UPDATE gmc_docs SET doc = json_set(doc, '$.owner', 32)
                WHERE league = ? AND coll = 'draftPick' AND json_extract(doc, '$.pickOverAll') = 26", [l])?;
    db.execute("DELETE FROM gmc_fixes WHERE league = ? AND name = 'pickowners'", [l])?;
    drop(db);
    g.s.restart()?;
    check(&g)?;
    // The game can still have an old farm key for a pick traded since the order was opened.
    picks[11]["owner"] = json!(32);
    g.lg(&u, l, "team/-1/draftpick/update", Some(json!({"draftPick": picks})))?;
    check(&g)?;
    g.lg(&u, l, "player/rookies/2015/promoterookies", None)?;
    let players = g.docs(l, "players")?;
    let made = g.docs(l, "draftPick")?;
    eq!(made.len(), 224);
    for d in made.values() {
        let pid = int(&d["playerIndex"]);
        ensure!(pid >= 900, "unmade pick {d}");
        let bio = &players[&pid.to_string()]["bio"];
        eq!(&bio["draftTeam"], &d["owner"]);
        eq!(&bio["proTeamID"], &d["owner"]);
        eq!(int(&bio["draftPosition"]), int(&d["pickOverAll"]) + 1);
    }
    Ok(())
}

/// The game posts the projected board before the last preparation period. Rookie
/// promotion happens on the way into that period, while picks are still editable.
fn draft_priority(c: &Ctx) -> R {
    let mut tpl = draft_template();
    // Missing boards use the rookie evaluation. Do not reorder the separate scouting class.
    tpl["rookies"] = json!([{"playerId": 900, "adjTradEval": 610}, {"playerId": 905, "adjTradEval": 25}]);
    let g = Gm::start(c, &tpl)?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "Priority", 1)?;
    let date = |day| json!({"tickStartDay": day, "tickStartMonth": 5, "tickStartYear": 2016});
    g.lg(&u, l, "update", Some(date(10)))?;
    let board = json!({"draftList": [{"consoleKey": 900, "rank": 2, "teamId": 1}, {"consoleKey": 902, "rank": 1, "teamId": 1}]});
    g.lg(&u, l, "draftlist/add", Some(board))?;
    g.lg(&u, l, "tickprocessing/start", None)?;
    g.lg(&u, l, "player/rookies/2015/promoterookies?endoftick=true", None)?;
    g.lg(&u, l, "update", Some(date(22)))?;
    g.lg(&u, l, "tickprocessing/end", None)?;
    let check = || -> R {
        eq!(g.lg(&u, l, "draftlist/list?teamId=0", None)?["draftList"][0]["consoleKey"], json!(900));
        eq!(col(&g.lg(&u, l, "draftlist/list?teamId=1", None)?["draftList"], "consoleKey"), vec![902, 900]);
        eq!(col(&g.lg(&u, l, "draftpick/list?year=116", None)?["draftPick"], "playerIndex"), vec![-1; 3]);
        eq!(g.lg(&u, l, "player/draftable/116", None)?["players"], json!([905, 904, 903, 902, 901, 900]));
        Ok(())
    };
    check()?;
    for retry in [false, true] {
        g.lg(&u, l, "tickprocessing/start", None)?;
        check()?;
        // The commissioner posts the actual selections, one per pick.
        for (n, pid) in [905, 902, 904].into_iter().enumerate() {
            g.lg(&u, l, &format!("player/{pid}/update"), Some(json!({"bio": {"playerId": pid, "draftTeam": n,
                "proTeamID": n, "draftYear": 116, "isDraftable": 0}})))?;
            g.lg(&u, l, "team/-1/draftpick/update", Some(json!({"draftPick": [{"year": 116, "round": 1,
                "origTeamId": n, "playerIndex": pid, "owner": n, "pickOverAll": n}]})))?;
        }
        g.lg(&u, l, "update", Some(date(23)))?;
        if !retry {
            g.lg(&u, l, "tickprocessing/restore", None)?;
            check()?;
        }
    }
    g.lg(&u, l, "tickprocessing/end", None)?;
    eq!(col(&g.lg(&u, l, "draftpick/list?year=116", None)?["draftPick"], "playerIndex"), vec![905, 902, 904]);
    eq!(g.lg(&u, l, "player/draftable/116", None)?["players"], json!([903, 901, 900]));
    ensure!(g.docs(l, "draftList")?.is_empty());
    Ok(())
}

fn entry_draft(c: &Ctx) -> R {
    let g = Gm::start(c, &draft_template())?;
    let u = g.user("user_7")?;
    let picks = |l: i64| -> R<std::collections::BTreeMap<i64, Value>> {
        Ok(arr(&g.lg(&u, l, "draftpick/list", None)?["draftPick"]).into_iter().map(|d| (int(&d["origTeamId"]), d)).collect())
    };
    let l = g.create(&u, "D", 1)?;
    eq!(g.lg(&u, l, "player/draftable/116", None)?["players"], json!([905, 904, 903, 902, 901, 900])); // best first
    // The game's order: team 2 first (its own pick keys), team 1 wants 900.
    g.lg(&u, l, "team/-1/draftpick/update", Some(json!({"draftPick": (0..3).map(|n| json!({"consoleKey": 9000 + n,
        "playerIndex": -1, "origTeamId": n, "year": 116, "round": 1, "pickOverAll": (n + 1) % 3, "owner": n})).collect::<Vec<_>>()})))?;
    g.lg(&u, l, "draftlist/add", Some(json!({"draftList": [{"consoleKey": 900, "rank": 1, "teamId": 1}]})))?;
    eq!(g.lg(&u, l, "draftlist/list?teamId=2", None)?["draftList"][0]["consoleKey"], json!(905));
    g.lg(&u, l, "player/rookies/2015/promoterookies", None)?;
    let p = picks(l)?;
    eq!(p.len(), 3);
    eq!((int(&p[&2]["playerIndex"]), int(&p[&0]["playerIndex"]), int(&p[&1]["playerIndex"])), (905, 904, 900));
    let bio = g.lg(&u, l, "player/900/info", None)?["bio"].clone();
    eq!((int(&bio["proTeamID"]), int(&bio["draftTeam"]), int(&bio["draftPosition"]), bio["isDraftable"].as_i64().unwrap_or(0)),
        (1, 1, 3, 0));
    g.lg(&u, l, "player/rookies/2015/promoterookies", None)?; // once
    eq!(picks(l)?[&1]["playerIndex"], p[&1]["playerIndex"]);

    // Nobody posted an order: the draft goes by the standings, worst team first.
    let l = g.create(&u, "S", 1)?;
    for (game, (t, w)) in [(0, 30), (1, 5), (2, 20)].into_iter().enumerate() {
        g.lg(&u, l, &format!("periodType/season/game/{game}/boxscore/update"), Some(json!({"hometeamstats":
            {"team_id": t, "year": 0, "league": 0, "homewins": w, "awaywins": 0}})))?;
    }
    g.lg(&u, l, "player/rookies/2015/promoterookies", None)?;
    let p = picks(l)?;
    eq!((int(&p[&1]["pickOverAll"]), int(&p[&2]["pickOverAll"]), p[&0]["pickOverAll"].as_i64().unwrap_or(0)), (0, 1, 2));
    eq!((int(&p[&1]["playerIndex"]), int(&p[&2]["playerIndex"]), int(&p[&0]["playerIndex"])), (905, 904, 903));

    // A new season's prospects (playerId 0) each get the next free id, read back in order.
    let l = g.create(&u, "N", 1)?;
    let before: Vec<i64> = g.docs(l, "players")?.keys().filter_map(|k| k.parse().ok()).collect();
    let top = *before.iter().max().unwrap_or(&0);
    let ids = g.lg(&u, l, "player/skater/add", Some(json!({"players": [
        {"bio": {"playerId": 0, "firstname": "A", "lastname": "X"}}, {"bio": {"playerId": 0, "firstname": "B", "lastname": "X"}}]})))?;
    eq!(ids["playerIds"], json!([top + 1, top + 2]));
    let after = g.docs(l, "players")?;
    eq!((after[&(top + 1).to_string()]["bio"]["firstname"].clone(), after[&(top + 2).to_string()]["bio"]["firstname"].clone()),
        (json!("A"), json!("B")));
    eq!(after.len(), before.len() + 2);
    // player/delete.
    g.lg(&u, l, "player/delete", Some(json!({"listPlayerId": [top + 1]})))?;
    eq!(g.lg(&u, l, "player/{}/info".replace("{}", &(top + 1).to_string()).as_str(), None)?, json!({}));
    Ok(())
}

fn line_slots() -> Vec<String> {
    let mut v: Vec<String> = Vec::new();
    for n in 1..=4 {
        for s in ["c", "lw", "rw"] {
            v.push(format!("l{n}{s}"));
        }
    }
    for n in 1..=3 {
        for s in ["ld", "rd"] {
            v.push(format!("l{n}{s}"));
        }
    }
    v.push("g1".into());
    v.push("g2".into());
    v
}

fn served(c: &Ctx) -> R {
    let slots = line_slots();
    // Team 10: slots off the team; 11: the count of dressed players wrong; 12: player 0 (an empty
    // slot even on his own team); 13: as 12 with an injured player scratched (player 103: ids
    // shifted by 100 so the injury touches no other team). Line players are not in the league's
    // players (positions unknown, as served_roster(roster) alone), except the injured one.
    let r10 = json!({"numPlayers": 7, "teamId": 10, "playerID": [10, 11, 12, 13, 14, 15, 16],
        "rosterStatus": [1, 1, 1, 1, 1, 0, 1], "g1": 10, "l1c": 11, "l1lw": 12, "l1rw": 15, "l1ld": 13, "l1rd": 14, "l2c": 16,
        "pk4_2ld": 0, "pk4_2rd": 0, "pk4_2c": 11, "x1": 11, "x2": -1});
    let ids11: Vec<i64> = (300..323).collect();
    let mut r11 = json!({"numPlayers": 23, "teamId": 11});
    let mut pid = ids11.clone();
    pid.extend(std::iter::repeat_n(-1, 17));
    r11["playerID"] = json!(pid);
    let mut st: Vec<i64> = (0..23).map(|i| if [13, 15, 21].contains(&i) { 1 } else { 0 }).collect();
    st.extend(std::iter::repeat_n(0, 17));
    r11["rosterStatus"] = json!(st);
    for (i, s) in slots.iter().enumerate() {
        r11[s.as_str()] = json!(ids11[i + 2]);
    }
    let ids12: Vec<i64> = std::iter::once(0).chain(301..323).collect(); // no other team's players
    let mut r12 = json!({"numPlayers": 23, "teamId": 12, "pp1lw": 0, "pk4_2ld": 0});
    let mut pid = ids12.clone();
    pid.extend(std::iter::repeat_n(-1, 17));
    r12["playerID"] = json!(pid);
    let mut st: Vec<i64> = vec![1; 20];
    st.extend(std::iter::repeat_n(0, 20));
    r12["rosterStatus"] = json!(st);
    for (i, s) in slots.iter().enumerate() {
        r12[s.as_str()] = json!(ids12[i]);
    }
    let mut r13 = json!({"numPlayers": 23, "teamId": 13, "pp1lw": 100, "pk4_2ld": 100});
    let mut pid: Vec<i64> = (100..123).collect();
    pid.extend(std::iter::repeat_n(-1, 17));
    r13["playerID"] = json!(pid);
    for (i, s) in slots.iter().enumerate() {
        r13[s.as_str()] = json!(100 + i as i64);
    }
    r13["l1rw"] = json!(0);
    let mut st: Vec<i64> = vec![1, 1, 1, 0];
    st.extend(std::iter::repeat_n(1, 17));
    st.extend(std::iter::repeat_n(0, 19));
    r13["rosterStatus"] = json!(st);
    let mut tpl = template();
    // r12 is posted once the league exists: a league renumbers a template's player 0
    let empty12 = json!({"numPlayers": 0, "teamId": 12, "playerID": vec![-1; 40]});
    for r in [&r10, &r11, &empty12, &r13] {
        let t = int(&r["teamId"]);
        tpl["teams"].as_array_mut().unwrap().push(json!({"teamId": t, "fullname": format!("Team {t}"), "league": 2,
                                                         "ahlAffiliate": -1, "roster": r}));
    }
    let mut hurt = player(103, 13, -1, 0, 200, 0);
    hurt["bio"]["injuryDaysLeft"] = json!(5);
    let p = tpl["players"].as_array_mut().unwrap();
    p.push(hurt);
    p.push(json!({"bio": {"playerId": 201}, "attributesSkater": {"delta_p_speed": 0, "p_speed": 50, "p_overall": 40, "traits": 5}}));
    let mut traits = vec![0; 32];
    traits[3] = 1;
    p.push(json!({"bio": {"playerId": 202}, "attributesGoalie": {"delta_g_vision": 0, "g_vision": 44, "traits": traits}}));
    p.push(json!({"bio": {"playerId": 203}, "attributesSkater": {"delta_p_speed": 51, "p_speed": 50}}));
    let g = Gm::start(c, &tpl)?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "R", 0)?;
    let mut posted = r12.clone();
    posted.as_object_mut().unwrap().remove("teamId"); // the team is teamIds'
    g.lg(&u, l, "team/roster/update", Some(json!({"teamIds": [12], "rosters": [posted]})))?;
    let roster = |t: i64| g.lg(&u, l, &format!("team/{t}/roster"), None);

    // Slots off the team get a dressed player; the stored roster's rosterStatus kept (7 players).
    let s = roster(10)?;
    eq!((s["pk4_2ld"].clone(), s["pk4_2rd"].clone()), (json!(13), json!(14)));
    eq!(s["l1rw"], json!(16)); // the scratched player's slot, not the goalie
    eq!(s["x2"], json!(12));
    eq!(s["rosterStatus"], r10["rosterStatus"]);
    let dressed = [10, 11, 12, 13, 14, 16];
    for (k, v) in s.as_object().unwrap() {
        if let Some(n) = v.as_i64() {
            ensure!(k == "numPlayers" || k == "teamId" || dressed.contains(&n), "{k} = {n}");
        }
    }
    // The stored roster is left alone (team/roster serves the fixed one again from it).
    eq!(g.lg(&u, l, "team/roster", Some(json!({"listTeamId": [10]})))?["rosters"][0], s);

    // The regular lines are dressed when the count is wrong.
    let st = arr(&roster(11)?["rosterStatus"]).iter().map(int).collect::<Vec<_>>();
    let mut want = vec![0, 0];
    want.extend(std::iter::repeat_n(1, 20));
    want.push(0);
    want.extend(std::iter::repeat_n(0, 17));
    eq!(st, want);

    // Player 0 is an empty slot on his own team.
    let s = roster(12)?;
    let lines: Vec<i64> = slots.iter().map(|k| int(&s[k.as_str()])).collect();
    ensure!(!lines.contains(&0), "{lines:?}");
    eq!(lines.iter().collect::<std::collections::BTreeSet<_>>().len(), 20);
    ensure!(int(&s["pp1lw"]) != 0 && int(&s["pk4_2ld"]) != 0);
    let st: Vec<i64> = arr(&s["rosterStatus"]).iter().map(int).collect();
    eq!(st[0], 0);
    eq!(sorted(ids12.iter().copied().enumerate().filter(|(n, _)| st[*n] == 1).map(|(_, p)| p).collect()), sorted(lines));
    // An injured player scratched is not put back.
    let s = roster(13)?;
    let lines: Vec<i64> = slots.iter().map(|k| int(&s[k.as_str()])).collect();
    ensure!(!lines.contains(&103), "{lines:?}");
    let st: Vec<i64> = arr(&s["rosterStatus"]).iter().map(int).collect();
    eq!((st[3], st.iter().sum::<i64>()), (0, 20));

    // Ratings fill the first set when it is all 0; traits as 32 flags.
    let a = g.lg(&u, l, "player/201/info", None)?["attributesSkater"].clone();
    eq!(a["delta_p_speed"], json!(50));
    eq!(a["traits"].as_array().map(|t| (t.len(), t[..4].to_vec())), Some((32, vec![json!(1), json!(0), json!(1), json!(0)])));
    eq!(g.lg(&u, l, "player/202/info", None)?["attributesGoalie"]["delta_g_vision"], json!(44));
    eq!(g.lg(&u, l, "player/203/info", None)?["attributesSkater"]["delta_p_speed"], json!(51));
    // Served again the same way: the stored player was left alone.
    eq!(g.lg(&u, l, "player/201/info", None)?["attributesSkater"]["traits"].as_array().map(|t| t.len()), Some(32));
    Ok(())
}

fn routes(c: &Ctx) -> R {
    // The route families of gm-connected.md 1.2 not covered above.
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    eq!(g.as_(&u, "protected/global/yeartunable", None)?, json!({"values": [1, 2, 3, 4, 0], "defaultvalue": 0}));
    eq!(arr(&g.as_(&u, "protected/global/TemplateTeamMetaInfo", None)?["templateteammetadata"]).len(), 2);
    // League 0: Team Select before a league exists reads the template.
    eq!(col(&g.as_(&u, "protected/competition/0/team/info", Some(json!({"listTeamId": [1, 2]})))?["teams"], "teamId"), vec![1, 2]);
    eq!(arr(&g.as_(&u, "protected/competition/0/team/1/players", None)?["players"]).len(), 4);
    eq!(g.as_(&u, "protected/competition/0/nothing", None)?, json!({}));
    eq!(g.as_(&u, "something/else", None)?, json!({}));
    eq!(g.req("protected/competition/999/info", None, &[("X-RinkSide-Ticket", &u.ticket)])?,
        (404, json!({"error": "no such league"})));
    let l = g.create(&u, "L", 0)?;
    let info = g.lg(&u, l, "info", None)?["competition"].clone();
    eq!((info["name"].clone(), int(&info["competitionId"]), info["mbrs"].clone(), info["teams"].clone(), info["season"].clone()),
        (json!("L"), l, json!(1), json!(2), json!(0)));
    let s = g.lg(&u, l, "settings/info", None)?;
    eq!((s["gametimeticklength"].clone(), int(&s["competitionId"])), (json!(2), l));
    g.lg(&u, l, "settings/update", Some(json!({"settings": {"ispublic": true}})))?;
    eq!(g.lg(&u, l, "settings/info", None)?["ispublic"], json!(true));
    eq!(g.lg(&u, l, "creationcomplete", None)?, json!({}));
    g.lg(&u, l, "update", Some(json!({"name": "Renamed", "competitionId": 77})))?;
    let info = g.lg(&u, l, "info", None)?["competition"].clone();
    eq!((info["name"].clone(), int(&info["competitionId"])), (json!("Renamed"), l));
    eq!(g.lg(&u, l, "teamstrategy/list", Some(json!({"listTeamId": [0]})))?,
        json!({"teamstrategy": [{"teamId": 0, "defense": 1, "competitionId": l}]}));
    eq!(g.lg(&u, l, "arena/info?arenaId=1", None)?, json!({"arenaid": 1, "arenaName": "B"}));
    eq!(arr(&g.lg(&u, l, "arena/info", Some(json!({})))?["arenas"]).len(), 2);
    ensure!(arr(&g.lg(&u, l, "states/list", Some(json!({})))?["states"]).len() > 50);
    g.lg(&u, l, "states/update", Some(json!({"states": [{"type": 999, "tier": 1, "value": 5}]})))?;
    eq!(g.lg(&u, l, "states/list", Some(json!({"states": [{"type": 999, "tier": 1}, {"type": 998, "tier": 0}]})))?,
        json!({"states": [{"value": 5, "type": 999, "tier": 1}]}));
    // team/<id>/update: the team's numbers only.
    g.lg(&u, l, "team/0/update", Some(json!({"artID": 7, "fullname": "Lost text", "teamId": 5})))?;
    let t0 = g.lg(&u, l, "team/info", Some(json!({"listTeamId": [0]})))?["teams"][0].clone();
    eq!((t0["artID"].clone(), t0["fullname"].clone(), t0["teamId"].clone()), (json!(7), json!("Team 0"), json!(0)));
    // Awards.
    g.lg(&u, l, "awards/player/add", Some(json!({"awardId": 1, "year": 0, "league": 0, "playerId": 5})))?;
    g.lg(&u, l, "awards/player/add", Some(json!({"awards": [{"awardId": 1, "year": 0, "league": 0, "playerId": 6},
                                                             {"awardId": 2, "year": 0, "league": 0, "playerId": 7}]})))?;
    let aw = arr(&g.lg(&u, l, "awards/player/list", None)?["awards"]);
    eq!(aw.iter().map(|a| (int(&a["leagueAwardId"]), int(&a["playerId"]))).collect::<Vec<_>>(), vec![(1, 6), (2, 7)]);
    eq!(g.lg(&u, l, "awards/player/list?awardId=2&count=true", None)?, json!({"number": 1}));
    eq!(col(&g.lg(&u, l, "awards/player/awardId/1/year/0/list", None)?["awards"], "playerId"), vec![6]);
    eq!(g.lg(&u, l, "awards/team/list", None)?, json!({}));
    // Injuries, rookies (compact), the generic collections' paging and counts.
    eq!(g.lg(&u, l, "player/injured/list", None)?, json!({"players": []}));
    eq!(col(&g.lg(&u, l, "rookies/list", None)?["rookies"], "playerId"), vec![100]);
    eq!(g.lg(&u, l, "draftpick/list?count=true", None)?, json!({"number": 4}));
    eq!(arr(&g.lg(&u, l, "draftpick/list?firstResult=1&maxResults=2", None)?["draftPick"]).len(), 2);
    g.lg(&u, l, "tradeblock/add", Some(json!({"tradeblock": [{"playerId": 1, "teamId": 0}, {"playerId": 20, "teamId": 1}]})))?;
    eq!(col(&g.lg(&u, l, "tradeblock/0/list", None)?["tradeblock"], "playerId"), vec![1]);
    g.lg(&u, l, "tradeblock/deleteall", None)?;
    eq!(g.lg(&u, l, "tradeblock/list", None)?, json!({}));
    eq!(g.lg(&u, l, "nonsense/route", None)?, json!({}));
    Ok(())
}
