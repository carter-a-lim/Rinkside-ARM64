//! Lifetime playtime on this PC: `<config dir>/playtime.json`, counted from each
//! game session the launcher starts. Local only: nothing is sent to the server.
//!
//! `{"seconds": N, "sessions": [{"ended": <unix seconds>, "seconds": <duration>}]}`:
//! `seconds` is the lifetime total, `sessions` keeps the last 30 days so the Play
//! page can show the last two weeks. A file with only `seconds` (older launcher)
//! keeps its total and has no recent detail.
//!
//! The counter came with 0.39.0. The sessions before it are read once from the logs the
//! game keeps of every run (`from_logs`), then `"logs": true` is saved.

use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use serde_json::Value;

use crate::launcher_log;

/// How long finished sessions are kept for the last-two-weeks total.
const KEEP: u64 = 30 * 24 * 3600;
/// The window the Play page's "Last two weeks" sums.
const RECENT: u64 = 14 * 24 * 3600;

/// One finished game session: when it ended (Unix seconds) and how long it ran.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Session {
    pub ended: u64,
    pub seconds: u64,
}

/// Lifetime playtime on this PC, in whole seconds, and the recent sessions kept
/// for the last-two-weeks total.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Playtime {
    pub seconds: u64,
    pub sessions: Vec<Session>,
    /// Whether the time in the game's logs is in the total.
    pub logs: bool,
}

/// `<config dir>/playtime.json`.
pub fn path() -> PathBuf {
    crate::paths::config_dir().join("playtime.json")
}

/// Unix seconds of `t` (0 before the epoch).
fn unix_secs(t: SystemTime) -> u64 {
    t.duration_since(UNIX_EPOCH).map_or(0, |d| d.as_secs())
}

impl Playtime {
    /// Reads the saved total and sessions. A missing, unreadable or corrupt file is
    /// 0 with no sessions: a stat must never stop the launcher. A file with only
    /// `seconds` (no `sessions`) keeps its total and has no recent detail.
    pub fn load(path: &Path) -> Self {
        let Some(v) = std::fs::read_to_string(path)
            .ok()
            .and_then(|text| serde_json::from_str::<Value>(text.strip_prefix('\u{feff}').unwrap_or(&text)).ok())
        else {
            return Self::default();
        };
        let seconds = v.get("seconds").and_then(Value::as_u64).unwrap_or(0);
        let sessions = v
            .get("sessions")
            .and_then(Value::as_array)
            .map(|list| {
                list.iter()
                    .filter_map(|s| {
                        let ended = s.get("ended")?.as_u64()?;
                        let seconds = s.get("seconds")?.as_u64()?;
                        (seconds > 0).then_some(Session { ended, seconds })
                    })
                    .collect()
            })
            .unwrap_or_default();
        let logs = v.get("logs").and_then(Value::as_bool).unwrap_or(false);
        Self { seconds, sessions, logs }
    }

    /// Writes the total and sessions atomically (beside the file and renamed over
    /// it), creating the folder if needed. Errors are ignored, like the settings' save.
    pub fn save(&self, path: &Path) {
        if let Some(dir) = path.parent().filter(|d| !d.as_os_str().is_empty()) {
            let _ = std::fs::create_dir_all(dir);
        }
        let sessions: Vec<Value> = self.sessions.iter().map(|s| serde_json::json!({"ended": s.ended, "seconds": s.seconds})).collect();
        if let Ok(text) = serde_json::to_string(&serde_json::json!({ "seconds": self.seconds, "sessions": sessions, "logs": self.logs })) {
            let _ = crate::config::write_private(path, text.as_bytes());
        }
    }

    /// Adds a finished session of `ran` at `now`: whole seconds to the total and a
    /// session entry for the last-two-weeks total; sessions older than 30 days are
    /// dropped. Saturates at u64::MAX.
    pub fn add(&mut self, ran: Duration, now: SystemTime) {
        let secs = ran.as_secs();
        self.seconds = self.seconds.saturating_add(secs);
        let now = unix_secs(now);
        self.sessions.retain(|s| s.ended.saturating_add(KEEP) > now);
        if secs > 0 {
            self.sessions.push(Session { ended: now, seconds: secs });
        }
    }

    /// Adds what the logs have and the counter does not: a log's session less the parts of
    /// it the counter was running for.
    pub fn add_logs(&mut self, logs: &[Session], now: SystemTime) {
        let now = unix_secs(now);
        let start = |s: &Session| s.ended.saturating_sub(s.seconds);
        let counted = self.sessions.clone();
        for log in logs {
            let both: u64 = counted.iter().map(|c| c.ended.min(log.ended).saturating_sub(start(c).max(start(log)))).sum();
            let seconds = log.seconds.saturating_sub(both);
            self.seconds = self.seconds.saturating_add(seconds);
            if seconds > 0 && log.ended.saturating_add(KEEP) > now {
                self.sessions.push(Session { ended: log.ended, seconds });
            }
        }
        self.logs = true;
    }

    /// Seconds played in the last two weeks (14 days up to `now`), from the kept sessions.
    pub fn recent_seconds(&self, now: SystemTime) -> u64 {
        let now = unix_secs(now);
        self.sessions
            .iter()
            .filter(|s| s.ended.saturating_add(RECENT) > now)
            .fold(0u64, |sum, s| sum.saturating_add(s.seconds))
    }
}

/// The sessions in the game's logs (`nhllegacy_<run>.log`, a long run's earlier parts
/// `nhllegacy_<run>.<part>.log`) last written before `until`: from a log's first line to its
/// last, ended when the file was last written. A log without two times is left out.
pub fn from_logs(dirs: &[PathBuf], until: SystemTime) -> Vec<Session> {
    dirs.iter()
        .flat_map(|d| std::fs::read_dir(d).into_iter().flatten().flatten())
        .filter(|e| e.file_name().to_str().is_some_and(|n| n.starts_with("nhllegacy_") && n.ends_with(".log")))
        .filter_map(|e| {
            let written = e.metadata().ok()?.modified().ok().filter(|t| *t < until)?;
            let mut file = std::fs::File::open(e.path()).ok()?;
            let mut head = Vec::new();
            file.by_ref().take(LOG_END).read_to_end(&mut head).ok()?;
            let size = file.metadata().ok()?.len();
            file.seek(SeekFrom::Start(size.saturating_sub(LOG_END))).ok()?;
            let mut tail = Vec::new();
            file.take(LOG_END).read_to_end(&mut tail).ok()?;
            let first = head.split(|b| *b == b'\n').find_map(line_time)?;
            let last = tail.rsplit(|b| *b == b'\n').find_map(line_time)?;
            let seconds = last.checked_sub(first).filter(|s| *s > 0)?;
            Some(Session { ended: unix_secs(written), seconds })
        })
        .collect()
}

/// How much of a log's start and end is read for its times.
const LOG_END: u64 = 64 * 1024;

/// The time of a log line, `[2026-12-30 12:59:01.123] ...`, in seconds. Local time: only for
/// the difference between two lines.
fn line_time(line: &[u8]) -> Option<u64> {
    let t = std::str::from_utf8(line.get(..20)?).ok()?;
    let n = |i: usize, len: usize| t.get(i..i + len)?.parse::<u64>().ok();
    let marks = [(0, "["), (5, "-"), (8, "-"), (11, " "), (14, ":"), (17, ":")];
    if !marks.iter().all(|(i, m)| t.get(*i..i + 1) == Some(*m)) {
        return None;
    }
    let (y, m, d) = (n(1, 4)?, n(6, 2)?, n(9, 2)?);
    // Days since the year 0, the years starting in March so that February's length never matters.
    let (y, m) = if m > 2 { (y, m - 3) } else { (y.checked_sub(1)?, m + 9) };
    let days = y * 365 + y / 4 - y / 100 + y / 400 + (m * 153 + 2) / 5 + d;
    Some(days * 86_400 + n(12, 2)? * 3600 + n(15, 2)? * 60 + n(18, 2)?)
}

/// How a playtime total reads on the Play page: "30.2 hrs", "107.5 hrs".
pub fn format_hours(seconds: u64) -> String {
    format!("{:.1} hrs", seconds as f64 / 3600.0)
}

/// The seconds a finished session adds: None for a Windows startup failure (the
/// loader stopped the game before it ran: `launcher_log::is_startup_failure`),
/// else the whole seconds it ran. A signal kill (`code` None, Unix) counts.
pub fn session_seconds(ran: Duration, code: Option<i32>) -> Option<u64> {
    match code {
        Some(code) if launcher_log::is_startup_failure(code as u32) => None,
        _ => Some(ran.as_secs()),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_dir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!("rinkside-playtime-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        dir
    }

    fn at(unix: u64) -> SystemTime {
        UNIX_EPOCH + Duration::from_secs(unix)
    }

    #[test]
    fn format_hours_reads_one_decimal() {
        assert_eq!(format_hours(0), "0.0 hrs");
        assert_eq!(format_hours(59), "0.0 hrs");
        assert_eq!(format_hours(179), "0.0 hrs");
        assert_eq!(format_hours(180), "0.1 hrs");
        assert_eq!(format_hours(3600), "1.0 hrs");
        assert_eq!(format_hours(108_720), "30.2 hrs");
        assert_eq!(format_hours(387_000), "107.5 hrs");
        assert_eq!(format_hours(360_000), "100.0 hrs");
        assert!(format_hours(u64::MAX).ends_with(" hrs"));
    }

    #[test]
    fn load_missing_or_bad_files_is_zero() {
        let dir = temp_dir("load");
        let p = dir.join("playtime.json");
        assert_eq!(Playtime::load(&p), Playtime::default());
        for bad in [
            "",
            "not json",
            "[]",
            "\"123\"",
            "123",
            "null",
            "{}",
            r#"{"seconds": -5}"#,
            r#"{"seconds": 1.5}"#,
            r#"{"seconds": "123"}"#,
            r#"{"seconds": null}"#,
            r#"{"seconds": true}"#,
            r#"{"seconds": 18446744073709551616}"#,
        ] {
            std::fs::write(&p, bad).unwrap();
            assert_eq!(Playtime::load(&p), Playtime::default(), "{bad}");
        }
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn load_reads_seconds_and_sessions_and_ignores_bad_entries() {
        let dir = temp_dir("fields");
        let p = dir.join("playtime.json");
        std::fs::write(&p, r#"{"seconds": 123456}"#).unwrap();
        assert_eq!(Playtime::load(&p), Playtime { seconds: 123456, sessions: Vec::new(), logs: false });
        std::fs::write(&p, r#"{"seconds": 7, "sessions": [{"ended": 1000, "seconds": 60}, {"ended": 2000, "seconds": 0}, {"ended": 3000}, {"seconds": 5}, {"ended": -1, "seconds": 5}, {"ended": 1.5, "seconds": 5}, {"ended": 4000, "seconds": "5"}, "x", 7], "extra": true}"#).unwrap();
        assert_eq!(Playtime::load(&p), Playtime { seconds: 7, sessions: vec![Session { ended: 1000, seconds: 60 }], logs: false });
        std::fs::write(&p, r#"{"seconds": 7, "sessions": "oops"}"#).unwrap();
        assert_eq!(Playtime::load(&p), Playtime { seconds: 7, sessions: Vec::new(), logs: false });
        std::fs::write(&p, "\u{feff}{\"seconds\": 42, \"sessions\": [{\"ended\": 10, \"seconds\": 3}]}").unwrap();
        assert_eq!(Playtime::load(&p), Playtime { seconds: 42, sessions: vec![Session { ended: 10, seconds: 3 }], logs: false });
        std::fs::write(&p, r#"{"seconds": 18446744073709551615}"#).unwrap();
        assert_eq!(Playtime::load(&p).seconds, u64::MAX);
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn save_and_load_round_trip() {
        let dir = temp_dir("save");
        let p = dir.join("nested").join("playtime.json");
        let pt = Playtime { seconds: 387_000, sessions: vec![Session { ended: 1_798_000_000, seconds: 108_720 }], logs: true };
        pt.save(&p);
        assert_eq!(Playtime::load(&p), pt);
        assert_eq!(std::fs::read_to_string(&p).unwrap(), r#"{"logs":true,"seconds":387000,"sessions":[{"ended":1798000000,"seconds":108720}]}"#);
        assert!(!dir.join("nested").join("playtime.json.tmp").exists(), "no temp file left");
        Playtime { seconds: 1, sessions: Vec::new(), logs: false }.save(&p);
        assert_eq!(Playtime::load(&p), Playtime { seconds: 1, sessions: Vec::new(), logs: false });
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn save_errors_are_ignored() {
        let dir = temp_dir("unwritable");
        let file = dir.join("not-a-folder");
        std::fs::write(&file, "x").unwrap();
        Playtime { seconds: 5, sessions: Vec::new(), logs: false }.save(&file.join("playtime.json"));
        assert!(!file.join("playtime.json").exists());
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn add_accumulates_whole_seconds_and_saturates() {
        let mut pt = Playtime::default();
        pt.add(Duration::from_secs(90), at(1_000));
        pt.add(Duration::from_millis(1900), at(2_000));
        assert_eq!(pt.seconds, 91);
        assert_eq!(pt.sessions, vec![Session { ended: 1_000, seconds: 90 }, Session { ended: 2_000, seconds: 1 }]);
        pt.add(Duration::from_millis(999), at(3_000));
        assert_eq!(pt.seconds, 91);
        assert_eq!(pt.sessions.len(), 2, "a sub-second session adds nothing");
        let mut full = Playtime { seconds: u64::MAX - 1, sessions: Vec::new(), logs: false };
        full.add(Duration::from_secs(10), at(4_000));
        assert_eq!(full.seconds, u64::MAX);
    }

    #[test]
    fn add_keeps_thirty_days_of_sessions() {
        let now = 2_000_000_000u64;
        let mut pt = Playtime {
            seconds: 500,
            sessions: vec![
                Session { ended: now - KEEP, seconds: 100 },     // exactly 30 days: dropped
                Session { ended: now - KEEP + 1, seconds: 200 }, // kept
                Session { ended: now - 10, seconds: 300 },
            ],
            logs: false,
        };
        pt.add(Duration::from_secs(60), at(now));
        assert_eq!(pt.seconds, 560);
        assert_eq!(pt.sessions, vec![Session { ended: now - KEEP + 1, seconds: 200 }, Session { ended: now - 10, seconds: 300 }, Session { ended: now, seconds: 60 }]);
    }

    #[test]
    fn recent_seconds_sums_the_last_two_weeks() {
        let now = 2_000_000_000u64;
        let pt = Playtime {
            seconds: 999_999,
            sessions: vec![
                Session { ended: now - RECENT, seconds: 1000 },     // exactly 14 days: not counted
                Session { ended: now - RECENT + 1, seconds: 2000 }, // counted
                Session { ended: now - 86_400, seconds: 3000 },     // counted
                Session { ended: now, seconds: 4000 },              // counted
                Session { ended: now + 100, seconds: 5000 },        // clock behind: still counted
            ],
            logs: false,
        };
        assert_eq!(pt.recent_seconds(at(now)), 14_000);
        // A file with only a total (older launcher) has no window detail.
        assert_eq!(Playtime { seconds: 387_000, sessions: Vec::new(), logs: false }.recent_seconds(at(now)), 0);
        // Saturates instead of overflowing.
        let huge = Playtime {
            seconds: u64::MAX,
            sessions: vec![Session { ended: now, seconds: u64::MAX }, Session { ended: now, seconds: u64::MAX }],
            logs: false,
        };
        assert_eq!(huge.recent_seconds(at(now)), u64::MAX);
    }

    #[test]
    fn session_seconds_skips_startup_failures_only() {
        let ran = Duration::from_secs(12);
        for code in [0xC000_0142u32, 0xC000_0135, 0xC000_007B, 0xC000_0139] {
            assert_eq!(session_seconds(ran, Some(code as i32)), None, "{code:#010X}");
        }
        assert_eq!(session_seconds(ran, Some(0)), Some(12));
        assert_eq!(session_seconds(ran, Some(0xC000_0005u32 as i32)), Some(12));
        assert_eq!(session_seconds(ran, Some(0xC000_0409u32 as i32)), Some(12));
        assert_eq!(session_seconds(ran, Some(0xC000_00FDu32 as i32)), Some(12));
        assert_eq!(session_seconds(ran, Some(-1)), Some(12));
        assert_eq!(session_seconds(ran, None), Some(12));
        assert_eq!(session_seconds(Duration::from_millis(500), Some(0)), Some(0));
    }
}
