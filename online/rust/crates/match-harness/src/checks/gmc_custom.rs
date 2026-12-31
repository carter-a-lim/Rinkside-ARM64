//! GM Connected custom rosters (online/matchserver/gmc_custom.py, gmc_roster.py and /api/gmc/roster):
//! a player uploads a roster save, and the leagues he creates (and his Team Select) start from the
//! official template with that roster's players. The inputs are test_gmc_roster.py's: its 64-team
//! template (`league`) and roster tables (`roster`), written here as a PS3 roster save with the
//! roster tables' descriptions of tools/content/data/nhlng-roster-meta.xml, and tools/content/data/player_gear.SYS-DATA,
//! a real roster save. What the overlay made is read from the league database
//! (gmc_custom_rosters.template, gzip JSON), an on-disk format both implementations share.

use super::gmc::{arr, int, Gm, P};
use crate::check::{Check, Ctx};
use crate::util::{repo_root, Fail, R};
use crate::{ensure, eq};
use serde_json::{json, Map, Value};
use std::collections::{BTreeMap, BTreeSet};
use std::io::{Read, Write};

macro_rules! t {
    ($($name:literal),+) => { &[$(concat!("test_gmc_roster.", $name)),+] };
}

pub fn checks() -> Vec<Check> {
    vec![
        Check { name: "gmc.custom_roster_api", run: api,
                covers: t!("RosterApiTest.test_upload_show_and_remove", "ReadRosterTest.test_other_files_are_refused",
                           "ReadRosterTest.test_a_ps3_roster_save_reads") },
        Check { name: "gmc.custom_roster_off_and_limits", run: off_and_limits, covers: &[] },
        Check { name: "gmc.custom_roster_overlay", run: overlay,
                covers: t!("OverlayTest.test_the_official_roster_changes_nothing",
                           "OverlayTest.test_a_fantasy_draft_moves_players_with_their_rights",
                           "OverlayTest.test_made_players_join_with_new_ids",
                           "OverlayTest.test_released_players_become_free_agents_and_others_stay",
                           "OverlayTest.test_an_nhl_team_keeps_23_and_sends_the_rest_down",
                           "OverlayTest.test_a_team_without_two_goalies_is_refused",
                           "OverlayTest.test_short_positions_play_out_of_position",
                           "CustomLeagueTest.test_a_roster_that_cannot_make_a_league_is_not_kept") },
        Check { name: "gmc.custom_roster_leagues", run: leagues,
                covers: t!("CustomLeagueTest.test_the_commissioners_roster_makes_his_leagues") },
        Check { name: "gmc.custom_roster_mixed", run: mixed, covers: &[] },
        Check { name: "gmc.custom_roster_matching", run: matching,
                covers: t!("OverlayTest.test_a_player_under_another_id_is_not_doubled",
                           "OverlayTest.test_the_same_man_under_two_ids_is_one_player",
                           "OverlayTest.test_an_id_the_roster_gives_another_man_keeps_its_league_record",
                           "OverlayTest.test_two_league_players_of_one_name_and_birth_date_match_neither") },
        Check { name: "gmc.custom_roster_mixed_names", run: mixed_names, covers: &[] },
        Check { name: "gmc.custom_roster_stale_overall", run: stale_overall, covers: &[] },
    ]
}

// --- test_gmc_roster.py's league and roster ---------------------------------------------------

const GOALIE: i64 = 4;
const DEFENCE: i64 = 3;
const LEAGUE_TEAMS: i64 = 64;

/// 23 a team: 3 goalies, 7 defencemen, 13 forwards.
fn shape() -> Vec<i64> {
    let mut s = vec![GOALIE; 3];
    s.extend([DEFENCE; 7]);
    for _ in 0..4 {
        s.extend([0, 1, 2]);
    }
    s.push(0);
    s
}

fn world_id(key: i64, n: i64) -> i64 {
    1000 + key * 40 + n
}

/// Coachella Valley / Henderson (keys 62 / 63) are roster slots 234 / 235.
fn slot_of(key: i64) -> i64 {
    match key {
        62 => 234,
        63 => 235,
        k => k,
    }
}

/// The official template: 64 teams of 23 (world id = league player id), with what Team Select's summaries
/// read (city, abbreviation, art, league, birth year). The schedule is any with 84 games for each of the
/// 32 NHL teams (gmc_template32.check), here 42 at home against the next 42.
fn league() -> Value {
    let (mut teams, mut players) = (Vec::new(), Vec::new());
    for key in 0..LEAGUE_TEAMS {
        let mut ids: Vec<i64> = (0..23).map(|n| world_id(key, n)).collect();
        ids.extend([-1; 17]);
        teams.push(json!({"teamId": key, "fullname": format!("TEAM {key}"), "cityname": format!("CITY {key}"),
                          "artabbr": format!("T{key}"), "artID": key, "league": if key < 32 { 0 } else { 1 },
                          "ahlAffiliate": if key < 32 { 32 + key } else { -1 },
                          "roster": {"numPlayers": 23, "teamId": key, "playerID": ids}}));
        for (n, pos) in shape().into_iter().enumerate() {
            let id = world_id(key, n as i64);
            let bio = json!({"playerId": id, "worldPlayerID": id, "teamID": key, "proTeamID": if key < 32 { key } else { -1 },
                "position": pos, "jersey": n, "contCurrVal": 300, "contStatus": 0, "birthYear": 100, "firstname": "P", "lastname": format!("R{id}"),
                "contCurrLen": 0, "contCurr2Way": 0, "contExVal": 0, "contExLen": 0, "contEx2Way": 0});
            players.push(if pos == GOALIE { json!({"bio": bio, "attributesGoalie": {"g_overall": 60}}) }
                         else { json!({"bio": bio, "attributesSkater": {"p_overall": 60}}) });
        }
    }
    let schedule: Vec<Value> = (0..32).flat_map(|home| (1..=42).map(move |k| json!({"league": 0, "homeTeamId": home,
        "awayTeamId": (home + k) % 32, "month": 9, "day": 0, "round": 0}))).collect();
    let nhl = |extra: fn(i64) -> Value| (0..32).map(extra).collect::<Vec<_>>();
    json!({"teams": teams, "players": players, "schedule": schedule, "nhlTeams": 32,
           "gmdata": nhl(|k| json!({"teamId": k, "salary": 0, "salarySpace": 0})),
           "staff": nhl(|k| json!({"teamId": k})), "strategies": nhl(|k| json!({"teamId": k})), "draftpicks": []})
}

/// league() for the real roster save: its world ids mostly name other players there; team 41's last
/// one becomes world id 1, a skater of the save on no league club, so the club keeps 18 skaters.
fn real_league() -> R<Value> {
    let mut tpl = league();
    for p in tpl["players"].as_array_mut().unwrap() {
        if p["bio"]["worldPlayerID"] == json!(world_id(41, 22)) {
            p["bio"]["worldPlayerID"] = json!(1);
        }
    }
    named_as_save(tpl)
}

/// `tpl` with each player of a world id of the real save named as the save's player of that id, as a roster made
/// from RinkSide's is: the overlay takes a roster player for the league player of his id only when that one has
/// his name or birth date (gmc_roster.Matcher).
fn named_as_save(mut tpl: Value) -> R<Value> {
    let names = save_names(&real_save()?)?;
    for p in tpl["players"].as_array_mut().ok_or("no players")? {
        if let Some((first, last)) = names.get(&int(&p["bio"]["worldPlayerID"])) {
            update(&mut p["bio"], json!({"firstname": first, "lastname": last}));
        }
    }
    Ok(tpl)
}

/// A roster save's player names (tools/content/gmc_template.py `load`, `Table`): game id -> (first name, last name), of
/// the names that are UTF-8.
fn save_names(raw: &[u8]) -> R<BTreeMap<i64, (String, String)>> {
    let mut db = Vec::new();
    flate2::read::ZlibDecoder::new(raw.get(0x30..).ok_or("short save")?).read_to_end(&mut db)?;
    let meta = meta()?;
    let (_, short, fields) = meta.iter().find(|t| t.0 == "exhibitionplayerbiotable").ok_or("no bio table in the meta")?;
    let be = |b: &[u8], at: usize| u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]]) as usize;
    let (size, n) = (be(&db, 8), be(&db, 0x10));
    let start = 0x18 + n * 8;
    let i = (0..n).find(|i| &db[0x18 + i * 8..0x1C + i * 8] == short.as_bytes()).ok_or("no bio table in the save")?;
    let end = start + if i + 1 < n { be(&db, 0x1C + (i + 1) * 8) } else { size - start };
    let t = &db[start + be(&db, 0x1C + i * 8)..end];
    let (rec_len, rows, nf) = (be(t, 8), u16::from_be_bytes([t[0x16], t[0x17]]) as usize, t[0x1C] as usize);
    let records = 0x28 + nf * 16;
    // field name -> (kind, bit offset, bits, rangelow)
    let mut at: BTreeMap<&str, (usize, usize, usize, i64)> = BTreeMap::new();
    for k in 0..nf {
        let d = 0x28 + k * 16;
        if let Some(f) = fields.iter().find(|f| f.1.as_bytes() == &t[d + 8..d + 12]) {
            at.insert(f.0.as_str(), (be(t, d), be(t, d + 4), be(t, d + 12), f.2));
        }
    }
    let get = |row: usize, name: &str| -> R<Result<i64, Option<String>>> {
        let &(kind, off, bits, low) = at.get(name).ok_or_else(|| Fail(format!("no field {name}")))?;
        let a = records + row * rec_len;
        if kind == 0 {
            let raw = &t[a + off / 8..a + (off + bits) / 8];
            let raw = &raw[..raw.iter().position(|b| *b == 0).unwrap_or(raw.len())];
            return Ok(Err(String::from_utf8(raw.to_vec()).ok()));
        }
        let (b0, b1) = (off / 8, (off + bits + 7) / 8);
        let v = t[a + b0..a + b1].iter().fold(0u64, |v, b| v << 8 | *b as u64) >> (b1 * 8 - off - bits);
        Ok(Ok((v & ((1u64 << bits) - 1)) as i64 + low))
    };
    let mut out = BTreeMap::new();
    for row in 0..rows {
        if let (Ok(id), Err(Some(first)), Err(Some(last))) = (get(row, "game_id")?, get(row, "firstname")?, get(row, "lastname")?) {
            out.insert(id, (first, last));
        }
    }
    Ok(out)
}

/// Roster tables `t` with each player of a world id of `tpl` named as there.
fn named_as(t: &mut Tables, tpl: &Value) -> R {
    let names: BTreeMap<i64, (Value, Value)> = arr(&tpl["players"]).iter()
        .map(|p| (int(&p["bio"]["worldPlayerID"]), (p["bio"]["firstname"].clone(), p["bio"]["lastname"].clone()))).collect();
    for r in rows(t, "exhibitionplayerbiotable")? {
        if let Some((first, last)) = names.get(&int(&r["game_id"])) {
            update(r, json!({"firstname": first, "lastname": last}));
        }
    }
    Ok(())
}

fn extra_skater(w: i64, ovr: i64) -> Value {
    json!({"game_id": w, "c_overall": ovr, "c_defawareness": 63, "c_stickchecking": 63,
           "c_shotblocking": 63, "c_offawareness": 63, "c_passing": 63, "c_speed": 63})
}

/// test_gmc_roster.roster: the tables of league() with every player on his team (`changes`: world id ->
/// team key), plus `extra` (world id, key, position, overall) the league has not, and `free` in its free agents.
fn roster(changes: &[(i64, i64)], extra: &[(i64, i64, i64, i64)], free: &[i64]) -> Vec<(&'static str, Vec<Value>)> {
    let mut t: BTreeMap<&'static str, Vec<Value>> = ["exhibitionplayers", "exhibitionplayerbiotable", "exhibitionskaterai",
        "exhibitiongoalieai", "exhibitionskaterequipment", "exhibitiongoalieequipment", "exhibitionrostertable",
        "exhibitionfreeagents"].into_iter().map(|n| (n, Vec::new())).collect();
    let mut entries: Vec<(i64, i64, i64, i64)> = (0..LEAGUE_TEAMS)
        .flat_map(|k| shape().into_iter().enumerate().map(move |(n, pos)| (world_id(k, n as i64), k, pos, 60))).collect();
    entries.extend_from_slice(extra);
    for (w, key, pos, ovr) in entries {
        let slot = slot_of(changes.iter().find(|c| c.0 == w).map_or(key, |c| c.1));
        t.get_mut("exhibitionplayers").unwrap().push(json!({"index": w, "playerid": w, "table": (pos == GOALIE) as i64}));
        t.get_mut("exhibitionplayerbiotable").unwrap().push(json!({"game_id": w, "position": pos, "firstname": "P",
            "lastname": format!("R{w}"), "team": slot, "proteam": if slot < 32 { slot } else { -1 }, "draftteam": -1, "jersey": w % 99}));
        t.get_mut(if pos == GOALIE { "exhibitiongoalieai" } else { "exhibitionskaterai" }).unwrap()
            .push(if pos != GOALIE && extra.iter().any(|e| e.0 == w) { extra_skater(w, ovr) }
                  else { json!({"game_id": w, "c_overall": ovr}) });
        if free.contains(&w) {
            t.get_mut("exhibitionfreeagents").unwrap().push(json!({"playerindex": w}));
        } else {
            let rows = t.get_mut("exhibitionrostertable").unwrap();
            let key = rows.len();
            rows.push(json!({"key": key, "team": slot, "playerindex": w, "rosterstatus": 1}));
        }
    }
    t.into_iter().collect()
}

// --- a roster save from tables -----------------------------------------------------------------

/// The roster tables' descriptions: (table name, shortname, [(field name, shortname, rangelow)]).
fn meta() -> R<Vec<(String, String, Vec<(String, String, i64)>)>> {
    let xml = std::fs::read_to_string(repo_root().join("tools/content/data/nhlng-roster-meta.xml"))?;
    let attr = |line: &str, name: &str| -> String {
        let pat = format!(" {name}=\"");
        line.find(&pat).map(|at| {
            let rest = &line[at + pat.len()..];
            rest[..rest.find('"').unwrap_or(0)].to_string()
        }).unwrap_or_default()
    };
    let mut out: Vec<(String, String, Vec<(String, String, i64)>)> = Vec::new();
    for line in xml.lines() {
        if line.trim_start().starts_with("<table ") {
            out.push((attr(line, "name"), attr(line, "shortname"), Vec::new()));
        } else if line.trim_start().starts_with("<field ") {
            let low = attr(line, "rangelow").parse().unwrap_or(0);
            out.last_mut().ok_or("field before a table")?.2.push((attr(line, "name"), attr(line, "shortname"), low));
        }
    }
    Ok(out)
}

const STR_BYTES: usize = 32;

/// A table as the game's database keeps it (tools/content/gmc_template.py Table): every field of its
/// description, a text one (any row gives a string) STR_BYTES bytes, a number 32 bits (value - rangelow).
fn table(fields: &[(String, String, i64)], rows: &[Value]) -> Vec<u8> {
    let texts: BTreeSet<&str> = fields.iter().filter(|f| rows.iter().any(|r| r[&f.0].is_string())).map(|f| f.0.as_str()).collect();
    let width = |f: &(String, String, i64)| if texts.contains(f.0.as_str()) { STR_BYTES } else { 4 };
    let rec_len: usize = fields.iter().map(width).sum();
    let mut out = vec![0u8; 0x28];
    out[8..12].copy_from_slice(&(rec_len as u32).to_be_bytes());
    out[0x14..0x16].copy_from_slice(&(rows.len() as u16).to_be_bytes());
    out[0x16..0x18].copy_from_slice(&(rows.len() as u16).to_be_bytes());
    out[0x1C] = fields.len() as u8;
    let mut bit = 0usize;
    for f in fields {
        let w = width(f);
        let kind: u32 = if w == STR_BYTES { 0 } else { 2 };
        out.extend(kind.to_be_bytes());
        out.extend((bit as u32).to_be_bytes());
        out.extend(f.1.as_bytes());
        out.extend(((w * 8) as u32).to_be_bytes());
        bit += w * 8;
    }
    for r in rows {
        for f in fields {
            if width(f) == STR_BYTES {
                let mut s = r[&f.0].as_str().unwrap_or("").as_bytes().to_vec();
                s.resize(STR_BYTES, 0);
                out.extend(s);
            } else {
                out.extend(((r[&f.0].as_i64().unwrap_or(0) - f.2) as u32).to_be_bytes());
            }
        }
    }
    out
}

fn crc32_bzip2(data: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &b in data {
        crc ^= (b as u32) << 24;
        for _ in 0..8 {
            crc = if crc & 0x8000_0000 != 0 { (crc << 1) ^ 0x04C1_1DB7 } else { crc << 1 };
        }
    }
    crc ^ 0xFFFF_FFFF
}

/// A PS3 roster save (tools/content/roster_xbox.py check): the magic, the file CRC at 0x10, the section's length
/// and CRC at 0x24, then the database's length and the zlib-packed database (online/matchserver/gmc_roster.py).
fn roster_save(tables: &[(&str, Vec<Value>)]) -> R<Vec<u8>> {
    let meta = meta()?;
    let mut blobs: Vec<(String, Vec<u8>)> = Vec::new();
    for (name, rows) in tables {
        let (_, short, fields) = meta.iter().find(|t| t.0 == *name).ok_or_else(|| Fail(format!("no table {name} in the meta")))?;
        blobs.push((short.clone(), table(fields, rows)));
    }
    let mut db = vec![0u8; 0x18];
    db[..2].copy_from_slice(b"DB");
    db[0x10..0x14].copy_from_slice(&(blobs.len() as u32).to_be_bytes());
    let mut off = 0u32;
    for (short, b) in &blobs {
        db.extend(short.as_bytes());
        db.extend(off.to_be_bytes());
        off += b.len() as u32;
    }
    for (_, b) in &blobs {
        db.extend(b);
    }
    let size = db.len() as u32;
    db[8..12].copy_from_slice(&size.to_be_bytes());
    let mut z = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    z.write_all(&db)?;
    let mut raw = b"PS3RosterFile".to_vec();
    raw.resize(0x2C, 0);
    raw.extend(size.to_be_bytes());
    raw.extend(z.finish()?);
    let section = (raw.len() - 0x2C) as u32;
    raw[0x24..0x28].copy_from_slice(&section.to_be_bytes());
    let crc = crc32_bzip2(&raw[0x2C..]);
    raw[0x28..0x2C].copy_from_slice(&crc.to_be_bytes());
    let mut h = flate2::Crc::new();
    h.update(&raw[0x1C..]);
    raw[0x10..0x14].copy_from_slice(&h.sum().to_be_bytes());
    Ok(raw)
}

fn real_save() -> R<Vec<u8>> {
    Ok(std::fs::read(repo_root().join("tools/content/data/player_gear.SYS-DATA"))?)
}

// --- helpers -----------------------------------------------------------------------------------

fn gm(c: &Ctx, tpl: &Value) -> R<Gm> {
    let g = Gm::start(c, tpl)?;
    g.gmc32.set(true);
    Ok(g)
}

/// /api/gmc/roster as `p`: (status, answer).
fn call(g: &Gm, p: &P, method: &str, query: &str, body: &[u8]) -> R<(u16, Value)> {
    let auth = format!("Bearer {}", p.token);
    let r = g.s.raw(method, &format!("/api/gmc/roster{query}"), &[("Authorization", &auth)], body)?;
    Ok((r.status, r.json()))
}

fn upload(g: &Gm, p: &P, query: &str, raw: &[u8]) -> R<(u16, Value)> {
    call(g, p, "POST", query, raw)
}

/// The stored custom template of `p` (None without one): parsed, its row's name and summary, its JSON text.
fn stored(g: &Gm, p: &P) -> R<Option<(Value, String, String, String)>> {
    let db = g.db()?;
    let row = db.query_row("SELECT template, name, summary FROM gmc_custom_rosters WHERE persona = ?", [p.x as i64],
                           |r| Ok((r.get::<_, Vec<u8>>(0)?, r.get::<_, String>(1)?, r.get::<_, String>(2)?)));
    let (blob, name, summary) = match row {
        Ok(r) => r,
        Err(rusqlite::Error::QueryReturnedNoRows) => return Ok(None),
        Err(e) => return Err(e.into()),
    };
    let mut text = Vec::new();
    flate2::read::GzDecoder::new(&blob[..]).read_to_end(&mut text)?;
    let text = String::from_utf8(text).map_err(|_| "the template is not UTF-8")?;
    Ok(Some((serde_json::from_str(&text)?, name, summary, text)))
}

fn by_world(tpl: &Value) -> BTreeMap<i64, Value> {
    arr(&tpl["players"]).into_iter().map(|p| (int(&p["bio"]["worldPlayerID"]), p)).collect()
}

fn rostered(tpl: &Value, key: i64) -> BTreeSet<i64> {
    let team = arr(&tpl["teams"]).into_iter().find(|t| int(&t["teamId"]) == key).unwrap_or(Value::Null);
    arr(&team["roster"]["playerID"]).iter().map(int).filter(|i| *i >= 0).collect()
}

fn on_team(tpl: &Value, key: i64) -> usize {
    arr(&tpl["players"]).iter().filter(|p| int(&p["bio"]["teamID"]) == key).count()
}

/// The `roster` answer without its upload time (checked apart).
fn summary(v: &Value) -> Value {
    let mut m: Map<String, Value> = v["roster"].as_object().cloned().unwrap_or_default();
    m.remove("uploaded");
    Value::Object(m)
}

/// A league's player record of world id `w`: its team.
fn team_in(g: &Gm, league: i64, w: i64) -> R<i64> {
    let players = g.docs(league, "players")?;
    players.values().find(|p| int(&p["bio"]["worldPlayerID"]) == w).map(|p| int(&p["bio"]["teamID"]))
        .ok_or_else(|| Fail(format!("league {league}: no player {w}")))
}

// --- the checks --------------------------------------------------------------------------------

fn api(c: &Ctx) -> R {
    let mut g = gm(c, &named_as_save(league())?)?;
    let u = g.user("user_1")?;
    eq!(g.s.raw("GET", "/api/gmc/roster", &[], b"")?.status, 401);
    eq!(call(&g, &u, "GET", "", b"")?, (200, json!({"roster": null})));
    // Files that are no roster save: the reason, shown to the player.
    eq!(upload(&g, &u, "?name=junk", b"not a roster")?,
        (400, json!({"error": "not a roster save (no RosterFile / PS3RosterFile magic)"})));
    let mut damaged = b"RosterFile".to_vec();
    damaged.resize(110, 0);
    eq!(upload(&g, &u, "", &damaged)?, (400, json!({"error": "file CRC mismatch: the roster save is damaged"})));
    // A real roster save is read; against this template one club is short (it has 19 players there).
    eq!(upload(&g, &u, "?name=real", &real_save()?)?,
        (400, json!({"error": "Team 41 has 2 goalies and 17 skaters (needs 2 and 18)"})));
    eq!(call(&g, &u, "GET", "", b"")?, (200, json!({"roster": null})), "a refused file is not kept");
    // Over 8 MB: refused before it is read.
    let (st, _) = upload(&g, &u, "", &vec![0u8; (8 << 20) + 1])?;
    eq!(st, 413);

    g.set_template(&league())?;
    g.s.restart()?;
    let save = roster_save(&roster(&[(world_id(0, 3), 1)], &[], &[]))?;
    let before = crate::util::now_unix();
    let (st, v) = upload(&g, &u, "?name=Draft%201", &save)?;
    eq!(st, 200, "{v}");
    eq!(summary(&v), json!({"players": 1472, "added": 0, "released": 0, "name": "Draft 1"}));
    let at = v["roster"]["uploaded"].as_f64().unwrap_or(0.0);
    ensure!(v["roster"]["uploaded"].is_f64() && at >= before - 1.0 && at <= crate::util::now_unix() + 1.0, "{v}");
    eq!(call(&g, &u, "GET", "", b"")?, (200, v.clone()));
    let (_, name, summary_text, _) = stored(&g, &u)?.ok_or("no stored roster")?;
    eq!((name, summary_text), ("Draft 1".to_string(), r#"{"players": 1472, "added": 0, "released": 0}"#.to_string()));
    // A name is trimmed to 64; none (or only spaces) is "Custom roster". A new upload replaces the old one.
    let long = "x".repeat(70);
    eq!(summary(&upload(&g, &u, &format!("?name=%20{long}%20"), &save)?.1)["name"], json!("x".repeat(64)));
    eq!(summary(&upload(&g, &u, "?name=%20%20", &save)?.1)["name"], json!("Custom roster"));
    eq!(summary(&upload(&g, &u, "", &save)?.1)["name"], json!("Custom roster"));
    eq!(call(&g, &u, "DELETE", "", b"")?, (200, json!({})));
    eq!(call(&g, &u, "GET", "", b"")?, (200, json!({"roster": null})));
    eq!(call(&g, &u, "DELETE", "", b"")?, (200, json!({})), "removing none is fine");
    Ok(())
}

fn off_and_limits(c: &Ctx) -> R {
    // Without GM Connected: 404, after the body is read (an oversized one is still 413).
    let s = c.server()?;
    let token = s.register("user_2")?;
    let auth = format!("Bearer {token}");
    for method in ["GET", "POST", "DELETE"] {
        let r = s.raw(method, "/api/gmc/roster", &[("Authorization", &auth)], if method == "POST" { b"x" } else { b"" })?;
        eq!((r.status, r.json()), (404, json!({"error": "GM Connected is off on this server"})), "{method}");
    }
    eq!(s.raw("POST", "/api/gmc/roster", &[("Authorization", &auth)], &vec![0u8; (8 << 20) + 1])?.status, 413);
    drop(s);

    // Ten uploads an hour per account, refused ones too; reading and removing are not counted.
    let g = gm(c, &league())?;
    let (a, b) = (g.user("user_3")?, g.user("user_4")?);
    for n in 0..10 {
        eq!(upload(&g, &a, "", b"junk")?.0, 400, "upload {n}");
    }
    let (st, v) = upload(&g, &a, "", b"junk")?;
    eq!(st, 429);
    ensure!(v["error"].as_str().is_some_and(|e| e.starts_with("too many attempts")), "{v}");
    eq!(call(&g, &a, "GET", "", b"")?.0, 200);
    eq!(call(&g, &a, "DELETE", "", b"")?.0, 200);
    eq!(upload(&g, &b, "", b"junk")?.0, 400, "another account has its own ten");
    Ok(())
}

fn overlay(c: &Ctx) -> R {
    let g = gm(c, &league())?;
    let users: Vec<P> = (0..2).map(|n| g.user(&format!("user_{}", 10 + n))).collect::<R<_>>()?;
    let official = league();
    let mut n = 0;
    // Each account takes ten uploads an hour.
    let mut up = |tables: Vec<(&'static str, Vec<Value>)>| -> R<(u16, Value, Option<Value>)> {
        let p = &users[n / 10];
        n += 1;
        let (st, v) = upload(&g, p, "?name=t", &roster_save(&tables)?)?;
        Ok((st, v, stored(&g, p)?.map(|s| s.0)))
    };

    // The official roster changes nothing.
    let (st, v, out) = up(roster(&[], &[], &[]))?;
    eq!((st, summary(&v)), (200, json!({"players": 1472, "added": 0, "released": 0, "name": "t"})));
    let out = out.ok_or("not stored")?;
    let teams = |t: &Value| by_world(t).into_iter().map(|(w, p)| (w, int(&p["bio"]["teamID"]))).collect::<BTreeMap<_, _>>();
    eq!(teams(&out), teams(&official));

    // A fantasy draft: players move with their rights and keep their league contracts.
    let (a, b) = (world_id(0, 3), world_id(1, 3));
    let (st, _, out) = up(roster(&[(a, 1), (b, 0)], &[], &[]))?;
    eq!(st, 200);
    let out = out.ok_or("not stored")?;
    let p = by_world(&out);
    eq!((int(&p[&a]["bio"]["teamID"]), int(&p[&a]["bio"]["proTeamID"])), (1, 1));
    eq!((int(&p[&b]["bio"]["teamID"]), int(&p[&b]["bio"]["proTeamID"])), (0, 0));
    let pid = int(&p[&a]["bio"]["playerId"]);
    ensure!(rostered(&out, 1).contains(&pid) && !rostered(&out, 0).contains(&pid));
    eq!((p[&a]["bio"]["contCurrVal"].clone(), p[&a]["bio"]["lastname"].clone()), (json!(300), json!(format!("R{a}"))));

    // A player made in the roster joins with a new id.
    let made = 99000;
    let (st, v, out) = up(roster(&[], &[(made, 2, 0, 75)], &[]))?;
    eq!((st, v["roster"]["added"].clone()), (200, json!(1)));
    let out = out.ok_or("not stored")?;
    let p = &by_world(&out)[&made];
    eq!(int(&p["bio"]["teamID"]), 2);
    let ids: BTreeSet<i64> = by_world(&official).values().map(|q| int(&q["bio"]["playerId"])).collect();
    ensure!(!ids.contains(&int(&p["bio"]["playerId"])), "{}", p["bio"]["playerId"]);
    eq!(p["attributesSkater"]["p_overall"], json!(11), "47 overall from the roster attributes");

    // Released: a free agent with no deal; on a club outside the league: stays where the league has him.
    let (gone, abroad) = (world_id(4, 5), world_id(5, 5));
    let (st, v, out) = up(roster(&[(abroad, 100)], &[], &[gone]))?;
    eq!((st, v["roster"]["released"].clone()), (200, json!(1)));
    let out = out.ok_or("not stored")?;
    let p = by_world(&out);
    eq!((int(&p[&gone]["bio"]["teamID"]), int(&p[&gone]["bio"]["contCurrVal"])), (-1, 0));
    eq!(int(&p[&abroad]["bio"]["teamID"]), 5);
    ensure!(rostered(&out, 5).contains(&int(&p[&abroad]["bio"]["playerId"])));

    // An NHL team keeps 23 and sends the rest to its farm club.
    let movers: Vec<(i64, i64)> = (10..12).map(|n| (world_id(40, n), 3)).collect();
    let (st, _, out) = up(roster(&movers, &[], &[]))?;
    eq!(st, 200);
    let out = out.ok_or("not stored")?;
    eq!((on_team(&out, 3), on_team(&out, 35)), (23, 25));

    // Short of defencemen: forwards play there (the league still checks out).
    let defence: Vec<(i64, i64)> = (3..7).map(|n| (world_id(9, n), 41)).collect();
    let extra: Vec<(i64, i64, i64, i64)> = (0..4).map(|n| (99100 + n, 9, 0, 50)).collect();
    eq!(up(roster(&defence, &extra, &[]))?.0, 200);

    // A team without two goalies: refused with the reason, and the roster before it is kept.
    let kept = stored(&g, &users[0])?.map(|s| s.0);
    let goalies: Vec<(i64, i64)> = (0..3).map(|n| (world_id(7, n), 8)).collect();
    let (st, v, out) = up(roster(&goalies, &[], &[]))?;
    eq!((st, v), (400, json!({"error": "Team 7 has 0 goalies and 20 skaters (needs 2 and 18)"})));
    eq!(out, kept);
    Ok(())
}

fn leagues(c: &Ctx) -> R {
    let g = gm(c, &league())?;
    let (me, other) = (g.user("user_5")?, g.user("user_6")?);
    let moved = world_id(0, 3);
    eq!(upload(&g, &me, "?name=My%20draft.ros", &roster_save(&roster(&[(moved, 1)], &[], &[]))?)?.0, 200);
    let mine = g.create(&me, "Draft league", 1)?;
    let theirs = g.create(&other, "Plain league", 1)?;
    eq!((team_in(&g, mine, moved)?, team_in(&g, theirs, moved)?), (1, 0));
    // A custom league's rights are its roster's: the official template's one-time repair is marked done.
    let fixed = |l: i64| g.count("SELECT COUNT(*) FROM gmc_fixes WHERE league = ? AND name = 'ahlrights'", l);
    eq!((fixed(mine)?, fixed(theirs)?), (1, 0));
    // Team Select before a league exists shows the player's own roster.
    let world_ids = |p: &P| -> R<BTreeSet<i64>> {
        Ok(arr(&g.as_(p, "protected/competition/0/team/1/players", None)?["players"]).iter()
            .map(|x| int(&x["bio"]["worldPlayerID"])).collect())
    };
    ensure!(world_ids(&me)?.contains(&moved) && !world_ids(&other)?.contains(&moved));
    let meta = |p: &P| g.as_(p, "protected/global/TemplateTeamMetaInfo", None);
    let (m_me, m_other) = (meta(&me)?, meta(&other)?);
    ensure!(m_me != m_other, "Team Select's team summaries are the custom roster's");
    let team_info = |p: &P| g.as_(p, "protected/competition/0/team/info", Some(json!({"listTeamId": [1]})));
    eq!(team_info(&me)?, team_info(&other)?, "team identities stay the official ones");
    // Removed: the next league is official again; the one made before keeps its players.
    eq!(call(&g, &me, "DELETE", "", b"")?.0, 200);
    let again = g.create(&me, "Back to official", 1)?;
    eq!((team_in(&g, again, moved)?, team_in(&g, mine, moved)?), (0, 1));
    eq!(meta(&me)?, m_other);
    // A renamed player: the league service knows him by the name he signed up with (#254), so his roster is
    // kept under that one too.
    let renamed = g.user("user_7")?;
    eq!(g.s.post_t("/api/account/username", json!({"username": "user_8"}), &renamed.token)?.0, 200);
    eq!(upload(&g, &renamed, "", &roster_save(&roster(&[(moved, 1)], &[], &[]))?)?.0, 200);
    let his = g.create(&renamed, "Renamed league", 1)?;
    eq!(team_in(&g, his, moved)?, 1, "a renamed player's league starts from his custom roster");
    Ok(())
}

/// Production swaps one implementation for the other: a custom roster one stored is the other's,
/// and both make the same template (the same JSON) and the same refusals of one file.
fn mixed(c: &Ctx) -> R {
    let other = c.other()?.clone();
    let official = real_league()?;
    let mut g = gm(c, &official)?;
    let (u, v) = (g.user("user_7")?, g.user("user_8")?);
    let mut tables = roster(&[(world_id(0, 3), 1)], &[(99000, 2, 0, 75)], &[world_id(4, 5)]);
    named_as(&mut tables, &official)?;
    let save = roster_save(&tables)?;
    let real = real_save()?;
    let mut damaged = real.clone();
    damaged[0x40] ^= 1;
    let mut short = roster(&[], &[], &[]);
    short.retain(|t| t.0 != "exhibitiongoalieai");
    let refusals = |g: &Gm| -> R<Vec<(u16, Value)>> {
        [b"junk".to_vec(), damaged.clone(), roster_save(&short)?].iter().map(|raw| upload(g, &v, "", raw)).collect()
    };
    let mut answers = Vec::new();
    for (who, imp) in [("first", c.imp.clone()), ("second", other.clone())] {
        if who == "second" {
            g.s.restart_as(&imp)?;
        }
        let (st, a) = upload(&g, &u, &format!("?name={who}"), &real)?;
        eq!(st, 200, "{} {a}", imp.name());
        let real_tpl = stored(&g, &u)?.ok_or("not stored")?;
        let (st, b) = upload(&g, &u, &format!("?name={who}"), &save)?;
        eq!(st, 200, "{} {b}", imp.name());
        let tpl = stored(&g, &u)?.ok_or("not stored")?;
        answers.push((summary(&a), summary(&b), real_tpl.3, real_tpl.2, tpl.3, refusals(&g)?));
    }
    let (x, y) = (&answers[0], &answers[1]);
    eq!(x.0["players"], y.0["players"]);
    eq!((&x.0["added"], &x.0["released"]), (&y.0["added"], &y.0["released"]));
    eq!(x.1["players"], y.1["players"]);
    eq!(x.3, y.3, "the real save's summary");
    ensure!(x.2 == y.2, "the real save's template differs between {} and {}", c.imp.name(), other.name());
    ensure!(x.4 == y.4, "the made template differs between {} and {}", c.imp.name(), other.name());
    eq!(x.5, y.5, "refusals");

    // Each reads what the other stored: the roster, and the leagues made from it.
    for imp in [c.imp.clone(), other] {
        let shown = call(&g, &u, "GET", "", b"")?;
        g.s.restart_as(&imp)?;
        eq!(call(&g, &u, "GET", "", b"")?, shown, "{} reads the other's roster", imp.name());
        let league = g.create(&u, &format!("By {}", imp.name()), 1)?;
        eq!(team_in(&g, league, world_id(0, 3))?, 1, "{}", imp.name());
        eq!(team_in(&g, league, 99000)?, 2, "{}", imp.name());
        let (st, w) = upload(&g, &u, &format!("?name={}", imp.name()), &save)?;
        eq!(st, 200, "{w}");
    }
    Ok(())
}

// --- which league player a roster player is (gmc_roster.Matcher) -------------------------------

type Tables = Vec<(&'static str, Vec<Value>)>;

fn rows<'a>(t: &'a mut Tables, name: &str) -> R<&'a mut Vec<Value>> {
    Ok(&mut t.iter_mut().find(|x| x.0 == name).ok_or_else(|| Fail(format!("no table {name}")))?.1)
}

/// The row of table `name` whose `k` is `w`.
fn row_of<'a>(t: &'a mut Tables, name: &str, k: &str, w: i64) -> R<&'a mut Value> {
    rows(t, name)?.iter_mut().find(|r| r[k] == json!(w)).ok_or_else(|| Fail(format!("no {name} row of {k} {w}")))
}

fn bio_at(tpl: &mut Value, w: i64) -> R<&mut Value> {
    let players = tpl["players"].as_array_mut().ok_or("no players")?;
    Ok(&mut players.iter_mut().find(|p| p["bio"]["worldPlayerID"] == json!(w)).ok_or_else(|| Fail(format!("no player {w}")))?["bio"])
}

fn update(v: &mut Value, with: Value) {
    for (k, x) in with.as_object().cloned().unwrap_or_default() {
        v[k] = x;
    }
}

/// A new player of the roster (link, ratings) with bio `bio`.
fn add_player(t: &mut Tables, w: i64, bio: Value, overall: i64) -> R {
    rows(t, "exhibitionplayers")?.push(json!({"index": w, "playerid": w, "table": 0}));
    rows(t, "exhibitionplayerbiotable")?.push(bio);
    rows(t, "exhibitionskaterai")?.push(extra_skater(w, overall));
    Ok(())
}

fn add_row(t: &mut Tables, team: i64, w: i64) -> R {
    let r = rows(t, "exhibitionrostertable")?;
    let key = r.len();
    r.push(json!({"key": key, "team": team, "playerindex": w, "rosterstatus": 1}));
    Ok(())
}

/// test_gmc_roster.OverlayTest.renumbered: the roster of league() with player `w` under the id `new` (the same
/// man: his name and birth date), his old id's bio kept but on no roster row: how a roster saved in the game
/// had some players.
fn renumbered(tpl: &mut Value, w: i64, new: i64) -> R<Tables> {
    update(bio_at(tpl, w)?, json!({"firstname": "P", "lastname": format!("R{w}"), "birthYear": 94, "birthMonth": 1,
                                   "birthDay": 7, "juniorLeague": -1, "juniorTeam": -1}));
    let mut t = roster(&[], &[], &[]);
    row_of(&mut t, "exhibitionrostertable", "playerindex", w)?["playerindex"] = json!(new);
    let old = row_of(&mut t, "exhibitionplayerbiotable", "game_id", w)?;
    update(old, json!({"year": 1994, "month": 1, "day": 7}));  // the tables' full year (gmc_template.year)
    let mut copy = old.clone();
    update(&mut copy, json!({"game_id": new, "juniorleague": 3, "juniorteam": 12}));
    add_player(&mut t, new, copy, 82)?;
    Ok(t)
}

/// The template `tpl` as the official one, then roster `t` uploaded: (summary, stored template).
fn with_template(g: &mut Gm, u: &P, tpl: &Value, t: &Tables) -> R<(Value, Value)> {
    g.set_template(tpl)?;
    g.s.restart()?;
    let (st, v) = upload(g, u, "?name=t", &roster_save(t)?)?;
    eq!(st, 200, "{v}");
    Ok((summary(&v), stored(g, u)?.ok_or("not stored")?.0))
}

fn named(tpl: &Value, last: &str) -> Vec<Value> {
    arr(&tpl["players"]).into_iter().filter(|p| p["bio"]["lastname"] == json!(last)).collect()
}

fn matching(c: &Ctx) -> R {
    let mut g = gm(c, &league())?;
    let u = g.user("user_20")?;
    let (w, new) = (world_id(0, 5), 88000);

    // A player under another id (his name and birth date): his league record, not a second one.
    let mut tpl = league();
    let t = renumbered(&mut tpl, w, new)?;
    let (s, out) = with_template(&mut g, &u, &tpl, &t)?;
    let same = named(&out, &format!("R{w}"));
    eq!(same.len(), 1, "one player, not his roster copy and his league record");
    let b = &same[0]["bio"];
    eq!((int(&b["playerId"]), int(&b["teamID"])), (w, 0), "his league record, on his team");
    eq!(same[0]["attributesSkater"]["p_speed"], json!(63), "with the roster's ratings");
    eq!((int(&b["juniorLeague"]), int(&b["juniorTeam"])), (-1, -1), "not the roster's junior club");
    eq!(s["added"], json!(0));
    let team0 = arr(&out["teams"]).into_iter().find(|t| int(&t["teamId"]) == 0).ok_or("no team 0")?;
    eq!(arr(&team0["roster"]["playerID"]).iter().filter(|i| int(i) == w).count(), 1);

    // The same man under two ids, both on rosters: the first row's.
    let mut tpl = league();
    let mut t = renumbered(&mut tpl, w, new)?;
    add_row(&mut t, 1, w)?;
    let (s, out) = with_template(&mut g, &u, &tpl, &t)?;
    eq!(s["added"], json!(0));
    eq!(named(&out, &format!("R{w}")).iter().map(|p| int(&p["bio"]["teamID"])).collect::<Vec<_>>(), vec![0], "the first row's (team 0)");

    // A PS3 roster from elsewhere: league player a's id is another man there (b: his name and birth date), and a
    // himself is under another id, his name without accents or case. Neither takes the other's name or contract.
    let mut tpl = league();
    let (a, b, a_there) = (world_id(0, 5), world_id(9, 5), 88000);
    update(bio_at(&mut tpl, a)?, json!({"contCurrVal": 311, "birthYear": 90, "birthMonth": 1, "birthDay": 1, "firstname": "Äb", "lastname": "Jämsen"}));
    update(bio_at(&mut tpl, b)?, json!({"contCurrVal": 222, "birthYear": 95, "birthMonth": 5, "birthDay": 5, "firstname": "Cd", "lastname": "Ef"}));
    let mut t = roster(&[], &[], &[]);
    update(row_of(&mut t, "exhibitionplayerbiotable", "game_id", a)?, json!({"firstname": "Cd", "lastname": "Ef", "year": 1995, "month": 5, "day": 5}));
    update(row_of(&mut t, "exhibitionplayerbiotable", "game_id", b)?, json!({"firstname": "Zz", "lastname": "Other", "year": 1999, "month": 9, "day": 9}));
    let mut there = row_of(&mut t, "exhibitionplayerbiotable", "game_id", a)?.clone();
    update(&mut there, json!({"game_id": a_there, "firstname": "AB", "lastname": "Jamsen", "year": 1991, "month": 2, "day": 2, "team": 4, "proteam": 4}));
    add_player(&mut t, a_there, there, 70)?;
    add_row(&mut t, 4, a_there)?;
    let (_, out) = with_template(&mut g, &u, &tpl, &t)?;
    let q: BTreeMap<i64, Value> = arr(&out["players"]).into_iter().map(|p| (int(&p["bio"]["playerId"]), p["bio"].clone())).collect();
    let look = |w: i64| (q[&w]["lastname"].clone(), int(&q[&w]["contCurrVal"]), int(&q[&w]["teamID"]));
    eq!(look(a), (json!("Jamsen"), 311, 4), "a's record: on team 4, where the roster has him (accents and case aside)");
    eq!(look(b), (json!("Ef"), 222, 0), "b's record: on team 0, as the roster's id of a");
    eq!(q.values().filter(|p| ["Ef", "Jamsen", "Jämsen"].contains(&p["lastname"].as_str().unwrap_or(""))).count(), 2);

    // Two league players of his name and birth date: neither is him (he is added).
    let mut tpl = league();
    let mut t = renumbered(&mut tpl, w, new)?;
    let his = bio_at(&mut tpl, w)?.clone();
    let twin = world_id(7, 5);
    update(bio_at(&mut tpl, twin)?, json!({"firstname": his["firstname"].clone(), "lastname": his["lastname"].clone(),
        "birthYear": his["birthYear"].clone(), "birthMonth": his["birthMonth"].clone(), "birthDay": his["birthDay"].clone()}));
    rows(&mut t, "exhibitionrostertable")?.retain(|r| r["playerindex"] != json!(twin));
    eq!(with_template(&mut g, &u, &tpl, &t)?.0["added"], json!(1));

    // Free agents by name: the roster gave league player a's id to another man (on a's team, a new record) and
    // has a under another id among its free agents: a's record is a free agent. League player c, under another
    // id on a junior club (no league team), stays the league's (on his club, or its farm club past 23).
    let mut tpl = league();
    let (a, c2) = (world_id(4, 5), world_id(5, 5));
    update(bio_at(&mut tpl, a)?, json!({"birthYear": 94, "birthMonth": 1, "birthDay": 7}));
    update(bio_at(&mut tpl, c2)?, json!({"birthYear": 93, "birthMonth": 3, "birthDay": 3}));
    let mut t = roster(&[], &[], &[]);
    for (w, new, born, other) in [(a, 88001, [1994, 1, 7], "Zz"), (c2, 88002, [1993, 3, 3], "Yy")] {
        let old = row_of(&mut t, "exhibitionplayerbiotable", "game_id", w)?;
        let mut him = old.clone();
        update(old, json!({"firstname": other, "lastname": "Other", "year": 1999, "month": 9, "day": 9}));
        update(&mut him, json!({"game_id": new, "year": born[0], "month": born[1], "day": born[2], "team": 100, "proteam": -1}));
        add_player(&mut t, new, him, 60)?;
    }
    rows(&mut t, "exhibitionfreeagents")?.push(json!({"playerindex": 88001}));
    add_row(&mut t, 100, 88002)?;
    let (s, out) = with_template(&mut g, &u, &tpl, &t)?;
    eq!((s["added"].clone(), s["released"].clone()), (json!(2), json!(1)));
    // by league id: the new man of a's roster id has a's world id too
    let p: BTreeMap<i64, Value> = arr(&out["players"]).into_iter().map(|p| (int(&p["bio"]["playerId"]), p)).collect();
    eq!((int(&p[&a]["bio"]["teamID"]), int(&p[&a]["bio"]["contCurrVal"]), p[&a]["bio"]["lastname"].clone()), (-1, 0, json!(format!("R{a}"))));
    // His league record keeps its stored rating (no attributes in this fixture). The 23
    // imported skaters/goalies now include minimum-rated skaters, so he makes the NHL cut.
    eq!((int(&p[&c2]["bio"]["teamID"]), int(&p[&c2]["bio"]["contCurrVal"])), (5, 300));
    eq!(arr(&out["players"]).iter().filter(|p| p["bio"]["lastname"] == json!("Other")).count(), 2);
    Ok(())
}

/// The real save against a template of its own players (the first implementation's from it), some of them under
/// other ids, under each other's ids, renamed, or namesakes: both implementations make the same template (the
/// same JSON text), and a player under another id is not doubled.
fn mixed_names(c: &Ctx) -> R {
    let other = c.other()?.clone();
    let mut g = gm(c, &real_league()?)?;
    let u = g.user("user_21")?;
    let real = real_save()?;
    let (st, v) = upload(&g, &u, "", &real)?;
    eq!(st, 200, "{v}");
    let mut tpl = stored(&g, &u)?.ok_or("not stored")?.0;
    let first_new = 1 + arr(&league()["players"]).iter().map(|p| int(&p["bio"]["playerId"])).max().unwrap_or(0);
    let players = tpl["players"].as_array_mut().ok_or("no players")?;
    let added: Vec<usize> = (0..players.len()).filter(|i| int(&players[*i]["bio"]["playerId"]) >= first_new).collect();
    ensure!(added.len() >= 102, "{} of the save's players added", added.len());
    let key = |p: &Value| [&p["firstname"], &p["lastname"], &p["birthYear"], &p["birthMonth"], &p["birthDay"]].map(|x| x.clone());
    let renumbered: Vec<[Value; 5]> = added[..20].iter().map(|i| key(&players[*i]["bio"])).collect();
    for (k, &i) in added[..100].iter().enumerate() {
        let b = &mut players[i]["bio"];
        let w = int(&b["worldPlayerID"]);
        let shouted = format!(" {}.", b["lastname"].as_str().unwrap_or("").to_ascii_uppercase());
        match k / 20 {
            0 => b["worldPlayerID"] = json!(w + 1_000_000),
            1 => {}  // each pair under the other's id, below
            2 => b["lastname"] = json!(shouted),
            3 => b["firstname"] = json!(format!("Renamed{k}")),  // his id and birth date
            _ => update(b, json!({"firstname": format!("Gone{k}"), "worldPlayerID": w + 2_000_000})),
        }
    }
    for k in (20..40).step_by(2) {
        let (x, y) = (int(&players[added[k]]["bio"]["worldPlayerID"]), int(&players[added[k + 1]]["bio"]["worldPlayerID"]));
        players[added[k]]["bio"]["worldPlayerID"] = json!(y);
        players[added[k + 1]]["bio"]["worldPlayerID"] = json!(x);
    }
    // two namesakes born the same day, neither under the roster's id
    let first = players[added[100]]["bio"].clone();
    for i in [added[100], added[101]] {
        let b = &mut players[i]["bio"];
        let w = int(&b["worldPlayerID"]);
        update(b, json!({"firstname": first["firstname"].clone(), "lastname": first["lastname"].clone(),
                         "birthYear": first["birthYear"].clone(), "birthMonth": first["birthMonth"].clone(),
                         "birthDay": first["birthDay"].clone(), "worldPlayerID": w + 3_000_000}));
    }

    let mut made = Vec::new();
    for imp in [c.imp.clone(), other] {
        g.set_template(&tpl)?;
        g.s.restart_as(&imp)?;
        let (st, v) = upload(&g, &u, "?name=names", &real)?;
        eq!(st, 200, "{} {v}", imp.name());
        let (out, _, summary_text, text) = stored(&g, &u)?.ok_or("not stored")?;
        made.push((summary(&v), summary_text, text, imp.name().to_string(), out));
    }
    let (x, y) = (&made[0], &made[1]);
    eq!((&x.0, &x.1), (&y.0, &y.1), "the summaries of {} and {}", x.3, y.3);
    ensure!(x.2 == y.2, "the template differs between {} and {}", x.3, y.3);
    for want in &renumbered {
        let n = arr(&x.4["players"]).iter().filter(|p| &key(&p["bio"]) == want).count();
        eq!(n, 1, "{want:?}: one player, not his roster copy and his league record");
    }
    Ok(())
}

// --- stale overalls ------------------------------------------------------------------------------

const SKATER_RATINGS: [&str; 25] = ["acceleration", "aggression", "agility", "balance", "bodychecking", "defawareness", "deking",
    "discipline", "durability", "endurance", "faceoffs", "fightingskill", "handeye", "offawareness", "passing", "poise",
    "puckcontrol", "shotblocking", "slapaccuracy", "slapshotpower", "speed", "stickchecking", "strength", "wristaccuracy",
    "wristshotpower"];
const GOALIE_RATINGS: [&str; 19] = ["aggression", "agility", "positioning", "breakaway", "durability", "endurance", "5hole", "gsh",
    "gsl", "passing", "poise", "pokecheck", "puckplayfrequency", "reboundcontrol", "shotrecover", "speed", "ssh", "ssl", "vision"];

/// A player's ratings in the official league: they vary, and his overall is their mean.
fn ratings_of(w: i64, n: usize) -> Vec<i64> {
    (0..n).map(|k| 20 + w % 25 + (w * 7 + k as i64 * 3) % 11).collect()
}

fn mean(v: &[i64]) -> i64 {
    (v.iter().sum::<i64>() as f64 / v.len() as f64).round() as i64
}

/// Skaters use the game formula even for a small discrepancy or a match to the official record.
fn stale_overall(c: &Ctx) -> R {
    let mut tpl = league();
    for p in tpl["players"].as_array_mut().ok_or("no players")? {
        let w = int(&p["bio"]["worldPlayerID"]);
        let goalie = p.get("attributesGoalie").is_some();
        let (names, pre, key, style): (&[&str], &str, &str, &str) = if goalie {
            (&GOALIE_RATINGS, "g_", "attributesGoalie", "g_style")
        } else {
            (&SKATER_RATINGS, "p_", "attributesSkater", "p_style")
        };
        let r = ratings_of(w, names.len());
        let a = p[key].as_object_mut().ok_or("no ratings")?;
        for (n, v) in names.iter().zip(&r) {
            a.insert(format!("{pre}{n}"), json!(v));
        }
        a.insert(format!("{pre}overall"), json!(mean(&r) + if w == world_id(9, 5) { 10 } else { 0 }));
        a.insert(style.into(), json!(1));
    }
    let g = gm(c, &tpl)?;
    let u = g.user("user_20")?;
    let (stale, near) = (world_id(3, 5), world_id(6, 5));
    let mut tables = roster(&[], &[], &[]);
    for (name, rows) in tables.iter_mut() {
        let names: &[&str] = match *name {
            "exhibitionskaterai" => &SKATER_RATINGS,
            "exhibitiongoalieai" => &GOALIE_RATINGS,
            _ => continue,
        };
        for row in rows.iter_mut() {
            let w = int(&row["game_id"]);
            let mut r = ratings_of(w, names.len());
            let mut overall = mean(&r);
            if w == stale {
                r = vec![55; names.len()];
                overall = 10;
            } else if w == near {
                overall += 3;
            } else if w == world_id(9, 5) {
                overall += 10; // the official record's: his ratings unedited
            }
            let o = row.as_object_mut().ok_or("not a row")?;
            for (n, v) in names.iter().zip(&r) {
                o.insert(format!("c_{n}"), json!(v));
            }
            o.insert("c_overall".into(), json!(overall));
            o.insert("playerstyle".into(), json!(1));
        }
    }
    let (st, _) = upload(&g, &u, "?name=t", &roster_save(&tables)?)?;
    eq!(st, 200);
    let out = stored(&g, &u)?.ok_or("not stored")?.0;
    let p = by_world(&out);
    let ovr = |w: i64| int(&p[&w]["attributesSkater"]["p_overall"]);
    // Four defensemen, game overalls 94, 77, 41 and 65, stored minus 36.
    eq!(ovr(stale), 58);
    eq!(ovr(near), 41);
    eq!(ovr(world_id(8, 5)), 5);
    eq!(ovr(world_id(9, 5)), 29);
    Ok(())
}
