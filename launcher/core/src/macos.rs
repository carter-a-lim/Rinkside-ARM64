//! Launch the matching signed local game bundle. Let its Finder entry point
//! own Metal options, account isolation, chat and online roster validation.
use crate::{config::Config, game_settings::GameSettings, paths, updater};
use std::collections::BTreeMap;
use std::io::Write;
use std::path::PathBuf;
use std::process::{Child, Command, Stdio};
use std::sync::OnceLock;

// The same choices drive the launcher controls and the native game process.
// Window dimensions are in macOS points. Render size is independent.
pub const FPS_CAPS: [i32; 9] = [0, 30, 60, 90, 120, 144, 165, 240, -1];
pub const WINDOW_SIZES: [(i32, i32); 5] = [(640, 360), (800, 450), (960, 540), (1120, 630), (1280, 720)];
pub const EFFECTS: [&str; 4] = ["system", "bilinear", "metalfx", "off"];

// Keep the default game free of dependencies on the macOS 26 driver libraries.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Engine {
    Native,
    Metal4,
}

impl Engine {
    fn contents(self) -> PathBuf {
        let helpers = paths::exe_dir().join("../Helpers");
        let bundle = match self {
            Self::Metal4 => "RinkSide Metal 4.app",
            Self::Native => "RinkSide.app",
        };
        helpers.join(bundle).join("Contents")
    }

    pub fn name(self) -> &'static str {
        match self {
            Self::Native => "Native Metal",
            Self::Metal4 => "Native Metal 4 Direct (New)",
        }
    }

    pub fn available() -> &'static [Self] {
        static ENGINES: OnceLock<Vec<Engine>> = OnceLock::new();
        ENGINES.get_or_init(|| {
            let mut engines = vec![Self::Native];
            let version = Command::new("/usr/bin/sw_vers").arg("-productVersion").output().ok()
                .and_then(|v| String::from_utf8(v.stdout).ok())
                .and_then(|v| v.trim().split('.').next()?.parse::<u32>().ok());
            let dir = Self::Metal4.contents();
            if version.unwrap_or(0) >= 26
                && dir.join("MacOS/RinkSide").is_file()
                && dir.join("MacOS/librexgpu-xenos-metal.dylib").is_file()
            {
                engines.push(Self::Metal4);
            }
            engines
        })
    }

    pub fn render_heights(self) -> &'static [i32] {
        match self {
            Self::Metal4 => &[720, 1080, 1440],
            _ => &[720, 1440],
        }
    }

    pub fn save(self, settings: &mut GameSettings) {
        settings.set_bool("macos_metal4", self == Self::Metal4);
    }
}

pub struct Graphics {
    pub display: i32,
    pub size: (i32, i32),
    pub fps: i32,
    pub render_height: i32,
    pub effect: &'static str,
    pub vsync: bool,
    pub engine: Engine,
}

impl Graphics {
    pub fn read(settings: &GameSettings) -> Self {
        let size = (settings.int("window_width", 0), settings.int("window_height", 0));
        let fps = settings.int("fps_cap", 0);
        let effect = settings.str("ffx_effect", EFFECTS[0]);
        let engine = if settings.bool("macos_metal4", false) && Engine::available().contains(&Engine::Metal4) {
            Engine::Metal4
        } else {
            Engine::Native
        };
        Self {
            display: match settings.int("display_mode", 2) {
                mode @ 0..=2 => mode,
                _ => 2,
            },
            size: if WINDOW_SIZES.contains(&size) { size } else { WINDOW_SIZES[0] },
            fps: if FPS_CAPS.contains(&fps) { fps } else { 0 },
            render_height: if engine == Engine::Metal4 && settings.bool("macos_metal4_1080p", false) {
                1080
            } else if settings.int("supersampling", 1) == 2 {
                1440
            } else {
                720
            },
            effect: EFFECTS.iter().copied().find(|&e| e == effect).unwrap_or(EFFECTS[0]),
            vsync: settings.bool("vsync", true),
            engine,
        }
    }

    pub fn set_render_index(settings: &mut GameSettings, index: usize) {
        let engine = Self::read(settings).engine;
        let Some(&height) = engine.render_heights().get(index) else { return };
        // Keep the last integer choice for helpers without fractional scaling.
        if engine == Engine::Metal4 {
            settings.set_bool("macos_metal4_1080p", height == 1080);
        }
        if height != 1080 {
            settings.set_int("supersampling", if height == 1440 { 2 } else { 1 });
        }
    }

    fn apply(&self, cmd: &mut Command) {
        let scale = if self.render_height == 1440 { "2" } else { "1" };
        match self.engine {
            Engine::Native => {}
            Engine::Metal4 => {
                cmd.env("RINKSIDE_MAC_DIRECT", "Metal4");
                if self.render_height == 1080 {
                    cmd.env("RINKSIDE_METAL4_1080P", "1");
                }
            }
        }
        cmd.env("RINKSIDE_DISPLAY_MODE", self.display.to_string())
            .env("RINKSIDE_WINDOW_WIDTH", self.size.0.to_string())
            .env("XE_METAL_DISPLAY_SYNC", if self.vsync { "1" } else { "0" })
            .env("REX_GPU_RESOLUTION_SCALE_X", scale)
            .env("REX_GPU_RESOLUTION_SCALE_Y", scale)
            .env("XE_METAL_UPSCALING", self.effect)
            .env("RINKSIDE_FPS_CAP", self.fps.to_string());
    }
}

fn entry() -> PathBuf {
    paths::exe_dir().join("../Helpers/RinkSide.app/Contents/MacOS/RinkSide")
}

pub fn start(cfg: &Config, env: &BTreeMap<String, String>) -> Result<Child, String> {
    let game = PathBuf::from(&cfg.install_dir).join("game");
    if !cfg.installed() {
        return Err("Choose a complete NHL Legacy installation.".into());
    }
    let settings = GameSettings::load(std::path::Path::new(&cfg.install_dir));
    let graphics = Graphics::read(&settings);
    let mut cmd = Command::new(graphics.engine.contents().join("MacOS/RinkSide"));
    cmd.arg("--launcher-session").stdin(Stdio::piped());
    for (key, _) in std::env::vars_os() {
        let k = key.to_string_lossy();
        if k.starts_with("NHL_") || k.starts_with("RINKSIDE_") {
            cmd.env_remove(key);
        }
    }
    cmd.env("RINKSIDE_GAME", game);
    graphics.apply(&mut cmd);
    let mut data = Vec::new();
    if env.contains_key("NHL_ONLINE") {
        let ticket = env
            .get("NHL_ONLINE_TICKET")
            .filter(|s| !s.is_empty())
            .ok_or("RinkSide did not issue a game ticket. Sign in again.")?;
        if cfg.server.trim_end_matches('/') != crate::config::DEFAULT_SERVER {
            return Err("Use the standalone Mac client for private servers.".into());
        }
        data = serde_json::to_vec(&serde_json::json!({
          "ticket":ticket,"token":cfg.token,"id":cfg.id_name(),"name":cfg.username,
          "server":crate::config::DEFAULT_SERVER,"version":updater::release_version(&paths::exe_dir())
        })).map_err(|e| e.to_string())?;
    }
    let mut child = cmd
        .spawn()
        .map_err(|e| format!("Cannot start the bundled RinkSide Mac game: {e}"))?;
    let mut pipe = child
        .stdin
        .take()
        .ok_or("Cannot open the Mac game session")?;
    if pipe.write_all(&data).is_err() {
        let _ = child.kill();
        let _ = child.wait();
        return Err("Cannot pass the session to the Mac game.".into());
    }
    Ok(child)
}

// Read only the digest from the same helper the standalone Mac client uses.
pub fn device_header() -> Option<&'static str> {
    static HEADER: OnceLock<Option<String>> = OnceLock::new();
    HEADER
        .get_or_init(|| {
            let output = Command::new(entry())
                .arg("--launcher-device-header")
                .output()
                .ok()?;
            if !output.status.success() {
                return None;
            }
            let text = String::from_utf8(output.stdout).ok()?;
            let digest = text.trim().strip_prefix("v1;smb=")?;
            (digest.len() == 32 && digest.bytes().all(|b| b.is_ascii_hexdigit()))
                .then(|| text.trim().to_owned())
        })
        .as_deref()
}

// A legacy Finder installation may have its own symlinks to another disk.
// Give the launcher a separate mod folder. Never move or update the source.
pub fn link_existing(cfg: &mut Config) -> std::io::Result<()> {
    let support = dirs::data_dir()
        .ok_or(std::io::ErrorKind::NotFound)?
        .join("RinkSide Mac");
    let src = PathBuf::from(std::fs::read_to_string(support.join("game-path.txt"))?.trim())
        .canonicalize()?;
    if !src.join("_compiled/db/nhlng.db").is_file() || !src.join("default.xex").is_file() {
        return Ok(());
    }
    let root = paths::config_dir().join("Linked installation");
    let dest = root.join("game");
    std::fs::create_dir_all(&dest)?;
    for item in std::fs::read_dir(&src)? {
        let item = item?;
        let name = item.file_name();
        let s = name.to_string_lossy();
        if s.starts_with('.') || s.eq_ignore_ascii_case("_mods") || s.eq_ignore_ascii_case("mods") {
            continue;
        }
        let link = dest.join(&name);
        if link.is_symlink() && std::fs::read_link(&link)? == item.path() {
            continue;
        }
        std::os::unix::fs::symlink(item.path(), link)?;
    }
    cfg.install_dir = root.to_string_lossy().into_owned();
    cfg.save();
    Ok(())
}

// main.swift sets --app.root to the shared offline profile or Online/<sign-up id>.
// A report can follow a launcher restart, when we no longer have the child process.
pub fn newest_game_log(cfg: &Config) -> Option<PathBuf> {
    newest_log_in(&dirs::data_dir()?.join("RinkSide Mac"), cfg.id_name())
}

/// The log folders of every profile the game ran as on this Mac.
pub fn game_log_dirs() -> Vec<PathBuf> {
    let Some(root) = dirs::data_dir().map(|d| d.join("RinkSide Mac")) else { return Vec::new() };
    let online = std::fs::read_dir(root.join("Online")).into_iter().flatten().flatten().map(|e| e.path());
    std::iter::once(root.clone()).chain(online).filter(|p| !p.is_symlink()).map(|p| p.join("logs")).collect()
}

fn newest_log_in(root: &std::path::Path, id: &str) -> Option<PathBuf> {
    let valid = !matches!(id, "" | "." | "..") && !id.contains(['/', '\\']);
    let online = valid.then(|| root.join("Online").join(id.to_lowercase()));
    std::iter::once(root.to_owned())
        .chain(online)
        .filter(|profile| !profile.is_symlink())
        .map(|profile| profile.join("logs"))
        .filter(|logs| !logs.is_symlink())
        .flat_map(|logs| std::fs::read_dir(logs).into_iter().flatten())
        .filter_map(Result::ok)
        .filter_map(|entry| {
            let name = entry.file_name();
            let run = name.to_str()?.strip_prefix("nhllegacy_")?.strip_suffix(".log")?;
            if run.is_empty() || !run.bytes().all(|b| b.is_ascii_digit()) || !entry.file_type().ok()?.is_file() {
                return None;
            }
            Some((entry.metadata().ok()?.modified().ok()?, entry.path()))
        })
        .max()
        .map(|(_, path)| path)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::os::unix::fs::symlink;

    #[test]
    fn report_uses_only_offline_and_current_account_game_logs() {
        let root = std::env::temp_dir().join(format!("rinkside-logs-{}", std::process::id()));
        let online = root.join("Online/original/logs");
        let other = root.join("Online/other/logs");
        let offline = root.join("logs");
        for dir in [&online, &other, &offline] {
            fs::create_dir_all(dir).unwrap();
        }
        let find = |id| newest_log_in(&root, id);
        assert_eq!(find("Original"), None);
        let game = online.join("nhllegacy_001.log");
        fs::write(&game, "league error").unwrap();
        fs::write(other.join("nhllegacy_002.log"), "private").unwrap();
        fs::write(online.join("unrelated.log"), "ignore").unwrap();
        symlink(other.join("nhllegacy_002.log"), online.join("nhllegacy_003.log")).unwrap();
        assert_eq!(find("Original"), Some(game));
        assert_eq!(find("../Online/other"), None);
        assert_eq!(find(""), None);
        let local = offline.join("nhllegacy_010.log");
        fs::write(&local, "offline").unwrap();
        let later = std::time::SystemTime::now() + std::time::Duration::from_secs(1);
        fs::File::open(&local).unwrap().set_modified(later).unwrap();
        assert_eq!(find("Original"), Some(local));
        fs::remove_dir_all(root).unwrap();
    }
}
