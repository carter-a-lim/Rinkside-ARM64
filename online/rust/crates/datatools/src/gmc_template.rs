//! tools/content/gmc_template.py, from the roster database (--db): GM Connected's league template.
//! The --save path (a Be a GM league save) is not ported: no such save was at hand to check
//! it against Python, so it says so and stops.
use crate::args::{self, die};
use crate::pyjson::{dumps_compact, Value};
use std::collections::{BTreeMap, HashMap, HashSet};
use std::path::Path;

/// A table's rows: the meta's field names (in the table's field order) and their values.
pub struct Tab {
    names: Vec<String>,
    col: HashMap<String, usize>,
    rows: Vec<Vec<Value>>,
}

#[derive(Clone, Copy)]
pub struct Rec<'a> {
    t: &'a Tab,
    i: usize,
}

impl<'a> Rec<'a> {
    pub fn opt(&self, k: &str) -> Option<&'a Value> {
        self.t.col.get(k).map(|&c| &self.t.rows[self.i][c])
    }
    /// `row[k]`
    pub fn get(&self, k: &str) -> Result<Value, String> {
        self.opt(k).cloned().ok_or_else(|| format!("KeyError: '{k}'"))
    }
    /// `row[k]`, a number
    pub fn num(&self, k: &str) -> Result<i128, String> {
        match self.opt(k) {
            Some(Value::Int(i)) => Ok(*i),
            Some(_) => Err(format!("TypeError: '{k}' is not a number")),
            None => Err(format!("KeyError: '{k}'")),
        }
    }
    pub fn v(&self, k: &str) -> Value {
        self.get(k).unwrap_or_else(|e| die(&e))
    }
    pub fn n(&self, k: &str) -> i128 {
        self.num(k).unwrap_or_else(|e| die(&e))
    }
    /// `row.get(k)` truthiness.
    pub fn truthy(&self, k: &str) -> bool {
        self.opt(k).is_some_and(Value::truthy)
    }
    pub fn items(&self) -> impl Iterator<Item = (&'a str, &'a Value)> + 'a {
        let (t, i) = (self.t, self.i);
        t.names.iter().zip(&t.rows[i]).map(|(n, v)| (n.as_str(), v))
    }
}

impl Tab {
    pub fn recs(&self) -> impl Iterator<Item = Rec<'_>> {
        (0..self.rows.len()).map(move |i| Rec { t: self, i })
    }
    /// A table of `rows` (values in `names` order), as `load` would read it.
    pub fn from_rows(names: Vec<String>, rows: Vec<Vec<Value>>) -> Tab {
        let col = names.iter().enumerate().map(|(i, n)| (n.clone(), i)).collect();
        Tab { names, col, rows }
    }
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes(b[at..at + 4].try_into().unwrap())
}

fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| c as char).collect()
}

/// `bytes.decode("cp1252", "replace")`.
fn cp1252(b: &[u8]) -> String {
    const HI: [u16; 32] = [
        0x20AC, 0xFFFD, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0xFFFD, 0x017D, 0xFFFD,
        0xFFFD, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0xFFFD, 0x017E, 0x0178,
    ];
    b.iter().map(|&c| if (0x80..0xA0).contains(&c) { char::from_u32(HI[c as usize - 0x80] as u32).unwrap() } else { c as char }).collect()
}

type FieldMeta = HashMap<String, (String, i128)>;

/// Err for a table too short for its header (Python's IndexError / struct.error).
fn table(raw: &[u8], meta: &FieldMeta) -> Result<Tab, String> {
    if raw.len() < 0x28 || raw.len() < 0x28 + raw[0x1C] as usize * 16 {
        return Err("index out of range".into());
    }
    let rec_len = be32(raw, 8) as usize;
    let max_rec = u16::from_be_bytes([raw[0x14], raw[0x15]]) as usize;
    let cur_rec = u16::from_be_bytes([raw[0x16], raw[0x17]]) as usize;
    let nf = raw[0x1C] as usize;
    // {short: (type, bit offset, bits)} in field order (a repeated short keeps its first place).
    let mut fields: Vec<(String, (u32, usize, usize))> = Vec::new();
    for k in 0..nf {
        let at = 0x28 + k * 16;
        let f = (be32(raw, at), be32(raw, at + 4) as usize, be32(raw, at + 12) as usize);
        let short = latin1(&raw[at + 8..at + 12]);
        match fields.iter_mut().find(|(s, _)| *s == short) {
            Some(slot) => slot.1 = f,
            None => fields.push((short, f)),
        }
    }
    let start = 0x28 + nf * 16;
    let records = &raw[start.min(raw.len())..(start + max_rec * rec_len).min(raw.len())];
    // {name: short}: a name two shorts share keeps its first place and the later short's value.
    let mut cols: Vec<(String, usize)> = Vec::new();
    for (k, (short, _)) in fields.iter().enumerate() {
        if let Some((name, _)) = meta.get(short) {
            match cols.iter_mut().find(|(n, _)| n == name) {
                Some(slot) => slot.1 = k,
                None => cols.push((name.clone(), k)),
            }
        }
    }
    let get = |i: usize, k: usize| -> Value {
        let (short, (t, off, bits)) = &fields[k];
        let a = i * rec_len;
        let slice = |x: usize, y: usize| &records[(a + x).min(records.len())..(a + y).min(records.len())];
        if *t == 0 {
            let raw = slice(off / 8, (off + bits) / 8);
            let raw = &raw[..raw.iter().position(|&c| c == 0).unwrap_or(raw.len())];
            return Value::Str(std::str::from_utf8(raw).map(str::to_string).unwrap_or_else(|_| cp1252(raw)));
        }
        let (b0, b1) = (off / 8, (off + bits + 7) / 8);
        let n = slice(b0, b1).iter().fold(0u128, |acc, &c| acc << 8 | c as u128);
        let v = (n >> (b1 * 8 - off - bits)) & ((1u128 << bits) - 1);
        Value::Int(v as i128 + meta.get(short).map_or(0, |m| m.1))
    };
    let rows = (0..cur_rec).map(|i| cols.iter().map(|&(_, k)| get(i, k)).collect()).collect();
    let names: Vec<String> = cols.into_iter().map(|(n, _)| n).collect();
    let col = names.iter().enumerate().map(|(i, n)| (n.clone(), i)).collect();
    Ok(Tab { names, col, rows })
}

/// The value of attribute `name` in a tag's text (the meta file uses no entities).
fn attr(tag: &str, name: &str) -> Option<String> {
    let pat = format!(" {name}=\"");
    let at = tag.find(&pat)? + pat.len();
    Some(tag[at..at + tag[at..].find('"')?].to_string())
}

/// `load`: the database's tables by their meta names (only the `wanted` ones: decoding the
/// other 120 would only cost memory).
pub fn load(db_path: &Path, meta_path: &Path, wanted: &[&str]) -> BTreeMap<String, Tab> {
    let xml = String::from_utf8_lossy(&args::read(meta_path)).into_owned();
    load_bytes(&args::read(db_path), &xml, wanted).unwrap_or_else(|e| die(&e))
}

/// `load(None, meta, raw)`: a database's `wanted` tables, the meta file's text given. Err with
/// Python's reason for what is no game database.
pub fn load_bytes(db: &[u8], xml: &str, wanted: &[&str]) -> Result<BTreeMap<String, Tab>, String> {
    let mut tables_meta: HashMap<String, (String, FieldMeta)> = HashMap::new();
    let mut current: Option<(String, String, FieldMeta)> = None;
    let tag = regex::Regex::new(r"<(/?)(table|field)\b[^>]*>").unwrap();
    for m in tag.captures_iter(&xml) {
        let text = m.get(0).unwrap().as_str();
        match (&m[1], &m[2]) {
            ("", "table") => {
                current = Some((attr(text, "shortname").unwrap_or_default(), attr(text, "name").unwrap_or_default(), FieldMeta::new()));
                if text.ends_with("/>") {
                    let (s, n, f) = current.take().unwrap();
                    tables_meta.insert(s, (n, f));
                }
            }
            ("/", "table") => {
                if let Some((s, n, f)) = current.take() {
                    tables_meta.insert(s, (n, f));
                }
            }
            ("", "field") => {
                if let Some((_, _, f)) = current.as_mut() {
                    let low = attr(text, "rangelow").filter(|s| !s.is_empty()).map_or(0, |s| s.parse::<i128>().unwrap_or_else(|_| die(&format!("ValueError: rangelow {s}"))));
                    f.insert(attr(text, "shortname").unwrap_or_default(), (attr(text, "name").unwrap_or_default(), low));
                }
            }
            _ => {}
        }
    }
    if !db.starts_with(b"DB") {
        return Err("not a game database".into());
    }
    if db.len() < 0x14 || db.len() < 0x18 + be32(db, 0x10) as usize * 8 {
        return Err("index out of range".into());
    }
    let (size, n) = (be32(db, 8) as usize, be32(db, 0x10) as usize);
    let start = 0x18 + n * 8;
    let index: Vec<(String, usize)> = (0..n).map(|i| (latin1(&db[0x18 + i * 8..0x1C + i * 8]), be32(&db, 0x1C + i * 8) as usize)).collect();
    let empty = FieldMeta::new();
    let mut out = BTreeMap::new();
    for (i, (short, off)) in index.iter().enumerate() {
        let end = if i + 1 < n { start + index[i + 1].1 } else { size };
        let (name, fmeta) = tables_meta.get(short).map_or((short.as_str(), &empty), |(n, f)| (n.as_str(), f));
        if !wanted.contains(&name) {
            continue;
        }
        let from = (start + off).min(db.len());
        out.insert(name.to_string(), table(&db[from..end.clamp(from, db.len())], fmeta)?);
    }
    Ok(out)
}

const NHL_TEAMS: i128 = 30;
/// exhibitionplayers.table of a goalie
pub const GOALIE: i128 = 1;
/// bio position: 0 C, 1 LW, 2 RW, 3 D, 4 G
pub const GOALIE_POSITION: i128 = 4;
pub const SKATER_RATINGS: &str = "acceleration aggression agility balance bodychecking defawareness deking discipline durability endurance faceoffs fightingskill handeye offawareness passing poise puckcontrol shotblocking slapaccuracy slapshotpower speed stickchecking strength wristaccuracy wristshotpower";
const GOALIE_RATINGS: &str = "aggression agility positioning breakaway durability endurance 5hole gsh gsl passing poise pokecheck puckplayfrequency reboundcontrol shotrecover speed ssh ssl vision";
pub const SKATER_GEAR: &str = "helmetbrand visortype visorcolor shoulderpads gloves skatebrand skatesocktuck stickflex stickcurve skaterocker pantstypecode stick sticktapecolor jerseytuck";
pub const LINE_SLOTS: &str = "g1 g2 l1c l1ld l1lw l1rd l1rw l2c l2ld l2lw l2rd l2rw l3c l3ld l3lw l3rd l3rw l4c l4lw l4rw pk3_1c pk3_1ld pk3_1rd pk3_2c pk3_2ld pk3_2rd pk4_1c pk4_1ld pk4_1lw pk4_1rd pk4_2c pk4_2ld pk4_2lw pk4_2rd pp1c pp1ld pp1lw pp1rd pp1rw pp2c pp2ld pp2lw pp2rd pp2rw pp4_1c pp4_1ld pp4_1lw pp4_1rd pp4_2c pp4_2ld pp4_2lw pp4_2rd s1 s2 s3 s4 s5 x1 x2 ot_1c ot_1ld ot_1lw ot_1rd ot_2c ot_2ld ot_2lw ot_2rd ot_3c ot_3ld ot_3lw ot_3rd";
pub const ROSTER_SIZE: usize = 40;

pub fn goalie_gear() -> Vec<String> {
    let mut g: Vec<String> = ["maskid", "masktype", "neckprotector", "pads"].map(String::from).to_vec();
    let zones = |part: &str, n: usize| (1..=n).flat_map(|z| "rgb".chars().map(move |c| format!("{part}zone{z}color_{c}"))).collect::<Vec<_>>();
    g.extend(zones("pads", 9));
    g.push("blocker".into());
    g.extend(zones("blocker", 9));
    g.push("trapper".into());
    g.extend(zones("trapper", 9));
    g.extend(zones("stick", 3));
    g.extend(["keepcustomiftraded", "keepcustomstickiftraded", "showcustomcolors", "showcustomstick", "stick", "sticktapecolor", "jerseytuck"].map(String::from));
    g
}

fn year(v: i128) -> i128 {
    if v >= 1900 { v - 1900 } else { v }
}

fn int(i: i128) -> Value {
    Value::Int(i)
}

fn obj(items: Vec<(&str, Value)>) -> Value {
    Value::Obj(items.into_iter().map(|(k, v)| (k.to_string(), v)).collect())
}

/// `bio_of(b, index, None)`: Err for a field the row lacks (KeyError) or a text where a year is.
pub fn bio_of(b: Rec, index: i128) -> Result<Value, String> {
    let v = |k: &str| b.get(k);
    let y = |k: &str| b.num(k).map(|n| int(year(n)));
    let signed = |k: &str| b.num(k).map(|n| int(if n >= 0 { year(n) } else { -1 }));
    let zero = || Ok(int(0));
    let items: Vec<(&str, Result<Value, String>)> = vec![
        ("firstname", v("firstname")), ("lastname", v("lastname")), ("birthplace", v("birthplace")),
        ("birthCityState", v("state")), ("intlCountry", v("intlcountry")), ("birthYear", y("year")),
        ("birthMonth", v("month")), ("birthDay", v("day")), ("playerId", Ok(int(index))), ("worldPlayerID", v("game_id")),
        ("playerArtID", v("artid")), ("playerHeadID", v("headid")), ("playerAudioID", v("audioid")),
        ("playerHasPortrait", v("hasportrait")), ("handedness", v("handedness")), ("height", v("height")),
        ("weight", v("weight")), ("position", v("position")), ("custom", zero()), ("teamID", v("team")),
        ("proTeamID", v("proteam")), ("ufaYear", y("yearufa")), ("draftTeam", v("draftteam")),
        ("draftYear", y("draftyear")), ("draftRound", v("draftround")), ("draftPosition", v("draftposition")),
        ("juniorLeague", v("juniorleague")), ("juniorTeam", v("juniorteam")), ("isDraftable", v("isdraftable")),
        ("leadership", zero()), ("tradeValue", zero()), ("potentialAccuracy", zero()), ("rookie", v("rookie")), ("jersey", v("jersey")),
        ("jerseyorg", v("jersey")), ("skincolor", v("skincolor")), ("eyecolorcode", v("eyecolorcode")),
        ("imsInjuryStatus", zero()), ("injurySeverity", zero()), ("imsInjuryStatusEndDate", zero()), ("injuryDate", zero()),
        ("injuryOrigDays", zero()), ("injurylongterm", zero()), ("isInjuryPlayable", zero()), ("injuryDaysLeft", zero()),
        ("injuryDailyMinutes", zero()), ("injuryEyeLeftEndDate", zero()), ("injuryEyeRightEndDate", zero()), ("injuryScarEndDate", zero()),
        ("injuryScarType", zero()), ("contCurrVal", v("contractdollars")), ("contCurrLen", v("contractlength")),
        ("contCurr2Way", v("contractis2way")), ("contExVal", v("extensiondollars")), ("contExLen", v("extensionlength")),
        ("contEx2Way", v("extensionis2way")), ("contNeedsEntryLevel", v("contractneedsentrylevel")),
        ("contMultiYear", v("contractismultiyear")), ("contStatus", v("contractstatus")),
        ("wiYearFirstSigned", signed("yearfirstsigned")),
        ("wiYearProDebut", signed("yearprodebut")),
        ("wiYearWaiverEligible", signed("yearwaivereligible")),
        ("wiNhlGamesPlayedCareer", v("nhlgamesplayedcareer")), ("nhlGamesPlayedRegularSeason", zero()),
        ("nhlGamesPlayedPlayoffs", zero()), ("ahlGamesPlayedRegularSeason", zero()), ("ahlGamesPlayedPlayoffs", zero()),
        ("wiDateLastChangedLeaguesCurrentSeason", zero()), ("wiDateLastClearedCurrentSeason", zero()),
        ("wiNhlDaysOnRosterSinceLastClearedWaivers", zero()), ("wiNhlGamesPlayedSinceLastClearedWaivers", zero()),
        ("wiNeedReEntryWaivers", Ok(Value::Bool(false))), ("wiProGamesPlayedCareer", v("progamesplayedcareer")),
        ("wiNhlGamesPlayedLastSeason", v("nhlgamesplayedlastseason")),
        ("wiNhlGamesMissedToInjuryCurrentSeason", zero()),
        ("wiNhlGamesMissedToInjuryLastSeason", v("nhlgamesmissedinjurylastseason")),
        ("nhlGamesPlayedTwoSeasonsAgo", v("nhlgamesplayedtwoseasonsago")),
        ("nhlGamesPlayedThreeSeasonsAgo", v("nhlgamesplayedthreeseasonsago")),
        ("numRetndSlryTrds", v("retainedsalarytrades")),
    ];
    // Python builds the dict in order: the first field missing is the KeyError.
    let mut out = Vec::with_capacity(items.len());
    for (k, x) in items {
        out.push((k, x?));
    }
    Ok(obj(out))
}

fn traits(a: Rec) -> Value {
    Value::List((0..32).map(|n| int(a.truthy(&format!("trait{n}")) as i128)).collect())
}

fn growth(a: Rec, d: &mut Vec<(String, Value)>) -> Result<(), String> {
    for k in ["growthtier", "growthletter", "growthspeed", "growthmod", "growthage"] {
        d.push((k.into(), a.get(k)?));
    }
    Ok(())
}

fn ratings(a: Rec, names: &str, prefix: &str) -> Result<Vec<(String, Value)>, String> {
    names.split(' ').map(|r| Ok((format!("{prefix}{r}"), a.get(&format!("c_{r}"))?))).collect()
}

/// Same rows as tools/content/skater_overall.py. Six per position, each a low, high,
/// category share, then (one-based slot, weight) pairs in worth2.brk order.
pub fn skater_overall(position: i64, ratings: &[i64; 25]) -> Option<i64> {
    static ROWS: std::sync::LazyLock<Vec<Vec<i64>>> = std::sync::LazyLock::new(|| {
        include_str!("../../../../../tools/content/skater-overall.csv").lines()
            .map(|line| line.split(',').map(|n| n.parse().expect("skater weight")).collect()).collect()
    });
    if !(0..=3).contains(&position) || ratings.iter().any(|v| !(0..=63).contains(v)) {
        return None;
    }
    let start = if position == 3 { 6 } else { 0 };
    let mut total = 0;
    for (i, row) in ROWS[start..start + 6].iter().enumerate() {
        let (low, high, share) = (row[0], row[1], row[2]);
        let mut sum = 0;
        for pair in row[3..].chunks_exact(2) {
            sum += (ratings[pair[0] as usize - 1] + 36) * pair[1];
        }
        // The attribute weights of each category sum to 100.
        let mut score = ((sum - low * 100) * 10 / (high - low)).max(0);
        if !matches!(i, 1 | 3) || sum <= high * 100 {
            score = score.min(999);
        }
        total += share * score;
    }
    Some((total / 1000).clamp(36, 99) - 36)
}

/// `skater_of`: Err for a field the row lacks (KeyError).
pub fn skater_of(a: Rec, position: i128) -> Result<Value, String> {
    let mut d = ratings(a, SKATER_RATINGS, "delta_p_")?;
    for (k, f) in [("shoot_passbias", "shoot_passbias"), ("pass_carrybias", "pass_carrybias"), ("off_defbias", "off_defbias"), ("p_fighting", "c_fighting"), ("p_style", "playerstyle")] {
        d.push((k.into(), a.get(f)?));
    }
    d.extend(ratings(a, SKATER_RATINGS, "p_")?);
    let mut ratings = [0; 25];
    for (slot, name) in ratings.iter_mut().zip(SKATER_RATINGS.split(' ')) {
        *slot = a.num(&format!("c_{name}"))? as i64;
    }
    let value = match skater_overall(position as i64, &ratings) {
        Some(v) => Value::Int(v as i128),
        None => a.get("c_overall")?,
    };
    d.push(("p_overall".into(), value));
    d.push(("traits".into(), traits(a)));
    growth(a, &mut d)?;
    Ok(Value::Obj(d))
}

/// `goalie_of`: Err for a field the row lacks (KeyError).
pub fn goalie_of(a: Rec) -> Result<Value, String> {
    let mut d = ratings(a, GOALIE_RATINGS, "delta_g_")?;
    for (k, f) in [("g_paddledown", "c_paddledown"), ("delta_g_consistency", "c_consistency"), ("g_style", "playerstyle")] {
        d.push((k.into(), a.get(f)?));
    }
    d.extend(ratings(a, GOALIE_RATINGS, "g_")?);
    d.push(("g_consistency".into(), a.get("c_consistency")?));
    d.push(("g_overall".into(), a.get("c_overall")?));
    d.push(("traits".into(), traits(a)));
    growth(a, &mut d)?;
    Ok(Value::Obj(d))
}

fn team_of(t: Rec, roster: Value) -> Value {
    let v = |k: &str| t.v(k);
    let masks: Vec<Value> = (0..7).flat_map(|n| [t.v(&format!("goaliemask{n}_starter")), t.v(&format!("goaliemask{n}_backup"))]).collect();
    obj(vec![
        ("artID", v("artid")), ("homeJerBase", v("jerseybackhome")), ("awayJerBase", v("jerseybackaway")),
        ("jerStyle", v("jerseystyle")), ("font", v("font")), ("pantsStyle", v("pantsstyle")), ("sockStyle", v("sockstyle")),
        ("teamId", v("index")), ("arenaID", v("arenaid")), ("worldTeamID", v("index")), ("audioID", v("audioid")),
        ("cityAudioID", v("audioid2")), ("coachHeadID", v("coachheadid")), ("fullname", v("fullname")),
        ("artabbr", v("artabbr")), ("cityname", v("shortname")), ("gloves", v("gloves")), ("helmet", v("helmetbrand")),
        ("itechVisorColor", v("itechvisorcolor")), ("spotlight", v("spotlight")), ("tunnel", v("tunnel")),
        ("priClrR", v("primarycolor_r")), ("priClrG", v("primarycolor_g")), ("priClrB", v("primarycolor_b")),
        ("secClrR", v("secondarycolor_r")), ("secClrG", v("secondarycolor_g")), ("secClrB", v("secondarycolor_b")),
        ("league", v("league")), ("leagueGroup", v("leaguegroup")), ("conferenceGroup", v("conferencegroup")),
        ("divisionGroup", v("divisiongroup")), ("customTeam", int(0)), ("teamStateCountry", v("state")),
        ("ahlAffiliate", v("ahlaffiliate")), ("rivalTeamWorldID", v("rivalteam")), ("playoff", int(0)), ("masks", Value::List(masks)),
        ("roster", roster),
    ])
}

const NHL_SLOTS: i128 = 30;
const AHL_FIRST_SLOT: i128 = 32;
const AHL_TEAMS: i128 = 30;

fn league_key(slot: i128) -> Option<i128> {
    if (0..NHL_SLOTS).contains(&slot) {
        Some(slot)
    } else if (AHL_FIRST_SLOT..AHL_FIRST_SLOT + AHL_TEAMS).contains(&slot) {
        Some(slot - AHL_FIRST_SLOT + NHL_SLOTS)
    } else {
        None
    }
}

fn opt_int(v: Option<i128>) -> Value {
    v.map_or(Value::Null, Value::Int)
}

/// `league_key(x) if x >= 0 else -1` (None when the key is not in the league).
fn key_or_minus(x: i128) -> Value {
    if x >= 0 { opt_int(league_key(x)) } else { int(-1) }
}

fn tab<'a>(t: &'a BTreeMap<String, Tab>, name: &str) -> &'a Tab {
    t.get(name).unwrap_or_else(|| die(&format!("KeyError: '{name}'")))
}

/// `{row[key]: row}` (a repeated key: the last row).
fn by<'a>(t: &'a Tab, key: &str) -> HashMap<i128, Rec<'a>> {
    t.recs().map(|r| (r.n(key), r)).collect()
}

fn build(tables: &BTreeMap<String, Tab>) -> Value {
    let players_tab: BTreeMap<i128, Rec> = tab(tables, "exhibitionplayers").recs().map(|p| (p.n("index"), p)).collect();
    let bio = by(tab(tables, "exhibitionplayerbiotable"), "game_id");
    let skaters = by(tab(tables, "exhibitionskaterai"), "game_id");
    let goalies = by(tab(tables, "exhibitiongoalieai"), "game_id");
    let sgear = by(tab(tables, "exhibitionskaterequipment"), "game_id");
    let ggear = by(tab(tables, "exhibitiongoalieequipment"), "game_id");
    let free: HashSet<i128> = tab(tables, "exhibitionfreeagents").recs().map(|f| f.n("playerindex")).collect();

    // {team: rows} in the order the teams first appear.
    let mut team_order: Vec<i128> = Vec::new();
    let mut by_team: HashMap<i128, Vec<Rec>> = HashMap::new();
    for r in tab(tables, "exhibitionrostertable").recs() {
        let t = r.n("team");
        by_team.entry(t).or_insert_with(|| { team_order.push(t); Vec::new() }).push(r);
    }
    let mut slot_of: HashMap<i128, i128> = HashMap::new();
    for slot in &team_order {
        for r in &by_team[slot] {
            slot_of.entry(r.n("playerindex")).or_insert(*slot);
        }
    }
    let ggear_keys = goalie_gear();
    let gear = |g: Option<&Rec>, keys: &[String]| -> Value {
        Value::Obj(keys.iter().map(|k| (k.clone(), g.and_then(|g| g.opt(k)).cloned().unwrap_or(int(0)))).collect())
    };
    let skater_gear: Vec<String> = SKATER_GEAR.split(' ').map(String::from).collect();

    let mut players = Vec::new();
    let mut in_league = HashSet::new();
    for (&index, p) in &players_tab {
        let Some(b) = bio.get(&p.n("playerid")) else { continue };
        let slot = slot_of.get(&index).copied();
        let key = slot.and_then(league_key);
        if key.is_none() && !(free.contains(&index) || matches!(slot, Some(30 | 31))) {
            continue;
        }
        let mut rec_bio = bio_of(*b, index).unwrap_or_else(|e| die(&e));
        rec_bio.set("teamID", int(key.unwrap_or(-1)));
        let guarded = |x: i128| int(if x >= 0 { league_key(x).unwrap_or(-1) } else { -1 });
        rec_bio.set("proTeamID", guarded(b.n("proteam")));
        rec_bio.set("draftTeam", guarded(b.n("draftteam")));
        if key.is_none() {
            for k in ["contCurrVal", "contCurrLen", "contCurr2Way", "contExVal", "contExLen", "contEx2Way"] {
                rec_bio.set(k, int(0));
            }
        }
        let pid = p.n("playerid");
        let mut rec = vec![("bio".to_string(), rec_bio)];
        if (b.n("position") == GOALIE_POSITION || p.n("table") == GOALIE) && goalies.contains_key(&pid) {
            rec.push(("attributesGoalie".into(), goalie_of(goalies[&pid]).unwrap_or_else(|e| die(&e))));
            rec.push(("equipmentGoalie".into(), gear(ggear.get(&pid), &ggear_keys)));
        } else if let Some(s) = skaters.get(&pid) {
            rec.push(("attributesSkater".into(), skater_of(*s, b.n("position")).unwrap_or_else(|e| die(&e))));
            rec.push(("equipmentSkater".into(), gear(sgear.get(&pid), &skater_gear)));
        } else {
            continue;
        }
        in_league.insert(index);
        players.push(Value::Obj(rec));
    }

    let mut teams: Vec<(i128, Value)> = Vec::new();
    for t in tab(tables, "exhibitionteams").recs() {
        let Some(key) = league_key(t.n("index")) else { continue };
        let mut rows: Vec<Rec> = by_team.get(&t.n("index")).map_or(vec![], |rs| rs.iter().filter(|r| in_league.contains(&r.n("playerindex"))).copied().collect());
        rows.sort_by_key(|r| r.n("key"));
        rows.truncate(ROSTER_SIZE);
        let pad = |vals: Vec<i128>, fill: i128| {
            let mut v: Vec<Value> = vals.into_iter().map(int).collect();
            v.resize(v.len().max(ROSTER_SIZE), int(fill));
            Value::List(v)
        };
        let col = |k: &str| rows.iter().map(|r| r.n(k)).collect::<Vec<_>>();
        let mut roster = vec![
            ("numPlayers".to_string(), int(rows.len() as i128)), ("teamId".into(), int(key)),
            ("playerID".into(), pad(col("playerindex"), -1)), ("rosterStatus".into(), pad(col("rosterstatus"), 0)),
            ("jerseys".into(), pad(col("jersey"), 0)), ("playerStyles".into(), pad(col("playerstyle"), 0)),
            ("isCaptain".into(), pad(rows.iter().map(|r| (r.n("captain") == 1) as i128).collect(), 0)),
            ("isAssistant".into(), pad(rows.iter().map(|r| (r.n("captain") == 2) as i128).collect(), 0)),
        ];
        for slot in LINE_SLOTS.split(' ') {
            roster.push((slot.into(), int(rows.iter().find(|r| r.truthy(slot)).map_or(-1, |r| r.n("playerindex")))));
        }
        let mut rec = team_of(t, Value::Obj(roster));
        rec.set("teamId", int(key));
        rec.set("worldTeamID", int(key));
        let link = |x: i128| int(if x >= 0 { league_key(x).unwrap_or(-1) } else { -1 });
        rec.set("ahlAffiliate", link(t.n("ahlaffiliate")));
        rec.set("rivalTeamWorldID", link(t.n("rivalteam")));
        teams.push((key, rec));
    }
    teams.sort_by_key(|t| t.0);

    let draft: Vec<Value> = tab(tables, "exhibitiondraftpick").recs().map(|d| obj(vec![
        ("consoleKey", d.v("key")), ("playerIndex", d.v("playerindex")), ("origTeamId", key_or_minus(d.n("origteamid"))),
        ("year", int(year(d.n("year")))), ("round", d.v("round")), ("owner", key_or_minus(d.n("owner"))), ("pickOverall", d.v("pickoverall")),
    ])).collect();
    let schedule: Vec<Value> = tab(tables, "nhlschedule").recs().map(|g| obj(vec![
        ("league", int(0)), ("homeTeamId", g.v("home")), ("awayTeamId", g.v("away")), ("month", g.v("month")),
        ("day", g.v("day")), ("round", g.v("round")),
    ])).collect();
    let mut strategies: Vec<(i128, Value)> = Vec::new();
    for st in tab(tables, "exhibitionteamstrategies").recs() {
        if let Some(key) = league_key(st.n("index")).filter(|k| *k < NHL_SLOTS) {
            let mut d = Value::Obj(st.items().filter(|(k, _)| *k != "index").map(|(k, v)| (k.to_string(), v.clone())).collect());
            d.set("teamId", int(key));
            strategies.push((key, d));
        }
    }
    strategies.sort_by_key(|s| s.0);
    let arenas: Vec<Value> = tab(tables, "exhibitionarena").recs().map(|a| obj(vec![
        ("arenaid", a.v("index")), ("arenaName", a.v("arenaname")), ("cityName", a.v("cityname")),
        ("maxAttendance", a.v("maxattendance")), ("avgAttendance", a.v("avgattendance")),
        ("periodHorn", a.v("periodhorn")), ("goalHorn", a.v("goalhorn")), ("chantAudioId", a.v("chantaudioid")),
        ("puck", a.v("puck")), ("arenaType", a.v("arenatype")), ("arenaArtId", a.v("arenaartid")),
        ("centerLine", a.v("centerline")), ("stanchion", a.v("stanchion")), ("powerring", a.v("powerring")),
        ("cityAudioId", a.v("cityaudioid")), ("arenaAudioId", a.v("arenaaudioid")),
    ])).collect();
    obj(vec![
        ("teams", Value::List(teams.into_iter().map(|t| t.1).collect())), ("players", Value::List(players)),
        ("draftpicks", Value::List(draft)), ("schedule", Value::List(schedule)),
        ("strategies", Value::List(strategies.into_iter().map(|s| s.1).collect())), ("arenas", Value::List(arenas)),
        ("nhlTeams", int(NHL_TEAMS)),
    ])
}

pub fn main(argv: &[String]) {
    let a = args::parse("gmc_template", argv, &[]);
    a.only(&["--db", "--save", "--meta", "--out"]);
    a.positionals(0, "");
    let (meta, out) = (a.req("--meta"), a.req("--out"));
    if a.get("--save").is_some() {
        die("rinkside-data gmc_template: --save (a Be a GM league) is not ported yet; run python tools/content/gmc_template.py");
    }
    let db = a.get("--db").unwrap_or_else(|| die("TypeError: --db is needed without --save"));
    let tables = ["exhibitionplayers", "exhibitionplayerbiotable", "exhibitionskaterai", "exhibitiongoalieai",
                  "exhibitionskaterequipment", "exhibitiongoalieequipment", "exhibitionfreeagents", "exhibitionrostertable",
                  "exhibitionteams", "exhibitiondraftpick", "nhlschedule", "exhibitionteamstrategies", "exhibitionarena"];
    let template = build(&load(Path::new(db), Path::new(meta), &tables));
    args::write(Path::new(out), dumps_compact(&template, false).as_bytes());
    let n = |k: &str| template.get(k).and_then(Value::as_list).map_or(0, Vec::len);
    println!("{} teams, {} players -> {out}", n("teams"), n("players"));
}
