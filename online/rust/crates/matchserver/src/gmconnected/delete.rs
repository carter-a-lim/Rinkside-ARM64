//! gmconnected.py's league deletion (docs/online/gm-connected.md 1.4b): a commissioner deletes his
//! league (the launcher, /api/gmc/leagues), and a league nobody advanced for UNUSED_DAYS goes
//! (checked at start and every UNUSED_CHECK).

use super::json::{self, Fail, R};
use super::store::{Inner, Store};
use super::GmConnected;
use crate::info;
use serde_json::{json, Value};
use std::sync::Arc;
use std::time::Duration;

/// A league not advanced for this long is deleted (drop_unused).
pub const UNUSED_DAYS: i64 = 90;
const UNUSED_CHECK: Duration = Duration::from_secs(86400);
/// The tables with a "league" column (gmc_leagues is by id).
const LEAGUE_TABLES: [&str; 15] = ["gmc_members", "gmc_states", "gmc_docs", "gmc_tick_docs", "gmc_tick_states",
                                  "gmc_tick_info", "gmc_fixes", "gmc_invites", "gmc_counters", "gmc_mail_hidden",
                                  "gmc_seen", "gmc_tick_run", "gmc_tick_writes", "gmc_votes", "gmc_results"];

impl Inner {
    /// `Store.drop_league`: every record of a league, in this tx, and its parsed records.
    pub(super) fn drop_league(&mut self, league: i64) -> R<()> {
        self.exec("DELETE FROM gmc_leagues WHERE id = ?", [league])?;
        for table in LEAGUE_TABLES {
            self.exec(&format!("DELETE FROM {table} WHERE league = ?"), [league])?;
        }
        self.forget_league(league);
        self.forget_recent(league);
        Ok(())
    }
}

/// `drop_unused`: deletes the leagues not advanced for UNUSED_DAYS (since they were made, when never
/// advanced) as of `now`; their ids.
pub fn drop_unused(store: &Store, now: f64) -> R<Vec<i64>> {
    let before = now - (UNUSED_DAYS * 86400) as f64;
    let old: Vec<i64> = store.tx(|db| {
        Ok(db.conn.prepare("SELECT id FROM gmc_leagues WHERE COALESCE(advanced, created) < ?")?
            .query_map([before], |r| r.get(0))?.collect::<Result<_, _>>()?)
    })?;
    for &league in &old {
        // one at a time: other leagues' requests wait on the lock in between
        store.tx(|db| db.drop_league(league))?;
    }
    if !old.is_empty() {
        info!("gmc: deleted leagues {} (not advanced for {UNUSED_DAYS} days)",
              old.iter().map(i64::to_string).collect::<Vec<_>>().join(", "));
        super::release_memory();
    }
    Ok(old)
}

/// `_check_unused_later`: drop_unused every `every` while the server runs.
pub fn check_unused_later(store: Arc<Store>, every: Duration) -> std::io::Result<()> {
    std::thread::Builder::new().name("gmc-unused".into()).spawn(move || loop {
        std::thread::sleep(every);
        if let Err(e) = drop_unused(&store, crate::py::now()) {
            crate::error!("gmc: unused leagues: {}", e.0);
        }
    })?;
    Ok(())
}

impl GmConnected {
    /// Deletes the unused leagues now and starts the daily check (GmConnected.__init__).
    pub(super) fn start_unused_checks(&self) -> R<()> {
        drop_unused(&self.store, crate::py::now())?;
        check_unused_later(self.store.clone(), UNUSED_CHECK).map_err(|e| Fail(format!("gmc-unused thread: {e}")))
    }

    /// `commissioner_leagues`: the leagues a player is the commissioner of: id, name, members, season,
    /// when made, last advanced and when unused it goes.
    pub fn commissioner_leagues(&self, persona: i64) -> R<Vec<Value>> {
        self.store.tx(|db| {
            let rows: Vec<(i64, String, f64, f64, String)> = db.conn
                .prepare("SELECT l.id, l.info, l.created, COALESCE(l.advanced, l.created), m.doc FROM gmc_leagues l \
                          JOIN gmc_members m ON m.league = l.id AND m.persona = ? ORDER BY l.id")?
                .query_map([persona], |r| Ok((r.get(0)?, r.get(1)?, r.get(2)?, r.get(3)?, r.get(4)?)))?
                .collect::<Result<_, _>>()?;
            let mut out = Vec::new();
            for (league, info, created, advanced, doc) in rows {
                if !json::eq_s(Inner::parse(&doc)?.g("role"), "commish") {
                    continue;
                }
                let Ok(Value::Object(info)) = crate::pyjson::loads(info.as_bytes()) else {
                    return json::fail("AttributeError: info is not a dict");
                };
                let members: i64 = db.conn.query_row("SELECT COUNT(*) FROM gmc_members WHERE league = ?", [league], |r| r.get(0))?;
                out.push(json!({"id": league, "name": info.get("name").cloned().unwrap_or(json!("")), "members": members,
                    "season": info.get("season").cloned().unwrap_or(json!(0)), "created": created, "advanced": advanced,
                    "deletes_at": advanced + (UNUSED_DAYS * 86400) as f64}));
            }
            Ok(out)
        })
    }

    /// `delete_league`: a league deleted by its commissioner: None, else why not.
    pub fn delete_league(&self, league: i64, persona: i64) -> R<Option<&'static str>> {
        let why = self.store.tx(|db| {
            if !db.exists("SELECT 1 FROM gmc_leagues WHERE id = ?", [league])? {
                return Ok(Some("no such league"));
            }
            let mine = db.one_text("SELECT doc FROM gmc_members WHERE league = ? AND persona = ?", [league, persona])?;
            match mine {
                Some(doc) if json::eq_s(Inner::parse(&doc)?.g("role"), "commish") => {}
                _ => return Ok(Some("commissioner only")),
            }
            db.drop_league(league)?;
            Ok(None)
        })?;
        if why.is_none() {
            info!("gmc: league {league} deleted by its commissioner {persona}");
            super::release_memory();
        }
        Ok(why)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// test_gmc_delete.test_the_check_runs_again_while_the_server_runs (a day apart in the server).
    #[test]
    fn the_check_runs_again_while_the_server_runs() {
        let dir = std::env::temp_dir().join(format!("rinkside-gmc-unused-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let store = Arc::new(Store::open(&dir.join("gmc.db")).unwrap());
        check_unused_later(store.clone(), Duration::from_millis(50)).unwrap();
        let old = crate::py::now() - (UNUSED_DAYS * 86400 + 60) as f64;
        store.tx(|db| db.exec("INSERT INTO gmc_leagues (info, settings, created) VALUES ('{}', '{}', ?)", [old])).unwrap();
        std::thread::sleep(Duration::from_millis(400));
        let left: i64 = store.tx(|db| Ok(db.conn.query_row("SELECT COUNT(*) FROM gmc_leagues", [], |r| r.get(0))?)).unwrap();
        assert_eq!(left, 0);
    }
}
