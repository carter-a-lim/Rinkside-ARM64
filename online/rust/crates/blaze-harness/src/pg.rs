//! A throwaway PostgreSQL for the database checks: a `postgres:16-alpine` container (the version
//! staging runs) from the local image only, named `rs-linux-pg-<tag>-<pid>`, `--rm`, published on
//! 127.0.0.1 only, no volume (its data goes with it), and a `timeout` inside so it ends by itself
//! within an hour even if the harness dies before removing it. Credentials are placeholders.
//! SQL goes through `docker exec psql`: the harness needs no database driver.
//! RINKSIDE_PG_BIN=<folder of initdb, pg_ctl and psql>: a cluster of that PostgreSQL in the temp folder
//! instead, for a PC without Docker; stopped and deleted with this value.

use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::time::{Duration, Instant};

pub const IMAGE: &str = "postgres:16-alpine";
const USER: &str = "rinkside";
const PASSWORD: &str = "placeholder";
const DB: &str = "rinkside";

pub struct Pg {
    pub name: String,
    pub port: u16,
    /// RINKSIDE_PG_BIN's programs and this cluster's folder.
    local: Option<(PathBuf, PathBuf)>,
}

fn program(bin: &Path, name: &str, args: &[&str]) -> Result<String, String> {
    let out = Command::new(bin.join(name)).args(args).stdin(Stdio::null()).output().map_err(|e| format!("{name}: {e}"))?;
    if !out.status.success() {
        return Err(format!("{name}: {}", String::from_utf8_lossy(&out.stderr).trim()));
    }
    // Windows programs end their lines with CR LF; the checks compare rows ending in LF.
    Ok(String::from_utf8_lossy(&out.stdout).trim().replace("\r\n", "\n"))
}

pub fn profiling() -> bool {
    std::env::var_os("RINKSIDE_PG_PROFILE").is_some()
}

fn docker(args: &[&str]) -> Result<String, String> {
    let out = Command::new("docker").args(args).stdin(Stdio::null()).output().map_err(|e| format!("docker: {e}"))?;
    if !out.status.success() {
        return Err(format!("docker {}: {}", args.first().unwrap_or(&""), String::from_utf8_lossy(&out.stderr).trim()));
    }
    Ok(String::from_utf8_lossy(&out.stdout).trim().to_string())
}

impl Pg {
    fn start_local(bin: PathBuf, name: String) -> Result<Pg, String> {
        let dir = std::env::temp_dir().join(&name);
        let data = dir.to_string_lossy().into_owned();
        // A port that was free a moment ago.
        let port = std::net::TcpListener::bind("127.0.0.1:0").and_then(|l| l.local_addr()).map_err(|e| e.to_string())?.port();
        program(&bin, "initdb", &["-D", &data, "-U", USER, "-A", "trust", "-E", "UTF8", "--no-sync"])?;
        let pg = Pg { name, port, local: Some((bin.clone(), dir.clone())) };
        // No pipes: the server would inherit them and hold the harness.
        let log = dir.join("server.log").to_string_lossy().into_owned();
        let ok = Command::new(bin.join("pg_ctl")).args(["start", "-w", "-D", &data, "-l", &log, "-o", &format!("-p {port} -h 127.0.0.1 -F")])
            .stdin(Stdio::null()).stdout(Stdio::null()).stderr(Stdio::null()).status().map_err(|e| format!("pg_ctl: {e}"))?;
        if !ok.success() {
            return Err(format!("pg_ctl start: {ok} ({log})"));
        }
        program(&bin, "createdb", &["-h", "127.0.0.1", "-p", &port.to_string(), "-U", USER, DB])?;
        Ok(pg)
    }

    /// A PostgreSQL program (psql, pg_dump) on this database.
    fn client(&self, name: &str, args: &[&str]) -> Result<String, String> {
        let port = self.port.to_string();
        let mut all = vec!["-h", "127.0.0.1", "-U", USER, "-d", DB];
        if let Some((bin, _)) = &self.local {
            all.extend(["-p", &port]);
            all.extend(args);
            return program(bin, name, &all);
        }
        all.extend(args);
        docker(&[&["exec", &self.name, name], &all[..]].concat())
    }

    pub fn start(tag: &str) -> Result<Pg, String> {
        let name = format!("rs-linux-pg-{tag}-{}", std::process::id());
        if let Some(bin) = std::env::var_os("RINKSIDE_PG_BIN") {
            return Pg::start_local(bin.into(), name);
        }
        let _ = docker(&["rm", "-f", &name]); // a leftover of this pid's own earlier run
        // RINKSIDE_PG_PROFILE: pg_stat_statements on, for `bench` to write what PostgreSQL spent its time on.
        let profile = if profiling() { " -c shared_preload_libraries=pg_stat_statements -c pg_stat_statements.track_planning=on" } else { "" };
        docker(&["run", "--rm", "-d", "--name", &name, "-p", "127.0.0.1:0:5432",
            "-e", &format!("POSTGRES_USER={USER}"), "-e", &format!("POSTGRES_PASSWORD={PASSWORD}"), "-e", &format!("POSTGRES_DB={DB}"),
            "--entrypoint", "sh", IMAGE, "-c", &format!("exec timeout 3600 docker-entrypoint.sh postgres{profile}")])?;
        // Made before anything else can fail, so the container goes with it.
        let mut pg = Pg { name, port: 0, local: None };
        let port = docker(&["port", &pg.name, "5432"])?;
        pg.port = port.lines().next().and_then(|l| l.rsplit(':').next()).and_then(|p| p.parse().ok())
            .ok_or(format!("docker port: {port:?}"))?;
        // Ready once it answers on TCP: during initdb the server listens on its socket only.
        let deadline = Instant::now() + Duration::from_secs(60);
        while Instant::now() < deadline {
            if pg.sql("SELECT 1").as_deref() == Ok("1") {
                return Ok(pg);
            }
            std::thread::sleep(Duration::from_millis(300));
        }
        Err(format!("{}: not ready after 60 s", pg.name))
    }

    /// Npgsql's format, what `DatabaseConnectionString` holds in every slot's config.
    pub fn conn_string(&self) -> String {
        format!("Host=127.0.0.1;Port={};Username={USER};Password={PASSWORD};Database={DB}", self.port)
    }

    /// Rows as `a|b` lines (psql unaligned, tuples only).
    pub fn sql(&self, q: &str) -> Result<String, String> {
        self.client("psql", &["-v", "ON_ERROR_STOP=1", "-At", "-c", q])
    }

    /// Runs an SQL file of this PC (RINKSIDE_PG_BIN only: the container does not see it).
    pub fn file(&self, path: &Path) -> Result<(), String> {
        self.client("psql", &["-v", "ON_ERROR_STOP=1", "-q", "-f", &path.to_string_lossy()]).map(|_| ())
    }

    /// The server's log so far.
    pub fn log(&self) -> String {
        match &self.local {
            Some((_, dir)) => std::fs::read(dir.join("server.log")).map(|b| String::from_utf8_lossy(&b).into_owned()).unwrap_or_default(),
            None => Command::new("docker").args(["logs", &self.name]).stdin(Stdio::null()).output()
                .map(|o| String::from_utf8_lossy(&[o.stdout, o.stderr].concat()).into_owned()).unwrap_or_default(),
        }
    }

    /// Back to an empty database (every table, sequence and index gone).
    pub fn reset(&self) -> Result<(), String> {
        self.sql("DROP SCHEMA public CASCADE; CREATE SCHEMA public;").map(|_| ())
    }

    /// The schema as pg_dump writes it, for comparing two databases.
    pub fn schema(&self) -> Result<String, String> {
        let s = self.client("pg_dump", &["--schema-only", "--no-owner"])?;
        // pg_dump 16 writes a random \restrict key per dump; it is not schema.
        Ok(s.lines().filter(|l| !l.starts_with("\\restrict") && !l.starts_with("\\unrestrict")).collect::<Vec<_>>().join("\n"))
    }

    pub fn poll(&self, q: &str, timeout: Duration, ok: impl Fn(&str) -> bool) -> String {
        let deadline = Instant::now() + timeout;
        loop {
            let r = self.sql(q).unwrap_or_else(|e| format!("error: {e}"));
            if ok(&r) || Instant::now() >= deadline {
                return r;
            }
            std::thread::sleep(Duration::from_millis(200));
        }
    }
}

impl Drop for Pg {
    fn drop(&mut self) {
        if let Some((bin, dir)) = &self.local {
            let _ = program(bin, "pg_ctl", &["stop", "-D", &dir.to_string_lossy(), "-m", "immediate"]);
            let _ = std::fs::remove_dir_all(dir);
            return;
        }
        let _ = docker(&["rm", "-f", &self.name]);
    }
}
