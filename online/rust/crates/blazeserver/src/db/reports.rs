//! Game reports to games/reports_* and the legacy games_l/*reports_l (C# `Database.InsertReport`,
//! `InsertLegacyReport`). The C# server makes a column of every report member and attribute (a
//! table grows the columns its reports bring), so this does too, with the fix pass's rule for the
//! names (e2d6885): a name becomes a column only if, lower-cased, it is a plain name
//! (`[a-z0-9_]{1,63}`), quoted wherever it goes into SQL, at most 1000 columns a table. Every
//! value is a parameter.

use std::collections::{HashMap, HashSet};
use std::sync::Mutex;
use std::time::{Duration, Instant};

use blaze_proto::types::{GameReportingGameReport, GameReportingLegacyGameReport};
use blaze_proto::{Struct, Value};

use super::fields::{info, Kind};
use super::{Db, Error};
use crate::log::log_warn;

const MAX_COLUMNS: usize = 1000;
/// The variable type a Blaze 3 report carries (`ZamboniCommonComponents.Structs.TdfTagged.Report`).
pub const REPORT: &str = "ZamboniCommonComponents.Structs.TdfTagged.Report";

#[derive(Default)]
pub struct State {
    /// Each table's columns, read once; only `column` adds any.
    columns: Mutex<HashMap<String, HashSet<String>>>,
    /// (game, player) lines stored from the player's own report, with when (Database.OwnLines):
    /// other reports of the game only add the row.
    own_lines: Mutex<HashMap<(u64, u64), Instant>>,
}

/// A column's value, as the C# field type made it: the SQL type a new column gets, and the value
/// as text (cast in the SQL).
#[derive(Clone, Debug)]
pub enum Col {
    Numeric(String),
    Bigint(i64),
    Double(f64),
    Bool(bool),
    Text(String),
}

impl Col {
    fn sql_type(&self) -> &'static str {
        match self {
            Col::Numeric(_) => "NUMERIC(20,0)",
            Col::Bigint(_) => "BIGINT",
            Col::Double(_) => "DOUBLE PRECISION",
            Col::Bool(_) => "BOOLEAN",
            Col::Text(_) => "TEXT",
        }
    }

    fn cast(&self) -> &'static str {
        match self {
            Col::Numeric(_) => "numeric",
            Col::Bigint(_) => "bigint",
            Col::Double(_) => "float8",
            Col::Bool(_) => "boolean",
            Col::Text(_) => "text",
        }
    }

    fn text(&self) -> String {
        match self {
            Col::Numeric(s) | Col::Text(s) => s.clone(),
            Col::Bigint(v) => v.to_string(),
            Col::Double(v) => v.to_string(),
            Col::Bool(v) => v.to_string(),
        }
    }
}

/// An integer of C# width `w` as Database.MapType and InferType make it (ulong: NUMERIC; the
/// other integers BIGINT; bool BOOLEAN; byte and sbyte fall to TEXT there too). An i32 past its
/// range wraps as C#'s does: the game sends a grade that is no number as 0x80000000.
fn int_col(w: &str, v: i128) -> Col {
    match w {
        "bool" => Col::Bool(v != 0),
        "u64" => Col::Numeric((v as u64).to_string()),
        "u8" | "i8" => Col::Text(v.to_string()),
        "i32" => Col::Bigint(v as i32 as i64),
        _ => Col::Bigint(v as i64),
    }
}

fn plain(v: &Value) -> Option<Col> {
    Some(match v {
        Value::Int(i) => Col::Bigint(*i as i64),
        Value::Str(s) => Col::Text(s.clone()),
        Value::Float(f) => Col::Double(*f as f64),
        _ => return None,
    })
}

/// Database.CollectColumns: a struct's members by tag, nested structs' and variables' members in
/// the same row, a map's entries by key; absent ints count as their default 0 (a C# field always
/// has a value), absent strings and enums never. A name twice keeps its last value.
pub fn collect(strukt: &str, s: &Struct, row: &mut Vec<(String, Col)>) {
    for f in info().fields(strukt) {
        let v = s.fields.iter().find(|(t, _)| *t == f.tag).map(|(_, v)| v);
        match (&f.kind, v) {
            (Kind::Int { enumerated: true, .. }, _) => {}
            (Kind::Int { w, .. }, v) => put(row, &tag_name(f), int_col(w, v.and_then(Value::as_int).unwrap_or(0))),
            (Kind::Float, v) => put(row, &tag_name(f), Col::Double(match v { Some(Value::Float(x)) => *x as f64, _ => 0.0 })),
            (Kind::Str, Some(Value::Str(x))) => put(row, &tag_name(f), Col::Text(x.clone())),
            (Kind::Struct(n), Some(Value::Struct(x))) => collect(n, x, row),
            (Kind::Struct(n), None) => collect(n, &Struct::new(), row),
            (Kind::Var, Some(Value::Variable(Some(var)))) => {
                if let (Some(n), Value::Struct(x)) = (info().by_tdf_id(var.tdf_id), &var.value) {
                    collect(n, x, row);
                }
            }
            (Kind::Map { .. }, Some(Value::Map(m))) => {
                for (k, v) in &m.items {
                    let key = match k { Value::Str(s) => s.clone(), k => k.as_int().map(|i| i.to_string()).unwrap_or_default() };
                    if let Some(c) = plain(v) {
                        put(row, &key, c);
                    }
                }
            }
            _ => {}
        }
    }
}

fn tag_name(f: &super::fields::Field) -> String {
    blaze_proto::tag_name(f.tag)
}

/// Keyed by the column name a key becomes, so two keys of one column keep the last value.
fn put(row: &mut Vec<(String, Col)>, key: &str, c: Col) {
    let key = column_name(key);
    match row.iter_mut().find(|(k, _)| *k == key) {
        Some(x) => x.1 = c,
        None => row.push((key, c)),
    }
}

/// A legacy attribute's value (Database.ParseLegacy): an integer, else a number, else text.
fn legacy(raw: &str) -> Col {
    if let Ok(v) = raw.trim().parse::<i64>() {
        return Col::Bigint(v);
    }
    // .NET's double.TryParse (Float, invariant): no hex, no "inf"/"nan" words in other spellings.
    match raw.trim().parse::<f64>() {
        Ok(v) if raw.trim().chars().all(|c| c.is_ascii_digit() || matches!(c, '.' | '-' | '+' | 'e' | 'E')) => Col::Double(v),
        _ => Col::Text(raw.to_string()),
    }
}

/// The allow-list: the quoted column for a report key, None for one that is skipped.
fn column_name(key: &str) -> String {
    let c = key.to_lowercase();
    if c == "ctid" { "ct_id".to_string() } else { c }
}

fn safe(key: &str) -> Option<String> {
    let c = column_name(key);
    (!c.is_empty() && c.len() <= 63 && c.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit() || b == b'_')).then_some(c)
}

pub fn report_table(game_type: &str) -> &'static str {
    match game_type {
        "gameType1" => "reports_vs",
        "gameType2" => "reports_so",
        "gameType3" => "reports_otp",
        "gameType6" => "reports_hut",
        // EASHL's other games (club and Drop-In) are team games like Online Team Play.
        _ => "reports_otp",
    }
}

impl Db {
    /// A table's columns (C# `Database.Columns`), read once and kept as `column` adds them: the
    /// EASHL stats read reports_otp and games by what their reports brought.
    pub async fn columns(&self, table: &str) -> Result<HashSet<String>, Error> {
        if let Some(c) = self.reports.columns.lock().unwrap().get(table) {
            return Ok(c.clone());
        }
        let rows = self.rows("SELECT column_name::text FROM information_schema.columns WHERE table_schema = 'public' AND table_name = $1", &[table]).await?;
        let set: HashSet<String> = rows.iter().map(|r| r.get(0)).collect();
        Ok(self.reports.columns.lock().unwrap().entry(table.to_string()).or_insert(set).clone())
    }

    /// The quoted column for `key` in `table`, added if new.
    async fn column(&self, table: &'static str, key: &str, sample: &Col) -> Result<Option<String>, Error> {
        let Some(c) = safe(key) else {
            log_warn!("Database", "{table}: report key skipped, not a plain name ({} chars)", key.chars().count());
            return Ok(None);
        };
        let known = self.reports.columns.lock().unwrap().get(table).map(|s| (s.contains(&c), s.len()));
        let (has, count) = match known {
            Some(k) => k,
            None => {
                let rows = self.rows("SELECT column_name::text FROM information_schema.columns WHERE table_schema = 'public' AND table_name = $1", &[table]).await?;
                let set: HashSet<String> = rows.iter().map(|r| r.get(0)).collect();
                let k = (set.contains(&c), set.len());
                self.reports.columns.lock().unwrap().entry(table.to_string()).or_insert(set);
                k
            }
        };
        if !has {
            if count >= MAX_COLUMNS {
                log_warn!("Database", "{table}: report key {c} skipped, the table has {count} columns");
                return Ok(None);
            }
            // `table` is one of the fixed names, `c` passed the allow-list: no client text is SQL.
            self.rows(&format!("ALTER TABLE {table} ADD COLUMN IF NOT EXISTS \"{c}\" {}", sample.sql_type()), &[]).await?;
            self.reports.columns.lock().unwrap().entry(table.to_string()).or_default().insert(c.clone());
        }
        Ok(Some(format!("\"{c}\"")))
    }

    /// One row's upsert: the key columns, then every column; on conflict only the columns
    /// (games' gtyp is set by its first report only).
    async fn upsert(&self, table: &'static str, key: &[(&str, Col)], extra: Option<(&str, Col)>, row: &[(String, Col)]) -> Result<(), Error> {
        let mut cols = Vec::new();
        let mut vals = Vec::new();
        let mut args = Vec::new();
        for (name, c) in key.iter().map(|(n, c)| (n.to_string(), c)).chain(extra.iter().map(|(n, c)| (n.to_string(), c))) {
            args.push(c.text());
            cols.push(name);
            vals.push(format!("${}::{}", args.len(), c.cast()));
        }
        let mut set = Vec::new();
        for (k, c) in row {
            if let Some(col) = self.column(table, k, c).await? {
                args.push(c.text());
                vals.push(format!("${}::{}", args.len(), c.cast()));
                set.push(format!("{col} = EXCLUDED.{col}"));
                cols.push(col);
            }
        }
        let keys: Vec<&str> = key.iter().map(|(n, _)| *n).collect();
        let update = if set.is_empty() { "NOTHING".to_string() } else { format!("UPDATE SET {}", set.join(", ")) };
        let sql = format!("INSERT INTO {table} ({}) VALUES ({}) ON CONFLICT ({}) DO {update}", cols.join(", "), vals.join(", "), keys.join(", "));
        let args: Vec<&str> = args.iter().map(String::as_str).collect();
        self.exec(&sql, &args).await
    }

    fn note_own_line(&self, game: u64, player: u64) {
        let mut o = self.reports.own_lines.lock().unwrap();
        o.retain(|_, at| at.elapsed() < Duration::from_secs(86400));
        o.insert((game, player), Instant::now());
    }

    fn own_line_stored(&self, game: u64, player: u64) -> bool {
        self.reports.own_lines.lock().unwrap().contains_key(&(game, player))
    }

    /// A Blaze 3 report (Database.InsertReport): the games row from the game info, a row per player.
    pub async fn insert_report(&self, r: &GameReportingGameReport, reporter: u64) -> Result<(), Error> {
        let game = r.game_reporting_id;
        let gid = Col::Numeric(game.to_string());
        let report = r.report.as_deref().and_then(|v| match (&v.value, info().by_tdf_id(v.tdf_id)) {
            (Value::Struct(s), Some(REPORT)) => Some(s),
            _ => None,
        });
        let mut row = Vec::new();
        let empty = Struct::new();
        let info_report = report.and_then(|s| s.strukt("GAMR")).unwrap_or(&empty);
        collect("ZamboniCommonComponents.Structs.TdfTagged.GameInfoReport", info_report, &mut row);
        let gtyp = r.game_type_name.clone().map(|t| ("gtyp", Col::Text(t)));
        self.upsert("games", &[("game_id", gid.clone())], gtyp, &row).await?;

        // A player dropped in the first seconds reports no player data.
        let Some(lines) = report.and_then(|s| s.map("PLYR")) else { return Ok(()) };
        let table = report_table(r.game_type_name.as_deref().unwrap_or(""));
        for (id, line) in lines {
            let Some(user) = id.as_int().map(|i| i as u64) else { continue };
            let mut row = Vec::new();
            if !self.own_line_stored(game, user) {
                if let Value::Struct(s) = line {
                    collect("ZamboniCommonComponents.Structs.TdfTagged.PlayerReport", s, &mut row);
                }
            }
            self.upsert(table, &[("game_id", gid.clone()), ("user_id", Col::Numeric(user.to_string()))], None, &row).await?;
            if user == reporter {
                self.note_own_line(game, user);
            }
        }
        Ok(())
    }

    /// A legacy report (Database.InsertLegacyReport).
    pub async fn insert_legacy_report(&self, r: &GameReportingLegacyGameReport, reporter: i64) -> Result<(), Error> {
        let game = r.game_reporting_id;
        // C# writes the id through a long: one past i64 wraps there as here.
        let gid = Col::Bigint(game as i64);
        self.exec("INSERT INTO games_l (game_id, fnsh, gtyp) VALUES ($1::bigint, $2::boolean, $3::bigint) ON CONFLICT (game_id) DO NOTHING",
            &[&(game as i64).to_string(), &r.finished.to_string(), &r.game_type_id.to_string()]).await?;
        let attrs: Vec<(String, Col)> = r.attribute_map.iter().flatten().map(|(k, v)| (k.clone(), legacy(v))).collect();
        for a in attrs {
            self.upsert("games_l", &[("game_id", gid.clone())], None, std::slice::from_ref(&a)).await?;
        }
        let table = match r.game_type_id {
            2 => "so_reports_l",
            3 => "otp_reports_l",
            6 => "hut_reports_l",
            _ => "reports_l",
        };
        let players = r.player_report_map.as_deref().unwrap_or(&[]);
        for (user, _) in players {
            self.upsert(table, &[("game_id", gid.clone()), ("user_id", Col::Bigint(*user))], None, &[]).await?;
        }
        for (user, line) in players {
            if self.own_line_stored(game, *user as u64) {
                continue;
            }
            for (k, v) in line.attribute_map.iter().flatten() {
                self.upsert(table, &[("game_id", gid.clone()), ("user_id", Col::Bigint(*user))], None, &[(k.clone(), legacy(v))]).await?;
            }
            if *user == reporter {
                self.note_own_line(game, *user as u64);
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn an_i32_wraps_as_in_csharp() {
        let text = |w, v| int_col(w, v).text();
        assert_eq!(text("i32", 0x8000_0000), "-2147483648");
        assert_eq!(text("i32", -3), "-3");
        assert_eq!(text("i32", 100), "100");
        assert_eq!(text("u32", 0x8000_0000), "2147483648");
    }
}
