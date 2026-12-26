//! Launch the matching signed local game bundle. Let its Finder entry point
//! own Metal options, account isolation, chat and online roster validation.
use crate::{config::Config, game_settings::GameSettings, paths};
#[cfg(feature = "network")]
use crate::updater;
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

pub struct Graphics {
    pub display: i32,
    pub size: (i32, i32),
    pub fps: i32,
    pub scale: i32,
    pub effect: &'static str,
    pub vsync: bool,
}

impl Graphics {
    pub fn read(settings: &GameSettings) -> Self {
        let size = (settings.int("window_width", 0), settings.int("window_height", 0));
        let fps = settings.int("fps_cap", 0);
        let effect = settings.str("ffx_effect", EFFECTS[0]);
        Self {
            display: match settings.int("display_mode", 2) {
                mode @ 0..=2 => mode,
                _ => 2,
            },
            size: if WINDOW_SIZES.contains(&size) { size } else { WINDOW_SIZES[0] },
            fps: if FPS_CAPS.contains(&fps) { fps } else { 0 },
            scale: if settings.int("supersampling", 1) == 2 { 2 } else { 1 },
            effect: EFFECTS.iter().copied().find(|&e| e == effect).unwrap_or(EFFECTS[0]),
            vsync: settings.bool("vsync", true),
        }
    }

    fn apply(&self, cmd: &mut Command) {
        cmd.env("RINKSIDE_DISPLAY_MODE", self.display.to_string())
            .env("RINKSIDE_WINDOW_WIDTH", self.size.0.to_string())
            .env("XE_METAL_DISPLAY_SYNC", if self.vsync { "1" } else { "0" })
            .env("REX_GPU_RESOLUTION_SCALE_X", self.scale.to_string())
            .env("REX_GPU_RESOLUTION_SCALE_Y", self.scale.to_string())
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
    let mut cmd = Command::new(entry());
    cmd.arg("--launcher-session").stdin(Stdio::piped());
    for (key, _) in std::env::vars_os() {
        let k = key.to_string_lossy();
        if k.starts_with("NHL_") || k.starts_with("RINKSIDE_") {
            cmd.env_remove(key);
        }
    }
    cmd.env("RINKSIDE_GAME", game);
    let settings = GameSettings::load(std::path::Path::new(&cfg.install_dir));
    Graphics::read(&settings).apply(&mut cmd);
    let mut data = Vec::new();
    if env.contains_key("NHL_ONLINE") {
        let ticket = env
            .get("NHL_ONLINE_TICKET")
            .filter(|s| !s.is_empty())
            .ok_or("RinkSide did not issue a game ticket. Sign in again.")?;
        if cfg.server.trim_end_matches('/') != crate::config::DEFAULT_SERVER {
            return Err("Use the standalone Mac client for private servers.".into());
        }
        #[cfg(feature = "network")]
        let version = updater::release_version(&paths::exe_dir());
        #[cfg(not(feature = "network"))]
        let version = "dev".to_string();
        data = serde_json::to_vec(&serde_json::json!({
          "ticket":ticket,"token":cfg.token,"id":cfg.id_name(),"name":cfg.username,
          "server":crate::config::DEFAULT_SERVER,"version":version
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
