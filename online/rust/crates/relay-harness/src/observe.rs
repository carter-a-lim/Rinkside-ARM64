//! The observer side: tokens, the TCP stream (hello, frames) and checkpoint uploads, from a
//! chosen loopback address (the relay judges players and observers by address).

use hmac::{Hmac, Mac};
use sha2::Sha256;
use socket2::{Domain, Socket, Type};
use std::io::{Read, Write};
use std::net::{IpAddr, Ipv4Addr, Shutdown, SocketAddr, TcpStream};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

pub const KEY: &str = "test-key";
pub const TICK: u8 = 1;
pub const LIVE: u8 = 2;
pub const LOBBY: u8 = 3;
pub const SNAP: u8 = 4;

/// "<game>:<expiry>:<mac>:<name>", mac = first 32 lowercase hex of HMAC-SHA256(key, "<game>:<expiry>:<name>").
pub fn token(key: &str, game: u64, expiry: i64, name: &str) -> String {
    let mut m = Hmac::<Sha256>::new_from_slice(key.as_bytes()).unwrap();
    m.update(format!("{game}:{expiry}:{name}").as_bytes());
    let hex: String = m.finalize().into_bytes().iter().map(|b| format!("{b:02x}")).collect();
    format!("{game}:{expiry}:{}:{name}", &hex[..32])
}

pub fn unix() -> i64 {
    SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_secs() as i64
}

pub fn tcp_from(from: IpAddr, port: u16) -> std::io::Result<TcpStream> {
    let s = Socket::new(Domain::IPV4, Type::STREAM, None)?;
    s.bind(&SocketAddr::new(from, 0).into())?;
    s.connect_timeout(&SocketAddr::from((Ipv4Addr::LOCALHOST, port)).into(), Duration::from_secs(3))?;
    let t: TcpStream = s.into();
    t.set_nodelay(true)?;
    Ok(t)
}

/// Reads one '\n'-terminated line (without it); "" on EOF, error or timeout.
pub fn line(s: &mut TcpStream, timeout: Duration) -> String {
    let _ = s.set_read_timeout(Some(timeout));
    let mut out = Vec::new();
    let mut b = [0u8; 1];
    while let Ok(1) = s.read(&mut b) {
        if b[0] == b'\n' {
            break;
        }
        out.push(b[0]);
    }
    String::from_utf8_lossy(&out).into_owned()
}

/// Says `hello` from `from` and returns the answer line (the stream stays open).
pub fn hello(from: IpAddr, port: u16, hello: &str) -> (String, Option<TcpStream>) {
    hello_raw(from, port, format!("{hello}\n").as_bytes())
}

pub fn hello_raw(from: IpAddr, port: u16, bytes: &[u8]) -> (String, Option<TcpStream>) {
    let Ok(mut s) = tcp_from(from, port) else { return (String::new(), None) };
    let _ = s.write_all(bytes);
    let answer = line(&mut s, Duration::from_secs(3));
    (answer, Some(s))
}

pub fn open(from: IpAddr, port: u16, game: u64, name: &str) -> (String, Option<TcpStream>) {
    hello(from, port, &format!("RSOBS 1 {}", token(KEY, game, unix() + 600, name)))
}

#[derive(Clone, Debug)]
pub struct Frame {
    pub kind: u8,
    pub body: Vec<u8>,
}

impl Frame {
    /// TICK/LIVE/LOBBY: the relay tick; SNAP: its checkpoint's record X.
    pub fn n(&self) -> u32 {
        let at = if self.kind == SNAP { 9 } else { 1 };
        self.body.get(at..at + 4).map(|b| u32::from_le_bytes(b.try_into().unwrap())).unwrap_or(0)
    }

    /// A TICK's entries: (slot, kind, input).
    pub fn entries(&self) -> Vec<(u8, u8, Vec<u8>)> {
        let mut v = vec![];
        if self.kind != TICK || self.body.len() < 8 {
            return v;
        }
        let mut at = 8;
        for _ in 0..self.body[7] {
            let len = u16::from_le_bytes([self.body[at + 2], self.body[at + 3]]) as usize;
            v.push((self.body[at], self.body[at + 1], self.body[at + 4..at + 4 + len].to_vec()));
            at += 4 + len;
        }
        v
    }
}

/// Every frame the stream sends after its OK, read on a thread until the stream ends.
pub struct Frames {
    pub frames: Arc<Mutex<Vec<Frame>>>,
    pub ended: Arc<Mutex<bool>>,
    sock: Option<TcpStream>,
}

impl Frames {
    pub fn read(mut s: TcpStream) -> Frames {
        let frames = Arc::new(Mutex::new(vec![]));
        let ended = Arc::new(Mutex::new(false));
        let (f, e) = (frames.clone(), ended.clone());
        let sock = s.try_clone().ok();
        let _ = s.set_read_timeout(Some(Duration::from_secs(60)));
        thread::spawn(move || {
            let mut head = [0u8; 4];
            while s.read_exact(&mut head).is_ok() {
                let mut body = vec![0u8; u32::from_le_bytes(head) as usize];
                if s.read_exact(&mut body).is_err() || body.is_empty() {
                    break;
                }
                f.lock().unwrap().push(Frame { kind: body[0], body });
            }
            *e.lock().unwrap() = true;
        });
        Frames { frames, ended, sock }
    }

    /// Closes the stream from our side (the observer is killed).
    pub fn close(&self) {
        if let Some(s) = &self.sock {
            close(s);
        }
    }

    pub fn all(&self) -> Vec<Frame> {
        self.frames.lock().unwrap().clone()
    }

    pub fn of(&self, kind: u8) -> Vec<Frame> {
        self.all().into_iter().filter(|f| f.kind == kind).collect()
    }

    pub fn ended(&self) -> bool {
        *self.ended.lock().unwrap()
    }
}

pub fn close(s: &TcpStream) {
    let _ = s.shutdown(Shutdown::Both);
}

/// An RSC1 version-2 checkpoint as CheckpointCompare parses it; the vote key is take tick + archive.
pub fn checkpoint(x: u32, ordinal: u32, take_tick: u32, archive: &[u8], seq: u32) -> Vec<u8> {
    let mut c = b"RSC1".to_vec();
    for v in [2u32, x, 0x5151, take_tick, ordinal, seq, 0] {
        c.extend_from_slice(&v.to_le_bytes());
    }
    c.extend_from_slice(&[0x33; 96]);
    c.extend_from_slice(&(archive.len() as u32).to_le_bytes());
    c.extend_from_slice(archive);
    c.extend_from_slice(&[0x44; 0x48 + 2 + 16 + 2]);
    c.extend_from_slice(&0u32.to_le_bytes());
    c
}

/// Uploads a checkpoint ("RSC1 1" store or "RSC1 2" agree) and returns the answer: the line,
/// and for "C1 <n>" the n bytes after it.
pub fn upload(from: IpAddr, port: u16, agree: bool, size: u32, body: &[u8]) -> (String, Vec<u8>) {
    send(from, port, if agree { "RSC1 2" } else { "RSC1 1" }, size, body)
}

/// A player's upload with that hello.
pub fn send(from: IpAddr, port: u16, hello: &str, size: u32, body: &[u8]) -> (String, Vec<u8>) {
    let Ok(mut s) = tcp_from(from, port) else { return ("connect failed".into(), vec![]) };
    let mut msg = format!("{hello}\n").into_bytes();
    msg.extend_from_slice(&size.to_le_bytes());
    msg.extend_from_slice(body);
    let _ = s.write_all(&msg);
    let answer = line(&mut s, Duration::from_secs(5));
    let mut data = vec![];
    if let Some(n) = answer.strip_prefix("C1 ").and_then(|n| n.parse::<usize>().ok()) {
        data = vec![0u8; n];
        if s.read_exact(&mut data).is_err() {
            data.clear();
        }
    }
    (answer, data)
}
