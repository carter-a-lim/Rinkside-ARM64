//! `zamboni-config.yml`, the file the C# server reads (`ZamboniConfig.cs`): the same PascalCase keys
//! and defaults. A dictionary or list key in the file replaces the default whole, as YamlDotNet does.
//! The parser takes the YAML the server's configs use (block maps and sequences, plain and quoted
//! scalars, comments, `{}` / `[]`) and refuses anything else with its line number.

use std::collections::BTreeMap;

#[derive(Debug, Clone)]
pub struct Provider {
    pub ip: String,
    pub ping_site_port: u16,
    pub zprotocol_port: u16,
}

#[derive(Debug, Clone)]
pub struct Config {
    pub core_server_ip: String,
    pub core_server_port: u16,
    pub listen_ip: String,
    pub log_level: String,
    pub database_connection_string: String,
    pub host_redirector_instance: bool,
    pub api_server_identifier: String,
    pub api_server_port: String,
    pub cert_path: String,
    pub cert_password: String,
    pub target_protocol: String,
    pub start_local_game_server_provider: bool,
    pub core_server_zprotocol_port: u16,
    pub provider_link: String,
    pub node_link_port: u16,
    pub node_keys_file: String,
    pub slot: String,
    pub drain_file: String,
    pub drain_max_minutes: i32,
    pub redirector_only: bool,
    pub redirect_target_file: String,
    pub game_server_providers: Vec<(String, Provider)>,
    pub config: BTreeMap<String, String>,
    pub zamboni_topology: String,
    pub versus_on_game_server: bool,
    pub peer_when_faster: bool,
    pub peer_far_ms: i32,
    /// Peer hosted only when both players are known to be outside North America (state/regions.rs).
    pub peer_only_outside_north_america: bool,
    /// A table in place of the built-in one (data/ip-regions.txt); empty: the built-in one.
    pub ip_regions_file: String,
    /// Rigs and checks: every player's ping to this server (-1: measured).
    pub test_ping_ms: i32,
    pub telemetry: bool,
    pub match_server_url: String,
    pub match_server_key: String,
    pub result_retries: bool,
    pub result_queue_path: String,
    pub game_report_trust: String,
    pub require_verified_players: bool,
    pub reject_reserved_names: bool,
    pub observer_key: String,
    pub max_observers_per_game: i32,
    pub observer_alias_slot: bool,
    pub enforce_game_manager_roles: bool,
    pub refuse_in_game_joins: bool,
    /// Joining an EASHL match in progress by taking an open position, in at the next faceoff
    /// (state/midmatch.rs). Off: such a match can only be watched.
    pub mid_match_joins: bool,
    pub roll_back_failed_joins: bool,
    pub news_title: String,
    pub news_text: String,
    /// The release whose notes go under NewsText (state/patch_notes.rs); empty: none.
    pub patch_notes_url: String,
    pub hut_news_text: String,
    pub hut_sandbox_credits: i32,
    pub hut_minimum_credits: i32,
    pub hut_starting_credits: i32,
    /// EashlLevelSince: only team games from this UTC date (or date and time) on give player-level XP
    /// (eashl_stats::level), so everyone starts at level 1.
    pub eashl_level_since: String,
    pub ticker_messages: Vec<String>,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            core_server_ip: "auto".into(),
            core_server_port: 16767,
            listen_ip: "0.0.0.0".into(),
            log_level: "Debug".into(),
            database_connection_string: "Host=localhost;Port=5432;Username=postgres;Password=password;Database=zamboni".into(),
            host_redirector_instance: true,
            api_server_identifier: "nhl14".into(),
            api_server_port: "8082".into(),
            cert_path: "gosredirector_mod.pfx".into(),
            cert_password: "123456".into(),
            target_protocol: "NHL16_1.00".into(),
            start_local_game_server_provider: false,
            core_server_zprotocol_port: 3939,
            provider_link: "ZProtocol".into(),
            node_link_port: 3940,
            node_keys_file: "node-keys.txt".into(),
            slot: String::new(),
            drain_file: String::new(),
            drain_max_minutes: 180,
            redirector_only: false,
            redirect_target_file: String::new(),
            game_server_providers: vec![("this".into(), Provider { ip: "auto".into(), ping_site_port: 17502, zprotocol_port: 3737 })],
            config: BTreeMap::from([("OSDK_MAX_PER_OTP_SIDE".to_string(), "6".to_string())]),
            zamboni_topology: "PeerHosted".into(),
            versus_on_game_server: true,
            peer_when_faster: true,
            peer_far_ms: 60,
            peer_only_outside_north_america: true,
            ip_regions_file: String::new(),
            test_ping_ms: -1,
            telemetry: true,
            match_server_url: String::new(),
            match_server_key: String::new(),
            result_retries: true,
            result_queue_path: "result-queue".into(),
            game_report_trust: "Log".into(),
            require_verified_players: false,
            reject_reserved_names: true,
            observer_key: String::new(),
            max_observers_per_game: 50,
            observer_alias_slot: false,
            enforce_game_manager_roles: false,
            refuse_in_game_joins: false,
            mid_match_joins: false,
            roll_back_failed_joins: true,
            news_title: "RinkSide".into(),
            news_text: "Welcome! Ranked Quick Match pairs you with players who have the same rosters.".into(),
            patch_notes_url: "https://api.github.com/repos/rinkside15/Rinkside/releases/latest".into(),
            hut_news_text: "Ultimate Team with this season's players: earn coins in games, open packs and climb the Online Seasons divisions.".into(),
            hut_sandbox_credits: 0,
            hut_minimum_credits: 0,
            hut_starting_credits: 1000, // ZamboniUltimateTeam's: a player's first club
            eashl_level_since: "2026-12-13".into(),
            ticker_messages: vec![
                "Join the RinkSide Discord: zamboni.gg/discord".into(),
                "Stats and leaderboard: zamboni.gg/rinkside".into(),
            ],
        }
    }
}

#[derive(Debug, Clone)]
pub enum Node {
    Scalar(String),
    Map(Vec<(String, Node)>),
    List(Vec<Node>),
}

impl Node {
    fn text(&self) -> Result<String, String> {
        match self {
            Node::Scalar(s) => Ok(s.clone()),
            _ => Err("a value, not a block".into()),
        }
    }
}

fn parse_bool(s: &str) -> Result<bool, String> {
    match s.to_ascii_lowercase().as_str() {
        "true" => Ok(true),
        "false" => Ok(false),
        _ => Err(format!("{s:?} is not true or false")),
    }
}

fn num<T: std::str::FromStr>(s: &str) -> Result<T, String> {
    s.trim().parse().map_err(|_| format!("{s:?} is not a number in range"))
}

impl Config {
    pub fn from_yaml(text: &str) -> Result<(Config, Vec<String>), String> {
        let mut c = Config::default();
        let mut unknown = Vec::new();
        let Node::Map(entries) = parse(text)? else { return Ok((c, unknown)) };
        for (k, v) in entries {
            let r: Result<(), String> = (|| {
                // Strings: a null (empty) value leaves "" as C#'s null checks treat it.
                let s = || v.text();
                match k.as_str() {
                    "CoreServerIp" => c.core_server_ip = s()?,
                    "CoreServerPort" => c.core_server_port = num(&s()?)?,
                    "ListenIp" => c.listen_ip = s()?,
                    "LogLevel" => c.log_level = s()?,
                    "DatabaseConnectionString" => c.database_connection_string = s()?,
                    "HostRedirectorInstance" => c.host_redirector_instance = parse_bool(&s()?)?,
                    "ApiServerIdentifier" => c.api_server_identifier = s()?,
                    "ApiServerPort" => c.api_server_port = s()?,
                    "CertPath" => c.cert_path = s()?,
                    "CertPassword" => c.cert_password = s()?,
                    "TargetProtocol" => c.target_protocol = s()?,
                    "StartLocalGameServerProvider" => c.start_local_game_server_provider = parse_bool(&s()?)?,
                    "CoreServerZProtocolPort" => c.core_server_zprotocol_port = num(&s()?)?,
                    "ProviderLink" => c.provider_link = s()?,
                    "NodeLinkPort" => c.node_link_port = num(&s()?)?,
                    "NodeKeysFile" => c.node_keys_file = s()?,
                    "Slot" => c.slot = s()?,
                    "DrainFile" => c.drain_file = s()?,
                    "DrainMaxMinutes" => c.drain_max_minutes = num(&s()?)?,
                    "RedirectorOnly" => c.redirector_only = parse_bool(&s()?)?,
                    "RedirectTargetFile" => c.redirect_target_file = s()?,
                    "GameServerProviders" => c.game_server_providers = providers(&v)?,
                    "Config" => c.config = string_map(&v)?.into_iter().collect(),
                    "ZamboniTopology" => c.zamboni_topology = s()?,
                    "VersusOnGameServer" => c.versus_on_game_server = parse_bool(&s()?)?,
                    "PeerWhenFaster" => c.peer_when_faster = parse_bool(&s()?)?,
                    "PeerFarMs" => c.peer_far_ms = num(&s()?)?,
                    "PeerOnlyOutsideNorthAmerica" => c.peer_only_outside_north_america = parse_bool(&s()?)?,
                    "IpRegionsFile" => c.ip_regions_file = s()?,
                    "TestPingMs" => c.test_ping_ms = num(&s()?)?,
                    "Telemetry" => c.telemetry = parse_bool(&s()?)?,
                    "MatchServerUrl" => c.match_server_url = s()?,
                    "MatchServerKey" => c.match_server_key = s()?,
                    "ResultRetries" => c.result_retries = parse_bool(&s()?)?,
                    "ResultQueuePath" => c.result_queue_path = s()?,
                    "GameReportTrust" => c.game_report_trust = s()?,
                    "RequireVerifiedPlayers" => c.require_verified_players = parse_bool(&s()?)?,
                    "RejectReservedNames" => c.reject_reserved_names = parse_bool(&s()?)?,
                    "ObserverKey" => c.observer_key = s()?,
                    "MaxObserversPerGame" => c.max_observers_per_game = num(&s()?)?,
                    "ObserverAliasSlot" => c.observer_alias_slot = parse_bool(&s()?)?,
                    "EnforceGameManagerRoles" => c.enforce_game_manager_roles = parse_bool(&s()?)?,
                    "RefuseInGameJoins" => c.refuse_in_game_joins = parse_bool(&s()?)?,
                    "MidMatchJoins" => c.mid_match_joins = parse_bool(&s()?)?,
                    "RollBackFailedJoins" => c.roll_back_failed_joins = parse_bool(&s()?)?,
                    "NewsTitle" => c.news_title = s()?,
                    "NewsText" => c.news_text = s()?,
                    "PatchNotesUrl" => c.patch_notes_url = s()?,
                    "HutNewsText" => c.hut_news_text = s()?,
                    "HutSandboxCredits" => c.hut_sandbox_credits = num(&s()?)?,
                    "HutMinimumCredits" => c.hut_minimum_credits = num(&s()?)?,
                    "HutStartingCredits" => c.hut_starting_credits = num(&s()?)?,
                    "EashlLevelSince" => c.eashl_level_since = s()?,
                    // Unused since games pay their Game Awards total; still read, so a file naming them loads.
                    "HutWinCredits" | "HutDrawCredits" | "HutLossCredits" => _ = num::<i32>(&s()?)?,
                    "TickerMessages" => c.ticker_messages = list(&v)?,
                    _ => unknown.push(k.clone()),
                }
                Ok(())
            })();
            r.map_err(|e| format!("{k}: {e}"))?;
        }
        if !matches!(c.provider_link.as_str(), "ZProtocol" | "NodeLink") {
            return Err(format!("ProviderLink: {:?} is not ZProtocol or NodeLink", c.provider_link));
        }
        Ok((c, unknown))
    }
}

/// `game-server-provider-config.yml` (ZamboniGameServerProvider's GameServerProviderConfig), read
/// when StartLocalGameServerProvider runs the provider in this process. `RelayCommand` is the Rust
/// port's own key: the relay a dedicated game runs (default: rinkside-relay beside this binary;
/// C# runs ZamboniDedicated in its process).
#[derive(Debug, Clone)]
pub struct LocalProvider {
    pub matchmaking_servers: Vec<String>,
    pub public_ip: String,
    pub zprotocol_port: u16,
    pub port_range_start: u16,
    pub port_range_end: u16,
    pub relay_command: String,
    /// `RelayHosts`: relay processes that share the dedicated games; 0: one for each game. Not set: one for each
    /// CPU on Linux (where many in one cost a quarter of the CPU), 0 elsewhere.
    pub relay_hosts: Option<usize>,
    /// Where its port alerts go when Blaze's own telemetry is off.
    pub match_server_url: String,
    pub match_server_key: String,
}

impl LocalProvider {
    pub fn relay_hosts(&self) -> usize {
        let cpus = || std::thread::available_parallelism().map_or(1, |n| n.get());
        self.relay_hosts.unwrap_or_else(|| if cfg!(target_os = "linux") { cpus() } else { 0 })
    }

    pub fn from_yaml(text: &str) -> Result<(LocalProvider, Vec<String>), String> {
        let mut p = LocalProvider {
            matchmaking_servers: vec!["127.0.0.1".into()],
            public_ip: "auto".into(),
            zprotocol_port: 3737,
            port_range_start: 17600,
            port_range_end: 17700,
            relay_command: String::new(),
            relay_hosts: None,
            match_server_url: String::new(),
            match_server_key: String::new(),
        };
        let mut unknown = Vec::new();
        let Node::Map(entries) = parse(text)? else { return Ok((p, unknown)) };
        for (k, v) in entries {
            let r: Result<(), String> = (|| {
                let s = || v.text();
                match k.as_str() {
                    "MatchmakingServers" => p.matchmaking_servers = list(&v)?,
                    "PublicIp" => p.public_ip = s()?,
                    "ZProtocolPort" => p.zprotocol_port = num(&s()?)?,
                    "PortRangeStart" => p.port_range_start = num(&s()?)?,
                    "PortRangeEnd" => p.port_range_end = num(&s()?)?,
                    "RelayCommand" => p.relay_command = s()?,
                    "RelayHosts" => p.relay_hosts = Some(num(&s()?)?),
                    "MatchServerUrl" => p.match_server_url = s()?,
                    "MatchServerKey" => p.match_server_key = s()?,
                    _ => unknown.push(k.clone()),
                }
                Ok(())
            })();
            r.map_err(|e| format!("{k}: {e}"))?;
        }
        Ok((p, unknown))
    }
}

fn string_map(v: &Node) -> Result<Vec<(String, String)>, String> {
    match v {
        Node::Map(m) => m.iter().map(|(k, v)| Ok((k.clone(), v.text()?))).collect(),
        Node::Scalar(s) if s.is_empty() => Ok(Vec::new()),
        _ => Err("not a map".into()),
    }
}

fn list(v: &Node) -> Result<Vec<String>, String> {
    match v {
        Node::List(l) => l.iter().map(Node::text).collect(),
        Node::Scalar(s) if s.is_empty() => Ok(Vec::new()),
        _ => Err("not a list".into()),
    }
}

fn providers(v: &Node) -> Result<Vec<(String, Provider)>, String> {
    let Node::Map(m) = v else {
        return if matches!(v, Node::Scalar(s) if s.is_empty()) { Ok(Vec::new()) } else { Err("not a map".into()) };
    };
    let mut out = Vec::new();
    for (name, p) in m {
        // GameServerProviderConfig's own defaults.
        let mut g = Provider { ip: String::new(), ping_site_port: 17502, zprotocol_port: 3737 };
        for (k, x) in string_map(p)? {
            match k.as_str() {
                "Ip" => g.ip = x,
                "PingSitePort" => g.ping_site_port = num(&x)?,
                "ZProtocolPort" => g.zprotocol_port = num(&x)?,
                _ => return Err(format!("{name}: unknown key {k}")),
            }
        }
        out.push((name.clone(), g));
    }
    // A SortedDictionary on the C# side wherever it is read (preAuth's ping sites).
    out.sort_by(|a, b| a.0.cmp(&b.0));
    Ok(out)
}

// ---- the YAML subset ----

struct Line<'a> {
    no: usize,
    indent: usize,
    text: &'a str,
}

/// Removes a comment: `#` at the start or after a space, outside quotes.
fn strip_comment(s: &str) -> &str {
    let (mut sq, mut dq) = (false, false);
    let b = s.as_bytes();
    for (i, &c) in b.iter().enumerate() {
        match c {
            b'\'' if !dq => sq = !sq,
            b'"' if !sq => dq = !dq,
            b'#' if !sq && !dq && (i == 0 || b[i - 1] == b' ' || b[i - 1] == b'\t') => return &s[..i],
            _ => {}
        }
    }
    s
}

/// A flow list's items: a comma outside quotes ends one.
fn flow_items(s: &str) -> Vec<&str> {
    let (mut sq, mut dq, mut start, mut out) = (false, false, 0, Vec::new());
    for (i, c) in s.char_indices() {
        match c {
            '\'' if !dq => sq = !sq,
            '"' if !sq => dq = !dq,
            ',' if !sq && !dq => {
                out.push(s[start..i].trim());
                start = i + 1;
            }
            _ => {}
        }
    }
    out.push(s[start..].trim());
    out.retain(|p| !p.is_empty());
    out
}

fn scalar(raw: &str, no: usize) -> Result<Node, String> {
    let s = raw.trim();
    if s == "{}" {
        return Ok(Node::Map(Vec::new()));
    }
    if s == "[]" {
        return Ok(Node::List(Vec::new()));
    }
    if let Some(inner) = s.strip_prefix('\'') {
        let inner = inner.strip_suffix('\'').ok_or(format!("line {no}: unclosed quote"))?;
        return Ok(Node::Scalar(inner.replace("''", "'")));
    }
    if let Some(inner) = s.strip_prefix('"') {
        let inner = inner.strip_suffix('"').ok_or(format!("line {no}: unclosed quote"))?;
        let mut out = String::new();
        let mut it = inner.chars();
        while let Some(c) = it.next() {
            if c != '\\' {
                out.push(c);
                continue;
            }
            match it.next() {
                Some('n') => out.push('\n'),
                Some('t') => out.push('\t'),
                Some('\\') => out.push('\\'),
                Some('"') => out.push('"'),
                Some('/') => out.push('/'),
                Some('u') => {
                    let hex: String = it.by_ref().take(4).collect();
                    out.push(u32::from_str_radix(&hex, 16).ok().and_then(char::from_u32).ok_or(format!("line {no}: bad \\u escape"))?);
                }
                other => return Err(format!("line {no}: unsupported escape \\{}", other.unwrap_or(' '))),
            }
        }
        return Ok(Node::Scalar(out));
    }
    // A one-level flow map of plain values (hut-config.yml's `Goals: { Rate: 50, Cap: 10 }`).
    if let Some(inner) = s.strip_prefix('{').and_then(|r| r.strip_suffix('}')) {
        if !inner.contains(['{', '[', '"', '\'']) {
            return inner.split(',').map(str::trim).filter(|p| !p.is_empty()).map(|p| match p.split_once(':') {
                Some((k, v)) => Ok((k.trim().to_string(), scalar(v, no)?)),
                None => Err(format!("line {no}: expected 'key: value' in {s}")),
            }).collect::<Result<_, _>>().map(Node::Map);
        }
    }
    // A one-level flow list of values (`MatchmakingServers: ['127.0.0.1']`, as online_test.ps1 writes
    // it; YamlDotNet takes either form, so an operator's file may have it).
    if let Some(inner) = s.strip_prefix('[').and_then(|r| r.strip_suffix(']')) {
        if !inner.contains(['{', '[']) {
            return flow_items(inner).into_iter().map(|p| scalar(p, no)).collect::<Result<_, _>>().map(Node::List);
        }
    }
    if s.starts_with(['{', '[', '&', '*', '!', '|', '>']) {
        return Err(format!("line {no}: unsupported YAML ({s})"));
    }
    Ok(Node::Scalar(if s == "~" || s == "null" { String::new() } else { s.to_string() }))
}

/// `- Key: value` (a list of maps, the HUT files): an item line and the map's first line under it.
/// Only a plain key splits, so a list of sentences with a colon in them stays a list of strings.
fn split_item<'a>(l: Line<'a>, out: &mut Vec<Line<'a>>) {
    if let Some(rest) = l.text.strip_prefix("- ") {
        let rest_trim = rest.trim_start();
        let key_end = rest_trim.find(':').unwrap_or(0);
        let key = &rest_trim[..key_end];
        let after = &rest_trim[key_end..];
        if !key.is_empty() && key.bytes().all(|b| b.is_ascii_alphanumeric() || b == b'_') && (after == ":" || after.starts_with(": ")) {
            let inner = l.indent + l.text.len() - rest_trim.len();
            out.push(Line { no: l.no, indent: l.indent, text: "-" });
            split_item(Line { no: l.no, indent: inner, text: rest_trim }, out);
            return;
        }
    }
    out.push(l);
}

pub fn parse(text: &str) -> Result<Node, String> {
    let mut lines: Vec<Line> = Vec::new();
    for (i, l) in text.lines().enumerate() {
        let l = strip_comment(l.trim_start_matches('\u{feff}')).trim_end();
        let t = l.trim_start();
        if !t.is_empty() && t != "---" {
            split_item(Line { no: i + 1, indent: l.len() - t.len(), text: t }, &mut lines);
        }
    }
    let mut pos = 0;
    if lines.is_empty() {
        return Ok(Node::Map(Vec::new()));
    }
    let node = block(&lines, &mut pos, lines[0].indent)?;
    if pos < lines.len() {
        return Err(format!("line {}: unexpected indentation", lines[pos].no));
    }
    Ok(node)
}

fn block(lines: &[Line], pos: &mut usize, indent: usize) -> Result<Node, String> {
    if lines[*pos].text.starts_with("- ") || lines[*pos].text == "-" {
        let mut items = Vec::new();
        while *pos < lines.len() && lines[*pos].indent == indent && (lines[*pos].text.starts_with("- ") || lines[*pos].text == "-") {
            let l = &lines[*pos];
            *pos += 1;
            if l.text == "-" && *pos < lines.len() && lines[*pos].indent > indent {
                let child = lines[*pos].indent;
                items.push(block(lines, pos, child)?);
            } else {
                items.push(scalar(l.text[1..].trim(), l.no)?);
            }
        }
        return Ok(Node::List(items));
    }
    let mut entries = Vec::new();
    while *pos < lines.len() && lines[*pos].indent == indent {
        let l = &lines[*pos];
        if l.text.starts_with('-') {
            break;
        }
        let colon = l.text.find(": ").or_else(|| l.text.ends_with(':').then(|| l.text.len() - 1))
            .ok_or(format!("line {}: expected 'key: value'", l.no))?;
        let key = match scalar(&l.text[..colon], l.no)? {
            Node::Scalar(k) => k,
            _ => return Err(format!("line {}: bad key", l.no)),
        };
        let rest = l.text[colon + 1..].trim();
        *pos += 1;
        let value = if !rest.is_empty() {
            scalar(rest, l.no)?
        } else if *pos < lines.len() && (lines[*pos].indent > indent
            || (lines[*pos].indent == indent && lines[*pos].text.starts_with('-'))) {
            let child = lines[*pos].indent;
            block(lines, pos, child)?
        } else {
            Node::Scalar(String::new())
        };
        entries.push((key, value));
    }
    Ok(Node::Map(entries))
}
