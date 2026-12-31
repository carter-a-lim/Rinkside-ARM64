//! A synthetic game: a Blaze 3 client on blaze-proto that speaks to the server as the game does
//! (requests, replies matched by message number, notifications kept until asked for).

use std::io::{self, Read, Write};
use std::net::{Ipv4Addr, SocketAddr, TcpStream};
use std::time::{Duration, Instant};

use blaze_proto::frame::{Header, MSG_ERROR_REPLY, MSG_MESSAGE, MSG_NOTIFICATION, MSG_REPLY};
use blaze_proto::tdf::{List, Map, Struct, Union, Value, T_INT, T_STRING, T_STRUCT};
use blaze_proto::{decode, encode, Limits};

use crate::proto::{self, tables};

const MAX_PAYLOAD: usize = 16 << 20;

/// Every decode failure of any client in this process (conformance reports them).
pub static DECODE_ERRORS: std::sync::Mutex<Vec<String>> = std::sync::Mutex::new(Vec::new());

pub struct Note {
    pub component: u16,
    pub command: u16,
    pub body: Struct,
}

pub struct Reply {
    /// Full Blaze error code (0 = success).
    pub error: u32,
    pub body: Struct,
    pub latency: Duration,
}

pub struct Client {
    stream: TcpStream,
    buf: Vec<u8>,
    msg_num: u32,
    pub notes: Vec<Note>,
    /// Replies or notifications blaze-proto could not decode with the schema.
    pub decode_errors: Vec<String>,
    pub name: String,
    pub id: i64,
}

impl Client {
    pub fn connect(addr: SocketAddr) -> io::Result<Client> {
        Client::connect_from(None, addr)
    }

    /// `from`: the loopback address (127.x.x.x) Blaze sees the client at.
    pub fn connect_from(from: Option<Ipv4Addr>, addr: SocketAddr) -> io::Result<Client> {
        let stream = match from {
            None => TcpStream::connect_timeout(&addr, Duration::from_secs(10))?,
            Some(ip) => {
                let s = socket2::Socket::new(socket2::Domain::IPV4, socket2::Type::STREAM, None)?;
                s.bind(&SocketAddr::from((ip, 0)).into())?;
                s.connect_timeout(&addr.into(), Duration::from_secs(10))?;
                s.into()
            }
        };
        stream.set_nodelay(true)?;
        Ok(Client { stream, buf: Vec::new(), msg_num: 0, notes: Vec::new(), decode_errors: Vec::new(), name: String::new(), id: 0 })
    }

    /// Sends raw bytes (for malformed-input probes).
    pub fn send_raw(&mut self, bytes: &[u8]) -> io::Result<()> {
        self.stream.write_all(bytes)
    }

    /// Next whole frame, or None at the deadline. Bytes are buffered, so a timeout never cuts a frame.
    pub fn next_frame(&mut self, deadline: Instant) -> io::Result<Option<(Header, Vec<u8>)>> {
        loop {
            if let Some((h, hlen, plen)) = Header::parse(&self.buf, MAX_PAYLOAD)
                .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?
            {
                if self.buf.len() >= hlen + plen {
                    let payload = self.buf[hlen..hlen + plen].to_vec();
                    self.buf.drain(..hlen + plen);
                    return Ok(Some((h, payload)));
                }
            }
            let left = deadline.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return Ok(None);
            }
            self.stream.set_read_timeout(Some(left.max(Duration::from_millis(1))))?;
            let mut chunk = [0u8; 65536];
            match self.stream.read(&mut chunk) {
                Ok(0) => return Err(io::Error::new(io::ErrorKind::UnexpectedEof, "server closed the connection")),
                Ok(n) => self.buf.extend_from_slice(&chunk[..n]),
                Err(e) if matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::TimedOut) => return Ok(None),
                Err(e) => return Err(e),
            }
        }
    }

    fn decode_as(&mut self, ty: Option<&String>, payload: &[u8], what: String) -> Struct {
        match decode(payload, Some(&tables().schema), ty.map(String::as_str), &Limits::default()) {
            Ok(s) => s,
            Err(e) => {
                DECODE_ERRORS.lock().unwrap().push(format!("{what}: {e}"));
                self.decode_errors.push(format!("{what}: {e}"));
                Struct::new()
            }
        }
    }

    fn keep_note(&mut self, h: Header, payload: &[u8]) {
        let ty = tables().notifications.get(&(h.component, h.command)).cloned();
        let body = self.decode_as(ty.as_ref(), payload, format!("notification {}/{}", h.component, h.command));
        self.notes.push(Note { component: h.component, command: h.command, body });
    }

    /// Sends a request and waits for its reply; notifications on the way are kept.
    pub fn call_id(&mut self, (component, command): (u16, u16), body: &Struct, timeout: Duration) -> io::Result<Reply> {
        self.msg_num = (self.msg_num + 1) & 0xFFFFF;
        let h = Header { component, command, msg_type: MSG_MESSAGE, msg_num: self.msg_num, ..Header::default() };
        let mut out = Vec::new();
        h.write(&encode(body), &mut out);
        let start = Instant::now();
        self.stream.write_all(&out)?;
        let deadline = start + timeout;
        loop {
            let Some((rh, payload)) = self.next_frame(deadline)? else {
                return Err(io::Error::new(io::ErrorKind::TimedOut, format!("no reply to {component}/{command}")));
            };
            match rh.msg_type {
                MSG_NOTIFICATION => self.keep_note(rh, &payload),
                MSG_REPLY | MSG_ERROR_REPLY if rh.msg_num == self.msg_num => {
                    let latency = start.elapsed();
                    let error = full_error(&rh);
                    let ty = if error == 0 { tables().responses.get(&(component, command)).cloned() } else { None };
                    let body = self.decode_as(ty.as_ref(), &payload, format!("reply {component}/{command}"));
                    return Ok(Reply { error, body, latency });
                }
                _ => {}
            }
        }
    }

    pub fn call(&mut self, name: &str, body: &Struct) -> io::Result<Reply> {
        self.call_id(proto::id(name), body, Duration::from_secs(30))
    }

    /// The first kept or arriving notification `name` that `pred` accepts (taken off the list).
    pub fn wait_note(&mut self, name: &str, timeout: Duration, pred: impl Fn(&Struct) -> bool) -> Option<Struct> {
        let (component, command) = proto::id(name);
        let deadline = Instant::now() + timeout;
        loop {
            if let Some(i) = self.notes.iter().position(|n| n.component == component && n.command == command && pred(&n.body)) {
                return Some(self.notes.remove(i).body);
            }
            match self.next_frame(deadline) {
                Ok(Some((h, payload))) if h.msg_type == MSG_NOTIFICATION => self.keep_note(h, &payload),
                Ok(Some(_)) => {}
                Ok(None) | Err(_) => return None,
            }
        }
    }

    /// True once the server has closed this connection (within `timeout`).
    pub fn closed_within(&mut self, timeout: Duration) -> bool {
        let deadline = Instant::now() + timeout;
        loop {
            match self.next_frame(deadline) {
                Ok(Some((h, payload))) if h.msg_type == MSG_NOTIFICATION => self.keep_note(h, &payload),
                Ok(Some(_)) => {}
                Ok(None) => return false,
                Err(_) => return true,
            }
        }
    }
}

/// FireFrame.FullErrorCode: system errors (0x4000) carry no component.
pub fn full_error(h: &Header) -> u32 {
    let e = h.error_code as u32;
    if e == 0 {
        0
    } else if e & 0x4000 != 0 {
        e << 16
    } else {
        e << 16 | h.component as u32
    }
}

// ---- value helpers for building requests ----

pub fn strings(items: &[&str]) -> Value {
    Value::List(List { elem: T_STRING, items: items.iter().map(|s| Value::from(*s)).collect() })
}

pub fn structs(items: Vec<Struct>) -> Value {
    Value::List(List { elem: T_STRUCT, items: items.into_iter().map(Value::Struct).collect() })
}

pub fn ints(items: &[i128]) -> Value {
    Value::List(List { elem: T_INT, items: items.iter().map(|v| Value::Int(*v)).collect() })
}

pub fn str_map(items: &[(&str, &str)]) -> Value {
    Value::Map(Map { key: T_STRING, val: T_STRING, items: items.iter().map(|(k, v)| (Value::from(*k), Value::from(*v))).collect() })
}

pub fn str_int_map(items: &[(&str, i128)]) -> Value {
    Value::Map(Map { key: T_STRING, val: T_INT, items: items.iter().map(|(k, v)| (Value::from(*k), Value::Int(*v))).collect() })
}

pub fn union(member: u8, s: Struct) -> Value {
    Value::Union(Union { member, value: Some(Box::new(s)) })
}

/// A string-keyed map member as (key, value) strings.
pub fn map_strings(s: &Struct, name: &str) -> Vec<(String, String)> {
    s.map(name).unwrap_or(&[]).iter()
        .map(|(k, v)| (k.as_str().unwrap_or("").to_string(), v.as_str().map(String::from).unwrap_or_else(|| format!("{v:?}"))))
        .collect()
}

// ---- the game's requests ----

pub fn redirect(addr: SocketAddr) -> io::Result<(Reply, Option<SocketAddr>)> {
    let mut c = Client::connect(addr)?;
    let r = c.call("RedirectorComponent.getServerInstance", &Struct::new()
        .with("BSDK", "3.15.6.0").with("CLNT", "NHL").with("CVER", "NHL16").with("ENV", "prod")
        .with("NAME", "nhl-2016-xbl2").with("PLAT", "Xbox 360"))?;
    let target = r.body.strukt("ADDR").and_then(|a| a.strukt("VALU").or(Some(a))).and_then(|ip| {
        let host = ip.str("HOST")?;
        let port = ip.int("PORT")?;
        format!("{host}:{port}").parse().ok()
    });
    Ok((r, target))
}

/// The sign-in a game performs on the core server; returns each step's reply.
pub fn sign_in(addr: SocketAddr, name: &str, xuid: u64) -> io::Result<(Client, Vec<(&'static str, Reply)>)> {
    sign_in_from(None, addr, name, xuid)
}

pub fn sign_in_from(from: Option<Ipv4Addr>, addr: SocketAddr, name: &str, xuid: u64) -> io::Result<(Client, Vec<(&'static str, Reply)>)> {
    let mut c = Client::connect_from(from, addr)?;
    let mut steps = Vec::new();
    steps.push(("preAuth", c.call("UtilComponent.preAuth", &Struct::new())?));
    let login = c.call("AuthenticationComponent.xboxLogin",
        &Struct::new().with("GTAG", name).with("MAIL", "").with("XUID", xuid))?;
    if login.error != 0 {
        steps.push(("xboxLogin", login));
        return Ok((c, steps));
    }
    c.id = login.body.strukt("SESS").and_then(|s| s.int("BUID")).unwrap_or(0) as i64;
    c.name = login.body.strukt("SESS").and_then(|s| s.strukt("PDTL")).and_then(|p| p.str("DSNM")).unwrap_or(name).to_string();
    steps.push(("xboxLogin", login));
    steps.push(("postAuth", c.call("UtilComponent.postAuth", &Struct::new())?));
    steps.push(("fetchClientConfig", c.call("UtilComponent.fetchClientConfig", &Struct::new().with("CFID", "OSDK_CORE"))?));
    steps.push(("userSettingsLoadAll", c.call("UtilComponent.userSettingsLoadAll", &Struct::new())?));
    steps.push(("localizeStrings", c.call("UtilComponent.localizeStrings", &Struct::new()
        .with("LANG", 1701729619u32).with("LSID", strings(&["SDB_EA_ACCT_WELCOME_BACK_HEADER", "SDB_CONTINUE"])))?));
    steps.push(("updateNetworkInfo", c.call("UserSessions.updateNetworkInfo", &network_info(xuid))?));
    steps.push(("ping", c.call("UtilComponent.ping", &Struct::new())?));
    Ok((c, steps))
}

pub fn network_info(xuid: u64) -> Struct {
    // XNADDR: ina 10.66.0.1, inaOnline 10.66.0.1, port, MAC, ... (36 bytes)
    let mut xnaddr = vec![10, 66, 0, 1, 10, 66, 0, 1, 0x0C, 0x02];
    xnaddr.resize(36, 0);
    Struct::new()
        .with("ADDR", union(0, Struct::new().with("XDDR", Value::Blob(xnaddr)).with("XUID", xuid)))
        .with("NLMP", str_int_map(&[("this", 30)]))
        .with("NQOS", Struct::new())
}

/// A Versus (mode 1) quick match search as test_versus_afk.cs makes it.
pub fn versus_search(roster: &str) -> Struct {
    search("1", roster)
}

/// A two-player search of `mode`.
pub fn search(mode: &str, roster: &str) -> Struct {
    Struct::new()
        .with("CRIT", Struct::new()
            .with("RLST", structs(vec![
                Struct::new().with("NAME", "OSDK_gameMode").with("THLD", "").with("VALU", strings(&[mode])),
                Struct::new().with("NAME", "OSDK_rosterVersion").with("THLD", "").with("VALU", strings(&[roster])),
            ]))
            .with("SIZE", Struct::new().with("PCAP", 2u16).with("PMIN", 2u16).with("THLD", "")))
        .with("GNAM", "").with("GSET", 2u32).with("GVER", proto::PROTOCOL).with("PMAX", 2u16).with("NTOP", 0u8)
}

/// A peer-hosted lobby session (createGame) of `mode` for `slots` players.
pub fn create_game(mode: &str, slots: u16) -> Struct {
    Struct::new()
        .with("ATTR", str_map(&[("OSDK_gameMode", mode), ("OSDK_rosterVersion", "harness")]))
        .with("CRIT", str_map(&[])).with("GNAM", "").with("HNET", structs(vec![])).with("MATR", str_map(&[]))
        .with("PCAP", ints(&[0, slots as i128])).with("PGID", "").with("PMAX", slots).with("SLOT", 0u8)
        .with("NTOP", 0u8).with("VOIP", 0u8).with("VSTR", proto::PROTOCOL)
}
