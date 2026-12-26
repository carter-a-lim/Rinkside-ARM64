//! Node configuration (documentation/servers/orchestrator-design.md section 6).

use serde::Deserialize;
use std::collections::BTreeMap;
use std::net::IpAddr;
use std::path::PathBuf;

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Config {
    pub public_host: String,
    #[serde(default)]
    pub control: Control,
    #[serde(default = "port_range_start")]
    pub port_range_start: u16,
    #[serde(default = "port_range_end")]
    pub port_range_end: u16,
    pub relay: Relay,
    #[serde(default)]
    pub alert: Alert,
    /// Contract C (M2): set, the node dials Blaze and opens no control port.
    #[serde(default)]
    pub link: Option<Link>,
    /// Drain trigger: once this file exists the node takes no new instances, and exits (code 0,
    /// deleting the file) when the last one has ended and shipped its tick log.
    #[serde(default)]
    pub drain_file: Option<PathBuf>,
    /// Off-host tick logs (M2, needs `link`): each relay writes its tick log to `<dir>/<uuid>`
    /// and the node ships it to the match server.
    #[serde(default)]
    pub ticklog: Option<TickLog>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct TickLog {
    pub dir: PathBuf,
    /// The match server, `http://host:port`; chunks go to `<url>/api/ticklog/<uuid>`.
    pub url: String,
    /// Per match: unshipped bytes past this are dropped, oldest first, and counted.
    #[serde(default = "backlog_bytes")]
    pub backlog_bytes: u64,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Link {
    /// Blaze's NodeLinkPort, `host:port`.
    pub connect: String,
    pub node_id: String,
    /// 64 hex characters; Blaze's NodeKeysFile holds the same key under node_id.
    pub key_file: PathBuf,
    /// The ping site this node serves (Blaze places a game on its creator's best site).
    #[serde(default)]
    pub site: String,
}

#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Control {
    pub bind: IpAddr,
    pub port: u16,
    pub allow: Vec<IpAddr>,
}

#[derive(Debug, Deserialize)]
#[serde(deny_unknown_fields)]
pub struct Relay {
    /// Must be the relay itself, or a wrapper that execs it: the node reaps on stdout EOF,
    /// which a wrapper leaving a grandchild holding the pipe would never produce.
    pub command: String,
    #[serde(default)]
    pub args: Vec<String>,
    #[serde(default)]
    pub work_dir: Option<PathBuf>,
    #[serde(default)]
    pub env: BTreeMap<String, String>,
    #[serde(default = "ready_timeout_ms")]
    pub ready_timeout_ms: u64,
    /// Run the matches in this many relay processes (`rinkside-relay --host`), a match on the one with the
    /// fewest. 0: a process for each match.
    #[serde(default)]
    pub hosts: usize,
}

#[derive(Debug, Deserialize)]
#[serde(default, deny_unknown_fields)]
pub struct Alert {
    pub port_use_pct: u32,
    pub clear_pct: u32,
}

fn port_range_start() -> u16 {
    17600
}
fn port_range_end() -> u16 {
    17700
}
fn ready_timeout_ms() -> u64 {
    5000
}
fn backlog_bytes() -> u64 {
    8 << 20
}

impl Default for Control {
    fn default() -> Self {
        Control {
            bind: [127, 0, 0, 1].into(),
            port: 3737,
            allow: vec![[127, 0, 0, 1].into(), std::net::Ipv6Addr::LOCALHOST.into()],
        }
    }
}

impl Default for Alert {
    fn default() -> Self {
        Alert { port_use_pct: 80, clear_pct: 70 }
    }
}

/// Loopback, RFC 1918, 100.64/10 or fc00::/7: never a public interface (M1 has no auth).
pub fn private(ip: IpAddr) -> bool {
    match ip.to_canonical() {
        IpAddr::V4(v4) => {
            let o = v4.octets();
            v4.is_loopback() || v4.is_private() || (o[0] == 100 && (o[1] & 0xc0) == 64)
        }
        IpAddr::V6(v6) => v6.is_loopback() || v6.is_unique_local(),
    }
}

impl Config {
    pub fn load(text: &str) -> Result<Config, String> {
        let mut c: Config = serde_json::from_str(text).map_err(|e| e.to_string())?;
        // Host goes back to Blaze verbatim in GameInstanceInfo; keeping it to these
        // characters also keeps our JSON byte-identical to .NET's encoder.
        if c.public_host.is_empty()
            || !c.public_host.bytes().all(|b| b.is_ascii_alphanumeric() || b".:-".contains(&b))
        {
            return Err("public_host must be an IP address or host name".into());
        }
        if !private(c.control.bind) {
            return Err(format!("control.bind {} is not a loopback or private address", c.control.bind));
        }
        if c.port_range_start == 0 || c.port_range_start >= c.port_range_end {
            return Err("port_range_start must be 1 or more and below port_range_end".into());
        }
        if !(c.alert.clear_pct <= c.alert.port_use_pct && c.alert.port_use_pct <= 100) {
            return Err("alert needs clear_pct <= port_use_pct <= 100".into());
        }
        if c.relay.command.is_empty() || c.relay.ready_timeout_ms == 0 {
            return Err("relay.command and relay.ready_timeout_ms are required".into());
        }
        if let Some(l) = &c.link {
            let id_ok = |s: &str| s.bytes().all(|b| b.is_ascii_alphanumeric() || b"-_.".contains(&b));
            if l.node_id.is_empty() || !id_ok(&l.node_id) || !id_ok(&l.site) || l.connect.is_empty() {
                return Err("link needs connect, and node_id and site of letters, digits, '-', '_' or '.'".into());
            }
        }
        if let Some(t) = &c.ticklog {
            if c.link.is_none() || !(t.url.starts_with("http://") || t.url.starts_with("https://")) {
                return Err("ticklog needs link, and a url starting http:// or https://".into());
            }
            if t.backlog_bytes < crate::ship::CHUNK as u64 {
                return Err(format!("ticklog.backlog_bytes must be at least {}", crate::ship::CHUNK));
            }
        }
        for ip in &mut c.control.allow {
            *ip = ip.to_canonical();
        }
        Ok(c)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn control_bind_must_be_private() {
        for ip in ["127.0.0.1", "10.1.2.3", "172.16.0.1", "192.168.1.1", "100.64.0.1", "::1", "fd00::1"] {
            assert!(private(ip.parse().unwrap()), "{ip}");
        }
        for ip in ["0.0.0.0", "192.0.2.1", "100.128.0.1", "::", "2001:db8::1", "::ffff:192.0.2.1"] {
            assert!(!private(ip.parse().unwrap()), "{ip}");
        }
        let public = r#"{"public_host":"192.0.2.1","control":{"bind":"0.0.0.0"},"relay":{"command":"x"}}"#;
        assert!(Config::load(public).is_err());
        let typo = r#"{"public_host":"192.0.2.1","relay":{"command":"x"},"port_range":1}"#;
        assert!(Config::load(typo).is_err());
    }
}
