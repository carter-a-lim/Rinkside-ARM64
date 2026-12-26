//! `dbpool`: the server's PostgreSQL connections follow its load (blazeserver `Db::client`, `Db::close_idle`).
//!
//! What can go wrong, each a check below:
//! - a rush keeps waiting on the few open connections: none open, and busy times get slow
//! - connections stay open afterwards, each with every statement it ran (16-20 MB in production)
//! - closing one, just as a query takes it, fails that query
//! - the first queries after a quiet time fail
//! - PostgreSQL drops every connection (a restart) and the server does not open new ones
//! - more open than PostgreSQL's `max_connections` leaves for two blue/green slots
//! Transactions have connections of their own: run hutpacks and hutmarket with RINKSIDE_TEST_DB_IDLE_MS=50 as well.

use std::path::Path;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::time::{Duration, Instant};

use serde_json::{json, Value as Json};

use crate::conformance::Report;
use crate::dbchecks::{e, sign, start};
use crate::eashl::stats;
use crate::fakematch::FakeMatch;
use crate::pg::Pg;
use crate::statsquery::{memory, SEED};

const IDLE_MS: u64 = 1000;
const CLIENTS: usize = 48;
/// Shared and lent connections of one server, at most (blazeserver's CONNECTIONS + CHECKOUTS).
const MOST: usize = 40;

fn open(pg: &Pg) -> Result<usize, String> {
    pg.sql("SELECT count(*) FROM pg_stat_activity WHERE application_name = 'rinkside-blaze'")?.parse().map_err(e)
}

pub fn run(exe: &Path, out: &Path) -> Json {
    std::env::set_var("RINKSIDE_TEST_DB_IDLE_MS", IDLE_MS.to_string());
    let report = Report::default();
    let started = Instant::now();
    let mut measured = json!({});
    report.section("PostgreSQL connections", || {
        let fake = FakeMatch::start().map_err(e)?;
        let pg = Pg::start("dbpool")?;
        drop(start(exe, &out.join("tables"), &pg, &fake, &[])?);
        pg.sql(SEED)?;
        let blaze = start(exe, &out.join("server"), &pg, &fake, &[])?;
        let mut clients = Vec::new();
        for n in 0..CLIENTS {
            clients.push(sign(blaze.core, (&format!("pooler{n}"), 7900 + n as u64))?.0);
        }
        // Every client asks at once, for `long`, pausing `pause` between questions; (answered, failed, the most connections open).
        let rush = |clients: &mut Vec<crate::client::Client>, long: Duration, pause: Duration| -> Result<(usize, Vec<String>, usize), String> {
            let (asked, busy, failed) = (AtomicUsize::new(0), AtomicBool::new(true), std::sync::Mutex::new(Vec::new()));
            let mut most = 0;
            std::thread::scope(|s| {
                let tasks: Vec<_> = clients.iter_mut().enumerate().map(|(n, c)| {
                    let (asked, failed) = (&asked, &failed);
                    s.spawn(move || {
                        let until = Instant::now() + long;
                        while Instant::now() < until {
                            match stats(c, "ClubMemberStats", &[1000 + (n % 60) as i128], &[("pos", 0)]) {
                                Ok(_) => asked.fetch_add(1, Ordering::Relaxed),
                                Err(why) => return failed.lock().unwrap().push(why),
                            };
                            std::thread::sleep(pause);
                        }
                    })
                }).collect();
                let watch = s.spawn(|| {
                    let mut most = 0;
                    while busy.load(Ordering::Relaxed) {
                        most = most.max(open(&pg).unwrap_or(0));
                        std::thread::sleep(Duration::from_millis(50));
                    }
                    most
                });
                tasks.into_iter().for_each(|t| drop(t.join()));
                busy.store(false, Ordering::Relaxed);
                most = watch.join().unwrap_or(0);
            });
            Ok((asked.into_inner(), failed.into_inner().unwrap(), most))
        };
        let (n, failed, most) = rush(&mut clients, Duration::from_secs(5), Duration::ZERO)?;
        let held: f64 = memory(&pg)?.iter().sum();
        report.check("a rush opens more connections, within the most", failed.is_empty() && most > 1 && most <= MOST, format!("{n} answers, {} failed, at most {most} open {failed:?}", failed.len()));
        std::thread::sleep(Duration::from_millis(IDLE_MS * 3));
        let (left, kept) = (open(&pg)?, memory(&pg)?.iter().sum::<f64>());
        report.check("a quiet server keeps one", left == 1, format!("{left} open; PostgreSQL holds {kept:.1} MB for them, {held:.1} MB after the rush"));
        // Pauses about as long as the idle time: queries take connections as they close.
        let (n, failed, _) = rush(&mut clients, Duration::from_secs(12), Duration::from_millis(IDLE_MS * 9 / 10))?;
        report.check("no query fails as connections close", failed.is_empty() && n >= CLIENTS * 10, format!("{n} answers, {} failed {failed:?}", failed.len()));
        pg.sql("SELECT count(pg_terminate_backend(pid)) FROM pg_stat_activity WHERE application_name = 'rinkside-blaze'")?;
        std::thread::sleep(Duration::from_millis(500));
        let (n, failed, most) = rush(&mut clients, Duration::from_secs(2), Duration::ZERO)?;
        report.check("new connections after PostgreSQL dropped them all", failed.is_empty() && n > 0 && most >= 1, format!("{n} answers, {} failed, at most {most} open {failed:?}", failed.len()));
        measured = json!({"rush_mb": held, "quiet_mb": kept, "quiet_connections": left});
        Ok(())
    });
    crate::conformance::finish(report, started, json!({"measured": measured}))
}
