//! An advance that never ends, and saves made from an old copy of a roster (docs 1.8, 1.8a). How it can go wrong:
//! - the commissioner's game closes or crashes mid-advance: the league stays half advanced;
//! - the next advance copies the half-advanced league over the good copy;
//! - undoing it erases what the other GMs saved meanwhile, or gives their mail other ids than they act on;
//! - it is undone while it still runs, or its old game goes on writing after it was undone;
//! - a copy made by an older server, days of play ago, comes back;
//! - a member who joined meanwhile loses his request;
//! - a GM's lines, saved from a roster he read before a trade, bring the traded player back and lose the new one;
//! - an older server ran in between: what it left of an advance undoes the days played on it;
//! - a second commissioner starts while the first one's game is only slow, and both write into one advance;
//! - a player who changes teams stays on the AHL list the server put him on, or ends up on no list at all.

use super::gmc::{arr, int, template, Gm, P};
use super::gmc_trades::{league, offer, League};
use crate::check::{Check, Ctx};
use crate::util::R;
use crate::{ensure, eq};
use serde_json::{json, Value};

pub fn checks() -> Vec<Check> {
    vec![
        Check { name: "gmc.advance_crash", run: crash, covers: &[] },
        Check { name: "gmc.advance_started_over", run: started_over, covers: &[] },
        Check { name: "gmc.advance_silent", run: silent, covers: &[] },
        Check { name: "gmc.advance_old_copy", run: old_copy, covers: &[] },
        Check { name: "gmc.advance_older_server_between", run: older_between, covers: &[] },
        Check { name: "gmc.advance_two_commissioners", run: two_commissioners, covers: &[] },
        Check { name: "gmc.stale_roster", run: stale_roster, covers: &[] },
        Check { name: "gmc.sent_down_is_listed", run: sent_down, covers: &[] },
        Check { name: "gmc.one_list_each", run: one_list_each, covers: &[] },
        Check { name: "gmc.long_lists_fit", run: long_lists, covers: &[] },
        Check { name: "gmc.transactions_in_order", run: transactions, covers: &[] },
        Check { name: "gmc.players_added_once", run: added_once, covers: &[] },
        Check { name: "gmc.later_seasons", run: later_seasons, covers: &[] },
    ]
}

pub const NOT_BLACK_BOX: &[(&str, &str)] = &[];

fn jersey(g: &Gm, p: &P, l: i64, id: i64) -> R<Value> {
    Ok(g.lg(p, l, &format!("player/{id}/info"), None)?["bio"]["jersey"].clone())
}
fn set_jersey(g: &Gm, p: &P, l: i64, id: i64, n: i64) -> R<Value> {
    g.lg(p, l, &format!("player/{id}/update"), Some(json!({"bio": {"playerId": id, "jersey": n}})))
}
/// The player's game started again: the launcher gets a new ticket.
fn new_game(g: &Gm, p: &P) -> R<P> {
    Ok(P { token: p.token.clone(), ticket: g.s.ticket(&p.token, json!({}))?, x: p.x })
}
fn ids(roster: &Value) -> Vec<i64> {
    arr(&roster["playerID"]).iter().map(int).filter(|p| *p >= 0).collect()
}
fn items() -> Value {
    json!([{"teamid": 2, "playerid": 20, "itemType": 1}, {"teamid": 1, "playerid": 10, "itemType": 1}])
}

fn crash(c: &Ctx) -> R {
    let League { g, l, u7, u8, u9, m9 } = league(c)?;
    set_jersey(&g, &u7, l, 10, 5)?;
    g.lg(&u7, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u7, l, 10, 77)?;
    // the advance's own mail takes an id, then a GM's offer does
    g.lg(&u7, l, "mailboxitem/add", Some(json!({"mailBoxItem": [{"mailBoxItemId": -1, "mailBoxItemType": "fa_offer_reject",
        "senderId": 1, "recipientId": 1, "status": "unread", "metaData": "[]"}]})))?;
    let tid = int(&g.lg(&u8, l, "trades/add", Some(offer(m9, items())))?["mailBoxItemId"]);
    set_jersey(&g, &u8, l, 20, 33)?;
    let u6 = g.user("user_6")?;
    g.lg(&u6, l, "member/3/join", None)?;
    // still running: nobody's request undoes it
    g.lg(&u9, l, "info", None)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(77));
    let u7 = new_game(&g, &u7)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(5), "undone when the commissioner's game is started again");
    eq!(jersey(&g, &u7, l, 20)?, json!(33), "a GM's save meanwhile is kept");
    let join = arr(&g.lg(&u7, l, "mailboxitem/list?mailBoxItemType=join", None)?["mailBoxItem"]);
    eq!(join.iter().map(|m| m["senderId"].as_u64()).collect::<Vec<_>>(), vec![Some(u6.x)], "a join request meanwhile is kept");
    eq!(g.lg_status(&u9, l, &format!("trades/{tid}/accept"), None)?.0, 200, "the offer keeps its id");
    eq!(g.count("SELECT COUNT(*) FROM gmc_tick_docs WHERE league = ?", l)?, 0);
    // The same game back at its league list has left the advance too.
    g.lg(&u7, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u7, l, 10, 78)?;
    g.as_(&u7, "global/competition/list?memberOnly=true", None)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(5), "undone from the league list");
    // One that ends stays.
    g.lg(&u7, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u7, l, 10, 79)?;
    g.lg(&u7, l, "tickprocessing/end", None)?;
    let u7 = new_game(&g, &u7)?;
    g.as_(&u7, "global/competition/list?memberOnly=true", None)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(79));
    Ok(())
}

fn started_over(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    set_jersey(&g, &u, l, 10, 5)?;
    g.lg(&u, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u, l, 10, 77)?;
    g.lg(&u, l, "tickprocessing/start", None)?;
    eq!(jersey(&g, &u, l, 10)?, json!(5), "a new advance starts from the league before the unfinished one");
    set_jersey(&g, &u, l, 10, 78)?;
    g.lg(&u, l, "tickprocessing/restore", None)?;
    eq!(jersey(&g, &u, l, 10)?, json!(5));
    g.lg(&u, l, "tickprocessing/restore", None)?; // nothing to undo
    eq!(jersey(&g, &u, l, 10)?, json!(5));
    Ok(())
}

/// The running advance started, and was last heard from, this much longer ago.
fn age(g: &Gm, l: i64, seconds: i64) -> R {
    g.db()?.execute("UPDATE gmc_tick_run SET seen = seen - ? WHERE league = ?", [seconds, l])?;
    g.db()?.execute("UPDATE gmc_tick_info SET at = at - ? WHERE league = ?", [seconds, l])?;
    Ok(())
}

fn silent(c: &Ctx) -> R {
    let League { mut g, l, u7, u9, .. } = league(c)?;
    set_jersey(&g, &u7, l, 10, 5)?;
    g.lg(&u7, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u7, l, 10, 77)?;
    g.s.stop();
    age(&g, l, 3600)?;
    g.s.restart()?;
    eq!(jersey(&g, &u9, l, 10)?, json!(5), "undone once its game was silent for long");
    eq!(g.lg_status(&u7, l, "player/10/update", Some(json!({"bio": {"playerId": 10, "jersey": 78}})))?.0, 409,
        "its game writes no more of it");
    eq!(g.lg_status(&u7, l, "tickprocessing/end", None)?.0, 409);
    g.lg(&u7, l, "tickprocessing/restore", None)?; // what the game sends when an advance fails
    eq!(jersey(&g, &u7, l, 10)?, json!(5));
    set_jersey(&g, &u7, l, 10, 6)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(6));
    Ok(())
}

fn old_copy(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    g.lg(&u, l, "tickprocessing/start", None)?;
    g.db()?.execute("DELETE FROM gmc_tick_run WHERE league = ?", [l])?; // as an older server left it
    set_jersey(&g, &u, l, 10, 6)?;
    let u = new_game(&g, &u)?;
    g.as_(&u, "global/competition/list?memberOnly=true", None)?;
    eq!(jersey(&g, &u, l, 10)?, json!(6));
    g.lg(&u, l, "tickprocessing/start", None)?;
    eq!(jersey(&g, &u, l, 10)?, json!(6));
    g.lg(&u, l, "tickprocessing/restore", None)?;
    eq!(jersey(&g, &u, l, 10)?, json!(6));
    Ok(())
}

/// An advance of this server, ended (or ended and followed by another) on an older one, which knows no `gmc_tick_run`.
fn older_between(c: &Ctx) -> R {
    for another in [false, true] {
        let League { mut g, l, u7, u9, .. } = league(c)?;
        set_jersey(&g, &u7, l, 10, 5)?;
        g.lg(&u7, l, "tickprocessing/start", None)?;
        set_jersey(&g, &u9, l, 10, 6)?;
        g.s.stop();
        if another {
            g.db()?.execute("UPDATE gmc_tick_info SET at = at + 100 WHERE league = ?", [l])?;
        } else {
            g.db()?.execute("DELETE FROM gmc_tick_info WHERE league = ?", [l])?;
        }
        g.db()?.execute("UPDATE gmc_docs SET doc = json_set(doc, '$.bio.jersey', 12) WHERE league = ? AND coll = 'players' AND key = '10'", [l])?;
        g.s.restart()?;
        eq!(jersey(&g, &u9, l, 10)?, json!(12), "played on the older server");
        let u7 = new_game(&g, &u7)?;
        g.as_(&u7, "global/competition/list?memberOnly=true", None)?;
        eq!(jersey(&g, &u7, l, 10)?, json!(12), "not undone");
        g.lg(&u7, l, "tickprocessing/start", None)?;
        g.lg(&u7, l, "tickprocessing/restore", None)?;
        eq!(jersey(&g, &u7, l, 10)?, json!(12));
    }
    Ok(())
}

fn two_commissioners(c: &Ctx) -> R {
    let League { mut g, l, u7, u9, m9, .. } = league(c)?;
    g.lg(&u7, l, &format!("member/{m9}/team/1/update/role/commish"), None)?;
    g.lg(&u7, l, "tickprocessing/start", None)?;
    set_jersey(&g, &u7, l, 10, 77)?;
    eq!(g.lg_status(&u9, l, "tickprocessing/start", None)?.0, 409, "one advance at a time");
    // what the refused game sends next does not touch the one that runs
    g.lg(&u9, l, "tickprocessing/restore", None)?;
    eq!(g.lg_status(&u9, l, "tickprocessing/end", None)?.0, 409);
    eq!(jersey(&g, &u7, l, 10)?, json!(77));
    g.s.stop();
    age(&g, l, 600)?;
    g.s.restart()?;
    eq!(g.lg_status(&u9, l, "tickprocessing/start", None)?.0, 409, "slow, not gone");
    g.lg(&u7, l, "tickprocessing/end", None)?;
    eq!(jersey(&g, &u7, l, 10)?, json!(77));
    eq!(g.lg_status(&u9, l, "tickprocessing/start", None)?.0, 200);
    Ok(())
}

fn stale_roster(c: &Ctx) -> R {
    let League { g, l, u7, u9, .. } = league(c)?;
    let old = g.lg(&u9, l, "team/1/roster", None)?;
    eq!(ids(&old), vec![10, 11]);
    // An advance trades 11 (team 1) for 1 (team 0).
    g.lg(&u7, l, "tickprocessing/start", None)?;
    for (team, other, gone, new) in [(0, 0, 1, 11), (1, 1, 11, 1)] {
        let mut r = g.lg(&u7, l, &format!("team/{team}/roster"), None)?;
        let at = arr(&r["playerID"]).iter().position(|p| int(p) == gone).ok_or("not on his team")?;
        r["playerID"][at] = json!(new);
        g.lg(&u7, l, "team/roster/update", Some(json!({"teamIds": [team], "rosters": [r]})).map(strip))?;
        g.lg(&u7, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": new, "teamID": team, "proTeamID": other}}]})))?;
    }
    g.lg(&u7, l, "tickprocessing/end", None)?;
    // GM 9 saves the lines he opened before it.
    g.lg(&u9, l, "team/roster/update", Some(json!({"teamIds": [1], "rosters": [old]})).map(strip))?;
    let mut now = ids(&g.lg(&u9, l, "team/1/roster", None)?);
    now.sort_unstable();
    eq!(now, vec![1, 10], "the traded player stays gone, the new one stays");
    let bio = |id: i64| -> R<(i64, i64)> {
        let b = g.lg(&u9, l, &format!("player/{id}/info"), None)?["bio"].clone();
        Ok((int(&b["teamID"]), int(&b["proTeamID"])))
    };
    eq!((bio(1)?, bio(11)?), ((1, 1), (0, 0)));
    // A move an undone advance made is no move: the lines opened before it are good.
    let old = g.lg(&u9, l, "team/1/roster", None)?;
    g.lg(&u7, l, "tickprocessing/start", None)?;
    let mut r = old.clone();
    let at = arr(&r["playerID"]).iter().position(|p| int(p) == 10).ok_or("10 is not on his team")?;
    r["playerID"][at] = json!(-1);
    g.lg(&u7, l, "team/roster/update", Some(json!({"teamIds": [1], "rosters": [r]})).map(strip))?;
    g.lg(&u7, l, "tickprocessing/restore", None)?;
    g.lg(&u9, l, "team/roster/update", Some(json!({"teamIds": [1], "rosters": [old]})).map(strip))?;
    ensure!(ids(&g.lg(&u9, l, "team/1/roster", None)?).contains(&10));
    eq!(bio(10)?, (1, 1));
    Ok(())
}

/// A roster as the game posts it: the team is `teamIds`'.
fn strip(mut b: Value) -> Value {
    for r in b["rosters"].as_array_mut().into_iter().flatten() {
        if let Some(o) = r.as_object_mut() {
            o.remove("teamId");
        }
    }
    b
}

fn sent_down(c: &Ctx) -> R {
    let League { g, l, u9, .. } = league(c)?;
    let mut r = g.lg(&u9, l, "team/1/roster", None)?;
    r["playerID"][1] = json!(-1);
    g.lg(&u9, l, "team/roster/update", Some(json!({"teamIds": [1], "rosters": [r]})).map(strip))?;
    eq!(int(&g.lg(&u9, l, "player/11/info", None)?["bio"]["teamID"]), 3);
    let farm = g.lg(&u9, l, "team/3/roster", None)?;
    eq!((ids(&farm), int(&farm["numPlayers"])), (vec![30, 31, 11], 3), "on his AHL team's list too");
    Ok(())
}

/// The teams (0 and 1, their AHL teams 2 and 3) that list a player.
fn lists(g: &Gm, p: &P, l: i64, id: i64) -> R<Vec<i64>> {
    let mut on = Vec::new();
    for t in 0..4 {
        if ids(&g.lg(p, l, &format!("team/{t}/roster"), None)?).contains(&id) {
            on.push(t);
        }
    }
    Ok(on)
}
/// `roster` posted for `team` without `off`, with `on`.
fn post(g: &Gm, p: &P, l: i64, team: i64, roster: &Value, off: i64, on: i64) -> R<Value> {
    let mut r = roster.clone();
    for (is, to) in [(off, -1), (-1, on)] {
        if let Some(at) = arr(&r["playerID"]).iter().position(|p| int(p) == is) {
            r["playerID"][at] = json!(to);
        }
    }
    g.lg(p, l, "team/roster/update", Some(json!({"teamIds": [team], "rosters": [r]})).map(strip))
}
fn moved(g: &Gm, p: &P, l: i64, id: i64, team: i64, pro: i64) -> R<Value> {
    g.lg(p, l, "player/update/skaters", Some(json!({"players": [{"bio": {"playerId": id, "teamID": team, "proTeamID": pro}}]})))
}

/// The game posts a club's list first and the players it changed after it.
fn one_list_each(c: &Ctx) -> R {
    let League { g, l, u7, u9, .. } = league(c)?;
    let roster = |p: &P, t: i64| g.lg(p, l, &format!("team/{t}/roster"), None);
    // An advance trades 11 from team 1 to team 0; a GM releases 10.
    g.lg(&u7, l, "tickprocessing/start", None)?;
    post(&g, &u7, l, 1, &roster(&u7, 1)?, 11, -1)?;
    post(&g, &u7, l, 0, &roster(&u7, 0)?, -1, 11)?;
    moved(&g, &u7, l, 11, 0, 0)?;
    g.lg(&u7, l, "tickprocessing/end", None)?;
    eq!(lists(&g, &u9, l, 11)?, vec![0], "traded");
    let League { g, l, u7, u9, .. } = league(c)?;
    let roster = |p: &P, t: i64| g.lg(p, l, &format!("team/{t}/roster"), None);
    post(&g, &u9, l, 1, &roster(&u9, 1)?, 11, -1)?;
    moved(&g, &u9, l, 11, -1, -1)?;
    eq!(lists(&g, &u9, l, 11)?, Vec::<i64>::new(), "released");
    // Two people run team 1. One sends 10 down; the other saves the AHL list he opened before that.
    let u6 = g.user("user_6")?;
    g.join(&u7, &u6, l, 1)?;
    post(&g, &u9, l, 1, &roster(&u9, 1)?, -1, 11)?;
    moved(&g, &u9, l, 11, 1, 1)?;
    let (old, farm) = (roster(&u6, 1)?, roster(&u6, 3)?);
    post(&g, &u9, l, 1, &roster(&u9, 1)?, 10, -1)?;
    post(&g, &u6, l, 3, &farm, -1, -1)?;
    eq!(lists(&g, &u9, l, 10)?, vec![3], "sent down, and an older AHL list saved after it");
    // An older NHL list alone leaves him there; a call-up made from it, his record after the list, brings him up.
    post(&g, &u6, l, 1, &old, -1, -1)?;
    eq!(lists(&g, &u9, l, 10)?, vec![3]);
    post(&g, &u9, l, 1, &roster(&u9, 1)?, -1, 10)?;
    moved(&g, &u9, l, 10, 1, 1)?;
    eq!(lists(&g, &u9, l, 10)?, vec![1], "called up");
    roster(&u6, 1)?;
    post(&g, &u9, l, 1, &roster(&u9, 1)?, 10, -1)?;
    post(&g, &u6, l, 1, &old, -1, -1)?;
    moved(&g, &u6, l, 10, 1, 1)?;
    eq!(lists(&g, &u9, l, 10)?, vec![1], "called up by one who had not read the list again");
    Ok(())
}

/// The game reads these lists whole into fixed buffers; one over it is a failed request ("error: connection").
fn long_lists(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let text = "x".repeat(150);
    for (path, root, limit) in [("newsitem", "newsItems", 102_400), ("leaguetransaction", "leaguetransaction", 307_200),
                                ("mailboxitem", "mailBoxItem", 122_880)] {
        let all: Vec<Value> = (0..1500).map(|n| json!({"n": n, "locString": text, "mailBoxItemType": "x"})).collect();
        g.lg(&u, l, &format!("{path}/add"), Some(json!({root: all})))?;
        let v = g.lg(&u, l, &format!("{path}/list"), None)?;
        let size = v.to_string().len();
        ensure!(size < limit && size > 90_000, "{path}: {size} bytes of {limit}");
        eq!(arr(&v[root]).last().map(|x| int(&x["n"])), Some(1499), "the newest are listed");
    }
    g.lg(&u, l, "tickprocessing/start", None)?;
    g.lg(&u, l, "tickprocessing/end", None)?;
    eq!(g.docs(l, "newsItems")?.len(), 1000, "an advance drops the oldest news");
    eq!(g.docs(l, "mailBoxItem")?.len(), 1500);
    let top = arr(&g.lg(&u, l, "freeagent/topranked/list", None)?["freeagents"]);
    eq!(top.len(), 5);
    eq!((top[0]["firstname"].clone(), top[0]["lastname"].clone()), (json!("P"), json!("N100")));
    ensure!(int(&top[0]["overallRtg"]) > 0 && top[0].as_object().is_some_and(|o| o.len() == 3), "{}", top[0]);
    Ok(())
}

/// The game sorts the transactions it reads by leaguetransactionId, the highest first, with a sort that scrambles equal
/// ids, and posts every one with the id 1000.
fn transactions(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let ids = |v: &Value| arr(&v["leaguetransaction"]).iter().map(|x| (int(&x["n"]), int(&x["leaguetransactionId"]))).collect::<Vec<_>>();
    let add = |from: i64, to: i64| -> R {
        let all: Vec<Value> = (from..to).map(|n| json!({"n": n, "leaguetransactionId": 1000, "transactiondate": 42273 + n / 10})).collect();
        g.lg(&u, l, "leaguetransaction/add", Some(json!({"leaguetransaction": all})))?;
        Ok(())
    };
    add(0, 60)?;
    let before = ids(&g.lg(&u, l, "leaguetransaction/list", None)?);
    add(60, 108)?;
    let after = ids(&g.lg(&u, l, "leaguetransaction/list", None)?);
    eq!(after.iter().map(|x| x.0).collect::<Vec<_>>(), (0..108).collect::<Vec<_>>());
    ensure!(after.windows(2).all(|w| w[0].1 < w[1].1), "a later transaction has the higher id: {after:?}");
    eq!(after[..60].to_vec(), before, "ids stay the same as more are added");
    Ok(())
}

fn added_once(c: &Ctx) -> R {
    let g = Gm::start(c, &template())?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    let class = |n: &str| Some(json!({"players": [{"bio": {"playerId": 0, "teamID": -1, "proTeamID": -1, "lastname": n, "position": 0,
        "contStatus": 0}}]}));
    let ids = g.lg(&u, l, "player/skaters/add", class("A"))?;
    eq!(g.lg(&u, l, "player/skaters/add", class("A"))?, ids, "the game's retry");
    ensure!(g.lg(&u, l, "player/skaters/add", class("B"))? != ids);
    // The ones an undone advance added are gone: the next try adds them again.
    g.lg(&u, l, "tickprocessing/start", None)?;
    let id = int(&g.lg(&u, l, "player/skaters/add", class("C"))?["playerIds"][0]);
    g.lg(&u, l, "tickprocessing/restore", None)?;
    eq!(g.lg(&u, l, &format!("player/{id}/info"), None)?, json!({}));
    let id = int(&g.lg(&u, l, "player/skaters/add", class("C"))?["playerIds"][0]);
    eq!(g.lg(&u, l, &format!("player/{id}/info"), None)?["bio"]["lastname"], json!("C"));
    Ok(())
}

/// The draft goes by the season just played, not the first one; a new schedule's games all get an id of their own.
fn later_seasons(c: &Ctx) -> R {
    let mut tpl = template();
    tpl["draftpicks"] = (0..2).map(|t| json!({"competitionId": 0, "consoleKey": t, "owner": t, "origTeamId": t, "year": 117,
        "round": 1, "pickOverAll": 0, "playerIndex": -1})).collect();
    let g = Gm::start(c, &tpl)?;
    let u = g.user("user_7")?;
    let l = g.create(&u, "L", 0)?;
    for (game, (year, team, wins)) in [(0, 0, 5), (0, 1, 30), (1, 0, 30), (1, 1, 5)].into_iter().enumerate() {
        g.lg(&u, l, &format!("periodType/season/game/{game}/boxscore/update"), Some(json!({"hometeamstats":
            {"team_id": team, "year": year, "league": 0, "homewins": wins, "awaywins": 0}})))?;
    }
    g.lg(&u, l, "player/rookies/2016/promoterookies", None)?;
    let picks = arr(&g.lg(&u, l, "draftpick/list", None)?["draftPick"]);
    let first = picks.iter().find(|d| int(&d["pickOverAll"]) == 0).map(|d| int(&d["origTeamId"]));
    eq!(first, Some(1), "last season's worst team picks first");

    g.lg(&u, l, "schedule/delete", None)?;
    let games: Vec<Value> = (0..3).map(|n| json!({"gameId": 0, "league": 0, "homeTeamId": 0, "awayTeamId": 1, "year": 2016, "month": 9,
        "day": n, "round": 0})).collect();
    g.lg(&u, l, "schedule/add/games", Some(json!({"schedule": games})))?;
    let mut ids: Vec<i64> = arr(&g.lg(&u, l, "schedule/list", None)?["schedule"]).iter().map(|x| int(&x["gameId"])).collect();
    ids.sort_unstable();
    ids.dedup();
    eq!(ids.len(), 3);
    Ok(())
}
