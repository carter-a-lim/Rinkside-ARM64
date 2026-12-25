//! discordbot.py's `IssueBot`: the Discord report channels filed as GitHub issues, a later report
//! of the same thing added as a comment. Used by `rinkside-bot` only (`--issue-channels`).
//!
//! The same messages must give the same issues, comments and state file as Python's, so either
//! can take over from the other (documentation/servers/matchserver.md, "Report channels to GitHub
//! issues"); `issuebot_rig.py --bot <exe> --compare <a Python run>` checks that. Like
//! `discordbot.rs`, this file uses only `py`, `pyjson`, `log` and `discordbot`.

use crate::discordbot::quote as url_quote;
use crate::{error, info, py, pyjson, warn};
use indexmap::IndexMap;
use regex::Regex;
use serde_json::{json, Map, Value};
use std::collections::{HashMap, HashSet};
use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use std::time::Duration;

const ISSUE_LABELS: [(&str, &str); 2] = [("bug", "bug"), ("suggestion", "enhancement")]; // channel kind -> GitHub label
const ISSUE_TAG: &str = "discord"; // the label every issue this bot files carries
const MATCH_SCORE: f64 = 0.25; // word similarity (cosine, 0-1) from which a report joins an issue
const MATCH_SHARED: usize = 3; // ...and words it must share with it
const FOLLOW_UP_S: f64 = 5.0 * 60.0; // the same person's next message within this joins their last report
const REPORT_WORDS: usize = 5; // meaningful words for a report of its own
const REPLY_WORDS: usize = 3; // ...and for a reply to one
const AI_CANDIDATES: usize = 8; // what the judge is shown: the best word matches,
const AI_SNIPPET: usize = 240; // this much of each
const TRY_LIMIT: i64 = 3; // a message GitHub refuses this many times is skipped
const DISCORD_EPOCH_MS: i128 = 1420070400000;
const PLATFORMS: [&str; 3] = ["windows", "linux", "macos"]; // what the launcher sends (rinkside_core::PLATFORM)
const DISCORD_API: &str = "https://discord.com/api/v10";
const GITHUB_API: &str = "https://api.github.com";
const OPENAI_API: &str = "https://api.openai.com/v1";
const USER_AGENT: &str = "DiscordBot (https://zamboni.gg/rinkside, 1)";

// --- words: Python's re on str, spelled out ---------------------------------------------------------
// Python's \w is letters, numbers and _ (this crate's also has combining marks, so an emoji's
// variation selector would glue it to the next word), and its \s has \x1c-\x1f.

fn re(pattern: &str) -> Regex {
    let pattern = pattern
        .replace("{w}", r"[\p{L}\p{N}_]")
        .replace("{W}", r"[^\p{L}\p{N}_]")
        .replace("{s}", r"[\s\x1c-\x1f]")
        .replace("{S}", r"[^\s\x1c-\x1f]");
    Regex::new(&pattern).expect("a fixed pattern")
}

// A channel for both ("mixed"): each message is sorted by the judge, else by guess_kind. Every
// alternative starts and ends with a word character, so (^|{W}) and ({W}|$) are Python's \b.
static BUG: LazyLock<Regex> = LazyLock::new(|| {
    re(r"(?i)(?:^|{W})(?:crash{w}*|bug{w}*|broke{w}*|error{w}*|freez{w}*|froze{w}*|stuck|glitch{w}*|desync{w}*|lag{w}*|doesn'?t|does not|not working|isn'?t|won'?t|can'?t|cannot|fail{w}*|black screen|disconnect{w}*|resets?)(?:{W}|$)")
});
static IDEA: LazyLock<Regex> = LazyLock::new(|| {
    re(r"(?i)(?:^|{W})(?:add|adding|suggest{w}*|feature|idea|wish|option to|allow|let us|request{w}*|would be (?:nice|great|cool|awesome)|could (?:you|we)|should (?:add|have|be able)|please make|is there (?:a|any) way|any way to|can we (?:get|have)|would love)(?:{W}|$)")
});
static NOT_WORDS: LazyLock<Regex> = LazyLock::new(|| re(r"https?://{S}+|<a?:{w}+:\p{Nd}+>|<[@#&!]+\p{Nd}+>"));
static WORD: LazyLock<Regex> = LazyLock::new(|| re(r"[\p{L}\p{Nl}\p{No}][\p{L}\p{N}]+|\p{Nd}{2,}"));
static ENTITY: LazyLock<Regex> = LazyLock::new(|| re(r"&(#|[A-Za-z][A-Za-z0-9]*;)"));
static GH: LazyLock<Regex> = LazyLock::new(|| re(r"([Gg][Hh]\\*-)([0-9])"));
static GITHUB: LazyLock<Regex> = LazyLock::new(|| re(r"([Gg][Ii][Tt][Hh][Uu][Bb])(\\*\.[Cc][Oo][Mm])"));
static AT: LazyLock<Regex> = LazyLock::new(|| re(r"@({w})"));
static REF: LazyLock<Regex> = LazyLock::new(|| re(r"#(\p{Nd})"));
static MENTION: LazyLock<Regex> = LazyLock::new(|| re(r"<@!?(\p{Nd}+)>"));
static URL: LazyLock<Regex> = LazyLock::new(|| re(r"https?://{S}+"));
static MARKUP: LazyLock<Regex> = LazyLock::new(|| re(r"[*_`~>|#]+"));
static SPACES: LazyLock<Regex> = LazyLock::new(|| re(r"{s}+"));

static STOP: LazyLock<HashSet<&str>> = LazyLock::new(|| {
    "a an the and or but if then so to of in on at for from with without by as is are was
were be been being it it its it's this that these those i i'm im me my we our you your he she they them
their there here when where what which who whom how why not no yes do does did doing done dont don't
have has had can cant can't could would should will wont won't just also very really too more most
some any all each every than into out up down over again only own other such about after before
while because until even still get gets got make makes made want wants like thing things something
anyone someone everyone know think thanks thank please pls plz lol lmao same yeah yea yep ok okay
guys hey hello sometimes always never one now then much many way game bug issue problem rinkside nhl
legacy"
        .split_whitespace()
        .collect()
});

/// bug or suggestion, by its words: a problem word makes it a bug.
fn guess_kind(text: &str) -> &'static str {
    // Python's re.I also takes the Turkish dotless and dotted i for an i.
    let text = text.replace(['\u{131}', '\u{130}'], "i");
    if IDEA.is_match(&text) && !BUG.is_match(&text) { "suggestion" } else { "bug" }
}

/// Rough: crashes, crashed, crashing -> crash; closes, closed, close -> clos.
fn stem(word: &str) -> &str {
    let mut w = word;
    let es = ["shes", "ches", "sses", "xes", "zes"].iter().any(|e| w.ends_with(e));
    if !w.ends_with("ss") {
        for end in ["ing", "ed", if es { "es" } else { "s" }] {
            if let Some(rest) = w.strip_suffix(end).filter(|r| r.chars().count() >= 3) {
                w = rest;
                break;
            }
        }
    }
    match w.strip_suffix('e') {
        Some(rest) if w.chars().count() > 4 => rest,
        _ => w,
    }
}

/// The words that say what a report is about: lower case, roughly stemmed, without links,
/// Discord mentions/emoji and common words.
fn report_words(text: &str) -> Vec<String> {
    let text = py::lower(text);
    let text = NOT_WORDS.replace_all(&text, " ");
    WORD.find_iter(&text).map(|m| stem(m.as_str())).filter(|w| !STOP.contains(w)).map(str::to_string).collect()
}

/// The words, counted, in the order they first came (sums below add up in this order).
type Features = IndexMap<String, i64>;

fn features<'a>(words: impl IntoIterator<Item = &'a String>) -> Features {
    let mut out = Features::new();
    for w in words {
        *out.entry(w.clone()).or_default() += 1;
    }
    out
}

/// `sum()` of floats as Python 3.12 and later add them (compensated): with a plain sum another of
/// two issues with the same words can win by the last bit.
fn sum(values: impl Iterator<Item = f64>) -> f64 {
    let (mut total, mut lost) = (0.0f64, 0.0f64);
    for x in values {
        let t = total + x;
        lost += if total.abs() >= x.abs() { (total - t) + x } else { (x - t) + total };
        total = t;
    }
    if lost != 0.0 && lost.is_finite() { total + lost } else { total }
}

/// Cosine of two feature counts weighted by how rare each feature is among the n documents (df:
/// in how many each appears).
fn similarity(a: &Features, b: &Features, df: &HashMap<&str, i64>, n: usize) -> f64 {
    let w = |f: &str, c: i64| c as f64 * (((n + 1) as f64 / (df.get(f).copied().unwrap_or(0) + 1) as f64).ln() + 1.0);
    // Python's `x ** 2` is the C library's pow, which may round apart from x * x (what the
    // compiler makes of a constant 2).
    let square = |x: f64| x.powf(std::hint::black_box(2.0));
    let dot = sum(a.iter().filter_map(|(f, c)| b.get(f).map(|d| w(f, *c) * w(f, *d))));
    let na = sum(a.iter().map(|(f, c)| square(w(f, *c)))).sqrt();
    let nb = sum(b.iter().map(|(f, c)| square(w(f, *c)))).sqrt();
    if na != 0.0 && nb != 0.0 { dot / (na * nb) } else { 0.0 }
}

/// Discord text as GitHub markdown that pings no one and links no issue: a zero-width space breaks
/// HTML entities (&#64; is an @), GH-123, github.com addresses (an issue's, pull request's or
/// commit's would show up there), @name and #123. A backslash before - or . doesn't help.
fn gh_safe(text: &str) -> String {
    let text = ENTITY.replace_all(text, "&\u{200b}$1");
    let text = GH.replace_all(&text, "$1\u{200b}$2");
    let text = GITHUB.replace_all(&text, "$1\u{200b}$2");
    let text = AT.replace_all(&text, "@\u{200b}$1");
    REF.replace_all(&text, "#\u{200b}$1").into_owned()
}

/// `str.splitlines()`.
fn splitlines(text: &str) -> Vec<&str> {
    let mut out = Vec::new();
    let mut start = 0;
    let mut chars = text.char_indices().peekable();
    while let Some((i, c)) = chars.next() {
        if matches!(c, '\n' | '\r' | '\x0b' | '\x0c' | '\x1c'..='\x1e' | '\u{85}' | '\u{2028}' | '\u{2029}') {
            out.push(&text[start..i]);
            start = i + c.len_utf8();
            if c == '\r' && chars.next_if(|(_, n)| *n == '\n').is_some() {
                start += 1;
            }
        }
    }
    if start < text.len() {
        out.push(&text[start..]);
    }
    out
}

fn quote(text: &str) -> String {
    let lines: Vec<String> = splitlines(text).iter().map(|l| format!("> {l}")).collect();
    if lines.is_empty() { "> (no text)".into() } else { lines.join("\n") }
}

/// `re.sub(r"\s+", " ", s).strip()`.
fn one_line(s: &str) -> String {
    py::strip(&SPACES.replace_all(s, " ")).to_string()
}

fn title_of(text: &str, kind: &str) -> String {
    let line = splitlines(text).into_iter().find(|l| report_words(l).len() >= 2).unwrap_or(text);
    let line = URL.replace_all(line, "");
    let line = MARKUP.replace_all(&line, "");
    let line = SPACES.replace_all(&line, " ");
    let mut line = line.trim_matches([' ', '-', ':', '.']).to_string();
    if line.is_empty() {
        line = (if kind == "bug" { "Bug report" } else { "Suggestion" }).into();
    }
    if line.chars().count() > 80 {
        let cut = py::cut(&line, 80);
        line = format!("{}...", cut.rsplit_once(' ').map_or(cut, |(head, _)| head));
    }
    let mut chars = line.chars();
    let first = chars.next().map(|c| c.to_uppercase().to_string()).unwrap_or_default();
    first + chars.as_str()
}

/// `time.strftime(format, time.gmtime(t))`.
fn utc(t: f64, format: &str) -> String {
    chrono::DateTime::from_timestamp(t.floor() as i64, 0).map(|d| d.format(format).to_string()).unwrap_or_default()
}
const MINUTE: &str = "%Y-%m-%d %H:%M";

// --- JSON -----------------------------------------------------------------------------------------

/// `v.get(k)`; null when there is none.
fn at<'a>(v: &'a Value, k: &str) -> &'a Value {
    v.get(k).unwrap_or(&Value::Null)
}

/// `a or b or ... or default`, as text.
fn first_of(values: &[&Value], default: &str) -> String {
    values.iter().find(|v| py::truthy(v)).map_or_else(|| default.to_string(), |v| py::str_of(v))
}

fn list(v: &Value) -> &[Value] {
    v.as_array().map_or(&[], Vec::as_slice)
}

/// `json.dumps(v, indent=1)`.
fn dumps_indented(out: &mut Vec<u8>, v: &Value, depth: usize) {
    let line = |out: &mut Vec<u8>, depth: usize| {
        out.push(b'\n');
        out.resize(out.len() + depth, b' ');
    };
    match v {
        Value::Object(o) if !o.is_empty() => {
            for (i, (k, x)) in o.iter().enumerate() {
                out.push(if i == 0 { b'{' } else { b',' });
                line(out, depth + 1);
                pyjson::write_str(out, k);
                out.extend_from_slice(b": ");
                dumps_indented(out, x, depth + 1);
            }
            line(out, depth);
            out.push(b'}');
        }
        Value::Array(a) if !a.is_empty() => {
            for (i, x) in a.iter().enumerate() {
                out.push(if i == 0 { b'[' } else { b',' });
                line(out, depth + 1);
                dumps_indented(out, x, depth + 1);
            }
            line(out, depth);
            out.push(b']');
        }
        _ => pyjson::write(out, v),
    }
}

// --- HTTP -----------------------------------------------------------------------------------------

/// What Python raises: a refused request (RuntimeError), RateLimited, or anything else.
#[derive(Debug)]
pub enum Fail {
    Refused(String),
    RateLimited(f64),
    Other(String),
}

impl std::fmt::Display for Fail {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Fail::Refused(e) | Fail::Other(e) => f.write_str(e),
            Fail::RateLimited(wait) => write!(f, "rate limited for {wait:.1} s"),
        }
    }
}

type Res<T> = Result<T, Fail>;

fn other(e: impl std::fmt::Display) -> Fail {
    Fail::Other(e.to_string())
}

/// `repr(b)` of bytes.
fn repr_bytes(b: &[u8]) -> String {
    let quote = if b.contains(&b'\'') && !b.contains(&b'"') { b'"' } else { b'\'' };
    let mut out = format!("b{}", quote as char);
    for &c in b {
        match c {
            b'\n' => out.push_str("\\n"),
            b'\r' => out.push_str("\\r"),
            b'\t' => out.push_str("\\t"),
            b'\\' => out.push_str("\\\\"),
            c if c == quote => {
                out.push('\\');
                out.push(c as char)
            }
            b' '..=b'~' => out.push(c as char),
            c => out.push_str(&format!("\\x{c:02x}")),
        }
    }
    out.push(quote as char);
    out
}

/// urllib's way: a new connection each request (a kept one the server has closed would fail a
/// POST), the time limit on each step, redirects by `request` below.
fn agent(timeout: u64) -> ureq::Agent {
    let t = Duration::from_secs(timeout);
    ureq::AgentBuilder::new().timeout_connect(t).timeout_read(t).timeout_write(t).redirects(0).max_idle_connections(0).build()
}

/// An answer of any status. Redirects as in discordbot.py: a GET keeps its headers (a renamed
/// repository needs the token at its new address too), a POST becomes a GET on 301-303 and is an
/// answer of its own on 307/308. The token is dropped once scheme, host or port differ, and a
/// redirect from https to http is not followed.
fn request(agent: &ureq::Agent, method: &str, url: &str, headers: &[(&str, &str)], body: Option<&Value>) -> Res<ureq::Response> {
    let (mut url, mut body, mut trusted) = (url.to_string(), body, true);
    for hop in 0.. {
        let method = if hop == 0 { method } else { "GET" };
        let mut r = agent.request(method, &url).set("Connection", "close");
        for (k, v) in headers.iter().filter(|(k, _)| match *k {
            "Content-Type" => hop == 0,
            "Authorization" => trusted,
            _ => true,
        }) {
            r = r.set(k, v);
        }
        let base = r.request_url().map_err(other)?;
        let sent = match body.take() {
            Some(b) => r.send_bytes(&pyjson::dumps(b)),
            None => r.call(),
        };
        let answer = match sent {
            Ok(a) | Err(ureq::Error::Status(_, a)) => a,
            Err(e) => return Err(other(e)),
        };
        let follow = matches!((method, answer.status()), (_, 301..=303) | ("GET", 307 | 308));
        let Some(to) = answer.header("Location").filter(|_| follow && hop < 10) else { return Ok(answer) };
        let from = base.as_url();
        let to = from.join(to).map_err(other)?;
        if from.scheme() == "https" && to.scheme() != "https" {
            return Ok(answer);
        }
        trusted &= from.origin() == to.origin();
        url = to.to_string();
    }
    unreachable!()
}

fn read(answer: ureq::Response) -> Res<Vec<u8>> {
    let mut raw = Vec::new();
    answer.into_reader().read_to_end(&mut raw).map_err(other)?;
    Ok(raw)
}

fn loads(raw: &[u8]) -> Res<Value> {
    pyjson::loads(raw).map_err(|_| Fail::Other("the answer is not JSON".into()))
}

/// `float(v)`.
fn float(v: &Value) -> Option<f64> {
    match v {
        Value::String(s) => py::strip(s).parse().ok(),
        Value::Bool(b) => Some(*b as i64 as f64),
        _ => v.as_f64(),
    }
}

// --- the judge ------------------------------------------------------------------------------------

/// `OpenAIJudge`: asks a small OpenAI model whether a message is a report and which open issue, if
/// any, is the same problem. Any failure -> None (word similarity).
struct Judge {
    key: String,
    model: String,
    daily: i64,
    api: String,
    http: ureq::Agent,
}

struct Verdict {
    report: bool,
    matches: Option<i64>,
    title: String,
    kind: Option<&'static str>,
}

const MIXED: &str = " The channel takes both bugs and suggestions: also answer \"kind\": \"bug\" (something broken or \
wrong) or \"suggestion\" (a wish for something new or different).";

fn prompt(channel: &str, what: &str, mixed: &str) -> String {
    format!(
        "You sort player messages from the {channel} channel of a hockey video game's Discord into \
GitHub issues. Answer with JSON only: {{\"report\": true|false, \"match\": <issue number>|null, \
\"title\": \"<issue title, at most 70 characters, English>\"}}. report: false when the message \
describes no {what} (chatter, thanks, a question about how to do something that exists); a \
question asking for something the game lacks is a suggestion. match: the number of the listed issue about the \
SAME {what} (same symptom, not merely the same game mode or screen); null when none is. A message \
that adds details or a picture of a listed issue is a report matching it.{mixed}"
    )
}

impl Judge {
    /// cands: (issue number, title and start of its text). `state`: the bot's, with the day's use.
    fn judge(&self, state: &mut Map<String, Value>, kind: &str, channel: &str, text: &str, cands: &[(i64, String)], files: usize) -> Option<Verdict> {
        let day = chrono::Utc::now().format("%Y-%m-%d").to_string();
        let ai = state.entry("ai").or_insert_with(|| json!({}));
        if at(ai, "day").as_str() != Some(&day) {
            *ai = json!({"day": day, "calls": 0, "tokens": 0});
        }
        let calls = py::as_int(at(ai, "calls")).unwrap_or(0);
        if calls >= self.daily {
            return None;
        }
        ai["calls"] = json!(calls + 1);
        let what = if kind == "mixed" { "bug or suggestion" } else { kind };
        let listed = match cands {
            [] => "(none)".to_string(),
            _ => cands.iter().map(|(n, t)| format!("#{n}: {t}")).collect::<Vec<_>>().join("\n"),
        };
        let with = if files > 0 { format!(" (with {files} attached file(s))") } else { String::new() };
        // Every field, always (a plain JSON answer sometimes left "kind" out).
        let schema = json!({"type": "json_schema", "json_schema": {"name": "triage", "strict": true, "schema": {
            "type": "object", "additionalProperties": false, "required": ["report", "kind", "match", "title"],
            "properties": {"report": {"type": "boolean"}, "kind": {"type": "string", "enum": ["bug", "suggestion"]},
                           "match": {"type": ["integer", "null"]}, "title": {"type": "string"}}}}});
        let body = json!({"model": self.model, "reasoning_effort": "none", "max_completion_tokens": 80,
            "response_format": schema,
            "messages": [
                {"role": "system", "content": prompt(&format!("#{channel}"), what, if kind == "mixed" { MIXED } else { "" })},
                {"role": "user", "content": format!("Open issues:\n{listed}\n\nNew message{with}:\n{}", py::cut(text, 1500))}]});
        self.ask(ai, &body, cands).map_err(|e| warn!("issue bot: OpenAI: {e} (word similarity instead)")).ok()
    }

    fn ask(&self, ai: &mut Value, body: &Value, cands: &[(i64, String)]) -> Res<Verdict> {
        let odd = |what: &str| Fail::Other(format!("an answer with {what}"));
        let bearer = format!("Bearer {}", self.key);
        let headers = [("Authorization", bearer.as_str()), ("Content-Type", "application/json")];
        let answer = request(&self.http, "POST", &format!("{}/chat/completions", self.api), &headers, Some(body))?;
        if !(200..300).contains(&answer.status()) {
            return Err(Fail::Other(format!("HTTP Error {}: {}", answer.status(), answer.status_text())));
        }
        let out = loads(&read(answer)?)?;
        let used = at(at(&out, "usage"), "total_tokens");
        let used = if py::truthy(used) { py::int(used).ok_or_else(|| odd("odd usage"))? as i64 } else { 0 };
        ai["tokens"] = json!(py::as_int(at(ai, "tokens")).unwrap_or(0) + used);
        let content = out.pointer("/choices/0/message/content").and_then(Value::as_str).ok_or_else(|| odd("no content"))?;
        let ans = loads(content.as_bytes())?;
        if !ans.is_object() {
            return Err(odd("no fields"));
        }
        let matches = match at(&ans, "match") {
            Value::Null => None,
            Value::String(s) if s.is_empty() || s == "null" => None,
            m => Some(py::int_str(py::str_of(m).trim_start_matches('#')).ok_or_else(|| odd("an odd match"))?),
        };
        // (a number it made up is no match)
        let matches = matches.and_then(|m| cands.iter().map(|(n, _)| *n).find(|n| *n as i128 == m));
        let title = one_line(&first_of(&[at(&ans, "title")], ""));
        let got = py::lower(&first_of(&[at(&ans, "kind")], ""));
        Ok(Verdict {
            report: ans.get("report").is_none_or(py::truthy),
            matches,
            title: py::cut(&title, 80).to_string(),
            kind: ISSUE_LABELS.iter().map(|(k, _)| *k).find(|k| *k == got),
        })
    }
}

// --- the reporter ---------------------------------------------------------------------------------

/// What helps fix a Discord user's report: their RinkSide account (linked Discord), the release and
/// platform of their last game ticket, and their newest "Report a problem" logs.
struct Reporter {
    username: String,
    version: Option<String>,
    platform: Option<String>,
    ticket_expires: Option<f64>,
    logs: Vec<String>,
}

/// A game ticket's release and platform. The match server keeps whatever a client sent, so
/// anything that isn't a version or a known platform is a ?.
fn release(version: Option<&str>, platform: Option<&str>) -> String {
    let plain = |v: &&str| (1..=32).contains(&v.len()) && v.bytes().all(|c| c.is_ascii_alphanumeric() || b".+-".contains(&c));
    format!("release {} on {}", version.filter(plain).unwrap_or("?"), platform.filter(|p| PLATFORMS.contains(p)).unwrap_or("?"))
}

/// `RemoteBotData.reporter`: from the match server's database (read-only) and reports/ next to it.
/// None when the Discord id is linked to no one.
fn reporter(db: &str, discord_id: &str) -> Result<Option<Reporter>, Box<dyn std::error::Error>> {
    use rusqlite::{Connection, OpenFlags, OptionalExtension};
    let conn = Connection::open_with_flags(db, OpenFlags::SQLITE_OPEN_READ_ONLY | OpenFlags::SQLITE_OPEN_NO_MUTEX)?;
    conn.busy_timeout(Duration::from_secs(2))?;
    let user: Option<(i64, String)> = conn
        .query_row("SELECT id, username, created FROM users WHERE discord_id = ?", [discord_id], |r| Ok((r.get(0)?, r.get(1)?)))
        .optional()?;
    let Some((id, username)) = user else { return Ok(None) };
    // (an older database has no such columns)
    let ticket = conn
        .query_row("SELECT version, platform, expires FROM game_tickets WHERE user_id = ? ORDER BY expires DESC LIMIT 1", [id], |r| {
            Ok((r.get::<_, Option<String>>(0)?, r.get::<_, Option<String>>(1)?, r.get::<_, Option<f64>>(2)?))
        })
        .unwrap_or_default();
    let name = py::lower(&username);
    let folder = std::fs::canonicalize(db)?.with_file_name("reports");
    let mut logs: Vec<String> = std::fs::read_dir(folder)
        .into_iter()
        .flatten()
        .flatten()
        .filter_map(|f| f.file_name().into_string().ok())
        .filter(|f| f.strip_suffix(".log").and_then(|stem| stem.splitn(3, '-').last()).is_some_and(|who| py::lower(who) == name))
        .collect();
    logs.sort();
    logs.drain(..logs.len().saturating_sub(3));
    let text = |v: Option<String>| v.filter(|v| !v.is_empty());
    Ok(Some(Reporter { username, version: text(ticket.0), platform: text(ticket.1), ticket_expires: ticket.2.filter(|t| *t != 0.0), logs }))
}

// --- the bot --------------------------------------------------------------------------------------

/// `"bug=<id>,suggestion=<id>"` (or `mixed=<id>`: one channel for both) -> {id: kind}. Err: the
/// message to stop with.
pub fn parse_issue_channels(spec: &str) -> Result<IndexMap<String, String>, String> {
    let mut out = IndexMap::new();
    for part in spec.split(',').map(py::strip).filter(|p| !p.is_empty()) {
        let (kind, cid) = part.split_once('=').unwrap_or((part, ""));
        let kind = py::lower(py::strip(kind));
        let kind = match kind.trim_end_matches('s') {
            "both" => "mixed",
            k => k,
        };
        let cid = py::strip(cid);
        if !matches!(kind, "bug" | "suggestion" | "mixed") || !py::isdigit(cid) {
            return Err(format!("--issue-channels: {} isn't bug=, suggestion= or mixed=<channel id>", py::repr_str(part)));
        }
        out.insert(cid.to_string(), kind.to_string());
    }
    Ok(out)
}

/// The flags (Python's `IssueBot.__init__`).
pub struct Config {
    pub discord_token: String,
    pub channels: IndexMap<String, String>, // Discord channel id -> bug, suggestion or mixed
    pub repo: String,
    pub github_token: Option<String>,
    pub state_path: PathBuf,
    pub interval: f64,
    pub backfill: i64,
    pub dry_run: bool,
    pub discord_api: Option<String>,
    pub github_api: Option<String>,
    pub openai_key: Option<String>,
    pub openai_model: String,
    pub openai_daily: i64,
    pub openai_api: Option<String>,
    pub db: Option<String>,
    pub site: Option<String>,
}

struct Issue {
    kind: &'static str,
    text: String,
    extra: String,
}

impl Issue {
    fn new(kind: &'static str, title: &str, text: &str, extra: String) -> Self {
        // The title only when the text doesn't start with it.
        let title = if text.contains(title.trim_end_matches('.')) { "" } else { title };
        Issue { kind, text: format!("{title}\n{text}"), extra }
    }
}

struct Score {
    issue: i64,
    score: f64,
    shared: Vec<String>,
}

/// The best first; equal ones stay in their order.
fn best_first(scores: &mut [Score]) {
    scores.sort_by(|a, b| b.score.partial_cmp(&a.score).unwrap_or(std::cmp::Ordering::Equal));
}

/// Polls the report channels (Discord's REST API with the bot token: no connection to keep open)
/// and files each new report on GitHub. State (the channels' last message read, which message went
/// to which issue) is a JSON file, saved after every GitHub change so a restart neither repeats
/// nor loses one.
pub struct IssueBot {
    c: Config,
    http: ureq::Agent,
    discord_api: String,
    github_api: String,
    site: String,
    ai: Option<Judge>,
    state: Map<String, Value>,
    info: HashMap<String, (String, String)>, // channel id -> (guild id, name)
    issues: IndexMap<i64, Issue>,            // the open issues this bot filed
    fake: i64,
    empty_warned: bool,
}

impl IssueBot {
    /// Err: the state file can't be read (a broken file must not refile every report).
    pub fn new(mut c: Config) -> Result<Self, String> {
        let base = |given: &Option<String>, default: &str| {
            given.as_deref().filter(|a| !a.is_empty()).unwrap_or(default).trim_end_matches('/').to_string()
        };
        let ai = c.openai_key.take().map(|key| Judge {
            key,
            model: c.openai_model.clone(),
            daily: c.openai_daily,
            api: base(&c.openai_api, OPENAI_API),
            http: agent(20),
        });
        Ok(IssueBot {
            http: agent(15),
            discord_api: base(&c.discord_api, DISCORD_API),
            github_api: base(&c.github_api, GITHUB_API),
            site: base(&c.site, ""),
            ai,
            state: Self::load(&c.state_path).map_err(|e| format!("issue bot: can't read {}: {e}", c.state_path.display()))?,
            info: HashMap::new(),
            issues: IndexMap::new(),
            fake: 0,
            empty_warned: false,
            c,
        })
    }

    // --- state ---

    fn load(path: &Path) -> Result<Map<String, Value>, String> {
        let mut state = match std::fs::read(path) {
            Ok(raw) => match serde_json::from_slice(&raw).map_err(|e| e.to_string())? {
                Value::Object(o) => o,
                _ => return Err("not a JSON object".into()),
            },
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Map::new(),
            Err(e) => return Err(e.to_string()),
        };
        for k in ["channels", "messages", "extra", "last_by", "tries"] {
            if !state.entry(k).or_insert_with(|| json!({})).is_object() {
                return Err(format!("{k} is not a JSON object"));
            }
        }
        Ok(state)
    }

    /// One of the state's tables (`load` made sure of them).
    fn table(&mut self, k: &str) -> &mut Map<String, Value> {
        self.state.get_mut(k).and_then(Value::as_object_mut).expect("a state table")
    }

    fn save(&mut self) -> Res<()> {
        if self.c.dry_run {
            return Ok(());
        }
        let messages = self.table("messages");
        if messages.len() > 5000 {
            // the oldest message links go first
            let mut all: Vec<(i128, String, Value)> = Vec::with_capacity(messages.len());
            for (m, issue) in messages.iter() {
                all.push((py::int_str(m).ok_or_else(|| other(format!("message id {m:?} in the state")))?, m.clone(), issue.clone()));
            }
            all.sort_by_key(|(id, ..)| *id);
            *messages = all.split_off(all.len() - 4000).into_iter().map(|(_, m, issue)| (m, issue)).collect();
        }
        let mut raw = Vec::new();
        // (moved out and back: the writer takes a Value)
        let state = Value::Object(std::mem::take(&mut self.state));
        dumps_indented(&mut raw, &state, 0);
        if let Value::Object(o) = state {
            self.state = o;
        }
        let tmp = self.c.state_path.with_extension("tmp");
        std::fs::write(&tmp, raw).map_err(other)?;
        for attempt in 0.. {
            // Windows refuses the rename while a reader has the file open
            match std::fs::rename(&tmp, &self.c.state_path) {
                Err(e) if e.kind() == std::io::ErrorKind::PermissionDenied && attempt < 19 => std::thread::sleep(Duration::from_millis(50)),
                done => return done.map_err(other),
            }
        }
        unreachable!()
    }

    // --- HTTP ---

    fn call(&self, base: &str, headers: &[(&str, &str)], method: &str, path: &str, body: Option<&Value>) -> Res<Value> {
        let mut all = headers.to_vec();
        all.extend([("Content-Type", "application/json"), ("User-Agent", USER_AGENT)]);
        let answer = request(&self.http, method, &format!("{base}{path}"), &all, body)?;
        let status = answer.status();
        if (200..300).contains(&status) {
            let raw = read(answer)?;
            return if raw.is_empty() { Ok(Value::Null) } else { loads(&raw) };
        }
        let limited = status == 429 || (status == 403 && answer.header("X-RateLimit-Remaining") == Some("0"));
        let retry_after = answer.header("Retry-After").filter(|h| !h.is_empty()).unwrap_or("60").to_string();
        let raw = read(answer)?;
        if limited {
            let wait = match loads(&raw).ok().and_then(|b| float(at(&b, "retry_after"))) {
                Some(wait) => wait,
                None => float(&json!(retry_after)).ok_or_else(|| other(format!("could not convert string to float: {}", py::repr_str(&retry_after))))?,
            };
            return Err(Fail::RateLimited(wait));
        }
        Err(Fail::Refused(format!("{method} {path}: HTTP {status} {}", repr_bytes(&raw[..raw.len().min(300)]))))
    }

    fn discord(&self, path: &str) -> Res<Value> {
        self.call(&self.discord_api, &[("Authorization", &format!("Bot {}", self.c.discord_token))], "GET", path, None)
    }

    fn github(&self, method: &str, path: &str, body: Option<&Value>) -> Res<Value> {
        // (without a token, a dry run, Python sends None)
        let bearer = format!("Bearer {}", self.c.github_token.as_deref().unwrap_or("None"));
        let headers = [("Authorization", bearer.as_str()), ("Accept", "application/vnd.github+json"), ("X-GitHub-Api-Version", "2022-11-28")];
        self.call(&self.github_api, &headers, method, &format!("/repos/{}{path}", self.c.repo), body)
    }

    // --- GitHub ---

    /// The open issues this bot filed, with their words (title, body and what was added).
    fn refresh_issues(&mut self) -> Res<()> {
        let mut issues = IndexMap::new();
        for page in 1..=10 {
            let batch = self.github("GET", &format!("/issues?labels={ISSUE_TAG}&state=open&per_page=100&page={page}"), None)?;
            for it in list(&batch) {
                if it.get("pull_request").is_some() {
                    continue;
                }
                let labels: Vec<&Value> = list(at(it, "labels")).iter().map(|lb| if lb.is_object() { at(lb, "name") } else { lb }).collect();
                let Some((kind, _)) = ISSUE_LABELS.iter().find(|(_, lb)| labels.iter().any(|l| l.as_str() == Some(lb))) else { continue };
                // Only the report: not the reporter details or the bot's footer.
                let body = at(it, "body").as_str().unwrap_or("");
                let body = body.split("\n---\n").next().unwrap_or("").split("\n\n**Reporter**\n").next().unwrap_or("");
                let number = py::as_int(at(it, "number")).ok_or_else(|| other("an issue without a number"))?;
                let extra = self.state["extra"].get(number.to_string()).and_then(Value::as_str).unwrap_or("");
                issues.insert(number, Issue::new(kind, at(it, "title").as_str().unwrap_or(""), body, extra.to_string()));
            }
            if list(&batch).len() < 100 {
                break;
            }
        }
        self.issues = issues;
        Ok(())
    }

    /// How well the words match each open issue of this kind, in the issues' order.
    fn scores(&self, kind: &str, words: &[String]) -> Vec<Score> {
        // Each issue twice: its first report alone, and with what comments added (more words, but
        // they dilute it); the better score counts.
        let docs: Vec<(i64, Features, Features)> = self
            .issues
            .iter()
            .filter(|(_, i)| i.kind == kind)
            .map(|(n, i)| {
                let base = report_words(&i.text);
                let extra = report_words(&i.extra);
                (*n, features(&base), features(base.iter().chain(&extra)))
            })
            .collect();
        let mine = features(words);
        let mut df: HashMap<&str, i64> = HashMap::new();
        for f in docs.iter().map(|(_, _, full)| full).chain([&mine]).flat_map(|d| d.keys()) {
            *df.entry(f).or_default() += 1;
        }
        let n = docs.len() + 1;
        docs.iter()
            .map(|(issue, base, full)| {
                let mut shared: Vec<String> = mine.keys().filter(|w| full.contains_key(*w)).cloned().collect();
                shared.sort();
                Score { issue: *issue, score: similarity(&mine, base, &df, n).max(similarity(&mine, full, &df, n)), shared }
            })
            .collect()
    }

    /// Err: anything but GitHub's refusal, which is only logged.
    fn ensure_label(&self) -> Res<()> {
        if self.c.dry_run {
            return Ok(());
        }
        let label = json!({"name": ISSUE_TAG, "color": "5865f2", "description": "Filed from the Discord report channels"});
        match self.github("POST", "/labels", Some(&label)) {
            Err(Fail::Refused(e)) => {
                // 422: it's there already
                if !e.contains("HTTP 422") {
                    warn!("issue bot: label: {e}");
                }
                Ok(())
            }
            r => r.map(|_| ()),
        }
    }

    fn file(&mut self, kind: &'static str, title: &str, body: &str, text: &str) -> Res<i64> {
        let num = if self.c.dry_run {
            self.fake -= 1;
            info!("issue bot (dry run): new {kind} issue {}", py::repr_str(title));
            self.fake
        } else {
            let label = ISSUE_LABELS.iter().find(|(k, _)| *k == kind).map(|(_, l)| *l);
            let filed = self.github("POST", "/issues", Some(&json!({"title": title, "body": body, "labels": [label, ISSUE_TAG]})))?;
            let num = py::as_int(at(&filed, "number")).ok_or_else(|| other("GitHub's answer has no issue number"))?;
            info!("issue bot: filed #{num} ({kind}): {title}");
            num
        };
        self.issues.insert(num, Issue::new(kind, title, text, String::new())); // as refresh_issues reads it back
        Ok(num)
    }

    fn comment(&mut self, num: i64, body: &str, words: &[String]) -> Res<()> {
        if self.c.dry_run {
            info!("issue bot (dry run): comment on {num}");
        } else {
            self.github("POST", &format!("/issues/{num}/comments"), Some(&json!({"body": body})))?;
            info!("issue bot: added to #{num}");
        }
        let key = num.to_string();
        let extras = self.table("extra");
        let extra = format!("{} {}", extras.get(&key).and_then(Value::as_str).unwrap_or(""), words.join(" "));
        let extra = py::strip(&extra).to_string();
        let skip = extra.chars().count().saturating_sub(4000);
        extras.insert(key, json!(&extra[py::cut(&extra, skip).len()..]));
        if let Some(i) = self.issues.get_mut(&num) {
            i.extra = extra;
        }
        Ok(())
    }

    // --- Discord ---

    /// (guild id, name) of a channel, asked for once.
    fn channel(&mut self, cid: &str) -> Res<(String, String)> {
        if let Some(known) = self.info.get(cid) {
            return Ok(known.clone());
        }
        let c = self.discord(&format!("/channels/{cid}"))?;
        let info = (first_of(&[at(&c, "guild_id")], "@me"), first_of(&[at(&c, "name")], cid));
        self.info.insert(cid.to_string(), info.clone());
        Ok(info)
    }

    /// A page of messages, oldest first.
    fn messages(&self, cid: &str, query: &str) -> Res<Vec<Value>> {
        let batch = self.discord(&format!("/channels/{cid}/messages?{query}"))?;
        let mut out = Vec::new();
        for m in list(&batch) {
            out.push((py::int(at(m, "id")).ok_or_else(|| other("a message without an id"))?, m.clone()));
        }
        if out.is_empty() && py::truthy(&batch) {
            return Err(other("messages that are no list"));
        }
        out.sort_by_key(|(id, _)| *id);
        Ok(out.into_iter().map(|(_, m)| m).collect())
    }

    /// The channel's messages since the last one read, oldest first.
    fn new_messages(&mut self, cid: &str) -> Res<Vec<Value>> {
        let mut last = at(at(&self.state["channels"], cid), "last").clone();
        if last.is_null() {
            // first start: from now (or `backfill` back), not the whole history
            let newest = self.messages(cid, &format!("limit={}", self.c.backfill.clamp(1, 100)))?;
            if self.c.backfill != 0 && !newest.is_empty() {
                return Ok(newest);
            }
            let last = newest.last().map_or(json!("0"), |m| m["id"].clone());
            self.table("channels").insert(cid.into(), json!({"last": last}));
            self.save()?;
            return Ok(Vec::new());
        }
        let mut out = Vec::new();
        loop {
            let batch = self.messages(cid, &format!("after={}&limit=100", py::str_of(&last)))?;
            let n = batch.len();
            out.extend(batch);
            if n < 100 || out.len() >= 500 {
                return Ok(out); // the rest next round
            }
            last = out[out.len() - 1]["id"].clone();
        }
    }

    /// The reporter's RinkSide details, for finding their logs.
    fn details(&self, author: &Value, ts: f64) -> String {
        let id = first_of(&[at(author, "id")], "");
        let who = self.c.db.as_deref().filter(|db| !db.is_empty() && !id.is_empty()).and_then(|db| {
            reporter(db, &id).unwrap_or_else(|e| {
                warn!("issue bot: reporter lookup: {e}");
                None
            })
        });
        let name = gh_safe(&first_of(&[at(author, "username")], "?"));
        let mut lines = vec![format!("- Discord: {name} (id {}), posted {} UTC", py::str_of(at(author, "id")), utc(ts, MINUTE))];
        let Some(r) = who else {
            lines.push("- RinkSide user: unknown (Discord not linked to a RinkSide account; ask them for their username)".into());
            return lines.join("\n");
        };
        let mut shown = gh_safe(&r.username);
        if !self.site.is_empty() {
            shown = format!("[{shown}]({}/player/{})", self.site, url_quote(&r.username));
        }
        lines.push(format!("- RinkSide user: **{shown}**"));
        if r.version.is_some() || r.platform.is_some() {
            let seen = r.ticket_expires.map_or(String::new(), |t| format!(", ticket until {} UTC", utc(t, MINUTE)));
            lines.push(format!("- Last game: {}{seen}", release(r.version.as_deref(), r.platform.as_deref())));
        }
        if r.logs.is_empty() {
            lines.push("- No uploaded log: ask them for Report a problem in the launcher".into());
        } else {
            let logs: Vec<String> = r.logs.iter().map(|x| format!("`{x}`")).collect();
            lines.push(format!("- Their uploaded logs (match server `reports/`): {}", logs.join(", ")));
        }
        lines.push(format!("- Server logs: `journalctl -u nhl-match --since \"{}\" | grep -i '{}'` (UTC)", utc(ts - 3600.0, MINUTE), r.username));
        lines.join("\n")
    }

    /// The message's text with user mentions as @names.
    fn plain(m: &Value) -> String {
        let names: HashMap<String, String> = list(at(m, "mentions"))
            .iter()
            .map(|u| (py::str_of(at(u, "id")), first_of(&[at(u, "global_name"), at(u, "username")], "someone")))
            .collect();
        let text = MENTION.replace_all(at(m, "content").as_str().unwrap_or(""), |x: &regex::Captures| {
            format!("@{}", names.get(&x[1]).map_or("someone", String::as_str))
        });
        py::strip(&text).to_string()
    }

    /// One message: a new issue, a comment on one, or nothing. Err when GitHub fails.
    fn handle(&mut self, cid: &str, m: &Value) -> Res<()> {
        let chan_kind = self.c.channels[cid].clone();
        let text = Self::plain(m);
        let mut kind = match chan_kind.as_str() {
            "mixed" => guess_kind(&text),
            "suggestion" => "suggestion",
            _ => "bug",
        };
        let mid = py::str_of(at(m, "id"));
        let author = at(m, "author");
        let ordinary = m.get("type").is_none_or(|t| matches!(t.as_f64(), Some(0.0 | 19.0)));
        if py::truthy(at(author, "bot")) || py::truthy(at(m, "webhook_id")) || !ordinary {
            return Ok(());
        }
        let files: Vec<String> = list(at(m, "attachments")).iter().map(|a| at(a, "url")).filter(|u| py::truthy(u)).map(py::str_of).collect();
        if text.is_empty() && files.is_empty() {
            if !self.empty_warned {
                warn!("issue bot: a message came without text: turn on the Message Content intent (Discord developer portal, Bot) or the bot reads nothing");
                self.empty_warned = true;
            }
            return Ok(());
        }
        let words = report_words(&text);
        let (guild, channel) = self.channel(cid)?;
        let who = gh_safe(&first_of(&[at(author, "global_name"), at(author, "username")], "someone"));
        let link = format!("https://discord.com/channels/{guild}/{cid}/{mid}");
        let id = py::int_str(&mid).ok_or_else(|| other("a message without an id"))?;
        let ts = ((id >> 22) + DISCORD_EPOCH_MS) as f64 / 1000.0;
        let pics = if files.is_empty() {
            String::new()
        } else {
            format!("\n\n**Attachments** (Discord's links expire after a day or so):{}", files.iter().map(|u| format!("\n- {u}")).collect::<String>())
        };

        let mut target: Option<(i64, String)> = None; // the issue it joins, and why
        let mut ai_title = String::new();
        let reply_to = first_of(&[at(at(m, "message_reference"), "message_id")], "");
        if let Some(issue) = self.state["messages"].get(&reply_to).filter(|_| !reply_to.is_empty()) {
            if words.len() < REPLY_WORDS && files.is_empty() {
                return Ok(()); // "same", "+1"
            }
            let issue = py::as_int(issue).ok_or_else(|| other("an odd issue number in the state"))?;
            target = Some((issue, "a reply to the report".into()));
        }
        let by = format!("{cid}:{}", py::str_of(at(author, "id")));
        if let (None, Some(last)) = (&target, self.state["last_by"].get(&by)) {
            let since = ts - at(last, "ts").as_f64().ok_or_else(|| other("an odd time in the state"))?;
            let known = py::as_int(at(last, "issue")).and_then(|n| self.issues.get(&n).map(|i| (n, i.kind)));
            if let (Some((n, last_kind)), true) = (known, (0.0..=FOLLOW_UP_S).contains(&since) && !(words.is_empty() && files.is_empty())) {
                // A long message unlike their last report is a report of its own.
                let new_topic = words.len() >= 12 && self.scores(last_kind, &words).iter().any(|s| s.issue == n && s.score < 0.1);
                if !new_topic {
                    target = Some((n, "the reporter's follow-up".into()));
                }
            }
        }
        if target.is_none() {
            if words.len() < REPORT_WORDS && (files.is_empty() || words.len() < 2) {
                return Ok(()); // chatter
            }
            let mut ranked = self.scores(kind, &words);
            best_first(&mut ranked);
            let best = ranked.first().map(|s| (s.issue, s.score, s.shared.clone()));
            let mut verdict = None;
            if let Some(ai) = &self.ai {
                if chan_kind == "mixed" {
                    // both kinds' issues, the best word matches first
                    ranked.extend(self.scores(if kind == "bug" { "suggestion" } else { "bug" }, &words));
                    best_first(&mut ranked);
                }
                let cands: Vec<(i64, String)> = ranked
                    .iter()
                    .take(AI_CANDIDATES)
                    .map(|s| {
                        let i = &self.issues[&s.issue];
                        let sort = if chan_kind == "mixed" { format!("[{}] ", i.kind) } else { String::new() };
                        (s.issue, sort + py::cut(&one_line(&i.text), AI_SNIPPET))
                    })
                    .collect();
                verdict = ai.judge(&mut self.state, &chan_kind, &channel, &text, &cands, files.len());
            }
            if let Some(v) = verdict {
                if !v.report {
                    return Ok(()); // chatter, by the model's judgement
                }
                if chan_kind == "mixed" {
                    kind = v.kind.unwrap_or(kind);
                }
                target = v.matches.map(|n| (n, format!("the same {} ({})", self.issues.get(&n).map_or(kind, |i| i.kind), self.c.openai_model)));
                ai_title = v.title;
            } else if let Some((num, score, shared)) = best {
                let words = shared.iter().map(|w| py::repr_str(w)).collect::<Vec<_>>().join(", ");
                info!("issue bot: message {mid}: best word match #{num}, score {score:.2}, shared [{words}]");
                if score >= MATCH_SCORE && shared.len() >= MATCH_SHARED {
                    let words = shared[..shared.len().min(8)].join(", ");
                    target = Some((num, format!("a similar report (score {score:.2}; shared words: {words})")));
                }
            }
        }

        let said = format!("{}{pics}", quote(&gh_safe(&text)));
        let details = self.details(author, ts);
        let issue = match target {
            Some((num, why)) => {
                let body = format!("**{who}** on Discord in #{channel} ([message]({link})), {why}:\n\n{said}\n\n{details}");
                self.comment(num, &body, &words)?;
                num
            }
            None => {
                let body = format!(
                    "{said}\n\n**Reporter**\n{details}\n\n---\nReported by **{who}** in \
#{channel} on Discord ([message]({link})). Filed by the RinkSide bot; later \
reports of the same thing are added as comments.\n<!-- discord-message: {mid} -->"
                );
                let title = if ai_title.is_empty() { title_of(&text, kind) } else { ai_title };
                self.file(kind, &title, &body, &text)?
            }
        };
        self.table("messages").insert(mid, json!(issue));
        self.table("last_by").insert(by, json!({"ts": ts, "issue": issue}));
        Ok(())
    }

    fn poll_once(&mut self) -> Res<()> {
        let mut refreshed = false;
        let channels: Vec<String> = self.c.channels.keys().cloned().collect();
        for cid in &channels {
            for m in self.new_messages(cid)? {
                let mid = py::str_of(at(&m, "id"));
                if !refreshed {
                    self.refresh_issues()?;
                    refreshed = true;
                }
                match self.handle(cid, &m) {
                    Err(e @ Fail::RateLimited(_)) => return Err(e),
                    Err(e) => {
                        let tries = self.table("tries").get(&mid).and_then(py::as_int).unwrap_or(0) + 1;
                        self.table("tries").insert(mid.clone(), json!(tries));
                        error!("issue bot: message {mid} (try {tries}): {e}");
                        if tries < TRY_LIMIT {
                            self.save()?;
                            break; // this channel waits for the next round, in order
                        }
                    }
                    Ok(()) => {}
                }
                self.table("tries").shift_remove(&mid);
                self.table("channels").insert(cid.clone(), json!({"last": mid}));
                self.save()?;
            }
        }
        Ok(())
    }

    /// Never returns, but for a failure at the start that is not GitHub refusing the label (as
    /// Python's: the service then starts again).
    pub fn run(&mut self) -> Fail {
        let channels: Vec<String> = self.c.channels.iter().map(|(cid, kind)| format!("{kind} {cid}")).collect();
        let dry = if self.c.dry_run { " (dry run)" } else { "" };
        let judge = match &self.ai {
            Some(ai) => format!(", judged by {} (at most {} calls a day)", ai.model, ai.daily),
            None => ", word similarity".into(),
        };
        info!("issue bot: reading {} into {}{dry}{judge}", channels.join(", "), self.c.repo);
        if let Err(e) = self.ensure_label() {
            return e;
        }
        loop {
            let mut wait = self.c.interval;
            match self.poll_once() {
                Ok(()) => {}
                Err(e) => {
                    if let Fail::RateLimited(s) = e {
                        wait = wait.max(s);
                        warn!("issue bot: {e}");
                    } else {
                        error!("issue bot: {e}");
                    }
                }
            }
            std::thread::sleep(Duration::try_from_secs_f64(wait).unwrap_or(Duration::from_secs(86400)));
        }
    }
}
