//! A small HTTP/1.x server on tokio that answers malformed requests exactly as Python's
//! `BaseHTTPRequestHandler` does (its HTML error page, 400/414/431/501/505), and gives routes
//! the request body lazily with matchserver.py's framing rules (`_length`, `_raw_body`,
//! `_too_large`). hyper would answer some of those itself with other codes and bodies.
//!
//! Unlike Python (HTTP/1.0, one request per connection) an HTTP/1.1 client keeps its connection
//! unless the request asked to close or its body wasn't read to the end.

use crate::error::{Error, Result};
use crate::handler::App;
use crate::py;
use std::future::Future;
use std::io;
use std::net::SocketAddr;
use std::sync::Arc;
use std::time::Duration;
use tokio::io::{AsyncBufReadExt, AsyncReadExt, AsyncWriteExt, BufReader};
use tokio::net::tcp::{OwnedReadHalf, OwnedWriteHalf};
use tokio::net::{TcpListener, TcpStream};

/// Every read and write of a connection must finish within this.
pub const IO_TIMEOUT: Duration = Duration::from_secs(60);
/// The most of a body read and dropped before its 413 (MAX_DRAIN).
pub const MAX_DRAIN: usize = 1024 * 1024;
const MAX_LINE: usize = 65536;
const MAX_HEADERS: usize = 100;

pub struct Request {
    pub method: String,
    /// Python's `self.path`: the request target, "//" at its start made "/".
    pub target: String,
    /// `self.path.split("?", 1)[0].rstrip("/")`
    pub path: String,
    pub headers: Vec<(String, String)>,
    pub peer: SocketAddr,
    http11: bool,
    keep_alive: bool,
}

impl Request {
    /// `self.headers.get(name)`: the first such header.
    pub fn header(&self, name: &str) -> Option<&str> {
        self.headers.iter().find(|(k, _)| k.eq_ignore_ascii_case(name)).map(|(_, v)| v.as_str())
    }

    /// `self.headers.get(name, "")`
    pub fn header_or_empty(&self, name: &str) -> &str {
        self.header(name).unwrap_or("")
    }
}

pub struct Resp {
    pub status: u16,
    pub headers: Vec<(&'static str, String)>,
    pub body: Body,
}

/// A body written piece by piece as it comes (server-sent events): no Content-Length, and the
/// connection closes after it.
pub trait Chunks: Send {
    /// The next piece, None at the end.
    fn next(&mut self) -> std::pin::Pin<Box<dyn Future<Output = Option<bytes::Bytes>> + Send + '_>>;
}

pub enum Body {
    Bytes(bytes::Bytes),
    /// A big file, sent from disk piece by piece: its handle and length.
    File(std::fs::File, u64),
    Stream(Box<dyn Chunks>),
    /// No answer at all: the connection is dropped.
    Abort,
}

impl Resp {
    pub fn new(status: u16, content_type: &str, body: impl Into<bytes::Bytes>) -> Resp {
        let body = body.into();
        Resp {
            status,
            headers: vec![("Content-Type", content_type.into()), ("Content-Length", body.len().to_string())],
            body: Body::Bytes(body),
        }
    }

    pub fn json_raw(status: u16, raw: impl Into<bytes::Bytes>) -> Resp {
        Resp::new(status, "application/json", raw)
    }

    pub fn json(status: u16, v: &serde_json::Value) -> Resp {
        Resp::json_raw(status, crate::pyjson::dumps(v))
    }

    /// A reply with no body and no Content-Length (Python's 204 and 304).
    pub fn empty(status: u16) -> Resp {
        Resp { status, headers: Vec::new(), body: Body::Bytes(bytes::Bytes::new()) }
    }

    pub fn header(mut self, name: &'static str, value: impl Into<String>) -> Resp {
        self.headers.push((name, value.into()));
        self
    }

    pub fn error(e: Error) -> Resp {
        match e {
            Error::Api(status, message) => Resp::json(status, &serde_json::json!({ "error": message })),
            Error::Internal(what) => {
                crate::error!("unhandled error: {what}");
                Resp::json(500, &serde_json::json!({"error": "internal error"}))
            }
            Error::Abort => Resp { status: 0, headers: Vec::new(), body: Body::Abort },
        }
    }
}

pub fn reason(status: u16) -> &'static str {
    match status {
        100 => "Continue",
        200 => "OK",
        204 => "No Content",
        304 => "Not Modified",
        400 => "Bad Request",
        401 => "Unauthorized",
        403 => "Forbidden",
        404 => "Not Found",
        409 => "Conflict",
        413 => "Request Entity Too Large",
        414 => "Request-URI Too Long",
        426 => "Upgrade Required",
        429 => "Too Many Requests",
        431 => "Request Header Fields Too Large",
        500 => "Internal Server Error",
        501 => "Not Implemented",
        502 => "Bad Gateway",
        503 => "Service Unavailable",
        505 => "HTTP Version Not Supported",
        507 => "Insufficient Storage",
        _ => "",
    }
}

fn explain(status: u16) -> &'static str {
    match status {
        400 => "Bad request syntax or unsupported method",
        414 => "URI is too long",
        431 => "The server is unwilling to process the request because its header fields are too large",
        501 => "Server does not support this operation",
        505 => "Cannot fulfill request",
        _ => "",
    }
}

async fn timed<T>(f: impl Future<Output = io::Result<T>>) -> io::Result<T> {
    match tokio::time::timeout(IO_TIMEOUT, f).await {
        Ok(r) => r,
        Err(_) => Err(io::Error::new(io::ErrorKind::TimedOut, "timed out")),
    }
}

fn http_date() -> String {
    chrono::Utc::now().format("%a, %d %b %Y %H:%M:%S GMT").to_string()
}

fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| c as char).collect()
}

/// The request body, read as a route asks for it. Tracks whether it was read to its end, which
/// decides whether the connection can take another request.
pub struct BodyReader<'a> {
    rd: &'a mut BufReader<OwnedReadHalf>,
    content_length: Option<String>,
    chunked: bool,
    read: u64,
    chunked_done: bool,
    /// a 413 or broken framing: the connection is closed after the answer
    pub close: bool,
    /// Python's `_unread`: a POST whose route hasn't asked for its body (drained on refusal)
    pub unread: bool,
}

impl BodyReader<'_> {
    fn finished(&self) -> bool {
        if self.chunked {
            return self.chunked_done;
        }
        match self.content_length.as_deref() {
            None | Some("") => true,
            Some(cl) => py::int_str(cl).is_some_and(|n| n >= 0 && n as u64 == self.read),
        }
    }

    /// `_length`: Content-Length, 0 without one.
    pub fn length(&mut self) -> Result<u64> {
        self.unread = false;
        let n = match self.content_length.as_deref() {
            None | Some("") => 0,
            Some(cl) => py::int_str(cl).unwrap_or(-1),
        };
        if n < 0 {
            // read(-1) would read until the client closes; and where the body ends is unknown
            self.close = true;
            return Err(Error::Api(400, "bad Content-Length".into()));
        }
        Ok(n as u64)
    }

    /// `rfile.read(n)`: up to n bytes, fewer if the client stops sending.
    pub async fn read(&mut self, n: u64) -> Result<Vec<u8>> {
        let mut out = Vec::with_capacity(n.min(1 << 20) as usize);
        let got = timed((&mut *self.rd).take(n).read_to_end(&mut out)).await.map_err(|_| Error::Abort)?;
        self.read += got as u64;
        Ok(out)
    }

    async fn readline(&mut self) -> Result<Vec<u8>> {
        let mut line = Vec::new();
        timed((&mut *self.rd).take(MAX_LINE as u64 + 1).read_until(b'\n', &mut line)).await.map_err(|_| Error::Abort)?;
        Ok(line)
    }

    /// `_too_large`: a 413 after reading and dropping up to MAX_DRAIN of the unread body.
    pub async fn too_large(&mut self, message: &str, unread: u64) -> Error {
        if let Err(e) = self.read(unread.min(MAX_DRAIN as u64)).await {
            return e;
        }
        self.close = true;
        Error::Api(413, message.into())
    }

    /// `_raw_body(limit)`: the body, also when it is sent chunked.
    pub async fn raw_body(&mut self, limit: usize) -> Result<Vec<u8>> {
        self.unread = false;
        if !self.chunked {
            let n = self.length()?;
            if n > limit as u64 {
                return Err(self.too_large("request too large", n).await);
            }
            return self.read(n).await;
        }
        let mut data = Vec::new();
        let mut dropped: Option<usize> = None; // bytes read past the limit, once over it
        let mut size;
        loop {
            // `_chunk_size`: a size line longer than any, unterminated, not hex or negative is a 400.
            let line = self.readline().await?;
            let field = line.split(|c| *c == b';').next().unwrap_or(&[]);
            let field = latin1(field);
            let field = field.trim_matches(|c: char| c.is_ascii_whitespace());
            let parsed = if line.ends_with(b"\n") { parse_hex(if field.is_empty() { "0" } else { field }) } else { None };
            size = match parsed {
                Some(s) if s >= 0 => s,
                _ => {
                    self.close = true;
                    return Err(Error::Api(400, "bad chunk size".into()));
                }
            };
            if size == 0 {
                self.readline().await?;
                self.chunked_done = true;
                break;
            }
            let size_u = usize::try_from(size).unwrap_or(usize::MAX);
            if dropped.is_none() && data.len().saturating_add(size_u) <= limit {
                let chunk = self.read(size as u64).await?;
                data.extend_from_slice(&chunk);
            } else if dropped.unwrap_or(0).saturating_add(size_u) > MAX_DRAIN {
                break;
            } else {
                let got = self.read(size as u64).await?.len();
                dropped = Some(dropped.unwrap_or(0) + got);
            }
            self.readline().await?;
        }
        if dropped.is_some() || size != 0 {
            return Err(self.too_large("request too large", 0).await);
        }
        Ok(data)
    }
}

/// `int(s, 16)`: a sign, an optional 0x, underscores between digits.
fn parse_hex(s: &str) -> Option<i128> {
    let (neg, rest) = match s.as_bytes().first() {
        Some(b'-') => (true, &s[1..]),
        Some(b'+') => (false, &s[1..]),
        _ => (false, s),
    };
    let rest = rest.strip_prefix("0x").or_else(|| rest.strip_prefix("0X")).map(|r| r.strip_prefix('_').unwrap_or(r)).unwrap_or(rest);
    if rest.is_empty() || rest.starts_with('_') || rest.ends_with('_') || rest.contains("__") {
        return None;
    }
    let mut v: i128 = 0;
    for c in rest.chars().filter(|c| *c != '_') {
        v = v.checked_mul(16)?.checked_add(c.to_digit(16)? as i128)?;
    }
    Some(if neg { -v } else { v })
}

/// `send_error`: Python's HTML error page, then the connection closes. Before the request's
/// HTTP version is known Python takes it as HTTP/0.9 and sends the page alone (`bare`).
fn error_page(code: u16, message: &str, explained: Option<&str>, bare: bool) -> Vec<u8> {
    let body = format!(
        "<!DOCTYPE HTML>\n<html lang=\"en\">\n    <head>\n        <meta charset=\"utf-8\">\n        <title>Error response</title>\n    </head>\n    <body>\n        <h1>Error response</h1>\n        <p>Error code: {code}</p>\n        <p>Message: {}.</p>\n        <p>Error code explanation: {code} - {}.</p>\n    </body>\n</html>\n",
        py::html_escape_noquote(message),
        py::html_escape_noquote(explained.unwrap_or(explain(code)))
    );
    if bare {
        return body.into_bytes();
    }
    let mut out = format!(
        "HTTP/1.0 {code} {message}\r\nServer: nhl-matchserver/1\r\nDate: {}\r\nConnection: close\r\nContent-Type: text/html;charset=utf-8\r\nContent-Length: {}\r\n\r\n",
        http_date(),
        body.len()
    )
    .into_bytes();
    out.extend_from_slice(body.as_bytes());
    out
}

enum Head {
    Request(Request),
    /// Answer with Python's error page and close.
    Refuse(u16, String, Option<&'static str>),
    /// The same, HTTP/0.9 style: the page alone.
    Bare(u16, String),
    /// Close without an answer (EOF, a blank request line, a timeout).
    Close,
}

fn split_words(line: &str) -> Vec<&str> {
    line.split(|c: char| c.is_whitespace() || ('\x1c'..='\x1f').contains(&c)).filter(|w| !w.is_empty()).collect()
}

async fn read_head(rd: &mut BufReader<OwnedReadHalf>, peer: SocketAddr) -> Head {
    let mut raw = Vec::new();
    match timed((&mut *rd).take(MAX_LINE as u64 + 1).read_until(b'\n', &mut raw)).await {
        Ok(0) | Err(_) => return Head::Close,
        Ok(_) => {}
    }
    if raw.len() > MAX_LINE {
        return Head::Refuse(414, reason(414).into(), None);
    }
    let line = latin1(&raw);
    let line = line.trim_end_matches(['\r', '\n']);
    let words = split_words(line);
    if words.is_empty() {
        return Head::Close;
    }
    let mut http11 = false;
    if words.len() >= 3 {
        let version = *words.last().unwrap();
        let parsed = version.strip_prefix("HTTP/").and_then(|v| {
            let parts: Vec<&str> = v.split('.').collect();
            (parts.len() == 2 && parts.iter().all(|p| py::isdigit(p) && p.len() <= 10))
                .then(|| (parts[0].parse::<u64>().unwrap(), parts[1].parse::<u64>().unwrap()))
        });
        let Some(number) = parsed else {
            return Head::Bare(400, format!("Bad request version ({})", py::repr_str(version)));
        };
        if number >= (2, 0) {
            return Head::Bare(505, format!("Invalid HTTP version ({})", &version[5..]));
        }
        http11 = number >= (1, 1);
    }
    if !(2..=3).contains(&words.len()) {
        let message = format!("Bad request syntax ({})", py::repr_str(line));
        return if words.len() >= 3 { Head::Refuse(400, message, None) } else { Head::Bare(400, message) };
    }
    let (method, target) = (words[0].to_string(), words[1]);
    if words.len() == 2 && method != "GET" {
        return Head::Bare(400, format!("Bad HTTP/0.9 request type ({})", py::repr_str(&method)));
    }
    let target = if target.starts_with("//") { format!("/{}", target.trim_start_matches('/')) } else { target.to_string() };
    let mut headers: Vec<(String, String)> = Vec::new();
    let mut count = 0;
    loop {
        let mut raw = Vec::new();
        match timed((&mut *rd).take(MAX_LINE as u64 + 1).read_until(b'\n', &mut raw)).await {
            Err(_) => return Head::Close,
            Ok(_) => {}
        }
        if raw.len() > MAX_LINE {
            return Head::Refuse(431, "Line too long".into(), Some("got more than 65536 bytes when reading header line"));
        }
        count += 1;
        if count > MAX_HEADERS {
            return Head::Refuse(431, "Too many headers".into(), Some("got more than 100 headers"));
        }
        if raw.is_empty() || raw == b"\r\n" || raw == b"\n" {
            break;
        }
        let line = latin1(&raw);
        let line = line.trim_end_matches(['\r', '\n']);
        if line.starts_with([' ', '\t']) {
            if let Some(last) = headers.last_mut() {
                last.1.push_str(line); // a folded header line
            }
            continue;
        }
        if let Some((name, value)) = line.split_once(':') {
            headers.push((name.to_string(), value.trim_start_matches([' ', '\t']).to_string()));
        }
    }
    let conn = headers.iter().find(|(k, _)| k.eq_ignore_ascii_case("Connection")).map(|(_, v)| v.to_ascii_lowercase());
    let path = target.split('?').next().unwrap_or("").trim_end_matches('/').to_string();
    Head::Request(Request {
        keep_alive: http11 && conn.as_deref() != Some("close"),
        method,
        target,
        path,
        headers,
        peer,
        http11,
    })
}

fn head(http11: bool, resp: &Resp, close: bool) -> Vec<u8> {
    let mut head = format!(
        "{} {} {}\r\nServer: nhl-matchserver/1\r\nDate: {}\r\n",
        if http11 { "HTTP/1.1" } else { "HTTP/1.0" },
        resp.status,
        reason(resp.status),
        http_date()
    );
    for (k, v) in &resp.headers {
        head.push_str(k);
        head.push_str(": ");
        head.push_str(v);
        head.push_str("\r\n");
    }
    if close && http11 {
        head.push_str("Connection: close\r\n");
    }
    head.push_str("\r\n");
    head.into_bytes()
}

async fn write_resp(wr: &mut OwnedWriteHalf, http11: bool, resp: Resp, close: bool) -> io::Result<()> {
    let mut out = head(http11, &resp, close);
    if let Body::File(file, len) = resp.body {
        timed(wr.write_all(&out)).await?;
        return write_file(wr, file, len).await;
    }
    let Body::Bytes(body) = resp.body else { return Ok(()) };
    if body.len() <= 64 * 1024 {
        out.extend_from_slice(&body);
        timed(wr.write_all(&out)).await
    } else {
        timed(wr.write_all(&out)).await?;
        timed(wr.write_all(&body)).await
    }
}

/// IO_TIMEOUT is for each piece: a slow line may take minutes for the whole file.
async fn write_file(wr: &mut OwnedWriteHalf, file: std::fs::File, len: u64) -> io::Result<()> {
    let mut file = tokio::fs::File::from_std(file).take(len);
    let mut buf = vec![0u8; 64 * 1024];
    let mut left = len;
    while left > 0 {
        let n = file.read(&mut buf).await?;
        if n == 0 {
            return Err(io::ErrorKind::UnexpectedEof.into()); // cut short on disk: the connection closes
        }
        timed(wr.write_all(&buf[..n])).await?;
        left -= n as u64;
    }
    Ok(())
}

/// A streamed answer: its head, then each piece (60 s to write it), until the body ends, a
/// write fails, or the client hangs up. Python notices a viewer gone only at its next write
/// (a heartbeat, up to 15 s later); here its stream slot comes free at once.
async fn stream_out(wr: &mut OwnedWriteHalf, rd: &mut BufReader<OwnedReadHalf>, http11: bool, resp: Resp) {
    if timed(wr.write_all(&head(http11, &resp, true))).await.is_err() {
        return;
    }
    let Body::Stream(mut chunks) = resp.body else { return };
    let gone = async {
        let mut buf = [0u8; 256];
        while matches!(rd.read(&mut buf).await, Ok(n) if n > 0) {}
    };
    tokio::pin!(gone);
    loop {
        let piece = tokio::select! {
            p = chunks.next() => p,
            _ = &mut gone => return,
        };
        let Some(piece) = piece else { return };
        if timed(wr.write_all(&piece)).await.is_err() {
            return;
        }
    }
}

async fn serve_conn(stream: TcpStream, peer: SocketAddr, app: Arc<App>) {

    let _ = stream.set_nodelay(true);
    let (rd, mut wr) = stream.into_split();
    // Small: it lives as long as the connection (a held long-poll or rink stream). Longer head
    // lines still read whole (read_until), and big bodies bypass it.
    let mut rd = BufReader::with_capacity(4 * 1024, rd);
    loop {
        let req = match read_head(&mut rd, peer).await {
            Head::Request(r) => r,
            Head::Refuse(code, message, explained) => {
                crate::debug!("{peer} code {code}, message {message}");
                let _ = timed(wr.write_all(&error_page(code, &message, explained, false))).await;
                return;
            }
            Head::Bare(code, message) => {
                crate::debug!("{peer} code {code}, message {message}");
                let _ = timed(wr.write_all(&error_page(code, &message, None, true))).await;
                return;
            }
            Head::Close => return,
        };
        if !matches!(req.method.as_str(), "GET" | "POST" | "DELETE") {
            let message = format!("Unsupported method ({})", py::repr_str(&req.method));
            let _ = timed(wr.write_all(&error_page(501, &message, None, false))).await;
            return;
        }
        if req.http11 && req.header("Expect").is_some_and(|e| e.eq_ignore_ascii_case("100-continue")) {
            if timed(wr.write_all(b"HTTP/1.1 100 Continue\r\n\r\n")).await.is_err() {
                return;
            }
        }
        let chunked = req.header("Transfer-Encoding").is_some_and(|t| t.to_ascii_lowercase().contains("chunked"));
        let mut body = BodyReader {
            content_length: req.header("Content-Length").map(str::to_string),
            chunked,
            rd: &mut rd,
            read: 0,
            chunked_done: false,
            close: false,
            unread: req.method == "POST",
        };
        let resp = crate::handler::dispatch(&app, &req, &mut body).await;
        if matches!(resp.body, Body::Abort) {
            return;
        }
        crate::debug!("{} \"{} {}\" {}", peer.ip(), req.method, req.target, resp.status);
        if let Body::Stream(_) = resp.body {
            stream_out(&mut wr, &mut rd, req.http11, resp).await;
            return;
        }
        let keep = req.keep_alive && !body.close && body.finished();
        if write_resp(&mut wr, req.http11, resp, !keep).await.is_err() || !keep {
            return;
        }
    }
}

pub async fn serve(listener: TcpListener, app: Arc<App>) {

    loop {
        match listener.accept().await {
            Ok((stream, peer)) => {
                tokio::spawn(serve_conn(stream, peer, app.clone()));
            }
            Err(e) => {
                crate::warn!("http accept: {e}");
                tokio::time::sleep(Duration::from_millis(50)).await;
            }
        }
    }
}
