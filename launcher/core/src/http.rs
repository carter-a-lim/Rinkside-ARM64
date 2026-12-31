//! A small blocking JSON-over-HTTPS client for the community server. Call it
//! from worker threads, never the UI thread.

use serde_json::Value;
use std::io::{Read, Write};
use std::sync::OnceLock;
use std::time::Duration;

/// What a request returned.
#[derive(Clone, Debug, Default)]
pub struct HttpResult {
    /// HTTP status, 0 = the server couldn't be reached.
    pub status: u16,
    /// The body parsed as JSON (Null when it isn't JSON).
    pub body: Value,
    /// The body as received (binary downloads).
    pub raw: Vec<u8>,
    /// A readable failure ("" on 2xx).
    pub error: String,
    /// The session token `request` sent ("" for none): a 401 is about that
    /// session, which may have been replaced since.
    pub token: String,
}

impl HttpResult {
    pub fn ok(&self) -> bool {
        (200..300).contains(&self.status)
    }

    /// A finished job with no HTTP call behind it.
    pub fn done(error: String) -> Self {
        Self {
            status: if error.is_empty() { 200 } else { 0 },
            error,
            ..Default::default()
        }
    }

    pub fn str(&self, key: &str) -> String {
        self.body.get(key).and_then(Value::as_str).unwrap_or("").to_string()
    }
}

/// The request body.
pub enum Body<'a> {
    None,
    Json(&'a Value),
    /// Sent as is, with its content type.
    Raw(&'a [u8], &'a str),
}

/// One agent for every request, so its connections (and their TLS sessions) are reused.
fn agent() -> &'static ureq::Agent {
    static AGENT: OnceLock<ureq::Agent> = OnceLock::new();
    AGENT.get_or_init(|| {
        ureq::AgentBuilder::new()
            .timeout_connect(Duration::from_secs(5))
            .timeout_read(Duration::from_secs(60))
            .timeout_write(Duration::from_secs(60))
            .user_agent("RinkSide/1")
            .build()
    })
}

/// `method` is "GET", "POST" or "DELETE"; `base` "http(s)://host[:port]";
/// `path` "/api/...".
pub fn request(method: &str, base: &str, path: &str, body: Body, token: &str) -> HttpResult {
    let mut r = match send(method, base, path, body, token) {
        Ok(r) => read_response(r),
        Err(e) => e,
    };
    r.token = token.to_string();
    r
}

fn read_response(response: ureq::Response) -> HttpResult {
    let status = response.status();
    let mut raw = Vec::new();
    let read = response.into_reader().take(2 << 30).read_to_end(&mut raw);
    let mut result = HttpResult {
        status,
        body: serde_json::from_slice(&raw).unwrap_or(Value::Null),
        raw,
        error: String::new(),
        token: String::new(),
    };
    if read.is_err() {
        result.status = 0;
        result.error = "the download stopped".into();
    } else if !result.ok() {
        result.error = match result.body.get("error").and_then(Value::as_str) {
            Some(e) => e.to_string(),
            None => format!("server error {status}"),
        };
    }
    result
}

/// The response, whatever its status; Err when the server couldn't be reached.
fn send(method: &str, base: &str, path: &str, body: Body, token: &str) -> Result<ureq::Response, HttpResult> {
    let url = format!("{}{}", base.trim_end_matches('/'), path);
    let mut req = agent().request(method, &url);
    #[cfg(target_os = "macos")]
    if base.trim_end_matches('/') == crate::config::DEFAULT_SERVER && matches!(path, "/api/login" | "/api/game-ticket") {
        if let Some(header) = crate::macos::device_header() {
            req = req.set("X-RinkSide-Hwid", header);
        }
    }
    if !token.is_empty() {
        req = req.set("Authorization", &format!("Bearer {token}"));
    }
    // The machine's hardware ID, for hardware bans: sign-ins and game tickets only (crate::hwid).
    if crate::hwid::wants_hwid(path) && !crate::hwid::header_value().is_empty() {
        req = req.set(crate::hwid::HEADER, crate::hwid::header_value());
    }
    let response = match body {
        Body::None if method == "GET" || method == "DELETE" => req.call(),
        Body::None => req.set("Content-Type", "application/json").send_bytes(&[]),
        Body::Json(v) => req.set("Content-Type", "application/json").send_string(&v.to_string()),
        Body::Raw(bytes, content_type) => req.set("Content-Type", content_type).send_bytes(bytes),
    };
    match response {
        Ok(r) => Ok(r),
        Err(ureq::Error::Status(_, r)) => Ok(r),
        Err(ureq::Error::Transport(t)) => {
            let error = match t.kind() {
                ureq::ErrorKind::InvalidUrl | ureq::ErrorKind::UnknownScheme => "bad server address",
                _ => "can't reach the server",
            };
            Err(HttpResult { error: error.into(), ..Default::default() })
        }
    }
}

/// A file or answer of the website, as it came.
#[derive(Clone, Default)]
pub struct Page {
    pub status: u16,
    pub content_type: String,
    pub etag: String,
    pub date: String,
    pub body: Vec<u8>,
}

/// GET `path`, or POST it with (JSON, session token). None when the server couldn't be reached.
pub fn page(base: &str, path: &str, post: Option<(&[u8], &str)>, etag: &str) -> Option<Page> {
    let req = agent().request(if post.is_some() { "POST" } else { "GET" }, &format!("{}{path}", base.trim_end_matches('/')));
    let r = match post {
        Some((json, token)) => req.set("Content-Type", "application/json").set("Authorization", &format!("Bearer {token}")).send_bytes(json),
        None if etag.is_empty() => req.call(),
        None => req.set("If-None-Match", etag).call(),
    };
    let r = match r {
        Ok(r) | Err(ureq::Error::Status(_, r)) => r,
        Err(ureq::Error::Transport(_)) => return None,
    };
    let header = |name: &str| r.header(name).unwrap_or("").to_string();
    let mut page = Page { status: r.status(), content_type: header("Content-Type"), etag: header("ETag"), date: header("Date"), body: Vec::new() };
    r.into_reader().take(64 << 20).read_to_end(&mut page.body).ok()?;
    Some(page)
}

pub fn get(base: &str, path: &str) -> HttpResult {
    request("GET", base, path, Body::None, "")
}

/// A GET whose body goes to `out` as it arrives (`raw` stays empty), for
/// downloads too big to hold. An error answer's body is not written.
pub fn get_to(base: &str, path: &str, token: &str, out: &mut dyn Write) -> HttpResult {
    let response = match send("GET", base, path, Body::None, token) {
        Ok(r) => r,
        Err(e) => return e,
    };
    if !(200..300).contains(&response.status()) {
        return read_response(response);
    }
    let status = response.status();
    let mut reader = response.into_reader();
    let mut buf = vec![0u8; 1 << 16];
    loop {
        let n = match reader.read(&mut buf) {
            Ok(0) => return HttpResult { status, ..Default::default() },
            Ok(n) => n,
            Err(_) => return HttpResult { error: "the download stopped".into(), ..Default::default() },
        };
        if out.write_all(&buf[..n]).is_err() {
            return HttpResult { error: "couldn't save the download (disk full?)".into(), ..Default::default() };
        }
    }
}

/// Tries `attempt` up to three times while the server can't be reached, the
/// download stops or the server fails (5xx); a 4xx answer is final.
pub fn retrying(mut attempt: impl FnMut() -> HttpResult) -> HttpResult {
    let mut r = attempt();
    for wait in [1, 3] {
        if r.status != 0 && r.status < 500 {
            break;
        }
        std::thread::sleep(Duration::from_secs(wait));
        r = attempt();
    }
    r
}

/// Where a resumable download writes: bytes are appended, and `restart` empties it
/// when the server can't continue where it stopped.
pub trait Sink: Write {
    fn restart(&mut self) -> std::io::Result<()>;
}

impl Sink for std::fs::File {
    fn restart(&mut self) -> std::io::Result<()> {
        use std::io::Seek;
        self.set_len(0)?;
        self.rewind().map(|_| ())
    }
}

impl Sink for Vec<u8> {
    fn restart(&mut self) -> std::io::Result<()> {
        self.clear();
        Ok(())
    }
}

/// How one try of a download ended.
enum Part {
    Done,
    /// Worth another try (cut, stall, unreachable, 5xx).
    Again(HttpResult),
    /// Not (4xx, disk full, cancelled).
    Stop(HttpResult),
}

/// "bytes 100-199/1000" -> (100, 1000).
fn content_range(v: &str) -> Option<(u64, u64)> {
    let rest = v.trim().strip_prefix("bytes ")?;
    let (range, total) = rest.split_once('/')?;
    let start = range.split_once('-')?.0.trim().parse().ok()?;
    Some((start, total.trim().parse().unwrap_or(0)))
}

fn fetch_part(
    base: &str,
    path: &str,
    token: &str,
    out: &mut dyn Sink,
    done: &mut u64,
    total: &mut u64,
    progress: &mut dyn FnMut(u64, u64),
    cancel: &dyn Fn() -> bool,
) -> Part {
    let url = format!("{}{}", base.trim_end_matches('/'), path);
    let mut req = agent().get(&url);
    if !token.is_empty() {
        req = req.set("Authorization", &format!("Bearer {token}"));
    }
    // The first try takes the server's gzip copy when it has one (the game program: 140 MB
    // -> 43 MB). A retry asks for the plain file from the bytes already decoded: a range of
    // the gzip copy can't be decoded on its own.
    if *done > 0 {
        req = req.set("Accept-Encoding", "identity").set("Range", &format!("bytes={done}-"));
    }
    let response = match req.call() {
        Ok(r) => r,
        Err(ureq::Error::Status(416, _)) if *total != 0 && *done == *total => return Part::Done,
        Err(ureq::Error::Status(416, _)) => {
            // Our offset is past the file: start over.
            let _ = out.restart();
            *done = 0;
            return Part::Again(HttpResult { status: 416, error: "the download restarted".into(), ..Default::default() });
        }
        Err(ureq::Error::Status(code, r)) => {
            let r = read_response(r);
            return if code >= 500 { Part::Again(r) } else { Part::Stop(r) };
        }
        Err(ureq::Error::Transport(_)) => {
            return Part::Again(HttpResult { error: "can't reach the server".into(), ..Default::default() })
        }
    };
    let length: u64 = response.header("Content-Length").and_then(|v| v.parse().ok()).unwrap_or(0);
    let gzip = response.header("Content-Encoding").map(|e| e.contains("gzip")).unwrap_or(false);
    if response.status() == 206 {
        match response.header("Content-Range").and_then(content_range) {
            Some((start, t)) if start == *done => {
                if t != 0 {
                    *total = t;
                }
            }
            _ => {
                let _ = out.restart();
                *done = 0;
                return Part::Again(HttpResult { error: "the download restarted".into(), ..Default::default() });
            }
        }
    } else {
        // A whole file (the server ignored the range, or this is the first try).
        if *done > 0 && out.restart().is_err() {
            return Part::Stop(HttpResult { error: "couldn't save the download (disk full?)".into(), ..Default::default() });
        }
        *done = 0;
        *total = if gzip { 0 } else { length };
    }
    let mut reader = response.into_reader();
    let mut buf = vec![0u8; 1 << 16];
    loop {
        if cancel() {
            return Part::Stop(HttpResult { error: "cancelled".into(), ..Default::default() });
        }
        // A stall ends here too: the agent's read timeout.
        let n = match reader.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => n,
            Err(_) => return Part::Again(HttpResult { error: "the download stopped".into(), ..Default::default() }),
        };
        if out.write_all(&buf[..n]).is_err() {
            return Part::Stop(HttpResult { error: "couldn't save the download (disk full?)".into(), ..Default::default() });
        }
        *done += n as u64;
        progress(*done, *total);
    }
    if *total != 0 && *done < *total {
        return Part::Again(HttpResult { error: "the download was cut short".into(), ..Default::default() });
    }
    Part::Done
}

/// GETs `path` into `out` and picks up where a dropped or stalled connection left off (an
/// HTTP range request) instead of starting over: a slow or flaky line gets a 100+ MB file
/// through in the end. Gives up after four tries in a row that got no further.
/// `progress(done, total)` as bytes arrive (total 0 when the server doesn't say).
pub fn download_resuming(
    base: &str,
    path: &str,
    token: &str,
    out: &mut dyn Sink,
    progress: &mut dyn FnMut(u64, u64),
    cancel: &dyn Fn() -> bool,
) -> HttpResult {
    let (mut done, mut total) = (0u64, 0u64);
    let mut idle = 0;
    for _ in 0..40 {
        let before = done;
        match fetch_part(base, path, token, out, &mut done, &mut total, progress, cancel) {
            Part::Done => return HttpResult { status: 200, ..Default::default() },
            Part::Stop(r) => return r,
            Part::Again(r) => {
                idle = if done > before { 0 } else { idle + 1 };
                if idle >= 4 {
                    return r;
                }
                let wait = [1, 1, 3, 5][idle.min(3)];
                for _ in 0..wait * 10 {
                    if cancel() {
                        return HttpResult { error: "cancelled".into(), ..Default::default() };
                    }
                    std::thread::sleep(Duration::from_millis(100));
                }
            }
        }
    }
    HttpResult { error: "the download keeps stopping; check your connection and try again".into(), ..Default::default() }
}

/// Percent-encodes a path for a URL ("NHL Legacy Online.exe" ->
/// "NHL%20Legacy%20Online.exe").
pub fn url_path(path: &str) -> String {
    let mut out = String::with_capacity(path.len());
    for b in path.bytes() {
        if b.is_ascii_alphanumeric() || b"/-_.~".contains(&b) {
            out.push(b as char);
        } else {
            out.push_str(&format!("%{b:02X}"));
        }
    }
    out
}

/// A local server for tests: answers one connection per (status, body), status 0
/// closing the connection unanswered, and hands back each request's head.
#[cfg(test)]
pub(crate) fn serve(answers: Vec<(u16, Vec<u8>)>) -> (String, std::thread::JoinHandle<Vec<String>>) {
    use std::io::{BufRead, BufReader};
    let listener = std::net::TcpListener::bind("127.0.0.1:0").unwrap();
    let base = format!("http://{}", listener.local_addr().unwrap());
    let t = std::thread::spawn(move || {
        let mut heads = Vec::new();
        for (status, body) in answers {
            let (mut s, _) = listener.accept().unwrap();
            let mut reader = BufReader::new(s.try_clone().unwrap());
            let mut head = String::new();
            loop {
                let mut line = String::new();
                if reader.read_line(&mut line).unwrap() == 0 || line == "\r\n" {
                    break;
                }
                head.push_str(&line.to_ascii_lowercase());
            }
            heads.push(head);
            if status == 0 {
                continue;
            }
            let _ = write!(s, "HTTP/1.1 {status} X\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.len());
            let _ = s.write_all(&body);
        }
        heads
    });
    (base, t)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn url_path_escapes() {
        assert_eq!(url_path("0.9.0/NHL Legacy Online.exe"), "0.9.0/NHL%20Legacy%20Online.exe");
    }

    fn tries(statuses: &[u16]) -> (u16, usize) {
        let mut n = 0;
        let r = retrying(|| {
            n += 1;
            HttpResult { status: statuses[n - 1], ..Default::default() }
        });
        (r.status, n)
    }

    #[test]
    fn retries_network_and_server_errors_only() {
        assert_eq!(tries(&[0, 503, 200]), (200, 3));
        assert_eq!(tries(&[0, 0, 0]), (0, 3));
        assert_eq!(tries(&[404]), (404, 1));
        assert_eq!(tries(&[200]), (200, 1));
    }

    #[test]
    fn get_to_streams_the_body_and_keeps_error_answers_out() {
        let (base, server) = serve(vec![(200, b"payload".to_vec()), (404, br#"{"error": "gone"}"#.to_vec())]);
        let mut out = Vec::new();
        let r = get_to(&base, "/a", "", &mut out);
        assert!(r.ok() && r.raw.is_empty());
        assert_eq!(out, b"payload");
        let mut out = Vec::new();
        let r = get_to(&base, "/b", "", &mut out);
        assert_eq!((r.status, r.error.as_str(), out.len()), (404, "gone", 0));
        server.join().unwrap();
    }
}
