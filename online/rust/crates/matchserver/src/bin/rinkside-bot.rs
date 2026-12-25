//! rinkside-bot: discordbot.py run as a service of its own (the nhl-bot unit), with its flags,
//! so the unit only swaps the executable. It answers /api/discord/interactions from the match
//! server's public API (RemoteBotData: a 2.5 s timeout, Discord waits 3 s) and, read-only, its
//! database (which account a Discord id is linked to). With --issue-channels it also files the
//! Discord report channels as GitHub issues (issuebot.rs); --issues-only does nothing else (the
//! nhl-issues unit).
//!
//!     rinkside-bot --match-server http://127.0.0.1:8470 --db matchserver.db --port 8475 \
//!         --public-url https://<server> --discord-client-id <id> --discord-bot-token-file <file>

#[allow(dead_code)]
#[path = "../log.rs"]
mod log;
#[allow(dead_code)]
#[path = "../py.rs"]
mod py;
#[allow(dead_code)]
#[path = "../pyjson.rs"]
mod pyjson;
#[allow(dead_code)]
#[path = "../discordbot.rs"]
mod discordbot;
#[path = "../issuebot.rs"]
mod issuebot;

use discordbot::{quote, BotData, DiscordBot, PLACEMENT_GAMES, R};
use serde_json::{json, Value};
use std::io::{BufRead, BufReader, Read, Write};
use std::net::{TcpListener, TcpStream};
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Arc;
use std::time::{Duration, Instant};

const USAGE: &str = "usage: rinkside-bot [-h] [--match-server MATCH_SERVER] [--db DB] [--host HOST] [--port PORT]
                    [--public-url PUBLIC_URL] [--discord-client-id DISCORD_CLIENT_ID]
                    [--discord-bot-token-file DISCORD_BOT_TOKEN_FILE]
                    [--discord-public-key DISCORD_PUBLIC_KEY] [--issue-channels ISSUE_CHANNELS]
                    [--github-repo GITHUB_REPO] [--github-token-file GITHUB_TOKEN_FILE]
                    [--issue-state ISSUE_STATE] [--issue-interval ISSUE_INTERVAL]
                    [--issue-backfill ISSUE_BACKFILL] [--issue-dry-run] [--issues-only]
                    [--openai-key-file OPENAI_KEY_FILE] [--openai-model OPENAI_MODEL]
                    [--openai-daily OPENAI_DAILY]";
const HELP: &str = "
RinkSide's Discord bot: /leaderboard, /stats, /lobbies and /status, answered as embeds; and
the bugs and suggestions channels filed as GitHub issues (--issue-channels).

options:
  -h, --help            show this help message and exit
  --match-server MATCH_SERVER
                        the match server's address
  --db DB               the match server's database (read-only: Discord links for /stats)
  --host HOST
  --port PORT
  --public-url PUBLIC_URL
                        the website's address, for links in the embeds
  --discord-client-id DISCORD_CLIENT_ID
                        the Discord application's id
  --discord-bot-token-file DISCORD_BOT_TOKEN_FILE
                        the application's bot token (registers the commands)
  --discord-public-key DISCORD_PUBLIC_KEY
                        the application's public key (else learned with the token)
  --issue-channels ISSUE_CHANNELS
                        report channels to file as GitHub issues: bug=<id>,suggestion=<id>;
                        mixed=<id> for one channel with both
  --github-repo GITHUB_REPO
                        where the issues go (owner/name)
  --github-token-file GITHUB_TOKEN_FILE
                        a GitHub token with Issues: read and write on --github-repo
  --issue-state ISSUE_STATE
                        the issue bot's state file (written)
  --issue-interval ISSUE_INTERVAL
                        seconds between reads of the channels
  --issue-backfill ISSUE_BACKFILL
                        on first start, also file this many (max 100) of each channel's latest
                        messages
  --issue-dry-run       log what would be filed; change nothing
  --issues-only         only the issue bot: no slash commands, no HTTP port (service nhl-issues)
  --openai-key-file OPENAI_KEY_FILE
                        an OpenAI API key: a model judges reports and matches (else word
                        similarity)
  --openai-model OPENAI_MODEL
  --openai-daily OPENAI_DAILY
                        most OpenAI calls a day (then word similarity)";
const FLAGS: &[&str] = &[
    "--match-server",
    "--db",
    "--host",
    "--port",
    "--public-url",
    "--discord-client-id",
    "--discord-bot-token-file",
    "--discord-public-key",
    "--issue-channels",
    "--github-repo",
    "--github-token-file",
    "--issue-state",
    "--issue-interval",
    "--issue-backfill",
    "--openai-key-file",
    "--openai-model",
    "--openai-daily",
    // stand-ins for the rig (issuebot_rig.py)
    "--openai-api",
    "--discord-api",
    "--github-api",
];
const SWITCHES: &[&str] = &["--issue-dry-run", "--issues-only"];
const MAX_BODY: usize = 64 * 1024;
const TIMEOUT: Duration = Duration::from_secs(15); // a body announced and never sent must not hold a thread for good
const MAX_CONNECTIONS: usize = 64;

fn usage_error(message: &str) -> ! {
    eprintln!("{USAGE}\nrinkside-bot: error: {message}");
    std::process::exit(2);
}

/// argparse's `--flag value` and `--flag=value`; the last of a flag wins.
fn parse_args() -> Args {
    let mut out = Args::new();
    let mut args = std::env::args().skip(1);
    while let Some(a) = args.next() {
        if a == "-h" || a == "--help" {
            println!("{USAGE}\n{HELP}");
            std::process::exit(0);
        }
        let (name, inline) = match a.split_once('=') {
            Some((n, v)) => (n.to_string(), Some(v.to_string())),
            None => (a.clone(), None),
        };
        if let Some(switch) = SWITCHES.iter().find(|f| **f == name) {
            if let Some(v) = inline {
                usage_error(&format!("argument {switch}: ignored explicit argument {}", py::repr_str(&v)));
            }
            out.insert(*switch, String::new());
            continue;
        }
        let Some(flag) = FLAGS.iter().find(|f| **f == name) else { usage_error(&format!("unrecognized arguments: {a}")) };
        let value = match inline.or_else(|| args.next()) {
            Some(v) => v,
            None => usage_error(&format!("argument {flag}: expected one argument")),
        };
        out.insert(*flag, value);
    }
    out
}

/// The bot's answers from the match server's public API, and its database (read-only) for
/// which account a Discord id is linked to.
struct RemoteBotData {
    base: String,
    db: Option<String>,
    http: ureq::Agent,
}

impl RemoteBotData {
    fn get(&self, path: &str) -> R<Option<Value>> {
        match self.http.get(&format!("{}{path}", self.base)).set("User-Agent", "RinkSide bot (1)").call() {
            Ok(r) => {
                let raw = r.into_string().map_err(|e| e.to_string())?;
                pyjson::loads(raw.as_bytes()).map(Some).map_err(|_| format!("{path}: not JSON"))
            }
            Err(ureq::Error::Status(404, _)) => Ok(None),
            Err(e) => Err(e.to_string()),
        }
    }
}

impl BotData for RemoteBotData {
    fn leaderboard(&self, limit: i64) -> R<Value> {
        let d = self.get(&format!("/api/leaderboard?mode=ranked_versus&limit={limit}"))?.unwrap_or_default();
        let players = d.get("players").filter(|v| py::truthy(v)).cloned().unwrap_or(json!([]));
        let pg = d.get("placement_games").filter(|v| py::truthy(v)).cloned().unwrap_or(json!(PLACEMENT_GAMES));
        Ok(json!({"players": players, "placement_games": pg}))
    }

    fn player(&self, name: &str) -> R<Option<Value>> {
        self.get(&format!("/api/players/{}", quote(name)))
    }

    fn name_for_discord(&self, discord_id: &str) -> R<Option<String>> {
        let Some(db) = self.db.as_deref().filter(|d| !d.is_empty() && !discord_id.is_empty()) else { return Ok(None) };
        let flags = rusqlite::OpenFlags::SQLITE_OPEN_READ_ONLY | rusqlite::OpenFlags::SQLITE_OPEN_NO_MUTEX;
        let conn = rusqlite::Connection::open_with_flags(db, flags).map_err(|e| e.to_string())?;
        conn.busy_timeout(Duration::from_secs(2)).map_err(|e| e.to_string())?;
        let mut st = conn.prepare("SELECT username FROM users WHERE discord_id = ?").map_err(|e| e.to_string())?;
        let mut rows = st.query([discord_id]).map_err(|e| e.to_string())?;
        match rows.next().map_err(|e| e.to_string())? {
            Some(r) => Ok(Some(r.get::<_, String>(0).map_err(|e| e.to_string())?)),
            None => Ok(None),
        }
    }

    fn lobbies(&self) -> R<Value> {
        Ok(self.get("/api/lobbies")?.unwrap_or_else(|| json!({})))
    }

    fn status(&self) -> (Option<Value>, i64) {
        let t = Instant::now();
        let out = self.get("/api/status").unwrap_or_else(|e| {
            warn!("discord bot: match server status: {e}");
            None
        });
        (out, (t.elapsed().as_secs_f64() * 1000.0).round() as i64)
    }
}

fn send(s: &mut TcpStream, status: u16, body: &Value) {
    let raw = pyjson::dumps(body);
    let reason = match status {
        200 => "OK",
        400 => "Bad Request",
        401 => "Unauthorized",
        404 => "Not Found",
        413 => "Request Entity Too Large",
        500 => "Internal Server Error",
        _ => "",
    };
    let date = chrono::Utc::now().format("%a, %d %b %Y %H:%M:%S GMT");
    let head = format!(
        "HTTP/1.0 {status} {reason}\r\nServer: rinkside-bot/1\r\nDate: {date}\r\nContent-Type: application/json\r\nContent-Length: {}\r\n\r\n",
        raw.len()
    );
    let _ = s.write_all(head.as_bytes());
    let _ = s.write_all(&raw);
}

/// One request per connection, as Python's HTTP/1.0 BaseHTTPRequestHandler.
fn serve(stream: TcpStream, bot: &DiscordBot, data: &RemoteBotData) {
    let _ = stream.set_read_timeout(Some(TIMEOUT));
    let _ = stream.set_write_timeout(Some(TIMEOUT));
    let Ok(mut out) = stream.try_clone() else { return };
    let mut r = BufReader::new(stream).take(MAX_BODY as u64 * 2);
    let mut line = String::new();
    if r.read_line(&mut line).unwrap_or(0) == 0 {
        return;
    }
    let mut words = line.split_whitespace();
    let (method, target) = (words.next().unwrap_or(""), words.next().unwrap_or(""));
    let mut headers = Vec::new();
    loop {
        let mut h = String::new();
        if r.read_line(&mut h).unwrap_or(0) == 0 {
            return;
        }
        let h = h.trim_end_matches(['\r', '\n']);
        if h.is_empty() {
            break;
        }
        if headers.len() > 100 {
            return send(&mut out, 400, &json!({"error": "too many headers"}));
        }
        if let Some((k, v)) = h.split_once(':') {
            headers.push((k.trim().to_ascii_lowercase(), v.trim().to_string()));
        }
    }
    let header = |name: &str| headers.iter().find(|(k, _)| k == name).map_or("", |(_, v)| v.as_str());
    if method != "POST" {
        return send(&mut out, 404, &json!({"error": "not found"}));
    }
    if target.split('?').next().unwrap_or("").trim_end_matches('/') != "/api/discord/interactions" {
        return send(&mut out, 404, &json!({"error": "not found"}));
    }
    let length = header("content-length");
    let n = if length.is_empty() { Some(0) } else { py::int_str(length) };
    let Some(n) = n.filter(|n| *n >= 0) else { return send(&mut out, 400, &json!({"error": "bad length"})) };
    if n > MAX_BODY as i128 {
        return send(&mut out, 413, &json!({"error": "too large"}));
    }
    let mut raw = vec![0; n as usize];
    if r.read_exact(&mut raw).is_err() {
        return;
    }
    let (status, answer) = bot.handle(data, header("x-signature-ed25519"), header("x-signature-timestamp"), &raw);
    send(&mut out, status, &answer);
}

type Args = std::collections::HashMap<&'static str, String>;

/// A flag's value read by `parse`, or the default; a value it can't read ends the program.
fn number<T>(args: &Args, flag: &str, kind: &str, default: T, parse: impl Fn(&str) -> Option<T>) -> T {
    let Some(v) = args.get(flag) else { return default };
    parse(v).unwrap_or_else(|| usage_error(&format!("argument {flag}: invalid {kind} value: {}", py::repr_str(v))))
}

/// A file's one secret; None (and the reason logged) when there is none.
fn secret(path: Option<&str>, error: &str) -> Option<String> {
    match std::fs::read_to_string(path?) {
        Ok(t) => Some(py::strip(&t).to_string()).filter(|t| !t.is_empty()),
        Err(e) => {
            error!("{error}: {e}");
            None
        }
    }
}

fn stop(message: impl std::fmt::Display) -> ! {
    eprintln!("{message}");
    std::process::exit(1)
}

/// Starts the issue bot when --issue-channels asks for it: beside the slash commands on a thread
/// of its own, or, with --issues-only, here for good.
fn issue_bot(args: &Args, token: Option<String>) {
    let arg = |k: &str| args.get(k).filter(|v| !v.is_empty()).cloned();
    let (only, dry_run) = (args.contains_key("--issues-only"), args.contains_key("--issue-dry-run"));
    let whole = |v: &str| py::int_str(v).and_then(|n| i64::try_from(n).ok());
    let interval = number(args, "--issue-interval", "float", 60.0, |v| py::strip(v).parse().ok().filter(|s: &f64| s.is_finite() && *s >= 0.0));
    let backfill = number(args, "--issue-backfill", "int", 0, whole);
    let openai_daily = number(args, "--openai-daily", "int", 200, whole);
    let Some(spec) = arg("--issue-channels") else {
        if only {
            stop("--issues-only needs --issue-channels");
        }
        return;
    };
    let github_token = secret(arg("--github-token-file").as_deref(), "issue bot: can't read the GitHub token");
    let Some(discord_token) = token.filter(|_| github_token.is_some() || dry_run) else {
        error!("issue bot: off (needs --discord-bot-token-file and --github-token-file)");
        if only {
            std::process::exit(1);
        }
        return;
    };
    let config = issuebot::Config {
        discord_token,
        openai_key: secret(arg("--openai-key-file").as_deref(), "issue bot: can't read the OpenAI key (word similarity instead)"),
        channels: issuebot::parse_issue_channels(&spec).unwrap_or_else(|e| stop(e)),
        repo: args.get("--github-repo").cloned().unwrap_or("rinkside15/Rinkside".into()),
        github_token,
        state_path: args.get("--issue-state").map_or("issuebot.json", String::as_str).into(),
        interval,
        backfill,
        dry_run,
        discord_api: arg("--discord-api"),
        github_api: arg("--github-api"),
        openai_model: args.get("--openai-model").cloned().unwrap_or("gpt-5.4-nano".into()),
        openai_daily,
        openai_api: arg("--openai-api"),
        db: arg("--db"),
        site: arg("--public-url"),
    };
    let mut bot = issuebot::IssueBot::new(config).unwrap_or_else(|e| stop(e));
    if only {
        stop(format!("issue bot: stopped: {}", bot.run()));
    }
    let thread = std::thread::Builder::new().name("issue-bot".into());
    if let Err(e) = thread.spawn(move || eprintln!("issue bot: stopped: {}", bot.run())) {
        error!("issue bot: off: {e}");
    }
}

fn main() {
    let args = parse_args();
    let arg = |k: &str| args.get(k).map(String::as_str);
    let match_server = arg("--match-server").unwrap_or("http://127.0.0.1:8470");
    let host = arg("--host").unwrap_or("127.0.0.1");
    let port = match arg("--port").map(|p| py::int_str(p).and_then(|p| u16::try_from(p).ok())) {
        None => 8475,
        Some(Some(p)) => p,
        Some(None) => usage_error(&format!("argument --port: invalid int value: '{}'", arg("--port").unwrap_or(""))),
    };
    let token = secret(arg("--discord-bot-token-file"), "discord bot: can't read the bot token");
    let bot = DiscordBot::new(arg("--discord-client-id"), token.clone(), arg("--public-url"), arg("--discord-public-key"), "https://discord.com")
        .unwrap_or_else(|e| {
            error!("{e}");
            std::process::exit(1)
        });
    let bot = Arc::new(bot);
    if args.contains_key("--issues-only") {
        issue_bot(&args, token);
        return;
    }
    if bot.enabled() {
        let bot = bot.clone();
        std::thread::Builder::new().name("discord-bot-setup".into()).spawn(move || bot.setup()).ok();
    } else {
        warn!("discord bot: off (needs --discord-client-id and --discord-bot-token-file)");
    }
    issue_bot(&args, token);
    let data = Arc::new(RemoteBotData {
        base: match_server.trim_end_matches('/').to_string(),
        db: arg("--db").map(str::to_string),
        http: ureq::AgentBuilder::new().timeout(Duration::from_secs_f64(2.5)).build(),
    });
    let listener = TcpListener::bind((host, port)).unwrap_or_else(|e| {
        error!("can't listen on {host}:{port}: {e}");
        std::process::exit(1)
    });
    info!("discord bot: answering on {host}:{port} (match server {match_server})");
    let open = Arc::new(AtomicUsize::new(0));
    for stream in listener.incoming().flatten() {
        // ponytail: a fixed cap on threads; past it a connection is closed unanswered
        if open.load(Ordering::Relaxed) >= MAX_CONNECTIONS {
            continue;
        }
        open.fetch_add(1, Ordering::Relaxed);
        let (bot, data, held) = (bot.clone(), data.clone(), open.clone());
        let spawned = std::thread::Builder::new().spawn(move || {
            serve(stream, &bot, &data);
            held.fetch_sub(1, Ordering::Relaxed);
        });
        if spawned.is_err() {
            open.fetch_sub(1, Ordering::Relaxed);
        }
    }
}
