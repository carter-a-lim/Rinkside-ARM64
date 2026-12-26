//! The launcher's settings and session, in `<config dir>/launcher.json`. Same
//! file and keys as the old C++ launcher (tools/launcher/config.h, removed); keys it doesn't
//! know are kept.

use serde_json::{json, Map, Value};
use std::path::PathBuf;

use crate::paths;

/// The server the launcher and the game connect to (the game also reaches the
/// Blaze server and the tunnel at its host name).
pub const DEFAULT_SERVER: &str = "https://play.zamboni.gg";
/// The default server's old name, on DuckDNS: the same machine. Many ISPs' and
/// routers' DNS block or time out on dynamic-DNS names (players had to switch their
/// PC to 1.1.1.1 or 8.8.8.8), so a saved one is moved to DEFAULT_SERVER on load.
/// The server keeps answering on it for launchers that haven't updated.
pub const OLD_DEFAULT_SERVER: &str = "https://nhllegacy.duckdns.org";

/// `url`, or DEFAULT_SERVER when it is the default server's old name.
fn current_name(url: String) -> String {
    if url.trim_end_matches('/').eq_ignore_ascii_case(OLD_DEFAULT_SERVER) { DEFAULT_SERVER.to_string() } else { url }
}
/// The website players visit (stats, leaderboard): it forwards to DEFAULT_SERVER.
pub const WEBSITE: &str = "https://zamboni.gg/rinkside";

/// How the default server is shown to players: its zamboni.gg address. The
/// launcher and the game still connect to DEFAULT_SERVER itself: zamboni.gg
/// only forwards the website (big downloads time out there after 60 s, and the
/// game's Blaze server and tunnel ports aren't forwarded at all).
pub fn shown_server(url: &str) -> String {
    if url.trim_end_matches('/') == DEFAULT_SERVER { WEBSITE.to_string() } else { url.to_string() }
}

/// The host name to show for an address on a server (zamboni.gg for the default server's).
pub fn shown_host(url: &str) -> String {
    let host = host_of(url);
    if host == host_of(DEFAULT_SERVER) { host_of(WEBSITE) } else { host }
}

#[derive(Clone, Debug)]
pub struct Config {
    /// The RinkSide community server.
    pub server: String,
    /// While on the staging server (devs only): the server to go back to. "" otherwise.
    pub main_server: String,
    /// While on the staging server: the main server's session, signed in again on the way back.
    pub main_token: String,
    /// The session; empty = signed out.
    pub token: String,
    pub username: String,
    /// The name the account signed up with, which the game's XUID is built
    /// from (saves, clubs): it stays when the username changes. "" = the username.
    pub id_name: String,
    /// The folder holding nhllegacy.exe.
    pub install_dir: String,
    pub last_iso: String,
    /// "Play offline (no account)": skip sign-in until asked.
    pub offline: bool,
    /// The game's own 2014-15 rosters and pictures, offline only: online
    /// everyone plays with the server's rosters.
    pub classic_rosters: bool,
    /// With `classic_rosters`: the mod (`mods::ModInfo::id`) whose rosters are
    /// used instead of the game's own; "" for the game's own.
    pub roster_mod: String,
    /// The mods in the library, in load order (the last wins a file), and
    /// whether each is switched on. Mods not listed yet are added at the end, off.
    pub mods: Vec<(String, bool)>,
    /// EA's Sound eXchange (sx.exe), which converts .wav songs for the Music page; "" until picked.
    pub sx_path: String,
    /// Install the server's release on start (off: a local build stays).
    pub auto_update: bool,
    /// Linux: how the game starts. "auto", or the path of a Proton `proton`
    /// script or a `wine` program.
    pub runner: String,
    /// Linux: a folder to look for Protons in besides Steam's: one Proton
    /// (holds a `proton` script) or a folder of them. "" for none.
    pub proton_dir: String,
    /// The launcher's look: "light", "dark" or "system".
    pub theme: String,
    /// The face-button remap the launcher last wrote for a Switch-style pad (Settings >
    /// Controller, pad_remap in the game's ini); "" when pad_remap is the player's own.
    pub pad_remap_auto: String,
    /// Settings this version doesn't know, written back unchanged.
    extra: Map<String, Value>,
}

impl Default for Config {
    fn default() -> Self {
        Self {
            server: DEFAULT_SERVER.into(),
            main_server: String::new(),
            main_token: String::new(),
            token: String::new(),
            username: String::new(),
            id_name: String::new(),
            install_dir: String::new(),
            last_iso: String::new(),
            offline: false,
            classic_rosters: false,
            roster_mod: String::new(),
            mods: Vec::new(),
            sx_path: String::new(),
            #[cfg(feature = "network")]
            auto_update: crate::updater::SERVER_UPDATES,
            #[cfg(not(feature = "network"))]
            auto_update: false,
            runner: "auto".into(),
            proton_dir: String::new(),
            theme: "light".into(),
            pad_remap_auto: String::new(),
            extra: Map::new(),
        }
    }
}

impl Config {
    pub fn file() -> PathBuf {
        paths::config_dir().join("launcher.json")
    }

    /// Whether a settings file exists yet (first run otherwise).
    pub fn exists() -> bool {
        Self::file().exists()
    }

    pub fn load() -> Self {
        let mut cfg = Self::default();
        let Ok(text) = std::fs::read_to_string(Self::file()) else {
            return cfg;
        };
        // Notepad and Windows PowerShell save UTF-8 with a byte-order mark.
        let text = text.strip_prefix('\u{feff}').unwrap_or(&text);
        let Ok(Value::Object(mut map)) = serde_json::from_str::<Value>(text) else {
            return cfg;
        };
        let mut take_str = |key: &str, into: &mut String| {
            if let Some(Value::String(s)) = map.remove(key) {
                *into = s;
            }
        };
        take_str("server", &mut cfg.server);
        take_str("main_server", &mut cfg.main_server);
        take_str("main_token", &mut cfg.main_token);
        take_str("token", &mut cfg.token);
        take_str("username", &mut cfg.username);
        take_str("id_name", &mut cfg.id_name);
        take_str("install_dir", &mut cfg.install_dir);
        take_str("last_iso", &mut cfg.last_iso);
        take_str("runner", &mut cfg.runner);
        take_str("proton_dir", &mut cfg.proton_dir);
        take_str("theme", &mut cfg.theme);
        take_str("pad_remap_auto", &mut cfg.pad_remap_auto);
        take_str("roster_mod", &mut cfg.roster_mod);
        take_str("sx_path", &mut cfg.sx_path);
        if let Some(Value::Array(list)) = map.remove("mods") {
            cfg.mods = list
                .iter()
                .filter_map(|m| Some((m.get("id")?.as_str()?.to_string(), m.get("on")?.as_bool()?)))
                .collect();
        }
        let mut take_bool = |key: &str, into: &mut bool| {
            if let Some(Value::Bool(b)) = map.remove(key) {
                *into = b;
            }
        };
        take_bool("offline", &mut cfg.offline);
        take_bool("auto_update", &mut cfg.auto_update);
        take_bool("classic_rosters", &mut cfg.classic_rosters);
        // The server's photos, logos and jerseys are on for everyone now; the
        // old off switch (latest_art) and 0.13.2's jerseys_2627 are dropped.
        map.remove("latest_art");
        map.remove("jerseys_2627");
        // The default server's DuckDNS name -> its zamboni.gg one (same server, same sessions).
        cfg.server = current_name(std::mem::take(&mut cfg.server));
        cfg.main_server = current_name(std::mem::take(&mut cfg.main_server));
        // Older switches for the rosters, which are now always the server's.
        map.remove("latest_packs");
        map.remove("auto_rosters");
        if !matches!(cfg.theme.as_str(), "light" | "dark" | "system") {
            cfg.theme = "light".into();
        }
        if cfg.runner.is_empty() {
            cfg.runner = "auto".into();
        }
        cfg.extra = map;
        cfg
    }

    pub fn save(&self) {
        let mut map = self.extra.clone();
        let fields = json!({
            "server": self.server,
            "main_server": self.main_server,
            "main_token": self.main_token,
            "token": self.token,
            "username": self.username,
            "id_name": self.id_name,
            "install_dir": self.install_dir,
            "last_iso": self.last_iso,
            "offline": self.offline,
            "classic_rosters": self.classic_rosters,
            "roster_mod": self.roster_mod,
            "sx_path": self.sx_path,
            "mods": self.mods.iter().map(|(id, on)| json!({"id": id, "on": on})).collect::<Vec<_>>(),
            "auto_update": self.auto_update,
            "runner": self.runner,
            "proton_dir": self.proton_dir,
            "theme": self.theme,
            "pad_remap_auto": self.pad_remap_auto,
        });
        if let Value::Object(f) = fields {
            map.extend(f);
        }
        if let Ok(text) = serde_json::to_string_pretty(&Value::Object(map)) {
            let _ = write_private(&Self::file(), text.as_bytes());
        }
    }

    /// To the staging server at `url`, signed in there with `token`; this server and its
    /// session are kept to go back to. False when already on staging.
    pub fn switch_to_staging(&mut self, url: &str, token: &str) -> bool {
        if !self.main_server.is_empty() || url.is_empty() || token.is_empty() {
            return false;
        }
        self.main_server = std::mem::replace(&mut self.server, url.to_string());
        self.main_token = std::mem::replace(&mut self.token, token.to_string());
        true
    }

    /// Back to the main server, signed in with its kept session. False when not on staging.
    pub fn switch_to_main(&mut self) -> bool {
        if self.main_server.is_empty() {
            return false;
        }
        self.server = std::mem::take(&mut self.main_server);
        self.token = std::mem::take(&mut self.main_token);
        true
    }

    /// Whether to keep the server's player photos, team logos and 2026-27
    /// jerseys (packs::ART_OPTIONS "jerseys2627") installed: always, except
    /// with the game's own 2014-15 rosters (offline only).
    pub fn wants_art(&self) -> bool {
        !self.classic_rosters
    }

    /// The picture options to install (packs::ART_OPTIONS).
    pub fn art_options(&self) -> Vec<&'static str> {
        if self.wants_art() { vec!["jerseys2627"] } else { Vec::new() }
    }

    /// The name the game's XUID is built from: the sign-up name, else the username.
    pub fn id_name(&self) -> &str {
        if self.id_name.is_empty() { &self.username } else { &self.id_name }
    }

    /// The per-account save folder, so every account on this PC keeps its own
    /// progress (created if missing). Named after the sign-up name, so it stays
    /// the same when the username changes.
    pub fn save_dir(&self) -> PathBuf {
        let user = if self.id_name().is_empty() { "local" } else { self.id_name() };
        let dir = paths::config_dir().join("saves").join(user);
        let _ = std::fs::create_dir_all(&dir);
        dir
    }

    /// The installed game program, if there is an install.
    pub fn game_path(&self) -> PathBuf {
        PathBuf::from(&self.install_dir).join(paths::GAME_EXE)
    }

    pub fn installed(&self) -> bool {
        paths::complete_install(std::path::Path::new(&self.install_dir))
    }

    /// The server's host name (the match server and the game's Blaze server
    /// run on the same machine).
    pub fn server_host(&self) -> String {
        host_of(&self.server)
    }
}

/// Writes a file only its owner can read: the settings hold the session
/// token. On Windows the per-user AppData folder already keeps it private.
/// Written beside it and renamed over it, so a crash or a full disk mid-write
/// leaves the old settings, not an empty file that load() would reset.
fn write_private(path: &std::path::Path, bytes: &[u8]) -> std::io::Result<()> {
    let mut tmp = path.as_os_str().to_owned();
    tmp.push(".tmp");
    let tmp = PathBuf::from(tmp);
    #[cfg(unix)]
    {
        use std::io::Write;
        use std::os::unix::fs::OpenOptionsExt;
        // A leftover could be readable by others: the mode applies only to a new file.
        let _ = std::fs::remove_file(&tmp);
        let mut f = std::fs::OpenOptions::new().write(true).create_new(true).mode(0o600).open(&tmp)?;
        f.write_all(bytes)?;
        f.sync_all()?;
    }
    #[cfg(not(unix))]
    {
        use std::io::Write;
        let mut f = std::fs::File::create(&tmp)?;
        f.write_all(bytes)?;
        f.sync_all()?;
    }
    std::fs::rename(&tmp, path)
}

/// "https://host:port/path" -> "host".
pub fn host_of(url: &str) -> String {
    let rest = url.split_once("://").map(|(_, r)| r).unwrap_or(url);
    let authority = rest.split('/').next().unwrap_or("");
    let authority = authority.rsplit_once('@').map(|(_, h)| h).unwrap_or(authority);
    if let Some(stripped) = authority.strip_prefix('[') {
        return stripped.split(']').next().unwrap_or("").to_string();
    }
    authority.split(':').next().unwrap_or("").to_string()
}

#[cfg(test)]
mod tests {
    use super::Config;

    fn on_main() -> Config {
        Config { server: "https://main.example".into(), token: "main-tok".into(), ..Config::default() }
    }

    fn state(cfg: &Config) -> [&str; 4] {
        [&cfg.server, &cfg.token, &cfg.main_server, &cfg.main_token]
    }

    #[test]
    fn switching_to_staging_keeps_the_main_session() {
        let mut cfg = on_main();
        assert!(!cfg.switch_to_staging("", "staging-tok"));
        assert!(!cfg.switch_to_staging("https://staging.example", ""));
        assert!(cfg.switch_to_staging("https://staging.example", "staging-tok"));
        assert_eq!(state(&cfg), ["https://staging.example", "staging-tok", "https://main.example", "main-tok"]);
        assert!(!cfg.switch_to_staging("https://other.example", "other-tok"), "already on staging");
        assert_eq!(state(&cfg), ["https://staging.example", "staging-tok", "https://main.example", "main-tok"]);
    }

    #[test]
    fn switching_back_restores_the_main_session() {
        let mut cfg = on_main();
        assert!(!cfg.switch_to_main(), "not on staging");
        assert_eq!(state(&cfg), ["https://main.example", "main-tok", "", ""]);
        cfg.switch_to_staging("https://staging.example", "staging-tok");
        assert!(cfg.switch_to_main());
        assert_eq!(state(&cfg), ["https://main.example", "main-tok", "", ""]);
    }
}
